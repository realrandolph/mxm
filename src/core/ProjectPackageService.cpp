/*
 * ProjectPackageService.cpp - headless single-file portable package (.mxmp)
 *                             export, inspection, and import service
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

#include "ProjectPackageService.h"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <vector>

#include <QCoreApplication>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QTemporaryDir>

#include "ArchiveUtil.h"
#include "DataFile.h"
#include "ProjectAssetService.h"
#include "ProjectHistoryService.h"
#include "ProjectSchema.h"
#include "ProjectStoragePaths.h"

namespace mxm
{

namespace
{

constexpr const char* kProjectEntryName = "project.mmp";
constexpr const char* kAssetManifestEntryName = "asset-manifest.json";
constexpr const char* kPackageManifestEntryName = "package-manifest.json";
constexpr const char* kResourcesPrefix = "resources/";
constexpr const char* kHistoryPrefix = "history/";
constexpr const char* kPackageFormatTag = "mxm-package";

QString sanitizeProjectBaseName(const QString& rawName)
{
	QString out;
	out.reserve(rawName.size());
	for (const QChar ch : rawName.trimmed())
	{
		if (ch == QLatin1Char('/') || ch == QLatin1Char('\\') || ch == QLatin1Char(':')
			|| ch == QLatin1Char('*') || ch == QLatin1Char('?') || ch == QLatin1Char('"')
			|| ch == QLatin1Char('<') || ch == QLatin1Char('>') || ch == QLatin1Char('|')
			|| ch.unicode() < 32U)
		{
			out.append(QLatin1Char('_'));
		}
		else
		{
			out.append(ch);
		}
	}
	out = out.trimmed();
	while (out.endsWith(QLatin1Char('.')))
	{
		out.chop(1);
	}
	if (out.isEmpty() || out == QStringLiteral(".") || out == QStringLiteral(".."))
	{
		return QStringLiteral("project");
	}
	return out;
}

bool shouldExcludeHistoryFile(const QString& fileName)
{
	const QString lower = fileName.toLower();
	if (lower.contains(QStringLiteral(".sqlite")))
	{
		return true;
	}
	if (lower.endsWith(QStringLiteral(".lock")))
	{
		return true;
	}
	return false;
}

QString resolveMxmVersionString()
{
	const QString appVer = QCoreApplication::applicationVersion().trimmed();
	if (!appVer.isEmpty())
	{
		return appVer;
	}
	return ProjectSchema::schemaVersion();
}

struct PendingPackageWrite
{
	QString relativePath;
	QString targetPath;
	const QByteArray* bytes = nullptr;
};

class PackageImportTransaction
{
public:
	bool captureFileState(const QString& path, QString* errorOut)
	{
		if (m_backedUpPaths.contains(path) || m_createdFiles.contains(path))
		{
			return true;
		}
		const QFileInfo info(path);
		if (info.isDir())
		{
			if (errorOut)
			{
				*errorOut = QStringLiteral("Cannot replace a folder while extracting the package: %1").arg(path);
			}
			return false;
		}
		if (!info.exists())
		{
			m_createdFiles.append(path);
			return true;
		}
		QByteArray originalBytes;
		if (!ArchiveUtil::readAllBytes(path, originalBytes, errorOut))
		{
			return false;
		}
		m_backups.push_back({path, std::move(originalBytes)});
		m_backedUpPaths.append(path);
		return true;
	}

	void recordMissingDirectories(const QString& directoryPath)
	{
		QString current = QDir::cleanPath(QFileInfo(directoryPath).absoluteFilePath());
		QStringList missing;
		while (!current.isEmpty() && !QFileInfo::exists(current))
		{
			missing.append(current);
			const QString parent = QFileInfo(current).absolutePath();
			if (parent == current)
			{
				break;
			}
			current = parent;
		}
		for (qsizetype i = missing.size() - 1; i >= 0; --i)
		{
			if (!m_createdDirs.contains(missing.at(i)))
			{
				m_createdDirs.append(missing.at(i));
			}
		}
	}

	bool writeFile(const QString& path, const QByteArray& bytes, QString* errorOut)
	{
		if (!captureFileState(path, errorOut))
		{
			return false;
		}
		recordMissingDirectories(QFileInfo(path).absolutePath());
		return ArchiveUtil::writeBytesAtomically(path, bytes, errorOut);
	}

	void rollback()
	{
		for (const Backup& backup : m_backups)
		{
			QString ignoredError;
			ArchiveUtil::writeBytesAtomically(backup.path, backup.bytes, &ignoredError);
		}
		for (const QString& path : m_createdFiles)
		{
			QFile::remove(path);
		}
		QStringList dirs = m_createdDirs;
		std::sort(dirs.begin(), dirs.end(), [](const QString& left, const QString& right) {
			return left.size() > right.size();
		});
		for (const QString& dir : dirs)
		{
			QDir().rmdir(dir);
		}
	}

private:
	struct Backup
	{
		QString path;
		QByteArray bytes;
	};

	std::vector<Backup> m_backups;
	QStringList m_backedUpPaths;
	QStringList m_createdFiles;
	QStringList m_createdDirs;
};

} // namespace

bool ProjectPackageService::isPackageFile(const QString& filePath)
{
	return filePath.trimmed().endsWith(QString::fromLatin1(kPackageExtension), Qt::CaseInsensitive);
}

PackageExportResult ProjectPackageService::exportPackage(
	const QString& sourceProjectPath,
	const QByteArray& projectXml,
	const QString& outputPackagePath,
	const PackageExportOptions& options)
{
	PackageExportResult result;
	if (outputPackagePath.trimmed().isEmpty())
	{
		result.userErrorMessage = QStringLiteral("Please choose a destination file for the project package.");
		return result;
	}

	QString finalPackagePath = outputPackagePath.trimmed();
	if (!isPackageFile(finalPackagePath))
	{
		finalPackagePath += QString::fromLatin1(kPackageExtension);
	}

	QByteArray xmlToPack = projectXml;
	if (xmlToPack.isEmpty() && !sourceProjectPath.isEmpty())
	{
		ArchiveUtil::readAllBytes(sourceProjectPath, xmlToPack);
	}
	if (xmlToPack.isEmpty())
	{
		result.userErrorMessage = QStringLiteral("Could not read project data to create the package.");
		return result;
	}

	QString projectName;
	if (!sourceProjectPath.isEmpty())
	{
		projectName = QFileInfo(sourceProjectPath).completeBaseName();
	}
	if (projectName.isEmpty())
	{
		projectName = QFileInfo(finalPackagePath).completeBaseName();
	}
	projectName = sanitizeProjectBaseName(projectName);

	QTemporaryDir stagingDir;
	if (!stagingDir.isValid())
	{
		result.userErrorMessage = QStringLiteral("Could not create a temporary staging folder for packaging.");
		return result;
	}

	DataFile dataFile(xmlToPack);
	if (dataFile.documentElement().isNull())
	{
		result.userErrorMessage = QStringLiteral("The project data could not be parsed for packaging.");
		return result;
	}

	const QString stagedProjectPath = QDir(stagingDir.path()).filePath(QString::fromLatin1(kProjectEntryName));
	AssetCollectionOptions collectOpts;
	collectOpts.resourcesSubdir = QStringLiteral("resources");
	collectOpts.rewriteXmlReferences = true;
	collectOpts.overwriteExisting = true;
	collectOpts.includeNestedResources = options.includeNestedResources;
	collectOpts.writeManifestFile = true;

	const AssetCollectionResult collected = ProjectAssetService::collectProjectAssets(
		dataFile,
		sourceProjectPath,
		stagedProjectPath,
		collectOpts);
	if (!collected.success)
	{
		result.userErrorMessage = collected.errorMessage.isEmpty()
			? QStringLiteral("Could not collect project resources for packaging.")
			: collected.errorMessage;
		return result;
	}

	result.warnings = collected.warnings;
	result.assetCount = static_cast<int>(collected.manifest.entries.size());
	result.missingAssetCount = collected.missingCount;
	result.opaquePluginCount = collected.opaqueSkippedCount;

	std::vector<ZipWriteEntry> zipEntries;

	QByteArray collectedProjectXml;
	if (!ArchiveUtil::readAllBytes(collected.projectOutputPath, collectedProjectXml))
	{
		result.userErrorMessage = QStringLiteral("Could not read staged project data for packaging.");
		return result;
	}
	zipEntries.push_back({QString::fromLatin1(kProjectEntryName), std::move(collectedProjectXml)});
	zipEntries.push_back({QString::fromLatin1(kAssetManifestEntryName), collected.manifest.toJson()});

	// Pack all collected resources from staging directory.
	const QDir resourcesDir(QDir(stagingDir.path()).filePath(QStringLiteral("resources")));
	if (resourcesDir.exists())
	{
		QDirIterator it(resourcesDir.path(),
			QDir::Files | QDir::NoDotAndDotDot,
			QDirIterator::Subdirectories);
		while (it.hasNext())
		{
			const QString absPath = it.next();
			QString relPath = resourcesDir.relativeFilePath(absPath);
			relPath.replace(QLatin1Char('\\'), QLatin1Char('/'));
			QByteArray bytes;
			if (!ArchiveUtil::readAllBytes(absPath, bytes))
			{
				result.userErrorMessage = QStringLiteral("Could not read a collected resource while building the package.");
				return result;
			}
			zipEntries.push_back({QString::fromLatin1(kResourcesPrefix) + relPath, std::move(bytes)});
		}
	}

	// Optionally pack Project History store (excluding *.sqlite* and *.lock).
	bool historyIncluded = false;
	if (options.includeHistory && !sourceProjectPath.isEmpty())
	{
		const QString historyPath = ProjectHistoryService::repositoryPathForProject(sourceProjectPath);
		const QDir historyDir(historyPath);
		if (historyDir.exists())
		{
			QDirIterator it(historyDir.path(),
				QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot,
				QDirIterator::Subdirectories);
			while (it.hasNext())
			{
				const QString absPath = it.next();
				const QFileInfo fi(absPath);
				if (shouldExcludeHistoryFile(fi.fileName()))
				{
					continue;
				}
				QString relPath = historyDir.relativeFilePath(absPath);
				relPath.replace(QLatin1Char('\\'), QLatin1Char('/'));
				if (!ArchiveUtil::isSafeRelativeArchivePath(relPath))
				{
					continue;
				}
				QByteArray bytes;
				if (!ArchiveUtil::readAllBytes(absPath, bytes))
				{
					result.warnings.append(QStringLiteral("Skipped unreadable history file during packaging."));
					continue;
				}
				zipEntries.push_back({QString::fromLatin1(kHistoryPrefix) + relPath, std::move(bytes)});
				historyIncluded = true;
			}
		}
	}

	QJsonObject manifestObj;
	manifestObj.insert(QStringLiteral("format"), QString::fromLatin1(kPackageFormatTag));
	manifestObj.insert(QStringLiteral("formatVersion"), static_cast<qint64>(ProjectSchema::formatVersion()));
	manifestObj.insert(QStringLiteral("mxmVersion"), resolveMxmVersionString());
	manifestObj.insert(QStringLiteral("projectName"), projectName);
	manifestObj.insert(QStringLiteral("assetCount"), result.assetCount);
	manifestObj.insert(QStringLiteral("missingAssetCount"), result.missingAssetCount);
	manifestObj.insert(QStringLiteral("opaquePluginCount"), result.opaquePluginCount);
	manifestObj.insert(QStringLiteral("includesHistory"), historyIncluded);
	manifestObj.insert(QStringLiteral("createdAtMs"), QDateTime::currentMSecsSinceEpoch());
	zipEntries.push_back({
		QString::fromLatin1(kPackageManifestEntryName),
		QJsonDocument(manifestObj).toJson(QJsonDocument::Indented)
	});

	QString zipError;
	if (!ArchiveUtil::writeZipAtomically(finalPackagePath, zipEntries, &zipError))
	{
		result.userErrorMessage = zipError;
		return result;
	}

	result.success = true;
	result.packagePath = finalPackagePath;
	result.historyIncluded = historyIncluded;
	return result;
}

PackageInspectResult ProjectPackageService::inspectPackage(const QString& packagePath)
{
	PackageInspectResult result;
	QVector<ZipEntryInfo> records;
	QString err;
	if (!ArchiveUtil::listZipEntries(packagePath, records, ArchiveLimits{}, &err))
	{
		result.userErrorMessage = err;
		return result;
	}

	const ZipEntryInfo* manifestRec = nullptr;
	bool sawHistoryEntry = false;
	for (const ZipEntryInfo& rec : records)
	{
		result.entryPaths.append(rec.archivePath);
		if (rec.archivePath == QLatin1String(kPackageManifestEntryName))
		{
			manifestRec = &rec;
		}
		if (rec.archivePath.startsWith(QLatin1String(kHistoryPrefix)))
		{
			sawHistoryEntry = true;
		}
	}

	if (!manifestRec)
	{
		result.userErrorMessage = QStringLiteral("This package is missing its package manifest.");
		return result;
	}

	QByteArray manifestBytes;
	if (!ArchiveUtil::readZipEntryFromFile(packagePath, *manifestRec, manifestBytes, ArchiveLimits{}, &err))
	{
		result.userErrorMessage = err;
		return result;
	}

	const QJsonDocument doc = QJsonDocument::fromJson(manifestBytes);
	if (!doc.isObject())
	{
		result.userErrorMessage = QStringLiteral("The package manifest could not be read.");
		return result;
	}

	const QJsonObject obj = doc.object();
	const QString format = obj.value(QStringLiteral("format")).toString();
	if (format != QLatin1String(kPackageFormatTag))
	{
		result.userErrorMessage = QStringLiteral("This file is not a recognized MXM project package.");
		return result;
	}

	result.projectName = obj.value(QStringLiteral("projectName")).toString();
	result.mxmVersion = obj.value(QStringLiteral("mxmVersion")).toString();
	result.formatVersion = static_cast<unsigned int>(obj.value(QStringLiteral("formatVersion")).toInteger(0));
	result.assetCount = obj.value(QStringLiteral("assetCount")).toInt(0);
	result.missingAssetCount = obj.value(QStringLiteral("missingAssetCount")).toInt(0);
	result.opaquePluginCount = obj.value(QStringLiteral("opaquePluginCount")).toInt(0);
	result.includesHistory = obj.value(QStringLiteral("includesHistory")).toBool(false) || sawHistoryEntry;
	result.success = true;
	return result;
}

PackageImportResult ProjectPackageService::importPackage(
	const QString& packagePath,
	const QString& destinationDir)
{
	PackageImportResult result;
	if (destinationDir.trimmed().isEmpty())
	{
		result.userErrorMessage = QStringLiteral("Please choose a destination folder for importing the package.");
		return result;
	}

	std::map<QString, QByteArray> allEntries;
	QString err;
	if (!ArchiveUtil::readZipAllEntries(packagePath, allEntries, ArchiveLimits{}, &err))
	{
		result.userErrorMessage = err;
		return result;
	}

	const QByteArray* projectBytesPtr = nullptr;
	const QByteArray* manifestBytesPtr = nullptr;
	const QByteArray* assetManifestBytesPtr = nullptr;
	std::vector<std::pair<QString, const QByteArray*>> resourceEntries;
	std::vector<std::pair<QString, const QByteArray*>> historyEntries;

	for (const auto& [name, data] : allEntries)
	{
		if (name == QLatin1String(kProjectEntryName))
		{
			projectBytesPtr = &data;
		}
		else if (name == QLatin1String(kPackageManifestEntryName))
		{
			manifestBytesPtr = &data;
		}
		else if (name == QLatin1String(kAssetManifestEntryName))
		{
			assetManifestBytesPtr = &data;
		}
		else if (name.startsWith(QLatin1String(kResourcesPrefix)))
		{
			resourceEntries.emplace_back(name, &data);
		}
		else if (name.startsWith(QLatin1String(kHistoryPrefix)))
		{
			historyEntries.emplace_back(name, &data);
		}
	}

	if (!projectBytesPtr)
	{
		result.userErrorMessage = QStringLiteral("This package does not contain a project file.");
		return result;
	}

	if (!manifestBytesPtr)
	{
		result.userErrorMessage = QStringLiteral("This package is missing its package manifest.");
		return result;
	}

	QString projectName = QStringLiteral("project");
	{
		const QJsonDocument doc = QJsonDocument::fromJson(*manifestBytesPtr);
		if (!doc.isObject())
		{
			result.userErrorMessage = QStringLiteral("The package manifest could not be read.");
			return result;
		}
		const QJsonObject manifestObj = doc.object();
		if (manifestObj.value(QStringLiteral("format")).toString() != QLatin1String(kPackageFormatTag))
		{
			result.userErrorMessage = QStringLiteral("This file is not a recognized MXM project package.");
			return result;
		}
		const QString rawName = manifestObj.value(QStringLiteral("projectName")).toString();
		if (!rawName.isEmpty())
		{
			projectName = sanitizeProjectBaseName(rawName);
		}
		result.assetCount = manifestObj.value(QStringLiteral("assetCount")).toInt(0);
	}

	const QString absDestDir = QDir::cleanPath(QFileInfo(destinationDir.trimmed()).absoluteFilePath());

	const QString extractedProjectPath = QDir(absDestDir).filePath(projectName + QStringLiteral(".mmp"));
	if (!ArchiveUtil::isPathWithinDirectory(extractedProjectPath, absDestDir))
	{
		result.userErrorMessage = QStringLiteral("The package project name is not safe to extract.");
		return result;
	}

	std::vector<PendingPackageWrite> resourceWrites;
	resourceWrites.reserve(resourceEntries.size());
	for (const auto& [entryName, dataPtr] : resourceEntries)
	{
		const QString rel = entryName.mid(static_cast<qsizetype>(std::strlen(kResourcesPrefix)));
		if (!ArchiveUtil::isSafeRelativeArchivePath(rel))
		{
			result.userErrorMessage = QStringLiteral("This package contains an unsafe resource path and cannot be extracted.");
			return result;
		}
		const QString outPath = QDir(absDestDir).filePath(entryName);
		if (!ArchiveUtil::isPathWithinDirectory(outPath, absDestDir))
		{
			result.userErrorMessage = QStringLiteral("This package contains a resource path outside the destination folder.");
			return result;
		}
		resourceWrites.push_back({rel, outPath, dataPtr});
	}

	if (assetManifestBytesPtr)
	{
		const auto manifest = AssetManifest::fromJson(*assetManifestBytesPtr);
		if (manifest.has_value() && result.assetCount == 0)
		{
			result.assetCount = static_cast<int>(manifest->entries.size());
		}
	}

	PackageImportTransaction transaction;
	if (!transaction.writeFile(extractedProjectPath, *projectBytesPtr, &err))
	{
		transaction.rollback();
		result.userErrorMessage = err;
		return result;
	}

	for (const PendingPackageWrite& write : resourceWrites)
	{
		if (!transaction.writeFile(write.targetPath, *write.bytes, &err))
		{
			transaction.rollback();
			result.userErrorMessage = err;
			return result;
		}
	}

	bool historyRestored = false;
	if (!historyEntries.empty())
	{
		// Preview after the project file has been written so path
		// canonicalization and identity keys match resolveForProject().
		const ProjectStorageLocation previewStorageLoc =
			ProjectStoragePaths::resolveReadOnlyLookup(extractedProjectPath);
		if (!previewStorageLoc.isValid())
		{
			transaction.rollback();
			result.userErrorMessage = QStringLiteral("Could not resolve the Project History folder for the imported project.");
			return result;
		}
		const QString previewHistoryDir = QDir::cleanPath(previewStorageLoc.historyDir);
		std::vector<PendingPackageWrite> historyWrites;
		historyWrites.reserve(historyEntries.size());
		for (const auto& [entryName, dataPtr] : historyEntries)
		{
			const QString rel = entryName.mid(static_cast<qsizetype>(std::strlen(kHistoryPrefix)));
			if (!ArchiveUtil::isSafeRelativeArchivePath(rel))
			{
				transaction.rollback();
				result.userErrorMessage = QStringLiteral("This package contains an unsafe history path and cannot be extracted.");
				return result;
			}
			const QString outPath = QDir(previewHistoryDir).filePath(rel);
			if (!ArchiveUtil::isPathWithinDirectory(outPath, previewHistoryDir))
			{
				transaction.rollback();
				result.userErrorMessage = QStringLiteral("This package contains a history path outside the destination folder.");
				return result;
			}
			historyWrites.push_back({rel, outPath, dataPtr});
		}

		const QString registryPath = ProjectStoragePaths::registryFilePath();
		transaction.recordMissingDirectories(QFileInfo(registryPath).absolutePath());
		transaction.recordMissingDirectories(previewStorageLoc.projectDir);
		transaction.recordMissingDirectories(previewStorageLoc.historyDir);
		if (!transaction.captureFileState(registryPath, &err)
			|| !transaction.captureFileState(previewStorageLoc.identityFile, &err))
		{
			transaction.rollback();
			result.userErrorMessage = err;
			return result;
		}

		QString storageErr;
		const ProjectStorageLocation storageLoc = ProjectStoragePaths::resolveForProject(
			extractedProjectPath, {}, &storageErr);
		if (!storageLoc.isValid())
		{
			transaction.rollback();
			result.userErrorMessage = storageErr.isEmpty()
				? QStringLiteral("Could not create the Project History folder for the imported project.")
				: storageErr;
			return result;
		}
		const QString targetHistoryDir = QDir::cleanPath(storageLoc.historyDir);
		if (QDir::cleanPath(storageLoc.projectDir) != QDir::cleanPath(previewStorageLoc.projectDir)
			|| QDir::cleanPath(storageLoc.identityFile) != QDir::cleanPath(previewStorageLoc.identityFile)
			|| targetHistoryDir != previewHistoryDir)
		{
			transaction.rollback();
			result.userErrorMessage = QStringLiteral("The Project History folder changed while importing the project.");
			return result;
		}
		transaction.recordMissingDirectories(QDir::cleanPath(storageLoc.projectDir));
		transaction.recordMissingDirectories(targetHistoryDir);
		if (!QDir().mkpath(targetHistoryDir))
		{
			transaction.rollback();
			result.userErrorMessage = ProjectStoragePaths::unwritableAppDataErrorMessage(targetHistoryDir);
			return result;
		}
		for (const PendingPackageWrite& write : historyWrites)
		{
			const QString outPath = QDir(targetHistoryDir).filePath(write.relativePath);
			if (!ArchiveUtil::isSafeRelativeArchivePath(write.relativePath)
				|| !ArchiveUtil::isPathWithinDirectory(outPath, targetHistoryDir))
			{
				transaction.rollback();
				result.userErrorMessage = QStringLiteral("This package contains a history path outside the destination folder.");
				return result;
			}
			if (!transaction.writeFile(outPath, *write.bytes, &err))
			{
				transaction.rollback();
				result.userErrorMessage = err;
				return result;
			}
			historyRestored = true;
		}
	}

	result.success = true;
	result.extractedProjectFilePath = extractedProjectPath;
	result.extractedDirectory = absDestDir;
	result.historyRestored = historyRestored;
	return result;
}

} // namespace mxm
