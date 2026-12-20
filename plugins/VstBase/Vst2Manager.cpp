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

using Vst2Entry = Vst2Manager::Entry;

using DoubleCacheField = std::pair<const char*, qint64 Vst2Entry::*>;
constexpr DoubleCacheField kDoubleCacheFields[] = {
	{ "size", &Vst2Entry::fileSize },
	{ "mtime", &Vst2Entry::modifiedMs },
};
using BoolCacheField = std::pair<const char*, bool Vst2Entry::*>;
constexpr BoolCacheField kBoolCacheFields[] = {
	{ "valid", &Vst2Entry::valid },
	{ "isSynth", &Vst2Entry::isSynth },
	{ "hasEditor", &Vst2Entry::hasEditor },
};
using IntCacheField = std::pair<const char*, int Vst2Entry::*>;
constexpr IntCacheField kIntCacheFields[] = {
	{ "inputCount", &Vst2Entry::inputCount },
	{ "outputCount", &Vst2Entry::outputCount },
};
using StringCacheField = std::pair<const char*, QString Vst2Entry::*>;
constexpr StringCacheField kStringCacheFields[] = {
	{ "name", &Vst2Entry::name },
	{ "vendor", &Vst2Entry::vendor },
	{ "product", &Vst2Entry::product },
	{ "diagnostic", &Vst2Entry::diagnostic },
};

QString cacheKey(const char* key)
{
	return QString::fromLatin1(key);
}

QString canonicalEntryKey(const QString& absolutePath)
{
	return WorkstationPaths::canonicalDedupeKey(absolutePath);
}

bool isPathInsideRoot(const QString& relative)
{
	return !relative.isEmpty() && relative != QStringLiteral("..")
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
			return cmp != 0 ? cmp < 0
				: QString::compare(a.file, b.file, Qt::CaseInsensitive) < 0;
		});
}

PluginCatalogEntry toCatalogEntry(const Vst2Manager::Entry& entry)
{
	const QString idKey = !entry.canonicalKey.isEmpty()
		? entry.canonicalKey : canonicalEntryKey(entry.absolutePath);
	if (!entry.valid)
	{
		return PluginCatalogEntry{
			.id = QStringLiteral("vst2:") + idKey,
			.name = entry.name.isEmpty() ? QFileInfo(entry.file).baseName() : entry.name,
			.vendor = entry.vendor,
			.category = QStringLiteral("Plugin"),
			.format = PluginFormat::Vst2,
			.pluginType = Plugin::Type::Undefined,
			.status = PluginStatus::Failed,
			.location = entry.absolutePath,
			.diagnostic = entry.diagnostic.isEmpty()
				? QStringLiteral("Failed to load VST2 plugin") : entry.diagnostic };
	}
	return PluginCatalogEntry{
		.id = QStringLiteral("vst2:") + idKey,
		.name = entry.name.isEmpty() ? QFileInfo(entry.file).baseName() : entry.name,
		.vendor = entry.vendor,
		.category = entry.isSynth ? QStringLiteral("Instrument") : QStringLiteral("Effect"),
		.format = PluginFormat::Vst2,
		.pluginType = entry.isSynth ? Plugin::Type::Instrument : Plugin::Type::Effect,
		.status = PluginStatus::Available,
		.location = entry.absolutePath,
		.hostDescriptorName = entry.isSynth ? QStringLiteral("vestige") : QStringLiteral("vsteffect") };
}

} // namespace

