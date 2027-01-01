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


/// TODO: Poder afegir un missatge de /sync Que faci pausar els missatges osc fins que s'hagi rebut
/// el /sync corresponent de supercollider, per a no enviar missatges de control abans que s'hagi executat tot el graph per exmeple

#pragma once

#include <vector>
#include <algorithm>
#include <cstdint>
#include <functional>
#include <string>
#include <unordered_set>
#include <unordered_map>
#include <deque>
#include <thread>
#include <mutex>

#include "ofxOsc.h"
#include "ofxOscSenderReceiver.h"
#include "ofxSCResourceAllocator.h"

class ofxSCBuffer;
class ofxSCBus;
class ofxSCNode;


class ofxSCServer
{
public:	
	ofxSCServer(std::string hostname = "localhost", unsigned int port = 57110, unsigned int receivePort = 57130, unsigned int numInputs = 32, unsigned int numOutputs = 32, unsigned int numAudioBusses = 65536, unsigned int numControlBusses = 65536, unsigned int numBuffers = 65536);
	~ofxSCServer();

	static ofxSCServer     *local();
	
	void process();
	void _process(ofEventArgs &e);

    // --- Control bus reads ----------------------------------------------------
    // ofxSCBus::requestValues() used to send its own /c_get, so a patch polling
    // N buses sent N packets per frame and got N replies back. Requests are now
    // queued and sent together as one /c_getn (or a few, for very large reads),
    // and the /c_setn reply is spread over every bus it covers.
    // Flushed when the server processes (after the app's update, where the
    // nodes poll), again after the app's draw, and on demand.
    void requestControlValues(int index, int channels);
    void flushControlRequests();
    // Which bus owns each control channel, so a reply covering several buses
    // reaches all of them. Maintained by ofxSCBus.
    void setControlBusOwner(int index, int channels, ofxSCBus* owner);
    // Only the channels still owned by `from` change hands, so a bus freed
    // late (after the allocator was reset and its range reused) leaves the new
    // owner alone.
    void reassignControlBusOwner(int index, int channels, ofxSCBus* from, ofxSCBus* to);
	void notify();
    void sendInitializationSyncMessage();
	void resetAllocators();
    // Bumped by resetAllocators() (a server reboot). A bus or buffer created
    // under an older generation owns nothing in the current allocator: its
    // range has been handed out again, so freeing it would free somebody
    // else's. ofxSCBus / ofxSCBuffer compare it in free().
    uint32_t getAllocationGeneration() const { return allocationGeneration; }
    // The boot handshake was started but never completed (the process died
    // while loading its definitions): forget it, so the next pristine
    // /status.reply counts as a boot again. serverManager calls this when it
    // stops or restarts scsynth. A relaunched process is also recognised by
    // its state: a pristine status long after we created group 1.
    void resetBootState(){ initializing = false; initSyncPending = false; }
	
	void sendMsg(ofxOscMessage& message);
    void sendBundle(ofxOscBundle& bundle);

    // --- Timestamped sending ------------------------------------------------
    // scsynth executes an OSC bundle at the instant carried by its NTP
    // timetag, sample-accurately, instead of at the top of the control block
    // in which it happens to arrive. That is the only way a musical event can
    // be precise while the sender runs at frame rate.
    void sendMsgAt(ofxOscMessage& message, uint64_t timetag);
    void sendBundleAt(ofxOscBundle& bundle, uint64_t timetag);
    // Builds a timetag from a std::chrono::steady_clock instant in
    // microseconds, the domain a host's transport clock normally works in.
    static uint64_t timetagForSteadyTimeUs(uint64_t steadyTimeUs);
    // Now, optionally offset by a number of seconds. Microsecond resolution.
    static uint64_t timetagNow(double offsetSeconds = 0.0);

    // SuperCollider non-realtime score capture. Existing nodes continue to
    // use sendMsg()/sendBundle(); the server records those OSC commands.
    void beginNRTCapture(bool captureOnly = true);
    void endNRTCapture(double endTime = -1.0);
    void clearNRTScore();
    void setNRTTime(double seconds);
    void setNRTTimeProvider(std::function<double()> provider);
    void setNRTTimeProviderEnabled(bool enabled);
    // While the provider stamps events, none lands before this score time
    // (back-dated anchors included): the graph written at zero must have run
    // a block before a control change can reach it. Reset by begin/endNRTCapture.
    void setNRTTimeFloor(double seconds){ nrtTimeFloor = seconds > 0.0 ? seconds : 0.0; }
    // What goes to the server, the score being captured and the arguments kept
    // in the nodes are written by two threads: the main one, and the audio one
    // through Phasors at Audio Rate. Unguarded, a synth rebuilt or a capture
    // started while they ran corrupted the heap. One lock for all servers, held
    // for short stretches; recursive, since these calls nest.
    static std::unique_lock<std::recursive_mutex> lockState(){
        static std::recursive_mutex mutex;
        return std::unique_lock<std::recursive_mutex>(mutex);
    }

