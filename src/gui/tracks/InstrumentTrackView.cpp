/*
 * InstrumentTrackView.cpp - implementation of InstrumentTrackView class
 *
 * Copyright (c) 2004-2014 Tobias Doerffel <tobydox/at/users.sourceforge.net>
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

#include "InstrumentTrackView.h"

#include <algorithm>
#include <ranges>

#include <QAction>
#include <QApplication>
#include <QDragEnterEvent>
#include <QHBoxLayout>
#include <QMdiArea>
#include <QMdiSubWindow>
#include <QMenu>
#include <QResizeEvent>
#include <QSpacerItem>
#include <QStyle>
#include <QToolButton>
#include <QVBoxLayout>

#include "AudioEngine.h"
#include "ConfigManager.h"
#include "Engine.h"
#include "FadeButton.h"
#include "GuiApplication.h"
#include "Instrument.h"
#include "InstrumentTrackWindow.h"
#include "Knob.h"
#include "MainWindow.h"
#include "MidiClient.h"
#include "MidiCCRackView.h"
#include "MidiPortMenu.h"
#include "Mixer.h"
#include "MixerChannelLcdSpinBox.h"
#include "MixerView.h"
#include "Song.h"
#include "TrackLabelButton.h"


namespace mxm::gui
{

namespace
{

constexpr int RECORD_BUTTON_WIDTH = 42;
constexpr int RECORD_BUTTON_WIDTH_COMPACT = 30;
constexpr int RECORD_BUTTON_HEIGHT = 18;
constexpr int TRACK_LABEL_MIN_WIDTH = 18;
constexpr int TRACK_LABEL_MAX_WIDTH = 160;

}


InstrumentTrackView::InstrumentTrackView( InstrumentTrack * _it, TrackContainerView* tcv ) :
	TrackView( _it, tcv ),
	m_window( nullptr ),
	m_lastPos( -1, -1 ),
	m_rowReady( false )
{
	setAcceptDrops( true );
	setFixedHeight( 32 );

	m_tlb = new TrackLabelButton( this, getTrackSettingsWidget() );
	m_tlb->setCheckable( true );
	m_tlb->setIcon(determinePixmap(_it));
	m_tlb->show();

	connect( m_tlb, SIGNAL(toggled(bool)),
			this, SLOT(toggleInstrumentWindow(bool)));

	connect( _it, SIGNAL(nameChanged()),
			m_tlb, SLOT(update()));

	connect(ConfigManager::inst(), SIGNAL(valueChanged(QString,QString,QString)),
			this, SLOT(handleConfigChange(QString,QString,QString)));

	connect(_it, &InstrumentTrack::instrumentChanged, this, &InstrumentTrackView::onInstrumentChanged);

	m_mixerChannelNumber = new MixerChannelLcdSpinBox(2, getTrackSettingsWidget(), tr("Mixer channel"), this);
	m_mixerChannelNumber->show();

	m_volumeKnob = new VolumeKnob(KnobType::Small17, tr("VOL"), getTrackSettingsWidget(), Knob::LabelRendering::LegacyFixedFontSize, tr("VOL"));
	m_volumeKnob->setModel( &_it->m_volumeModel );
	m_volumeKnob->setHintText( tr( "Volume:" ), "%" );
	m_volumeKnob->show();

	m_panningKnob = new Knob(KnobType::Small17, tr("PAN"), getTrackSettingsWidget(), Knob::LabelRendering::LegacyFixedFontSize, tr("Panning"));
	m_panningKnob->setModel( &_it->m_panningModel );
	m_panningKnob->setHintText(tr("Panning:"), "%");
	m_panningKnob->show();

	m_midiMenu = new QMenu( tr( "MIDI" ), this );

	// sequenced MIDI?
	if( !Engine::audioEngine()->midiClient()->isRaw() )
	{
		_it->m_midiPort.m_readablePortsMenu = new MidiPortMenu(
							MidiPort::Mode::Input );
		_it->m_midiPort.m_writablePortsMenu = new MidiPortMenu(
							MidiPort::Mode::Output );
		_it->m_midiPort.m_readablePortsMenu->setModel(
							&_it->m_midiPort );
		_it->m_midiPort.m_writablePortsMenu->setModel(
							&_it->m_midiPort );
		m_midiInputAction = m_midiMenu->addMenu(
					_it->m_midiPort.m_readablePortsMenu );
		m_midiOutputAction = m_midiMenu->addMenu(
					_it->m_midiPort.m_writablePortsMenu );
	}
	else
	{
		m_midiInputAction = m_midiMenu->addAction( "" );
		m_midiOutputAction = m_midiMenu->addAction( "" );
		m_midiInputAction->setCheckable( true );
		m_midiOutputAction->setCheckable( true );
		connect( m_midiInputAction, SIGNAL(changed()), this,
						SLOT(midiInSelected()));
		connect( m_midiOutputAction, SIGNAL(changed()), this,
					SLOT(midiOutSelected()));
		connect( &_it->m_midiPort, SIGNAL(modeChanged()),
				this, SLOT(midiConfigChanged()));
	}

	m_midiInputAction->setText( tr( "Input" ) );
	m_midiOutputAction->setText( tr( "Output" ) );

	QAction *midiRackAction = m_midiMenu->addAction(tr("Open/Close MIDI CC Rack"));
	midiRackAction->setIcon(embed::getIconPixmap("midi_cc_rack"));
	connect(midiRackAction, SIGNAL(triggered()),
		this, SLOT(toggleMidiCCRack()));

	m_activityIndicator = new FadeButton(getTrackSettingsWidget());
	m_activityIndicator->setFixedSize(8, 28);
	m_activityIndicator->show();

	m_recordButton = new QToolButton(getTrackSettingsWidget());
	m_recordButton->setObjectName("recordButton");
	m_recordButton->setText(tr("ARM"));
	m_recordButton->setToolButtonStyle(Qt::ToolButtonTextOnly);
	m_recordButton->setCheckable(false);
	m_recordButton->setFixedSize(RECORD_BUTTON_WIDTH, RECORD_BUTTON_HEIGHT);
	m_recordButton->setAccessibleName(tr("Record MIDI notes"));
	m_recordButton->setToolTip(tr("Arm this instrument track for recording."));
	m_recordButton->setStyleSheet(
		"QToolButton { border: 1px solid palette(mid); border-radius: 3px; padding: 0; font-size: 8px; }"
		"QToolButton[armed=\"true\"] { background-color: rgba(211, 47, 47, 22%); border: 1px solid rgba(211, 47, 47, 55%); }"
		"QToolButton[recording=\"true\"] { background-color: #9e3a3a; color: white; border: 1px solid #c96a6a; }");
	connect(m_recordButton, &QToolButton::clicked, this, &InstrumentTrackView::toggleRecordArm);
	m_recordButton->show();

	auto masterLayout = new QVBoxLayout(getTrackSettingsWidget());
	masterLayout->setContentsMargins(0, 1, 0, 0);
	auto layout = new QHBoxLayout();
	layout->setContentsMargins(0, 0, 0, 0);
	layout->setSpacing(0);
	layout->addWidget(m_tlb);
	layout->addWidget(m_recordButton, 0, Qt::AlignVCenter);
	layout->addWidget(m_mixerChannelNumber);
	layout->addWidget(m_activityIndicator);
	layout->addWidget(m_volumeKnob);
	layout->addWidget(m_panningKnob);
	masterLayout->addLayout(layout);
	masterLayout->addSpacerItem(new QSpacerItem(0, 0, QSizePolicy::Minimum, QSizePolicy::Expanding));

	connect( m_activityIndicator, SIGNAL(pressed()),
				this, SLOT(activityIndicatorPressed()));
	connect( m_activityIndicator, SIGNAL(released()),
				this, SLOT(activityIndicatorReleased()));
	connect( _it, SIGNAL(newNote()),
			 m_activityIndicator, SLOT(activate()));
	connect( _it, SIGNAL(endNote()),
	 		m_activityIndicator, SLOT(noteEnd()));
	connect(getGUI()->mainWindow(), &MainWindow::periodicUpdate, this, &InstrumentTrackView::corruptStateUpdate);
	connect(getGUI()->mainWindow(), &MainWindow::periodicUpdate, this, &InstrumentTrackView::updateRecordingControls);
	connect(Engine::getSong(), &Song::recordingStateChanged, this, &InstrumentTrackView::updateRecordingControls);

	setModel( _it );

	onInstrumentChanged();
	updateRecordingControls();
	m_rowReady = true;
	updateRowWidths();
}




InstrumentTrackView::~InstrumentTrackView()
{
	delete m_window;
	m_window = nullptr;

	delete model()->m_midiPort.m_readablePortsMenu;
	delete model()->m_midiPort.m_writablePortsMenu;
}




void InstrumentTrackView::toggleMidiCCRack()
{
	// Lazy creation: midiCCRackView is only created when accessed the first time.
	// this->model() returns pointer to the InstrumentTrack who owns this InstrumentTrackView.
	if (!m_midiCCRackView)
	{
		m_midiCCRackView = std::unique_ptr<MidiCCRackView>(new MidiCCRackView(this->model()));
	}

	if (m_midiCCRackView->parentWidget()->isVisible())
	{
		m_midiCCRackView->parentWidget()->hide();
	}
	else
	{
		m_midiCCRackView->parentWidget()->show();
		m_midiCCRackView->show();
	}
}




InstrumentTrackWindow* InstrumentTrackView::topLevelInstrumentTrackWindow()
{
	const auto subWindows = getGUI()->mainWindow()->workspace()->subWindowList(QMdiArea::ActivationHistoryOrder);

	for (QMdiSubWindow* sw : subWindows | std::views::reverse)
	{
		if (!sw->widget() || !sw->widget()->isVisible()) { continue; }

		if (auto itw = qobject_cast<InstrumentTrackWindow*>(sw->widget()))
		{
			return itw;
		}
	}

	return nullptr;
}




void InstrumentTrackView::createMixerLine()
{
	int channelIndex = getGUI()->mixerView()->addNewChannel();
	auto channel = Engine::mixer()->mixerChannel(channelIndex);

	channel->m_name = getTrack()->name();
	channel->setColor(getTrack()->color());

	assignMixerLine(channelIndex);
}




void InstrumentTrackView::assignMixerLine(int channelIndex)
{
	model()->mixerChannelModel()->setValue( channelIndex );

	getGUI()->mixerView()->setCurrentMixerChannel(channelIndex);
}



InstrumentTrackWindow * InstrumentTrackView::getInstrumentTrackWindow()
{
	if (!m_window)
	{
		m_window = new InstrumentTrackWindow(this);
	}

	return m_window;
}

void InstrumentTrackView::handleConfigChange(QString cls, QString attr, QString value)
{
	// When one instrument track window mode is turned on,
	// close windows except last opened one.
	if (cls == "ui" && attr == "oneinstrumenttrackwindow" && value.toInt())
	{
		m_tlb->setChecked(m_window && m_window == topLevelInstrumentTrackWindow());
	}
}

void InstrumentTrackView::modelChanged()
{
	TrackView::modelChanged();
	auto st = castModel<InstrumentTrack>();
	m_mixerChannelNumber->setModel(&st->m_mixerChannelModel);
}

void InstrumentTrackView::dragEnterEvent( QDragEnterEvent * _dee )
{
	InstrumentTrackWindow::dragEnterEventGeneric( _dee );
	if( !_dee->isAccepted() )
	{
		TrackView::dragEnterEvent( _dee );
	}
}




void InstrumentTrackView::dropEvent( QDropEvent * _de )
{
	getInstrumentTrackWindow()->dropEvent( _de );
	TrackView::dropEvent( _de );
}




void InstrumentTrackView::resizeEvent( QResizeEvent * _re )
{
	TrackView::resizeEvent( _re );
	updateRowWidths();
}




void InstrumentTrackView::updateRowWidths()
{
	if (!m_rowReady) { return; }

	const bool compact = ConfigManager::inst()->value("ui", "compacttrackbuttons").toInt() == 1;
	m_recordButton->setFixedSize(
		compact ? RECORD_BUTTON_WIDTH_COMPACT : RECORD_BUTTON_WIDTH,
		RECORD_BUTTON_HEIGHT);

	// Compact tracks show the logo only, so a smaller icon keeps it intact
	// when the record button claims part of the narrow row.
	m_tlb->setToolButtonStyle(compact ? Qt::ToolButtonIconOnly : Qt::ToolButtonTextBesideIcon);
	m_tlb->setIconSize(compact ? QSize(16, 16) : QSize(24, 24));

	const int available = compact
		? DEFAULT_SETTINGS_WIDGET_WIDTH_COMPACT
		: DEFAULT_SETTINGS_WIDGET_WIDTH;
	const int controlsWidth = m_recordButton->width()
		+ m_mixerChannelNumber->width()
		+ m_activityIndicator->width()
		+ m_volumeKnob->width()
		+ m_panningKnob->width();
	m_tlb->setFixedWidth(std::clamp(available - controlsWidth,
		TRACK_LABEL_MIN_WIDTH, TRACK_LABEL_MAX_WIDTH));
}




void InstrumentTrackView::onInstrumentChanged()
{
	// Check if an instrument has been loaded, if not disable the track label button to prevent opening an empty instrument window.
	m_tlb->setEnabled(model()->m_instrument != nullptr);
}




void InstrumentTrackView::toggleInstrumentWindow( bool _on )
{
	if (_on && ConfigManager::inst()->value("ui", "oneinstrumenttrackwindow").toInt())
	{
		if (topLevelInstrumentTrackWindow())
		{
			topLevelInstrumentTrackWindow()->m_itv->m_tlb->setChecked(false);
		}
	}

	getInstrumentTrackWindow()->toggleVisibility( _on );
}




void InstrumentTrackView::activityIndicatorPressed()
{
	model()->processInEvent( MidiEvent( MidiNoteOn, 0, DefaultKey, MidiDefaultVelocity ) );
}




void InstrumentTrackView::activityIndicatorReleased()
{
	model()->processInEvent( MidiEvent( MidiNoteOff, 0, DefaultKey, 0 ) );
}





void InstrumentTrackView::midiInSelected()
{
	if( model() )
	{
		model()->m_midiPort.setReadable( m_midiInputAction->isChecked() );
	}
}




void InstrumentTrackView::midiOutSelected()
{
	if( model() )
	{
		model()->m_midiPort.setWritable( m_midiOutputAction->isChecked() );
	}
}




void InstrumentTrackView::midiConfigChanged()
{
	m_midiInputAction->setChecked( model()->m_midiPort.isReadable() );
	m_midiOutputAction->setChecked( model()->m_midiPort.isWritable() );
}




void InstrumentTrackView::toggleRecordArm()
{
	auto* song = Engine::getSong();
	const auto armed = song->recording().isArmed(model());
	song->recording().setArmed(model(), !armed);
	updateRecordingControls();
}




void InstrumentTrackView::updateRecordingControls()
{
	auto* song = Engine::getSong();
	const bool armed = song->recording().isArmed(model());
	const bool capturing = song->recording().isCapturing() && armed;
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
	m_recordButton->setToolTip(armed ? tr("Armed. Start recording from the Song Editor Record button.") :
		tr("Arm this instrument track for recording."));
	m_recordButton->setEnabled(true);
}




//FIXME: This is identical to SampleTrackView::createMixerMenu
QMenu * InstrumentTrackView::createMixerMenu(QString title, QString newMixerLabel)
{
	int channelIndex = model()->mixerChannelModel()->value();

	MixerChannel *mixerChannel = Engine::mixer()->mixerChannel( channelIndex );

	// If title allows interpolation, pass channel index and name
	if ( title.contains( "%2" ) )
	{
		title = title.arg( channelIndex ).arg( mixerChannel->m_name );
	}

	auto mixerMenu = new QMenu(title);

	mixerMenu->addAction( newMixerLabel, this, SLOT(createMixerLine()));
	mixerMenu->addSeparator();

	for (int i = 0; i < Engine::mixer()->numChannels(); ++i)
	{
		MixerChannel * currentChannel = Engine::mixer()->mixerChannel( i );

		if ( currentChannel != mixerChannel )
		{
			auto index = currentChannel->index();
			QString label = tr( "%1: %2" ).arg(index).arg(currentChannel->m_name);
			mixerMenu->addAction(label, [this, index](){
				assignMixerLine(index);
			});
		}
	}

	return mixerMenu;
}

QPixmap InstrumentTrackView::determinePixmap(InstrumentTrack* instrumentTrack)
{
	if (instrumentTrack)
	{
		Instrument* instrument = instrumentTrack->instrument();

		if (instrument && instrument->descriptor())
		{
			const PixmapLoader* pl = instrument->key().isValid()
				? instrument->key().logo()
				: instrument->descriptor()->logo;

			if (pl)
			{
				return pl->pixmap();
			}
		}
	}

	return embed::getIconPixmap("instrument_track");
}

void InstrumentTrackView::corruptStateUpdate()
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


} // namespace mxm::gui
