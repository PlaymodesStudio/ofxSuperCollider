/*-----------------------------------------------------------------------------
 *
 * ofxSuperCollider: a SuperCollider control addon for openFrameworks.
 *
 * Copyright (c) 2009 Daniel Jones.
 *
 *	 <http://www.erase.net/>
 *
 * Distributed under the MIT License.
 * For more information, see ofxSuperCollider.h.
 *
 *---------------------------------------------------------------------------*/

#include "ofxSCServer.h"
#include "ofxSCBuffer.h"
#include "ofxOsc.h"
#include "ofxSCNode.h"
#include <algorithm>
#include <set>
#include <chrono>
#include <cstdint>
#include <fstream>
#include <cmath>
#include <utility>
#include <unordered_map>
#include <vector>

#define MILISECONDS_FROM_1900_to_1970 2208988800000ULL
#define SECONDS_FROM_1900_TO_1970 2208988800ULL
#define TWO_TO_THE_32_OVER_ONE_MILLION 4295

#define INTIALIZATION_ID 1917  //Init with numbers
#define NRT_SYNC_ID 1918       //Answered once the NRT setup's async commands are done

namespace {
// One per thread: several servers may be driven from the same scheduling
// scope, and a scope must not leak into another thread's sends.
thread_local uint64_t scopedTimetagValue = 0;
thread_local double scopedNRTOffsetValue = 0.0;

// NTP timetag from a Unix epoch time in microseconds. Microsecond resolution
// matters: the previous millisecond rounding was already a third of an audio
// control block, which is most of what timestamping is meant to remove.
uint64_t timetagFromUnixMicroseconds(int64_t unixMicroseconds){
    if(unixMicroseconds < 0) return 1;
    const uint64_t seconds = (uint64_t)(unixMicroseconds / 1000000) + SECONDS_FROM_1900_TO_1970;
    const uint64_t microseconds = (uint64_t)(unixMicroseconds % 1000000);
    const uint32_t fractionalPart = (uint32_t)((microseconds * 4294967296ULL) / 1000000ULL);
    return (seconds << 32) + fractionalPart;
}
}

ofxSCServer *ofxSCServer::plocal = NULL;

ofxSCServer::ofxSCServer(std::string hostname, unsigned int port, unsigned int receivePort, unsigned int numInputs, unsigned int numOutputs, unsigned int numAudioBusses, unsigned int numControlBusses, unsigned int numBuffers)
{
	this->hostname = hostname;
	this->port = port;
	this->numInputs = numInputs;
	this->numOutputs = numOutputs;
	this->numAudioBusses = numAudioBusses;
	this->numControlBusses = numControlBusses;
	this->numBuffers = numBuffers;

    osc.setup(hostname, port, receivePort);
    listener = ofEvents().update.newListener(this, &ofxSCServer::_process);
    // Control replies are taken in before the app's update, so the nodes that
    // poll there read what the server answered since the previous frame.
    earlyUpdateListener = ofEvents().update.newListener(this, &ofxSCServer::_receiveControlReplies, OF_EVENT_ORDER_BEFORE_APP);
    // Requests made while drawing go out at the end of the same frame.
    lateDrawListener = ofEvents().draw.newListener(this, &ofxSCServer::_flushControlRequests, OF_EVENT_ORDER_AFTER_APP);
	
	allocatorBusAudio = new ofxSCResourceAllocator(numAudioBusses);
	allocatorBusAudio->pos = numInputs + numOutputs;
	
	allocatorBusControl = new ofxSCResourceAllocator(numControlBusses);
	allocatorBuffer = new ofxSCResourceAllocator(numBuffers);
	allocatorSynth = nullptr;
    
    audioBusses.resize(numAudioBusses);
    controlBusses.resize(numControlBusses);
    controlBusChannelOwners.assign(numControlBusses, nullptr);
    buffers.resize(numBuffers);
	
	if (plocal == 0)
		plocal = this;
    
    waitToSend = false;
    
    latency = 0.2;
    b_latency = false;
    
    initializing = false;
}

ofxSCServer::~ofxSCServer()
{
}

ofxSCServer *ofxSCServer::local()
{
	if (plocal == 0)
	{
		plocal = new ofxSCServer();
	}
	
	return plocal;
}

// dummy method for oF event notification system
void ofxSCServer::_process(ofEventArgs &e)
{
	this->process();
}

