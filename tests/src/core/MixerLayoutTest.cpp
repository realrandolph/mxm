/*
 * MixerLayoutTest.cpp - channel layout routing through the mixer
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

#include "Mixer.h"

#include <QDomDocument>
#include <QTemporaryDir>
#include <QtTest>

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

#include "AudioChannelBuffer.h"
#include "AudioEngine.h"
#include "AudioFileWave.h"
#include "Effect.h"
#include "EffectControls.h"
#include "Engine.h"
#include "InstrumentTrack.h"
#include "MxmPluginBridge.h"
#include "OutputSettings.h"
#include "PluginBusRouting.h"
#include "Song.h"
#include "Track.h"

#include <sndfile.h>

using namespace mxm;

namespace
{

auto sampleValue(ch_cnt_t channel, f_cnt_t frame) -> float
{
	return static_cast<float>(channel + 1) * 0.1f + static_cast<float>(frame) * 0.001f;
}

auto isClose(float actual, float expected) -> bool
{
	return std::abs(actual - expected) <= 1e-5f;
}

auto sampleBuffer(ch_cnt_t channels, f_cnt_t frames) -> AudioBuffer
{
	auto buffer = AudioBuffer{frames, channels};
	for (ch_cnt_t channel = 0; channel < channels; ++channel)
	{
		for (f_cnt_t frame = 0; frame < frames; ++frame)
		{
			buffer.buffer(channel)[frame] = sampleValue(channel, frame);
		}
	}
	buffer.updateAllSilenceFlags();
	return buffer;
}

//! Seeds a mixer channel through the same entry point used by track output.
void seedWithSampleValues(Mixer& mixer, mix_ch_t channelIndex)
{
	auto* channel = mixer.mixerChannel(channelIndex);
	const auto layout = channel->channelLayout();
	auto source = sampleBuffer(layout.channels(), channel->m_buffer->frames());
	mixer.mixToChannel(source, layout, channelIndex);
}

//! Runs one mixer channel without involving the audio engine scheduler.
void processChannel(MixerChannel* channel)
{
	channel->m_muted = false;
	channel->queue();
	channel->process();
}

auto readWave(const QString& path, ch_cnt_t channels) -> std::vector<float>
{
	SF_INFO info{};
	auto* file = sf_open(path.toUtf8().constData(), SFM_READ, &info);
	if (!file || info.channels != channels)
	{
		if (file) { sf_close(file); }
		return {};
	}

	auto data = std::vector<float>(static_cast<size_t>(info.frames) * channels);
	const auto read = sf_readf_float(file, data.data(), info.frames);
	sf_close(file);
	return read == info.frames ? data : std::vector<float>{};
}

//! Minimal native plugin with a main bus plus one auxiliary input/output.
class RoutingTestPlugin : public bridge::IPlugin
{
public:
	bool isValid() const override { return true; }
	QString name() const override { return QStringLiteral("RoutingTest"); }
	bool initialize(double, int32_t) override { return true; }
	int audioInputCount() const override { return 3; }
	int audioOutputCount() const override { return 4; }
	void process(float* const* inputs, float* const* outputs,
		int32_t frames, const bridge::ProcessContext&) override
	{
		for (int channel = 0; channel < audioOutputCount(); ++channel)
		{
			if (channel < audioInputCount())
			{
				std::copy_n(inputs[channel], frames, outputs[channel]);
			}
			else
			{
				std::fill_n(outputs[channel], frames, 0.0f);
			}
		}
	}
	int32_t audioBusCount(bridge::BusDirection direction) const override
	{
		return direction == bridge::BusDirection::Input ? 2 : 2;
	}
	bool audioBusInfo(bridge::BusDirection direction, int32_t index,
		bridge::AudioBusInfo& out) const override
	{
		if (index == 0)
		{
			out.index = 0;
			out.name = QStringLiteral("Main");
			out.channels = 2;
			out.isMain = true;
			return true;
		}
		if (index == 1)
		{
			out.index = 1;
			out.name = QStringLiteral("Aux");
			out.channels = direction == bridge::BusDirection::Input ? 1 : 2;
			out.isMain = false;
			return true;
		}
		return false;
	}
};

class RoutingTestControls : public EffectControls
{
public:
	explicit RoutingTestControls(Effect* effect) : EffectControls(effect) {}
	int controlCount() override { return 0; }
	gui::EffectControlDialog* createView() override { return nullptr; }
	QString nodeName() const override { return QStringLiteral("routing-test-controls"); }
	void saveSettings(QDomDocument&, QDomElement&) override {}
	void loadSettings(const QDomElement&) override {}
};

const Plugin::Descriptor routingTestDescriptor{
	"routingtest", "Routing test", "Routing test effect", "MXM", 0x0100,
	Plugin::Type::Effect, nullptr, ""};

class RoutingTestEffect : public Effect
{
public:
	RoutingTestEffect()
		: Effect(&routingTestDescriptor, nullptr, nullptr)
		, m_bridge(std::make_unique<MxmPluginBridge>(
			this, std::make_unique<RoutingTestPlugin>()))
	{
		m_bridge->init();
	}

	EffectControls* controls() override { return new RoutingTestControls(this); }
	auto pluginBridge() -> MxmPluginBridge* override { return m_bridge.get(); }
	auto pluginBridge() const -> const MxmPluginBridge* override { return m_bridge.get(); }

protected:
	bool processAudioBufferImpl(AudioBuffer& inOut, const AudioChannelLayout&,
		ProcessStatus& status) override
	{
		auto* mixer = Engine::mixer();
		if (!mixer) { return false; }
		for (const PluginBusRoute& route : pluginBusRoutes().routes())
		{
			if (route.direction != bridge::BusDirection::Input
				|| !route.active || route.busIndex < 0)
			{
				continue;
			}
			AudioChannelLayout sourceLayout;
			const auto source = mixer->channelBuffer(route.channel, sourceLayout);
			if (!source.empty() && source.channels() > 0 && !inOut.buffer(0).empty())
			{
				inOut.buffer(0)[0] = source.bufferPtr(0)[0];
			}
		}
		status = ProcessStatus::ContinueIfNotQuiet;
		return true;
	}

private:
	std::unique_ptr<MxmPluginBridge> m_bridge;
};

//! Bridged effect whose auxiliary output mirrors its main stereo input (at 0.5x on right).
class AuxOutputTestPlugin : public RoutingTestPlugin
{
public:
	void process(float* const* inputs, float* const* outputs,
		int32_t frames, const bridge::ProcessContext&) override
	{
		for (int32_t f = 0; f < frames; ++f)
		{
			outputs[0][f] = inputs[0][f];
			outputs[1][f] = inputs[1][f];
			outputs[2][f] = inputs[0][f];
			outputs[3][f] = inputs[1][f] * 0.5f;
		}
	}
};

class AuxOutputTestEffect : public Effect
{
public:
	AuxOutputTestEffect()
		: Effect(&routingTestDescriptor, nullptr, nullptr)
		, m_controls(this)
		, m_bridge(std::make_unique<MxmPluginBridge>(
			this, std::make_unique<AuxOutputTestPlugin>()))
	{
		m_bridge->init();
	}

	EffectControls* controls() override { return &m_controls; }
	auto pluginBridge() -> MxmPluginBridge* override { return m_bridge.get(); }
	auto pluginBridge() const -> const MxmPluginBridge* override { return m_bridge.get(); }

private:
	RoutingTestControls m_controls;
	std::unique_ptr<MxmPluginBridge> m_bridge;
};

} // namespace

class MixerLayoutTest : public QObject
{
	Q_OBJECT

private slots:
	void initTestCase()
	{
		Engine::init(true);
		QVERIFY(Engine::mixer() != nullptr);
		QVERIFY(Engine::audioEngine() != nullptr);
	}

	void cleanupTestCase() { Engine::destroy(); }

	void init()
	{
		const auto guard = Engine::audioEngine()->requestChangesGuard();
		auto* mixer = Engine::mixer();
		mixer->clear();
		auto* master = mixer->mixerChannel(0);
		master->m_muted = false;
		master->m_buffer->silenceAllChannels();
	}

	//! Changing the master layout reallocates the engine's render buffers.
	void MasterLayout_PropagatesToEngine()
	{
		const auto guard = Engine::audioEngine()->requestChangesGuard();
		auto* master = Engine::mixer()->mixerChannel(0);
		master->setChannelLayout(AudioChannelLayout::surround51());

		QCOMPARE(master->channelLayout().channels(), ch_cnt_t{6});
		QCOMPARE(Engine::audioEngine()->masterLayout().channels(), ch_cnt_t{6});
		QCOMPARE(Engine::audioEngine()->renderedMasterBuffer().channels(), ch_cnt_t{6});
	}

	//! Mixer channel peak reads describe the current processed period, not history.
	void ChannelPeak_TracksLatestPeriod()
	{
		const auto guard = Engine::audioEngine()->requestChangesGuard();
		auto* master = Engine::mixer()->mixerChannel(0);
		auto left = master->m_buffer->buffer(0);
		std::fill(left.begin(), left.end(), 0.8f);

		processChannel(master);
		QVERIFY(master->peak(0) >= 0.8f);

		master->m_buffer->silenceAllChannels();
		processChannel(master);
		QCOMPARE(master->peak(0), 0.f);
	}

	//! New channels own exactly one default send, and send creation is idempotent.
	void ChannelSend_TopologyAndDeletion()
	{
		const auto guard = Engine::audioEngine()->requestChangesGuard();
		auto* mixer = Engine::mixer();
		const auto a = mixer->createChannel();
		const auto b = mixer->createChannel();
		auto* channelA = mixer->mixerChannel(a);
		auto* channelB = mixer->mixerChannel(b);

		QCOMPARE(channelA->m_sends.size(), size_t{1});
		QCOMPARE(channelA->m_sends.front()->receiver(), mixer->mixerChannel(0));
		QVERIFY(mixer->channelSendModel(a, 0) != nullptr);
		QVERIFY(channelB->m_receives.empty());

		// Self routes and out-of-range endpoints are rejected without mutating either end.
		QVERIFY(mixer->createChannelSend(b, b, 0.5f) == nullptr);
		QVERIFY(!mixer->channelSendError(b, b).isEmpty());
		const auto missing = static_cast<mix_ch_t>(mixer->numChannels());
		QVERIFY(mixer->createChannelSend(a, missing, 1.f) == nullptr);
		QVERIFY(!mixer->channelSendError(a, missing).isEmpty());
		QVERIFY(mixer->channelSendModel(a, missing) == nullptr);
		QVERIFY(channelB->m_receives.empty());

		mixer->deleteChannelSend(a, 0);
		QVERIFY(mixer->channelSendModel(a, 0) == nullptr);
		QVERIFY(channelA->m_sends.empty());

		auto* route = mixer->createChannelSend(a, b, 0.25f);
		QVERIFY(route != nullptr);
		QCOMPARE(route->sender(), channelA);
		QCOMPARE(route->receiver(), channelB);
		QCOMPARE(route->senderIndex(), static_cast<mix_ch_t>(a));
		QCOMPARE(route->receiverIndex(), static_cast<mix_ch_t>(b));
		QCOMPARE(mixer->channelSendModel(a, b), route->amount());
		QVERIFY(mixer->channelSendModel(b, a) == nullptr);
		QCOMPARE(route->amount()->value(), 0.25f);
		QCOMPARE(channelA->m_sends.size(), size_t{1});
		QCOMPARE(channelB->m_receives.size(), size_t{1});
		QCOMPARE(static_cast<int>(
					 std::count(mixer->routes().begin(), mixer->routes().end(), route)),
			1);

		// Creating the same send updates the existing route rather than duplicating it.
		auto* sameRoute = mixer->createChannelSend(a, b, 0.75f);
		QCOMPARE(sameRoute, route);
		QCOMPARE(route->amount()->value(), 0.75f);
		QCOMPARE(channelA->m_sends.size(), size_t{1});
		QCOMPARE(channelB->m_receives.size(), size_t{1});

		mixer->deleteChannelSend(route);
		QVERIFY(mixer->channelSendModel(a, b) == nullptr);
		QVERIFY(channelA->m_sends.empty());
		QVERIFY(channelB->m_receives.empty());
	}

	void DeleteChannel_RenumbersBeforeLatencyRefresh()
	{
		const auto guard = Engine::audioEngine()->requestChangesGuard();
		auto* mixer = Engine::mixer();
		const auto removed = mixer->createChannel();
		const auto source = mixer->createChannel();
		const auto destination = mixer->createChannel();
		QVERIFY(mixer->createChannelSend(source, destination, 1.f));

		mixer->deleteChannel(removed);
		QVERIFY(mixer->channelSendModel(source - 1, destination - 1));
		QCOMPARE(mixer->mixerChannel(destination - 1)->index(), static_cast<int>(destination - 1));
		mixer->recalculateLatency();
	}

	//! Cycle checks reject self, master-origin and multi-hop feedback routes.
	void ChannelSend_RejectsCycles()
	{
		const auto guard = Engine::audioEngine()->requestChangesGuard();
		auto* mixer = Engine::mixer();
		const auto a = mixer->createChannel();
		const auto b = mixer->createChannel();
		const auto c = mixer->createChannel();
		const auto d = mixer->createChannel();

		QVERIFY(mixer->isInfiniteLoop(a, a));
		QVERIFY(mixer->isInfiniteLoop(0, a));
		QVERIFY(!mixer->isInfiniteLoop(a, b));
		QVERIFY(!mixer->isInfiniteLoop(a, 0));
		QVERIFY(mixer->createChannelSend(0, a, 1.f) == nullptr);

		QVERIFY(mixer->createChannelSend(a, b, 1.f) != nullptr);
		QVERIFY(mixer->isInfiniteLoop(b, a));
		QVERIFY(!mixer->isInfiniteLoop(a, b));
		QVERIFY(mixer->createChannelSend(b, a, 1.f) == nullptr);
		QVERIFY(!mixer->channelSendError(b, a).isEmpty());
		QVERIFY(mixer->channelSendModel(b, a) == nullptr);

		QVERIFY(mixer->createChannelSend(b, c, 1.f) != nullptr);
		QVERIFY(mixer->createChannelSend(c, d, 1.f) != nullptr);

		QVERIFY(mixer->isInfiniteLoop(c, a));
		QVERIFY(mixer->isInfiniteLoop(d, a));
		QVERIFY(!mixer->isInfiniteLoop(d, 0));
		QVERIFY(mixer->createChannelSend(d, a, 1.f) == nullptr);
		QVERIFY(mixer->channelSendModel(d, a) == nullptr);
	}

	//! Plugin bus routes participate in the same topology and cycle checks.
	void PluginBusRoutes_JoinMixerTopologyAndCycles()
	{
		const auto guard = Engine::audioEngine()->requestChangesGuard();
		auto* mixer = Engine::mixer();
		const auto a = mixer->createChannel();
		const auto b = mixer->createChannel();
		auto* channelA = mixer->mixerChannel(a);
		auto* effect = new RoutingTestEffect();
		channelA->m_fxChain.appendEffect(effect);

		PluginBusRoute route;
		route.direction = bridge::BusDirection::Output;
		route.busId = QStringLiteral("output:1");
		route.channel = b;
		QVERIFY(effect->setPluginBusRoute(route).isEmpty());
		QCOMPARE(mixer->pluginBusRoutes().size(), size_t{1});
		QVERIFY(mixer->pluginBusRoutes().front().valid());

		// b -> a would now wait on a's auxiliary output while a waits on b.
		QVERIFY(!mixer->channelSendError(b, a).isEmpty());
		QVERIFY(mixer->createChannelSend(b, a) == nullptr);
		QVERIFY(mixer->channelSendError(b, 0).isEmpty());

		channelA->m_fxChain.removeEffect(effect);
		delete effect;
		QVERIFY(mixer->pluginBusRoutes().empty());
	}

	//! A sidechain source is scheduled before its host and is not stale.
	void PluginBusSidechain_UsesCurrentBlock()
	{
		const auto guard = Engine::audioEngine()->requestChangesGuard();
		auto* mixer = Engine::mixer();
		const auto sourceIndex = mixer->createChannel();
		const auto hostIndex = mixer->createChannel();
		auto* source = mixer->mixerChannel(sourceIndex);
		auto* host = mixer->mixerChannel(hostIndex);
		auto* effect = new RoutingTestEffect();
		host->m_fxChain.appendEffect(effect);

		PluginBusRoute route;
		route.direction = bridge::BusDirection::Input;
		route.busId = QStringLiteral("input:1");
		route.channel = sourceIndex;
		QVERIFY(effect->setPluginBusRoute(route).isEmpty());

		source->m_buffer->buffer(0)[0] = 0.75f;
		source->m_buffer->updateAllSilenceFlags();
		host->m_buffer->buffer(0)[0] = 0.25f;
		host->m_buffer->updateAllSilenceFlags();

		mixer->processGraph(std::vector<AudioBusHandle*>{});
		QCOMPARE(host->m_buffer->buffer(0)[0], 0.75f);

		source->m_muteModel.setValue(true);
		source->m_buffer->buffer(0)[0] = 0.5f;
		source->m_buffer->updateAllSilenceFlags();
		mixer->processGraph(std::vector<AudioBusHandle*>{});
		QCOMPARE(host->m_buffer->buffer(0)[0], 0.0f);

		host->m_fxChain.removeEffect(effect);
		delete effect;
	}

	//! Auxiliary plugin outputs mix into their destination channel under both
	//! automatic layout conversion and explicit channel mappings.
	void PluginBusAuxOutput_MixesAutomaticAndExplicitLayouts()
	{
		const auto guard = Engine::audioEngine()->requestChangesGuard();
		auto* mixer = Engine::mixer();
		const auto sourceIndex = mixer->createChannel();
		const auto destIndex = mixer->createChannel();
		auto* source = mixer->mixerChannel(sourceIndex);
		auto* dest = mixer->mixerChannel(destIndex);
		dest->setChannelLayout(AudioChannelLayout::surround51());
		mixer->deleteChannelSend(sourceIndex, 0);
		mixer->deleteChannelSend(destIndex, 0);

		auto* effect = new AuxOutputTestEffect();
		source->m_fxChain.appendEffect(effect);

		PluginBusRoute route;
		route.direction = bridge::BusDirection::Output;
		route.busId = QStringLiteral("output:1");
		route.channel = destIndex;
		route.amount = 0.5f;
		QVERIFY(effect->setPluginBusRoute(route).isEmpty());

		source->m_buffer->silenceAllChannels();
		dest->m_buffer->silenceAllChannels();
		source->m_buffer->buffer(0)[0] = 0.8f;
		source->m_buffer->buffer(1)[0] = 0.4f;
		source->m_buffer->updateAllSilenceFlags();

		mixer->processGraph(std::vector<AudioBusHandle*>{});
		QVERIFY(isClose(dest->m_buffer->buffer(0)[0], 0.4f));  // 0.8 * 0.5
		QVERIFY(isClose(dest->m_buffer->buffer(1)[0], 0.1f));  // (0.4 * 0.5) * 0.5
		QVERIFY(isClose(dest->m_buffer->buffer(2)[0], 0.0f));

		// Explicit mapping: route aux ch 0 into surround channel 4 (BL) at 0.25x.
		AudioChannelMapping mapping;
		QVERIFY(mapping.addConnection(0, 4, 0.25f));
		route.mapping = mapping;
		route.amount = 1.0f;
		QVERIFY(effect->setPluginBusRoute(route).isEmpty());

		source->m_buffer->silenceAllChannels();
		dest->m_buffer->silenceAllChannels();
		source->m_buffer->buffer(0)[0] = 0.8f;
		source->m_buffer->buffer(1)[0] = 0.4f;
		source->m_buffer->updateAllSilenceFlags();

		mixer->processGraph(std::vector<AudioBusHandle*>{});
		QVERIFY(isClose(dest->m_buffer->buffer(0)[0], 0.0f));
		QVERIFY(isClose(dest->m_buffer->buffer(4)[0], 0.2f));

		source->m_fxChain.removeEffect(effect);
		delete effect;
	}

	//! Direct Effect::loadSettings refreshes prepared plugin bus routes.
	void EffectLoadSettings_RefreshesPluginBusRoutes()
	{
		const auto guard = Engine::audioEngine()->requestChangesGuard();
		auto* mixer = Engine::mixer();
		const auto sourceIndex = mixer->createChannel();
		const auto destIndex = mixer->createChannel();
		auto* source = mixer->mixerChannel(sourceIndex);

		auto* effect = new AuxOutputTestEffect();
		source->m_fxChain.appendEffect(effect);

		PluginBusRoute route;
		route.direction = bridge::BusDirection::Output;
		route.busId = QStringLiteral("output:1");
		route.channel = destIndex;
		QVERIFY(effect->setPluginBusRoute(route).isEmpty());

		QDomDocument doc;
		auto saved = doc.createElement(QStringLiteral("effect"));
		doc.appendChild(saved);
		effect->saveSettings(doc, saved);

		effect->clearPluginBusRoutes();
		QVERIFY(mixer->pluginBusRoutes().empty());

		effect->loadSettings(saved);
		QCOMPARE(mixer->pluginBusRoutes().size(), size_t{1});
		QVERIFY(mixer->pluginBusRoutes().front().valid());
		QCOMPARE(mixer->pluginBusRoutes().front().assignment.channel, destIndex);

		source->m_fxChain.removeEffect(effect);
		delete effect;
	}

	//! Deleting a track directly invalidates its routes without touching a
	//! partially destroyed instrument or bus.
	void TrackCleanup_RemovesPluginRoutesWithoutDanglingHost()
	{
		const auto guard = Engine::audioEngine()->requestChangesGuard();
		auto* mixer = Engine::mixer();
		const auto destination = mixer->createChannel();
		auto* track = Track::create(Track::Type::Instrument, Engine::getSong());
		auto* instrumentTrack = dynamic_cast<InstrumentTrack*>(track);
		QVERIFY(instrumentTrack != nullptr);
		instrumentTrack->loadInstrument(QStringLiteral("missing-instrument"));

		auto* effect = new RoutingTestEffect();
		instrumentTrack->audioBusHandle()->effects()->appendEffect(effect);
		PluginBusRoute route;
		route.direction = bridge::BusDirection::Output;
		route.busId = QStringLiteral("output:1");
		route.channel = destination;
		QVERIFY(effect->setPluginBusRoute(route).isEmpty());
		QCOMPARE(mixer->pluginBusRoutes().size(), size_t{1});

		delete track;
		QVERIFY(mixer->pluginBusRoutes().empty());

		// The container clear path must remove tracks before deletion as well.
		auto* clearedTrack = Track::create(Track::Type::Instrument, Engine::getSong());
		auto* clearedInstrument = dynamic_cast<InstrumentTrack*>(clearedTrack);
		QVERIFY(clearedInstrument != nullptr);
		clearedInstrument->loadInstrument(QStringLiteral("missing-instrument"));
		auto* clearedEffect = new RoutingTestEffect();
		clearedInstrument->audioBusHandle()->effects()->appendEffect(clearedEffect);
		PluginBusRoute clearedRoute;
		clearedRoute.direction = bridge::BusDirection::Output;
		clearedRoute.busId = QStringLiteral("output:1");
		clearedRoute.channel = destination;
		QVERIFY(clearedEffect->setPluginBusRoute(clearedRoute).isEmpty());
		Engine::getSong()->clearAllTracks();
		QVERIFY(mixer->pluginBusRoutes().empty());
	}

	//! Routes convert between stereo and surround and apply route gain.
	void ChannelSend_ConvertsMixedLayouts()
	{
		const auto guard = Engine::audioEngine()->requestChangesGuard();
		auto* mixer = Engine::mixer();
		const auto stereoSourceIndex = mixer->createChannel();
		const auto surroundDestIndex = mixer->createChannel();
		const auto surroundSourceIndex = mixer->createChannel();
		const auto stereoDestIndex = mixer->createChannel();
		auto* surroundDest = mixer->mixerChannel(surroundDestIndex);
		auto* surroundSource = mixer->mixerChannel(surroundSourceIndex);
		auto* stereoDest = mixer->mixerChannel(stereoDestIndex);
		surroundDest->setChannelLayout(AudioChannelLayout::surround51());
		surroundSource->setChannelLayout(AudioChannelLayout::surround51());

		mixer->deleteChannelSend(stereoSourceIndex, 0);
		mixer->deleteChannelSend(surroundSourceIndex, 0);
		QVERIFY(mixer->createChannelSend(stereoSourceIndex, surroundDestIndex, 0.4f));
		QVERIFY(mixer->createChannelSend(surroundSourceIndex, stereoDestIndex, 0.4f));
		seedWithSampleValues(*mixer, stereoSourceIndex);
		seedWithSampleValues(*mixer, surroundSourceIndex);
		processChannel(surroundDest);
		processChannel(stereoDest);

		const auto gain = 0.4f;
		const auto surroundOutput
			= logicalBuffers(*surroundDest->m_buffer, surroundDest->channelLayout());
		QCOMPARE(surroundOutput.channels(), ch_cnt_t{6});
		for (f_cnt_t frame = 0; frame < surroundOutput.frames(); ++frame)
		{
			QVERIFY2(isClose(surroundOutput.bufferPtr(0)[frame], sampleValue(0, frame) * gain),
				qPrintable(QStringLiteral("FL frame %1").arg(frame)));
			QVERIFY2(isClose(surroundOutput.bufferPtr(1)[frame], sampleValue(1, frame) * gain),
				qPrintable(QStringLiteral("FR frame %1").arg(frame)));
			for (ch_cnt_t channel = 2; channel < 6; ++channel)
			{
				QVERIFY2(isClose(surroundOutput.bufferPtr(channel)[frame], 0.f),
					qPrintable(QStringLiteral("channel %1 frame %2").arg(channel).arg(frame)));
			}
		}

		const auto stereoOutput = logicalBuffers(*stereoDest->m_buffer, stereoDest->channelLayout());
		QCOMPARE(stereoOutput.channels(), ch_cnt_t{2});
		for (f_cnt_t frame = 0; frame < stereoOutput.frames(); ++frame)
		{
			auto frameValues = std::array<float, 6>{};
			for (ch_cnt_t channel = 0; channel < 6; ++channel)
			{
				frameValues[channel] = sampleValue(channel, frame);
			}
			float left = 0.f;
			float right = 0.f;
			downmixFrameToStereo(
				frameValues.data(), surroundSource->channelLayout(), left, right);

			QVERIFY2(isClose(stereoOutput.bufferPtr(0)[frame], left * gain),
				qPrintable(QStringLiteral("left frame %1").arg(frame)));
			QVERIFY2(isClose(stereoOutput.bufferPtr(1)[frame], right * gain),
				qPrintable(QStringLiteral("right frame %1").arg(frame)));
		}
	}

	//! Sample-exact automation supplies the frame gain; the static value must
	//! not be applied a second time (which made ramps start at the wrong level).
	void ChannelSend_SampleExactGainIsNotDoubled()
	{
		const auto guard = Engine::audioEngine()->requestChangesGuard();
		auto* mixer = Engine::mixer();
		const auto sourceIndex = mixer->createChannel();
		const auto destIndex = mixer->createChannel();
		auto* source = mixer->mixerChannel(sourceIndex);
		auto* dest = mixer->mixerChannel(destIndex);

		mixer->deleteChannelSend(sourceIndex, 0);
		QVERIFY(mixer->createChannelSend(sourceIndex, destIndex, 0.5f) != nullptr);
		source->m_volumeModel.setValue(0.25f);
		auto* volume = source->m_volumeModel.valueBuffer();
		QVERIFY(volume != nullptr);
		QCOMPARE(volume->length(), static_cast<int>(source->m_buffer->frames()));

		seedWithSampleValues(*mixer, sourceIndex);
		processChannel(dest);

		const auto output = logicalBuffers(*dest->m_buffer, dest->channelLayout());
		for (f_cnt_t frame = 0; frame < output.frames(); ++frame)
		{
			const auto gain = volume->values()[frame] * 0.5f;
			QVERIFY2(isClose(output.bufferPtr(0)[frame], sampleValue(0, frame) * gain),
				qPrintable(QStringLiteral("left frame %1").arg(frame)));
			QVERIFY2(isClose(output.bufferPtr(1)[frame], sampleValue(1, frame) * gain),
				qPrintable(QStringLiteral("right frame %1").arg(frame)));
		}
	}

	//! Explicit mappings replace layout conversion. A mapping that no longer
	//! fits a changed endpoint stays attached, is reported, and contributes no
	//! audio rather than silently reverting to a different mapping.
	void ChannelSend_InvalidExplicitMappingIsReported()
	{
		const auto guard = Engine::audioEngine()->requestChangesGuard();
		auto* mixer = Engine::mixer();
		const auto sourceIndex = mixer->createChannel();
		const auto destIndex = mixer->createChannel();
		auto* dest = mixer->mixerChannel(destIndex);
		dest->setChannelLayout(AudioChannelLayout::surround51());
		mixer->deleteChannelSend(sourceIndex, 0);

		auto invalid = AudioChannelMapping{};
		QVERIFY(invalid.addConnection(0, 6, 1.f));
		QVERIFY(mixer->createChannelSend(sourceIndex, destIndex, 1.f, invalid) == nullptr);
		QVERIFY(mixer->channelSendModel(sourceIndex, destIndex) == nullptr);
		QVERIFY(!mixer->channelSendError(sourceIndex, destIndex, invalid).isEmpty());

		auto mapping = AudioChannelMapping{};
		QVERIFY(mapping.addConnection(0, 0, 1.f));
		QVERIFY(mapping.addConnection(0, 2, 0.5f));
		QVERIFY(mapping.addConnection(1, 2, 0.25f));
		QVERIFY(mapping.addConnection(1, 4, 0.25f));
		auto* route = mixer->createChannelSend(sourceIndex, destIndex, 1.f, mapping);
		QVERIFY(route != nullptr);
		QVERIFY(route->channelMapping().isExplicit());
		QVERIFY(route->channelMappingValid());
		QVERIFY(route->channelMappingError().isEmpty());
		QVERIFY(mixer->channelSendError(sourceIndex, destIndex, mapping).isEmpty());

		seedWithSampleValues(*mixer, sourceIndex);
		processChannel(dest);

		const auto output = logicalBuffers(*dest->m_buffer, dest->channelLayout());
		for (f_cnt_t frame = 0; frame < output.frames(); ++frame)
		{
			QVERIFY(isClose(output.bufferPtr(0)[frame], sampleValue(0, frame)));
			QVERIFY(isClose(output.bufferPtr(1)[frame], 0.f));
			QVERIFY(isClose(output.bufferPtr(2)[frame],
				sampleValue(0, frame) * 0.5f + sampleValue(1, frame) * 0.25f));
			QVERIFY(isClose(output.bufferPtr(3)[frame], 0.f));
			QVERIFY(isClose(output.bufferPtr(4)[frame], sampleValue(1, frame) * 0.25f));
			QVERIFY(isClose(output.bufferPtr(5)[frame], 0.f));
		}

		QVERIFY(!mixer->setChannelSendMapping(sourceIndex, destIndex, invalid));
		QCOMPARE(route->channelMapping().connections().size(), size_t{4});
		QVERIFY(route->channelMappingValid());

		// A shrinking endpoint invalidates the saved mapping. It is kept and
		// reported, and the route is muted until the user repairs or resets it.
		dest->setChannelLayout(AudioChannelLayout::stereo());
		QVERIFY(!route->channelMappingValid());
		QVERIFY(!route->channelMappingError().isEmpty());
		QVERIFY(route->channelMapping().isExplicit());
		QCOMPARE(route->channelMapping().connections().size(), size_t{4});

		processChannel(dest);
		const auto muted = logicalBuffers(*dest->m_buffer, dest->channelLayout());
		for (f_cnt_t frame = 0; frame < muted.frames(); ++frame)
		{
			QVERIFY(isClose(muted.bufferPtr(0)[frame], 0.f));
			QVERIFY(isClose(muted.bufferPtr(1)[frame], 0.f));
		}

		// Resetting restores the speaker-aware conversion explicitly.
		QVERIFY(route->setChannelMapping(AudioChannelMapping{}));
		QVERIFY(route->channelMappingValid());
		QVERIFY(route->channelMappingError().isEmpty());
		processChannel(dest);
		const auto automatic = logicalBuffers(*dest->m_buffer, dest->channelLayout());
		for (f_cnt_t frame = 0; frame < automatic.frames(); ++frame)
		{
			QVERIFY(isClose(automatic.bufferPtr(0)[frame], sampleValue(0, frame)));
			QVERIFY(isClose(automatic.bufferPtr(1)[frame], sampleValue(1, frame)));
		}
	}

	//! Independent routes stay isolated until their common destination is mixed.
	void ChannelSend_IsolatesIndependentPaths()
	{
		const auto guard = Engine::audioEngine()->requestChangesGuard();
		auto* mixer = Engine::mixer();
		const auto a = mixer->createChannel();
		const auto b = mixer->createChannel();
		const auto c = mixer->createChannel();
		const auto d = mixer->createChannel();
		auto* channelA = mixer->mixerChannel(a);
		auto* channelB = mixer->mixerChannel(b);
		auto* channelC = mixer->mixerChannel(c);
		auto* channelD = mixer->mixerChannel(d);
		auto* master = mixer->mixerChannel(0);

		mixer->deleteChannelSend(a, 0);
		mixer->deleteChannelSend(c, 0);
		mixer->createChannelSend(a, b, 0.5f);
		mixer->createChannelSend(c, d, 0.25f);

		std::fill(channelA->m_buffer->buffer(0).begin(), channelA->m_buffer->buffer(0).end(), 0.1f);
		std::fill(channelA->m_buffer->buffer(1).begin(), channelA->m_buffer->buffer(1).end(), 0.2f);
		channelA->m_buffer->updateAllSilenceFlags();
		std::fill(channelC->m_buffer->buffer(0).begin(), channelC->m_buffer->buffer(0).end(), 0.3f);
		std::fill(channelC->m_buffer->buffer(1).begin(), channelC->m_buffer->buffer(1).end(), 0.4f);
		channelC->m_buffer->updateAllSilenceFlags();

		processChannel(channelB);
		processChannel(channelD);

		const auto bOutput = logicalBuffers(*channelB->m_buffer, channelB->channelLayout());
		const auto dOutput = logicalBuffers(*channelD->m_buffer, channelD->channelLayout());
		for (f_cnt_t frame = 0; frame < bOutput.frames(); ++frame)
		{
			QVERIFY(isClose(bOutput.bufferPtr(0)[frame], 0.05f));
			QVERIFY(isClose(bOutput.bufferPtr(1)[frame], 0.1f));
			QVERIFY(isClose(dOutput.bufferPtr(0)[frame], 0.075f));
			QVERIFY(isClose(dOutput.bufferPtr(1)[frame], 0.1f));
		}

		// Unrelated routes are not applied until the destination itself is processed.
		const auto masterBefore = logicalBuffers(*master->m_buffer, master->channelLayout());
		for (f_cnt_t frame = 0; frame < masterBefore.frames(); ++frame)
		{
			QCOMPARE(masterBefore.bufferPtr(0)[frame], 0.f);
			QCOMPARE(masterBefore.bufferPtr(1)[frame], 0.f);
		}

		processChannel(master);
		const auto masterOutput = logicalBuffers(*master->m_buffer, master->channelLayout());
		for (f_cnt_t frame = 0; frame < masterOutput.frames(); ++frame)
		{
			QVERIFY(isClose(masterOutput.bufferPtr(0)[frame], 0.125f));
			QVERIFY(isClose(masterOutput.bufferPtr(1)[frame], 0.2f));
		}
	}

	//! Routes, amounts and layouts survive save/load; legacy projects load as stereo.
	void ProjectSettings_RoundTripRoutesAndLayouts()
	{
		const auto guard = Engine::audioEngine()->requestChangesGuard();
		auto* mixer = Engine::mixer();
		const auto sourceIndex = mixer->createChannel();
		const auto destIndex = mixer->createChannel();
		auto* source = mixer->mixerChannel(sourceIndex);
		auto* dest = mixer->mixerChannel(destIndex);
		source->setChannelLayout(AudioChannelLayout::discrete(6));
		dest->setChannelLayout(AudioChannelLayout::surround51());

		mixer->deleteChannelSend(sourceIndex, 0);
		auto mapping = AudioChannelMapping{};
		QVERIFY(mapping.addConnection(0, 1, 0.5f));
		QVERIFY(mapping.addConnection(1, 0, 0.75f));
		QVERIFY(mixer->createChannelSend(sourceIndex, destIndex, 0.25f, mapping) != nullptr);
		auto* destToMaster = mixer->channelSendModel(destIndex, 0);
		QVERIFY(destToMaster != nullptr);
		destToMaster->setValue(0.75f);

		QDomDocument doc;
		auto root = doc.createElement(QStringLiteral("mixer"));
		doc.appendChild(root);
		mixer->saveSettings(doc, root);

		// Mutate all saved state so the reload cannot pass accidentally.
		mixer->deleteChannelSend(sourceIndex, destIndex);
		destToMaster->setValue(1.f);
		source->setChannelLayout(AudioChannelLayout::stereo());
		dest->setChannelLayout(AudioChannelLayout::stereo());
		mixer->loadSettings(root);

		QCOMPARE(mixer->numChannels(), mix_ch_t{3});
		auto* loadedSource = mixer->mixerChannel(sourceIndex);
		auto* loadedDest = mixer->mixerChannel(destIndex);
		QVERIFY(loadedSource->channelLayout() == AudioChannelLayout::discrete(6));
		QVERIFY(loadedDest->channelLayout() == AudioChannelLayout::surround51());
		QVERIFY(Engine::audioEngine()->masterLayout() == AudioChannelLayout::stereo());
		QCOMPARE(loadedSource->m_sends.size(), size_t{1});
		QCOMPARE(loadedDest->m_receives.size(), size_t{1});
		QCOMPARE(loadedDest->m_sends.size(), size_t{1});
		QCOMPARE(mixer->mixerChannel(0)->m_receives.size(), size_t{1});

		auto* loadedRoute = loadedSource->m_sends.front();
		QCOMPARE(loadedRoute->receiver(), loadedDest);
		QCOMPARE(loadedRoute->amount()->value(), 0.25f);
		QVERIFY(loadedRoute->channelMapping().isExplicit());
		QCOMPARE(loadedRoute->channelMapping().connections().size(), size_t{2});
		QCOMPARE(loadedRoute->channelMapping().connections()[0].source, ch_cnt_t{0});
		QCOMPARE(loadedRoute->channelMapping().connections()[0].destination, ch_cnt_t{1});
		QCOMPARE(loadedRoute->channelMapping().connections()[0].gain, 0.5f);
		const auto* loadedMasterSend = mixer->channelSendModel(destIndex, 0);
		QVERIFY(loadedMasterSend != nullptr);
		QCOMPARE(loadedMasterSend->value(), 0.75f);

		// Projects from before channel layouts were stored have no attribute.
		auto channels = root.elementsByTagName(QStringLiteral("mixerchannel"));
		QCOMPARE(static_cast<int>(channels.count()), 3);
		for (auto i = 0; i < channels.count(); ++i)
		{
			auto channel = channels.at(i).toElement();
			channel.removeAttribute(QStringLiteral("channel_layout"));
		}
		mixer->loadSettings(root);

		QCOMPARE(mixer->numChannels(), mix_ch_t{3});
		for (mix_ch_t channel = 0; channel < mixer->numChannels(); ++channel)
		{
			QVERIFY(mixer->mixerChannel(channel)->channelLayout() == AudioChannelLayout::stereo());
		}
		auto* legacySource = mixer->mixerChannel(sourceIndex);
		QCOMPARE(legacySource->m_sends.size(), size_t{1});
		auto* legacyRoute = legacySource->m_sends.front();
		QCOMPARE(legacyRoute->receiver(), mixer->mixerChannel(destIndex));
		QCOMPARE(legacyRoute->amount()->value(), 0.25f);
		QVERIFY(legacyRoute->channelMapping().isExplicit());
	}

	//! A mapping saved for a wider layout survives loading a legacy stereo
	//! project: the mapping is kept and reported instead of being replaced.
	void ProjectSettings_PreservesInvalidMappingWithError()
	{
		const auto guard = Engine::audioEngine()->requestChangesGuard();
		auto* mixer = Engine::mixer();
		const auto sourceIndex = mixer->createChannel();
		const auto destIndex = mixer->createChannel();
		mixer->mixerChannel(destIndex)->setChannelLayout(AudioChannelLayout::surround51());
		mixer->deleteChannelSend(sourceIndex, 0);

		auto mapping = AudioChannelMapping{};
		QVERIFY(mapping.addConnection(0, 5, 0.75f));
		QVERIFY(mixer->createChannelSend(sourceIndex, destIndex, 0.5f, mapping) != nullptr);

		QDomDocument doc;
		auto root = doc.createElement(QStringLiteral("mixer"));
		doc.appendChild(root);
		mixer->saveSettings(doc, root);

		auto channels = root.elementsByTagName(QStringLiteral("mixerchannel"));
		for (auto i = 0; i < channels.count(); ++i)
		{
			channels.at(i).toElement().removeAttribute(QStringLiteral("channel_layout"));
		}
		mixer->loadSettings(root);

		auto* route = mixer->channelSendRoute(sourceIndex, destIndex);
		QVERIFY(route != nullptr);
		QVERIFY(route->channelMapping().isExplicit());
		QCOMPARE(route->channelMapping().connections().size(), size_t{1});
		QVERIFY(!route->channelMappingValid());
		QVERIFY(!route->channelMappingError().isEmpty());

		// Saving again keeps the exact mapping so the user can repair it.
		QDomDocument repairedDoc;
		auto repairedRoot = repairedDoc.createElement(QStringLiteral("mixer"));
		repairedDoc.appendChild(repairedRoot);
		mixer->saveSettings(repairedDoc, repairedRoot);
		const auto reloaded = repairedRoot.elementsByTagName(QStringLiteral("mixerchannel"));
		QDomElement sourceElement;
		for (auto i = 0; i < reloaded.count(); ++i)
		{
			auto element = reloaded.at(i).toElement();
			if (element.attribute("num").toInt() == sourceIndex) { sourceElement = element; }
		}
		QVERIFY(!sourceElement.isNull());
		const auto send = sourceElement.firstChildElement(QStringLiteral("send"));
		QVERIFY(!send.isNull());
		QCOMPARE(send.attribute(QStringLiteral("channel_mapping")), QStringLiteral("explicit"));
		const auto connection = send.firstChildElement(QStringLiteral("channel_connection"));
		QVERIFY(!connection.isNull());
		QCOMPARE(connection.attribute(QStringLiteral("destination")).toInt(), 5);
	}

	//! WAV export keeps all master channels and their order.
	void WaveExport_PreservesSurroundChannels()
	{
		QTemporaryDir dir;
		QVERIFY(dir.isValid());
		const auto path = dir.filePath(QStringLiteral("surround.wav"));
		constexpr auto frames = f_cnt_t{16};
		const auto source = sampleBuffer(6, frames);

		{
			auto settings = OutputSettings{48000, 160, OutputSettings::BitDepth::Depth32Bit};
			bool successful = false;
			auto device = AudioFileWave{settings, AudioChannelLayout::surround51(), successful, path,
				Engine::audioEngine()};
			QVERIFY(successful);
			device.writeBuffer(logicalBuffers(source, AudioChannelLayout::surround51()),
				AudioChannelLayout::surround51());
		}

		const auto interleaved = readWave(path, 6);
		QCOMPARE(interleaved.size(), static_cast<size_t>(frames) * 6);
		for (f_cnt_t frame = 0; frame < frames; ++frame)
		{
			for (ch_cnt_t channel = 0; channel < 6; ++channel)
			{
				QVERIFY2(isClose(interleaved[frame * 6 + channel], sampleValue(channel, frame)),
					qPrintable(QStringLiteral("channel %1 frame %2").arg(channel).arg(frame)));
			}
		}
	}

	//! A stereo file device receives an explicit surround-to-stereo fold.
	void WaveExport_DownmixesToStereoDeviceLayout()
	{
		QTemporaryDir dir;
		QVERIFY(dir.isValid());
		const auto path = dir.filePath(QStringLiteral("stereo.wav"));
		constexpr auto frames = f_cnt_t{8};
		const auto source = sampleBuffer(6, frames);

		{
			auto settings = OutputSettings{48000, 160, OutputSettings::BitDepth::Depth32Bit};
			bool successful = false;
			auto device = AudioFileWave{settings, AudioChannelLayout::stereo(), successful, path,
				Engine::audioEngine()};
			QVERIFY(successful);
			device.writeBuffer(logicalBuffers(source, AudioChannelLayout::surround51()),
				AudioChannelLayout::surround51());
		}

		const auto interleaved = readWave(path, 2);
		QCOMPARE(interleaved.size(), static_cast<size_t>(frames) * 2);
		for (f_cnt_t frame = 0; frame < frames; ++frame)
		{
			auto frameValues = std::array<float, 6>{};
			for (ch_cnt_t channel = 0; channel < 6; ++channel)
			{
				frameValues[channel] = sampleValue(channel, frame);
			}
			float expectedLeft = 0.f;
			float expectedRight = 0.f;
			downmixFrameToStereo(frameValues.data(), AudioChannelLayout::surround51(),
				expectedLeft, expectedRight);
			QVERIFY(isClose(interleaved[frame * 2], expectedLeft));
			QVERIFY(isClose(interleaved[frame * 2 + 1], expectedRight));
		}
	}
};

QTEST_GUILESS_MAIN(MixerLayoutTest)

#include "MixerLayoutTest.moc"
