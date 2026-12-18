/*
 * EffectSelectDialog.h - dialog to choose effect plugin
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

#ifndef MXM_GUI_EFFECT_SELECT_DIALOG_H
#define MXM_GUI_EFFECT_SELECT_DIALOG_H

#include "Effect.h"

#include <QDialog>
#include <QRegularExpression>
#include <QSortFilterProxyModel>
#include <QStandardItemModel>

class QPushButton;
class QScrollArea;
class QTreeView;
class QLineEdit;

namespace mxm::gui
{

class DualColumnFilterProxyModel : public QSortFilterProxyModel
{
	Q_OBJECT
public:
	DualColumnFilterProxyModel(QObject* parent = nullptr) : QSortFilterProxyModel(parent)
	{
		setDynamicSortFilter(true);
	}

	void setEffectTypeFilter(const QString& filter)
	{
		m_effectTypeFilter = filter;
		invalidateFilter();
	}

protected:
	bool filterAcceptsRow(int source_row, const QModelIndex& source_parent) const override
	{
		auto* itemModel = qobject_cast<QStandardItemModel*>(sourceModel());
		if (sourceModel() == nullptr)
		{
			return false;
		}

		const QModelIndex nameIndex = sourceModel()->index(source_row, 0, source_parent);
		const QModelIndex typeIndex = sourceModel()->index(source_row, 1, source_parent);
		QStandardItem* item = itemModel ? itemModel->itemFromIndex(nameIndex) : nullptr;

		// Family rows are accepted when any descendant matches all filters.
		if (item != nullptr && item->hasChildren())
		{
			for (int row = 0; row < item->rowCount(); ++row)
			{
				if (filterAcceptsRow(row, nameIndex))
				{
					return true;
				}
			}
			return false;
		}

		const QString name = sourceModel()->data(nameIndex, Qt::DisplayRole).toString();
		const QString type = sourceModel()->data(typeIndex, Qt::DisplayRole).toString();

		const QRegularExpression nameExpression = filterRegularExpression();
		bool nameFilterPassed = nameExpression.pattern().isEmpty()
			|| nameExpression.match(name).hasMatch();
		for (QModelIndex ancestor = source_parent;
			!nameFilterPassed && ancestor.isValid(); ancestor = ancestor.parent())
		{
			const QString ancestorName = sourceModel()->data(
				ancestor, Qt::DisplayRole).toString();
			nameFilterPassed = nameExpression.match(ancestorName).hasMatch();
		}

		const bool typeFilterPassed = m_effectTypeFilter.isEmpty()
			|| QString::compare(type, m_effectTypeFilter, Qt::CaseInsensitive) == 0;

		return nameFilterPassed && typeFilterPassed;
	}

private:
	QString m_effectTypeFilter;
};


class EffectSelectDialog : public QDialog
{
	Q_OBJECT
public:
	EffectSelectDialog(QWidget* parent);

	Effect* instantiateSelectedPlugin(EffectChain* parent);

protected slots:
	void acceptSelection();
	void rowChanged(const QModelIndex&, const QModelIndex&);
	void updateSelection();

private:
	void populateEffects();

	EffectKeyList m_effectKeys;
	EffectKey m_currentSelection;

	QStandardItemModel m_sourceModel;
	DualColumnFilterProxyModel m_model;
	QWidget* m_descriptionWidget;
	QTreeView* m_pluginList;
	QScrollArea* m_scrollArea;
	QLineEdit* m_filterEdit;
	QPushButton* m_diagButton = nullptr;
};

} // namespace mxm::gui

#endif