void ofxSCServer::process()
{
    // Synths whose /n_go has not come: ask the server (see ofxSCNode::checkPending)
    {
        const double now = ofGetElapsedTimef();
        if(now >= nextPendingCheck){
            nextPendingCheck = now + 0.25;
            for(auto &nff : nodeFeedbackFunctions) if(nff.first != nullptr) nff.first->checkPending(now);
        }
    }
    // The bus reads the nodes asked for during this frame's update
    flushControlRequests();

    // No answer to the handshake for a long while: ask again. While scsynth
    // installs a large SynthDef tree its audio thread blocks for stretches
    // and status replies pause for seconds (that is normal, not a dead
    // server), so this is generous. A /synced answers only once every earlier
    // asynchronous command has completed; a duplicate reply is ignored.
    if(initSyncPending && ofGetElapsedTimeMillis() - initSyncSentMs > 20000){
        ofLogNotice("ofxSCServer") << "no answer to the initialization /sync yet; sending it again";
        sendInitializationSyncMessage();
    }

    // A /synced lost on the way (UDP) would leave every load "pending" for
    // good: give up on the outstanding ones after a generous wait (NRT
    // arming allows the SynthDef tree 60 s too)
    if(nrtSyncOutstanding > 0 && ofGetElapsedTimeMillis() - nrtSyncLastRequestMs > 60000){
        ofLogWarning("ofxSCServer") << nrtSyncOutstanding << " /sync request(s) never answered; carrying on";
        nrtSyncOutstanding = 0;
    }

    // /status at 10 Hz: the CPU meter, boot detection and the liveness age
    // (getStatusAgeMs) need no more, and each request costs a reply to parse.
    {
        const uint64_t nowMs = ofGetElapsedTimeMillis();
        if(nowMs - lastStatusRequestMs >= 100){
            lastStatusRequestMs = nowMs;
            ofxOscMessage m;
            m.setAddress("/status");
            osc.sendMessage(m);
        }
    }
    
//#ifdef _ofxOscSENDERRECEIVER_H

	// Messages set aside by _receiveControlReplies() arrived first.
	while(!deferredMessages.empty() || osc.hasWaitingMessages())
	{
		ofxOscMessage m;
		if(!deferredMessages.empty()){
			m = std::move(deferredMessages.front());
			deferredMessages.pop_front();
		}else if(!osc.getNextMessage(m)){
			break;
		}
//		printf("** got OSC! %s\n", m.getAddress().c_str());
//        ofLog() << m;
        
        if (m.getAddress() == "/status.reply"){
            int numSynths   = m.getArgAsInt(2);
            int numGroups   = m.getArgAsInt(3);
            int numSynthDefs = m.getArgAsInt(4);
            numUGens = m.getArgAsInt(1);
            numSynthsRunning = numSynths;
            if(m.getNumArgs() > 6){
                avgCPU  = m.getArgAsFloat(5);
                peakCPU = m.getArgAsFloat(6);
            }
            lastStatusMs = ofGetElapsedTimeMillis();
            
            const bool pristine = numGroups == 1 && numSynthDefs == 0 && numSynths == 0;
            // Pristine long after we created group 1 and sent the tree: not
            // the process we initialized but a relaunched one (scsynth died
            // while loading). Right after the boot a reply can still predate
            // our /g_new, hence the delay.
            const bool relaunched = initializing && pristine && lastStatusMs - initStartedMs > 3000;
            if(relaunched) ofLogWarning("ofxSCServer") << "the server came back empty while initializing: booting it again";
            if((!initializing || relaunched) && pristine){ //Server (re)booted
                resetAllocators();
                initSyncPending = false;
                serverBootedEvent.notify(this);
                initializing = true;
                initStartedMs = lastStatusMs;
                ofLog() << "Server " << port << " booted";
            }
        }
		
		/*-----------------------------------------------------------------------------
		 * /done
		 *  - buffer read completed
		 /*---------------------------------------------------------------------------*/
		else if (m.getAddress() == "/done")
		{
            newFeedbackMessage.notify(m);
		}
        
        else if (m.getAddress() == "/synced")
        {
            int id = m.getArgAsInt(0);
            // The handshake we sent completes the boot even if the boot flag was
            // dropped meanwhile (it can only come from a server we initialized)
            if(id == INTIALIZATION_ID && (initializing || initSyncPending)){
                initializing = false;
                initSyncPending = false;
                serverInitializedEvent.notify(this);
                ofLog() << "Server " << port << " initialized";
            }
            else if(id == NRT_SYNC_ID){
                if(nrtSyncOutstanding > 0) nrtSyncOutstanding--;
            }
            else{
                newFeedbackMessage.notify(m);
            }
        }

		/*-----------------------------------------------------------------------------
		 * /b_info
		 *  - information on buffer size and channels
		/*---------------------------------------------------------------------------*/
		else if (m.getAddress() == "/b_info")
		{
			int index = m.getArgAsInt32(0);
			// freed (or the server rebooted) between the /b_query and its reply
			if(index < 0 || index >= (int)buffers.size() || buffers[index] == nullptr) continue;
			buffers[index]->frames = m.getArgAsInt32(1);
			buffers[index]->channels = m.getArgAsInt32(2);
			buffers[index]->sampleRate = m.getArgAsFloat(3);
			buffers[index]->ready = true;			
		}
		
		// buffer alloc/read failed
		else if (m.getAddress() == "/fail")
		{
            newFeedbackMessage.notify(m);
		}
        
        else if (m.getAddress() == "/d_removed") //What it does? just one string argument.
        {
        }
        
		else if (handleControlReply(m)){
		}
        else if (m.getAddress() == "/g_queryTree.reply"){
            queryTreeReplyEvent.notify(m);
        }
        
        //Node Notifications from server (n_go, n_end.., ugen notifications)
        //And Poll replies from synths
        else{
            dispatchNodeFeedback(m);
        }
	}
	
//#else
//
//	fprintf(stderr, "This version of ofxOsc does not have support for sender/receive objects. Please update to enable receiving responses from SuperCollider.\n");
//
//#endif

	// Requests made by feedback handlers above
	flushControlRequests();
}

void ofxSCServer::_receiveControlReplies(ofEventArgs &e)
{
	while(osc.hasWaitingMessages())
	{
		ofxOscMessage m;
		if(!osc.getNextMessage(m)) break;
		if(!handleControlReply(m)) deferredMessages.push_back(std::move(m));
	}
}

void ofxSCServer::_flushControlRequests(ofEventArgs &e)
{
	flushControlRequests();
}

bool ofxSCServer::handleControlReply(ofxOscMessage& m)
{
	const std::string& address = m.getAddress();
	const bool isSet = address == "/c_set";
	if(!isSet && address != "/c_setn") return false;
	try {
		const std::size_t numArgs = m.getNumArgs();
		if(isSet){
			// index, value, index, value...
			for(std::size_t i = 0; i + 1 < numArgs; i += 2){
				writeControlValue(m.getArgAsInt32(i), m.getArgAsFloat(i + 1));
			}
		}else{
			// index, count, value * count, index, count...
			std::size_t i = 0;
			while(i + 1 < numArgs){
				const int index = m.getArgAsInt32(i);
				const int count = m.getArgAsInt32(i + 1);
				i += 2;
				for(int k = 0; k < count && i < numArgs; k++, i++){
					writeControlValue(index + k, m.getArgAsFloat(i));
				}
			}
		}
	} catch(...) {
		// Skip corrupted bus data
	}
	return true;
}

