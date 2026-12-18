/*
 * SurroundHrtfTest.cpp - tests for 2D surround panning, HRTF binaural rendering,
 *                        mastered stereo HRTF export, and backend hardware latency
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
 */

#include <QDomDocument>
#include <QTemporaryDir>
#include <QtTest>

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>
#include <vector>

#include "AudioBuffer.h"
#include "AudioChannelBuffer.h"
#include "AudioChannelLayout.h"
#include "AudioDevice.h"
#include "AudioEngine.h"
#include "AudioFileWave.h"
#include "AudioBusHandle.h"
#include "Engine.h"
#include "HrtfBinauralRenderer.h"
#include "InstrumentTrack.h"
#include "Mixer.h"
#include "OutputSettings.h"
#include "PlayHandle.h"
#include "RecordingSession.h"
#include "SampleBuffer.h"
#include "SampleTrack.h"
#include "Song.h"

namespace
{

using namespace mxm;

class ConstantStereoPlayHandle : public PlayHandle
{
public:
	ConstantStereoPlayHandle(AudioBusHandle* bus, float left, float right)
		: PlayHandle(Type::SamplePlayHandle)
		, m_left(left)
		, m_right(right)
	{
		setAudioBusHandle(bus);
		setUsesBuffer(true);
	}

	void play(SampleFrame* buffer) override
	{
		const auto fpp = Engine::audioEngine()->framesPerPeriod();
		for (f_cnt_t f = 0; f < fpp; ++f)
		{
			buffer[f] = SampleFrame{m_left, m_right};
		}
	}

	bool isFinished() const override { return false; }
	bool isFromTrack(const Track*) const override { return false; }

private:
	float m_left;
	float m_right;
};

class LatencyStubAudioDevice : public AudioDevice
{
public:
	LatencyStubAudioDevice(AudioEngine* engine, f_cnt_t latencyFrames)
		: AudioDevice(DEFAULT_CHANNELS, engine)
		, m_latency(latencyFrames)
	{
	}

	auto hardwareLatencyFrames() const -> f_cnt_t override { return m_latency; }

private:
	void startProcessingImpl() override {}
	void stopProcessingImpl() override {}
	f_cnt_t m_latency = 0;
};

auto firstPeakIndex(const std::vector<float>& signal) -> int
{
	float bestVal = 0.f;
	int bestIdx = -1;
	for (std::size_t i = 0; i < signal.size(); ++i)
	{
		const float v = std::abs(signal[i]);
		if (v > bestVal)
		{
			bestVal = v;
			bestIdx = static_cast<int>(i);
		}
	}
	return bestIdx;
}

auto rmsEnergy(const std::vector<float>& signal) -> float
{
	double sum = 0.0;
	for (float s : signal) { sum += static_cast<double>(s) * s; }
	return signal.empty() ? 0.f : static_cast<float>(std::sqrt(sum / static_cast<double>(signal.size())));
}

} // namespace

class SurroundHrtfTest : public QObject
{
	Q_OBJECT

private slots:
	void initTestCase()
	{
		Engine::init(true);
	}

	void cleanupTestCase()
	{
		Engine::destroy();
	}

	void SurroundPanGains51And71()
	{
		const auto l51 = AudioChannelLayout::surround51();
		std::array<float, 6> g{};

		// Neutral center (0, 0, 0): FL and FR at unity, rear/center/LFE silent.
		computeSurroundPanGains(l51, 0.f, 0.f, 0.f, g);
		QCOMPARE(g[0], 1.f);
		QCOMPARE(g[1], 1.f);
		QVERIFY(std::abs(g[2]) < 1e-5f);
		QVERIFY(std::abs(g[3]) < 1e-5f);
		QVERIFY(std::abs(g[4]) < 1e-5f);
		QVERIFY(std::abs(g[5]) < 1e-5f);

		// Pure front center (0, +1, 0): focuses cleanly into FC.
		computeSurroundPanGains(l51, 0.f, 1.f, 0.f, g);
		QVERIFY(g[2] > 0.99f);
		QVERIFY(g[0] < 1e-4f);
		QVERIFY(g[1] < 1e-4f);

		// Pure back left (-1, -1, 0.75): BL = 1, LFE = 0.75, FL/FR/BR = 0.
		computeSurroundPanGains(l51, -1.f, -1.f, 0.75f, g);
		QVERIFY(g[4] > 0.99f);
		QVERIFY(std::abs(g[3] - 0.75f) < 1e-5f);
		QVERIFY(g[0] < 1e-4f);
		QVERIFY(g[1] < 1e-4f);
		QVERIFY(g[5] < 1e-4f);

		// 7.1 layout at panY = -0.5 hits pure Side Left / Side Right (channels 6, 7).
		const auto l71 = AudioChannelLayout::surround71();
		std::array<float, 8> g71{};
		computeSurroundPanGains(l71, 0.f, -0.5f, 0.f, g71);
		QVERIFY(g71[6] > 0.99f);
		QVERIFY(g71[7] > 0.99f);
		QVERIFY(g71[0] < 1e-4f);
		QVERIFY(g71[4] < 1e-4f);
	}

