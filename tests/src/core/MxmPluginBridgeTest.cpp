/*
 * MxmPluginBridgeTest.cpp - channel/bus mapping tests for MxmPluginBridge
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
 * Foundation, Inc., 51 Franklin Street, Fifth Floor,
 * Boston, MA 02110-1301 USA.
 *
 */

#include "MxmPluginBridge.h"

#include <QtTest>

#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

#include <QDomDocument>

#include "AudioChannelLayout.h"
#include "Engine.h"
#include "PluginBusRouting.h"

using namespace mxm;

namespace
{

struct FakeBus
{
	QString name;
	int32_t channels = 0;
	bool isMain = false;
};

//! Minimal passthrough adapter with explicit audio bus metadata.
class FakePlugin : public bridge::IPlugin
{
public:
	FakePlugin(int inputs, int outputs, int extraInputBuses = 0, int extraOutputBuses = 0)
	{
		if (inputs > 0) { m_inputBuses.push_back({"Main In", inputs, true}); }
		for (int i = 0; i < extraInputBuses; ++i)
		{
			m_inputBuses.push_back({QStringLiteral("Sidechain %1").arg(i + 1), 1, false});
		}
		if (outputs > 0) { m_outputBuses.push_back({"Main Out", outputs, true}); }
		for (int i = 0; i < extraOutputBuses; ++i)
		{
			m_outputBuses.push_back({QStringLiteral("Aux %1").arg(i + 1), 2, false});
		}
	}

	void setHost(bridge::IHost*) override {}
	bool isValid() const override { return true; }
	QString name() const override { return QStringLiteral("Fake"); }
	QString vendor() const override { return {}; }
	QString version() const override { return {}; }
	QString subCategories() const override { return {}; }
	bool hasEditor() const override { return false; }

	bool initialize(double, int32_t) override { return true; }
	void setActive(bool) override {}
	void terminate() override {}

	int audioInputCount() const override { return channelTotal(m_inputBuses); }
	int audioOutputCount() const override { return channelTotal(m_outputBuses); }
	bool hasEventInput() const override { return false; }

	void process(float* const* inputs, float* const* outputs,
		int32_t numSamples, const bridge::ProcessContext&) override
	{
		const int inputChannels = audioInputCount();
		const int outputChannels = audioOutputCount();
		for (int channel = 0; channel < outputChannels; ++channel)
		{
			if (channel < inputChannels)
			{
				std::copy_n(inputs[channel], numSamples, outputs[channel]);
			}
			else
			{
				std::fill_n(outputs[channel], numSamples, 0.0f);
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
		return static_cast<int32_t>(buses(direction).size());
	}

	bool audioBusInfo(bridge::BusDirection direction, int32_t index,
		bridge::AudioBusInfo& out) const override
	{
		const auto& list = buses(direction);
		if (index < 0 || index >= static_cast<int32_t>(list.size())) { return false; }
		const auto& bus = list[static_cast<std::size_t>(index)];
		out = {};
		out.index = index;
		out.name = bus.name;
		out.channels = bus.channels;
		out.isMain = bus.isMain;
		return true;
	}

private:
	static int channelTotal(const std::vector<FakeBus>& buses)
	{
		int total = 0;
		for (const auto& bus : buses) { total += bus.channels; }
		return total;
	}

	const std::vector<FakeBus>& buses(bridge::BusDirection direction) const
	{
		return direction == bridge::BusDirection::Input ? m_inputBuses : m_outputBuses;
	}

	std::vector<FakeBus> m_inputBuses;
	std::vector<FakeBus> m_outputBuses;
};

//! Adapter that declares flat channels but no bus metadata.
class NoBusPlugin : public FakePlugin
{
public:
	NoBusPlugin() : FakePlugin(2, 2) {}

	int32_t audioBusCount(bridge::BusDirection) const override { return 0; }
	bool audioBusInfo(bridge::BusDirection, int32_t, bridge::AudioBusInfo&) const override
	{
		return false;
	}
};

//! Stereo bus backed by two independent mono processing instances.
class DualMonoPlugin : public FakePlugin
{
public:
	DualMonoPlugin() : FakePlugin(2, 2) {}

	void process(float* const* inputs, float* const* outputs,
		int32_t frames, const bridge::ProcessContext&) override
	{
		for (int32_t frame = 0; frame < frames; ++frame)
		{
			outputs[0][frame] = inputs[0][frame] * 2.0f;
			outputs[1][frame] = inputs[1][frame] * 3.0f;
		}
	}
};

//! Adapter that reports its own unsupported-bus limitations.
class LimitingPlugin : public FakePlugin
{
public:
	LimitingPlugin() : FakePlugin(2, 2) {}

	QStringList audioBusLimitations() const override
	{
		return {QStringLiteral("adapter limitation")};
	}
};

struct BusView
{
	std::vector<std::vector<float>> channels;
	std::vector<float*> pointers;

	explicit BusView(int count, f_cnt_t frames)
	{
		channels.assign(static_cast<std::size_t>(count), std::vector<float>(frames, 0.0f));
		pointers.reserve(channels.size());
		for (auto& channel : channels) { pointers.push_back(channel.data()); }
	}

	auto view() -> PlanarBufferView<float>
	{
		return {pointers.data(), static_cast<ch_cnt_t>(channels.size()),
			static_cast<f_cnt_t>(channels.empty() ? 0 : channels[0].size())};
	}
};

auto makeBridge(int inputs, int outputs, int extraInputs = 0, int extraOutputs = 0)
	-> std::unique_ptr<MxmPluginBridge>
{
	auto bridge = std::make_unique<MxmPluginBridge>(
		nullptr, std::make_unique<FakePlugin>(inputs, outputs, extraInputs, extraOutputs));
	bridge->init();
	return bridge;
}

auto isClose(float actual, float expected) -> bool
{
	return std::abs(actual - expected) < 1e-5f;
}

} // namespace

class MxmPluginBridgeTest : public QObject
{
	Q_OBJECT

private slots:
	void initTestCase() { Engine::init(true); }
	void cleanupTestCase() { Engine::destroy(); }

