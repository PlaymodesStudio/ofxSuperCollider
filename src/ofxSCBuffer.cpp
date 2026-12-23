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

#include "ofxSCBuffer.h"


ofxSCBuffer::ofxSCBuffer(int frames, int channels, ofxSCServer *server, int wantedIndex)
{
	this->server     = server;
	this->frames     = frames;
	this->channels   = channels;
	this->generation = server != nullptr ? server->getAllocationGeneration() : 0;
	
	if(wantedIndex < 0)
		index = server->allocatorBuffer->alloc(1);
	else
		index = server->allocatorBuffer->allocAt(wantedIndex) ? wantedIndex : -1;
	
	// alloc returns -1 when the buffer pool is exhausted: own nothing then
	if(index >= 0 && index < (int)server->buffers.size())
		server->buffers[index] = this;
	else
	{
		if(wantedIndex < 0) ofLogError("ofxSCBuffer") << "no free buffer (" << server->buffers.size() << " in the pool)";
		else ofLogError("ofxSCBuffer") << "buffer " << wantedIndex << " is in use";
		index = -1;
	}
	ready = false;
}

int ofxSCBuffer::commonFreeIndex(const std::vector<ofxSCServer*> &servers)
{
	std::vector<const ofxSCResourceAllocator*> pools;
	for(ofxSCServer *server : servers)
	{
		if(server == nullptr || server->allocatorBuffer == nullptr) return -1;
		pools.push_back(server->allocatorBuffer);
	}
	return ofxSCResourceAllocator::commonFree(pools);
}

std::vector<ofxSCBuffer*> ofxSCBuffer::onEveryServer(int frames, int channels, const std::vector<ofxSCServer*> &servers)
{
	std::vector<ofxSCBuffer*> result;
	if(servers.empty()) return result;
	const int number = commonFreeIndex(servers);
	if(number < 0)
	{
		ofLogError("ofxSCBuffer") << "no buffer number is free on all " << servers.size() << " servers";
		return result;
	}
	for(ofxSCServer *server : servers) result.push_back(new ofxSCBuffer(frames, channels, server, number));
	return result;
}

void ofxSCBuffer::read(std::string path)
{
	// XXX do we need to strncpy this?
	// i think so.
	this->path.assign(path);
	this->readChannels.clear();
	
	ofxOscMessage m;
	m.setAddress("/b_allocRead");
	m.addIntArg(index);
	m.addStringArg(path);
	
	// would be nice to also send a b_query at this point, but
	// ofxOsc does not have support for byte array args
	
	server->sendMsg(m);
}

void ofxSCBuffer::readChannel(std::string path, std::vector<int> channelsToRead)
{
    // XXX do we need to strncpy this?
    // i think so.
    this->path.assign(path);
    this->readChannels = channelsToRead;
    
    ofxOscMessage m;
    m.setAddress("/b_allocReadChannel");
    m.addIntArg(index);
    m.addStringArg(path);
    m.addIntArg(0);
    m.addIntArg(0);
    for(auto &c : channelsToRead) m.addIntArg(c);
    
    // would be nice to also send a b_query at this point, but
    // ofxOsc does not have support for byte array args
    
    server->sendMsg(m);
}

void ofxSCBuffer::query()
{
	ofxOscMessage m;	
	m.setAddress("/b_query");
	m.addIntArg(index);
	server->sendMsg(m);
}

void ofxSCBuffer::alloc()
{
	ofxOscMessage m;	
	m.setAddress("/b_alloc");
	m.addIntArg(index);
	m.addIntArg(frames);
	m.addIntArg(channels);	
	server->sendMsg(m);
}

void ofxSCBuffer::free()
{
	if(index < 0) return;
	// From before a server reboot: the number is somebody else's now
	if(server == nullptr || generation != server->getAllocationGeneration()){ index = -1; return; }
	ofxOscMessage m;	
	m.setAddress("/b_free");
	m.addIntArg(index);
	server->sendMsg(m);
    
    server->buffers[index] = NULL;
	server->allocatorBuffer->free(index);
	index = -1;
}
