/*
 * BufferManager.cpp - A buffer caching/memory management system
 *
 * Copyright (c) 2017 Lukas W <lukaswhl/at/gmail.com>
 * Copyright (c) 2014 Vesa Kivimäki <contact/dot/diizy/at/nbl/dot/fi>
 * Copyright (c) 2006-2014 Tobias Doerffel <tobydox/at/users.sourceforge.net>
 *
 * This file is part of MXM (Musica ex Machina), a fork of LMMS - https://lmms.io
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public
 * License as published by the Free Software Foundation; either
 * version 2 of the License, or (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public
 * License along with this program (see COPYING); if not, write to the
 * Free Software Foundation, Inc., 51 Franklin Street, Fifth Floor,
 * Boston, MA 02110-1301 USA.
 *
 */

#include "BufferManager.h"

#include <mutex>
#include <vector>

#include "SampleFrame.h"


namespace mxm
{

namespace
{

constexpr std::size_t PrewarmPooledBuffers = 32;
constexpr std::size_t MaxPooledBuffers = 256;

struct BufferPool
{
	std::mutex mutex;
	std::vector<SampleFrame*> freeList;
	f_cnt_t bufferFrames = 0;

	~BufferPool()
	{
		for (SampleFrame* buf : freeList)
		{
			delete[] buf;
		}
		freeList.clear();
	}
};

BufferPool& pool()
{
	static BufferPool instance;
	return instance;
}

} // namespace

f_cnt_t BufferManager::s_framesPerPeriod;

void BufferManager::init( f_cnt_t fpp )
{
	auto& p = pool();
	std::lock_guard lock(p.mutex);
	s_framesPerPeriod = fpp;
	if (p.bufferFrames != fpp)
	{
		for (SampleFrame* buf : p.freeList)
		{
			delete[] buf;
		}
		p.freeList.clear();
		p.bufferFrames = fpp;
	}
	if (fpp > 0)
	{
		p.freeList.reserve(MaxPooledBuffers);
		while (p.freeList.size() < PrewarmPooledBuffers)
		{
			p.freeList.push_back(new SampleFrame[fpp]);
		}
	}
}


SampleFrame* BufferManager::acquire()
{
	f_cnt_t fpp = 0;
	{
		auto& p = pool();
		std::lock_guard lock(p.mutex);
		if (!p.freeList.empty())
		{
			SampleFrame* buf = p.freeList.back();
			p.freeList.pop_back();
			return buf;
		}
		fpp = s_framesPerPeriod;
	}
	return new SampleFrame[fpp];
}



void BufferManager::release( SampleFrame* buf )
{
	if (!buf) { return; }
	{
		auto& p = pool();
		std::lock_guard lock(p.mutex);
		if (p.bufferFrames == s_framesPerPeriod && p.freeList.size() < MaxPooledBuffers)
		{
			p.freeList.push_back(buf);
			return;
		}
	}
	delete[] buf;
}

} // namespace mxm