Vst2Manager::Vst2Manager()
{
	PluginCatalog::instance().registerFormatProvider(
		PluginFormat::Vst2,
		[this](bool forceRescan, std::vector<PluginCatalogEntry>& out)
		{
			if (isShuttingDown()) { return; }
			if (forceRescan)
			{
				ensureCacheLoaded();
				requestScan(true);
			}
			else { ensureStarted(); }
			for (const Entry& entry : entries())
				out.push_back(toCatalogEntry(entry));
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
		m_pendingScan.reset();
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
	if (isShuttingDown()) { return; }
	ensureCacheLoaded();
	bool startInitialScan = false;
	{
		std::lock_guard<std::mutex> lock(m_scanMutex);
		if (isShuttingDown() || Engine::getSong() == nullptr
			|| Engine::audioEngine() == nullptr)
		{
			return;
		}
		if (!m_initialScanStarted)
		{
			m_initialScanStarted = true;
			startInitialScan = true;
		}
	}
	if (startInitialScan) { requestScan(false); }
}

void Vst2Manager::requestScan(bool forceRescan)
{
	if (isShuttingDown()) { return; }
	ensureCacheLoaded();

	std::lock_guard<std::mutex> lock(m_scanMutex);
	if (isShuttingDown()) { m_pendingScan.reset(); return; }
	if (Engine::getSong() == nullptr || Engine::audioEngine() == nullptr) { return; }
	const SearchRoots searchRoots = captureSearchRoots();
	if (isShuttingDown()) { m_pendingScan.reset(); return; }
	m_initialScanStarted = true;
	if (m_scanRunning)
	{
		if (forceRescan) { m_pendingScan = searchRoots; }
		return;
	}
	if (m_scanThread != nullptr)
	{
		m_scanThread->wait();
		delete m_scanThread;
		m_scanThread = nullptr;
	}
	m_scanRunning = true;
	m_scanThread = QThread::create([this, forceRescan,
		roots = searchRoots.roots, primaryRoot = searchRoots.primaryRoot]() {
		runScanThread(forceRescan, roots, primaryRoot);
	});
	m_scanThread->start();
}

Vst2Manager::SearchRoots Vst2Manager::captureSearchRoots()
{
	SearchRoots result;
	result.roots = WorkstationPaths::instance().resolvedPaths(LibraryCategory::Vst2, true);
	if (const auto* config = ConfigManager::inst();
		config != nullptr && !config->vstDir().isEmpty())
	{
		result.primaryRoot = WorkstationPaths::normalizePath(config->vstDir());
	}
	return result;
}

QString Vst2Manager::keyPathForAbsolutePath(const QString& absolutePath,
	const QString& primaryRoot)
{
	const QString normalizedRoot = WorkstationPaths::normalizePath(primaryRoot);
	if (normalizedRoot.isEmpty()) { return absolutePath; }
	const QDir rootDir(normalizedRoot);
	const QString lexicalRelative = rootDir.relativeFilePath(QDir::cleanPath(absolutePath));
	if (isPathInsideRoot(lexicalRelative)) { return lexicalRelative; }
	const QString normalizedRelative = rootDir.relativeFilePath(
		WorkstationPaths::normalizePath(absolutePath));
	return isPathInsideRoot(normalizedRelative) ? normalizedRelative : absolutePath;
}

QString Vst2Manager::cacheFilePath()
{
	const QString cacheDirectory = QStandardPaths::writableLocation(
		QStandardPaths::CacheLocation);
	return cacheDirectory.isEmpty()
		? QString() : cacheDirectory + QStringLiteral("/vst2-plugin-index.json");
}

void Vst2Manager::ensureCacheLoaded() const
{
	std::lock_guard<std::mutex> cacheLock(m_cacheMutex);
	if (m_cacheLoaded) { return; }
	m_cacheLoaded = true;
	const QString path = cacheFilePath();
	if (path.isEmpty()) { return; }
	QFile cacheFile(path);
	if (!cacheFile.open(QIODevice::ReadOnly)) { return; }
	QJsonParseError parseError;
	const QJsonDocument document = QJsonDocument::fromJson(cacheFile.readAll(), &parseError);
	if (parseError.error != QJsonParseError::NoError || !document.isObject()) { return; }
	const QJsonObject root = document.object();
	if (root.value(QStringLiteral("schema")).toInt() != Vst2CacheSchemaVersion) { return; }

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
		if (entry.absolutePath.isEmpty()) { continue; }
		entry.canonicalKey = canonicalEntryKey(entry.absolutePath);
		entry.file = record.value(QStringLiteral("file")).toString();
		if (entry.file.isEmpty()) { entry.file = entry.absolutePath; }
		for (const auto& field : kDoubleCacheFields)
			entry.*(field.second) = static_cast<qint64>(
				record.value(cacheKey(field.first)).toDouble());
		for (const auto& field : kBoolCacheFields)
			entry.*(field.second) = record.value(cacheKey(field.first)).toBool();
		for (const auto& field : kIntCacheFields)
			entry.*(field.second) = record.value(cacheKey(field.first)).toInt();
		for (const auto& field : kStringCacheFields)
			entry.*(field.second) = record.value(cacheKey(field.first)).toString();
		loaded.push_back(std::move(entry));
	}
	sortEntries(loaded);
	std::lock_guard<std::mutex> lock(m_mutex);
	m_entries = std::move(loaded);
}

void Vst2Manager::saveCache(const std::vector<Entry>& entries) const
{
	const QString path = cacheFilePath();
	if (path.isEmpty()) { return; }
	QJsonObject entriesObject;
	for (const Entry& entry : entries)
	{
		if (entry.absolutePath.isEmpty()) { continue; }
		QJsonObject record;
		record.insert(QStringLiteral("file"), entry.file);
		for (const auto& field : kDoubleCacheFields)
			record.insert(cacheKey(field.first),
				static_cast<double>(entry.*(field.second)));
		for (const auto& field : kBoolCacheFields)
			record.insert(cacheKey(field.first), entry.*(field.second));
		for (const auto& field : kIntCacheFields)
			record.insert(cacheKey(field.first), entry.*(field.second));
		for (const auto& field : kStringCacheFields)
		{
			const QString& value = entry.*(field.second);
			if (!value.isEmpty()) { record.insert(cacheKey(field.first), value); }
		}
		entriesObject.insert(entry.absolutePath, record);
	}
	QJsonObject root;
	root.insert(QStringLiteral("schema"), Vst2CacheSchemaVersion);
	root.insert(QStringLiteral("entries"), entriesObject);
	QDir().mkpath(QFileInfo(path).absolutePath());
	QSaveFile cacheFile(path);
	if (!cacheFile.open(QIODevice::WriteOnly)) { return; }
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
		if (entry.valid) { result.push_back(entry); }
	return result;
}

std::optional<Vst2Manager::Entry> Vst2Manager::entryForFile(const QString& file) const
{
	if (file.isEmpty()) { return std::nullopt; }
	ensureCacheLoaded();
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		for (const Entry& entry : m_entries)
			if (entry.file == file || entry.absolutePath == file) { return entry; }
	}
	const QString canonicalFile = canonicalEntryKey(
		WorkstationPaths::resolveVst2Path(file));
	std::lock_guard<std::mutex> lock(m_mutex);
	for (const Entry& entry : m_entries)
	{
		if (!entry.canonicalKey.isEmpty() && entry.canonicalKey == canonicalFile)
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
		if (!isShuttingDown()) { performScan(forceRescan, roots, primaryRoot); }
		if (!isShuttingDown())
		{
			QMetaObject::invokeMethod(&PluginCatalog::instance(), [this]()
			{
				if (!isShuttingDown()) { PluginCatalog::instance().refresh(); }
			}, Qt::QueuedConnection);
		}

		std::lock_guard<std::mutex> lock(m_scanMutex);
		if (isShuttingDown())
		{
			m_pendingScan.reset();
			m_scanRunning = false;
			break;
		}
		if (m_pendingScan)
		{
			forceRescan = true;
			roots = std::move(m_pendingScan->roots);
			primaryRoot = std::move(m_pendingScan->primaryRoot);
			m_pendingScan.reset();
			continue;
		}
		m_scanRunning = false;
		break;
	}
}