void ofxSCServer::writeControlValue(int index, float value)
{
	if(index < 0 || index >= (int)controlBusChannelOwners.size()) return;
	ofxSCBus* bus = controlBusChannelOwners[index];
	if(bus == nullptr || bus->channels <= 0) return;
	const int offset = index - bus->index;
	if(offset >= 0 && offset < (int)bus->readValues.size()){
		bus->readValues[offset] = value;
	}
}

void ofxSCServer::requestControlValues(int index, int channels)
{
	if(index < 0 || channels <= 0) return;
	pendingControlRequests.emplace_back(index, channels);
}

void ofxSCServer::flushControlRequests()
{
	if(pendingControlRequests.empty()) return;
	std::vector<std::pair<int, int>> requests;
	requests.swap(pendingControlRequests);

	// Sorted (index, end) runs; touching or overlapping requests merge, which
	// also drops a bus asked for twice in the same frame.
	std::sort(requests.begin(), requests.end());
	std::vector<std::pair<int, int>> runs;
	for(const auto& request : requests){
		const int end = request.first + request.second;
		if(!runs.empty() && request.first <= runs.back().second){
			runs.back().second = std::max(runs.back().second, end);
		}else{
			runs.emplace_back(request.first, end);
		}
	}

	// A reply carries every value it asked for: keep each one well inside a
	// UDP datagram and scsynth's reply buffer.
	constexpr int maxValuesPerRequest = 1024;
	ofxOscMessage request;
	request.setAddress("/c_getn");
	int valuesInRequest = 0;
	for(const auto& run : runs){
		int start = run.first;
		int remaining = run.second - run.first;
		while(remaining > 0){
			const int count = std::min(remaining, maxValuesPerRequest - valuesInRequest);
			request.addIntArg(start);
			request.addIntArg(count);
			valuesInRequest += count;
			start += count;
			remaining -= count;
			if(valuesInRequest == maxValuesPerRequest){
				sendMsg(request);
				request.clear();
				request.setAddress("/c_getn");
				valuesInRequest = 0;
			}
		}
	}
	if(valuesInRequest > 0) sendMsg(request);
}

void ofxSCServer::setControlBusOwner(int index, int channels, ofxSCBus* owner)
{
	if(index < 0) return;
	for(int i = index; i < index + channels && i < (int)controlBusChannelOwners.size(); i++){
		controlBusChannelOwners[i] = owner;
	}
}

void ofxSCServer::reassignControlBusOwner(int index, int channels, ofxSCBus* from, ofxSCBus* to)
{
	if(index < 0) return;
	for(int i = index; i < index + channels && i < (int)controlBusChannelOwners.size(); i++){
		if(controlBusChannelOwners[i] == from) controlBusChannelOwners[i] = to;
	}
}

void ofxSCServer::notify()
{
	ofxOscMessage m;
	m.setAddress("/notify");
	m.addIntArg(1);
	osc.sendMessage(m, true);
}

void ofxSCServer::resetAllocators()
{
	// A rebooted server answers none of the earlier requests
	nrtSyncOutstanding = 0;
	allocationGeneration++;
	if(allocatorBusAudio != nullptr){
		allocatorBusAudio->reset(numInputs + numOutputs);
	}
	if(allocatorBusControl != nullptr){
		allocatorBusControl->reset(0);
	}
	if(allocatorBuffer != nullptr){
		allocatorBuffer->reset(0);
	}
	if(allocatorSynth != nullptr){
		allocatorSynth->reset(0);
	}

	std::fill(audioBusses.begin(), audioBusses.end(), nullptr);
	std::fill(controlBusses.begin(), controlBusses.end(), nullptr);
	std::fill(controlBusChannelOwners.begin(), controlBusChannelOwners.end(), nullptr);
	pendingControlRequests.clear();
	std::fill(buffers.begin(), buffers.end(), nullptr);
}

void ofxSCServer::requestNRTSync(){
    nrtSyncOutstanding++;
    nrtSyncLastRequestMs = ofGetElapsedTimeMillis();
    ofxOscMessage m;
    m.setAddress("/sync");
    m.addIntArg(NRT_SYNC_ID);
    sendMsg(m);
}

int ofxSCServer::requestSync(){
    // Clear of INTIALIZATION_ID and NRT_SYNC_ID
    const int id = 100000 + (nextSyncId++ % 100000);
    ofxOscMessage m;
    m.setAddress("/sync");
    m.addIntArg(id);
    sendMsg(m);
    return id;
}

void ofxSCServer::sendInitializationSyncMessage(){
    initSyncPending = true;
    initSyncSentMs = ofGetElapsedTimeMillis();
    ofxOscMessage m3;
    m3.setAddress("/sync");
    m3.addIntArg(INTIALIZATION_ID);
    sendMsg(m3);
}

void ofxSCServer::sendMsg(ofxOscMessage& m)
{
    const auto stateLock = ofxSCServer::lockState();
    if(toSendBundle.getMessageCount() > 1000) sendStoredBundle();
    if(nrtCapturing && !waitToSend) captureNRTMessage(m);
    if(nrtCapturing && nrtCaptureOnly) return;
    const uint64_t scoped = getScopedTimetag();
    if(scoped != 0 && !waitToSend){
        // Inside a ScopedTimetag: this message belongs to a precise instant.
        if(coalescesHere()) flushCoalesced();
        osc.sendMessage(m, true, settleTimetag(applyLatencyToTimetag(scoped)));
        return;
    }
    if(waitToSend){
        toSendBundle.addMessage(m);
    }else if(b_latency && coalescesHere()){
        coalesced.addMessage(m);
        // Its size on the wire, roughly: address, type tags, arguments.
        size_t bytes = 16 + m.getAddress().size() + m.getNumArgs();
        for(size_t i = 0; i < m.getNumArgs(); i++){
            switch(m.getArgType(i)){
                case OFXOSC_TYPE_STRING: case OFXOSC_TYPE_SYMBOL: bytes += m.getArgAsString(i).size() + 4; break;
                case OFXOSC_TYPE_BLOB: bytes += m.getArgAsBlob(i).size() + 4; break;
                default: bytes += 8; break;
            }
        }
        coalescedBytes += bytes;
        // Well under a UDP datagram (macOS sends at most 9216 bytes by default)
        if(coalescedBytes >= 6000) flushCoalesced();
    }else{
        if(coalescesHere()) flushCoalesced();
        osc.sendMessage(m, true, b_latency ? getNowTimetag(latency) : 1);
    }
}

