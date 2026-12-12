/*
 * RecordingSession.h - shared MIDI/audio recording session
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

#ifndef MXM_RECORDING_SESSION_H
#define MXM_RECORDING_SESSION_H

#include <atomic>
#include <cstdint>
#include <mutex>
#include <vector>

#include <QPointer>

#include "MxmTypes.h"
#include "MidiEvent.h"
#include "TimePos.h"
#include "mxm_export.h"

class QString;

namespace mxm
{

class AutomationClip;
class InstrumentTrack;
class MidiClip;
class Note;
class SampleTrack;
class Song;
class Track;

//! Shared arming, count-in and sample-clock capture for MIDI, audio and
//! automation. Arming is persistent and does not start a take. One transport
//! start runs every armed target on the same sample clock.
class MXM_EXPORT RecordingSession
{
public:
	enum class Phase { Idle, Ready, CountingIn, WaitingForTrigger, Starting, Capturing };
	enum class ArmMode { Immediate, CountIn, InputTrigger };

	static constexpr int DefaultCountInSeconds = 3;
	static constexpr float InputTriggerThreshold = 0.025f;

	struct Slice
	{
		f_cnt_t skip = 0;
		f_cnt_t count = 0;
	};

	explicit RecordingSession(Song* song);
	~RecordingSession();
	RecordingSession(const RecordingSession&) = delete;
	RecordingSession& operator=(const RecordingSession&) = delete;

	void setArmed(Track* track, bool armed);
	auto isArmed(const Track* track) const -> bool;
	auto armedCount() const -> int;

	auto phase() const -> Phase { return m_phase.load(std::memory_order_acquire); }
	auto isActive() const -> bool { return phase() != Phase::Idle; }
	auto isCapturing() const -> bool { return phase() == Phase::Capturing; }

	//! Starts the armed group immediately, after a count-in, or on an input trigger.
	auto start(ArmMode mode = ArmMode::Immediate) -> bool;
	void cancel();
	void stop();

	//! Advances the shared sample clock. Safe from the audio thread: no allocation.
	void advance(f_cnt_t frames);
	//! A peak on an armed input-trigger source starts the whole group at that sample.
	void pollInputTriggers();
	//! Commits MIDI notes queued from another thread.
	void service();

	auto sampleClock() const -> std::uint64_t { return m_clock.load(std::memory_order_acquire); }
	auto captureStartSample() const -> std::uint64_t { return m_captureStart.load(std::memory_order_acquire); }
	auto captureStopSample() const -> std::uint64_t { return m_captureStop.load(std::memory_order_acquire); }
	auto countInFramesRemaining() const -> f_cnt_t { return m_countInRemaining.load(std::memory_order_acquire); }
	auto countInFrames() const -> f_cnt_t;
	auto countInSecondsRemaining() const -> int;
	auto beatInBar() const -> int;
	auto beatsPerBar() const -> int;

	auto hardwareLatencyFrames() const -> int { return m_latencyFrames.load(std::memory_order_relaxed); }
	void setHardwareLatencyFrames(int frames);
	//! Playback frame where takes are placed. Latency is applied once, here.
	auto clipStartFrame() const -> f_cnt_t;

	//! Closes the capture window without finalizing, so a straddling block can be trimmed.
	void closeAt(std::uint64_t sample);

	auto slice(std::uint64_t blockStart, f_cnt_t frames) const -> Slice;
	//! Queues a note for capture. When @a inputTimestamp was supplied by the
	//! input backend it is mapped onto the session sample clock; otherwise
	//! @a sampleOffset on the current sample clock is used.
	void noteOn(InstrumentTrack* track, const Note& note, f_cnt_t sampleOffset,
		MidiEvent::InputTimestamp inputTimestamp = {});
	void noteOff(InstrumentTrack* track, const Note& note, f_cnt_t sampleOffset,
		MidiEvent::InputTimestamp inputTimestamp = {});
	auto midiClip(const InstrumentTrack* track) const -> MidiClip*;
	void notifyLoopWrap();

private:
	struct Target
	{
		QPointer<Track> track;
		QPointer<MidiClip> midiClip;
		QPointer<AutomationClip> automationClip;
	};
	struct OpenNote
	{
		QPointer<MidiClip> clip;
		int key = 0;
		int channel = 0;
		TimePos pos;
		volume_t volume = 0;
		panning_t panning = 0;
	};
	struct PendingNote
	{
		QPointer<InstrumentTrack> track;
		int key = 0;
		int channel = 0;
		volume_t volume = 0;
		panning_t panning = 0;
		bool on = true;
		//! Session sample from the arrival sample clock and offset, used when
		//! the event carries no input timestamp.
		std::uint64_t arrivalSample = 0;
		MidiEvent::InputTimestamp inputTimestamp{};
	};

	void beginCapture(std::uint64_t sample, f_cnt_t playbackSkip);
	void engagePrepared(f_cnt_t playbackSkip);
	void discardPrepared();
	void updateTargets();
	void finalize();
	void commitNote(const PendingNote& note);
	auto inputSample(MidiEvent::InputTimestamp timestamp, std::uint64_t fallback) const -> std::uint64_t;
	auto sampleRate() const -> sample_rate_t;
	auto armedTargets() const -> std::vector<Target>;

	Song* m_song;
	std::vector<Target> m_arms;
	std::vector<Target> m_targets;
	std::vector<OpenNote> m_openNotes;
	std::vector<PendingNote> m_pendingNotes;
	mutable std::mutex m_armMutex;

	std::atomic<Phase> m_phase{Phase::Idle};
	std::atomic<std::uint64_t> m_clock{0};
	std::atomic<std::uint64_t> m_captureStart{0};
	std::atomic<std::uint64_t> m_captureStop{0};
	std::atomic<f_cnt_t> m_countInRemaining{0};
	//! Frames between the take's clip origin and the transport at capture start.
	std::atomic<f_cnt_t> m_captureLead{0};
	std::atomic<int> m_latencyFrames{0};
	std::atomic_bool m_gated{false};
	std::atomic_bool m_loopError{false};
	std::atomic_bool m_loopErrorReported{false};
	std::atomic_bool m_stateDirty{false};
	f_cnt_t m_playbackFrame = 0;
	bool m_prepared = false;
};

} // namespace mxm

#endif
