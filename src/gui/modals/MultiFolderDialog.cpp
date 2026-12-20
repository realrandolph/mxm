/*
 * MultiFolderDialog.cpp - multi-select folder picker dialog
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

#include "MultiFolderDialog.h"

#include <QAbstractItemView>
#include <QCheckBox>
#include <QDialogButtonBox>
#include <QDir>
#include <QFileInfo>
#include <QFileSystemModel>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QToolButton>
#include <QTreeView>
#include <QVBoxLayout>

#include "UiTheme.h"
#include "WorkstationPaths.h"

namespace mxm::gui
{

namespace
{

QString resolveExistingDirectory(const QString& path, const QString& fallback)
{
	QString candidate = WorkstationPaths::normalizePath(path);
	if (candidate.isEmpty())
	{
		candidate = fallback.isEmpty() ? QDir::homePath() : fallback;
	}
	const QFileInfo info(candidate);
	if (!info.exists() || !info.isDir())
	{
		const QString fallbackClean = fallback.isEmpty()
			? QDir::cleanPath(QDir(QDir::homePath()).absolutePath())
			: fallback;
		return fallbackClean;
	}
	return candidate;
}

QString parentDirectory(const QString& path)
{
	QDir dir(path);
	return dir.cdUp() ? dir.absolutePath() : QString();
}

} // namespace

MultiFolderDialog::MultiFolderDialog(QWidget* parent, const QString& caption,
	const QString& directory) :
	QDialog(parent)
{
	setWindowTitle(caption.isEmpty() ? tr("Add Folders") : caption);
	resize(640, 480);

	auto* layout = new QVBoxLayout(this);

	auto* instructions = new QLabel(
		tr("Select one or more folders. Use Ctrl or Shift to select multiple folders."),
		this);
	instructions->setWordWrap(true);
	layout->addWidget(instructions);

	auto* navigationRow = new QHBoxLayout();
	m_upButton = new QToolButton(this);
	m_upButton->setText(tr("Up"));
	m_upButton->setToolTip(tr("Go to the parent folder"));
	m_upButton->setAccessibleName(tr("Parent folder"));
	navigationRow->addWidget(m_upButton);

	m_pathEdit = new QLineEdit(this);
	m_pathEdit->setAccessibleName(tr("Current folder path"));
	m_pathEdit->setPlaceholderText(tr("Folder path"));
	navigationRow->addWidget(m_pathEdit, 1);

	auto* selectAllButton = new QPushButton(tr("Select All"), this);
	selectAllButton->setToolTip(tr("Select all subfolders shown in the current folder"));
	selectAllButton->setAccessibleName(tr("Select all subfolders"));
	navigationRow->addWidget(selectAllButton);
	layout->addLayout(navigationRow);

	m_model = new QFileSystemModel(this);
	m_model->setFilter(QDir::AllDirs | QDir::NoDotAndDotDot);
	m_model->setReadOnly(true);
	m_model->setRootPath(QDir::rootPath());

	m_tree = new QTreeView(this);
	m_tree->setModel(m_model);
	m_tree->setHeaderHidden(true);
	for (int column = 1; column < m_model->columnCount(); ++column)
	{
		m_tree->hideColumn(column);
	}
	m_tree->setSelectionMode(QAbstractItemView::ExtendedSelection);
	m_tree->setSelectionBehavior(QAbstractItemView::SelectRows);
	m_tree->setEditTriggers(QAbstractItemView::NoEditTriggers);
	m_tree->setRootIsDecorated(true);
	m_tree->setUniformRowHeights(true);
	m_tree->setExpandsOnDoubleClick(false);
	m_tree->setSortingEnabled(true);
	m_tree->sortByColumn(0, Qt::AscendingOrder);
	m_tree->header()->setSectionResizeMode(0, QHeaderView::Stretch);
	m_tree->setAccessibleName(tr("Folders in current directory"));
	layout->addWidget(m_tree, 1);

	m_includeCurrent = new QCheckBox(tr("Also add the currently open folder"), this);
	m_includeCurrent->setToolTip(tr("Include the folder shown in the path bar in addition to selected subfolders"));
	m_includeCurrent->setAccessibleName(tr("Include currently open folder"));
	layout->addWidget(m_includeCurrent);

	m_selectionLabel = new QLabel(this);
	m_selectionLabel->setFont(theme::tabularMonoFont(theme::FontSizeCaption));
	layout->addWidget(m_selectionLabel);

	m_buttons = new QDialogButtonBox(
		QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
	if (auto* okButton = m_buttons->button(QDialogButtonBox::Ok))
	{
		okButton->setText(tr("Add"));
	}
	layout->addWidget(m_buttons);

	connect(m_upButton, &QToolButton::clicked, this, &MultiFolderDialog::goUp);
	connect(m_pathEdit, &QLineEdit::returnPressed, this, [this]
	{
		setCurrentDirectory(m_pathEdit->text());
	});
	connect(m_tree, &QTreeView::doubleClicked, this, [this](const QModelIndex& index)
	{
		if (index.isValid() && m_model->isDir(index))
		{
			setCurrentDirectory(m_model->filePath(index));
		}
	});
	connect(selectAllButton, &QPushButton::clicked, this, [this]
	{
		const QModelIndex root = m_tree->rootIndex();
		const int rows = m_model->rowCount(root);
		if (!root.isValid() || rows <= 0)
		{
			return;
		}
		const QItemSelection range(
			m_model->index(0, 0, root),
			m_model->index(rows - 1, 0, root));
		m_tree->selectionModel()->select(range,
			QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
	});
	connect(m_tree->selectionModel(), &QItemSelectionModel::selectionChanged,
		this, [this] { updateAcceptState(); });
	connect(m_includeCurrent, &QCheckBox::toggled,
		this, [this] { updateAcceptState(); });
	connect(m_buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
	connect(m_buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);

	setCurrentDirectory(directory);
}

QStringList MultiFolderDialog::getDirectories(QWidget* parent,
	const QString& caption, const QString& directory)
{
	MultiFolderDialog dialog(parent, caption, directory);
	if (dialog.exec() != QDialog::Accepted)
	{
		return {};
	}
	return dialog.selectedDirectories();
}

void MultiFolderDialog::setCurrentDirectory(const QString& path)
{
	m_currentDirectory = resolveExistingDirectory(path, m_currentDirectory);
	m_pathEdit->setText(QDir::toNativeSeparators(m_currentDirectory));
	const QModelIndex rootIndex = m_model->index(m_currentDirectory);
	m_tree->setRootIndex(rootIndex);
	m_tree->clearSelection();
	m_includeCurrent->setChecked(false);
	m_upButton->setEnabled(!parentDirectory(m_currentDirectory).isEmpty());
	updateAcceptState();
}

void MultiFolderDialog::goUp()
{
	const QString parent = parentDirectory(m_currentDirectory);
	if (!parent.isEmpty()) { setCurrentDirectory(parent); }
}

QStringList MultiFolderDialog::selectedDirectories() const
{
	QStringList selectedPaths;
	const QModelIndexList selected = m_tree->selectionModel()->selectedRows(0);
	for (const QModelIndex& index : selected)
	{
		if (!index.isValid() || !m_model->isDir(index)) { continue; }
		const QString path = QDir::cleanPath(m_model->filePath(index));
		if (!path.isEmpty()) { selectedPaths.append(path); }
	}
	selectedPaths.sort(Qt::CaseInsensitive);
	selectedPaths.removeDuplicates();

	QStringList result;
	if (m_includeCurrent->isChecked())
	{
		result.append(QDir::cleanPath(m_currentDirectory));
	}
	result.append(selectedPaths);
	result.removeDuplicates();
	return result;
}

void MultiFolderDialog::updateAcceptState()
{
	const int selectedCount = m_tree->selectionModel()->selectedRows(0).size()
		+ (m_includeCurrent->isChecked() ? 1 : 0);
	if (auto* okButton = m_buttons->button(QDialogButtonBox::Ok))
	{
		okButton->setEnabled(selectedCount > 0);
	}
	m_selectionLabel->setText(selectedCount > 0
		? tr("%n folder(s) selected", nullptr, selectedCount)
		: tr("No folders selected"));
}

} // namespace mxm::gui
