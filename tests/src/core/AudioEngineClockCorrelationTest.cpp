/*
 * AudioEngineClockCorrelationTest.cpp - MIDI arrival time to audio sample clock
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
 * You should have received a copy of the GNU General Public
 * License along with this program (see COPYING); if not, write to the
 * Free Software Foundation, Inc., 51 Franklin Street, Fifth Floor,
 * Boston, MA 02110-1301 USA.
 *
 */

#include "RecordingSession.h"

#include <QtTest>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <vector>

#include "AudioEngine.h"
#include "AudioInputSource.h"
#include "Engine.h"
#include "InstrumentTrack.h"
#include "MidiEvent.h"
#include "SampleTrack.h"
#include "Song.h"

using namespace mxm;

namespace
{

//! A non-zero steady-clock point that is not the "no timestamp" sentinel.
auto syntheticInputAnchor() -> MidiEvent::InputTimestamp
{
	return MidiEvent::InputTimestamp{} + std::chrono::hours(3);
}

auto durationForFrames(f_cnt_t frames) -> MidiEvent::InputTimestamp::duration
{
	const auto rate = std::max<sample_rate_t>(Engine::audioEngine()->outputSampleRate(), 1);
	return std::chrono::nanoseconds{std::llround(
		static_cast<double>(frames) * 1'000'000'000.0 / rate)};
}

auto timestampForFrames(MidiEvent::InputTimestamp origin, f_cnt_t frames)
	-> MidiEvent::InputTimestamp
{
	return origin + durationForFrames(frames);
}

auto framesForDuration(std::chrono::steady_clock::duration duration) -> f_cnt_t
{
	const auto rate = std::max<sample_rate_t>(Engine::audioEngine()->outputSampleRate(), 1);
	const auto nanos = std::chrono::duration_cast<std::chrono::nanoseconds>(duration).count();
	return static_cast<f_cnt_t>(std::llround(
		static_cast<double>(nanos) * rate / 1'000'000'000.0));
}

} // namespace


class AudioEngineClockCorrelationTest : public QObject
{
	Q_OBJECT

private slots:
	void initTestCase()
	{
		Engine::init(true);
		// These tests drive renderNextPeriod() themselves; the dummy device
		// thread must not advance the session clock concurrently.
		Engine::audioEngine()->audioDev()->stopProcessing();
	}
	void cleanupTestCase() { Engine::destroy(); }

	//! A new take must not inherit the previous take's arrival-time mapping.
	void Reset_InvalidatesPreviousTake()
	{
		auto* engine = Engine::audioEngine();
		const auto anchor = syntheticInputAnchor();
		engine->setInputClockAnchor(12345, anchor);
		QVERIFY(engine->inputSampleForTime(anchor));

		engine->resetInputClockAnchor();
		QVERIFY(!engine->inputSampleForTime(anchor));
	}

	//! Immediate capture starts on the next rendered block, not at start().
	void ImmediateStart_DoesNotReanchorAtWallClock()
	{
		auto* song = Engine::getSong();
		auto* engine = Engine::audioEngine();
		auto track = InstrumentTrack{song};

		const auto stale = syntheticInputAnchor();
		engine->setInputClockAnchor(777, stale);
		song->recording().setArmed(&track, true);
		QVERIFY(song->recording().start(RecordingSession::ArmMode::Immediate));

		// start() invalidates the previous mapping. beginCapture() must not
		// replace it with a wall-clock anchor before the first audio block.
		QVERIFY(!engine->inputSampleForTime(stale));

		song->recording().stop();
		song->recording().setArmed(&track, false);
	}

	//! A real device callback publishes the block boundary for the session.
	void RenderCallback_PublishesBlockCorrelation()
	{
		auto* song = Engine::getSong();
		auto* engine = Engine::audioEngine();
		auto track = InstrumentTrack{song};
		const auto period = engine->framesPerPeriod();

		song->recording().setArmed(&track, true);
		QVERIFY(song->recording().start(RecordingSession::ArmMode::Immediate));

		std::vector<std::vector<float>> channels(2,
			std::vector<float>(period, 0.f));
		float* pointers[2] = {channels[0].data(), channels[1].data()};
		const auto before = std::chrono::steady_clock::now();
		engine->renderNextBuffer(PlanarBufferView<float>{pointers, 2, period});
		const auto after = std::chrono::steady_clock::now();

		const auto mapped = engine->inputSampleForTime(after);
		QVERIFY(mapped);
		// The mapped sample can lead the session clock because the engine
		// renders the block ahead of the callback return, but it cannot exceed
		// the wall time that elapsed.
		const auto elapsed = framesForDuration(after - before);
		QVERIFY(*mapped <= static_cast<std::uint64_t>(std::max<f_cnt_t>(elapsed, 0) + 1));
		QCOMPARE(song->recording().sampleClock(), static_cast<std::uint64_t>(period));

		song->recording().stop();
		song->recording().setArmed(&track, false);
	}

	//! The count-in boundary lies inside the last block. Its capture start and
	//! MIDI timestamp mapping must use that block's boundary, not now().
	void CountIn_NonAlignedBoundaryKeepsBlockCorrelation()
	{
		auto* song = Engine::getSong();
		auto* engine = Engine::audioEngine();
		auto track = InstrumentTrack{song};
		const auto period = engine->framesPerPeriod();
		constexpr auto nonAligned = f_cnt_t{37};

		song->recording().setArmed(&track, true);
		QVERIFY(song->recording().start(RecordingSession::ArmMode::CountIn));

		// Leave exactly one block plus an intra-block remainder before capture.
		const auto lead = song->recording().countInFramesRemaining() - period - nonAligned;
		QVERIFY(lead > 0);
		song->recording().advance(lead);

		const auto anchor = syntheticInputAnchor();
		const auto firstBlock = song->recording().sampleClock();
		QCOMPARE(firstBlock, static_cast<std::uint64_t>(lead));
		engine->setInputClockAnchor(firstBlock, anchor);

		// Consume the full block; only the non-aligned remainder is left.
		song->recording().advance(period);
		QCOMPARE(song->recording().countInFramesRemaining(), nonAligned);

		const auto boundaryBlock = song->recording().sampleClock();
		const auto boundaryTime = timestampForFrames(anchor, period);
		engine->setInputClockAnchor(boundaryBlock, boundaryTime);

		// The transition consumes only the remainder, so capture starts partway
		// through this block.
		song->recording().advance(period);
		QCOMPARE(song->recording().captureStartSample(),
			boundaryBlock + static_cast<std::uint64_t>(nonAligned));

		// The mapping still describes the block boundary itself: an event at
		// the block start is not shifted to the capture start.
		const auto atBoundary = engine->inputSampleForTime(boundaryTime);
		QVERIFY(atBoundary);
		QCOMPARE(*atBoundary, boundaryBlock);

		// An event after capture starts maps by the same intra-block offset.
		const auto afterBoundary = engine->inputSampleForTime(
			timestampForFrames(boundaryTime, nonAligned + 5));
		QVERIFY(afterBoundary);
		QCOMPARE(*afterBoundary,
			boundaryBlock + static_cast<std::uint64_t>(nonAligned + 5));

		song->recording().stop();
		song->recording().setArmed(&track, false);
	}

	//! A trigger begins partway through a block for the same reason.
	void Trigger_NonAlignedBoundaryKeepsBlockCorrelation()
	{
		auto* song = Engine::getSong();
		auto* engine = Engine::audioEngine();
		auto audio = SampleTrack{song};
		auto midi = InstrumentTrack{song};
		constexpr auto id = quint64{0x69c1};
		constexpr auto blockStart = std::uint64_t{1000};
		constexpr auto triggerOffset = f_cnt_t{13};

		engine->registerTrackInput(id, QStringLiteral("clock-trigger"), 1);
		audio.bindCaptureSource(id, makeAudioInputSource(
			QStringLiteral("test:clock-trigger"), QStringLiteral("Clock Trigger"), 1, {}));
		song->recording().setArmed(&audio, true);
		song->recording().setArmed(&midi, true);
		QVERIFY(song->recording().start(RecordingSession::ArmMode::InputTrigger));

		// Trigger waiting advances the session clock. Publish the block boundary
		// the audio engine would publish before polling its input.
		song->recording().advance(static_cast<f_cnt_t>(blockStart));
		QCOMPARE(song->recording().sampleClock(), blockStart);
		const auto anchor = syntheticInputAnchor();
		engine->setInputClockAnchor(blockStart, anchor);

		std::vector<float> block(4, 0.f);
		block[0] = 0.5f;
		const float* pointer = block.data();
		engine->pushTrackInputFrames(id, {&pointer, 1, 4},
			blockStart + static_cast<std::uint64_t>(triggerOffset));
		engine->drainTrackInputFrames();
		song->recording().pollInputTriggers();

		const auto captureStart = blockStart + static_cast<std::uint64_t>(triggerOffset);
		QCOMPARE(song->recording().captureStartSample(), captureStart);

		// The anchor stays on the block boundary; it is not moved to capture
		// start or to the time the trigger callback happened to run.
		const auto atBoundary = engine->inputSampleForTime(anchor);
		QVERIFY(atBoundary);
		QCOMPARE(*atBoundary, blockStart);

		const auto afterBoundary = engine->inputSampleForTime(
			timestampForFrames(anchor, triggerOffset + 2));
		QVERIFY(afterBoundary);
		QCOMPARE(*afterBoundary, captureStart + 2);

		song->recording().stop();
		song->recording().setArmed(&audio, false);
		song->recording().setArmed(&midi, false);
		engine->unregisterTrackInput(id);
	}
};

QTEST_GUILESS_MAIN(AudioEngineClockCorrelationTest)
#include "AudioEngineClockCorrelationTest.moc"
