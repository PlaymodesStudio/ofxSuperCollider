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

#include "ofxSCResourceAllocator.h"
#include <algorithm>

ofxSCResourceAllocator::ofxSCResourceAllocator(int capacity)
{
	this->capacity = capacity;
	this->pos = 0;
	
	this->resources.resize(capacity);
	for (int i = 0; i < capacity; i++)
		this->resources[i] = NULL;
						
	this->free_lists.resize(65536);
	for (int i = 0; i < 65536; i++)
		this->free_lists[i] = NULL;
}

ofxSCResourceAllocator::~ofxSCResourceAllocator()
{
	reset();
}


int ofxSCResourceAllocator::alloc (int resource_size)
{
	ofxSCResource *res = free_lists[resource_size];
	
	// Resource of this size has previously been freed.
	if (res != NULL)
	{
		free_lists[resource_size] = res->next;
		return res->address;
	}
	
	// Not got previously freed resource but some have yet to be allocated.
	if ((pos + resource_size) <= capacity)
	{
		int address;
		resources[pos] = new ofxSCResource(pos, resource_size);
		address = pos;
		pos += resource_size;
		return address;
	}
	
	return -1;
}

void ofxSCResourceAllocator::free (int address)
{
	ofxSCResource *res = resources[address];
	
	if (res != NULL)
	{
		res->next = free_lists[res->size];
		free_lists[res->size] = res;
		// should we set resources[address] = null?
	}
}

std::map <int, ofxSCResourceAllocator::Usage> ofxSCResourceAllocator::usage() const
{
	std::map <int, Usage> result;
	for (const ofxSCResource *res : resources)
	{
		if (res != NULL) result[res->size].ranges++;
	}
	for (auto &entry : result)
	{
		if (entry.first < 0 || entry.first >= (int)free_lists.size()) continue;
		// Never more free than carved out: a list a double free made circular ends here.
		const ofxSCResource *res = free_lists[entry.first];
		while (res != NULL && entry.second.free < entry.second.ranges)
		{
			entry.second.free++;
			res = res->next;
		}
	}
	return result;
}

int ofxSCResourceAllocator::available (int resource_size) const
{
	if (resource_size <= 0 || resource_size >= (int)free_lists.size()) return 0;
	const int limit = capacity / resource_size; // No more ranges of this size than fit: ends a circular list.
	int count = 0;
	for (const ofxSCResource *res = free_lists[resource_size]; res != NULL && count < limit; res = res->next) count++;
	return count + std::max(0, capacity - pos) / resource_size;
}

void ofxSCResourceAllocator::reset(int startPos)
{
	for (auto &res : resources)
	{
		delete res;
		res = NULL;
	}

	for (auto &freeList : free_lists)
	{
		freeList = NULL;
	}

	pos = startPos;
}
