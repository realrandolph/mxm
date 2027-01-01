/*
 * SetupDialog.cpp - dialog for setting up MXM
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

#include <QCheckBox>
#include <QComboBox>
#include <QFileInfo>
#include <QGroupBox>
#include <QImageReader>
#include <QLabel>
#include <QLayout>
#include <QLineEdit>
#include <QListWidget>
#include <QPushButton>
#include <QScrollArea>
#include <QSet>

#include <algorithm>
#include <vector>

#include "AudioEngine.h"
#include "embed.h"
#include "Engine.h"
#include "FileDialog.h"
#include "MainWindow.h"
#include "MidiSetupWidget.h"
#include "MultiFolderDialog.h"
#include "PluginCatalog.h"
#include "ProjectJournal.h"
#include "SetupDialog.h"
#include "TabBar.h"
#include "TabButton.h"
#include "TimeLineWidget.h"
#include "UiTheme.h"

// Platform-specific audio-interface classes.
#include "AudioAlsa.h"
#include "AudioAlsaSetupWidget.h"
#include "AudioDummy.h"
#include "AudioJack.h"
#include "AudioPortAudio.h"
#include "AudioPulseAudio.h"
#include "AudioSdl.h"
#include "AudioSndio.h"

// Platform-specific midi-interface classes.
#include "MidiAlsaRaw.h"
#include "MidiAlsaSeq.h"
#include "MidiApple.h"
#include "MidiDummy.h"
#include "MidiJack.h"
#include "MidiSndio.h"
#include "MidiWinMM.h"

namespace mxm::gui
{

constexpr int BUFFERSIZE_RESOLUTION = 32;

int settingInt(const char* cls, const char* key, const QString& def = {})
{
	return ConfigManager::inst()->value(cls, key, def).toInt();
}

inline void labelWidget(QWidget * w, const QString & txt)
{
	auto title = new QLabel(txt, w);
	QFont f = title->font();
	f.setBold(true);
	title->setFont(f);

	QBoxLayout * boxLayout = dynamic_cast<QBoxLayout *>(w->layout());
	assert(boxLayout);

	boxLayout->addWidget(title);
}

namespace
{

QString appendUniqueCommaPaths(const QString& existingList, const QStringList& chosen)
{
	QStringList updated;
	QSet<QString> seen;
	const auto appendPath = [&](const QString& raw)
	{
		const QString trimmed = raw.trimmed();
		if (trimmed.isEmpty()) { return; }
		const QString converted = QDir::fromNativeSeparators(trimmed);
		const QString key = WorkstationPaths::canonicalDedupeKey(converted);
		if (seen.contains(key)) { return; }
		seen.insert(key);
		updated.append(converted);
	};
	for (const QString& part : existingList.split(QLatin1Char(','), Qt::SkipEmptyParts))
	{
		appendPath(part);
	}
	for (const QString& path : chosen)
	{
		appendPath(path);
	}
	return updated.join(QLatin1Char(','));
}

QListWidgetItem* addAdditionalPathItem(QListWidget* listWidget, const QString& path)
{
	auto* item = new QListWidgetItem(QDir::toNativeSeparators(path), listWidget);
	item->setData(Qt::UserRole, path);
	return item;
}

void appendAdditionalPaths(QListWidget* listWidget, LibraryCategory category,
	const QStringList& chosen)
{
	QSet<QString> keys;
	for (int i = 0; i < listWidget->count(); ++i)
	{
		keys.insert(WorkstationPaths::canonicalDedupeKey(
			listWidget->item(i)->data(Qt::UserRole).toString()));
	}
	for (const QString& chosenPath : chosen)
	{
		const QString normalized = WorkstationPaths::normalizeSearchPath(category, chosenPath);
		if (normalized.isEmpty()) { continue; }
		const QString key = WorkstationPaths::canonicalDedupeKey(normalized);
		if (keys.contains(key)) { continue; }
		keys.insert(key);
		addAdditionalPathItem(listWidget, normalized);
	}
}

} // namespace

SetupDialog::SetupDialog(ConfigTab tab_to_open, QWidget* parent) :
	QDialog(parent),
	m_tooltips(!settingInt("tooltips", "disabled")),
	m_displayWaveform(settingInt("ui", "displaywaveform", "1") != 0),
	m_printNoteLabels(settingInt("ui", "printnotelabels")),
	m_showFaderTicks(settingInt("ui", "showfaderticks")),
	m_compactTrackButtons(settingInt("ui", "compacttrackbuttons")),
	m_oneInstrumentTrackWindow(settingInt("ui", "oneinstrumenttrackwindow")),
	m_sideBarOnRight(settingInt("ui", "sidebaronright")),
	m_letPreviewsFinish(settingInt("ui", "letpreviewsfinish")),
	m_soloLegacyBehavior(settingInt("app", "sololegacybehavior", "0")),
	m_trackDeletionWarning(settingInt("ui", "trackdeletionwarning", "1")),
	m_mixerChannelDeletionWarning(settingInt("ui", "mixerchanneldeletionwarning", "1")),
	m_MMPZ(!settingInt("app", "nommpz")),
	m_disableBackup(!settingInt("app", "disablebackup")),
	m_openLastProject(settingInt("app", "openlastproject")),
	m_detachBehavior{ConfigManager::inst()->value("ui", "detachbehavior", "show")},
	m_loopMarkerMode{ConfigManager::inst()->value("app", "loopmarkermode", "dual")},
	m_autoScroll(ConfigManager::inst()->value("ui", "autoscroll", "stepped")),
	m_lang(ConfigManager::inst()->value("app", "language")),
	m_saveInterval(settingInt("ui", "saveinterval") < 1 ?
			MainWindow::DEFAULT_SAVE_INTERVAL_MINUTES : settingInt("ui", "saveinterval")),
	m_enableAutoSave(settingInt("ui", "enableautosave", "1")),
	m_enableRunningAutoSave(settingInt("ui", "enablerunningautosave", "0")),
	m_smoothScroll(settingInt("ui", "smoothscroll")),
	m_animateAFP(settingInt("ui", "animateafp", "1")),
	m_vstAlwaysOnTop(settingInt("ui", "vstalwaysontop")),
	m_disableAutoQuit(settingInt("ui", "disableautoquit", "1")),
	m_bufferSize(settingInt("audioengine", "framesperaudiobuffer", QString::number(DEFAULT_BUFFER_SIZE))),
	m_mixSanitization(settingInt("audioengine", "sanitizemix", "1")),
	m_sampleRateAuto(settingInt("audioengine", "samplerateauto", "1")),
	m_sampleRate(settingInt("audioengine", "samplerate")),
	m_midiAutoQuantize(settingInt("midi", "autoquantize", "0") != 0),
	m_workingDir(QDir::toNativeSeparators(ConfigManager::inst()->workingDir())),
	m_vstDir(QDir::toNativeSeparators(ConfigManager::inst()->vstDir())),
	m_ladspaDir(QDir::toNativeSeparators(ConfigManager::inst()->ladspaDir())),
	m_gigDir(QDir::toNativeSeparators(ConfigManager::inst()->gigDir())),
	m_sf2Dir(QDir::toNativeSeparators(ConfigManager::inst()->sf2Dir())),
#ifdef MXM_HAVE_FLUIDSYNTH
	m_sf2File(QDir::toNativeSeparators(ConfigManager::inst()->sf2File())),
#endif
	m_themeDir(QDir::toNativeSeparators(ConfigManager::inst()->themeDir())),
	m_backgroundPicFile(QDir::toNativeSeparators(ConfigManager::inst()->backgroundPicFile()))
{
	setWindowIcon(embed::getIconPixmap("setup_general"));
	setWindowTitle(tr("Settings"));
	setWindowFlag(Qt::WindowContextHelpButtonHint, false);
	setModal(true);

	Engine::projectJournal()->setJournalling(false);

	// Main widget.
	auto main_w = new QWidget(this);

	// Vertical layout.
	auto vlayout = new QVBoxLayout(this);
	vlayout->setSpacing(theme::SpaceMD);
	vlayout->setContentsMargins(theme::SpaceMD, theme::SpaceMD, theme::SpaceMD, theme::SpaceMD);

	// Horizontal layout.
	auto hlayout = new QHBoxLayout(main_w);
	hlayout->setSpacing(theme::SpaceMD);
	hlayout->setContentsMargins(0, 0, 0, 0);

	// Tab bar for the main tabs.
	m_tabBar = new TabBar(main_w, QBoxLayout::TopToBottom);
	m_tabBar->setExclusive(true);
	m_tabBar->setMinimumWidth(104);

	// Settings widget.
	auto settings_w = new QWidget(main_w);

	QVBoxLayout * settingsLayout = new QVBoxLayout(settings_w);
	settingsLayout->setContentsMargins(0, 0, 0, 0);
	settingsLayout->setSpacing(theme::SpaceSM);

	// General widget.
	auto general_w = new QWidget(settings_w);
	auto general_layout = new QVBoxLayout(general_w);
	general_layout->setSpacing(theme::SpaceMD);
	general_layout->setContentsMargins(0, 0, 0, 0);
	labelWidget(general_w, tr("General"));

	// General scroll area.
	auto generalScroll = new QScrollArea(general_w);
	generalScroll->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
	generalScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

	// General controls widget.
	auto generalControls = new QWidget(general_w);

	// Path selectors layout.
	auto generalControlsLayout = new QVBoxLayout;
	generalControlsLayout->setSpacing(theme::SpaceMD);
	generalControlsLayout->setContentsMargins(0, 0, theme::SpaceXS, 0);

	auto addCheckBox = [this](const QString& text, QWidget* parent, QBoxLayout* layout,
		bool* value, bool restart) -> QCheckBox* {
		auto* checkBox = new QCheckBox(text, parent);
		checkBox->setChecked(*value);
		connect(checkBox, &QCheckBox::toggled, this, [this, value, restart](bool on) {
			*value = on;
			if (restart) { showRestartWarning(); }
		});
		if (layout) { layout->addWidget(checkBox); }
		return checkBox;
	};

	// Interface group.
	QGroupBox * guiGroupBox = new QGroupBox(tr("Interface"), generalControls);
	QVBoxLayout * guiGroupLayout = new QVBoxLayout(guiGroupBox);

	addCheckBox(tr("Enable tooltips"), guiGroupBox, guiGroupLayout, &m_tooltips, true);
	addCheckBox(tr("Enable master oscilloscope by default"), guiGroupBox, guiGroupLayout, &m_displayWaveform, true);
	addCheckBox(tr("Enable all note labels in piano roll"), guiGroupBox, guiGroupLayout, &m_printNoteLabels, false);
	addCheckBox(tr("Show fader ticks"), guiGroupBox, guiGroupLayout, &m_showFaderTicks, false);
	addCheckBox(tr("Enable compact track buttons"), guiGroupBox, guiGroupLayout, &m_compactTrackButtons, true);
	addCheckBox(tr("Show only one instrument window at a time"), guiGroupBox, guiGroupLayout, &m_oneInstrumentTrackWindow, true);
	addCheckBox(tr("Show sidebar on the right-hand side"), guiGroupBox, guiGroupLayout, &m_sideBarOnRight, true);
	addCheckBox(tr("Let sample previews continue when mouse is released"), guiGroupBox, guiGroupLayout, &m_letPreviewsFinish, false);
	addCheckBox(tr("Mute automation when soloing a track"), guiGroupBox, guiGroupLayout, &m_soloLegacyBehavior, false);
	addCheckBox(tr("Show warning when deleting tracks"), guiGroupBox, guiGroupLayout, &m_trackDeletionWarning, false);
	addCheckBox(tr("Show warning when deleting a mixer channel that is in use"), guiGroupBox, guiGroupLayout,
		&m_mixerChannelDeletionWarning, false);

	auto addCombo = [this, guiGroupBox, guiGroupLayout](const QString& label, const QString& current,
		QString* target, const QList<QPair<QString, QString>>& items) {
		auto* combo = new QComboBox{guiGroupBox};
		for (const auto& item : items) { combo->addItem(item.first, item.second); }
		combo->setCurrentIndex(combo->findData(current));
		connect(combo, qOverload<int>(&QComboBox::currentIndexChanged), this,
			[combo, target] { *target = combo->currentData().toString(); });
		guiGroupLayout->addWidget(new QLabel{label, guiGroupBox});
		guiGroupLayout->addWidget(combo);
	};
	addCombo(tr("Detached window behavior"), m_detachBehavior, &m_detachBehavior, {
		{tr("Attach and show when closed"), "show"},
		{tr("Attach and hide when closed"), "hide"},
		{tr("Always detached"), "detached"},
	});
	addCombo(tr("Loop edit mode"), m_loopMarkerMode, &m_loopMarkerMode, {
		{tr("Dual-button"), "dual"},
		{tr("Grab closest"), "closest"},
		{tr("Handles"), "handles"},
	});
	addCombo(tr("Default Autoscroll Mode"), m_autoScroll, &m_autoScroll, {
		{tr("Disabled"), TimeLineWidget::AutoScrollDisabledString},
		{tr("Stepped (Scroll once the playhead goes out of view)"), TimeLineWidget::AutoScrollSteppedString},
		{tr("Continuous (Scroll constantly to keep the playhead in the center)"), TimeLineWidget::AutoScrollContinuousString},
	});

	generalControlsLayout->addWidget(guiGroupBox);

	// Projects group.
	QGroupBox * projectsGroupBox = new QGroupBox(tr("Projects"), generalControls);
	QVBoxLayout * projectsGroupLayout = new QVBoxLayout(projectsGroupBox);

	addCheckBox(tr("Compress project files by default"), projectsGroupBox, projectsGroupLayout, &m_MMPZ, true);
	addCheckBox(tr("Create a backup file when saving a project"), projectsGroupBox, projectsGroupLayout, &m_disableBackup, false);
	addCheckBox(tr("Reopen last project on startup"), projectsGroupBox, projectsGroupLayout, &m_openLastProject, false);

	generalControlsLayout->addWidget(projectsGroupBox);

	// Language group.
	QGroupBox * languageGroupBox = new QGroupBox(tr("Language"), generalControls);
	QVBoxLayout * languageGroupLayout = new QVBoxLayout(languageGroupBox);

	auto changeLang = new QComboBox(languageGroupBox);
	languageGroupLayout->addWidget(changeLang);

	QStringList languages;
	QDir dir(ConfigManager::inst()->localeDir());
	QStringList fileNames = dir.entryList(QStringList("*.qm"));
	for (QString fileName : fileNames)
	{
		// Extract ISO-639 language code from filename
		fileName.truncate(fileName.lastIndexOf('.'));
		// Skip invalid language codes
		QLocale locale(fileName);
		if (locale.language() == QLocale::C) { continue; }
		// Display the native language name or fallback to the English name
		QString langName = locale.nativeLanguageName();
		if (langName.isEmpty()) { langName = QLocale::languageToString(locale.language()); }
		languages.append(fileName);
		changeLang->addItem(langName);
	}

	// If language unset, fallback to system language when available.
	if (m_lang == "")
	{
		const QString tmp = QLocale::system().name().left(2);
		m_lang = languages.contains(tmp) ? tmp : QString("en");
	}

	for (int i = 0; i < changeLang->count(); ++i)
	{
		if (m_lang == languages.at(i))
		{
			changeLang->setCurrentIndex(i);
			break;
		}
	}

	connect(changeLang, qOverload<int>(&QComboBox::currentIndexChanged), this,
		[this, languages](int index) {
			m_lang = languages.value(index);
			showRestartWarning();
		});

	generalControlsLayout->addWidget(languageGroupBox);

	// General layout ordering.
	generalControlsLayout->addStretch();
	generalControls->setLayout(generalControlsLayout);
	generalScroll->setWidget(generalControls);
	generalScroll->setWidgetResizable(true);
	general_layout->addWidget(generalScroll, 1);

	// Performance widget.
	auto performance_w = new QWidget(settings_w);
	auto performance_layout = new QVBoxLayout(performance_w);
	performance_layout->setSpacing(10);
	performance_layout->setContentsMargins(0, 0, 0, 0);
	labelWidget(performance_w,
			tr("Performance"));

	// Autosave tab.
	QGroupBox * autoSaveBox = new QGroupBox(tr("Autosave"), performance_w);
	QVBoxLayout * autoSaveLayout = new QVBoxLayout(autoSaveBox);
	QHBoxLayout * autoSaveSubLayout = new QHBoxLayout();

	m_saveIntervalSlider = new QSlider(Qt::Horizontal, autoSaveBox);
	m_saveIntervalSlider->setValue(m_saveInterval);
	m_saveIntervalSlider->setRange(1, 20);
	m_saveIntervalSlider->setTickInterval(1);
	m_saveIntervalSlider->setPageStep(1);
	m_saveIntervalSlider->setTickPosition(QSlider::TicksBelow);

	connect(m_saveIntervalSlider, SIGNAL(valueChanged(int)),
			this, SLOT(setAutoSaveInterval(int)));

	auto autoSaveResetBtn = new QPushButton(embed::getIconPixmap("reload"), "", autoSaveBox);
	autoSaveResetBtn->setFixedSize(32, 32);
	autoSaveResetBtn->setToolTip(tr("Reset autosave interval to default"));
	autoSaveResetBtn->setAccessibleName(tr("Reset autosave interval"));
	connect(autoSaveResetBtn, SIGNAL(clicked()),
		this, SLOT(resetAutoSave()));

	autoSaveSubLayout->addWidget(m_saveIntervalSlider);
	autoSaveSubLayout->addWidget(autoSaveResetBtn);

	autoSaveLayout->addLayout(autoSaveSubLayout);

	m_saveIntervalLbl = new QLabel(autoSaveBox);
	setAutoSaveInterval(m_saveIntervalSlider->value());
	autoSaveLayout->addWidget(m_saveIntervalLbl);

	m_autoSave = addCheckBox(tr("Enable autosave"), autoSaveBox, autoSaveLayout, &m_enableAutoSave, false);
	connect(m_autoSave, &QCheckBox::toggled, this, &SetupDialog::toggleAutoSave);

	m_runningAutoSave = addCheckBox(tr("Allow autosave while playing"), autoSaveBox, autoSaveLayout,
		&m_enableRunningAutoSave, false);

	m_saveIntervalSlider->setEnabled(m_enableAutoSave);
	m_runningAutoSave->setVisible(m_enableAutoSave);

	// UI effect vs. performance tab.
	QGroupBox * uiFxBox = new QGroupBox(tr("User interface (UI) effects vs. performance"), performance_w);
	QVBoxLayout * uiFxLayout = new QVBoxLayout(uiFxBox);

	addCheckBox(tr("Smooth scroll in song editor"), uiFxBox, uiFxLayout, &m_smoothScroll, false);
	addCheckBox(tr("Display playback cursor in AudioFileProcessor"), uiFxBox, uiFxLayout, &m_animateAFP, false);

	// Plugins group
	QGroupBox * pluginsBox = new QGroupBox(tr("Plugins"), performance_w);
	QVBoxLayout * pluginsLayout = new QVBoxLayout(pluginsBox);

	addCheckBox(tr("Keep plugin windows on top"), pluginsBox, pluginsLayout, &m_vstAlwaysOnTop, false);
	addCheckBox(tr("Keep effects running even without input"), pluginsBox, pluginsLayout, &m_disableAutoQuit, false);

	// Performance layout ordering.
	performance_layout->addWidget(autoSaveBox);
	performance_layout->addWidget(uiFxBox);
	performance_layout->addWidget(pluginsBox);
	performance_layout->addStretch();

	// Audio widget.
	auto audio_w = new QWidget(settings_w);
	auto audio_layout = new QVBoxLayout(audio_w);
	audio_layout->setSpacing(10);
	audio_layout->setContentsMargins(0, 0, 0, 0);
	labelWidget(audio_w,
			tr("Audio"));

	auto audioScroll = new QScrollArea(audio_w);
	audioScroll->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
	audioScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

	auto audioControls = new QWidget(audio_w);
	auto audioControlsLayout = new QVBoxLayout(audioControls);
	audioControlsLayout->setSpacing(10);
	audioControlsLayout->setContentsMargins(0, 0, 4, 0);

	// Audio interface group
	QGroupBox * audioInterfaceBox = new QGroupBox(tr("Audio interface"), audioControls);
	QVBoxLayout * audioInterfaceLayout = new QVBoxLayout(audioInterfaceBox);

	m_audioInterfaces = new QComboBox(audioInterfaceBox);
	audioInterfaceLayout->addWidget(m_audioInterfaces);

	// Ifaces-settings-widget.
	auto as_w = new QWidget(audioControls);
	m_audioSetupWidgetContainer = as_w;

	auto as_w_layout = new QHBoxLayout(as_w);
	as_w_layout->setSpacing(0);
	as_w_layout->setContentsMargins(0, 0, 0, 0);

#ifdef MXM_HAVE_JACK
	// Create the JACK setup widget only if JACK is selected. Its constructor probes the server.
	m_audioIfaceSetupWidgets[AudioJack::name()] = nullptr;
#endif

#ifdef MXM_HAVE_ALSA
	m_audioIfaceSetupWidgets[AudioAlsa::name()] =
			new AudioAlsaSetupWidget(as_w);
#endif

#ifdef MXM_HAVE_PULSEAUDIO
	m_audioIfaceSetupWidgets[AudioPulseAudio::name()] =
			new AudioPulseAudio::setupWidget(as_w);
#endif

#ifdef MXM_HAVE_PORTAUDIO
	m_audioIfaceSetupWidgets[AudioPortAudio::name()] =
			new AudioPortAudioSetupWidget(as_w);
#endif

#ifdef MXM_HAVE_SDL
	m_audioIfaceSetupWidgets[AudioSdl::name()] =
			new AudioSdl::setupWidget(as_w);
#endif

#ifdef MXM_HAVE_SNDIO
	m_audioIfaceSetupWidgets[AudioSndio::name()] =
			new AudioSndio::setupWidget(as_w);
#endif

	m_audioIfaceSetupWidgets[AudioDummy::name()] =
			new AudioDummy::setupWidget(as_w);

	for (const QString& iface : m_audioIfaceSetupWidgets.keys())
	{
		m_audioIfaceNames[AudioDeviceSetupWidget::tr(iface.toUtf8())] = iface;
	}
	for (const QString& label : m_audioIfaceNames.keys())
	{
		if (auto* audioWidget = m_audioIfaceSetupWidgets.value(m_audioIfaceNames.value(label)))
		{
			audioWidget->hide();
			as_w_layout->addWidget(audioWidget);
		}
		m_audioInterfaces->addItem(label);
	}

	// If no preferred audio device is saved, save the current one.
	QString audioDevName = ConfigManager::inst()->value("audioengine", "audiodev");
	if (m_audioInterfaces->findText(audioDevName) < 0)
	{
		audioDevName = Engine::audioEngine()->audioDevName();
		ConfigManager::inst()->setValue("audioengine", "audiodev", audioDevName);
	}
	m_audioInterfaces->
		setCurrentIndex(m_audioInterfaces->findText(audioDevName));
	audioInterfaceChanged(m_audioInterfaces->currentText());

	connect(m_audioInterfaces, &QComboBox::textActivated, this, &SetupDialog::audioInterfaceChanged);

	auto sampleRateBox = new QGroupBox{tr("Sample rate"), audioControls};
	auto sampleRateLayout = new QVBoxLayout{sampleRateBox};
	sampleRateLayout->setSpacing(theme::SpaceSM);

	m_sampleRateSlider = nullptr;
	auto* sampleRateCombo = new QComboBox{sampleRateBox};
	sampleRateCombo->setObjectName(QStringLiteral("sampleRateCombo"));
	sampleRateCombo->setAccessibleName(tr("Sample rate"));
	sampleRateCombo->addItem(tr("System default"), 0);

	std::vector<int> sampleRates(SUPPORTED_SAMPLERATES.begin(), SUPPORTED_SAMPLERATES.end());
	if (m_sampleRate > 0 && std::find(sampleRates.begin(), sampleRates.end(), m_sampleRate) == sampleRates.end())
	{
		sampleRates.push_back(m_sampleRate);
		std::sort(sampleRates.begin(), sampleRates.end());
	}
	for (const int sr : sampleRates)
	{
		const auto khz = QString::number(static_cast<double>(sr) / 1000.0, 'g', 4);
		sampleRateCombo->addItem(tr("%1 kHz").arg(khz), sr);
	}
	const int initialSrIdx = m_sampleRateAuto ? 0 : std::max(0, sampleRateCombo->findData(m_sampleRate));
	sampleRateCombo->setCurrentIndex(initialSrIdx);
	sampleRateLayout->addWidget(sampleRateCombo);

	auto* sampleRateLabel = new QLabel{sampleRateBox};
	sampleRateLabel->setStyleSheet(QStringLiteral("color: %1; font-size: %2px;")
		.arg(theme::cssColor(theme::textSecondary()))
		.arg(theme::FontSizeCaption));
	auto updateSampleRateLabel = [this, sampleRateLabel]
	{
		sampleRateLabel->setText(m_sampleRateAuto
			? tr("System sample rate will be detected at startup.")
			: tr("Fixed sample rate: %1 kHz").arg(QString::number(static_cast<double>(m_sampleRate) / 1000.0, 'g', 4)));
	};
	updateSampleRateLabel();
	sampleRateLayout->addWidget(sampleRateLabel);

	connect(sampleRateCombo, qOverload<int>(&QComboBox::currentIndexChanged), this,
		[this, sampleRateCombo, updateSampleRateLabel](int index)
	{
		const int selected = sampleRateCombo->itemData(index).toInt();
		if (selected <= 0)
		{
			m_sampleRateAuto = true;
		}
		else
		{
			m_sampleRateAuto = false;
			m_sampleRate = selected;
		}
		updateSampleRateLabel();
		showRestartWarning();
	});

	// Buffer size group
	QGroupBox * bufferSizeBox = new QGroupBox(tr("Buffer size"), audioControls);
	QVBoxLayout * bufferSizeLayout = new QVBoxLayout(bufferSizeBox);
	bufferSizeLayout->setSpacing(theme::SpaceSM);
	bufferSizeLayout->setContentsMargins(theme::SpaceMD, theme::SpaceMD, theme::SpaceMD, theme::SpaceMD);
	QHBoxLayout * bufferSizeSubLayout = new QHBoxLayout();
	bufferSizeSubLayout->setSpacing(theme::SpaceSM);

	m_bufferSizeSlider = nullptr;
	auto* bufferSizeCombo = new QComboBox(bufferSizeBox);
	bufferSizeCombo->setObjectName(QStringLiteral("bufferSizeCombo"));
	bufferSizeCombo->setAccessibleName(tr("Buffer size"));
	bufferSizeCombo->setFont(theme::tabularMonoFont(theme::FontSizeCaption));

	const int srForLatency = Engine::audioEngine() ? Engine::audioEngine()->outputSampleRate() : 48000;
	std::vector<int> bufferPresets{64, 128, 256, 512, 1024, 2048, 4096};
	if (m_bufferSize > 0 && std::find(bufferPresets.begin(), bufferPresets.end(), m_bufferSize) == bufferPresets.end())
	{
		bufferPresets.push_back(m_bufferSize);
		std::sort(bufferPresets.begin(), bufferPresets.end());
	}
	for (const int sz : bufferPresets)
	{
		const double ms = srForLatency > 0 ? (1000.0 * sz / srForLatency) : 0.0;
		bufferSizeCombo->addItem(tr("%1 samples — %2 ms").arg(sz).arg(ms, 0, 'f', 1), sz);
	}
	bufferSizeCombo->setCurrentIndex(std::max(0, bufferSizeCombo->findData(m_bufferSize)));
	bufferSizeSubLayout->addWidget(bufferSizeCombo, 1);

	connect(bufferSizeCombo, qOverload<int>(&QComboBox::currentIndexChanged), this,
		[this, bufferSizeCombo](int index)
	{
		const int frames = bufferSizeCombo->itemData(index).toInt();
		if (frames > 0)
		{
			setBufferSize(frames / BUFFERSIZE_RESOLUTION);
			showRestartWarning();
		}
	});

	auto bufferSize_reset_btn = new QPushButton(tr("Reset"), bufferSizeBox);
	bufferSize_reset_btn->setProperty("role", QStringLiteral("quiet"));
	connect(bufferSize_reset_btn, SIGNAL(clicked()),
		this, SLOT(resetBufferSize()));
	bufferSize_reset_btn->setToolTip(tr("Reset buffer size to default (%1 samples)").arg(DEFAULT_BUFFER_SIZE));
	bufferSize_reset_btn->setAccessibleName(tr("Reset buffer size to default"));

	bufferSizeSubLayout->addWidget(bufferSize_reset_btn);
	bufferSizeLayout->addLayout(bufferSizeSubLayout);

	m_bufferSizeLbl = new QLabel(bufferSizeBox);
	m_bufferSizeLbl->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);
	m_bufferSizeLbl->setStyleSheet(QStringLiteral("color: %1; font-size: %2px;")
		.arg(theme::cssColor(theme::textSecondary()))
		.arg(theme::FontSizeCaption));
	bufferSizeLayout->addWidget(m_bufferSizeLbl);

	m_bufferSizeWarnLbl = new QLabel(bufferSizeBox);
	m_bufferSizeWarnLbl->setWordWrap(true);
	m_bufferSizeWarnLbl->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Minimum);
	m_bufferSizeWarnLbl->setStyleSheet(QStringLiteral("color: %1;")
		.arg(theme::cssColor(theme::semanticColor(theme::SemanticState::Warning))));
	m_bufferSizeWarnLbl->hide();
	bufferSizeLayout->addWidget(m_bufferSizeWarnLbl);

	setBufferSize(std::max(1, m_bufferSize / BUFFERSIZE_RESOLUTION));

	const auto otherBox = new QGroupBox(tr("Other"), audioControls);
	const auto otherBoxLayout = new QVBoxLayout{otherBox};

	const auto enableMixSanitizationCheckbox = addCheckBox(tr("Guard against runaway audio spikes"), otherBox, otherBoxLayout,
		&m_mixSanitization, false);
	enableMixSanitizationCheckbox->setToolTip(tr("Provides protection from any plugins or tracks that generate "
												 "corrupted audio, but may negatively impact performance."));
	connect(enableMixSanitizationCheckbox, &QCheckBox::toggled, this,
		[](bool enabled) { Engine::audioEngine()->setSanitizationEnabled(enabled); });

	// Audio layout ordering.
	audioControlsLayout->addWidget(audioInterfaceBox);
	audioControlsLayout->addWidget(as_w);
	audioControlsLayout->addWidget(sampleRateBox);
	audioControlsLayout->addWidget(bufferSizeBox);
	audioControlsLayout->addWidget(otherBox);
	audioControlsLayout->addStretch();

	audioScroll->setWidget(audioControls);
	audioScroll->setWidgetResizable(true);
	audio_layout->addWidget(audioScroll, 1);

	// MIDI widget.
	auto midi_w = new QWidget(settings_w);
	auto midi_layout = new QVBoxLayout(midi_w);
	midi_layout->setSpacing(10);
	midi_layout->setContentsMargins(0, 0, 0, 0);
	labelWidget(midi_w, tr("MIDI"));

	// MIDI interface group
	QGroupBox * midiInterfaceBox = new QGroupBox(tr("MIDI interface"), midi_w);
	QVBoxLayout * midiInterfaceLayout = new QVBoxLayout(midiInterfaceBox);

	m_midiInterfaces = new QComboBox(midiInterfaceBox);
	midiInterfaceLayout->addWidget(m_midiInterfaces);

	// Ifaces-settings-widget.
	auto ms_w = new QWidget(midi_w);

	auto ms_w_layout = new QHBoxLayout(ms_w);
	ms_w_layout->setSpacing(0);
	ms_w_layout->setContentsMargins(0, 0, 0, 0);

#ifdef MXM_HAVE_ALSA
	m_midiIfaceSetupWidgets[MidiAlsaSeq::name()] =
			MidiSetupWidget::create<MidiAlsaSeq>(ms_w);
	m_midiIfaceSetupWidgets[MidiAlsaRaw::name()] =
			MidiSetupWidget::create<MidiAlsaRaw>(ms_w);
#endif

#ifdef MXM_HAVE_JACK
	m_midiIfaceSetupWidgets[MidiJack::name()] =
			MidiSetupWidget::create<MidiJack>(ms_w);
#endif

#ifdef MXM_HAVE_SNDIO
	m_midiIfaceSetupWidgets[MidiSndio::name()] =
			MidiSetupWidget::create<MidiSndio>(ms_w);
#endif

#ifdef MXM_HAVE_WINMM
	m_midiIfaceSetupWidgets[MidiWinMM::name()] =
			MidiSetupWidget::create<MidiWinMM>(ms_w);
#endif

#ifdef MXM_BUILD_APPLE
    m_midiIfaceSetupWidgets[MidiApple::name()] =
			MidiSetupWidget::create<MidiApple>(ms_w);
#endif

	m_midiIfaceSetupWidgets[MidiDummy::name()] =
			MidiSetupWidget::create<MidiDummy>(ms_w);

	for (const QString& iface : m_midiIfaceSetupWidgets.keys())
	{
		m_midiIfaceNames[MidiSetupWidget::tr(iface.toUtf8())] = iface;
	}
	for (const QString& label : m_midiIfaceNames.keys())
	{
		QWidget* midiWidget = m_midiIfaceSetupWidgets.value(m_midiIfaceNames.value(label));
		midiWidget->hide();
		ms_w_layout->addWidget(midiWidget);
		m_midiInterfaces->addItem(label);
	}

	QString midiDevName = ConfigManager::inst()->value("audioengine", "mididev");
	if (m_midiInterfaces->findText(midiDevName) < 0)
	{
		midiDevName = Engine::audioEngine()->midiClientName();
		ConfigManager::inst()->setValue("audioengine", "mididev", midiDevName);
	}
	m_midiInterfaces->setCurrentIndex(m_midiInterfaces->findText(midiDevName));
	m_midiIfaceSetupWidgets[midiDevName]->show();

	connect(m_midiInterfaces, &QComboBox::textActivated, this, &SetupDialog::midiInterfaceChanged);

	// MIDI autoassign group
	QGroupBox * midiAutoAssignBox = new QGroupBox(tr("Automatically assign MIDI controller to selected track"), midi_w);
	QVBoxLayout * midiAutoAssignLayout = new QVBoxLayout(midiAutoAssignBox);

	m_assignableMidiDevices = new QComboBox(midiAutoAssignBox);
	midiAutoAssignLayout->addWidget(m_assignableMidiDevices);
	m_assignableMidiDevices->addItem("none");
	if ( !Engine::audioEngine()->midiClient()->isRaw() )
	{
		m_assignableMidiDevices->addItems(Engine::audioEngine()->midiClient()->readablePorts());
	}
	else
	{
		m_assignableMidiDevices->addItem("all");
	}
	int current = m_assignableMidiDevices->findText(ConfigManager::inst()->value("midi", "midiautoassign"));
	if (current >= 0)
	{
		m_assignableMidiDevices->setCurrentIndex(current);
	}

	// MIDI Recording tab
	auto* midiRecordingTab = new QGroupBox(tr("Behavior when recording"), midi_w);
	auto* midiRecordingLayout = new QVBoxLayout(midiRecordingTab);
	{
		auto *box = addCheckBox(tr("Auto-quantize notes in Piano Roll"),
								midiRecordingTab, midiRecordingLayout,
								&m_midiAutoQuantize, false);
		box->setToolTip(tr("If enabled, notes will be automatically quantized when recording them from a MIDI controller. If disabled, they are always recorded at the highest possible resolution."));
	}

	// MIDI layout ordering.
	midi_layout->addWidget(midiInterfaceBox);
	midi_layout->addWidget(ms_w);
	midi_layout->addWidget(midiAutoAssignBox);
	midi_layout->addWidget(midiRecordingTab);
	midi_layout->addStretch();

	// Paths widget.
	auto paths_w = new QWidget(settings_w);

	auto paths_layout = new QVBoxLayout(paths_w);
	paths_layout->setSpacing(10);
	paths_layout->setContentsMargins(0, 0, 0, 0);

	labelWidget(paths_w, tr("Paths"));

	// Paths scroll area.
	auto pathsScroll = new QScrollArea(paths_w);
	pathsScroll->setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
	pathsScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

	// Path selectors widget.
	auto pathSelectors = new QWidget(paths_w);

	// Path selectors layout.
	auto pathSelectorsLayout = new QVBoxLayout;
	pathSelectorsLayout->setSpacing(theme::SpaceMD);
	pathSelectorsLayout->setContentsMargins(0, 0, theme::SpaceXS, 0);

	auto addPathEntry = [&](const QString& caption, QString& value, auto browse,
							const char* pixmap = "project_open") {
		auto* pathEntryGroupBox = new QGroupBox(caption, pathSelectors);
		auto* pathEntryLayout = new QHBoxLayout(pathEntryGroupBox);

		auto* lineEdit = new QLineEdit(value, pathEntryGroupBox);
		lineEdit->setAccessibleName(caption);
		connect(lineEdit, &QLineEdit::textChanged, this,
			[&value](const QString& text) { value = text; });
		pathEntryLayout->addWidget(lineEdit, 1);

		auto* selectBtn = new QPushButton(embed::getIconPixmap(pixmap, 16, 16), "", pathEntryGroupBox);
		selectBtn->setFixedSize(24, 24);
		selectBtn->setToolTip(tr("Browse for %1").arg(caption));
		selectBtn->setAccessibleName(tr("Browse %1").arg(caption));
		connect(selectBtn, &QPushButton::clicked, this, [this, &value, lineEdit, browse] {
			const QString chosen = browse(value);
			if (!chosen.isEmpty()) { lineEdit->setText(chosen); }
		});
		pathEntryLayout->addWidget(selectBtn, 0);

		pathSelectorsLayout->addWidget(pathEntryGroupBox);
	};

	auto addDirectoryEntry = [&](const QString& caption, QString& value,
		const QString& chooserTitle, const char* pixmap = "project_open") {
		addPathEntry(caption, value, [this, chooserTitle](const QString& start) {
			return FileDialog::getExistingDirectory(this, chooserTitle, start);
		}, pixmap);
	};

	addDirectoryEntry(tr("MXM working directory"), m_workingDir, tr("Choose the MXM working directory"));
	addDirectoryEntry(tr("VST plugins directory"), m_vstDir, tr("Choose your VST plugins directory"));
	addPathEntry(tr("LADSPA plugins directories"), m_ladspaDir,
		[this](const QString& start) {
			const QString startDir = start.section(QLatin1Char(','), 0, 0).trimmed();
			const QStringList chosen = MultiFolderDialog::getDirectories(this,
				tr("Choose additional LADSPA plugins directories"),
				startDir.isEmpty() ? QDir::homePath() : startDir);
			return chosen.isEmpty() ? QString() : appendUniqueCommaPaths(start, chosen);
		}, "add_folder");
	addDirectoryEntry(tr("SF2 directory"), m_sf2Dir, tr("Choose your SF2 directory"));
#ifdef MXM_HAVE_FLUIDSYNTH
	addPathEntry(tr("Default SF2"), m_sf2File,
		[this](const QString& start) {
			return FileDialog::getOpenFileName(this,
				tr("Choose your default SF2"), start, "SoundFont 2 files (*.sf2)");
		});
#endif
	addDirectoryEntry(tr("GIG directory"), m_gigDir, tr("Choose your GIG directory"));
	addDirectoryEntry(tr("Theme directory"), m_themeDir, tr("Choose your theme directory"));
	addPathEntry(tr("Background artwork"), m_backgroundPicFile,
		[this](const QString& start) {
			QStringList fileTypes;
			for (const QByteArray& format : QImageReader::supportedImageFormats()) {
				if (format != format.toUpper()) { fileTypes << "*." + QString(format); }
			}
			return FileDialog::getOpenFileName(this,
				tr("Choose your background picture"),
				start.isEmpty() ? m_themeDir : start,
				"Picture files (" + fileTypes.join(QLatin1Char(' ')) + ")");
		});

	auto addMultiPathSection = [&](const QString& groupTitle, const QList<LibraryCategory>& categories) {
		auto* sectionBox = new QGroupBox(groupTitle, pathSelectors);
		auto* sectionLayout = new QVBoxLayout(sectionBox);
		sectionLayout->setContentsMargins(8, 12, 8, 8);
		sectionLayout->setSpacing(8);

		for (LibraryCategory cat : categories)
		{
			auto* catLayout = new QVBoxLayout();
			catLayout->setContentsMargins(0, 0, 0, 0);
			catLayout->setSpacing(4);

			auto* headerRow = new QHBoxLayout();
			headerRow->setContentsMargins(0, 0, 0, 0);
			headerRow->setSpacing(6);

			auto* titleLbl = new QLabel(WorkstationPaths::categoryLabel(cat), sectionBox);
			titleLbl->setStyleSheet(QStringLiteral("font-weight: 600;"));
			headerRow->addWidget(titleLbl);
			headerRow->addStretch(1);

			auto* addBtn = new QPushButton(embed::getIconPixmap("add_folder", 14, 14), tr("Add Folders"), sectionBox);
			addBtn->setCursor(Qt::PointingHandCursor);
			addBtn->setToolTip(tr("Add additional %1 search directories").arg(WorkstationPaths::categoryLabel(cat)));
			addBtn->setAccessibleName(tr("Add %1 folders").arg(WorkstationPaths::categoryLabel(cat)));
			auto* removeBtn = new QPushButton(tr("Remove"), sectionBox);
			removeBtn->setCursor(Qt::PointingHandCursor);
			removeBtn->setToolTip(tr("Remove selected search root (files on disk are never deleted)"));
			removeBtn->setAccessibleName(tr("Remove selected %1 folder").arg(WorkstationPaths::categoryLabel(cat)));
			removeBtn->setEnabled(false);

			headerRow->addWidget(addBtn);
			headerRow->addWidget(removeBtn);
			catLayout->addLayout(headerRow);

			QStringList builtIns = WorkstationPaths::instance().standardPaths(cat);
			for (const QString& ep : WorkstationPaths::instance().environmentPaths(cat))
			{
				builtIns << (ep + tr(" (env)"));
			}
			auto* standardLbl = new QLabel(
				builtIns.isEmpty()
					? tr("Standard: none")
					: tr("Standard: %1").arg(builtIns.join(QStringLiteral(", "))),
				sectionBox);
			standardLbl->setWordWrap(true);
			standardLbl->setStyleSheet(
				QStringLiteral("color: %1; font-size: %2px;")
					.arg(theme::cssColor(theme::textSecondary()))
					.arg(theme::FontSizeCaption));
			catLayout->addWidget(standardLbl);

			auto* listWidget = new QListWidget(sectionBox);
			listWidget->setMaximumHeight(76);
			listWidget->setSelectionMode(QAbstractItemView::SingleSelection);
			listWidget->setAccessibleName(tr("Additional %1 folders").arg(WorkstationPaths::categoryLabel(cat)));
			for (const QString& p : WorkstationPaths::instance().additionalPaths(cat))
			{
				auto* item = addAdditionalPathItem(listWidget, p);
				if (!QFileInfo(p).isDir())
				{
					item->setText(QStringLiteral("[%1: %2] %3")
						.arg(theme::semanticStateCue(theme::SemanticState::Warning),
							tr("missing"), QDir::toNativeSeparators(p)));
					item->setToolTip(tr("Directory currently unavailable on disk"));
					item->setForeground(theme::semanticColor(theme::SemanticState::Warning));
				}
			}
			m_additionalPathLists.insert(cat, listWidget);
			catLayout->addWidget(listWidget);

			connect(listWidget, &QListWidget::currentRowChanged, removeBtn, [removeBtn](int row) {
				removeBtn->setEnabled(row >= 0);
			});
			connect(addBtn, &QPushButton::clicked, this, [this, cat, listWidget] {
				appendAdditionalPaths(listWidget, cat, MultiFolderDialog::getDirectories(
					this,
					tr("Add %1 Folders").arg(WorkstationPaths::categoryLabel(cat)),
					QDir::homePath()));
			});
			connect(removeBtn, &QPushButton::clicked, this, [listWidget] {
				delete listWidget->takeItem(listWidget->currentRow());
			});

			sectionLayout->addLayout(catLayout);
		}

		pathSelectorsLayout->addWidget(sectionBox);
	};

	addMultiPathSection(tr("Additional Library Folders"), {
		LibraryCategory::Samples, LibraryCategory::Presets, LibraryCategory::Projects
	});
	addMultiPathSection(tr("Additional Plugin Search Paths"), {
		LibraryCategory::Vst2, LibraryCategory::Vst3, LibraryCategory::Lv2, LibraryCategory::Clap
	});

	pathSelectorsLayout->addStretch();

	pathSelectors->setLayout(pathSelectorsLayout);

	pathsScroll->setWidget(pathSelectors);
	pathsScroll->setWidgetResizable(true);

	paths_layout->addWidget(pathsScroll, 1);

	// Add all main widgets to the layout of the settings widget
	// This is needed so that we automatically get the correct sizes.
	for (QWidget* page : {general_w, performance_w, audio_w, midi_w, paths_w})
	{
		settingsLayout->addWidget(page);
	}

	// Major tabs ordering.
	auto addTab = [this](QWidget* page, const QString& title, int index, bool stretch,
		const char* icon) {
		m_tabBar->addTab(page, title, index, stretch, true, false)
			->setIcon(embed::getIconPixmap(icon));
	};
	addTab(general_w, tr("General"), 0, false, "setup_general");
	addTab(performance_w, tr("Performance"), 1, false, "setup_performance");
	addTab(audio_w, tr("Audio"), 2, false, "setup_audio");
	addTab(midi_w, tr("MIDI"), 3, false, "setup_midi");
	addTab(paths_w, tr("Paths"), 4, true, "setup_directories");

	m_tabBar->setActiveTab(static_cast<int>(tab_to_open));

	// Horizontal layout ordering.
	hlayout->addWidget(m_tabBar);
	hlayout->addWidget(settings_w, 1);

	// Extras widget and layout.
	auto extras_w = new QWidget(this);
	auto extras_layout = new QHBoxLayout(extras_w);
	extras_layout->setSpacing(theme::SpaceSM);
	extras_layout->setContentsMargins(0, 0, 0, 0);

	// Restart warning label styled with semantic Warning color + text cue.
	restartWarningLbl = new QLabel(
		QStringLiteral("%1 · %2").arg(
			theme::semanticStateCue(theme::SemanticState::Warning),
			tr("Some changes require restarting MXM.")),
		extras_w);
	restartWarningLbl->setStyleSheet(QStringLiteral("color: %1; font-weight: bold;")
		.arg(theme::cssColor(theme::semanticColor(theme::SemanticState::Warning))));
	restartWarningLbl->setAccessibleName(tr("Restart required warning"));
	restartWarningLbl->hide();

	// Cancel button.
	auto cancel_btn = new QPushButton(tr("Cancel"), extras_w);
	cancel_btn->setAccessibleName(tr("Cancel"));
	connect(cancel_btn, SIGNAL(clicked()),
			this, SLOT(reject()));

	// OK button.
	auto ok_btn = new QPushButton(tr("OK"), extras_w);
	ok_btn->setProperty("role", QStringLiteral("primary"));
	ok_btn->setDefault(true);
	ok_btn->setAccessibleName(tr("OK"));
	connect(ok_btn, SIGNAL(clicked()),
			this, SLOT(accept()));

	// Extras layout ordering.
	extras_layout->addWidget(restartWarningLbl);
	extras_layout->addStretch();
	extras_layout->addWidget(cancel_btn);
	extras_layout->addWidget(ok_btn);

	// Vertical layout ordering.
	vlayout->addWidget(main_w, 1);
	vlayout->addWidget(extras_w);
}

SetupDialog::~SetupDialog()
{
	Engine::projectJournal()->setJournalling(true);
}

void SetupDialog::accept()
{
	/* Hide dialog before setting values. This prevents an obscure bug
	where non-embedded VST windows would steal focus and prevent MXM
	from taking mouse input, rendering the application unusable. */
	QDialog::accept();

	auto* conf = ConfigManager::inst();
	auto setBool = [conf](const char* cls, const char* key, bool v) {
		conf->setValue(cls, key, QString::number(v ? 1 : 0));
	};
	auto setInt = [conf](const char* cls, const char* key, int v) {
		conf->setValue(cls, key, QString::number(v));
	};
	auto setStr = [conf](const char* cls, const char* key, const QString& v) {
		conf->setValue(cls, key, v);
	};
	setBool("tooltips", "disabled", !m_tooltips);
	setBool("ui", "displaywaveform", m_displayWaveform);
	setBool("ui", "printnotelabels", m_printNoteLabels);
	setBool("ui", "showfaderticks", m_showFaderTicks);
	setBool("ui", "compacttrackbuttons", m_compactTrackButtons);
	setBool("ui", "oneinstrumenttrackwindow", m_oneInstrumentTrackWindow);
	setBool("ui", "sidebaronright", m_sideBarOnRight);
	setBool("ui", "letpreviewsfinish", m_letPreviewsFinish);
	setBool("app", "sololegacybehavior", m_soloLegacyBehavior);
	setBool("ui", "trackdeletionwarning", m_trackDeletionWarning);
	setBool("ui", "mixerchanneldeletionwarning", m_mixerChannelDeletionWarning);
	setBool("app", "nommpz", !m_MMPZ);
	setBool("app", "disablebackup", !m_disableBackup);
	setBool("app", "openlastproject", m_openLastProject);
	setStr("ui", "detachbehavior", m_detachBehavior);
	setStr("app", "loopmarkermode", m_loopMarkerMode);
	setStr("app", "language", m_lang);
	setStr("ui", "autoscroll", m_autoScroll);
	setInt("ui", "saveinterval", m_saveInterval);
	setBool("ui", "enableautosave", m_enableAutoSave);
	setBool("ui", "enablerunningautosave", m_enableRunningAutoSave);
	setBool("ui", "smoothscroll", m_smoothScroll);
	setBool("ui", "animateafp", m_animateAFP);
	setBool("ui", "vstalwaysontop", m_vstAlwaysOnTop);
	setBool("ui", "disableautoquit", m_disableAutoQuit);
	setStr("audioengine", "audiodev", m_audioIfaceNames[m_audioInterfaces->currentText()]);
	setBool("audioengine", "sanitizemix", m_mixSanitization);
	setInt("audioengine", "samplerate", m_sampleRate);
	setBool("audioengine", "samplerateauto", m_sampleRateAuto);
	setInt("audioengine", "framesperaudiobuffer", m_bufferSize);
	setStr("audioengine", "mididev", m_midiIfaceNames[m_midiInterfaces->currentText()]);
	setStr("midi", "midiautoassign", m_assignableMidiDevices->currentText());
	setBool("midi", "autoquantize", m_midiAutoQuantize);

	const QString previousVstDir = WorkstationPaths::canonicalDedupeKey(conf->vstDir());
	const QString nextVstDir = QDir::fromNativeSeparators(m_vstDir);
	conf->setWorkingDir(QDir::fromNativeSeparators(m_workingDir));
	conf->setVSTDir(nextVstDir);
	conf->setLADSPADir(QDir::fromNativeSeparators(m_ladspaDir));
	conf->setSF2Dir(QDir::fromNativeSeparators(m_sf2Dir));
