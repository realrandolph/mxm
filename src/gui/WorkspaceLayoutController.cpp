/*
 * WorkspaceLayoutController.cpp - authoritative GUI workspace layout controller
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

#include "WorkspaceLayoutController.h"

#include <algorithm>

#include <QMdiArea>
#include <QMdiSubWindow>
#include <QSet>
#include <QStatusBar>

#include "AutomationEditor.h"
#include "ControllerRackView.h"
#include "Engine.h"
#include "GuiApplication.h"
#include "MainWindow.h"
#include "MicrotunerConfig.h"
#include "MixerView.h"
#include "PatternEditor.h"
#include "PianoRoll.h"
#include "ProjectNotes.h"
#include "Song.h"
#include "SongEditor.h"
#include "SubWindow.h"

namespace mxm::gui
{

namespace
{

constexpr int kMinViewportReadyWidth = 320;
constexpr int kMinViewportReadyHeight = 240;

SubWindow* subWindowForWidget(QWidget* widget)
{
	if (!widget) { return nullptr; }
	if (auto* direct = qobject_cast<SubWindow*>(widget))
	{
		return direct;
	}
	return qobject_cast<SubWindow*>(widget->parentWidget());
}

QSize frameOverheadFor(SubWindow* win)
{
	if (!win) { return QSize(0, 0); }
	const int fw = win->frameWidth();
	const int th = win->titleBarHeight();
	return QSize(fw * 2, th + fw);
}

QSize minimumContentSizeFor(SubWindow* win, WorkspaceWindowRole role)
{
	QSize minHint = win ? win->minimumSizeHint() : QSize(160, 100);
	QSize floorSize(160, 100);
	switch (role)
	{
	case WorkspaceWindowRole::SongEditor:       floorSize = QSize(360, 180); break;
	case WorkspaceWindowRole::Mixer:            floorSize = QSize(340, 180); break;
	case WorkspaceWindowRole::PianoRoll:        floorSize = QSize(360, 200); break;
	case WorkspaceWindowRole::PatternEditor:    floorSize = QSize(320, 160); break;
	case WorkspaceWindowRole::AutomationEditor: floorSize = QSize(320, 160); break;
	case WorkspaceWindowRole::ControllerRack:   floorSize = QSize(220, 140); break;
	case WorkspaceWindowRole::ProjectNotes:     floorSize = QSize(220, 140); break;
	case WorkspaceWindowRole::Microtuner:       floorSize = QSize(240, 160); break;
	case WorkspaceWindowRole::Auxiliary:        floorSize = QSize(200, 120); break;
	}
	return QSize(
		std::max(floorSize.width(), minHint.width()),
		std::max(floorSize.height(), minHint.height()));
}

QString auxiliaryIdFor(SubWindow* win, int index)
{
	if (win && !win->objectName().isEmpty())
	{
		return QStringLiteral("aux:%1").arg(win->objectName());
	}
	if (win && win->widget() && !win->widget()->objectName().isEmpty())
	{
		return QStringLiteral("aux:%1").arg(win->widget()->objectName());
	}
	return QStringLiteral("aux:%1").arg(index);
}

} // namespace

WorkspaceLayoutController::WorkspaceLayoutController(MainWindow* mainWindow)
	: QObject(mainWindow)
	, m_mainWindow(mainWindow)
{
	if (Song* song = Engine::getSong())
	{
		song->setLiveLayoutCaptureProvider([this]() {
			return captureCurrentLayout();
		});
		connect(song, &Song::projectLayoutPresetChanged,
			this, &WorkspaceLayoutController::layoutStateChanged);
	}
}

WorkspaceLayoutController::~WorkspaceLayoutController()
{
	if (Song* song = Engine::getSong())
	{
		song->setLiveLayoutCaptureProvider(nullptr);
	}
}

QVector<WorkspaceLayoutController::WindowBinding> WorkspaceLayoutController::collectWindows() const
{
	QVector<WindowBinding> bindings;
	auto* gui = getGUI();
	if (!gui || !m_mainWindow) { return bindings; }

	QSet<SubWindow*> seen;
	auto addKnown = [&bindings, &seen](const QString& id, QWidget* widget) {
		SubWindow* win = subWindowForWidget(widget);
		if (!win || seen.contains(win)) { return; }
		seen.insert(win);
		bindings.append({id, win});
	};

	addKnown(QStringLiteral("songeditor"), gui->songEditor());
	addKnown(QStringLiteral("mixer"), gui->mixerView());
	addKnown(QStringLiteral("pianoroll"), gui->pianoRoll());
	addKnown(QStringLiteral("patterneditor"), gui->patternEditor());
	addKnown(QStringLiteral("automationeditor"), gui->automationEditor());
	addKnown(QStringLiteral("controllerrack"), gui->getControllerRackView());
	addKnown(QStringLiteral("projectnotes"), gui->getProjectNotes());
	addKnown(QStringLiteral("microtuner"), gui->getMicrotunerConfig());

	if (QMdiArea* area = m_mainWindow->workspace())
	{
		int auxIndex = 0;
		for (QMdiSubWindow* mdi : area->subWindowList(QMdiArea::CreationOrder))
		{
			auto* win = qobject_cast<SubWindow*>(mdi);
			if (!win || seen.contains(win)) { continue; }
			seen.insert(win);
			bindings.append({auxiliaryIdFor(win, auxIndex++), win});
		}
	}

	return bindings;
}

QSize WorkspaceLayoutController::usableViewportSize() const
{
	if (!m_mainWindow || !m_mainWindow->workspace() || !m_mainWindow->workspace()->viewport())
	{
		return {};
	}
	return m_mainWindow->workspace()->viewport()->size();
}

bool WorkspaceLayoutController::isViewportReady() const
{
	const QSize vp = usableViewportSize();
	return vp.width() >= kMinViewportReadyWidth && vp.height() >= kMinViewportReadyHeight;
}

bool WorkspaceLayoutController::hasProjectLayoutPreset() const
{
	const Song* song = Engine::getSong();
	return song && song->hasProjectLayoutPreset();
}

WorkspaceLayoutSnapshot WorkspaceLayoutController::captureCurrentLayout() const
{
	WorkspaceLayoutSnapshot snapshot;
	snapshot.schemaVersion = WorkspaceLayoutSnapshot::kCurrentSchemaVersion;

	const QSize vp = usableViewportSize();
	const QSize effectiveVp = (vp.width() >= 100 && vp.height() >= 100)
		? vp
		: QSize(1280, 760);

	const auto bindings = collectWindows();
	QMdiArea* area = m_mainWindow ? m_mainWindow->workspace() : nullptr;
	QWidget* viewport = (area && area->viewport()) ? area->viewport() : nullptr;
	const QPoint viewportOrigin = viewport ? viewport->mapToGlobal(QPoint(0, 0)) : QPoint(0, 0);

	// Build stacking order map from MDI area.
	QHash<SubWindow*, int> zMap;
	if (area)
	{
		int z = 0;
		for (QMdiSubWindow* mdi : area->subWindowList(QMdiArea::StackingOrder))
		{
			if (auto* win = qobject_cast<SubWindow*>(mdi))
			{
				zMap.insert(win, z++);
			}
		}
	}

	QMdiSubWindow* activeSub = area ? area->activeSubWindow() : nullptr;

	for (const auto& binding : bindings)
	{
		SubWindow* win = binding.window;
		if (!win) { continue; }

		WorkspaceWindowEntry entry;
		entry.id = binding.id;
		entry.detached = win->isDetached();
		entry.zOrder = zMap.value(win, 0);

		QRect normalGeom;
		if (entry.detached && win->widget())
		{
			QWidget* top = win->widget();
			const Qt::WindowStates state = top->windowState();
			// Use explicit visibility so hiding the main window during shutdown
			// does not turn every closed window into a hidden window.
			entry.visible = !top->isHidden();
			entry.maximized = state.testFlag(Qt::WindowMaximized);
			entry.minimized = state.testFlag(Qt::WindowMinimized);
			normalGeom = top->normalGeometry();
			if (!normalGeom.isValid()) { normalGeom = top->geometry(); }
			normalGeom = WorkspaceLayoutSnapshot::globalRectToViewport(normalGeom, viewportOrigin);
		}
		else
		{
			entry.visible = !win->isHidden();
			entry.maximized = win->isMaximized();
			entry.minimized = win->isMinimized();
			normalGeom = win->getTrueNormalGeometry();
		}

		WorkspaceLayoutSnapshot::setRelativeGeometry(entry, normalGeom, effectiveVp);
		snapshot.windows.append(entry);

		const bool detachedActive = entry.detached && win->widget() && win->widget()->isActiveWindow();
		if (entry.visible && ((activeSub && activeSub == win) || detachedActive))
		{
			snapshot.activeWindowId = entry.id;
		}
	}

	return snapshot;
}

void WorkspaceLayoutController::applySnapshot(const WorkspaceLayoutSnapshot& snapshot)
{
	if (!snapshot.isValid()) { return; }

	if (!isViewportReady())
	{
		m_pendingSnapshot = snapshot;
		return;
	}

	m_pendingSnapshot.reset();
	applySnapshotNow(snapshot);
}

void WorkspaceLayoutController::applySnapshotNow(const WorkspaceLayoutSnapshot& snapshot)
{
	if (m_applyingLayout || !m_mainWindow || !m_mainWindow->workspace())
	{
		return;
	}

	const QSize vp = usableViewportSize();
	if (vp.width() < kMinViewportReadyWidth || vp.height() < kMinViewportReadyHeight)
	{
		m_pendingSnapshot = snapshot;
		return;
	}

	m_applyingLayout = true;

	QMdiArea* area = m_mainWindow->workspace();
	QWidget* viewport = area->viewport();
	const QPoint viewportOrigin = viewport ? viewport->mapToGlobal(QPoint(0, 0)) : QPoint(0, 0);

	const auto bindings = collectWindows();
	QHash<QString, SubWindow*> byId;
	QSet<QString> snapshotIds;
	for (const auto& b : bindings)
	{
		byId.insert(b.id, b.window);
	}
	for (const auto& entry : snapshot.windows)
	{
		snapshotIds.insert(entry.id);
	}

	// Windows omitted from a partial snapshot (for example a legacy project
	// file) are closed by the restored arrangement.
	for (const auto& binding : bindings)
	{
		SubWindow* win = binding.window;
		if (!win || snapshotIds.contains(binding.id)) { continue; }
		if (win->isDetached() && win->widget())
		{
			win->widget()->setVisible(false);
		}
		else
		{
			win->setVisible(false);
		}
	}

	// Sort entries by zOrder ascending so raising in order reproduces stacking.
	QVector<WorkspaceWindowEntry> ordered = snapshot.windows;
	std::sort(ordered.begin(), ordered.end(), [](const auto& a, const auto& b) {
		return a.zOrder < b.zOrder;
	});

	for (const auto& entry : ordered)
	{
		SubWindow* win = byId.value(entry.id, nullptr);
		if (!win) { continue; }

		const WorkspaceWindowRole role = WorkspaceLayoutSnapshot::roleForWindowId(entry.id);
		const QSize minSize = minimumContentSizeFor(win, role);
		const QRect targetRect = WorkspaceLayoutSnapshot::resolveWindowRect(entry, vp, minSize);

		// Transition detach state before applying geometry/state so both
		// attached<->detached directions restore into the right coordinate space.
		if (entry.detached && !win->isDetached())
		{
			win->setDetached(true);
		}
		else if (!entry.detached && win->isDetached())
		{
			win->setDetached(false);
		}

		if (win->isDetached() && win->widget())
		{
			// Detached windows are top-level widgets: geometry and window state
			// belong to the child widget and use global screen coordinates.
			QWidget* top = win->widget();
			const QRect targetGlobal =
				WorkspaceLayoutSnapshot::viewportRectToGlobal(targetRect, viewportOrigin);
			const Qt::WindowStates baseState =
				top->windowState() & ~(Qt::WindowMaximized | Qt::WindowMinimized);

			// Always clear maximized/minimized before setting normal geometry.
			top->setWindowState(baseState);
			top->setGeometry(targetGlobal);
			win->setTrackedNormalGeometry(targetRect);

			Qt::WindowStates desiredState = baseState;
			if (entry.maximized) { desiredState |= Qt::WindowMaximized; }
			else if (entry.minimized) { desiredState |= Qt::WindowMinimized; }

			if (!entry.visible)
			{
				top->setWindowState(desiredState);
				top->setVisible(false);
			}
			else if (entry.minimized)
			{
				top->setWindowState(desiredState);
				if (!top->isVisible())
				{
					top->setVisible(true);
					top->setWindowState(desiredState);
				}
			}
			else
			{
				top->setWindowState(baseState);
				top->setVisible(true);
				if (entry.maximized)
				{
					top->setWindowState(baseState | Qt::WindowMaximized);
				}
				top->raise();
			}
			continue;
		}

		// Attached subwindow: geometry is relative to the MDI viewport and
		// window state belongs to the QMdiSubWindow wrapper.
		const Qt::WindowStates baseState =
			win->windowState() & ~(Qt::WindowMaximized | Qt::WindowMinimized);
		win->setProgrammaticWindowState(baseState);
		win->setProgrammaticGeometry(targetRect);

		Qt::WindowStates desiredState = baseState;
		if (entry.maximized) { desiredState |= Qt::WindowMaximized; }
		else if (entry.minimized) { desiredState |= Qt::WindowMinimized; }

		if (!entry.visible)
		{
			win->setProgrammaticWindowState(desiredState);
			win->setVisible(false);
		}
		else if (entry.minimized)
		{
			win->setProgrammaticWindowState(desiredState);
			if (!win->isVisible())
			{
				// Re-show, then re-assert minimized in case showing un-minimizes on this platform.
				win->setVisible(true);
				win->setProgrammaticWindowState(desiredState);
			}
		}
		else
		{
			win->setProgrammaticWindowState(baseState);
			win->setVisible(true);
			if (entry.maximized)
			{
				win->setProgrammaticWindowState(baseState | Qt::WindowMaximized);
			}
			win->raise();
		}
	}

	// Restore active window focus if it is visible.
	if (!snapshot.activeWindowId.isEmpty())
	{
		if (SubWindow* activeWin = byId.value(snapshot.activeWindowId, nullptr))
		{
			if (activeWin->isDetached() && activeWin->widget())
			{
				QWidget* top = activeWin->widget();
				if (top->isVisible() && !(top->windowState() & Qt::WindowMinimized))
				{
					top->raise();
					top->activateWindow();
				}
			}
			else if (!activeWin->isDetached() && activeWin->isVisible() && !activeWin->isMinimized())
			{
				area->setActiveSubWindow(activeWin);
			}
		}
	}

	m_applyingLayout = false;
	emit layoutStateChanged();
}

void WorkspaceLayoutController::applyPendingLayoutIfReady()
{
	if (!m_pendingSnapshot.has_value()) { return; }
	if (!isViewportReady()) { return; }

	const WorkspaceLayoutSnapshot pending = *m_pendingSnapshot;
	m_pendingSnapshot.reset();
	applySnapshotNow(pending);
}

void WorkspaceLayoutController::restoreLayoutForLoadedProject(ProjectSourceKind sourceKind)
{
	const bool isNewOrTemplate =
		sourceKind == ProjectSourceKind::New || sourceKind == ProjectSourceKind::Template;

	if (isNewOrTemplate)
	{
		applySnapshot(WorkspaceLayoutStorage::loadGlobalLayout());
		return;
	}

	auto usableLayout = [](const WorkspaceLayoutSnapshot& snapshot) {
		return snapshot.isValid() && snapshot.hasVisibleWindow();
	};

	const Song* song = Engine::getSong();
	if (song && song->hasCurrentLayoutState() && usableLayout(*song->currentLayoutState()))
	{
		applySnapshot(*song->currentLayoutState());
		return;
	}

	if (song && song->hasProjectLayoutPreset() && usableLayout(*song->projectLayoutPreset()))
	{
		applySnapshot(*song->projectLayoutPreset());
		return;
	}

	applySnapshot(WorkspaceLayoutStorage::loadGlobalLayout());
}

void WorkspaceLayoutController::restorePreferredPreset()
{
	const WorkspaceLayoutSnapshot globalLayout = WorkspaceLayoutStorage::loadGlobalLayout();
	const Song* song = Engine::getSong();
	if (song && song->hasProjectLayoutPreset() && song->projectLayoutPreset()->isValid()
		&& song->projectLayoutPreset()->hasVisibleWindow())
	{
		applySnapshot(*song->projectLayoutPreset());
		emit feedbackMessage(tr("Restored project workspace layout preset."), 4000);
		return;
	}

	applySnapshot(globalLayout);
	emit feedbackMessage(tr("Restored global workspace layout preset."), 4000);
}

void WorkspaceLayoutController::tileOpenWindows()
{
	if (!m_mainWindow || !m_mainWindow->workspace()) { return; }

	const QSize vp = usableViewportSize();
	if (vp.width() < 100 || vp.height() < 100)
	{
		emit feedbackMessage(tr("Workspace area is too small to tile open windows."), 5000);
		return;
	}

	const auto bindings = collectWindows();
	QHash<QString, SubWindow*> byId;
	QVector<WorkspaceTiler::TileWindowSpec> specs;

	for (const auto& binding : bindings)
	{
		SubWindow* win = binding.window;
		if (!win) { continue; }
		const bool isOpen = win->isDetached()
			? (win->widget() && win->widget()->isVisible())
			: win->isVisible();
		if (!isOpen) { continue; }

		byId.insert(binding.id, win);
		WorkspaceTiler::TileWindowSpec spec;
		spec.id = binding.id;
		spec.role = WorkspaceLayoutSnapshot::roleForWindowId(binding.id);
		spec.minSize = minimumContentSizeFor(win, spec.role);
		spec.frameOverhead = frameOverheadFor(win);
		spec.detached = win->isDetached();
		specs.append(spec);
	}

	if (specs.isEmpty())
	{
		emit feedbackMessage(tr("No open workspace windows to tile."), 4000);
		return;
	}

	const WorkspaceTiler::TileResult result = WorkspaceTiler::computeLayout(vp, specs);

	m_applyingLayout = true;
	for (const auto& placement : result.placements)
	{
		SubWindow* win = byId.value(placement.id, nullptr);
		if (!win || win->isDetached()) { continue; }
		const auto baseState = win->windowState() & ~(Qt::WindowMaximized | Qt::WindowMinimized);
		win->setProgrammaticWindowState(baseState);
		win->setProgrammaticGeometry(placement.geometry);
	}
	m_applyingLayout = false;

	if (!result.feasible && !result.feedbackMessage.isEmpty())
	{
		emit feedbackMessage(result.feedbackMessage, 8000);
	}
	else if (!result.feedbackMessage.isEmpty())
	{
		emit feedbackMessage(result.feedbackMessage, 5000);
	}
	else
	{
		emit feedbackMessage(tr("Tiled %1 open workspace window(s).").arg(result.placements.size()), 4000);
	}

	emit layoutStateChanged();
}

void WorkspaceLayoutController::saveAsGlobalLayout()
{
	const WorkspaceLayoutSnapshot snapshot = captureCurrentLayout();
	if (!snapshot.isValid())
	{
		emit feedbackMessage(tr("No workspace windows available to save."), 5000);
		return;
	}

	QString err;
	if (!WorkspaceLayoutStorage::saveGlobalLayout(snapshot, &err))
	{
		emit feedbackMessage(
			tr("Could not save global workspace layout: %1").arg(err), 7000);
		return;
	}

	emit feedbackMessage(tr("Saved current arrangement as the global workspace layout."), 4000);
	emit layoutStateChanged();
}

void WorkspaceLayoutController::saveAsProjectLayout()
{
	Song* song = Engine::getSong();
	if (!song) { return; }

	const WorkspaceLayoutSnapshot snapshot = captureCurrentLayout();
	if (!snapshot.isValid())
	{
		emit feedbackMessage(tr("No workspace windows available to save."), 5000);
		return;
	}

	song->setProjectLayoutPreset(snapshot);
	emit feedbackMessage(
		tr("Saved project workspace layout preset (will be stored on next project save)."), 5000);
	emit layoutStateChanged();
}

void WorkspaceLayoutController::applyGlobalLayout()
{
	applySnapshot(WorkspaceLayoutStorage::loadGlobalLayout());
	emit feedbackMessage(tr("Applied global workspace layout preset."), 4000);
}

void WorkspaceLayoutController::applyProjectLayout()
{
	const Song* song = Engine::getSong();
	if (!song || !song->hasProjectLayoutPreset() || !song->projectLayoutPreset()->isValid())
	{
		return;
	}

	applySnapshot(*song->projectLayoutPreset());
	emit feedbackMessage(tr("Applied project workspace layout preset."), 4000);
}

void WorkspaceLayoutController::removeProjectLayout()
{
	Song* song = Engine::getSong();
	if (!song || !song->hasProjectLayoutPreset())
	{
		return;
	}

	song->clearProjectLayoutPreset();
	emit feedbackMessage(tr("Removed project workspace layout preset."), 4000);
	emit layoutStateChanged();
}

} // namespace mxm::gui
