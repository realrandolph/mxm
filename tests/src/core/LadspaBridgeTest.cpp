/*
 * LadspaBridgeTest.cpp - focused tests for the LADSPA bridge adapter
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

#include "LadspaBridge.h"

#include <QtTest>

#include <algorithm>
#include <string>
#include <vector>

#include "AudioChannelLayout.h"

using namespace mxm;

namespace
{

struct FakeDefinition;

struct FakeInstance
{
	const FakeDefinition* definition = nullptr;
	std::vector<LADSPA_Data*> ports;
	float gain = 1.0f;
};

struct FakeDefinition
{
	FakeDefinition(int audioInputs, int audioOutputs, int controls,
		const std::string& controlName = "Gain", float latencySamples = -1.0f)
		: reportLatency(latencySamples)
	{
		names.reserve(static_cast<size_t>(audioInputs + audioOutputs + controls + 1));

		for (int i = 0; i < audioInputs; ++i)
		{
			portDescriptors.push_back(LADSPA_PORT_INPUT | LADSPA_PORT_AUDIO);
			// Deliberately not "IN": classification must use the LADSPA port
			// descriptor, not a name spelling.
			if (i == 0) { names.emplace_back("Left"); }
			else if (i == 1) { names.emplace_back("Right"); }
			else { names.emplace_back("Input " + std::to_string(i)); }
			portHints.push_back({0, 0.0f, 1.0f});
			this->audioInputs.push_back(static_cast<unsigned long>(i));
		}
		for (int i = 0; i < audioOutputs; ++i)
		{
			const auto port = static_cast<unsigned long>(portDescriptors.size());
			portDescriptors.push_back(LADSPA_PORT_OUTPUT | LADSPA_PORT_AUDIO);
			if (i == 0) { names.emplace_back("Left"); }
			else if (i == 1) { names.emplace_back("Right"); }
			else { names.emplace_back("Output " + std::to_string(i)); }
			portHints.push_back({0, 0.0f, 1.0f});
			this->audioOutputs.push_back(port);
		}
		for (int i = 0; i < controls; ++i)
		{
			const auto port = static_cast<unsigned long>(portDescriptors.size());
			portDescriptors.push_back(LADSPA_PORT_INPUT | LADSPA_PORT_CONTROL);
			names.push_back(controlName + " " + std::to_string(i));
			portHints.push_back({LADSPA_HINT_BOUNDED_BELOW
				| LADSPA_HINT_BOUNDED_ABOVE
				| LADSPA_HINT_SAMPLE_RATE
				| LADSPA_HINT_DEFAULT_MIDDLE, 0.0f, 0.5f});
			this->controlInputs.push_back(port);
		}
		if (reportLatency >= 0.0f)
		{
			latencyOutputPort = static_cast<unsigned long>(portDescriptors.size());
			portDescriptors.push_back(LADSPA_PORT_OUTPUT | LADSPA_PORT_CONTROL);
			names.emplace_back("latency");
			portHints.push_back({0, 0.0f, 0.0f});
		}

		for (const auto& name : names) { portNames.push_back(name.c_str()); }
		descriptor.UniqueID = 1234;
		descriptor.Label = "ladspa_bridge_test";
		descriptor.Name = "LADSPA Bridge Test";
		descriptor.Maker = "MXM";
		descriptor.Copyright = "";
		descriptor.Properties = LADSPA_PROPERTY_HARD_RT_CAPABLE;
		descriptor.PortCount = portDescriptors.size();
		descriptor.PortDescriptors = portDescriptors.data();
		descriptor.PortNames = portNames.data();
		descriptor.PortRangeHints = portHints.data();
		descriptor.ImplementationData = this;
		descriptor.instantiate = &FakeDefinition::instantiate;
		descriptor.connect_port = &FakeDefinition::connectPort;
		descriptor.activate = &FakeDefinition::activate;
		descriptor.run = &FakeDefinition::run;
		descriptor.deactivate = &FakeDefinition::deactivate;
		descriptor.cleanup = &FakeDefinition::cleanup;
	}

	static LADSPA_Handle instantiate(const LADSPA_Descriptor* descriptor,
		unsigned long)
	{
		auto* definition = static_cast<FakeDefinition*>(descriptor->ImplementationData);
		auto* instance = new FakeInstance;
		instance->definition = definition;
		instance->ports.assign(descriptor->PortCount, nullptr);
		instance->gain = definition->nextGain < definition->gains.size()
			? definition->gains[definition->nextGain++] : 1.0f;
		return instance;
	}

	static void connectPort(LADSPA_Handle handle, unsigned long port,
		LADSPA_Data* location)
	{
		auto* instance = static_cast<FakeInstance*>(handle);
		if (port < instance->ports.size()) { instance->ports[port] = location; }
	}

	static void activate(LADSPA_Handle) {}
	static void deactivate(LADSPA_Handle) {}

	static void run(LADSPA_Handle handle, unsigned long frames)
	{
		auto* instance = static_cast<FakeInstance*>(handle);
		if (!instance || !instance->definition) { return; }
		const auto* definition = instance->definition;
		if (definition->reportLatency >= 0.0f
			&& definition->latencyOutputPort < instance->ports.size()
			&& instance->ports[definition->latencyOutputPort])
		{
			*instance->ports[definition->latencyOutputPort] = definition->reportLatency;
		}

		if (definition->audioInputs.size() == 1
			&& definition->audioOutputs.size() == 1)
		{
			auto* in = instance->ports[definition->audioInputs[0]];
			auto* out = instance->ports[definition->audioOutputs[0]];
			for (unsigned long frame = 0; frame < frames; ++frame)
			{
				out[frame] = in[frame] * instance->gain;
			}
			return;
		}

		for (size_t output = 0; output < definition->audioOutputs.size(); ++output)
		{
			auto* out = instance->ports[definition->audioOutputs[output]];
			std::fill_n(out, frames, 0.0f);
			for (size_t input = 0; input < definition->audioInputs.size(); ++input)
			{
				auto* in = instance->ports[definition->audioInputs[input]];
				const float weight = input == output ? 1.0f : 0.0f;
				for (unsigned long frame = 0; frame < frames; ++frame)
				{
					out[frame] += in[frame] * weight;
				}
			}
		}
	}

	static void cleanup(LADSPA_Handle handle)
	{
		delete static_cast<FakeInstance*>(handle);
	}

	std::vector<LADSPA_PortDescriptor> portDescriptors;
	std::vector<std::string> names;
	std::vector<const char*> portNames;
	std::vector<LADSPA_PortRangeHint> portHints;
	std::vector<unsigned long> audioInputs;
	std::vector<unsigned long> audioOutputs;
	std::vector<unsigned long> controlInputs;
	unsigned long latencyOutputPort = 0;
	float reportLatency = -1.0f;
	std::vector<float> gains;
	std::size_t nextGain = 0;
	LADSPA_Descriptor descriptor{};
};

auto process(LadspaBridge& adapter, int frames,
	std::vector<std::vector<float>>& inputs)
	-> std::vector<std::vector<float>>
{
	const int outputChannels = adapter.audioOutputCount();
	std::vector<std::vector<float>> outputs(
		static_cast<size_t>(outputChannels), std::vector<float>(frames, 0.0f));
	std::vector<float*> inputPointers;
	std::vector<float*> outputPointers;
	inputPointers.reserve(inputs.size());
	for (auto& channel : inputs) { inputPointers.push_back(channel.data()); }
	for (auto& channel : outputs) { outputPointers.push_back(channel.data()); }

	adapter.setActive(true);
	adapter.process(inputPointers.empty() ? nullptr : inputPointers.data(),
		outputPointers.empty() ? nullptr : outputPointers.data(),
		frames, bridge::ProcessContext{});
	return outputs;
}

} // namespace

class LadspaBridgeTest : public QObject
{
	Q_OBJECT

private slots:
	void BusMetadataComesFromPortDescriptors()
	{
		FakeDefinition definition(2, 2, 1);
		LadspaBridge adapter(&definition.descriptor);

		QVERIFY(adapter.isValid());
		QVERIFY(adapter.initialize(44100.0, 32));
		QCOMPARE(adapter.audioInputCount(), 2);
		QCOMPARE(adapter.audioOutputCount(), 2);
		QCOMPARE(adapter.audioBusCount(bridge::BusDirection::Input), 1);
		QCOMPARE(adapter.audioBusCount(bridge::BusDirection::Output), 1);
		QCOMPARE(adapter.controlCount(), 1);
		QCOMPARE(static_cast<int>(adapter.processorCount()), 1);

		bridge::AudioBusInfo info;
		QVERIFY(adapter.audioBusInfo(bridge::BusDirection::Input, 0, info));
		QCOMPARE(info.id, QStringLiteral("input:0"));
		QCOMPARE(info.channels, 2);
		QVERIFY(info.isMain);
		QVERIFY(info.layout == AudioChannelLayout::stereo());
	}

	void ArbitraryChannelCountsMapInPortOrder()
	{
		FakeDefinition definition(3, 2, 0);
		LadspaBridge adapter(&definition.descriptor);
		QVERIFY(adapter.initialize(44100.0, 16));
		QCOMPARE(adapter.audioInputCount(), 3);
		QCOMPARE(adapter.audioOutputCount(), 2);
		QCOMPARE(adapter.audioBusCount(bridge::BusDirection::Input), 2);
		QCOMPARE(adapter.audioBusCount(bridge::BusDirection::Output), 1);

		bridge::AudioBusInfo mainIn;
		bridge::AudioBusInfo auxIn;
		QVERIFY(adapter.audioBusInfo(bridge::BusDirection::Input, 0, mainIn));
		QVERIFY(adapter.audioBusInfo(bridge::BusDirection::Input, 1, auxIn));
		QCOMPARE(mainIn.id, QStringLiteral("input:0"));
		QVERIFY(mainIn.isMain);
		QCOMPARE(mainIn.channels, 2);
		QVERIFY(mainIn.layout == AudioChannelLayout::stereo());
		QCOMPARE(auxIn.id, QStringLiteral("input:aux:0"));
		QVERIFY(!auxIn.isMain);
		QCOMPARE(auxIn.channels, 1);
		QVERIFY(auxIn.layout == AudioChannelLayout::mono());
		QVERIFY(adapter.audioBusLimitations().size() >= 2);

		std::vector<std::vector<float>> inputs(3, std::vector<float>(16));
		inputs[0].assign(16, 1.0f);
		inputs[1].assign(16, 2.0f);
		inputs[2].assign(16, 3.0f);
		auto outputs = process(adapter, 16, inputs);

		// The fake copies input N to output N for the two shared indices.
		QCOMPARE(outputs[0][0], 1.0f);
		QCOMPARE(outputs[1][0], 2.0f);
	}

	void MultiChannelOutputsExposeAuxiliaryBuses()
	{
		FakeDefinition definition(4, 4, 0);
		LadspaBridge adapter(&definition.descriptor);
		QVERIFY(adapter.initialize(44100.0, 8));
		QCOMPARE(adapter.audioBusCount(bridge::BusDirection::Input), 2);
		QCOMPARE(adapter.audioBusCount(bridge::BusDirection::Output), 2);

		bridge::AudioBusInfo auxOut;
		QVERIFY(adapter.audioBusInfo(bridge::BusDirection::Output, 1, auxOut));
		QCOMPARE(auxOut.id, QStringLiteral("output:aux:0"));
		QVERIFY(!auxOut.isMain);
		QCOMPARE(auxOut.channels, 2);
		QVERIFY(auxOut.layout == AudioChannelLayout::stereo());

		std::vector<std::vector<float>> inputs(4, std::vector<float>(8));
		inputs[0].assign(8, 1.0f);
		inputs[1].assign(8, 2.0f);
		inputs[2].assign(8, 3.0f);
		inputs[3].assign(8, 4.0f);
		auto outputs = process(adapter, 8, inputs);
		QCOMPARE(outputs[0][0], 1.0f);
		QCOMPARE(outputs[1][0], 2.0f);
		QCOMPARE(outputs[2][0], 3.0f);
		QCOMPARE(outputs[3][0], 4.0f);
	}

	void MonoEffectRunsIndependentStereoSides()
	{
		FakeDefinition definition(1, 1, 0);
		definition.gains = {2.0f, 3.0f};
		LadspaBridge adapter(&definition.descriptor);
		QVERIFY(adapter.initialize(44100.0, 8));
		QCOMPARE(static_cast<int>(adapter.processorCount()), 2);
		QCOMPARE(adapter.audioInputCount(), 2);
		QCOMPARE(adapter.audioOutputCount(), 2);

		std::vector<std::vector<float>> inputs(2, std::vector<float>(8));
		inputs[0].assign(8, 0.5f);
		inputs[1].assign(8, 0.25f);
		auto outputs = process(adapter, 8, inputs);
		QCOMPARE(outputs[0][0], 1.0f);
		QCOMPARE(outputs[1][0], 0.75f);
	}

	void ControlStateRoundTrips()
	{
		FakeDefinition definition(2, 2, 1);
		LadspaBridge adapter(&definition.descriptor);
		QVERIFY(adapter.initialize(44100.0, 8));
		auto* port = adapter.portControls().front();
		port->value = 0.75f;
		QByteArray state;
		QVERIFY(adapter.saveState(state));

		port->value = 0.25f;
		QVERIFY(adapter.loadState(state));
		QCOMPARE(port->value, 0.75f);
	}

	void SampleRateDependentControlsAreScaled()
	{
		FakeDefinition definition(2, 2, 1);
		LadspaBridge adapter(&definition.descriptor);
		QVERIFY(adapter.initialize(8000.0, 8));
		QCOMPARE(static_cast<int>(adapter.portControls().size()), 1);
		const auto* port = adapter.portControls().front();
		QCOMPARE(port->max, 4000.0f);
		QCOMPARE(port->min, 0.0f);
		QCOMPARE(port->def, 2000.0f);
	}

	void TimeControlsKeepScaleAfterReinitialize()
	{
		FakeDefinition definition(2, 2, 1, "Delay (S)");
		LadspaBridge adapter(&definition.descriptor);
		QVERIFY(adapter.initialize(44100.0, 8));
		QCOMPARE(static_cast<int>(adapter.portControls().size()), 1);
		QCOMPARE(adapter.portControls().front()->scale, 1000.0f);
		QCOMPARE(adapter.portControls().front()->name, QStringLiteral("Delay (ms) 0"));

		// The display name is rewritten on the first pass; re-reading the raw
		// descriptor name must keep the seconds-to-milliseconds scale.
		QVERIFY(adapter.initialize(44100.0, 8));
		QCOMPARE(adapter.portControls().front()->scale, 1000.0f);
		QCOMPARE(adapter.portControls().front()->name, QStringLiteral("Delay (ms) 0"));
	}

	void InvalidProcessorIsRejected()
	{
		FakeDefinition definition(1, 1, 0);
		definition.descriptor.run = nullptr;
		LadspaBridge adapter(&definition.descriptor);
		QVERIFY(!adapter.isValid());
		QVERIFY(!adapter.errorString().isEmpty());
		QVERIFY(!adapter.initialize(44100.0, 8));
	}

	void MissingOutputsAreRejected()
	{
		FakeDefinition definition(1, 0, 0);
		LadspaBridge adapter(&definition.descriptor);
		QVERIFY(!adapter.initialize(44100.0, 8));
		QVERIFY(!adapter.errorString().isEmpty());
		QCOMPARE(adapter.audioOutputCount(), 0);
	}

	void ReportsLatencyFromControlOutputPort()
	{
		FakeDefinition definition(2, 2, 0, "Gain", 128.0f);
		LadspaBridge adapter(&definition.descriptor);
		QVERIFY(adapter.initialize(44100.0, 16));
		// Zero-frame probe in initialize() reports initial latency before period 0.
		QCOMPARE(adapter.latencySamples(), 128);

		std::vector<std::vector<float>> inputs(2, std::vector<float>(16, 0.0f));
		definition.reportLatency = 48.0f;
		process(adapter, 16, inputs);
		QCOMPARE(adapter.latencySamples(), 48);
	}
};

QTEST_GUILESS_MAIN(LadspaBridgeTest)
#include "LadspaBridgeTest.moc"
