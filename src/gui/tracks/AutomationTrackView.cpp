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
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QMouseEvent>
#include <QSpacerItem>
#include <QVBoxLayout>

#include "AutomationTrack.h"
#include "AutomatableModel.h"
#include "ConfigManager.h"
#include "embed.h"
#include "Engine.h"
#include "GuiApplication.h"
#include "KeyboardShortcuts.h"
#include "Knob.h"
#include "MainWindow.h"
#include "ProjectJournal.h"
#include "RecordButton.h"
#include "Song.h"
#include "StringPairDrag.h"
#include "TrackLabelButton.h"
#include "UiTheme.h"

namespace mxm::gui
{

AutomationTrackView::AutomationTrackView( AutomationTrack * _at, TrackContainerView* tcv ) :
	TrackView( _at, tcv )
{
	const bool compact = ConfigManager::inst()->value("ui", "compacttrackbuttons").toInt() == 1;
	const int gap = compact ? TRACK_CONTROL_GAP_COMPACT : TRACK_CONTROL_GAP;

	setFixedHeight( 32 );
	auto tlb = new TrackLabelButton(this, getTrackSettingsWidget());
	tlb->setIcon(embed::getIconPixmap("automation_track"));
	tlb->show();

	m_recordButton = createRecordButton(_at, getTrackSettingsWidget(),
		tr("Record automation"), tr("Arm this automation track for recording."),
		[this] { updateRecordingControls(); });
	m_recordButton->setFixedSize(compact ? TRACK_RECORD_BUTTON_WIDTH_COMPACT : TRACK_RECORD_BUTTON_WIDTH, 18);
	m_recordButton->show();

	auto* targetSlot = new QWidget(getTrackSettingsWidget());
	targetSlot->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
	targetSlot->setFixedHeight(29);
	auto* targetLayout = new QHBoxLayout(targetSlot);
	targetLayout->setContentsMargins(0, 0, 0, 0);
	targetLayout->setSpacing(0);

	// A small knob bound to the assigned parameter shows its live value.
	m_targetKnob = new Knob(KnobType::Small17, targetSlot, tr("Assigned automation parameter"));
	m_targetKnob->setFocusPolicy(Qt::NoFocus);
	m_targetKnob->setAcceptDrops(false);
	m_targetKnob->setAccessibleName(tr("Assigned automation parameter"));
	m_targetKnob->hide();
	targetLayout->addWidget(m_targetKnob, 0, Qt::AlignCenter);

	m_targetHint = new QLabel(tr("Drop a\nparameter"), targetSlot);
	m_targetHint->setAlignment(Qt::AlignCenter);
	m_targetHint->setAcceptDrops(false);
	m_targetHint->setStyleSheet(QStringLiteral(
		"QLabel { color: %1; font-size: %2px; background: transparent; }")
		.arg(theme::cssColor(theme::textSecondary())).arg(theme::FontSizeMicro));
	m_targetHint->setAccessibleName(tr("Automation target assignment hint"));
	m_targetHint->setToolTip(tr("Hold %1 and drag an automatable parameter from any track or plugin onto this automation track to assign it.").arg(UI_COPY_KEY));
	m_targetHint->show();
	targetLayout->addWidget(m_targetHint, 1, Qt::AlignCenter);

	auto* masterLayout = new QVBoxLayout(getTrackSettingsWidget());
	masterLayout->setContentsMargins(TRACK_SETTINGS_LEFT_MARGIN, 1, TRACK_SETTINGS_LEFT_MARGIN, 0);
	masterLayout->setSpacing(0);
	auto* rowLayout = new QHBoxLayout();
	rowLayout->setContentsMargins(0, 0, 0, 0);
	rowLayout->setSpacing(0);
	rowLayout->addWidget(tlb, 0, Qt::AlignVCenter);
	rowLayout->addSpacing(gap);
	rowLayout->addWidget(m_recordButton, 0, Qt::AlignVCenter);
	rowLayout->addSpacing(gap);
	rowLayout->addWidget(targetSlot, 1, Qt::AlignVCenter);
	masterLayout->addLayout(rowLayout);
	masterLayout->addSpacerItem(new QSpacerItem(0, 0, QSizePolicy::Minimum, QSizePolicy::Expanding));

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




void AutomationTrackView::updateRecordingControls()
{
	updateTargetDisplay();
	updateRecordButton(m_recordButton, getTrack(), m_targetAssigned,
		m_targetAssigned ? QString{} :
		tr("ARM is disabled until a parameter is assigned. Hold %1 and drag an automatable parameter from any track or plugin onto this track to assign it.").arg(UI_COPY_KEY));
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

	if (m_targetKnob->isVisible() != canShowKnob) { m_targetKnob->setVisible(canShowKnob); }
	if (m_targetHint->isVisible() != !canShowKnob) { m_targetHint->setVisible(!canShowKnob); }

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
		const QString assignedText = tr("Assigned");
		if (m_targetHint->text() != assignedText) { m_targetHint->setText(assignedText); }
		if (m_targetHint->toolTip() != tip) { m_targetHint->setToolTip(tip); }
	}
	else
	{
		const QString dropText = tr("Drop a\nparameter");
		const QString dropTip = tr("Hold %1 and drag an automatable parameter from any track or plugin onto this automation track to assign it.").arg(UI_COPY_KEY);
		if (m_targetHint->text() != dropText) { m_targetHint->setText(dropText); }
		if (m_targetHint->toolTip() != dropTip) { m_targetHint->setToolTip(dropTip); }
	}
}


} // namespace mxm::gui
