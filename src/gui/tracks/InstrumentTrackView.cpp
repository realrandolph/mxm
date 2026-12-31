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
#include <QLabel>
#include <QMdiArea>
#include <QMdiSubWindow>
#include <QMenu>
#include <QSpacerItem>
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
#include "MixerChannelLcdSpinBox.h"
#include "RecordButton.h"
#include "Song.h"
#include "TrackLabelButton.h"
#include "UiTheme.h"
#include "embed.h"


namespace mxm::gui
{

InstrumentTrackView::InstrumentTrackView( InstrumentTrack * _it, TrackContainerView* tcv ) :
	TrackView( _it, tcv ),
	m_window( nullptr ),
	m_lastPos( -1, -1 )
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

	const bool compact = ConfigManager::inst()->value("ui", "compacttrackbuttons").toInt() == 1;
	const int gap = compact ? TRACK_CONTROL_GAP_COMPACT : TRACK_CONTROL_GAP;

	m_recordButton = createRecordButton(_it, getTrackSettingsWidget(),
		tr("Record MIDI notes"), tr("Arm this instrument track for recording."),
		[this] { updateRecordingControls(); });
	m_recordButton->setFixedSize(compact ? TRACK_RECORD_BUTTON_WIDTH_COMPACT : TRACK_RECORD_BUTTON_WIDTH, 18);
	m_recordButton->show();

	auto masterLayout = new QVBoxLayout(getTrackSettingsWidget());
	masterLayout->setContentsMargins(TRACK_SETTINGS_LEFT_MARGIN, 1, TRACK_SETTINGS_LEFT_MARGIN, 0);
	masterLayout->setSpacing(0);
	auto layout = new QHBoxLayout();
	layout->setContentsMargins(0, 0, 0, 0);
	layout->setSpacing(0);
	m_pluginStatusBadge = new QLabel(getTrackSettingsWidget());
	m_pluginStatusBadge->setFixedSize(18, 18);
	m_pluginStatusBadge->setAlignment(Qt::AlignCenter);
	m_pluginStatusBadge->setFont(theme::microLegendFont(font()));
	m_pluginStatusBadge->hide();
	updatePluginStatusBadge();

	layout->addWidget(m_tlb, 0, Qt::AlignVCenter);
	layout->addSpacing(gap);
	layout->addWidget(m_pluginStatusBadge, 0, Qt::AlignVCenter);
	layout->addSpacing(gap);
	layout->addWidget(m_recordButton, 0, Qt::AlignVCenter);
	layout->addSpacing(gap);
	layout->addWidget(m_mixerChannelNumber, 0, Qt::AlignVCenter);
	if (!compact) { layout->addSpacing(2); }
	layout->addWidget(m_activityIndicator, 0, Qt::AlignVCenter);
	if (!compact) { layout->addSpacing(2); }
	layout->addWidget(m_volumeKnob, 0, Qt::AlignVCenter);
	layout->addWidget(m_panningKnob, 0, Qt::AlignVCenter);
	layout->addStretch(1);
	masterLayout->addLayout(layout);
	masterLayout->addSpacerItem(new QSpacerItem(0, 0, QSizePolicy::Minimum, QSizePolicy::Expanding));

	connect( m_activityIndicator, SIGNAL(pressed()),
				this, SLOT(activityIndicatorPressed()));
	connect( m_activityIndicator, SIGNAL(released()),
				this, SLOT(activityIndicatorReleased()));
	connect( _it, SIGNAL(newNote()),
			 m_activityIndicator, SLOT(activate()), Qt::QueuedConnection);
	connect( _it, SIGNAL(endNote()),
	 		m_activityIndicator, SLOT(noteEnd()), Qt::QueuedConnection);
	connect(getGUI()->mainWindow(), &MainWindow::periodicUpdate, this, &InstrumentTrackView::corruptStateUpdate);
	connect(getGUI()->mainWindow(), &MainWindow::periodicUpdate, this, &InstrumentTrackView::updateRecordingControls);
	connect(Engine::getSong(), &Song::recordingStateChanged, this, &InstrumentTrackView::updateRecordingControls);

	setModel( _it );

	onInstrumentChanged();
	updateRecordingControls();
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




void InstrumentTrackView::onInstrumentChanged()
{
	// Check if an instrument has been loaded, if not disable the track label button to prevent opening an empty instrument window.
	m_tlb->setEnabled(model()->m_instrument != nullptr);
	updatePluginStatusBadge();
}

void InstrumentTrackView::updatePluginStatusBadge()
{
	if (!m_pluginStatusBadge || !model()) { return; }

	const auto state = model()->pluginLoadState();
	if (state == InstrumentTrack::PluginLoadState::Ok)
	{
		m_pluginStatusBadge->hide();
		m_pluginStatusBadge->setToolTip(QString());
		m_pluginStatusBadge->setAccessibleName(QString());
		return;
	}

	const bool excluded = (state == InstrumentTrack::PluginLoadState::Excluded);
	const theme::SemanticState semState = excluded
		? theme::SemanticState::Error
		: theme::SemanticState::Warning;
	const char* iconName = excluded ? "cancel" : "uhoh";
	const QPixmap icon = embed::getIconPixmap(iconName, 14, 14);
	if (!icon.isNull())
	{
		m_pluginStatusBadge->setPixmap(icon);
	}
	else
	{
		m_pluginStatusBadge->setText(excluded ? QStringLiteral("×") : QStringLiteral("!"));
	}

	m_pluginStatusBadge->setStyleSheet(QStringLiteral(
		"background: %1; border: 1px solid %2; border-radius: 3px;")
		.arg(theme::cssColor(theme::recessedBg()),
			theme::cssColor(theme::semanticColor(semState))));
	const QString detail = model()->pluginStatusDetail().isEmpty()
		? (excluded
			? tr("Plugin excluded (blocked for stability).")
			: tr("Plugin not installed or could not be loaded."))
		: model()->pluginStatusDetail();
	m_pluginStatusBadge->setToolTip(detail);
	m_pluginStatusBadge->setAccessibleName(excluded
		? tr("Plugin excluded")
		: tr("Plugin missing"));
	m_pluginStatusBadge->show();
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




void InstrumentTrackView::updateRecordingControls()
{
	updateRecordButton(m_recordButton, model());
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
