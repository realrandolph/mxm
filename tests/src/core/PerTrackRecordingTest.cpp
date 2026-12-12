/*
 * PerTrackRecordingTest.cpp - assigned source isolation for recording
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

#include "SampleRecordHandle.h"

#include <QtTest>

#include <algorithm>
#include <memory>
#include <array>
#include <vector>

#include "AudioEngine.h"
#include "Engine.h"
#include "SampleCapture.h"
#include "SampleClip.h"
#include "SampleTrack.h"
#include "Song.h"

using namespace mxm;

class PerTrackRecordingTest : public QObject
{
	Q_OBJECT

private slots:
	void initTestCase() { Engine::init(true); }
	void cleanupTestCase() { Engine::destroy(); }

	//! A per-track backend stream reaches the recording writer.
	void Recording_UsesPerTrackCaptureBuffer()
	{
		auto* engine = Engine::audioEngine();
		QVERIFY(engine != nullptr);
		const auto guard = engine->requestChangesGuard();
		constexpr auto trackInputId = quint64{0x51a3};
		const auto frames = engine->framesPerPeriod();
		const auto left = std::vector<float>(frames, 0.25f);
		const auto right = std::vector<float>(frames, -0.5f);
		const auto pointers = std::array<const float*, 2>{left.data(), right.data()};
		engine->registerTrackInput(trackInputId, QStringLiteral("Track input"), 2);
		engine->pushTrackInputFrames(trackInputId, {pointers.data(), 2, frames});
		engine->renderNextPeriod();

		auto song = Engine::getSong();
		auto track = SampleTrack{song};
		auto clip = SampleClip{&track};
		auto session = std::make_shared<SampleRecordSession>();
		session->source = makeAudioInputSource(
			QStringLiteral("sdl:headset"), QStringLiteral("Headset microphone"),
			2, {QStringLiteral("Headset microphone")});
		session->trackInputId = trackInputId;
		session->destinationChannels = {0, 1};
		session->capture = std::make_shared<SampleCapture>(
			engine->outputSampleRate(), AudioChannelLayout::stereo(), frames, 8);
		auto handle = SampleRecordHandle{&clip, session};
		handle.play(nullptr);

		QCOMPARE(session->recordedFrames.load(), static_cast<std::uint64_t>(frames));
		const auto result = session->capture->finish();
		QVERIFY(result && !result->empty());
		for (f_cnt_t frame = 0; frame < frames; ++frame)
		{
			QCOMPARE(result->sample(frame, 0), 0.25f);
			QCOMPARE(result->sample(frame, 1), -0.5f);
		}
		engine->unregisterTrackInput(trackInputId);
	}

	void Recording_EightTracksKeepMonoInputsIsolated()
	{
		auto* engine = Engine::audioEngine();
		QVERIFY(engine != nullptr);
		const auto guard = engine->requestChangesGuard();
		constexpr auto trackCount = ch_cnt_t{8};
		const auto frames = engine->framesPerPeriod();
		const auto song = Engine::getSong();
		auto tracks = std::array<std::unique_ptr<SampleTrack>, 8>{};
		auto clips = std::array<std::unique_ptr<SampleClip>, 8>{};
		auto sessions = std::array<std::shared_ptr<SampleRecordSession>, 8>{};
		auto input = std::array<std::vector<float>, 8>{};
		auto pointers = std::array<const float*, 8>{};
		const auto firstId = quint64{0x5200};

		for (ch_cnt_t channel = 0; channel < trackCount; ++channel)
		{
			input[channel].assign(frames, static_cast<float>(channel + 1) / 10.f);
			pointers[channel] = input[channel].data();
			engine->registerTrackInput(firstId + channel,
				QStringLiteral("Mono input %1").arg(channel + 1), 1);
			engine->pushTrackInputFrames(firstId + channel,
				PlanarBufferView<const float>{&pointers[channel], 1, frames});

			tracks[channel] = std::make_unique<SampleTrack>(song);
			clips[channel] = std::make_unique<SampleClip>(tracks[channel].get());
			sessions[channel] = std::make_shared<SampleRecordSession>();
			sessions[channel]->source = makeAudioInputSource(
				QStringLiteral("input:%1").arg(channel), QStringLiteral("Input %1").arg(channel + 1),
				1, {QStringLiteral("input:%1").arg(channel)});
			sessions[channel]->trackInputId = firstId + channel;
			sessions[channel]->capture = std::make_shared<SampleCapture>(
				engine->outputSampleRate(), AudioChannelLayout::mono(), frames, 8);
		}

		engine->renderNextPeriod();
		auto handles = std::array<std::unique_ptr<SampleRecordHandle>, 8>{};
		for (ch_cnt_t channel = 0; channel < trackCount; ++channel)
		{
			handles[channel] = std::make_unique<SampleRecordHandle>(clips[channel].get(), sessions[channel]);
			handles[channel]->play(nullptr);
			QCOMPARE(sessions[channel]->recordedFrames.load(), static_cast<std::uint64_t>(frames));
			const auto result = sessions[channel]->capture->finish();
			QVERIFY(result && !result->empty());
			QCOMPARE(result->channels(), ch_cnt_t{1});
			for (f_cnt_t frame = 0; frame < frames; ++frame)
			{
				QCOMPARE(result->sample(frame, 0), input[channel][frame]);
			}
			engine->unregisterTrackInput(firstId + channel);
		}
	}

	//! A negotiated mono source feeds Left and Right destinations at the same level.
	void Recording_MonoSourceLeftAndRightDestinationsKeepTheirLevels()
	{
		auto* engine = Engine::audioEngine();
		const auto guard = engine->requestChangesGuard();
		constexpr auto trackInputId = quint64{0x5208};
		const auto frames = engine->framesPerPeriod();
		constexpr auto level = 0.375f;
		const auto mono = std::vector<float>(frames, level);
		const auto pointer = std::array<const float*, 1>{mono.data()};
		engine->registerTrackInput(trackInputId, QStringLiteral("Mono input"), 1);

		auto leftTrack = SampleTrack{Engine::getSong()};
		leftTrack.bindCaptureSource(trackInputId, makeAudioInputSource(
			QStringLiteral("mono"), QStringLiteral("Mono"), 2, {}, true));
		leftTrack.setRecordChannel(1);
		QVERIFY(leftTrack.openSessionCapture(TimePos{}));
		leftTrack.engageSessionCapture();

		auto rightTrack = SampleTrack{Engine::getSong()};
		rightTrack.bindCaptureSource(trackInputId, makeAudioInputSource(
			QStringLiteral("mono"), QStringLiteral("Mono"), 2, {}, true));
		rightTrack.setRecordChannel(2);
		QVERIFY(rightTrack.openSessionCapture(TimePos{}));
		rightTrack.engageSessionCapture();

		engine->pushTrackInputFrames(trackInputId, {pointer.data(), 1, frames});
		engine->renderNextPeriod();
		leftTrack.stopRecording(false);
		rightTrack.stopRecording(false);

		auto* leftClip = dynamic_cast<SampleClip*>(leftTrack.getClip(0));
		auto* rightClip = dynamic_cast<SampleClip*>(rightTrack.getClip(0));
		QVERIFY(leftClip);
		QVERIFY(rightClip);
		const auto left = leftClip->sample().buffer();
		const auto right = rightClip->sample().buffer();
		QVERIFY(left && !left->empty());
		QVERIFY(right && !right->empty());
		QCOMPARE(left->channels(), ch_cnt_t{2});
		QCOMPARE(right->channels(), ch_cnt_t{2});
		for (f_cnt_t frame = 0; frame < frames; ++frame)
		{
			QCOMPARE(left->sample(frame, 0), level);
			QCOMPARE(left->sample(frame, 1), 0.f);
			QCOMPARE(right->sample(frame, 0), 0.f);
			QCOMPARE(right->sample(frame, 1), level);
		}
		engine->unregisterTrackInput(trackInputId);
	}

	//! All channels on a mono source is a centered mono take that plays back equally on L/R.
	void Recording_MonoSourceAllChannelsCentersPlayback()
	{
		auto* engine = Engine::audioEngine();
		const auto guard = engine->requestChangesGuard();
		constexpr auto trackInputId = quint64{0x5209};
		const auto frames = engine->framesPerPeriod();
		constexpr auto level = 0.375f;
		const auto mono = std::vector<float>(frames, level);
		const auto pointer = std::array<const float*, 1>{mono.data()};
		engine->registerTrackInput(trackInputId, QStringLiteral("Mono input"), 1);

		auto track = SampleTrack{Engine::getSong()};
		track.bindCaptureSource(trackInputId, makeAudioInputSource(
			QStringLiteral("mono"), QStringLiteral("Mono"), 2, {}, true));
		QVERIFY(track.openSessionCapture(TimePos{}));
		track.engageSessionCapture();
		engine->pushTrackInputFrames(trackInputId, {pointer.data(), 1, frames});
		engine->renderNextPeriod();
		track.stopRecording(false);

		auto* clip = dynamic_cast<SampleClip*>(track.getClip(0));
		QVERIFY(clip);
		const auto recorded = clip->sample().buffer();
		QVERIFY(recorded && !recorded->empty());
		QCOMPARE(recorded->channels(), ch_cnt_t{1});
		QVERIFY(recorded->layout() == AudioChannelLayout::mono());
		for (f_cnt_t frame = 0; frame < frames; ++frame)
		{
			QCOMPARE(recorded->sample(frame, 0), level);
		}

		const auto playbackFrames = std::min<f_cnt_t>(frames, DEFAULT_BUFFER_SIZE);
		auto left = std::vector<float>(playbackFrames, 0.f);
		auto right = std::vector<float>(playbackFrames, 0.f);
		auto destination = std::array<float*, 2>{left.data(), right.data()};
		auto playback = Sample::PlaybackState{};
		clip->sample().play(PlanarBufferView<float>{destination.data(), 2, playbackFrames},
			AudioChannelLayout::stereo(), &playback, playbackFrames);
		for (f_cnt_t frame = 0; frame < playbackFrames; ++frame)
		{
			QCOMPARE(left[frame], level);
			QCOMPARE(right[frame], level);
		}
		engine->unregisterTrackInput(trackInputId);
	}

	//! A stereo source keeps both channels even when only the left side carries a signal.
	void Recording_StereoSourceWithLeftOnlyInputRemainsStereo()
	{
		auto* engine = Engine::audioEngine();
		const auto guard = engine->requestChangesGuard();
		constexpr auto trackInputId = quint64{0x520a};
		const auto frames = engine->framesPerPeriod();
		constexpr auto level = 0.625f;
		const auto left = std::vector<float>(frames, level);
		const auto right = std::vector<float>(frames, 0.f);
		const auto pointers = std::array<const float*, 2>{left.data(), right.data()};
		engine->registerTrackInput(trackInputId, QStringLiteral("Stereo input"), 2);

		auto track = SampleTrack{Engine::getSong()};
		track.bindCaptureSource(trackInputId, makeAudioInputSource(
			QStringLiteral("stereo"), QStringLiteral("Stereo"), 2, {}, true));
		QVERIFY(track.openSessionCapture(TimePos{}));
		track.engageSessionCapture();
		engine->pushTrackInputFrames(trackInputId, {pointers.data(), 2, frames});
		engine->renderNextPeriod();
		track.stopRecording(false);

		auto* clip = dynamic_cast<SampleClip*>(track.getClip(0));
		QVERIFY(clip);
		const auto recorded = clip->sample().buffer();
		QVERIFY(recorded && !recorded->empty());
		QCOMPARE(recorded->channels(), ch_cnt_t{2});
		QVERIFY(recorded->layout() == AudioChannelLayout::stereo());
		for (f_cnt_t frame = 0; frame < frames; ++frame)
		{
			QCOMPARE(recorded->sample(frame, 0), level);
			QCOMPARE(recorded->sample(frame, 1), 0.f);
		}
		engine->unregisterTrackInput(trackInputId);
	}

	//! An empty period is not a failed capture. Only a reported open/reader failure is.
	void Recording_EmptySnapshotIsNotUnavailable()
	{
		auto* engine = Engine::audioEngine();
		const auto guard = engine->requestChangesGuard();
		constexpr auto trackInputId = quint64{0x51a4};
		engine->registerTrackInput(trackInputId, QStringLiteral("Track input"), 2);
		engine->renderNextPeriod();

		auto track = SampleTrack{Engine::getSong()};
		auto clip = SampleClip{&track};
		auto session = std::make_shared<SampleRecordSession>();
		session->source = makeAudioInputSource(
			QStringLiteral("sdl:headset"), QStringLiteral("Headset microphone"),
			2, {QStringLiteral("Headset microphone")});
		session->trackInputId = trackInputId;
		session->destinationChannels = {0, 1};
		session->capture = std::make_shared<SampleCapture>(
			engine->outputSampleRate(), AudioChannelLayout::stereo(), engine->framesPerPeriod(), 8);
		auto handle = SampleRecordHandle{&clip, session};
		handle.play(nullptr);

		QVERIFY(!session->inputUnavailable.load());
		QCOMPARE(session->recordedFrames.load(), static_cast<std::uint64_t>(0));
		engine->unregisterTrackInput(trackInputId);
	}

	void Recording_FailedCaptureSetsInputUnavailable()
	{
		auto* engine = Engine::audioEngine();
		const auto guard = engine->requestChangesGuard();
		constexpr auto trackInputId = quint64{0x51a5};
		engine->registerTrackInput(trackInputId, QStringLiteral("Track input"), 2);
		engine->setTrackInputCaptureFailed(trackInputId, true);
		QVERIFY(engine->trackInputCaptureFailed(trackInputId));

		auto track = SampleTrack{Engine::getSong()};
		auto clip = SampleClip{&track};
		auto session = std::make_shared<SampleRecordSession>();
		session->source = makeAudioInputSource(
			QStringLiteral("sdl:headset"), QStringLiteral("Headset microphone"),
			2, {QStringLiteral("Headset microphone")});
		session->trackInputId = trackInputId;
		session->destinationChannels = {0, 1};
		session->capture = std::make_shared<SampleCapture>(
			engine->outputSampleRate(), AudioChannelLayout::stereo(), engine->framesPerPeriod(), 8);
		auto handle = SampleRecordHandle{&clip, session};
		handle.play(nullptr);

		QVERIFY(session->inputUnavailable.load());
		QCOMPARE(session->recordedFrames.load(), static_cast<std::uint64_t>(0));
		engine->setTrackInputCaptureFailed(trackInputId, false);
		QVERIFY(!engine->trackInputCaptureFailed(trackInputId));
		engine->unregisterTrackInput(trackInputId);
	}
};

QTEST_GUILESS_MAIN(PerTrackRecordingTest)
#include "PerTrackRecordingTest.moc"
