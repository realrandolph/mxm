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

#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QDir>
#include <QHash>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMap>
#include <QMenu>
#include <QMessageBox>
#include <QMouseEvent>
#include <QPainter>
#include <QPushButton>
#include <QStyleOption>
#include <QTableWidget>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <functional>

#include "embed.h"
#include "Engine.h"
#include "InstrumentTrack.h"
#include "MultiFolderDialog.h"
#include "PluginCatalog.h"
#include "PluginFactory.h"
#include "PluginGrouping.h"
#include "SetupDialog.h"
#include "Song.h"
#include "StringPairDrag.h"
#include "TrackContainerView.h"
#include "WorkstationPaths.h"

namespace mxm::gui
{

namespace
{

class PluginDiagnosticsDialog : public QDialog
{
public:
	explicit PluginDiagnosticsDialog(QWidget* parent = nullptr)
		: QDialog(parent)
	{
		setWindowTitle(PluginBrowser::tr("Plugin Catalog & Diagnostics"));
		resize(760, 460);

		auto* layout = new QVBoxLayout(this);
		layout->setContentsMargins(10, 10, 10, 10);
		layout->setSpacing(8);

		auto* topBar = new QHBoxLayout();
		topBar->setSpacing(6);

		m_searchEdit = new QLineEdit(this);
		m_searchEdit->setPlaceholderText(PluginBrowser::tr("Filter by plugin name, vendor, format, or diagnostic..."));
		m_searchEdit->setClearButtonEnabled(true);
		m_searchEdit->setAccessibleName(PluginBrowser::tr("Filter plugin catalog"));

		m_formatCombo = new QComboBox(this);
		m_formatCombo->addItem(PluginBrowser::tr("All Formats"), -1);
		m_formatCombo->addItem(QStringLiteral("MXM"), static_cast<int>(PluginFormat::Native));
		m_formatCombo->addItem(QStringLiteral("LADSPA"), static_cast<int>(PluginFormat::Ladspa));
		m_formatCombo->addItem(QStringLiteral("LV2"), static_cast<int>(PluginFormat::Lv2));
		m_formatCombo->addItem(QStringLiteral("VST2"), static_cast<int>(PluginFormat::Vst2));
		m_formatCombo->addItem(QStringLiteral("VST3"), static_cast<int>(PluginFormat::Vst3));
		m_formatCombo->addItem(QStringLiteral("CLAP"), static_cast<int>(PluginFormat::Clap));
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
		layout->addWidget(m_summaryLabel);

		m_table = new QTableWidget(this);
		m_table->setColumnCount(5);
		m_table->setHorizontalHeaderLabels({
			PluginBrowser::tr("Plugin"),
			PluginBrowser::tr("Format"),
			PluginBrowser::tr("Status"),
			PluginBrowser::tr("Location"),
			PluginBrowser::tr("Diagnostic")
		});
		m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
		m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
		m_table->setSelectionMode(QAbstractItemView::SingleSelection);
		m_table->setAlternatingRowColors(true);
		m_table->verticalHeader()->hide();
		m_table->horizontalHeader()->setSectionResizeMode(0, QHeaderView::ResizeToContents);
		m_table->horizontalHeader()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
		m_table->horizontalHeader()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
		m_table->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Interactive);
		m_table->horizontalHeader()->setSectionResizeMode(4, QHeaderView::Stretch);
		layout->addWidget(m_table, 1);

		auto* bottomBar = new QHBoxLayout();
		auto* rescanBtn = new QPushButton(PluginBrowser::tr("Rescan Plugins"), this);
		rescanBtn->setToolTip(PluginBrowser::tr("Re-scan all configured plugin search paths"));
		auto* foldersBtn = new QPushButton(PluginBrowser::tr("Manage Folders..."), this);
		foldersBtn->setToolTip(PluginBrowser::tr("Open Settings -> Paths to manage plugin search folders"));
		auto* closeBtn = new QPushButton(PluginBrowser::tr("Close"), this);

