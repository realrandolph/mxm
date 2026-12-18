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
#include <QPair>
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

	QVector<QPair<QString, QString>> filters;
	filters.append({ tr("All"), QString() });
	for (PluginFormat format : WorkstationPaths::pluginFormats())
	{
		const QString filter = WorkstationPaths::effectFilterLabel(format);
		if (!filter.isEmpty()) { filters.append({ filter, filter }); }
	}

	for (const auto& filter : filters)
	{
		QPushButton* button = new QPushButton(filter.first, this);
		button->setFixedSize(56, 44);
		button->setFocusPolicy(Qt::NoFocus);
		button->setAccessibleName(tr("Filter effects by %1").arg(filter.first));
		leftSectionLayout->addWidget(button);

		connect(button, &QPushButton::clicked, this, [this, searchString = filter.second] {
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
		if (!entry.id.isEmpty() && !entry.vendor.isEmpty()) { vendorById.insert(entry.id, entry.vendor); }
	}

	m_sourceModel.setColumnCount(2);
	m_sourceModel.setHorizontalHeaderItem(0, new QStandardItem(tr("Name")));
	m_sourceModel.setHorizontalHeaderItem(1, new QStandardItem(tr("Type")));

	const QString nativeLabel = PluginCatalog::formatLabel(PluginFormat::Native);
	QVector<EffectKey> candidateKeys;
	QVector<PluginGroupEntry> entries;
	for (const auto desc : getPluginFactory()->descriptors(Plugin::Type::Effect))
	{
		if (!desc->subPluginFeatures)
		{
			const EffectKey key(desc, desc->name);
			candidateKeys.push_back(key);
			entries.push_back({key.displayName(), nativeLabel, nativeLabel});
			continue;
		}

		const QString format = QString::fromUtf8(desc->displayName);
		EffectKeyList keys;
		desc->subPluginFeatures->listSubPluginKeys(desc, keys);
		for (const EffectKey& key : keys)
		{
			candidateKeys.push_back(key);
			entries.push_back({key.displayName(), format,
				vendorById.value(catalogLookupIdForSubPlugin(desc, key))});
		}
	}

	const auto appendPluginRow = [this, &candidateKeys, &nativeLabel](QStandardItem* parent,
		const PluginTreeNode& node)
	{
		const EffectKey& key = candidateKeys[node.entryIndex];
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
			type = nativeLabel;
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

	// The effect chooser spans formats so the same effect exposed as both
	// LV2 and LADSPA (for example) can be grouped together even when
	// format authors report different vendor strings.
	const QVector<PluginTreeNode> tree = buildPluginGroupTree(entries, true);

	const auto renderNodes = [&](auto&& self, QStandardItem* parent,
		const QVector<PluginTreeNode>& nodes) -> void
	{
		for (const PluginTreeNode& node : nodes)
		{
			if (node.kind == PluginTreeNode::Kind::Item)
			{
				appendPluginRow(parent, node);
				continue;
			}
			auto* nameItem = new QStandardItem(node.label);
			nameItem->setEditable(false);
			nameItem->setFlags(nameItem->flags() & ~Qt::ItemIsSelectable);
			nameItem->setToolTip(node.toolTip);

			auto* typeItem = new QStandardItem(
				node.formats.join(QStringLiteral(", ")));
			typeItem->setEditable(false);
			typeItem->setFlags(typeItem->flags() & ~Qt::ItemIsSelectable);

			if (parent != nullptr)
			{
				parent->appendRow({nameItem, typeItem});
			}
			else
			{
				m_sourceModel.appendRow({nameItem, typeItem});
			}
			self(self, nameItem, node.children);
		}
	};
	renderNodes(renderNodes, nullptr, tree);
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
