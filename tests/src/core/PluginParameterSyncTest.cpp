/*
 * PluginParameterSyncTest.cpp - Unit tests for generic plugin parameters & sync (#46)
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
 */

#include <cmath>
#include <map>
#include <memory>
#include <vector>

#include <QDomDocument>
#include <QtTest>

#include "AutomatableModel.h"
#include "Engine.h"
#include "MxmBridge.h"
#include "MxmPluginBridge.h"

using namespace mxm;

namespace
{

class FakeParamPlugin : public bridge::IPlugin
{
public:
	FakeParamPlugin()
	{
		m_infos.push_back({100, QStringLiteral("Cutoff"), QStringLiteral("Cut"), QStringLiteral("Hz"), 0.5f, 0, bridge::ParameterInfo::CanAutomate});
		m_infos.push_back({101, QStringLiteral("Bypass"), QStringLiteral("Byp"), {}, 0.0f, 1, bridge::ParameterInfo::CanAutomate | bridge::ParameterInfo::IsBypass});
		m_infos.push_back({102, QStringLiteral("Mode"), QStringLiteral("Mod"), {}, 0.5f, 2, bridge::ParameterInfo::CanAutomate});
		m_infos.push_back({103, QStringLiteral("Hidden"), QStringLiteral("Hid"), {}, 0.0f, 0, bridge::ParameterInfo::IsHidden});
		for (const auto& info : m_infos)
		{
			m_controllerValues[info.id] = info.defaultNormalizedValue;
			m_dspValues[info.id] = info.defaultNormalizedValue;
		}
	}

	void setHost(bridge::IHost* host) override { m_host = host; }
	bool isValid() const override { return true; }
	QString name() const override { return QStringLiteral("FakeParamSynth"); }
	bool initialize(double, int32_t) override { return true; }

	int32_t audioBusCount(bridge::BusDirection dir) const override
	{
		return dir == bridge::BusDirection::Output ? 1 : 0;
	}

	bool audioBusInfo(bridge::BusDirection dir, int32_t index, bridge::AudioBusInfo& out) const override
	{
		if (dir != bridge::BusDirection::Output || index != 0) { return false; }
		out.index = 0;
		out.id = QStringLiteral("output:main");
		out.name = QStringLiteral("Main Out");
		out.channels = 2;
		out.isMain = true;
		out.layout = AudioChannelLayout::stereo();
		return true;
	}

	int audioInputCount() const override { return 0; }
	int audioOutputCount() const override { return 2; }

	void process(float* const*, float* const*, int32_t, const bridge::ProcessContext&) override
	{
		if (emitDspParamOnProcess && m_host)
		{
			m_host->queueOutputParameterChange(100, 0.25f);
			emitDspParamOnProcess = false;
		}
	}

	void queueParameterChange(uint32_t id, float valueNormalized, int32_t) override
	{
		m_dspValues[id] = valueNormalized;
		++dspQueueCalls;
	}

	int32_t parameterCount() const override { return static_cast<int32_t>(m_infos.size()); }

	bool parameterInfo(int32_t index, bridge::ParameterInfo& out) const override
	{
		if (index < 0 || index >= static_cast<int32_t>(m_infos.size())) { return false; }
		out = m_infos[static_cast<std::size_t>(index)];
		return true;
	}

	float parameterValue(uint32_t id) const override
	{
		const auto it = m_controllerValues.find(id);
		return it != m_controllerValues.end() ? it->second : 0.0f;
	}

	void setParameterValue(uint32_t id, float valueNormalized) override
	{
		m_controllerValues[id] = valueNormalized;
		++controllerSetCalls;
	}

	QString formatParameterValue(uint32_t id, float valueNormalized) const override
	{
		if (id == 100)
		{
			return QStringLiteral("%1 Hz").arg(static_cast<int>(std::lround(20.0 + valueNormalized * 19980.0)));
		}
		if (id == 102)
		{
			const int step = static_cast<int>(std::lround(valueNormalized * 2.0f));
			static const char* modes[] = {"LP", "BP", "HP"};
			return QString::fromLatin1(modes[std::clamp(step, 0, 2)]);
		}
		return {};
	}

