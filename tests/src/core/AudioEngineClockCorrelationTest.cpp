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
#include "Engine.h"
#include "InstrumentTrack.h"
#include "MidiEvent.h"
#include "Song.h"

using namespace mxm;

namespace
{

//! A non-zero steady-clock point that is not the "no timestamp" sentinel.
auto syntheticInputAnchor() -> MidiEvent::InputTimestamp
{
	return MidiEvent::InputTimestamp{} + std::chrono::hours(3);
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

};

QTEST_GUILESS_MAIN(AudioEngineClockCorrelationTest)
#include "AudioEngineClockCorrelationTest.moc"
