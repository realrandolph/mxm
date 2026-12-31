/*
 * ProjectHistoryDialog.h - producer-friendly Project History and Remixes dialog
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
#include <QPoint>
#include <QString>

#include "ProjectHistoryService.h"

class QComboBox;
class QHideEvent;
class QLabel;
class QPushButton;
class QShowEvent;
class QTableWidget;
class QTreeWidget;
class QWidget;

namespace mxm
{

class ProjectSessionController;
class ProjectWorkingState;
struct ProjectTransitionResult;

namespace gui
{

class ProjectHistoryDialog : public QDialog
{
	Q_OBJECT

public:
	explicit ProjectHistoryDialog(ProjectWorkingState* workingState,
		ProjectHistoryService* historyService = nullptr,
		QWidget* parent = nullptr);

	bool hasChanged() const { return m_hasChanged; }
	void setWorkingState(ProjectWorkingState* workingState);
	void setHistoryService(ProjectHistoryService* historyService);
	void setSessionController(ProjectSessionController* sessionController);
	//! Disconnect from the session and clear raw session pointers before deferred deletion.
	void detachProjectSession();
	bool isAttachedToProject(ProjectWorkingState* workingState,
		ProjectHistoryService* historyService) const;
	void refresh();

signals:
	void historyChanged();
	void visibilityChanged(bool visible);

protected:
	void showEvent(QShowEvent* event) override;
	void hideEvent(QHideEvent* event) override;

private:
	ProjectHistoryService& historyService();
	const ProjectHistoryService& historyService() const;

	void ensureHistoryReady();
	void refreshAll();
	void populateRemixes();
	void populateSaveList();
	void updateButtonStates();
	void showNotice(const QString& message, bool isError = false);
	void markChanged();
	void flushCurrentStateIntoWorkingState();
	bool rejectIfSessionBusy();
	bool isSessionAttachmentCurrent() const;
	bool canHandleSessionResult(const ProjectTransitionResult& result) const;
	void handleSessionProjectReady(const ProjectTransitionResult& result);
	void handleSessionProjectFailed(const ProjectTransitionResult& result);
	void handleSessionProjectCancelled(const ProjectTransitionResult& result);

	void onNewRemixClicked();
	void onRemixComboActivated(int index);
	void onEditMetadataClicked();
	void onCompareWithCurrentClicked();
	void onRestoreSelectedClicked();
	void onCreateRemixFromSelectedClicked();
	void onListContextMenuRequested(const QPoint& pos);

	QString selectedVersionId() const;
	const ProjectVersionEntry* findVersionEntry(const QString& versionId) const;
	QString currentProjectPath() const;

	ProjectWorkingState* m_workingState = nullptr;
	ProjectHistoryService* m_externalHistoryService = nullptr;
	ProjectSessionController* m_sessionController = nullptr;
	ProjectSessionController* m_connectedSessionController = nullptr;
	ProjectHistoryService m_ownedHistoryService;
	std::vector<ProjectVariation> m_remixes;
	std::vector<ProjectVersionEntry> m_versions;
	bool m_hasChanged = false;
	bool m_sessionDetached = false;

	QLabel* m_noticeLabel = nullptr;

	QWidget* m_headerBar = nullptr;
	QComboBox* m_remixCombo = nullptr;
	QPushButton* m_newRemixButton = nullptr;
	QLabel* m_versionBadgeLabel = nullptr;

	QTreeWidget* m_savesList = nullptr;

	QWidget* m_comparePanel = nullptr;
	QLabel* m_compareSummaryLabel = nullptr;
	QTableWidget* m_compareTable = nullptr;

	QPushButton* m_editMetadataButton = nullptr;
	QPushButton* m_compareButton = nullptr;
	QPushButton* m_restoreButton = nullptr;
	QPushButton* m_closeButton = nullptr;
};

} // namespace gui

} // namespace mxm

#endif // MXM_GUI_PROJECT_HISTORY_DIALOG_H