	void AudioBus2dSurroundPanAndLfe()
	{
		const auto guard = Engine::audioEngine()->requestChangesGuard();

		FloatModel vol(100.f, 0.f, 200.f, 0.1f, nullptr);
		FloatModel panX(-100.f, -100.f, 100.f, 0.1f, nullptr);
		FloatModel panY(-100.f, -100.f, 100.f, 0.1f, nullptr);
		FloatModel lfe(50.f, 0.f, 100.f, 0.1f, nullptr);
		BoolModel muted(false, nullptr);

		AudioBusHandle bus(QStringLiteral("SurroundPanBus"), false, &vol, &panX, &muted, &panY, &lfe);
		bus.setChannelLayout(AudioChannelLayout::surround51());

		ConstantStereoPlayHandle ph(&bus, 0.8f, 0.4f);
		ph.doProcessing();
		bus.addPlayHandle(&ph);
		Engine::mixer()->processGraph({&bus});
		bus.removePlayHandle(&ph);

		const auto out = logicalBuffers(bus.audioBuffer(), bus.channelLayout());
		// Back-Left (-100, -100) + 50% LFE: BL gets 0.8, LFE gets 0.5 * ((0.8+0.4)/2) = 0.3, FL/FR/BR silent.
		QVERIFY(std::abs(out.bufferPtr(0)[0]) < 1e-4f);
		QVERIFY(std::abs(out.bufferPtr(1)[0]) < 1e-4f);
		QVERIFY(std::abs(out.bufferPtr(3)[0] - 0.3f) < 1e-3f);
		QVERIFY(std::abs(out.bufferPtr(4)[0] - 0.8f) < 1e-3f);
		QVERIFY(std::abs(out.bufferPtr(5)[0]) < 1e-4f);
	}

	void TrackSurroundPanXmlRoundTrip()
	{
		auto* song = Engine::getSong();
		auto* iTrack = dynamic_cast<InstrumentTrack*>(Track::create(Track::Type::Instrument, song));
		auto* sTrack = dynamic_cast<SampleTrack*>(Track::create(Track::Type::Sample, song));
		QVERIFY(iTrack && sTrack);

		iTrack->panningModel()->setValue(-42.5f);
		iTrack->surroundFrontBackModel()->setValue(-75.0f);
		iTrack->lfeSendModel()->setValue(35.0f);
		iTrack->surroundHeightModel()->setValue(65.0f);

		sTrack->panningModel()->setValue(60.0f);
		sTrack->surroundFrontBackModel()->setValue(80.0f);
		sTrack->lfeSendModel()->setValue(25.0f);
		sTrack->surroundHeightModel()->setValue(90.0f);

		QDomDocument doc;
		auto iElem = doc.createElement(QStringLiteral("instrumenttrack"));
		auto sElem = doc.createElement(QStringLiteral("sampletrack"));
		iTrack->saveTrackSpecificSettings(doc, iElem, false);
		sTrack->saveTrackSpecificSettings(doc, sElem, false);

		iTrack->surroundFrontBackModel()->setValue(0.f);
		iTrack->lfeSendModel()->setValue(0.f);
		iTrack->surroundHeightModel()->setValue(0.f);
		sTrack->surroundFrontBackModel()->setValue(0.f);
		sTrack->lfeSendModel()->setValue(0.f);
		sTrack->surroundHeightModel()->setValue(0.f);

		iTrack->loadTrackSpecificSettings(iElem);
		sTrack->loadTrackSpecificSettings(sElem);

		QVERIFY(std::abs(iTrack->surroundFrontBackModel()->value() - (-75.0f)) < 0.01f);
		QVERIFY(std::abs(iTrack->lfeSendModel()->value() - 35.0f) < 0.01f);
		QVERIFY(std::abs(iTrack->surroundHeightModel()->value() - 65.0f) < 0.01f);
		QVERIFY(std::abs(sTrack->surroundFrontBackModel()->value() - 80.0f) < 0.01f);
		QVERIFY(std::abs(sTrack->lfeSendModel()->value() - 25.0f) < 0.01f);
		QVERIFY(std::abs(sTrack->surroundHeightModel()->value() - 90.0f) < 0.01f);

		// Legacy XML without pan_y/lfe/pan_z resets cleanly to 0.
		QDomDocument legacyDoc;
		auto legacyElem = legacyDoc.createElement(QStringLiteral("sampletrack"));
		sTrack->loadTrackSpecificSettings(legacyElem);
		QCOMPARE(sTrack->surroundFrontBackModel()->value(), 0.f);
		QCOMPARE(sTrack->lfeSendModel()->value(), 0.f);
		QCOMPARE(sTrack->surroundHeightModel()->value(), 0.f);

		delete iTrack;
		delete sTrack;
	}

