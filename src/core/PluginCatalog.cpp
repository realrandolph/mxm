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

#include "Engine.h"
#include "Ladspa2MXM.h"
#include "PluginFactory.h"

#ifdef MXM_HAVE_LV2
#include "Lv2Basics.h"
#include "Lv2Manager.h"
#endif

namespace mxm
{

PluginCatalog& PluginCatalog::instance()
{
	static PluginCatalog s_instance;
	return s_instance;
}

PluginCatalog::PluginCatalog(QObject* parent)
	: QObject(parent)
{
	connect(&WorkstationPaths::instance(), &WorkstationPaths::pathsChanged, this,
		[this](LibraryCategory category) {
			if (const auto fmt = formatForLibraryCategory(category))
			{
				rescan(*fmt);
			}
		});
}

QString PluginCatalog::formatLabel(PluginFormat format)
{
	switch (format)
	{
		case PluginFormat::Native: return QStringLiteral("MXM");
		case PluginFormat::Ladspa: return QStringLiteral("LADSPA");
		case PluginFormat::Lv2: return QStringLiteral("LV2");
		case PluginFormat::Vst2: return QStringLiteral("VST2");
		case PluginFormat::Vst3: return QStringLiteral("VST3");
		case PluginFormat::Clap: return QStringLiteral("CLAP");
	}
	return QStringLiteral("Unknown");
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
	switch (category)
	{
		case LibraryCategory::Vst2: return PluginFormat::Vst2;
		case LibraryCategory::Vst3: return PluginFormat::Vst3;
		case LibraryCategory::Lv2: return PluginFormat::Lv2;
		case LibraryCategory::Clap: return PluginFormat::Clap;
		default: return std::nullopt;
	}
}

void PluginCatalog::registerFormatProvider(PluginFormat format, FormatProvider provider)
{
	std::lock_guard lock(m_mutex);
	if (m_shutdownCompleted)
	{
		return;
	}
	if (provider)
	{
		m_providers[format] = std::move(provider);
	}
	else
	{
		m_providers.erase(format);
	}
}

void PluginCatalog::registerShutdownHook(ShutdownHook hook)
{
	if (!hook)
	{
		return;
	}

	bool runImmediately = false;
	{
		std::lock_guard lock(m_mutex);
		if (m_shutdownCompleted)
		{
			runImmediately = true;
		}
		else
		{
			m_shutdownHooks.push_back(std::move(hook));
		}
	}
	if (runImmediately)
	{
		hook();
	}
}

void PluginCatalog::shutdown()
{
	std::vector<ShutdownHook> hooks;
	{
		std::lock_guard lock(m_mutex);
		if (m_shutdownCompleted)
		{
			return;
		}
		m_shutdownCompleted = true;
		hooks = std::move(m_shutdownHooks);
		m_shutdownHooks.clear();
		m_providers.clear();
	}
	for (auto& hook : hooks)
	{
		if (hook)
		{
			hook();
		}
	}
}

void PluginCatalog::refresh()
{
	scanInternal(false, std::nullopt);
}

void PluginCatalog::rescan(std::optional<PluginFormat> format)
{
	scanInternal(true, format);
}

void PluginCatalog::scanInternal(bool forceRescan, std::optional<PluginFormat> targetFormat)
{
	{
		std::lock_guard lock(m_mutex);
		if (m_shutdownCompleted)
		{
			return;
		}
	}

	m_scanning = true;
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
		if (provider)
		{
			const bool rescanThis = forceRescan && (!targetFormat || *targetFormat == fmt);
			provider(rescanThis, collected);
		}
	}

	emit scanProgress(++stage, totalStages, tr("Checking configured search paths"));
	collectVst2AndClapPathDiagnostics(collected);

	// Deduplicate by canonical identity, preserving first-seen deterministic precedence.
	std::vector<PluginCatalogEntry> deduplicated;
	deduplicated.reserve(collected.size());
	std::unordered_set<std::string> seenIds;
	for (auto& entry : collected)
	{
		const std::string key = entry.id.toLower().toStdString();
		if (key.empty() || !seenIds.insert(key).second) { continue; }
		deduplicated.push_back(std::move(entry));
	}

	std::sort(deduplicated.begin(), deduplicated.end(),
		[](const PluginCatalogEntry& a, const PluginCatalogEntry& b) {
			const int cmp = QString::compare(a.name, b.name, Qt::CaseInsensitive);
			if (cmp != 0) { return cmp < 0; }
			return a.id < b.id;
		});

