/*
 * AudioEngineWorkerThread.cpp - dependency-aware multicore audio job scheduler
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

#include "AudioEngineWorkerThread.h"

#include <chrono>
#include <cstddef>

#include <QDebug>
#include <QMutex>
#include <QMutexLocker>
#include <QWaitCondition>

#include "AudioEngine.h"
#include "Hardware.h"
#include "ThreadableJob.h"

namespace mxm
{

namespace
{

// Shared epoch-based wakeup avoids lost wakeups when workers finish right
// before the next render period begins.
QMutex s_wakeMutex;
QWaitCondition s_wakeCond;
std::uint64_t s_wakeEpoch = 0;

void updateAtomicMax(std::atomic<std::uint64_t>& target, std::uint64_t candidate)
{
	std::uint64_t current = target.load(std::memory_order_relaxed);
	while (candidate > current
		&& !target.compare_exchange_weak(current, candidate, std::memory_order_relaxed))
	{
	}
}

void wakeWorkers()
{
	{
		QMutexLocker lock(&s_wakeMutex);
		++s_wakeEpoch;
	}
	s_wakeCond.wakeAll();
}

} // namespace

AudioEngineWorkerThread::JobQueue AudioEngineWorkerThread::globalJobQueue;
QList<AudioEngineWorkerThread*> AudioEngineWorkerThread::workerThreads;

template<std::size_t Capacity>
bool AudioEngineWorkerThread::JobQueue::BoundedRing<Capacity>::enqueue(ThreadableJob* job)
{
	std::size_t pos = enqueuePos.load(std::memory_order_relaxed);
	for (;;)
	{
		Slot& slot = slots[pos & Mask];
		const std::size_t seq = slot.sequence.load(std::memory_order_acquire);
		const auto diff = static_cast<std::ptrdiff_t>(seq) - static_cast<std::ptrdiff_t>(pos);
		if (diff == 0)
		{
			if (enqueuePos.compare_exchange_weak(pos, pos + 1, std::memory_order_relaxed))
			{
				slot.job = job;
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
			pos = enqueuePos.load(std::memory_order_relaxed);
		}
	}
}

template<std::size_t Capacity>
auto AudioEngineWorkerThread::JobQueue::BoundedRing<Capacity>::tryDequeue() -> ThreadableJob*
{
	std::size_t pos = dequeuePos.load(std::memory_order_relaxed);
	for (;;)
	{
		Slot& slot = slots[pos & Mask];
		const std::size_t seq = slot.sequence.load(std::memory_order_acquire);
		const auto diff = static_cast<std::ptrdiff_t>(seq) - static_cast<std::ptrdiff_t>(pos + 1);
		if (diff == 0)
		{
			if (dequeuePos.compare_exchange_weak(pos, pos + 1, std::memory_order_relaxed))
			{
				ThreadableJob* job = slot.job;
				slot.sequence.store(pos + Capacity, std::memory_order_release);
				return job;
			}
		}
		else if (diff < 0)
		{
			return nullptr;
		}
		else
		{
			pos = dequeuePos.load(std::memory_order_relaxed);
		}
	}
}

AudioEngineWorkerThread::JobQueue::JobQueue() = default;

void AudioEngineWorkerThread::JobQueue::reset(OperationMode /*opMode*/)
{
	// Drain any leftover entries defensively (normally already empty).
	while (m_readyRing.tryDequeue() != nullptr) {}
	while (m_renderThreadRing.tryDequeue() != nullptr) {}
	m_pendingJobs.store(0, std::memory_order_release);
}

void AudioEngineWorkerThread::JobQueue::addJob(ThreadableJob* job)
{
	if (!job || !job->requiresProcessing()) { return; }

	job->queue();
	m_pendingJobs.fetch_add(1, std::memory_order_acq_rel);

	const bool queued = job->requiresRenderThread()
		? m_renderThreadRing.enqueue(job)
		: m_readyRing.enqueue(job);
	if (!queued)
	{
		qWarning() << "Job queue is full!";
		m_pendingJobs.fetch_sub(1, std::memory_order_acq_rel);
	}
}

