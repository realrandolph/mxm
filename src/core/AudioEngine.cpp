/*
 * AudioEngine.cpp - device-independent audio engine for MXM
 *
 * Copyright (c) 2004-2014 Tobias Doerffel <tobydox/at/users.sourceforge.net>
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

#include "AudioEngine.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <type_traits>

#include <QMetaObject>

#include "MixHelpers.h"
#include "ValueBuffer.h"

#include "mxmconfig.h"

#include "AudioEngineWorkerThread.h"
#include "AudioBusHandle.h"
#include "Hardware.h"
#include "Mixer.h"
#include "ProjectWorkingState.h"
#include "Song.h"
#include "EnvelopeAndLfoParameters.h"
#include "NotePlayHandle.h"
#include "ConfigManager.h"

// platform-specific audio-interface-classes
#include "AudioAlsa.h"
#include "AudioJack.h"
#include "AudioSndio.h"
#include "AudioPortAudio.h"
#include "AudioPulseAudio.h"
#include "AudioSdl.h"
#include "AudioDummy.h"

// platform-specific midi-interface-classes
#include "MidiAlsaRaw.h"
#include "MidiAlsaSeq.h"
#include "MidiJack.h"
#include "MidiSndio.h"
#include "MidiWinMM.h"
#include "MidiApple.h"
#include "MidiDummy.h"

#include "BufferManager.h"

namespace mxm
{

using LocklessListElement = LocklessList<PlayHandle*>::Element;

static thread_local bool s_renderingThread = false;

AudioEngine::AudioEngine(bool renderOnly)
	: m_renderOnly(renderOnly)
	, m_framesPerAudioBuffer(std::clamp(
		static_cast<f_cnt_t>(ConfigManager::inst()->value("audioengine", "framesperaudiobuffer",
		QString::number(DEFAULT_BUFFER_SIZE)).toUInt()),
		MINIMUM_BUFFER_SIZE, MAXIMUM_BUFFER_SIZE))
	, m_framesPerPeriod(std::min(m_framesPerAudioBuffer, DEFAULT_BUFFER_SIZE))
	, m_baseSampleRate(
		std::max(ConfigManager::inst()->value("audioengine", "samplerate").toInt(), SUPPORTED_SAMPLERATES.front()))
	, m_outputBufferReadIndex(0)
	, m_workers()
	, m_numWorkers(QThread::idealThreadCount() - 1)
	, m_newPlayHandles(PlayHandle::MaxNumber)
	, m_masterGain(1.0f)
	, m_audioDev(nullptr)
	, m_oldAudioDev(nullptr)
	, m_audioDevStartFailed(false)
	, m_profiler()
	, m_clearSignal(false)
	, m_sanitizationEnabled(ConfigManager::inst()->value("audioengine", "sanitizemix", "1").toInt())
	, m_hrtfEnabled(ConfigManager::inst()->value("audioengine", "hrtf", "0").toInt() != 0)
{
	BufferManager::init( m_framesPerPeriod );
	m_masterLayout = AudioChannelLayout::stereo();
	m_masterBufferRead = createChannelBuffer(m_framesPerPeriod, m_masterLayout);
	m_masterBufferWrite = createChannelBuffer(m_framesPerPeriod, m_masterLayout);
	m_hrtfOutputRead.assign(static_cast<std::size_t>(m_framesPerPeriod), SampleFrame{});
	prepareHrtfRendererLocked();


	for( int i = 0; i < m_numWorkers+1; ++i )
	{
		auto wt = new AudioEngineWorkerThread(this);
		if( i < m_numWorkers )
		{
			wt->start( QThread::TimeCriticalPriority );
		}
		m_workers.push_back( wt );
	}
}




AudioEngine::~AudioEngine()
{
	for( int w = 0; w < m_numWorkers; ++w )
	{
		m_workers[w]->quit();
	}

	AudioEngineWorkerThread::startAndWaitForJobs();

	for( int w = 0; w < m_numWorkers; ++w )
	{
		m_workers[w]->wait( 500 );
	}

	delete m_midiClient;
	delete m_audioDev;


}




void AudioEngine::initDevices()
{
	bool success_ful = false;
	if( m_renderOnly ) {
		m_audioDev = new AudioDummy( success_ful, this );
		m_audioDevName = AudioDummy::name();
		m_midiClient = new MidiDummy;
		m_midiClientName = MidiDummy::name();
	} else {
		m_audioDev = tryAudioDevices();
		m_midiClient = tryMidiClients();
	}
	// Loading audio device may have changed the sample rate
	prepareHrtfRendererLocked();
	emit sampleRateChanged();
}

bool AudioEngine::criticalXRuns() const
{
	return cpuLoad() >= 99 && Engine::getSong()->isExporting() == false;
}




auto AudioEngine::inputSources() const -> std::vector<AudioInputSource>
{
	return m_audioDev ? m_audioDev->inputSources() : std::vector<AudioInputSource>{};
}

auto AudioEngine::inputSource(const QString& id) const -> std::optional<AudioInputSource>
{
	const auto sources = inputSources();
	const auto found = std::ranges::find_if(sources, [&id](const AudioInputSource& source) {
		return source.id == id;
	});
	if (found == sources.end()) { return std::nullopt; }
	return *found;
}

void AudioEngine::setTrackInputSource(quint64 id, const QString& sourceId)
{
	if (!m_audioDev || !m_audioDev->supportsTrackInputPorts()) { return; }
	// "track" means leave the ports unconnected for an external patchbay.
	// On device backends that same empty endpoint list closes the capture stream.
	if (sourceId == QLatin1String(TrackInputSourceId))
	{
		if (m_audioDev->supportsExternalPatchbayInput())
		{
			m_audioDev->setTrackInputSource(id, {});
		}
		return;
	}
	const auto source = inputSource(sourceId);
	if (source && !source->channelsFollowCapture && trackInputChannels(id) != source->channels)
	{
		// Stop the previous capture callback before resizing its queue.
		m_audioDev->setTrackInputSource(id, {});
		setTrackInputChannels(id, source->channels);
	}
	m_audioDev->setTrackInputSource(id,
		source ? source->endpointPorts : QStringList{});
}




void AudioEngine::registerTrackInput(quint64 id, const QString& name, ch_cnt_t channels)
{
	if (id == 0 || channels == 0) { return; }

	const auto guard = requestChangesGuard();
	auto registered = false;
	{
		const auto lock = std::lock_guard{m_trackInputMutex};
		for (auto& slot : m_trackInputs)
		{
			if (slot.id.load(std::memory_order_acquire) == id) { return; }
		}

		for (auto& slot : m_trackInputs)
		{
			if (slot.id.load(std::memory_order_acquire) != 0) { continue; }

			const auto blockFrames = std::max<f_cnt_t>(m_framesPerPeriod, 1);
			slot.channels = channels;
			slot.queue = std::make_unique<AudioBuffer>(blockFrames * InputCaptureBlocks, channels);
			slot.snapshot = std::make_unique<AudioBuffer>(blockFrames * InputCaptureBlocks, channels);
			slot.blockFrames.assign(InputCaptureBlocks, 0);
			slot.queueBlockFrames = blockFrames;
			slot.snapshotFrames = 0;
			slot.snapshotStartSample = 0;
			slot.blockStartSample.fill(0);
			slot.clockGap.store(false, std::memory_order_relaxed);
			slot.readIndex.store(0, std::memory_order_relaxed);
			slot.writeIndex.store(0, std::memory_order_relaxed);
			slot.droppedFrames.store(0, std::memory_order_relaxed);
			slot.captureFailed.store(false, std::memory_order_relaxed);
			slot.id.store(id, std::memory_order_release);
			registered = true;
			break;
		}
	}
	if (registered && m_audioDev && m_audioDev->supportsTrackInputPorts()
		&& !m_audioDev->registerTrackInputPort(id, name, channels))
	{
		unregisterTrackInput(id);
	}
}




void AudioEngine::unregisterTrackInput(quint64 id)
{
	const auto guard = requestChangesGuard();
	if (m_audioDev) { m_audioDev->unregisterTrackInputPort(id); }
	{
		const auto lock = std::lock_guard{m_trackInputMutex};
		for (auto& slot : m_trackInputs)
		{
			if (slot.id.load(std::memory_order_acquire) != id) { continue; }
			slot.id.store(0, std::memory_order_release);
			slot.queue.reset();
			slot.snapshot.reset();
			slot.blockFrames.clear();
			slot.channels = 0;
			slot.queueBlockFrames = 0;
			slot.snapshotFrames = 0;
			slot.snapshotStartSample = 0;
			slot.blockStartSample.fill(0);
			slot.clockGap.store(false, std::memory_order_relaxed);
			break;
		}
	}
}

void AudioEngine::setTrackInputChannels(quint64 id, ch_cnt_t channels)
{
	if (id == 0 || channels == 0 || channels > MaxChannelsPerAudioBuffer) { return; }
	if (trackInputChannels(id) == channels) { return; }
	const auto blockFrames = std::max<f_cnt_t>(m_framesPerPeriod, 1);
	const auto capacity = blockFrames * InputCaptureBlocks;
	auto queue = std::make_unique<AudioBuffer>(capacity, channels);
	auto snapshot = std::make_unique<AudioBuffer>(capacity, channels);
	auto blockFrameCounts = std::vector<f_cnt_t>(InputCaptureBlocks, 0);
	const auto guard = requestChangesGuard();
	const auto lock = std::lock_guard{m_trackInputMutex};
	for (auto& slot : m_trackInputs)
	{
		if (slot.id.load(std::memory_order_acquire) != id || !slot.queue) { continue; }
		if (slot.channels == channels) { return; }

		const auto read = slot.readIndex.load(std::memory_order_relaxed);
		const auto write = slot.writeIndex.load(std::memory_order_acquire);
		for (auto block = read; block != write; block = (block + 1) % InputCaptureBlocks)
		{
			slot.droppedFrames.fetch_add(slot.blockFrames[block], std::memory_order_relaxed);
		}

		slot.queue = std::move(queue);
		slot.snapshot = std::move(snapshot);
		slot.blockFrames = std::move(blockFrameCounts);
		slot.channels = channels;
		slot.snapshotFrames = 0;
		slot.snapshotStartSample = 0;
		slot.blockStartSample.fill(0);
		slot.clockGap.store(false, std::memory_order_relaxed);
		slot.readIndex.store(0, std::memory_order_relaxed);
		slot.writeIndex.store(0, std::memory_order_relaxed);
		return;
	}
}

auto AudioEngine::trackInputChannels(quint64 id) const -> ch_cnt_t
{
	const auto lock = std::lock_guard{m_trackInputMutex};
	const auto found = std::ranges::find_if(m_trackInputs, [id](const auto& slot) {
		return slot.id.load(std::memory_order_acquire) == id;
	});
	return found == m_trackInputs.end() ? 0 : found->channels;
}




void AudioEngine::renameTrackInput(quint64 id, const QString& name)
{
	if (m_audioDev) { m_audioDev->renameTrackInputPort(id, name); }
}




auto AudioEngine::hasTrackInput(quint64 id) const -> bool
{
	if (id == 0) { return false; }
	const auto lock = std::lock_guard{m_trackInputMutex};
	return std::ranges::any_of(m_trackInputs, [id](const auto& slot) {
		return slot.id.load(std::memory_order_acquire) == id;
	});
}




auto AudioEngine::trackInputSource(quint64 id, const QString& displayName) const
	-> std::optional<AudioInputSource>
{
	if (!m_audioDev || !m_audioDev->supportsExternalPatchbayInput()) { return std::nullopt; }

	const auto lock = std::lock_guard{m_trackInputMutex};
	for (const auto& slot : m_trackInputs)
	{
		if (slot.id.load(std::memory_order_acquire) != id) { continue; }

		return makeAudioInputSource(
			QString::fromLatin1(TrackInputSourceId),
			displayName,
			slot.channels,
			{});
	}
	return std::nullopt;
}




namespace
{

template<typename Slot, typename Copy>
void enqueueTrackInputBlocks(Slot& slot, f_cnt_t frames, std::uint32_t blockCount,
	std::uint64_t startSample, Copy&& copy)
{
	f_cnt_t frameOffset = 0;
	while (frameOffset < frames)
	{
		const auto write = slot.writeIndex.load(std::memory_order_relaxed);
		const auto next = (write + 1) % blockCount;
		if (next == slot.readIndex.load(std::memory_order_acquire))
		{
			slot.droppedFrames.fetch_add(frames - frameOffset, std::memory_order_relaxed);
			return;
		}

		const auto copied = std::min(frames - frameOffset, slot.queueBlockFrames);
		copy(write, frameOffset, copied);
		slot.blockFrames[write] = copied;
		slot.blockStartSample[write] = startSample + frameOffset;
		slot.writeIndex.store(next, std::memory_order_release);
		frameOffset += copied;
	}
}

} // namespace

void AudioEngine::pushTrackInputFrames(quint64 id, PlanarBufferView<const float> frames)
{
	pushTrackInputFrames(id, frames, inputBlockStamp());
}


template<typename Buffer>
void AudioEngine::pushTrackInputFramesImpl(quint64 id, Buffer frames, std::uint64_t startSample)
{
	if (id == 0 || frames.empty() || frames.channels() == 0) { return; }

	const auto found = std::ranges::find_if(m_trackInputs, [id](const auto& candidate) {
		return candidate.id.load(std::memory_order_acquire) == id;
	});
	auto* slot = found == m_trackInputs.end() ? nullptr : &*found;
	if (!slot || !slot->queue || slot->queueBlockFrames == 0)
	{
		return;
	}
	if (frames.channels() != slot->channels)
	{
		slot->droppedFrames.fetch_add(frames.frames(), std::memory_order_relaxed);
		return;
	}

	enqueueTrackInputBlocks(*slot, frames.frames(), InputCaptureBlocks, startSample,
		[&](std::uint32_t write, f_cnt_t frameOffset, f_cnt_t copied) {
			for (ch_cnt_t channel = 0; channel < slot->channels; ++channel)
			{
				auto* destination = slot->queue->buffer(channel).data() + write * slot->queueBlockFrames;
				if constexpr (std::is_same_v<Buffer, PlanarBufferView<const float>>)
				{
					std::copy_n(frames.bufferPtr(channel) + frameOffset, copied, destination);
				}
				else
				{
					for (f_cnt_t frame = 0; frame < copied; ++frame)
					{
						destination[frame] = frames.framePtr(frameOffset + frame)[channel];
					}
				}
			}
		});
}

void AudioEngine::pushTrackInputFrames(quint64 id, PlanarBufferView<const float> frames, std::uint64_t startSample)
{
	pushTrackInputFramesImpl(id, frames, startSample);
}

void AudioEngine::pushTrackInputFrames(quint64 id, InterleavedBufferView<const float> frames)
{
	pushTrackInputFrames(id, frames, inputBlockStamp());
}


void AudioEngine::pushTrackInputFrames(quint64 id, InterleavedBufferView<const float> frames, std::uint64_t startSample)
{
	pushTrackInputFramesImpl(id, frames, startSample);
}




auto AudioEngine::trackInputBuffer(quint64 id) const -> PlanarBufferView<const float>
{
	if (id == 0) { return {}; }
	const auto lock = std::lock_guard{m_trackInputMutex};
	for (const auto& slot : m_trackInputs)
	{
		if (slot.id.load(std::memory_order_acquire) != id || !slot.snapshot) { continue; }
		return {slot.snapshot->allBuffers().data(), slot.channels, slot.snapshotFrames};
	}
	return {};
}

auto AudioEngine::trackInputStartSample(quint64 id) const -> std::uint64_t
{
	if (id == 0) { return 0; }
	const auto lock = std::lock_guard{m_trackInputMutex};
	for (const auto& slot : m_trackInputs)
	{
		if (slot.id.load(std::memory_order_acquire) == id) { return slot.snapshotStartSample; }
	}
	return 0;
}


auto AudioEngine::trackInputClockGap(quint64 id) const -> bool
{
	if (id == 0) { return false; }
	const auto lock = std::lock_guard{m_trackInputMutex};
	for (const auto& slot : m_trackInputs)
	{
		if (slot.id.load(std::memory_order_acquire) == id)
		{
			return slot.clockGap.load(std::memory_order_relaxed);
		}
	}
	return false;
}


void AudioEngine::resetTrackInputClockGap(quint64 id)
{
	const auto lock = std::lock_guard{m_trackInputMutex};
	for (auto& slot : m_trackInputs)
	{
		if (slot.id.load(std::memory_order_acquire) == id)
		{
			slot.clockGap.store(false, std::memory_order_relaxed);
			return;
		}
	}
}


auto AudioEngine::trackInputDroppedFrames(quint64 id) const -> std::uint64_t
{
	const auto lock = std::lock_guard{m_trackInputMutex};
	const auto found = std::ranges::find_if(m_trackInputs, [id](const auto& slot) {
		return slot.id.load(std::memory_order_acquire) == id;
	});
	return found == m_trackInputs.end() ? 0 : found->droppedFrames.load(std::memory_order_relaxed);
}

void AudioEngine::setTrackInputCaptureFailed(quint64 id, bool failed)
{
	if (id == 0) { return; }
	auto changed = false;
	{
		const auto lock = std::lock_guard{m_trackInputMutex};
		for (auto& slot : m_trackInputs)
		{
			if (slot.id.load(std::memory_order_acquire) != id) { continue; }
			changed = slot.captureFailed.exchange(failed, std::memory_order_relaxed) != failed;
			break;
		}
	}
	if (changed)
	{
		QMetaObject::invokeMethod(this, [this] { emit inputSourcesChanged(); }, Qt::QueuedConnection);
	}
}

auto AudioEngine::trackInputCaptureFailed(quint64 id) const -> bool
{
	if (id == 0) { return false; }
	const auto lock = std::lock_guard{m_trackInputMutex};
	const auto found = std::ranges::find_if(m_trackInputs, [id](const auto& slot) {
		return slot.id.load(std::memory_order_acquire) == id;
	});
	return found != m_trackInputs.end() && found->captureFailed.load(std::memory_order_relaxed);
}




void AudioEngine::drainTrackInputFrames()
{
	const auto lock = std::lock_guard{m_trackInputMutex};
	for (auto& slot : m_trackInputs)
	{
		slot.snapshotFrames = 0;
		if (slot.id.load(std::memory_order_acquire) == 0 || !slot.queue || !slot.snapshot)
		{
			continue;
		}

		auto read = slot.readIndex.load(std::memory_order_relaxed);
		const auto write = slot.writeIndex.load(std::memory_order_acquire);
		f_cnt_t outputFrames = 0;
		const auto capacity = slot.queueBlockFrames * InputCaptureBlocks;
		auto expected = std::uint64_t{0};
		auto haveStamp = false;

		while (read != write && outputFrames < capacity)
		{
			const auto frames = slot.blockFrames[read];
			const auto stamp = slot.blockStartSample[read];
			if (!haveStamp)
			{
				slot.snapshotStartSample = stamp;
				expected = stamp;
				haveStamp = true;
			}
			else if (stamp != expected)
			{
				slot.clockGap.store(true, std::memory_order_relaxed);
				expected = stamp;
			}
			const auto copied = std::min(frames, capacity - outputFrames);
			for (ch_cnt_t channel = 0; channel < slot.channels; ++channel)
			{
				const auto* source = slot.queue->buffer(channel).data() + read * slot.queueBlockFrames;
				auto* destination = slot.snapshot->buffer(channel).data() + outputFrames;
				std::copy_n(source, copied, destination);
			}
			if (copied < frames) { slot.clockGap.store(true, std::memory_order_relaxed); }
			outputFrames += copied;
			expected += frames;
			read = (read + 1) % static_cast<std::uint32_t>(InputCaptureBlocks);
		}
		slot.readIndex.store(read, std::memory_order_release);
		slot.snapshotFrames = outputFrames;
	}
}




void AudioEngine::setInputClockAnchor(std::uint64_t sample, InputClockTime time)
{
	// The render thread publishes one anchor per audio block. Resets publish
	// from the model thread while holding the change guard, which excludes the
	// render thread. Readers may run on an input callback thread, hence the
	// seqlock.
	const auto generation = m_inputClockGeneration.load(std::memory_order_relaxed);
	m_inputClockGeneration.store(generation + 1, std::memory_order_relaxed);
	m_inputClockSample.store(sample, std::memory_order_relaxed);
	m_inputClockTime.store(
		std::chrono::duration_cast<std::chrono::nanoseconds>(time.time_since_epoch()).count(),
		std::memory_order_relaxed);
	m_inputClockRate.store(time == InputClockTime{} ? 0 : outputSampleRate(), std::memory_order_relaxed);
	m_inputClockGeneration.store(generation + 2, std::memory_order_release);
}


void AudioEngine::resetInputClockAnchor()
{
	setInputClockAnchor(0, {});
}


auto AudioEngine::inputSampleForTime(InputClockTime time) const -> std::optional<std::uint64_t>
{
	if (time == InputClockTime{}) { return std::nullopt; }
	const auto nanos = std::chrono::duration_cast<std::chrono::nanoseconds>(
		time.time_since_epoch()).count();

	// A publisher holds the seqlock for a few stores only, so retry briefly and
	// fall back instead of spinning an input callback indefinitely.
	for (auto attempt = 0; attempt < 8; ++attempt)
	{
		const auto generation = m_inputClockGeneration.load(std::memory_order_acquire);
		if ((generation & 1) != 0) { continue; }
		const auto sample = m_inputClockSample.load(std::memory_order_relaxed);
		const auto anchor = m_inputClockTime.load(std::memory_order_relaxed);
		const auto rate = m_inputClockRate.load(std::memory_order_relaxed);
		if (m_inputClockGeneration.load(std::memory_order_acquire) != generation) { continue; }
		if (rate == 0) { return std::nullopt; }

		// Split whole seconds from the remainder so the multiply stays in
		// 64 bits and sub-frame rounding is independent of the session age.
		const auto elapsed = nanos - anchor;
		const auto seconds = elapsed / 1'000'000'000;
		const auto remainder = elapsed % 1'000'000'000;
		const auto frames = seconds * static_cast<std::int64_t>(rate)
			+ static_cast<std::int64_t>(std::llround(
				static_cast<double>(remainder) * rate / 1'000'000'000.0));
		if (frames >= 0) { return sample + static_cast<std::uint64_t>(frames); }
		const auto before = static_cast<std::uint64_t>(-frames);
		return sample > before ? sample - before : std::uint64_t{0};
	}
	return std::nullopt;
}




void AudioEngine::renderStageNoteSetup(InputClockTime blockStartTime)
{
	AudioEngineProfiler::Probe profilerProbe(m_profiler, AudioEngineProfiler::DetailType::NoteSetup);

	drainTrackInputFrames();
	if (auto* song = Engine::getSong())
	{
		auto& recording = song->recording();
		// Correlate this audio block's first frame before trigger polling and
		// count-in advancement, which can start capture partway through it.
		// Only device callbacks define an arrival-time domain; offline and dummy
		// renders have no real input timeline to correlate with.
		if (recording.isActive() && m_renderCallbackActive)
		{
			setInputClockAnchor(recording.sampleClock(), blockStartTime);
		}
		recording.pollInputTriggers();
		recording.advance(m_framesPerPeriod);
		setInputBlockStamp(recording.sampleClock());
	}

	if( m_clearSignal )
	{
		m_clearSignal = false;
		clearInternal();
	}

	// remove all play-handles that have to be deleted and delete
	// them if they still exist...
	// maybe this algorithm could be optimized...
	ConstPlayHandleList::Iterator it_rem = m_playHandlesToRemove.begin();
	while( it_rem != m_playHandlesToRemove.end() )
	{
		PlayHandleList::Iterator it = std::find( m_playHandles.begin(), m_playHandles.end(), *it_rem );

		if( it != m_playHandles.end() )
		{
			if (auto bus = (*it)->audioBusHandle()) { bus->removePlayHandleFromRenderThread(*it); }
			if((*it)->type() == PlayHandle::Type::NotePlayHandle)
			{
				NotePlayHandleManager::release((NotePlayHandle*)*it);
			}
			else delete *it;
			m_playHandles.erase(it);
		}

		it_rem = m_playHandlesToRemove.erase( it_rem );
	}

	swapBuffers();

	// prepare master mix (clear internal buffers etc.)
	Mixer * mixer = Engine::mixer();
	mixer->prepareMasterMix();

	// create play-handles for new notes, samples etc.
	Engine::getSong()->processNextBuffer();

	// add all play-handles that have to be added
	for( LocklessListElement * e = m_newPlayHandles.popList(); e; )
	{
		m_playHandles += e->value;
		if (auto* bus = e->value->audioBusHandle()) { bus->addPlayHandleFromRenderThread(e->value); }
		LocklessListElement * next = e->next;
		m_newPlayHandles.free( e );
		e = next;
	}
}



void AudioEngine::renderStageGraph()
{
	AudioEngineProfiler::Probe profilerProbe(m_profiler, AudioEngineProfiler::DetailType::Effects);

	// Execute PlayHandles -> AudioBusHandles (instruments & track FX) -> MixerChannels -> Master
	// in a single dependency-aware DAG without a global instrument-to-effect barrier.
	Engine::mixer()->processGraph(m_audioBusHandles, &m_playHandles);

	// Remove finished play handles, honoring thread-affinity deletion constraints.
	for (PlayHandleList::Iterator it = m_playHandles.begin(); it != m_playHandles.end(); )
	{
		if ((*it)->affinityMatters() && (*it)->affinity() != QThread::currentThread())
		{
			++it;
			continue;
		}
		if ((*it)->isFinished())
		{
			if (auto bus = (*it)->audioBusHandle()) { bus->removePlayHandleFromRenderThread(*it); }
			if ((*it)->type() == PlayHandle::Type::NotePlayHandle)
			{
				NotePlayHandleManager::release(static_cast<NotePlayHandle*>(*it));
			}
			else { delete *it; }
			it = m_playHandles.erase(it);
		}
		else
		{
			++it;
		}
	}
}



void AudioEngine::renderStageMix()
{
	AudioEngineProfiler::Probe profilerProbe(m_profiler, AudioEngineProfiler::DetailType::Mixing);

	Mixer *mixer = Engine::mixer();
	mixer->masterMix(*m_masterBufferWrite);

	// Apply master gain to every logical channel.
	auto master = logicalBuffers(*m_masterBufferWrite, m_masterLayout);
	for (ch_cnt_t channel = 0; channel < master.channels(); ++channel)
	{
		auto* samples = master.bufferPtr(channel);
		for (f_cnt_t frame = 0; frame < m_framesPerPeriod; ++frame)
		{
			samples[frame] *= m_masterGain;
		}
	}

	// and trigger LFOs
	EnvelopeAndLfoParameters::instances()->trigger();
	Controller::triggerFrameCounter();
	AutomatableModel::incrementPeriodCounter();
}



void AudioEngine::beginRenderCallback()
{
	// Device callbacks are the only boundary where the engine observes the
	// audio timeline. Periods rendered from one callback advance by frames, not
	// by their (possibly much shorter) processing time.
	m_renderCallbackStart = std::chrono::steady_clock::now();
	m_renderCallbackRate = outputSampleRate();
	m_renderCallbackFrame = 0;
	m_renderCallbackActive = true;
}

void AudioEngine::endRenderCallback()
{
	m_renderCallbackActive = false;
}

auto AudioEngine::audioBlockStartTime() const -> InputClockTime
{
	if (!m_renderCallbackActive)
	{
		// Direct renderNextPeriod() callers (offline rendering and tests) have
		// no device callback, so each period is its own block.
		return std::chrono::steady_clock::now();
	}
	const auto rate = std::max<sample_rate_t>(m_renderCallbackRate, 1);
	const auto offset = std::chrono::nanoseconds{std::llround(
		static_cast<double>(m_renderCallbackFrame) * 1'000'000'000.0 / rate)};
	return m_renderCallbackStart
		+ std::chrono::duration_cast<InputClockTime::duration>(offset);
}

void AudioEngine::renderNextPeriod()
{
	const auto lock = std::lock_guard{m_changeMutex};
	const auto blockStartTime = audioBlockStartTime();

	m_profiler.startPeriod();
	s_renderingThread = true;

	renderStageNoteSetup(blockStartTime); // STAGE 0: setup play handles and swap buffers
	renderStageGraph();                   // STAGE 1: unified dependency-aware DAG (play handles -> buses -> mixer)
	renderStageMix();                     // STAGE 2: master mix and modulation tick

	s_renderingThread = false;
	m_profiler.finishPeriod(outputSampleRate(), m_framesPerPeriod);
	m_outputBufferReadIndex = 0;
}

auto AudioEngine::copyRenderedMasterStereo(SampleFrame* dst, f_cnt_t maxFrames) const -> bool
{
	if (!dst || maxFrames == 0) { return false; }
	std::unique_lock<std::recursive_mutex> lock(m_changeMutex, std::try_to_lock);
	if (!lock.owns_lock() || !m_masterBufferRead) { return false; }
	const f_cnt_t frames = std::min(maxFrames, m_framesPerPeriod);
	if (m_hrtfEnabled.load(std::memory_order_acquire)
		&& m_masterLayout.channels() > DEFAULT_CHANNELS
		&& m_hrtfOutputRead.size() >= static_cast<std::size_t>(frames))
	{
		std::copy_n(m_hrtfOutputRead.data(), frames, dst);
		return true;
	}
	const auto source = logicalBuffers(*m_masterBufferRead, m_masterLayout);
	downmixToStereo(source, m_masterLayout, InterleavedBufferView<float, 2>{dst, frames});
	return true;
}

void AudioEngine::prepareHrtfRendererLocked()
{
	const auto rate = outputSampleRate() > 0 ? outputSampleRate() : m_baseSampleRate;
	m_hrtfRenderer.prepare(m_masterLayout, rate);
	if (m_hrtfOutputRead.size() != static_cast<std::size_t>(m_framesPerPeriod))
	{
		m_hrtfOutputRead.assign(static_cast<std::size_t>(m_framesPerPeriod), SampleFrame{});
	}
	else
	{
		std::fill(m_hrtfOutputRead.begin(), m_hrtfOutputRead.end(), SampleFrame{});
	}
}

void AudioEngine::setHrtfEnabled(bool enabled)
{
	const bool previous = m_hrtfEnabled.load(std::memory_order_acquire);
	ConfigManager::inst()->setValue("audioengine", "hrtf", enabled ? "1" : "0");
	if (previous == enabled) { return; }

	{
		const auto guard = requestChangesGuard();
		m_hrtfEnabled.store(enabled, std::memory_order_release);
		prepareHrtfRendererLocked();
	}
	markWorkingEntityDirty(QStringLiteral("mixer:attrs"));
	emit hrtfChanged(enabled);
}

void AudioEngine::swapBuffers()
{
	std::swap(m_masterBufferRead, m_masterBufferWrite);
	if (m_masterBufferWrite) { m_masterBufferWrite->silenceAllChannels(); }
	if (m_masterBufferRead && m_hrtfEnabled.load(std::memory_order_acquire)
		&& m_masterLayout.channels() > DEFAULT_CHANNELS
		&& m_hrtfRenderer.isPrepared()
		&& m_hrtfOutputRead.size() >= static_cast<std::size_t>(m_framesPerPeriod))
	{
		m_hrtfRenderer.process(
			logicalBuffers(*m_masterBufferRead, m_masterLayout),
			InterleavedBufferView<float, 2>{m_hrtfOutputRead.data(), m_framesPerPeriod});
	}
}




void AudioEngine::setMasterLayout(const AudioChannelLayout& layout)
{
	if (layout.channels() == 0 || layout == m_masterLayout) { return; }

	const auto guard = requestChangesGuard();
	m_masterLayout = layout;
	m_masterBufferRead = createChannelBuffer(m_framesPerPeriod, m_masterLayout);
	m_masterBufferWrite = createChannelBuffer(m_framesPerPeriod, m_masterLayout);
	prepareHrtfRendererLocked();
}

void AudioEngine::clear()
{
	m_clearSignal = true;
}




void AudioEngine::clearNewPlayHandles()
{
	requestChangeInModel();
	for( LocklessListElement * e = m_newPlayHandles.popList(); e; )
	{
		LocklessListElement * next = e->next;
		m_newPlayHandles.free( e );
		e = next;
	}
	doneChangeInModel();
}



// removes all play-handles. this is necessary, when the song is stopped ->
// all remaining notes etc. would be played until their end
void AudioEngine::clearInternal()
{
	// TODO: m_midiClient->noteOffAll();
	for (auto ph : m_playHandles)
	{
		// A transport clear must not delete a capture that was armed after the
		// clear was requested, or one that is still writing.
		if (ph->type() == PlayHandle::Type::SampleRecordPlayHandle && !ph->isFinished())
		{
			continue;
		}
		if (ph->type() != PlayHandle::Type::InstrumentPlayHandle)
		{
			m_playHandlesToRemove.push_back(ph);
		}
	}
	if (auto* mixer = Engine::mixer()) { mixer->resetDelayLines(); }
	m_hrtfRenderer.reset();
	std::fill(m_hrtfOutputRead.begin(), m_hrtfOutputRead.end(), SampleFrame{});
}

void AudioEngine::doSetAudioDevice( AudioDevice * _dev )
{
	// TODO: Use shared_ptr here in the future.
	// Currently, this is safe, because this is only called by
	// ProjectRenderer, and after ProjectRenderer calls this function,
	// it does not access the old device anymore.
	if( m_audioDev != m_oldAudioDev ) {delete m_audioDev;}

	if( _dev )
	{
		m_audioDev = _dev;
	}
	else
	{
		printf( "param _dev == NULL in AudioEngine::setAudioDevice(...). "
					"Trying any working audio-device\n" );
		m_audioDev = tryAudioDevices();
	}

	emit inputSourcesChanged();
}

void AudioEngine::setAudioDevice(AudioDevice* _dev, bool startNow)
{
	stopProcessing();

	doSetAudioDevice( _dev );
	prepareHrtfRendererLocked();

	emit qualitySettingsChanged();
	emit sampleRateChanged();

	if (startNow) { startProcessing(); }
}

void AudioEngine::notifyAudioDeviceChanged(
	bool input, const QString& previousDevice, const QString& currentDevice, bool available)
{
	emit audioDeviceChanged(input, previousDevice, currentDevice, available);
}




void AudioEngine::storeAudioDevice()
{
	if( !m_oldAudioDev )
	{
		m_oldAudioDev = m_audioDev;
	}
}




void AudioEngine::restoreAudioDevice()
{
	if( m_oldAudioDev && m_audioDev != m_oldAudioDev )
	{
		stopProcessing();
		delete m_audioDev;

		m_audioDev = m_oldAudioDev;
		prepareHrtfRendererLocked();
		emit inputSourcesChanged();
		emit sampleRateChanged();

		startProcessing();
	}
	m_oldAudioDev = nullptr;
}




void AudioEngine::addAudioBusHandle(AudioBusHandle* busHandle)
{
	requestChangeInModel();
	m_audioBusHandles.push_back(busHandle);
	doneChangeInModel();
	if (auto* mixer = Engine::mixer()) { mixer->recalculateLatency(); }
}

void AudioEngine::removeAudioBusHandle(AudioBusHandle* busHandle)
{
	requestChangeInModel();

	auto it = std::find(m_audioBusHandles.begin(), m_audioBusHandles.end(), busHandle);
	if (it != m_audioBusHandles.end())
	{
		m_audioBusHandles.erase(it);
	}
	doneChangeInModel();
	if (auto* mixer = Engine::mixer()) { mixer->recalculateLatency(); }
}


bool AudioEngine::addPlayHandle( PlayHandle* handle )
{
	if (handle->type() == PlayHandle::Type::SampleRecordPlayHandle)
	{
		requestChangeInModel();
		m_playHandles += handle;
		if (auto bus = handle->audioBusHandle())
		{
			if (isRenderingThread()) { bus->addPlayHandleFromRenderThread(handle); }
			else { bus->addPlayHandle(handle); }
		}
		doneChangeInModel();
		return true;
	}

	// Only add play handles if we have the CPU capacity to process them.
	// Instrument play handles are not added during playback, but when the
	// associated instrument is created, so add those unconditionally.
	if (handle->type() == PlayHandle::Type::InstrumentPlayHandle ||
		handle->type() == PlayHandle::Type::SampleRecordPlayHandle || !criticalXRuns())
	{
		if (!isRenderingThread())
		{
			if (auto* bus = handle->audioBusHandle())
			{
				handle->prepareForBusLayout(bus->channelLayout(), framesPerPeriod());
			}
		}
		if (m_newPlayHandles.push(handle)) { return true; }
	}

	if( handle->type() == PlayHandle::Type::NotePlayHandle )
	{
		NotePlayHandleManager::release( (NotePlayHandle*)handle );
	}
	else delete handle;

	return false;
}


void AudioEngine::removePlayHandle(PlayHandle * ph)
{
	requestChangeInModel();
	// check thread affinity as we must not delete play-handles
	// which were created in a thread different than the audio engine thread
	if (ph->affinityMatters() && ph->affinity() == QThread::currentThread())
	{
		if (auto bus = ph->audioBusHandle())
		{
			if (isRenderingThread()) { bus->removePlayHandleFromRenderThread(ph); }
			else { bus->removePlayHandle(ph); }
		}
		bool removedFromList = false;
		// Check m_newPlayHandles first because doing it the other way around
		// creates a race condition
		for( LocklessListElement * e = m_newPlayHandles.first(),
				* ePrev = nullptr; e; ePrev = e, e = e->next )
		{
			if (e->value == ph)
			{
				if( ePrev )
				{
					ePrev->next = e->next;
				}
				else
				{
					m_newPlayHandles.setFirst( e->next );
				}
				m_newPlayHandles.free( e );
				removedFromList = true;
				break;
			}
		}
		// Now check m_playHandles
		PlayHandleList::Iterator it = std::find(m_playHandles.begin(), m_playHandles.end(), ph);
		if (it != m_playHandles.end())
		{
			m_playHandles.erase(it);
			removedFromList = true;
		}
		// Only deleting PlayHandles that were actually found in the list
		// "fixes crash when previewing a preset under high load"
		// (See tobydox's 2008 commit 4583e48)
		if ( removedFromList )
		{
			if (ph->type() == PlayHandle::Type::NotePlayHandle)
			{
				NotePlayHandleManager::release(dynamic_cast<NotePlayHandle*>(ph));
			}
			else { delete ph; }
		}
	}
	else
	{
		m_playHandlesToRemove.push_back(ph);
	}
	doneChangeInModel();
}




void AudioEngine::removePlayHandlesOfTypes(Track * track, PlayHandle::Types types)
{
	requestChangeInModel();
	// Also unlink matching play handles still queued in m_newPlayHandles so
	// deleting an instrument before the next audio period cannot leave a
	// dangling pointer for the render thread to process.
	for (LocklessListElement* e = m_newPlayHandles.first(), *ePrev = nullptr; e; )
	{
		LocklessListElement* next = e->next;
		PlayHandle* ph = e->value;
		if (ph && ph->isFromTrack(track) && (ph->type() & types)
			&& (!ph->affinityMatters() || ph->affinity() == QThread::currentThread()))
		{
			if (ePrev)
			{
				ePrev->next = next;
			}
			else
			{
				m_newPlayHandles.setFirst(next);
			}
			m_newPlayHandles.free(e);
			if (ph->type() == PlayHandle::Type::NotePlayHandle)
			{
				NotePlayHandleManager::release(static_cast<NotePlayHandle*>(ph));
			}
			else { delete ph; }
		}
		else
		{
			ePrev = e;
		}
		e = next;
	}
	const bool renderingThread = isRenderingThread();
	PlayHandleList::Iterator it = m_playHandles.begin();
	while( it != m_playHandles.end() )
	{
		if ((*it)->isFromTrack(track) && ((*it)->type() & types))
		{
			if (auto bus = (*it)->audioBusHandle())
			{
				if (renderingThread) { bus->removePlayHandleFromRenderThread(*it); }
				else { bus->removePlayHandle(*it); }
			}
			if((*it)->type() == PlayHandle::Type::NotePlayHandle)
			{
				NotePlayHandleManager::release((NotePlayHandle*)*it);
			}
			else delete *it;
			it = m_playHandles.erase(it);
		}
		else
		{
			++it;
		}
	}
	doneChangeInModel();
}




auto AudioEngine::isRenderingThread() -> bool
{
	return s_renderingThread;
}

void AudioEngine::setRenderingThread(bool rendering)
{
	s_renderingThread = rendering;
}

auto AudioEngine::modelChangesGuard() -> RequestChangesGuard
{
	auto* audioEngine = Engine::audioEngine();
	return audioEngine ? audioEngine->requestChangesGuard() : RequestChangesGuard{};
}

void AudioEngine::requestChangeInModel()
{
	if (s_renderingThread) { return; }
	m_changeMutex.lock();
}

auto AudioEngine::tryRequestChangeInModel() -> bool
{
	return s_renderingThread || m_changeMutex.try_lock();
}

void AudioEngine::doneChangeInModel()
{
	if (s_renderingThread) { return; }
	m_changeMutex.unlock();
}

bool AudioEngine::isAudioDevNameValid(QString name)
{
#ifdef MXM_HAVE_SDL
	if (name == AudioSdl::name())
	{
		return true;
	}
#endif


#ifdef MXM_HAVE_ALSA
	if (name == AudioAlsa::name())
	{
		return true;
	}
#endif


#ifdef MXM_HAVE_PULSEAUDIO
	if (name == AudioPulseAudio::name())
	{
		return true;
	}
#endif

#ifdef MXM_HAVE_SNDIO
	if (name == AudioSndio::name())
	{
		return true;
	}
#endif

#ifdef MXM_HAVE_JACK
	if (name == AudioJack::name())
	{
		return true;
	}
#endif


#ifdef MXM_HAVE_PORTAUDIO
	if (name == AudioPortAudio::name())
	{
		return true;
	}
#endif


	if (name == AudioDummy::name())
	{
		return true;
	}

	return false;
}

bool AudioEngine::isMidiDevNameValid(QString name)
{
#ifdef MXM_HAVE_ALSA
	if (name == MidiAlsaSeq::name() || name == MidiAlsaRaw::name())
	{
		return true;
	}
#endif

#ifdef MXM_HAVE_JACK
	if (name == MidiJack::name())
	{
		return true;
	}
#endif

#ifdef MXM_HAVE_SNDIO
	if (name == MidiSndio::name())
	{
		return true;
	}
#endif

#ifdef MXM_HAVE_WINMM
	if (name == MidiWinMM::name())
	{
		return true;
	}
#endif

#ifdef MXM_BUILD_APPLE
    if (name == MidiApple::name())
    {
		return true;
    }
#endif

    if (name == MidiDummy::name())
    {
		return true;
    }

	return false;
}

AudioDevice * AudioEngine::tryAudioDevices()
{
	bool success_ful = false;
	AudioDevice * dev = nullptr;
	QString dev_name = ConfigManager::inst()->value( "audioengine", "audiodev" );
	if( !isAudioDevNameValid( dev_name ) )
	{
		dev_name = "";
	}

	m_audioDevStartFailed = false;

#ifdef MXM_HAVE_SDL
	if( dev_name == AudioSdl::name() || dev_name == "" )
	{
		dev = new AudioSdl( success_ful, this );
		if( success_ful )
		{
			m_audioDevName = AudioSdl::name();
			return dev;
		}
		delete dev;
	}
#endif


#ifdef MXM_HAVE_ALSA
	if( dev_name == AudioAlsa::name() || dev_name == "" )
	{
		dev = new AudioAlsa( success_ful, this );
		if( success_ful )
		{
			m_audioDevName = AudioAlsa::name();
			return dev;
		}
		delete dev;
	}
#endif


#ifdef MXM_HAVE_PULSEAUDIO
	if( dev_name == AudioPulseAudio::name() || dev_name == "" )
	{
		dev = new AudioPulseAudio( success_ful, this );
		if( success_ful )
		{
			m_audioDevName = AudioPulseAudio::name();
			return dev;
		}
		delete dev;
	}
#endif

#ifdef MXM_HAVE_SNDIO
	if( dev_name == AudioSndio::name() || dev_name == "" )
	{
		dev = new AudioSndio( success_ful, this );
		if( success_ful )
		{
			m_audioDevName = AudioSndio::name();
			return dev;
		}
		delete dev;
	}
#endif


#ifdef MXM_HAVE_JACK
	if( dev_name == AudioJack::name() || dev_name == "" )
	{
		dev = new AudioJack( success_ful, this );
		if( success_ful )
		{
			m_audioDevName = AudioJack::name();
			return dev;
		}
		delete dev;
	}
#endif


#ifdef MXM_HAVE_PORTAUDIO
	if (dev_name == AudioPortAudio::name() || dev_name.isEmpty())
	{
		dev = new AudioPortAudio( success_ful, this );
		if( success_ful )
		{
			m_audioDevName = AudioPortAudio::name();
			return dev;
		}
		delete dev;
	}
#endif


	// add more device-classes here...
	//dev = new audioXXXX( SAMPLE_RATES[m_qualityLevel], success_ful, this );
	//if( sucess_ful )
	//{
	//	return dev;
	//}
	//delete dev

	if( dev_name != AudioDummy::name() )
	{
		printf( "No audio-driver working - falling back to dummy-audio-"
			"driver\nYou can render your songs and listen to the output "
			"files...\n" );

		m_audioDevStartFailed = true;
	}

	m_audioDevName = AudioDummy::name();

	return new AudioDummy( success_ful, this );
}




MidiClient * AudioEngine::tryMidiClients()
{
	QString client_name = ConfigManager::inst()->value( "audioengine", "mididev" );
	if( !isMidiDevNameValid( client_name ) )
	{
		client_name = "";
	}

#ifdef MXM_HAVE_ALSA
	if( client_name == MidiAlsaSeq::name() || client_name == "" )
	{
		auto malsas = new MidiAlsaSeq;
		if( malsas->isRunning() )
		{
			m_midiClientName = MidiAlsaSeq::name();
			return malsas;
		}
		delete malsas;
	}

	if( client_name == MidiAlsaRaw::name() || client_name == "" )
	{
		auto malsar = new MidiAlsaRaw;
		if( malsar->isRunning() )
		{
			m_midiClientName = MidiAlsaRaw::name();
			return malsar;
		}
		delete malsar;
	}
#endif

#ifdef MXM_HAVE_JACK
	if( client_name == MidiJack::name() || client_name == "" )
	{
		auto mjack = new MidiJack;
		if( mjack->isRunning() )
		{
			m_midiClientName = MidiJack::name();
			return mjack;
		}
		delete mjack;
	}
#endif

#ifdef MXM_HAVE_SNDIO
	if( client_name == MidiSndio::name() || client_name == "" )
	{
		MidiSndio * msndio = new MidiSndio;
		if( msndio->isRunning() )
		{
			m_midiClientName = MidiSndio::name();
			return msndio;
		}
		delete msndio;
	}
#endif

#ifdef MXM_HAVE_WINMM
	if( client_name == MidiWinMM::name() || client_name == "" )
	{
		MidiWinMM * mwmm = new MidiWinMM;
//		if( moss->isRunning() )
		{
			m_midiClientName = MidiWinMM::name();
			return mwmm;
		}
		delete mwmm;
	}
#endif

#ifdef MXM_BUILD_APPLE
    printf( "trying midi apple...\n" );
    if( client_name == MidiApple::name() || client_name == "" )
    {
        MidiApple * mapple = new MidiApple;
        m_midiClientName = MidiApple::name();
        printf( "Returning midi apple\n" );
        return mapple;
    }
    printf( "midi apple didn't work: client_name=%s\n", client_name.toUtf8().constData());
#endif

	if(client_name != MidiDummy::name())
	{
		if (client_name.isEmpty())
		{
			printf("Unknown MIDI-client. ");
		}
		else
		{
			printf("Couldn't create %s MIDI-client. ", client_name.toUtf8().constData());
		}
		printf("Will use dummy-MIDI-client.\n");
	}

	m_midiClientName = MidiDummy::name();

	return new MidiDummy;
}

} // namespace mxm