		bottomBar->addWidget(rescanBtn);
		bottomBar->addWidget(foldersBtn);
		bottomBar->addStretch(1);
		bottomBar->addWidget(closeBtn);
		layout->addLayout(bottomBar);

		connect(m_searchEdit, &QLineEdit::textChanged, this, [this] { populate(); });
		connect(m_formatCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] { populate(); });
		connect(m_statusCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this] { populate(); });
		connect(rescanBtn, &QPushButton::clicked, this, [] { PluginCatalog::instance().rescan(); });
		connect(foldersBtn, &QPushButton::clicked, this, [this]
		{
			SetupDialog sd(SetupDialog::ConfigTab::PathsSettings);
			sd.exec();
		});
		connect(closeBtn, &QPushButton::clicked, this, &QDialog::accept);
		connect(&PluginCatalog::instance(), &PluginCatalog::catalogUpdated, this, [this] { populate(); });

		populate();
	}

private:
	void populate()
	{
		auto& catalog = PluginCatalog::instance();
		const int formatData = m_formatCombo->currentData().toInt();
		const int statusData = m_statusCombo->currentData().toInt();

		std::optional<PluginFormat> formatFilter;
		if (formatData >= 0)
		{
			formatFilter = static_cast<PluginFormat>(formatData);
		}

		std::optional<PluginStatus> statusFilter;
		if (statusData >= 0)
		{
			statusFilter = static_cast<PluginStatus>(statusData);
		}

		QVector<PluginCatalogEntry> entries = catalog.query(
			m_searchEdit->text(), std::nullopt, formatFilter, statusFilter);

		if (statusData == -2)
		{
			QVector<PluginCatalogEntry> onlyIssues;
			onlyIssues.reserve(entries.size());
			for (const auto& entry : entries)
			{
				if (entry.status != PluginStatus::Available)
				{
					onlyIssues.push_back(entry);
				}
			}
			entries = std::move(onlyIssues);
		}

		m_summaryLabel->setText(PluginBrowser::tr("%1 available • %2 diagnostics • showing %3")
			.arg(catalog.availableCount())
			.arg(catalog.diagnosticCount())
			.arg(entries.size()));

		m_table->setRowCount(entries.size());
		for (int row = 0; row < entries.size(); ++row)
		{
			const auto& e = entries[row];
			m_table->setItem(row, 0, new QTableWidgetItem(e.name));
			m_table->setItem(row, 1, new QTableWidgetItem(PluginCatalog::formatLabel(e.format)));
			m_table->setItem(row, 2, new QTableWidgetItem(PluginCatalog::statusLabel(e.status)));
			m_table->setItem(row, 3, new QTableWidgetItem(e.location));
			m_table->setItem(row, 4, new QTableWidgetItem(e.diagnostic));
		}
	}

	QLineEdit* m_searchEdit = nullptr;
	QComboBox* m_formatCombo = nullptr;
	QComboBox* m_statusCombo = nullptr;
	QLabel* m_summaryLabel = nullptr;
	QTableWidget* m_table = nullptr;
};

} // namespace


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

	auto* addFolderBtn = addHeaderActionButton(
		embed::getIconPixmap("add_folder"),
		tr("Add external plugin folders (VST2, VST3, LV2, CLAP)"),
		tr("Add plugin folders"));
	connect(addFolderBtn, &QPushButton::clicked, this, &PluginBrowser::addPluginFolder);

	auto* rescanBtn = addHeaderActionButton(
		embed::getIconPixmap("reload"),
		tr("Rescan all plugin search paths"),
		tr("Rescan plugins"));
	connect(rescanBtn, &QPushButton::clicked, this, &PluginBrowser::rescanPlugins);

	m_diagButton = addHeaderActionButton(
		embed::getIconPixmap("hint"),
		tr("View unified plugin catalog, missing paths, and scan diagnostics"),
		tr("Open plugin catalog diagnostics"));
	connect(m_diagButton, &QPushButton::clicked, this, &PluginBrowser::openDiagnostics);

	auto hint = new QLabel( tr( "Drag an instrument "
					"into either the Song Editor, the "
					"Pattern Editor or an "
					"existing instrument track." ),
								m_view );
	hint->setWordWrap( true );

	m_searchBar = new QLineEdit(m_view);
	m_searchBar->setPlaceholderText(tr("Search name, format..."));
	m_searchBar->setMaxLength(64);
	m_searchBar->setClearButtonEnabled(true);
	m_searchBar->addAction(embed::getIconPixmap("zoom"), QLineEdit::LeadingPosition);
	m_searchBar->setAccessibleName(tr("Search instrument plugins"));

	m_statusLabel = new QLabel(m_view);
	m_statusLabel->setWordWrap(true);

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
			if (m_statusLabel)
			{
				m_statusLabel->setText(tr("Scanning (%1/%2): %3").arg(current).arg(total).arg(stage));
			}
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
	{
		onFilterChanged(m_searchBar->text());
	}
}