	void simulateNativeUiEdit(uint32_t id, float valueNormalized)
	{
		m_controllerValues[id] = valueNormalized;
		if (m_host)
		{
			m_host->parameterEdited(id, valueNormalized);
		}
	}

	bridge::IHost* m_host = nullptr;
	std::vector<bridge::ParameterInfo> m_infos;
	std::map<uint32_t, float> m_controllerValues;
	std::map<uint32_t, float> m_dspValues;
	int dspQueueCalls = 0;
	int controllerSetCalls = 0;
	bool emitDspParamOnProcess = false;
};

} // namespace

class PluginParameterSyncTest : public QObject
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

	void modelsMetadataAndBidirectionalSync()
	{
		Model owner(nullptr, QStringLiteral("owner"));
		auto fakePtr = std::make_unique<FakeParamPlugin>();
		auto* fake = fakePtr.get();

		MxmPluginBridge bridge(&owner, std::move(fakePtr));
		bridge.init();

		// Hidden parameter excluded; continuous, toggle, discrete exposed.
		QCOMPARE(bridge.parameterModelCount(), 3);
		QCOMPARE(bridge.parameterName(0), QStringLiteral("Cutoff"));
		QCOMPARE(bridge.parameterUnit(0), QStringLiteral("Hz"));
		QVERIFY(dynamic_cast<FloatModel*>(bridge.parameterModel(0)) != nullptr);
		QVERIFY(dynamic_cast<BoolModel*>(bridge.parameterModel(1)) != nullptr);
		QVERIFY(dynamic_cast<IntModel*>(bridge.parameterModel(2)) != nullptr);
		QCOMPARE(bridge.parameterDisplayText(2), QStringLiteral("BP"));

		// 1) Host generic control edit -> controller AND DSP queue receive value.
		auto* cutoff = static_cast<FloatModel*>(bridge.parameterModel(0));
		cutoff->setValue(0.8f);
		QVERIFY(std::abs(fake->m_controllerValues[100] - 0.8f) < 1e-4f);
		bridge.run(64);
		QVERIFY(std::abs(fake->m_dspValues[100] - 0.8f) < 1e-4f);

		// 2) Native plugin UI edit -> updates host model AND forwards to DSP without controller loop.
		const int prevCtrlCalls = fake->controllerSetCalls;
		fake->simulateNativeUiEdit(100, 0.35f);
		QVERIFY(std::abs(cutoff->value() - 0.35f) < 1e-4f);
		QCOMPARE(fake->controllerSetCalls, prevCtrlCalls);
		bridge.run(64);
		QVERIFY(std::abs(fake->m_dspValues[100] - 0.35f) < 1e-4f);

		// 3) Audio-thread output parameter change -> drained safely on GUI thread.
		fake->emitDspParamOnProcess = true;
		bridge.run(64);
		bridge.syncGuiThread();
		QVERIFY(std::abs(cutoff->value() - 0.25f) < 1e-4f);

		// 4) Toggle & discrete step round-trip.
		auto* bypass = static_cast<BoolModel*>(bridge.parameterModel(1));
		auto* mode = static_cast<IntModel*>(bridge.parameterModel(2));
		bypass->setValue(true);
		mode->setValue(2);
		QCOMPARE(bridge.parameterDisplayText(2), QStringLiteral("HP"));
		bridge.run(64);
		QVERIFY(fake->m_dspValues[101] >= 0.5f);
		QVERIFY(std::abs(fake->m_dspValues[102] - 1.0f) < 1e-4f);
	}
};

QTEST_GUILESS_MAIN(PluginParameterSyncTest)
#include "PluginParameterSyncTest.moc"