bool ofxSCServer::coalescesHere() const {
    return coalescingDepth > 0 && std::this_thread::get_id() == coalescingThread;
}

void ofxSCServer::beginCoalescing(){
    const auto stateLock = ofxSCServer::lockState();
    if(coalescingDepth > 0 && std::this_thread::get_id() != coalescingThread) return;   // (another thread's: not ours)
    if(coalescingDepth++ == 0) coalescingThread = std::this_thread::get_id();
}

void ofxSCServer::endCoalescing(){
    const auto stateLock = ofxSCServer::lockState();
    if(!coalescesHere()) return;
    flushCoalesced();
    --coalescingDepth;
}

void ofxSCServer::flushCoalesced(){
    if(coalesced.getMessageCount() == 0) return;
    // Each pack after the one before: scsynth then runs them in this order.
    uint64_t when = getNowTimetag(latency);
    if(when <= lastCoalescedTimetag) when = lastCoalescedTimetag + 1;
    lastCoalescedTimetag = when;
    osc.sendTimedBundle(coalesced, when);
    coalesced.clear();
    coalescedBytes = 0;
}

void ofxSCServer::sendBundle(ofxOscBundle& b)
{
    const auto stateLock = ofxSCServer::lockState();
    if(coalescesHere()) flushCoalesced();   // (what this thread packed goes first)
    if(toSendBundle.getMessageCount() > (1000-b.getMessageCount())) sendStoredBundle();
    if(nrtCapturing && !waitToSend) captureNRTBundle(b);
    if(nrtCapturing && nrtCaptureOnly) return;
    const uint64_t scoped = getScopedTimetag();
    if(scoped != 0 && !waitToSend){
        // Not osc.sendBundle: its immediate inner bundle would run on arrival,
        // a whole scheduling lookahead early.
        const uint64_t when = settleTimetag(applyLatencyToTimetag(scoped));
        if(when <= 1) osc.sendBundle(b, 1);
        else osc.sendTimedBundle(b, when);
        return;
    }
    if(waitToSend){
        for(int i = 0; i < b.getMessageCount(); i++){
            toSendBundle.addMessage(b.getMessageAt(i));
        }
    }else{
        osc.sendBundle(b, b_latency ? getNowTimetag(latency) : 1);
    }
}

uint64_t ofxSCServer::getStatusAgeMs() const {
    if(lastStatusMs == 0) return UINT64_MAX;
    return ofGetElapsedTimeMillis() - lastStatusMs;
}

void ofxSCServer::setWaitToSend(bool b){
    const auto stateLock = ofxSCServer::lockState();
    waitToSend = b;
    toSendBundle.clear();
}

bool ofxSCServer::getWaitToSend(){
    return waitToSend;
}

void ofxSCServer::sendStoredBundle(){
    const auto stateLock = ofxSCServer::lockState();
    if(coalescesHere()) flushCoalesced();
    if(nrtCapturing && toSendBundle.getMessageCount() > 0) captureNRTBundle(toSendBundle);
    if(nrtCapturing && nrtCaptureOnly){
        toSendBundle.clear();
        return;
    }
    osc.sendBundle(toSendBundle);
    toSendBundle.clear();
}

void ofxSCServer::beginNRTCapture(bool captureOnly){
    const auto stateLock = ofxSCServer::lockState();
    nrtCapturing = true;
    nrtCaptureOnly = captureOnly;
    nrtCaptureSuspended = false;
    nrtEventsSuppressed = false;
    nrtTimeProviderEnabled = false;
    nrtTime = 0.0;
    nrtTimeFloor = 0.0;
    nrtEndTime = -1.0;
    nrtEvents.clear();
    nrtCreatedNodeIDs.clear();
    toSendBundle.clear();
}

void ofxSCServer::endNRTCapture(double endTime){
    const auto stateLock = ofxSCServer::lockState();
    if(toSendBundle.getMessageCount() > 0) sendStoredBundle();
    nrtEndTime = endTime;
    nrtCapturing = false;
    nrtTimeProviderEnabled = false;
    nrtTimeFloor = 0.0;
    nrtCaptureOnly = true;
    nrtCaptureSuspended = false;
    nrtSyncOutstanding = 0;
    nrtEventsSuppressed = false;
    nrtCreatedNodeIDs.clear();
}

void ofxSCServer::clearNRTScore(){
    const auto stateLock = ofxSCServer::lockState();
    nrtEvents.clear();
    nrtEndTime = -1.0;
    nrtCreatedNodeIDs.clear();
}

void ofxSCServer::setNRTTime(double seconds){
    nrtTime = std::max(0.0, seconds);
}

void ofxSCServer::setNRTTimeProvider(std::function<double()> provider){
    const auto stateLock = ofxSCServer::lockState();
    nrtTimeProvider = std::move(provider);
}

void ofxSCServer::setNRTTimeProviderEnabled(bool enabled){
    nrtTimeProviderEnabled = enabled;
}

double ofxSCServer::getNRTEventTime() const{
    if(nrtTimeProviderEnabled && nrtTimeProvider){
        return std::max(nrtTimeFloor, nrtTimeProvider() + scopedNRTOffsetValue);
    }
    return std::max(0.0, nrtTime);
}

