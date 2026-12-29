/*
 * WorkstationPaths.h - Canonical workstation library & plugin search path service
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

#ifndef MXM_WORKSTATION_PATHS_H
#define MXM_WORKSTATION_PATHS_H

#include <optional>

#include <QList>
#include <QMap>
#include <QObject>
#include <QString>
#include <QStringList>

#include "mxm_export.h"

namespace mxm
{

enum class PluginFormat
{
	Native,
	Ladspa,
	Lv2,
	Vst2,
	Vst3,
	Clap
};

//! Typed workstation library and plugin search-path categories.
//! These are user/workstation settings, never project-owned assets.
enum class LibraryCategory
{
	Samples,
	Presets,
	Projects,
	Vst2,
	Vst3,
	Lv2,
	Clap
};

//! Single authoritative configuration and path-resolution service shared by
//! Settings -> Paths, browser panels, and plugin discovery providers.
class MXM_EXPORT WorkstationPaths : public QObject
{
	Q_OBJECT
public:
	static WorkstationPaths& instance();

	static QList<PluginFormat> pluginFormats();
	static QString formatLabel(PluginFormat format);
	static QString effectFilterLabel(PluginFormat format);
	static std::optional<PluginFormat> formatForLibraryCategory(LibraryCategory category);
	static QString categoryKey(LibraryCategory category);
	static QString categoryLabel(LibraryCategory category);
	static bool isPluginCategory(LibraryCategory category);

	//! Normalizes a directory path, resolving symlinks when the target exists
	//! and gracefully preserving cleaned absolute paths when missing/unmounted.
	static QString normalizePath(const QString& path);

	//! Returns a canonical comparison key for deduplication across symlinks
	//! and platform case sensitivity rules.
	static QString canonicalDedupeKey(const QString& path);

	//! Resolves a VST2 key path against the configured primary VST directory.
	static QString resolveVst2Path(const QString& path);

	//! Normalizes a user-selected search path for @p category. For LV2, a
	//! selected .lv2 bundle directory is mapped to its parent search root.
	static QString normalizeSearchPath(LibraryCategory category, const QString& path);

	//! Deduplicates a list of paths while preserving deterministic order.
	static QStringList deduplicatePaths(const QStringList& paths);

	//! Inspects a directory (top-level and shallow bundles) to infer which
	//! external plugin format(s) it contains.
	static QList<LibraryCategory> detectPluginFormatsInDirectory(const QString& directory);

	//! Built-in / platform-standard locations for a category.
	//! Never disabled by a blank user configuration.
	QStringList standardPaths(LibraryCategory category) const;

	//! Locations supplied by standard environment variables
	//! (VST_PATH, VST3_PATH, LV2_PATH, CLAP_PATH).
	QStringList environmentPaths(LibraryCategory category) const;

	//! User-configured additional roots persisted in MXM user config.
	QStringList additionalPaths(LibraryCategory category) const;

	//! Deterministic, deduplicated search list combining standard, environment,
	//! and user-configured additional paths. When @p existingOnly is true,
	//! missing/inaccessible directories are skipped gracefully.
	QStringList resolvedPaths(LibraryCategory category, bool existingOnly = false) const;

	//! Adds an additional search root for @p category (no-op if empty or duplicate).
	//! Never creates, modifies, or deletes user files on disk.
	bool addAdditionalPath(LibraryCategory category, const QString& path);

	//! Adds several search roots for @p category in one update (empty/duplicate
	//! paths are skipped). Never creates, modifies, or deletes user files on disk.
	bool addAdditionalPaths(LibraryCategory category, const QStringList& paths);

	//! Removes a user-configured search root for @p category.
	//! Only updates configuration; never deletes or modifies user files on disk.
	bool removeAdditionalPath(LibraryCategory category, const QString& path);

	//! Replaces the persisted user-configured additional roots for @p category.
	void setAdditionalPaths(LibraryCategory category, const QStringList& paths);

	//! Replaces additional roots for multiple categories in one batch, saving
	//! config at most once and coalescing multi-format plugin rescans.
	//! Returns the list of categories whose persisted paths actually changed.
	QList<LibraryCategory> setAdditionalPathsBatch(
		const QMap<LibraryCategory, QStringList>& updates, bool saveConfig = true);

signals:
	void pathsChanged(mxm::LibraryCategory category);
	void pathsDelta(mxm::LibraryCategory category, const QStringList& added, const QStringList& removed);
	void pluginPathsChanged();

private:
	explicit WorkstationPaths(QObject* parent = nullptr);
	static QString configItemName(LibraryCategory category);
};

} // namespace mxm

#endif // MXM_WORKSTATION_PATHS_H
