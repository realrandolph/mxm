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

#include "../../../plugins/VstBase/Vst2BusLayout.h"

using namespace mxm;

class Vst2BusContractTest : public QObject
{
	Q_OBJECT

private slots:
	void monoPluginHasOneMonoMainBus()
	{
		const auto buses = vst2::buildBuses(1, bridge::BusDirection::Input);
		QCOMPARE(buses.size(), std::size_t{1});
		QCOMPARE(buses[0].info.id, QStringLiteral("input:main"));
		QCOMPARE(buses[0].info.channels, 1);
		QVERIFY(buses[0].info.isMain);
		QVERIFY(buses[0].info.layout == AudioChannelLayout::mono());
	}

	void stereoPluginHasOnlyMainBus()
	{
		for (const auto direction : {bridge::BusDirection::Input,
			bridge::BusDirection::Output})
		{
			const auto buses = vst2::buildBuses(2, direction);
			QCOMPARE(buses.size(), std::size_t{1});
			QVERIFY(buses[0].info.isMain);
			QCOMPARE(buses[0].info.channels, 2);
			QVERIFY(buses[0].info.layout == AudioChannelLayout::stereo());
			QCOMPARE(buses[0].offset, 0);
			QVERIFY(vst2::busLimitations(2, 2).isEmpty());
		}
	}

	void extraChannelsBecomeStableAuxBuses()
	{
		const auto buses = vst2::buildBuses(6, bridge::BusDirection::Output);
		QCOMPARE(buses.size(), std::size_t{3});
		QCOMPARE(buses[0].info.id, QStringLiteral("output:main"));
		QCOMPARE(buses[1].info.id, QStringLiteral("output:aux:0"));
		QCOMPARE(buses[2].info.id, QStringLiteral("output:aux:1"));
		QCOMPARE(buses[0].info.channels, 2);
		QCOMPARE(buses[1].offset, 2);
		QCOMPARE(buses[2].offset, 4);
		QVERIFY(!buses[1].info.isMain);
		QVERIFY(!vst2::busLimitations(2, 6).isEmpty());
	}

	void oddChannelRemainderIsMonoAndReported()
	{
		const auto buses = vst2::buildBuses(5, bridge::BusDirection::Input);
		QCOMPARE(buses.size(), std::size_t{3});
		QCOMPARE(buses.back().info.channels, 1);
		QVERIFY(buses.back().info.layout == AudioChannelLayout::mono());
		QVERIFY(vst2::busLimitations(5, 2).size() >= 2);
	}

	void noChannelsProducesNoBus()
	{
		QVERIFY(vst2::buildBuses(0, bridge::BusDirection::Input).empty());
		QVERIFY(vst2::buildBuses(-1, bridge::BusDirection::Output).empty());
	}
};

QTEST_GUILESS_MAIN(Vst2BusContractTest)
#include "Vst2BusContractTest.moc"
