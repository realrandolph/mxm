/*
 * WorkstationPaths.cpp - Canonical workstation library & plugin search path service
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

#include "WorkstationPaths.h"

#include <cstdlib>

#include <QDir>
#include <QFileInfo>
#include <QSet>

#include "ConfigManager.h"

namespace mxm
{

namespace
{

struct PluginFormatInfo
{
	PluginFormat format;
	const char* label;
	const char* effectFilterLabel;
	const char* categoryKey;
	std::optional<LibraryCategory> category;
};

constexpr PluginFormatInfo kPluginFormatInfo[] = {
	{ PluginFormat::Native, "MXM", "MXM", nullptr, std::nullopt },
	{ PluginFormat::Ladspa, "LADSPA", "LADSPA", nullptr, std::nullopt },
	{ PluginFormat::Lv2, "LV2", "LV2", "lv2", LibraryCategory::Lv2 },
	{ PluginFormat::Vst2, "VST2", "VST", "vst2", LibraryCategory::Vst2 },
	{ PluginFormat::Vst3, "VST3", "VST3", "vst3", LibraryCategory::Vst3 },
	{ PluginFormat::Clap, "CLAP", nullptr, "clap", LibraryCategory::Clap },
};

const PluginFormatInfo* findPluginFormatInfo(PluginFormat format)
{
	for (const auto& info : kPluginFormatInfo)
		if (info.format == format) { return &info; }
	return nullptr;
}

const PluginFormatInfo* findPluginCategoryInfo(LibraryCategory category)
{
	for (const auto& info : kPluginFormatInfo)
		if (info.category && *info.category == category) { return &info; }
	return nullptr;
}

QStringList splitEnvPaths(const char* envName)
{
	const char* raw = std::getenv(envName);
	if (!raw || !*raw) { return {}; }
	return QString::fromLocal8Bit(raw).split(QDir::listSeparator(), Qt::SkipEmptyParts);
}

QString expandLeadingTilde(const QString& path)
{
	if (path == QStringLiteral("~")) { return QDir::homePath(); }
	if (path.startsWith(QStringLiteral("~/")) || path.startsWith(QStringLiteral("~\\")))
	{
		return QDir::homePath() + path.mid(1);
	}
	return path;
}

QStringList normalizeAndDeduplicateForCategory(LibraryCategory category, const QStringList& paths)
{
	QStringList result;
	QSet<QString> seen;
	for (const QString& raw : paths)
	{
		const QString normalized = WorkstationPaths::normalizeSearchPath(category, raw);
		if (normalized.isEmpty()) { continue; }
		const QString key = WorkstationPaths::canonicalDedupeKey(normalized);
		if (seen.contains(key)) { continue; }
		seen.insert(key);
		result.append(normalized);
	}
	return result;
}

} // namespace

WorkstationPaths& WorkstationPaths::instance()
{
	static WorkstationPaths s_instance;
	return s_instance;
}

WorkstationPaths::WorkstationPaths(QObject* parent)
	: QObject(parent)
{
}

QList<PluginFormat> WorkstationPaths::pluginFormats()
{
	QList<PluginFormat> formats;
	for (const auto& info : kPluginFormatInfo) { formats.append(info.format); }
	return formats;
}

QString WorkstationPaths::formatLabel(PluginFormat format)
{
	const auto* info = findPluginFormatInfo(format);
	return info ? QString::fromLatin1(info->label) : QStringLiteral("Unknown");
}

QString WorkstationPaths::effectFilterLabel(PluginFormat format)
{
	const auto* info = findPluginFormatInfo(format);
	return (info && info->effectFilterLabel)
		? QString::fromLatin1(info->effectFilterLabel) : QString();
}

std::optional<PluginFormat> WorkstationPaths::formatForLibraryCategory(LibraryCategory category)
{
	const auto* info = findPluginCategoryInfo(category);
	return info ? std::optional<PluginFormat>(info->format) : std::nullopt;
}

QString WorkstationPaths::categoryKey(LibraryCategory category)
{
	if (const auto* info = findPluginCategoryInfo(category))
	{
		return QString::fromLatin1(info->categoryKey);
	}
	switch (category)
	{
		case LibraryCategory::Samples: return QStringLiteral("samples");
		case LibraryCategory::Presets: return QStringLiteral("presets");
		case LibraryCategory::Projects: return QStringLiteral("projects");
		default: return QStringLiteral("samples");
	}
}

QString WorkstationPaths::categoryLabel(LibraryCategory category)
{
	if (const auto* info = findPluginCategoryInfo(category)) { return tr(info->label); }
	switch (category)
	{
		case LibraryCategory::Samples: return tr("Samples");
		case LibraryCategory::Presets: return tr("Presets");
		case LibraryCategory::Projects: return tr("Projects");
		default: return tr("Library");
	}
}

bool WorkstationPaths::isPluginCategory(LibraryCategory category)
{
	return findPluginCategoryInfo(category) != nullptr;
}

QString WorkstationPaths::configItemName(LibraryCategory category)
{
	return QStringLiteral("additional_") + categoryKey(category);
}

QString WorkstationPaths::normalizePath(const QString& path)
{
	const QString trimmed = expandLeadingTilde(path.trimmed());
	if (trimmed.isEmpty()) { return {}; }

	QFileInfo fi(trimmed);
	const QString canonical = fi.canonicalFilePath();
	if (!canonical.isEmpty())
	{
		return QDir::cleanPath(canonical);
	}
	return QDir::cleanPath(fi.absoluteFilePath());
}

QString WorkstationPaths::normalizeSearchPath(LibraryCategory category, const QString& path)
{
	QString raw = QDir::cleanPath(expandLeadingTilde(path.trimmed()));
	if (raw.isEmpty() || raw == QStringLiteral(".")) { return {}; }
	if (category == LibraryCategory::Lv2)
	{
		const QFileInfo fi(raw);
		if (fi.fileName().endsWith(QStringLiteral(".lv2"), Qt::CaseInsensitive))
		{
			raw = fi.absolutePath();
		}
	}
	return normalizePath(raw);
}

QString WorkstationPaths::canonicalDedupeKey(const QString& path)
{
	const QString normalized = normalizePath(path);
#ifdef MXM_BUILD_WIN32
	return normalized.toLower();
#else
	return normalized;
#endif
}

QStringList WorkstationPaths::deduplicatePaths(const QStringList& paths)
{
	QStringList result;
	QSet<QString> seen;
	for (const QString& raw : paths)
	{
		const QString normalized = normalizePath(raw);
		if (normalized.isEmpty()) { continue; }
		const QString key = canonicalDedupeKey(normalized);
		if (seen.contains(key)) { continue; }
		seen.insert(key);
		result.append(normalized);
	}
	return result;
}

QList<LibraryCategory> WorkstationPaths::detectPluginFormatsInDirectory(const QString& directory)
{
	QList<LibraryCategory> formats;
	const QString normalized = normalizePath(directory);
	QFileInfo rootInfo(normalized);
	if (!rootInfo.exists() || !rootInfo.isDir()) { return formats; }
	const QString selectedName = QFileInfo(
		QDir::cleanPath(expandLeadingTilde(directory.trimmed()))).fileName();
	if (rootInfo.fileName().endsWith(QStringLiteral(".lv2"), Qt::CaseInsensitive)
		|| selectedName.endsWith(QStringLiteral(".lv2"), Qt::CaseInsensitive))
	{
		formats.append(LibraryCategory::Lv2);
		return formats;
	}

	bool hasVst3 = rootInfo.fileName().endsWith(QStringLiteral(".vst3"), Qt::CaseInsensitive);
	bool hasLv2 = false;
	bool hasClap = false;
	bool hasVst2 = false;

	auto inspectEntry = [&](const QFileInfo& fi) {
		const QString name = fi.fileName();
		if (name.endsWith(QStringLiteral(".vst3"), Qt::CaseInsensitive))
		{
			hasVst3 = true;
		}
		else if (name.endsWith(QStringLiteral(".lv2"), Qt::CaseInsensitive)
			|| (fi.isFile() && name.compare(QStringLiteral("manifest.ttl"), Qt::CaseInsensitive) == 0))
		{
			hasLv2 = true;
		}
		else if (name.endsWith(QStringLiteral(".clap"), Qt::CaseInsensitive))
		{
			hasClap = true;
		}
		else if (fi.isFile()
			&& (name.endsWith(QStringLiteral(".dll"), Qt::CaseInsensitive)
				|| name.endsWith(QStringLiteral(".so"), Qt::CaseInsensitive)))
		{
			hasVst2 = true;
		}
	};

	QDir dir(normalized);
	const QFileInfoList topEntries = dir.entryInfoList(QDir::Dirs | QDir::Files | QDir::NoDotAndDotDot);
	for (const QFileInfo& entry : topEntries)
	{
		inspectEntry(entry);
		if (entry.isDir()
			&& !entry.fileName().endsWith(QStringLiteral(".vst3"), Qt::CaseInsensitive)
			&& !entry.fileName().endsWith(QStringLiteral(".lv2"), Qt::CaseInsensitive)
			&& !entry.fileName().endsWith(QStringLiteral(".clap"), Qt::CaseInsensitive))
		{
			QDir sub(entry.absoluteFilePath());
			const QFileInfoList subEntries = sub.entryInfoList(QDir::Dirs | QDir::Files | QDir::NoDotAndDotDot);
			for (const QFileInfo& subEntry : subEntries)
			{
				inspectEntry(subEntry);
			}
		}
	}

	if (hasVst3) { formats.append(LibraryCategory::Vst3); }
	if (hasLv2) { formats.append(LibraryCategory::Lv2); }
	if (hasClap) { formats.append(LibraryCategory::Clap); }
	if (hasVst2) { formats.append(LibraryCategory::Vst2); }
	return formats;
}

QStringList WorkstationPaths::standardPaths(LibraryCategory category) const
{
	QStringList paths;
	const auto* cfg = ConfigManager::inst();
	const QString home = QDir::homePath();

	switch (category)
	{
		case LibraryCategory::Samples:
			if (cfg)
			{
				paths << cfg->userSamplesDir() << cfg->factorySamplesDir();
			}
			break;
		case LibraryCategory::Presets:
			if (cfg)
			{
				paths << cfg->userPresetsDir() << cfg->factoryPresetsDir();
			}
			break;
		case LibraryCategory::Projects:
			if (cfg)
			{
				paths << cfg->userProjectsDir() << cfg->factoryProjectsDir();
			}
			break;
		case LibraryCategory::Vst2:
			if (cfg && !cfg->vstDir().isEmpty())
			{
				paths << cfg->vstDir();
			}
#ifdef MXM_BUILD_WIN32
			if (const char* pf = std::getenv("ProgramFiles"))
			{
				paths << QString::fromLocal8Bit(pf) + QStringLiteral("/VstPlugins")
				      << QString::fromLocal8Bit(pf) + QStringLiteral("/Steinberg/VstPlugins")
				      << QString::fromLocal8Bit(pf) + QStringLiteral("/Common Files/VST2");
			}
#elif defined(MXM_BUILD_APPLE)
			paths << home + QStringLiteral("/Library/Audio/Plug-Ins/VST")
			      << QStringLiteral("/Library/Audio/Plug-Ins/VST");
#else
			paths << home + QStringLiteral("/.vst")
			      << QStringLiteral("/usr/local/lib/vst")
			      << QStringLiteral("/usr/lib/vst")
			      << QStringLiteral("/usr/lib/lxvst");
#endif
			break;
		case LibraryCategory::Vst3:
#ifdef MXM_BUILD_WIN32
			if (const char* pf = std::getenv("CommonProgramFiles"))
			{
				paths << QString::fromLocal8Bit(pf) + QStringLiteral("/VST3");
			}
			if (const char* localAppData = std::getenv("LOCALAPPDATA"))
			{
				paths << QString::fromLocal8Bit(localAppData) + QStringLiteral("/Programs/Common/VST3");
			}
#elif defined(MXM_BUILD_APPLE)
			paths << home + QStringLiteral("/Library/Audio/Plug-Ins/VST3")
			      << QStringLiteral("/Library/Audio/Plug-Ins/VST3");
#else
			paths << home + QStringLiteral("/.vst3")
			      << QStringLiteral("/usr/local/lib/vst3")
			      << QStringLiteral("/usr/lib/vst3");
#endif
			break;
		case LibraryCategory::Lv2:
#ifdef MXM_BUILD_WIN32
			if (const char* appData = std::getenv("APPDATA"))
			{
				paths << QString::fromLocal8Bit(appData) + QStringLiteral("/LV2");
			}
			if (const char* commonPf = std::getenv("COMMONPROGRAMFILES"))
			{
				paths << QString::fromLocal8Bit(commonPf) + QStringLiteral("/LV2");
			}
#elif defined(MXM_BUILD_APPLE)
			paths << home + QStringLiteral("/Library/Audio/Plug-Ins/LV2")
			      << QStringLiteral("/Library/Audio/Plug-Ins/LV2");
#else
			paths << home + QStringLiteral("/.lv2")
			      << QStringLiteral("/usr/local/lib/lv2")
			      << QStringLiteral("/usr/lib/lv2");
#endif
			break;
		case LibraryCategory::Clap:
#ifdef MXM_BUILD_WIN32
			if (const char* commonPf = std::getenv("CommonProgramFiles"))
			{
				paths << QString::fromLocal8Bit(commonPf) + QStringLiteral("/CLAP");
			}
			if (const char* localAppData = std::getenv("LOCALAPPDATA"))
			{
				paths << QString::fromLocal8Bit(localAppData) + QStringLiteral("/Programs/Common/CLAP");
			}
#elif defined(MXM_BUILD_APPLE)
			paths << home + QStringLiteral("/Library/Audio/Plug-Ins/CLAP")
			      << QStringLiteral("/Library/Audio/Plug-Ins/CLAP");
#else
			paths << home + QStringLiteral("/.clap")
			      << QStringLiteral("/usr/local/lib/clap")
			      << QStringLiteral("/usr/lib/clap");
#endif
			break;
	}

	return deduplicatePaths(paths);
}

QStringList WorkstationPaths::environmentPaths(LibraryCategory category) const
{
	switch (category)
	{
		case LibraryCategory::Vst2:
			return deduplicatePaths(splitEnvPaths("VST_PATH") + splitEnvPaths("LXVST_PATH"));
		case LibraryCategory::Vst3:
			return deduplicatePaths(splitEnvPaths("VST3_PATH"));
		case LibraryCategory::Lv2:
			return deduplicatePaths(splitEnvPaths("LV2_PATH"));
		case LibraryCategory::Clap:
			return deduplicatePaths(splitEnvPaths("CLAP_PATH"));
		default:
			return {};
	}
}

QStringList WorkstationPaths::additionalPaths(LibraryCategory category) const
{
	const auto* cfg = ConfigManager::inst();
	if (!cfg) { return {}; }
	const QString raw = cfg->value(QStringLiteral("paths"), configItemName(category));
	if (raw.isEmpty()) { return {}; }
	return normalizeAndDeduplicateForCategory(category,
		raw.split(QDir::listSeparator(), Qt::SkipEmptyParts));
}

QStringList WorkstationPaths::resolvedPaths(LibraryCategory category, bool existingOnly) const
{
	QStringList combined;
	// CI/controlled environments can isolate VST3 discovery to VST3_PATH alone.
	const bool vst3EnvOnly = (category == LibraryCategory::Vst3) && std::getenv("MXM_VST3_PATH_ONLY");
	if (!vst3EnvOnly)
	{
		combined << standardPaths(category);
	}
	combined << environmentPaths(category);
	if (!vst3EnvOnly)
	{
		combined << additionalPaths(category);
	}

	const QStringList unique = deduplicatePaths(combined);
	if (!existingOnly) { return unique; }

	QStringList existing;
	for (const QString& p : unique)
	{
		QFileInfo fi(p);
		if (fi.exists() && fi.isDir() && fi.isReadable())
		{
			existing.append(p);
		}
	}
	return existing;
}

bool WorkstationPaths::addAdditionalPath(LibraryCategory category, const QString& path)
{
	return addAdditionalPaths(category, { path });
}

bool WorkstationPaths::addAdditionalPaths(LibraryCategory category, const QStringList& paths)
{
	QStringList current = additionalPaths(category);
	QSet<QString> existingKeys;
	for (const QString& existing : current)
	{
		existingKeys.insert(canonicalDedupeKey(existing));
	}

	bool changed = false;
	for (const QString& path : paths)
	{
		const QString normalized = normalizeSearchPath(category, path);
		if (normalized.isEmpty()) { continue; }
		const QString key = canonicalDedupeKey(normalized);
		if (key.isEmpty() || existingKeys.contains(key)) { continue; }
		existingKeys.insert(key);
		current.append(normalized);
		changed = true;
	}
	if (!changed) { return false; }
	setAdditionalPaths(category, current);
	return true;
}

bool WorkstationPaths::removeAdditionalPath(LibraryCategory category, const QString& path)
{
	const QString removeKey = canonicalDedupeKey(normalizeSearchPath(category, path));
	if (removeKey.isEmpty()) { return false; }

	QStringList current = additionalPaths(category);
	QStringList updated;
	bool removed = false;
	for (const QString& existing : current)
	{
		if (canonicalDedupeKey(existing) == removeKey)
		{
			removed = true;
			continue;
		}
		updated.append(existing);
	}
	if (!removed) { return false; }
	setAdditionalPaths(category, updated);
	return true;
}

void WorkstationPaths::setAdditionalPaths(LibraryCategory category, const QStringList& paths)
{
	const QStringList cleaned = normalizeAndDeduplicateForCategory(category, paths);
	if (cleaned == additionalPaths(category)) { return; }
	if (auto* cfg = ConfigManager::inst())
	{
		cfg->setValue(QStringLiteral("paths"), configItemName(category),
			cleaned.join(QDir::listSeparator()));
		cfg->saveConfigFile();
	}
	emit pathsChanged(category);
}

} // namespace mxm
