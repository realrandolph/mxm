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
#include <QButtonGroup>
#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QHash>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QSortFilterProxyModel>
#include <QStandardItem>
#include <QTreeView>
#include <QVBoxLayout>

namespace mxm::gui
{

class DualColumnFilterProxyModel : public QSortFilterProxyModel
{
public:
	explicit DualColumnFilterProxyModel(QObject* parent = nullptr)
		: QSortFilterProxyModel(parent)
	{
		setDynamicSortFilter(true);
	}

	void setNameFilter(const QString& filter)
	{
		m_nameFilter = filter;
		invalidateFilter();
	}

	void setEffectTypeFilter(const QString& filter)
	{
		m_effectTypeFilter = filter;
		invalidateFilter();
	}

	bool hasActiveFilter() const
	{
		return !m_nameFilter.isEmpty() || !m_effectTypeFilter.isEmpty();
	}

protected:
	bool filterAcceptsRow(int source_row, const QModelIndex& source_parent) const override
	{
		QAbstractItemModel* model = sourceModel();
		if (model == nullptr) { return false; }
		auto* itemModel = qobject_cast<QStandardItemModel*>(model);
		const QModelIndex nameIndex = model->index(source_row, 0, source_parent);
		QStandardItem* item = itemModel ? itemModel->itemFromIndex(nameIndex) : nullptr;
		if (item != nullptr && item->hasChildren())
		{
			// Family rows are accepted when any descendant matches all filters.
			for (int row = 0; row < item->rowCount(); ++row)
				if (filterAcceptsRow(row, nameIndex)) { return true; }
			return false;
		}

		const bool hasNameFilter = !m_nameFilter.isEmpty();
		const auto matchesName = [&](const QModelIndex& index)
		{
			return !hasNameFilter
				|| model->data(index, Qt::DisplayRole).toString()
					.contains(m_nameFilter, Qt::CaseInsensitive);
		};
		bool nameFilterPassed = matchesName(nameIndex);
		for (QModelIndex ancestor = source_parent;
			!nameFilterPassed && ancestor.isValid(); ancestor = ancestor.parent())
		{
			nameFilterPassed = matchesName(ancestor);
		}
		if (!nameFilterPassed) { return false; }

		const QString type = model->data(
			model->index(source_row, 1, source_parent), Qt::DisplayRole).toString();
		return m_effectTypeFilter.isEmpty()
			|| QString::compare(type, m_effectTypeFilter, Qt::CaseInsensitive) == 0;
	}

private:
	QString m_nameFilter;
	QString m_effectTypeFilter;
};

EffectSelectDialog::EffectSelectDialog(QWidget* parent) :
	QDialog(parent),
	m_model(new DualColumnFilterProxyModel(this)),
	m_pluginList(new QTreeView(this)),
	m_scrollArea(new QScrollArea(this))
{
	setWindowTitle(tr("Add effect"));
	resize(640, 480);

	setWindowIcon(embed::getIconPixmap("setup_audio"));

	// Query and populate effects
	populateEffects();

	// Setup filtering
	m_model->setSourceModel(&m_sourceModel);

	auto* mainLayout = new QHBoxLayout(this);

	auto* leftSectionLayout = new QVBoxLayout();
	auto* formatGroup = new QButtonGroup(this);
	formatGroup->setExclusive(true);

	const auto addFilterButton = [this, leftSectionLayout, formatGroup](
		const QString& label, const QString& filter, bool checked = false)
	{
		auto* button = new QPushButton(label, this);
		button->setCheckable(true);
		button->setChecked(checked);
		button->setMinimumSize(56, 36);
		button->setToolTip(filter.isEmpty()
			? tr("Show effects from all formats")
			: tr("Show only %1 effects").arg(label));
		button->setAccessibleName(tr("Filter effects by %1").arg(label));
		formatGroup->addButton(button);
		leftSectionLayout->addWidget(button);
		connect(button, &QPushButton::clicked, this, [this, filter] {
			m_model->setEffectTypeFilter(filter);
			if (m_model->hasActiveFilter()) { m_pluginList->expandAll(); }
			updateSelection();
		});
	};
	addFilterButton(tr("All"), QString(), true);
	for (PluginFormat format : WorkstationPaths::pluginFormats())
	{
		const QString filter = WorkstationPaths::effectFilterLabel(format);
		if (!filter.isEmpty()) addFilterButton(filter, filter);
	}

	leftSectionLayout->addStretch();
	mainLayout->addLayout(leftSectionLayout);

	m_filterEdit = new QLineEdit(this);
	connect(m_filterEdit, &QLineEdit::textChanged, this, [this](const QString& text) {
		m_model->setNameFilter(text);
		if (m_model->hasActiveFilter()) { m_pluginList->expandAll(); }
		else { m_pluginList->collapseAll(); }
		updateSelection();
	});
	m_filterEdit->setFocus();
	m_filterEdit->setFocusPolicy(Qt::StrongFocus);
	m_filterEdit->setPlaceholderText(tr("Search"));
	m_filterEdit->setAccessibleName(tr("Search effects"));
	m_filterEdit->setClearButtonEnabled(true);
	m_filterEdit->addAction(embed::getIconPixmap("zoom"), QLineEdit::LeadingPosition);

	m_pluginList->setModel(m_model);
	m_pluginList->setEditTriggers(QAbstractItemView::NoEditTriggers);
	m_pluginList->setSelectionBehavior(QAbstractItemView::SelectRows);
	m_pluginList->setSelectionMode(QAbstractItemView::SingleSelection);
	m_pluginList->setSortingEnabled(true);
	m_pluginList->sortByColumn(0, Qt::AscendingOrder);
	m_pluginList->setRootIsDecorated(true);
	m_pluginList->setItemsExpandable(true);
	m_pluginList->setUniformRowHeights(true);
	m_pluginList->setAllColumnsShowFocus(true);
	m_pluginList->setAccessibleName(tr("Available effects"));
	configureHeaderResizeModes();

	// Scroll Area
	m_scrollArea->setWidgetResizable(true);
	auto* scrollAreaWidgetContents = new QWidget(m_scrollArea);
	scrollAreaWidgetContents->setObjectName("scrollAreaWidgetContents");
	m_scrollArea->setWidget(scrollAreaWidgetContents);
	m_scrollArea->setMaximumHeight(180);

	// Bottom bar: Rescan + Diagnostics on left, OK/Cancel on right
	auto* bottomRow = new QHBoxLayout();
	auto* rescanBtn = new QPushButton(tr("Rescan"), this);
	rescanBtn->setToolTip(tr("Rescan all plugin search paths"));
	rescanBtn->setAccessibleName(tr("Rescan plugins"));
	connect(rescanBtn, &QPushButton::clicked, this, [] { PluginCatalog::instance().rescan(); });

	const auto updateDiagButton = [this]
	{
		const int count = PluginCatalog::instance().diagnosticCount();
		m_diagButton->setText(count > 0 ? tr("Diagnostics (%1)").arg(count) : tr("Catalog..."));
	};
	m_diagButton = new QPushButton(this);
	m_diagButton->setToolTip(tr("Inspect plugin catalog and failed/unavailable plugin diagnostics"));
	m_diagButton->setAccessibleName(tr("Plugin catalog and diagnostics"));
	updateDiagButton();
	connect(m_diagButton, &QPushButton::clicked, this, [this] { PluginBrowser::showDiagnosticsDialog(this); });

	m_buttonBox = new QDialogButtonBox(Qt::Horizontal, this);
	m_buttonBox->setStandardButtons(QDialogButtonBox::Cancel | QDialogButtonBox::Ok);
	connect(m_buttonBox, &QDialogButtonBox::accepted, this, &EffectSelectDialog::acceptSelection);
	connect(m_buttonBox, &QDialogButtonBox::rejected, this, &EffectSelectDialog::reject);

	bottomRow->addWidget(rescanBtn);
	bottomRow->addWidget(m_diagButton);
	bottomRow->addStretch(1);
	bottomRow->addWidget(m_buttonBox);

	auto* rightSectionLayout = new QVBoxLayout();
	rightSectionLayout->addWidget(m_filterEdit);
	rightSectionLayout->addWidget(m_pluginList);
	rightSectionLayout->addWidget(m_scrollArea);
	rightSectionLayout->addLayout(bottomRow);
	mainLayout->addLayout(rightSectionLayout);

	connect(m_pluginList->selectionModel(), &QItemSelectionModel::currentRowChanged,
			this, &EffectSelectDialog::rowChanged);

	connect(m_pluginList, &QTreeView::doubleClicked, this, [this](const QModelIndex& index)
	{
		QStandardItem* item = m_sourceModel.itemFromIndex(m_model->mapToSource(index));
		if (item != nullptr && item->data(Qt::UserRole).isValid()) { acceptSelection(); }
	});

	connect(&PluginCatalog::instance(), &PluginCatalog::catalogUpdated, this,
		[this, updateDiagButton]
	{
		populateEffects();
		configureHeaderResizeModes();
		if (m_model->hasActiveFilter()) { m_pluginList->expandAll(); }
		updateDiagButton();
		updateSelection();
	});

	setModal(true);

	updateSelection();
}

void EffectSelectDialog::configureHeaderResizeModes()
{
	if (m_pluginList == nullptr || m_pluginList->header()->count() < 2) { return; }
	m_pluginList->header()->setSectionResizeMode(0, QHeaderView::Stretch);
	m_pluginList->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
}

void EffectSelectDialog::populateEffects()
{
	m_effectKeys.clear();
	m_sourceModel.clear();
	m_sourceModel.setColumnCount(2);
	m_sourceModel.setHorizontalHeaderItem(0, new QStandardItem(tr("Name")));
	m_sourceModel.setHorizontalHeaderItem(1, new QStandardItem(tr("Type")));

	const QHash<QString, QString> vendors = plugin_tree::catalogVendorLookup();
	const QString nativeLabel = PluginCatalog::formatLabel(PluginFormat::Native);
	QVector<EffectKey> candidateKeys;
	QVector<PluginGroupEntry> entries;
	for (const auto desc : getPluginFactory()->descriptors(Plugin::Type::Effect))
	{
		const auto plugins = plugin_tree::collectDescriptorPlugins(
			desc, vendors, nativeLabel);
		candidateKeys += plugins.keys;
		entries += plugins.entries;
	}

	const auto appendRow = [this](QStandardItem* parent, QStandardItem* nameItem,
		QStandardItem* typeItem)
	{
		if (parent != nullptr) { parent->appendRow({nameItem, typeItem}); }
		else { m_sourceModel.appendRow({nameItem, typeItem}); }
	};
	const auto makeItem = [](const QString& text)
	{
		auto* item = new QStandardItem(text);
		item->setEditable(false);
		return item;
	};

	// The effect chooser spans formats so the same effect exposed as both
	// LV2 and LADSPA (for example) can be grouped together even when
	// format authors report different vendor strings.
	const QVector<PluginTreeNode> tree = buildPluginGroupTree(entries, true);
	plugin_tree::renderTree(tree, static_cast<QStandardItem*>(nullptr),
		[&](QStandardItem* parent, const PluginTreeNode& node)
		{
			const EffectKey& key = candidateKeys[node.entryIndex];
			const int keyIndex = static_cast<int>(m_effectKeys.size());
			m_effectKeys.append(key);
			auto* nameItem = makeItem(key.displayName());
			nameItem->setData(keyIndex, Qt::UserRole);
			auto* typeItem = makeItem(key.desc->subPluginFeatures
				? QString::fromUtf8(key.desc->displayName) : nativeLabel);
			appendRow(parent, nameItem, typeItem);
		},
		[&](QStandardItem* parent, const PluginTreeNode& node)
		{
			auto* nameItem = makeItem(node.label);
			nameItem->setFlags(nameItem->flags() & ~Qt::ItemIsSelectable);
			nameItem->setToolTip(node.toolTip);
			auto* typeItem = makeItem(node.formats.join(QStringLiteral(", ")));
			typeItem->setFlags(typeItem->flags() & ~Qt::ItemIsSelectable);
			appendRow(parent, nameItem, typeItem);
			return nameItem;
		});
}

Effect* EffectSelectDialog::instantiateSelectedPlugin(EffectChain* parent)
{
	if (!m_currentSelection.name.isEmpty() && m_currentSelection.desc)
	{
		if (Effect* result = Effect::instantiate(
			m_currentSelection.desc->name, parent, &m_currentSelection))
			return result;
	}
	return new DummyEffect(parent, QDomElement());
}

void EffectSelectDialog::acceptSelection()
{
	if (m_currentSelection.isValid()) { accept(); }
}

void EffectSelectDialog::rowChanged(const QModelIndex& idx, const QModelIndex&)
{
	delete m_descriptionWidget;
	m_descriptionWidget = nullptr;

	const QModelIndex sourceIndex = m_model->mapToSource(idx);
	QStandardItem* item = sourceIndex.isValid()
		? m_sourceModel.itemFromIndex(sourceIndex) : nullptr;
	const int keyIndex = (item != nullptr && item->data(Qt::UserRole).isValid())
		? item->data(Qt::UserRole).toInt() : -1;
	m_currentSelection = (keyIndex >= 0
		&& keyIndex < static_cast<int>(m_effectKeys.size()))
		? m_effectKeys[keyIndex] : EffectKey();
	if (m_buttonBox != nullptr)
	{
		if (auto* okBtn = m_buttonBox->button(QDialogButtonBox::Ok))
		{
			okBtn->setEnabled(m_currentSelection.isValid());
		}
	}
	if (!m_currentSelection.desc) { return; }

	m_descriptionWidget = new QWidget;
	auto hbox = new QHBoxLayout(m_descriptionWidget);
	hbox->setAlignment(Qt::AlignTop);
	Plugin::Descriptor const& descriptor = *(m_currentSelection.desc);

	if (const PixmapLoader* pixLoa = m_currentSelection.logo())
	{
		auto* logoLabel = new QLabel(m_descriptionWidget);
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
			if (w->parent() != subWidget) continue;
			subLayout->addWidget(w);
			subLayout->setAlignment(w, QFlags<Qt::AlignmentFlag>(
				Qt::AlignTop | Qt::AlignLeft));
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
		auto* label = new QLabel(labelText, m_descriptionWidget);
		label->setWordWrap(true);
		textWidgetLayout->addWidget(label);
	}

	m_scrollArea->setWidget(m_descriptionWidget);
	m_descriptionWidget->show();
}

void EffectSelectDialog::updateSelection()
{
	auto* selection = m_pluginList->selectionModel();
	if (!selection->selection().isEmpty() && selection->currentIndex().isValid())
		return;

	const auto findFirstSelectable = [&](auto&& self,
		const QModelIndex& parent) -> QModelIndex
	{
		for (int row = 0; row < m_model->rowCount(parent); ++row)
		{
			const QModelIndex index = m_model->index(row, 0, parent);
			const QModelIndex child = self(self, index);
			if (child.isValid()) return child;
			if (m_model->flags(index) & Qt::ItemIsSelectable) return index;
		}
		return {};
	};

	const QModelIndex first = findFirstSelectable(findFirstSelectable, QModelIndex());
	if (!first.isValid())
	{
		selection->clearSelection();
		rowChanged(QModelIndex(), QModelIndex());
		return;
	}
	for (QModelIndex parent = first.parent(); parent.isValid(); parent = parent.parent())
		m_pluginList->expand(parent);

	const bool changed = selection->currentIndex() != first;
	selection->setCurrentIndex(first,
		QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
	m_pluginList->scrollTo(first);
	if (!changed) { rowChanged(first, QModelIndex()); }
}

} // namespace mxm::gui