void PluginBrowser::updateStatusSummary()
{
	const auto& catalog = PluginCatalog::instance();
	const int avail = catalog.availableCount();
	const int issues = catalog.diagnosticCount();
	if (m_statusLabel)
	{
		m_statusLabel->setText(issues > 0
			? tr("%1 plugins • %2 issue(s)").arg(avail).arg(issues)
			: tr("%1 plugins available").arg(avail));
	}
	if (m_diagButton)
	{
		m_diagButton->setToolTip(issues > 0
			? tr("Plugin catalog: %1 issue(s) — open diagnostics").arg(issues)
			: tr("View plugin catalog and scan diagnostics"));
		m_diagButton->setAccessibleName(issues > 0
			? tr("Open plugin catalog diagnostics (%1 issue(s))").arg(issues)
			: tr("Open plugin catalog diagnostics"));
	}
}

void PluginBrowser::addPluginFolder()
{
	const QStringList dirs = MultiFolderDialog::getDirectories(
		this, tr("Add Plugin Folders"), QDir::homePath());
	if (dirs.isEmpty())
	{
		return;
	}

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
			{
				switch (candidate)
				{
					case LibraryCategory::Vst2: options << tr("VST2 Plugins"); break;
					case LibraryCategory::Vst3: options << tr("VST3 Plugins"); break;
					case LibraryCategory::Lv2: options << tr("LV2 Plugins"); break;
					case LibraryCategory::Clap: options << tr("CLAP Plugins"); break;
					default: break;
				}
			}

			bool ok = false;
			const QString chosen = QInputDialog::getItem(
				this,
				tr("Select Plugin Format"),
				tr("Choose which plugin format %1 provides:")
					.arg(QDir::toNativeSeparators(dir)),
				options, 0, false, &ok);
			if (!ok)
			{
				continue;
			}
			const int idx = options.indexOf(chosen);
			if (idx < 0 || idx >= detected.size())
			{
				continue;
			}
			category = detected[idx];
		}
		toAdd[category].append(dir);
	}

	for (auto it = toAdd.cbegin(); it != toAdd.cend(); ++it)
	{
		WorkstationPaths::instance().addAdditionalPaths(it.key(), it.value());
	}

	if (!unsupported.isEmpty())
	{
		QMessageBox::information(
			this,
			tr("Add Plugin Folders"),
			tr("No supported plugin formats were found in:\n%1")
				.arg(unsupported.join(QLatin1Char('\n'))));
	}
}

void PluginBrowser::rescanPlugins()
{
	PluginCatalog::instance().rescan();
}

void PluginBrowser::openDiagnostics()
{
	showDiagnosticsDialog(this);
}


void PluginBrowser::updateRootVisibility( int rootIndex )
{
	QTreeWidgetItem * root = m_descTree->topLevelItem( rootIndex );
	root->setHidden( !root->childCount() );
}