bool ofxSCServer::shouldCaptureNRTAddress(const std::string& address) const{
    // A query asks the server to reply. Offline there is nobody to reply to,
    // so every one of these is dead weight -- and a node polling a control bus
    // each frame can easily outnumber the actual music in the score by a
    // hundred to one.
    static const std::set<std::string> ignored = {
        "/status", "/notify", "/sync", "/dumpOSC", "/quit", "/g_queryTree",
        "/g_dumpTree", "/version",
        "/c_get", "/c_getn", "/b_get", "/b_getn", "/b_query",
        "/n_query", "/s_get", "/s_getn", "/u_query"
    };
    return ignored.count(address) == 0;
}

bool ofxSCServer::isTransientNRTMessage(const ofxOscMessage& message) const{
    const std::string address = message.getAddress();

    if(address == "/u_cmd"){
        // A unit command's selector is its first string argument. VSTPlugin's
        // /midi_msg and its relatives are events; /open, /program_read and
        // /set are state.
        for(std::size_t i = 0; i < message.getNumArgs(); i++){
            if(message.getArgType(i) != OFXOSC_TYPE_STRING) continue;
            return message.getArgAsString(i).rfind("/midi", 0) == 0;
        }
        return false;
    }

    if(address == "/n_set" || address == "/n_setn" || address == "/n_fill"){
        // SuperCollider names trigger-rate controls with a t_ prefix; setting
        // one fires it rather than storing a value.
        for(std::size_t i = 0; i < message.getNumArgs(); i++){
            if(message.getArgType(i) != OFXOSC_TYPE_STRING) continue;
            if(message.getArgAsString(i).rfind("t_", 0) == 0) return true;
        }
    }
    return false;
}

bool ofxSCServer::shouldCaptureNRTMessage(const ofxOscMessage& message){
    if(nrtEventsSuppressed && isTransientNRTMessage(message)) return false;

    const std::string address = message.getAddress();

    // Rebuilding the live graph can resend the same creation command several
    // times while NRT capture is active. scsynth rejects a second /s_new or
    // /g_new with an existing node ID, so keep only the first creation until
    // the score explicitly frees that node.
    if(address == "/s_new" && message.getNumArgs() > 1){
        const int nodeID = message.getArgAsInt(1);
        return nrtCreatedNodeIDs.insert(nodeID).second;
    }
    if(address == "/g_new" && message.getNumArgs() > 0){
        const int nodeID = message.getArgAsInt(0);
        return nrtCreatedNodeIDs.insert(nodeID).second;
    }
    if(address == "/n_free" && message.getNumArgs() > 0){
        nrtCreatedNodeIDs.erase(message.getArgAsInt(0));
    }else if(address == "/g_free" && message.getNumArgs() > 0){
        nrtCreatedNodeIDs.erase(message.getArgAsInt(0));
    }else if(address == "/g_freeAll"){
        nrtCreatedNodeIDs.clear();
    }
    return true;
}

void ofxSCServer::captureNRTMessage(const ofxOscMessage& message){
    if(nrtCaptureSuspended) return;
    NRTEvent event;
    event.time = getNRTEventTime();
    if(!appendNRTMessage(event.bundle, message)) return;
    nrtEvents.push_back(std::move(event));
}

void ofxSCServer::captureNRTBundle(const ofxOscBundle& bundle){
    if(nrtCaptureSuspended) return;
    if(bundle.getMessageCount() == 0 && bundle.getBundleCount() == 0) return;
    NRTEvent event;
    event.time = getNRTEventTime();
    appendNRTBundleContents(event.bundle, bundle);
    if(event.bundle.getMessageCount() > 0 || event.bundle.getBundleCount() > 0){
        nrtEvents.push_back(std::move(event));
    }
}

bool ofxSCServer::appendNRTMessage(ofxOscBundle& destination, const ofxOscMessage& message){
    if(!shouldCaptureNRTAddress(message.getAddress()) || !shouldCaptureNRTMessage(message)) return false;
    destination.addMessage(message);
    return true;
}

void ofxSCServer::appendNRTBundleContents(ofxOscBundle& destination, const ofxOscBundle& source){
    for(std::size_t i = 0; i < source.getMessageCount(); i++){
        appendNRTMessage(destination, source.getMessageAt(i));
    }
    for(std::size_t i = 0; i < source.getBundleCount(); i++){
        ofxOscBundle nested;
        appendNRTBundleContents(nested, source.getBundleAt(i));
        if(nested.getMessageCount() > 0 || nested.getBundleCount() > 0){
            destination.addBundle(nested);
        }
    }
}

int ofxSCServer::replayBuffersForNRT(){
    int unrecoverable = 0;
    for(std::size_t index = 0; index < buffers.size(); index++){
        ofxSCBuffer* buffer = buffers[index];
        if(buffer == nullptr) continue;

        if(!buffer->path.empty()){
            ofxOscMessage message;
            if(buffer->readChannels.empty()){
                message.setAddress("/b_allocRead");
                message.addIntArg((int)index);
                message.addStringArg(buffer->path);
            }else{
                // Mirror readChannel() exactly, or the buffer comes back with
                // every channel of the file instead of the chosen ones.
                message.setAddress("/b_allocReadChannel");
                message.addIntArg((int)index);
                message.addStringArg(buffer->path);
                message.addIntArg(0);
                message.addIntArg(0);
                for(const int channel : buffer->readChannels) message.addIntArg(channel);
            }
            sendMsg(message);
            continue;
        }

        // No path: the contents were recorded or generated into the server and
        // exist nowhere else, so only the shape can be restored. Allocating it
        // anyway keeps the buffer number valid and the render silent-but-sane
        // rather than reading whatever a missing buffer yields.
        if(buffer->frames > 0){
            ofxOscMessage message;
            message.setAddress("/b_alloc");
            message.addIntArg((int)index);
            message.addIntArg(buffer->frames);
            message.addIntArg(std::max(1, buffer->channels));
            sendMsg(message);
        }
        unrecoverable++;
        ofLogWarning("ofxSCServer")
            << "NRT capture: buffer " << index << " has no file to reload from ("
            << buffer->frames << " frames, " << buffer->channels
            << " ch); it will be empty in the render";
    }
    return unrecoverable;
}

