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
	//! Transport that plays the material being recorded into. Song is the
	//! full song, Pattern plays the current pattern in the Pattern-Editor and
	//! MidiClip plays one clip in the Piano-Roll.
	enum class Transport { Song, Pattern, MidiClip };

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
	//! Records into an existing clip instead of creating a clip for the armed
	//! track. @a transport selects the playback that accompanies the take; the
	//! clip itself stays selected and is never replaced or removed by cancel.
	//! @a quantizeTicks applies the Piano-Roll's automatic quantization to the
	//! captured notes when non-zero.
	auto start(MidiClip* clip, Transport transport, ArmMode mode = ArmMode::Immediate,
		tick_t quantizeTicks = 0) -> bool;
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

	//! Hardware I/O latency in frames: explicit override if set (>= 0), otherwise
	//! queried from the active AudioDevice::hardwareLatencyFrames().
	auto hardwareLatencyFrames() const -> int;
	//! Sets an explicit hardware latency override in frames, or passes < 0 to auto-query.
	void setHardwareLatencyFrames(int frames);
	//! Net playback-graph PDC offset for capturing onto @a track (in samples):
	//! - Unmonitored audio capture uses Master playback latency (totalLatencySamples).
	//! - Monitored audio and live MIDI instruments hear their own pathLatencyToMaster(),
	//!   so only max(0, masterLatency - pathLatencyToMaster) applies (0 when reaching Master).
	//! - Automation and null track use 0 graph PDC offset.
	auto graphLatencyFrames(const Track* track = nullptr) const -> f_cnt_t;
	//! Combined hardware + per-track graph latency applied once for overdub alignment.
	auto totalLatencyFrames(const Track* track = nullptr) const -> f_cnt_t;
	//! Playback frame where a take for @a track is placed. Latency is applied once, here.
	auto clipStartFrame(const Track* track = nullptr) const -> f_cnt_t;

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
	//! Observes the transport loop currently used by Song::processNextBuffer().
	//! Called from the audio thread with atomics only so loop changes during a
	//! take cannot leave captured notes folded into a stale window.
	void observeTransportLoop(tick_t loopStart, tick_t loopEnd);
	void notifyLoopWrap();

private:
	struct Target
	{
		QPointer<Track> track;
		QPointer<MidiClip> midiClip;
		QPointer<AutomationClip> automationClip;
		//! False when the target is an existing Piano-Roll clip. Only clips
		//! created by the session may be resized, removed or discarded.
		bool ownsMidiClip = true;
		//! Existing clips are grown only after the take. Their auto-resize,
		//! length and start offset are restored so adding notes cannot reset a
		//! manually trimmed clip.
		bool existingMidiAutoResize = true;
		TimePos existingMidiLength;
		TimePos existingMidiStartOffset;
		tick_t existingMidiContentEnd = 0;
		//! Clip-local capture origin; new clips use tick zero.
		tick_t captureBaseTicks = 0;
	};
	struct OpenNote
	{
		QPointer<MidiClip> clip;
		int key = 0;
		int channel = 0;
		tick_t pos = 0;
		//! Capture-clock position before transport looping is applied.
		tick_t absolutePos = 0;
		//! Clip-local capture origin, so finalization can size the note.
		tick_t captureBaseTicks = 0;
		volume_t volume = 0;
		panning_t panning = 0;
	};
	struct ClosedNote
	{
		QPointer<MidiClip> clip;
		int key = 0;
		int channel = 0;
		//! Capture-clock position before transport looping is applied.
		tick_t absolutePos = 0;
	};
	struct PendingNote
	{
		QPointer<InstrumentTrack> track;
		int key = 0;
		int channel = 0;
		volume_t volume = 0;
		panning_t panning = 0;
		bool on = true;
		//! Session sample resolved once on arrival. Mapping the input timestamp
		//! at enqueue time keeps ordering and window checks stable across the
		//! producer/service boundary.
		std::uint64_t sample = 0;
	};

	void beginCapture(std::uint64_t sample, f_cnt_t playbackSkip);
	void engagePrepared(f_cnt_t playbackSkip);
	void discardPrepared();
	void updateTargets();
	void finalize();
	auto startTargets(ArmMode mode, MidiClip* clip, Transport transport,
		tick_t quantizeTicks) -> bool;
	auto clipPosition(tick_t absoluteTick) const -> tick_t;
	//! Sorts a drained producer batch and commits it outside the queue lock.
	//! @a allowFrozenWindow lets stop commit after transitioning to Idle while
	//! still bounding notes by the frozen capture window.
	void commitNotes(std::vector<PendingNote>& notes, bool allowFrozenWindow);
	void commitNote(const PendingNote& note, bool allowFrozenWindow);
	void enqueueNote(InstrumentTrack* track, const Note& note, f_cnt_t sampleOffset,
		MidiEvent::InputTimestamp inputTimestamp, bool on);
	void addCapturedNote(MidiClip* clip, tick_t pos, tick_t length, int key, int channel,
		volume_t volume, panning_t panning);
	auto inputSample(MidiEvent::InputTimestamp timestamp, std::uint64_t fallback) const -> std::uint64_t;
	auto sampleRate() const -> sample_rate_t;

	Song* m_song;
	std::vector<Target> m_arms;
	std::vector<Target> m_targets;
	std::vector<OpenNote> m_openNotes;
	std::vector<ClosedNote> m_closedNotes;
	std::vector<PendingNote> m_pendingNotes;
	mutable std::mutex m_noteMutex;
	mutable std::mutex m_armMutex;

	std::atomic<Phase> m_phase{Phase::Idle};
	std::atomic<std::uint64_t> m_clock{0};
	std::atomic<std::uint64_t> m_captureStart{0};
	std::atomic<std::uint64_t> m_captureStop{0};
	std::atomic<f_cnt_t> m_countInRemaining{0};
	//! Frames between the take's clip origin and the transport at capture start.
	std::atomic<f_cnt_t> m_captureLead{0};
	std::atomic<int> m_latencyFrames{-1};
	std::atomic_bool m_gated{false};
	std::atomic_bool m_loopError{false};
	std::atomic_bool m_loopErrorReported{false};
	std::atomic_bool m_stateDirty{false};
	f_cnt_t m_playbackFrame = 0;
	//! Transport mode and clip that accompany an existing-clip take.
	Transport m_transport = Transport::Song;
	QPointer<MidiClip> m_transportClip;
	//! Clip-local origin used to translate Song loop points into clip ticks.
	std::atomic<tick_t> m_transportClipOriginTicks{0};
	//! Live transport-coordinate loop window; zero length means no loop.
	std::atomic<tick_t> m_transportLoopStart{0};
	std::atomic<tick_t> m_transportLoopLength{0};
	std::atomic_bool m_foldTransportLoop{false};
	QPointer<MidiClip> m_quantizeClip;
	tick_t m_quantizeTicks = 0;
	bool m_prepared = false;
};

} // namespace mxm

#endif
