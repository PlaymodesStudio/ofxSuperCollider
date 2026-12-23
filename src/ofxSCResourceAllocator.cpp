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

bool ofxSCResourceAllocator::isFree (int address) const
{
	if (address < 0 || address >= capacity) return false;
	if (address >= pos) return true;
	const ofxSCResource *wanted = resources[address];
	if (wanted == NULL || wanted->size != 1) return false;
	int steps = 0; // No more ranges than fit: ends a list a double free made circular.
	for (const ofxSCResource *res = free_lists[1]; res != NULL && steps < capacity; res = res->next, steps++)
	{
		if (res == wanted) return true;
	}
	return false;
}

bool ofxSCResourceAllocator::allocAt (int address)
{
	if (address < 0 || address >= capacity) return false;

	if (address >= pos)
	{
		// Highest first, so that alloc(1) hands the lowest out first.
		for (int skipped = address - 1; skipped >= pos; skipped--)
		{
			ofxSCResource *res = new ofxSCResource(skipped, 1);
			resources[skipped] = res;
			res->next = free_lists[1];
			free_lists[1] = res;
		}
		resources[address] = new ofxSCResource(address, 1);
		pos = address + 1;
		return true;
	}

	ofxSCResource *wanted = resources[address];
	if (wanted == NULL || wanted->size != 1) return false;
	ofxSCResource **link = &free_lists[1];
	for (int steps = 0; *link != NULL && steps < capacity; link = &(*link)->next, steps++)
	{
		if (*link != wanted) continue;
		*link = wanted->next;
		wanted->next = NULL;
		return true;
	}
	return false;
}

int ofxSCResourceAllocator::commonFree (const std::vector <const ofxSCResourceAllocator *> &pools)
{
	if (pools.empty()) return -1;
	int limit = -1;
	for (const ofxSCResourceAllocator *pool : pools)
	{
		if (pool == NULL) return -1;
		limit = limit < 0 ? pool->capacity : std::min(limit, pool->capacity);
	}
	if (limit <= 0) return -1;

	// How many pools have each address free; one pass over each free list.
	std::vector <int> freeIn(limit, 0);
	for (const ofxSCResourceAllocator *pool : pools)
	{
		for (int address = std::max(0, pool->pos); address < limit; address++) freeIn[address]++;
		int steps = 0;
		for (const ofxSCResource *res = pool->free_lists[1]; res != NULL && steps < pool->capacity; res = res->next, steps++)
		{
			if (res->address >= 0 && res->address < std::min(limit, pool->pos)) freeIn[res->address]++;
		}
	}
	for (int address = 0; address < limit; address++)
	{
		if (freeIn[address] == (int)pools.size()) return address;
	}
	return -1;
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
