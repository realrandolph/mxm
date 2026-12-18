/*
 * MultiFolderDialog.h - multi-select folder picker dialog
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
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public
 * License along with this program (see COPYING); if not, write to the
 * Free Software Foundation, Inc., 51 Franklin Street, Fifth Floor,
 * Boston, MA 02110-1301 USA.
 */

#ifndef MXM_GUI_MULTI_FOLDER_DIALOG_H
#define MXM_GUI_MULTI_FOLDER_DIALOG_H

#include <QDialog>
#include <QStringList>

#include "mxm_export.h"

class QCheckBox;
class QDialogButtonBox;
class QFileSystemModel;
class QLabel;
class QLineEdit;
class QToolButton;
class QTreeView;

namespace mxm::gui
{

//! Folder picker supporting ExtentendedSelection so multiple directories can
//! be added to a library/plugin index in one action.
class MXM_EXPORT MultiFolderDialog : public QDialog
{
	Q_OBJECT
public:
	explicit MultiFolderDialog(QWidget* parent, const QString& caption,
		const QString& directory);
	~MultiFolderDialog() override = default;

	static QStringList getDirectories(QWidget* parent, const QString& caption,
		const QString& directory);

	QStringList selectedDirectories() const;
	QString currentDirectory() const { return m_currentDirectory; }

private:
	void setCurrentDirectory(const QString& path);
	void goUp();
	void updateAcceptState();

	QFileSystemModel* m_model = nullptr;
	QTreeView* m_tree = nullptr;
	QLineEdit* m_pathEdit = nullptr;
	QToolButton* m_upButton = nullptr;
	QCheckBox* m_includeCurrent = nullptr;
	QLabel* m_selectionLabel = nullptr;
	QDialogButtonBox* m_buttons = nullptr;
	QString m_currentDirectory;
};

} // namespace mxm::gui

#endif // MXM_GUI_MULTI_FOLDER_DIALOG_H
