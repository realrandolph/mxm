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

struct CategoryMeta
{
	std::optional<LibraryCategory> category;
	std::optional<PluginFormat> format;
	const char* key;
	const char* label;
	const char* effectFilterLabel;
};

constexpr CategoryMeta kCategoryMeta[] = {
	{ std::nullopt, PluginFormat::Native, nullptr, "MXM", "MXM" },
	{ std::nullopt, PluginFormat::Ladspa, nullptr, "LADSPA", "LADSPA" },
	{ LibraryCategory::Lv2, PluginFormat::Lv2, "lv2", "LV2", "LV2" },
	{ LibraryCategory::Vst2, PluginFormat::Vst2, "vst2", "VST2", "VST" },
	{ LibraryCategory::Vst3, PluginFormat::Vst3, "vst3", "VST3", "VST3" },
	{ LibraryCategory::Clap, PluginFormat::Clap, "clap", "CLAP", nullptr },
	{ LibraryCategory::Samples, std::nullopt, "samples", QT_TRANSLATE_NOOP("mxm::WorkstationPaths", "Samples"), nullptr },
	{ LibraryCategory::Presets, std::nullopt, "presets", QT_TRANSLATE_NOOP("mxm::WorkstationPaths", "Presets"), nullptr },
	{ LibraryCategory::Projects, std::nullopt, "projects", QT_TRANSLATE_NOOP("mxm::WorkstationPaths", "Projects"), nullptr },
};

const CategoryMeta* findFormatMeta(PluginFormat format)
{
	for (const auto& meta : kCategoryMeta)
		if (meta.format && *meta.format == format) { return &meta; }
	return nullptr;
}

const CategoryMeta* findCategoryMeta(LibraryCategory category)
{
	for (const auto& meta : kCategoryMeta)
		if (meta.category && *meta.category == category) { return &meta; }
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
		return QDir::homePath() + path.mid(1);
	return path;
}

bool endsWithExtension(const QString& name, QLatin1String extension)
{
	return name.endsWith(extension, Qt::CaseInsensitive);
}

bool isPluginBundleName(const QString& name)
{
	return endsWithExtension(name, QLatin1String(".vst3"))
		|| endsWithExtension(name, QLatin1String(".lv2"))
		|| endsWithExtension(name, QLatin1String(".clap"));
}

QString dedupeKeyForNormalized(const QString& normalized)
{
#ifdef MXM_BUILD_WIN32
	return normalized.toLower();
#else
	return normalized;
#endif
}

template <typename Normalizer>
QStringList normalizeAndDeduplicate(const QStringList& paths, Normalizer normalize)
{
	QStringList result;
	QSet<QString> seen;
	for (const QString& raw : paths)
	{
		const QString normalized = normalize(raw);
		if (normalized.isEmpty()) { continue; }
		const QString key = dedupeKeyForNormalized(normalized);
		if (seen.contains(key)) { continue; }
		seen.insert(key);
		result.append(normalized);
	}
	return result;
}

QStringList normalizePathsForCategory(LibraryCategory category, const QStringList& paths)
{
	return normalizeAndDeduplicate(paths, [category](const QString& raw) {
		return WorkstationPaths::normalizeSearchPath(category, raw);
	});
}

struct PathDelta
{
	QStringList added;
	QStringList removed;
	bool isEmpty() const { return added.isEmpty() && removed.isEmpty(); }
};

PathDelta computePathDelta(const QStringList& before, const QStringList& after)
{
	PathDelta delta;
	QSet<QString> beforeKeys;
	for (const QString& p : before)
	{
		const QString key = WorkstationPaths::canonicalDedupeKey(p);
		if (!key.isEmpty()) { beforeKeys.insert(key); }
	}
	QSet<QString> afterKeys;
	for (const QString& p : after)
	{
		const QString key = WorkstationPaths::canonicalDedupeKey(p);
		if (!key.isEmpty()) { afterKeys.insert(key); }
	}
	QSet<QString> seenAdded;
	for (const QString& p : after)
	{
		const QString key = WorkstationPaths::canonicalDedupeKey(p);
		if (!key.isEmpty() && !beforeKeys.contains(key) && !seenAdded.contains(key))
		{
			seenAdded.insert(key);
			delta.added.append(p);
		}
	}
	QSet<QString> seenRemoved;
	for (const QString& p : before)
	{
		const QString key = WorkstationPaths::canonicalDedupeKey(p);
		if (!key.isEmpty() && !afterKeys.contains(key) && !seenRemoved.contains(key))
		{
			seenRemoved.insert(key);
			delta.removed.append(p);
		}
	}
	return delta;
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
	for (const auto& meta : kCategoryMeta)
		if (meta.format) { formats.append(*meta.format); }
	return formats;
}

