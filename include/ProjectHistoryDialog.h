/*
 * ProjectHistoryDialog.h - producer-friendly Project History and Variations dialog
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

#ifndef MXM_GUI_PROJECT_HISTORY_DIALOG_H
#define MXM_GUI_PROJECT_HISTORY_DIALOG_H

#include <vector>

#include <QDialog>
#include <QString>

#include "ProjectHistoryService.h"

class QComboBox;
class QLabel;
class QPushButton;
class QTableWidget;
class QWidget;

namespace mxm
{

class ProjectWorkingState;

namespace gui
{

class ProjectHistoryDialog : public QDialog
{
	Q_OBJECT

public:
	explicit ProjectHistoryDialog(ProjectWorkingState* workingState, QWidget* parent = nullptr);

private:
	void initializeOrOpenHistory();
	void refreshAll();
	void populateVariations();
	void populateVersionTable();
	void updateButtonStates();
	void showStatusBanner(const QString& message, bool isError = false);

	void onEnableHistoryClicked();
	void onSaveVersionClicked();
	void onNewVariationClicked();
	void onSwitchVariationClicked();
	void onCompareWithCurrentClicked();
	void onRestoreSelectedClicked();

	QString selectedVersionId() const;
	QString currentProjectPath() const;
	bool loadRestoredXmlIntoSong(const QByteArray& xmlBytes, const QString& canonicalProjectPath, QString* errorOut);

	ProjectWorkingState* m_workingState = nullptr;
	ProjectHistoryService m_historyService;
	std::vector<ProjectVariation> m_variations;
	std::vector<ProjectVersionEntry> m_versions;

	QWidget* m_bannerWidget = nullptr;
	QLabel* m_statusBadgeLabel = nullptr;
	QLabel* m_statusMessageLabel = nullptr;

	QWidget* m_variationBar = nullptr;
	QComboBox* m_variationCombo = nullptr;
	QPushButton* m_switchVariationButton = nullptr;
	QPushButton* m_newVariationButton = nullptr;
	QLabel* m_variationStateLabel = nullptr;

	QPushButton* m_enableHistoryButton = nullptr;
	QTableWidget* m_versionsTable = nullptr;

	QWidget* m_comparePanel = nullptr;
	QLabel* m_compareSummaryLabel = nullptr;
	QTableWidget* m_compareTable = nullptr;

	QPushButton* m_saveVersionButton = nullptr;
	QPushButton* m_compareButton = nullptr;
	QPushButton* m_restoreButton = nullptr;
	QPushButton* m_closeButton = nullptr;
};

} // namespace gui

} // namespace mxm

#endif // MXM_GUI_PROJECT_HISTORY_DIALOG_H
