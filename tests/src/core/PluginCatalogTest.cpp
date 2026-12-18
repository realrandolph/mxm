/*
 * PluginCatalogTest.cpp - Unit tests for PluginCatalog (#3)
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

#include <QDir>
#include <QFile>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

#include "PluginCatalog.h"
#include "WorkstationPaths.h"

using namespace mxm;

class PluginCatalogTest : public QObject
{
	Q_OBJECT

private slots:
	void providerRegistrationQueryAndDiagnostics()
	{
		auto& catalog = PluginCatalog::instance();
		int forceRescanCalls = 0;

		catalog.registerFormatProvider(
			PluginFormat::Vst3,
			[&](bool forceRescan, std::vector<PluginCatalogEntry>& out)
			{
				if (forceRescan)
				{
					++forceRescanCalls;
				}

				PluginCatalogEntry ok;
				ok.id = QStringLiteral("vst3:test-synth-01");
				ok.name = QStringLiteral("NeonSynth");
				ok.vendor = QStringLiteral("CyberAudio");
				ok.category = QStringLiteral("Instrument|Synth");
				ok.format = PluginFormat::Vst3;
				ok.pluginType = Plugin::Type::Instrument;
				ok.status = PluginStatus::Available;
				ok.location = QStringLiteral("/opt/vst3/NeonSynth.vst3");
				out.push_back(ok);

				// Duplicate ID should be deduplicated deterministically.
				out.push_back(ok);

				PluginCatalogEntry failed;
				failed.id = QStringLiteral("vst3:failed:/opt/vst3/Broken.vst3");
				failed.name = QStringLiteral("Broken.vst3");
				failed.format = PluginFormat::Vst3;
				failed.status = PluginStatus::Failed;
				failed.location = QStringLiteral("/opt/vst3/Broken.vst3");
				failed.diagnostic = QStringLiteral("Missing dependent library");
				out.push_back(failed);

				PluginCatalogEntry blocked;
				blocked.id = QStringLiteral("vst3:blocked:/opt/vst3/Blocked.vst3");
				blocked.name = QStringLiteral("Blocked.vst3");
				blocked.format = PluginFormat::Vst3;
				blocked.status = PluginStatus::Blocked;
				blocked.diagnostic = QStringLiteral("Incompatible ABI");
				out.push_back(blocked);
			});

		QSignalSpy startedSpy(&catalog, &PluginCatalog::scanStarted);
		QSignalSpy progressSpy(&catalog, &PluginCatalog::scanProgress);
		QSignalSpy updatedSpy(&catalog, &PluginCatalog::catalogUpdated);

		catalog.rescan(PluginFormat::Vst3);

		QCOMPARE(forceRescanCalls, 1);
		QCOMPARE(startedSpy.count(), 1);
		QVERIFY(progressSpy.count() >= 1);
		QCOMPARE(updatedSpy.count(), 1);

		const auto vst3Available = catalog.query(
			QStringLiteral("CyberAudio"),
			Plugin::Type::Instrument,
			PluginFormat::Vst3,
			PluginStatus::Available);
		QCOMPARE(vst3Available.size(), 1);
		QCOMPARE(vst3Available.front().name, QStringLiteral("NeonSynth"));

		const auto failedList = catalog.query({}, std::nullopt, PluginFormat::Vst3, PluginStatus::Failed);
		QCOMPARE(failedList.size(), 1);
		QVERIFY(failedList.front().diagnostic.contains(QStringLiteral("Missing dependent library")));

		const auto blockedList = catalog.query({}, std::nullopt, PluginFormat::Vst3, PluginStatus::Blocked);
		QCOMPARE(blockedList.size(), 1);

		const auto allDiag = catalog.diagnostics();
		QVERIFY(allDiag.size() >= 2);
	}

	void missingPathAndClapUnavailableDiagnosticsUpdateOnPathChange()
	{
		QTemporaryDir temp;
		QVERIFY(temp.isValid());
		const QString clapDir = temp.filePath(QStringLiteral("clap_plugins"));
		QVERIFY(QDir().mkpath(clapDir));
		QFile dummyClap(QDir(clapDir).filePath(QStringLiteral("FutureLead.clap")));
		QVERIFY(dummyClap.open(QIODevice::WriteOnly));
		dummyClap.close();

		const QString missingVst2 = temp.filePath(QStringLiteral("does_not_exist_vst2"));

		auto& paths = WorkstationPaths::instance();
		const QStringList oldClap = paths.additionalPaths(LibraryCategory::Clap);
		const QStringList oldVst2 = paths.additionalPaths(LibraryCategory::Vst2);

		paths.setAdditionalPaths(LibraryCategory::Clap, { clapDir });
		paths.setAdditionalPaths(LibraryCategory::Vst2, { missingVst2 });

		const auto& catalog = PluginCatalog::instance();
		const auto clapEntries = catalog.query(
			QStringLiteral("FutureLead"), std::nullopt, PluginFormat::Clap, PluginStatus::Unavailable);
		QCOMPARE(clapEntries.size(), 1);
		QVERIFY(!clapEntries.front().diagnostic.isEmpty());

		const auto vst2Diag = catalog.query(
			QStringLiteral("does_not_exist_vst2"), std::nullopt, PluginFormat::Vst2, PluginStatus::Unavailable);
		QCOMPARE(vst2Diag.size(), 1);

		paths.setAdditionalPaths(LibraryCategory::Clap, oldClap);
		paths.setAdditionalPaths(LibraryCategory::Vst2, oldVst2);
	}

	void shutdownRunsHooksOnceAndBlocksFurtherScans()
	{
		auto& catalog = PluginCatalog::instance();
		int hookCalls = 0;
		int providerCalls = 0;
		catalog.registerShutdownHook([&hookCalls] { ++hookCalls; });
		catalog.registerFormatProvider(
			PluginFormat::Vst3,
			[&providerCalls](bool, std::vector<PluginCatalogEntry>&)
			{
				++providerCalls;
			});

		catalog.shutdown();
		QCOMPARE(hookCalls, 1);

		catalog.shutdown();
		QCOMPARE(hookCalls, 1);

		int lateHookCalls = 0;
		catalog.registerShutdownHook([&lateHookCalls] { ++lateHookCalls; });
		QCOMPARE(lateHookCalls, 1);

		QSignalSpy startedSpy(&catalog, &PluginCatalog::scanStarted);
		catalog.rescan(PluginFormat::Vst3);
		QCOMPARE(startedSpy.count(), 0);
		QCOMPARE(providerCalls, 0);
	}
};

QTEST_GUILESS_MAIN(PluginCatalogTest)
#include "PluginCatalogTest.moc"