int ofxSCServer::findNRTNodeID(const std::string& defName) const{
    int found = -1;
    for(const auto& event : nrtEvents){
        const ofxOscBundle& bundle = event.bundle;
        for(std::size_t i = 0; i < bundle.getMessageCount(); i++){
            const ofxOscMessage& message = bundle.getMessageAt(i);
            if(message.getAddress() != "/s_new") continue;
            if(message.getNumArgs() < 2) continue;
            if(message.getArgType(0) != OFXOSC_TYPE_STRING) continue;
            if(message.getArgAsString(0) != defName) continue;
            if(message.getArgType(1) != OFXOSC_TYPE_INT32) continue;
            found = message.getArgAsInt32(1);
        }
    }
    return found;
}

namespace {
// scsynth crashes on a synth that is paused twice before it has ever run and
// then resumed: the second /n_run 0 takes it for a synth that has run, so its
// UGens are never constructed, and /n_run 1 then calls their empty calc
// functions (a segfault in Graph_Calc, part-way through the render). A live
// server rarely sees it -- a block is computed between the messages -- but in
// a score everything a frame sends lands on one timetag. A pause that repeats
// one already in the score changes nothing, so the score goes without it.
// A resume is always kept: a synth can pause itself (PauseSelf, Pause), which
// no message here shows, so "already running" is only a guess -- dropping the
// /n_run 1 that wakes it (SampleBox pads, sleeping Box voices) left it asleep
// for the rest of the render. A repeated /n_run 1 is a no-op in scsynth.
class NRTRunStateFilter {
public:
    // The bundle with its redundant /n_run pairs left out. False: nothing is left of it.
    bool filter(const ofxOscBundle& source, ofxOscBundle& destination){
        bool any = false;
        for(int i = 0; i < source.getMessageCount(); i++){
            ofxOscMessage message;
            if(!filter(source.getMessageAt(i), message)) continue;
            destination.addMessage(message);
            any = true;
        }
        for(int i = 0; i < source.getBundleCount(); i++){
            ofxOscBundle nested;
            if(!filter(source.getBundleAt(i), nested)) continue;
            destination.addBundle(nested);
            any = true;
        }
        return any;
    }

private:
    std::unordered_map<int, int> running;   // node id -> 1 running, 0 paused

    static bool intArg(const ofxOscMessage& message, int index, int& value){
        if(index >= (int)message.getNumArgs()) return false;
        switch(message.getArgType(index)){
            case OFXOSC_TYPE_INT32: value = message.getArgAsInt32(index); return true;
            case OFXOSC_TYPE_INT64: value = (int)message.getArgAsInt64(index); return true;
            case OFXOSC_TYPE_FLOAT: value = (int)message.getArgAsFloat(index); return true;
            default: return false;
        }
    }

    bool filter(const ofxOscMessage& source, ofxOscMessage& destination){
        const std::string address = source.getAddress();
        int id = 0;
        if(address == "/s_new"){
            if(intArg(source, 1, id)) running[id] = 1;
        }else if(address == "/g_new" || address == "/p_new"){
            for(int i = 0; intArg(source, i, id); i += 3) running[id] = 1;   // id, add action, target
        }else if(address == "/n_free"){
            for(int i = 0; intArg(source, i, id); i++) running.erase(id);
        }else if(address == "/n_run"){
            const int count = (int)source.getNumArgs();
            std::vector<std::pair<int, int>> kept;
            bool understood = count > 0 && count % 2 == 0;
            for(int i = 0; understood && i < count; i += 2){
                int flag = 0;
                if(!intArg(source, i, id) || !intArg(source, i + 1, flag)){ understood = false; break; }
                flag = flag != 0 ? 1 : 0;
                const auto known = running.find(id);
                if(flag == 0 && known != running.end() && known->second == 0) continue;
                kept.push_back({id, flag});
            }
            if(understood){
                if(kept.empty()) return false;
                for(const auto& pair : kept) running[pair.first] = pair.second;
                if((int)kept.size() * 2 != count){
                    destination.setAddress(address);
                    for(const auto& pair : kept){
                        destination.addIntArg(pair.first);
                        destination.addIntArg(pair.second);
                    }
                    return true;
                }
            }
        }
        destination = source;
        return true;
    }
};
}

void ofxSCServer::forEachNRTMessage(const std::function<void(double, const ofxOscMessage&)>& visit) const{
    std::function<void(double, const ofxOscBundle&)> walk = [&](double time, const ofxOscBundle& bundle){
        for(int i = 0; i < bundle.getMessageCount(); i++) visit(time, bundle.getMessageAt(i));
        for(int i = 0; i < bundle.getBundleCount(); i++) walk(time, bundle.getBundleAt(i));
    };
    for(const auto& event : nrtEvents) walk(event.time, event.bundle);
}

