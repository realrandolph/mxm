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

#include <QApplication>
#include <QComboBox>
#include <QDialog>
#include <QDir>
#include <QDirIterator>
#include <QDomElement>
#include <QFile>
#include <QFileInfo>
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
#include <QStyleOption>
#include <QTableWidget>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <QXmlStreamReader>

#include "embed.h"
#include "AudioEngine.h"
#include "ConfigManager.h"
#include "DataFile.h"
#include "Engine.h"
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
	QString name;
	QString filePath;
	QString instrumentName;
	QString subKeyCid;
	QString subKeyUri;
	QString subKeyModule;
	QString subKeyFile;
	QMap<QString, QString> keyAttrs;
};

QString normalizeFileStemOrPath(const QString& path)
{
	if (path.isEmpty()) { return {}; }
	return QFileInfo(path.trimmed()).fileName().toLower();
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

QHash<QString, QVector<PresetEntry>> scanPresetsByInstrument()
{
	QHash<QString, QVector<PresetEntry>> byInstrument;

	QStringList candidateDirs;
	candidateDirs.append(ConfigManager::inst()->userPresetsDir());
	candidateDirs.append(ConfigManager::inst()->factoryPresetsDir());
	candidateDirs.append(WorkstationPaths::instance().resolvedPaths(LibraryCategory::Presets, true));

	QSet<QString> seenDirs;
	QSet<QString> seenFiles;
	for (const QString& rawDir : candidateDirs)
	{
		if (rawDir.isEmpty()) { continue; }
		const QDir dir(rawDir);
		if (!dir.exists()) { continue; }
		const QString dirKey = WorkstationPaths::canonicalDedupeKey(dir.absolutePath());
		if (seenDirs.contains(dirKey)) { continue; }
		seenDirs.insert(dirKey);

		QDirIterator it(dir.absolutePath(), {QStringLiteral("*.xpf")},
			QDir::Files | QDir::Readable, QDirIterator::Subdirectories);
		while (it.hasNext())
		{
			const QString filePath = it.next();
			const QString fileKey = WorkstationPaths::canonicalDedupeKey(filePath);
			if (seenFiles.contains(fileKey)) { continue; }
			seenFiles.insert(fileKey);

			PresetEntry entry = readPresetEntry(filePath);
			if (entry.instrumentName.isEmpty()) { continue; }

			byInstrument[entry.instrumentName].push_back(std::move(entry));
		}
	}

	for (auto it = byInstrument.begin(); it != byInstrument.end(); ++it)
	{
		std::sort(it->begin(), it->end(), [](const PresetEntry& a, const PresetEntry& b)
		{
			const int cmp = QString::compare(a.name, b.name, Qt::CaseInsensitive);
			return cmp != 0 ? cmp < 0 : QString::compare(a.filePath, b.filePath, Qt::CaseInsensitive) < 0;
		});
	}

	return byInstrument;
}

bool canPreviewInstrumentKey(const Plugin::Descriptor::SubPluginFeatures::Key& key)
{
	if (!key.desc || !key.desc->name) { return false; }
	// External/remote or sub-plugin instruments (VST2, VST3, LV2, Carla) may block
	// or require out-of-process hosting, so skip single-click preview safely.
	if (key.desc->subPluginFeatures != nullptr) { return false; }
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
	connect(&PluginCatalog::instance(), &PluginCatalog::scanProgress,
		this, [this](int current, int total, const QString& stage)
		{
			if (m_statusLabel) m_statusLabel->setText(
				tr("Scanning (%1/%2): %3").arg(current).arg(total).arg(stage));
		});

	view_layout->addWidget( hint );
	view_layout->addWidget( m_searchBar );
	view_layout->addWidget( m_statusLabel );
	view_layout->addWidget( m_descTree );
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

	const QString instName = QString::fromUtf8(key.desc->name);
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
	stopPreview();
	if (presetFilePath.isEmpty()) { return; }

	DataFile dataFile(presetFilePath);
	if (!dataFile.validate(QStringLiteral("xpf"))) { return; }

	auto* handle = new PresetPreviewPlayHandle(presetFilePath, false, &dataFile);
	startPreviewHandle(handle);
}

void PluginBrowser::startPreviewHandle(PlayHandle* handle)
{
	if (!handle) { return; }
	QMutexLocker locker(&m_previewMutex);
	if (Engine::audioEngine()->addPlayHandle(handle))
	{
		m_previewPlayHandle = handle;
	}
	else
	{
		m_previewPlayHandle = nullptr;
	}
}

void PluginBrowser::stopPreview()
{
	QMutexLocker locker(&m_previewMutex);
	if (m_previewPlayHandle != nullptr)
	{
		Engine::audioEngine()->removePlayHandle(m_previewPlayHandle);
		m_previewPlayHandle = nullptr;
	}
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
			const bool selfMatches = filter.isEmpty() || ancestorMatches
				|| descWidget->name().contains(filter, Qt::CaseInsensitive)
				|| descWidget->toolTip().contains(filter, Qt::CaseInsensitive);
			const bool matchedByInstrument = ancestorMatches
				|| (!filter.isEmpty()
					&& (descWidget->name().contains(filter, Qt::CaseInsensitive)
						|| descWidget->toolTip().contains(filter, Qt::CaseInsensitive)));

			bool anyPresetNameMatches = false;
			for (int childIndex = 0; childIndex < item->childCount(); ++childIndex)
			{
				QTreeWidgetItem* child = item->child(childIndex);
				if (auto* presetWidget = qobject_cast<PresetItemWidget*>(
					m_descTree->itemWidget(child, 0)))
				{
					const bool presetMatches = !filter.isEmpty()
						&& presetWidget->name().contains(filter, Qt::CaseInsensitive);
					anyPresetNameMatches |= presetMatches;
					child->setHidden(!filter.isEmpty() && !presetMatches && !matchedByInstrument);
				}
			}

			const bool visible = selfMatches || anyPresetNameMatches;
			item->setHidden(!visible);
			if (!filter.isEmpty() && anyPresetNameMatches)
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

	// Scan user, factory, and configured WorkstationPaths preset dirs once
	const QHash<QString, QVector<PresetEntry>> presetsByInstrument = scanPresetsByInstrument();

	// Add a root node to the plugin tree with the specified `label` and return it
	const auto addRoot = [this](auto label)
	{
		const auto root = new QTreeWidgetItem();
		root->setText(0, label);
		m_descTree->addTopLevelItem(root);
		return root;
	};

	// Add the plugin identified by `key` to the tree under the root node `root`,
	// attaching any matching `.xpf` presets as collapsed child items.
	const auto addPlugin = [this, &presetsByInstrument](const auto& key, auto root)
	{
		const auto item = new QTreeWidgetItem();
		root->addChild(item);
		m_descTree->setItemWidget(item, 0, new PluginDescWidget(key, m_descTree, this));

		if (key.desc)
		{
			const QString keyName = QString::fromUtf8(key.desc->name).toLower();
			const auto it = presetsByInstrument.constFind(keyName);
			if (it != presetsByInstrument.cend() && !it->isEmpty())
			{
				QVector<const PresetEntry*> matches;
				matches.reserve(it->size());
				for (const PresetEntry& preset : *it)
				{
					if (presetMatchesSubPluginKey(preset, key))
					{
						matches.push_back(&preset);
					}
				}
				if (!matches.isEmpty())
				{
					item->setChildIndicatorPolicy(QTreeWidgetItem::ShowIndicator);
					item->setExpanded(false);
					for (const PresetEntry* preset : matches)
					{
						auto* presetItem = new QTreeWidgetItem(item);
						presetItem->setData(0, Qt::UserRole, preset->filePath);
						presetItem->setData(0, Qt::UserRole + 1, preset->name);
						m_descTree->setItemWidget(presetItem, 0,
							new PresetItemWidget(preset->name, preset->filePath, this, m_descTree));
					}
				}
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
	PluginBrowser* browser, QWidget* parent) :
	QWidget(parent),
	m_name(name),
	m_filePath(filePath),
	m_icon(embed::getIconPixmap("preset_file")),
	m_browser(browser)
{
	setMinimumHeight(std::max(24, fontMetrics().height() + 8));
	setMouseTracking(true);
	setCursor(Qt::PointingHandCursor);
	setAccessibleName(name);
	setToolTip(tr("%1 \u2014 Click to preview \u00b7 Drag or double-click to add").arg(name));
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
			m_browser->previewPreset(m_filePath);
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
		new StringPairDrag("presetfile", m_filePath, m_icon, this);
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
	DataFile dataFile(m_filePath);
	if (!dataFile.validate(QStringLiteral("xpf"))) { return; }
	TrackContainer* tc = Engine::getSong();
	auto* it = dynamic_cast<InstrumentTrack*>(Track::create(Track::Type::Instrument, tc));
	if (it)
	{
		it->replaceInstrument(dataFile);
	}
}

} // namespace mxm::gui
