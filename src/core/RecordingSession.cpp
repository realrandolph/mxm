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
#include "AutomationClip.h"
#include "AutomationTrack.h"
#include "Engine.h"
#include "InstrumentTrack.h"
#include "Metronome.h"
#include "MidiClip.h"
#include "Note.h"
#include "PatternStore.h"
#include "SampleTrack.h"
#include "Song.h"

namespace mxm
{

namespace
{

auto isSample(const Track* track) -> bool
{
	return track && track->type() == Track::Type::Sample;
}

auto isInstrument(const Track* track) -> bool
{
	return track && track->type() == Track::Type::Instrument;
}

auto isAutomation(const Track* track) -> bool
{
	return track && track->type() == Track::Type::Automation;
}

auto playModeFor(RecordingSession::Transport transport) -> Song::PlayMode
{
	switch (transport)
	{
		case RecordingSession::Transport::Pattern: return Song::PlayMode::Pattern;
		case RecordingSession::Transport::MidiClip: return Song::PlayMode::MidiClip;
		case RecordingSession::Transport::Song: break;
	}
	return Song::PlayMode::Song;
}

} // namespace


RecordingSession::RecordingSession(Song* song) :
	m_song(song)
{
}


RecordingSession::~RecordingSession() = default;


void RecordingSession::setArmed(Track* track, bool armed)
{
	if (!track || (!isSample(track) && !isInstrument(track)
		&& (!isAutomation(track) || (armed && !static_cast<AutomationTrack*>(track)->automatableModel()))))
	{
		return;
	}
	{
		const auto lock = std::lock_guard{m_armMutex};
		std::erase_if(m_arms, [track](const Target& target) { return target.track == track; });
		if (armed) { m_arms.push_back({track, nullptr, nullptr}); }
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
	return startTargets(mode, nullptr, Transport::Song, 0);
}


auto RecordingSession::start(MidiClip* clip, Transport transport, ArmMode mode,
	tick_t quantizeTicks) -> bool
{
	return startTargets(mode, clip, transport, quantizeTicks);
}


auto RecordingSession::startTargets(ArmMode mode, MidiClip* clip, Transport transport,
	tick_t quantizeTicks) -> bool
{
	if (isActive()) { return true; }
	if (clip)
	{
		auto* track = clip->instrumentTrack();
		auto* container = clip->getTrack() ? clip->getTrack()->trackContainer() : nullptr;
		if (!track || !container) { return false; }
		if (transport == Transport::Song && container != m_song) { return false; }
		if (transport == Transport::Pattern && container != Engine::patternStore()) { return false; }
		// Naming an existing clip is an explicit recording target even when the
		// track was not armed beforehand.
		if (!isArmed(track)) { setArmed(track, true); }
	}

	if (mode == ArmMode::CountIn) { m_song->metronome().prepareCountInCues(); }
	if (clip && transport == Transport::Pattern)
	{
		auto* patternStore = Engine::patternStore();
		const auto pattern = clip->getTrack()->getClipNum(clip);
		if (pattern >= 0 && patternStore->currentPattern() != pattern)
		{
			patternStore->setCurrentPattern(pattern);
		}
	}

	// Song transport is the shared session transport and keeps every armed,
	// compatible target. Pattern/MIDI-clip transports only play the selected
	// clip, so any other armed target is incompatible and must be reported.
	m_targets = armedTargets();
	std::erase_if(m_targets, [](const Target& target) {
		auto* automationTrack = dynamic_cast<AutomationTrack*>(target.track.data());
		return automationTrack && !automationTrack->automatableModel();
	});
	if (clip)
	{
		auto* clipTrack = clip->instrumentTrack();
		if (transport == Transport::Song)
		{
			auto selected = m_targets.end();
			for (auto it = m_targets.begin(); it != m_targets.end(); ++it)
			{
				if (it->track == clipTrack) { selected = it; break; }
			}
			if (selected == m_targets.end())
			{
				m_targets.push_back({clipTrack, clip, nullptr, false});
			}
			else
			{
				selected->midiClip = clip;
				selected->ownsMidiClip = false;
			}
		}
		else
		{
			const auto hasIncompatible = std::any_of(m_targets.begin(), m_targets.end(),
				[clipTrack](const Target& target) { return target.track != clipTrack; });
			if (hasIncompatible)
			{
				m_targets.clear();
				m_song->collectError(Song::tr(
					"Pattern and MIDI-clip recording cannot include other armed tracks."));
				return false;
			}
			m_targets.clear();
			m_targets.push_back({clipTrack, clip, nullptr, false});
		}
	}
	if (m_targets.empty()) { return false; }

	auto* engine = Engine::audioEngine();
	const auto guard = engine ? engine->requestChangesGuard() : AudioEngine::RequestChangesGuard{};

	m_clock.store(0, std::memory_order_relaxed);
	m_captureStart.store(0, std::memory_order_relaxed);
	m_captureStop.store(0, std::memory_order_relaxed);
	m_captureLead.store(0, std::memory_order_relaxed);
	if (engine)
	{
		// The session clock restarts at zero, so drop the previous take's
		// arrival-time mapping before clip creation opens a window in which
		// incoming events would map onto the old clock. The next rendered audio
		// block publishes the mapping for the new take.
		engine->setInputBlockStamp(0);
		engine->resetInputClockAnchor();
	}
	m_gated.store(true, std::memory_order_release);
	m_loopError.store(false, std::memory_order_relaxed);
	m_loopErrorReported.store(false, std::memory_order_relaxed);
	m_stateDirty.store(false, std::memory_order_relaxed);
	m_openNotes.clear();
	m_closedNotes.clear();
	m_prepared = false;

	const auto framesPerTick = Engine::framesPerTick(sampleRate());
	const auto playMode = playModeFor(transport);
	auto& transportTimeline = m_song->getTimeline(playMode);
	m_transport = transport;
	m_transportClip = transport == Transport::MidiClip ? clip : nullptr;
	m_transportClipOriginTicks.store(0, std::memory_order_relaxed);
	m_transportLoopStart.store(0, std::memory_order_relaxed);
	m_transportLoopLength.store(0, std::memory_order_relaxed);
	m_foldTransportLoop.store(clip && transport != Transport::MidiClip
			&& m_targets.size() == 1 && !m_targets.front().ownsMidiClip,
		std::memory_order_release);
	m_captureBaseTicks = 0;
	m_quantizeTicks = clip ? std::max<tick_t>(quantizeTicks, 0) : 0;

	if (clip)
	{
		m_playbackFrame = transportTimeline.ticks() * framesPerTick
			+ static_cast<f_cnt_t>(std::lround(transportTimeline.frameOffset()));
		m_captureBaseTicks = transportTimeline.ticks();
		// Match playMidiClip()/playPattern(): remember where a newly started
		// accompanying transport should return on stop. An already-running
		// song keeps its original return position.
		if (m_song->isStopped())
		{
			transportTimeline.setPlayStartPosition(transportTimeline.pos());
		}
		if (transport == Transport::Song)
		{
			// Song transport is global, Piano-Roll clips are clip-local.
			const auto origin = clip->startPosition().getTicks()
				+ clip->startTimeOffset().getTicks();
			m_transportClipOriginTicks.store(origin, std::memory_order_release);
			m_captureBaseTicks -= origin;
		}

		tick_t loopStart = 0;
		tick_t transportLoopStart = 0;
		tick_t loopLength = 0;
		if (transport == Transport::Pattern)
		{
			auto* patternStore = Engine::patternStore();
			// Pattern transport loops by design. Fold captured positions into
			// the pattern instead of letting a looping take drift out of it.
			loopStart = 0;
			transportLoopStart = 0;
			loopLength = std::max<tick_t>(
				patternStore->lengthOfCurrentPattern() * TimePos::ticksPerBar(), 1);
		}
		else if (transport == Transport::Song && transportTimeline.loopEnabled())
		{
			transportLoopStart = transportTimeline.loopBegin().getTicks();
			// Store the loop window in clip coordinates: clipPosition() adds
			// capture ticks to the clip-local capture base.
			loopStart = transportLoopStart
				- m_transportClipOriginTicks.load(std::memory_order_acquire);
			loopLength = std::max<tick_t>(
				transportTimeline.loopEnd().getTicks() - transportLoopStart, 1);
		}
		if (transport != Transport::MidiClip)
		{
			m_transportLoopStart.store(loopStart, std::memory_order_release);
			m_transportLoopLength.store(loopLength, std::memory_order_release);
		}
		if (loopLength > 0)
		{
			// Song::processNextBuffer() pulls a playhead that starts outside the
			// loop back to its beginning. Mirror that before sampling the take's
			// base position so the first captured notes line up with playback.
			const auto tick = transportTimeline.ticks();
			if (tick < transportLoopStart || tick >= transportLoopStart + loopLength)
			{
				transportTimeline.setTicks(transportLoopStart, false);
				m_playbackFrame = transportLoopStart * framesPerTick;
				m_captureBaseTicks = transportLoopStart
					- (transport == Transport::Song
						? m_transportClipOriginTicks.load(std::memory_order_acquire) : 0);
			}
		}
	}
	else
	{
		m_playbackFrame = m_song->getFrames();
	}

	const auto foldLoop = m_foldTransportLoop.load(std::memory_order_acquire);
	for (auto& target : m_targets)
	{
		if (!target.ownsMidiClip && target.midiClip == clip)
		{
			target.captureBaseTicks = m_captureBaseTicks;
			target.foldTransportLoop = foldLoop;
		}
	}

	const auto position = TimePos::fromFrames(clipStartFrame(), framesPerTick);
	// Automation clips are sampled on the audio thread by Song::processAutomations,
	// which clips recording to the clip's current length. Start with a lookahead so
	// the take stays eligible until the main thread extends the clip in service().
	const auto periodFrames = engine ? engine->framesPerPeriod() : f_cnt_t{0};
	const auto automationLength = TimePos(TimePos::ticksPerBar()
		+ TimePos::fromFrames(static_cast<f_cnt_t>(hardwareLatencyFrames()) + periodFrames,
			framesPerTick).getTicks() + 1);
	const auto trigger = mode == ArmMode::InputTrigger;

	for (auto& target : m_targets)
	{
		if (auto* sampleTrack = dynamic_cast<SampleTrack*>(target.track.data()))
		{
			sampleTrack->openSessionCapture(position);
		}
		else if (auto* instrumentTrack = dynamic_cast<InstrumentTrack*>(target.track.data()))
		{
			if (target.midiClip)
			{
				if (!target.ownsMidiClip)
				{
					// Insert notes without MidiClip::updateLength() resetting a
					// trimmed clip's offset mid-take. The finalization path grows
					// and restores the existing clip explicitly.
					target.existingMidiAutoResize = target.midiClip->getAutoResize();
					target.existingMidiLength = target.midiClip->length();
					target.existingMidiStartOffset = target.midiClip->startTimeOffset();
					for (const auto* note : target.midiClip->notes())
					{
						target.existingMidiContentEnd = std::max(
							target.existingMidiContentEnd, note->endPos().getTicks());
					}
					target.midiClip->setAutoResize(false);
				}
				continue;
			}
			target.midiClip = static_cast<MidiClip*>(instrumentTrack->createClip(position));
			target.midiClip->setAutoResize(false);
			target.midiClip->changeLength(TimePos(1));
		}
		else if (auto* automationTrack = dynamic_cast<AutomationTrack*>(target.track.data()))
		{
			auto* model = automationTrack->automatableModel();
			if (!model) { continue; }
			target.automationClip = static_cast<AutomationClip*>(automationTrack->createClip(position));
			target.automationClip->setAutoResize(false);
			target.automationClip->putValue(TimePos(0),
				model->inverseScaledValue(model->value<float>()), false);
			target.automationClip->changeLength(automationLength);
		}
	}
	m_prepared = true;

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
	// Input arrival times stay correlated with the audio block that contains
	// @a sample. Do not re-anchor to now(): for a count-in or trigger start the
	// block began earlier, at a sample below @a sample.
	// Song::engageRecordingPlayback() clamps the transport skip to one period.
	const auto period = Engine::audioEngine() ? Engine::audioEngine()->framesPerPeriod() : playbackSkip;
	const auto transportStart = m_playbackFrame + std::min(playbackSkip, static_cast<f_cnt_t>(period));
	const auto clipStart = static_cast<f_cnt_t>(clipStartFrame());
	m_captureLead.store(transportStart > clipStart ? transportStart - clipStart : 0,
		std::memory_order_release);
	for (auto& target : m_targets)
	{
		// Automation values are sampled by Song::processAutomations only while the
		// clip is marked recording. Playback/count-in must never sample a take.
		if (target.automationClip) { target.automationClip->setRecording(true); }
	}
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
	m_song->engageRecordingPlayback(playModeFor(m_transport), playbackSkip,
		m_transportClip.data(), false);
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
		else if (target.midiClip && target.ownsMidiClip && target.midiClip->notes().empty())
		{
			delete target.midiClip.data();
		}
		else if (target.midiClip && !target.ownsMidiClip)
		{
			target.midiClip->setStartTimeOffset(target.existingMidiStartOffset);
			target.midiClip->setAutoResize(target.existingMidiAutoResize);
		}
		if (target.automationClip) { delete target.automationClip.data(); }
		target.midiClip = nullptr;
		target.automationClip = nullptr;
	}
	m_targets.clear();
	m_openNotes.clear();
	m_closedNotes.clear();
	m_prepared = false;
	m_gated.store(false, std::memory_order_release);
	m_captureStart.store(0, std::memory_order_relaxed);
	m_captureStop.store(0, std::memory_order_relaxed);
	m_captureLead.store(0, std::memory_order_relaxed);
	m_captureBaseTicks = 0;
	m_transportClip = nullptr;
	m_transportClipOriginTicks.store(0, std::memory_order_relaxed);
	m_transportLoopStart.store(0, std::memory_order_relaxed);
	m_transportLoopLength.store(0, std::memory_order_relaxed);
	m_foldTransportLoop.store(false, std::memory_order_release);
	m_quantizeTicks = 0;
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
	const auto framesPerTick = Engine::framesPerTick(sampleRate());
	const auto length = std::max(TimePos(1), TimePos::fromFrames(frames, framesPerTick));
	const auto automationLength = std::max(TimePos(1),
		TimePos::fromFrames(frames + m_captureLead.load(std::memory_order_acquire), framesPerTick));

	std::vector<Target> targets;
	{
		auto* engine = Engine::audioEngine();
		const auto guard = engine ? engine->requestChangesGuard() : AudioEngine::RequestChangesGuard{};
		for (const auto& open : m_openNotes)
		{
			if (!open.clip) { continue; }
			tick_t captureBaseTicks = 0;
			for (const auto& target : m_targets)
			{
				if (target.midiClip == open.clip)
				{
					captureBaseTicks = target.captureBaseTicks;
					break;
				}
			}
			addCapturedNote(open.clip.data(), open.pos,
				captureBaseTicks + length.getTicks() - open.absolutePos,
				open.key, open.channel, open.volume, open.panning);
		}
		m_openNotes.clear();
		// Deferred offs whose on never arrived are discarded with the take.
		m_closedNotes.clear();
		targets = std::move(m_targets);
		m_targets.clear();
		for (auto& target : targets)
		{
			if (target.midiClip)
			{
				if (target.ownsMidiClip)
				{
					target.midiClip->changeLength(length);
					// A started MIDI take owns its automatically created clip even
					// when no notes were captured. Only cancel-before-capture
					// (discardPrepared) may remove it.
				}
				else
				{
					// Existing Piano-Roll clips are grown after the take without
					// shrinking them. MidiClip::addNote() may not resize Pattern
					// clips for ordinary notes, and never reset a trimmed clip's
					// start offset here.
					auto* existing = target.midiClip.data();
					tick_t contentEnd = target.existingMidiContentEnd;
					for (const auto* note : existing->notes())
					{
						contentEnd = std::max(contentEnd, note->endPos().getTicks());
					}
					// Grow to contain notes added by this take, but never shrink a
					// manually sized clip. A locked/trimmed clip keeps its offset.
					if (contentEnd > target.existingMidiContentEnd
						&& contentEnd > target.existingMidiLength.getTicks())
					{
						const auto desiredLength = TimePos(
							TimePos(contentEnd).nextFullBar() * TimePos::ticksPerBar());
						existing->changeLength(std::max(target.existingMidiLength, desiredLength));
						if (existing->getTrack()->trackContainer() == Engine::patternStore())
						{
							Engine::patternStore()->updatePatternTrack(existing);
						}
					}
					existing->setStartTimeOffset(target.existingMidiStartOffset);
					existing->setAutoResize(target.existingMidiAutoResize);
				}
			}
			if (target.automationClip)
			{
				target.automationClip->setRecording(false);
				if (frames == 0) { delete target.automationClip.data(); }
				else
				{
					auto clipLength = automationLength;
					const auto& nodes = target.automationClip->getTimeMap();
					if (!nodes.isEmpty())
					{
						clipLength = std::max(clipLength, TimePos(nodes.lastKey() + 1));
					}
					target.automationClip->changeLength(clipLength);
				}
			}
			target.midiClip = nullptr;
			target.automationClip = nullptr;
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
	m_captureLead.store(0, std::memory_order_relaxed);
	m_captureBaseTicks = 0;
	m_transportClip = nullptr;
	m_transportClipOriginTicks.store(0, std::memory_order_relaxed);
	m_transportLoopStart.store(0, std::memory_order_relaxed);
	m_transportLoopLength.store(0, std::memory_order_relaxed);
	m_foldTransportLoop.store(false, std::memory_order_release);
	m_quantizeTicks = 0;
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
	std::vector<PendingNote> pending;
	{
		// Freeze the window, drain producers, and make the session ineligible
		// for new commits atomically. Committing happens after the lock so clip
		// notes are added on the UI thread without blocking MIDI producers.
		const auto lock = std::lock_guard{m_noteMutex};
		pending.swap(m_pendingNotes);
		m_phase.store(Phase::Idle, std::memory_order_release);
	}
	commitNotes(pending, true);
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


void RecordingSession::noteOn(InstrumentTrack* track, const Note& note, f_cnt_t sampleOffset,
	MidiEvent::InputTimestamp inputTimestamp)
{
	if (!track || !isArmed(track)) { return; }
	const auto arrival = m_clock.load(std::memory_order_acquire) + sampleOffset;
	if (m_phase.load(std::memory_order_acquire) == Phase::WaitingForTrigger)
	{
		auto* engine = Engine::audioEngine();
		const auto period = engine ? engine->framesPerPeriod() : sampleOffset;
		beginCapture(inputSample(inputTimestamp, arrival), std::min(sampleOffset, period));
	}
	PendingNote pending{track, note.key(), note.midiChannel(), note.getVolume(), note.getPanning(), true,
		inputSample(inputTimestamp, arrival)};
	if (QThread::currentThread() != m_song->thread())
	{
		const auto lock = std::lock_guard{m_noteMutex};
		// A stop may have frozen the window while this producer was blocked on
		// the queue lock. Do not leak the event into the next take.
		if (m_phase.load(std::memory_order_acquire) == Phase::Idle) { return; }
		m_pendingNotes.push_back(pending);
		return;
	}
	commitNote(pending, false);
}


void RecordingSession::noteOff(InstrumentTrack* track, const Note& note, f_cnt_t sampleOffset,
	MidiEvent::InputTimestamp inputTimestamp)
{
	if (!track || !isArmed(track)) { return; }
	const auto arrival = m_clock.load(std::memory_order_acquire) + sampleOffset;
	PendingNote pending{track, note.key(), note.midiChannel(), note.getVolume(), note.getPanning(), false,
		inputSample(inputTimestamp, arrival)};
	if (QThread::currentThread() != m_song->thread())
	{
		const auto lock = std::lock_guard{m_noteMutex};
		if (m_phase.load(std::memory_order_acquire) == Phase::Idle) { return; }
		m_pendingNotes.push_back(pending);
		return;
	}
	commitNote(pending, false);
}


auto RecordingSession::inputSample(MidiEvent::InputTimestamp timestamp, std::uint64_t fallback) const -> std::uint64_t
{
	// Internal or synthetic events have no arrival time and keep using the
	// caller's sample offset. Backend timestamps map onto the shared session
	// sample clock instead, which is why they survive cross-thread queuing.
	if (timestamp != MidiEvent::InputTimestamp{})
	{
		if (auto* engine = Engine::audioEngine())
		{
			if (const auto sample = engine->inputSampleForTime(timestamp)) { return *sample; }
		}
	}
	return fallback;
}


auto RecordingSession::clipPosition(tick_t absoluteTick, bool foldTransportLoop) const -> tick_t
{
	if (!foldTransportLoop) { return absoluteTick; }
	const auto loopStart = m_transportLoopStart.load(std::memory_order_acquire);
	const auto loopLength = m_transportLoopLength.load(std::memory_order_acquire);
	if (loopLength <= 0) { return absoluteTick; }
	auto relative = (absoluteTick - loopStart) % loopLength;
	if (relative < 0) { relative += loopLength; }
	return loopStart + relative;
}


void RecordingSession::commitNotes(std::vector<PendingNote>& notes, bool allowFrozenWindow)
{
	if (notes.empty()) { return; }
	// Producers enqueue across callbacks, so delivery order is not event order.
	// Keep equal-time note-ons ahead of note-offs so zero-length pairs still
	// close legally.
	std::stable_sort(notes.begin(), notes.end(), [](const PendingNote& a, const PendingNote& b) {
		if (a.sample != b.sample) { return a.sample < b.sample; }
		return a.on && !b.on;
	});
	for (const auto& note : notes) { commitNote(note, allowFrozenWindow); }
}


void RecordingSession::commitNote(const PendingNote& pending, bool allowFrozenWindow)
{
	if (!pending.track || (!allowFrozenWindow && !isCapturing())) { return; }
	const auto sample = pending.sample;
	const auto start = m_captureStart.load(std::memory_order_acquire);
	const auto stop = m_captureStop.load(std::memory_order_acquire);
	if (sample < start || sample >= stop) { return; }

	Target* target = nullptr;
	for (auto& candidate : m_targets)
	{
		if (candidate.track == pending.track) { target = &candidate; break; }
	}
	MidiClip* clip = target ? target->midiClip.data() : nullptr;
	if (!clip) { return; }

	const auto framesPerTick = Engine::framesPerTick(sampleRate());
	const auto captureTicks = TimePos::fromFrames(sample - start, framesPerTick).getTicks();
	const auto absolutePos = target->captureBaseTicks + captureTicks;
	const auto pos = clipPosition(absolutePos, target->foldTransportLoop);
	if (pending.on)
	{
		// Notes played before an existing clip starts are not part of it.
		if (pos < 0) { return; }
		// A note-off may have arrived before its note-on across threads. Pair
		// with the earliest deferred off at or after this on.
		auto closed = m_closedNotes.end();
		for (auto it = m_closedNotes.begin(); it != m_closedNotes.end(); ++it)
		{
			if (it->clip != clip || it->key != pending.key || it->channel != pending.channel
				|| it->absolutePos < absolutePos)
			{
				continue;
			}
			if (closed == m_closedNotes.end() || it->absolutePos < closed->absolutePos) { closed = it; }
		}
		if (closed != m_closedNotes.end())
		{
			addCapturedNote(clip, pos, closed->absolutePos - absolutePos, pending.key,
				pending.channel, pending.volume, pending.panning);
			m_closedNotes.erase(closed);
			return;
		}
		m_openNotes.push_back({clip, pending.key, pending.channel, pos,
			absolutePos, pending.volume, pending.panning});
		return;
	}
	auto found = m_openNotes.end();
	for (auto it = m_openNotes.begin(); it != m_openNotes.end(); ++it)
	{
		if (it->clip != clip || it->key != pending.key || it->channel != pending.channel
			|| it->absolutePos > absolutePos)
		{
			continue;
		}
		// Close the earliest note still open at this timestamp.
		if (found == m_openNotes.end() || it->absolutePos < found->absolutePos) { found = it; }
	}
	if (found == m_openNotes.end())
	{
		// The matching on may still be queued behind this event, or in a later
		// service batch. Keep the off so ordering cannot discard it.
		m_closedNotes.push_back({clip, pending.key, pending.channel, absolutePos});
		return;
	}
	addCapturedNote(clip, found->pos, absolutePos - found->absolutePos, found->key,
		found->channel, found->volume, found->panning);
	m_openNotes.erase(found);
}


void RecordingSession::addCapturedNote(MidiClip* clip, tick_t pos, tick_t length, int key,
	int channel, volume_t volume, panning_t panning)
{
	Note note(TimePos(std::max(length, tick_t{1})), TimePos(pos), key, volume, panning);
	if (m_quantizeTicks > 0)
	{
		note.quantizeLength(m_quantizeTicks);
		note.quantizePos(m_quantizeTicks);
	}
	note.setMidiChannel(channel);
	clip->addNote(note, false);
}


void RecordingSession::updateTargets()
{
	if (!isCapturing()) { return; }
	const auto start = m_captureStart.load(std::memory_order_acquire);
	const auto end = m_clock.load(std::memory_order_acquire);
	if (end <= start) { return; }
	const auto framesPerTick = Engine::framesPerTick(sampleRate());
	const auto elapsed = end - start;
	const auto midiLength = std::max(TimePos(1), TimePos::fromFrames(elapsed, framesPerTick));
	// Keep at least one bar of automation ahead of the audio thread so a stalled
	// service timer can never make Song::processAutomations drop samples.
	const auto automationTicks = TimePos::fromFrames(
		elapsed + m_captureLead.load(std::memory_order_acquire), framesPerTick).getTicks()
		+ TimePos::ticksPerBar();
	const auto automationLength = TimePos(std::max<tick_t>(1, automationTicks));

	for (const auto& target : m_targets)
	{
		if (target.midiClip && target.ownsMidiClip)
		{
			target.midiClip->changeLength(std::max(target.midiClip->length(), midiLength));
		}
		if (target.automationClip)
		{
			target.automationClip->changeLength(std::max(target.automationClip->length(), automationLength));
		}
	}
}


void RecordingSession::service()
{
	std::vector<PendingNote> pending;
	bool allowFrozenWindow = false;
	{
		const auto lock = std::lock_guard{m_noteMutex};
		allowFrozenWindow = m_phase.load(std::memory_order_acquire) == Phase::Capturing;
		pending.swap(m_pendingNotes);
	}
	// Sorting and clip edits stay outside the queue lock. The permission
	// captured under the lock lets a batch drained just before stop still
	// commit against stop's frozen window.
	commitNotes(pending, allowFrozenWindow);
	updateTargets();
	m_song->flushPlaybackStateNotification();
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


void RecordingSession::observeTransportLoop(tick_t loopStart, tick_t loopEnd)
{
	if (!isCapturing() || !m_foldTransportLoop.load(std::memory_order_acquire)) { return; }
	const auto origin = m_transportClipOriginTicks.load(std::memory_order_acquire);
	loopStart -= origin;
	loopEnd -= origin;
	const auto length = loopEnd > loopStart ? loopEnd - loopStart : tick_t{0};
	m_transportLoopStart.store(loopStart, std::memory_order_release);
	m_transportLoopLength.store(length, std::memory_order_release);
}


void RecordingSession::notifyLoopWrap()
{
	// Selected-clip takes fold positions into the looping Pattern/Song window,
	// so a wrap is expected. New-clip takes cannot rewind their sample clock.
	if (isCapturing() && !m_foldTransportLoop.load(std::memory_order_acquire))
	{
		m_loopError.store(true, std::memory_order_release);
	}
}


} // namespace mxm
