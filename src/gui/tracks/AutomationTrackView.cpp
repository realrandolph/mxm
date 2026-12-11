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

#include <QAction>
#include <QContextMenuEvent>
#include <QLabel>
#include <QMenu>
#include <QMouseEvent>
#include <QStyle>
#include <QToolButton>

#include "AutomationTrack.h"
#include "AutomatableModel.h"
#include "embed.h"
#include "Engine.h"
#include "GuiApplication.h"
#include "KeyboardShortcuts.h"
#include "Knob.h"
#include "MainWindow.h"
#include "ProjectJournal.h"
#include "Song.h"
#include "StringPairDrag.h"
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
		// The disabled rule is the fallback appearance. Armed only applies
		// while the button is enabled, so an armed track with no target still
		// looks disabled instead of looking like it can record. Recording comes
		// last with the same specificity as armed so it stays visually distinct.
		m_recordButton->setStyleSheet(
			"QToolButton { border: 1px solid palette(mid); border-radius: 2px; padding: 0; font-size: 8px; color: palette(button-text); }"
			"QToolButton:disabled { background-color: transparent; color: palette(mid); border: 1px solid palette(dark); }"
			"QToolButton[armed=\"true\"]:enabled { background-color: #3d2426; color: #f2b8b8; border: 1px solid #7a3a3d; }"
			"QToolButton[recording=\"true\"], QToolButton[recording=\"true\"]:enabled { background-color: #9e3a3a; color: white; border: 1px solid #c96a6a; }");
		m_recordButton->move(tlb->width() + 6, 6);
		m_recordButton->show();
		connect(m_recordButton, &QToolButton::clicked, this, &AutomationTrackView::toggleRecordArm);

		const int targetX = m_recordButton->x() + m_recordButton->width() + 4;

		// A small knob bound to the assigned parameter shows its live value.
		m_targetKnob = new Knob(KnobType::Small17, getTrackSettingsWidget(), tr("Assigned automation parameter"));
		m_targetKnob->setFocusPolicy(Qt::NoFocus);
		m_targetKnob->setAcceptDrops(false);
		m_targetKnob->setAccessibleName(tr("Assigned automation parameter"));
		m_targetKnob->move(targetX, qMax(0, (getTrackSettingsWidget()->height() - m_targetKnob->height()) / 2));
		m_targetKnob->hide();

		m_targetHint = new QLabel(tr("Drop a\nparameter"), getTrackSettingsWidget());
		m_targetHint->setAlignment(Qt::AlignCenter);
		m_targetHint->setAcceptDrops(false);
		m_targetHint->setStyleSheet("QLabel { color: palette(mid); font-size: 8px; }");
		m_targetHint->setAccessibleName(tr("Automation target assignment hint"));
		m_targetHint->setToolTip(tr("Hold %1 and drag an automatable parameter from any track or plugin onto this automation track to assign it.").arg(UI_COPY_KEY));
		m_targetHint->setGeometry(targetX, 3,
			qMax(0, getTrackSettingsWidget()->width() - targetX - 4), 24);
		m_targetHint->show();

		setModel(_at);

		connect(_at, &AutomationTrack::dataChanged, this, &AutomationTrackView::updateRecordingControls);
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
			// Dropping a parameter only assigns it. Automation data is created
			// explicitly by the user, not implicitly on assignment.
			static_cast<AutomationTrack*>(getTrack())->setAutomatableModel(mod);
			// StringPairDrag proposes a copy action; keep accepting that action
			// regardless of whether a modifier was held during the drop.
			_de->acceptProposedAction();
		}
	}

	update();
}




void AutomationTrackView::contextMenuEvent( QContextMenuEvent * ce )
{
	auto* track = static_cast<AutomationTrack*>(getTrack());
	QMenu menu(this);
	QAction* unassign = menu.addAction(tr("Unassign parameter"));
	unassign->setEnabled(track->automatableModel() != nullptr);
	if (menu.exec(ce->globalPos()) == unassign)
	{
		unassignTarget();
	}
	ce->accept();
}




void AutomationTrackView::mousePressEvent( QMouseEvent * me )
{
	// Middle-clicking the track header clears the assignment. Middle clicks on
	// controls such as the target knob are still handled by those widgets.
	if (me->button() == Qt::MiddleButton &&
		static_cast<AutomationTrack*>(getTrack())->automatableModel() != nullptr)
	{
		unassignTarget();
		me->accept();
		return;
	}

	TrackView::mousePressEvent(me);
}




void AutomationTrackView::unassignTarget()
{
	auto* track = static_cast<AutomationTrack*>(getTrack());
	if (track->automatableModel() == nullptr)
	{
		return;
	}

	// Never leave the track armed without a target to record.
	auto& recording = Engine::getSong()->recording();
	if (recording.isArmed(track))
	{
		recording.setArmed(track, false);
	}

	track->setAutomatableModel(nullptr);
	updateRecordingControls();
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
	updateTargetDisplay();

	auto* song = Engine::getSong();
	const bool armed = song->recording().isArmed(getTrack());
	const bool capturing = song->recording().isCapturing() && armed;
	const bool hasTarget = m_targetAssigned;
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
		? tr("ARM is disabled until a parameter is assigned. Hold %1 and drag an automatable parameter from any track or plugin onto this track to assign it.").arg(UI_COPY_KEY)
		: armed ? tr("Armed. Start recording from the Song Editor Record button.")
			: tr("Arm this automation track for recording."));
	m_recordButton->setEnabled(hasTarget);
}




void AutomationTrackView::updateTargetDisplay()
{
	AutomatableModel* model = static_cast<AutomationTrack*>(getTrack())->automatableModel();
	const bool hasTarget = model != nullptr;
	// Knob is a FloatModelView; automation can also target integer and boolean
	// models, so only bind the graphical control when the target is float-based.
	const bool canShowKnob = dynamic_cast<FloatModel*>(model) != nullptr;

	if (canShowKnob && (!m_targetKnobBound || m_targetKnob->modelUntyped() != model))
	{
		m_targetKnob->setModel(model);
		m_targetKnobBound = true;
	}
	else if (!canShowKnob && m_targetKnobBound)
	{
		m_targetKnob->unsetModel();
		m_targetKnobBound = false;
	}
	m_targetAssigned = hasTarget;

	m_targetKnob->setVisible(canShowKnob);
	m_targetHint->setVisible(!canShowKnob);

	if (hasTarget)
	{
		QString path = model->fullDisplayName().trimmed();
		if (path.isEmpty())
		{
			path = tr("Unnamed parameter");
		}
		const QString value = model->displayValue(model->value<float>());
		const QString tip = tr("Assigned parameter: %1\nCurrent value: %2").arg(path, value);
		if (canShowKnob && m_targetKnob->toolTip() != tip)
		{
			m_targetKnob->setToolTip(tip);
		}
		if (canShowKnob && m_targetKnob->accessibleDescription() != path)
		{
			m_targetKnob->setAccessibleDescription(path);
		}
		m_targetHint->setText(tr("Assigned"));
		m_targetHint->setToolTip(tip);
	}
	else
	{
		m_targetHint->setText(tr("Drop a\nparameter"));
		m_targetHint->setToolTip(tr("Hold %1 and drag an automatable parameter from any track or plugin onto this automation track to assign it.").arg(UI_COPY_KEY));
	}
}


} // namespace mxm::gui