	{
		std::lock_guard lock(m_mutex);
		m_entries = std::move(deduplicated);
	}

	m_scanning = false;
	emit catalogUpdated();
}

void PluginCatalog::collectNativeAndSubPluginEntries(std::vector<PluginCatalogEntry>& out) const
{
	auto* factory = getPluginFactory();
	if (!factory) { return; }

	auto collectType = [&](Plugin::Type type) {
		for (const Plugin::Descriptor* desc : factory->descriptors(type))
		{
			if (!desc || !desc->name) { continue; }
			const QString descName = QString::fromUtf8(desc->name);

			// LV2, VST2 and VST3 are indexed with richer diagnostics by their dedicated providers.
			if (descName == QStringLiteral("lv2instrument") || descName == QStringLiteral("lv2effect")
				|| descName == QStringLiteral("vst3instrument") || descName == QStringLiteral("vst3effect")
				|| descName == QStringLiteral("vsteffect") || descName == QStringLiteral("vestige"))
			{
				continue;
			}

			if (desc->subPluginFeatures)
			{
				Plugin::Descriptor::SubPluginFeatures::KeyList keys;
				desc->subPluginFeatures->listSubPluginKeys(desc, keys);

				PluginFormat fmt = PluginFormat::Native;
				if (descName == QStringLiteral("ladspaeffect")) { fmt = PluginFormat::Ladspa; }

				for (const auto& key : keys)
				{
					PluginCatalogEntry entry;
					const QString file = key.attributes.value(QStringLiteral("file"));
					const QString plugin = key.attributes.value(QStringLiteral("plugin"));
					const QString canonicalLoc = file.isEmpty()
						? key.name : WorkstationPaths::normalizePath(file);
					entry.id = QStringLiteral("%1:%2:%3").arg(formatLabel(fmt).toLower(), canonicalLoc, plugin);
					entry.name = key.displayName();
					if (fmt == PluginFormat::Ladspa)
					{
						if (auto* manager = Engine::getLADSPAManager())
						{
							QString ladspaFile = file;
#ifdef MXM_BUILD_WIN32
							ladspaFile += QStringLiteral(".dll");
#else
							ladspaFile += QStringLiteral(".so");
#endif
							entry.vendor = manager->getMaker(
								ladspa_key_t(ladspaFile, plugin));
						}
					}
					entry.format = fmt;
					entry.pluginType = type;
					entry.status = PluginStatus::Available;
					entry.category = (type == Plugin::Type::Instrument) ? tr("Instrument") : tr("Effect");
					entry.location = file.isEmpty() ? file : canonicalLoc;
					entry.hostDescriptorName = descName;
					out.push_back(std::move(entry));
				}
			}
			else
			{
				PluginCatalogEntry entry;
				entry.id = QStringLiteral("mxm:%1").arg(descName);
				entry.name = desc->displayName ? QString::fromUtf8(desc->displayName) : descName;
				entry.vendor = QStringLiteral("MXM");
				entry.category = (type == Plugin::Type::Instrument) ? tr("Instrument") : tr("Effect");
				entry.format = PluginFormat::Native;
				entry.pluginType = type;
				entry.status = PluginStatus::Available;
				entry.hostDescriptorName = descName;
				out.push_back(std::move(entry));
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
	if (forceRescan)
	{
		lv2->rescan();
	}
	else if (!lv2->isPluginIndexReady())
	{
		lv2->initPlugins();
	}

	for (auto it = lv2->begin(); it != lv2->end(); ++it)
	{
		const std::string& uri = it->first;
		const auto& info = it->second;
		const LilvPlugin* plug = info.plugin();

		PluginCatalogEntry entry;
		entry.id = QStringLiteral("lv2:%1").arg(QString::fromStdString(uri));
		entry.name = plug ? qStringFromPluginNode(plug, lilv_plugin_get_name) : QString::fromStdString(uri);
		if (plug)
		{
			entry.vendor = qStringFromPluginNode(plug, lilv_plugin_get_author_name);
			if (const LilvNode* bundle = lilv_plugin_get_bundle_uri(plug))
			{
				entry.location = QString::fromUtf8(lilv_node_as_uri(bundle));
			}
		}
		entry.format = PluginFormat::Lv2;
		entry.pluginType = info.type();
		entry.category = (info.type() == Plugin::Type::Instrument) ? tr("Instrument") : tr("Effect");
		entry.hostDescriptorName = (info.type() == Plugin::Type::Instrument)
			? QStringLiteral("lv2instrument")
			: QStringLiteral("lv2effect");

		if (info.isValid())
		{
			entry.status = PluginStatus::Available;
		}
		else if (info.isBlocked())
		{
			entry.status = PluginStatus::Blocked;
			entry.diagnostic = info.diagnostic().isEmpty() ? tr("Blocked for stability") : info.diagnostic();
		}
		else
		{
			entry.status = PluginStatus::Failed;
			entry.diagnostic = info.diagnostic().isEmpty() ? tr("Unsupported or invalid LV2 plugin") : info.diagnostic();
		}
		out.push_back(std::move(entry));
	}
#else
	Q_UNUSED(forceRescan)
	Q_UNUSED(out)
#endif
}

void PluginCatalog::collectVst2AndClapPathDiagnostics(std::vector<PluginCatalogEntry>& out) const
{
	auto& wp = WorkstationPaths::instance();
	for (LibraryCategory cat : {LibraryCategory::Vst2, LibraryCategory::Vst3, LibraryCategory::Lv2, LibraryCategory::Clap})
	{
		const auto fmt = *formatForLibraryCategory(cat);
		for (const QString& userPath : wp.additionalPaths(cat))
		{
			QFileInfo fi(userPath);
			if (!fi.exists() || !fi.isDir() || !fi.isReadable())
			{
				PluginCatalogEntry entry;
				entry.id = QStringLiteral("missing-root:%1:%2").arg(formatLabel(fmt).toLower(), WorkstationPaths::canonicalDedupeKey(userPath));
				entry.name = tr("Missing %1 search folder").arg(formatLabel(fmt));
				entry.format = fmt;
				entry.pluginType = Plugin::Type::Undefined;
				entry.status = PluginStatus::Unavailable;
				entry.location = userPath;
				entry.diagnostic = tr("Configured directory does not exist or is unreadable.");
				out.push_back(std::move(entry));
			}
		}
	}

	// Surface discovered .clap bundles as Unavailable until CLAP host (#6) registers a live provider.
	const bool hasClapProvider = [&] {
		std::lock_guard lock(m_mutex);
		return m_providers.find(PluginFormat::Clap) != m_providers.end();
	}();
	if (!hasClapProvider)
	{
		for (const QString& root : wp.resolvedPaths(LibraryCategory::Clap, true))
		{
			QDirIterator it(root, {QStringLiteral("*.clap")}, QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
			while (it.hasNext())
			{
				const QString clapPath = WorkstationPaths::normalizePath(it.next());
				PluginCatalogEntry entry;
				entry.id = QStringLiteral("clap:%1").arg(WorkstationPaths::canonicalDedupeKey(clapPath));
				entry.name = QFileInfo(clapPath).completeBaseName();
				entry.format = PluginFormat::Clap;
				entry.pluginType = Plugin::Type::Undefined;
				entry.status = PluginStatus::Unavailable;
				entry.location = clapPath;
				entry.diagnostic = tr("CLAP plugin detected; native CLAP hosting is pending (#6).");
				out.push_back(std::move(entry));
			}
		}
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
		if (type && entry.pluginType != *type) { continue; }
		if (format && entry.format != *format) { continue; }
		if (status && entry.status != *status) { continue; }
		if (!needle.isEmpty())
		{
			const bool matched =
				entry.name.contains(needle, Qt::CaseInsensitive) ||
				entry.vendor.contains(needle, Qt::CaseInsensitive) ||
				entry.category.contains(needle, Qt::CaseInsensitive) ||
				formatLabel(entry.format).contains(needle, Qt::CaseInsensitive) ||
				entry.location.contains(needle, Qt::CaseInsensitive) ||
				entry.diagnostic.contains(needle, Qt::CaseInsensitive);
			if (!matched) { continue; }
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
	{
		if (entry.status != PluginStatus::Available)
		{
			result.append(entry);
		}
	}
	return result;
}

int PluginCatalog::availableCount() const
{
	std::lock_guard lock(m_mutex);
	int count = 0;
	for (const auto& entry : m_entries)
	{
		if (entry.status == PluginStatus::Available) { ++count; }
	}
	return count;
}

int PluginCatalog::diagnosticCount() const
{
	std::lock_guard lock(m_mutex);
	int count = 0;
	for (const auto& entry : m_entries)
	{
		if (entry.status != PluginStatus::Available) { ++count; }
	}
	return count;
}

} // namespace mxm
