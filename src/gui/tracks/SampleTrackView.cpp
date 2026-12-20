/*
 * SampleTrackView.cpp
 *
 * Copyright (c) 2005-2014 Tobias Doerffel <tobydox/at/users.sourceforge.net>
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

#include "SampleTrackView.h"

#include <algorithm>
#include <cmath>

#include <QApplication>
#include <QHBoxLayout>
#include <QMenu>
#include <QProgressBar>
#include <QSpacerItem>
#include <QVBoxLayout>

#include "AudioDevice.h"
#include "ConfigManager.h"
#include "DeprecationHelper.h"
#include "MainWindow.h"
#include "embed.h"
#include "Engine.h"
#include "FadeButton.h"
#include "Mixer.h"
#include "MixerView.h"
#include "GuiApplication.h"
#include "Knob.h"
#include "RecordButton.h"
#include "SampleClip.h"
#include "SampleTrackWindow.h"
#include "SongEditor.h"
#include "StringPairDrag.h"
#include "TrackContainerView.h"
#include "TrackLabelButton.h"


namespace mxm::gui
{


SampleTrackView::SampleTrackView( SampleTrack * _t, TrackContainerView* tcv ) :
	TrackView( _t, tcv )
{
	setFixedHeight( 32 );

	m_tlb = new TrackLabelButton(this, getTrackSettingsWidget());
	m_tlb->setCheckable(true);
	connect(m_tlb, SIGNAL(clicked(bool)),
			this, SLOT(showEffects()));
	m_tlb->setIcon(embed::getIconPixmap("sample_track"));
	m_tlb->show();

	m_volumeKnob = new VolumeKnob(KnobType::Small17, tr("VOL"), getTrackSettingsWidget(), Knob::LabelRendering::LegacyFixedFontSize, tr("Track volume"));
	m_volumeKnob->setModel( &_t->m_volumeModel );
	m_volumeKnob->setHintText(tr("Volume:"), "%");
	m_volumeKnob->show();

	m_panningKnob = new Knob(KnobType::Small17, tr("PAN"), getTrackSettingsWidget(), Knob::LabelRendering::LegacyFixedFontSize, tr("Panning"));
	m_panningKnob->setModel( &_t->m_panningModel );
	m_panningKnob->setHintText( tr( "Panning:" ), "%" );
	m_panningKnob->show();

	m_activityIndicator = new FadeButton(getTrackSettingsWidget());
	m_activityIndicator->setFixedSize(8, 28);
	m_activityIndicator->show();

	const bool compact = ConfigManager::inst()->value("ui", "compacttrackbuttons").toInt() == 1;
	const int gap = compact ? TRACK_CONTROL_GAP_COMPACT : TRACK_CONTROL_GAP;

	m_recordButton = createRecordButton(_t, getTrackSettingsWidget(), tr("Record audio"),
		tr("Arm this sample track for recording."),
		[this] { updateRecordingControls(); });
	m_recordButton->setFixedSize(compact ? TRACK_RECORD_BUTTON_WIDTH_COMPACT : TRACK_RECORD_BUTTON_WIDTH, 18);

	// Place input level meter in the shared aux column right of ARM so ARM,
	// activity indicator, VOL, and PAN align vertically with Instrument tracks.
	auto* meterSlot = new QWidget(getTrackSettingsWidget());
	meterSlot->setFixedWidth(TRACK_AUX_SLOT_WIDTH);
	auto* meterSlotLayout = new QHBoxLayout(meterSlot);
	meterSlotLayout->setContentsMargins(1, 0, 1, 0);
	meterSlotLayout->setSpacing(0);

	m_inputLevelMeter = new QProgressBar(meterSlot);
	m_inputLevelMeter->setObjectName("inputLevelMeter");
	m_inputLevelMeter->setRange(0, 100);
	m_inputLevelMeter->setValue(0);
	m_inputLevelMeter->setTextVisible(false);
	m_inputLevelMeter->setFixedSize(TRACK_AUX_SLOT_WIDTH - 2, 8);
	m_inputLevelMeter->setToolTip(tr("Audio input level"));
	m_inputLevelMeter->setAccessibleName(tr("Audio input level"));
	m_inputLevelMeter->setStyleSheet(
		"QProgressBar { border: 1px solid #283344; border-radius: 2px; background: #0d1118; }"
		"QProgressBar::chunk { background-color: #1ee68c; border-radius: 1px; }");
	meterSlotLayout->addWidget(m_inputLevelMeter, 0, Qt::AlignCenter);

	auto masterLayout = new QVBoxLayout(getTrackSettingsWidget());
	masterLayout->setContentsMargins(TRACK_SETTINGS_LEFT_MARGIN, 1, TRACK_SETTINGS_LEFT_MARGIN, 0);
	masterLayout->setSpacing(0);
	auto layout = new QHBoxLayout();
	layout->setContentsMargins(0, 0, 0, 0);
	layout->setSpacing(0);
	layout->addWidget(m_tlb, 0, Qt::AlignVCenter);
	layout->addSpacing(gap);
	layout->addWidget(m_recordButton, 0, Qt::AlignVCenter);
	layout->addSpacing(gap);
	layout->addWidget(meterSlot, 0, Qt::AlignVCenter);
	if (!compact) { layout->addSpacing(2); }
	layout->addWidget(m_activityIndicator, 0, Qt::AlignVCenter);
	if (!compact) { layout->addSpacing(2); }
	layout->addWidget(m_volumeKnob, 0, Qt::AlignVCenter);
	layout->addWidget(m_panningKnob, 0, Qt::AlignVCenter);
	layout->addStretch(1);
	masterLayout->addLayout(layout);
	masterLayout->addSpacerItem(new QSpacerItem(0, 0, QSizePolicy::Minimum, QSizePolicy::Expanding));

	connect(_t, SIGNAL(playingChanged()), this, SLOT(updateIndicator()));
	connect(getGUI()->mainWindow(), &MainWindow::periodicUpdate, this, &SampleTrackView::corruptStateUpdate);
	connect(getGUI()->mainWindow(), &MainWindow::periodicUpdate, this, &SampleTrackView::updateRecordingControls);

	setModel( _t );

	m_window = new SampleTrackWindow(this);
	m_window->toggleVisibility(false);
	updateRecordingControls();
}




void SampleTrackView::updateIndicator()
{
	if (model()->isPlaying()) { m_activityIndicator->activateOnce(); }
	else { m_activityIndicator->noteEnd(); }
}




SampleTrackView::~SampleTrackView()
{
	if(m_window != nullptr)
	{
		m_window->setSampleTrackView(nullptr);
		m_window->parentWidget()->hide();
	}
	m_window = nullptr;
}



//FIXME: This is identical to InstrumentTrackView::createMixerMenu
QMenu * SampleTrackView::createMixerMenu(QString title, QString newMixerLabel)
{
	int channelIndex = model()->mixerChannelModel()->value();

	MixerChannel *mixerChannel = Engine::mixer()->mixerChannel(channelIndex);

	// If title allows interpolation, pass channel index and name
	if (title.contains("%2"))
	{
		title = title.arg(channelIndex).arg(mixerChannel->m_name);
	}

	auto mixerMenu = new QMenu(title);

	mixerMenu->addAction(newMixerLabel, this, SLOT(createMixerLine()));
	mixerMenu->addSeparator();

	for (int i = 0; i < Engine::mixer()->numChannels(); ++i)
	{
		MixerChannel * currentChannel = Engine::mixer()->mixerChannel(i);

		if (currentChannel != mixerChannel)
		{
			const auto index = currentChannel->index();
			QString label = tr("%1: %2").arg(index).arg(currentChannel->m_name);
			mixerMenu->addAction(label, [this, index](){
				assignMixerLine(index);
			});
		}
	}

	return mixerMenu;
}




void SampleTrackView::showEffects()
{
	m_window->toggleVisibility(m_window->parentWidget()->isHidden());
}



void SampleTrackView::modelChanged()
{
	auto st = castModel<SampleTrack>();
	m_volumeKnob->setModel(&st->m_volumeModel);
	m_panningKnob->setModel(&st->m_panningModel);
	updateRecordingControls();

	TrackView::modelChanged();
}




void SampleTrackView::dragEnterEvent(QDragEnterEvent *dee)
{
	StringPairDrag::processDragEnterEvent(dee, QString("samplefile"));
}




void SampleTrackView::dropEvent(QDropEvent *de)
{
	QString type  = StringPairDrag::decodeKey(de);
	QString value = StringPairDrag::decodeValue(de);

	if (type == "samplefile")
	{
		int trackHeadWidth = ConfigManager::inst()->value("ui", "compacttrackbuttons").toInt()==1
				? DEFAULT_SETTINGS_WIDGET_WIDTH_COMPACT + TRACK_OP_WIDTH_COMPACT
				: DEFAULT_SETTINGS_WIDGET_WIDTH + TRACK_OP_WIDTH;

		const int deX = position(de).x();
		int xPos = deX < trackHeadWidth
				? trackHeadWidth
				: deX;

		const float snapSize = getGUI()->songEditor()->m_editor->getSnapSize();
		TimePos clipPos = trackContainerView()->fixedClips()
				? TimePos(0)
				: TimePos(((xPos - trackHeadWidth) / trackContainerView()->pixelsPerBar()
							* TimePos::ticksPerBar()) + trackContainerView()->currentPosition()
						).quantize(snapSize, true);

		auto sClip = static_cast<SampleClip*>(getTrack()->createClip(clipPos));
		if (sClip) { sClip->setSampleFile(value); }
	}
}




void SampleTrackView::createMixerLine()
{
	int channelIndex = getGUI()->mixerView()->addNewChannel();
	auto channel = Engine::mixer()->mixerChannel(channelIndex);

	channel->m_name = getTrack()->name();
	channel->setColor(getTrack()->color());

	assignMixerLine(channelIndex);
}




void SampleTrackView::assignMixerLine(int channelIndex)
{
	model()->mixerChannelModel()->setValue(channelIndex);

	getGUI()->mixerView()->setCurrentMixerChannel(channelIndex);
}

void SampleTrackView::corruptStateUpdate()
{
	if (model()->audioBusHandle()->isCorrupted())
	{
		m_activityIndicator->setState(FadeButton::State::Corrupted);
		m_activityIndicator->setToolTip(tr("Corrupted audio detected: muting affected channels"));
	}
	else
	{
		m_activityIndicator->setState(FadeButton::State::Normal);
		m_activityIndicator->setToolTip(QString{});
	}
}

void SampleTrackView::updateRecordingControls()
{
	auto track = model();
	track->updateRecordingClipLength();
	const auto audioDevice = Engine::audioEngine()->audioDev();
	const bool captureAvailable = audioDevice && audioDevice->supportsCapture();
	auto peak = 0.f;
	const auto assignmentStatus = track->inputState(&peak);
	updateRecordButton(m_recordButton, track, track->isRecording(), true,
		!assignmentStatus.isEmpty() && captureAvailable ? assignmentStatus : QString{});

	const auto inputLevel = std::clamp(peak, 0.f, 1.f);
	m_inputLevelMeter->setValue(static_cast<int>(std::round(inputLevel * 100.f)));
}


} // namespace mxm::gui