#ifdef MXM_HAVE_FLUIDSYNTH
	conf->setSF2File(QDir::fromNativeSeparators(m_sf2File));
#endif
	conf->setGIGDir(QDir::fromNativeSeparators(m_gigDir));
	const QString nextThemeDir = QDir::fromNativeSeparators(m_themeDir);
	if (QFileInfo(QDir(nextThemeDir).filePath(QStringLiteral("style.css"))).exists())
	{
		conf->applyThemeDirectory(nextThemeDir, nullptr);
	}
	else
	{
		conf->setThemeDir(nextThemeDir);
	}
	conf->setBackgroundPicFile(QDir::fromNativeSeparators(m_backgroundPicFile));

	// Tell all audio-settings-widgets to save their settings.
	for (auto* widget : m_audioIfaceSetupWidgets)
	{
		if (widget) { widget->saveSettings(); }
	}
	// Tell all MIDI-settings-widgets to save their settings.
	for (auto* widget : m_midiIfaceSetupWidgets) { widget->saveSettings(); }
	// Persist workstation additional library & plugin search paths in one batch.
	QMap<LibraryCategory, QStringList> updatedPaths;
	for (auto it = m_additionalPathLists.cbegin(); it != m_additionalPathLists.cend(); ++it)
	{
		QStringList updated;
		QListWidget* listWidget = it.value();
		for (int i = 0; i < listWidget->count(); ++i)
		{
			updated.append(listWidget->item(i)->data(Qt::UserRole).toString());
		}
		updatedPaths.insert(it.key(), updated);
	}
	const QList<LibraryCategory> changedCategories =
		WorkstationPaths::instance().setAdditionalPathsBatch(updatedPaths, /*saveConfig=*/false);
	conf->saveConfigFile();

	const bool primaryVstDirChanged =
		WorkstationPaths::canonicalDedupeKey(nextVstDir) != previousVstDir;
	const int changedPluginCount = std::count_if(
		changedCategories.cbegin(), changedCategories.cend(),
		[](LibraryCategory cat) { return WorkstationPaths::isPluginCategory(cat); });
	if (primaryVstDirChanged && changedPluginCount <= 1
		&& !changedCategories.contains(LibraryCategory::Vst2))
	{
		PluginCatalog::instance().rescan(PluginFormat::Vst2);
	}
}

