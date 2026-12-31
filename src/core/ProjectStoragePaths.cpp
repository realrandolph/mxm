/*
 * ProjectStoragePaths.cpp - platform-standard per-user application data paths
 *                           and durable project-identity registry for MXM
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

#include "ProjectStoragePaths.h"

#include <atomic>
#include <mutex>

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QMap>
#include <QSaveFile>
#include <QSet>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QStandardPaths>
#include <QUuid>

#include "ConfigManager.h"

namespace mxm
{

namespace
{

constexpr int kRegistrySchemaVersion = 1;
constexpr const char* kProjectHistoryFolderName = "Project History";
constexpr const char* kUnsavedFolderName = "Unsaved";
constexpr const char* kHistorySubdirName = "history";
constexpr const char* kWorkingStateFileName = "working-state.sqlite";
constexpr const char* kIdentityFileName = "project-identity.json";
constexpr const char* kRegistryFileName = "registry.json";
constexpr const char* kMigratedMarkerFileName = ".mxm-migrated";
constexpr const char* kAppDataEnvVar = "MXM_APP_DATA_DIR";

std::mutex g_overrideMutex;
QString g_dataRootOverride;

std::mutex g_registryMutex;
std::atomic<quint64> g_migrateConnCounter{1};

struct RegistryEntry
{
	QString directoryName;
	QString canonicalPath;
	QString displayName;
	qint64 createdAtMs = 0;
	qint64 updatedAtMs = 0;
};

QString uniqueMigrationConnectionName()
{
	const quint64 id = g_migrateConnCounter.fetch_add(1, std::memory_order_relaxed);
	return QStringLiteral("mxm_migrate_%1_%2")
		.arg(QCoreApplication::applicationPid())
		.arg(id);
}

bool isWindowsReservedName(const QString& candidate)
{
	static const QSet<QString> kReserved = {
		QStringLiteral("CON"), QStringLiteral("PRN"), QStringLiteral("AUX"), QStringLiteral("NUL"),
		QStringLiteral("COM1"), QStringLiteral("COM2"), QStringLiteral("COM3"), QStringLiteral("COM4"),
		QStringLiteral("COM5"), QStringLiteral("COM6"), QStringLiteral("COM7"), QStringLiteral("COM8"),
		QStringLiteral("COM9"),
		QStringLiteral("LPT1"), QStringLiteral("LPT2"), QStringLiteral("LPT3"), QStringLiteral("LPT4"),
		QStringLiteral("LPT5"), QStringLiteral("LPT6"), QStringLiteral("LPT7"), QStringLiteral("LPT8"),
		QStringLiteral("LPT9")
	};

	const QString upper = candidate.toUpper();
	if (kReserved.contains(upper))
	{
		return true;
	}
	const qsizetype dotIdx = upper.indexOf(QLatin1Char('.'));
	if (dotIdx > 0 && kReserved.contains(upper.left(dotIdx)))
	{
		return true;
	}
	return false;
}

QString normalizeDirNameKey(const QString& dirName)
{
	// Case-insensitive collision avoidance guarantees safety on Windows/macOS
	// and consistent behavior across all platforms.
	return dirName.toLower();
}

bool writeJsonAtomically(const QString& filePath, const QJsonObject& obj, QString* errorOut = nullptr)
{
	const QFileInfo fi(filePath);
	if (!QDir().mkpath(fi.absolutePath()))
	{
		if (errorOut)
		{
			*errorOut = ProjectStoragePaths::unwritableAppDataErrorMessage(fi.absolutePath());
		}
		return false;
	}

	QSaveFile file(filePath);
	if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
	{
		if (errorOut)
		{
			*errorOut = ProjectStoragePaths::unwritableAppDataErrorMessage(fi.absolutePath());
		}
		return false;
	}

	const QByteArray bytes = QJsonDocument(obj).toJson(QJsonDocument::Indented);
	if (file.write(bytes) != bytes.size() || !file.commit())
	{
		if (errorOut)
		{
			*errorOut = ProjectStoragePaths::unwritableAppDataErrorMessage(fi.absolutePath());
		}
		return false;
	}
	return true;
}

QJsonObject readJsonObject(const QString& filePath, bool* okOut = nullptr)
{
	QFile f(filePath);
	if (!f.open(QIODevice::ReadOnly))
	{
		if (okOut) { *okOut = false; }
		return {};
	}
	QJsonParseError err;
	const QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &err);
	if (err.error != QJsonParseError::NoError || !doc.isObject())
	{
		if (okOut) { *okOut = false; }
		return {};
	}
	if (okOut) { *okOut = true; }
	return doc.object();
}

QJsonObject identityToJson(const QString& normalizedKey, const RegistryEntry& entry)
{
	QJsonObject obj;
	obj.insert(QStringLiteral("schemaVersion"), kRegistrySchemaVersion);
	obj.insert(QStringLiteral("canonicalPath"), entry.canonicalPath);
	obj.insert(QStringLiteral("normalizedPathKey"), normalizedKey);
	obj.insert(QStringLiteral("displayName"), entry.displayName);
	obj.insert(QStringLiteral("directoryName"), entry.directoryName);
	obj.insert(QStringLiteral("createdAtMs"), entry.createdAtMs);
	obj.insert(QStringLiteral("updatedAtMs"), entry.updatedAtMs);
	return obj;
}

bool readIdentityFile(const QString& identityPath, QString* keyOut, RegistryEntry* entryOut)
{
	bool ok = false;
	const QJsonObject obj = readJsonObject(identityPath, &ok);
	if (!ok)
	{
		return false;
	}
	const QString dirName = obj.value(QStringLiteral("directoryName")).toString();
	const QString key = obj.value(QStringLiteral("normalizedPathKey")).toString();
	if (dirName.isEmpty() || key.isEmpty())
	{
		return false;
	}
	if (keyOut)
	{
		*keyOut = key;
	}
	if (entryOut)
	{
		entryOut->directoryName = dirName;
		entryOut->canonicalPath = obj.value(QStringLiteral("canonicalPath")).toString();
		entryOut->displayName = obj.value(QStringLiteral("displayName")).toString();
		entryOut->createdAtMs = obj.value(QStringLiteral("createdAtMs")).toVariant().toLongLong();
		entryOut->updatedAtMs = obj.value(QStringLiteral("updatedAtMs")).toVariant().toLongLong();
	}
	return true;
}

QMap<QString, RegistryEntry> loadRegistryAndRecoverLocked(
	const QString& historyRoot,
	const QStringList& requestedKeys = {})
{
	QMap<QString, RegistryEntry> map;
	const QString regPath = QDir(historyRoot).filePath(QString::fromLatin1(kRegistryFileName));

	bool regOk = false;
	const QJsonObject regObj = readJsonObject(regPath, &regOk);
	if (regOk)
	{
		const QJsonObject entriesObj = regObj.value(QStringLiteral("entries")).toObject();
		for (auto it = entriesObj.constBegin(); it != entriesObj.constEnd(); ++it)
		{
			const QJsonObject e = it.value().toObject();
			const QString dirName = e.value(QStringLiteral("directoryName")).toString();
			if (dirName.isEmpty())
			{
				continue;
			}
			RegistryEntry entry;
			entry.directoryName = dirName;
			entry.canonicalPath = e.value(QStringLiteral("canonicalPath")).toString();
			entry.displayName = e.value(QStringLiteral("displayName")).toString();
			entry.createdAtMs = e.value(QStringLiteral("createdAtMs")).toVariant().toLongLong();
			entry.updatedAtMs = e.value(QStringLiteral("updatedAtMs")).toVariant().toLongLong();
			map.insert(it.key(), std::move(entry));
		}
	}

	bool needsRecovery = !regOk || requestedKeys.isEmpty();
	if (!needsRecovery)
	{
		for (const QString& reqKey : requestedKeys)
		{
			if (!map.contains(reqKey))
			{
				needsRecovery = true;
				break;
			}
		}
	}
	if (!needsRecovery)
	{
		return map;
	}

	// Scan existing project-identity.json files to tolerate missing, stale, or corrupt registry.json.
	const QDir rootDir(historyRoot);
	if (rootDir.exists())
	{
		const QStringList subdirs = rootDir.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
		for (const QString& sub : subdirs)
		{
			if (sub.compare(QLatin1String(kUnsavedFolderName), Qt::CaseInsensitive) == 0)
			{
				continue;
			}
			const QString idPath = rootDir.filePath(QStringLiteral("%1/%2").arg(sub, QLatin1String(kIdentityFileName)));
			QString key;
			RegistryEntry entry;
			if (!readIdentityFile(idPath, &key, &entry))
			{
				continue;
			}
			// Always prefer actual on-disk directory name.
			entry.directoryName = sub;
			if (!map.contains(key))
			{
				map.insert(key, std::move(entry));
			}
		}
	}

	return map;
}

bool saveRegistryLocked(const QString& historyRoot, const QMap<QString, RegistryEntry>& map, QString* errorOut)
{
	QJsonObject entriesObj;
	for (auto it = map.constBegin(); it != map.constEnd(); ++it)
	{
		QJsonObject e;
		e.insert(QStringLiteral("directoryName"), it.value().directoryName);
		e.insert(QStringLiteral("canonicalPath"), it.value().canonicalPath);
		e.insert(QStringLiteral("displayName"), it.value().displayName);
		e.insert(QStringLiteral("createdAtMs"), it.value().createdAtMs);
		e.insert(QStringLiteral("updatedAtMs"), it.value().updatedAtMs);
		entriesObj.insert(it.key(), e);
	}
	QJsonObject root;
	root.insert(QStringLiteral("schemaVersion"), kRegistrySchemaVersion);
	root.insert(QStringLiteral("entries"), entriesObj);
	const QString regPath = QDir(historyRoot).filePath(QString::fromLatin1(kRegistryFileName));
	return writeJsonAtomically(regPath, root, errorOut);
}

QString allocateUniqueDirectoryName(
	const QString& projectFilePath,
	const QString& historyRoot,
	const QMap<QString, RegistryEntry>& existingEntries)
{
	QSet<QString> taken;
	taken.insert(normalizeDirNameKey(QString::fromLatin1(kUnsavedFolderName)));
	for (auto it = existingEntries.constBegin(); it != existingEntries.constEnd(); ++it)
	{
		taken.insert(normalizeDirNameKey(it.value().directoryName));
	}

	const QDir rootDir(historyRoot);
	if (rootDir.exists())
	{
		for (const QString& entry : rootDir.entryList(QDir::Dirs | QDir::Files | QDir::NoDotAndDotDot))
		{
			taken.insert(normalizeDirNameKey(entry));
		}
	}

	const QFileInfo fi(projectFilePath);
	const QString rawBase = fi.completeBaseName().isEmpty()
		? QStringLiteral("Project")
		: fi.completeBaseName();
	const QString baseName = ProjectStoragePaths::sanitizeDirectoryName(rawBase);

	if (!taken.contains(normalizeDirNameKey(baseName)))
	{
		return baseName;
	}

	const QString parentName = fi.absoluteDir().dirName();
	if (!parentName.isEmpty())
	{
		const QString withParent = ProjectStoragePaths::sanitizeDirectoryName(
			QStringLiteral("%1 (%2)").arg(baseName, parentName));
		if (!taken.contains(normalizeDirNameKey(withParent)))
		{
			return withParent;
		}

		for (int suffix = 2; suffix < 10000; ++suffix)
		{
			const QString numbered = ProjectStoragePaths::sanitizeDirectoryName(
				QStringLiteral("%1 (%2)").arg(withParent).arg(suffix));
			if (!taken.contains(normalizeDirNameKey(numbered)))
			{
				return numbered;
			}
		}
	}

	for (int suffix = 2; suffix < 10000; ++suffix)
	{
		const QString numbered = ProjectStoragePaths::sanitizeDirectoryName(
			QStringLiteral("%1 (%2)").arg(baseName).arg(suffix));
		if (!taken.contains(normalizeDirNameKey(numbered)))
		{
			return numbered;
		}
	}

	const QString fallback = QCryptographicHash::hash(
		projectFilePath.toUtf8(), QCryptographicHash::Sha256).toHex().left(8);
	return ProjectStoragePaths::sanitizeDirectoryName(QStringLiteral("%1 (%2)").arg(baseName, fallback));
}

ProjectStorageLocation buildLocation(
	const QString& historyRoot,
	const QString& dirName,
	const QString& normalizedKey)
{
	ProjectStorageLocation loc;
	loc.directoryName = dirName;
	loc.normalizedKey = normalizedKey;
	loc.projectDir = QDir(historyRoot).filePath(dirName);
	loc.historyDir = QDir(loc.projectDir).filePath(QString::fromLatin1(kHistorySubdirName));
	loc.workingStateFile = QDir(loc.projectDir).filePath(QString::fromLatin1(kWorkingStateFileName));
	loc.identityFile = QDir(loc.projectDir).filePath(QString::fromLatin1(kIdentityFileName));
	return loc;
}

struct StorageDirectorySelection
{
	QString directoryName;
	bool isNew = false;
};

// Shared by mutating resolution and read-only preview so callers can validate
// paths against the exact directory resolveForProject() will use, including
// when a stale registry entry points at a directory whose identity file
// belongs to a different normalized project key.
StorageDirectorySelection selectStorageDirectoryLocked(
	const QString& canonicalPath,
	const QString& historyRoot,
	const QString& key,
	const QMap<QString, RegistryEntry>& entries)
{
	if (entries.contains(key))
	{
		const RegistryEntry& existing = entries.value(key);
		const QString idPath = QDir(historyRoot).filePath(
			QStringLiteral("%1/%2").arg(existing.directoryName, QLatin1String(kIdentityFileName)));
		QString existingKey;
		if (!(readIdentityFile(idPath, &existingKey, nullptr) && existingKey != key))
		{
			return { existing.directoryName, false };
		}
	}
	return { allocateUniqueDirectoryName(canonicalPath, historyRoot, entries), true };
}

ProjectStorageLocation materializeResolvedSelectionLocked(
	const QFileInfo& projectInfo,
	const QString& canonicalPath,
	const QString& historyRoot,
	const QString& key,
	const StorageDirectorySelection& selection,
	QMap<QString, RegistryEntry>& entries,
	qint64 nowMs,
	QString* errorOut)
{
	RegistryEntry entry;
	if (!selection.isNew)
	{
		entry = entries.value(key);
		entry.directoryName = selection.directoryName;
		entry.canonicalPath = canonicalPath;
		entry.updatedAtMs = nowMs;
		if (entry.displayName.isEmpty())
		{
			entry.displayName = projectInfo.completeBaseName().isEmpty()
				? QStringLiteral("Project")
				: projectInfo.completeBaseName();
		}
	}
	else
	{
		entry.directoryName = selection.directoryName;
		entry.canonicalPath = canonicalPath;
		entry.displayName = projectInfo.completeBaseName().isEmpty()
			? QStringLiteral("Project")
			: projectInfo.completeBaseName();
		entry.createdAtMs = nowMs;
		entry.updatedAtMs = nowMs;
	}

	const ProjectStorageLocation loc = buildLocation(historyRoot, entry.directoryName, key);
	if (!QDir().mkpath(loc.projectDir))
	{
		if (errorOut)
		{
			*errorOut = ProjectStoragePaths::unwritableAppDataErrorMessage(loc.projectDir);
		}
		return {};
	}
	if (!writeJsonAtomically(loc.identityFile, identityToJson(key, entry), errorOut))
	{
		return {};
	}
	entries.insert(key, entry);
	if (!saveRegistryLocked(historyRoot, entries, errorOut))
	{
		return {};
	}
	return loc;
}

bool looksLikeGitRepository(const QString& repoPath)
{
	const QDir dir(repoPath);
	if (!dir.exists())
	{
		return false;
	}
	const QString dotGit = dir.filePath(QStringLiteral(".git"));
	if (QFileInfo::exists(QDir(dotGit).filePath(QStringLiteral("HEAD")))
		&& QFileInfo::exists(QDir(dotGit).filePath(QStringLiteral("objects"))))
	{
		return true;
	}
	if (QFileInfo::exists(dir.filePath(QStringLiteral("HEAD")))
		&& QFileInfo::exists(dir.filePath(QStringLiteral("objects"))))
	{
		return true;
	}
	return false;
}

bool copyDirectoryRecursively(const QString& srcPath, const QString& dstPath, QString* errorOut)
{
	const QDir srcDir(srcPath);
	if (!srcDir.exists())
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("Source directory does not exist: %1").arg(srcPath);
		}
		return false;
	}

	if (!QDir().mkpath(dstPath))
	{
		if (errorOut)
		{
			*errorOut = ProjectStoragePaths::unwritableAppDataErrorMessage(dstPath);
		}
		return false;
	}

	const QFileInfoList entries = srcDir.entryInfoList(
		QDir::Files | QDir::Dirs | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
	for (const QFileInfo& info : entries)
	{
		const QString targetPath = QDir(dstPath).filePath(info.fileName());
		if (info.isDir() && !info.isSymLink())
		{
			if (!copyDirectoryRecursively(info.absoluteFilePath(), targetPath, errorOut))
			{
				return false;
			}
		}
		else if (info.isFile())
		{
			QFile::remove(targetPath);
			if (!QFile::copy(info.absoluteFilePath(), targetPath))
			{
				if (errorOut)
				{
					*errorOut = QStringLiteral("Failed to copy %1 to %2").arg(info.absoluteFilePath(), targetPath);
				}
				return false;
			}
			// Ensure copied files in app-data are writable even if legacy source was read-only.
			QFile f(targetPath);
			f.setPermissions(f.permissions() | QFileDevice::ReadOwner | QFileDevice::WriteOwner);
		}
	}
	return true;
}

void tryWriteMigratedMarker(const QString& dirPath, const QString& targetPath)
{
	const QString markerPath = QDir(dirPath).filePath(QString::fromLatin1(kMigratedMarkerFileName));
	QFile f(markerPath);
	if (f.open(QIODevice::WriteOnly | QIODevice::Truncate))
	{
		f.write(targetPath.toUtf8());
		f.close();
	}
}

void removeSqliteSidecars(const QString& dbPath)
{
	QFile::remove(dbPath);
	QFile::remove(dbPath + QStringLiteral("-wal"));
	QFile::remove(dbPath + QStringLiteral("-shm"));
}

} // namespace

ProjectStoragePaths::ScopedDataRootOverride::ScopedDataRootOverride(const QString& rootPath)
	: m_previous(ProjectStoragePaths::dataRootOverride())
{
	ProjectStoragePaths::setDataRootOverride(rootPath);
}

ProjectStoragePaths::ScopedDataRootOverride::~ScopedDataRootOverride()
{
	ProjectStoragePaths::setDataRootOverride(m_previous);
}

void ProjectStoragePaths::setDataRootOverride(const QString& rootPath)
{
	std::lock_guard<std::mutex> lock(g_overrideMutex);
	g_dataRootOverride = rootPath.isEmpty() ? QString() : QDir::cleanPath(rootPath);
}

QString ProjectStoragePaths::dataRootOverride()
{
	std::lock_guard<std::mutex> lock(g_overrideMutex);
	return g_dataRootOverride;
}

QString ProjectStoragePaths::applicationDataRoot(const QString& explicitOverride)
{
	if (!explicitOverride.isEmpty())
	{
		return QDir::cleanPath(explicitOverride);
	}

	{
		std::lock_guard<std::mutex> lock(g_overrideMutex);
		if (!g_dataRootOverride.isEmpty())
		{
			return g_dataRootOverride;
		}
	}

	const QByteArray envOverride = qgetenv(kAppDataEnvVar);
	if (!envOverride.isEmpty())
	{
		return QDir::cleanPath(QString::fromLocal8Bit(envOverride));
	}

	QString base = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
	if (base.isEmpty())
	{
		base = QDir::homePath() + QStringLiteral("/.local/share");
	}
	return QDir::cleanPath(QDir(base).filePath(QStringLiteral("MXM")));
}

QString ProjectStoragePaths::projectHistoryRoot(const QString& dataRootOverride)
{
	return QDir(applicationDataRoot(dataRootOverride)).filePath(QString::fromLatin1(kProjectHistoryFolderName));
}

QString ProjectStoragePaths::unsavedProjectsRoot(const QString& dataRootOverride)
{
	return QDir(projectHistoryRoot(dataRootOverride)).filePath(QString::fromLatin1(kUnsavedFolderName));
}

QString ProjectStoragePaths::registryFilePath(const QString& dataRootOverride)
{
	return QDir(projectHistoryRoot(dataRootOverride)).filePath(QString::fromLatin1(kRegistryFileName));
}

QString ProjectStoragePaths::inferDataRootFromStorePath(const QString& storeFilePath)
{
	if (storeFilePath.isEmpty())
	{
		return {};
	}
	const QFileInfo fi(storeFilePath);
	QDir dir = fi.absoluteDir(); // <ProjectDir> or <SessionDir>
	if (!dir.cdUp())
	{
		return {};
	}
	const QString parentName = dir.dirName();
	if (parentName.compare(QLatin1String(kUnsavedFolderName), Qt::CaseInsensitive) == 0)
	{
		if (!dir.cdUp())
		{
			return {};
		}
	}
	if (dir.dirName().compare(QLatin1String(kProjectHistoryFolderName), Qt::CaseInsensitive) == 0)
	{
		if (dir.cdUp())
		{
			return QDir::cleanPath(dir.absolutePath());
		}
	}
	return {};
}

QString ProjectStoragePaths::normalizeProjectPathKey(const QString& projectFilePath)
{
	if (projectFilePath.isEmpty())
	{
		return {};
	}
	const QFileInfo fi(projectFilePath);
	QString normalized = fi.canonicalFilePath();
	if (normalized.isEmpty())
	{
		normalized = QDir::cleanPath(fi.absoluteFilePath());
	}
#ifdef Q_OS_WIN
	normalized = normalized.toLower();
#endif
	return normalized;
}

QString ProjectStoragePaths::sanitizeDirectoryName(const QString& rawName, int maxLength)
{
	QString cleaned;
	cleaned.reserve(rawName.size());

	for (const QChar ch : rawName)
	{
		const ushort code = ch.unicode();
		if (code < 0x20 || ch == QLatin1Char('<') || ch == QLatin1Char('>')
			|| ch == QLatin1Char(':') || ch == QLatin1Char('"')
			|| ch == QLatin1Char('/') || ch == QLatin1Char('\\')
			|| ch == QLatin1Char('|') || ch == QLatin1Char('?')
			|| ch == QLatin1Char('*'))
		{
			cleaned.append(QLatin1Char('_'));
		}
		else
		{
			cleaned.append(ch);
		}
	}

	cleaned = cleaned.trimmed();
	while (cleaned.endsWith(QLatin1Char('.')) || cleaned.endsWith(QLatin1Char(' ')))
	{
		cleaned.chop(1);
	}

	if (maxLength > 0 && cleaned.size() > maxLength)
	{
		cleaned.truncate(maxLength);
		cleaned = cleaned.trimmed();
		while (cleaned.endsWith(QLatin1Char('.')) || cleaned.endsWith(QLatin1Char(' ')))
		{
			cleaned.chop(1);
		}
	}

	if (cleaned.isEmpty())
	{
		cleaned = QStringLiteral("Project");
	}

	if (isWindowsReservedName(cleaned))
	{
		cleaned = QStringLiteral("%1_project").arg(cleaned);
	}

	return cleaned;
}

ProjectStorageLocation ProjectStoragePaths::resolveForProject(
	const QString& projectFilePath,
	const QString& dataRootOverride,
	QString* errorOut)
{
	if (projectFilePath.isEmpty())
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("Please save the project to a file before using Project History.");
		}
		return {};
	}

	const QFileInfo fi(projectFilePath);
	const QString canonicalPath = fi.canonicalFilePath().isEmpty()
		? QDir::cleanPath(fi.absoluteFilePath())
		: fi.canonicalFilePath();
	const QString key = normalizeProjectPathKey(projectFilePath);
	const QString historyRoot = projectHistoryRoot(dataRootOverride);
	const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();

	std::lock_guard<std::mutex> lock(g_registryMutex);

	if (!QDir().mkpath(historyRoot))
	{
		if (errorOut)
		{
			*errorOut = unwritableAppDataErrorMessage(historyRoot);
		}
		return {};
	}

	QMap<QString, RegistryEntry> entries = loadRegistryAndRecoverLocked(historyRoot, { key });
	const StorageDirectorySelection selection = selectStorageDirectoryLocked(
		canonicalPath, historyRoot, key, entries);
	return materializeResolvedSelectionLocked(
		fi, canonicalPath, historyRoot, key, selection, entries, nowMs, errorOut);
}

ProjectStorageLocation ProjectStoragePaths::resolveReadOnlyLookup(
	const QString& projectFilePath,
	const QString& dataRootOverride)
{
	if (projectFilePath.isEmpty())
	{
		return {};
	}

	const QFileInfo fi(projectFilePath);
	const QString canonicalPath = fi.canonicalFilePath().isEmpty()
		? QDir::cleanPath(fi.absoluteFilePath())
		: fi.canonicalFilePath();
	const QString key = normalizeProjectPathKey(projectFilePath);
	const QString historyRoot = projectHistoryRoot(dataRootOverride);

	std::lock_guard<std::mutex> lock(g_registryMutex);
	const QMap<QString, RegistryEntry> entries = loadRegistryAndRecoverLocked(historyRoot, { key });
	const StorageDirectorySelection selection = selectStorageDirectoryLocked(
		canonicalPath, historyRoot, key, entries);
	return buildLocation(historyRoot, selection.directoryName, key);
}

ProjectStorageLocation ProjectStoragePaths::commitPreviewedLocation(
	const QString& projectFilePath,
	const ProjectStorageLocation& preview,
	const QString& dataRootOverride,
	QString* errorOut)
{
	if (projectFilePath.isEmpty())
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("Please save the project to a file before using Project History.");
		}
		return {};
	}

	const QFileInfo fi(projectFilePath);
	const QString canonicalPath = fi.canonicalFilePath().isEmpty()
		? QDir::cleanPath(fi.absoluteFilePath())
		: fi.canonicalFilePath();
	const QString key = normalizeProjectPathKey(projectFilePath);
	const QString historyRoot = projectHistoryRoot(dataRootOverride);
	const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();

	const ProjectStorageLocation expected = preview.directoryName.isEmpty()
		? ProjectStorageLocation{}
		: buildLocation(historyRoot, preview.directoryName, key);
	if (!preview.isValid() || expected.directoryName.isEmpty()
		|| preview.normalizedKey != key
		|| QDir::cleanPath(preview.projectDir) != QDir::cleanPath(expected.projectDir)
		|| QDir::cleanPath(preview.historyDir) != QDir::cleanPath(expected.historyDir)
		|| QDir::cleanPath(preview.workingStateFile) != QDir::cleanPath(expected.workingStateFile)
		|| QDir::cleanPath(preview.identityFile) != QDir::cleanPath(expected.identityFile))
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("The Project History folder preview is not valid for this project.");
		}
		return {};
	}

	std::lock_guard<std::mutex> lock(g_registryMutex);
	QMap<QString, RegistryEntry> entries = loadRegistryAndRecoverLocked(historyRoot, { key });
	const StorageDirectorySelection selection = selectStorageDirectoryLocked(
		canonicalPath, historyRoot, key, entries);
	if (selection.directoryName != preview.directoryName)
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("The Project History folder changed while importing the project.");
		}
		return {};
	}

	if (!QDir().mkpath(historyRoot))
	{
		if (errorOut)
		{
			*errorOut = unwritableAppDataErrorMessage(historyRoot);
		}
		return {};
	}

	return materializeResolvedSelectionLocked(
		fi, canonicalPath, historyRoot, key, selection, entries, nowMs, errorOut);
}

ProjectStorageLocation ProjectStoragePaths::createUnsavedProjectLocation(
	const QString& dataRootOverride,
	QString* errorOut)
{
	const QString unsavedRoot = unsavedProjectsRoot(dataRootOverride);
	const QString timestamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss"));
	const QString shortId = QUuid::createUuid().toString(QUuid::Id128).left(8);
	const QString dirName = QStringLiteral("Session-%1-%2").arg(timestamp, shortId);
	const QString sessionDir = QDir(unsavedRoot).filePath(dirName);

	if (!QDir().mkpath(sessionDir))
	{
		if (errorOut)
		{
			*errorOut = unwritableAppDataErrorMessage(sessionDir);
		}
		return {};
	}

	ProjectStorageLocation loc;
	loc.directoryName = dirName;
	loc.projectDir = sessionDir;
	loc.historyDir = QDir(sessionDir).filePath(QString::fromLatin1(kHistorySubdirName));
	loc.workingStateFile = QDir(sessionDir).filePath(QString::fromLatin1(kWorkingStateFileName));
	loc.identityFile = QDir(sessionDir).filePath(QString::fromLatin1(kIdentityFileName));
	return loc;
}

ProjectStorageLocation ProjectStoragePaths::rebindProjectPath(
	const QString& oldPath,
	const QString& newPath,
	bool isCopyOrSaveAs,
	const QString& dataRootOverride,
	QString* errorOut)
{
	if (newPath.isEmpty())
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("New project file path cannot be empty.");
		}
		return {};
	}

	if (isCopyOrSaveAs || oldPath.isEmpty())
	{
		return resolveForProject(newPath, dataRootOverride, errorOut);
	}

	const QString oldKey = normalizeProjectPathKey(oldPath);
	const QString newKey = normalizeProjectPathKey(newPath);
	if (oldKey == newKey)
	{
		return resolveForProject(newPath, dataRootOverride, errorOut);
	}

	const QFileInfo newFi(newPath);
	const QString newCanonical = newFi.canonicalFilePath().isEmpty()
		? QDir::cleanPath(newFi.absoluteFilePath())
		: newFi.canonicalFilePath();
	const QString historyRoot = projectHistoryRoot(dataRootOverride);
	const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();

	std::lock_guard<std::mutex> lock(g_registryMutex);
	if (!QDir().mkpath(historyRoot))
	{
		if (errorOut)
		{
			*errorOut = unwritableAppDataErrorMessage(historyRoot);
		}
		return {};
	}

	QMap<QString, RegistryEntry> entries = loadRegistryAndRecoverLocked(historyRoot, { oldKey, newKey });
	if (!entries.contains(oldKey) || entries.contains(newKey))
	{
		// Fall through to standard resolution if old entry does not exist
		// or new path already owns a distinct entry.
		const bool existsNew = entries.contains(newKey);
		if (existsNew)
		{
			RegistryEntry entry = entries.value(newKey);
			entry.canonicalPath = newCanonical;
			entry.updatedAtMs = nowMs;
			entries.insert(newKey, entry);
			saveRegistryLocked(historyRoot, entries, nullptr);
			return buildLocation(historyRoot, entry.directoryName, newKey);
		}
		RegistryEntry entry;
		entry.directoryName = allocateUniqueDirectoryName(newCanonical, historyRoot, entries);
		entry.canonicalPath = newCanonical;
		entry.displayName = newFi.completeBaseName().isEmpty()
			? QStringLiteral("Project")
			: newFi.completeBaseName();
		entry.createdAtMs = nowMs;
		entry.updatedAtMs = nowMs;
		const ProjectStorageLocation loc = buildLocation(historyRoot, entry.directoryName, newKey);
		if (!QDir().mkpath(loc.projectDir)
			|| !writeJsonAtomically(loc.identityFile, identityToJson(newKey, entry), errorOut))
		{
			return {};
		}
		entries.insert(newKey, entry);
		if (!saveRegistryLocked(historyRoot, entries, errorOut))
		{
			return {};
		}
		return loc;
	}

	RegistryEntry entry = entries.take(oldKey);
	entry.canonicalPath = newCanonical;
	entry.displayName = newFi.completeBaseName().isEmpty()
		? entry.displayName
		: newFi.completeBaseName();
	entry.updatedAtMs = nowMs;

	const ProjectStorageLocation loc = buildLocation(historyRoot, entry.directoryName, newKey);
	if (!writeJsonAtomically(loc.identityFile, identityToJson(newKey, entry), errorOut))
	{
		return {};
	}

	entries.insert(newKey, entry);
	if (!saveRegistryLocked(historyRoot, entries, errorOut))
	{
		return {};
	}
	return loc;
}

QStringList ProjectStoragePaths::listProjectWorkingStateFiles(const QString& dataRootOverride)
{
	QStringList results;
	QSet<QString> seen;

	auto addIfValid = [&](const QString& path) {
		const QString clean = QDir::cleanPath(path);
		if (!seen.contains(clean) && QFileInfo::exists(clean))
		{
			seen.insert(clean);
			results.append(clean);
		}
	};

	const QString historyRoot = projectHistoryRoot(dataRootOverride);
	const QDir rootDir(historyRoot);
	if (rootDir.exists())
	{
		const QStringList subdirs = rootDir.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
		for (const QString& sub : subdirs)
		{
			if (sub.compare(QLatin1String(kUnsavedFolderName), Qt::CaseInsensitive) == 0)
			{
				continue;
			}
			addIfValid(rootDir.filePath(QStringLiteral("%1/%2").arg(sub, QLatin1String(kWorkingStateFileName))));
		}
	}

	const QString unsavedRoot = unsavedProjectsRoot(dataRootOverride);
	const QDir unsavedDir(unsavedRoot);
	if (unsavedDir.exists())
	{
		const QStringList sessionDirs = unsavedDir.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
		for (const QString& sub : sessionDirs)
		{
			addIfValid(unsavedDir.filePath(QStringLiteral("%1/%2").arg(sub, QLatin1String(kWorkingStateFileName))));
		}
	}

	// Legacy discovery: check flat working-state/*.sqlite if present.
	auto scanLegacyDir = [&](const QString& legacyDirPath) {
		const QDir legacyDir(legacyDirPath);
		if (!legacyDir.exists())
		{
			return;
		}
		for (const QString& fileName : legacyDir.entryList(QStringList{ QStringLiteral("*.sqlite") }, QDir::Files))
		{
			addIfValid(legacyDir.absoluteFilePath(fileName));
		}
	};

	if (!dataRootOverride.isEmpty())
	{
		scanLegacyDir(dataRootOverride);
		scanLegacyDir(QDir(dataRootOverride).filePath(QStringLiteral("working-state")));
	}
	else if (ProjectStoragePaths::dataRootOverride().isEmpty() && ConfigManager::inst() != nullptr)
	{
		scanLegacyDir(QDir::cleanPath(ConfigManager::inst()->workingDir() + QStringLiteral("working-state")));
	}

	return results;
}

QString ProjectStoragePaths::legacyHistoryPathForProject(const QString& projectFilePath)
{
	if (projectFilePath.isEmpty())
	{
		return {};
	}
	const QFileInfo info(projectFilePath);
	const QString canonicalDir = info.absolutePath();
	const QString normalizedPath = QDir::cleanPath(info.absoluteFilePath());
	const QString baseName = info.completeBaseName().isEmpty()
		? QStringLiteral("project")
		: info.completeBaseName();
	const QByteArray digest = QCryptographicHash::hash(
		normalizedPath.toUtf8(),
		QCryptographicHash::Sha256).toHex().left(12);
	QString slug;
	slug.reserve(baseName.size());
	for (const QChar ch : baseName.toLower())
	{
		if (ch.isLetterOrNumber() || ch == QLatin1Char('-') || ch == QLatin1Char('_'))
		{
			slug.append(ch);
		}
		else
		{
			slug.append(QLatin1Char('-'));
		}
	}
	while (slug.contains(QStringLiteral("--")))
	{
		slug.replace(QStringLiteral("--"), QStringLiteral("-"));
	}
	slug = slug.trimmed();
	if (slug.isEmpty())
	{
		slug = QStringLiteral("project");
	}
	const QString projectKey = QStringLiteral("%1-%2").arg(slug, QString::fromLatin1(digest));
	return QDir(canonicalDir).filePath(QStringLiteral(".mxm-history/%1").arg(projectKey));
}

QString ProjectStoragePaths::legacyWorkingStatePathForProject(
	const QString& projectFilePath,
	const QString& legacyWorkingStateDir)
{
	if (projectFilePath.isEmpty())
	{
		return {};
	}
	QString baseDir = legacyWorkingStateDir;
	if (baseDir.isEmpty())
	{
		if (ConfigManager::inst() == nullptr)
		{
			return {};
		}
		baseDir = QDir::cleanPath(ConfigManager::inst()->workingDir() + QStringLiteral("working-state"));
	}
	const QFileInfo info(projectFilePath);
	const QString canonical = info.canonicalFilePath();
	const QString key = canonical.isEmpty() ? QDir::cleanPath(info.absoluteFilePath()) : canonical;
	const QString hash = QString::fromLatin1(
		QCryptographicHash::hash(key.toUtf8(), QCryptographicHash::Sha256).toHex().left(24));
	return QDir(baseDir).filePath(QStringLiteral("project-%1.sqlite").arg(hash));
}

LegacyMigrationResult ProjectStoragePaths::migrateLegacyStorageIfNeeded(
	const QString& projectFilePath,
	const ProjectStorageLocation& target,
	const HistoryVerifier& historyVerifier,
	const QString& legacyWorkingStateDir)
{
	LegacyMigrationResult result;
	if (projectFilePath.isEmpty() || !target.isValid())
	{
		return result;
	}

	auto verifyHistory = [&](const QString& repoPath) -> bool {
		if (historyVerifier)
		{
			return historyVerifier(repoPath);
		}
		return looksLikeGitRepository(repoPath);
	};

	// 1. Migrate legacy adjacent .mxm-history/<slug>-<hash> repository if needed.
	const QString stagingHistoryDir = target.projectDir + QStringLiteral("/history.migrating");
	if (QFileInfo::exists(stagingHistoryDir))
	{
		QDir(stagingHistoryDir).removeRecursively();
	}

	if (!verifyHistory(target.historyDir))
	{
		const QString legacyRepo = legacyHistoryPathForProject(projectFilePath);
		if (!legacyRepo.isEmpty() && QFileInfo(legacyRepo).isDir() && verifyHistory(legacyRepo))
		{
			QString copyErr;
			if (!copyDirectoryRecursively(legacyRepo, stagingHistoryDir, &copyErr))
			{
				QDir(stagingHistoryDir).removeRecursively();
				result.ok = false;
				result.developerDiagnostic = copyErr;
				result.userErrorMessage = unwritableAppDataErrorMessage(target.projectDir);
				return result;
			}

			if (!verifyHistory(stagingHistoryDir))
			{
				QDir(stagingHistoryDir).removeRecursively();
				result.ok = false;
				result.developerDiagnostic = QStringLiteral("Staged history failed verification: %1").arg(stagingHistoryDir);
				result.userErrorMessage = QStringLiteral(
					"Existing Project History could not be copied safely to MXM's application data folder.");
				return result;
			}

			if (QFileInfo::exists(target.historyDir))
			{
				QDir(target.historyDir).removeRecursively();
			}

			if (!QDir().rename(stagingHistoryDir, target.historyDir))
			{
				QDir(stagingHistoryDir).removeRecursively();
				result.ok = false;
				result.developerDiagnostic = QStringLiteral("Failed to rename %1 to %2").arg(stagingHistoryDir, target.historyDir);
				result.userErrorMessage = unwritableAppDataErrorMessage(target.projectDir);
				return result;
			}

			// Non-destructive retirement: mark migrated if writable, ignore failure on read-only source dirs.
			tryWriteMigratedMarker(legacyRepo, target.historyDir);
			result.migratedHistory = true;
		}
	}

	// 2. Migrate legacy working-state/project-<hash>.sqlite (including WAL/SHM) if needed.
	const QString stagingDbPath = target.workingStateFile + QStringLiteral(".migrating");
	if (QFileInfo::exists(stagingDbPath)
		|| QFileInfo::exists(stagingDbPath + QStringLiteral("-wal"))
		|| QFileInfo::exists(stagingDbPath + QStringLiteral("-shm")))
	{
		removeSqliteSidecars(stagingDbPath);
	}

	if (!QFileInfo::exists(target.workingStateFile))
	{
		const QString legacyDbPath = legacyWorkingStatePathForProject(projectFilePath, legacyWorkingStateDir);
		if (!legacyDbPath.isEmpty() && QFileInfo::exists(legacyDbPath))
		{
			if (!QDir().mkpath(target.projectDir))
			{
				result.ok = false;
				result.developerDiagnostic = QStringLiteral("Cannot create target dir: %1").arg(target.projectDir);
				result.userErrorMessage = unwritableAppDataErrorMessage(target.projectDir);
				return result;
			}

			auto copyWritable = [](const QString& src, const QString& dst) -> bool {
				QFile::remove(dst);
				if (!QFile::copy(src, dst))
				{
					return false;
				}
				QFile f(dst);
				f.setPermissions(f.permissions() | QFileDevice::ReadOwner | QFileDevice::WriteOwner);
				return true;
			};

			if (!copyWritable(legacyDbPath, stagingDbPath))
			{
				removeSqliteSidecars(stagingDbPath);
				result.ok = false;
				result.developerDiagnostic = QStringLiteral("Failed to copy legacy DB %1").arg(legacyDbPath);
				result.userErrorMessage = unwritableAppDataErrorMessage(target.projectDir);
				return result;
			}

			const QString legacyWal = legacyDbPath + QStringLiteral("-wal");
			if (QFileInfo::exists(legacyWal))
			{
				copyWritable(legacyWal, stagingDbPath + QStringLiteral("-wal"));
			}
			const QString legacyShm = legacyDbPath + QStringLiteral("-shm");
			if (QFileInfo::exists(legacyShm))
			{
				copyWritable(legacyShm, stagingDbPath + QStringLiteral("-shm"));
			}

			// Checkpoint WAL and verify integrity on the staged copy before promoting.
			bool dbVerified = false;
			const QString connName = uniqueMigrationConnectionName();
			{
				QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connName);
				db.setDatabaseName(stagingDbPath);
				if (db.open())
				{
					{
						QSqlQuery cp(db);
						cp.exec(QStringLiteral("PRAGMA wal_checkpoint(TRUNCATE);"));
					}
					{
						QSqlQuery check(db);
						if (check.exec(QStringLiteral("PRAGMA quick_check;")) && check.next())
						{
							dbVerified = check.value(0).toString().compare(
								QStringLiteral("ok"), Qt::CaseInsensitive) == 0;
						}
					}
					db.close();
				}
			}
			QSqlDatabase::removeDatabase(connName);

			// Remove staged WAL/SHM after checkpoint.
			QFile::remove(stagingDbPath + QStringLiteral("-wal"));
			QFile::remove(stagingDbPath + QStringLiteral("-shm"));

			if (!dbVerified)
			{
				removeSqliteSidecars(stagingDbPath);
				result.ok = false;
				result.developerDiagnostic = QStringLiteral("Staged working state failed integrity check: %1").arg(stagingDbPath);
				result.userErrorMessage = QStringLiteral(
					"Existing recovery state could not be verified during migration to MXM's application data folder.");
				return result;
			}

			if (!QFile::rename(stagingDbPath, target.workingStateFile))
			{
				removeSqliteSidecars(stagingDbPath);
				result.ok = false;
				result.developerDiagnostic = QStringLiteral("Failed to rename %1 to %2").arg(stagingDbPath, target.workingStateFile);
				result.userErrorMessage = unwritableAppDataErrorMessage(target.projectDir);
				return result;
			}

			result.migratedWorkingState = true;
		}
	}

	return result;
}

QString ProjectStoragePaths::unwritableAppDataErrorMessage(const QString& path)
{
	const QString displayPath = path.isEmpty() ? applicationDataRoot() : QDir::toNativeSeparators(path);
	return QStringLiteral(
		"MXM cannot write to its Project History application data folder (%1). "
		"Check folder permissions and available disk space, then try again.")
		.arg(displayPath);
}

} // namespace mxm
