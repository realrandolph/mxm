/*
 * PluginGroupingTest.cpp - tests for generic plugin family classification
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
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public
 * License along with this program (see COPYING); if not, write to the
 * Free Software Foundation, Inc., 51 Franklin Street, Fifth Floor,
 * Boston, MA 02110-1301 USA.
 */

#include <QtTest>

#include "PluginGrouping.h"

using namespace mxm;

class PluginGroupingTest : public QObject
{
	Q_OBJECT

private slots:
	void groupsChannelLayoutAndScaleVariants()
	{
		const auto a = classifyPluginFamily(
			QStringLiteral("LSP Multi-Sampler x12 Stereo"),
			QStringLiteral("LSP LV2"));
		const auto b = classifyPluginFamily(
			QStringLiteral("LSP Multi-Sampler x48 DirectOut"),
			QStringLiteral("LSP LV2"));
		const auto c = classifyPluginFamily(
			QStringLiteral("LSP Compressor LeftRight"),
			QStringLiteral("LSP LV2"));
		const auto d = classifyPluginFamily(
			QStringLiteral("LSP Compressor MidSide"),
			QStringLiteral("LSP LV2"));
		const auto e = classifyPluginFamily(
			QStringLiteral("LSP Graphic Equalizer x16 Mono"),
			QStringLiteral("LSP LV2"));
		const auto f = classifyPluginFamily(
			QStringLiteral("LSP Graphic Equalizer x32 Stereo"),
			QStringLiteral("LSP LV2"));

		QCOMPARE(a.familyName, QStringLiteral("LSP Multi-Sampler"));
		QCOMPARE(b.familyName, QStringLiteral("LSP Multi-Sampler"));
		QCOMPARE(a.familyKey, b.familyKey);
		QVERIFY(a.hasVariant);
		QVERIFY(b.hasVariant);

		QCOMPARE(c.familyName, QStringLiteral("LSP Compressor"));
		QCOMPARE(d.familyName, QStringLiteral("LSP Compressor"));
		QCOMPARE(c.familyKey, d.familyKey);

		QCOMPARE(e.familyName, QStringLiteral("LSP Graphic Equalizer"));
		QCOMPARE(f.familyName, QStringLiteral("LSP Graphic Equalizer"));
		QCOMPARE(e.familyKey, f.familyKey);
	}

	void groupsAttachedAndStandaloneSuffixes()
	{
		const auto base = classifyPluginFamily(QStringLiteral("ZamComp"));
		const auto variant = classifyPluginFamily(QStringLiteral("ZamCompX2"));
		QCOMPARE(base.familyKey, variant.familyKey);
		QCOMPARE(base.familyName, QStringLiteral("ZamComp"));
		QCOMPARE(variant.familyName, QStringLiteral("ZamComp"));
		QVERIFY(!base.hasVariant);
		QVERIFY(variant.hasVariant);

		const auto geonkick = classifyPluginFamily(QStringLiteral("Geonkick"));
		const auto single = classifyPluginFamily(QStringLiteral("Geonkick Single"));
		QCOMPARE(geonkick.familyKey, single.familyKey);
		QCOMPARE(single.familyName, QStringLiteral("Geonkick"));

		const auto patchbay = classifyPluginFamily(QStringLiteral("Carla-Patchbay"));
		const auto patchbay16 = classifyPluginFamily(QStringLiteral("Carla-Patchbay16"));
		QCOMPARE(patchbay.familyKey, patchbay16.familyKey);
		QCOMPARE(patchbay16.familyName, QStringLiteral("Carla-Patchbay"));
	}

	void groupsCompactAbbreviationVariants()
	{
		const auto mono = classifyPluginFamily(QStringLiteral("CS10QM"));
		const auto stereo = classifyPluginFamily(QStringLiteral("CS10QS"));
		const auto monoSc = classifyPluginFamily(QStringLiteral("CS10QM-SC"));
		const auto stereoSc = classifyPluginFamily(QStringLiteral("CS10QS-SC"));
		for (const auto& info : { mono, stereo, monoSc, stereoSc })
		{
			QCOMPARE(info.familyName, QStringLiteral("CS10Q"));
			QCOMPARE(info.familyNameKey, QStringLiteral("cs10q"));
			QVERIFY(info.hasVariant || info.familyName == QStringLiteral("CS10Q"));
		}
		QCOMPARE(mono.familyKey, stereo.familyKey);
		QCOMPARE(mono.familyKey, monoSc.familyKey);
		QCOMPARE(mono.familyKey, stereoSc.familyKey);

		const auto gateMono = classifyPluginFamily(QStringLiteral("GT10QM"));
		const auto gateStereo = classifyPluginFamily(QStringLiteral("GT10QS"));
		QCOMPARE(gateMono.familyName, QStringLiteral("GT10Q"));
		QCOMPARE(gateMono.familyKey, gateStereo.familyKey);
	}

	void stripsFormatSuffixForCrossFormatMatching()
	{
		const auto lv2 = classifyPluginFamily(QStringLiteral("Calf Analyzer"),
			QStringLiteral("Calf Studio Gear"), QStringLiteral("LV2"));
		const auto ladspa = classifyPluginFamily(QStringLiteral("Calf Analyzer LADSPA"),
			QStringLiteral("Krzysztof Foltman"), QStringLiteral("LADSPA"));
		QCOMPARE(lv2.familyName, QStringLiteral("Calf Analyzer"));
		QCOMPARE(ladspa.familyName, QStringLiteral("Calf Analyzer"));
		QCOMPARE(lv2.familyNameKey, ladspa.familyNameKey);
		QVERIFY(lv2.familyKey != ladspa.familyKey);
	}

	void keepsDistinctSameVendorPluginsSeparate()
	{
		const auto preamp = classifyPluginFamily(
			QStringLiteral("C* PreampIV - Tube preamp emulation + tone controls"),
			QStringLiteral("Tim Goetze"));
		const auto saturate = classifyPluginFamily(
			QStringLiteral("C* Saturate - Various static nonlinearities, 8x oversampled"),
			QStringLiteral("Tim Goetze"));
		QVERIFY(preamp.familyKey != saturate.familyKey);
		QVERIFY(preamp.familyNameKey != saturate.familyNameKey);
	}

	void keepsUniquePluginsUnchanged()
	{
		const auto latency = classifyPluginFamily(QStringLiteral("LSP Latency Meter"),
			QStringLiteral("LSP LV2"));
		QVERIFY(!latency.hasVariant);
		QCOMPARE(latency.familyName, QStringLiteral("LSP Latency Meter"));
		QCOMPARE(latency.familyKey, classifyPluginFamily(
			QStringLiteral("LSP Latency Meter"), QStringLiteral("LSP LV2")).familyKey);
	}

	void separatesVendorsAndDifferentFamilies()
	{
		const auto lsp = classifyPluginFamily(QStringLiteral("Compressor Mono"),
			QStringLiteral("LSP LV2"));
		const auto other = classifyPluginFamily(QStringLiteral("Compressor Stereo"),
			QStringLiteral("Other Vendor"));
		QVERIFY(lsp.familyKey != other.familyKey);

		const auto compressor = classifyPluginFamily(QStringLiteral("Compressor Mono"));
		const auto multiband = classifyPluginFamily(QStringLiteral("Multiband Compressor Mono"));
		QVERIFY(compressor.familyKey != multiband.familyKey);
	}
};

QTEST_GUILESS_MAIN(PluginGroupingTest)
#include "PluginGroupingTest.moc"