// Performance settings slots.

void SetupDialog::setAutoSaveInterval(int value)
{
	m_saveInterval = value;
	m_saveIntervalSlider->setValue(m_saveInterval);
	QString minutes = m_saveInterval > 1 ? tr("minutes") : tr("minute");
	minutes = QString("%1 %2").arg(QString::number(m_saveInterval), minutes);
	minutes = m_enableAutoSave ?  minutes : tr("Disabled");
	m_saveIntervalLbl->setText(
		tr("Autosave interval: %1").arg(minutes));
}

void SetupDialog::toggleAutoSave(bool enabled)
{
	m_enableAutoSave = enabled;
	m_saveIntervalSlider->setEnabled(enabled);
	m_runningAutoSave->setVisible(enabled);
	setAutoSaveInterval(m_saveIntervalSlider->value());
}

void SetupDialog::resetAutoSave()
{
	setAutoSaveInterval(MainWindow::DEFAULT_SAVE_INTERVAL_MINUTES);
	m_autoSave->setChecked(true);
	m_runningAutoSave->setChecked(false);
}

void SetupDialog::audioInterfaceChanged(const QString & iface)
{
	for (auto* widget : m_audioIfaceSetupWidgets)
	{
		if (widget) { widget->hide(); }
	}

	const auto device = m_audioIfaceNames.value(iface);
	auto* widget = m_audioIfaceSetupWidgets.value(device);
#ifdef MXM_HAVE_JACK
	if (!widget && device == AudioJack::name())
	{
		widget = new AudioJack::setupWidget(m_audioSetupWidgetContainer);
		m_audioIfaceSetupWidgets[device] = widget;
		m_audioSetupWidgetContainer->layout()->addWidget(widget);
	}
#endif
	if (widget) { widget->show(); }
}

