/*
 * PluginCatalog.h - Unified cross-format plugin catalog, scanning & diagnostics (#3)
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

#ifndef MXM_PLUGIN_CATALOG_H
#define MXM_PLUGIN_CATALOG_H

#include <atomic>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <vector>

#include <QObject>
#include <QString>
#include <QVector>

#include "Plugin.h"
#include "WorkstationPaths.h"
#include "mxm_export.h"

namespace mxm
{

enum class PluginStatus
{
	Available,
	Unavailable,
	Failed,
	Blocked
};

struct PluginCatalogEntry
{
	QString id;
	QString name;
	QString vendor;
	QString category;
	PluginFormat format = PluginFormat::Native;
	Plugin::Type pluginType = Plugin::Type::Undefined;
	PluginStatus status = PluginStatus::Available;
	QString location;
	QString diagnostic;
	QString hostDescriptorName;

	bool isInstrument() const { return pluginType == Plugin::Type::Instrument; }
	bool isEffect() const { return pluginType == Plugin::Type::Effect; }
};

//! Application-core plugin inventory, coordinated scanner, and diagnostics service.
//! Independent of Qt widgets so GUI browsers, headless CLI, and MCP share one source of truth.
class MXM_EXPORT PluginCatalog : public QObject
{
	Q_OBJECT
public:
	//! Callback registered by format hosts (e.g. VST3, future CLAP) to supply
	//! discovered entries and failure diagnostics into the shared catalog.
	//! @p forceRescan requests re-probing search roots from WorkstationPaths.
	using FormatProvider = std::function<void(bool forceRescan, std::vector<PluginCatalogEntry>& out)>;

	//! Callback registered by format hosts to stop background work during
	//! application shutdown before Engine subsystems are torn down.
	using ShutdownHook = std::function<void()>;

	static PluginCatalog& instance();

	static QString formatLabel(PluginFormat format);
	static QString statusLabel(PluginStatus status);
	static std::optional<PluginFormat> formatForLibraryCategory(LibraryCategory category);

	//! Registers a format-specific discovery provider (replaces any prior provider for @p format).
	void registerFormatProvider(PluginFormat format, FormatProvider provider);

	//! Registers a shutdown hook. Runs immediately if shutdown() already happened.
	void registerShutdownHook(ShutdownHook hook);

	//! Runs registered shutdown hooks once, clears providers, and blocks further
	//! scans. Safe to call multiple times.
	void shutdown();

	//! Rebuilds the catalog snapshot from currently cached provider state (fast, non-destructive).
	void refresh();

	//! Runs a coordinated scan/rescan across all formats or a single format,
	//! consuming WorkstationPaths and emitting progress and completion signals.
	void rescan(std::optional<PluginFormat> format = std::nullopt);

	//! Queries catalog entries with optional search text (matches name, vendor, category, format, diagnostic),
	//! type, format, and status filters.
	QVector<PluginCatalogEntry> query(
		const QString& searchText = {},
		std::optional<Plugin::Type> type = std::nullopt,
		std::optional<PluginFormat> format = std::nullopt,
		std::optional<PluginStatus> status = std::nullopt) const;

	//! Returns all Unavailable, Failed, and Blocked entries across all formats.
	QVector<PluginCatalogEntry> diagnostics() const;

	int availableCount() const;
	int diagnosticCount() const;
	bool isScanning() const { return m_scanning.load(std::memory_order_acquire); }

signals:
	void scanStarted();
	void scanProgress(int current, int total, const QString& stage);
	void catalogUpdated();

private:
	explicit PluginCatalog(QObject* parent = nullptr);

	void applyPathsDelta(LibraryCategory category, const QStringList& added, const QStringList& removed);
	void scanInternal(bool forceRescan, std::optional<PluginFormat> targetFormat);
	void collectNativeAndSubPluginEntries(std::vector<PluginCatalogEntry>& out) const;
	void collectLv2Entries(bool forceRescan, std::vector<PluginCatalogEntry>& out) const;
	void collectVst2AndClapPathDiagnostics(std::vector<PluginCatalogEntry>& out) const;
	void collectClapRootEntries(const QString& root, std::vector<PluginCatalogEntry>& out) const;
	bool pruneEntriesForRootsLocked(PluginFormat format, const QStringList& removedRoots);

	mutable std::mutex m_mutex;
	std::map<PluginFormat, FormatProvider> m_providers;
	std::vector<ShutdownHook> m_shutdownHooks;
	std::vector<PluginCatalogEntry> m_entries;
	std::atomic<bool> m_scanning{false};
	bool m_shutdownCompleted = false;
};

} // namespace mxm

#endif // MXM_PLUGIN_CATALOG_H