bool ofxSCServer::writeNRTScore(const std::string& path, double endTime,
                               const std::vector<ofxOscMessage>& appendAtZero,
                               double blockSeconds) const{
    // Sort pointers, never NRTEvent values. ofxOscBundle::copy() appends to
    // the destination instead of replacing it, and because the class declares
    // a copy constructor it gets no move assignment -- so every "move" a sort
    // performs is really an append onto an already-populated bundle, and each
    // merge pass doubles the messages in the score.
    std::vector<const NRTEvent*> events;
    events.reserve(nrtEvents.size());
    for(const auto& event : nrtEvents) events.push_back(&event);
    std::stable_sort(events.begin(), events.end(), [](const NRTEvent* a, const NRTEvent* b){
        return a->time < b->time;
    });

    double finish = endTime >= 0.0 ? endTime : nrtEndTime;
    if(finish < 0.0){
        finish = 0.0;
        for(const auto* event : events) finish = std::max(finish, event->time);
        finish += 0.1;
    }
    finish = std::max(0.0, finish);

    std::ofstream file(path, std::ios::binary | std::ios::trunc);
    if(!file.is_open()) return false;

    auto writePacket = [&file](const std::vector<char>& packet){
        const uint32_t size = static_cast<uint32_t>(packet.size());
        const char prefix[4] = {
            static_cast<char>((size >> 24) & 0xff),
            static_cast<char>((size >> 16) & 0xff),
            static_cast<char>((size >> 8) & 0xff),
            static_cast<char>(size & 0xff)
        };
        file.write(prefix, sizeof(prefix));
        file.write(packet.data(), static_cast<std::streamsize>(packet.size()));
    };

    // NRT score timetags are seconds from zero, encoded as the fractional
    // 32.32 OSC timetag representation (unlike realtime NTP wall-clock tags).
    auto scoreTimeTag = [](double seconds){
        if(seconds <= 0.0) return static_cast<uint64_t>(0);
        const uint64_t whole = static_cast<uint64_t>(std::floor(seconds));
        const double fractional = seconds - std::floor(seconds);
        const uint64_t fraction = static_cast<uint64_t>(fractional * 4294967296.0);
        return (whole << 32) | std::min<uint64_t>(fraction, 0xffffffffULL);
    };

    bool extrasWritten = appendAtZero.empty();
    auto writeExtras = [&](){
        if(extrasWritten) return;
        extrasWritten = true;
        ofxOscBundle extras;
        for(const auto& message : appendAtZero) extras.addMessage(message);
        writePacket(osc.serializeScoreBundle(extras, scoreTimeTag(0.0)));
    };

    NRTRunStateFilter runStates;
    for(const auto* event : events){
        // The extras belong after everything already at time zero, so they win
        // over the values the capture recorded there.
        if(event->time > 0.0) writeExtras();
        ofxOscBundle filtered;
        if(!runStates.filter(event->bundle, filtered)) continue;
        writePacket(osc.serializeScoreBundle(filtered, scoreTimeTag(event->time)));
    }
    writeExtras();

    // Keep the final audio block at the requested duration. scsynth does not
    // reliably terminate an NRT process just because the score file reached
    // EOF, so the score must explicitly quit after that block has rendered.
    ofxOscBundle endBundle;
    ofxOscMessage endMessage;
    endMessage.setAddress("/c_set");
    endMessage.addIntArg(0);
    endMessage.addFloatArg(0.0f);
    endBundle.addMessage(endMessage);
    writePacket(osc.serializeScoreBundle(endBundle, scoreTimeTag(finish)));

    // Free every node before quitting: scsynth 3.14 unloads its plugins
    // before it deletes the nodes still alive, so a synth left at the end
    // runs its UGens' destructors in unloaded code and the process ends with
    // a segmentation fault -- after writing the file, but with an exit status
    // the caller reads as a failed render.
    // scsynth performs a bundle before it computes the block the bundle falls
    // in, so freeing at `finish` would silence that block (up to a block of
    // wanted audio). The free and the quit go at the start of the next block:
    // the file is one silent block longer than `finish` asks for.
    if(blockSeconds <= 0.0) blockSeconds = 4096.0 / 44100.0;   // unknown: longer than any block
    const double freeTime = (std::floor(finish / blockSeconds + 1e-9) + 1.0) * blockSeconds;
    ofxOscBundle quitBundle;
    ofxOscMessage freeMessage;
    freeMessage.setAddress("/g_freeAll");
    freeMessage.addIntArg(0);
    quitBundle.addMessage(freeMessage);
    ofxOscMessage quitMessage;
    quitMessage.setAddress("/quit");
    quitBundle.addMessage(quitMessage);
    writePacket(osc.serializeScoreBundle(quitBundle, scoreTimeTag(freeTime)));
    return file.good();
}

void ofxSCServer::addNodeListener(ofxSCNode* node){
    nodeFeedbackFunctions[node] = [node](ofxOscMessage &msg){
        if(node != nullptr && node->nodeID == msg.getArgAsInt(0))
            node->feedbackListener(msg);
    };
    if(!nodeIndexDirty && node != nullptr){
        auto& entry = nodeIndex[node->nodeID];
        if(std::find(entry.begin(), entry.end(), node) == entry.end()) entry.push_back(node);
    }
}

void ofxSCServer::removeNodeListener(ofxSCNode *node){
    nodeFeedbackFunctions.erase(node);
    if(!nodeIndexDirty && node != nullptr && !unindexNode(node, node->nodeID)) nodeIndexDirty = true;
}

// Index upkeep is incremental: a full rebuild walks every wrapper (Box voice
// pools are hundreds) and grains change their id on every grain.
bool ofxSCServer::unindexNode(ofxSCNode* node, int id){
    auto found = nodeIndex.find(id);
    if(found == nodeIndex.end()) return false;
    auto& entry = found->second;
    auto it = std::find(entry.begin(), entry.end(), node);
    if(it == entry.end()) return false;
    entry.erase(it);
    if(entry.empty()) nodeIndex.erase(found);
    return true;
}

void ofxSCServer::reindexNode(ofxSCNode* node, int previousID){
    const auto stateLock = ofxSCServer::lockState();
    if(nodeIndexDirty || node == nullptr) return;
    if(previousID == node->nodeID) return;
    if(nodeFeedbackFunctions.count(node) == 0) return;
    if(!unindexNode(node, previousID)){ nodeIndexDirty = true; return; }
    nodeIndex[node->nodeID].push_back(node);
}

