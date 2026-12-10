/*
 * RecordingSession.cpp - shared MIDI/audio recording session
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
 *
 */

#include "RecordingSession.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <mutex>

#include <QThread>

#include "AudioEngine.h"
#include "Engine.h"
#include "InstrumentTrack.h"
#include "Metronome.h"
#include "MidiClip.h"
#include "Note.h"
#include "SampleTrack.h"
#include "Song.h"

namespace mxm
{

namespace
{

std::mutex s_noteMutex;

auto isSample(const Track* track) -> bool
{
	return track && track->type() == Track::Type::Sample;
}

auto isInstrument(const Track* track) -> bool
{
	return track && track->type() == Track::Type::Instrument;
}

} // namespace


RecordingSession::RecordingSession(Song* song) :
	m_song(song)
{
}


RecordingSession::~RecordingSession() = default;


void RecordingSession::setArmed(Track* track, bool armed)
{
	if (!track || (!isSample(track) && !isInstrument(track))) { return; }
	{
		const auto lock = std::lock_guard{m_armMutex};
		std::erase_if(m_arms, [track](const Target& target) { return target.track == track; });
		if (armed) { m_arms.push_back({track, nullptr}); }
	}
	m_song->notifyRecordingState();
}


auto RecordingSession::isArmed(const Track* track) const -> bool
{
	const auto lock = std::lock_guard{m_armMutex};
	return std::any_of(m_arms.begin(), m_arms.end(), [track](const Target& target) {
		return target.track == track;
	});
}


auto RecordingSession::armedCount() const -> int
{
	const auto lock = std::lock_guard{m_armMutex};
	return static_cast<int>(std::count_if(m_arms.begin(), m_arms.end(), [](const Target& target) {
		return !target.track.isNull();
	}));
}


auto RecordingSession::sampleRate() const -> sample_rate_t
{
	const auto* engine = Engine::audioEngine();
	return engine ? engine->outputSampleRate() : sample_rate_t{44100};
}


auto RecordingSession::countInFrames() const -> f_cnt_t
{
	return static_cast<f_cnt_t>(DefaultCountInSeconds) * sampleRate();
}


auto RecordingSession::countInSecondsRemaining() const -> int
{
	const auto rate = std::max<sample_rate_t>(sampleRate(), 1);
	const auto frames = countInFramesRemaining();
	return frames == 0 ? 0 : static_cast<int>((frames + rate - 1) / rate);
}


auto RecordingSession::beatsPerBar() const -> int
{
	return std::max(1, m_song->getTimeSigModel().getNumerator());
}


auto RecordingSession::beatInBar() const -> int
{
	const auto framesPerBeat = static_cast<double>(sampleRate()) * 60.0 / std::max<int>(m_song->getTempo(), 1);
	if (framesPerBeat < 1.0) { return 0; }
	return static_cast<int>(sampleClock() / framesPerBeat) % beatsPerBar();
}


void RecordingSession::setHardwareLatencyFrames(int frames)
{
	m_latencyFrames.store(std::max(0, frames), std::memory_order_relaxed);
}


auto RecordingSession::clipStartFrame() const -> f_cnt_t
{
	const auto latency = static_cast<f_cnt_t>(std::max(0, hardwareLatencyFrames()));
	return m_playbackFrame > latency ? m_playbackFrame - latency : 0;
}


void RecordingSession::closeAt(std::uint64_t sample)
{
	m_captureStop.store(sample, std::memory_order_release);
	if (sample < m_clock.load(std::memory_order_relaxed))
	{
		m_clock.store(sample, std::memory_order_release);
	}
}


auto RecordingSession::slice(std::uint64_t blockStart, f_cnt_t frames) const -> Slice
{
	if (!m_gated.load(std::memory_order_acquire) || frames == 0) { return {0, frames}; }
	const auto start = m_captureStart.load(std::memory_order_acquire);
	const auto stop = m_captureStop.load(std::memory_order_acquire);
	if (stop <= start || blockStart >= stop || blockStart + frames <= start) { return {}; }
	const auto skip = blockStart < start ? static_cast<f_cnt_t>(start - blockStart) : f_cnt_t{0};
	const auto end = std::min(blockStart + frames, stop);
	return {skip, static_cast<f_cnt_t>(end - blockStart - skip)};
}


auto RecordingSession::armedTargets() const -> std::vector<Target>
{
	const auto lock = std::lock_guard{m_armMutex};
	std::vector<Target> targets;
	for (const auto& arm : m_arms)
	{
		if (arm.track) { targets.push_back(arm); }
	}
	return targets;
}


auto RecordingSession::start(ArmMode mode) -> bool
{
	if (isActive()) { return true; }
	if (mode == ArmMode::CountIn) { m_song->metronome().prepareCountInCues(); }
	auto* engine = Engine::audioEngine();
	const auto guard = engine ? engine->requestChangesGuard() : AudioEngine::RequestChangesGuard{};
	m_targets = armedTargets();
	if (m_targets.empty()) { return false; }

	m_clock.store(0, std::memory_order_relaxed);
	m_captureStart.store(0, std::memory_order_relaxed);
	m_captureStop.store(0, std::memory_order_relaxed);
	m_gated.store(true, std::memory_order_release);
	m_loopError.store(false, std::memory_order_relaxed);
	m_loopErrorReported.store(false, std::memory_order_relaxed);
	m_stateDirty.store(false, std::memory_order_relaxed);
	m_openNotes.clear();
	m_playbackFrame = m_song->getFrames();
	m_prepared = false;

	const auto position = TimePos::fromFrames(clipStartFrame(), Engine::framesPerTick(sampleRate()));
	const auto trigger = mode == ArmMode::InputTrigger;

	for (auto& target : m_targets)
	{
		if (auto* sampleTrack = dynamic_cast<SampleTrack*>(target.track.data()))
		{
			sampleTrack->openSessionCapture(position);
		}
		else if (auto* instrumentTrack = dynamic_cast<InstrumentTrack*>(target.track.data()))
		{
			target.midiClip = static_cast<MidiClip*>(instrumentTrack->createClip(position));
			target.midiClip->setAutoResize(false);
			target.midiClip->changeLength(TimePos(1));
		}
	}
	m_prepared = true;
	if (engine) { engine->setInputBlockStamp(0); }

	if (trigger)
	{
		m_phase.store(Phase::WaitingForTrigger, std::memory_order_release);
	}
	else if (mode == ArmMode::CountIn)
	{
		m_countInRemaining.store(countInFrames(), std::memory_order_relaxed);
		m_phase.store(Phase::CountingIn, std::memory_order_release);
	}
	else
	{
		m_phase.store(Phase::Ready, std::memory_order_release);
		beginCapture(0, 0);
	}
	m_song->notifyRecordingState();
	return true;
}


void RecordingSession::beginCapture(std::uint64_t sample, f_cnt_t playbackSkip)
{
	auto phase = m_phase.load(std::memory_order_acquire);
	while (phase != Phase::Idle && phase != Phase::Capturing && phase != Phase::Starting)
	{
		if (m_phase.compare_exchange_weak(phase, Phase::Starting, std::memory_order_acq_rel)) { break; }
	}
	if (phase == Phase::Idle || phase == Phase::Capturing || phase == Phase::Starting) { return; }
	m_captureStart.store(sample, std::memory_order_relaxed);
	m_captureStop.store(std::numeric_limits<std::uint64_t>::max(), std::memory_order_release);
	engagePrepared(playbackSkip);
	m_phase.store(Phase::Capturing, std::memory_order_release);
}


void RecordingSession::engagePrepared(f_cnt_t playbackSkip)
{
	for (const auto& target : m_targets)
	{
		if (auto* sampleTrack = dynamic_cast<SampleTrack*>(target.track.data()))
		{
			sampleTrack->engageSessionCapture();
		}
	}
	m_song->engageRecordingPlayback(playbackSkip);
	m_stateDirty.store(true, std::memory_order_release);
}


void RecordingSession::discardPrepared()
{
	auto* engine = Engine::audioEngine();
	const auto guard = engine ? engine->requestChangesGuard() : AudioEngine::RequestChangesGuard{};
	for (auto& target : m_targets)
	{
		if (auto* sampleTrack = dynamic_cast<SampleTrack*>(target.track.data()))
		{
			sampleTrack->discardSessionCapture();
		}
		else if (target.midiClip && target.midiClip->notes().empty())
		{
			delete target.midiClip.data();
		}
		target.midiClip = nullptr;
	}
	m_targets.clear();
	m_openNotes.clear();
	m_prepared = false;
	m_gated.store(false, std::memory_order_release);
	m_captureStart.store(0, std::memory_order_relaxed);
	m_captureStop.store(0, std::memory_order_relaxed);
}


void RecordingSession::cancel()
{
	auto phase = m_phase.load(std::memory_order_acquire);
	for (;;)
	{
		if (phase == Phase::Starting) { QThread::yieldCurrentThread(); phase = m_phase.load(std::memory_order_acquire); continue; }
		if (phase == Phase::Capturing) { stop(); return; }
		if (phase == Phase::Idle && !m_prepared) { return; }
		if (m_phase.compare_exchange_weak(phase, Phase::Idle, std::memory_order_acq_rel)) { break; }
	}
	discardPrepared();
	m_song->notifyRecordingState();
}


void RecordingSession::finalize()
{
	service();
	const auto endSample = std::min(m_clock.load(std::memory_order_acquire),
		m_captureStop.load(std::memory_order_acquire));
	const auto start = m_captureStart.load(std::memory_order_acquire);
	const auto frames = endSample > start ? endSample - start : 0;
	const auto length = std::max(TimePos(1), TimePos::fromFrames(frames, Engine::framesPerTick(sampleRate())));

	std::vector<Target> targets;
	{
		auto* engine = Engine::audioEngine();
		const auto guard = engine ? engine->requestChangesGuard() : AudioEngine::RequestChangesGuard{};
		for (const auto& open : m_openNotes)
		{
			if (!open.clip) { continue; }
			Note note(TimePos(std::max(length - open.pos, 1)), open.pos, open.key, open.volume, open.panning);
			note.setMidiChannel(open.channel);
			open.clip->addNote(note, false);
		}
		m_openNotes.clear();
		targets = std::move(m_targets);
		m_targets.clear();
		for (auto& target : targets)
		{
			if (target.midiClip)
			{
				target.midiClip->changeLength(length);
				if (target.midiClip->notes().empty()) { delete target.midiClip.data(); }
			}
			target.midiClip = nullptr;
		}
		m_prepared = false;
	}

	for (auto& target : targets)
	{
		if (auto* sampleTrack = dynamic_cast<SampleTrack*>(target.track.data()))
		{
			sampleTrack->stopRecording(false);
		}
	}
	m_gated.store(false, std::memory_order_release);
}


void RecordingSession::stop()
{
	auto phase = m_phase.load(std::memory_order_acquire);
	while (phase == Phase::Starting) { QThread::yieldCurrentThread(); phase = m_phase.load(std::memory_order_acquire); }
	if (phase != Phase::Capturing)
	{
		cancel();
		return;
	}
	if (m_captureStop.load(std::memory_order_acquire) == std::numeric_limits<std::uint64_t>::max())
	{
		m_captureStop.store(m_clock.load(std::memory_order_acquire), std::memory_order_release);
	}
	m_phase.store(Phase::Idle, std::memory_order_release);
	finalize();
	m_song->notifyRecordingState();
}


void RecordingSession::advance(f_cnt_t frames)
{
	const auto phase = m_phase.load(std::memory_order_acquire);
	if (phase == Phase::Idle || frames == 0) { return; }
	auto clock = m_clock.load(std::memory_order_relaxed);

	if (phase == Phase::CountingIn)
	{
		auto remaining = m_countInRemaining.load(std::memory_order_relaxed);
		const auto consumed = std::min(frames, remaining);
		const auto rate = std::max<sample_rate_t>(sampleRate(), 1);
		const auto period = Engine::audioEngine() ? Engine::audioEngine()->framesPerPeriod() : frames;
		for (auto second = std::uint64_t{0}; second < DefaultCountInSeconds; ++second)
		{
			const auto cue = second * rate;
			if (cue >= clock && cue < clock + consumed && cue - clock < period)
			{
				m_song->metronome().processCountInCue(false, cue - clock);
			}
		}
		clock += consumed;
		remaining -= consumed;
		m_clock.store(clock, std::memory_order_release);
		m_countInRemaining.store(remaining, std::memory_order_release);
		if (remaining == 0)
		{
			if (consumed <= period) { m_song->metronome().processCountInCue(true, consumed); }
			beginCapture(clock, consumed);
			clock += frames - consumed;
			m_clock.store(clock, std::memory_order_release);
		}
		return;
	}

	m_clock.store(clock + frames, std::memory_order_release);
}


void RecordingSession::pollInputTriggers()
{
	if (m_phase.load(std::memory_order_acquire) != Phase::WaitingForTrigger) { return; }
	auto* engine = Engine::audioEngine();
	if (!engine) { return; }

	for (const auto& target : m_targets)
	{
		auto* sampleTrack = dynamic_cast<SampleTrack*>(target.track.data());
		if (!sampleTrack || sampleTrack->trackInputId() == 0) { continue; }
		const auto input = engine->trackInputBuffer(sampleTrack->trackInputId());
		if (input.empty()) { continue; }
		const auto stamp = engine->trackInputStartSample(sampleTrack->trackInputId());
		for (f_cnt_t frame = 0; frame < input.frames(); ++frame)
		{
			auto peak = 0.f;
			for (ch_cnt_t channel = 0; channel < input.channels(); ++channel)
			{
				peak = std::max(peak, std::abs(input.bufferPtr(channel)[frame]));
			}
			if (peak >= InputTriggerThreshold)
			{
				const auto sample = stamp + frame;
				const auto clock = m_clock.load(std::memory_order_acquire);
				const auto skip = sample > clock ? std::min<f_cnt_t>(sample - clock, engine->framesPerPeriod()) : 0;
				beginCapture(sample, skip);
				return;
			}
		}
	}
}


void RecordingSession::noteOn(InstrumentTrack* track, const Note& note, f_cnt_t sampleOffset)
{
	if (!track || !isArmed(track)) { return; }
	const auto sample = m_clock.load(std::memory_order_acquire) + sampleOffset;
	if (m_phase.load(std::memory_order_acquire) == Phase::WaitingForTrigger)
	{
		const auto period = Engine::audioEngine()->framesPerPeriod();
		beginCapture(sample, std::min(sampleOffset, period));
	}
	PendingNote pending{track, note.key(), note.midiChannel(), note.getVolume(), note.getPanning(), true, sample};
	if (QThread::currentThread() != m_song->thread())
	{
		const auto lock = std::lock_guard{s_noteMutex};
		m_pendingNotes.push_back(pending);
		return;
	}
	commitNote(pending);
}


void RecordingSession::noteOff(InstrumentTrack* track, const Note& note, f_cnt_t sampleOffset)
{
	if (!track || !isArmed(track)) { return; }
	PendingNote pending{track, note.key(), note.midiChannel(), note.getVolume(), note.getPanning(), false,
		m_clock.load(std::memory_order_acquire) + sampleOffset};
	if (QThread::currentThread() != m_song->thread())
	{
		const auto lock = std::lock_guard{s_noteMutex};
		m_pendingNotes.push_back(pending);
		return;
	}
	commitNote(pending);
}


void RecordingSession::commitNote(const PendingNote& pending)
{
	if (!isCapturing() || !pending.track) { return; }
	const auto start = m_captureStart.load(std::memory_order_acquire);
	const auto stop = m_captureStop.load(std::memory_order_acquire);
	if (pending.sample < start || pending.sample >= stop) { return; }

	MidiClip* clip = nullptr;
	for (const auto& target : m_targets)
	{
		if (target.track == pending.track) { clip = target.midiClip; break; }
	}
	if (!clip) { return; }

	const auto ticks = TimePos::fromFrames(pending.sample - start, Engine::framesPerTick(sampleRate()));
	if (pending.on)
	{
		m_openNotes.push_back({clip, pending.key, pending.channel, ticks, pending.volume, pending.panning});
		return;
	}
	const auto found = std::find_if(m_openNotes.begin(), m_openNotes.end(), [&](const OpenNote& open) {
		return open.clip == clip && open.key == pending.key && open.channel == pending.channel;
	});
	if (found == m_openNotes.end()) { return; }
	Note recorded(TimePos(std::max(ticks - found->pos, 1)), found->pos, found->key, found->volume, found->panning);
	recorded.setMidiChannel(found->channel);
	clip->addNote(recorded, false);
	m_openNotes.erase(found);
}


void RecordingSession::service()
{
	std::vector<PendingNote> pending;
	{
		const auto lock = std::lock_guard{s_noteMutex};
		pending.swap(m_pendingNotes);
	}
	for (const auto& note : pending) { commitNote(note); }
	if (m_stateDirty.exchange(false, std::memory_order_acq_rel)) { m_song->notifyRecordingState(); }
	if (m_loopError.load(std::memory_order_acquire) && !m_loopErrorReported.exchange(true))
	{
		m_song->collectError(Song::tr("Loop wrapped during recording; the capture clock was not rewound."));
	}
}


auto RecordingSession::midiClip(const InstrumentTrack* track) const -> MidiClip*
{
	for (const auto& target : m_targets)
	{
		if (target.track == track) { return target.midiClip; }
	}
	const auto lock = std::lock_guard{m_armMutex};
	for (const auto& target : m_arms)
	{
		if (target.track == track) { return target.midiClip; }
	}
	return nullptr;
}


void RecordingSession::notifyLoopWrap()
{
	if (isCapturing()) { m_loopError.store(true, std::memory_order_release); }
}


} // namespace mxm