	//! The main bus round-trips through the bus-indexed planar API.
	void MainBusRoundTrip()
	{
		auto bridge = makeBridge(2, 2);
		constexpr f_cnt_t frames = 16;
		bridge->run(frames);

		BusView input(2, frames);
		input.channels[0].assign(frames, 0.25f);
		input.channels[1].assign(frames, -0.5f);
		BusView output(2, frames);

		bridge->copyBuffersFromLmms(input.view(), AudioChannelLayout::stereo(), frames);
		bridge->run(frames);
		bridge->copyBuffersToLmms(output.view(), AudioChannelLayout::stereo(), frames);

		for (f_cnt_t frame = 0; frame < frames; ++frame)
		{
			QCOMPARE(output.channels[0][frame], 0.25f);
			QCOMPARE(output.channels[1][frame], -0.5f);
		}
	}

	//! Discrete layouts map by channel index rather than speaker role.
	void DiscreteBusMapsByIndex()
	{
		auto bridge = makeBridge(2, 2);
		constexpr f_cnt_t frames = 4;
		bridge->run(frames);

		BusView input(2, frames);
		input.channels[0].assign(frames, 0.1f);
		input.channels[1].assign(frames, 0.2f);
		BusView output(2, frames);

		const auto layout = AudioChannelLayout::discrete(2);
		bridge->copyBuffersFromLmms(input.view(), layout, frames);
		bridge->run(frames);
		bridge->copyBuffersToLmms(output.view(), layout, frames);

		for (f_cnt_t frame = 0; frame < frames; ++frame)
		{
			QCOMPARE(output.channels[0][frame], 0.1f);
			QCOMPARE(output.channels[1][frame], 0.2f);
		}
	}

	//! A mono plugin fed from a stereo host consumes the front-pair fold.
	void MainBusMonoRoundTrip()
	{
		auto bridge = makeBridge(1, 1);
		constexpr f_cnt_t frames = 8;
		bridge->run(frames);

		BusView input(2, frames);
		input.channels[0].assign(frames, 0.4f);
		input.channels[1].assign(frames, 0.8f);
		BusView output(2, frames);

		bridge->copyBuffersFromLmms(input.view(), AudioChannelLayout::stereo(), frames);
		bridge->run(frames);
		bridge->copyBuffersToLmms(output.view(), AudioChannelLayout::stereo(), frames);

		for (f_cnt_t frame = 0; frame < frames; ++frame)
		{
			QVERIFY(isClose(output.channels[0][frame], 0.6f));
			QVERIFY(isClose(output.channels[1][frame], 0.6f));
		}
	}

