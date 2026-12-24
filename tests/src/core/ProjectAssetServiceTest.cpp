/*
 * ProjectAssetServiceTest.cpp - unit tests for ProjectAssetService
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
#include <QDomDocument>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QtTest>

#include "DataFile.h"
#include "ProjectAssetService.h"
#include "ProjectSchema.h"
#include "WorkstationPaths.h"

namespace mxm
{

namespace
{

bool writeDummyFile(const QString& path, const QByteArray& content)
{
	const QFileInfo fi(path);
	if (!QDir().mkpath(fi.absolutePath()))
	{
		return false;
	}
	QFile f(path);
	if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate))
	{
		return false;
	}
	return f.write(content) == content.size();
}

QByteArray readAllBytes(const QString& path)
{
	QFile f(path);
	if (!f.open(QIODevice::ReadOnly))
	{
		return {};
	}
	return f.readAll();
}

const AssetEntry* findEntryByElementAndAttr(
	const AssetManifest& manifest,
	const QString& elementName,
	const QString& attributeName = {})
{
	for (const AssetEntry& entry : manifest.entries)
	{
		if (entry.elementName == elementName && entry.attributeName == attributeName)
		{
			return &entry;
		}
	}
	return nullptr;
}

} // namespace

class ProjectAssetServiceTest : public QObject
{
	Q_OBJECT

private slots:
	void discoverAssetsCoversAllKinds()
	{
		QTemporaryDir dir;
		QVERIFY(dir.isValid());

		const QString projectDir = dir.path();
		const QString samplePath = QDir(projectDir).absoluteFilePath(QStringLiteral("kick.wav"));
		const QString afpPath = QDir(projectDir).absoluteFilePath(QStringLiteral("snare.wav"));
		const QString slicerPath = QDir(projectDir).absoluteFilePath(QStringLiteral("loop.wav"));
		const QString sf2Path = QDir(projectDir).absoluteFilePath(QStringLiteral("piano.sf2"));
		const QString wavePath = QDir(projectDir).absoluteFilePath(QStringLiteral("wave.wav"));
		const QString envWavePath = QDir(projectDir).absoluteFilePath(QStringLiteral("env.wav"));
		const QString missingPath = QDir(projectDir).absoluteFilePath(QStringLiteral("does_not_exist.wav"));

		QVERIFY(writeDummyFile(samplePath, QByteArrayLiteral("kick-audio")));
		QVERIFY(writeDummyFile(afpPath, QByteArrayLiteral("snare-audio")));
		QVERIFY(writeDummyFile(slicerPath, QByteArrayLiteral("loop-audio")));
		QVERIFY(writeDummyFile(sf2Path, QByteArrayLiteral("sf2-bank")));
		QVERIFY(writeDummyFile(wavePath, QByteArrayLiteral("triple-osc-wave")));
		QVERIFY(writeDummyFile(envWavePath, QByteArrayLiteral("env-lfo-wave")));

		const QString xml = QStringLiteral(
			"<lmms-project version=\"%1\" type=\"song\">"
			"  <head bpm=\"120\" timesig_numerator=\"4\" timesig_denominator=\"4\" mastervol=\"100\" masterpitch=\"0\"/>"
			"  <song>"
			"    <trackcontainer type=\"song\">"
			"      <sampleclip src=\"%2\"/>"
			"      <sampleclip src=\"\" data=\"YWJjZGVm\"/>"
			"      <sampleclip src=\"%3\"/>"
			"      <sampleclip src=\"local:../escape.wav\"/>"
			"      <audiofileprocessor src=\"%4\"/>"
			"      <slicert src=\"%5\"/>"
			"      <sf2player src=\"%6\"/>"
			"      <tripleoscillator userwavefile0=\"%7\"/>"
			"      <elvol userwavefile=\"%8\"/>"
			"      <vst3instrument plugin=\"SomeSynth\"/>"
			"      <lv2controls uri=\"https://example.org/plugin\"/>"
			"    </trackcontainer>"
			"  </song>"
			"</lmms-project>")
			.arg(ProjectSchema::formatVersion())
			.arg(samplePath, missingPath, afpPath, slicerPath, sf2Path, wavePath, envWavePath);

		QDomDocument doc;
		QVERIFY(doc.setContent(xml));

		const AssetManifest manifest = ProjectAssetService::discoverAssets(doc, projectDir);
		QVERIFY(!manifest.isPortable());
		QCOMPARE(manifest.missingCount(), 1);
		QCOMPARE(manifest.unsafeCount(), 1);
		QCOMPARE(manifest.opaquePluginCount(), 2);

		const AssetEntry* embedded = findEntryByElementAndAttr(
			manifest, QStringLiteral("sampleclip"), QStringLiteral("data"));
		QVERIFY(embedded != nullptr);
		QCOMPARE(embedded->status, AssetStatus::Embedded);
		QCOMPARE(embedded->category, AssetCategory::Recording);
		QCOMPARE(embedded->fileSizeBytes, qint64(6));

		const AssetEntry* afp = findEntryByElementAndAttr(
			manifest, QStringLiteral("audiofileprocessor"), QStringLiteral("src"));
		QVERIFY(afp != nullptr);
		QCOMPARE(afp->status, AssetStatus::Resolved);
		QCOMPARE(afp->category, AssetCategory::AudioSample);
		QVERIFY(!afp->sha256Hex.isEmpty());

		const AssetEntry* slicer = findEntryByElementAndAttr(
			manifest, QStringLiteral("slicert"), QStringLiteral("src"));
		QVERIFY(slicer != nullptr);
		QCOMPARE(slicer->status, AssetStatus::Resolved);
		QCOMPARE(slicer->category, AssetCategory::AudioSample);

		const AssetEntry* sf2 = findEntryByElementAndAttr(
			manifest, QStringLiteral("sf2player"), QStringLiteral("src"));
		QVERIFY(sf2 != nullptr);
		QCOMPARE(sf2->status, AssetStatus::Resolved);
		QCOMPARE(sf2->category, AssetCategory::SoundFont);

		const AssetEntry* triple = findEntryByElementAndAttr(
			manifest, QStringLiteral("tripleoscillator"), QStringLiteral("userwavefile0"));
		QVERIFY(triple != nullptr);
		QCOMPARE(triple->status, AssetStatus::Resolved);
		QCOMPARE(triple->category, AssetCategory::InstrumentResource);

		const AssetEntry* elvol = findEntryByElementAndAttr(
			manifest, QStringLiteral("elvol"), QStringLiteral("userwavefile"));
		QVERIFY(elvol != nullptr);
		QCOMPARE(elvol->status, AssetStatus::Resolved);
		QCOMPARE(elvol->category, AssetCategory::InstrumentResource);

		const AssetEntry* vst3 = findEntryByElementAndAttr(manifest, QStringLiteral("vst3instrument"));
		QVERIFY(vst3 != nullptr);
		QCOMPARE(vst3->status, AssetStatus::ExternalPluginOpaque);
		QCOMPARE(vst3->category, AssetCategory::PluginOpaque);

		const AssetEntry* lv2 = findEntryByElementAndAttr(manifest, QStringLiteral("lv2controls"));
		QVERIFY(lv2 != nullptr);
		QCOMPARE(lv2->status, AssetStatus::ExternalPluginOpaque);
		QCOMPARE(lv2->category, AssetCategory::PluginOpaque);

		QVERIFY(!ProjectAssetService::isSafeLocalReference(QStringLiteral("local:../escape.wav"), projectDir));
		QVERIFY(ProjectAssetService::isSafeLocalReference(QStringLiteral("local:resources/kick.wav"), projectDir));
	}

	void manifestJsonRoundTrip()
	{
		AssetManifest manifest;
		manifest.projectFilePath = QStringLiteral("/projects/demo.mmp");
		manifest.schemaVersion = ProjectSchema::schemaVersion();
		manifest.formatVersion = ProjectSchema::formatVersion();

		AssetEntry e1;
		e1.id = QStringLiteral("/lmms-project/song[0]/sampleclip[0]/@src");
		e1.elementName = QStringLiteral("sampleclip");
		e1.attributeName = QStringLiteral("src");
		e1.xmlPath = QStringLiteral("/lmms-project/song[0]/sampleclip[0]");
		e1.rawReference = QStringLiteral("local:resources/kick.wav");
		e1.resolvedAbsolutePath = QStringLiteral("/projects/resources/kick.wav");
		e1.portableRelativePath = QStringLiteral("resources/kick.wav");
		e1.status = AssetStatus::Resolved;
		e1.category = AssetCategory::AudioSample;
		e1.fileSizeBytes = 1024;
		e1.sha256Hex = QStringLiteral("deadbeef");
		e1.detail = QStringLiteral("Portable local asset.");
		manifest.entries.push_back(e1);

		const QByteArray json1 = manifest.toJson();
		const QByteArray json2 = manifest.toJson();
		QCOMPARE(json1, json2);
		QVERIFY(json1.endsWith('\n'));

		const std::optional<AssetManifest> decoded = AssetManifest::fromJson(json1);
		QVERIFY(decoded.has_value());
		QCOMPARE(decoded->projectFilePath, manifest.projectFilePath);
		QCOMPARE(decoded->schemaVersion, manifest.schemaVersion);
		QCOMPARE(decoded->formatVersion, manifest.formatVersion);
		QCOMPARE(decoded->entries.size(), std::size_t(1));
		QCOMPARE(decoded->entries[0].id, e1.id);
		QCOMPARE(decoded->entries[0].status, e1.status);
		QCOMPARE(decoded->entries[0].category, e1.category);
		QCOMPARE(decoded->entries[0].fileSizeBytes, e1.fileSizeBytes);
		QCOMPARE(decoded->entries[0].sha256Hex, e1.sha256Hex);
		QCOMPARE(decoded->isPortable(), manifest.isPortable());
	}

	void parseAndCollectNestedSfz()
	{
		QTemporaryDir srcDir;
		QTemporaryDir dstDir;
		QVERIFY(srcDir.isValid());
		QVERIFY(dstDir.isValid());

		const QString sfzPath = QDir(srcDir.path()).absoluteFilePath(QStringLiteral("kit.sfz"));
		const QString nestedKick = QDir(srcDir.path()).absoluteFilePath(QStringLiteral("samples/kick.wav"));
		QVERIFY(writeDummyFile(nestedKick, QByteArrayLiteral("nested-sfz-kick-data")));
		QVERIFY(writeDummyFile(sfzPath, QByteArrayLiteral(
			"<control>\n"
			"default_path=samples/\n"
			"<region>\n"
			"key=36 sample=kick.wav\n"
			"<region>\n"
			"sample=*sine\n")));

		const QStringList parsed = ProjectAssetService::parseSfzSampleReferences(sfzPath);
		QCOMPARE(parsed.size(), 1);
		QCOMPARE(QFileInfo(parsed.first()).canonicalFilePath(), QFileInfo(nestedKick).canonicalFilePath());

		DataFile dataFile(DataFile::Type::SongProject);
		QDomElement tc = dataFile.createElement(QStringLiteral("trackcontainer"));
		tc.setAttribute(QStringLiteral("type"), QStringLiteral("song"));
		QDomElement clip = dataFile.createElement(QStringLiteral("sampleclip"));
		clip.setAttribute(QStringLiteral("src"), sfzPath);
		tc.appendChild(clip);
		dataFile.content().appendChild(tc);

		const AssetManifest discovered = ProjectAssetService::discoverAssets(dataFile, srcDir.path());
		bool foundNested = false;
		for (const AssetEntry& entry : discovered.entries)
		{
			if (entry.category == AssetCategory::NestedResource && entry.status == AssetStatus::Resolved)
			{
				foundNested = true;
			}
		}
		QVERIFY(foundNested);

		const QString targetProject = QDir(dstDir.path()).absoluteFilePath(QStringLiteral("portable.mmp"));
		const AssetCollectionResult result = ProjectAssetService::collectProjectAssets(
			dataFile, QString(), targetProject);
		QVERIFY2(result.success, qPrintable(result.errorMessage));
		QCOMPARE(result.copiedCount, 2);
		QVERIFY(QFileInfo::exists(QDir(dstDir.path()).absoluteFilePath(QStringLiteral("resources/kit/kit.sfz"))));
		QVERIFY(QFileInfo::exists(QDir(dstDir.path()).absoluteFilePath(QStringLiteral("resources/kit/samples/kick.wav"))));
	}

	void transactionalCollectAndRewrite()
	{
		QTemporaryDir srcDir;
		QTemporaryDir dstDir;
		QVERIFY(srcDir.isValid());
		QVERIFY(dstDir.isValid());

		const QByteArray sampleBytes = QByteArrayLiteral("unique-kick-bytes-12345");
		const QString kickPath = QDir(srcDir.path()).absoluteFilePath(QStringLiteral("kick.wav"));
		const QString dupKickPath = QDir(srcDir.path()).absoluteFilePath(QStringLiteral("kick_copy.wav"));
		QVERIFY(writeDummyFile(kickPath, sampleBytes));
		QVERIFY(writeDummyFile(dupKickPath, sampleBytes));

		DataFile dataFile(DataFile::Type::SongProject);
		dataFile.head().setAttribute(QStringLiteral("bpm"), QStringLiteral("128"));
		dataFile.head().setAttribute(QStringLiteral("timesig_numerator"), QStringLiteral("4"));
		dataFile.head().setAttribute(QStringLiteral("timesig_denominator"), QStringLiteral("4"));
		dataFile.head().setAttribute(QStringLiteral("mastervol"), QStringLiteral("100"));
		dataFile.head().setAttribute(QStringLiteral("masterpitch"), QStringLiteral("0"));

		QDomElement tc = dataFile.createElement(QStringLiteral("trackcontainer"));
		tc.setAttribute(QStringLiteral("type"), QStringLiteral("song"));
		QDomElement afp = dataFile.createElement(QStringLiteral("audiofileprocessor"));
		afp.setAttribute(QStringLiteral("src"), kickPath);
		QDomElement clip = dataFile.createElement(QStringLiteral("sampleclip"));
		clip.setAttribute(QStringLiteral("src"), dupKickPath);
		tc.appendChild(afp);
		tc.appendChild(clip);
		dataFile.content().appendChild(tc);

		const QString targetProject = QDir(dstDir.path()).absoluteFilePath(QStringLiteral("collected.mmp"));
		const AssetCollectionResult result = ProjectAssetService::collectProjectAssets(
			dataFile, QString(), targetProject);
		QVERIFY2(result.success, qPrintable(result.errorMessage));
		QCOMPARE(result.copiedCount, 1);
		QCOMPARE(result.reusedCount, 1);
		QVERIFY(result.manifest.isPortable());
		QVERIFY(QFileInfo::exists(result.manifestOutputPath));

		// Originals preserved intact.
		QCOMPARE(readAllBytes(kickPath), sampleBytes);
		QCOMPARE(readAllBytes(dupKickPath), sampleBytes);

		// Rewritten project loads cleanly, validates against schema, and has no unsafe local plugins.
		DataFile loaded(targetProject);
		QVERIFY(!loaded.hasLocalPlugins());
		const SchemaValidationResult validation = ProjectSchema::validate(loaded);
		QVERIFY(validation.valid());

		const QDomElement loadedAfp = loaded.elementsByTagName(QStringLiteral("audiofileprocessor")).at(0).toElement();
		const QDomElement loadedClip = loaded.elementsByTagName(QStringLiteral("sampleclip")).at(0).toElement();
		QVERIFY(loadedAfp.attribute(QStringLiteral("src")).startsWith(QStringLiteral("local:resources/")));
		QVERIFY(loadedClip.attribute(QStringLiteral("src")).startsWith(QStringLiteral("local:resources/")));
		QCOMPARE(loadedAfp.attribute(QStringLiteral("src")), loadedClip.attribute(QStringLiteral("src")));

		const AssetManifest reloadedManifest = ProjectAssetService::discoverFromProjectFile(targetProject);
		QVERIFY(reloadedManifest.isPortable());
		QCOMPARE(reloadedManifest.externalCount(), 0);
		QCOMPARE(reloadedManifest.missingCount(), 0);
	}

	void retentionSetAcrossMultipleManifests()
	{
		QTemporaryDir dir;
		QVERIFY(dir.isValid());

		const QString savedOnly = QDir(dir.path()).absoluteFilePath(QStringLiteral("saved_only.wav"));
		const QString workingOnly = QDir(dir.path()).absoluteFilePath(QStringLiteral("working_only.wav"));
		const QString variationOnly = QDir(dir.path()).absoluteFilePath(QStringLiteral("variation_only.wav"));
		QVERIFY(writeDummyFile(savedOnly, QByteArrayLiteral("a")));
		QVERIFY(writeDummyFile(workingOnly, QByteArrayLiteral("b")));
		QVERIFY(writeDummyFile(variationOnly, QByteArrayLiteral("c")));

		auto makeManifest = [](const QString& path)
		{
			AssetManifest m;
			AssetEntry e;
			e.status = AssetStatus::Resolved;
			e.resolvedAbsolutePath = path;
			m.entries.push_back(e);
			return m;
		};

		const QSet<QString> retained = ProjectAssetService::computeRetainedAssets({
			makeManifest(savedOnly),
			makeManifest(workingOnly),
			makeManifest(variationOnly)
		});

		QCOMPARE(retained.size(), 3);
		QVERIFY(retained.contains(WorkstationPaths::canonicalDedupeKey(QFileInfo(savedOnly).canonicalFilePath())));
		QVERIFY(retained.contains(WorkstationPaths::canonicalDedupeKey(QFileInfo(workingOnly).canonicalFilePath())));
		QVERIFY(retained.contains(WorkstationPaths::canonicalDedupeKey(QFileInfo(variationOnly).canonicalFilePath())));
	}
};

} // namespace mxm

QTEST_GUILESS_MAIN(mxm::ProjectAssetServiceTest)
#include "ProjectAssetServiceTest.moc"
