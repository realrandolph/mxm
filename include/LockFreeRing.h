/*
 * LockFreeRing.h - bounded lock-free Vyukov MPMC ring buffer for RT audio paths
 *
 * Copyright (c) 2026 MXM contributors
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
 * You should have received a copy of the GNU General Public License along
 * with this program (see COPYING); if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
 */

#ifndef MXM_LOCK_FREE_RING_H
#define MXM_LOCK_FREE_RING_H

#include <array>
#include <atomic>
#include <cstddef>

namespace mxm
{

/**
 * @brief Bounded, allocation-free, lock-free MPMC ring buffer (Vyukov algorithm).
 *
 * Safe for concurrent multi-producer / multi-consumer use on real-time audio
 * threads. All operations are O(1) and perform zero heap allocations.
 */
template<typename T, std::size_t Capacity>
class LockFreeRing
{
	static_assert((Capacity & (Capacity - 1)) == 0, "LockFreeRing capacity must be a power of two");
	static constexpr std::size_t Mask = Capacity - 1;

public:
	LockFreeRing()
	{
		for (std::size_t i = 0; i < Capacity; ++i)
		{
			m_slots[i].sequence.store(i, std::memory_order_relaxed);
		}
	}

	LockFreeRing(const LockFreeRing&) = delete;
	LockFreeRing& operator=(const LockFreeRing&) = delete;

	//! Enqueues @a value if space is available. Returns false when full.
	bool tryPush(const T& value)
	{
		std::size_t pos = m_enqueuePos.load(std::memory_order_relaxed);
		for (;;)
		{
			Slot& slot = m_slots[pos & Mask];
			const std::size_t seq = slot.sequence.load(std::memory_order_acquire);
			const auto diff = static_cast<std::ptrdiff_t>(seq) - static_cast<std::ptrdiff_t>(pos);
			if (diff == 0)
			{
				if (m_enqueuePos.compare_exchange_weak(pos, pos + 1, std::memory_order_relaxed))
				{
					slot.value = value;
					slot.sequence.store(pos + 1, std::memory_order_release);
					return true;
				}
			}
			else if (diff < 0)
			{
				return false;
			}
			else
			{
				pos = m_enqueuePos.load(std::memory_order_relaxed);
			}
		}
	}

	//! Dequeues the next ready element into @a out. Returns false when empty.
	bool tryPop(T& out)
	{
		std::size_t pos = m_dequeuePos.load(std::memory_order_relaxed);
		for (;;)
		{
			Slot& slot = m_slots[pos & Mask];
			const std::size_t seq = slot.sequence.load(std::memory_order_acquire);
			const auto diff = static_cast<std::ptrdiff_t>(seq) - static_cast<std::ptrdiff_t>(pos + 1);
			if (diff == 0)
			{
				if (m_dequeuePos.compare_exchange_weak(pos, pos + 1, std::memory_order_relaxed))
				{
					out = slot.value;
					slot.sequence.store(pos + Capacity, std::memory_order_release);
					return true;
				}
			}
			else if (diff < 0)
			{
				return false;
			}
			else
			{
				pos = m_dequeuePos.load(std::memory_order_relaxed);
			}
		}
	}

private:
	struct Slot
	{
		std::atomic<std::size_t> sequence{0};
		T value{};
	};

	alignas(64) std::atomic<std::size_t> m_enqueuePos{0};
	alignas(64) std::atomic<std::size_t> m_dequeuePos{0};
	std::array<Slot, Capacity> m_slots;
};

} // namespace mxm

#endif // MXM_LOCK_FREE_RING_H
