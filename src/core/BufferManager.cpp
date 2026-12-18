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

#include <array>
#include <atomic>
#include <cstdint>
#include <memory>
#include <new>
#include <thread>

#include "SampleFrame.h"


namespace mxm
{

namespace
{

constexpr std::size_t PoolCapacity = 256;
constexpr std::size_t PrewarmPooledBuffers = 32;
constexpr std::size_t InvalidSlot = 0xFFFF;

static_assert(PoolCapacity < InvalidSlot);

struct alignas(alignof(SampleFrame) > alignof(f_cnt_t) ? alignof(SampleFrame) : alignof(f_cnt_t)) BufferHeader
{
	f_cnt_t frames;
};

SampleFrame* allocateBuffer(f_cnt_t frames)
{
	const auto count = static_cast<std::size_t>(frames);
	const auto capacity = count > 0 ? count : 1;
	void* memory = ::operator new(sizeof(BufferHeader) + capacity * sizeof(SampleFrame),
		std::align_val_t{alignof(BufferHeader)});
	auto* header = new (memory) BufferHeader{frames};
	auto* data = reinterpret_cast<SampleFrame*>(header + 1);
	for (std::size_t i = 0; i < count; ++i)
	{
		new (data + i) SampleFrame();
	}
	return data;
}

f_cnt_t bufferFrames(const SampleFrame* buffer)
{
	return (reinterpret_cast<const BufferHeader*>(buffer) - 1)->frames;
}

void freeBuffer(SampleFrame* buffer)
{
	auto* header = reinterpret_cast<BufferHeader*>(buffer) - 1;
	auto* data = reinterpret_cast<SampleFrame*>(header + 1);
	std::destroy_n(data, static_cast<std::size_t>(header->frames));
	::operator delete(header, std::align_val_t{alignof(BufferHeader)});
}

// Bounded lock-free LIFO index stack using a tagged index head to avoid ABA.
template<std::size_t Capacity>
class IndexStack
{
	static constexpr std::size_t IndexBits = 16;
	static constexpr std::uint64_t IndexMask = (std::uint64_t{1} << IndexBits) - 1;
	static_assert(Capacity < IndexMask);

public:
	void push(std::size_t index)
	{
		std::uint64_t head = m_head.load(std::memory_order_relaxed);
		for (;;)
		{
			m_next[index].store(static_cast<std::uint32_t>(head & IndexMask), std::memory_order_relaxed);
			const std::uint64_t desired =
				(((head >> IndexBits) + 1) << IndexBits) | static_cast<std::uint64_t>(index);
			if (m_head.compare_exchange_weak(head, desired, std::memory_order_release, std::memory_order_relaxed))
			{
				return;
			}
		}
	}

	bool pop(std::size_t& index)
	{
		std::uint64_t head = m_head.load(std::memory_order_acquire);
		for (;;)
		{
			const auto top = static_cast<std::size_t>(head & IndexMask);
			if (top >= Capacity)
			{
				return false;
			}
			const std::uint64_t next = m_next[top].load(std::memory_order_relaxed);
			const std::uint64_t desired = (((head >> IndexBits) + 1) << IndexBits) | next;
			if (m_head.compare_exchange_weak(head, desired, std::memory_order_acquire, std::memory_order_relaxed))
			{
				index = top;
				return true;
			}
		}
	}

private:
	std::array<std::atomic<std::uint32_t>, Capacity> m_next{};
	alignas(64) std::atomic<std::uint64_t> m_head{IndexMask};
};

struct BufferPool
{
	IndexStack<PoolCapacity> availableBuffers;
	IndexStack<PoolCapacity> freeSlots;
	std::array<SampleFrame*, PoolCapacity> buffers{};
	std::atomic<f_cnt_t> framesPerPeriod{0};
	std::atomic<std::uint32_t> activeUsers{0};
	std::atomic<bool> resetting{false};

	BufferPool()
	{
		for (std::size_t i = 0; i < PoolCapacity; ++i)
		{
			freeSlots.push(i);
		}
	}

	~BufferPool()
	{
		drainAvailableBuffers();
	}

	void drainAvailableBuffers()
	{
		std::size_t index = 0;
		while (availableBuffers.pop(index))
		{
			SampleFrame* buffer = buffers[index];
			buffers[index] = nullptr;
			freeSlots.push(index);
			if (buffer)
			{
				freeBuffer(buffer);
			}
		}
	}
};

BufferPool& pool()
{
	static BufferPool instance;
	return instance;
}

} // namespace

void BufferManager::init( f_cnt_t fpp )
{
	auto& p = pool();
	p.framesPerPeriod.store(fpp, std::memory_order_release);
	p.resetting.store(true, std::memory_order_seq_cst);
	while (p.activeUsers.load(std::memory_order_seq_cst) != 0)
	{
		std::this_thread::yield();
	}
	p.drainAvailableBuffers();
	if (fpp > 0)
	{
		for (std::size_t i = 0; i < PrewarmPooledBuffers; ++i)
		{
			std::size_t index = 0;
			if (!p.freeSlots.pop(index))
			{
				break;
			}
			p.buffers[index] = allocateBuffer(fpp);
			p.availableBuffers.push(index);
		}
	}
	p.resetting.store(false, std::memory_order_seq_cst);
}


SampleFrame* BufferManager::acquire()
{
	auto& p = pool();
	p.activeUsers.fetch_add(1, std::memory_order_seq_cst);
	const bool resetting = p.resetting.load(std::memory_order_seq_cst);
	const f_cnt_t fpp = p.framesPerPeriod.load(std::memory_order_acquire);

	SampleFrame* buffer = nullptr;
	if (!resetting)
	{
		std::size_t index = 0;
		if (p.availableBuffers.pop(index))
		{
			buffer = p.buffers[index];
			p.buffers[index] = nullptr;
			p.freeSlots.push(index);
		}
	}
	p.activeUsers.fetch_sub(1, std::memory_order_seq_cst);

	if (!buffer)
	{
		return allocateBuffer(fpp);
	}
	if (bufferFrames(buffer) == fpp)
	{
		return buffer;
	}
	freeBuffer(buffer);
	return allocateBuffer(fpp);
}



void BufferManager::release( SampleFrame* buf )
{
	if (!buf) { return; }

	auto& p = pool();
	p.activeUsers.fetch_add(1, std::memory_order_seq_cst);
	const bool resetting = p.resetting.load(std::memory_order_seq_cst);
	const f_cnt_t fpp = p.framesPerPeriod.load(std::memory_order_acquire);

	bool pooled = false;
	if (!resetting && bufferFrames(buf) == fpp)
	{
		std::size_t index = 0;
		if (p.freeSlots.pop(index))
		{
			p.buffers[index] = buf;
			p.availableBuffers.push(index);
			pooled = true;
		}
	}
	p.activeUsers.fetch_sub(1, std::memory_order_seq_cst);

	if (!pooled)
	{
		freeBuffer(buf);
	}
}

} // namespace mxm