QString WorkstationPaths::formatLabel(PluginFormat format)
{
	const auto* meta = findFormatMeta(format);
	return meta ? QString::fromLatin1(meta->label) : QStringLiteral("Unknown");
}

QString WorkstationPaths::effectFilterLabel(PluginFormat format)
{
	const auto* meta = findFormatMeta(format);
	return (meta && meta->effectFilterLabel)
		? QString::fromLatin1(meta->effectFilterLabel) : QString();
}

std::optional<PluginFormat> WorkstationPaths::formatForLibraryCategory(LibraryCategory category)
{
	const auto* meta = findCategoryMeta(category);
	return (meta && meta->format) ? std::optional<PluginFormat>(*meta->format) : std::nullopt;
}

QString WorkstationPaths::categoryKey(LibraryCategory category)
{
	const auto* meta = findCategoryMeta(category);
	return (meta && meta->key) ? QString::fromLatin1(meta->key) : QStringLiteral("samples");
}

QString WorkstationPaths::categoryLabel(LibraryCategory category)
{
	const auto* meta = findCategoryMeta(category);
	return meta ? tr(meta->label) : tr("Library");
}

bool WorkstationPaths::isPluginCategory(LibraryCategory category)
{
	const auto* meta = findCategoryMeta(category);
	return meta && meta->format.has_value();
}

QString WorkstationPaths::configItemName(LibraryCategory category)
{
	return QStringLiteral("additional_") + categoryKey(category);
}

QString WorkstationPaths::normalizePath(const QString& path)
{
	const QString trimmed = expandLeadingTilde(path.trimmed());
	if (trimmed.isEmpty()) { return {}; }
	const QFileInfo fi(trimmed);
	const QString canonical = fi.canonicalFilePath();
	return QDir::cleanPath(canonical.isEmpty() ? fi.absoluteFilePath() : canonical);
}

QString WorkstationPaths::normalizeSearchPath(LibraryCategory category, const QString& path)
{
	QString raw = QDir::cleanPath(expandLeadingTilde(path.trimmed()));
	if (raw.isEmpty() || raw == QStringLiteral(".")) { return {}; }
	if (category == LibraryCategory::Lv2)
	{
		const QFileInfo fi(raw);
		if (fi.fileName().endsWith(QStringLiteral(".lv2"), Qt::CaseInsensitive))
			raw = fi.absolutePath();
	}
	return normalizePath(raw);
}

QString WorkstationPaths::canonicalDedupeKey(const QString& path)
{
	return dedupeKeyForNormalized(normalizePath(path));
}

QStringList WorkstationPaths::deduplicatePaths(const QStringList& paths)
{
	return normalizeAndDeduplicate(paths, [](const QString& raw) {
		return WorkstationPaths::normalizePath(raw);
	});
}

QString WorkstationPaths::resolveVst2Path(const QString& path)
{
	if (path.isEmpty() || !QFileInfo(path).isRelative()) { return path; }
	const auto* cfg = ConfigManager::inst();
	if (!cfg || cfg->vstDir().isEmpty()) { return path; }
	return QDir(cfg->vstDir()).filePath(path);
}