void AudioEngineWorkerThread::JobQueue::run(bool isWorker)
{
	using Clock = std::chrono::steady_clock;

	std::uint64_t localJobs = 0;
	std::uint64_t localMaxNs = 0;
	std::uint64_t localWaitNs = 0;
	bool waiting = false;
	Clock::time_point waitStart{};

	while (m_pendingJobs.load(std::memory_order_acquire) > 0)
	{
		ThreadableJob* job = !isWorker ? m_renderThreadRing.tryDequeue() : nullptr;
		if (!job)
		{
			job = m_readyRing.tryDequeue();
		}

		if (job)
		{
			if (waiting && !isWorker)
			{
				localWaitNs += static_cast<std::uint64_t>(
					std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - waitStart).count());
				waiting = false;
			}
			const auto start = Clock::now();
			job->process();
			const auto elapsed = static_cast<std::uint64_t>(
				std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - start).count());
			if (elapsed > localMaxNs) { localMaxNs = elapsed; }
			++localJobs;
			m_pendingJobs.fetch_sub(1, std::memory_order_acq_rel);
		}
		else
		{
			// Upstream task is still executing on another core and may release
			// downstream DAG nodes into the ready ring.
			if (!waiting && !isWorker)
			{
				waitStart = Clock::now();
				waiting = true;
			}
			busyWaitHint();
		}
	}

	if (waiting && !isWorker)
	{
		localWaitNs += static_cast<std::uint64_t>(
			std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now() - waitStart).count());
	}

	if (localJobs > 0)
	{
		m_jobsExecuted.fetch_add(localJobs, std::memory_order_relaxed);
		if (isWorker) { m_workerJobsExecuted.fetch_add(localJobs, std::memory_order_relaxed); }
		else { m_inlineJobsExecuted.fetch_add(localJobs, std::memory_order_relaxed); }
		updateAtomicMax(m_longestJobNs, localMaxNs);
	}
	if (!isWorker && localWaitNs > 0)
	{
		m_waitNs.fetch_add(localWaitNs, std::memory_order_relaxed);
	}
}

void AudioEngineWorkerThread::JobQueue::recordPeriod()
{
	m_periods.fetch_add(1, std::memory_order_relaxed);
}

void AudioEngineWorkerThread::JobQueue::resetStats()
{
	m_periods.store(0, std::memory_order_relaxed);
	m_jobsExecuted.store(0, std::memory_order_relaxed);
	m_workerJobsExecuted.store(0, std::memory_order_relaxed);
	m_inlineJobsExecuted.store(0, std::memory_order_relaxed);
	m_longestJobNs.store(0, std::memory_order_relaxed);
	m_waitNs.store(0, std::memory_order_relaxed);
}

auto AudioEngineWorkerThread::JobQueue::stats() const -> SchedulerStats
{
	return {
		m_periods.load(std::memory_order_relaxed),
		m_jobsExecuted.load(std::memory_order_relaxed),
		m_workerJobsExecuted.load(std::memory_order_relaxed),
		m_inlineJobsExecuted.load(std::memory_order_relaxed),
		m_longestJobNs.load(std::memory_order_relaxed),
		m_waitNs.load(std::memory_order_relaxed),
	};
}

AudioEngineWorkerThread::AudioEngineWorkerThread(AudioEngine* audioEngine)
	: QThread(audioEngine)
{
	workerThreads << this;
	resetJobQueue();
}

AudioEngineWorkerThread::~AudioEngineWorkerThread()
{
	workerThreads.removeAll(this);
}

void AudioEngineWorkerThread::quit()
{
	m_quit.store(true, std::memory_order_release);
	wakeWorkers();
}

void AudioEngineWorkerThread::startAndWaitForJobs()
{
	globalJobQueue.recordPeriod();
	if (globalJobQueue.pendingJobs() == 0) { return; }

	wakeWorkers();
	// The render thread participates directly in draining ready jobs (and owns
	// any render-thread-affine jobs) until the entire DAG completes.
	globalJobQueue.run(false);
}

void AudioEngineWorkerThread::run()
{
	disableDenormals();
	AudioEngine::setRenderingThread(true);

	std::uint64_t lastEpoch = 0;
	{
		QMutexLocker lock(&s_wakeMutex);
		lastEpoch = s_wakeEpoch;
	}

	while (!m_quit.load(std::memory_order_acquire))
	{
		{
			QMutexLocker lock(&s_wakeMutex);
			while (!m_quit.load(std::memory_order_acquire) && s_wakeEpoch == lastEpoch)
			{
				s_wakeCond.wait(&s_wakeMutex);
			}
			lastEpoch = s_wakeEpoch;
		}
		if (m_quit.load(std::memory_order_acquire)) { break; }
		globalJobQueue.run(true);
	}

	AudioEngine::setRenderingThread(false);
}

} // namespace mxm