    bool isNRTCapturing() const { return nrtCapturing; }
    // Choose whether captured OSC is also sent to the realtime server. This
    // can be changed without restarting/clearing the capture so setup commands
    // that only belong to a fresh NRT server (notably buffer allocations) can
    // be recorded without disturbing buffers already used by the live graph.
    void setNRTCaptureOnly(bool captureOnly){ nrtCaptureOnly = captureOnly; }
    bool isNRTCaptureOnly() const { return nrtCaptureOnly; }
    // A /sync round trip: the server answers only once every asynchronous
    // command issued before it has finished. Loading the SynthDef tree is the
    // slow one -- seconds, not milliseconds -- and anything that waits for it
    // has to wait for this, not for a guess.
    void requestNRTSync();
    // Counted, not a flag: several loads can be in flight at once, and each
    // /synced answers only the commands sent before its own /sync. A flag
    // cleared by the first reply said "loaded" while later ones still were not.
    bool isNRTSyncPending() const { return nrtSyncOutstanding > 0; }
    // Sends /sync with a fresh id and returns it. The matching /synced
    // arrives through newFeedbackMessage once every asynchronous command sent
    // before it (plugin /cmd loads included) has completed.
    int requestSync();

    // Pauses recording into the score without ending the capture or stopping
    // anything being sent. Used while a capture is armed but not yet rolling:
    // the graph's state is already in the score at time zero, and every frame
    // that passes before the transport starts would otherwise pile more
    // messages onto that same timestamp.
    void setNRTCaptureSuspended(bool suspended){ nrtCaptureSuspended = suspended; }
    bool isNRTCaptureSuspended() const { return nrtCaptureSuspended; }

    // While a capture is armed but not yet rolling, only state belongs in the
    // score. Anything that happens during that window happened *before* the
    // recording started -- a note played while waiting would otherwise be
    // frozen at score time zero and sound again at the top of the render.
    void setNRTEventsSuppressed(bool suppressed){ nrtEventsSuppressed = suppressed; }
    bool areNRTEventsSuppressed() const { return nrtEventsSuppressed; }
    std::size_t getNRTEventCount() const { return nrtEvents.size(); }
    double getNRTTime() const { return nrtTime; }
    // Re-issues the load command for every buffer the server currently holds.
    // An NRT render is a fresh scsynth with an empty buffer table, and a
    // sample is normally read once when a preset loads -- long before a
    // capture starts -- so the capture never sees that command and the score
    // has no way to recreate it. The synth is then created pointing at a
    // buffer number that holds nothing, and scsynth renders silence while
    // logging only "Buffer UGen: no buffer data". Call this while capturing
    // and before the graph is rebuilt, so the loads land at score time zero
    // ahead of every /s_new. Returns the number of buffers that could not be
    // recreated because their contents came from somewhere other than a file.
    int replayBuffersForNRT();

    // Node id the captured score itself gives to the last synth created from
    // `defName`. The live server keeps allocating node ids after a capture, so
    // the id a node object reports now is not the id that exists inside the
    // score; editing a score has to use the score's own ids. Returns -1 when
    // the score creates no such synth.
    int findNRTNodeID(const std::string& defName) const;
    // appendAtZero is written as one extra packet at score time zero, after
    // everything else already there. Used to render a variant of the same
    // capture -- pointing the file-writing synth at a different bus yields a
    // stem without re-capturing anything.
    // blockSeconds: one scsynth block of the render (block size / sample
    // rate). The score frees every node and quits at the first block boundary
    // after endTime (see the .cpp); 0 = unknown, a safe 93 ms is used.
    // Every message captured for the score so far, with its time (nested
    // bundles included), in capture order. Read-only.
    void forEachNRTMessage(const std::function<void(double, const ofxOscMessage&)>& visit) const;
    bool writeNRTScore(const std::string& path, double endTime = -1.0,
                       const std::vector<ofxOscMessage>& appendAtZero = {},
                       double blockSeconds = 0.0) const;

