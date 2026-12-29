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
#include <QStyledItemDelegate>
#include <QStyleOption>
#include <QTableWidget>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>
#include <QtEndian>
#include <QVBoxLayout>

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
#include "PresetIndex.h"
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

PresetItemWidget::Kind toWidgetKind(PresetEntry::Kind kind)
{
	switch (kind)
	{
	case PresetEntry::Kind::Xpf: return PresetItemWidget::Kind::Xpf;
	case PresetEntry::Kind::Xiz: return PresetItemWidget::Kind::Xiz;
	case PresetEntry::Kind::Vst3Preset: return PresetItemWidget::Kind::Vst3Preset;
	case PresetEntry::Kind::FxpPatch: return PresetItemWidget::Kind::FxpPatch;
	case PresetEntry::Kind::GenericVendorPreset: return PresetItemWidget::Kind::GenericVendorPreset;
	}
	return PresetItemWidget::Kind::Xpf;
}

QString normalizeFileStemOrPath(const QString& path)
{
	if (path.isEmpty()) { return {}; }
	return QFileInfo(path.trimmed()).fileName().toLower();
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

bool canPreviewPresetItem(PresetItemWidget::Kind kind, const QString& filePath,
	const Plugin::Descriptor::SubPluginFeatures::Key& key)
{
	switch (kind)
	{
	case PresetItemWidget::Kind::Xpf:
	case PresetItemWidget::Kind::Xiz:
		return true;
	case PresetItemWidget::Kind::Vst3Preset:
		return canPreviewInstrumentKey(key);
	case PresetItemWidget::Kind::FxpPatch:
		return canPreviewInstrumentKey(key)
			&& QLatin1String(key.desc->name) == QLatin1String("vst3instrument")
			&& filePath.endsWith(QLatin1String(".fxp"), Qt::CaseInsensitive);
	case PresetItemWidget::Kind::GenericVendorPreset:
		return canPreviewInstrumentKey(key)
			&& QLatin1String(key.desc->name) == QLatin1String("vst3instrument")
			&& filePath.endsWith(QLatin1String(".h2p"), Qt::CaseInsensitive);
	}
	return false;
}

constexpr int kPreviewDebounceMs = 55;
constexpr qint64 kPreviewSafetyTimeoutMs = 3500;
constexpr int kGroupKindRole = Qt::UserRole + 2;

enum class TreeGroupKind
{
	None = 0,
	FormatRoot = 1,
	VendorGroup = 2,
	PresetBank = 3
};

//! Custom tree widget that draws crisp left vertical hierarchy rails for every
//! ancestor depth level so format -> vendor -> instrument -> bank -> preset
//! nesting reads effortlessly.
class PluginBrowserTreeWidget final : public QTreeWidget
{
public:
	explicit PluginBrowserTreeWidget(QWidget* parent = nullptr)
		: QTreeWidget(parent)
	{
	}

protected:
	void drawBranches(QPainter* painter, const QRect& rect,
		const QModelIndex& index) const override
	{
		if (painter && index.isValid())
		{
			const int indent = indentation();
			if (indent > 0)
			{
				int depth = 0;
				for (QModelIndex p = index.parent(); p.isValid(); p = p.parent())
				{
					++depth;
				}
				if (depth > 0)
				{
					QColor railColor = theme::hairline();
					railColor.setAlpha(190);
					painter->save();
					painter->setPen(QPen(railColor, 1));
					for (int level = 0; level < depth; ++level)
					{
						const int x = rect.left() + level * indent + indent / 2;
						if (x >= rect.left() && x < rect.right())
						{
							painter->drawLine(x, rect.top(), x, rect.bottom());
						}
					}
					painter->restore();
				}
			}
		}
		QTreeWidget::drawBranches(painter, rect, index);
	}
};

//! Styled delegate for collapsible hierarchy headers (Format root, Vendor/Brand
//! group, and Preset bank folder) so they match or exceed instrument row height
//! with clear background shading and Neo-Machina left accent cues.
class PluginBrowserTreeDelegate final : public QStyledItemDelegate
{
public:
	explicit PluginBrowserTreeDelegate(QObject* parent = nullptr)
		: QStyledItemDelegate(parent)
	{
	}

	QSize sizeHint(const QStyleOptionViewItem& option,
		const QModelIndex& index) const override
	{
		QSize sz = QStyledItemDelegate::sizeHint(option, index);
		const auto kind = static_cast<TreeGroupKind>(index.data(kGroupKindRole).toInt());
		switch (kind)
		{
		case TreeGroupKind::FormatRoot:
			sz.setHeight(std::max(30, sz.height() + 10));
			break;
		case TreeGroupKind::VendorGroup:
			sz.setHeight(std::max(28, sz.height() + 8));
			break;
		case TreeGroupKind::PresetBank:
			sz.setHeight(std::max(24, sz.height() + 6));
			break;
		case TreeGroupKind::None:
			break;
		}
		return sz;
	}

	void paint(QPainter* painter, const QStyleOptionViewItem& option,
		const QModelIndex& index) const override
	{
		const auto kind = static_cast<TreeGroupKind>(index.data(kGroupKindRole).toInt());
		if (kind == TreeGroupKind::None || !painter)
		{
			QStyledItemDelegate::paint(painter, option, index);
			return;
		}

		painter->save();
		QRect r = option.rect.adjusted(0, 1, -2, -1);
		const bool hovered = option.state.testFlag(QStyle::State_MouseOver);

		QColor bg = theme::recessedBg();
		QColor border = theme::hairline();
		QColor textColor = theme::textPrimary();
		QFont font = option.font;
		int leftAccentWidth = 0;
		QColor leftAccentColor;

		if (kind == TreeGroupKind::FormatRoot)
		{
			bg = hovered ? theme::hoverBg() : theme::elevatedBg();
			border = theme::hairlineBright();
			font.setBold(true);
			font.setCapitalization(QFont::AllUppercase);
			leftAccentWidth = 2;
			leftAccentColor = theme::semanticColor(theme::SemanticState::Selection);
		}
		else if (kind == TreeGroupKind::VendorGroup)
		{
			bg = hovered ? theme::hoverBg() : theme::surfaceBg().lighter(118);
			border = theme::hairlineBright();
			font.setWeight(QFont::DemiBold);
			leftAccentWidth = 2;
			leftAccentColor = theme::hairlineBright();
		}
		else // TreeGroupKind::PresetBank
		{
			bg = hovered ? theme::hoverBg() : theme::recessedBg().lighter(115);
			border = theme::hairline();
			textColor = theme::textSecondary().lighter(115);
			font.setWeight(QFont::Medium);
		}

		painter->setRenderHint(QPainter::Antialiasing, true);
		painter->setPen(QPen(border, 1));
		painter->setBrush(bg);
		painter->drawRoundedRect(r.adjusted(0, 0, -1, -1), 3.0, 3.0);

		if (leftAccentWidth > 0)
		{
			painter->setPen(Qt::NoPen);
			painter->setBrush(leftAccentColor);
			painter->drawRect(QRect(r.left() + 1, r.top() + 2,
				leftAccentWidth, std::max(0, r.height() - 4)));
		}

		int textLeft = r.left() + 8 + leftAccentWidth;
		const QIcon icon = qvariant_cast<QIcon>(index.data(Qt::DecorationRole));
		if (!icon.isNull())
		{
			const int iconDim = std::clamp(r.height() - 10, 12, 16);
			const QRect iconRect(textLeft, r.top() + (r.height() - iconDim) / 2,
				iconDim, iconDim);
			icon.paint(painter, iconRect);
			textLeft += iconDim + 6;
		}

		painter->setFont(font);
		painter->setPen(textColor);
		const QRect textRect(textLeft, r.top(),
			std::max(0, r.right() - textLeft - 6), r.height());
		const QString text = index.data(Qt::DisplayRole).toString();
		painter->drawText(textRect, Qt::AlignLeft | Qt::AlignVCenter,
			painter->fontMetrics().elidedText(text, Qt::ElideRight, textRect.width()));

		painter->restore();
	}
};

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

	m_descTree = new PluginBrowserTreeWidget( m_view );
	m_descTree->setItemDelegate(new PluginBrowserTreeDelegate(m_descTree));
	m_descTree->setColumnCount( 1 );
	m_descTree->header()->setVisible( false );
	m_descTree->setIndentation( 12 );
	m_descTree->setMouseTracking( true );
	m_descTree->setSelectionMode( QAbstractItemView::NoSelection );
	connect(m_descTree, &QTreeWidget::itemClicked, this, [](QTreeWidgetItem* item, int) {
		if (item && item->data(0, kGroupKindRole).toInt() != static_cast<int>(TreeGroupKind::None))
		{
			item->setExpanded(!item->isExpanded());
		}
	});
	auto loadingItem = new QTreeWidgetItem(m_descTree);
	loadingItem->setText(0, tr("Loading plugins…"));
	loadingItem->setFlags(Qt::NoItemFlags);

	connect( m_searchBar, SIGNAL( textEdited( const QString& ) ),
			this, SLOT( onFilterChanged( const QString& ) ) );

	connect(&PluginCatalog::instance(), &PluginCatalog::catalogUpdated,
		this, &PluginBrowser::refreshCatalogView);
	connect(&PresetIndex::instance(), &PresetIndex::indexUpdated,
		this, &PluginBrowser::refreshCatalogView);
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
		if (m_previewDebounceTimer) { m_previewDebounceTimer->stop(); }
		triggerSelectedPreview();
	});

	m_previewDebounceTimer = new QTimer(this);
	m_previewDebounceTimer->setSingleShot(true);
	m_previewDebounceTimer->setInterval(kPreviewDebounceMs);
	connect(m_previewDebounceTimer, &QTimer::timeout, this, [this]() {
		triggerSelectedPreview();
	});

	m_previewPollTimer = new QTimer(this);
	m_previewPollTimer->setInterval(50);
	connect(m_previewPollTimer, &QTimer::timeout, this, [this]() {
		bool shouldStop = false;
		{
			QMutexLocker locker(&m_previewMutex);
			if (m_previewPlayHandle == nullptr)
			{
				m_previewPollTimer->stop();
				setPreviewButtonPlaying(false);
				return;
			}
			shouldStop = m_previewPlayHandle->isFinished()
				|| m_previewElapsed.elapsed() >= kPreviewSafetyTimeoutMs;
		}
		if (shouldStop)
		{
			stopPreview();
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
	case PresetItemWidget::Kind::FxpPatch:
	case PresetItemWidget::Kind::GenericVendorPreset:
	{
		if (!canPreviewPresetItem(kind, presetFilePath, key)) { return; }
		auto* handle = new PresetPreviewPlayHandle(
			QString::fromUtf8(key.desc->name), key, presetFilePath);
		startPreviewHandle(handle);
		return;
	}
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
	m_selectedPreview.canPreview = canPreviewPresetItem(kind, filePath, key);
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
	if (handle->isFinished())
	{
		delete handle;
		setPreviewButtonPlaying(false);
		return;
	}
	PresetPreviewPlayHandle::setPreviewVolume(m_previewVolume);
	bool started = false;
	{
		QMutexLocker locker(&m_previewMutex);
		if (Engine::audioEngine()->addPlayHandle(handle))
		{
			m_previewPlayHandle = handle;
			m_previewElapsed.restart();
			if (m_previewPollTimer) { m_previewPollTimer->start(); }
			started = true;
		}
		else
		{
			m_previewPlayHandle = nullptr;
		}
	}
	setPreviewButtonPlaying(started);
}

void PluginBrowser::schedulePreview()
{
	stopPreview();
	if (m_selectedPreview.canPreview && m_previewDebounceTimer)
	{
		m_previewDebounceTimer->start();
	}
}

void PluginBrowser::triggerSelectedPreview()
{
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
}

void PluginBrowser::stopPreview()
{
	if (m_previewDebounceTimer) { m_previewDebounceTimer->stop(); }
	if (m_previewPollTimer) { m_previewPollTimer->stop(); }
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

			auto filterBankNode = [&](auto&& filterSelf, QTreeWidgetItem* node,
				bool parentMatched) -> bool
			{
				if (auto* presetWidget = qobject_cast<PresetItemWidget*>(
					m_descTree->itemWidget(node, 0)))
				{
					const bool presetMatches = !filter.isEmpty()
						&& presetWidget->name().contains(filter, Qt::CaseInsensitive);
					node->setHidden(!filter.isEmpty() && !presetMatches && !parentMatched);
					return presetMatches;
				}

				const bool bankNameMatches = !filter.isEmpty()
					&& node->text(0).contains(filter, Qt::CaseInsensitive);
				const bool matchedByBank = parentMatched || bankNameMatches;

				bool anyDescendantMatched = false;
				for (int i = 0; i < node->childCount(); ++i)
				{
					anyDescendantMatched |= filterSelf(filterSelf, node->child(i), matchedByBank);
				}

				const bool bankVisible = filter.isEmpty() || matchedByBank || anyDescendantMatched;
				node->setHidden(!bankVisible);
				node->setExpanded(!filter.isEmpty() && (bankNameMatches || anyDescendantMatched));
				return bankNameMatches || anyDescendantMatched;
			};

			bool anyChildMatches = false;
			for (int childIndex = 0; childIndex < item->childCount(); ++childIndex)
			{
				anyChildMatches |= filterBankNode(
					filterBankNode, item->child(childIndex), matchedByInstrument);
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

	// Reuse the headless root-keyed PresetIndex cache (zero disk I/O after init;
	// incremental add/remove happens via WorkstationPaths::pathsDelta).
	auto& presetIndex = PresetIndex::instance();
	presetIndex.ensureInitialized();
	const auto& byInstrument = presetIndex.byInstrument();
	const auto& byVst3Cid = presetIndex.byVst3Cid();
	const auto& byDisplayName = presetIndex.byDisplayNameSubstring();
	const QVector<PresetEntry> genericFxp = presetIndex.genericFxpPresets();

	// Add a root node to the plugin tree with the specified `label` and return it
	const auto addRoot = [this](auto label)
	{
		const auto root = new QTreeWidgetItem();
		root->setText(0, label);
		root->setData(0, kGroupKindRole, static_cast<int>(TreeGroupKind::FormatRoot));
		m_descTree->addTopLevelItem(root);
		return root;
	};

	// Add the plugin identified by `key` to the tree under the root node `root`,
	// attaching any matching format-specific presets as collapsed child items.
	const auto addPlugin = [this, &byInstrument, &byVst3Cid, &byDisplayName, &genericFxp](const auto& key, auto root)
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
		if (const auto it = byInstrument.constFind(keyName);
			it != byInstrument.cend())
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
			if (const auto it = byVst3Cid.constFind(keyCid);
				it != byVst3Cid.cend())
			{
				for (const PresetEntry& preset : *it)
				{
					appendUnique(preset);
				}
			}
		}

		// 3. Surge XT / u-he vendor presets (.fxp/.fxb/.h2p) are VST3/VST2 patch
		// formats; skip attaching them to LV2 hosts where loadFile() cannot load them.
		const bool isLv2Host = (keyName == QLatin1String("lv2instrument"));
		const QString displayNameLower = key.displayName().toLower();
		if (!isLv2Host && !displayNameLower.isEmpty())
		{
			for (auto it = byDisplayName.cbegin();
				it != byDisplayName.cend(); ++it)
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
			for (const PresetEntry& preset : genericFxp)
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
			QHash<QString, QTreeWidgetItem*> bankNodes;
			QHash<QTreeWidgetItem*, int> bankPresetCounts;

			for (const PresetEntry* preset : matches)
			{
				QTreeWidgetItem* parentItem = item;
				if (!preset->bank.isEmpty())
				{
					const QStringList bankParts = preset->bank.split(
						QStringLiteral(" / "), Qt::SkipEmptyParts);
					QString pathKey;
					for (const QString& part : bankParts)
					{
						if (!pathKey.isEmpty()) { pathKey.append(QLatin1Char('/')); }
						pathKey.append(part.toLower());

						QTreeWidgetItem* bankItem = bankNodes.value(pathKey, nullptr);
						if (!bankItem)
						{
							bankItem = new QTreeWidgetItem(parentItem);
							bankItem->setText(0, part);
							bankItem->setData(0, kGroupKindRole, static_cast<int>(TreeGroupKind::PresetBank));
							bankItem->setIcon(0, folderIcon);
							bankItem->setChildIndicatorPolicy(QTreeWidgetItem::ShowIndicator);
							bankItem->setExpanded(false);
							bankNodes.insert(pathKey, bankItem);
						}
						bankPresetCounts[bankItem] += 1;
						parentItem = bankItem;
					}
				}

				auto* presetItem = new QTreeWidgetItem(parentItem);
				presetItem->setData(0, Qt::UserRole, preset->filePath);
				presetItem->setData(0, Qt::UserRole + 1, preset->name);
				m_descTree->setItemWidget(presetItem, 0,
					new PresetItemWidget(preset->name, preset->filePath,
						toWidgetKind(preset->kind), key, this, m_descTree));
			}

			for (auto it = bankPresetCounts.cbegin(); it != bankPresetCounts.cend(); ++it)
			{
				QTreeWidgetItem* bankItem = it.key();
				bankItem->setToolTip(0, tr("%1 (%2 presets)").arg(bankItem->text(0)).arg(it.value()));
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
				item->setData(0, kGroupKindRole, static_cast<int>(TreeGroupKind::VendorGroup));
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
	const QString baseTip = _pk.desc->subPluginFeatures
		? _pk.description()
		: tr(_pk.desc->description);
	setToolTip(canPreviewInstrumentKey(_pk)
		? baseTip
		: tr("%1\n(Live preview unavailable for remote plugins; drag or double-click to add.)")
			.arg(baseTip));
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
			m_browser->schedulePreview();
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
		if (canPreviewPresetItem(m_kind, m_filePath, m_pluginKey))
		{
			setToolTip(tr("%1 \u2014 Patch (.%2) \u00b7 Click to preview \u00b7 Drag or double-click to load").arg(name, suffix));
		}
		else
		{
			setToolTip(tr("%1 \u2014 Patch (.%2) \u00b7 Format-specific binary patch cannot be previewed directly; double-click to open inside the plugin").arg(name, suffix));
		}
		break;
	case Kind::GenericVendorPreset:
		if (canPreviewPresetItem(m_kind, m_filePath, m_pluginKey))
		{
			setToolTip(tr("%1 \u2014 Vendor preset (.%2) \u00b7 Click to preview \u00b7 Drag or double-click to load").arg(name, suffix));
		}
		else
		{
			setToolTip(tr("%1 \u2014 Vendor preset (.%2) \u00b7 Format-specific patch cannot be previewed directly; double-click to open inside the plugin").arg(name, suffix));
		}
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
			m_browser->schedulePreview();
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
