/*
 * WorkspaceLayout.h - headless workspace layout snapshot, storage, and intelligent tiler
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

#ifndef MXM_WORKSPACE_LAYOUT_H
#define MXM_WORKSPACE_LAYOUT_H

#include <QJsonObject>
#include <QPoint>
#include <QRect>
#include <QSize>
#include <QString>
#include <QVector>

#include "mxm_export.h"

class QDomDocument;
class QDomElement;

namespace mxm
{

//! Functional role of a workspace subwindow used by the intelligent tiler.
enum class WorkspaceWindowRole
{
	SongEditor,
	Mixer,
	PianoRoll,
	PatternEditor,
	AutomationEditor,
	ControllerRack,
	ProjectNotes,
	Microtuner,
	Auxiliary
};

//! Portable, workspace-relative geometry and presentation state for one subwindow.
struct MXM_EXPORT WorkspaceWindowEntry
{
	QString id;
	bool visible = false;
	bool maximized = false;
	bool minimized = false;
	bool detached = false;

	// Normalized coordinates relative to the usable workspace viewport ([0, 1]).
	// Attached windows are clamped to this range. Detached windows mirror their
	// screen-space geometry here for legacy readers, but detachedX/Y/Width/Height
	// is authoritative when present.
	double relX = 0.0;
	double relY = 0.0;
	double relWidth = 0.5;
	double relHeight = 0.5;

	// Screen-space geometry relative to the workspace viewport origin for
	// detached windows. Offsets may be negative (left/above the workspace) or
	// extend past the viewport (second monitor); sizes are not viewport-clamped.
	// Width/height <= 0 means legacy persistent data without detached pixels.
	int detachedX = 0;
	int detachedY = 0;
	int detachedWidth = 0;
	int detachedHeight = 0;

	// Reference dimensions captured when saved, used as preferred fallback on tiny viewports.
	int refWidth = 0;
	int refHeight = 0;

	int zOrder = 0;

	bool hasDetachedGeometry() const { return detachedWidth > 0 && detachedHeight > 0; }

	bool operator==(const WorkspaceWindowEntry& other) const;
	bool operator!=(const WorkspaceWindowEntry& other) const { return !(*this == other); }
};

//! Complete portable snapshot of open/closed state, relative geometry, and stacking.
struct MXM_EXPORT WorkspaceLayoutSnapshot
{
	static constexpr int kCurrentSchemaVersion = 1;
	static constexpr const char* kProjectPresetTag = "workspacelayoutpreset";
	static constexpr const char* kCurrentStateTag = "workspacelayoutcurrent";

	int schemaVersion = kCurrentSchemaVersion;
	QVector<WorkspaceWindowEntry> windows;
	QString activeWindowId;

	bool isValid() const { return !windows.isEmpty(); }
	bool hasVisibleWindow() const;
	const WorkspaceWindowEntry* findWindow(const QString& id) const;
	WorkspaceWindowEntry* findWindow(const QString& id);

	// XML serialization for .mmp / .mmpz / .mxmp project documents.
	QDomElement toXml(QDomDocument& doc, const QString& tagName) const;
	static WorkspaceLayoutSnapshot fromXml(const QDomElement& element);

	// JSON serialization for workstation-level global preset storage.
	QJsonObject toJson() const;
	static WorkspaceLayoutSnapshot fromJson(const QJsonObject& obj);

	//! Built-in studio default: Song Editor (top ~58%) + Mixer (bottom ~42%).
	static WorkspaceLayoutSnapshot builtInDefault();

	//! Extracts meaningful legacy window state from older projects lacking
	//! <workspacelayoutcurrent>. Never invents an explicit project preset.
	static WorkspaceLayoutSnapshot fromLegacyProjectDom(const QDomElement& songElement);

	//! Converts a window entry into a pixel QRect. Attached windows use normalized
	//! viewport-relative coordinates clamped inside viewportSize; detached windows
	//! preserve their screen-space offset relative to the workspace origin and
	//! keep sizes that extend beyond the viewport, respecting minSize only as a floor.
	static QRect resolveWindowRect(const WorkspaceWindowEntry& entry,
		const QSize& viewportSize,
		const QSize& minSize = QSize(160, 100));

	//! Encodes a pixel rect into the entry using the policy for its detach state:
	//! attached windows normalize and clamp inside viewportSize; detached windows
	//! store unclamped screen-space offset and size relative to the workspace origin.
	static void setRelativeGeometry(WorkspaceWindowEntry& entry,
		const QRect& geometry,
		const QSize& viewportSize);

	//! Converts top-level window geometry in global screen coordinates into
	//! workspace-viewport coordinates, given the viewport's global top-left.
	static QRect globalRectToViewport(const QRect& globalRect,
		const QPoint& viewportGlobalOrigin);

	//! Inverse of globalRectToViewport(): maps viewport-relative geometry back
	//! to global screen coordinates for detached top-level windows.
	static QRect viewportRectToGlobal(const QRect& viewportRect,
		const QPoint& viewportGlobalOrigin);

	//! Returns the canonical role for a stable subwindow ID.
	static WorkspaceWindowRole roleForWindowId(const QString& id);

	bool operator==(const WorkspaceLayoutSnapshot& other) const;
	bool operator!=(const WorkspaceLayoutSnapshot& other) const { return !(*this == other); }
};

//! Workstation-level global layout preset persistence.
class MXM_EXPORT WorkspaceLayoutStorage
{
public:
	static QString configDirectory(const QString& overrideRoot = {});
	static QString globalLayoutFilePath(const QString& overrideRoot = {});

	//! Loads the saved global layout preset if present and valid; otherwise returns builtInDefault().
	static WorkspaceLayoutSnapshot loadGlobalLayout(const QString& overrideRoot = {});

	//! Atomically persists the global layout preset to workstation config storage.
	static bool saveGlobalLayout(const WorkspaceLayoutSnapshot& snapshot,
		QString* errorOut = nullptr,
		const QString& overrideRoot = {});

	static void setConfigRootOverride(const QString& overrideRoot);
	static QString configRootOverride();

	//! RAII helper for isolated unit tests.
	class MXM_EXPORT ScopedConfigRootOverride
	{
	public:
		explicit ScopedConfigRootOverride(const QString& overrideRoot);
		~ScopedConfigRootOverride();
		ScopedConfigRootOverride(const ScopedConfigRootOverride&) = delete;
		ScopedConfigRootOverride& operator=(const ScopedConfigRootOverride&) = delete;

	private:
		QString m_previous;
	};
};

//! Deterministic, role-aware intelligent tiler for currently open workspace windows.
class MXM_EXPORT WorkspaceTiler
{
public:
	struct TileWindowSpec
	{
		QString id;
		WorkspaceWindowRole role = WorkspaceWindowRole::Auxiliary;
		QSize minSize{160, 100};
		QSize frameOverhead{0, 0};
		bool detached = false;
	};

	struct TilePlacement
	{
		QString id;
		QRect geometry;
	};

	struct TileResult
	{
		bool feasible = true;
		QString feedbackMessage;
		QVector<TilePlacement> placements;

		const TilePlacement* findPlacement(const QString& id) const;
	};

	struct ResizeSnapOptions
	{
		int snapThresholdPx = 12;
		bool snapLeft = false;
		bool snapRight = false;
		bool snapTop = false;
		bool snapBottom = false;
	};

	//! Computes a deterministic, non-overlapping (when feasible) layout for the
	//! given currently open windows inside viewportSize.
	static TileResult computeLayout(const QSize& viewportSize,
		const QVector<TileWindowSpec>& openWindows);

	//! Snaps actively dragged edge(s) of proposedRect to parent viewport edges
	//! and sibling window edges (flush adjacency and edge alignment) within
	//! snapThresholdPx, keeping opposite edges anchored and honoring minSize/maxSize.
	static QRect snapResizeRect(
		const QRect& proposedRect,
		const QSize& viewportSize,
		const QVector<QRect>& siblingRects,
		const QSize& minSize,
		const QSize& maxSize,
		const ResizeSnapOptions& options);
};

} // namespace mxm

#endif // MXM_WORKSPACE_LAYOUT_H
