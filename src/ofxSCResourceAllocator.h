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

#include <map>
#include <vector>

class ofxSCResource
{

public:
	
	ofxSCResource(int address, int size)
	{
		this->address = address;
		this->size = size;
		this->next = NULL;
	}
	
	int address;
	int size;
	
	// pointer to next resource in free list
	ofxSCResource *next;	
};

class ofxSCResourceAllocator
{
public:
	ofxSCResourceAllocator(int capacity);
	~ofxSCResourceAllocator();
	
	int alloc (int resource_size);
	void free (int address);
	void reset(int startPos = 0);

	// Per range size: how many ranges were ever carved out of the pool at that
	// size, and how many of those are back on its free list. A freed range is
	// only handed out again to a request of the same size, so the sizes show
	// where a pool that ran out went.
	struct Usage { int ranges = 0; int free = 0; };
	std::map <int, Usage> usage() const;

	// How many requests of this size alloc() can still serve: the ranges on
	// that size's free list, plus what fits in the part never carved out.
	int available (int resource_size) const;

	// Whether alloc(1) could hand this address out now: it was freed as a
	// range of one, or it lies in the part never carved out.
	bool isFree (int address) const;

	// Take this exact address as a range of one. False when it is in use.
	// Addresses skipped on the way go to the free list: none is lost.
	bool allocAt (int address);

	// The lowest address that is free in every one of these pools, or -1.
	// With it one number can name the same thing in several pools: a sample
	// loaded on every server under one buffer number.
	static int commonFree (const std::vector <const ofxSCResourceAllocator *> &pools);

	int capacity;
	int pos;
	std::vector <ofxSCResource *> resources;
	std::vector <ofxSCResource *> free_lists;
};
