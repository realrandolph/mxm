/*
 * Vst2BusContractTest.cpp - VST2 flat I/O to bridge bus contract tests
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

#include <cstddef>

#include <QtTest>

#include "MxmBridge.h"

using namespace mxm;

class Vst2BusContractTest : public QObject
{
	Q_OBJECT

private slots:
	void monoPluginHasOneMonoMainBus()
	{
		const auto buses = bridge::buildFlatAudioBuses(1, bridge::BusDirection::Input);
		QCOMPARE(buses.size(), std::size_t{1});
		QCOMPARE(buses[0].id, QStringLiteral("input:main"));
		QCOMPARE(buses[0].channels, 1);
		QVERIFY(buses[0].isMain);
		QVERIFY(buses[0].layout == AudioChannelLayout::mono());
	}

	void stereoPluginHasOnlyMainBus()
	{
		for (const auto direction : {bridge::BusDirection::Input,
			bridge::BusDirection::Output})
		{
			const auto buses = bridge::buildFlatAudioBuses(2, direction);
			QCOMPARE(buses.size(), std::size_t{1});
			QVERIFY(buses[0].isMain);
			QCOMPARE(buses[0].channels, 2);
			QVERIFY(buses[0].layout == AudioChannelLayout::stereo());
			QVERIFY(bridge::flatAudioBusLimitations(QStringLiteral("VST2"), 2, 2).isEmpty());
		}
	}

	void extraChannelsBecomeStableAuxBuses()
	{
		const auto buses = bridge::buildFlatAudioBuses(6, bridge::BusDirection::Output);
		QCOMPARE(buses.size(), std::size_t{3});
		QCOMPARE(buses[0].id, QStringLiteral("output:main"));
		QCOMPARE(buses[1].id, QStringLiteral("output:aux:0"));
		QCOMPARE(buses[2].id, QStringLiteral("output:aux:1"));
		QCOMPARE(buses[0].channels, 2);
		QCOMPARE(buses[1].channels, 2);
		QCOMPARE(buses[2].channels, 2);
		QVERIFY(!buses[1].isMain);
		QVERIFY(!bridge::flatAudioBusLimitations(QStringLiteral("VST2"), 2, 6).isEmpty());
	}

	void oddChannelRemainderIsMonoAndReported()
	{
		const auto buses = bridge::buildFlatAudioBuses(5, bridge::BusDirection::Input);
		QCOMPARE(buses.size(), std::size_t{3});
		QCOMPARE(buses.back().channels, 1);
		QVERIFY(buses.back().layout == AudioChannelLayout::mono());
		QVERIFY(bridge::flatAudioBusLimitations(QStringLiteral("VST2"), 5, 2).size() >= 2);
	}

	void noChannelsProducesNoBus()
	{
		QVERIFY(bridge::buildFlatAudioBuses(0, bridge::BusDirection::Input).empty());
		QVERIFY(bridge::buildFlatAudioBuses(-1, bridge::BusDirection::Output).empty());
	}
};

QTEST_GUILESS_MAIN(Vst2BusContractTest)
#include "Vst2BusContractTest.moc"