void PluginBrowser::updateRootVisibilities()
{
	int rootCount = m_descTree->topLevelItemCount();
	for (int rootIndex = 0; rootIndex < rootCount; ++rootIndex)
	{
		updateRootVisibility( rootIndex );
	}
}


void PluginBrowser::onFilterChanged( const QString & filter )
{
	std::function<bool(QTreeWidgetItem *, bool)> applyFilter =
		[&](QTreeWidgetItem * item, bool ancestorMatches) -> bool
	{
		const bool selfMatches = !filter.isEmpty()
			&& (item->text(0).contains(filter, Qt::CaseInsensitive)
				|| item->toolTip(0).contains(filter, Qt::CaseInsensitive));
		const bool matchedByContainer = ancestorMatches || selfMatches;

		auto * descWidget = static_cast<PluginDescWidget *>(
			m_descTree->itemWidget(item, 0));
		if (descWidget != nullptr)
		{
			const bool matches = filter.isEmpty()
				|| matchedByContainer
				|| descWidget->name().contains(filter, Qt::CaseInsensitive)
				|| descWidget->toolTip().contains(filter, Qt::CaseInsensitive);
			item->setHidden(!matches);
			return matches;
		}

		bool anyVisible = false;
		for (int childIndex = 0; childIndex < item->childCount(); ++childIndex)
		{
			if (applyFilter(item->child(childIndex), matchedByContainer))
			{
				anyVisible = true;
			}
		}
		item->setHidden(!anyVisible);
		if (!filter.isEmpty() && anyVisible)
		{
			item->setExpanded(true);
		}
		return anyVisible;
	};

	const int rootCount = m_descTree->topLevelItemCount();
	for (int rootIndex = 0; rootIndex < rootCount; ++rootIndex)
	{
		applyFilter(m_descTree->topLevelItem(rootIndex), false);
	}
}


