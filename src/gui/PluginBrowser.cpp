/*
 * PluginBrowser.cpp - implementation of the plugin-browser
 *
 * Copyright (c) 2005-2009 Tobias Doerffel <tobydox/at/users.sourceforge.net>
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

#include "PluginBrowser.h"

#include <algorithm>
#include <cstring>

#include <QApplication>
#include <QComboBox>
#include <QCursor>
#include <QDialog>
#include <QDir>
#include <QDirIterator>
#include <QDomElement>
#include <QFile>
#include <QFileInfo>
#include <QFrame>
#include <QHash>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QHideEvent>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMap>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QSet>
#include <QSignalBlocker>
#include <QSlider>
#include <QStyleOption>
#include <QTableWidget>
#include <QToolButton>
#include <QTreeWidget>
#include <QtEndian>
#include <QVBoxLayout>
#include <QXmlStreamReader>

#include "embed.h"
#include "AudioEngine.h"
#include "ConfigManager.h"
#include "DataFile.h"
#include "Engine.h"
#include "Instrument.h"
#include "InstrumentTrack.h"
#include "MultiFolderDialog.h"
#include "PluginCatalog.h"
#include "PluginFactory.h"
#include "PluginGrouping.h"
#include "PresetPreviewPlayHandle.h"
#include "SetupDialog.h"
#include "Song.h"
#include "StringPairDrag.h"
#include "TrackContainerView.h"
#include "UiTheme.h"
#include "WorkstationPaths.h"

namespace mxm::gui
{

namespace
{

struct PresetEntry
{
	PresetItemWidget::Kind kind = PresetItemWidget::Kind::Xpf;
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

struct PresetIndex
{
	QHash<QString, QVector<PresetEntry>> byInstrument;
	QHash<QString, QVector<PresetEntry>> byVst3Cid;
	QHash<QString, QVector<PresetEntry>> byDisplayNameSubstring;
	QVector<PresetEntry> genericFxp;
};

QString normalizeFileStemOrPath(const QString& path)
{
	if (path.isEmpty()) { return {}; }
	return QFileInfo(path.trimmed()).fileName().toLower();
}

QString extractPresetBank(const QString& rootDir, const QString& filePath,
	const QString& skipFolder = QString())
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

QStringList configuredPresetDirs()
{
	QStringList dirs;
	dirs.append(ConfigManager::inst()->userPresetsDir());
	dirs.append(ConfigManager::inst()->factoryPresetsDir());
	dirs.append(WorkstationPaths::instance().resolvedPaths(LibraryCategory::Presets, true));
	return dirs;
}

QStringList vst3PresetDirs()
{
	QStringList dirs = configuredPresetDirs();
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

QStringList surgeXtPresetDirs()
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

QStringList uhePresetDirs()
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

void sortPresetList(QVector<PresetEntry>& list)
{
	std::sort(list.begin(), list.end(), [](const PresetEntry& a, const PresetEntry& b)
	{
		const int bankCmp = QString::compare(a.bank, b.bank, Qt::CaseInsensitive);
		if (bankCmp != 0) { return bankCmp < 0; }
		const int nameCmp = QString::compare(a.name, b.name, Qt::CaseInsensitive);
		return nameCmp != 0 ? nameCmp < 0 : QString::compare(a.filePath, b.filePath, Qt::CaseInsensitive) < 0;
	});
}

//! Fast XML scan that extracts the owning instrument name and any sub-plugin
//! identity attributes (`cid`/`module` for VST3, `uri` for LV2, `plugin`/`file`
//! for VST2, and generic `<key><attribute/></key>`) from an `.xpf` preset.
PresetEntry readPresetEntry(const QString& filePath)
{
	PresetEntry entry;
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
					entry.instrumentName = xml.attributes().value(QLatin1String("name")).toString().trimmed().toLower();
					inInstrument = true;
					continue;
				}

				// Legacy .xpf files place the instrument tag directly inside <instrumenttrack>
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

			// Inside <instrument>...</instrument>: capture sub-plugin identity.
			if (tag == QLatin1String("key"))
			{
				inKey = true;
				continue;
			}
			if (inKey && tag == QLatin1String("attribute"))
			{
				const QString attrName = xml.attributes().value(QLatin1String("name")).toString().trimmed().toLower();
				const QString attrVal = xml.attributes().value(QLatin1String("value")).toString().trimmed();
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
				const QString pluginPath = xml.attributes().value(QLatin1String("plugin")).toString().trimmed();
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

bool presetMatchesSubPluginKey(const PresetEntry& preset,
	const Plugin::Descriptor::SubPluginFeatures::Key& key)
{
	if (!key.desc || !key.desc->subPluginFeatures)
	{
		return true;
	}

	// VST3: match unique class ID (cid), falling back to module filename.
	if (key.attributes.contains(QStringLiteral("cid")))
	{
		const QString keyCid = key.attributes.value(QStringLiteral("cid")).trimmed().toLower();
		if (!keyCid.isEmpty() && !preset.subKeyCid.isEmpty())
		{
			return preset.subKeyCid == keyCid;
		}
		const QString keyMod = normalizeFileStemOrPath(key.attributes.value(QStringLiteral("module")));
		const QString presetMod = normalizeFileStemOrPath(preset.subKeyModule);
		return !keyMod.isEmpty() && !presetMod.isEmpty() && keyMod == presetMod;
	}

	// LV2: match unique plugin URI.
	if (key.attributes.contains(QStringLiteral("uri")))
	{
		const QString keyUri = key.attributes.value(QStringLiteral("uri")).trimmed().toLower();
		return !keyUri.isEmpty() && !preset.subKeyUri.isEmpty() && preset.subKeyUri == keyUri;
	}

	// VST2 (VeSTige): match plugin filename.
	const QString keyName = QString::fromUtf8(key.desc->name).toLower();
	if (keyName == QLatin1String("vestige"))
	{
		const QString keyFile = normalizeFileStemOrPath(
			key.attributes.contains(QStringLiteral("file"))
				? key.attributes.value(QStringLiteral("file"))
				: key.name);
		const QString presetFile = normalizeFileStemOrPath(preset.subKeyFile);
		return !keyFile.isEmpty() && !presetFile.isEmpty() && keyFile == presetFile;
	}

	// Generic sub-plugin fallback: match all key attributes present on the key.
	if (key.attributes.isEmpty() || preset.keyAttrs.isEmpty())
	{
		return false;
	}
	for (auto it = key.attributes.cbegin(); it != key.attributes.cend(); ++it)
	{
		const QString k = it.key().trimmed().toLower();
		const auto pit = preset.keyAttrs.constFind(k);
		if (pit == preset.keyAttrs.cend()
			|| pit.value().compare(it.value().trimmed(), Qt::CaseInsensitive) != 0)
		{
			return false;
		}
	}
	return true;
}

PresetIndex scanAllPresets()
{
	PresetIndex index;

	// 1. Scan configured preset dirs for .xpf, .xiz, and generic .fxp/.fxb.
	{
		QSet<QString> seenDirs;
		QSet<QString> seenFiles;
		const QStringList nameFilters = {
			QStringLiteral("*.xpf"),
			QStringLiteral("*.xiz"),
			QStringLiteral("*.fxp"),
			QStringLiteral("*.fxb")
		};
		for (const QString& rawDir : configuredPresetDirs())
		{
			if (rawDir.isEmpty()) { continue; }
			const QDir dir(rawDir);
			if (!dir.exists()) { continue; }
			const QString rootPath = dir.absolutePath();
			const QString dirKey = WorkstationPaths::canonicalDedupeKey(rootPath);
			if (seenDirs.contains(dirKey)) { continue; }
			seenDirs.insert(dirKey);

			QDirIterator it(rootPath, nameFilters,
				QDir::Files | QDir::Readable, QDirIterator::Subdirectories);
			while (it.hasNext())
			{
				const QString filePath = it.next();
				const QString fileKey = WorkstationPaths::canonicalDedupeKey(filePath);
				if (seenFiles.contains(fileKey)) { continue; }
				seenFiles.insert(fileKey);

				const QString suffix = QFileInfo(filePath).suffix().toLower();
				if (suffix == QLatin1String("xpf"))
				{
					PresetEntry entry = readPresetEntry(filePath);
					entry.kind = PresetItemWidget::Kind::Xpf;
					if (entry.instrumentName.isEmpty()) { continue; }
					entry.bank = extractPresetBank(rootPath, filePath, entry.instrumentName);
					index.byInstrument[entry.instrumentName].push_back(std::move(entry));
				}
				else if (suffix == QLatin1String("xiz"))
				{
					PresetEntry entry;
					entry.kind = PresetItemWidget::Kind::Xiz;
					entry.filePath = filePath;
					entry.name = QFileInfo(filePath).completeBaseName();
					entry.instrumentName = QStringLiteral("zynaddsubfx");
					entry.bank = extractPresetBank(rootPath, filePath, entry.instrumentName);
					index.byInstrument[entry.instrumentName].push_back(std::move(entry));
				}
				else if (suffix == QLatin1String("fxp") || suffix == QLatin1String("fxb"))
				{
					PresetEntry entry;
					entry.kind = PresetItemWidget::Kind::FxpPatch;
					entry.filePath = filePath;
					entry.name = QFileInfo(filePath).completeBaseName();
					entry.bank = extractPresetBank(rootPath, filePath);
					entry.targetDisplayName = QFileInfo(filePath).dir().dirName().toLower();
					index.genericFxp.push_back(std::move(entry));
				}
			}
		}
	}

	// 2. Scan Steinberg VST3 preset directories (and configured preset dirs) for .vstpreset.
	{
		QSet<QString> seenDirs;
		QSet<QString> seenFiles;
		for (const QString& rawDir : vst3PresetDirs())
		{
			if (rawDir.isEmpty()) { continue; }
			const QDir dir(rawDir);
			if (!dir.exists()) { continue; }
			const QString rootPath = dir.absolutePath();
			const QString dirKey = WorkstationPaths::canonicalDedupeKey(rootPath);
			if (seenDirs.contains(dirKey)) { continue; }
			seenDirs.insert(dirKey);

			QDirIterator it(rootPath, {QStringLiteral("*.vstpreset")},
				QDir::Files | QDir::Readable, QDirIterator::Subdirectories);
			while (it.hasNext())
			{
				const QString filePath = it.next();
				const QString fileKey = WorkstationPaths::canonicalDedupeKey(filePath);
				if (seenFiles.contains(fileKey)) { continue; }
				seenFiles.insert(fileKey);

				const QString cid = readVst3PresetCid(filePath);
				if (cid.isEmpty()) { continue; }

				PresetEntry entry;
				entry.kind = PresetItemWidget::Kind::Vst3Preset;
				entry.filePath = filePath;
				entry.name = QFileInfo(filePath).completeBaseName();
				entry.bank = extractPresetBank(rootPath, filePath);
				entry.subKeyCid = cid;
				index.byVst3Cid[cid].push_back(std::move(entry));
			}
		}
	}

	// 3. Scan standard Surge XT patch directories for .fxp/.fxb.
	{
		QSet<QString> seenDirs;
		QSet<QString> seenFiles;
		for (const QString& rawDir : surgeXtPresetDirs())
		{
			if (rawDir.isEmpty()) { continue; }
			const QDir dir(rawDir);
			if (!dir.exists()) { continue; }
			const QString rootPath = dir.absolutePath();
			const QString dirKey = WorkstationPaths::canonicalDedupeKey(rootPath);
			if (seenDirs.contains(dirKey)) { continue; }
			seenDirs.insert(dirKey);

			QDirIterator it(rootPath, {QStringLiteral("*.fxp"), QStringLiteral("*.fxb")},
				QDir::Files | QDir::Readable, QDirIterator::Subdirectories);
			while (it.hasNext())
			{
				const QString filePath = it.next();
				const QString fileKey = WorkstationPaths::canonicalDedupeKey(filePath);
				if (seenFiles.contains(fileKey)) { continue; }
				seenFiles.insert(fileKey);

				PresetEntry entry;
				entry.kind = PresetItemWidget::Kind::FxpPatch;
				entry.filePath = filePath;
				entry.name = QFileInfo(filePath).completeBaseName();
				entry.bank = extractPresetBank(rootPath, filePath, QStringLiteral("surge xt"));
				entry.targetDisplayName = QStringLiteral("surge xt");
				index.byDisplayNameSubstring[entry.targetDisplayName].push_back(std::move(entry));
			}
		}
	}

	// 4. Scan standard u-he preset directories for .h2p.
	{
		QSet<QString> seenDirs;
		QSet<QString> seenFiles;
		for (const QString& rawDir : uhePresetDirs())
		{
			if (rawDir.isEmpty()) { continue; }
			const QDir dir(rawDir);
			if (!dir.exists()) { continue; }
			const QString rootPath = dir.absolutePath();
			const QString dirKey = WorkstationPaths::canonicalDedupeKey(rootPath);
			if (seenDirs.contains(dirKey)) { continue; }
			seenDirs.insert(dirKey);

			QDirIterator it(rootPath, {QStringLiteral("*.h2p")},
				QDir::Files | QDir::Readable, QDirIterator::Subdirectories);
			while (it.hasNext())
			{
				const QString filePath = it.next();
				const QString fileKey = WorkstationPaths::canonicalDedupeKey(filePath);
				if (seenFiles.contains(fileKey)) { continue; }
				seenFiles.insert(fileKey);

				const QString relPath = QDir(rootPath).relativeFilePath(filePath);
				const QStringList parts = relPath.split(QLatin1Char('/'), Qt::SkipEmptyParts);
				if (parts.size() < 2) { continue; }
				const QString pluginFolder = parts.first().trimmed().toLower();
				if (pluginFolder.size() < 3) { continue; }

				PresetEntry entry;
				entry.kind = PresetItemWidget::Kind::GenericVendorPreset;
				entry.filePath = filePath;
				entry.name = QFileInfo(filePath).completeBaseName();
				entry.bank = extractPresetBank(rootPath, filePath, parts.first());
				entry.targetDisplayName = pluginFolder;
				index.byDisplayNameSubstring[pluginFolder].push_back(std::move(entry));
			}
		}
	}

	for (auto it = index.byInstrument.begin(); it != index.byInstrument.end(); ++it)
	{
		sortPresetList(*it);
	}
	for (auto it = index.byVst3Cid.begin(); it != index.byVst3Cid.end(); ++it)
	{
		sortPresetList(*it);
	}
	for (auto it = index.byDisplayNameSubstring.begin(); it != index.byDisplayNameSubstring.end(); ++it)
	{
		sortPresetList(*it);
	}
	sortPresetList(index.genericFxp);

	return index;
}

bool canPreviewInstrumentKey(const Plugin::Descriptor::SubPluginFeatures::Key& key)
{
	if (!key.desc || !key.desc->name) { return false; }
	// Skip remote/external-process plugin hosts; allow native and in-process
	// sub-plugin instruments (VST3, LV2).
	const QLatin1String name(key.desc->name);
	if (name == QLatin1String("vestige")
		|| name == QLatin1String("carlapatchbay")
		|| name == QLatin1String("carlarack"))
	{
		return false;
	}
	return true;
}

class PluginDiagnosticsDialog : public QDialog
{
public:
	explicit PluginDiagnosticsDialog(QWidget* parent = nullptr) : QDialog(parent)
	{
		setWindowTitle(PluginBrowser::tr("Plugin Catalog & Diagnostics"));
		resize(760, 460);
		auto* layout = new QVBoxLayout(this);
		layout->setContentsMargins(10, 10, 10, 10);
		layout->setSpacing(8);

		auto* topBar = new QHBoxLayout();
		topBar->setSpacing(6);
		m_searchEdit = new QLineEdit(this);
		m_searchEdit->setPlaceholderText(PluginBrowser::tr(
			"Filter by plugin name, vendor, format, or diagnostic..."));
		m_searchEdit->setClearButtonEnabled(true);
		m_searchEdit->setAccessibleName(PluginBrowser::tr("Filter plugin catalog"));

		m_formatCombo = new QComboBox(this);
		m_formatCombo->addItem(PluginBrowser::tr("All Formats"), -1);
		for (PluginFormat format : WorkstationPaths::pluginFormats())
			m_formatCombo->addItem(PluginCatalog::formatLabel(format), static_cast<int>(format));
		m_formatCombo->setAccessibleName(PluginBrowser::tr("Filter by plugin format"));

		m_statusCombo = new QComboBox(this);
		m_statusCombo->addItem(PluginBrowser::tr("Issues Only"), -2);
		m_statusCombo->addItem(PluginBrowser::tr("All Statuses"), -1);
		m_statusCombo->addItem(PluginBrowser::tr("Available"), static_cast<int>(PluginStatus::Available));
		m_statusCombo->addItem(PluginBrowser::tr("Unavailable"), static_cast<int>(PluginStatus::Unavailable));
		m_statusCombo->addItem(PluginBrowser::tr("Failed"), static_cast<int>(PluginStatus::Failed));
		m_statusCombo->addItem(PluginBrowser::tr("Blocked"), static_cast<int>(PluginStatus::Blocked));
		m_statusCombo->setAccessibleName(PluginBrowser::tr("Filter by plugin status"));

		topBar->addWidget(m_searchEdit, 1);
		topBar->addWidget(m_formatCombo);
		topBar->addWidget(m_statusCombo);
		layout->addLayout(topBar);
		m_summaryLabel = new QLabel(this);
		m_summaryLabel->setFont(theme::tabularMonoFont(theme::FontSizeCaption));
		layout->addWidget(m_summaryLabel);

		m_table = new QTableWidget(this);
		m_table->setColumnCount(5);
		m_table->setHorizontalHeaderLabels({
			PluginBrowser::tr("Plugin"), PluginBrowser::tr("Format"),
			PluginBrowser::tr("Status"), PluginBrowser::tr("Location"),
			PluginBrowser::tr("Diagnostic")
		});
		m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
		m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
		m_table->setSelectionMode(QAbstractItemView::SingleSelection);
		m_table->setAlternatingRowColors(true);
		m_table->setAccessibleName(PluginBrowser::tr("Plugin catalog diagnostics table"));
		m_table->verticalHeader()->hide();
		for (int column = 0; column < 3; ++column)
			m_table->horizontalHeader()->setSectionResizeMode(column, QHeaderView::ResizeToContents);
		m_table->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Interactive);
		m_table->horizontalHeader()->setSectionResizeMode(4, QHeaderView::Stretch);
		layout->addWidget(m_table, 1);

		auto* bottomBar = new QHBoxLayout();
		auto* rescanBtn = new QPushButton(PluginBrowser::tr("Rescan Plugins"), this);
		rescanBtn->setToolTip(PluginBrowser::tr("Re-scan all configured plugin search paths"));
		rescanBtn->setAccessibleName(PluginBrowser::tr("Rescan plugins"));
		auto* foldersBtn = new QPushButton(PluginBrowser::tr("Manage Folders..."), this);
		foldersBtn->setToolTip(PluginBrowser::tr(
			"Open Settings -> Paths to manage plugin search folders"));
		foldersBtn->setAccessibleName(PluginBrowser::tr("Manage plugin folders"));
		auto* closeBtn = new QPushButton(PluginBrowser::tr("Close"), this);
		closeBtn->setAccessibleName(PluginBrowser::tr("Close plugin diagnostics"));
		bottomBar->addWidget(rescanBtn);
		bottomBar->addWidget(foldersBtn);
		bottomBar->addStretch(1);
		bottomBar->addWidget(closeBtn);
		layout->addLayout(bottomBar);

		const auto refresh = [this] { populate(); };
		connect(m_searchEdit, &QLineEdit::textChanged, this, refresh);
		connect(m_formatCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, refresh);
		connect(m_statusCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, refresh);
		connect(rescanBtn, &QPushButton::clicked, this, [] { PluginCatalog::instance().rescan(); });
		connect(foldersBtn, &QPushButton::clicked, this, [this]
		{
			SetupDialog sd(SetupDialog::ConfigTab::PathsSettings, this);
			sd.exec();
		});
		connect(closeBtn, &QPushButton::clicked, this, &QDialog::accept);
		connect(&PluginCatalog::instance(), &PluginCatalog::catalogUpdated, this, refresh);
		populate();
	}

private:
	void populate()
	{
		auto& catalog = PluginCatalog::instance();
		const int formatData = m_formatCombo->currentData().toInt();
		const int statusData = m_statusCombo->currentData().toInt();
		const auto formatFilter = formatData >= 0
			? std::optional<PluginFormat>(static_cast<PluginFormat>(formatData)) : std::nullopt;
		const auto statusFilter = statusData >= 0
			? std::optional<PluginStatus>(static_cast<PluginStatus>(statusData)) : std::nullopt;
		QVector<PluginCatalogEntry> entries = catalog.query(
			m_searchEdit->text(), std::nullopt, formatFilter, statusFilter);
		if (statusData == -2)
		{
			entries.removeIf([](const PluginCatalogEntry& entry)
			{
				return entry.status == PluginStatus::Available;
			});
		}
		m_summaryLabel->setText(PluginBrowser::tr("%1 available • %2 diagnostics • showing %3")
			.arg(catalog.availableCount()).arg(catalog.diagnosticCount()).arg(entries.size()));
		m_table->setRowCount(entries.size());
		for (int row = 0; row < entries.size(); ++row)
		{
			const auto& e = entries[row];
			const theme::SemanticState statusState =
				e.status == PluginStatus::Available ? theme::SemanticState::Active :
				e.status == PluginStatus::Unavailable ? theme::SemanticState::Warning :
				theme::SemanticState::Error;
			const QString statusText = QStringLiteral("[%1] %2")
				.arg(theme::semanticStateCue(statusState), PluginCatalog::statusLabel(e.status));
			const QString values[] = {e.name, PluginCatalog::formatLabel(e.format),
				statusText, e.location, e.diagnostic};
			for (int column = 0; column < 5; ++column)
			{
				auto* item = new QTableWidgetItem(values[column]);
				if (column == 2)
				{
					item->setForeground(theme::semanticColor(statusState));
				}
				m_table->setItem(row, column, item);
			}
		}
	}

	QLineEdit* m_searchEdit = nullptr;
	QComboBox* m_formatCombo = nullptr;
	QComboBox* m_statusCombo = nullptr;
	QLabel* m_summaryLabel = nullptr;
	QTableWidget* m_table = nullptr;
};

} // namespace

namespace plugin_tree
{

QHash<QString, QString> catalogVendorLookup()
{
	QHash<QString, QString> vendors;
	for (const PluginCatalogEntry& entry : PluginCatalog::instance().query())
	{
		if (!entry.id.isEmpty() && !entry.vendor.isEmpty())
			vendors.insert(entry.id, entry.vendor);
	}
	return vendors;
}

DescriptorPlugins collectDescriptorPlugins(const Plugin::Descriptor* desc,
	const QHash<QString, QString>& vendors, const QString& nativeLabel)
{
	DescriptorPlugins result;
	const bool hasSubPlugins = desc->subPluginFeatures != nullptr;
	if (hasSubPlugins)
	{
		desc->subPluginFeatures->listSubPluginKeys(desc, result.keys);
		std::sort(result.keys.begin(), result.keys.end(),
			[](const Key& l, const Key& r)
			{
				return QString::compare(l.displayName(), r.displayName(),
					Qt::CaseInsensitive) < 0;
			});
	}
	else
	{
		result.keys.append(Key(desc, desc->name));
	}

	const QString format = hasSubPlugins
		? QString::fromUtf8(desc->displayName) : nativeLabel;
	result.entries.reserve(result.keys.size());
	for (const Key& key : result.keys)
	{
		result.entries.push_back({key.displayName(), format,
			hasSubPlugins
				? vendors.value(catalogLookupIdForSubPlugin(desc, key))
				: nativeLabel});
	}
	return result;
}

} // namespace plugin_tree

PluginBrowser::PluginBrowser( QWidget * _parent ) :
	SideBarWidget( tr( "Instrument Plugins" ),
				embed::getIconPixmap( "plugins" ), _parent )
{
	setWindowTitle( tr( "Instrument browser" ) );
	m_view = new QWidget( contentParent() );

	addContentWidget( m_view );

	auto view_layout = new QVBoxLayout(m_view);
	view_layout->setContentsMargins(0, 0, 0, 0);
	view_layout->setSpacing( 6 );

	const auto addAction = [this](const char* icon, const QString& tooltip,
		const QString& accessibleName, void (PluginBrowser::*slot)())
	{
		auto* button = addHeaderActionButton(embed::getIconPixmap(icon), tooltip, accessibleName);
		connect(button, &QPushButton::clicked, this, slot);
		return button;
	};
	addAction("add_folder", tr("Add external plugin folders (VST2, VST3, LV2, CLAP)"),
		tr("Add plugin folders"), &PluginBrowser::addPluginFolder);
	addAction("preset_file", tr("Add or manage preset folders"),
		tr("Manage preset folders"), &PluginBrowser::managePresetFolders);
	addAction("reload", tr("Rescan all plugin search paths"),
		tr("Rescan plugins"), &PluginBrowser::rescanPlugins);
	m_diagButton = addAction("hint",
		tr("View unified plugin catalog, missing paths, and scan diagnostics"),
		tr("Open plugin catalog diagnostics"), &PluginBrowser::openDiagnostics);

	auto hint = new QLabel(
		tr("Click to preview \u00b7 Drag or double-click to add"), m_view);
	hint->setWordWrap( true );

	m_searchBar = new QLineEdit(m_view);
	m_searchBar->setPlaceholderText(tr("Search name, format..."));
	m_searchBar->setMaxLength(64);
	m_searchBar->setClearButtonEnabled(true);
	m_searchBar->addAction(embed::getIconPixmap("zoom"), QLineEdit::LeadingPosition);
	m_searchBar->setAccessibleName(tr("Search instrument plugins"));

	m_statusLabel = new QLabel(m_view);
	m_statusLabel->setWordWrap(true);
	m_statusLabel->setFont(theme::tabularMonoFont(theme::FontSizeCaption));

	m_descTree = new QTreeWidget( m_view );
	m_descTree->setColumnCount( 1 );
	m_descTree->header()->setVisible( false );
	m_descTree->setIndentation( 10 );
	m_descTree->setSelectionMode( QAbstractItemView::NoSelection );
	auto loadingItem = new QTreeWidgetItem(m_descTree);
	loadingItem->setText(0, tr("Loading plugins…"));
	loadingItem->setFlags(Qt::NoItemFlags);

	connect( m_searchBar, SIGNAL( textEdited( const QString& ) ),
			this, SLOT( onFilterChanged( const QString& ) ) );

	connect(&PluginCatalog::instance(), &PluginCatalog::catalogUpdated,
		this, &PluginBrowser::refreshCatalogView);
	connect(&WorkstationPaths::instance(), &WorkstationPaths::pathsChanged,
		this, [this](LibraryCategory category)
		{
			if (category == LibraryCategory::Presets)
			{
				refreshCatalogView();
			}
		});
	connect(&PluginCatalog::instance(), &PluginCatalog::scanProgress,
		this, [this](int current, int total, const QString& stage)
		{
			if (m_statusLabel) m_statusLabel->setText(
				tr("Scanning (%1/%2): %3").arg(current).arg(total).arg(stage));
		});

	// Compact bottom preview bar matching FileBrowser
	auto* previewBar = new QFrame(m_view);
	previewBar->setObjectName(QStringLiteral("browserPreviewBar"));
	previewBar->setStyleSheet(QStringLiteral(
		"QFrame#browserPreviewBar {"
		"  background: %1;"
		"  border: 1px solid %2;"
		"  border-radius: 3px;"
		"}")
		.arg(theme::cssColor(theme::recessedBg()),
			theme::cssColor(theme::hairline())));
	auto* previewLayout = new QHBoxLayout(previewBar);
	previewLayout->setContentsMargins(theme::SpaceXS, 3, theme::SpaceXS, 3);
	previewLayout->setSpacing(theme::SpaceXS);

	m_previewToggleBtn = new QToolButton(previewBar);
	m_previewToggleBtn->setObjectName(QStringLiteral("pluginBrowserPreviewToggleButton"));
	m_previewToggleBtn->setIcon(embed::getIconPixmap("play"));
	m_previewToggleBtn->setIconSize(QSize(14, 14));
	m_previewToggleBtn->setCheckable(true);
	m_previewToggleBtn->setFocusPolicy(Qt::NoFocus);
	m_previewToggleBtn->setFixedSize(22, 22);
	m_previewToggleBtn->setCursor(Qt::PointingHandCursor);
	m_previewToggleBtn->setToolTip(tr("Preview or stop the selected instrument or preset"));
	m_previewToggleBtn->setAccessibleName(tr("Preview selected instrument or preset"));
	m_previewToggleBtn->setEnabled(false);
	previewLayout->addWidget(m_previewToggleBtn);

	m_previewNameLabel = new QLabel(tr("Select an instrument or preset to preview"), previewBar);
	m_previewNameLabel->setFont(theme::tabularMonoFont(theme::FontSizeMicro, false));
	m_previewNameLabel->setStyleSheet(QStringLiteral(
		"color: %1; background: transparent; border: none;")
		.arg(theme::cssColor(theme::textSecondary())));
	m_previewNameLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
	previewLayout->addWidget(m_previewNameLabel, 1);

	m_previewVolSlider = new QSlider(Qt::Horizontal, previewBar);
	m_previewVolSlider->setObjectName(QStringLiteral("pluginBrowserPreviewVolumeSlider"));
	m_previewVolSlider->setRange(0, 100);
	m_previewVolSlider->setValue(static_cast<int>(m_previewVolume * 100.0f));
	m_previewVolSlider->setFixedWidth(56);
	m_previewVolSlider->setToolTip(tr("Preview volume"));
	m_previewVolSlider->setAccessibleName(tr("Preview volume"));
	previewLayout->addWidget(m_previewVolSlider);

	connect(m_previewVolSlider, &QSlider::valueChanged, this, [this](int value) {
		m_previewVolume = static_cast<float>(value) / 100.0f;
		PresetPreviewPlayHandle::setPreviewVolume(m_previewVolume);
		m_previewVolSlider->setToolTip(tr("Preview volume: %1%").arg(value));
	});

	connect(m_previewToggleBtn, &QToolButton::toggled, this, [this](bool checked) {
		if (!checked)
		{
			stopPreview();
			return;
		}
		if (!m_selectedPreview.canPreview)
		{
			setPreviewButtonPlaying(false);
			return;
		}
		if (m_selectedPreview.type == SelectedPreview::Type::Instrument)
		{
			previewInstrument(m_selectedPreview.pluginKey);
		}
		else if (m_selectedPreview.type == SelectedPreview::Type::Preset)
		{
			previewPreset(m_selectedPreview.filePath, m_selectedPreview.presetKind,
				m_selectedPreview.pluginKey);
		}
	});

	view_layout->addWidget( hint );
	view_layout->addWidget( m_searchBar );
	view_layout->addWidget( m_statusLabel );
	view_layout->addWidget( m_descTree );
	view_layout->addWidget( previewBar );
}

void PluginBrowser::showDiagnosticsDialog(QWidget* parent)
{
	PluginDiagnosticsDialog dlg(parent);
	dlg.exec();
}

void PluginBrowser::previewInstrument(const Plugin::Descriptor::SubPluginFeatures::Key& key)
{
	stopPreview();
	if (!canPreviewInstrumentKey(key)) { return; }

	PresetPreviewPlayHandle::setPreviewVolume(m_previewVolume);
	const QString instName = QString::fromUtf8(key.desc->name);
	if (key.desc->subPluginFeatures != nullptr)
	{
		auto* handle = new PresetPreviewPlayHandle(instName, key);
		startPreviewHandle(handle);
		return;
	}

	DataFile dataFile(DataFile::Type::InstrumentTrackSettings);
	QDomElement trackEl = dataFile.createElement(QStringLiteral("instrumenttrack"));
	QDomElement instEl = dataFile.createElement(QStringLiteral("instrument"));
	instEl.setAttribute(QStringLiteral("name"), instName);
	trackEl.appendChild(instEl);
	dataFile.content().appendChild(trackEl);

	auto* handle = new PresetPreviewPlayHandle(QString(), false, &dataFile);
	startPreviewHandle(handle);
}

void PluginBrowser::previewPreset(const QString& presetFilePath)
{
	if (presetFilePath.isEmpty())
	{
		stopPreview();
		return;
	}
	if (presetFilePath.endsWith(QLatin1String(".xiz"), Qt::CaseInsensitive))
	{
		previewPreset(presetFilePath, PresetItemWidget::Kind::Xiz, {});
		return;
	}
	if (presetFilePath.endsWith(QLatin1String(".xpf"), Qt::CaseInsensitive))
	{
		previewPreset(presetFilePath, PresetItemWidget::Kind::Xpf, {});
		return;
	}
	stopPreview();
}

void PluginBrowser::previewPreset(const QString& presetFilePath, PresetItemWidget::Kind kind,
	const Plugin::Descriptor::SubPluginFeatures::Key& key)
{
	stopPreview();
	if (presetFilePath.isEmpty()) { return; }

	PresetPreviewPlayHandle::setPreviewVolume(m_previewVolume);
	switch (kind)
	{
	case PresetItemWidget::Kind::Xpf:
	{
		DataFile dataFile(presetFilePath);
		if (!dataFile.validate(QStringLiteral("xpf"))) { return; }
		auto* handle = new PresetPreviewPlayHandle(presetFilePath, false, &dataFile);
		startPreviewHandle(handle);
		return;
	}
	case PresetItemWidget::Kind::Xiz:
	{
		auto* handle = new PresetPreviewPlayHandle(presetFilePath, true);
		startPreviewHandle(handle);
		return;
	}
	case PresetItemWidget::Kind::Vst3Preset:
	{
		if (!canPreviewInstrumentKey(key)) { return; }
		auto* handle = new PresetPreviewPlayHandle(
			QString::fromUtf8(key.desc->name), key, presetFilePath);
		startPreviewHandle(handle);
		return;
	}
	case PresetItemWidget::Kind::FxpPatch:
	case PresetItemWidget::Kind::GenericVendorPreset:
		return;
	}
}

void PluginBrowser::selectPreviewInstrument(const Plugin::Descriptor::SubPluginFeatures::Key& key)
{
	m_selectedPreview.type = SelectedPreview::Type::Instrument;
	m_selectedPreview.displayName = key.displayName();
	m_selectedPreview.filePath.clear();
	m_selectedPreview.presetKind = PresetItemWidget::Kind::Xpf;
	m_selectedPreview.pluginKey = key;
	m_selectedPreview.canPreview = canPreviewInstrumentKey(key);
	updatePreviewBar();
}

void PluginBrowser::selectPreviewPreset(const QString& name, const QString& filePath,
	PresetItemWidget::Kind kind, const Plugin::Descriptor::SubPluginFeatures::Key& key)
{
	m_selectedPreview.type = SelectedPreview::Type::Preset;
	m_selectedPreview.displayName = name;
	m_selectedPreview.filePath = filePath;
	m_selectedPreview.presetKind = kind;
	m_selectedPreview.pluginKey = key;
	m_selectedPreview.canPreview =
		kind == PresetItemWidget::Kind::Xpf
		|| kind == PresetItemWidget::Kind::Xiz
		|| (kind == PresetItemWidget::Kind::Vst3Preset && canPreviewInstrumentKey(key));
	updatePreviewBar();
}

void PluginBrowser::updatePreviewBar()
{
	if (!m_previewNameLabel || !m_previewToggleBtn) { return; }
	if (m_selectedPreview.type == SelectedPreview::Type::None)
	{
		m_previewNameLabel->setText(tr("Select an instrument or preset to preview"));
		m_previewNameLabel->setToolTip(QString());
		setPreviewButtonPlaying(false);
		m_previewToggleBtn->setEnabled(false);
		return;
	}

	const QFontMetrics fm(m_previewNameLabel->font());
	m_previewNameLabel->setText(fm.elidedText(m_selectedPreview.displayName, Qt::ElideMiddle,
		std::max(80, m_previewNameLabel->width())));
	m_previewNameLabel->setToolTip(m_selectedPreview.filePath.isEmpty()
		? m_selectedPreview.displayName
		: m_selectedPreview.filePath);
	m_previewToggleBtn->setEnabled(m_selectedPreview.canPreview);
	if (!m_selectedPreview.canPreview)
	{
		setPreviewButtonPlaying(false);
	}
}

void PluginBrowser::setPreviewButtonPlaying(bool playing)
{
	if (!m_previewToggleBtn) { return; }
	const QSignalBlocker blocker(m_previewToggleBtn);
	m_previewToggleBtn->setChecked(playing);
	m_previewToggleBtn->setIcon(embed::getIconPixmap(playing ? "stop" : "play"));
}

void PluginBrowser::startPreviewHandle(PlayHandle* handle)
{
	if (!handle) { return; }
	PresetPreviewPlayHandle::setPreviewVolume(m_previewVolume);
	bool started = false;
	{
		QMutexLocker locker(&m_previewMutex);
		if (Engine::audioEngine()->addPlayHandle(handle))
		{
			m_previewPlayHandle = handle;
			started = true;
		}
		else
		{
			m_previewPlayHandle = nullptr;
		}
	}
	setPreviewButtonPlaying(started);
}

void PluginBrowser::stopPreview()
{
	{
		QMutexLocker locker(&m_previewMutex);
		if (m_previewPlayHandle != nullptr)
		{
			Engine::audioEngine()->removePlayHandle(m_previewPlayHandle);
			m_previewPlayHandle = nullptr;
		}
	}
	setPreviewButtonPlaying(false);
}

void PluginBrowser::hideEvent(QHideEvent* event)
{
	stopPreview();
	SideBarWidget::hideEvent(event);
}

void PluginBrowser::populatePlugins()
{
	// The catalog scan emits catalogUpdated, which rebuilds the view once
	// through refreshCatalogView().
	PluginCatalog::instance().refresh();
}

void PluginBrowser::refreshCatalogView()
{
	addPlugins();
	m_descTree->header()->setSectionResizeMode(QHeaderView::ResizeToContents);
	updateRootVisibilities();
	updateStatusSummary();
	if (m_searchBar && !m_searchBar->text().isEmpty())
		onFilterChanged(m_searchBar->text());
}

void PluginBrowser::updateStatusSummary()
{
	const auto& catalog = PluginCatalog::instance();
	const int avail = catalog.availableCount();
	if (m_statusLabel)
	{
		m_statusLabel->setText(tr("%1 plugins available").arg(avail));
		m_statusLabel->setStyleSheet(QStringLiteral("color: %1;")
			.arg(theme::cssColor(theme::textSecondary())));
	}
	if (m_diagButton)
	{
		m_diagButton->setToolTip(tr("View plugin catalog and scan diagnostics"));
		m_diagButton->setAccessibleName(tr("Open plugin catalog diagnostics"));
	}
}

void PluginBrowser::addPluginFolder()
{
	const QStringList dirs = MultiFolderDialog::getDirectories(
		this, tr("Add Plugin Folders"), QDir::homePath());
	if (dirs.isEmpty()) { return; }

	QMap<LibraryCategory, QStringList> toAdd;
	QStringList unsupported;
	for (const QString& dir : dirs)
	{
		const QList<LibraryCategory> detected =
			WorkstationPaths::detectPluginFormatsInDirectory(dir);
		if (detected.isEmpty())
		{
			unsupported.append(QDir::toNativeSeparators(dir));
			continue;
		}
		LibraryCategory category = detected.front();
		if (detected.size() > 1)
		{
			QStringList options;
			for (LibraryCategory candidate : detected)
				if (WorkstationPaths::isPluginCategory(candidate))
					options << tr("%1 Plugins").arg(WorkstationPaths::categoryLabel(candidate));
			bool ok = false;
			const QString chosen = QInputDialog::getItem(this, tr("Select Plugin Format"),
				tr("Choose which plugin format %1 provides:")
					.arg(QDir::toNativeSeparators(dir)),
				options, 0, false, &ok);
			const int idx = options.indexOf(chosen);
			if (!ok || idx < 0 || idx >= detected.size()) { continue; }
			category = detected[idx];
		}
		toAdd[category].append(dir);
	}
	for (auto it = toAdd.cbegin(); it != toAdd.cend(); ++it)
		WorkstationPaths::instance().addAdditionalPaths(it.key(), it.value());
	if (!unsupported.isEmpty())
	{
		QMessageBox::information(this, tr("Add Plugin Folders"),
			tr("No supported plugin formats were found in:\n%1")
				.arg(unsupported.join(QLatin1Char('\n'))));
	}
}

void PluginBrowser::managePresetFolders()
{
	QMenu menu(this);
	QAction* addAction = menu.addAction(tr("Add Preset Folder..."));
	QAction* manageAction = menu.addAction(tr("Manage All Folders..."));

	QPoint popupPos = QCursor::pos();
	if (auto* btn = qobject_cast<QWidget*>(sender()))
	{
		popupPos = btn->mapToGlobal(QPoint(0, btn->height()));
	}

	QAction* chosen = menu.exec(popupPos);
	if (chosen == addAction)
	{
		const QStringList dirs = MultiFolderDialog::getDirectories(
			this, tr("Add Preset Folders"), QDir::homePath());
		if (!dirs.isEmpty())
		{
			WorkstationPaths::instance().addAdditionalPaths(LibraryCategory::Presets, dirs);
		}
	}
	else if (chosen == manageAction)
	{
		SetupDialog sd(SetupDialog::ConfigTab::PathsSettings, this);
		sd.exec();
		refreshCatalogView();
	}
}

void PluginBrowser::rescanPlugins()
{ PluginCatalog::instance().rescan(); }

void PluginBrowser::openDiagnostics()
{ showDiagnosticsDialog(this); }

void PluginBrowser::updateRootVisibilities()
{
	const int rootCount = m_descTree->topLevelItemCount();
	for (int rootIndex = 0; rootIndex < rootCount; ++rootIndex)
	{
		QTreeWidgetItem* root = m_descTree->topLevelItem(rootIndex);
		root->setHidden(!root->childCount());
	}
}

void PluginBrowser::onFilterChanged( const QString & filter )
{
	const auto applyFilter = [&](auto&& self, QTreeWidgetItem* item,
		bool ancestorMatches) -> bool
	{
		QWidget* widget = m_descTree->itemWidget(item, 0);
		if (auto* presetWidget = qobject_cast<PresetItemWidget*>(widget))
		{
			const bool matches = filter.isEmpty() || ancestorMatches
				|| presetWidget->name().contains(filter, Qt::CaseInsensitive);
			item->setHidden(!matches);
			return matches;
		}

		if (auto* descWidget = qobject_cast<PluginDescWidget*>(widget))
		{
			const bool instMatches = !filter.isEmpty()
				&& (descWidget->name().contains(filter, Qt::CaseInsensitive)
					|| descWidget->toolTip().contains(filter, Qt::CaseInsensitive));
			const bool matchedByInstrument = ancestorMatches || instMatches;

			bool anyChildMatches = false;
			for (int childIndex = 0; childIndex < item->childCount(); ++childIndex)
			{
				QTreeWidgetItem* child = item->child(childIndex);
				if (auto* presetWidget = qobject_cast<PresetItemWidget*>(
					m_descTree->itemWidget(child, 0)))
				{
					const bool presetMatches = !filter.isEmpty()
						&& presetWidget->name().contains(filter, Qt::CaseInsensitive);
					anyChildMatches |= presetMatches;
					child->setHidden(!filter.isEmpty() && !presetMatches && !matchedByInstrument);
					continue;
				}

				// Bank folder node containing PresetItemWidget children
				const bool bankNameMatches = !filter.isEmpty()
					&& child->text(0).contains(filter, Qt::CaseInsensitive);
				const bool matchedByBank = matchedByInstrument || bankNameMatches;

				bool anyPresetInBankMatches = false;
				for (int grandIndex = 0; grandIndex < child->childCount(); ++grandIndex)
				{
					QTreeWidgetItem* grandChild = child->child(grandIndex);
					if (auto* presetWidget = qobject_cast<PresetItemWidget*>(
						m_descTree->itemWidget(grandChild, 0)))
					{
						const bool presetMatches = !filter.isEmpty()
							&& presetWidget->name().contains(filter, Qt::CaseInsensitive);
						anyPresetInBankMatches |= presetMatches;
						grandChild->setHidden(!filter.isEmpty() && !presetMatches && !matchedByBank);
					}
				}

				const bool bankVisible = filter.isEmpty() || matchedByBank || anyPresetInBankMatches;
				child->setHidden(!bankVisible);
				if (!filter.isEmpty() && (bankNameMatches || anyPresetInBankMatches))
				{
					child->setExpanded(true);
				}
				else if (filter.isEmpty())
				{
					child->setExpanded(false);
				}
				if (!filter.isEmpty() && (bankNameMatches || anyPresetInBankMatches))
				{
					anyChildMatches = true;
				}
			}

			const bool visible = filter.isEmpty() || matchedByInstrument || anyChildMatches;
			item->setHidden(!visible);
			if (!filter.isEmpty() && anyChildMatches)
			{
				item->setExpanded(true);
			}
			else if (filter.isEmpty() && item->childCount() > 0)
			{
				item->setExpanded(false);
			}
			return visible;
		}

		// Match container titles only — avoid matching generic helper tooltips
		// such as "Expand to show N related variants".
		const bool selfMatches = !filter.isEmpty()
			&& item->text(0).contains(filter, Qt::CaseInsensitive);
		const bool matchedByContainer = ancestorMatches || selfMatches;

		bool anyVisible = false;
		for (int childIndex = 0; childIndex < item->childCount(); ++childIndex)
			anyVisible |= self(self, item->child(childIndex), matchedByContainer);
		item->setHidden(!anyVisible);
		if (!filter.isEmpty() && anyVisible)
		{
			item->setExpanded(true);
		}
		else if (filter.isEmpty() && item->parent() != nullptr)
		{
			item->setExpanded(false);
		}
		return anyVisible;
	};

	for (int rootIndex = 0; rootIndex < m_descTree->topLevelItemCount(); ++rootIndex)
		applyFilter(applyFilter, m_descTree->topLevelItem(rootIndex), false);
}

void PluginBrowser::addPlugins()
{
	stopPreview();

	// Scan user, factory, configured WorkstationPaths, and standard vendor preset dirs once
	const PresetIndex presetIndex = scanAllPresets();

	// Add a root node to the plugin tree with the specified `label` and return it
	const auto addRoot = [this](auto label)
	{
		const auto root = new QTreeWidgetItem();
		root->setText(0, label);
		m_descTree->addTopLevelItem(root);
		return root;
	};

	// Add the plugin identified by `key` to the tree under the root node `root`,
	// attaching any matching format-specific presets as collapsed child items.
	const auto addPlugin = [this, &presetIndex](const auto& key, auto root)
	{
		const auto item = new QTreeWidgetItem();
		root->addChild(item);
		m_descTree->setItemWidget(item, 0, new PluginDescWidget(key, m_descTree, this));

		if (!key.desc) { return; }

		QVector<const PresetEntry*> matches;
		QSet<QString> seenPresetFiles;
		const auto appendUnique = [&](const PresetEntry& preset)
		{
			const QString fileKey = WorkstationPaths::canonicalDedupeKey(preset.filePath);
			if (seenPresetFiles.contains(fileKey)) { return; }
			seenPresetFiles.insert(fileKey);
			matches.push_back(&preset);
		};

		// 1. .xpf and .xiz matched by instrument descriptor name (+ sub-plugin key).
		const QString keyName = QString::fromUtf8(key.desc->name).toLower();
		if (const auto it = presetIndex.byInstrument.constFind(keyName);
			it != presetIndex.byInstrument.cend())
		{
			for (const PresetEntry& preset : *it)
			{
				if (presetMatchesSubPluginKey(preset, key))
				{
					appendUnique(preset);
				}
			}
		}

		// 2. .vstpreset matched directly by VST3 class ID (cid).
		if (key.attributes.contains(QStringLiteral("cid")))
		{
			const QString keyCid = key.attributes.value(QStringLiteral("cid")).trimmed().toLower();
			if (const auto it = presetIndex.byVst3Cid.constFind(keyCid);
				it != presetIndex.byVst3Cid.cend())
			{
				for (const PresetEntry& preset : *it)
				{
					appendUnique(preset);
				}
			}
		}

		// 3. Surge XT / u-he vendor presets matched by display name substring.
		const QString displayNameLower = key.displayName().toLower();
		if (!displayNameLower.isEmpty())
		{
			for (auto it = presetIndex.byDisplayNameSubstring.cbegin();
				it != presetIndex.byDisplayNameSubstring.cend(); ++it)
			{
				if (!it.key().isEmpty() && displayNameLower.contains(it.key()))
				{
					for (const PresetEntry& preset : *it)
					{
						appendUnique(preset);
					}
				}
			}

			// 4. Generic .fxp/.fxb from configured preset dirs matched by parent folder name.
			for (const PresetEntry& preset : presetIndex.genericFxp)
			{
				if (preset.targetDisplayName.size() >= 3
					&& displayNameLower.contains(preset.targetDisplayName))
				{
					appendUnique(preset);
				}
			}
		}

		if (!matches.isEmpty())
		{
			std::sort(matches.begin(), matches.end(), [](const PresetEntry* a, const PresetEntry* b)
			{
				const int bankCmp = QString::compare(a->bank, b->bank, Qt::CaseInsensitive);
				if (bankCmp != 0) { return bankCmp < 0; }
				const int nameCmp = QString::compare(a->name, b->name, Qt::CaseInsensitive);
				return nameCmp != 0 ? nameCmp < 0 : QString::compare(a->filePath, b->filePath, Qt::CaseInsensitive) < 0;
			});

			item->setChildIndicatorPolicy(QTreeWidgetItem::ShowIndicator);
			item->setExpanded(false);

			const QPixmap folderIcon = embed::getIconPixmap("folder");
			int i = 0;
			while (i < matches.size())
			{
				const QString bank = matches[i]->bank;
				int end = i + 1;
				while (end < matches.size()
					&& matches[end]->bank.compare(bank, Qt::CaseInsensitive) == 0)
				{
					++end;
				}

				QTreeWidgetItem* parentItem = item;
				if (!bank.isEmpty())
				{
					const int count = end - i;
					auto* bankItem = new QTreeWidgetItem(item);
					bankItem->setText(0, bank);
					bankItem->setIcon(0, folderIcon);
					bankItem->setChildIndicatorPolicy(QTreeWidgetItem::ShowIndicator);
					bankItem->setExpanded(false);
					bankItem->setToolTip(0, tr("%1 (%2 presets)").arg(bank).arg(count));
					parentItem = bankItem;
				}

				for (int j = i; j < end; ++j)
				{
					const PresetEntry* preset = matches[j];
					auto* presetItem = new QTreeWidgetItem(parentItem);
					presetItem->setData(0, Qt::UserRole, preset->filePath);
					presetItem->setData(0, Qt::UserRole + 1, preset->name);
					m_descTree->setItemWidget(presetItem, 0,
						new PresetItemWidget(preset->name, preset->filePath,
							preset->kind, key, this, m_descTree));
				}
				i = end;
			}
		}
	};

	// Remove any existing plugins from the tree
	m_descTree->clear();

	const QHash<QString, QString> vendors = plugin_tree::catalogVendorLookup();
	const QString nativeLabel = PluginCatalog::formatLabel(PluginFormat::Native);

	// Fetch and sort all instrument plugin descriptors
	auto descs = getPluginFactory()->descriptors(Plugin::Type::Instrument);
	std::sort(descs.begin(), descs.end(),
		[](auto d1, auto d2)
		{
			return qstricmp(d1->displayName, d2->displayName) < 0;
		}
	);

	// Add a root node to the tree for native MXM plugins
	const auto mxmRoot = addRoot(nativeLabel);
	mxmRoot->setExpanded(true);

	// Add all of the descriptors to the tree
	for (const auto desc : descs)
	{
		const auto plugins =
			plugin_tree::collectDescriptorPlugins(desc, vendors, nativeLabel);
		if (!desc->subPluginFeatures)
		{
			addPlugin(plugins.keys.front(), mxmRoot);
			continue;
		}

		// Create a root node for this plugin format and add publishers,
		// families and variants in a generic tree.
		const auto root = addRoot(desc->displayName);
		const QVector<PluginTreeNode> nodes =
			buildPluginGroupTree(plugins.entries);
		plugin_tree::renderTree(nodes, root,
			[&](QTreeWidgetItem* parent, const PluginTreeNode& node)
			{ addPlugin(plugins.keys[node.entryIndex], parent); },
			[](QTreeWidgetItem* parent, const PluginTreeNode& node)
			{
				const auto item = new QTreeWidgetItem(parent);
				item->setText(0, node.label);
				item->setChildIndicatorPolicy(QTreeWidgetItem::ShowIndicator);
				item->setToolTip(0, node.toolTip);
				item->setExpanded(false);
				return item;
			});
	}
}

PluginDescWidget::PluginDescWidget(const PluginKey& _pk,
	QWidget* _parent, PluginBrowser* _browser) :
	QWidget(_parent),
	m_pluginKey(_pk),
	m_logo(_pk.logo() ? _pk.logo()->pixmap() : QPixmap()),
	m_browser(_browser),
	m_mouseOver(false)
{
	setMinimumHeight(std::max(28, fontMetrics().height() + 10));
	setMouseTracking( true );
	setCursor( Qt::PointingHandCursor );
	setAccessibleName(_pk.displayName());
	setToolTip(_pk.desc->subPluginFeatures
		? _pk.description()
		: tr(_pk.desc->description));
}

void PluginDescWidget::paintEvent( QPaintEvent * )
{

	QPainter p( this );

	// Paint everything according to the style sheet
	QStyleOption o;
	o.initFrom( this );
	style()->drawPrimitive( QStyle::PE_Widget, &o, &p, this );

	const int iconDim = std::clamp(height() - 10, 16, 28);
	const QSize logoSize(iconDim, iconDim);
	const QPixmap logo = m_logo.scaled(logoSize, Qt::KeepAspectRatio, Qt::SmoothTransformation);
	const int logoY = (height() - logo.height()) / 2;
	p.drawPixmap(6, logoY, logo);

	QFont f = p.font();
	if (m_mouseOver) { f.setBold(true); }
	p.setFont(f);

	const int textX = 12 + logoSize.width();
	const QRect textRect(textX, 0, width() - textX - 6, height());
	p.drawText(textRect, Qt::AlignLeft | Qt::AlignVCenter,
		p.fontMetrics().elidedText(m_pluginKey.displayName(), Qt::ElideRight, textRect.width()));
}

void PluginDescWidget::enterEvent(QEnterEvent* event)
{
	m_mouseOver = true;
	update();
	QWidget::enterEvent(event);
}

void PluginDescWidget::leaveEvent( QEvent * _e )
{
	m_mouseOver = false;
	update();
	QWidget::leaveEvent( _e );
}

void PluginDescWidget::mousePressEvent( QMouseEvent * _me )
{
	Engine::setDndPluginKey(&m_pluginKey);
	if (_me->button() == Qt::LeftButton)
	{
		m_pressPos = _me->position().toPoint();
		m_mousePressed = true;
		m_dragStarted = false;
		if (m_browser)
		{
			m_browser->selectPreviewInstrument(m_pluginKey);
			m_browser->previewInstrument(m_pluginKey);
		}
	}
	QWidget::mousePressEvent(_me);
}

void PluginDescWidget::mouseMoveEvent(QMouseEvent* _me)
{
	if (m_mousePressed && !m_dragStarted
		&& (m_pressPos - _me->position().toPoint()).manhattanLength()
			> QApplication::startDragDistance())
	{
		m_dragStarted = true;
		m_mousePressed = false;
		if (m_browser) { m_browser->stopPreview(); }
		Engine::setDndPluginKey(&m_pluginKey);
		new StringPairDrag("instrument",
			QString::fromUtf8(m_pluginKey.desc->name), m_logo, this);
		leaveEvent(_me);
	}
	QWidget::mouseMoveEvent(_me);
}

void PluginDescWidget::mouseReleaseEvent(QMouseEvent* _me)
{
	m_mousePressed = false;
	m_dragStarted = false;
	if (m_browser) { m_browser->stopPreview(); }
	QWidget::mouseReleaseEvent(_me);
}

void PluginDescWidget::mouseDoubleClickEvent(QMouseEvent* _me)
{
	if (_me->button() == Qt::LeftButton)
	{
		m_mousePressed = false;
		if (m_browser) { m_browser->stopPreview(); }
		openInNewInstrumentTrack(QString::fromUtf8(m_pluginKey.desc->name));
	}
	QWidget::mouseDoubleClickEvent(_me);
}

void PluginDescWidget::contextMenuEvent(QContextMenuEvent* e)
{
	QMenu contextMenu(this);
	contextMenu.addAction(tr("Send to new instrument track"),
		[=, this]{ openInNewInstrumentTrack(m_pluginKey.desc->name); });
	contextMenu.exec(e->globalPos());
}

void PluginDescWidget::openInNewInstrumentTrack(QString value)
{
	TrackContainer* tc = Engine::getSong();
	auto it = dynamic_cast<InstrumentTrack*>(Track::create(Track::Type::Instrument, tc));
	if( value == QLatin1String( "vestige" ) )
	{
		// VST2 plugins must be loaded on the GUI thread so their remote
		// plugin objects inherit the GUI thread affinity.
		it->loadInstrument( value, &m_pluginKey );
		return;
	}
	Engine::setDndPluginKey(&m_pluginKey);
	auto ilt = new InstrumentLoaderThread(it, it, value);
	ilt->start();
}

PresetItemWidget::PresetItemWidget(const QString& name, const QString& filePath,
	Kind kind, const Plugin::Descriptor::SubPluginFeatures::Key& pluginKey,
	PluginBrowser* browser, QWidget* parent) :
	QWidget(parent),
	m_name(name),
	m_filePath(filePath),
	m_kind(kind),
	m_pluginKey(pluginKey),
	m_icon(embed::getIconPixmap("preset_file")),
	m_browser(browser)
{
	setMinimumHeight(std::max(24, fontMetrics().height() + 8));
	setMouseTracking(true);
	setCursor(Qt::PointingHandCursor);
	setAccessibleName(name);

	const QString suffix = QFileInfo(filePath).suffix().toLower();
	switch (m_kind)
	{
	case Kind::Xpf:
		setToolTip(tr("%1 \u2014 Click to preview \u00b7 Drag or double-click to add").arg(name));
		break;
	case Kind::Xiz:
		setToolTip(tr("%1 \u2014 ZynAddSubFX patch \u00b7 Click to preview \u00b7 Drag or double-click to add").arg(name));
		break;
	case Kind::Vst3Preset:
		setToolTip(tr("%1 \u2014 VST3 preset (.vstpreset) \u00b7 Click to preview \u00b7 Drag or double-click to load").arg(name));
		break;
	case Kind::FxpPatch:
		setToolTip(tr("%1 \u2014 Patch (.%2) \u00b7 Format-specific binary patch cannot be previewed directly; double-click to open inside the plugin").arg(name, suffix));
		break;
	case Kind::GenericVendorPreset:
		setToolTip(tr("%1 \u2014 Vendor preset (.%2) \u00b7 Format-specific patch cannot be previewed directly; double-click to open inside the plugin").arg(name, suffix));
		break;
	}
}

void PresetItemWidget::paintEvent(QPaintEvent*)
{
	QPainter p(this);
	QStyleOption o;
	o.initFrom(this);
	style()->drawPrimitive(QStyle::PE_Widget, &o, &p, this);

	const int iconDim = std::clamp(height() - 10, 14, 20);
	const QPixmap icon = m_icon.scaled(
		QSize(iconDim, iconDim), Qt::KeepAspectRatio, Qt::SmoothTransformation);
	const int iconY = (height() - icon.height()) / 2;
	p.drawPixmap(8, iconY, icon);

	QFont f = p.font();
	if (m_mouseOver) { f.setBold(true); }
	p.setFont(f);
	p.setPen(m_mouseOver ? theme::textPrimary() : theme::textSecondary());

	const int textX = 14 + iconDim;
	const QRect textRect(textX, 0, width() - textX - 6, height());
	p.drawText(textRect, Qt::AlignLeft | Qt::AlignVCenter,
		p.fontMetrics().elidedText(m_name, Qt::ElideRight, textRect.width()));
}

void PresetItemWidget::enterEvent(QEnterEvent* event)
{
	m_mouseOver = true;
	update();
	QWidget::enterEvent(event);
}

void PresetItemWidget::leaveEvent(QEvent* event)
{
	m_mouseOver = false;
	update();
	QWidget::leaveEvent(event);
}

void PresetItemWidget::mousePressEvent(QMouseEvent* event)
{
	if (event->button() == Qt::LeftButton)
	{
		m_pressPos = event->position().toPoint();
		m_mousePressed = true;
		m_dragStarted = false;
		if (m_browser)
		{
			m_browser->selectPreviewPreset(m_name, m_filePath, m_kind, m_pluginKey);
			if (m_kind == Kind::Xpf || m_kind == Kind::Xiz || m_kind == Kind::Vst3Preset)
			{
				m_browser->previewPreset(m_filePath, m_kind, m_pluginKey);
			}
		}
	}
	QWidget::mousePressEvent(event);
}

void PresetItemWidget::mouseMoveEvent(QMouseEvent* event)
{
	if (m_mousePressed && !m_dragStarted
		&& (m_pressPos - event->position().toPoint()).manhattanLength()
			> QApplication::startDragDistance())
	{
		m_dragStarted = true;
		m_mousePressed = false;
		if (m_browser) { m_browser->stopPreview(); }
		const QString mimeType = (m_kind == Kind::Xpf)
			? QStringLiteral("presetfile")
			: QStringLiteral("pluginpresetfile");
		new StringPairDrag(mimeType, m_filePath, m_icon, this);
		leaveEvent(event);
	}
	QWidget::mouseMoveEvent(event);
}

void PresetItemWidget::mouseReleaseEvent(QMouseEvent* event)
{
	m_mousePressed = false;
	m_dragStarted = false;
	if (m_browser) { m_browser->stopPreview(); }
	QWidget::mouseReleaseEvent(event);
}

void PresetItemWidget::mouseDoubleClickEvent(QMouseEvent* event)
{
	if (event->button() == Qt::LeftButton)
	{
		m_mousePressed = false;
		if (m_browser) { m_browser->stopPreview(); }
		openInNewInstrumentTrack();
	}
	QWidget::mouseDoubleClickEvent(event);
}

void PresetItemWidget::contextMenuEvent(QContextMenuEvent* event)
{
	QMenu contextMenu(this);
	contextMenu.addAction(tr("Send to new instrument track"),
		[this] { openInNewInstrumentTrack(); });
	contextMenu.exec(event->globalPos());
}

void PresetItemWidget::openInNewInstrumentTrack()
{
	TrackContainer* tc = Engine::getSong();
	if (!tc) { return; }

	switch (m_kind)
	{
	case Kind::Xpf:
	{
		DataFile dataFile(m_filePath);
		if (!dataFile.validate(QStringLiteral("xpf"))) { return; }
		if (auto* it = dynamic_cast<InstrumentTrack*>(Track::create(Track::Type::Instrument, tc)))
		{
			it->replaceInstrument(dataFile);
		}
		break;
	}
	case Kind::Xiz:
	{
		auto* it = dynamic_cast<InstrumentTrack*>(Track::create(Track::Type::Instrument, tc));
		if (it && it->loadInstrument(QStringLiteral("zynaddsubfx")) && it->instrument())
		{
			it->instrument()->loadFile(m_filePath);
		}
		break;
	}
	case Kind::Vst3Preset:
	case Kind::FxpPatch:
	case Kind::GenericVendorPreset:
	{
		if (!m_pluginKey.isValid() || !m_pluginKey.desc || !m_pluginKey.desc->name)
		{
			return;
		}
		auto* it = dynamic_cast<InstrumentTrack*>(Track::create(Track::Type::Instrument, tc));
		if (it && it->loadInstrument(QString::fromUtf8(m_pluginKey.desc->name), &m_pluginKey)
			&& it->instrument())
		{
			it->instrument()->loadFile(m_filePath);
		}
		break;
	}
	}
}

} // namespace mxm::gui
