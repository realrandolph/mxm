/*
 * InstrumentRoutingTest.cpp - instrument plugin bus input routing tests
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

#include <algorithm>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

#include <QDomDocument>
#include <QDomElement>
#include <QtTest>

#include "AudioBusHandle.h"
#include "AudioChannelBuffer.h"
#include "AudioChannelLayout.h"
#include "AudioEngine.h"
#include "Engine.h"
#include "Instrument.h"
#include "InstrumentPlayHandle.h"
#include "InstrumentTrack.h"
#include "Mixer.h"
#include "MxmBridge.h"
#include "MxmPluginBridge.h"
#include "PluginBusRouting.h"
#include "SampleFrame.h"
#include "Song.h"

using namespace mxm;

namespace
{

//! Passthrough instrument with a main/aux input and a main/aux output bus.
class RoutingInstrumentPlugin : public bridge::IPlugin
{
public:
	void setHost(bridge::IHost*) override {}
	bool isValid() const override { return true; }
	QString name() const override { return QStringLiteral("RoutingInstrument"); }
	QString vendor() const override { return {}; }
	QString version() const override { return {}; }
	QString subCategories() const override { return {}; }
	bool hasEditor() const override { return false; }
	bool initialize(double, int32_t) override { return true; }
	void setActive(bool) override {}
	void terminate() override {}
	int audioInputCount() const override { return 3; }
	int audioOutputCount() const override { return 4; }
	bool hasEventInput() const override { return true; }

	void process(float* const* inputs, float* const* outputs,
		int32_t frames, const bridge::ProcessContext&) override
	{
		const auto inputChannels = audioInputCount();
		for (int channel = 0; channel < audioOutputCount(); ++channel)
		{
			if (channel < inputChannels)
			{
				std::copy_n(inputs[channel], frames, outputs[channel]);
			}
			else
			{
				std::fill_n(outputs[channel], frames, 0.0f);
			}
		}
	}

	void noteOn(int32_t, int16_t, int16_t, float) override {}
	void noteOff(int32_t, int16_t, int16_t, float) override {}
	void queueParameterChange(uint32_t, float, int32_t) override {}
	int32_t parameterCount() const override { return 0; }
	bool parameterInfo(int32_t, bridge::ParameterInfo&) const override { return false; }
	float parameterValue(uint32_t) const override { return 0.0f; }
	void setParameterValue(uint32_t, float) override {}
	bool saveState(QByteArray&) override { return false; }
	bool loadState(const QByteArray&) override { return false; }
	bool openEditor(void*) override { return false; }
	void closeEditor() override {}
	QSize editorSize() const override { return {}; }
	bool editorIsResizable() const override { return false; }
	QSize resizeEditor(const QSize&) override { return {}; }
	void setEditorResizeCallback(std::function<void(int32_t, int32_t)>) override {}

	int32_t audioBusCount(bridge::BusDirection direction) const override
	{
		Q_UNUSED(direction)
		return 2;
	}

	bool audioBusInfo(bridge::BusDirection direction, int32_t index,
		bridge::AudioBusInfo& out) const override
	{
		out = {};
		out.index = index;
		if (index == 0)
		{
			out.name = QStringLiteral("Main");
			out.channels = 2;
			out.isMain = true;
			return true;
		}
		if (index == 1)
		{
			out.name = QStringLiteral("Aux");
			out.channels = direction == bridge::BusDirection::Input ? 1 : 2;
			out.isMain = false;
			return true;
		}
		return false;
	}
};

const Plugin::Descriptor routingInstrumentDescriptor{
	"routinginstrument", "Routing instrument", "Instrument routing test", "MXM", 0x0100,
	Plugin::Type::Instrument, nullptr, ""};

class RoutingTestInstrument : public Instrument
{
public:
	explicit RoutingTestInstrument(InstrumentTrack* track)
		: Instrument(track, &routingInstrumentDescriptor, nullptr,
			Flag::IsSingleStreamed | Flag::IsMidiBased)
		, m_bridge(std::make_unique<MxmPluginBridge>(
			this, std::make_unique<RoutingInstrumentPlugin>()))
	{
		m_bridge->init();
	}

	void play(SampleFrame*) override
	{
		const auto frames = Engine::audioEngine()->framesPerPeriod();
		if (!m_output || m_output->frames() != frames)
		{
			m_output = createChannelBuffer(frames, AudioChannelLayout::stereo());
		}
		m_bridge->run(frames);
		m_bridge->copyBuffersToLmms(logicalBuffers(*m_output, AudioChannelLayout::stereo()),
			AudioChannelLayout::stereo(), frames);
		m_output->updateAllSilenceFlags();
	}

	auto multichannelBuffer() -> AudioBuffer* override { return m_output.get(); }
	auto multichannelLayout() const -> AudioChannelLayout override
	{
		return AudioChannelLayout::stereo();
	}

	auto pluginBridge() -> MxmPluginBridge* override { return m_bridge.get(); }
	auto pluginBridge() const -> const MxmPluginBridge* override { return m_bridge.get(); }

	void saveSettings(QDomDocument&, QDomElement&) override {}
	void loadSettings(const QDomElement&) override {}
	QString nodeName() const override { return QStringLiteral("routinginstrument"); }
	gui::PluginView* instantiateView(QWidget*) override { return nullptr; }

private:
	std::unique_ptr<MxmPluginBridge> m_bridge;
	std::unique_ptr<AudioBuffer> m_output;
};

auto addRoute(RoutingTestInstrument& instrument, bridge::BusDirection direction,
	const QString& busId, mix_ch_t channel, int busIndex,
	AudioChannelLayout layout, float amount = 1.0f) -> bool
{
	PluginBusRoute route;
	route.direction = direction;
	route.busId = busId;
	route.channel = channel;
	route.busIndex = busIndex;
	route.busLayout = std::move(layout);
	route.active = true;
	route.amount = amount;
	// The test host is not part of the song's track list, so install the
	// already-prepared assignment directly on the instrument.
	auto& routes = const_cast<PluginBusRouteList&>(instrument.pluginBusRoutes());
	return routes.set(route);
}

void seedChannel(Mixer& mixer, mix_ch_t index, float left, float right)
{
	auto* channel = mixer.mixerChannel(index);
	channel->m_buffer->silenceAllChannels();
	channel->m_buffer->buffer(0)[0] = left;
	channel->m_buffer->buffer(1)[0] = right;
	channel->m_buffer->updateAllSilenceFlags();
}

} // namespace

class InstrumentRoutingTest : public QObject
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
	void init() { m_guard.emplace(Engine::audioEngine()->requestChangesGuard()); }
	void cleanup() { m_guard.reset(); }

	//! Main and auxiliary input routes fill the plugin's input buses from the
	//! current mixer-channel buffers, with the prepared amount applied.
	void RoutedInputsReachPlugin()
	{
		auto& mixer = *Engine::mixer();
		const auto sourceIndex = mixer.createChannel();
		seedChannel(mixer, sourceIndex, 0.75f, 0.25f);

		InstrumentTrack track{Engine::getSong()};
		RoutingTestInstrument instrument(&track);
		QVERIFY(addRoute(instrument, bridge::BusDirection::Input,
			QStringLiteral("input:0"), sourceIndex, 0, AudioChannelLayout::stereo()));
		QVERIFY(addRoute(instrument, bridge::BusDirection::Input,
			QStringLiteral("input:1"), sourceIndex, 1, AudioChannelLayout::mono(), 0.5f));

		const auto frames = Engine::audioEngine()->framesPerPeriod();
		instrument.copyPluginBusInputs(frames);
		auto* bridge = instrument.pluginBridge();
		bridge->run(frames);

		const auto main = bridge->audioOutputBus(0);
		const auto aux = bridge->audioOutputBus(1);
		QCOMPARE(main.bufferPtr(0)[0], 0.75f);
		QCOMPARE(main.bufferPtr(1)[0], 0.25f);
		QCOMPARE(aux.bufferPtr(0)[0], 0.25f); // stereo average, then 0.5 route gain
		QCOMPARE(aux.bufferPtr(1)[0], 0.0f);
	}

	//! Muting the source channel silences routed plugin input in that block.
	void MutedSourceFeedsSilence()
	{
		auto& mixer = *Engine::mixer();
		const auto sourceIndex = mixer.createChannel();
		seedChannel(mixer, sourceIndex, 0.75f, 0.25f);

		InstrumentTrack track{Engine::getSong()};
		RoutingTestInstrument instrument(&track);
		QVERIFY(addRoute(instrument, bridge::BusDirection::Input,
			QStringLiteral("input:0"), sourceIndex, 0, AudioChannelLayout::stereo()));

		mixer.mixerChannel(sourceIndex)->m_muteModel.setValue(true);
		mixer.processGraph(std::vector<AudioBusHandle*>{});

		const auto frames = Engine::audioEngine()->framesPerPeriod();
		instrument.copyPluginBusInputs(frames);
		auto* bridge = instrument.pluginBridge();
		bridge->run(frames);

		const auto main = bridge->audioOutputBus(0);
		QCOMPARE(main.bufferPtr(0)[0], 0.0f);
		QCOMPARE(main.bufferPtr(1)[0], 0.0f);
	}

	//! The track bus, not the instrument stage, runs the instrument so routed
	//! input is available before the plugin processes the block.
	void BusRunsInstrumentWithRoutedInput()
	{
		auto& mixer = *Engine::mixer();
		const auto sourceIndex = mixer.createChannel();
		seedChannel(mixer, sourceIndex, 0.5f, -0.25f);

		InstrumentTrack track{Engine::getSong()};
		RoutingTestInstrument instrument(&track);
		QVERIFY(addRoute(instrument, bridge::BusDirection::Input,
			QStringLiteral("input:0"), sourceIndex, 0, AudioChannelLayout::stereo()));

		auto* handle = new InstrumentPlayHandle(&instrument, &track);
		QVERIFY(!handle->requiresProcessing());
		auto* bus = track.audioBusHandle();
		bus->setNextMixerChannel(0);
		bus->addPlayHandle(handle);

		mixer.processGraph(std::vector<AudioBusHandle*>{bus});

		QCOMPARE(bus->audioBuffer().buffer(0)[0], 0.5f);
		QCOMPARE(bus->audioBuffer().buffer(1)[0], -0.25f);

		bus->removePlayHandle(handle);
		delete handle;
	}

private:
	std::optional<AudioEngine::RequestChangesGuard> m_guard;
};

QTEST_GUILESS_MAIN(InstrumentRoutingTest)
#include "InstrumentRoutingTest.moc"
