/*
 * PresetIndex.h - Headless root-keyed preset indexing service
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

#ifndef MXM_PRESET_INDEX_H
#define MXM_PRESET_INDEX_H

#include <atomic>
#include <mutex>

#include <QHash>
#include <QMap>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QVector>

#include "mxm_export.h"

namespace mxm
{

struct PresetEntry
{
	enum class Kind
	{
		Xpf,
		Xiz,
		Vst3Preset,
		FxpPatch,
		GenericVendorPreset
	};

	Kind kind = Kind::Xpf;
	QString name;
	QString bank;
	QString filePath;
	QString instrumentName;
	QString subKeyCid;
	QString subKeyUri;
	QString subKeyModule;
	QString subKeyFile;
	QString targetDisplayName;
	QMap<QString, QString> keyAttrs;
};

//! Headless, root-keyed preset indexing service shared across GUI browsers,
//! CLI tooling, and future background scanners. Strictly independent of Qt Widgets.
class MXM_EXPORT PresetIndex : public QObject
{
	Q_OBJECT
public:
	enum class RootKind
	{
		Configured,
		Vst3,
		SurgeXt,
		Uhe
	};

	static PresetIndex& instance();

	//! Extracts a " / "-joined bank display path relative to @p rootDir,
	//! optionally stripping a leading @p skipFolder and/or "Presets" folder.
	static QString extractPresetBank(
		const QString& rootDir,
		const QString& filePath,
		const QString& skipFolder = QString());

	//! Scans all active roots once if not yet initialized.
	void ensureInitialized();

	//! Scans only @p rootPath, updates its bucket in m_entriesByRoot,
	//! rebuilds in-memory lookup maps, and emits indexUpdated().
	void addRoot(const QString& rootPath, RootKind kind = RootKind::Configured);

	//! Removes @p rootPath from m_entriesByRoot with zero disk I/O,
	//! rebuilds in-memory lookup maps, and emits indexUpdated().
	void removeRoot(const QString& rootPath);

	//! Performs an explicit full refresh across all active roots.
	void rescanAll();

	//! Thread-safe value-returning lookup helpers.
	QVector<PresetEntry> presetsForInstrument(const QString& instrumentName) const;
	QVector<PresetEntry> presetsForVst3Cid(const QString& cid) const;
	QVector<PresetEntry> presetsForDisplayName(const QString& displayNameLower) const;
	QVector<PresetEntry> genericFxpPresets() const;

	//! Direct references to the cached merged lookup maps (GUI-thread access).
	const QHash<QString, QVector<PresetEntry>>& byInstrument() const { return m_byInstrument; }
	const QHash<QString, QVector<PresetEntry>>& byVst3Cid() const { return m_byVst3Cid; }
	const QHash<QString, QVector<PresetEntry>>& byDisplayNameSubstring() const
	{
		return m_byDisplayNameSubstring;
	}

signals:
	void indexUpdated();

private:
	struct RootBucket
	{
		RootKind kind = RootKind::Configured;
		QString rootPath;
		QVector<PresetEntry> entries;
	};

	explicit PresetIndex(QObject* parent = nullptr);

	void rebuildMergedIndexLocked();
	static QVector<PresetEntry> scanRootDirectory(const QString& rootPath, RootKind kind);
	static QStringList configuredPresetDirs();
	static QStringList vst3PresetDirs();
	static QStringList surgeXtPresetDirs();
	static QStringList uhePresetDirs();

	mutable std::mutex m_mutex;
	std::atomic<bool> m_initialized{false};
	QHash<QString, RootBucket> m_entriesByRoot;
	QHash<QString, QVector<PresetEntry>> m_byInstrument;
	QHash<QString, QVector<PresetEntry>> m_byVst3Cid;
	QHash<QString, QVector<PresetEntry>> m_byDisplayNameSubstring;
	QVector<PresetEntry> m_genericFxp;
};

} // namespace mxm

#endif
