/*
 * SampleTrackWindow.cpp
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

#include "SampleTrackWindow.h"

#include <QCloseEvent>
#include <QCheckBox>
#include <QComboBox>
#include <QFormLayout>
#include <QGridLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QSignalBlocker>
#include <QVBoxLayout>

#include "AudioEngine.h"
#include "AutomatableButton.h"
#include "ComboBox.h"
#include "Engine.h"
#include "EffectRackView.h"
#include "embed.h"
#include "GuiApplication.h"
#include "Knob.h"
#include "MainWindow.h"
#include "MixerChannelLcdSpinBox.h"
#include "SampleTrackView.h"
#include "Song.h"
#include "SubWindow.h"
#include "SurroundPannerWidget.h"
#include "TrackLabelButton.h"

namespace mxm::gui
{


SampleTrackWindow::SampleTrackWindow(SampleTrackView* stv)
	: QWidget{}
	, ModelView{nullptr, this}
	, m_track{stv->model()}
	, m_stv{stv}
{
	// init own layout + widgets
	setFocusPolicy(Qt::StrongFocus);
	auto vlayout = new QVBoxLayout(this);
	vlayout->setContentsMargins(0, 0, 0, 0);
	vlayout->setSpacing(0);

	auto generalSettingsWidget = new QWidget(this);
	auto generalSettingsLayout = new QVBoxLayout(generalSettingsWidget);

	auto nameWidget = new QWidget(generalSettingsWidget);
	auto nameLayout = new QHBoxLayout(nameWidget);
	nameLayout->setContentsMargins(0, 0, 0, 0);
	nameLayout->setSpacing(2);

	// setup line edit for changing sample track name
	m_nameLineEdit = new QLineEdit;
	connect(m_nameLineEdit, SIGNAL(textChanged(const QString&)),
				this, SLOT(textChanged(const QString&)));

	m_nameLineEdit->setSizePolicy(QSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred));
	nameLayout->addWidget(m_nameLineEdit);


	generalSettingsLayout->addWidget(nameWidget);

	auto basicControlsLayout = new QGridLayout;
	basicControlsLayout->setHorizontalSpacing(3);
	basicControlsLayout->setVerticalSpacing(0);
	basicControlsLayout->setContentsMargins(0, 0, 0, 0);

	QString labelStyleSheet = "font-size: 10px;";
	Qt::Alignment labelAlignment = Qt::AlignHCenter | Qt::AlignTop;
	Qt::Alignment widgetAlignment = Qt::AlignHCenter | Qt::AlignCenter;
	
	auto soloMuteLayout = new QVBoxLayout();
	soloMuteLayout->setContentsMargins(0, 0, 2, 0);
	soloMuteLayout->setSpacing(2);

	m_muteBtn = new AutomatableButton(this, tr("Mute"));
	m_muteBtn->setModel(&m_track->m_mutedModel);
	m_muteBtn->setObjectName("btn-mute");
	m_muteBtn->setCheckable(true);
	m_muteBtn->setToolTip(tr("Mute this sample track"));
	soloMuteLayout->addWidget(m_muteBtn, 0, widgetAlignment);

	m_soloBtn = new AutomatableButton(this, tr("Solo"));
	m_soloBtn->setModel(&m_track->m_soloModel);
	m_soloBtn->setObjectName("btn-solo");
	m_soloBtn->setCheckable(true);
	m_soloBtn->setToolTip(tr("Solo this sample track"));
	soloMuteLayout->addWidget(m_soloBtn, 0, widgetAlignment);

	basicControlsLayout->addLayout(soloMuteLayout, 0, 0, 2, 1, widgetAlignment);

	// set up volume knob
	m_volumeKnob = new VolumeKnob(KnobType::Bright26, nullptr, tr("Sample volume"));
	m_volumeKnob->setHintText(tr("Volume:"), "%");

	basicControlsLayout->addWidget(m_volumeKnob, 0, 1);
	basicControlsLayout->setAlignment(m_volumeKnob, widgetAlignment);

	auto label = new QLabel(tr("VOL"), this);
	label->setStyleSheet(labelStyleSheet);
	basicControlsLayout->addWidget(label, 1, 1);
	basicControlsLayout->setAlignment(label, labelAlignment);

	// set up panning knob
	m_panningKnob = new Knob(KnobType::Bright26, nullptr, tr("Panning"));
	m_panningKnob->setHintText(tr("Panning:"), "");

	basicControlsLayout->addWidget(m_panningKnob, 0, 2);
	basicControlsLayout->setAlignment(m_panningKnob, widgetAlignment);

	label = new QLabel(tr("PAN"),this);
	label->setStyleSheet(labelStyleSheet);
	basicControlsLayout->addWidget(label, 1, 2);
	basicControlsLayout->setAlignment(label, labelAlignment);

	basicControlsLayout->setColumnStretch(3, 1);

	// Output channel layout (mono through surround). Multichannel clips are
	// preserved natively when this track bus has a matching layout.
	m_channelLayoutComboBox = new ComboBox(this, tr("Output channel layout"));
	m_channelLayoutComboBox->setFixedWidth(82);
	m_channelLayoutComboBox->setToolTip(tr("Output channel layout of this sample track"));
	basicControlsLayout->addWidget(m_channelLayoutComboBox, 0, 3);
	basicControlsLayout->setAlignment(m_channelLayoutComboBox, widgetAlignment);

	label = new QLabel(tr("OUT"), this);
	label->setStyleSheet(labelStyleSheet);
	basicControlsLayout->addWidget(label, 1, 3);
	basicControlsLayout->setAlignment(label, labelAlignment);

	// setup spinbox for selecting Mixer-channel
	m_mixerChannelNumber = new MixerChannelLcdSpinBox(2, nullptr, tr("Mixer channel"), m_stv);

	basicControlsLayout->addWidget(m_mixerChannelNumber, 0, 4);
	basicControlsLayout->setAlignment(m_mixerChannelNumber, widgetAlignment);

	label = new QLabel(tr("CHAN"), this);
	label->setStyleSheet(labelStyleSheet);
	basicControlsLayout->addWidget(label, 1, 4);
	basicControlsLayout->setAlignment(label, labelAlignment);

	generalSettingsLayout->addLayout(basicControlsLayout);

	m_surroundPanner = new SurroundPannerWidget(generalSettingsWidget);
	m_surroundPanner->hide();
	generalSettingsLayout->addWidget(m_surroundPanner);

	auto recordingControlsLayout = new QFormLayout;
	recordingControlsLayout->setContentsMargins(0, 2, 0, 0);
	recordingControlsLayout->setHorizontalSpacing(6);
	recordingControlsLayout->setVerticalSpacing(2);

	m_inputSourceComboBox = new QComboBox(this);
	m_inputSourceComboBox->setObjectName("inputSourceComboBox");
	recordingControlsLayout->addRow(tr("Input"), m_inputSourceComboBox);

	m_inputStatusLabel = new QLabel(this);
	m_inputStatusLabel->setObjectName("inputStatusLabel");
	m_inputStatusLabel->setStyleSheet(labelStyleSheet);
	m_inputStatusLabel->setWordWrap(true);
	recordingControlsLayout->addRow(QString{}, m_inputStatusLabel);

	m_recordChannelComboBox = new QComboBox(this);
	m_recordChannelComboBox->setObjectName("recordChannelComboBox");
	m_recordChannelComboBox->addItem(tr("All channels (Auto)"), 0);
	m_recordChannelComboBox->addItem(tr("Left channel only"), 1);
	m_recordChannelComboBox->addItem(tr("Right channel only"), 2);
	m_recordChannelComboBox->setToolTip(tr("Choose which output channel receives the audio input. Auto preserves the input layout, duplicating mono input to both channels."));
	recordingControlsLayout->addRow(tr("Record to"), m_recordChannelComboBox);

	m_inputMonitoringCheckBox = new QCheckBox(tr("Monitor input"), this);
	m_inputMonitoringCheckBox->setObjectName("inputMonitoringCheckBox");
	m_inputMonitoringCheckBox->setToolTip(tr("Send live input to this track while recording"));
	recordingControlsLayout->addRow(QString{}, m_inputMonitoringCheckBox);
	generalSettingsLayout->addLayout(recordingControlsLayout);

	connect(m_inputSourceComboBox, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int index) {
		const auto sourceId = m_inputSourceComboBox->itemData(index).toString();
		if (!sourceId.isEmpty())
		{
			m_track->setInputAssignment(sourceId);
		}
	});
	connect(m_recordChannelComboBox, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int index) {
		m_track->setRecordChannel(m_recordChannelComboBox->itemData(index).toInt());
	});
	connect(m_inputMonitoringCheckBox, &QCheckBox::toggled, this, [this](bool enabled) {
		m_track->setInputMonitoring(enabled);
	});

	if (auto* engine = Engine::audioEngine())
	{
		connect(engine, &AudioEngine::audioDeviceChanged, this,
			[this](bool input, const QString&, const QString&, bool) {
				if (input)
				{
					refreshInputSources();
				}
			}, Qt::QueuedConnection);
		connect(engine, &AudioEngine::inputSourcesChanged, this,
			&SampleTrackWindow::refreshInputSources, Qt::QueuedConnection);
	}

	m_effectRack = new EffectRackView(stv->model()->audioBusHandle()->effects());
	m_effectRack->setFixedSize(EffectRackView::DEFAULT_WIDTH, 242);

	vlayout->addWidget(generalSettingsWidget);
	vlayout->addWidget(m_effectRack);


	setModel(stv->model());

	QMdiSubWindow * subWin = getGUI()->mainWindow()->addWindowedWidget(this);
	Qt::WindowFlags flags = subWin->windowFlags();
	flags |= Qt::MSWindowsFixedSizeDialogHint;  // resizing is disabled regardless, this makes SubWindow hide related actions
	flags &= ~Qt::WindowMaximizeButtonHint;
	subWin->setWindowFlags(flags);

	// better than `setFixedSize` because it still responds to layout changes
	layout()->setSizeConstraint(QLayout::SetFixedSize);

	setWindowIcon(embed::getIconPixmap("sample_track"));
	subWin->hide();
}


void SampleTrackWindow::setSampleTrackView(SampleTrackView* tv)
{
	if(m_stv && tv)
	{
		m_stv->m_tlb->setChecked(false);
	}

	m_stv = tv;
}



void SampleTrackWindow::modelChanged()
{
	m_track = castModel<SampleTrack>();

	m_nameLineEdit->setText(m_track->name());

	m_track->disconnect(SIGNAL(nameChanged()), this);
	m_track->disconnect(SIGNAL(inputAssignmentChanged()), this);

	connect(m_track, SIGNAL(nameChanged()),
			this, SLOT(updateName()));
	connect(m_track, &SampleTrack::inputAssignmentChanged,
			this, &SampleTrackWindow::refreshInputSources);

	m_volumeKnob->setModel(&m_track->m_volumeModel);
	m_panningKnob->setModel(&m_track->m_panningModel);
	m_mixerChannelNumber->setModel(&m_track->m_mixerChannelModel);
	m_channelLayoutComboBox->setModel(m_track->channelLayoutModel());
	connect(m_track->channelLayoutModel(), &ComboBoxModel::dataChanged,
		this, &SampleTrackWindow::updateSurroundPanner, Qt::UniqueConnection);
	m_surroundPanner->setModels(&m_track->m_panningModel,
		&m_track->m_surroundFrontBackModel, &m_track->m_lfeSendModel);
	updateSurroundPanner();
	{
		const QSignalBlocker blocker(m_recordChannelComboBox);
		auto recordIndex = m_recordChannelComboBox->findData(m_track->recordChannel());
		if (recordIndex < 0)
		{
			m_track->setRecordChannel(0);
			recordIndex = m_recordChannelComboBox->findData(0);
		}
		m_recordChannelComboBox->setCurrentIndex(recordIndex);
	}
	{
		const QSignalBlocker blocker(m_inputMonitoringCheckBox);
		m_inputMonitoringCheckBox->setChecked(m_track->isInputMonitoring());
	}

	refreshInputSources();

	updateName();
}



void SampleTrackWindow::updateSurroundPanner()
{
	if (!m_track || !m_surroundPanner) { return; }
	const auto& layout = m_track->channelLayout();
	m_surroundPanner->setChannelLayout(layout);
	m_surroundPanner->setVisible(layout.channels() > DEFAULT_CHANNELS);
}


void SampleTrackWindow::refreshInputSources()
{
	const auto sources = m_track->availableInputSources();
	const auto savedId = m_track->inputSourceId().trimmed().isEmpty()
		? QStringLiteral("system-default")
		: m_track->inputSourceId().trimmed();

	const QSignalBlocker blocker(m_inputSourceComboBox);
	m_inputSourceComboBox->clear();
	m_inputSourceComboBox->addItem(tr("No input selected"), QStringLiteral("none"));
	int selectedIndex = savedId == QStringLiteral("none") ? 0 : -1;
	for (const auto& source : sources)
	{
		m_inputSourceComboBox->addItem(source.displayName, source.id);
		if (selectedIndex < 0 && source.id == savedId)
		{
			selectedIndex = m_inputSourceComboBox->count() - 1;
		}
	}

	if (sources.empty())
	{
		m_inputSourceComboBox->addItem(tr("No capture inputs available"));
		if (selectedIndex < 0) { selectedIndex = 0; }
	}
	else if (selectedIndex < 0)
	{
		m_inputSourceComboBox->addItem(tr("Unavailable: %1").arg(savedId), savedId);
		selectedIndex = m_inputSourceComboBox->count() - 1;
	}

	m_inputSourceComboBox->setCurrentIndex(selectedIndex);
	m_inputSourceComboBox->setEnabled(!sources.empty());
	updateInputStatus();
}



void SampleTrackWindow::updateInputStatus()
{
	const auto status = m_track->inputAssignmentStatus();
	m_inputStatusLabel->setText(status);
	m_inputStatusLabel->setVisible(!status.isEmpty());
	m_inputSourceComboBox->setToolTip(status.isEmpty()
		? tr("Choose the capture input used when recording this track")
		: status);
}




void SampleTrackWindow::updateName()
{
	setWindowTitle(m_track->name().length() > 25 ? (m_track->name().left(24) + "...") : m_track->name());

	if(m_nameLineEdit->text() != m_track->name())
	{
		m_nameLineEdit->setText(m_track->name());
	}
}



void SampleTrackWindow::textChanged(const QString& new_name)
{
	m_track->setName(new_name);
	Engine::getSong()->setModified();
}



void SampleTrackWindow::toggleVisibility(bool on)
{
	if(on)
	{
		show();
		parentWidget()->show();
		parentWidget()->raise();
	}
	else
	{
		parentWidget()->hide();
	}
}




void SampleTrackWindow::closeEvent(QCloseEvent* ce)
{
	m_stv->setFocus();
	m_stv->m_tlb->setChecked(false);
}



void SampleTrackWindow::saveSettings(QDomDocument& doc, QDomElement& element)
{
	MainWindow::saveWidgetState(this, element);
}



void SampleTrackWindow::loadSettings(const QDomElement& element)
{
	MainWindow::restoreWidgetState(this, element);
	if(isVisible())
	{
		m_stv->m_tlb->setChecked(true);
	}
}


} // namespace mxm::gui