void Vst2Manager::performScan(bool forceRescan, const QStringList& roots,
	const QString& primaryRoot)
{
	if (isShuttingDown()) { return; }
	std::vector<Entry> previous;
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		previous = m_entries;
	}
	std::map<QString, Entry> previousByKey;
	for (const Entry& entry : previous)
		previousByKey[canonicalEntryKey(entry.absolutePath)] = entry;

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
		if (isShuttingDown()) { return; }
		if (root.isEmpty()) { continue; }
		QDirIterator it(root, filters, QDir::Files, QDirIterator::Subdirectories);
		while (it.hasNext())
		{
			if (isShuttingDown()) { return; }
			const QString rawAbsolute = QDir::cleanPath(it.next());
			const QString dedupeKey = canonicalEntryKey(rawAbsolute);
			if (seenFiles.contains(dedupeKey)) { continue; }
			seenFiles.insert(dedupeKey);
			const QFileInfo info(rawAbsolute);
			if (!info.exists() || !info.isFile()) { continue; }
			const QString normalizedAbsolute = WorkstationPaths::normalizePath(rawAbsolute);
			if (normalizedAbsolute.isEmpty()) { continue; }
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
				if (!probed) { return; }
				entry = *probed;
			}
			results.push_back(std::move(entry));
		}
	}

	if (isShuttingDown()) { return; }
	sortEntries(results);
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		if (isShuttingDown()) { return; }
		m_entries = results;
	}
	if (isShuttingDown()) { return; }
	saveCache(results);
}

std::optional<Vst2Manager::Entry> Vst2Manager::probeFile(
	const QString& absolutePath, const QString& keyPath, qint64 fileSize,
	qint64 modifiedMs) const
{
	if (isShuttingDown()) { return std::nullopt; }
	Entry entry;
	entry.absolutePath = absolutePath;
	entry.canonicalKey = canonicalEntryKey(absolutePath);
	entry.file = keyPath;
	entry.fileSize = fileSize;
	entry.modifiedMs = modifiedMs;

	// Explicitly headless: probing must never create a native plugin window even
	// when the application GUI is running. VstPlugin dereferences Engine and
	// ConfigManager state, so never enter it once shutdown has started.
	if (isShuttingDown()) { return std::nullopt; }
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
