/*
 * Vst2Manager.cpp - VST2 plugin discovery, probing and cache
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

#include "Vst2Manager.h"

#include <algorithm>
#include <map>
#include <utility>

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMetaObject>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>
#include <QThread>

#include "ConfigManager.h"
#include "Engine.h"
#include "PluginCatalog.h"
#include "VstPlugin.h"
#include "WorkstationPaths.h"

namespace mxm
{

namespace
{

constexpr int Vst2CacheSchemaVersion = 1;

QString canonicalEntryKey(const QString& absolutePath)
{
	return WorkstationPaths::canonicalDedupeKey(absolutePath);
}

bool isPathInsideRoot(const QString& relative)
{
	return !relative.isEmpty()
		&& relative != QStringLiteral("..")
		&& !relative.startsWith(QStringLiteral("../"))
		&& !relative.startsWith(QStringLiteral("..\\"))
		&& !QDir::isAbsolutePath(relative);
}

void sortEntries(std::vector<Vst2Manager::Entry>& entries)
{
	std::sort(entries.begin(), entries.end(),
		[](const Vst2Manager::Entry& a, const Vst2Manager::Entry& b)
		{
			const int cmp = QString::compare(a.absolutePath, b.absolutePath,
				Qt::CaseInsensitive);
			if (cmp != 0) { return cmp < 0; }
			return QString::compare(a.file, b.file, Qt::CaseInsensitive) < 0;
		});
}

} // namespace

class Vst2ScanThread : public QThread
{
public:
	Vst2ScanThread(Vst2Manager* manager, bool forceRescan,
		QStringList roots, QString primaryRoot)
		: m_manager(manager)
		, m_forceRescan(forceRescan)
		, m_roots(std::move(roots))
		, m_primaryRoot(std::move(primaryRoot))
	{
	}

protected:
	void run() override
	{
		m_manager->runScanThread(m_forceRescan, m_roots, m_primaryRoot);
	}

private:
	Vst2Manager* m_manager;
	bool m_forceRescan;
	QStringList m_roots;
	QString m_primaryRoot;
};

Vst2Manager::Vst2Manager()
{
	PluginCatalog::instance().registerFormatProvider(
		PluginFormat::Vst2,
		[this](bool forceRescan, std::vector<PluginCatalogEntry>& out)
		{
			if (isShuttingDown())
			{
				return;
			}
			if (forceRescan)
			{
				ensureCacheLoaded();
				requestScan(true);
			}
			else
			{
				ensureStarted();
			}

			for (const Entry& entry : validEntries())
			{
				PluginCatalogEntry catalogEntry;
				catalogEntry.id = QStringLiteral("vst2:")
					+ WorkstationPaths::canonicalDedupeKey(entry.absolutePath);
				catalogEntry.name = entry.name.isEmpty()
					? QFileInfo(entry.file).baseName()
					: entry.name;
				catalogEntry.vendor = entry.vendor;
				catalogEntry.category = entry.isSynth
					? QStringLiteral("Instrument")
					: QStringLiteral("Effect");
				catalogEntry.format = PluginFormat::Vst2;
				catalogEntry.pluginType = entry.isSynth
					? Plugin::Type::Instrument
					: Plugin::Type::Effect;
				catalogEntry.status = PluginStatus::Available;
				catalogEntry.location = entry.absolutePath;
				catalogEntry.hostDescriptorName = entry.isSynth
					? QStringLiteral("vestige")
					: QStringLiteral("vsteffect");
				out.push_back(std::move(catalogEntry));
			}
		});

	PluginCatalog::instance().registerShutdownHook([this] { shutdown(); });
}

Vst2Manager::~Vst2Manager()
{
	shutdown();
}

void Vst2Manager::shutdown()
{
	m_shuttingDown.store(true, std::memory_order_release);

	QThread* thread = nullptr;
	{
		std::lock_guard<std::mutex> lock(m_scanMutex);
		m_pendingRescan = false;
		m_pendingRoots.clear();
		m_pendingPrimaryRoot.clear();
		thread = m_scanThread;
		m_scanThread = nullptr;
	}
	if (thread != nullptr)
	{
		thread->wait();
		delete thread;
	}
}

bool Vst2Manager::isShuttingDown() const
{
	return m_shuttingDown.load(std::memory_order_acquire);
}

Vst2Manager& Vst2Manager::instance()
{
	static Vst2Manager manager;
	return manager;
}

void Vst2Manager::ensureStarted()
{
	if (isShuttingDown())
	{
		return;
	}
	ensureCacheLoaded();

	bool startInitialScan = false;
	{
		std::lock_guard<std::mutex> lock(m_scanMutex);
		if (isShuttingDown())
		{
			return;
		}
		if (Engine::getSong() == nullptr || Engine::audioEngine() == nullptr)
		{
			return;
		}
		if (!m_initialScanStarted)
		{
			m_initialScanStarted = true;
			startInitialScan = true;
		}
	}
	if (startInitialScan)
	{
		requestScan(false);
	}
}

void Vst2Manager::requestScan(bool forceRescan)
{
	if (isShuttingDown())
	{
		return;
	}
	ensureCacheLoaded();

	std::lock_guard<std::mutex> lock(m_scanMutex);
	if (isShuttingDown())
	{
		m_pendingRescan = false;
		m_pendingRoots.clear();
		m_pendingPrimaryRoot.clear();
		return;
	}
	if (Engine::getSong() == nullptr || Engine::audioEngine() == nullptr)
	{
		return;
	}
	const SearchRoots searchRoots = captureSearchRoots();
	if (isShuttingDown())
	{
		m_pendingRescan = false;
		m_pendingRoots.clear();
		m_pendingPrimaryRoot.clear();
		return;
	}
	m_initialScanStarted = true;

	if (m_scanRunning)
	{
		if (forceRescan)
		{
			m_pendingRescan = true;
			m_pendingRoots = searchRoots.roots;
			m_pendingPrimaryRoot = searchRoots.primaryRoot;
		}
		return;
	}

	if (m_scanThread != nullptr)
	{
		m_scanThread->wait();
		delete m_scanThread;
		m_scanThread = nullptr;
	}

	m_scanRunning = true;
	m_scanThread = new Vst2ScanThread(this, forceRescan, searchRoots.roots,
		searchRoots.primaryRoot);
	m_scanThread->start();
}

Vst2Manager::SearchRoots Vst2Manager::captureSearchRoots()
{
	SearchRoots result;
	result.roots = WorkstationPaths::instance().resolvedPaths(LibraryCategory::Vst2, true);
	const auto* config = ConfigManager::inst();
	if (config != nullptr && !config->vstDir().isEmpty())
	{
		result.primaryRoot = WorkstationPaths::normalizePath(config->vstDir());
	}
	return result;
}

QString Vst2Manager::keyPathForAbsolutePath(const QString& absolutePath,
	const QString& primaryRoot)
{
	if (primaryRoot.isEmpty())
	{
		return absolutePath;
	}

	const QString normalizedRoot = WorkstationPaths::normalizePath(primaryRoot);
	if (normalizedRoot.isEmpty())
	{
		return absolutePath;
	}

	const QDir rootDir(normalizedRoot);
	const QString lexicalRelative = rootDir.relativeFilePath(QDir::cleanPath(absolutePath));
	if (isPathInsideRoot(lexicalRelative))
	{
		return lexicalRelative;
	}

	const QString normalizedAbsolute = WorkstationPaths::normalizePath(absolutePath);
	const QString normalizedRelative = rootDir.relativeFilePath(normalizedAbsolute);
	if (isPathInsideRoot(normalizedRelative))
	{
		return normalizedRelative;
	}
	return absolutePath;
}

QString Vst2Manager::cacheFilePath()
{
	const QString cacheDirectory = QStandardPaths::writableLocation(
		QStandardPaths::CacheLocation);
	if (cacheDirectory.isEmpty())
	{
		return {};
	}
	return cacheDirectory + QStringLiteral("/vst2-plugin-index.json");
}

void Vst2Manager::ensureCacheLoaded() const
{
	std::lock_guard<std::mutex> cacheLock(m_cacheMutex);
	if (m_cacheLoaded)
	{
		return;
	}
	m_cacheLoaded = true;

	const QString path = cacheFilePath();
	if (path.isEmpty())
	{
		return;
	}

	QFile cacheFile(path);
	if (!cacheFile.open(QIODevice::ReadOnly))
	{
		return;
	}

	QJsonParseError parseError;
	const QJsonDocument document = QJsonDocument::fromJson(cacheFile.readAll(),
		&parseError);
	if (parseError.error != QJsonParseError::NoError || !document.isObject())
	{
		return;
	}

	const QJsonObject root = document.object();
	if (root.value(QStringLiteral("schema")).toInt() != Vst2CacheSchemaVersion)
	{
		return;
	}

	const QJsonObject entriesObject = root.value(QStringLiteral("entries")).toObject();
	std::vector<Entry> loaded;
	loaded.reserve(static_cast<std::size_t>(entriesObject.size()));
	for (auto it = entriesObject.begin(); it != entriesObject.end(); ++it)
	{
		const QJsonObject record = it.value().toObject();
		if (!record.contains(QStringLiteral("valid"))
			|| !record.contains(QStringLiteral("size"))
			|| !record.contains(QStringLiteral("mtime")))
		{
			continue;
		}

		Entry entry;
		entry.absolutePath = WorkstationPaths::normalizePath(it.key());
		if (entry.absolutePath.isEmpty())
		{
			continue;
		}
		entry.file = record.value(QStringLiteral("file")).toString();
		if (entry.file.isEmpty())
		{
			entry.file = entry.absolutePath;
		}
		entry.fileSize = static_cast<qint64>(
			record.value(QStringLiteral("size")).toDouble());
		entry.modifiedMs = static_cast<qint64>(
			record.value(QStringLiteral("mtime")).toDouble());
		entry.valid = record.value(QStringLiteral("valid")).toBool();
		entry.name = record.value(QStringLiteral("name")).toString();
		entry.vendor = record.value(QStringLiteral("vendor")).toString();
		entry.product = record.value(QStringLiteral("product")).toString();
		entry.isSynth = record.value(QStringLiteral("isSynth")).toBool();
		entry.hasEditor = record.value(QStringLiteral("hasEditor")).toBool();
		entry.inputCount = record.value(QStringLiteral("inputCount")).toInt();
		entry.outputCount = record.value(QStringLiteral("outputCount")).toInt();
		entry.diagnostic = record.value(QStringLiteral("diagnostic")).toString();
		loaded.push_back(std::move(entry));
	}

	sortEntries(loaded);
	std::lock_guard<std::mutex> lock(m_mutex);
	m_entries = std::move(loaded);
}

void Vst2Manager::saveCache(const std::vector<Entry>& entries) const
{
	const QString path = cacheFilePath();
	if (path.isEmpty())
	{
		return;
	}

	QJsonObject entriesObject;
	for (const Entry& entry : entries)
	{
		if (entry.absolutePath.isEmpty())
		{
			continue;
		}
		QJsonObject record;
		record.insert(QStringLiteral("file"), entry.file);
		record.insert(QStringLiteral("size"), static_cast<double>(entry.fileSize));
		record.insert(QStringLiteral("mtime"), static_cast<double>(entry.modifiedMs));
		record.insert(QStringLiteral("valid"), entry.valid);
		record.insert(QStringLiteral("isSynth"), entry.isSynth);
		record.insert(QStringLiteral("hasEditor"), entry.hasEditor);
		record.insert(QStringLiteral("inputCount"), entry.inputCount);
		record.insert(QStringLiteral("outputCount"), entry.outputCount);
		if (!entry.name.isEmpty()) { record.insert(QStringLiteral("name"), entry.name); }
		if (!entry.vendor.isEmpty()) { record.insert(QStringLiteral("vendor"), entry.vendor); }
		if (!entry.product.isEmpty()) { record.insert(QStringLiteral("product"), entry.product); }
		if (!entry.diagnostic.isEmpty())
		{
			record.insert(QStringLiteral("diagnostic"), entry.diagnostic);
		}
		entriesObject.insert(entry.absolutePath, record);
	}

	QJsonObject root;
	root.insert(QStringLiteral("schema"), Vst2CacheSchemaVersion);
	root.insert(QStringLiteral("entries"), entriesObject);

	QDir().mkpath(QFileInfo(path).absolutePath());
	QSaveFile cacheFile(path);
	if (!cacheFile.open(QIODevice::WriteOnly))
	{
		return;
	}
	cacheFile.write(QJsonDocument(root).toJson(QJsonDocument::Compact));
	cacheFile.commit();
}

std::vector<Vst2Manager::Entry> Vst2Manager::entries() const
{
	ensureCacheLoaded();
	std::lock_guard<std::mutex> lock(m_mutex);
	return m_entries;
}

std::vector<Vst2Manager::Entry> Vst2Manager::validEntries() const
{
	ensureCacheLoaded();
	std::lock_guard<std::mutex> lock(m_mutex);
	std::vector<Entry> result;
	result.reserve(m_entries.size());
	for (const Entry& entry : m_entries)
	{
		if (entry.valid)
		{
			result.push_back(entry);
		}
	}
	return result;
}

std::optional<Vst2Manager::Entry> Vst2Manager::entryForFile(const QString& file) const
{
	if (file.isEmpty())
	{
		return std::nullopt;
	}
	ensureCacheLoaded();

	{
		std::lock_guard<std::mutex> lock(m_mutex);
		for (const Entry& entry : m_entries)
		{
			if (entry.file == file || entry.absolutePath == file)
			{
				return entry;
			}
		}
	}

	QString absolute = file;
	if (QFileInfo(file).isRelative())
	{
		const auto* config = ConfigManager::inst();
		if (config != nullptr && !config->vstDir().isEmpty())
		{
			absolute = QDir(config->vstDir()).filePath(file);
		}
	}
	const QString canonicalFile = canonicalEntryKey(absolute);

	std::lock_guard<std::mutex> lock(m_mutex);
	for (const Entry& entry : m_entries)
	{
		if (!entry.absolutePath.isEmpty()
			&& canonicalEntryKey(entry.absolutePath) == canonicalFile)
		{
			return entry;
		}
	}
	return std::nullopt;
}

void Vst2Manager::runScanThread(bool forceRescan, QStringList roots,
	QString primaryRoot)
{
	for (;;)
	{
		if (!isShuttingDown())
		{
			performScan(forceRescan, roots, primaryRoot);
		}

		if (!isShuttingDown())
		{
			QMetaObject::invokeMethod(&PluginCatalog::instance(), [this]()
			{
				if (!isShuttingDown())
				{
					PluginCatalog::instance().refresh();
				}
			}, Qt::QueuedConnection);
		}

		std::lock_guard<std::mutex> lock(m_scanMutex);
		if (isShuttingDown())
		{
			m_pendingRescan = false;
			m_pendingRoots.clear();
			m_pendingPrimaryRoot.clear();
			m_scanRunning = false;
			break;
		}
		if (m_pendingRescan)
		{
			m_pendingRescan = false;
			forceRescan = true;
			roots = m_pendingRoots;
			primaryRoot = m_pendingPrimaryRoot;
			m_pendingRoots.clear();
			m_pendingPrimaryRoot.clear();
			continue;
		}
		m_scanRunning = false;
		break;
	}
}

void Vst2Manager::performScan(bool forceRescan, const QStringList& roots,
	const QString& primaryRoot)
{
	if (isShuttingDown())
	{
		return;
	}

	std::vector<Entry> previous;
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		previous = m_entries;
	}
	std::map<QString, Entry> previousByKey;
	for (const Entry& entry : previous)
	{
		previousByKey[canonicalEntryKey(entry.absolutePath)] = entry;
	}

	const QStringList filters = {
		QStringLiteral("*.dll")
#ifdef MXM_BUILD_LINUX
		, QStringLiteral("*.so")
#endif
	};

	std::vector<Entry> results;
	QSet<QString> seenFiles;
	for (const QString& root : roots)
	{
		if (isShuttingDown())
		{
			return;
		}
		if (root.isEmpty())
		{
			continue;
		}

		QDirIterator it(root, filters, QDir::Files, QDirIterator::Subdirectories);
		while (it.hasNext())
		{
			if (isShuttingDown())
			{
				return;
			}
			const QString rawAbsolute = QDir::cleanPath(it.next());
			const QString dedupeKey = canonicalEntryKey(rawAbsolute);
			if (seenFiles.contains(dedupeKey))
			{
				continue;
			}
			seenFiles.insert(dedupeKey);

			const QFileInfo info(rawAbsolute);
			if (!info.exists() || !info.isFile())
			{
				continue;
			}

			const QString normalizedAbsolute = WorkstationPaths::normalizePath(rawAbsolute);
			if (normalizedAbsolute.isEmpty())
			{
				continue;
			}
			const QString keyPath = keyPathForAbsolutePath(rawAbsolute, primaryRoot);
			const qint64 fileSize = info.size();
			const qint64 modifiedMs = info.lastModified().toMSecsSinceEpoch();

			Entry entry;
			bool reused = false;
			if (!forceRescan)
			{
				const auto cached = previousByKey.find(dedupeKey);
				if (cached != previousByKey.end()
					&& cached->second.fileSize == fileSize
					&& cached->second.modifiedMs == modifiedMs)
				{
					entry = cached->second;
					entry.file = keyPath;
					entry.absolutePath = normalizedAbsolute;
					entry.fileSize = fileSize;
					entry.modifiedMs = modifiedMs;
					reused = true;
				}
			}
			if (!reused)
			{
				const std::optional<Entry> probed = probeFile(
					normalizedAbsolute, keyPath, fileSize, modifiedMs);
				if (!probed)
				{
					return;
				}
				entry = *probed;
			}
			results.push_back(std::move(entry));
		}
	}

	if (isShuttingDown())
	{
		return;
	}
	sortEntries(results);
	if (isShuttingDown())
	{
		return;
	}
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		if (isShuttingDown())
		{
			return;
		}
		m_entries = results;
	}
	if (isShuttingDown())
	{
		return;
	}
	saveCache(results);
}

std::optional<Vst2Manager::Entry> Vst2Manager::probeFile(
	const QString& absolutePath, const QString& keyPath, qint64 fileSize,
	qint64 modifiedMs) const
{
	if (isShuttingDown())
	{
		return std::nullopt;
	}

	Entry entry;
	entry.absolutePath = absolutePath;
	entry.file = keyPath;
	entry.fileSize = fileSize;
	entry.modifiedMs = modifiedMs;

	// Explicitly headless: probing must never create a native plugin window even
	// when the application GUI is running. VstPlugin dereferences Engine and
	// ConfigManager state, so never enter it once shutdown has started.
	if (isShuttingDown())
	{
		return std::nullopt;
	}
	VstPlugin plugin(absolutePath, true, false);
	if (plugin.failed())
	{
		entry.valid = false;
		entry.diagnostic = QStringLiteral("Failed to load VST2 plugin");
		return entry;
	}

	entry.valid = true;
	entry.name = plugin.name().trimmed();
	entry.vendor = plugin.vendorString().trimmed();
	entry.product = plugin.productString().trimmed();
	entry.isSynth = plugin.isSynth();
	entry.hasEditor = plugin.hasEditorFlag();
	entry.inputCount = std::max(0, plugin.inputCount());
	entry.outputCount = std::max(0, plugin.outputCount());
	return entry;
}

} // namespace mxm
