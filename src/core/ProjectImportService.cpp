/*
 * ProjectImportService.cpp - extensible registry & staging service for DAW project import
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

#include "ProjectImportService.h"

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QUuid>

#include "AbletonImportAdapter.h"
#include "ArchiveUtil.h"
#include "ProjectStoragePaths.h"

namespace mxm
{

namespace
{

constexpr const char* kImportStagingFolderName = "Import Staging";
constexpr const char* kImportedAssetsFolderName = "Imported Assets";

std::mutex& selectedCandidateMutex()
{
	static std::mutex s_mutex;
	return s_mutex;
}

QHash<QString, QString>& selectedCandidateByStagingDir()
{
	static QHash<QString, QString> s_map;
	return s_map;
}

bool copyDirectoryRecursive(const QString& srcDir, const QString& dstDir, QString* errorOut)
{
	QDir source(srcDir);
	if (!source.exists())
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("Imported asset source directory does not exist: %1").arg(srcDir);
		}
		return false;
	}
	if (!QDir().mkpath(dstDir))
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("Could not create directory: %1").arg(dstDir);
		}
		return false;
	}

	QDirIterator it(srcDir, QDir::Files | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
	while (it.hasNext())
	{
		const QString srcFile = it.next();
		const QString relPath = source.relativeFilePath(srcFile);
		const QString dstFile = QDir(dstDir).filePath(relPath);
		const QFileInfo dstInfo(dstFile);
		if (!QDir().mkpath(dstInfo.absolutePath()))
		{
			if (errorOut)
			{
				*errorOut = QStringLiteral("Could not create asset folder: %1").arg(dstInfo.absolutePath());
			}
			return false;
		}
		if (QFile::exists(dstFile))
		{
			QFile::remove(dstFile);
		}
		if (!QFile::copy(srcFile, dstFile))
		{
			if (errorOut)
			{
				*errorOut = QStringLiteral("Could not copy imported asset: %1").arg(relPath);
			}
			return false;
		}
	}
	return true;
}

} // namespace

ProjectImportService& ProjectImportService::instance()
{
	static ProjectImportService s_instance;
	static std::once_flag s_initOnce;
	std::call_once(s_initOnce, []() {
		s_instance.registerAdapter(std::make_unique<AbletonImportAdapter>());
	});
	return s_instance;
}

void ProjectImportService::registerAdapter(std::unique_ptr<IProjectImportAdapter> adapter)
{
	if (!adapter)
	{
		return;
	}
	const QString newId = adapter->info().id;
	std::lock_guard<std::mutex> lock(m_mutex);
	for (auto& existing : m_adapters)
	{
		if (existing && existing->info().id == newId)
		{
			existing = std::move(adapter);
			return;
		}
	}
	m_adapters.push_back(std::move(adapter));
}

QVector<ImportAdapterInfo> ProjectImportService::adapters() const
{
	std::lock_guard<std::mutex> lock(m_mutex);
	QVector<ImportAdapterInfo> out;
	out.reserve(static_cast<qsizetype>(m_adapters.size()));
	for (const auto& adapter : m_adapters)
	{
		if (adapter)
		{
			out.push_back(adapter->info());
		}
	}
	return out;
}

IProjectImportAdapter* ProjectImportService::findAdapterById(const QString& adapterId) const
{
	std::lock_guard<std::mutex> lock(m_mutex);
	for (const auto& adapter : m_adapters)
	{
		if (adapter && adapter->info().id == adapterId)
		{
			return adapter.get();
		}
	}
	return nullptr;
}

IProjectImportAdapter* ProjectImportService::findAdapterForFile(const QString& sourcePath) const
{
	std::lock_guard<std::mutex> lock(m_mutex);
	for (const auto& adapter : m_adapters)
	{
		if (adapter && adapter->canHandle(sourcePath))
		{
			return adapter.get();
		}
	}
	return nullptr;
}

bool ProjectImportService::inspectCandidates(
	const QString& adapterId,
	const QString& sourcePath,
	QVector<ImportCandidate>& candidatesOut,
	QString* errorOut) const
{
	candidatesOut.clear();
	IProjectImportAdapter* adapter = adapterId.isEmpty()
		? findAdapterForFile(sourcePath)
		: findAdapterById(adapterId);
	if (!adapter)
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("No project import adapter is available for this file.");
		}
		return false;
	}
	return adapter->inspectCandidates(sourcePath, candidatesOut, errorOut);
}

QString ProjectImportService::stagingRootDir()
{
	return QDir(ProjectStoragePaths::applicationDataRoot())
		.filePath(QString::fromLatin1(kImportStagingFolderName));
}

QString ProjectImportService::managedAssetsRootDir()
{
	return QDir(ProjectStoragePaths::applicationDataRoot())
		.filePath(QString::fromLatin1(kImportedAssetsFolderName));
}

void ProjectImportService::cleanupStaging(const QString& stagingDir)
{
	if (stagingDir.trimmed().isEmpty())
	{
		return;
	}
	{
		std::lock_guard<std::mutex> lock(selectedCandidateMutex());
		selectedCandidateByStagingDir().remove(stagingDir);
	}
	const QString root = stagingRootDir();
	if (!ArchiveUtil::isPathWithinDirectory(stagingDir, root))
	{
		return;
	}
	QDir dir(stagingDir);
	if (dir.exists())
	{
		dir.removeRecursively();
	}
}

bool ProjectImportService::promoteStagedAssetsToManagedDir(
	const QString& stagingDir,
	const QString& projectName,
	QString* managedAssetsDirOut,
	QString* errorOut)
{
	if (managedAssetsDirOut)
	{
		managedAssetsDirOut->clear();
	}
	if (stagingDir.trimmed().isEmpty())
	{
		return true;
	}
	if (!QDir(stagingDir).exists())
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("Staged assets directory does not exist: %1").arg(stagingDir);
		}
		return false;
	}

	const QString sanitized = ProjectStoragePaths::sanitizeDirectoryName(
		projectName.isEmpty() ? QStringLiteral("imported-project") : projectName, 64);
	const QString shortId = QUuid::createUuid().toString(QUuid::WithoutBraces).left(8);
	const QString managedRoot = managedAssetsRootDir();
	const QString targetDir = QDir(managedRoot)
		.filePath(QStringLiteral("%1-%2").arg(sanitized, shortId));

	if (QDir().mkpath(managedRoot) && QDir().rename(stagingDir, targetDir))
	{
		{
			std::lock_guard<std::mutex> lock(selectedCandidateMutex());
			selectedCandidateByStagingDir().remove(stagingDir);
		}
		if (managedAssetsDirOut)
		{
			*managedAssetsDirOut = targetDir;
		}
		return true;
	}

	if (!copyDirectoryRecursive(stagingDir, targetDir, errorOut))
	{
		return false;
	}

	if (managedAssetsDirOut)
	{
		*managedAssetsDirOut = targetDir;
	}
	return true;
}

ImportReport ProjectImportService::prepareImport(
	const QString& adapterId,
	const QString& sourcePath,
	const ImportOptions& options,
	const ProjectLoadCallbacks& callbacks) const
{
	ImportReport report;
	report.sourcePath = sourcePath;
	report.sourceDisplayName = QFileInfo(sourcePath).completeBaseName();

	IProjectImportAdapter* adapter = adapterId.isEmpty()
		? findAdapterForFile(sourcePath)
		: findAdapterById(adapterId);
	if (!adapter)
	{
		report.fatalError = true;
		report.fatalErrorMessage = QStringLiteral("No project import adapter is registered for '%1'.").arg(
			adapterId.isEmpty() ? QFileInfo(sourcePath).fileName() : adapterId);
		return report;
	}

	report.adapterId = adapter->info().id;

	if (callbacks.isCancelled && callbacks.isCancelled())
	{
		report.cancelled = true;
		return report;
	}

	const QString stageName = QUuid::createUuid().toString(QUuid::WithoutBraces);
	const QString stagingDir = QDir(stagingRootDir()).filePath(stageName);
	if (!QDir().mkpath(stagingDir))
	{
		report.fatalError = true;
		report.fatalErrorMessage = QStringLiteral("Could not create temporary staging directory for import.");
		return report;
	}

	report.stagingDir = stagingDir;
	report.assetBaseDir = stagingDir;

	const bool converted = adapter->convert(sourcePath, options, stagingDir, callbacks, report);
	if (report.cancelled || (callbacks.isCancelled && callbacks.isCancelled()))
	{
		report.ok = false;
		report.cancelled = true;
		cleanupStaging(stagingDir);
		report.stagingDir.clear();
		report.assetBaseDir.clear();
		return report;
	}

	if (!converted || report.fatalError || !report.ok)
	{
		report.ok = false;
		report.fatalError = true;
		if (report.fatalErrorMessage.isEmpty())
		{
			report.fatalErrorMessage = QStringLiteral("The project could not be imported.");
		}
		cleanupStaging(stagingDir);
		report.stagingDir.clear();
		report.assetBaseDir.clear();
		return report;
	}

	if (!options.selectedCandidateId.isEmpty())
	{
		std::lock_guard<std::mutex> lock(selectedCandidateMutex());
		selectedCandidateByStagingDir().insert(stagingDir, options.selectedCandidateId);
	}

	return report;
}

ImportReport ProjectImportService::relinkAndRebuild(
	const ImportReport& priorReport,
	const QHash<QString, QString>& relinkedAssets,
	const ProjectLoadCallbacks& callbacks) const
{
	ImportOptions opts;
	opts.relinkedAssets = relinkedAssets;
	if (!priorReport.stagingDir.isEmpty())
	{
		std::lock_guard<std::mutex> lock(selectedCandidateMutex());
		opts.selectedCandidateId = selectedCandidateByStagingDir().value(priorReport.stagingDir);
	}

	ImportReport next = prepareImport(priorReport.adapterId, priorReport.sourcePath, opts, callbacks);
	if (next.ok && !next.stagingDir.isEmpty() && priorReport.stagingDir != next.stagingDir)
	{
		cleanupStaging(priorReport.stagingDir);
	}
	return next;
}

} // namespace mxm
