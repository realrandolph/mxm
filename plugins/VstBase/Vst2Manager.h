/*
 * Vst2Manager.h - VST2 plugin discovery, probing and cache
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

#ifndef MXM_VST2_MANAGER_H
#define MXM_VST2_MANAGER_H

#include <atomic>
#include <mutex>
#include <optional>
#include <vector>

#include <QString>
#include <QStringList>
#include <QtGlobal>

#include "vstbase_export.h"

class QThread;

namespace mxm
{

class Vst2Manager;

//! Background VST2 scanning worker.
class Vst2ScanThread;

//! Discovers, probes and caches VST2 plugins using the isolated remote helper.
class VSTBASE_EXPORT Vst2Manager
{
public:
	struct Entry
	{
		QString file;          //!< key path: relative under primary vstDir, else absolute
		QString absolutePath;  //!< normalized absolute path used as cache key
		QString name;
		QString vendor;
		QString product;
		QString diagnostic;
		bool isSynth = false;
		bool hasEditor = false;
		int inputCount = 0;
		int outputCount = 0;
		bool valid = false;
		qint64 fileSize = 0;
		qint64 modifiedMs = 0;
	};

	static Vst2Manager& instance();

	//! Loads the cache if needed and starts the initial background scan once.
	void ensureStarted();

	//! Requests a background scan. @p forceRescan ignores cached probe results.
	void requestScan(bool forceRescan = false);

	//! Thread-safe snapshot of all indexed entries (valid and failed).
	std::vector<Entry> entries() const;

	//! Thread-safe snapshot of valid, loadable plugin entries.
	std::vector<Entry> validEntries() const;

	//! Looks up an entry by key file attribute or absolute path.
	std::optional<Entry> entryForFile(const QString& file) const;

private:
	Vst2Manager();
	~Vst2Manager();

	Vst2Manager(const Vst2Manager&) = delete;
	Vst2Manager& operator=(const Vst2Manager&) = delete;

	struct SearchRoots
	{
		QStringList roots;
		QString primaryRoot;
	};

	static SearchRoots captureSearchRoots();
	static QString keyPathForAbsolutePath(const QString& absolutePath,
		const QString& primaryRoot);
	static QString cacheFilePath();

	void ensureCacheLoaded() const;
	void saveCache(const std::vector<Entry>& entries) const;

	void runScanThread(bool forceRescan, QStringList roots, QString primaryRoot);
	void performScan(bool forceRescan, const QStringList& roots, const QString& primaryRoot);
	std::optional<Entry> probeFile(const QString& absolutePath, const QString& keyPath,
		qint64 fileSize, qint64 modifiedMs) const;
	void shutdown();
	bool isShuttingDown() const;

	mutable std::mutex m_mutex;
	mutable std::vector<Entry> m_entries;

	mutable std::mutex m_cacheMutex;
	mutable bool m_cacheLoaded = false;

	std::mutex m_scanMutex;
	QThread* m_scanThread = nullptr;
	std::atomic<bool> m_shuttingDown{false};
	bool m_scanRunning = false;
	bool m_initialScanStarted = false;
	bool m_pendingRescan = false;
	QStringList m_pendingRoots;
	QString m_pendingPrimaryRoot;

	friend class Vst2ScanThread;
};

} // namespace mxm

#endif // MXM_VST2_MANAGER_H
