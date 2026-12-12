/*
 * RecordingSessionTest.cpp - shared MIDI/audio recording session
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

#include <QtTest>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <memory>
#include <optional>
#include <thread>
#include <vector>

#include "AudioChannelLayout.h"
#include "AudioEngine.h"
#include "AudioInputSource.h"
#include "AutomatableModel.h"
#include "AutomationClip.h"
#include "AutomationTrack.h"
#include "Engine.h"
#include "InstrumentTrack.h"
#include "MidiClip.h"
#include "MidiEvent.h"
#include "MidiPort.h"
#include "Note.h"
#include "SampleBuffer.h"
#include "SampleClip.h"
#include "SampleTrack.h"
#include "Song.h"

using namespace mxm;

namespace
{

struct TrackSpec
{
	ch_cnt_t channels;
	AudioChannelLayout layout;
};

const auto kSpecs = std::array<TrackSpec, 8>{{
	{1, AudioChannelLayout::mono()},
	{2, AudioChannelLayout::stereo()},
	{6, AudioChannelLayout::discrete(6)},
	{1, AudioChannelLayout::mono()},
	{2, AudioChannelLayout::stereo()},
	{4, AudioChannelLayout::discrete(4)},
	{1, AudioChannelLayout::mono()},
	{2, AudioChannelLayout::stereo()},
}};

// An explicit, non-zero steady-clock point keeps synthetic timestamps out of
// the "no timestamp" sentinel domain without touching the real clock.
auto syntheticInputAnchor() -> MidiEvent::InputTimestamp
{
	return MidiEvent::InputTimestamp{} + std::chrono::hours(2);
}

auto framesForTicks(int ticks) -> f_cnt_t
{
	const auto rate = Engine::audioEngine()->outputSampleRate();
	// Land one frame inside the requested tick. Recording converts frames to
	// ticks by truncation, so rounding a fractional tick boundary down would
	// otherwise place the event one tick early.
	return static_cast<f_cnt_t>(std::ceil(
		static_cast<double>(ticks) * Engine::framesPerTick(rate))) + 1;
}

auto timestampForFrames(MidiEvent::InputTimestamp origin, f_cnt_t frames)
	-> MidiEvent::InputTimestamp
{
	const auto rate = Engine::audioEngine()->outputSampleRate();
	return origin + std::chrono::nanoseconds{std::llround(
		static_cast<double>(frames) * 1'000'000'000.0 / static_cast<double>(rate))};
}

auto noteWithKey(const MidiClip* clip, int key) -> const Note*
{
	for (const auto* note : clip->notes())
	{
		if (note->key() == key) { return note; }
	}
	return nullptr;
}

//! Whether @a clip holds a @a key note at @a pos running for @a length ticks.
auto noteMatches(const MidiClip* clip, int key, tick_t pos, tick_t length) -> bool
{
	const auto* note = noteWithKey(clip, key);
	return note && note->pos().getTicks() == pos && note->length().getTicks() == length;
}

// The transport retains a raw MidiClip pointer while in MidiClip play mode.
// Stop it before a stack-owned clip goes away, including on early test failure.
struct StopTransportOnExit
{
	Song* song = nullptr;
	~StopTransportOnExit()
	{
		if (song) { song->stop(); }
	}
};

//! An input-bound sample track, armed for the fixture's lifetime so a
//! stack-owned track never outlives its arm.
struct AudioTake
{
	AudioTake(Song* song, quint64 id, ch_cnt_t channels, const QString& name)
		: m_song(song), track(song), id(id)
	{
		auto* engine = Engine::audioEngine();
		engine->registerTrackInput(id, name, channels);
		track.bindCaptureSource(id, makeAudioInputSource(
			QStringLiteral("test:") + name, name, channels, {}));
		m_song->recording().setArmed(&track, true);
	}
	~AudioTake() { disarm(); }
	AudioTake(const AudioTake&) = delete;
	AudioTake& operator=(const AudioTake&) = delete;

	void disarm() { m_song->recording().setArmed(&track, false); }

	Song* m_song;
	SampleTrack track;
	quint64 id;
};

//! An armed instrument track, disarmed automatically when it leaves scope.
struct MidiTake
{
	explicit MidiTake(Song* song) : m_song(song), track(song)
	{
		m_song->recording().setArmed(&track, true);
	}
	~MidiTake() { m_song->recording().setArmed(&track, false); }
	MidiTake(const MidiTake&) = delete;
	MidiTake& operator=(const MidiTake&) = delete;

	//! Starts a take and returns the clip the session creates for it.
	auto start(RecordingSession::ArmMode mode = RecordingSession::ArmMode::Immediate)
		-> MidiClip*
	{
		return m_song->recording().start(mode) ? m_song->recording().midiClip(&track)
			: nullptr;
	}

	Song* m_song;
	InstrumentTrack track;
};

//! One registered and armed input per kSpecs entry.
auto makeEightInputs(Song* song, quint64 firstId)
	-> std::array<std::unique_ptr<AudioTake>, 8>
{
	auto takes = std::array<std::unique_ptr<AudioTake>, 8>{};
	for (auto index = std::size_t{0}; index < takes.size(); ++index)
	{
		takes[index] = std::make_unique<AudioTake>(song, firstId + index,
			kSpecs[index].channels, QStringLiteral("input %1").arg(index));
	}
	return takes;
}

//! Skips the remaining count-in and returns the take's capture origin.
auto beginCapture(Song* song) -> std::uint64_t
{
	auto& session = song->recording();
	session.advance(session.countInFrames());
	return session.captureStartSample();
}

//! Freezes the take at @a stop, renders the closing block and finalizes it.
void finishCapture(Song* song, std::uint64_t stop)
{
	auto& session = song->recording();
	session.closeAt(stop);
	Engine::audioEngine()->renderNextPeriod();
	session.stop();
}

//! Queues a matched note-on/note-off pair for @a key.
void recordNote(RecordingSession& session, InstrumentTrack* track, int key,
	f_cnt_t onOffset, f_cnt_t offOffset, MidiEvent::InputTimestamp onStamp = {},
	MidiEvent::InputTimestamp offStamp = {})
{
	const Note note(TimePos(1), TimePos(), key, 100);
	session.noteOn(track, note, onOffset, onStamp);
	session.noteOff(track, note, offOffset, offStamp);
}

//! Commits a timestamped note @a q frames after a capture boundary that lies
//! @a onset frames into the block starting at @a blockTime, then finalizes.
void recordBoundaryNote(Song* song, InstrumentTrack& midi,
	MidiEvent::InputTimestamp blockTime, f_cnt_t onset, f_cnt_t q,
	std::uint64_t captureStart)
{
	auto& session = song->recording();
	const auto onTime = timestampForFrames(blockTime, onset + q);
	const auto offTime = timestampForFrames(blockTime, onset + q + framesForTicks(4));
	// Let the session clock pass the injected arrival so note commits see a
	// normal past event rather than a sample ahead of the clock.
	session.advance(framesForTicks(16));
	recordNote(session, &midi, 60, 0, 0, onTime, offTime);
	const auto stopSample = captureStart + static_cast<std::uint64_t>(
		q + framesForTicks(4) + 8);
	session.closeAt(stopSample);
	// The capture clock must reach the frozen stop before finalization can
	// size the clips to cover the committed note.
	if (session.sampleClock() < stopSample)
	{
		session.advance(static_cast<f_cnt_t>(stopSample - session.sampleClock()));
	}
	session.stop();
}

//! The first capture clip's audio buffer, or null when the take made no clip.
auto capturedBuffer(SampleTrack& track) -> std::shared_ptr<const SampleBuffer>
{
	auto* clip = static_cast<SampleClip*>(track.getClip(0));
	return clip ? clip->sample().buffer() : nullptr;
}

void pushChunks(AudioEngine* engine, quint64 id, ch_cnt_t channels, std::uint64_t start,
	f_cnt_t frames, f_cnt_t chunk, std::uint64_t impulse, float mark, float scale = 0.05f)
{
	std::vector<std::vector<float>> channelsData(channels);
	auto sent = f_cnt_t{0};
	while (sent < frames)
	{
		const auto count = std::min(chunk, frames - sent);
		std::vector<const float*> pointers(channels);
		for (ch_cnt_t channel = 0; channel < channels; ++channel)
		{
			channelsData[channel].assign(count, scale * static_cast<float>(channel + 1));
			pointers[channel] = channelsData[channel].data();
		}
		for (f_cnt_t frame = 0; frame < count; ++frame)
		{
			if (start + sent + frame == impulse) { channelsData[0][frame] = mark; }
		}
		engine->pushTrackInputFrames(id, {pointers.data(), channels, count}, start + sent);
		sent += count;
	}
}

} // namespace

class RecordingSessionTest : public QObject
{
	Q_OBJECT

private slots:
	void initTestCase()
	{
		Engine::init(true);
		song = Engine::getSong();
		engine = Engine::audioEngine();
	}
	void cleanupTestCase() { Engine::destroy(); }

	void init()
	{
		// Tests render periods explicitly and use stack-owned tracks. Exclude the
		// dummy device thread until those tracks have been destroyed.
		guard.emplace(engine->requestChangesGuard());
		song->stop();
		song->clearErrors();
		song->recording().setHardwareLatencyFrames(0);
	}
	void cleanup() { guard.reset(); }

	void CountIn_GatesCaptureAndCancelIsEmpty()
	{
		auto take = AudioTake{song, quint64{0x5001}, 1, QStringLiteral("count-in")};
		QVERIFY(song->recording().start(RecordingSession::ArmMode::CountIn));
		QCOMPARE(song->recording().phase(), RecordingSession::Phase::CountingIn);
		QCOMPARE(song->recording().isCapturing(), false);
		QCOMPARE(song->recording().countInFrames(), f_cnt_t{3} * engine->outputSampleRate());

		const auto loud = std::vector<float>(32, 0.9f);
		const float* pointer = loud.data();
		engine->pushTrackInputFrames(take.id, {&pointer, 1, 32}, 0);
		engine->renderNextPeriod();
		QCOMPARE(song->recording().isCapturing(), false);
		QCOMPARE(song->recording().phase(), RecordingSession::Phase::CountingIn);
		song->recording().cancel();
		QCOMPARE(song->recording().phase(), RecordingSession::Phase::Idle);
		QCOMPARE(take.track.numOfClips(), 0);
	}

	void Boundaries_EightTracksShareNonAlignedWindow()
	{
		const auto guard = engine->requestChangesGuard();
		constexpr auto length = f_cnt_t{137};
		const auto takes = makeEightInputs(song, quint64{0x5100});
		QVERIFY(song->recording().start(RecordingSession::ArmMode::CountIn));
		const auto captureStart = beginCapture(song);
		QCOMPARE(song->recording().isCapturing(), true);
		const auto origin = captureStart - 11;
		const auto impulse = captureStart + 40;

		for (auto index = std::size_t{0}; index < takes.size(); ++index)
		{
			pushChunks(engine, takes[index]->id, kSpecs[index].channels, origin, 180,
				f_cnt_t{13 + index * 5}, impulse, 0.8f);
		}
		finishCapture(song, captureStart + length);

		for (auto index = std::size_t{0}; index < takes.size(); ++index)
		{
			const auto buffer = capturedBuffer(takes[index]->track);
			QVERIFY(buffer);
			QCOMPARE(buffer->channels(), kSpecs[index].channels);
			QCOMPARE(buffer->frames(), length);
			QCOMPARE(buffer->sample(40, 0), 0.8f);
			if (kSpecs[index].channels > 1)
			{
				QVERIFY(buffer->sample(40, 1) != 0.8f);
			}
		}
	}

	void RepeatedTakes_DoNotShareAudio()
	{
		auto take = AudioTake{song, quint64{0x5002}, 1, QStringLiteral("repeat")};

		auto record = [&](float mark) {
			QVERIFY(song->recording().start(RecordingSession::ArmMode::CountIn));
			const auto start = beginCapture(song);
			const auto samples = std::vector<float>(16, mark);
			const float* pointer = samples.data();
			engine->pushTrackInputFrames(take.id, {&pointer, 1, 16}, start);
			finishCapture(song, start + 16);
		};
		record(0.2f);
		record(0.7f);
		QCOMPARE(take.track.numOfClips(), 2);
		const auto first = static_cast<SampleClip*>(take.track.getClip(0))->sample().buffer();
		const auto second = static_cast<SampleClip*>(take.track.getClip(1))->sample().buffer();
		QVERIFY(first && second);
		QCOMPARE(first->sample(0, 0), 0.2f);
		QCOMPARE(second->sample(0, 0), 0.7f);
	}

	void Midi_CountInGatesAndStartIsTickZero()
	{
		auto first = MidiTake{song};
		auto second = MidiTake{song};
		QVERIFY(song->recording().start(RecordingSession::ArmMode::CountIn));
		Note early(TimePos(1), TimePos(), 60, 100);
		song->recording().noteOn(&first.track, early, 0);
		song->recording().noteOff(&first.track, early, 8);
		QCOMPARE(song->recording().midiClip(&first.track)->notes().size(), 0u);

		beginCapture(song);
		QCOMPARE(song->recording().isCapturing(), true);
		Note chord(TimePos(1), TimePos(), 64, 100);
		chord.setMidiChannel(1);
		song->recording().noteOn(&first.track, chord, 0);
		Note other(TimePos(1), TimePos(), 67, 90);
		song->recording().noteOn(&second.track, other, 0);
		song->recording().noteOff(&first.track, chord, 32);
		song->recording().noteOff(&second.track, other, 32);
		const auto* firstNotes = &song->recording().midiClip(&first.track)->notes();
		const auto* secondNotes = &song->recording().midiClip(&second.track)->notes();
		QCOMPARE(firstNotes->size(), 1u);
		QCOMPARE(secondNotes->size(), 1u);
		QCOMPARE(firstNotes->front()->pos().getTicks(), 0);
		QCOMPARE(secondNotes->front()->pos().getTicks(), 0);
		QCOMPARE(firstNotes->front()->key(), 64);
		QCOMPARE(secondNotes->front()->key(), 67);
		song->recording().stop();
	}

	void Automation_StartCreatesTargetedClip()
	{
		auto model = FloatModel{0.f, 0.f, 1.f, 0.001f};
		auto track = AutomationTrack{song};
		track.setAutomatableModel(&model);
		song->recording().setArmed(&track, true);
		QVERIFY(song->recording().start(RecordingSession::ArmMode::CountIn));

		QCOMPARE(track.numOfClips(), 1);
		auto* clip = dynamic_cast<AutomationClip*>(track.getClip(0));
		QVERIFY(clip);
		QCOMPARE(clip->isRecording(), false);
		QCOMPARE(clip->objects().size(), 0u);
		QCOMPARE(clip->firstObject(), static_cast<const AutomatableModel*>(&model));
		const auto expected = TimePos::fromFrames(song->recording().clipStartFrame(),
			Engine::framesPerTick(engine->outputSampleRate()));
		QCOMPARE(clip->startPosition().getTicks(), expected.getTicks());

		song->recording().advance(song->recording().countInFrames());
		QCOMPARE(clip->isRecording(), true);
		song->recording().advance(engine->framesPerPeriod());
		song->recording().cancel();
		QCOMPARE(song->recording().phase(), RecordingSession::Phase::Idle);
		QCOMPARE(clip->isRecording(), false);
		QCOMPARE(track.numOfClips(), 1);
		song->recording().setArmed(&track, false);
	}

	void Automation_CaptureSamplesAndGrowsLive()
	{
		song->setPlayPos(0, Song::PlayMode::None);
		song->setPlayPos(0, Song::PlayMode::Song);
		auto model = FloatModel{0.f, 0.f, 1.f, 0.001f};
		auto track = AutomationTrack{song};
		track.setAutomatableModel(&model);
		song->recording().setArmed(&track, true);
		QVERIFY(song->recording().start());
		auto* clip = dynamic_cast<AutomationClip*>(track.getClip(0));
		QVERIFY(clip);
		QVERIFY(clip->isRecording());
		const auto initialLength = clip->length().getTicks();

		model.setValue(0.25f);
		song->processNextBuffer();
		QCOMPARE(clip->valueAt(TimePos(0)), 0.25f);

		model.setValue(0.75f);
		for (auto period = 0; period < 4; ++period)
		{
			song->recording().advance(engine->framesPerPeriod());
			song->processNextBuffer();
		}
		auto sampled = false;
		for (auto it = clip->getTimeMap().cbegin(); it != clip->getTimeMap().cend(); ++it)
		{
			if (it.value().getInValue() == 0.75f) { sampled = true; break; }
		}
		QVERIFY(sampled);

		const auto barFrames = static_cast<f_cnt_t>(TimePos::ticksPerBar()
			* Engine::framesPerTick(engine->outputSampleRate()));
		song->recording().advance(barFrames);
		song->recording().service();
		QVERIFY(clip->length().getTicks() > initialLength);

		song->recording().stop();
		QCOMPARE(clip->isRecording(), false);
		QVERIFY(!clip->getTimeMap().isEmpty());
		QVERIFY(clip->length().getTicks() > clip->getTimeMap().lastKey());
		QCOMPARE(track.numOfClips(), 1);
		song->recording().setArmed(&track, false);
		song->stop();
	}

	void Midi_CaptureGrowsClipLive()
	{
		auto take = MidiTake{song};
		auto* clip = take.start(RecordingSession::ArmMode::CountIn);
		QVERIFY(clip);
		QCOMPARE(clip->length().getTicks(), 1);
		beginCapture(song);
		QCOMPARE(song->recording().isCapturing(), true);
		const auto initialLength = clip->length().getTicks();

		const auto barFrames = static_cast<f_cnt_t>(TimePos::ticksPerBar()
			* Engine::framesPerTick(engine->outputSampleRate()));
		song->recording().advance(barFrames);
		song->recording().service();
		QVERIFY(clip->length().getTicks() > initialLength);
		QVERIFY(clip->length().getTicks() <= TimePos::ticksPerBar() + 1);
		song->recording().stop();
		// A started MIDI take keeps its automatically created clip even when
		// no notes were captured.
		QCOMPARE(take.track.numOfClips(), 1);
		QCOMPARE(static_cast<MidiClip*>(take.track.getClip(0)), clip);
		QCOMPARE(clip->notes().size(), 0u);
	}

	void Midi_InputEventRecordsAcrossOutputChannel()
	{
		auto take = MidiTake{song};
		auto* port = take.track.midiPort();
		// Keep the test note outside the instrument's playback range. The real
		// input event still reaches recording, without requiring an audio voice.
		take.track.firstKeyModel()->setValue(65);
		port->setMode(MidiPort::Mode::Input);
		port->setInputChannel(0);
		port->setOutputChannel(2);
		auto* clip = take.start(RecordingSession::ArmMode::CountIn);
		QVERIFY(clip);
		beginCapture(song);
		QCOMPARE(song->recording().isCapturing(), true);

		// The incoming channel deliberately differs from the track's output
		// channel. MidiPort already accepted it through the input channel
		// filter, so the take must record it and keep its MIDI channel.
		constexpr auto channel = 4;
		port->processInEvent(MidiEvent(MidiNoteOn, channel, 64, 100), TimePos());
		port->processInEvent(MidiEvent(MidiNoteOff, channel, 64, 0), TimePos());
		song->recording().service();

		QCOMPARE(clip->notes().size(), 1u);
		QCOMPARE(clip->notes().front()->key(), 64);
		QCOMPARE(clip->notes().front()->midiChannel(), channel);
		song->recording().stop();
		QCOMPARE(take.track.numOfClips(), 1);
		QCOMPARE(static_cast<MidiClip*>(take.track.getClip(0)), clip);
	}

	void Midi_InputTimestampOverridesCoarseSampleOffset()
	{
		auto take = MidiTake{song};
		auto* clip = take.start();
		QVERIFY(clip);

		const auto anchor = syntheticInputAnchor();
		engine->setInputClockAnchor(song->recording().captureStartSample(), anchor);

		// The offset is only the coarse block-relative fallback. When a backend
		// timestamp exists it must decide the position instead.
		recordNote(song->recording(), &take.track, 60, framesForTicks(20),
			framesForTicks(40), timestampForFrames(anchor, framesForTicks(2)),
			timestampForFrames(anchor, framesForTicks(6)));
		song->recording().advance(framesForTicks(10));
		song->recording().service();

		QCOMPARE(clip->notes().size(), 1u);
		QVERIFY(noteMatches(clip, 60, 2, 4));
		song->recording().stop();
	}

	void Midi_ChordWithEqualTimestampsStaysSimultaneous()
	{
		auto take = MidiTake{song};
		auto* clip = take.start();
		QVERIFY(clip);

		const auto anchor = syntheticInputAnchor();
		engine->setInputClockAnchor(song->recording().captureStartSample(), anchor);
		const auto onStamp = timestampForFrames(anchor, 0);
		const auto offStamp = timestampForFrames(anchor, framesForTicks(8));

		const auto keys = std::array<int, 3>{{60, 64, 67}};
		for (const auto index : std::array<int, 3>{{1, 0, 2}})
		{
			Note note(TimePos(1), TimePos(), keys[index], 100);
			song->recording().noteOn(&take.track, note, 0, onStamp);
		}
		for (const auto index : std::array<int, 3>{{2, 1, 0}})
		{
			Note note(TimePos(1), TimePos(), keys[index], 100);
			song->recording().noteOff(&take.track, note, 0, offStamp);
		}
		song->recording().advance(framesForTicks(12));
		song->recording().service();

		QCOMPARE(clip->notes().size(), 3u);
		for (const auto key : keys)
		{
			QVERIFY(noteMatches(clip, key, 0, 8));
		}
		song->recording().stop();
	}

	void Midi_WorkerQueueIsDrainedByStop()
	{
		const auto guard = engine->requestChangesGuard();
		auto take = MidiTake{song};
		auto& session = song->recording();
		auto* clip = take.start();
		QVERIFY(clip);

		const auto anchor = syntheticInputAnchor();
		engine->setInputClockAnchor(session.captureStartSample(), anchor);
		std::thread worker([&]() {
			recordNote(session, &take.track, 60, 0, 0,
				timestampForFrames(anchor, framesForTicks(2)),
				timestampForFrames(anchor, framesForTicks(6)));
			session.noteOn(&take.track, Note(TimePos(1), TimePos(), 64, 100), 0,
				timestampForFrames(anchor, framesForTicks(2)));
		});
		worker.join();
		session.advance(framesForTicks(20));

		// Producers can run between service ticks. stop() freezes the capture
		// window and must drain what they queued before the take becomes
		// ineligible for commits; otherwise the final events disappear.
		session.stop();

		QCOMPARE(clip->notes().size(), 2u);
		QVERIFY(noteMatches(clip, 60, 2, 4));
		const auto* open = noteWithKey(clip, 64);
		QVERIFY(open);
		QCOMPARE(open->pos().getTicks(), 2);
		QCOMPARE(open->length().getTicks(), 18);
	}

	void Midi_EventsWithoutTimestampsUseSampleOffsets()
	{
		auto take = MidiTake{song};
		take.track.firstKeyModel()->setValue(100);
		take.track.lastKeyModel()->setValue(127);
		auto* clip = take.start();
		QVERIFY(clip);

		// Put a wildly different anchor in place: events without an arrival time
		// must ignore it and keep using the session sample clock plus offset.
		engine->setInputClockAnchor(100000, syntheticInputAnchor());

		// Bypass MidiPort: its ingress path intentionally stamps unstamped
		// backend events. This is the raw/internal fallback path.
		const auto onTicks = framesForTicks(2);
		const auto offTicks = framesForTicks(6);
		MidiEvent on(MidiNoteOn, 0, 60, 100);
		MidiEvent off(MidiNoteOff, 0, 60, 0);
		QVERIFY(!on.hasInputTimestamp());
		QVERIFY(!off.hasInputTimestamp());
		take.track.processInEvent(on, TimePos(), onTicks);
		take.track.processInEvent(off, TimePos(), offTicks);

		// The timestamped overload's default argument must keep the same path.
		recordNote(song->recording(), &take.track, 61, framesForTicks(3), framesForTicks(7));
		song->recording().advance(framesForTicks(10));
		song->recording().service();

		QCOMPARE(clip->notes().size(), 2u);
		QVERIFY(noteMatches(clip, 60, 2, 4));
		QVERIFY(noteMatches(clip, 61, 3, 4));
		song->recording().stop();
	}

	void Midi_CancelBeforeCaptureDiscardsEmptyClip()
	{
		auto take = MidiTake{song};
		QVERIFY(song->recording().start(RecordingSession::ArmMode::CountIn));
		QCOMPARE(take.track.numOfClips(), 1);
		song->recording().cancel();
		QCOMPARE(song->recording().phase(), RecordingSession::Phase::Idle);
		QCOMPARE(take.track.numOfClips(), 0);
	}

	void ExistingClip_StartRecordsIntoSelectedClip()
	{
		const auto guard = engine->requestChangesGuard();
		auto track = InstrumentTrack{song};
		const auto stopTransport = StopTransportOnExit{song};
		auto* clip = static_cast<MidiClip*>(track.createClip(TimePos(0)));
		QVERIFY(clip);
		clip->setAutoResize(false);
		clip->changeLength(TimePos(8));
		song->stop();
		song->setPlayPos(0, Song::PlayMode::MidiClip);

		// Naming the clip targets its track explicitly, without replacing the
		// selected clip with a session-created one.
		QCOMPARE(song->recording().armedCount(), 0);
		QVERIFY(song->recording().start(clip, RecordingSession::Transport::MidiClip));
		QCOMPARE(song->recording().phase(), RecordingSession::Phase::Capturing);
		QCOMPARE(song->recording().armedCount(), 1);
		QCOMPARE(song->recording().midiClip(&track), clip);
		QCOMPARE(track.numOfClips(), 1);

		recordNote(song->recording(), &track, 60, framesForTicks(2), framesForTicks(6));
		song->recording().advance(framesForTicks(16));
		song->recording().stop();

		QCOMPARE(clip->notes().size(), 1u);
		QVERIFY(noteMatches(clip, 60, 2, 4));
		QCOMPARE(track.numOfClips(), 1);
		QCOMPARE(clip->length().getTicks(), 8);
		QCOMPARE(clip->getAutoResize(), false);
		song->recording().setArmed(&track, false);
	}

	void ExistingClip_QuantizationOnlyAffectsSelectedClip()
	{
		const auto guard = Engine::audioEngine()->requestChangesGuard();
		auto selected = InstrumentTrack{song};
		auto other = InstrumentTrack{song};
		const auto stopTransport = StopTransportOnExit{song};
		auto* clip = static_cast<MidiClip*>(selected.createClip(TimePos(0)));
		song->stop();
		song->setPlayPos(0, Song::PlayMode::Song);
		song->recording().setArmed(&other, true);
		QVERIFY(song->recording().start(clip, RecordingSession::Transport::Song,
			RecordingSession::ArmMode::Immediate, 4));
		auto* otherClip = song->recording().midiClip(&other);
		QVERIFY(otherClip);
		for (auto* track : {&selected, &other})
		{
			recordNote(song->recording(), track, 60, framesForTicks(2), framesForTicks(9));
		}
		song->recording().advance(framesForTicks(16));
		song->recording().stop();
		QVERIFY(noteMatches(clip, 60, 4, 8));
		QVERIFY(noteMatches(otherClip, 60, 2, 7));
		song->recording().setArmed(&selected, false);
		song->recording().setArmed(&other, false);
	}

	void ExistingClip_LoopUsesTransportCoordinates()
	{
		const auto guard = Engine::audioEngine()->requestChangesGuard();
		auto track = InstrumentTrack{song};
		const auto stopTransport = StopTransportOnExit{song};
		auto* clip = static_cast<MidiClip*>(track.createClip(TimePos(192)));
		song->stop();
		song->setPlayPos(192, Song::PlayMode::Song);
		QVERIFY(song->recording().start(clip, RecordingSession::Transport::Song));
		song->recording().observeTransportLoop(192, 208);
		recordNote(song->recording(), &track, 60, framesForTicks(18), framesForTicks(22));
		song->recording().advance(framesForTicks(24));
		song->recording().stop();
		QVERIFY(noteMatches(clip, 60, 2, 4));
		song->recording().setArmed(&track, false);
	}

	void ExistingClip_CancelKeepsSelectedClip()
	{
		const auto guard = engine->requestChangesGuard();
		auto track = InstrumentTrack{song};
		const auto stopTransport = StopTransportOnExit{song};
		auto* clip = static_cast<MidiClip*>(track.createClip(TimePos(0)));
		QVERIFY(clip);
		clip->setAutoResize(false);
		clip->changeLength(TimePos(8));
		clip->setStartTimeOffset(TimePos(3));
		clip->addNote(Note(TimePos(1), TimePos(3), 62, 100), false);
		QCOMPARE(clip->notes().size(), 1u);
		song->stop();
		song->setPlayPos(0, Song::PlayMode::MidiClip);

		QVERIFY(song->recording().start(clip, RecordingSession::Transport::MidiClip,
			RecordingSession::ArmMode::CountIn));
		song->recording().cancel();
		QCOMPARE(song->recording().phase(), RecordingSession::Phase::Idle);
		QCOMPARE(track.numOfClips(), 1);
		QCOMPARE(static_cast<MidiClip*>(track.getClip(0)), clip);
		QCOMPARE(clip->notes().size(), 1u);
		QCOMPARE(clip->length().getTicks(), 8);
		QCOMPARE(clip->getAutoResize(), false);
		QCOMPARE(clip->startTimeOffset().getTicks(), 3);

		// Cancelling while capturing also stops the take without removing or
		// resizing the selected clip.
		QVERIFY(song->recording().start(clip, RecordingSession::Transport::MidiClip));
		recordNote(song->recording(), &track, 60, framesForTicks(1), framesForTicks(5));
		song->recording().advance(framesForTicks(8));
		song->recording().cancel();

		QCOMPARE(song->recording().phase(), RecordingSession::Phase::Idle);
		QCOMPARE(track.numOfClips(), 1);
		QCOMPARE(static_cast<MidiClip*>(track.getClip(0)), clip);
		QCOMPARE(clip->notes().size(), 2u);
		QCOMPARE(clip->length().getTicks(), 8);
		QCOMPARE(clip->getAutoResize(), false);
		QCOMPARE(clip->startTimeOffset().getTicks(), 3);
		song->recording().setArmed(&track, false);
	}

	void Trigger_StartsTheGroupTogether()
	{
		const auto guard = engine->requestChangesGuard();
		auto audio = AudioTake{song, quint64{0x5003}, 1, QStringLiteral("trigger")};
		auto midi = MidiTake{song};
		QVERIFY(song->recording().start(RecordingSession::ArmMode::InputTrigger));
		QCOMPARE(song->recording().phase(), RecordingSession::Phase::WaitingForTrigger);

		const auto quiet = std::vector<float>(10, 0.0f);
		const float* quietPointer = quiet.data();
		engine->pushTrackInputFrames(audio.id, {&quietPointer, 1, 10}, 50);
		engine->drainTrackInputFrames();
		song->recording().pollInputTriggers();
		QCOMPARE(song->recording().phase(), RecordingSession::Phase::WaitingForTrigger);

		auto peaked = std::vector<float>(8, 0.0f);
		peaked[3] = 0.5f;
		const float* peakedPointer = peaked.data();
		song->recording().advance(80);
		engine->pushTrackInputFrames(audio.id, {&peakedPointer, 1, 8}, 80);
		engine->drainTrackInputFrames();
		song->recording().pollInputTriggers();
		QCOMPARE(song->recording().phase(), RecordingSession::Phase::Capturing);
		QCOMPARE(song->recording().captureStartSample(), std::uint64_t{83});
		const auto playbackStart = song->getFrames();
		song->processNextBuffer();
		QCOMPARE(song->getFrames() - playbackStart, engine->framesPerPeriod() - 3);
		song->recording().advance(3);
		recordNote(song->recording(), &midi.track, 72, 0, 4);
		auto* clip = song->recording().midiClip(&midi.track);
		QVERIFY(clip);
		QCOMPARE(clip->notes().size(), 1u);
		QCOMPARE(clip->notes().front()->pos().getTicks(), 0);
		song->recording().stop();
	}

	void CountIn_NonAlignedBoundaryKeepsMidiOnAudio()
	{
		const auto guard = engine->requestChangesGuard();
		const auto period = engine->framesPerPeriod();
		auto audio = AudioTake{song, quint64{0x5a01}, 1, QStringLiteral("count-in alignment")};
		auto midi = MidiTake{song};
		song->setPlayPos(0, Song::PlayMode::None);
		song->setPlayPos(0, Song::PlayMode::Song);
		QVERIFY(song->recording().start(RecordingSession::ArmMode::CountIn));
		auto* midiClip = song->recording().midiClip(&midi.track);
		QVERIFY(midiClip);

		// Drive whole engine periods so the count-in ends inside one of them.
		while (song->recording().countInFramesRemaining() > period)
		{
			engine->renderNextPeriod();
		}
		const auto remaining = song->recording().countInFramesRemaining();
		QVERIFY(remaining > 0);
		if (remaining >= period)
		{
			song->recording().cancel();
			QSKIP("count-in boundary falls on an engine block boundary");
		}
		const auto countIn = song->recording().countInFrames();
		const auto blockStart = song->recording().sampleClock();
		QCOMPARE(blockStart + remaining, static_cast<std::uint64_t>(countIn));
		const auto blockTime = syntheticInputAnchor();
		// The engine publishes one correlation for the audio block. The boundary
		// sample is inside this block, not at its start.
		engine->setInputClockAnchor(blockStart, blockTime);

		const auto captureStart = static_cast<std::uint64_t>(countIn);
		const auto q = framesForTicks(8);
		pushChunks(engine, audio.id, 1, blockStart, remaining + q + 8, 137,
			captureStart + static_cast<std::uint64_t>(q), 0.9f);

		const auto playbackStart = song->getFrames();
		engine->renderNextPeriod();
		QCOMPARE(song->recording().isCapturing(), true);
		QCOMPARE(song->recording().captureStartSample(), captureStart);
		// Playback starts exactly at the intra-block count-in boundary once
		// competing render periods are excluded by the change guard.
		QCOMPARE(song->getFrames() - playbackStart, period - remaining);

		const auto eventTime = timestampForFrames(blockTime, remaining + q);
		const auto mapped = engine->inputSampleForTime(eventTime);
		QVERIFY(mapped.has_value());
		QCOMPARE(*mapped, captureStart + static_cast<std::uint64_t>(q));

		recordBoundaryNote(song, midi.track, blockTime, remaining, q, captureStart);

		QCOMPARE(midiClip->notes().size(), 1u);
		QVERIFY(noteMatches(midiClip, 60, 8, 4));
		const auto buffer = capturedBuffer(audio.track);
		QVERIFY(buffer);
		QCOMPARE(buffer->frames(), q + 8);
		QCOMPARE(buffer->sample(0, 0), 0.05f);
		QCOMPARE(buffer->sample(q, 0), 0.9f);
	}

	void Trigger_NonAlignedStartKeepsMidiOnAudio()
	{
		const auto guard = engine->requestChangesGuard();
		const auto period = engine->framesPerPeriod();
		auto audio = AudioTake{song, quint64{0x5a02}, 1, QStringLiteral("trigger alignment")};
		auto midi = MidiTake{song};
		song->setPlayPos(0, Song::PlayMode::None);
		song->setPlayPos(0, Song::PlayMode::Song);
		QVERIFY(song->recording().start(RecordingSession::ArmMode::InputTrigger));
		song->recording().advance(100);

		const auto blockStart = song->recording().sampleClock();
		QCOMPARE(blockStart, std::uint64_t{100});
		const auto blockTime = syntheticInputAnchor();
		engine->setInputClockAnchor(blockStart, blockTime);

		// The peak is not on a callback boundary: capture starts mid-block.
		const auto triggerOffset = std::min<f_cnt_t>(period - 1, framesForTicks(2));
		const auto q = framesForTicks(6);
		const auto length = triggerOffset + q + 8;
		// Everything before the peak must stay below the trigger threshold.
		auto block = std::vector<float>(length, 0.0f);
		block[triggerOffset] = 0.5f;
		block[triggerOffset + q] = 0.9f;
		const float* pointer = block.data();
		engine->pushTrackInputFrames(audio.id, {&pointer, 1, length}, blockStart);

		const auto playbackStart = song->getFrames();
		engine->renderNextPeriod();
		const auto captureStart = blockStart + static_cast<std::uint64_t>(triggerOffset);
		QCOMPARE(song->recording().phase(), RecordingSession::Phase::Capturing);
		QCOMPARE(song->recording().captureStartSample(), captureStart);
		QCOMPARE(song->getFrames() - playbackStart, period - triggerOffset);
		auto* midiClip = song->recording().midiClip(&midi.track);
		QVERIFY(midiClip);

		const auto eventTime = timestampForFrames(blockTime, triggerOffset + q);
		const auto mapped = engine->inputSampleForTime(eventTime);
		QVERIFY(mapped.has_value());
		QCOMPARE(*mapped, captureStart + static_cast<std::uint64_t>(q));

		recordBoundaryNote(song, midi.track, blockTime, triggerOffset, q, captureStart);

		QCOMPARE(midiClip->notes().size(), 1u);
		QVERIFY(noteMatches(midiClip, 60, 6, 4));
		const auto buffer = capturedBuffer(audio.track);
		QVERIFY(buffer);
		QCOMPARE(buffer->frames(), q + 8);
		QCOMPARE(buffer->sample(0, 0), 0.5f);
		QCOMPARE(buffer->sample(q, 0), 0.9f);
	}

	void Integration_EightInputsVariableBlocksStayAligned()
	{
		const auto guard = engine->requestChangesGuard();
		const auto takes = makeEightInputs(song, quint64{0x5b00});
		QVERIFY(song->recording().start(RecordingSession::ArmMode::CountIn));
		const auto expectedStartTicks = TimePos::fromFrames(song->recording().clipStartFrame(),
			Engine::framesPerTick(engine->outputSampleRate())).getTicks();
		const auto captureStart = beginCapture(song);
		QCOMPARE(song->recording().isCapturing(), true);

		const auto length = f_cnt_t{997};
		for (auto index = std::size_t{0}; index < takes.size(); ++index)
		{
			const auto scale = 0.02f + 0.005f * static_cast<float>(index);
			const auto chunk = static_cast<f_cnt_t>(73 + 19 * static_cast<int>(index));
			const auto lead = static_cast<f_cnt_t>(9 + 5 * static_cast<int>(index));
			const auto offset = static_cast<f_cnt_t>(37 + 61 * static_cast<int>(index));
			const auto mark = 0.4f + 0.05f * static_cast<float>(index);
			pushChunks(engine, takes[index]->id, kSpecs[index].channels,
				captureStart - static_cast<std::uint64_t>(lead), lead + length, chunk,
				captureStart + static_cast<std::uint64_t>(offset), mark, scale);
		}
		finishCapture(song, captureStart + static_cast<std::uint64_t>(length));

		for (auto index = std::size_t{0}; index < takes.size(); ++index)
		{
			auto* clip = static_cast<SampleClip*>(takes[index]->track.getClip(0));
			QVERIFY(clip);
			const auto buffer = clip->sample().buffer();
			QVERIFY(buffer);
			const auto channels = kSpecs[index].channels;
			QCOMPARE(clip->startPosition().getTicks(), expectedStartTicks);
			QCOMPARE(buffer->channels(), channels);
			QCOMPARE(buffer->frames(), length);
			const auto scale = 0.02f + 0.005f * static_cast<float>(index);
			for (ch_cnt_t channel = 0; channel < channels; ++channel)
			{
				QCOMPARE(buffer->sample(0, channel), scale * static_cast<float>(channel + 1));
			}
			const auto offset = static_cast<f_cnt_t>(37 + 61 * static_cast<int>(index));
			const auto mark = 0.4f + 0.05f * static_cast<float>(index);
			QCOMPARE(buffer->sample(offset, 0), mark);
			for (ch_cnt_t channel = 1; channel < channels; ++channel)
			{
				QCOMPARE(buffer->sample(offset, channel), scale * static_cast<float>(channel + 1));
			}
		}
	}

	void Integration_OverdubKeepsTakesAndPlaybackReference()
	{
		const auto guard = engine->requestChangesGuard();
		const auto rate = engine->outputSampleRate();
		const auto framesPerTick = Engine::framesPerTick(rate);
		const auto referenceTick = tick_t{64};

		// A reference take sits at the overdub position and keeps playing while
		// the new take is captured.
		auto reference = SampleTrack{song};
		auto* referenceClip = static_cast<SampleClip*>(reference.createClip(TimePos(referenceTick)));
		QVERIFY(referenceClip);
		auto referenceBuffer = std::make_shared<const SampleBuffer>(
			std::vector<float>(16 * 2, 0.25f), ch_cnt_t{2},
			AudioChannelLayout::stereo(), rate);
		referenceClip->setSampleBuffer(referenceBuffer);

		// Force a fully stopped transport, then pin both timelines to the
		// overdub position. Session placement reads the current play mode, so a
		// stale None/Song timeline must not decide where the take lands.
		const auto pinTransport = [&]() -> f_cnt_t {
			song->stop();
			song->playSong();
			song->stop();
			song->setPlayPos(referenceTick, Song::PlayMode::None);
			song->setPlayPos(referenceTick, Song::PlayMode::Song);
			return song->getFrames();
		};

		SampleClip* firstClip = nullptr;
		const auto recordTake = [&](AudioTake& take, SampleClip*& clip, f_cnt_t frames,
			f_cnt_t chunk, float scale) {
			const auto playback = pinTransport();
			QVERIFY(playback > 0);
			QVERIFY(song->recording().start());
			clip = static_cast<SampleClip*>(take.track.getClip(0));
			QVERIFY(clip);
			QCOMPARE(clip->startPosition().getTicks(),
				TimePos::fromFrames(playback, framesPerTick).getTicks());
			const auto start = song->recording().captureStartSample();
			pushChunks(engine, take.id, 1, start, frames, chunk, start + 1000, 0.9f, scale);
			finishCapture(song, start + frames);
			song->stop();
		};

		auto first = AudioTake{song, quint64{0x5b11}, 1, QStringLiteral("overdub first")};
		recordTake(first, firstClip, 64, 13, 0.3f);
		first.disarm();
		const auto firstBuffer = firstClip->sample().buffer();
		QVERIFY(firstBuffer);
		QCOMPARE(firstBuffer->sample(0, 0), 0.3f);

		auto second = AudioTake{song, quint64{0x5b12}, 1, QStringLiteral("overdub second")};
		SampleClip* secondClip = nullptr;
		recordTake(second, secondClip, 48, 17, 0.7f);
		second.disarm();

		QCOMPARE(first.track.numOfClips(), 1);
		QCOMPARE(second.track.numOfClips(), 1);
		QCOMPARE(firstClip->startPosition().getTicks(), secondClip->startPosition().getTicks());
		QCOMPARE(referenceClip->startPosition().getTicks(), referenceTick);
		// Overdub playback must not rewrite the earlier take or the reference.
		QVERIFY(firstClip->sample().buffer() == firstBuffer);
		QCOMPARE(firstBuffer->sample(63, 0), 0.3f);
		const auto referenceAfter = referenceClip->sample().buffer();
		QVERIFY(referenceAfter == referenceBuffer);
		QCOMPARE(referenceAfter->sample(0, 0), 0.25f);
		QCOMPARE(referenceAfter->sample(15, 1), 0.25f);
		const auto secondBuffer = secondClip->sample().buffer();
		QVERIFY(secondBuffer);
		QCOMPARE(secondBuffer->sample(0, 0), 0.7f);
		QCOMPARE(secondBuffer->sample(47, 0), 0.7f);
	}

	void Failures_AreReported()
	{
		auto take = AudioTake{song, quint64{0x5004}, 1, QStringLiteral("drop")};
		engine->setTrackInputCaptureFailed(take.id, true);
		QVERIFY(song->recording().start(RecordingSession::ArmMode::CountIn));
		QVERIFY(song->errorSummary().contains(QStringLiteral("unavailable"))
			|| song->errorSummary().contains(QStringLiteral("Cannot record")));
		song->recording().cancel();
		engine->setTrackInputCaptureFailed(take.id, false);

		song->clearErrors();
		QVERIFY(song->recording().start(RecordingSession::ArmMode::CountIn));
		const auto start = beginCapture(song);
		const auto block = std::vector<float>(engine->framesPerPeriod(), 0.1f);
		const float* pointer = block.data();
		for (auto push = 0; push < 80; ++push)
		{
			engine->pushTrackInputFrames(take.id, {&pointer, 1, engine->framesPerPeriod()},
				start);
		}
		QVERIFY(engine->trackInputDroppedFrames(take.id) > 0);
		engine->renderNextPeriod();
		song->recording().stop();
		QVERIFY(song->errorSummary().contains(QStringLiteral("dropped")));
	}

	void Latency_IsAppliedOnce()
	{
		song->setPlayPos(64, Song::PlayMode::None);
		const auto playback = song->getFrames();
		QVERIFY(playback > 17);
		song->recording().setHardwareLatencyFrames(17);
		auto take = AudioTake{song, quint64{0x5005}, 1, QStringLiteral("latency")};
		QVERIFY(song->recording().start(RecordingSession::ArmMode::CountIn));
		QVERIFY(take.track.numOfClips() > 0);
		const auto framesPerTick = Engine::framesPerTick(engine->outputSampleRate());
		const auto expected = TimePos::fromFrames(playback - 17, framesPerTick);
		QCOMPARE(static_cast<SampleClip*>(take.track.getClip(0))->startPosition().getTicks(),
			expected.getTicks());

		const auto start = beginCapture(song);
		auto samples = std::vector<float>(40, 0.0f);
		samples[17] = 0.9f;
		const float* pointer = samples.data();
		engine->pushTrackInputFrames(take.id, {&pointer, 1, 40}, start);
		finishCapture(song, start + 40);
		const auto buffer = static_cast<SampleClip*>(take.track.getClip(0))->sample().buffer();
		QVERIFY(buffer);
		QCOMPARE(buffer->sample(17, 0), 0.9f);
		QCOMPARE(buffer->sample(0, 0), 0.0f);
		song->recording().setHardwareLatencyFrames(0);
	}

	void Loop_DoesNotRewindCaptureClock()
	{
		auto midi = MidiTake{song};
		song->playSong();
		QVERIFY(song->recording().start(RecordingSession::ArmMode::CountIn));
		beginCapture(song);
		const auto clock = song->recording().sampleClock();
		auto& timeline = song->getTimeline(Song::PlayMode::Song);
		timeline.setLoopPoints(TimePos(0), TimePos(2));
		timeline.setLoopEnabled(true);
		song->setPlayPos(2, Song::PlayMode::Song);
		song->processNextBuffer();
		song->recording().service();
		QVERIFY(song->errorSummary().contains(QStringLiteral("capture clock")));
		QCOMPARE(song->recording().sampleClock(), clock);
		timeline.setLoopEnabled(false);
		song->recording().stop();
		song->stop();
		Engine::audioEngine()->renderNextPeriod();
	}

private:
	Song* song = nullptr;
	AudioEngine* engine = nullptr;
	std::optional<AudioEngine::RequestChangesGuard> guard;
};

QTEST_GUILESS_MAIN(RecordingSessionTest)
#include "RecordingSessionTest.moc"