void PluginBrowser::addPlugins()
{
	// Add a root node to the plugin tree with the specified `label` and return it
	const auto addRoot = [this](auto label)
	{
		const auto root = new QTreeWidgetItem();
		root->setText(0, label);
		m_descTree->addTopLevelItem(root);
		return root;
	};

	// Add the plugin identified by `key` to the tree under the root node `root`
	const auto addPlugin = [this](const auto& key, auto root)
	{
		const auto item = new QTreeWidgetItem();
		root->addChild(item);
		m_descTree->setItemWidget(item, 0, new PluginDescWidget(key, m_descTree));
	};

	// Remove any existing plugins from the tree
	m_descTree->clear();

	QHash<QString, QString> vendorById;
	for (const PluginCatalogEntry& entry : PluginCatalog::instance().query())
	{
		if (!entry.id.isEmpty() && !entry.vendor.isEmpty())
		{
			vendorById.insert(entry.id, entry.vendor);
		}
	}

	// Fetch and sort all instrument plugin descriptors
	auto descs = getPluginFactory()->descriptors(Plugin::Type::Instrument);
	std::sort(descs.begin(), descs.end(),
		[](auto d1, auto d2)
		{
			return qstricmp(d1->displayName, d2->displayName) < 0;
		}
	);

	// Add a root node to the tree for native MXM plugins
	const auto mxmRoot = addRoot("MXM");
	mxmRoot->setExpanded(true);

	// Add all of the descriptors to the tree
	for (const auto desc : descs)
	{
		if (desc->subPluginFeatures)
		{
			// Fetch and sort all subplugins for this plugin descriptor
			auto subPluginKeys = Plugin::Descriptor::SubPluginFeatures::KeyList{};
			desc->subPluginFeatures->listSubPluginKeys(desc, subPluginKeys);
			std::sort(subPluginKeys.begin(), subPluginKeys.end(),
				[](const auto& l, const auto& r)
				{
					return QString::compare(l.displayName(), r.displayName(), Qt::CaseInsensitive) < 0;
				}
			);

			struct FamilyBucket
			{
				QString label;
				QString familyKey;
				Plugin::Descriptor::SubPluginFeatures::KeyList keys;
			};
			QList<FamilyBucket> buckets;
			QHash<QString, int> bucketByFamily;
			for (const auto& key : subPluginKeys)
			{
				const QString lookupId = catalogLookupIdForSubPlugin(desc, key);
				const QString vendor = vendorById.value(lookupId);
				const PluginGroupInfo groupInfo = classifyPluginFamily(
					key.displayName(), vendor,
					QString::fromUtf8(desc->displayName));
				int bucketIndex = bucketByFamily.value(groupInfo.familyKey, -1);
				if (bucketIndex < 0)
				{
					bucketIndex = static_cast<int>(buckets.size());
					bucketByFamily.insert(groupInfo.familyKey, bucketIndex);
					buckets.push_back({groupInfo.familyName, groupInfo.familyKey, {}});
				}
				buckets[bucketIndex].keys.append(key);
			}

			QVector<PluginPublisherCandidate> publisherCandidates;
			publisherCandidates.reserve(buckets.size());
			for (const FamilyBucket& bucket : buckets)
			{
				QStringList vendors;
				for (const auto& key : bucket.keys)
				{
					const QString vendor = vendorById.value(
						catalogLookupIdForSubPlugin(desc, key));
					if (!vendor.isEmpty() && !vendors.contains(vendor))
					{
						vendors.append(vendor);
					}
				}
				publisherCandidates.push_back({bucket.label, vendors});
			}
			const QVector<PluginPublisherInfo> publisherAssignments =
				assignPluginPublishers(publisherCandidates);

			struct PublisherBucket
			{
				QString label;
				QString key;
				QList<int> familyIndices;
				int pluginCount = 0;
			};
			QList<PublisherBucket> publishers;
			QHash<QString, int> publisherByKey;
			for (int familyIndex = 0; familyIndex < buckets.size(); ++familyIndex)
			{
				const PluginPublisherInfo& publisher = publisherAssignments[familyIndex];
				int publisherIndex = publisherByKey.value(publisher.key, -1);
				if (publisherIndex < 0)
				{
					publisherIndex = static_cast<int>(publishers.size());
					publisherByKey.insert(publisher.key, publisherIndex);
					publishers.push_back({publisher.label, publisher.key, {}, 0});
				}
				publishers[publisherIndex].familyIndices.append(familyIndex);
				publishers[publisherIndex].pluginCount += buckets[familyIndex].keys.size();
			}

			const auto familyLabel = [&](int familyIndex)
			{
				const FamilyBucket& bucket = buckets[familyIndex];
				return bucket.keys.size() > 1
					? tr("%1 (%2)").arg(bucket.label).arg(bucket.keys.size())
					: bucket.keys.first().displayName();
			};
			for (PublisherBucket& publisher : publishers)
			{
				std::sort(publisher.familyIndices.begin(),
					publisher.familyIndices.end(),
					[&](int l, int r)
					{
						return QString::compare(familyLabel(l), familyLabel(r),
							Qt::CaseInsensitive) < 0;
					});
			}
			std::sort(publishers.begin(), publishers.end(),
				[](const PublisherBucket& l, const PublisherBucket& r)
				{
					return QString::compare(l.label, r.label, Qt::CaseInsensitive) < 0;
				});

			const auto addFamily = [&](QTreeWidgetItem* parent, int familyIndex)
			{
				const FamilyBucket& bucket = buckets[familyIndex];
				if (bucket.keys.size() > 1)
				{
					const auto familyItem = new QTreeWidgetItem(parent);
					familyItem->setText(0, familyLabel(familyIndex));
					familyItem->setChildIndicatorPolicy(
						QTreeWidgetItem::ShowIndicator);
					familyItem->setToolTip(0,
						tr("Expand to show %1 related variants")
							.arg(bucket.keys.size()));
					familyItem->setExpanded(false);
					for (const auto& key : bucket.keys)
					{
						addPlugin(key, familyItem);
					}
				}
				else if (!bucket.keys.isEmpty())
				{
					addPlugin(bucket.keys.first(), parent);
				}
			};

			struct RootEntry
			{
				QString label;
				int publisherIndex = -1;
				int familyIndex = -1;
			};
			QList<RootEntry> entries;
			for (int publisherIndex = 0; publisherIndex < publishers.size(); ++publisherIndex)
			{
				const PublisherBucket& publisher = publishers[publisherIndex];
				if (publisher.familyIndices.size() > 1)
				{
					entries.push_back({tr("%1 (%2)").arg(publisher.label)
						.arg(publisher.pluginCount), publisherIndex, -1});
				}
				else if (!publisher.familyIndices.isEmpty())
				{
					const int familyIndex = publisher.familyIndices.first();
					entries.push_back({familyLabel(familyIndex), -1, familyIndex});
				}
			}
			std::sort(entries.begin(), entries.end(),
				[](const RootEntry& l, const RootEntry& r)
				{
					return QString::compare(l.label, r.label, Qt::CaseInsensitive) < 0;
				});

			// Create a root node for this plugin format and add publishers,
			// families and variants in a generic tree.
			const auto root = addRoot(desc->displayName);
			for (const RootEntry& entry : entries)
			{
				if (entry.publisherIndex >= 0)
				{
					const PublisherBucket& publisher = publishers[entry.publisherIndex];
					const auto publisherItem = new QTreeWidgetItem(root);
					publisherItem->setText(0, entry.label);
					publisherItem->setChildIndicatorPolicy(
						QTreeWidgetItem::ShowIndicator);
					publisherItem->setToolTip(0,
						tr("Expand to show %1 plugins from this publisher")
							.arg(publisher.pluginCount));
					publisherItem->setExpanded(false);
					for (const int familyIndex : publisher.familyIndices)
					{
						addFamily(publisherItem, familyIndex);
					}
				}
				else if (entry.familyIndex >= 0)
				{
					addFamily(root, entry.familyIndex);
				}
			}
		}
		else
		{
			addPlugin(Plugin::Descriptor::SubPluginFeatures::Key(desc, desc->name), mxmRoot);
		}
	}
}




