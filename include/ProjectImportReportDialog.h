/*
 * ProjectImportReportDialog.h - Neo-Machina compatibility report dialog for DAW project import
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

#ifndef MXM_GUI_PROJECT_IMPORT_REPORT_DIALOG_H
#define MXM_GUI_PROJECT_IMPORT_REPORT_DIALOG_H

#include <functional>

#include <QDialog>
#include <QHash>
#include <QString>

#include "ProjectImportTypes.h"

class QLabel;
class QPushButton;
class QTreeWidget;
class QWidget;

namespace mxm::gui
{

//! Modal dialog presenting grouped nonfatal compatibility diagnostics before
//! committing a foreign DAW project import. Allows inline asset relinking,
//! explicit acceptance ("Import Anyway"), or cancellation without modifying
//! the active project.
class ProjectImportReportDialog : public QDialog
{
	Q_OBJECT

public:
	using RelinkCallback = std::function<ImportReport(
		const ImportReport& priorReport,
		const QHash<QString, QString>& relinkedAssets)>;

	explicit ProjectImportReportDialog(const ImportReport& report, QWidget* parent = nullptr);

	void setRelinkCallback(RelinkCallback callback);

	const ImportReport& currentReport() const { return m_report; }
	const QHash<QString, QString>& relinkedAssets() const { return m_relinkedAssets; }

	//! Records a relinked file for @p assetKey, invokes the relink callback if set
	//! (or updates the in-memory report directly when no callback is attached),
	//! and refreshes the summary and grouped tree live.
	bool applyRelink(const QString& assetKey, const QString& filePath);

private:
	void promptRelinkForAsset(const QString& assetKey, const QString& displayName);
	void rebuildView();
	void populateSummary();
	void populateTree();

	ImportReport m_report;
	QHash<QString, QString> m_relinkedAssets;
	RelinkCallback m_relinkCallback;

	QWidget* m_summaryBar = nullptr;
	QLabel* m_statusBadgeLabel = nullptr;
	QLabel* m_sourceInfoLabel = nullptr;
	QLabel* m_countsLabel = nullptr;
	QTreeWidget* m_tree = nullptr;
	QPushButton* m_importButton = nullptr;
	QPushButton* m_cancelButton = nullptr;
};

} // namespace mxm::gui

#endif // MXM_GUI_PROJECT_IMPORT_REPORT_DIALOG_H
