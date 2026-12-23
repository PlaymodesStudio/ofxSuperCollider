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

#pragma once

#include "ofxSuperCollider.h"
#include "ofxSCServer.h"

class ofxSCBuffer
{
	
public:
	// wantedIndex >= 0 takes that exact buffer number (see commonFreeIndex);
	// the buffer owns nothing (index -1) when the number is in use.
	ofxSCBuffer(int frames = 0, int channels = 0, ofxSCServer *server = ofxSCServer::local(), int wantedIndex = -1);

	// Each server hands out its own buffer numbers, and they drift apart as
	// soon as something allocates on one server only. A number that travels
	// on a cable has to be right on whichever server the synth plays, so a
	// buffer kept on several servers takes one number that is free on all.
	// The lowest such number, or -1.
	static int commonFreeIndex(const std::vector<ofxSCServer*> &servers);

	// One buffer per server, in the same order, all with the same number.
	// Empty when the list is, or when no number is free on every server.
	static std::vector<ofxSCBuffer*> onEveryServer(int frames, int channels, const std::vector<ofxSCServer*> &servers);
	
	void read(std::string path);
    void readChannel(std::string path, std::vector<int> channelsToRead);
	void query();
	void alloc();
	
//	void write(...);
//	void close();
	
	void free();
	
//	set, setn, get, getn, zero...
	
	static int id_base;
	
	ofxSCServer *server;

    uint32_t generation = 0;   // the server's allocation generation (see ofxSCServer)
	int index;
	int frames;
	int channels;
	float sampleRate;
	bool ready;
	
	std::string path;
	// Set only by readChannel(); empty means the whole file was read. Kept so
	// the buffer can be recreated later (an NRT render starts a fresh scsynth
	// whose buffer table is empty) with the same channel count it has now.
	std::vector<int> readChannels;
	
};
