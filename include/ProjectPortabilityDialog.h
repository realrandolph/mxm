/*
 * ProjectPortabilityDialog.h - dialog for inspecting project assets and
 *                              exporting a single-file portable package (.mxmp)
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
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public
 * License along with this program (see COPYING); if not, write to the
 * Free Software Foundation, Inc., 51 Franklin Street, Fifth Floor,
 * Boston, MA 02110-1301 USA.
 */

#ifndef MXM_GUI_PROJECT_PORTABILITY_DIALOG_H
#define MXM_GUI_PROJECT_PORTABILITY_DIALOG_H

#include <QDialog>
#include <QString>

#include "ProjectAssetService.h"

class QCheckBox;
class QLabel;
class QPushButton;
class QTableWidget;
class QWidget;

namespace mxm::gui
{

class ProjectPortabilityDialog : public QDialog
{
	Q_OBJECT

public:
	explicit ProjectPortabilityDialog(QWidget* parent = nullptr);

private:
	void refreshManifest();
	void exportPortablePackage();
	void populateSummary(const AssetManifest& manifest);
	void populateTable(const AssetManifest& manifest);

	static QString formatBytes(qint64 bytes);
	static QString kindDisplayLabel(AssetCategory category);
	static QString statusDisplayLabel(const AssetEntry& entry);

	QWidget* m_summaryBar = nullptr;
	QLabel* m_statusLabel = nullptr;
	QLabel* m_countsLabel = nullptr;
	QTableWidget* m_table = nullptr;
	QCheckBox* m_includeHistoryCheck = nullptr;
	QPushButton* m_refreshButton = nullptr;
	QPushButton* m_exportButton = nullptr;
	QPushButton* m_closeButton = nullptr;
	AssetManifest m_currentManifest;
};

} // namespace mxm::gui

#endif // MXM_GUI_PROJECT_PORTABILITY_DIALOG_H
