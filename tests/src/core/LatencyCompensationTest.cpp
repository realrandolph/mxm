/*
 * LatencyCompensationTest.cpp - regression tests for Plugin Delay Compensation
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

#include <QCoreApplication>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <memory>
#include <vector>

#include "AudioBusHandle.h"
#include "AudioChannelBuffer.h"
#include "AudioChannelLayout.h"
#include "AudioDelayLine.h"
#include "AudioEngine.h"
#include "Effect.h"
#include "EffectChain.h"
#include "EffectControls.h"
#include "Engine.h"
#include "InstrumentTrack.h"
#include "Mixer.h"
#include "MxmBridge.h"
#include "MxmPluginBridge.h"
#include "OutputSettings.h"
#include "PluginBusRouting.h"
#include "ProjectRenderer.h"
#include "RecordingSession.h"
#include "SampleBuffer.h"
#include "SampleClip.h"
#include "SampleTrack.h"
#include "Song.h"

#include <sndfile.h>

using namespace mxm;

namespace
{

auto isClose(float actual, float expected, float eps = 1e-4f) -> bool
{
	return std::abs(actual - expected) <= eps;
}

//! Controllable bridge plugin that delays its main audio by its reported latency,
//! optionally records sidechain arrival frames, and optionally mirrors delayed main
//! audio onto an auxiliary output bus.
class LatentBridgePlugin : public bridge::IPlugin
{
public:
	LatentBridgePlugin(int32_t initialLatency, int mainChannels = 2,
		int sidechainChannels = 0, int auxOutputChannels = 0)
		: m_mainChannels(mainChannels)
		, m_sidechainChannels(sidechainChannels)
		, m_auxOutputChannels(auxOutputChannels)
		, m_latency(initialLatency)
	{
		m_delay.prepare(static_cast<ch_cnt_t>(mainChannels), static_cast<f_cnt_t>(initialLatency));
	}

	bool isValid() const override { return true; }
	QString name() const override { return QStringLiteral("LatentBridgeTest"); }
	void setHost(bridge::IHost* host) override { m_host = host; }
	bool initialize(double, int32_t) override { return true; }

	int audioInputCount() const override { return m_mainChannels + m_sidechainChannels; }
	int audioOutputCount() const override { return m_mainChannels + m_auxOutputChannels; }

	uint32_t latencySamples() const override
	{
		return m_latency.load(std::memory_order_acquire);
	}

	void setLatency(uint32_t newLatency, bool notifyHost)
	{
		m_latency.store(newLatency, std::memory_order_release);
		m_delay.prepare(static_cast<ch_cnt_t>(m_mainChannels), static_cast<f_cnt_t>(newLatency));
		if (notifyHost && m_host) { m_host->latencyChanged(); }
	}

	//! Changes reported latency inside process() on the given block index (0-based),
	//! simulating plugins that only report/change latency during audio processing.
	void scheduleProcessLatencyChange(int blockIndex, uint32_t newLatency)
	{
		m_scheduledBlock = blockIndex;
		m_scheduledLatency = newLatency;
		m_processCalls = 0;
	}

	void resetArrivalStats()
	{
		m_processedFrames = 0;
		m_firstMainImpulse = -1;
		m_firstSidechainImpulse = -1;
	}

	auto firstMainImpulseFrame() const -> int { return m_firstMainImpulse; }
	auto firstSidechainImpulseFrame() const -> int { return m_firstSidechainImpulse; }

	void process(float* const* inputs, float* const* outputs,
		int32_t frames, const bridge::ProcessContext&) override
	{
		if (frames <= 0) { return; }

		if (m_scheduledBlock >= 0 && m_processCalls == m_scheduledBlock)
		{
			m_scheduledBlock = -1;
			m_latency.store(m_scheduledLatency, std::memory_order_release);
			m_delay.prepare(static_cast<ch_cnt_t>(m_mainChannels),
				static_cast<f_cnt_t>(m_scheduledLatency));
		}
		++m_processCalls;

		for (int32_t f = 0; f < frames; ++f)
		{
			if (m_firstMainImpulse < 0 && m_mainChannels > 0 && std::abs(inputs[0][f]) > 0.1f)
			{
				m_firstMainImpulse = m_processedFrames + f;
			}
			if (m_firstSidechainImpulse < 0 && m_sidechainChannels > 0
				&& std::abs(inputs[m_mainChannels][f]) > 0.1f)
			{
				m_firstSidechainImpulse = m_processedFrames + f;
			}
		}
		m_processedFrames += frames;

		std::array<const float*, MaxChannelsPerAudioBuffer> inPtrs{};
		std::array<float*, MaxChannelsPerAudioBuffer> outPtrs{};
		for (int c = 0; c < m_mainChannels; ++c)
		{
			inPtrs[c] = inputs[c];
			outPtrs[c] = outputs[c];
		}
		m_delay.process(
			PlanarBufferView<const float>{inPtrs.data(), static_cast<ch_cnt_t>(m_mainChannels),
				static_cast<f_cnt_t>(frames)},
			PlanarBufferView<float>{outPtrs.data(), static_cast<ch_cnt_t>(m_mainChannels),
				static_cast<f_cnt_t>(frames)},
			true);

		for (int c = 0; c < m_auxOutputChannels; ++c)
		{
			const int src = std::min(c, m_mainChannels - 1);
			std::copy_n(outputs[src], frames, outputs[m_mainChannels + c]);
		}
	}

	int32_t audioBusCount(bridge::BusDirection direction) const override
	{
		if (direction == bridge::BusDirection::Input)
		{
			return m_sidechainChannels > 0 ? 2 : 1;
		}
		return m_auxOutputChannels > 0 ? 2 : 1;
	}

	bool audioBusInfo(bridge::BusDirection direction, int32_t index,
		bridge::AudioBusInfo& out) const override
	{
		out = {};
		out.index = index;
		if (index == 0)
		{
			out.id = direction == bridge::BusDirection::Input
				? QStringLiteral("main_in") : QStringLiteral("main_out");
			out.name = QStringLiteral("Main");
			out.channels = m_mainChannels;
			out.layout = AudioChannelLayout::standard(static_cast<ch_cnt_t>(m_mainChannels));
			out.isMain = true;
			return true;
		}
		if (index == 1 && direction == bridge::BusDirection::Input && m_sidechainChannels > 0)
		{
			out.id = QStringLiteral("sidechain");
			out.name = QStringLiteral("Sidechain");
			out.channels = m_sidechainChannels;
			out.layout = AudioChannelLayout::standard(static_cast<ch_cnt_t>(m_sidechainChannels));
			out.isMain = false;
			return true;
		}
		if (index == 1 && direction == bridge::BusDirection::Output && m_auxOutputChannels > 0)
		{
			out.id = QStringLiteral("aux_out");
			out.name = QStringLiteral("Aux Out");
			out.channels = m_auxOutputChannels;
			out.layout = AudioChannelLayout::standard(static_cast<ch_cnt_t>(m_auxOutputChannels));
			out.isMain = false;
			return true;
		}
		return false;
	}

private:
	bridge::IHost* m_host = nullptr;
	int m_mainChannels = 2;
	int m_sidechainChannels = 0;
	int m_auxOutputChannels = 0;
	std::atomic<uint32_t> m_latency{0};
	AudioDelayLine m_delay;
	int m_processedFrames = 0;
	int m_firstMainImpulse = -1;
	int m_firstSidechainImpulse = -1;
	int m_processCalls = 0;
	int m_scheduledBlock = -1;
	uint32_t m_scheduledLatency = 0;
};

class DummyEffectControls : public EffectControls
{
public:
	explicit DummyEffectControls(Effect* effect) : EffectControls(effect) {}
	int controlCount() override { return 0; }
	gui::EffectControlDialog* createView() override { return nullptr; }
	QString nodeName() const override { return QStringLiteral("pdc-test-controls"); }
	void saveSettings(QDomDocument&, QDomElement&) override {}
	void loadSettings(const QDomElement&) override {}
};

const Plugin::Descriptor latentEffectDescriptor{
	"pdctest", "PDC test", "Plugin delay compensation test effect", "MXM", 0x0100,
	Plugin::Type::Effect, nullptr, ""};

class LatentBridgeEffect : public Effect
{
public:
	LatentBridgeEffect(int32_t initialLatency, int mainChannels = 2,
		int sidechainChannels = 0, int auxOutputChannels = 0)
		: Effect(&latentEffectDescriptor, nullptr, nullptr)
		, m_controls(this)
	{
		auto plugin = std::make_unique<LatentBridgePlugin>(
			initialLatency, mainChannels, sidechainChannels, auxOutputChannels);
		m_rawPlugin = plugin.get();
		m_bridge = std::make_unique<MxmPluginBridge>(this, std::move(plugin));
		m_bridge->init();
	}

	EffectControls* controls() override { return &m_controls; }
	auto pluginBridge() -> MxmPluginBridge* override { return m_bridge.get(); }
	auto pluginBridge() const -> const MxmPluginBridge* override { return m_bridge.get(); }
	auto rawPlugin() -> LatentBridgePlugin* { return m_rawPlugin; }

	void triggerSleepForTest() { goToSleep(); }
	void resetBridgeForTest() { m_rawPlugin = nullptr; m_bridge.reset(); }

private:
	DummyEffectControls m_controls;
	LatentBridgePlugin* m_rawPlugin = nullptr;
	std::unique_ptr<MxmPluginBridge> m_bridge;
};

//! Renders one period of the full mixer graph after optionally seeding specific
//! mixer channels or track buses, returning a copy of the Master output channels.
auto renderGraphPeriod(const AudioChannelLayout& masterLayout,
	const std::vector<AudioBusHandle*>& buses = {}) -> std::vector<std::vector<float>>
{
	auto* mixer = Engine::mixer();
	const auto fpp = Engine::audioEngine()->framesPerPeriod();
	mixer->processGraph(buses);

	auto masterOut = createChannelBuffer(fpp, masterLayout);
	mixer->masterMix(*masterOut);

	std::vector<std::vector<float>> result(
		masterLayout.channels(), std::vector<float>(fpp, 0.0f));
	const auto view = logicalBuffers(*masterOut, masterLayout);
	for (ch_cnt_t c = 0; c < masterLayout.channels(); ++c)
	{
		std::copy_n(view.bufferPtr(c), fpp, result[c].data());
	}
	return result;
}

auto makeImpulseBuffer(const AudioChannelLayout& layout, f_cnt_t frames, float amplitude = 1.0f)
	-> std::unique_ptr<AudioBuffer>
{
	auto buf = createChannelBuffer(frames, layout);
	buf->silenceAllChannels();
	auto view = logicalBuffers(*buf, layout);
	for (ch_cnt_t c = 0; c < layout.channels(); ++c)
	{
		view.bufferPtr(c)[0] = amplitude;
	}
	buf->updateAllSilenceFlags();
	return buf;
}

auto findImpulseFrames(const std::vector<float>& stream, float threshold = 0.25f)
	-> std::vector<int>
{
	std::vector<int> hits;
	for (std::size_t i = 0; i < stream.size(); ++i)
	{
		if (std::abs(stream[i]) >= threshold)
		{
			hits.push_back(static_cast<int>(i));
		}
	}
	return hits;
}

struct WavReadResult
{
	ch_cnt_t channels = 0;
	f_cnt_t frames = 0;
	std::vector<float> interleaved;
};

auto readWav(const QString& path) -> WavReadResult
{
	WavReadResult result;
	SF_INFO info{};
	auto* file = sf_open(path.toUtf8().constData(), SFM_READ, &info);
	if (!file) { return result; }
	result.channels = static_cast<ch_cnt_t>(info.channels);
	result.frames = static_cast<f_cnt_t>(info.frames);
	result.interleaved.resize(static_cast<std::size_t>(info.frames) * info.channels);
	const auto read = sf_readf_float(file, result.interleaved.data(), info.frames);
	sf_close(file);
	if (read != info.frames) { result.interleaved.clear(); result.frames = 0; }
	return result;
}

} // namespace

class LatencyCompensationTest : public QObject
{
	Q_OBJECT

private slots:
	void initTestCase()
	{
		Engine::init(true);
		QVERIFY(Engine::mixer() != nullptr);
		QVERIFY(Engine::audioEngine() != nullptr);
		QVERIFY(Engine::getSong() != nullptr);
	}

	void cleanupTestCase()
	{
		m_guard.reset();
		Engine::destroy();
	}

	void init()
	{
		m_guard.emplace(Engine::audioEngine()->requestChangesGuard());
	}

	void cleanup()
	{
		if (!m_guard) { m_guard.emplace(Engine::audioEngine()->requestChangesGuard()); }
		Engine::getSong()->clearProject();
		Engine::mixer()->clear();
		Engine::mixer()->recalculateLatency();
		m_guard.reset();
	}

	void DelayLineMultichannelAndTailFlush()
	{
		const std::array<AudioChannelLayout, 4> layouts = {
			AudioChannelLayout::mono(),
			AudioChannelLayout::stereo(),
			AudioChannelLayout::surround51(),
			AudioChannelLayout::discrete(8),
		};
		const std::array<f_cnt_t, 4> delays = {0, 13, 32, 75};
		constexpr f_cnt_t blockFrames = 32;

		for (const auto& layout : layouts)
		{
			for (const f_cnt_t delay : delays)
			{
				AudioDelayCompensator comp;
				comp.prepare(delay, layout, blockFrames);
				QCOMPARE(comp.delaySamples(), delay);

				auto impulse = makeImpulseBuffer(layout, blockFrames, 1.0f);
				auto view = logicalBuffers(*impulse, layout);
				for (ch_cnt_t c = 0; c < layout.channels(); ++c)
				{
					view.bufferPtr(c)[0] = static_cast<float>(c + 1);
				}

				std::vector<std::vector<float>> captured(layout.channels());
				const auto first = comp.apply(
					logicalBuffers(static_cast<const AudioBuffer&>(*impulse), layout), true);
				for (ch_cnt_t c = 0; c < layout.channels(); ++c)
				{
					captured[c].insert(captured[c].end(),
						first.bufferPtr(c), first.bufferPtr(c) + blockFrames);
				}

				// Prepare again with identical parameters: ring contents must stay intact.
				comp.prepare(delay, layout, blockFrames);

				int flushBlocks = 0;
				while (comp.hasPendingAudio() && flushBlocks < 16)
				{
					const auto flushed = comp.flushSilence();
					for (ch_cnt_t c = 0; c < layout.channels(); ++c)
					{
						captured[c].insert(captured[c].end(),
							flushed.bufferPtr(c), flushed.bufferPtr(c) + blockFrames);
					}
					++flushBlocks;
				}
				QVERIFY(!comp.hasPendingAudio());

				for (ch_cnt_t c = 0; c < layout.channels(); ++c)
				{
					const auto hits = findImpulseFrames(captured[c]);
					QCOMPARE(hits.size(), std::size_t{1});
					QCOMPARE(hits[0], static_cast<int>(delay));
					QVERIFY(isClose(captured[c][delay], static_cast<float>(c + 1)));
				}
			}
		}
	}

	void ParallelTracksStereoAndSurroundAlignment()
	{
		const std::array<AudioChannelLayout, 2> layouts = {
			AudioChannelLayout::stereo(),
			AudioChannelLayout::surround51(),
		};

		for (const auto& layout : layouts)
		{
			Engine::mixer()->clear();
			auto* mixer = Engine::mixer();
			mixer->mixerChannel(0)->setChannelLayout(layout);

			const int chLatent = mixer->createChannel();
			const int chDry = mixer->createChannel();
			mixer->mixerChannel(chLatent)->setChannelLayout(layout);
			mixer->mixerChannel(chDry)->setChannelLayout(layout);

			constexpr int32_t latency = 73;
			auto* effect = new LatentBridgeEffect(latency, layout.channels());
			mixer->mixerChannel(chLatent)->m_fxChain.appendEffect(effect);
			mixer->recalculateLatency();

			QCOMPARE(mixer->totalLatencySamples(), static_cast<f_cnt_t>(latency));
			QCOMPARE(mixer->sendCompensationSamples(chLatent, 0), f_cnt_t{0});
			QCOMPARE(mixer->sendCompensationSamples(chDry, 0), static_cast<f_cnt_t>(latency));

			const auto fpp = Engine::audioEngine()->framesPerPeriod();
			auto impulse = makeImpulseBuffer(layout, fpp, 0.5f);
			mixer->mixToChannel(*impulse, layout, chLatent);
			mixer->mixToChannel(*impulse, layout, chDry);

			std::vector<std::vector<float>> stream(layout.channels());
			for (int p = 0; p < 4; ++p)
			{
				const auto block = renderGraphPeriod(layout);
				for (ch_cnt_t c = 0; c < layout.channels(); ++c)
				{
					stream[c].insert(stream[c].end(), block[c].begin(), block[c].end());
				}
			}

			for (ch_cnt_t c = 0; c < layout.channels(); ++c)
			{
				const auto hits = findImpulseFrames(stream[c]);
				QCOMPARE(hits.size(), std::size_t{1});
				QCOMPARE(hits[0], latency);
				QVERIFY(isClose(stream[c][latency], 1.0f));
			}
		}
	}

	void ParallelSendsAndMultiHopGraph()
	{
		auto* mixer = Engine::mixer();
		const auto layout = AudioChannelLayout::stereo();
		const int chSource = mixer->createChannel();
		const int chWet1 = mixer->createChannel();
		const int chWet2 = mixer->createChannel();

		// Route chSource -> Master (dry) and chSource -> chWet1 -> chWet2 -> Master (wet)
		mixer->deleteChannelSend(chWet1, 0);
		QVERIFY(mixer->createChannelSend(chSource, chWet1, 1.0f) != nullptr);
		QVERIFY(mixer->createChannelSend(chWet1, chWet2, 1.0f) != nullptr);

		mixer->mixerChannel(chWet1)->m_fxChain.appendEffect(new LatentBridgeEffect(45, 2));
		mixer->mixerChannel(chWet2)->m_fxChain.appendEffect(new LatentBridgeEffect(30, 2));
		mixer->recalculateLatency();

		QCOMPARE(mixer->totalLatencySamples(), f_cnt_t{75});
		QCOMPARE(mixer->sendCompensationSamples(chSource, 0), f_cnt_t{75});
		QCOMPARE(mixer->sendCompensationSamples(chSource, chWet1), f_cnt_t{0});
		QCOMPARE(mixer->sendCompensationSamples(chWet1, chWet2), f_cnt_t{0});
		QCOMPARE(mixer->sendCompensationSamples(chWet2, 0), f_cnt_t{0});

		const auto fpp = Engine::audioEngine()->framesPerPeriod();
		auto impulse = makeImpulseBuffer(layout, fpp, 0.5f);
		mixer->mixToChannel(*impulse, layout, chSource);

		std::vector<float> left;
		for (int p = 0; p < 4; ++p)
		{
			const auto block = renderGraphPeriod(layout);
			left.insert(left.end(), block[0].begin(), block[0].end());
		}

		const auto hits = findImpulseFrames(left);
		QCOMPARE(hits.size(), std::size_t{1});
		QCOMPARE(hits[0], 75);
		QVERIFY(isClose(left[75], 1.0f));
	}

	void SidechainInputCompensationBothDirections()
	{
		auto* mixer = Engine::mixer();
		const auto layout = AudioChannelLayout::stereo();
		const auto fpp = Engine::audioEngine()->framesPerPeriod();

		// Direction A: Host chain is slower than sidechain source.
		// Ch1 (15-sample FX) -> sidechain into E2 on Ch2 (which sits after E1 with 60-sample FX).
		{
			const int chSrc = mixer->createChannel();
			const int chHost = mixer->createChannel();

			mixer->mixerChannel(chSrc)->m_fxChain.appendEffect(new LatentBridgeEffect(15, 2));
			mixer->mixerChannel(chHost)->m_fxChain.appendEffect(new LatentBridgeEffect(60, 2));
			auto* receiver = new LatentBridgeEffect(10, 2, 2, 0);
			mixer->mixerChannel(chHost)->m_fxChain.appendEffect(receiver);

			PluginBusRoute sc;
			sc.direction = bridge::BusDirection::Input;
			sc.busId = QStringLiteral("sidechain");
			sc.channel = static_cast<mix_ch_t>(chSrc);
			QVERIFY(receiver->setPluginBusRoute(sc).isEmpty());

			QCOMPARE(mixer->totalLatencySamples(), f_cnt_t{70});
			QCOMPARE(mixer->sendCompensationSamples(chSrc, 0), f_cnt_t{55});

			auto impulse = makeImpulseBuffer(layout, fpp, 1.0f);
			mixer->mixToChannel(*impulse, layout, chSrc);
			mixer->mixToChannel(*impulse, layout, chHost);

			for (int p = 0; p < 3; ++p) { renderGraphPeriod(layout); }

			QCOMPARE(receiver->rawPlugin()->firstMainImpulseFrame(), 60);
			QCOMPARE(receiver->rawPlugin()->firstSidechainImpulseFrame(), 60);
		}

		// Direction B: Sidechain source is slower than host chain.
		// Ch1 (90-sample FX) -> sidechain into E1 (prefix 0) on Ch2 (0-latency pre-E1).
		mixer->clear();
		{
			const int chSrc = mixer->createChannel();
			const int chHost = mixer->createChannel();
			const int chUpstream = mixer->createChannel();
			mixer->deleteChannelSend(chUpstream, 0);
			QVERIFY(mixer->createChannelSend(chUpstream, chHost, 1.0f) != nullptr);

			mixer->mixerChannel(chSrc)->m_fxChain.appendEffect(new LatentBridgeEffect(90, 2));
			auto* receiver = new LatentBridgeEffect(12, 2, 2, 0);
			mixer->mixerChannel(chHost)->m_fxChain.appendEffect(receiver);

			PluginBusRoute sc;
			sc.direction = bridge::BusDirection::Input;
			sc.busId = QStringLiteral("sidechain");
			sc.channel = static_cast<mix_ch_t>(chSrc);
			QVERIFY(receiver->setPluginBusRoute(sc).isEmpty());

			// ChHost's arrival must be pushed up to 90, so chUpstream -> chHost gets 90-sample delay.
			QCOMPARE(mixer->channelCompensationSamples(chHost), f_cnt_t{90});
			QCOMPARE(mixer->sendCompensationSamples(chUpstream, chHost), f_cnt_t{90});
			QCOMPARE(mixer->totalLatencySamples(), f_cnt_t{102});

			auto impulse = makeImpulseBuffer(layout, fpp, 1.0f);
			mixer->mixToChannel(*impulse, layout, chSrc);
			mixer->mixToChannel(*impulse, layout, chUpstream);

			for (int p = 0; p < 4; ++p) { renderGraphPeriod(layout); }

			QCOMPARE(receiver->rawPlugin()->firstMainImpulseFrame(), 90);
			QCOMPARE(receiver->rawPlugin()->firstSidechainImpulseFrame(), 90);
		}
	}

	void AuxOutputMidChainCompensation()
	{
		auto* mixer = Engine::mixer();
		const auto layout = AudioChannelLayout::stereo();
		const auto fpp = Engine::audioEngine()->framesPerPeriod();

		const int chHost = mixer->createChannel();
		const int chAuxDst = mixer->createChannel();

		auto* auxProducer = new LatentBridgeEffect(20, 2, 0, 2);
		mixer->mixerChannel(chHost)->m_fxChain.appendEffect(auxProducer);
		mixer->mixerChannel(chHost)->m_fxChain.appendEffect(new LatentBridgeEffect(50, 2));

		PluginBusRoute aux;
		aux.direction = bridge::BusDirection::Output;
		aux.busId = QStringLiteral("aux_out");
		aux.channel = static_cast<mix_ch_t>(chAuxDst);
		QVERIFY(auxProducer->setPluginBusRoute(aux).isEmpty());

		QCOMPARE(mixer->totalLatencySamples(), f_cnt_t{70});
		QCOMPARE(mixer->sendCompensationSamples(chHost, 0), f_cnt_t{0});
		QCOMPARE(mixer->sendCompensationSamples(chAuxDst, 0), f_cnt_t{50});

		auto impulse = makeImpulseBuffer(layout, fpp, 0.5f);
		mixer->mixToChannel(*impulse, layout, chHost);

		std::vector<float> left;
		for (int p = 0; p < 4; ++p)
		{
			const auto block = renderGraphPeriod(layout);
			left.insert(left.end(), block[0].begin(), block[0].end());
		}

		const auto hits = findImpulseFrames(left);
		QCOMPARE(hits.size(), std::size_t{1});
		QCOMPARE(hits[0], 70);
		QVERIFY(isClose(left[70], 1.0f));
	}

	void EffectDryWetAndSurroundPassThroughAlignment()
	{
		auto* mixer = Engine::mixer();
		const auto layout = AudioChannelLayout::surround51();
		const auto fpp = Engine::audioEngine()->framesPerPeriod();
		mixer->mixerChannel(0)->setChannelLayout(layout);

		constexpr int32_t latency = 50;
		// Stereo effect inserted on a 5.1 Master channel with 50/50 wet/dry mix.
		auto* stereoEffect = new LatentBridgeEffect(latency, 2);
		stereoEffect->setWetLevel(0.5f);
		mixer->mixerChannel(0)->m_fxChain.appendEffect(stereoEffect);
		mixer->recalculateLatency();

		QCOMPARE(mixer->totalLatencySamples(), static_cast<f_cnt_t>(latency));

		auto impulse = makeImpulseBuffer(layout, fpp, 1.0f);
		mixer->mixToChannel(*impulse, layout, 0);

		std::vector<std::vector<float>> stream(layout.channels());
		for (int p = 0; p < 3; ++p)
		{
			const auto block = renderGraphPeriod(layout);
			for (ch_cnt_t c = 0; c < layout.channels(); ++c)
			{
				stream[c].insert(stream[c].end(), block[c].begin(), block[c].end());
			}
		}

		// Both processed front channels (wet+dry) AND pass-through FC/LFE/BL/BR
		// must arrive cleanly at frame 50 with amplitude 1.0 and zero flamming.
		for (ch_cnt_t c = 0; c < layout.channels(); ++c)
		{
			const auto hits = findImpulseFrames(stream[c]);
			QCOMPARE(hits.size(), std::size_t{1});
			QCOMPARE(hits[0], latency);
			QVERIFY(isClose(stream[c][latency], 1.0f));
		}
	}

	void BypassZerosLatencyAutoQuitPreservesLatency()
	{
		auto* mixer = Engine::mixer();
		const int ch = mixer->createChannel();
		auto* effect = new LatentBridgeEffect(40, 2);
		mixer->mixerChannel(ch)->m_fxChain.appendEffect(effect);
		mixer->recalculateLatency();

		QCOMPARE(mixer->totalLatencySamples(), f_cnt_t{40});

		// Bypassing the effect removes its latency from PDC.
		effect->setEnabled(false);
		QCOMPARE(mixer->totalLatencySamples(), f_cnt_t{0});

		// Re-enabling restores latency.
		effect->setEnabled(true);
		QCOMPARE(mixer->totalLatencySamples(), f_cnt_t{40});

		// Disabling the whole chain removes its latency.
		mixer->mixerChannel(ch)->m_fxChain.setEnabled(false);
		QCOMPARE(mixer->totalLatencySamples(), f_cnt_t{0});

		// Re-enabling chain restores latency; auto-quit sleep preserves latency.
		mixer->mixerChannel(ch)->m_fxChain.setEnabled(true);
		QCOMPARE(mixer->totalLatencySamples(), f_cnt_t{40});
		effect->triggerSleepForTest();
		QVERIFY(!effect->isAwake());
		QCOMPARE(effect->effectiveLatencySamples(), f_cnt_t{40});
		mixer->recalculateLatency();
		QCOMPARE(mixer->totalLatencySamples(), f_cnt_t{40});
	}

	void DynamicLatencyChangeNotifications()
	{
		auto* mixer = Engine::mixer();
		const auto layout = AudioChannelLayout::stereo();
		const auto fpp = Engine::audioEngine()->framesPerPeriod();
		const int chLatent = mixer->createChannel();
		const int chDry = mixer->createChannel();

		auto* effect = new LatentBridgeEffect(32, 2);
		mixer->mixerChannel(chLatent)->m_fxChain.appendEffect(effect);
		mixer->recalculateLatency();

		QSignalSpy spy(mixer, &Mixer::latencyChanged);
		QCOMPARE(mixer->totalLatencySamples(), f_cnt_t{32});

		// Push notification via bridge::IHost::latencyChanged() (VST3/VST2 path).
		effect->rawPlugin()->setLatency(96, true);
		mixer->serviceLatencyChanges();
		QCOMPARE(mixer->totalLatencySamples(), f_cnt_t{96});
		QCOMPARE(mixer->sendCompensationSamples(chDry, 0), f_cnt_t{96});
		QVERIFY(spy.count() >= 1);

		// Audio-thread latency change detection (LV2/LADSPA control-output path).
		effect->rawPlugin()->setLatency(16, false);
		auto impulse = makeImpulseBuffer(layout, fpp, 0.5f);
		mixer->mixToChannel(*impulse, layout, chLatent);
		renderGraphPeriod(layout);
		mixer->serviceLatencyChanges();
		QCOMPARE(mixer->totalLatencySamples(), f_cnt_t{16});
		QCOMPARE(mixer->sendCompensationSamples(chDry, 0), f_cnt_t{16});

		// Reset delay lines and verify subsequent impulse aligns at the updated latency (16).
		mixer->resetDelayLines();
		mixer->mixToChannel(*impulse, layout, chLatent);
		mixer->mixToChannel(*impulse, layout, chDry);
		std::vector<float> left;
		for (int p = 0; p < 2; ++p)
		{
			const auto block = renderGraphPeriod(layout);
			left.insert(left.end(), block[0].begin(), block[0].end());
		}
		const auto hits = findImpulseFrames(left);
		QCOMPARE(hits.size(), std::size_t{1});
		QCOMPARE(hits[0], 16);
		QVERIFY(isClose(left[16], 1.0f));
	}

	void BridgeResetAndRenderThreadDeferredLifecycle()
	{
		auto* mixer = Engine::mixer();
		const int ch = mixer->createChannel();
		auto* effect = new LatentBridgeEffect(24, 2);
		mixer->mixerChannel(ch)->m_fxChain.appendEffect(effect);
		mixer->recalculateLatency();
		QCOMPARE(mixer->totalLatencySamples(), f_cnt_t{24});

		// 1. Trigger a latency change inside the actual render callback (renderNextPeriod)
		//    where AudioEngine::isRenderingThread() is true (including worker threads):
		//    recalculation must be deferred (no RT allocation/recalc), then applied by
		//    serviceLatencyChanges().
		const auto layout = AudioChannelLayout::stereo();
		const auto fpp = Engine::audioEngine()->framesPerPeriod();
		auto impulse = makeImpulseBuffer(layout, fpp, 0.5f);
		mixer->mixToChannel(*impulse, layout, ch);
		effect->rawPlugin()->scheduleProcessLatencyChange(0, 88);
		Engine::audioEngine()->renderNextPeriod();
		QVERIFY(mixer->hasPendingLatencyChange());
		QCOMPARE(mixer->totalLatencySamples(), f_cnt_t{24});
		QVERIFY(mixer->serviceLatencyChanges());
		QCOMPARE(mixer->totalLatencySamples(), f_cnt_t{88});
		QVERIFY(!mixer->hasPendingLatencyChange());

		// 2. Bridge reset while a deferred latency notification is pending and the
		//    owning Model/Effect remains alive (e.g. VeSTige reload): servicing the
		//    pending change must never dereference the destroyed bridge.
		mixer->mixToChannel(*impulse, layout, ch);
		effect->rawPlugin()->scheduleProcessLatencyChange(0, 120);
		Engine::audioEngine()->renderNextPeriod();
		QVERIFY(mixer->hasPendingLatencyChange());
		effect->resetBridgeForTest();
		QVERIFY(mixer->serviceLatencyChanges());
		QCoreApplication::processEvents();
		QCOMPARE(mixer->totalLatencySamples(), f_cnt_t{0});
	}

	void OfflineExportAlignsWithTimelineFrameZero()
	{
		QTemporaryDir tempDir;
		QVERIFY(tempDir.isValid());

		auto* song = Engine::getSong();
		auto* mixer = Engine::mixer();
		const auto sampleRate = Engine::audioEngine()->outputSampleRate();
		const auto layout = AudioChannelLayout::stereo();

		auto makeTrackWithImpulse = [&](int targetChannel)
		{
			auto* track = new SampleTrack(song);
			track->mixerChannelModel()->setValue(targetChannel);
			auto* clip = new SampleClip(track);
			clip->movePosition(TimePos(0));
			std::vector<float> pcm(static_cast<std::size_t>(2048) * 2, 0.0f);
			pcm[0] = 0.4f;
			pcm[1] = 0.4f;
			auto sb = std::make_shared<const SampleBuffer>(
				std::move(pcm), ch_cnt_t{2}, layout, static_cast<int>(sampleRate));
			clip->setSampleBuffer(sb);
			clip->changeLength(TimePos(1, 0));
			return track;
		};

		const int chLatent = mixer->createChannel();
		const int chDry = mixer->createChannel();
		makeTrackWithImpulse(chLatent);
		makeTrackWithImpulse(chDry);

		const OutputSettings settings(sampleRate, 160,
			OutputSettings::BitDepth::Depth32Bit);

		auto exportToWav = [&](const QString& path) -> WavReadResult
		{
			m_guard.reset();
			Engine::audioEngine()->storeAudioDevice();
			ProjectRenderer renderer(settings, ProjectRenderer::ExportFileFormat::Wave, path);
			if (!renderer.isReady())
			{
				Engine::audioEngine()->restoreAudioDevice();
				m_guard.emplace(Engine::audioEngine()->requestChangesGuard());
				return {};
			}
			renderer.startProcessing();
			renderer.wait();
			Engine::audioEngine()->restoreAudioDevice();
			m_guard.emplace(Engine::audioEngine()->requestChangesGuard());
			return readWav(path);
		};

		// 1. Baseline 0-latency export.
		const auto baseline = exportToWav(tempDir.filePath(QStringLiteral("baseline.wav")));
		QVERIFY(baseline.frames > 0);
		QCOMPARE(baseline.channels, ch_cnt_t{2});
		QVERIFY(isClose(baseline.interleaved[0], 0.8f, 1e-3f));

		// 2. Static 100-sample latent effect.
		auto* effect = new LatentBridgeEffect(100, 2);
		mixer->mixerChannel(chLatent)->m_fxChain.appendEffect(effect);
		mixer->recalculateLatency();
		QCOMPARE(mixer->totalLatencySamples(), f_cnt_t{100});

		const auto compensated = exportToWav(tempDir.filePath(QStringLiteral("compensated.wav")));
		QCOMPARE(compensated.frames, baseline.frames);
		QCOMPARE(compensated.channels, baseline.channels);
		QVERIFY(isClose(compensated.interleaved[0], 0.8f, 1e-3f));
		QVERIFY(isClose(compensated.interleaved[1], 0.8f, 1e-3f));
		QVERIFY(std::abs(compensated.interleaved[100 * 2]) < 1e-3f);

		// 3. First-block latency discovery (reports 0 before first process(), then 80
		//    inside period 0, simulating LV2/LADSPA plugins that ignore 0-frame runs)
		//    running headless with no main-thread event pump.
		effect->rawPlugin()->setLatency(0, false);
		mixer->recalculateLatency();
		QCOMPARE(mixer->totalLatencySamples(), f_cnt_t{0});
		effect->rawPlugin()->scheduleProcessLatencyChange(0, 80);

		const auto firstBlockExport = exportToWav(tempDir.filePath(QStringLiteral("first_block.wav")));
		QCOMPARE(mixer->totalLatencySamples(), f_cnt_t{80});
		QCOMPARE(firstBlockExport.frames, baseline.frames);
		QVERIFY(isClose(firstBlockExport.interleaved[0], 0.8f, 1e-3f));
		QVERIFY(std::abs(firstBlockExport.interleaved[80 * 2]) < 1e-3f);

		// 4. Dynamic mid-export latency increase (40 -> 110 after 3 blocks).
		effect->rawPlugin()->setLatency(40, false);
		mixer->recalculateLatency();
		effect->rawPlugin()->scheduleProcessLatencyChange(3, 110);

		const auto dynamicExport = exportToWav(tempDir.filePath(QStringLiteral("dynamic.wav")));
		QCOMPARE(mixer->totalLatencySamples(), f_cnt_t{110});
		QCOMPARE(dynamicExport.frames, baseline.frames);
		QVERIFY(isClose(dynamicExport.interleaved[0], 0.8f, 1e-3f));
	}

	void RecordingSessionGraphLatencyNoDoubleCount()
	{
		auto* song = Engine::getSong();
		auto* mixer = Engine::mixer();

		const int chActive = mixer->createChannel();
		const int chIsolated = mixer->createChannel();
		mixer->deleteChannelSend(chIsolated, 0);

		auto* unmonitoredTrack = new SampleTrack(song);
		unmonitoredTrack->mixerChannelModel()->setValue(chActive);
		unmonitoredTrack->setInputMonitoring(false);

		auto* monitoredMasterTrack = new SampleTrack(song);
		monitoredMasterTrack->mixerChannelModel()->setValue(chActive);
		monitoredMasterTrack->setInputMonitoring(true);

		auto* monitoredIsolatedTrack = new SampleTrack(song);
		monitoredIsolatedTrack->mixerChannelModel()->setValue(chIsolated);
		monitoredIsolatedTrack->setInputMonitoring(true);

		auto* instTrack = new InstrumentTrack(song);
		instTrack->mixerChannelModel()->setValue(chActive);

		mixer->mixerChannel(chActive)->m_fxChain.appendEffect(new LatentBridgeEffect(60, 2));
		mixer->recalculateLatency();

		QCOMPARE(mixer->totalLatencySamples(), f_cnt_t{60});
		QCOMPARE(mixer->pathLatencyToMaster(unmonitoredTrack->audioBusHandle()), f_cnt_t{60});
		QCOMPARE(mixer->pathLatencyToMaster(monitoredMasterTrack->audioBusHandle()), f_cnt_t{60});
		QCOMPARE(mixer->pathLatencyToMaster(monitoredIsolatedTrack->audioBusHandle()), f_cnt_t{0});

		auto& session = song->recording();
		session.setHardwareLatencyFrames(25);
		QCOMPARE(session.hardwareLatencyFrames(), 25);

		// Unmonitored audio capture: hears Master (60) + hardware (25) = 85.
		QCOMPARE(session.graphLatencyFrames(unmonitoredTrack), f_cnt_t{60});
		QCOMPARE(session.totalLatencyFrames(unmonitoredTrack), f_cnt_t{85});

		// Monitored audio on a path reaching Master: pathLatencyToMaster == masterLatency (60),
		// so net graph offset is 0 and only hardware (25) applies (zero double-counting).
		QCOMPARE(session.graphLatencyFrames(monitoredMasterTrack), f_cnt_t{0});
		QCOMPARE(session.totalLatencyFrames(monitoredMasterTrack), f_cnt_t{25});

		// Monitored audio on an isolated path (0 latency vs Master 60): net graph offset is 60.
		QCOMPARE(session.graphLatencyFrames(monitoredIsolatedTrack), f_cnt_t{60});
		QCOMPARE(session.totalLatencyFrames(monitoredIsolatedTrack), f_cnt_t{85});

		// Live MIDI instrument routed to Master: hears itself via Master -> 0 audio PDC offset.
		QCOMPARE(session.graphLatencyFrames(instTrack), f_cnt_t{0});
		QCOMPARE(session.totalLatencyFrames(instTrack), f_cnt_t{25});

		// Null/automation tracks: hardware latency only.
		QCOMPARE(session.graphLatencyFrames(nullptr), f_cnt_t{0});
		QCOMPARE(session.totalLatencyFrames(nullptr), f_cnt_t{25});

		session.setHardwareLatencyFrames(0);
	}

private:
	std::optional<AudioEngine::RequestChangesGuard> m_guard;
};

QTEST_GUILESS_MAIN(LatencyCompensationTest)
#include "LatencyCompensationTest.moc"