    // Every sendMsg()/sendBundle() made on this thread while a scope is alive
    // carries this timetag. It lets existing "set this parameter on the
    // synths" code be reused verbatim for a value that must land at a precise
    // instant, instead of duplicating it into a scheduling-specific path.
    class ScopedTimetag {
    public:
        explicit ScopedTimetag(uint64_t timetag);
        ~ScopedTimetag();
        ScopedTimetag(const ScopedTimetag&) = delete;
        ScopedTimetag& operator=(const ScopedTimetag&) = delete;
    private:
        uint64_t previous;
    };
    // 0 when no scope is active.
    static uint64_t getScopedTimetag();

    // The NRT score's counterpart: while a scope is alive, messages captured on
    // this thread are stamped this many seconds after (or before) the capture
    // clock's current time. A message timetagged for a precise instant (a
    // transport anchor sent ahead of a loop restart) then lands at that instant
    // in the score too, instead of on the frame that sent it.
    class ScopedNRTOffset {
    public:
        explicit ScopedNRTOffset(double seconds);
        ~ScopedNRTOffset();
        ScopedNRTOffset(const ScopedNRTOffset&) = delete;
        ScopedNRTOffset& operator=(const ScopedNRTOffset&) = delete;
    private:
        double previous;
    };

    
    void setWaitToSend(bool b);
    bool getWaitToSend();
    void sendStoredBundle();

    // Coalescing: the timed messages this thread sends (latency on) between
    // beginCoalescing() and endCoalescing() go out packed in flat timed
    // bundles of a few KB, in order, instead of one bundle each. scsynth keeps
    // about 2048 timetagged bundles pending and silently drops the rest, so a
    // burst of thousands (a graph rebuild of a big patch) lost messages: node
    // moves, bus wiring. Anything sent another way from this thread first
    // flushes what is packed. Other threads send as before. Nests.
    void beginCoalescing();
    void endCoalescing();
    
    void setLatency(float _latency){latency = _latency;};
    // Timetagged sends (a ScopedTimetag, sendMsgAt, sendBundleAt) whose
    // instant is closer than this go out untimed instead. scsynth's clock runs
    // ahead of the wall clock by its hardware buffer plus the device's output
    // latency, so a bundle stamped only a few milliseconds ahead is "late":
    // scsynth executes it on arrival anyway, and logs every one. An untimed
    // bundle is executed the same way, silently. The host sets this from the
    // server's buffer size and widens it when scsynth still reports lateness.
    void setMinimumLeadSeconds(double seconds){ minimumLeadSeconds = std::max(0.0, seconds); }
    double getMinimumLeadSeconds() const { return minimumLeadSeconds; }
    void setBLatency(bool b){b_latency = b;};
    float getLatency(){return latency;};
    bool getBLatency(){return b_latency;};

    // From the last /status.reply (sent every frame). CPU in percent;
    // getStatusAgeMs() tells a silent (dead or busy) server apart.
    float getAvgCPU() const { return avgCPU; }
    float getPeakCPU() const { return peakCPU; }
    int getNumUGens() const { return numUGens; }
    int getNumSynths() const { return numSynthsRunning; }
    uint64_t getStatusAgeMs() const;
	
	ofxSCResourceAllocator *allocatorBusAudio;
	ofxSCResourceAllocator *allocatorBusControl;
	ofxSCResourceAllocator *allocatorBuffer;
	ofxSCResourceAllocator *allocatorSynth;

	std::vector<ofxSCBuffer*> buffers;
    std::vector<ofxSCBus*> controlBusses;
    std::vector<ofxSCBus*> audioBusses;
    
    ofEvent<void> serverBootedEvent;
    ofEvent<void> serverInitializedEvent;
    ofEvent<ofxOscMessage> queryTreeReplyEvent;
    
    void addNodeListener(ofxSCNode* node);
    void removeNodeListener(ofxSCNode* node);
    // Call when a registered node's nodeID changes, so node feedback keeps
    // reaching it (see dispatchNodeFeedback).
    void invalidateNodeIndex(){ nodeIndexDirty = true; }
    // A registered node's id changed (from previousID): move it in the index.
    void reindexNode(ofxSCNode* node, int previousID);
    
    // Server replies not addressed to a node: /done, /fail and /synced for
    // ids requested through requestSync().
    ofEvent<ofxOscMessage> newFeedbackMessage;
    
protected:

