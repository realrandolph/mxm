/*
 * EffectSelectDialog.cpp - dialog to choose effect plugin
 *
 * Copyright (c) 2006-2009 Tobias Doerffel <tobydox/at/users.sourceforge.net>
 * Copyright (c) 2023 Lost Robot <r94231/at/gmail.com>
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

#include "EffectSelectDialog.h"
#include "DummyEffect.h"
#include "EffectChain.h"
#include "embed.h"
#include "PluginBrowser.h"
#include "PluginCatalog.h"
#include "PluginFactory.h"
#include "PluginGrouping.h"

#include <QApplication>
#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QHash>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollArea>
#include <QStandardItem>
#include <QTreeView>
#include <QVBoxLayout>
#include <algorithm>
#include <functional>


namespace mxm::gui
{

EffectSelectDialog::EffectSelectDialog(QWidget* parent) :
	QDialog(parent),
	m_effectKeys(),
	m_currentSelection(),
	m_sourceModel(),
	m_model(),
	m_descriptionWidget(nullptr),
	m_pluginList(new QTreeView(this)),
	m_scrollArea(new QScrollArea(this))
{
	setWindowTitle(tr("Add effect"));
	resize(640, 480);
	
	setWindowIcon(embed::getIconPixmap("setup_audio"));

	// Query and populate effects
	populateEffects();

	// Setup filtering
	m_model.setSourceModel(&m_sourceModel);
	m_model.setFilterCaseSensitivity(Qt::CaseInsensitive);

	QHBoxLayout* mainLayout = new QHBoxLayout(this);

	QVBoxLayout* leftSectionLayout = new QVBoxLayout();

	QStringList buttonLabels = { tr("All"), "MXM", "LADSPA", "LV2", "VST", "VST3" };
	QStringList buttonSearchString = { "", "MXM", "LADSPA", "LV2", "VST", "VST3" };

	for (int i = 0; i < buttonLabels.size(); ++i)
	{
		const QString& label = buttonLabels[i];
		const QString& searchString = buttonSearchString[i];

		QPushButton* button = new QPushButton(label, this);
		button->setFixedSize(56, 44);
		button->setFocusPolicy(Qt::NoFocus);
		button->setAccessibleName(tr("Filter effects by %1").arg(label));
		leftSectionLayout->addWidget(button);

		connect(button, &QPushButton::clicked, this, [this, searchString] {
			m_model.setEffectTypeFilter(searchString);
			if (!searchString.isEmpty() || !m_filterEdit->text().isEmpty())
			{
				m_pluginList->expandAll();
			}
			updateSelection();
		});
	}

	leftSectionLayout->addStretch();// Add stretch to the button layout to push buttons to the top
	mainLayout->addLayout(leftSectionLayout);

	m_filterEdit = new QLineEdit(this);
	connect(m_filterEdit, &QLineEdit::textChanged, this, [this](const QString& text) {
		m_model.setFilterRegularExpression(QRegularExpression(text, QRegularExpression::CaseInsensitiveOption));
		if (!text.isEmpty())
		{
			m_pluginList->expandAll();
		}
	});
	connect(m_filterEdit, &QLineEdit::textChanged, this, &EffectSelectDialog::updateSelection);
	m_filterEdit->setFocus();
	m_filterEdit->setFocusPolicy(Qt::StrongFocus);
	m_filterEdit->setPlaceholderText(tr("Search"));
	m_filterEdit->setClearButtonEnabled(true);
	m_filterEdit->addAction(embed::getIconPixmap("zoom"), QLineEdit::LeadingPosition);

	m_pluginList->setModel(&m_model);
	m_pluginList->setEditTriggers(QAbstractItemView::NoEditTriggers);
	m_pluginList->setSelectionBehavior(QAbstractItemView::SelectRows);
	m_pluginList->setSelectionMode(QAbstractItemView::SingleSelection);
	m_pluginList->setSortingEnabled(true);
	m_pluginList->sortByColumn(0, Qt::AscendingOrder);  // Initial sort by column 0 (Name)
	m_pluginList->setRootIsDecorated(true);
	m_pluginList->setItemsExpandable(true);
	m_pluginList->setUniformRowHeights(true);
	m_pluginList->setAllColumnsShowFocus(true);
	m_pluginList->header()->setSectionResizeMode(0, QHeaderView::Stretch);
	m_pluginList->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
	m_pluginList->setFocusPolicy(Qt::NoFocus);

	// Scroll Area
	m_scrollArea->setWidgetResizable(true);
	QWidget* scrollAreaWidgetContents = new QWidget(m_scrollArea);
	scrollAreaWidgetContents->setObjectName("scrollAreaWidgetContents");
	m_scrollArea->setWidget(scrollAreaWidgetContents);
	m_scrollArea->setMaximumHeight(180);
	m_scrollArea->setFocusPolicy(Qt::NoFocus);

	// Bottom bar: Rescan + Diagnostics on left, OK/Cancel on right
	auto* bottomRow = new QHBoxLayout();
	auto* rescanBtn = new QPushButton(tr("Rescan"), this);
	rescanBtn->setFocusPolicy(Qt::NoFocus);
	rescanBtn->setToolTip(tr("Rescan all plugin search paths"));
	connect(rescanBtn, &QPushButton::clicked, this, [] { PluginCatalog::instance().rescan(); });

	const int issueCount = PluginCatalog::instance().diagnosticCount();
	m_diagButton = new QPushButton(issueCount > 0 ? tr("Diagnostics (%1)").arg(issueCount) : tr("Catalog..."), this);
	m_diagButton->setFocusPolicy(Qt::NoFocus);
	m_diagButton->setToolTip(tr("Inspect plugin catalog and failed/unavailable plugin diagnostics"));
	connect(m_diagButton, &QPushButton::clicked, this, [this] { PluginBrowser::showDiagnosticsDialog(this); });

	QDialogButtonBox* buttonBox = new QDialogButtonBox(Qt::Horizontal, this);
	buttonBox->setStandardButtons(QDialogButtonBox::Cancel | QDialogButtonBox::Ok);
	buttonBox->setFocusPolicy(Qt::NoFocus);
	connect(buttonBox, &QDialogButtonBox::accepted, this, &EffectSelectDialog::acceptSelection);
	connect(buttonBox, &QDialogButtonBox::rejected, this, &EffectSelectDialog::reject);

	bottomRow->addWidget(rescanBtn);
	bottomRow->addWidget(m_diagButton);
	bottomRow->addStretch(1);
	bottomRow->addWidget(buttonBox);

	QVBoxLayout* rightSectionLayout = new QVBoxLayout();
	rightSectionLayout->addWidget(m_filterEdit);
	rightSectionLayout->addWidget(m_pluginList);
	rightSectionLayout->addWidget(m_scrollArea);
	rightSectionLayout->addLayout(bottomRow);
	mainLayout->addLayout(rightSectionLayout);

	setLayout(mainLayout);

	auto selectionModel = new QItemSelectionModel(&m_model);
	m_pluginList->setSelectionModel(selectionModel);
	connect(selectionModel, &QItemSelectionModel::currentRowChanged,
			this, &EffectSelectDialog::rowChanged);

	connect(m_pluginList, &QTreeView::doubleClicked, this, [this](const QModelIndex& index)
	{
		const QModelIndex sourceIndex = m_model.mapToSource(index);
		QStandardItem* item = m_sourceModel.itemFromIndex(sourceIndex);
		if (item != nullptr && item->data(Qt::UserRole).isValid())
		{
			acceptSelection();
		}
	});

	connect(&PluginCatalog::instance(), &PluginCatalog::catalogUpdated, this, [this]
	{
		populateEffects();
		if (m_diagButton)
		{
			const int n = PluginCatalog::instance().diagnosticCount();
			m_diagButton->setText(n > 0 ? tr("Diagnostics (%1)").arg(n) : tr("Catalog..."));
		}
		updateSelection();
	});

	setModal(true);

	updateSelection();
	show();
}

void EffectSelectDialog::populateEffects()
{
	m_effectKeys.clear();
	m_sourceModel.clear();

	QHash<QString, QString> vendorById;
	for (const PluginCatalogEntry& entry : PluginCatalog::instance().query())
	{
		if (!entry.id.isEmpty() && !entry.vendor.isEmpty())
		{
			vendorById.insert(entry.id, entry.vendor);
		}
	}

	m_sourceModel.setColumnCount(2);
	m_sourceModel.setHorizontalHeaderItem(0, new QStandardItem(tr("Name")));
	m_sourceModel.setHorizontalHeaderItem(1, new QStandardItem(tr("Type")));

	const auto appendPluginRow = [this](QStandardItem* parent, const EffectKey& key)
	{
		const int keyIndex = static_cast<int>(m_effectKeys.size());
		m_effectKeys.append(key);

		QString name;
		QString type;
		if (key.desc->subPluginFeatures)
		{
			name = key.displayName();
			type = key.desc->displayName;
		}
		else
		{
			name = key.desc->displayName;
			type = QStringLiteral("MXM");
		}

		auto* nameItem = new QStandardItem(name);
		nameItem->setEditable(false);
		nameItem->setData(keyIndex, Qt::UserRole);
		auto* typeItem = new QStandardItem(type);
		typeItem->setEditable(false);

		if (parent != nullptr)
		{
			parent->appendRow({nameItem, typeItem});
		}
		else
		{
			m_sourceModel.appendRow({nameItem, typeItem});
		}
	};

	struct EffectCandidate
	{
		EffectKey key;
		QString format;
		QString vendor;
	};
	QList<EffectCandidate> candidates;
	for (const auto desc : getPluginFactory()->descriptors(Plugin::Type::Effect))
	{
		if (!desc->subPluginFeatures)
		{
			candidates.push_back({EffectKey(desc, desc->name),
				QStringLiteral("MXM"), QStringLiteral("MXM")});
			continue;
		}

		const QString format = QString::fromUtf8(desc->displayName);
		EffectKeyList keys;
		desc->subPluginFeatures->listSubPluginKeys(desc, keys);
		for (const EffectKey& key : keys)
		{
			candidates.push_back({key, format,
				vendorById.value(catalogLookupIdForSubPlugin(desc, key))});
		}
	}

	struct FamilyBucket
	{
		QString label;
		QList<EffectCandidate> entries;
	};
	QList<FamilyBucket> buckets;
	QHash<QString, int> bucketByFamily;
	for (const EffectCandidate& candidate : candidates)
	{
		const PluginGroupInfo groupInfo = classifyPluginFamily(
			candidate.key.displayName(), candidate.vendor, candidate.format);
		// The effect chooser spans formats so the same effect exposed as both
		// LV2 and LADSPA (for example) can be grouped together even when
		// format authors report different vendor strings.
		const QString bucketKey = groupInfo.familyNameKey;
		int bucketIndex = bucketByFamily.value(bucketKey, -1);
		if (bucketIndex < 0)
		{
			bucketIndex = static_cast<int>(buckets.size());
			bucketByFamily.insert(bucketKey, bucketIndex);
			buckets.push_back({groupInfo.familyName, {}});
		}
		buckets[bucketIndex].entries.append(candidate);
	}

	for (FamilyBucket& bucket : buckets)
	{
		std::sort(bucket.entries.begin(), bucket.entries.end(),
			[](const EffectCandidate& l, const EffectCandidate& r)
			{
				const int cmp = QString::compare(l.key.displayName(), r.key.displayName(),
					Qt::CaseInsensitive);
				if (cmp != 0) { return cmp < 0; }
				return QString::compare(l.format, r.format, Qt::CaseInsensitive) < 0;
			});
	}

	QVector<PluginPublisherCandidate> publisherCandidates;
	publisherCandidates.reserve(buckets.size());
	for (const FamilyBucket& bucket : buckets)
	{
		QStringList vendors;
		for (const EffectCandidate& entry : bucket.entries)
		{
			if (!entry.vendor.isEmpty() && !vendors.contains(entry.vendor))
			{
				vendors.append(entry.vendor);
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
		publishers[publisherIndex].pluginCount += buckets[familyIndex].entries.size();
	}

	const auto formatsForEntries = [](const QList<EffectCandidate>& entries)
	{
		QStringList formats;
		for (const EffectCandidate& entry : entries)
		{
			if (!formats.contains(entry.format))
			{
				formats.append(entry.format);
			}
		}
		formats.sort(Qt::CaseInsensitive);
		return formats.join(QStringLiteral(", "));
	};
	const auto familyLabel = [&](int familyIndex)
	{
		const FamilyBucket& bucket = buckets[familyIndex];
		return bucket.entries.size() > 1
			? tr("%1 (%2)").arg(bucket.label).arg(bucket.entries.size())
			: bucket.entries.first().key.displayName();
	};
	for (PublisherBucket& publisher : publishers)
	{
		std::sort(publisher.familyIndices.begin(), publisher.familyIndices.end(),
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

	const auto addFamily = [&](QStandardItem* parent, int familyIndex)
	{
		const FamilyBucket& bucket = buckets[familyIndex];
		if (bucket.entries.size() > 1)
		{
			auto* groupName = new QStandardItem(
				tr("%1 (%2)").arg(bucket.label).arg(bucket.entries.size()));
			groupName->setEditable(false);
			groupName->setFlags(groupName->flags() & ~Qt::ItemIsSelectable);
			groupName->setToolTip(tr("Expand to show %1 related variants")
				.arg(bucket.entries.size()));

			auto* groupType = new QStandardItem(formatsForEntries(bucket.entries));
			groupType->setEditable(false);
			groupType->setFlags(groupType->flags() & ~Qt::ItemIsSelectable);
			if (parent != nullptr)
			{
				parent->appendRow({groupName, groupType});
			}
			else
			{
				m_sourceModel.appendRow({groupName, groupType});
			}
			for (const EffectCandidate& entry : bucket.entries)
			{
				appendPluginRow(groupName, entry.key);
			}
		}
		else if (!bucket.entries.isEmpty())
		{
			appendPluginRow(parent, bucket.entries.first().key);
		}
	};

	struct TopEntry
	{
		QString label;
		int publisherIndex = -1;
		int familyIndex = -1;
	};
	QList<TopEntry> topEntries;
	for (int publisherIndex = 0; publisherIndex < publishers.size(); ++publisherIndex)
	{
		const PublisherBucket& publisher = publishers[publisherIndex];
		if (publisher.familyIndices.size() > 1)
		{
			topEntries.push_back({tr("%1 (%2)").arg(publisher.label)
				.arg(publisher.pluginCount), publisherIndex, -1});
		}
		else if (!publisher.familyIndices.isEmpty())
		{
			const int familyIndex = publisher.familyIndices.first();
			topEntries.push_back({familyLabel(familyIndex), -1, familyIndex});
		}
	}
	std::sort(topEntries.begin(), topEntries.end(),
		[](const TopEntry& l, const TopEntry& r)
		{
			return QString::compare(l.label, r.label, Qt::CaseInsensitive) < 0;
		});

	for (const TopEntry& top : topEntries)
	{
		if (top.publisherIndex >= 0)
		{
			const PublisherBucket& publisher = publishers[top.publisherIndex];
			auto* publisherName = new QStandardItem(top.label);
			publisherName->setEditable(false);
			publisherName->setFlags(publisherName->flags() & ~Qt::ItemIsSelectable);
			publisherName->setToolTip(tr("Expand to show %1 plugins from this publisher")
				.arg(publisher.pluginCount));

			QList<EffectCandidate> publisherEntries;
			for (const int familyIndex : publisher.familyIndices)
			{
				publisherEntries.append(buckets[familyIndex].entries);
			}
			auto* publisherType = new QStandardItem(formatsForEntries(publisherEntries));
			publisherType->setEditable(false);
			publisherType->setFlags(publisherType->flags() & ~Qt::ItemIsSelectable);
			m_sourceModel.appendRow({publisherName, publisherType});

			for (const int familyIndex : publisher.familyIndices)
			{
				addFamily(publisherName, familyIndex);
			}
		}
		else if (top.familyIndex >= 0)
		{
			addFamily(nullptr, top.familyIndex);
		}
	}
}


Effect* EffectSelectDialog::instantiateSelectedPlugin(EffectChain* parent)
{
	Effect* result = nullptr;
	if (!m_currentSelection.name.isEmpty() && m_currentSelection.desc)
	{
		result = Effect::instantiate(m_currentSelection.desc->name, parent, &m_currentSelection);
	}
	if (!result)
	{
		result = new DummyEffect(parent, QDomElement());
	}
	return result;
}

void EffectSelectDialog::acceptSelection()
{
	if (m_currentSelection.isValid())
	{
		accept();
	}
}

void EffectSelectDialog::rowChanged(const QModelIndex& idx, const QModelIndex&)
{
	delete m_descriptionWidget;
	m_descriptionWidget = nullptr;

	const QModelIndex sourceIndex = m_model.mapToSource(idx);
	QStandardItem* item = sourceIndex.isValid()
		? m_sourceModel.itemFromIndex(sourceIndex)
		: nullptr;
	const int keyIndex = (item != nullptr && item->data(Qt::UserRole).isValid())
		? item->data(Qt::UserRole).toInt()
		: -1;
	if (keyIndex < 0 || keyIndex >= static_cast<int>(m_effectKeys.size()))
	{
		// Invalidate current selection
		m_currentSelection = Plugin::Descriptor::SubPluginFeatures::Key();
	}
	else
	{
		m_currentSelection = m_effectKeys[keyIndex];
	}
	if (m_currentSelection.desc)
	{
		m_descriptionWidget = new QWidget;

		auto hbox = new QHBoxLayout(m_descriptionWidget);
		hbox->setAlignment(Qt::AlignTop);

		Plugin::Descriptor const& descriptor = *(m_currentSelection.desc);

		const PixmapLoader* pixLoa = m_currentSelection.logo();
		if (pixLoa)
		{
			auto logoLabel = new QLabel(m_descriptionWidget);
			logoLabel->setPixmap(pixLoa->pixmap());
			logoLabel->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Minimum);
			logoLabel->setMaximumSize(64, 64);

			hbox->addWidget(logoLabel);
		}

		auto textualInfoWidget = new QWidget(m_descriptionWidget);
		textualInfoWidget->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
		hbox->addWidget(textualInfoWidget);

		auto textWidgetLayout = new QVBoxLayout(textualInfoWidget);
		textWidgetLayout->setContentsMargins(4, 4, 4, 4);
		textWidgetLayout->setSpacing(8);

		if (m_currentSelection.desc->subPluginFeatures)
		{
			auto subWidget = new QWidget(textualInfoWidget);
			auto subLayout = new QVBoxLayout(subWidget);
			subLayout->setContentsMargins(0, 0, 0, 0);
			subLayout->setSpacing(8);

			m_currentSelection.desc->subPluginFeatures->
				fillDescriptionWidget(subWidget, &m_currentSelection);
			for (QWidget* w : subWidget->findChildren<QWidget*>())
			{
				if (w->parent() == subWidget)
				{
					subLayout->addWidget(w);
					subLayout->setAlignment(w, QFlags<Qt::AlignmentFlag>(Qt::AlignTop | Qt::AlignLeft));
				}
			}
			textWidgetLayout->addWidget(subWidget);
		}
		else
		{
			// HACK: Markup inside translation strings due to RTL not being handled correctly.
			// Move the markup out of the translation strings and into the QString template as soon as RTL layout works properly
			auto labelText = QString{
				"<p>%1%2</p>"
				"<p>%3%4</p>"
				"<p>%5%6</p>"
			}.arg(
				tr("<b>Name: </b>"), descriptor.displayName,
				tr("<b>Author: </b>"), QString::fromUtf8(descriptor.author)
					.replace("/dot/", ".").replace("/at/", "@").toHtmlEscaped(),
				tr("<b>Description: </b>"), qApp->translate("PluginBrowser", descriptor.description)
					.toHtmlEscaped()
			);
		
			auto label = new QLabel(labelText, m_descriptionWidget);
			label->setWordWrap(true);
			textWidgetLayout->addWidget(label);
		}

		m_scrollArea->setWidget(m_descriptionWidget);
		m_descriptionWidget->show();
	}
}

void EffectSelectDialog::updateSelection()
{
	if (m_pluginList->selectionModel()->selection().size() > 0
		&& m_pluginList->selectionModel()->currentIndex().isValid())
	{
		return;
	}

	std::function<QModelIndex(const QModelIndex&)> findFirstSelectable =
		[&](const QModelIndex& parent) -> QModelIndex
	{
		const int rows = m_model.rowCount(parent);
		for (int row = 0; row < rows; ++row)
		{
			const QModelIndex index = m_model.index(row, 0, parent);
			const QModelIndex child = findFirstSelectable(index);
			if (child.isValid())
			{
				return child;
			}
			if (m_model.flags(index) & Qt::ItemIsSelectable)
			{
				return index;
			}
		}
		return {};
	};

	const QModelIndex first = findFirstSelectable(QModelIndex());
	if (!first.isValid())
	{
		m_pluginList->selectionModel()->clearSelection();
		rowChanged(QModelIndex(), QModelIndex());
		return;
	}

	QModelIndex parent = first.parent();
	while (parent.isValid())
	{
		m_pluginList->expand(parent);
		parent = parent.parent();
	}

	m_pluginList->selectionModel()->select(first,
		QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
	m_pluginList->selectionModel()->setCurrentIndex(first,
		QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
	m_pluginList->scrollTo(first);
	rowChanged(first, QModelIndex());
}

} // namespace mxm::gui