PluginDescWidget::PluginDescWidget(const PluginKey &_pk,
							QWidget * _parent ) :
	QWidget( _parent ),
	m_pluginKey( _pk ),
	m_logo( _pk.logo()->pixmap() ),
	m_mouseOver( false )
{
	setMinimumHeight(std::max(28, fontMetrics().height() + 10));
	setMouseTracking( true );
	setCursor( Qt::PointingHandCursor );
	setToolTip(_pk.desc->subPluginFeatures
		? _pk.description()
		: tr(_pk.desc->description));
}




QString PluginDescWidget::name() const
{
	return m_pluginKey.displayName();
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

	QWidget::enterEvent(event);
}




void PluginDescWidget::leaveEvent( QEvent * _e )
{
	m_mouseOver = false;

	QWidget::leaveEvent( _e );
}




void PluginDescWidget::mousePressEvent( QMouseEvent * _me )
{
	Engine::setDndPluginKey(&m_pluginKey);
	if ( _me->button() == Qt::LeftButton )
	{
		new StringPairDrag("instrument",
			QString::fromUtf8(m_pluginKey.desc->name), m_logo, this);
		leaveEvent( _me );
	}
}


void PluginDescWidget::contextMenuEvent(QContextMenuEvent* e)
{
	QMenu contextMenu(this);
	contextMenu.addAction(
		tr("Send to new instrument track"),
		[=, this]{ openInNewInstrumentTrack(m_pluginKey.desc->name); }
	);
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
	auto ilt = new InstrumentLoaderThread(this, it, value);
	ilt->start();
}


} // namespace mxm::gui
