/*
 * AutomationTrackView.cpp
 *
 * Copyright (c) 2008-2014 Tobias Doerffel <tobydox/at/users.sourceforge.net>
 * Copyright (c) 2006-2008 Javier Serrano Polo <jasp00/at/users.sourceforge.net>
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
 
#include "AutomationTrackView.h"

#include <QStyle>
#include <QToolButton>

#include "AutomationTrack.h"
#include "AutomatableModel.h"
#include "DeprecationHelper.h"
#include "embed.h"
#include "Engine.h"
#include "GuiApplication.h"
#include "MainWindow.h"
#include "ProjectJournal.h"
#include "Song.h"
#include "StringPairDrag.h"
#include "TrackContainerView.h"
#include "TrackLabelButton.h"

namespace mxm::gui
{

AutomationTrackView::AutomationTrackView( AutomationTrack * _at, TrackContainerView* tcv ) :
	TrackView( _at, tcv )
{
        setFixedHeight( 32 );
		auto tlb = new TrackLabelButton(this, getTrackSettingsWidget());
		tlb->setIcon(embed::getIconPixmap("automation_track"));
		tlb->move(3, 1);
		tlb->show();

		m_recordButton = new QToolButton(getTrackSettingsWidget());
		m_recordButton->setObjectName("recordButton");
		m_recordButton->setText(tr("ARM"));
		m_recordButton->setToolButtonStyle(Qt::ToolButtonTextOnly);
		m_recordButton->setCheckable(false);
		m_recordButton->setFixedSize(42, 18);
		m_recordButton->setAccessibleName(tr("Record automation"));
		m_recordButton->setToolTip(tr("Arm this automation track for recording."));
		m_recordButton->setStyleSheet(
			"QToolButton { border: 1px solid palette(mid); border-radius: 2px; padding: 0; font-size: 8px; }"
			"QToolButton[armed=\"true\"] { border: 2px solid #d32f2f; }"
			"QToolButton[recording=\"true\"] { background-color: #d32f2f; color: white; border: 2px solid #d32f2f; }");
		m_recordButton->move(tlb->width() + 6, 6);
		m_recordButton->show();
		connect(m_recordButton, &QToolButton::clicked, this, &AutomationTrackView::toggleRecordArm);

		setModel(_at);

		connect(getGUI()->mainWindow(), &MainWindow::periodicUpdate, this, &AutomationTrackView::updateRecordingControls);
		connect(Engine::getSong(), &Song::recordingStateChanged, this, &AutomationTrackView::updateRecordingControls);
		updateRecordingControls();
}

void AutomationTrackView::dragEnterEvent( QDragEnterEvent * _dee )
{
	StringPairDrag::processDragEnterEvent( _dee, "automatable_model" );
}




void AutomationTrackView::dropEvent( QDropEvent * _de )
{
	QString type = StringPairDrag::decodeKey( _de );
	QString val = StringPairDrag::decodeValue( _de );
	if( type == "automatable_model" )
	{
		auto mod = dynamic_cast<AutomatableModel*>(Engine::projectJournal()->journallingObject(val.toInt()));
		if( mod != nullptr )
		{
			static_cast<AutomationTrack*>(getTrack())->setAutomatableModel(mod);

			const int deX = position(_de).x();
			TimePos pos = TimePos(trackContainerView()->currentPosition()
				+ (deX - getTrackContentWidget()->x()) * TimePos::ticksPerBar()
				/ static_cast<int>(trackContainerView()->pixelsPerBar())).toAbsoluteBar();

			if( pos.getTicks() < 0 )
			{
				pos.setTicks( 0 );
			}

			getTrack()->createClip(pos);
		}
	}

	update();
}




void AutomationTrackView::toggleRecordArm()
{
	auto* song = Engine::getSong();
	const auto armed = song->recording().isArmed(getTrack());
	song->recording().setArmed(getTrack(), !armed);
	updateRecordingControls();
}




void AutomationTrackView::updateRecordingControls()
{
	auto* song = Engine::getSong();
	const bool armed = song->recording().isArmed(getTrack());
	const bool capturing = song->recording().isCapturing() && armed;
	const bool hasTarget = static_cast<AutomationTrack*>(getTrack())->automatableModel() != nullptr;
	const bool recordingChanged = m_recordButton->property("recording").toBool() != capturing;
	if (m_recordButton->property("armed").toBool() != armed || recordingChanged)
	{
		m_recordButton->setProperty("armed", armed);
		m_recordButton->setProperty("recording", capturing);
		m_recordButton->style()->unpolish(m_recordButton);
		m_recordButton->style()->polish(m_recordButton);
		// Do not call setDown(false) on every periodic refresh: it cancels an
		// in-progress mouse press before QToolButton can emit clicked().
		m_recordButton->setDown(capturing);
	}
	m_recordButton->setText(capturing ? tr("REC") : armed ? tr("ARMED") : tr("ARM"));
	m_recordButton->setToolTip(!hasTarget
		? tr("Drag an automatable parameter onto this track before arming it.")
		: armed ? tr("Armed. Start recording from the Song Editor Record button.")
			: tr("Arm this automation track for recording."));
	m_recordButton->setEnabled(hasTarget);
}


} // namespace mxm::gui
