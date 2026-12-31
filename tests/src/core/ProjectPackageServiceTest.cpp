/*
 * ProjectPackageServiceTest.cpp - unit tests for single-file portable .mxmp
 *                                 project package export, inspect, and import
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

#include <cstdint>

#include <QDir>
#include <QDomDocument>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QTest>

#include "ArchiveUtil.h"
#include "ProjectAssetService.h"
#include "ProjectHistoryService.h"
#include "ProjectPackageService.h"
#include "ProjectSchema.h"
#include "ProjectStoragePaths.h"
#include "ProjectWorkingState.h"

namespace
{

void writeBytes(const QString& path, const QByteArray& content)
{
	QDir().mkpath(QFileInfo(path).absolutePath());
	QFile f(path);
	QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
	QCOMPARE(f.write(content), static_cast<qint64>(content.size()));
	f.close();
}

QByteArray readBytes(const QString& path)
{
	QFile f(path);
	if (!f.open(QIODevice::ReadOnly))
	{
		return {};
	}
	return f.readAll();
}

QByteArray makeSampleProjectXml(int bpm, const QString& samplePath)
{
	const QString xml = QStringLiteral(
		"<?xml version=\"1.0\"?>\n"
		"<lmms-project version=\"%1\" type=\"song\" creator=\"MXM\" creatorversion=\"1.0\">\n"
		"  <head bpm=\"%2\" timesig_numerator=\"4\" timesig_denominator=\"4\" mastervol=\"100\" masterpitch=\"0\"/>\n"
		"  <song>\n"
		"    <trackcontainer type=\"song\">\n"
		"      <track type=\"2\" name=\"Vocals\">\n"
		"        <sampletrack/>\n"
		"        <sampleclip pos=\"0\" len=\"192\" src=\"%3\"/>\n"
		"      </track>\n"
		"    </trackcontainer>\n"
		"    <mixer/>\n"
		"  </song>\n"
		"</lmms-project>\n")
		.arg(mxm::ProjectSchema::formatVersion())
		.arg(bpm)
		.arg(samplePath.toHtmlEscaped());
	return xml.toUtf8();
}

void appendLe16(QByteArray& out, std::uint16_t value)
{
	out.append(static_cast<char>(value & 0xFFU));
	out.append(static_cast<char>((value >> 8) & 0xFFU));
}

void appendLe32(QByteArray& out, std::uint32_t value)
{
	out.append(static_cast<char>(value & 0xFFU));
	out.append(static_cast<char>((value >> 8) & 0xFFU));
	out.append(static_cast<char>((value >> 16) & 0xFFU));
	out.append(static_cast<char>((value >> 24) & 0xFFU));
}

// Builds a minimal valid STORED ZIP archive containing a single entry.
QByteArray makeSingleEntryStoredZip(const QByteArray& entryName, const QByteArray& payload)
{
	QByteArray zip;
	// Local file header (30 bytes)
	appendLe32(zip, 0x04034b50U);
	appendLe16(zip, 20U);
	appendLe16(zip, 0x0800U);
	appendLe16(zip, 0U); // STORED
	appendLe16(zip, 0U);
	appendLe16(zip, 0x0021U);
	appendLe32(zip, 0U); // CRC ignored because path traversal check fails before reading data
	appendLe32(zip, static_cast<std::uint32_t>(payload.size()));
	appendLe32(zip, static_cast<std::uint32_t>(payload.size()));
	appendLe16(zip, static_cast<std::uint16_t>(entryName.size()));
	appendLe16(zip, 0U);
	zip.append(entryName);
	zip.append(payload);

	const auto cdOffset = static_cast<std::uint32_t>(zip.size());
	// Central directory header (46 bytes)
	QByteArray cd;
	appendLe32(cd, 0x02014b50U);
	appendLe16(cd, 20U);
	appendLe16(cd, 20U);
	appendLe16(cd, 0x0800U);
	appendLe16(cd, 0U); // STORED
	appendLe16(cd, 0U);
	appendLe16(cd, 0x0021U);
	appendLe32(cd, 0U);
	appendLe32(cd, static_cast<std::uint32_t>(payload.size()));
	appendLe32(cd, static_cast<std::uint32_t>(payload.size()));
	appendLe16(cd, static_cast<std::uint16_t>(entryName.size()));
	appendLe16(cd, 0U);
	appendLe16(cd, 0U);
	appendLe16(cd, 0U);
	appendLe16(cd, 0U);
	appendLe32(cd, 0U);
	appendLe32(cd, 0U);
	cd.append(entryName);
	zip.append(cd);

	// End of central directory (22 bytes)
	appendLe32(zip, 0x06054b50U);
	appendLe16(zip, 0U);
	appendLe16(zip, 0U);
	appendLe16(zip, 1U);
	appendLe16(zip, 1U);
	appendLe32(zip, static_cast<std::uint32_t>(cd.size()));
	appendLe32(zip, cdOffset);
	appendLe16(zip, 0U);
	return zip;
}

} // namespace

class ProjectPackageServiceTest : public QObject
{
	Q_OBJECT

	QTemporaryDir m_appDataRoot;

private slots:
	void initTestCase()
	{
		QVERIFY(m_appDataRoot.isValid());
		mxm::ProjectStoragePaths::setDataRootOverride(m_appDataRoot.path());
	}

	void cleanupTestCase()
	{
		mxm::ProjectStoragePaths::setDataRootOverride({});
	}

	void exportInspectAndImportSelfContainedPackageWithHistory()
	{
		QTemporaryDir sourceRoot;
		QTemporaryDir samplesRoot;
		QTemporaryDir packageRoot;
		QTemporaryDir importRoot;
		QVERIFY(sourceRoot.isValid());
		QVERIFY(samplesRoot.isValid());
		QVERIFY(packageRoot.isValid());
		QVERIFY(importRoot.isValid());

		const QString samplePath = samplesRoot.filePath(QStringLiteral("vocal-take.wav"));
		writeBytes(samplePath, QByteArray("RIFFfakewavdata0123456789"));

		const QString projectPath = sourceRoot.filePath(QStringLiteral("portable-song.mmp"));
		const QByteArray v1Xml = makeSampleProjectXml(120, samplePath);
		writeBytes(projectPath, v1Xml);

		QByteArray finalXml;
		{
			mxm::ProjectWorkingState ws;
			const QString storePath = mxm::ProjectWorkingState::storePathForProject(projectPath, sourceRoot.path());
			QString err;
			QVERIFY2(ws.open(storePath, projectPath, &err), qPrintable(err));
			QVERIFY(ws.setSavedBaseline(v1Xml, projectPath, 1000));

			mxm::ProjectHistoryService history;
			QVERIFY2(history.ensureInitialized(projectPath, v1Xml, &ws, &err), qPrintable(err));

			const QByteArray save1Xml = makeSampleProjectXml(124, samplePath);
			QVERIFY(history.recordSave(save1Xml, ws, sourceRoot.path(), QStringLiteral("Adjusted tempo")).success);

			QVERIFY(ws.waitForSequence(ws.enqueueStateUpdate(makeSampleProjectXml(128, samplePath))));
			QVERIFY(history.createVersion(QStringLiteral("Final Mix"), QStringLiteral("Ready for export"), ws, sourceRoot.path()).success);

			const auto altVar = history.createVariation(QStringLiteral("Acoustic Edit"), ws, sourceRoot.path());
			QVERIFY2(altVar.success, qPrintable(altVar.userErrorMessage));
			finalXml = makeSampleProjectXml(108, samplePath);
			QVERIFY(history.recordSave(finalXml, ws, sourceRoot.path(), QStringLiteral("Acoustic tempo")).success);

			ws.close();
		}

		const QString packagePath = packageRoot.filePath(QStringLiteral("portable-song.mxmp"));
		QVERIFY(mxm::ProjectPackageService::isPackageFile(packagePath));

		mxm::PackageExportOptions opts;
		opts.includeHistory = true;
		opts.includeNestedResources = true;
		const auto exported = mxm::ProjectPackageService::exportPackage(projectPath, finalXml, packagePath, opts);
		QVERIFY2(exported.success, qPrintable(exported.userErrorMessage));
		QVERIFY(QFileInfo::exists(exported.packagePath));
		QVERIFY(exported.historyIncluded);
		QCOMPARE(exported.missingAssetCount, 0);
		QVERIFY(exported.assetCount >= 1);

		// Working project directory must NOT have a duplicated resources/ folder.
		QVERIFY(!QDir(sourceRoot.filePath(QStringLiteral("resources"))).exists());

		// Simulate moving the single .mxmp file to another workstation by deleting all originals.
		QVERIFY(QDir(samplesRoot.path()).removeRecursively());
		QVERIFY(QDir(sourceRoot.path()).removeRecursively());
		QVERIFY(!QFileInfo::exists(samplePath));
		QVERIFY(!QFileInfo::exists(projectPath));

		// Inspect without extracting.
		const auto inspected = mxm::ProjectPackageService::inspectPackage(packagePath);
		QVERIFY2(inspected.success, qPrintable(inspected.userErrorMessage));
		QCOMPARE(inspected.projectName, QStringLiteral("portable-song"));
		QCOMPARE(inspected.formatVersion, mxm::ProjectSchema::formatVersion());
		QVERIFY(inspected.includesHistory);
		QCOMPARE(inspected.missingAssetCount, 0);
		QVERIFY(inspected.entryPaths.contains(QStringLiteral("project.mmp")));
		QVERIFY(inspected.entryPaths.contains(QStringLiteral("package-manifest.json")));

		// Import into a completely fresh directory.
		const QString destDir = importRoot.filePath(QStringLiteral("restored-song"));
		const auto imported = mxm::ProjectPackageService::importPackage(packagePath, destDir);
		QVERIFY2(imported.success, qPrintable(imported.userErrorMessage));
		QVERIFY(imported.historyRestored);
		QVERIFY(QFileInfo::exists(imported.extractedProjectFilePath));

		// Extracted project must validate against ProjectSchema.
		QDomDocument doc;
		const QByteArray extractedBytes = readBytes(imported.extractedProjectFilePath);
		QVERIFY(doc.setContent(extractedBytes));
		const auto validation = mxm::ProjectSchema::validate(doc);
		QVERIFY(validation.valid());

		// All assets must resolve cleanly inside the imported folder.
		const mxm::AssetManifest manifest = mxm::ProjectAssetService::discoverAssets(doc, imported.extractedDirectory);
		QVERIFY(manifest.isPortable());
		QCOMPARE(manifest.missingCount(), 0);

		// Project History must open cleanly with all versions and variations restored.
		mxm::ProjectHistoryService restoredHistory;
		QString openErr;
		QVERIFY2(restoredHistory.openHistory(imported.extractedProjectFilePath, &openErr), qPrintable(openErr));
		const auto variations = restoredHistory.listVariations();
		QCOMPARE(static_cast<int>(variations.size()), 2);

		const auto mainVersions = restoredHistory.listVersions(QStringLiteral("Main"));
		QCOMPARE(static_cast<int>(mainVersions.size()), 3);
		QCOMPARE(restoredHistory.currentVersionNumber(QStringLiteral("Main")), 3);

		const auto altVersions = restoredHistory.listVersions(QStringLiteral("Acoustic Edit"));
		QVERIFY(altVersions.size() >= 1);
	}

	void failedImportPreservesExistingDestinationAndHistoryFiles()
	{
		QTemporaryDir tmp;
		QVERIFY(tmp.isValid());

		const QString destDir = tmp.filePath(QStringLiteral("existing-destination"));
		const QString projectPath = QDir(destDir).filePath(QStringLiteral("project.mmp"));
		const QByteArray originalProjectBytes = QByteArray("ORIGINAL PROJECT BYTES");
		const QByteArray originalResourceBytes = QByteArray("ORIGINAL RESOURCE BYTES");
		writeBytes(projectPath, originalProjectBytes);
		const QString existingResourcePath = QDir(destDir).filePath(QStringLiteral("resources/a-existing.wav"));
		writeBytes(existingResourcePath, originalResourceBytes);

		mxm::ProjectStorageLocation storageLoc;
		{
			QString storageErr;
			storageLoc = mxm::ProjectStoragePaths::resolveForProject(projectPath, {}, &storageErr);
			QVERIFY2(storageLoc.isValid(), qPrintable(storageErr));
		}
		const QByteArray originalHistoryBytes = QByteArray("ORIGINAL HISTORY BYTES");
		const QString existingHistoryPath = QDir(storageLoc.historyDir).filePath(QStringLiteral("a-existing"));
		writeBytes(existingHistoryPath, originalHistoryBytes);
		const QByteArray originalRegistryBytes = readBytes(mxm::ProjectStoragePaths::registryFilePath());
		const QByteArray originalIdentityBytes = readBytes(storageLoc.identityFile);

		const QString packagePath = tmp.filePath(QStringLiteral("failing-later.mxmp"));
		const std::vector<mxm::ZipWriteEntry> entries = {
			{ QStringLiteral("project.mmp"), makeSampleProjectXml(140, QStringLiteral("resources/a-existing.wav")) },
			{ QStringLiteral("package-manifest.json"), QByteArray("{\"format\":\"mxm-package\",\"projectName\":\"project\",\"assetCount\":3}") },
			{ QStringLiteral("resources/a-existing.wav"), QByteArray("PACKAGE RESOURCE BYTES") },
			{ QStringLiteral("resources/b-new.wav"), QByteArray("NEW RESOURCE BYTES") },
			{ QStringLiteral("resources/c-newdir/added.wav"), QByteArray("NEW NESTED RESOURCE BYTES") },
			{ QStringLiteral("history/a-existing"), QByteArray("PACKAGE HISTORY BYTES") },
			{ QStringLiteral("history/a-existing/child"), QByteArray("BLOCKED HISTORY BYTES") },
		};
		QString zipErr;
		QVERIFY2(mxm::ArchiveUtil::writeZipAtomically(packagePath, entries, &zipErr), qPrintable(zipErr));

		const auto imported = mxm::ProjectPackageService::importPackage(packagePath, destDir);
		QVERIFY(!imported.success);
		QVERIFY(!imported.userErrorMessage.isEmpty());

		QCOMPARE(readBytes(projectPath), originalProjectBytes);
		QCOMPARE(readBytes(existingResourcePath), originalResourceBytes);
		QVERIFY(!QFileInfo::exists(QDir(destDir).filePath(QStringLiteral("resources/b-new.wav"))));
		QVERIFY(!QFileInfo::exists(QDir(destDir).filePath(QStringLiteral("resources/c-newdir"))));
		const QStringList destEntries = QDir(destDir).entryList(
			QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System,
			QDir::Name);
		QCOMPARE(destEntries, QStringList({ QStringLiteral("project.mmp"), QStringLiteral("resources") }));
		const QStringList resourceEntries = QDir(QDir(destDir).filePath(QStringLiteral("resources"))).entryList(
			QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System,
			QDir::Name);
		QCOMPARE(resourceEntries, QStringList({ QStringLiteral("a-existing.wav") }));

		QCOMPARE(readBytes(existingHistoryPath), originalHistoryBytes);
		QVERIFY(!QFileInfo::exists(QDir(storageLoc.historyDir).filePath(QStringLiteral("a-existing/child"))));
		QCOMPARE(readBytes(mxm::ProjectStoragePaths::registryFilePath()), originalRegistryBytes);
		QCOMPARE(readBytes(storageLoc.identityFile), originalIdentityBytes);
	}

	void rollbackRestoresActualHistoryPathsOnRegistryIdentityMismatch()
	{
		QTemporaryDir tmp;
		QVERIFY(tmp.isValid());

		const QString destDir = tmp.filePath(QStringLiteral("mismatch-destination"));
		const QString projectPath = QDir(destDir).filePath(QStringLiteral("project.mmp"));
		const QByteArray originalProjectBytes = QByteArray("ORIGINAL PROJECT BYTES");
		writeBytes(projectPath, originalProjectBytes);

		const QString decoyProjectPath = tmp.filePath(QStringLiteral("other-project/decoy.mmp"));
		writeBytes(decoyProjectPath, makeSampleProjectXml(120, QStringLiteral("resources/none.wav")));
		QString decoyErr;
		const mxm::ProjectStorageLocation decoyLoc =
			mxm::ProjectStoragePaths::resolveForProject(decoyProjectPath, {}, &decoyErr);
		QVERIFY2(decoyLoc.isValid(), qPrintable(decoyErr));
		const QByteArray decoyIdentityBytes = readBytes(decoyLoc.identityFile);
		QVERIFY(!decoyIdentityBytes.isEmpty());

		// Point this project's registry key at the decoy directory whose
		// project-identity.json belongs to a different project key.
		const QString registryPath = mxm::ProjectStoragePaths::registryFilePath();
		QJsonDocument regDoc = QJsonDocument::fromJson(readBytes(registryPath));
		QVERIFY(regDoc.isObject());
		QJsonObject regRoot = regDoc.object();
		QJsonObject regEntries = regRoot.value(QStringLiteral("entries")).toObject();
		const QString targetKey = mxm::ProjectStoragePaths::normalizeProjectPathKey(projectPath);
		QJsonObject mismatchEntry;
		mismatchEntry.insert(QStringLiteral("directoryName"), decoyLoc.directoryName);
		mismatchEntry.insert(QStringLiteral("canonicalPath"), projectPath);
		mismatchEntry.insert(QStringLiteral("displayName"), QStringLiteral("project"));
		mismatchEntry.insert(QStringLiteral("createdAtMs"), 1);
		mismatchEntry.insert(QStringLiteral("updatedAtMs"), 1);
		regEntries.insert(targetKey, mismatchEntry);
		regRoot.insert(QStringLiteral("entries"), regEntries);
		writeBytes(registryPath, QJsonDocument(regRoot).toJson(QJsonDocument::Indented));
		const QByteArray originalRegistryBytes = readBytes(registryPath);

		// Preview must match actual resolution (a fresh allocated directory),
		// not the stale decoy directory named by the registry entry.
		const mxm::ProjectStorageLocation preview =
			mxm::ProjectStoragePaths::resolveReadOnlyLookup(projectPath);
		QVERIFY(preview.isValid());
		QCOMPARE(preview.normalizedKey, targetKey);
		QVERIFY(preview.projectDir != decoyLoc.projectDir);
		QVERIFY(!QFileInfo::exists(preview.projectDir));

		const QString packagePath = tmp.filePath(QStringLiteral("mismatch.mxmp"));
		const std::vector<mxm::ZipWriteEntry> entries = {
			{ QStringLiteral("project.mmp"), makeSampleProjectXml(140, QStringLiteral("project.mmp")) },
			{ QStringLiteral("package-manifest.json"), QByteArray("{\"format\":\"mxm-package\",\"projectName\":\"project\"}") },
			{ QStringLiteral("history/a-existing"), QByteArray("PACKAGE HISTORY BYTES") },
			{ QStringLiteral("history/a-existing/child"), QByteArray("BLOCKED HISTORY BYTES") },
		};
		QString zipErr;
		QVERIFY2(mxm::ArchiveUtil::writeZipAtomically(packagePath, entries, &zipErr), qPrintable(zipErr));

		const auto imported = mxm::ProjectPackageService::importPackage(packagePath, destDir);
		QVERIFY(!imported.success);
		QVERIFY(!imported.userErrorMessage.isEmpty());
		QCOMPARE(readBytes(projectPath), originalProjectBytes);
		QCOMPARE(readBytes(registryPath), originalRegistryBytes);
		QCOMPARE(readBytes(decoyLoc.identityFile), decoyIdentityBytes);
		QVERIFY(QFileInfo::exists(decoyLoc.projectDir));
		QVERIFY(!QFileInfo::exists(preview.projectDir));
		QVERIFY(!QFileInfo::exists(preview.identityFile));
		QVERIFY(!QFileInfo::exists(preview.historyDir));
	}

	void rejectsPathTraversalInMaliciousArchive()
	{
		QTemporaryDir tmp;
		QVERIFY(tmp.isValid());

		const QString evilPackage = tmp.filePath(QStringLiteral("evil.mxmp"));
		writeBytes(evilPackage, makeSingleEntryStoredZip(QByteArray("../escape.txt"), QByteArray("boom")));

		const QString destDir = tmp.filePath(QStringLiteral("extract-here"));
		const auto imported = mxm::ProjectPackageService::importPackage(evilPackage, destDir);
		QVERIFY(!imported.success);
		QVERIFY(!imported.userErrorMessage.isEmpty());
		QVERIFY2(!mxm::ProjectHistoryService::containsForbiddenVcsTerms(imported.userErrorMessage),
			qPrintable(imported.userErrorMessage));
		QVERIFY(!QFileInfo::exists(tmp.filePath(QStringLiteral("escape.txt"))));
	}

	void rejectsPackageWithInvalidManifestFormat()
	{
		QTemporaryDir tmp;
		QVERIFY(tmp.isValid());

		const QString badFormatPkg = tmp.filePath(QStringLiteral("wrong-format.mxmp"));
		const std::vector<mxm::ZipWriteEntry> entries = {
			{ QStringLiteral("project.mmp"), makeSampleProjectXml(120, QStringLiteral("resources/kick.wav")) },
			{ QStringLiteral("package-manifest.json"), QByteArray("{\"format\":\"other-app\",\"projectName\":\"spoof\"}") },
		};
		QVERIFY(mxm::ArchiveUtil::writeZipAtomically(badFormatPkg, entries));

		const QString destDir = tmp.filePath(QStringLiteral("extract-bad-format"));
		const auto imported = mxm::ProjectPackageService::importPackage(badFormatPkg, destDir);
		QVERIFY(!imported.success);
		QVERIFY(!imported.userErrorMessage.isEmpty());
		QVERIFY(!QDir(destDir).exists());
	}
};

QTEST_GUILESS_MAIN(ProjectPackageServiceTest)
#include "ProjectPackageServiceTest.moc"