	//! A stereo plugin on a surround bus receives and writes only the front pair.
	void SurroundBusPassesUntouchedChannelsThrough()
	{
		auto bridge = makeBridge(2, 2);
		constexpr f_cnt_t frames = 8;
		bridge->run(frames);

		BusView input(6, frames);
		input.channels[0].assign(frames, 0.1f);
		input.channels[1].assign(frames, 0.2f);
		input.channels[2].assign(frames, 0.3f);

		BusView output(6, frames);
		for (auto& channel : output.channels) { channel.assign(frames, 9.0f); }

		const auto layout = AudioChannelLayout::surround51();
		bridge->copyBuffersFromLmms(input.view(), layout, frames);
		bridge->run(frames);
		bridge->copyBuffersToLmms(output.view(), layout, frames);

		for (f_cnt_t frame = 0; frame < frames; ++frame)
		{
			QCOMPARE(output.channels[0][frame], 0.1f);
			QCOMPARE(output.channels[1][frame], 0.2f);
			for (std::size_t channel = 2; channel < output.channels.size(); ++channel)
			{
				QCOMPARE(output.channels[channel][frame], 9.0f);
			}
		}
	}

	//! Unmatched surround plugin outputs fold into stereo instead of disappearing.
	void UnmatchedOutputChannelsFoldToStereo()
	{
		auto bridge = makeBridge(4, 4);
		constexpr f_cnt_t frames = 8;
		bridge->run(frames);

		BusView input(4, frames);
		for (int channel = 0; channel < 4; ++channel)
		{
			input.channels[static_cast<std::size_t>(channel)].assign(
				frames, 0.1f * static_cast<float>(channel + 1));
		}

		BusView output(2, frames);
		bridge->copyBuffersFromLmms(input.view(), AudioChannelLayout::quadraphonic(), frames);
		bridge->run(frames);
		bridge->copyBuffersToLmms(output.view(), AudioChannelLayout::stereo(), frames);

		const float expectedLeft = 0.1f + 0.3f * 0.70710678f;
		const float expectedRight = 0.2f + 0.4f * 0.70710678f;
		for (f_cnt_t frame = 0; frame < frames; ++frame)
		{
			QVERIFY(isClose(output.channels[0][frame], expectedLeft));
			QVERIFY(isClose(output.channels[1][frame], expectedRight));
		}
	}

	//! A mono plugin maps to the host centre channel when the host has one.
	void MonoPluginUsesSurroundCentre()
	{
		auto bridge = makeBridge(1, 1);
		constexpr f_cnt_t frames = 8;
		bridge->run(frames);

		BusView input(6, frames);
		input.channels[2].assign(frames, 0.5f);
		BusView output(6, frames);
		for (auto& channel : output.channels) { channel.assign(frames, 9.0f); }

		const auto layout = AudioChannelLayout::surround51();
		bridge->copyBuffersFromLmms(input.view(), layout, frames);
		bridge->run(frames);
		bridge->copyBuffersToLmms(output.view(), layout, frames);

		for (f_cnt_t frame = 0; frame < frames; ++frame)
		{
			QCOMPARE(output.channels[2][frame], 0.5f);
			QCOMPARE(output.channels[0][frame], 9.0f);
			QCOMPARE(output.channels[1][frame], 9.0f);
		}
	}

	//! Missing bus metadata is reported, never replaced by a synthetic main bus.
	void MissingBusMetadataIsNotInvented()
	{
		auto bridge = std::make_unique<MxmPluginBridge>(
			nullptr, std::make_unique<NoBusPlugin>());
		bridge->init();

		QCOMPARE(bridge->audioBusCount(bridge::BusDirection::Input), 0);
		QCOMPARE(bridge->audioBusCount(bridge::BusDirection::Output), 0);
		QVERIFY(bridge->audioInputBus().empty());
		QVERIFY(bridge->audioOutputBus().empty());
		QVERIFY(bridge->audioBusLimitations().size() >= 2);

		BusView input(2, 4);
		BusView output(2, 4);
		output.channels[0].assign(4, 1.0f);
		bridge->copyBuffersFromLmms(input.view(), AudioChannelLayout::stereo(), 4);
		bridge->run(4);
		bridge->copyBuffersToLmms(output.view(), AudioChannelLayout::stereo(), 4);

		// No bus means the output view is silenced, not silently mapped to a
		// synthesized main bus.
		for (f_cnt_t frame = 0; frame < 4; ++frame)
		{
			QCOMPARE(output.channels[0][frame], 0.0f);
			QCOMPARE(output.channels[1][frame], 0.0f);
		}
	}

