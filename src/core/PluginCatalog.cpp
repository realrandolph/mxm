/*
 * PluginCatalog.cpp - Unified cross-format plugin catalog, scanning & diagnostics (#3)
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

#include "PluginCatalog.h"

#include <algorithm>
#include <unordered_set>

#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QUrl>

#include "Engine.h"
#include "Ladspa2MXM.h"
#include "PluginFactory.h"

#ifdef MXM_HAVE_LV2
#include "Lv2Basics.h"
#include "Lv2Manager.h"
#endif

namespace mxm
{

namespace
{

QString categoryForType(Plugin::Type type)
{
	return type == Plugin::Type::Instrument ? PluginCatalog::tr("Instrument") : PluginCatalog::tr("Effect");
}

QString lexicalDedupeKey(const QString& path)
{
	QString cleaned = QDir::cleanPath(path.trimmed());
#ifdef MXM_BUILD_WIN32
	cleaned = cleaned.toLower();
#endif
	return cleaned;
}

bool isPathUnderRootLexical(const QString& candidatePath, const QString& rootPath)
{
	if (candidatePath.isEmpty() || rootPath.isEmpty()) { return false; }
	QString candidate = candidatePath;
	if (candidate.startsWith(QLatin1String("file://"), Qt::CaseInsensitive))
	{
		candidate = QUrl(candidate).toLocalFile();
	}
	const QString normCandidate = lexicalDedupeKey(candidate);
	const QString normRoot = lexicalDedupeKey(rootPath);
	if (normCandidate.isEmpty() || normRoot.isEmpty()) { return false; }
	if (normCandidate == normRoot) { return true; }
	const QString prefix = normRoot.endsWith(QLatin1Char('/'))
		? normRoot : normRoot + QLatin1Char('/');
	return normCandidate.startsWith(prefix);
}

void deduplicateAndSortEntries(std::vector<PluginCatalogEntry>& entries)
{
	std::vector<PluginCatalogEntry> deduplicated;
	deduplicated.reserve(entries.size());
	std::unordered_set<std::string> seenIds;
	for (auto& entry : entries)
	{
		const std::string key = entry.id.toLower().toStdString();
		if (key.empty() || !seenIds.insert(key).second) { continue; }
		deduplicated.push_back(std::move(entry));
	}
	std::sort(deduplicated.begin(), deduplicated.end(),
		[](const PluginCatalogEntry& a, const PluginCatalogEntry& b) {
			const int cmp = QString::compare(a.name, b.name, Qt::CaseInsensitive);
			return cmp != 0 ? cmp < 0 : a.id < b.id;
		});
	entries = std::move(deduplicated);
}

} // namespace

PluginCatalog& PluginCatalog::instance()
{
	static PluginCatalog s_instance;
	return s_instance;
}

PluginCatalog::PluginCatalog(QObject* parent)
	: QObject(parent)
{
	connect(&WorkstationPaths::instance(), &WorkstationPaths::pathsDelta, this,
		[this](LibraryCategory category, const QStringList& added, const QStringList& removed) {
			applyPathsDelta(category, added, removed);
		});
}

QString PluginCatalog::formatLabel(PluginFormat format)
{
	return WorkstationPaths::formatLabel(format);
}

QString PluginCatalog::statusLabel(PluginStatus status)
{
	switch (status)
	{
		case PluginStatus::Available: return tr("Available");
		case PluginStatus::Unavailable: return tr("Unavailable");
		case PluginStatus::Failed: return tr("Failed");
		case PluginStatus::Blocked: return tr("Blocked");
	}
	return tr("Unknown");
}

std::optional<PluginFormat> PluginCatalog::formatForLibraryCategory(LibraryCategory category)
{
	return WorkstationPaths::formatForLibraryCategory(category);
}

void PluginCatalog::registerFormatProvider(PluginFormat format, FormatProvider provider)
{
	std::lock_guard lock(m_mutex);
	if (m_shutdownCompleted) { return; }
	if (provider) { m_providers[format] = std::move(provider); }
	else { m_providers.erase(format); }
}

void PluginCatalog::registerShutdownHook(ShutdownHook hook)
{
	if (!hook) { return; }
	bool runImmediately = false;
	{
		std::lock_guard lock(m_mutex);
		if (m_shutdownCompleted) { runImmediately = true; }
		else { m_shutdownHooks.push_back(std::move(hook)); }
	}
	if (runImmediately) { hook(); }
}

void PluginCatalog::shutdown()
{
	std::vector<ShutdownHook> hooks;
	{
		std::lock_guard lock(m_mutex);
		if (m_shutdownCompleted) { return; }
		m_shutdownCompleted = true;
		hooks = std::move(m_shutdownHooks);
		m_shutdownHooks.clear();
		m_providers.clear();
	}
	for (auto& hook : hooks)
		if (hook) { hook(); }
}

void PluginCatalog::refresh()
{
	scanInternal(false, std::nullopt);
}

void PluginCatalog::rescan(std::optional<PluginFormat> format)
{
	scanInternal(true, format);
}

void PluginCatalog::applyPathsDelta(
	LibraryCategory category, const QStringList& added, const QStringList& removed)
{
	const auto fmt = formatForLibraryCategory(category);
	if (!fmt) { return; }
	if (added.isEmpty() && removed.isEmpty()) { return; }

	bool hasClapProvider = false;
	{
		std::lock_guard lock(m_mutex);
		if (m_shutdownCompleted) { return; }
		hasClapProvider = m_providers.find(PluginFormat::Clap) != m_providers.end();
	}

	if (*fmt == PluginFormat::Clap && !hasClapProvider)
	{
		std::vector<PluginCatalogEntry> addedEntries;
		for (const QString& root : added)
		{
			collectClapRootEntries(root, addedEntries);
		}
		bool changed = false;
		{
			std::lock_guard lock(m_mutex);
			if (m_shutdownCompleted) { return; }
			if (!removed.isEmpty())
			{
				changed = pruneEntriesForRootsLocked(PluginFormat::Clap, removed);
			}
			if (!addedEntries.empty())
			{
				m_entries.insert(m_entries.end(),
					std::make_move_iterator(addedEntries.begin()),
					std::make_move_iterator(addedEntries.end()));
				deduplicateAndSortEntries(m_entries);
				changed = true;
			}
		}
		if (changed) { emit catalogUpdated(); }
		return;
	}

	if (added.isEmpty() && !removed.isEmpty())
	{
		bool changed = false;
		{
			std::lock_guard lock(m_mutex);
			if (m_shutdownCompleted) { return; }
			changed = pruneEntriesForRootsLocked(*fmt, removed);
		}
		if (changed) { emit catalogUpdated(); }
		return;
	}

	rescan(*fmt);
}

bool PluginCatalog::pruneEntriesForRootsLocked(PluginFormat format, const QStringList& removedRoots)
{
	const QString fmtKey = formatLabel(format).toLower();
	const QString missingPrefix = QStringLiteral("missing-root:%1:").arg(fmtKey);
	const std::size_t beforeCount = m_entries.size();
	m_entries.erase(
		std::remove_if(m_entries.begin(), m_entries.end(),
			[&](const PluginCatalogEntry& entry) {
				if (entry.format != format) { return false; }
				const bool isMissingRoot = entry.id.startsWith(missingPrefix);
				const bool isClapEntry = (format == PluginFormat::Clap)
					&& entry.id.startsWith(QLatin1String("clap:"));
				if (!isMissingRoot && !isClapEntry && entry.location.isEmpty()) { return false; }
				for (const QString& root : removedRoots)
				{
					if (isMissingRoot && entry.id == missingPrefix + lexicalDedupeKey(root))
					{
						return true;
					}
					if (isPathUnderRootLexical(entry.location, root))
					{
						return true;
					}
				}
				return false;
			}),
		m_entries.end());
	return m_entries.size() != beforeCount;
}

void PluginCatalog::scanInternal(bool forceRescan, std::optional<PluginFormat> targetFormat)
{
	{
		std::lock_guard lock(m_mutex);
		if (m_shutdownCompleted) { return; }
	}
	m_scanning.store(true, std::memory_order_release);
	emit scanStarted();

	// Bring up the plugin factory before snapshotting providers so sub-plugin
	// features can register their format providers while libraries load.
	getPluginFactory();
	std::map<PluginFormat, FormatProvider> providersCopy;
	{
		std::lock_guard lock(m_mutex);
		providersCopy = m_providers;
	}

	const int totalStages = 3 + static_cast<int>(providersCopy.size());
	int stage = 0;
	std::vector<PluginCatalogEntry> collected;
	emit scanProgress(++stage, totalStages, tr("Indexing native & sub-plugins"));
	collectNativeAndSubPluginEntries(collected);
	emit scanProgress(++stage, totalStages, tr("Indexing LV2 plugins"));
	collectLv2Entries(forceRescan && (!targetFormat || *targetFormat == PluginFormat::Lv2), collected);
	for (const auto& [fmt, provider] : providersCopy)
	{
		emit scanProgress(++stage, totalStages, tr("Scanning %1 plugins").arg(formatLabel(fmt)));
		provider(forceRescan && (!targetFormat || *targetFormat == fmt), collected);
	}
	emit scanProgress(++stage, totalStages, tr("Checking configured search paths"));
	collectVst2AndClapPathDiagnostics(collected);

	// Deduplicate by canonical identity, preserving first-seen deterministic precedence.
	deduplicateAndSortEntries(collected);
	{
		std::lock_guard lock(m_mutex);
		m_entries = std::move(collected);
	}
	m_scanning.store(false, std::memory_order_release);
	emit catalogUpdated();
}

void PluginCatalog::collectNativeAndSubPluginEntries(std::vector<PluginCatalogEntry>& out) const
{
	auto* factory = getPluginFactory();
	if (!factory) { return; }

	static const QStringList dedicatedDescriptors = {
		QStringLiteral("lv2instrument"), QStringLiteral("lv2effect"),
		QStringLiteral("vst3instrument"), QStringLiteral("vst3effect"),
		QStringLiteral("vsteffect"), QStringLiteral("vestige")
	};
	auto collectType = [&](Plugin::Type type) {
		for (const Plugin::Descriptor* desc : factory->descriptors(type))
		{
			if (!desc || !desc->name) { continue; }
			const QString descName = QString::fromUtf8(desc->name);
			if (dedicatedDescriptors.contains(descName)) { continue; }
			const QString displayName = desc->displayName
				? QString::fromUtf8(desc->displayName) : descName;
			const QString category = categoryForType(type);

			if (!desc->subPluginFeatures)
			{
				out.push_back(PluginCatalogEntry{
					.id = QStringLiteral("mxm:%1").arg(descName),
					.name = displayName,
					.vendor = QStringLiteral("MXM"),
					.category = category,
					.format = PluginFormat::Native,
					.pluginType = type,
					.status = PluginStatus::Available,
					.hostDescriptorName = descName });
				continue;
			}

			Plugin::Descriptor::SubPluginFeatures::KeyList keys;
			desc->subPluginFeatures->listSubPluginKeys(desc, keys);
			const PluginFormat format = descName == QStringLiteral("ladspaeffect")
				? PluginFormat::Ladspa : PluginFormat::Native;
			const QString formatKey = formatLabel(format).toLower();
			for (const auto& key : keys)
			{
				const QString file = key.attributes.value(QStringLiteral("file"));
				const QString plugin = key.attributes.value(QStringLiteral("plugin"));
				const bool hasPathSeparator = file.contains(QLatin1Char('/'))
					|| file.contains(QLatin1Char('\\')) || QFileInfo(file).isAbsolute();
				const QString canonicalLoc = file.isEmpty()
					? key.name
					: (hasPathSeparator ? WorkstationPaths::normalizePath(file) : file);
				QString vendor;
				if (format == PluginFormat::Ladspa)
				{
					if (auto* manager = Engine::getLADSPAManager())
					{
						QString ladspaFile = file;
#ifdef MXM_BUILD_WIN32
						ladspaFile += QStringLiteral(".dll");
#else
						ladspaFile += QStringLiteral(".so");
#endif
						vendor = manager->getMaker(ladspa_key_t(ladspaFile, plugin));
					}
				}
				out.push_back(PluginCatalogEntry{
					.id = QStringLiteral("%1:%2:%3").arg(formatKey, canonicalLoc, plugin),
					.name = key.displayName(),
					.vendor = vendor,
					.category = category,
					.format = format,
					.pluginType = type,
					.status = PluginStatus::Available,
					.location = file.isEmpty() ? file : canonicalLoc,
					.hostDescriptorName = descName });
			}
		}
	};
	collectType(Plugin::Type::Instrument);
	collectType(Plugin::Type::Effect);
}

void PluginCatalog::collectLv2Entries(bool forceRescan, std::vector<PluginCatalogEntry>& out) const
{
#ifdef MXM_HAVE_LV2
	auto* lv2 = Engine::getLv2Manager();
	if (!lv2) { return; }
	if (forceRescan) { lv2->rescan(); }
	else if (!lv2->isPluginIndexReady()) { lv2->initPlugins(); }

	for (auto it = lv2->begin(); it != lv2->end(); ++it)
	{
		const std::string& uri = it->first;
		const auto& info = it->second;
		const LilvPlugin* plug = info.plugin();
		QString vendor;
		QString location;
		if (plug)
		{
			vendor = qStringFromPluginNode(plug, lilv_plugin_get_author_name);
			if (const LilvNode* bundle = lilv_plugin_get_bundle_uri(plug))
				location = QString::fromUtf8(lilv_node_as_uri(bundle));
		}
		const bool blocked = !info.isValid() && info.isBlocked();
		QString diagnostic;
		if (!info.isValid())
		{
			diagnostic = info.diagnostic().isEmpty()
				? (blocked ? tr("Blocked for stability") : tr("Unsupported or invalid LV2 plugin"))
				: info.diagnostic();
		}
		out.push_back(PluginCatalogEntry{
			.id = QStringLiteral("lv2:%1").arg(QString::fromStdString(uri)),
			.name = plug ? qStringFromPluginNode(plug, lilv_plugin_get_name)
				: QString::fromStdString(uri),
			.vendor = vendor,
			.category = categoryForType(info.type()),
			.format = PluginFormat::Lv2,
			.pluginType = info.type(),
			.status = info.isValid() ? PluginStatus::Available
				: (blocked ? PluginStatus::Blocked : PluginStatus::Failed),
			.location = location,
			.diagnostic = diagnostic,
			.hostDescriptorName = info.type() == Plugin::Type::Instrument
				? QStringLiteral("lv2instrument") : QStringLiteral("lv2effect") });
	}
#else
	Q_UNUSED(forceRescan)
	Q_UNUSED(out)
#endif
}

void PluginCatalog::collectClapRootEntries(
	const QString& root, std::vector<PluginCatalogEntry>& out) const
{
	const QFileInfo fi(root);
	if (!fi.exists() || !fi.isDir() || !fi.isReadable())
	{
		out.push_back(PluginCatalogEntry{
			.id = QStringLiteral("missing-root:clap:%1").arg(WorkstationPaths::canonicalDedupeKey(root)),
			.name = tr("Missing %1 search folder").arg(formatLabel(PluginFormat::Clap)),
			.format = PluginFormat::Clap,
			.pluginType = Plugin::Type::Undefined,
			.status = PluginStatus::Unavailable,
			.location = root,
			.diagnostic = tr("Configured directory does not exist or is unreadable.") });
		return;
	}
	QDirIterator it(root, { QStringLiteral("*.clap") },
		QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
	while (it.hasNext())
	{
		const QString clapPath = WorkstationPaths::normalizePath(it.next());
		out.push_back(PluginCatalogEntry{
			.id = QStringLiteral("clap:%1").arg(WorkstationPaths::canonicalDedupeKey(clapPath)),
			.name = QFileInfo(clapPath).completeBaseName(),
			.format = PluginFormat::Clap,
			.pluginType = Plugin::Type::Undefined,
			.status = PluginStatus::Unavailable,
			.location = clapPath,
			.diagnostic = tr("CLAP plugin detected; native CLAP hosting is pending (#6).") });
	}
}

void PluginCatalog::collectVst2AndClapPathDiagnostics(std::vector<PluginCatalogEntry>& out) const
{
	auto& wp = WorkstationPaths::instance();
	for (LibraryCategory cat : { LibraryCategory::Vst2, LibraryCategory::Vst3, LibraryCategory::Lv2, LibraryCategory::Clap })
	{
		const PluginFormat fmt = *formatForLibraryCategory(cat);
		for (const QString& userPath : wp.additionalPaths(cat))
		{
			const QFileInfo fi(userPath);
			if (fi.exists() && fi.isDir() && fi.isReadable()) { continue; }
			out.push_back(PluginCatalogEntry{
				.id = QStringLiteral("missing-root:%1:%2").arg(
					formatLabel(fmt).toLower(), WorkstationPaths::canonicalDedupeKey(userPath)),
				.name = tr("Missing %1 search folder").arg(formatLabel(fmt)),
				.format = fmt,
				.pluginType = Plugin::Type::Undefined,
				.status = PluginStatus::Unavailable,
				.location = userPath,
				.diagnostic = tr("Configured directory does not exist or is unreadable.") });
		}
	}

	// Surface discovered .clap bundles as Unavailable until CLAP host (#6) registers a live provider.
	const bool hasClapProvider = [&] {
		std::lock_guard lock(m_mutex);
		return m_providers.find(PluginFormat::Clap) != m_providers.end();
	}();
	if (hasClapProvider) { return; }
	for (const QString& root : wp.resolvedPaths(LibraryCategory::Clap, true))
	{
		collectClapRootEntries(root, out);
	}
}

QVector<PluginCatalogEntry> PluginCatalog::query(
	const QString& searchText,
	std::optional<Plugin::Type> type,
	std::optional<PluginFormat> format,
	std::optional<PluginStatus> status) const
{
	std::lock_guard lock(m_mutex);
	QVector<PluginCatalogEntry> result;
	const QString needle = searchText.trimmed();
	for (const auto& entry : m_entries)
	{
		if ((type && entry.pluginType != *type)
			|| (format && entry.format != *format)
			|| (status && entry.status != *status))
		{
			continue;
		}
		if (!needle.isEmpty()
			&& !entry.name.contains(needle, Qt::CaseInsensitive)
			&& !entry.vendor.contains(needle, Qt::CaseInsensitive)
			&& !entry.category.contains(needle, Qt::CaseInsensitive)
			&& !formatLabel(entry.format).contains(needle, Qt::CaseInsensitive)
			&& !entry.location.contains(needle, Qt::CaseInsensitive)
			&& !entry.diagnostic.contains(needle, Qt::CaseInsensitive))
		{
			continue;
		}
		result.append(entry);
	}
	return result;
}

QVector<PluginCatalogEntry> PluginCatalog::diagnostics() const
{
	std::lock_guard lock(m_mutex);
	QVector<PluginCatalogEntry> result;
	for (const auto& entry : m_entries)
		if (entry.status != PluginStatus::Available) { result.append(entry); }
	return result;
}

int PluginCatalog::availableCount() const
{
	std::lock_guard lock(m_mutex);
	return static_cast<int>(std::count_if(m_entries.begin(), m_entries.end(),
		[](const PluginCatalogEntry& entry) {
			return entry.status == PluginStatus::Available;
		}));
}

int PluginCatalog::diagnosticCount() const
{
	std::lock_guard lock(m_mutex);
	return static_cast<int>(std::count_if(m_entries.begin(), m_entries.end(),
		[](const PluginCatalogEntry& entry) {
			return entry.status != PluginStatus::Available;
		}));
}

} // namespace mxm
