/*
 * AutomationClipView.h - declaration of class AutomationClipView
 *
 * Copyright (c) 2008-2010 Tobias Doerffel <tobydox/at/users.sourceforge.net>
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

#ifndef MXM_GUI_AUTOMATION_CLIP_VIEW_H
#define MXM_GUI_AUTOMATION_CLIP_VIEW_H

#include <QSet>
#include <QStaticText>

#include <utility>
#include <vector>

#include "ClipView.h"

namespace mxm
{

class AutomationClip;

namespace gui
{


class AutomationClipView : public ClipView
{
	Q_OBJECT


public:
	AutomationClipView( AutomationClip * _clip, TrackView * _parent );
	~AutomationClipView() override = default;

public slots:
	/// Opens this view's clip in the global automation editor
	void openInAutomationEditor();
	void update() override;


protected slots:
	void resetName();
	void changeName();
	void disconnectObject( QAction * _a );
	void toggleRecording();
	void flipY();
	void flipX();

protected:
	void constructContextMenu( QMenu * ) override;
	void mouseDoubleClickEvent(QMouseEvent * me ) override;
	void paintEvent( QPaintEvent * pe ) override;
	void dragEnterEvent( QDragEnterEvent * _dee ) override;
	void dropEvent( QDropEvent * _de ) override;


private:
	AutomationClip * m_clip;
	QPixmap m_paintPixmap;
	QSet<AutomationClip*> m_overlapPeers;
	std::vector<std::pair<int, int>> m_overlapRanges;

	QStaticText m_staticTextName;

	//! @brief Recomputes the song-timeline ranges shared with other active
	//! clips that automate at least one of this clip's resolved targets.
	void refreshOverlapRanges(bool updatePeerViews = true);
	void paintTextLabel(QString const & text, QPainter & painter, int leftOffset = 0) override;

	//! @brief Preserves the auto points over different scale
	void scaleTimemapToFit( float oldMin, float oldMax );
	
	bool isResizableBeforeStart() override { return false; }
} ;


} // namespace gui

} // namespace mxm

#endif // MXM_GUI_AUTOMATION_CLIP_VIEW_H
