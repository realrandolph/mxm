/*
 * AudioEngineWorkerThread.h - dependency-aware multicore audio job scheduler
 *
 * Copyright (c) 2009-2014 Tobias Doerffel <tobydox/at/users.sourceforge.net>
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
 * You should have received a copy of the GNU General Public
 * License along with this program (see COPYING); if not, write to the
 * Free Software Foundation, Inc., 51 Franklin Street, Fifth Floor,
 * Boston, MA 02110-1301 USA.
 *
 */

#ifndef MXM_AUDIO_ENGINE_WORKER_THREAD_H
#define MXM_AUDIO_ENGINE_WORKER_THREAD_H

#include <QThread>

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>

#include "mxm_export.h"

namespace mxm
{

class AudioEngine;
class ThreadableJob;

class MXM_EXPORT AudioEngineWorkerThread : public QThread
{
	Q_OBJECT
public:
	struct SchedulerStats
	{
		std::uint64_t periods = 0;
		std::uint64_t jobsExecuted = 0;
		std::uint64_t workerJobsExecuted = 0;
		std::uint64_t inlineJobsExecuted = 0;
		std::uint64_t longestJobNs = 0;
		std::uint64_t waitNs = 0;
	};

	//! Bounded lock-free Vyukov MPMC ready queue for real-time DAG scheduling.
	//! All operations in the render path are O(1), lock-free, and allocation-free.
	class MXM_EXPORT JobQueue
	{
	public:
		enum class OperationMode
		{
			Static,
			Dynamic
		};

		static constexpr std::size_t JOB_QUEUE_SIZE = 8192;
		static constexpr std::size_t RENDER_THREAD_QUEUE_SIZE = 1024;

		JobQueue();

		void reset(OperationMode opMode = OperationMode::Dynamic);
		void addJob(ThreadableJob* job);
		void run(bool isWorker);
		auto pendingJobs() const -> std::size_t
		{
			return m_pendingJobs.load(std::memory_order_acquire);
		}

		void resetStats();
		auto stats() const -> SchedulerStats;
		void recordPeriod();

	private:
		template<std::size_t Capacity>
		struct BoundedRing
		{
			static_assert((Capacity & (Capacity - 1)) == 0, "Capacity must be a power of two");
			static constexpr std::size_t Mask = Capacity - 1;

			struct Slot
			{
				std::atomic<std::size_t> sequence{0};
				ThreadableJob* job = nullptr;
			};

			BoundedRing()
			{
				for (std::size_t i = 0; i < Capacity; ++i)
				{
					slots[i].sequence.store(i, std::memory_order_relaxed);
				}
			}

			bool enqueue(ThreadableJob* job);
			auto tryDequeue() -> ThreadableJob*;

			alignas(64) std::atomic<std::size_t> enqueuePos{0};
			alignas(64) std::atomic<std::size_t> dequeuePos{0};
			std::array<Slot, Capacity> slots;
		};

		BoundedRing<JOB_QUEUE_SIZE> m_readyRing;
		BoundedRing<RENDER_THREAD_QUEUE_SIZE> m_renderThreadRing;
		alignas(64) std::atomic<std::size_t> m_pendingJobs{0};

		std::atomic<std::uint64_t> m_periods{0};
		std::atomic<std::uint64_t> m_jobsExecuted{0};
		std::atomic<std::uint64_t> m_workerJobsExecuted{0};
		std::atomic<std::uint64_t> m_inlineJobsExecuted{0};
		std::atomic<std::uint64_t> m_longestJobNs{0};
		std::atomic<std::uint64_t> m_waitNs{0};
	};

	AudioEngineWorkerThread(AudioEngine* audioEngine);
	~AudioEngineWorkerThread() override;

	virtual void quit();

	static void resetJobQueue(JobQueue::OperationMode opMode = JobQueue::OperationMode::Dynamic)
	{
		globalJobQueue.reset(opMode);
	}

	static void addJob(ThreadableJob* job)
	{
		globalJobQueue.addJob(job);
	}

	template<typename T>
	static void fillJobQueue(const T& vec,
		JobQueue::OperationMode opMode = JobQueue::OperationMode::Dynamic)
	{
		resetJobQueue(opMode);
		for (const auto& job : vec)
		{
			addJob(job);
		}
	}

	static void startAndWaitForJobs();
	static void resetSchedulerStats() { globalJobQueue.resetStats(); }
	static auto schedulerStats() -> SchedulerStats { return globalJobQueue.stats(); }

private:
	void run() override;

	static JobQueue globalJobQueue;
	static QList<AudioEngineWorkerThread*> workerThreads;

	std::atomic<bool> m_quit{false};
};

} // namespace mxm

#endif // MXM_AUDIO_ENGINE_WORKER_THREAD_H
