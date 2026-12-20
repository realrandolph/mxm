/*
 * Vst3Manager.cpp - VST3 module discovery and caching
 *
 * Copyright (c) 2026 Randolph Nimmer <dolf/at/dolfsdomain.com>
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
 *
 */

#include "Vst3Manager.h"

#include "PluginCatalog.h"
#include "Vst3Plugin.h"
#include "WorkstationPaths.h"

#include "public.sdk/source/vst/hosting/module.h"
#include "public.sdk/source/vst/utility/stringconvert.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"

#include <algorithm>
#include <cstdlib>

#include <QDir>
#include <QFileInfo>
#include <QStringList>

#ifdef MXM_BUILD_WIN32
#include <objbase.h>
#endif

namespace mxm
{

#ifdef MXM_BUILD_WIN32
namespace
{

class ComApartment
{
public:
	ComApartment() : m_initialized(SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) {}
	~ComApartment()
	{
		if (m_initialized)
		{
			CoUninitialize();
		}
	}

private:
	bool m_initialized;
};

void ensureComInitialized()
{
	static thread_local ComApartment apartment;
}

} // namespace
#endif

Vst3Manager::Vst3Manager()
{
	PluginCatalog::instance().registerFormatProvider(
		PluginFormat::Vst3,
		[this](bool forceRescan, std::vector<PluginCatalogEntry>& out)
		{
			if (forceRescan)
			{
				rediscover();
			}
			else
			{
				discover();
			}

			std::lock_guard<std::mutex> lock(m_mutex);
			for (const auto& desc : m_descriptors)
			{
				PluginCatalogEntry entry;
				entry.id = QStringLiteral("vst3:") + QString::fromStdString(desc.cid);
				entry.name = desc.name;
				entry.vendor = desc.vendor;
				entry.category = desc.subCategories;
				entry.format = PluginFormat::Vst3;
				entry.pluginType = desc.isInstrument ? Plugin::Type::Instrument : Plugin::Type::Effect;
				entry.status = PluginStatus::Available;
				entry.location = QString::fromStdString(desc.modulePath);
				entry.hostDescriptorName = desc.isInstrument
					? QStringLiteral("vst3instrument")
					: QStringLiteral("vst3effect");
				out.push_back(std::move(entry));
			}

			for (const auto& failed : m_failedModules)
			{
				PluginCatalogEntry entry;
				entry.id = QStringLiteral("vst3:failed:") + QString::fromStdString(failed.modulePath);
				entry.name = QFileInfo(QString::fromStdString(failed.modulePath)).fileName();
				entry.format = PluginFormat::Vst3;
				entry.pluginType = Plugin::Type::Undefined;
				entry.status = PluginStatus::Failed;
				entry.location = QString::fromStdString(failed.modulePath);
				entry.diagnostic = failed.reason;
				out.push_back(std::move(entry));
			}
		});
}

Vst3Manager& Vst3Manager::instance()
{
	static Vst3Manager manager;
	return manager;
}

void Vst3Manager::discover()
{
#ifdef MXM_BUILD_WIN32
	// VST3 modules may use COM while their DLL and factory are initialized.
	ensureComInitialized();
#endif

	std::lock_guard<std::mutex> lock(m_mutex);

	if (m_discovered)
	{
		return;
	}
	discoverLocked();
}

void Vst3Manager::rediscover()
{
#ifdef MXM_BUILD_WIN32
	ensureComInitialized();
#endif

	std::lock_guard<std::mutex> lock(m_mutex);
	discoverLocked();
}

void Vst3Manager::discoverLocked()
{
	m_descriptors.clear();
	m_failedModules.clear();

	// CI and other controlled environments can restrict discovery to VST3_PATH
	// so host-installed plugins cannot make the scan non-deterministic.
	if (!std::getenv("MXM_VST3_PATH_ONLY"))
	{
		// SDK-discovered platform standard locations.
		auto modulePaths = VST3::Hosting::Module::getModulePaths();
		for (const auto& path : modulePaths)
		{
			discoverPath(path);
		}
	}

	// Authoritative workstation VST3 search paths (standard + VST3_PATH + user additions).
	const QStringList searchPaths = WorkstationPaths::instance().resolvedPaths(LibraryCategory::Vst3, true);
	for (const QString& path : searchPaths)
	{
		discoverPathOrDirectory(path.toStdString());
	}

	m_discovered = true;
}

void Vst3Manager::discoverPathOrDirectory(const std::string& path)
{
	QFileInfo info(QString::fromStdString(path));
	if (!info.isDir())
	{
		discoverPath(path);
		return;
	}

	// A .vst3 bundle is itself a directory; treat it directly.
	if (info.fileName().endsWith(QStringLiteral(".vst3")))
	{
		discoverPath(path);
		return;
	}

	// Otherwise scan for .vst3 bundles recursively.
	QDir dir(info.absoluteFilePath());
	const QStringList entries = dir.entryList(QDir::Dirs | QDir::NoDotAndDotDot);
	for (const QString& entry : entries)
	{
		discoverPathOrDirectory(dir.absoluteFilePath(entry).toStdString());
	}
}

void Vst3Manager::discoverPath(const std::string& path)
{
	const QString normalizedPath = WorkstationPaths::normalizePath(QString::fromStdString(path));
	const std::string canonicalPath = normalizedPath.isEmpty() ? path : normalizedPath.toStdString();

	std::string error;
	auto module = VST3::Hosting::Module::create(canonicalPath, error);
	if (!module)
	{
		const auto alreadyFailed = std::any_of(m_failedModules.begin(), m_failedModules.end(),
			[&](const FailedModule& f) { return f.modulePath == canonicalPath; });
		if (!alreadyFailed)
		{
			m_failedModules.push_back(FailedModule{
				canonicalPath,
				error.empty() ? QStringLiteral("Failed to load VST3 module") : QString::fromStdString(error)
			});
		}
		return;
	}

	auto factory = module->getFactory();
	for (auto& classInfo : factory.classInfos())
	{
		// Only audio module classes are hosted by MXM.
		if (classInfo.category() != kVstAudioEffectClass)
		{
			continue;
		}

		Descriptor desc;
		desc.modulePath = canonicalPath;
		desc.cid = classInfo.ID().toString();
		desc.name = QString::fromStdString(classInfo.name());
		desc.vendor = QString::fromStdString(classInfo.vendor());
		desc.version = QString::fromStdString(classInfo.version());
		desc.subCategories = QString::fromStdString(classInfo.subCategoriesString());
		desc.isInstrument = desc.subCategories.startsWith(QStringLiteral("Instrument"));

		// Skip duplicates by canonical class ID (same plugin in multiple search roots).
		const auto duplicate = std::any_of(m_descriptors.begin(), m_descriptors.end(),
			[&](const Descriptor& d) { return d.cid == desc.cid; });
		if (!duplicate)
		{
			m_descriptors.push_back(std::move(desc));
		}
	}
}

std::unique_ptr<bridge::IPlugin> Vst3Manager::createPlugin(const Descriptor& desc) const
{
#ifdef MXM_BUILD_WIN32
	ensureComInitialized();
#endif

	auto plugin = std::make_unique<Vst3Plugin>(desc.modulePath, desc.cid);
	if (!plugin->isValid())
	{
		return nullptr;
	}
	return plugin;
}

} // namespace mxm