void ofxSCServer::dispatchNodeFeedback(ofxOscMessage& m){
    if(m.getNumArgs() == 0) return;
    const int id = m.getArgAsInt(0);

    if(nodeIndexDirty){
        // Built in nodeFeedbackFunctions order, the order nodes were offered
        // messages in before.
        nodeIndex.clear();
        for(auto &nff : nodeFeedbackFunctions){
            if(nff.first != nullptr) nodeIndex[nff.first->nodeID].push_back(nff.first);
        }
        nodeIndexDirty = false;
    }

    auto found = nodeIndex.find(id);
    if(found != nodeIndex.end() && found->second.size() == 1){
        // The usual case, one wrapper per id: no copy of the list. The
        // handler may unregister or renumber nodes, so nothing of the index
        // is touched after the call.
        ofxSCNode* node = found->second.front();
        if(nodeFeedbackFunctions.count(node) != 0 && node->nodeID == id) node->feedbackListener(m);
        return;
    }
    std::vector<ofxSCNode*> addressees;
    if(found != nodeIndex.end()){
        addressees = found->second;
    }else{
        // Safety net for a nodeID changed without invalidateNodeIndex(): the
        // old full scan. Normally reached only by messages for nodes that are
        // already gone (an /n_end after the object was deleted).
        for(auto &nff : nodeFeedbackFunctions){
            if(nff.first != nullptr && nff.first->nodeID == id) addressees.push_back(nff.first);
        }
        if(!addressees.empty()) nodeIndexDirty = true;
    }

    for(auto node : addressees){
        // A handler may unregister (delete) another node, or change its id.
        if(nodeFeedbackFunctions.count(node) == 0 || node->nodeID != id) continue;
        node->feedbackListener(m);
    }
}

ofxSCServer::ScopedTimetag::ScopedTimetag(uint64_t timetag) : previous(scopedTimetagValue){
    scopedTimetagValue = timetag;
}

ofxSCServer::ScopedTimetag::~ScopedTimetag(){
    scopedTimetagValue = previous;
}

ofxSCServer::ScopedNRTOffset::ScopedNRTOffset(double seconds) : previous(scopedNRTOffsetValue){
    scopedNRTOffsetValue = seconds;
}

ofxSCServer::ScopedNRTOffset::~ScopedNRTOffset(){
    scopedNRTOffsetValue = previous;
}

uint64_t ofxSCServer::getScopedTimetag(){
    return scopedTimetagValue;
}

uint64_t ofxSCServer::timetagNow(double offsetSeconds){
    const auto unixTime = std::chrono::system_clock::now().time_since_epoch();
    const int64_t nowUs = std::chrono::duration_cast<std::chrono::microseconds>(unixTime).count();
    return timetagFromUnixMicroseconds(nowUs + (int64_t)(offsetSeconds * 1000000.0));
}

uint64_t ofxSCServer::timetagForSteadyTimeUs(uint64_t steadyTimeUs){
    // steady_clock is monotonic but has an arbitrary epoch, so it is converted
    // through the offset between the two clocks, sampled now. Both clocks are
    // read back to back, which keeps the conversion error far below the
    // resolution that matters here.
    const int64_t steadyNowUs = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
    const int64_t systemNowUs = std::chrono::duration_cast<std::chrono::microseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    return timetagFromUnixMicroseconds(systemNowUs + ((int64_t)steadyTimeUs - steadyNowUs));
}

uint64_t ofxSCServer::applyLatencyToTimetag(uint64_t timetag) const {
    if(!b_latency || timetag <= 1) return timetag;
    // Fixed-point seconds: the whole part is seconds, the fraction 2^-32 s.
    const double offset = (double)latency;
    const uint64_t offsetFixed = (uint64_t)(offset * 4294967296.0);
    return timetag + offsetFixed;
}

void ofxSCServer::sendMsgAt(ofxOscMessage& m, uint64_t timetag){
    const auto stateLock = ofxSCServer::lockState();
    if(nrtCapturing && timetag > 1){
        captureNRTMessage(m);
        if(nrtCaptureOnly) return;
    }
    if(timetag <= 1){
        sendMsg(m);
        return;
    }
    if(waitToSend){
        // The graph is still being built; ordering matters more than timing.
        toSendBundle.addMessage(m);
        return;
    }
    if(coalescesHere()) flushCoalesced();
    osc.sendMessage(m, true, settleTimetag(applyLatencyToTimetag(timetag)));
}

void ofxSCServer::sendBundleAt(ofxOscBundle& b, uint64_t timetag){
    const auto stateLock = ofxSCServer::lockState();
    if(nrtCapturing && timetag > 1){
        captureNRTBundle(b);
        if(nrtCaptureOnly) return;
    }
    if(timetag <= 1){
        sendBundle(b);
        return;
    }
    if(waitToSend){
        for(int i = 0; i < b.getMessageCount(); i++) toSendBundle.addMessage(b.getMessageAt(i));
        return;
    }
    const uint64_t when = settleTimetag(applyLatencyToTimetag(timetag));
    if(coalescesHere()) flushCoalesced();
    if(when <= 1) osc.sendBundle(b, 1);
    else osc.sendTimedBundle(b, when);
}

uint64_t ofxSCServer::settleTimetag(uint64_t timetag) const {
    if(timetag <= 1 || minimumLeadSeconds <= 0.0) return timetag;
    // Every message for one instant goes the same way: the first decides
    if(timetag == settledIn) return settledOut;
    settledIn = timetag;
    settledOut = timetag < timetagNow(minimumLeadSeconds) ? 1 : timetag;
    return settledOut;
}

uint64_t ofxSCServer::getNowTimetag(float latency){
    const auto unixTime = std::chrono::system_clock::now().time_since_epoch();
    const int64_t nowUs = std::chrono::duration_cast<std::chrono::microseconds>(unixTime).count();
    return timetagFromUnixMicroseconds(nowUs + (int64_t)((double)latency * 1000000.0));
}