	void HrtfBinauralItdIldFrontBackAndLfe()
	{
		constexpr sample_rate_t sr = 48000;
		constexpr f_cnt_t frames = 512;
		const auto layout = AudioChannelLayout::surround71();

		HrtfBinauralRenderer hrtf;
		hrtf.prepare(layout, sr);

		const auto renderImpulse = [&](ch_cnt_t activeChannel) {
			hrtf.reset();
			std::vector<std::vector<float>> src(layout.channels(), std::vector<float>(frames, 0.f));
			src[activeChannel][32] = 1.0f;
			std::array<const float*, MaxChannelsPerAudioBuffer> srcPtrs{};
			for (ch_cnt_t ch = 0; ch < layout.channels(); ++ch) { srcPtrs[ch] = src[ch].data(); }

			std::vector<float> outL(frames, 0.f);
			std::vector<float> outR(frames, 0.f);
			std::array<float*, 2> dstPtrs{outL.data(), outR.data()};
			hrtf.process(
				PlanarBufferView<const float>{srcPtrs.data(), layout.channels(), frames},
				PlanarBufferView<float>{dstPtrs.data(), 2, frames});
			return std::pair{outL, outR};
		};

		// SideLeft (ch 6, -90 deg): Left ear arrives significantly earlier & louder than Right ear.
		const auto [slL, slR] = renderImpulse(6);
		const int slPeakL = firstPeakIndex(slL);
		const int slPeakR = firstPeakIndex(slR);
		QVERIFY2(slPeakL >= 32 && slPeakR > slPeakL + 15,
			qPrintable(QStringLiteral("Expected ITD on SideLeft: L=%1 R=%2").arg(slPeakL).arg(slPeakR)));
		QVERIFY(rmsEnergy(slL) > rmsEnergy(slR) * 1.25f);

		// SideRight (ch 7, +90 deg): mirror image — Right ear arrives earlier & louder than Left ear.
		const auto [srL, srR] = renderImpulse(7);
		const int srPeakL = firstPeakIndex(srL);
		const int srPeakR = firstPeakIndex(srR);
		QVERIFY(srPeakR >= 32 && srPeakL > srPeakR + 15);
		QVERIFY(rmsEnergy(srR) > rmsEnergy(srL) * 1.25f);

		// LFE (ch 3): exact L/R symmetry (zero ITD/ILD).
		const auto [lfeL, lfeR] = renderImpulse(3);
		QVERIFY(rmsEnergy(lfeL) > 0.001f);
		for (f_cnt_t f = 0; f < frames; ++f)
		{
			QVERIFY(std::abs(lfeL[f] - lfeR[f]) < 1e-6f);
		}

		// FrontLeft (ch 0) vs BackLeft (ch 4) on 8 kHz tone: rear pinna shelf attenuates HF vs front.
		const auto renderHighFreq = [&](ch_cnt_t activeChannel) {
			hrtf.reset();
			std::vector<std::vector<float>> src(layout.channels(), std::vector<float>(frames, 0.f));
			for (f_cnt_t f = 0; f < frames; ++f)
			{
				src[activeChannel][f] = std::sin(2.f * std::numbers::pi_v<float> * 8000.f * f / sr);
			}
			std::array<const float*, MaxChannelsPerAudioBuffer> srcPtrs{};
			for (ch_cnt_t ch = 0; ch < layout.channels(); ++ch) { srcPtrs[ch] = src[ch].data(); }
			std::vector<float> outL(frames, 0.f);
			std::vector<float> outR(frames, 0.f);
			std::array<float*, 2> dstPtrs{outL.data(), outR.data()};
			hrtf.process(
				PlanarBufferView<const float>{srcPtrs.data(), layout.channels(), frames},
				PlanarBufferView<float>{dstPtrs.data(), 2, frames});
			return rmsEnergy(outL) + rmsEnergy(outR);
		};
		QVERIFY(renderHighFreq(0) > renderHighFreq(4) * 1.2f);
	}

