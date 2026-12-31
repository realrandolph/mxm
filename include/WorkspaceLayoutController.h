/*
 * WorkspaceLayoutController.h - authoritative GUI workspace layout controller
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
 *
 */

#ifndef MXM_GUI_WORKSPACE_LAYOUT_CONTROLLER_H
#define MXM_GUI_WORKSPACE_LAYOUT_CONTROLLER_H

#include <optional>

#include <QObject>
#include <QString>
#include <QVector>

#include "ProjectSessionTypes.h"
#include "WorkspaceLayout.h"

namespace mxm::gui
{

class MainWindow;
class SubWindow;

//! Single authoritative controller for capturing, restoring, persisting, and
//! intelligently tiling workspace subwindows. Replaces legacy auto-tiling and
//! competing per-widget geometry restoration hooks.
class WorkspaceLayoutController final : public QObject
{
	Q_OBJECT
public:
	explicit WorkspaceLayoutController(MainWindow* mainWindow);
	~WorkspaceLayoutController() override;

	//! Captures the current live arrangement of all participating subwindows.
	WorkspaceLayoutSnapshot captureCurrentLayout() const;

	//! Restores visibility, window state, stacking order, and viewport-adapted
	//! geometry from snapshot without altering presets or musical dirty state.
	void applySnapshot(const WorkspaceLayoutSnapshot& snapshot);

	//! Restores the appropriate layout after a project transition finishes:
	//! - New / Template: global preset.
	//! - Opened project: current project state -> project preset -> global preset.
	//! Defers once if the workspace viewport is not yet valid/visible.
	void restoreLayoutForLoadedProject(ProjectSourceKind sourceKind);

	//! Applies any deferred startup/load snapshot once the viewport is valid.
	void applyPendingLayoutIfReady();

	//! Returns true when the active Song carries an explicit project preset.
	bool hasProjectLayoutPreset() const;

public slots:
	//! Restores the explicit project preset if present, otherwise the global preset.
	void restorePreferredPreset();

	//! Intelligently tiles all currently open participating windows without
	//! altering either preset or changing which windows are open.
	void tileOpenWindows();

	//! Captures the current arrangement as the workstation global preset.
	void saveAsGlobalLayout();

	//! Captures the current arrangement as the active project's optional preset.
	void saveAsProjectLayout();

	//! Explicitly applies the global preset regardless of any project preset.
	void applyGlobalLayout();

	//! Explicitly applies the active project's preset (no-op if none exists).
	void applyProjectLayout();

	//! Clears the active project's optional preset without altering live windows.
	void removeProjectLayout();

signals:
	void layoutStateChanged();
	void feedbackMessage(const QString& message, int timeoutMs);

private:
	struct WindowBinding
	{
		QString id;
		SubWindow* window = nullptr;
	};

	QVector<WindowBinding> collectWindows() const;
	QSize usableViewportSize() const;
	bool isViewportReady() const;
	void applySnapshotNow(const WorkspaceLayoutSnapshot& snapshot);

	MainWindow* m_mainWindow = nullptr;
	std::optional<WorkspaceLayoutSnapshot> m_pendingSnapshot;
	bool m_applyingLayout = false;
};

} // namespace mxm::gui

#endif // MXM_GUI_WORKSPACE_LAYOUT_CONTROLLER_H