	//! A single stereo bus may be backed by two independent mono instances.
	void MonoPairBusKeepsChannelsIndependent()
	{
		auto bridge = std::make_unique<MxmPluginBridge>(
			nullptr, std::make_unique<DualMonoPlugin>());
		bridge->init();

		constexpr f_cnt_t frames = 8;
		bridge->run(frames);
		BusView input(2, frames);
		input.channels[0].assign(frames, 0.2f);
		input.channels[1].assign(frames, 0.4f);
		BusView output(2, frames);

		bridge->copyBuffersFromLmms(input.view(), AudioChannelLayout::stereo(), frames);
		bridge->run(frames);
		bridge->copyBuffersToLmms(output.view(), AudioChannelLayout::stereo(), frames);

		for (f_cnt_t frame = 0; frame < frames; ++frame)
		{
			QVERIFY(isClose(output.channels[0][frame], 0.4f));
			QVERIFY(isClose(output.channels[1][frame], 1.2f));
		}
	}

	//! Adapter-reported limitations are surfaced by the bridge.
	void AdapterBusLimitationsAreSurfaced()
	{
		auto bridge = std::make_unique<MxmPluginBridge>(
			nullptr, std::make_unique<LimitingPlugin>());
		bridge->init();

		QVERIFY(bridge->audioBusLimitations().contains(
			QStringLiteral("adapter limitation")));
	}

	//! Auxiliary buses keep their identities and are addressable by bus index.
	void BusIdentitiesAndLayouts()
	{
		auto bridge = makeBridge(2, 2, 1, 1);

		QCOMPARE(bridge->audioBusCount(bridge::BusDirection::Input), 2);
		QCOMPARE(bridge->audioBusCount(bridge::BusDirection::Output), 2);

		bridge::AudioBusInfo info;
		QVERIFY(bridge->audioBusInfo(bridge::BusDirection::Input, 1, info));
		QCOMPARE(info.name, QStringLiteral("Sidechain 1"));
		QCOMPARE(info.channels, 1);
		QVERIFY(!info.isMain);
		QCOMPARE(info.id, QStringLiteral("input:1"));
		QVERIFY(info.layout == AudioChannelLayout::mono());

		QVERIFY(bridge->audioBusInfo(bridge::BusDirection::Output, 1, info));
		QCOMPARE(info.name, QStringLiteral("Aux 1"));
		QCOMPARE(info.channels, 2);
		QVERIFY(!info.isMain);
		QCOMPARE(info.id, QStringLiteral("output:1"));
		QVERIFY(info.layout == AudioChannelLayout::stereo());
		QVERIFY(!bridge->audioBusInfo(bridge::BusDirection::Input, 2, info));

		QVERIFY(bridge->audioBusLimitations().isEmpty());
	}

	//! Sidechain and auxiliary output buses carry their own channels.
	void AuxiliaryBusesRouteIndependently()
	{
		auto bridge = makeBridge(2, 2, 1, 1);
		constexpr f_cnt_t frames = 4;
		bridge->run(frames);

		BusView mainInput(2, frames);
		mainInput.channels[0].assign(frames, 0.25f);
		mainInput.channels[1].assign(frames, 0.5f);
		BusView sidechain(1, frames);
		sidechain.channels[0].assign(frames, 0.75f);

		bridge->copyBuffersFromLmms(mainInput.view(), AudioChannelLayout::stereo(), frames);
		bridge->copyBuffersFromLmms(
			sidechain.view(), AudioChannelLayout::mono(), frames, 1);
		bridge->run(frames);

		BusView mainOutput(2, frames);
		BusView auxOutput(2, frames);
		bridge->copyBuffersToLmms(
			mainOutput.view(), AudioChannelLayout::stereo(), frames);
		bridge->copyBuffersToLmms(
			auxOutput.view(), AudioChannelLayout::stereo(), frames, 1);

		for (f_cnt_t frame = 0; frame < frames; ++frame)
		{
			QCOMPARE(mainOutput.channels[0][frame], 0.25f);
			QCOMPARE(mainOutput.channels[1][frame], 0.5f);
			QCOMPARE(auxOutput.channels[0][frame], 0.75f);
			QCOMPARE(auxOutput.channels[1][frame], 0.0f);
		}

		QCOMPARE(static_cast<int>(bridge->audioInputBus(1).channels()), 1);
		QCOMPARE(static_cast<int>(bridge->audioOutputBus(1).channels()), 2);
	}