	ofxOscSenderReceiver   osc;
    ofEventListener listener;
    ofEventListener earlyUpdateListener;
    ofEventListener lateDrawListener;
    void _receiveControlReplies(ofEventArgs &e);
    void _flushControlRequests(ofEventArgs &e);
    // Handles /c_set and /c_setn. Returns false for any other address.
    bool handleControlReply(ofxOscMessage& m);
    void writeControlValue(int index, float value);
    std::vector<ofxSCBus*> controlBusChannelOwners;
    std::vector<std::pair<int, int>> pendingControlRequests; // (index, channels)
    // Messages taken off the socket early, to reach the control replies among
    // them, and still waiting for process() so their order is kept.
    std::deque<ofxOscMessage> deferredMessages;
    std::map<ofxSCNode*, std::function<void(ofxOscMessage&)>> nodeFeedbackFunctions;
    double nextPendingCheck = 0.0;
    // Node feedback (/n_go, /n_end, /tr, SendReply...) used to be offered to
    // every registered node, each one reading the message's first argument to
    // see whether it was the addressee. The nodes are now indexed by nodeID,
    // rebuilt lazily whenever a node registers, unregisters or changes id.
    void dispatchNodeFeedback(ofxOscMessage& m);
    std::unordered_map<int, std::vector<ofxSCNode*>> nodeIndex;
    bool nodeIndexDirty = true;
    bool unindexNode(ofxSCNode* node, int id);
    uint64_t lastStatusRequestMs = 0;
    
    bool waitToSend;
    
    ofxOscBundle toSendBundle;

    int coalescingDepth = 0;
    std::thread::id coalescingThread;
    ofxOscBundle coalesced;
    size_t coalescedBytes = 0;
    uint64_t lastCoalescedTimetag = 0;
    bool coalescesHere() const;
    void flushCoalesced();
	
	static ofxSCServer *plocal;
	std::string hostname;
	unsigned int port;
	unsigned int numInputs;
	unsigned int numOutputs;
	unsigned int numAudioBusses;
	unsigned int numControlBusses;
	unsigned int numBuffers;
    
    float latency;
    bool b_latency;
    double minimumLeadSeconds = 0.0;
    mutable uint64_t settledIn = 0, settledOut = 0;   // the last instant decided, and how
    
    bool initializing;
    bool initSyncPending = false;          // /sync 1917 sent, its /synced not seen yet
    uint64_t initSyncSentMs = 0;           // when; re-sent while the server answers /status but not it
    uint64_t initStartedMs = 0;            // when the boot was detected (/g_new and the tree sent)
    uint32_t allocationGeneration = 0;

    float avgCPU = 0.0f, peakCPU = 0.0f;
    int numUGens = 0, numSynthsRunning = 0;
    uint64_t lastStatusMs = 0;              // 0: no reply yet

    struct NRTEvent {
        double time = 0.0;
        ofxOscBundle bundle;
    };

    bool nrtCapturing = false;
    bool nrtCaptureOnly = true;
    bool nrtCaptureSuspended = false;
    int nrtSyncOutstanding = 0;
    uint64_t nrtSyncLastRequestMs = 0;
    int nextSyncId = 0;
    bool nrtEventsSuppressed = false;
    bool nrtTimeProviderEnabled = false;
    double nrtTime = 0.0;
    // Earliest score time for an event stamped by the time provider (see setNRTTimeFloor).
    double nrtTimeFloor = 0.0;
    double nrtEndTime = -1.0;
    std::function<double()> nrtTimeProvider;
    std::vector<NRTEvent> nrtEvents;
    std::unordered_set<int> nrtCreatedNodeIDs;
    
private:
    double getNRTEventTime() const;
    void captureNRTMessage(const ofxOscMessage& message);
    void captureNRTBundle(const ofxOscBundle& bundle);
    bool appendNRTMessage(ofxOscBundle& destination, const ofxOscMessage& message);
    void appendNRTBundleContents(ofxOscBundle& destination, const ofxOscBundle& source);
    bool shouldCaptureNRTAddress(const std::string& address) const;
    bool shouldCaptureNRTMessage(const ofxOscMessage& message);
    bool isTransientNRTMessage(const ofxOscMessage& message) const;
    uint64_t getNowTimetag(float latency = 0);
    // Adds the server's own latency offset to an absolute timetag when
    // latency compensation is on, so scheduled and immediate messages keep
    // the same relative timing.
    uint64_t applyLatencyToTimetag(uint64_t timetag) const;
    // 1 (immediate) for an instant closer than the minimum lead, else the tag.
    uint64_t settleTimetag(uint64_t timetag) const;
};
