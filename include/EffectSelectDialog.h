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
#include <QStandardItemModel>

class QDialogButtonBox;
class QLineEdit;
class QPushButton;
class QScrollArea;
class QTreeView;

namespace mxm::gui
{

class DualColumnFilterProxyModel;

class EffectSelectDialog : public QDialog
{
	Q_OBJECT
public:
	explicit EffectSelectDialog(QWidget* parent);

	Effect* instantiateSelectedPlugin(EffectChain* parent);

protected slots:
	void acceptSelection();
	void rowChanged(const QModelIndex&, const QModelIndex&);
	void updateSelection();

private:
	void populateEffects();
	void configureHeaderResizeModes();

	EffectKeyList m_effectKeys;
	EffectKey m_currentSelection;

	QStandardItemModel m_sourceModel;
	DualColumnFilterProxyModel* m_model = nullptr;
	QWidget* m_descriptionWidget = nullptr;
	QTreeView* m_pluginList = nullptr;
	QScrollArea* m_scrollArea = nullptr;
	QLineEdit* m_filterEdit = nullptr;
	QPushButton* m_diagButton = nullptr;
	QDialogButtonBox* m_buttonBox = nullptr;
};

} // namespace mxm::gui

#endif
