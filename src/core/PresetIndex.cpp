/*
 * PresetIndex.cpp - Headless root-keyed preset indexing service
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

#include "PresetIndex.h"

#include <algorithm>
#include <cstring>

#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QSet>
#include <QXmlStreamReader>
#include <QtEndian>

#include "ConfigManager.h"
#include "WorkstationPaths.h"

namespace mxm
{

namespace
{

QString lexicalDedupeKey(const QString& path)
{
	QString cleaned = QDir::cleanPath(path.trimmed());
#ifdef MXM_BUILD_WIN32
	cleaned = cleaned.toLower();
#endif
	return cleaned;
}

void sortPresetList(QVector<PresetEntry>& list)
{
	std::sort(list.begin(), list.end(), [](const PresetEntry& a, const PresetEntry& b)
	{
		const int bankCmp = QString::compare(a.bank, b.bank, Qt::CaseInsensitive);
		if (bankCmp != 0) { return bankCmp < 0; }
		const int nameCmp = QString::compare(a.name, b.name, Qt::CaseInsensitive);
		return nameCmp != 0
			? nameCmp < 0
			: QString::compare(a.filePath, b.filePath, Qt::CaseInsensitive) < 0;
	});
}

//! Fast, zero-dependency 48-byte header parser for Steinberg `.vstpreset` files.
//! Extracts the lowercase 32-character ASCII class ID (cid) without reading chunk data.
QString readVst3PresetCid(const QString& filePath)
{
	constexpr qint64 kHeaderSize = 48;

	QFile file(filePath);
	if (!file.open(QIODevice::ReadOnly)) { return {}; }
	if (file.size() < kHeaderSize) { return {}; }

	const QByteArray header = file.read(kHeaderSize);
	if (header.size() != kHeaderSize || std::memcmp(header.constData(), "VST3", 4) != 0)
	{
		return {};
	}

	const qint32 version = qFromLittleEndian<qint32>(
		reinterpret_cast<const uchar*>(header.constData() + 4));
	const qint64 chunkListOffset = qFromLittleEndian<qint64>(
		reinterpret_cast<const uchar*>(header.constData() + 40));
	if (version < 0 || chunkListOffset < kHeaderSize)
	{
		return {};
	}

	const QString cid = QString::fromLatin1(header.constData() + 8, 32).trimmed().toLower();
	return cid.size() == 32 ? cid : QString();
}

//! Fast streaming XML header scan that extracts the owning instrument name and
//! sub-plugin identity attributes (`cid`/`module`, `uri`, `file`, and generic
//! `<key><attribute/></key>`) from an `.xpf` preset.
PresetEntry readXpfPresetEntry(const QString& filePath)
{
	PresetEntry entry;
	entry.kind = PresetEntry::Kind::Xpf;
	entry.filePath = filePath;
	entry.name = QFileInfo(filePath).completeBaseName();

	QFile file(filePath);
	if (!file.open(QIODevice::ReadOnly)) { return entry; }

	QXmlStreamReader xml(&file);
	bool inInstrumentTrack = false;
	bool inInstrument = false;
	bool inKey = false;
	while (!xml.atEnd())
	{
		const auto token = xml.readNext();
		if (token == QXmlStreamReader::StartElement)
		{
			const QStringView tag = xml.name();
			if (!inInstrumentTrack)
			{
				if (tag == QLatin1String("instrumenttrack"))
				{
					inInstrumentTrack = true;
				}
				continue;
			}

			if (!inInstrument)
			{
				if (tag == QLatin1String("instrument"))
				{
					entry.instrumentName = xml.attributes()
						.value(QLatin1String("name")).toString().trimmed().toLower();
					inInstrument = true;
					continue;
				}

				// Legacy .xpf files place the instrument tag directly inside <instrumenttrack>.
				if (tag != QLatin1String("eldata")
					&& tag != QLatin1String("arpeggiator")
					&& tag != QLatin1String("chordcreator")
					&& tag != QLatin1String("midiport")
					&& tag != QLatin1String("fxchain")
					&& tag != QLatin1String("midicontrollers")
					&& tag != QLatin1String("microtuner"))
				{
					entry.instrumentName = tag.toString().trimmed().toLower();
					inInstrument = true;
				}
				continue;
			}

			if (tag == QLatin1String("key"))
			{
				inKey = true;
				continue;
			}
			if (inKey && tag == QLatin1String("attribute"))
			{
				const QString attrName = xml.attributes()
					.value(QLatin1String("name")).toString().trimmed().toLower();
				const QString attrVal = xml.attributes()
					.value(QLatin1String("value")).toString().trimmed();
				if (!attrName.isEmpty() && !attrVal.isEmpty())
				{
					entry.keyAttrs.insert(attrName, attrVal);
					if (attrName == QLatin1String("cid")) { entry.subKeyCid = attrVal.toLower(); }
					else if (attrName == QLatin1String("uri")) { entry.subKeyUri = attrVal.toLower(); }
					else if (attrName == QLatin1String("module")) { entry.subKeyModule = attrVal; }
					else if (attrName == QLatin1String("file")) { entry.subKeyFile = attrVal; }
				}
				continue;
			}
			if (tag == QLatin1String("vestige"))
			{
				const QString pluginPath = xml.attributes()
					.value(QLatin1String("plugin")).toString().trimmed();
				if (!pluginPath.isEmpty())
				{
					entry.subKeyFile = pluginPath;
				}
			}
		}
		else if (token == QXmlStreamReader::EndElement)
		{
			const QStringView tag = xml.name();
			if (inKey && tag == QLatin1String("key"))
			{
				inKey = false;
			}
			else if (inInstrument && tag == QLatin1String("instrument"))
			{
				break;
			}
			else if (inInstrumentTrack && tag == QLatin1String("instrumenttrack"))
			{
				break;
			}
		}
	}
	return entry;
}

int rootKindPriority(PresetIndex::RootKind kind)
{
	switch (kind)
	{
		case PresetIndex::RootKind::Configured: return 0;
		case PresetIndex::RootKind::Vst3: return 1;
		case PresetIndex::RootKind::SurgeXt: return 2;
		case PresetIndex::RootKind::Uhe: return 3;
	}
	return 4;
}

} // namespace

PresetIndex& PresetIndex::instance()
{
	static PresetIndex s_instance;
	return s_instance;
}

PresetIndex::PresetIndex(QObject* parent)
	: QObject(parent)
{
	connect(&WorkstationPaths::instance(), &WorkstationPaths::pathsDelta, this,
		[this](LibraryCategory category, const QStringList& added, const QStringList& removed) {
			if (category != LibraryCategory::Presets) { return; }
			if (!m_initialized.load(std::memory_order_acquire)) { return; }
			for (const QString& path : removed)
			{
				removeRoot(path);
			}
			for (const QString& path : added)
			{
				addRoot(path, RootKind::Configured);
			}
		});
}

QString PresetIndex::extractPresetBank(
	const QString& rootDir, const QString& filePath, const QString& skipFolder)
{
	const QFileInfo fi(filePath);
	const QString relDir = QDir(rootDir).relativeFilePath(fi.absolutePath());
	if (relDir.isEmpty() || relDir == QLatin1String(".") || relDir.startsWith(QLatin1String("..")))
	{
		return {};
	}
	QStringList parts = relDir.split(QLatin1Char('/'), Qt::SkipEmptyParts);
	if (!parts.isEmpty() && !skipFolder.isEmpty()
		&& parts.first().compare(skipFolder, Qt::CaseInsensitive) == 0)
	{
		parts.removeFirst();
	}
	if (!parts.isEmpty()
		&& parts.first().compare(QLatin1String("Presets"), Qt::CaseInsensitive) == 0)
	{
		parts.removeFirst();
	}
	return parts.join(QStringLiteral(" / "));
}

QStringList PresetIndex::configuredPresetDirs()
{
	QStringList dirs;
	if (const auto* cfg = ConfigManager::inst())
	{
		dirs.append(cfg->userPresetsDir());
		dirs.append(cfg->factoryPresetsDir());
	}
	dirs.append(WorkstationPaths::instance().resolvedPaths(LibraryCategory::Presets, true));
	return dirs;
}

QStringList PresetIndex::vst3PresetDirs()
{
	QStringList dirs;
#if defined(Q_OS_MACOS)
	dirs.append(QDir::homePath() + QStringLiteral("/Library/Audio/Presets"));
	dirs.append(QStringLiteral("/Library/Audio/Presets"));
#elif defined(Q_OS_WIN)
	const QString appData = qEnvironmentVariable("APPDATA");
	const QString programData = qEnvironmentVariable("PROGRAMDATA");
	if (!appData.isEmpty())
	{
		dirs.append(appData + QStringLiteral("/VST3 Presets"));
	}
	if (!programData.isEmpty())
	{
		dirs.append(programData + QStringLiteral("/VST3 Presets"));
	}
#else
	dirs.append(QDir::homePath() + QStringLiteral("/.vst3/presets"));
	dirs.append(QStringLiteral("/usr/share/vst3/presets"));
	dirs.append(QStringLiteral("/usr/local/share/vst3/presets"));
#endif
	return dirs;
}

QStringList PresetIndex::surgeXtPresetDirs()
{
	QStringList dirs;
#if defined(Q_OS_MACOS)
	dirs.append(QStringLiteral("/Library/Application Support/Surge XT/patches_factory"));
	dirs.append(QDir::homePath() + QStringLiteral("/Library/Application Support/Surge XT/patches_user"));
	dirs.append(QDir::homePath() + QStringLiteral("/Documents/Surge XT/Patches"));
#elif defined(Q_OS_WIN)
	const QString programData = qEnvironmentVariable("PROGRAMDATA");
	if (!programData.isEmpty())
	{
		dirs.append(programData + QStringLiteral("/Surge XT/patches_factory"));
		dirs.append(programData + QStringLiteral("/Surge XT/patches_3rdparty"));
	}
	dirs.append(QDir::homePath() + QStringLiteral("/Documents/Surge XT/Patches"));
#else
	dirs.append(QStringLiteral("/usr/share/surge-xt/patches_factory"));
	dirs.append(QStringLiteral("/usr/share/surge-xt/patches_3rdparty"));
	dirs.append(QStringLiteral("/usr/local/share/surge-xt/patches_factory"));
	dirs.append(QDir::homePath() + QStringLiteral("/.local/share/Surge XT/patches_user"));
	dirs.append(QDir::homePath() + QStringLiteral("/Documents/Surge XT/Patches"));
#endif
	return dirs;
}

QStringList PresetIndex::uhePresetDirs()
{
	QStringList dirs;
#if defined(Q_OS_MACOS)
	dirs.append(QDir::homePath() + QStringLiteral("/Library/Audio/Presets/u-he"));
	dirs.append(QStringLiteral("/Library/Audio/Presets/u-he"));
#elif defined(Q_OS_WIN)
	dirs.append(QDir::homePath() + QStringLiteral("/Documents/u-he"));
	const QString programData = qEnvironmentVariable("PROGRAMDATA");
	if (!programData.isEmpty())
	{
		dirs.append(programData + QStringLiteral("/u-he"));
	}
#else
	dirs.append(QDir::homePath() + QStringLiteral("/.u-he"));
	dirs.append(QStringLiteral("/usr/share/u-he"));
#endif
	return dirs;
}

QVector<PresetEntry> PresetIndex::scanRootDirectory(const QString& rootPath, RootKind kind)
{
	QVector<PresetEntry> entries;
	if (rootPath.isEmpty()) { return entries; }
	const QDir dir(rootPath);
	if (!dir.exists()) { return entries; }
	const QString normalizedRoot = WorkstationPaths::normalizePath(dir.absolutePath());

	QStringList nameFilters;
	switch (kind)
	{
		case RootKind::Configured:
			nameFilters = {
				QStringLiteral("*.xpf"),
				QStringLiteral("*.xiz"),
				QStringLiteral("*.vstpreset"),
				QStringLiteral("*.fxp"),
				QStringLiteral("*.fxb")
			};
			break;
		case RootKind::Vst3:
			nameFilters = { QStringLiteral("*.vstpreset") };
			break;
		case RootKind::SurgeXt:
			nameFilters = { QStringLiteral("*.fxp"), QStringLiteral("*.fxb") };
			break;
		case RootKind::Uhe:
			nameFilters = { QStringLiteral("*.h2p") };
			break;
	}

	QSet<QString> seenFiles;
	QDirIterator it(normalizedRoot, nameFilters,
		QDir::Files | QDir::Readable, QDirIterator::Subdirectories);
	while (it.hasNext())
	{
		const QString filePath = it.next();
		const QString fileKey = WorkstationPaths::canonicalDedupeKey(filePath);
		if (seenFiles.contains(fileKey)) { continue; }
		seenFiles.insert(fileKey);

		const QFileInfo fi(filePath);
		const QString suffix = fi.suffix().toLower();
		if (kind == RootKind::Configured)
		{
			if (suffix == QLatin1String("xpf"))
			{
				PresetEntry entry = readXpfPresetEntry(filePath);
				if (entry.instrumentName.isEmpty()) { continue; }
				entry.bank = extractPresetBank(normalizedRoot, filePath, entry.instrumentName);
				entries.push_back(std::move(entry));
			}
			else if (suffix == QLatin1String("xiz"))
			{
				PresetEntry entry;
				entry.kind = PresetEntry::Kind::Xiz;
				entry.filePath = filePath;
				entry.name = fi.completeBaseName();
				entry.instrumentName = QStringLiteral("zynaddsubfx");
				entry.bank = extractPresetBank(normalizedRoot, filePath, entry.instrumentName);
				entries.push_back(std::move(entry));
			}
			else if (suffix == QLatin1String("vstpreset"))
			{
				const QString cid = readVst3PresetCid(filePath);
				if (cid.isEmpty()) { continue; }
				PresetEntry entry;
				entry.kind = PresetEntry::Kind::Vst3Preset;
				entry.filePath = filePath;
				entry.name = fi.completeBaseName();
				entry.bank = extractPresetBank(normalizedRoot, filePath);
				entry.subKeyCid = cid;
				entries.push_back(std::move(entry));
			}
			else if (suffix == QLatin1String("fxp") || suffix == QLatin1String("fxb"))
			{
				PresetEntry entry;
				entry.kind = PresetEntry::Kind::FxpPatch;
				entry.filePath = filePath;
				entry.name = fi.completeBaseName();
				entry.bank = extractPresetBank(normalizedRoot, filePath);
				entry.targetDisplayName = fi.dir().dirName().toLower();
				entries.push_back(std::move(entry));
			}
		}
		else if (kind == RootKind::Vst3)
		{
			const QString cid = readVst3PresetCid(filePath);
			if (cid.isEmpty()) { continue; }
			PresetEntry entry;
			entry.kind = PresetEntry::Kind::Vst3Preset;
			entry.filePath = filePath;
			entry.name = fi.completeBaseName();
			entry.bank = extractPresetBank(normalizedRoot, filePath);
			entry.subKeyCid = cid;
			entries.push_back(std::move(entry));
		}
		else if (kind == RootKind::SurgeXt)
		{
			PresetEntry entry;
			entry.kind = PresetEntry::Kind::FxpPatch;
			entry.filePath = filePath;
			entry.name = fi.completeBaseName();
			entry.bank = extractPresetBank(normalizedRoot, filePath, QStringLiteral("surge xt"));
			entry.targetDisplayName = QStringLiteral("surge xt");
			entries.push_back(std::move(entry));
		}
		else if (kind == RootKind::Uhe)
		{
			const QString relPath = QDir(normalizedRoot).relativeFilePath(filePath);
			const QStringList parts = relPath.split(QLatin1Char('/'), Qt::SkipEmptyParts);
			if (parts.size() < 2) { continue; }
			const QString pluginFolder = parts.first().trimmed().toLower();
			if (pluginFolder.size() < 3) { continue; }

			PresetEntry entry;
			entry.kind = PresetEntry::Kind::GenericVendorPreset;
			entry.filePath = filePath;
			entry.name = fi.completeBaseName();
			entry.bank = extractPresetBank(normalizedRoot, filePath, parts.first());
			entry.targetDisplayName = pluginFolder;
			entries.push_back(std::move(entry));
		}
	}

	return entries;
}

void PresetIndex::rebuildMergedIndexLocked()
{
	m_byInstrument.clear();
	m_byVst3Cid.clear();
	m_byDisplayNameSubstring.clear();
	m_genericFxp.clear();

	QVector<QString> sortedKeys;
	sortedKeys.reserve(m_entriesByRoot.size());
	for (auto it = m_entriesByRoot.cbegin(); it != m_entriesByRoot.cend(); ++it)
	{
		sortedKeys.push_back(it.key());
	}
	std::sort(sortedKeys.begin(), sortedKeys.end(), [this](const QString& a, const QString& b) {
		const int prioA = rootKindPriority(m_entriesByRoot.value(a).kind);
		const int prioB = rootKindPriority(m_entriesByRoot.value(b).kind);
		return prioA != prioB ? prioA < prioB : a < b;
	});

	QSet<QString> seenFiles;
	for (const QString& key : sortedKeys)
	{
		const RootBucket& bucket = m_entriesByRoot.value(key);
		for (const PresetEntry& entry : bucket.entries)
		{
			const QString fileKey = lexicalDedupeKey(entry.filePath);
			if (seenFiles.contains(fileKey)) { continue; }
			seenFiles.insert(fileKey);

			switch (entry.kind)
			{
				case PresetEntry::Kind::Xpf:
				case PresetEntry::Kind::Xiz:
					if (!entry.instrumentName.isEmpty())
					{
						m_byInstrument[entry.instrumentName].push_back(entry);
					}
					break;
				case PresetEntry::Kind::Vst3Preset:
					if (!entry.subKeyCid.isEmpty())
					{
						m_byVst3Cid[entry.subKeyCid].push_back(entry);
					}
					break;
				case PresetEntry::Kind::FxpPatch:
					if (bucket.kind == RootKind::SurgeXt)
					{
						if (!entry.targetDisplayName.isEmpty())
						{
							m_byDisplayNameSubstring[entry.targetDisplayName].push_back(entry);
						}
					}
					else
					{
						m_genericFxp.push_back(entry);
					}
					break;
				case PresetEntry::Kind::GenericVendorPreset:
					if (!entry.targetDisplayName.isEmpty())
					{
						m_byDisplayNameSubstring[entry.targetDisplayName].push_back(entry);
					}
					break;
			}
		}
	}

	for (auto it = m_byInstrument.begin(); it != m_byInstrument.end(); ++it)
	{
		sortPresetList(*it);
	}
	for (auto it = m_byVst3Cid.begin(); it != m_byVst3Cid.end(); ++it)
	{
		sortPresetList(*it);
	}
	for (auto it = m_byDisplayNameSubstring.begin(); it != m_byDisplayNameSubstring.end(); ++it)
	{
		sortPresetList(*it);
	}
	sortPresetList(m_genericFxp);
}

void PresetIndex::ensureInitialized()
{
	if (m_initialized.load(std::memory_order_acquire)) { return; }
	rescanAll();
}

void PresetIndex::addRoot(const QString& rootPath, RootKind kind)
{
	const QString normalizedRoot = WorkstationPaths::normalizePath(rootPath);
	const QString rootKey = WorkstationPaths::canonicalDedupeKey(normalizedRoot);
	if (rootKey.isEmpty()) { return; }

	const QDir dir(normalizedRoot);
	const bool exists = dir.exists();
	QVector<PresetEntry> scanned = exists ? scanRootDirectory(normalizedRoot, kind) : QVector<PresetEntry>{};

	bool changed = false;
	{
		std::lock_guard lock(m_mutex);
		if (!exists)
		{
			changed = m_entriesByRoot.remove(rootKey) > 0;
		}
		else
		{
			m_entriesByRoot.insert(rootKey, RootBucket{
				.kind = kind,
				.rootPath = normalizedRoot,
				.entries = std::move(scanned)
			});
			changed = true;
		}
		if (changed)
		{
			rebuildMergedIndexLocked();
		}
	}

	if (changed)
	{
		emit indexUpdated();
	}
}

void PresetIndex::removeRoot(const QString& rootPath)
{
	const QString lexKey = lexicalDedupeKey(rootPath);
	if (lexKey.isEmpty()) { return; }

	bool changed = false;
	{
		std::lock_guard lock(m_mutex);
		if (m_entriesByRoot.remove(lexKey) > 0)
		{
			changed = true;
		}
		else
		{
			for (auto it = m_entriesByRoot.begin(); it != m_entriesByRoot.end();)
			{
				if (lexicalDedupeKey(it.value().rootPath) == lexKey)
				{
					it = m_entriesByRoot.erase(it);
					changed = true;
				}
				else
				{
					++it;
				}
			}
		}
		if (changed)
		{
			rebuildMergedIndexLocked();
		}
	}

	if (changed)
	{
		emit indexUpdated();
	}
}

void PresetIndex::rescanAll()
{
	struct RootSpec
	{
		QString path;
		RootKind kind;
	};

	QVector<RootSpec> roots;
	QSet<QString> seenKeys;
	auto appendUniqueRoots = [&](const QStringList& rawDirs, RootKind kind) {
		for (const QString& rawDir : rawDirs)
		{
			if (rawDir.isEmpty()) { continue; }
			const QDir dir(rawDir);
			if (!dir.exists()) { continue; }
			const QString normalized = WorkstationPaths::normalizePath(dir.absolutePath());
			const QString key = WorkstationPaths::canonicalDedupeKey(normalized);
			if (key.isEmpty() || seenKeys.contains(key)) { continue; }
			seenKeys.insert(key);
			roots.push_back(RootSpec{ .path = normalized, .kind = kind });
		}
	};

	appendUniqueRoots(configuredPresetDirs(), RootKind::Configured);
	appendUniqueRoots(vst3PresetDirs(), RootKind::Vst3);
	appendUniqueRoots(surgeXtPresetDirs(), RootKind::SurgeXt);
	appendUniqueRoots(uhePresetDirs(), RootKind::Uhe);

	QHash<QString, RootBucket> newBuckets;
	for (const RootSpec& spec : roots)
	{
		const QString key = WorkstationPaths::canonicalDedupeKey(spec.path);
		newBuckets.insert(key, RootBucket{
			.kind = spec.kind,
			.rootPath = spec.path,
			.entries = scanRootDirectory(spec.path, spec.kind)
		});
	}

	{
		std::lock_guard lock(m_mutex);
		m_entriesByRoot = std::move(newBuckets);
		rebuildMergedIndexLocked();
		m_initialized.store(true, std::memory_order_release);
	}

	emit indexUpdated();
}

QVector<PresetEntry> PresetIndex::presetsForInstrument(const QString& instrumentName) const
{
	std::lock_guard lock(m_mutex);
	return m_byInstrument.value(instrumentName.trimmed().toLower());
}

QVector<PresetEntry> PresetIndex::presetsForVst3Cid(const QString& cid) const
{
	std::lock_guard lock(m_mutex);
	return m_byVst3Cid.value(cid.trimmed().toLower());
}

QVector<PresetEntry> PresetIndex::presetsForDisplayName(const QString& displayNameLower) const
{
	const QString needle = displayNameLower.toLower();
	if (needle.isEmpty()) { return {}; }

	std::lock_guard lock(m_mutex);
	QVector<PresetEntry> result;
	QSet<QString> seenFiles;
	for (auto it = m_byDisplayNameSubstring.cbegin(); it != m_byDisplayNameSubstring.cend(); ++it)
	{
		if (it.key().isEmpty() || !needle.contains(it.key())) { continue; }
		for (const PresetEntry& entry : *it)
		{
			const QString fileKey = lexicalDedupeKey(entry.filePath);
			if (seenFiles.contains(fileKey)) { continue; }
			seenFiles.insert(fileKey);
			result.push_back(entry);
		}
	}
	sortPresetList(result);
	return result;
}

QVector<PresetEntry> PresetIndex::genericFxpPresets() const
{
	std::lock_guard lock(m_mutex);
	return m_genericFxp;
}

} // namespace mxm
