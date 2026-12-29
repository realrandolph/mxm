/*
 * WorkstationPathsTest.cpp - Unit tests for WorkstationPaths (#31)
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
#include <QtEndian>
#include <QtTest>

#include "ConfigManager.h"
#include "PresetIndex.h"
#include "WorkstationPaths.h"

using namespace mxm;

class WorkstationPathsTest : public QObject
{
	Q_OBJECT

private slots:
	void normalizeAndDeduplicateHandlesSymlinksAndMissing()
	{
		QTemporaryDir temp;
		QVERIFY(temp.isValid());
		const QString realDir = temp.filePath(QStringLiteral("real_samples"));
		QVERIFY(QDir().mkpath(realDir));
		const QString linkDir = temp.filePath(QStringLiteral("link_samples"));
		const bool linked = QFile::link(realDir, linkDir);
		// Windows creates a .lnk shortcut that is not a resolvable directory symlink.
		const bool usableLink = linked && QFileInfo(linkDir).isDir()
			&& QFileInfo(linkDir).canonicalFilePath() == QFileInfo(realDir).canonicalFilePath();

		const QString missingDir = temp.filePath(QStringLiteral("does_not_exist/sub"));
		QStringList input = {
			realDir + QStringLiteral("/"),
			realDir + QStringLiteral("/./"),
			missingDir
		};
		if (usableLink) { input.append(linkDir); }

		const QStringList deduped = WorkstationPaths::deduplicatePaths(input);
		QCOMPARE(deduped.size(), 2);
		QCOMPARE(deduped[0], WorkstationPaths::normalizePath(realDir));
		QCOMPARE(deduped[1], WorkstationPaths::normalizePath(missingDir));
	}

	void blankConfigPreservesStandardDiscoveryAndEnvPaths()
	{
		auto& wp = WorkstationPaths::instance();
		wp.setAdditionalPaths(LibraryCategory::Vst3, {});
		wp.setAdditionalPaths(LibraryCategory::Lv2, {});
		wp.setAdditionalPaths(LibraryCategory::Clap, {});

		QVERIFY(!wp.standardPaths(LibraryCategory::Vst3).isEmpty());
		QVERIFY(!wp.standardPaths(LibraryCategory::Lv2).isEmpty());
		QVERIFY(!wp.standardPaths(LibraryCategory::Clap).isEmpty());

		QTemporaryDir envDir;
		QVERIFY(envDir.isValid());
		qputenv("CLAP_PATH", envDir.path().toLocal8Bit());
		const QStringList resolved = wp.resolvedPaths(LibraryCategory::Clap, true);
		QVERIFY(resolved.contains(WorkstationPaths::normalizePath(envDir.path())));
		qunsetenv("CLAP_PATH");
	}

	void addRemoveAdditionalPathNeverDeletesFiles()
	{
		QTemporaryDir temp;
		QVERIFY(temp.isValid());
		const QString folder = temp.filePath(QStringLiteral("my_samples"));
		QVERIFY(QDir().mkpath(folder));
		const QString sampleFile = folder + QStringLiteral("/kick.wav");
		QFile f(sampleFile);
		QVERIFY(f.open(QIODevice::WriteOnly));
		f.write("RIFF");
		f.close();

		auto& wp = WorkstationPaths::instance();
		const QStringList original = wp.additionalPaths(LibraryCategory::Samples);
		QSignalSpy spy(&wp, &WorkstationPaths::pathsChanged);

		QVERIFY(wp.addAdditionalPath(LibraryCategory::Samples, folder));
		QVERIFY(!wp.addAdditionalPath(LibraryCategory::Samples, folder)); // duplicate rejected
		QCOMPARE(spy.count(), 1);
		QVERIFY(wp.additionalPaths(LibraryCategory::Samples).contains(WorkstationPaths::normalizePath(folder)));

		QVERIFY(wp.removeAdditionalPath(LibraryCategory::Samples, folder));
		QCOMPARE(spy.count(), 2);
		QVERIFY(!wp.additionalPaths(LibraryCategory::Samples).contains(WorkstationPaths::normalizePath(folder)));
		QVERIFY(QFileInfo::exists(sampleFile)); // never deletes user files!

		wp.setAdditionalPaths(LibraryCategory::Samples, original);
	}

	void addMultipleAdditionalPathsAtomically()
	{
		QTemporaryDir temp;
		QVERIFY(temp.isValid());
		QStringList folders;
		for (const char* name : { "kick", "snare", "hat" })
		{
			const QString folder = temp.filePath(QString::fromLatin1(name));
			QVERIFY(QDir().mkpath(folder));
			folders.append(folder);
		}

		auto& wp = WorkstationPaths::instance();
		const QStringList original = wp.additionalPaths(LibraryCategory::Samples);
		wp.setAdditionalPaths(LibraryCategory::Samples, {});

		QSignalSpy spy(&wp, &WorkstationPaths::pathsChanged);
		QVERIFY(wp.addAdditionalPaths(LibraryCategory::Samples,
			folders + QStringList{ folders.first(), QString() }));
		QCOMPARE(spy.count(), 1);
		const QStringList stored = wp.additionalPaths(LibraryCategory::Samples);
		QCOMPARE(stored.size(), 3);
		for (const QString& folder : folders)
		{
			QVERIFY(stored.contains(WorkstationPaths::normalizePath(folder)));
		}
		QVERIFY(!wp.addAdditionalPaths(LibraryCategory::Samples, folders));
		QCOMPARE(spy.count(), 1);

		wp.setAdditionalPaths(LibraryCategory::Samples, original);
	}

	void detectPluginFormatsIdentifiesBundles()
	{
		QTemporaryDir temp;
		QVERIFY(temp.isValid());
		QVERIFY(QDir().mkpath(temp.filePath(QStringLiteral("Synth.vst3"))));
		QVERIFY(QDir().mkpath(temp.filePath(QStringLiteral("Reverb.lv2"))));
		QFile clapFile(temp.filePath(QStringLiteral("Delay.clap")));
		QVERIFY(clapFile.open(QIODevice::WriteOnly));
		clapFile.close();

		const auto formats = WorkstationPaths::detectPluginFormatsInDirectory(temp.path());
		QVERIFY(formats.contains(LibraryCategory::Vst3));
		QVERIFY(formats.contains(LibraryCategory::Lv2));
		QVERIFY(formats.contains(LibraryCategory::Clap));
	}

	void pathsDeltaEmitsExactAddedAndRemoved()
	{
		QTemporaryDir temp;
		QVERIFY(temp.isValid());
		const QString dirA = temp.filePath(QStringLiteral("presets_a"));
		const QString dirB = temp.filePath(QStringLiteral("presets_b"));
		QVERIFY(QDir().mkpath(dirA));
		QVERIFY(QDir().mkpath(dirB));

		auto& wp = WorkstationPaths::instance();
		const QStringList original = wp.additionalPaths(LibraryCategory::Presets);
		wp.setAdditionalPaths(LibraryCategory::Presets, {});

		QSignalSpy deltaSpy(&wp, &WorkstationPaths::pathsDelta);
		QVERIFY(wp.addAdditionalPath(LibraryCategory::Presets, dirA));
		QCOMPARE(deltaSpy.count(), 1);
		QCOMPARE(deltaSpy.last().at(0).value<LibraryCategory>(), LibraryCategory::Presets);
		QCOMPARE(deltaSpy.last().at(1).toStringList(),
			QStringList{ WorkstationPaths::normalizePath(dirA) });
		QVERIFY(deltaSpy.last().at(2).toStringList().isEmpty());

		// Duplicate add produces no delta.
		QVERIFY(!wp.addAdditionalPath(LibraryCategory::Presets, dirA));
		QCOMPARE(deltaSpy.count(), 1);

		// Replace A with B emits both added=[B] and removed=[A].
		wp.setAdditionalPaths(LibraryCategory::Presets, { dirB });
		QCOMPARE(deltaSpy.count(), 2);
		QCOMPARE(deltaSpy.last().at(1).toStringList(),
			QStringList{ WorkstationPaths::normalizePath(dirB) });
		QCOMPARE(deltaSpy.last().at(2).toStringList(),
			QStringList{ WorkstationPaths::normalizePath(dirA) });

		// Remove B emits removed=[B].
		QVERIFY(wp.removeAdditionalPath(LibraryCategory::Presets, dirB));
		QCOMPARE(deltaSpy.count(), 3);
		QVERIFY(deltaSpy.last().at(1).toStringList().isEmpty());
		QCOMPARE(deltaSpy.last().at(2).toStringList(),
			QStringList{ WorkstationPaths::normalizePath(dirB) });

		wp.setAdditionalPaths(LibraryCategory::Presets, original);
	}

	void presetIndexIncrementalAddAndRemove()
	{
		QTemporaryDir temp;
		QVERIFY(temp.isValid());
		const QString xpfBankDir = temp.filePath(QStringLiteral("tripleoscillator/Bass"));
		QVERIFY(QDir().mkpath(xpfBankDir));
		const QString xpfPath = QDir(xpfBankDir).filePath(QStringLiteral("Sub.xpf"));
		{
			QFile f(xpfPath);
			QVERIFY(f.open(QIODevice::WriteOnly));
			f.write("<lmms-project><instrumenttrack><instrument name=\"tripleoscillator\"/></instrumenttrack></lmms-project>");
		}

		const QString vst3Cid = QStringLiteral("0123456789abcdef0123456789abcdef");
		const QString vst3Path = temp.filePath(QStringLiteral("Pad.vstpreset"));
		{
			QByteArray header(48, '\0');
			header.replace(0, 4, "VST3");
			qToLittleEndian<qint32>(1, header.data() + 4);
			header.replace(8, 32, vst3Cid.toLatin1());
			qToLittleEndian<qint64>(48, header.data() + 40);
			QFile f(vst3Path);
			QVERIFY(f.open(QIODevice::WriteOnly));
			f.write(header);
		}

		QCOMPARE(PresetIndex::extractPresetBank(temp.path(), xpfPath, QStringLiteral("tripleoscillator")),
			QStringLiteral("Bass"));

		auto& index = PresetIndex::instance();
		QSignalSpy spy(&index, &PresetIndex::indexUpdated);

		index.addRoot(temp.path(), PresetIndex::RootKind::Configured);
		QCOMPARE(spy.count(), 1);

		const auto xpfHits = index.presetsForInstrument(QStringLiteral("tripleoscillator"));
		QVERIFY(std::any_of(xpfHits.cbegin(), xpfHits.cend(), [&](const PresetEntry& e) {
			return e.kind == PresetEntry::Kind::Xpf && e.name == QStringLiteral("Sub")
				&& e.bank == QStringLiteral("Bass");
		}));

		const auto vst3Hits = index.presetsForVst3Cid(vst3Cid);
		QVERIFY(std::any_of(vst3Hits.cbegin(), vst3Hits.cend(), [&](const PresetEntry& e) {
			return e.kind == PresetEntry::Kind::Vst3Preset && e.name == QStringLiteral("Pad");
		}));

		index.removeRoot(temp.path());
		QCOMPARE(spy.count(), 2);

		const auto xpfAfter = index.presetsForInstrument(QStringLiteral("tripleoscillator"));
		QVERIFY(std::none_of(xpfAfter.cbegin(), xpfAfter.cend(), [&](const PresetEntry& e) {
			return e.filePath == WorkstationPaths::normalizePath(xpfPath);
		}));
		const auto vst3After = index.presetsForVst3Cid(vst3Cid);
		QVERIFY(std::none_of(vst3After.cbegin(), vst3After.cend(), [&](const PresetEntry& e) {
			return e.filePath == WorkstationPaths::normalizePath(vst3Path);
		}));
	}
};

QTEST_GUILESS_MAIN(WorkstationPathsTest)
#include "WorkstationPathsTest.moc"