void SetupDialog::updateBufferSizeWarning(int value)
{
	QStringList warnings;
	// 'value' is not a power of 2 (for value > 0) and under 256. On buffer sizes larger than 256
	// mxm works with chunks of size 256 and only the final mix will use the actual buffer size.
	// Plugins don't see a larger buffer size than 256 so anything larger than this is functionally
	// a 'power of 2' value.
	if(((value & (value - 1)) != 0) && value < 256)
	{
		warnings << tr("The currently selected value is not a power of 2 "
					"(32, 64, 128, 256). Some plugins may not be available.");
	}
	if(value <= 32)
	{
		warnings << tr("The currently selected value is less than or equal to 32. "
					"Some plugins may not be available.");
	}
	if (warnings.isEmpty())
	{
		m_bufferSizeWarnLbl->clear();
		m_bufferSizeWarnLbl->hide();
	}
	else
	{
		m_bufferSizeWarnLbl->setText(QStringLiteral("<ul><li>") + warnings.join(QStringLiteral("</li><li>")) + QStringLiteral("</li></ul>"));
		m_bufferSizeWarnLbl->show();
	}
}

void SetupDialog::setBufferSize(int value)
{
	m_bufferSize = std::max(BUFFERSIZE_RESOLUTION, value * BUFFERSIZE_RESOLUTION);
	if (auto* combo = findChild<QComboBox*>(QStringLiteral("bufferSizeCombo")))
	{
		const int idx = combo->findData(m_bufferSize);
		if (idx >= 0 && combo->currentIndex() != idx)
		{
			combo->blockSignals(true);
			combo->setCurrentIndex(idx);
			combo->blockSignals(false);
		}
	}
	const int sr = Engine::audioEngine() ? Engine::audioEngine()->outputSampleRate() : 48000;
	const double latencyMs = sr > 0 ? (1000.0 * m_bufferSize / sr) : 0.0;
	m_bufferSizeLbl->setText(tr("Frames: %1  ·  Latency: %2 ms").arg(m_bufferSize).arg(latencyMs, 0, 'f', 1));
	updateBufferSizeWarning(m_bufferSize);
}

void SetupDialog::resetBufferSize()
{
	setBufferSize(DEFAULT_BUFFER_SIZE / BUFFERSIZE_RESOLUTION);
}

// MIDI settings slots.

void SetupDialog::midiInterfaceChanged(const QString & iface)
{
	for (auto* widget : m_midiIfaceSetupWidgets) { widget->hide(); }

	m_midiIfaceSetupWidgets[m_midiIfaceNames[iface]]->show();
}

void SetupDialog::showRestartWarning()
{
	restartWarningLbl->show();
}

} // namespace mxm::gui