	//! Effect mixing applies wet/dry only to channels the plugin writes.
	void EffectMixLeavesPassThroughChannelsDry()
	{
		auto bridge = makeBridge(2, 2);
		constexpr f_cnt_t frames = 4;
		bridge->run(frames);

		BusView input(2, frames);
		input.channels[0].assign(frames, 0.4f);
		input.channels[1].assign(frames, 0.8f);
		const auto layout = AudioChannelLayout::surround51();
		BusView output(6, frames);
		for (auto& channel : output.channels) { channel.assign(frames, 1.0f); }

		bridge->copyBuffersFromLmms(input.view(), layout, frames);
		bridge->run(frames);
		bridge->mixBuffersToLmms(output.view(), layout, frames, 0.5f, 0.5f);

		for (f_cnt_t frame = 0; frame < frames; ++frame)
		{
			QCOMPARE(output.channels[0][frame], 1.0f * 0.5f + 0.4f * 0.5f);
			QCOMPARE(output.channels[1][frame], 1.0f * 0.5f + 0.8f * 0.5f);
			for (std::size_t channel = 2; channel < output.channels.size(); ++channel)
			{
				QCOMPARE(output.channels[channel][frame], 1.0f);
			}
		}
	}

	//! Stable bus ids resolve to indices, and route assignments survive XML.
	void PluginBusAssignmentsRoundTrip()
	{
		auto bridge = makeBridge(2, 2, 1, 1);
		bridge::AudioBusInfo info;
		QVERIFY(bridge->audioBusInfoById(bridge::BusDirection::Input,
			QStringLiteral("input:1"), info));
		QCOMPARE(info.index, 1);
		QCOMPARE(bridge->audioBusIndexById(bridge::BusDirection::Output,
			QStringLiteral("output:1")), 1);
		QCOMPARE(bridge->audioBusIndexById(bridge::BusDirection::Input,
			QStringLiteral("missing")), -1);

		PluginBusRouteList routes;
		PluginBusRoute sidechain;
		sidechain.direction = bridge::BusDirection::Input;
		sidechain.busId = info.id;
		sidechain.channel = 2;
		sidechain.amount = 0.5f;
		QVERIFY(sidechain.mapping.addConnection(0, 0, 0.25f));
		QVERIFY(routes.set(sidechain));

		PluginBusRoute auxOut;
		auxOut.direction = bridge::BusDirection::Output;
		auxOut.busId = QStringLiteral("output:1");
		auxOut.channel = 3;
		auxOut.amount = 0.75f;
		QVERIFY(routes.set(auxOut));

		QDomDocument doc;
		auto root = doc.createElement(QStringLiteral("effect"));
		doc.appendChild(root);
		routes.save(doc, root);

		PluginBusRouteList loaded;
		loaded.load(root);
		QCOMPARE(loaded.routes().size(), size_t{2});
		const auto* loadedIn = loaded.find(bridge::BusDirection::Input,
			QStringLiteral("input:1"));
		QVERIFY(loadedIn != nullptr);
		QCOMPARE(static_cast<int>(loadedIn->channel), 2);
		QCOMPARE(loadedIn->amount, 0.5f);
		QVERIFY(loadedIn->mapping.isExplicit());
		QCOMPARE(loadedIn->mapping.connections().size(), size_t{1});
		QCOMPARE(loadedIn->mapping.connections()[0].gain, 0.25f);

		const auto* loadedOut = loaded.find(bridge::BusDirection::Output,
			QStringLiteral("output:1"));
		QVERIFY(loadedOut != nullptr);
		QCOMPARE(static_cast<int>(loadedOut->channel), 3);
		QCOMPARE(loadedOut->amount, 0.75f);
		QVERIFY(!loadedOut->mapping.isExplicit());
	}

	//! Explicit input mappings sum multiple source channels into one bus channel.
	void ExplicitInputMappingSumsMultipleSources()
	{
		auto bridge = makeBridge(2, 2, 1, 1);
		constexpr f_cnt_t frames = 8;
		bridge->run(frames);

		BusView source(2, frames);
		source.channels[0].assign(frames, 0.4f);
		source.channels[1].assign(frames, 0.6f);

		AudioChannelMapping mapping;
		QVERIFY(mapping.addConnection(0, 0, 0.5f));
		QVERIFY(mapping.addConnection(1, 0, 0.25f));

		bridge->copyBuffersFromLmms(source.view(), AudioChannelLayout::stereo(),
			frames, 1, mapping, 0.5f);
		bridge->run(frames);

		BusView auxOut(2, frames);
		bridge->copyBuffersToLmms(auxOut.view(), AudioChannelLayout::stereo(), frames, 1);
		const float expected = (0.4f * 0.5f + 0.6f * 0.25f) * 0.5f;
		for (f_cnt_t frame = 0; frame < frames; ++frame)
		{
			QVERIFY(isClose(auxOut.channels[0][frame], expected));
			QCOMPARE(auxOut.channels[1][frame], 0.0f);
		}
	}
};

QTEST_GUILESS_MAIN(MxmPluginBridgeTest)
#include "MxmPluginBridgeTest.moc"