QList<LibraryCategory> WorkstationPaths::detectPluginFormatsInDirectory(const QString& directory)
{
	QList<LibraryCategory> formats;
	const QString normalized = normalizePath(directory);
	const QFileInfo rootInfo(normalized);
	if (!rootInfo.exists() || !rootInfo.isDir()) { return formats; }
	const QString selectedName = QFileInfo(
		QDir::cleanPath(expandLeadingTilde(directory.trimmed()))).fileName();
	if (endsWithExtension(rootInfo.fileName(), QLatin1String(".lv2"))
		|| endsWithExtension(selectedName, QLatin1String(".lv2")))
		return { LibraryCategory::Lv2 };

	bool hasVst3 = endsWithExtension(rootInfo.fileName(), QLatin1String(".vst3"));
	bool hasLv2 = false;
	bool hasClap = false;
	bool hasVst2 = false;
	auto inspectEntry = [&](const QFileInfo& fi) {
		const QString name = fi.fileName();
		hasVst3 = hasVst3 || endsWithExtension(name, QLatin1String(".vst3"));
		hasLv2 = hasLv2 || endsWithExtension(name, QLatin1String(".lv2"))
			|| (fi.isFile() && name.compare(QStringLiteral("manifest.ttl"), Qt::CaseInsensitive) == 0);
		hasClap = hasClap || endsWithExtension(name, QLatin1String(".clap"));
		hasVst2 = hasVst2 || (fi.isFile()
			&& (endsWithExtension(name, QLatin1String(".dll"))
				|| endsWithExtension(name, QLatin1String(".so"))));
	};

	const QDir dir(normalized);
	for (const QFileInfo& entry : dir.entryInfoList(QDir::Dirs | QDir::Files | QDir::NoDotAndDotDot))
	{
		inspectEntry(entry);
		if (entry.isDir() && !isPluginBundleName(entry.fileName()))
		{
			for (const QFileInfo& subEntry : QDir(entry.absoluteFilePath())
				.entryInfoList(QDir::Dirs | QDir::Files | QDir::NoDotAndDotDot))
				inspectEntry(subEntry);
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
	const auto* cfg = ConfigManager::inst();
	const QString home = QDir::homePath();
	QStringList paths;
	if (category == LibraryCategory::Samples || category == LibraryCategory::Presets
		|| category == LibraryCategory::Projects)
	{
		if (!cfg) { return {}; }
		if (category == LibraryCategory::Samples)
			return deduplicatePaths({ cfg->userSamplesDir(), cfg->factorySamplesDir() });
		if (category == LibraryCategory::Presets)
			return deduplicatePaths({ cfg->userPresetsDir(), cfg->factoryPresetsDir() });
		return deduplicatePaths({ cfg->userProjectsDir(), cfg->factoryProjectsDir() });
	}
	if (category == LibraryCategory::Vst2 && cfg && !cfg->vstDir().isEmpty())
		paths << cfg->vstDir();

#ifdef MXM_BUILD_WIN32
	auto appendEnvDir = [&](const char* envName, const char* suffix) {
		if (const char* value = std::getenv(envName))
			paths << QString::fromLocal8Bit(value) + QLatin1String(suffix);
	};
	switch (category)
	{
		case LibraryCategory::Vst2:
			if (const char* pf = std::getenv("ProgramFiles"))
			{
				const QString base = QString::fromLocal8Bit(pf);
				paths << base + QStringLiteral("/VstPlugins")
				      << base + QStringLiteral("/Steinberg/VstPlugins")
				      << base + QStringLiteral("/Common Files/VST2");
			}
			break;
		case LibraryCategory::Vst3:
			appendEnvDir("CommonProgramFiles", "/VST3");
			appendEnvDir("LOCALAPPDATA", "/Programs/Common/VST3");
			break;
		case LibraryCategory::Lv2:
			appendEnvDir("APPDATA", "/LV2");
			appendEnvDir("COMMONPROGRAMFILES", "/LV2");
			break;
		case LibraryCategory::Clap:
			appendEnvDir("CommonProgramFiles", "/CLAP");
			appendEnvDir("LOCALAPPDATA", "/Programs/Common/CLAP");
			break;
		default: break;
	}
#else
	const char* subdir = nullptr;
	switch (category)
	{
		case LibraryCategory::Vst2: subdir = "VST"; break;
		case LibraryCategory::Vst3: subdir = "VST3"; break;
		case LibraryCategory::Lv2: subdir = "LV2"; break;
		case LibraryCategory::Clap: subdir = "CLAP"; break;
		default: break;
	}
	if (subdir != nullptr)
	{
#ifdef MXM_BUILD_APPLE
		const QString relative = QStringLiteral("Library/Audio/Plug-Ins/") + QLatin1String(subdir);
		paths << home + QLatin1Char('/') + relative << QStringLiteral("/") + relative;
#else
		const QString name = QString::fromLatin1(subdir).toLower();
		paths << home + QStringLiteral("/.") + name
		      << QStringLiteral("/usr/local/lib/") + name
		      << QStringLiteral("/usr/lib/") + name;
		if (category == LibraryCategory::Vst2)
			paths << QStringLiteral("/usr/lib/lxvst");
#endif
	}
#endif
	return deduplicatePaths(paths);
}

QStringList WorkstationPaths::environmentPaths(LibraryCategory category) const
{
	switch (category)
	{
		case LibraryCategory::Vst2: return deduplicatePaths(splitEnvPaths("VST_PATH") + splitEnvPaths("LXVST_PATH"));
		case LibraryCategory::Vst3: return deduplicatePaths(splitEnvPaths("VST3_PATH"));
		case LibraryCategory::Lv2: return deduplicatePaths(splitEnvPaths("LV2_PATH"));
		case LibraryCategory::Clap: return deduplicatePaths(splitEnvPaths("CLAP_PATH"));
		default: return {};
	}
}

QStringList WorkstationPaths::additionalPaths(LibraryCategory category) const
{
	const auto* cfg = ConfigManager::inst();
	if (!cfg) { return {}; }
	const QString raw = cfg->value(QStringLiteral("paths"), configItemName(category));
	if (raw.isEmpty()) { return {}; }
	return normalizePathsForCategory(category,
		raw.split(QDir::listSeparator(), Qt::SkipEmptyParts));
}

QStringList WorkstationPaths::resolvedPaths(LibraryCategory category, bool existingOnly) const
{
	QStringList combined;
	// CI/controlled environments can isolate VST3 discovery to VST3_PATH alone.
	const bool vst3EnvOnly = (category == LibraryCategory::Vst3) && std::getenv("MXM_VST3_PATH_ONLY");
	if (!vst3EnvOnly) { combined << standardPaths(category); }
	combined << environmentPaths(category);
	if (!vst3EnvOnly) { combined << additionalPaths(category); }
	const QStringList unique = deduplicatePaths(combined);
	if (!existingOnly) { return unique; }

	QStringList existing;
	for (const QString& p : unique)
	{
		const QFileInfo fi(p);
		if (fi.exists() && fi.isDir() && fi.isReadable()) { existing.append(p); }
	}
	return existing;
}

bool WorkstationPaths::addAdditionalPath(LibraryCategory category, const QString& path)
{
	return addAdditionalPaths(category, { path });
}

bool WorkstationPaths::addAdditionalPaths(LibraryCategory category, const QStringList& paths)
{
	const QStringList current = additionalPaths(category);
	const QStringList updated = normalizePathsForCategory(category, current + paths);
	if (updated.size() == current.size()) { return false; }
	setAdditionalPaths(category, updated);
	return true;
}

bool WorkstationPaths::removeAdditionalPath(LibraryCategory category, const QString& path)
{
	const QString normalized = normalizeSearchPath(category, path);
	if (normalized.isEmpty()) { return false; }
	const QString removeKey = dedupeKeyForNormalized(normalized);
	QStringList updated;
	bool removed = false;
	for (const QString& existing : additionalPaths(category))
	{
		if (dedupeKeyForNormalized(existing) == removeKey) { removed = true; continue; }
		updated.append(existing);
	}
	if (!removed) { return false; }
	setAdditionalPaths(category, updated);
	return true;
}

void WorkstationPaths::setAdditionalPaths(LibraryCategory category, const QStringList& paths)
{
	setAdditionalPathsBatch({{category, paths}}, true);
}

QList<LibraryCategory> WorkstationPaths::setAdditionalPathsBatch(
	const QMap<LibraryCategory, QStringList>& updates, bool saveConfig)
{
	QList<LibraryCategory> changed;
	QList<LibraryCategory> changedPlugins;
	QList<QPair<LibraryCategory, PathDelta>> deltas;
	auto* cfg = ConfigManager::inst();
	for (auto it = updates.cbegin(); it != updates.cend(); ++it)
	{
		const LibraryCategory category = it.key();
		const QStringList oldAdditional = additionalPaths(category);
		const QStringList cleaned = normalizePathsForCategory(category, it.value());
		if (cleaned == oldAdditional) { continue; }
		const QStringList oldResolved = resolvedPaths(category, false);
		if (cfg != nullptr)
		{
			cfg->setValue(QStringLiteral("paths"), configItemName(category),
				cleaned.join(QDir::listSeparator()));
		}
		const QStringList newResolved = resolvedPaths(category, false);
		PathDelta delta = computePathDelta(oldResolved, newResolved);
		if (!delta.isEmpty())
		{
			deltas.append({ category, std::move(delta) });
		}
		changed.append(category);
		if (isPluginCategory(category)) { changedPlugins.append(category); }
	}
	if (changed.isEmpty()) { return changed; }

	if (saveConfig && cfg != nullptr) { cfg->saveConfigFile(); }

	for (const auto& [category, delta] : deltas)
	{
		emit pathsDelta(category, delta.added, delta.removed);
	}
	for (LibraryCategory category : changed)
	{
		if (!isPluginCategory(category)) { emit pathsChanged(category); }
	}
	if (changedPlugins.size() == 1)
	{
		emit pathsChanged(changedPlugins.front());
	}
	else if (changedPlugins.size() > 1)
	{
		emit pluginPathsChanged();
	}
	return changed;
}

} // namespace mxm
