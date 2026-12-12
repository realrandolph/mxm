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

#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <memory>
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

void pushChunks(AudioEngine* engine, quint64 id, ch_cnt_t channels, std::uint64_t start,
	f_cnt_t frames, f_cnt_t chunk, std::uint64_t impulse, float mark)
{
	std::vector<std::vector<float>> channelsData(channels);
	auto sent = f_cnt_t{0};
	while (sent < frames)
	{
		const auto count = std::min(chunk, frames - sent);
		std::vector<const float*> pointers(channels);
		for (ch_cnt_t channel = 0; channel < channels; ++channel)
		{
			channelsData[channel].assign(count, 0.05f * (channel + 1));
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
	void initTestCase() { Engine::init(true); }
	void cleanupTestCase() { Engine::destroy(); }

	void init()
	{
		auto* song = Engine::getSong();
		song->stop();
		song->clearErrors();
		song->recording().setHardwareLatencyFrames(0);
	}

	void Arming_DoesNotStartCountIn()
	{
		auto* song = Engine::getSong();
		auto track = SampleTrack{song};
		song->recording().setArmed(&track, true);
		QCOMPARE(song->recording().armedCount(), 1);
		QVERIFY(song->recording().isArmed(&track));
		QCOMPARE(song->recording().phase(), RecordingSession::Phase::Idle);
		QCOMPARE(song->recording().isCapturing(), false);
		QCOMPARE(song->recording().countInFramesRemaining(), f_cnt_t{0});
		song->recording().setArmed(&track, false);
		QCOMPARE(song->recording().armedCount(), 0);
	}

	void ImmediateStart_SkipsCountIn()
	{
		auto* song = Engine::getSong();
		auto track = InstrumentTrack{song};
		song->recording().setArmed(&track, true);
		QVERIFY(song->recording().start());
		QCOMPARE(song->recording().phase(), RecordingSession::Phase::Capturing);
		QCOMPARE(song->recording().captureStartSample(), std::uint64_t{0});
		song->recording().stop();
		song->recording().setArmed(&track, false);
	}

	void CountIn_GatesCaptureAndCancelIsEmpty()
	{
		auto* song = Engine::getSong();
		auto* engine = Engine::audioEngine();
		auto track = SampleTrack{song};
		constexpr auto id = quint64{0x5001};
		engine->registerTrackInput(id, QStringLiteral("count-in"), 1);
		track.bindCaptureSource(id, makeAudioInputSource(
			QStringLiteral("test:count-in"), QStringLiteral("Count-in"), 1, {}));
		song->recording().setArmed(&track, true);
		QVERIFY(song->recording().start(RecordingSession::ArmMode::CountIn));
		QCOMPARE(song->recording().phase(), RecordingSession::Phase::CountingIn);
		QCOMPARE(song->recording().isCapturing(), false);
		QCOMPARE(song->recording().countInFrames(), f_cnt_t{3} * engine->outputSampleRate());

		const auto loud = std::vector<float>(32, 0.9f);
		const float* pointer = loud.data();
		engine->pushTrackInputFrames(id, {&pointer, 1, 32}, 0);
		engine->renderNextPeriod();
		QCOMPARE(song->recording().isCapturing(), false);
		QCOMPARE(song->recording().phase(), RecordingSession::Phase::CountingIn);
		song->recording().cancel();
		QCOMPARE(song->recording().phase(), RecordingSession::Phase::Idle);
		QCOMPARE(track.numOfClips(), 0);
	}

	void Boundaries_EightTracksShareNonAlignedWindow()
	{
		auto* song = Engine::getSong();
		auto* engine = Engine::audioEngine();
		const auto guard = engine->requestChangesGuard();
		constexpr auto length = f_cnt_t{137};
		auto tracks = std::array<std::unique_ptr<SampleTrack>, 8>{};
		const auto firstId = quint64{0x5100};

		for (std::size_t index = 0; index < tracks.size(); ++index)
		{
			const auto& spec = kSpecs[index];
			engine->registerTrackInput(firstId + index, QStringLiteral("in %1").arg(index), spec.channels);
			tracks[index] = std::make_unique<SampleTrack>(song);
			tracks[index]->bindCaptureSource(firstId + index, makeAudioInputSource(
				QStringLiteral("test:%1").arg(index), QStringLiteral("Input %1").arg(index),
				spec.channels, {}));
			song->recording().setArmed(tracks[index].get(), true);
		}
		QVERIFY(song->recording().start(RecordingSession::ArmMode::CountIn));
		song->recording().advance(song->recording().countInFrames());
		const auto captureStart = song->recording().captureStartSample();
		QCOMPARE(song->recording().isCapturing(), true);
		const auto origin = captureStart - 11;
		const auto impulse = captureStart + 40;

		for (std::size_t index = 0; index < tracks.size(); ++index)
		{
			pushChunks(engine, firstId + index, kSpecs[index].channels, origin, 180,
				f_cnt_t{13 + index * 5}, impulse, 0.8f);
		}
		song->recording().closeAt(captureStart + length);
		engine->renderNextPeriod();
		song->recording().stop();

		for (std::size_t index = 0; index < tracks.size(); ++index)
		{
			auto* clip = static_cast<SampleClip*>(tracks[index]->getClip(0));
			QVERIFY(clip);
			const auto buffer = clip->sample().buffer();
			QVERIFY(buffer);
			QCOMPARE(buffer->channels(), kSpecs[index].channels);
			QCOMPARE(buffer->frames(), length);
			QCOMPARE(buffer->sample(40, 0), 0.8f);
			if (kSpecs[index].channels > 1)
			{
				QVERIFY(buffer->sample(40, 1) != 0.8f);
			}
			song->recording().setArmed(tracks[index].get(), false);
		}
	}

	void RepeatedTakes_DoNotShareAudio()
	{
		auto* song = Engine::getSong();
		auto* engine = Engine::audioEngine();
		auto track = SampleTrack{song};
		constexpr auto id = quint64{0x5002};
		engine->registerTrackInput(id, QStringLiteral("repeat"), 1);
		track.bindCaptureSource(id, makeAudioInputSource(QStringLiteral("test:repeat"), QStringLiteral("Repeat"), 1, {}));
		song->recording().setArmed(&track, true);

		auto take = [&](float mark) {
			QVERIFY(song->recording().start(RecordingSession::ArmMode::CountIn));
			song->recording().advance(song->recording().countInFrames());
			const auto start = song->recording().captureStartSample();
			const auto samples = std::vector<float>(16, mark);
			const float* pointer = samples.data();
			engine->pushTrackInputFrames(id, {&pointer, 1, 16}, start);
			song->recording().closeAt(start + 16);
			engine->renderNextPeriod();
			song->recording().stop();
		};
		take(0.2f);
		take(0.7f);
		QCOMPARE(track.numOfClips(), 2);
		const auto first = static_cast<SampleClip*>(track.getClip(0))->sample().buffer();
		const auto second = static_cast<SampleClip*>(track.getClip(1))->sample().buffer();
		QVERIFY(first && second);
		QCOMPARE(first->sample(0, 0), 0.2f);
		QCOMPARE(second->sample(0, 0), 0.7f);
		song->recording().setArmed(&track, false);
	}

	void Midi_CountInGatesAndStartIsTickZero()
	{
		auto* song = Engine::getSong();
		auto first = InstrumentTrack{song};
		auto second = InstrumentTrack{song};
		song->recording().setArmed(&first, true);
		song->recording().setArmed(&second, true);
		QVERIFY(song->recording().start(RecordingSession::ArmMode::CountIn));
		Note early(TimePos(1), TimePos(), 60, 100);
		song->recording().noteOn(&first, early, 0);
		song->recording().noteOff(&first, early, 8);
		QCOMPARE(song->recording().midiClip(&first)->notes().size(), 0u);

		song->recording().advance(song->recording().countInFrames());
		QCOMPARE(song->recording().isCapturing(), true);
		Note chord(TimePos(1), TimePos(), 64, 100);
		chord.setMidiChannel(1);
		song->recording().noteOn(&first, chord, 0);
		Note other(TimePos(1), TimePos(), 67, 90);
		song->recording().noteOn(&second, other, 0);
		song->recording().noteOff(&first, chord, 32);
		song->recording().noteOff(&second, other, 32);
		const auto* firstNotes = &song->recording().midiClip(&first)->notes();
		const auto* secondNotes = &song->recording().midiClip(&second)->notes();
		QCOMPARE(firstNotes->size(), 1u);
		QCOMPARE(secondNotes->size(), 1u);
		QCOMPARE(firstNotes->front()->pos().getTicks(), 0);
		QCOMPARE(secondNotes->front()->pos().getTicks(), 0);
		QCOMPARE(firstNotes->front()->key(), 64);
		QCOMPARE(secondNotes->front()->key(), 67);
		song->recording().stop();
		song->recording().setArmed(&first, false);
		song->recording().setArmed(&second, false);
	}

	void Automation_StartCreatesTargetedClip()
	{
		auto* song = Engine::getSong();
		auto* engine = Engine::audioEngine();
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
		auto* song = Engine::getSong();
		auto* engine = Engine::audioEngine();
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
		auto* song = Engine::getSong();
		auto* engine = Engine::audioEngine();
		auto track = InstrumentTrack{song};
		song->recording().setArmed(&track, true);
		QVERIFY(song->recording().start(RecordingSession::ArmMode::CountIn));
		auto* clip = song->recording().midiClip(&track);
		QVERIFY(clip);
		QCOMPARE(clip->length().getTicks(), 1);
		song->recording().advance(song->recording().countInFrames());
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
		QCOMPARE(track.numOfClips(), 1);
		QCOMPARE(static_cast<MidiClip*>(track.getClip(0)), clip);
		QCOMPARE(clip->notes().size(), 0u);
		song->recording().setArmed(&track, false);
	}

	void Midi_InputEventRecordsAcrossOutputChannel()
	{
		auto* song = Engine::getSong();
		auto track = InstrumentTrack{song};
		auto* port = track.midiPort();
		// Keep the test note outside the instrument's playback range. The real
		// input event still reaches recording, without requiring an audio voice.
		track.firstKeyModel()->setValue(65);
		port->setMode(MidiPort::Mode::Input);
		port->setInputChannel(0);
		port->setOutputChannel(2);
		song->recording().setArmed(&track, true);
		QVERIFY(song->recording().start(RecordingSession::ArmMode::CountIn));
		auto* clip = song->recording().midiClip(&track);
		QVERIFY(clip);
		song->recording().advance(song->recording().countInFrames());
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
		QCOMPARE(track.numOfClips(), 1);
		QCOMPARE(static_cast<MidiClip*>(track.getClip(0)), clip);
		song->recording().setArmed(&track, false);
	}

	void MidiEvent_InputTimestampRoundTrips()
	{
		MidiEvent event;
		QVERIFY(!event.hasInputTimestamp());

		const auto stamp = MidiEvent::InputTimestamp{} + std::chrono::seconds(42);
		event.setInputTimestamp(stamp);
		QVERIFY(event.hasInputTimestamp());
		QCOMPARE(static_cast<qint64>(event.inputTimestamp().time_since_epoch().count()),
			static_cast<qint64>(stamp.time_since_epoch().count()));

		const MidiEvent copy = event;
		QCOMPARE(static_cast<qint64>(copy.inputTimestamp().time_since_epoch().count()),
			static_cast<qint64>(stamp.time_since_epoch().count()));

		MidiEvent cleared;
		cleared.setInputTimestamp(MidiEvent::InputTimestamp{});
		QVERIFY(!cleared.hasInputTimestamp());
	}

	void Midi_InputClockAnchorMapsTimestampsDeterministically()
	{
		auto* engine = Engine::audioEngine();
		const auto rate = engine->outputSampleRate();
		QVERIFY(rate > 0);

		const auto anchor = syntheticInputAnchor();
		const auto base = static_cast<std::uint64_t>(rate) * 4 + 17;
		engine->setInputClockAnchor(base, anchor);

		const auto atAnchor = engine->inputSampleForTime(anchor);
		QVERIFY(atAnchor);
		QCOMPARE(*atAnchor, base);

		const auto oneSecondLater = engine->inputSampleForTime(anchor + std::chrono::seconds(1));
		QVERIFY(oneSecondLater);
		QCOMPARE(*oneSecondLater, base + static_cast<std::uint64_t>(rate));

		const auto oneSecondEarlier = engine->inputSampleForTime(anchor - std::chrono::seconds(1));
		QVERIFY(oneSecondEarlier);
		QCOMPARE(*oneSecondEarlier, base - static_cast<std::uint64_t>(rate));

		QVERIFY(!engine->inputSampleForTime(MidiEvent::InputTimestamp{}));
	}

	void Midi_InputTimestampOverridesCoarseSampleOffset()
	{
		auto* song = Engine::getSong();
		auto* engine = Engine::audioEngine();
		auto track = InstrumentTrack{song};
		song->recording().setArmed(&track, true);
		QVERIFY(song->recording().start());
		auto* clip = song->recording().midiClip(&track);
		QVERIFY(clip);

		const auto anchor = syntheticInputAnchor();
		engine->setInputClockAnchor(song->recording().captureStartSample(), anchor);

		// The offset is only the coarse block-relative fallback. When a backend
		// timestamp exists it must decide the position instead.
		Note on(TimePos(1), TimePos(), 60, 100);
		song->recording().noteOn(&track, on, framesForTicks(20),
			timestampForFrames(anchor, framesForTicks(2)));
		Note off(TimePos(1), TimePos(), 60, 100);
		song->recording().noteOff(&track, off, framesForTicks(40),
			timestampForFrames(anchor, framesForTicks(6)));
		song->recording().advance(framesForTicks(10));
		song->recording().service();

		const auto* note = noteWithKey(clip, 60);
		QVERIFY(note);
		QCOMPARE(note->pos().getTicks(), 2);
		QCOMPARE(note->length().getTicks(), 4);
		song->recording().stop();
		song->recording().setArmed(&track, false);
	}

	void Midi_TimestampedNotesFollowTimestampsNotDeliveryOrder()
	{
		auto* song = Engine::getSong();
		auto* engine = Engine::audioEngine();
		auto track = InstrumentTrack{song};
		auto* port = track.midiPort();
		// Keep every test key below the instrument range so recording is the only
		// consumer creating state.
		track.firstKeyModel()->setValue(100);
		track.lastKeyModel()->setValue(127);
		port->setMode(MidiPort::Mode::Input);
		port->setInputChannel(0);
		song->recording().setArmed(&track, true);
		QVERIFY(song->recording().start());
		auto* clip = song->recording().midiClip(&track);
		QVERIFY(clip);

		const auto anchor = syntheticInputAnchor();
		engine->setInputClockAnchor(song->recording().captureStartSample(), anchor);

		constexpr auto count = 4;
		const auto keys = std::array<int, count>{{60, 61, 62, 63}};
		const auto onTicks = std::array<int, count>{{0, 1, 2, 3}};
		const auto offTicks = std::array<int, count>{{10, 11, 12, 13}};
		const auto onOrder = std::array<int, count>{{3, 0, 2, 1}};
		const auto offOrder = std::array<int, count>{{1, 3, 0, 2}};

		for (const auto index : onOrder)
		{
			MidiEvent event(MidiNoteOn, 0, keys[index], 100);
			event.setInputTimestamp(timestampForFrames(anchor, framesForTicks(onTicks[index])));
			port->processInEvent(event, TimePos());
		}
		for (const auto index : offOrder)
		{
			MidiEvent event(MidiNoteOff, 0, keys[index], 0);
			event.setInputTimestamp(timestampForFrames(anchor, framesForTicks(offTicks[index])));
			port->processInEvent(event, TimePos());
		}
		song->recording().advance(framesForTicks(16));
		song->recording().service();

		QCOMPARE(clip->notes().size(), 4u);
		for (auto index = 0; index < count; ++index)
		{
			const auto* note = noteWithKey(clip, keys[index]);
			QVERIFY(note);
			// Delivery was scrambled, but each note belongs where its timestamp
			// says it does.
			QCOMPARE(note->pos().getTicks(), onTicks[index]);
			QCOMPARE(note->length().getTicks(), offTicks[index] - onTicks[index]);
		}
		song->recording().stop();
		song->recording().setArmed(&track, false);
	}

	void Midi_ChordWithEqualTimestampsStaysSimultaneous()
	{
		auto* song = Engine::getSong();
		auto* engine = Engine::audioEngine();
		auto track = InstrumentTrack{song};
		song->recording().setArmed(&track, true);
		QVERIFY(song->recording().start());
		auto* clip = song->recording().midiClip(&track);
		QVERIFY(clip);

		const auto anchor = syntheticInputAnchor();
		engine->setInputClockAnchor(song->recording().captureStartSample(), anchor);
		const auto onStamp = timestampForFrames(anchor, 0);
		const auto offStamp = timestampForFrames(anchor, framesForTicks(8));

		const auto keys = std::array<int, 3>{{60, 64, 67}};
		for (const auto index : std::array<int, 3>{{1, 0, 2}})
		{
			Note note(TimePos(1), TimePos(), keys[index], 100);
			song->recording().noteOn(&track, note, 0, onStamp);
		}
		for (const auto index : std::array<int, 3>{{2, 1, 0}})
		{
			Note note(TimePos(1), TimePos(), keys[index], 100);
			song->recording().noteOff(&track, note, 0, offStamp);
		}
		song->recording().advance(framesForTicks(12));
		song->recording().service();

		QCOMPARE(clip->notes().size(), 3u);
		for (const auto key : keys)
		{
			const auto* note = noteWithKey(clip, key);
			QVERIFY(note);
			QCOMPARE(note->pos().getTicks(), 0);
			QCOMPARE(note->length().getTicks(), 8);
		}
		song->recording().stop();
		song->recording().setArmed(&track, false);
	}

	void Midi_NearSimultaneousTimestampsStayWithinResolution()
	{
		auto* song = Engine::getSong();
		auto* engine = Engine::audioEngine();
		auto track = InstrumentTrack{song};
		song->recording().setArmed(&track, true);
		QVERIFY(song->recording().start());
		auto* clip = song->recording().midiClip(&track);
		QVERIFY(clip);

		const auto anchor = syntheticInputAnchor();
		engine->setInputClockAnchor(song->recording().captureStartSample(), anchor);

		// One sample of timestamp resolution must never collapse into a larger
		// musical error than one tick, and notes that small remain practically
		// simultaneous.
		const auto keys = std::array<int, 3>{{60, 64, 67}};
		const auto sampleOffsets = std::array<f_cnt_t, 3>{{0, 1, 2}};
		for (auto index = 0; index < 3; ++index)
		{
			const auto stamp = timestampForFrames(anchor, sampleOffsets[index]);
			Note note(TimePos(1), TimePos(), keys[index], 100);
			song->recording().noteOn(&track, note, 0, stamp);
			auto off = timestampForFrames(anchor, framesForTicks(8) + sampleOffsets[index]);
			song->recording().noteOff(&track, note, 0, off);
		}
		song->recording().advance(framesForTicks(12));
		song->recording().service();

		QCOMPARE(clip->notes().size(), 3u);
		const auto* first = noteWithKey(clip, keys[0]);
		QVERIFY(first);
		for (const auto key : keys)
		{
			const auto* note = noteWithKey(clip, key);
			QVERIFY(note);
			QVERIFY(std::abs(note->pos().getTicks() - first->pos().getTicks()) <= 1);
			QVERIFY(std::abs(note->length().getTicks() - 8) <= 1);
		}
		song->recording().stop();
		song->recording().setArmed(&track, false);
	}

	void Midi_QueuedTimestampedNotesKeepTimestampOrder()
	{
		auto* song = Engine::getSong();
		auto* engine = Engine::audioEngine();
		auto track = InstrumentTrack{song};
		song->recording().setArmed(&track, true);
		QVERIFY(song->recording().start());
		auto* clip = song->recording().midiClip(&track);
		QVERIFY(clip);

		const auto anchor = syntheticInputAnchor();
		engine->setInputClockAnchor(song->recording().captureStartSample(), anchor);

		const auto keys = std::array<int, 3>{{60, 64, 67}};
		const auto onTicks = std::array<int, 3>{{0, 2, 4}};
		const auto offTicks = std::array<int, 3>{{8, 10, 12}};
		auto& session = song->recording();

		// RecordingSession queues notes from non-song threads and commits them in
		// service(). Queue them out of timestamp order: positions must still come
		// from the supplied arrival times, not the service order.
		std::thread worker([&]() {
			for (const auto index : std::array<int, 3>{{2, 0, 1}})
			{
				Note note(TimePos(1), TimePos(), keys[index], 100);
				session.noteOn(&track, note, 0,
					timestampForFrames(anchor, framesForTicks(onTicks[index])));
			}
			for (const auto index : std::array<int, 3>{{1, 2, 0}})
			{
				Note note(TimePos(1), TimePos(), keys[index], 100);
				session.noteOff(&track, note, 0,
					timestampForFrames(anchor, framesForTicks(offTicks[index])));
			}
		});
		worker.join();
		session.advance(framesForTicks(14));
		session.service();

		QCOMPARE(clip->notes().size(), 3u);
		for (auto index = 0; index < 3; ++index)
		{
			const auto* note = noteWithKey(clip, keys[index]);
			QVERIFY(note);
			QCOMPARE(note->pos().getTicks(), onTicks[index]);
			QCOMPARE(note->length().getTicks(), offTicks[index] - onTicks[index]);
		}
		session.stop();
		session.setArmed(&track, false);
	}

	void Midi_EventsWithoutTimestampsUseSampleOffsets()
	{
		auto* song = Engine::getSong();
		auto* engine = Engine::audioEngine();
		auto track = InstrumentTrack{song};
		track.firstKeyModel()->setValue(100);
		track.lastKeyModel()->setValue(127);
		song->recording().setArmed(&track, true);
		QVERIFY(song->recording().start());
		auto* clip = song->recording().midiClip(&track);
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
		track.processInEvent(on, TimePos(), onTicks);
		track.processInEvent(off, TimePos(), offTicks);

		// The timestamped overload's default argument must keep the same path.
		Note directOn(TimePos(1), TimePos(), 61, 100);
		Note directOff(TimePos(1), TimePos(), 61, 100);
		song->recording().noteOn(&track, directOn, framesForTicks(3));
		song->recording().noteOff(&track, directOff, framesForTicks(7));
		song->recording().advance(framesForTicks(10));
		song->recording().service();

		const auto* first = noteWithKey(clip, 60);
		QVERIFY(first);
		QCOMPARE(first->pos().getTicks(), 2);
		QCOMPARE(first->length().getTicks(), 4);
		const auto* second = noteWithKey(clip, 61);
		QVERIFY(second);
		QCOMPARE(second->pos().getTicks(), 3);
		QCOMPARE(second->length().getTicks(), 4);
		song->recording().stop();
		song->recording().setArmed(&track, false);
	}

	void Midi_CancelBeforeCaptureDiscardsEmptyClip()
	{
		auto* song = Engine::getSong();
		auto track = InstrumentTrack{song};
		song->recording().setArmed(&track, true);
		QVERIFY(song->recording().start(RecordingSession::ArmMode::CountIn));
		QCOMPARE(track.numOfClips(), 1);
		song->recording().cancel();
		QCOMPARE(song->recording().phase(), RecordingSession::Phase::Idle);
		QCOMPARE(track.numOfClips(), 0);
		song->recording().setArmed(&track, false);
	}

	void Trigger_StartsTheGroupTogether()
	{
		auto* song = Engine::getSong();
		auto audio = SampleTrack{song};
		auto midi = InstrumentTrack{song};
		auto* engine = Engine::audioEngine();
		constexpr auto id = quint64{0x5003};
		engine->registerTrackInput(id, QStringLiteral("trigger"), 1);
		audio.bindCaptureSource(id, makeAudioInputSource(QStringLiteral("test:trigger"), QStringLiteral("Trigger"), 1, {}));
		song->recording().setArmed(&audio, true);
		song->recording().setArmed(&midi, true);
		QVERIFY(song->recording().start(RecordingSession::ArmMode::InputTrigger));
		QCOMPARE(song->recording().phase(), RecordingSession::Phase::WaitingForTrigger);

		const auto quiet = std::vector<float>(10, 0.0f);
		const float* quietPointer = quiet.data();
		engine->pushTrackInputFrames(id, {&quietPointer, 1, 10}, 50);
		engine->drainTrackInputFrames();
		song->recording().pollInputTriggers();
		QCOMPARE(song->recording().phase(), RecordingSession::Phase::WaitingForTrigger);

		auto peaked = std::vector<float>(8, 0.0f);
		peaked[3] = 0.5f;
		const float* peakedPointer = peaked.data();
		song->recording().advance(80);
		engine->pushTrackInputFrames(id, {&peakedPointer, 1, 8}, 80);
		engine->drainTrackInputFrames();
		song->recording().pollInputTriggers();
		QCOMPARE(song->recording().phase(), RecordingSession::Phase::Capturing);
		QCOMPARE(song->recording().captureStartSample(), std::uint64_t{83});
		const auto playbackStart = song->getFrames();
		song->processNextBuffer();
		QCOMPARE(song->getFrames() - playbackStart, engine->framesPerPeriod() - 3);
		song->recording().advance(3);
		Note note(TimePos(1), TimePos(), 72, 100);
		song->recording().noteOn(&midi, note, 0);
		song->recording().noteOff(&midi, note, 4);
		auto* clip = song->recording().midiClip(&midi);
		QVERIFY(clip);
		QCOMPARE(clip->notes().size(), 1u);
		QCOMPARE(clip->notes().front()->pos().getTicks(), 0);
		song->recording().stop();
		song->recording().setArmed(&audio, false);
		song->recording().setArmed(&midi, false);
	}

	void Failures_AreReported()
	{
		auto* song = Engine::getSong();
		auto* engine = Engine::audioEngine();
		auto track = SampleTrack{song};
		constexpr auto id = quint64{0x5004};
		engine->registerTrackInput(id, QStringLiteral("drop"), 1);
		track.bindCaptureSource(id, makeAudioInputSource(QStringLiteral("test:drop"), QStringLiteral("Drop"), 1, {}));
		engine->setTrackInputCaptureFailed(id, true);
		song->recording().setArmed(&track, true);
		QVERIFY(song->recording().start(RecordingSession::ArmMode::CountIn));
		QVERIFY(song->errorSummary().contains(QStringLiteral("unavailable"))
			|| song->errorSummary().contains(QStringLiteral("Cannot record")));
		song->recording().cancel();
		engine->setTrackInputCaptureFailed(id, false);

		song->clearErrors();
		QVERIFY(song->recording().start(RecordingSession::ArmMode::CountIn));
		song->recording().advance(song->recording().countInFrames());
		const auto block = std::vector<float>(engine->framesPerPeriod(), 0.1f);
		const float* pointer = block.data();
		for (auto push = 0; push < 80; ++push)
		{
			engine->pushTrackInputFrames(id, {&pointer, 1, engine->framesPerPeriod()},
				song->recording().captureStartSample());
		}
		QVERIFY(engine->trackInputDroppedFrames(id) > 0);
		engine->renderNextPeriod();
		song->recording().stop();
		QVERIFY(song->errorSummary().contains(QStringLiteral("dropped")));
		song->recording().setArmed(&track, false);
	}

	void Latency_IsAppliedOnce()
	{
		auto* song = Engine::getSong();
		auto* engine = Engine::audioEngine();
		song->setPlayPos(64, Song::PlayMode::None);
		const auto playback = song->getFrames();
		QVERIFY(playback > 17);
		song->recording().setHardwareLatencyFrames(17);
		auto track = SampleTrack{song};
		constexpr auto id = quint64{0x5005};
		engine->registerTrackInput(id, QStringLiteral("latency"), 1);
		track.bindCaptureSource(id, makeAudioInputSource(QStringLiteral("test:latency"), QStringLiteral("Latency"), 1, {}));
		song->recording().setArmed(&track, true);
		QVERIFY(song->recording().start(RecordingSession::ArmMode::CountIn));
		QVERIFY(track.numOfClips() > 0);
		const auto framesPerTick = Engine::framesPerTick(engine->outputSampleRate());
		const auto expected = TimePos::fromFrames(playback - 17, framesPerTick);
		QCOMPARE(static_cast<SampleClip*>(track.getClip(0))->startPosition().getTicks(), expected.getTicks());

		song->recording().advance(song->recording().countInFrames());
		const auto start = song->recording().captureStartSample();
		auto samples = std::vector<float>(40, 0.0f);
		samples[17] = 0.9f;
		const float* pointer = samples.data();
		engine->pushTrackInputFrames(id, {&pointer, 1, 40}, start);
		song->recording().closeAt(start + 40);
		engine->renderNextPeriod();
		song->recording().stop();
		const auto buffer = static_cast<SampleClip*>(track.getClip(0))->sample().buffer();
		QVERIFY(buffer);
		QCOMPARE(buffer->sample(17, 0), 0.9f);
		QCOMPARE(buffer->sample(0, 0), 0.0f);
		song->recording().setArmed(&track, false);
		song->recording().setHardwareLatencyFrames(0);
	}

	void Loop_DoesNotRewindCaptureClock()
	{
		auto* song = Engine::getSong();
		auto track = InstrumentTrack{song};
		song->recording().setArmed(&track, true);
		song->playSong();
		QVERIFY(song->recording().start(RecordingSession::ArmMode::CountIn));
		song->recording().advance(song->recording().countInFrames());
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
		song->recording().setArmed(&track, false);
	}
};

QTEST_GUILESS_MAIN(RecordingSessionTest)
#include "RecordingSessionTest.moc"