	void MasteredStereoHrtfExportDiffersFromPlainDownmix()
	{
		QTemporaryDir dir;
		QVERIFY(dir.isValid());

		const auto layout51 = AudioChannelLayout::surround51();
		constexpr sample_rate_t sr = 48000;
		constexpr f_cnt_t frames = 256;

		auto sourceBuf = createChannelBuffer(frames, layout51);
		sourceBuf->silenceAllChannels();
		auto logical = logicalBuffers(*sourceBuf, layout51);
		// Put an impulse on BackRight (ch 5) only.
		logical.bufferPtr(5)[24] = 0.9f;

		OutputSettings plainSettings(sr, 160, OutputSettings::BitDepth::Depth32Bit);
		plainSettings.setHrtfBinaural(false);

		OutputSettings hrtfSettings(sr, 160, OutputSettings::BitDepth::Depth32Bit);
		hrtfSettings.setHrtfBinaural(true);

		const QString plainPath = dir.filePath(QStringLiteral("plain.wav"));
		const QString hrtfPath = dir.filePath(QStringLiteral("hrtf.wav"));

		{
			bool ok = false;
			AudioFileWave plainDev(plainSettings, AudioChannelLayout::stereo(), ok, plainPath, Engine::audioEngine());
			QVERIFY(ok);
			plainDev.writeBuffer(logical, layout51);
		}
		{
			bool ok = false;
			AudioFileWave hrtfDev(hrtfSettings, AudioChannelLayout::stereo(), ok, hrtfPath, Engine::audioEngine());
			QVERIFY(ok);
			hrtfDev.writeBuffer(logical, layout51);
		}

		const auto plainSample = SampleBuffer::fromFile(plainPath);
		const auto hrtfSample = SampleBuffer::fromFile(hrtfPath);
		QCOMPARE(plainSample->channels(), ch_cnt_t{2});
		QCOMPARE(hrtfSample->channels(), ch_cnt_t{2});

		// Plain ITU downmix puts BackRight strictly in R (L == 0).
		// HRTF binaural produces spatialized acoustic crosstalk in L (delayed via ITD) + R!
		float plainLeftPeak = 0.f;
		float hrtfLeftPeak = 0.f;
		float hrtfRightPeak = 0.f;
		for (std::size_t f = 0; f < hrtfSample->size(); ++f)
		{
			plainLeftPeak = std::max(plainLeftPeak, std::abs(plainSample->interleavedData()[f * 2]));
			hrtfLeftPeak = std::max(hrtfLeftPeak, std::abs(hrtfSample->interleavedData()[f * 2]));
			hrtfRightPeak = std::max(hrtfRightPeak, std::abs(hrtfSample->interleavedData()[f * 2 + 1]));
		}
		QVERIFY(plainLeftPeak < 1e-5f);
		QVERIFY(hrtfRightPeak > 0.1f);
		QVERIFY(hrtfLeftPeak > 0.05f);
		QVERIFY(hrtfRightPeak > hrtfLeftPeak);
	}

	void RecordingSessionQueriesBackendHardwareLatency()
	{
		auto* engine = Engine::audioEngine();
		auto& recording = Engine::getSong()->recording();

		// Explicit override takes precedence.
		recording.setHardwareLatencyFrames(256);
		QCOMPARE(recording.hardwareLatencyFrames(), 256);

		// Resetting override (< 0) queries AudioDevice::hardwareLatencyFrames().
		recording.setHardwareLatencyFrames(-1);
		QCOMPARE(recording.hardwareLatencyFrames(), 0); // AudioDummy reports 0.

		engine->storeAudioDevice();
		auto* stub = new LatencyStubAudioDevice(engine, 384);
		engine->setAudioDevice(stub, false);
		QCOMPARE(recording.hardwareLatencyFrames(), 384);

		// Explicit override still wins over backend value.
		recording.setHardwareLatencyFrames(64);
		QCOMPARE(recording.hardwareLatencyFrames(), 64);

		recording.setHardwareLatencyFrames(-1);
		engine->restoreAudioDevice();
		QCOMPARE(recording.hardwareLatencyFrames(), 0);
	}
};

QTEST_GUILESS_MAIN(SurroundHrtfTest)
#include "SurroundHrtfTest.moc"
