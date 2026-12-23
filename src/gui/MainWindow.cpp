/*
 * MainWindow.cpp - implementation of MXM-main-window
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

#include "MainWindow.h"

#include <algorithm>

#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QCloseEvent>
#include <QCoreApplication>
#include <QDateTime>
#include <QFile>
#include <QFileDialog>
#include <QGraphicsOpacityEffect>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QDesktopServices>
#include <QDir>
#include <QDomDocument>
#include <QDomElement>
#include <QFileInfo>
#include <QHashFunctions>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMdiArea>
#include <QMenuBar>
#include <QMessageBox>
#include <QShortcut>
#include <QStatusBar>
#include <QSplitter>
#include <QTemporaryFile>
#include <QTextStream>

#include "AudioEngine.h"
#include "AboutDialog.h"
#include "AutomationEditor.h"
#include "ControllerRackView.h"
#include "DeprecationHelper.h"
#include "embed.h"
#include "Engine.h"
#include "ExportProjectDialog.h"
#include "FileBrowser.h"
#include "FileDialog.h"
#include "Metronome.h"
#include "Song.h"
#include "MixerView.h"
#include "GuiApplication.h"
#include "ImportFilter.h"
#include "InstrumentTrackView.h"
#include "InstrumentTrackWindow.h"
#include "MicrotunerConfig.h"
#include "Mixer.h"
#include "PathUtil.h"
#include "PatternEditor.h"
#include "PianoRoll.h"
#include "PianoView.h"
#include "ProjectContextToolbarWidget.h"
#include "ProjectHistoryDialog.h"
#include "ProjectHistoryService.h"
#include "ProjectPackageService.h"
#include "ProjectPortabilityDialog.h"
#include "ProjectWorkingState.h"
#include "PluginBrowser.h"
#include "PluginFactory.h"
#include "PluginView.h"
#include "ProjectJournal.h"
#include "ProjectNotes.h"
#include "ProjectRenderer.h"
#include "ProjectWorkingState.h"
#include "RecentProjectsMenu.h"
#include "RemotePluginBase.h"
#include "SetupDialog.h"
#include "SideBar.h"
#include "SongEditor.h"
#include "SubWindow.h"
#include "TemplatesMenu.h"
#include "TextFloat.h"
#include "ToolButton.h"
#include "ToolPlugin.h"
#include "UiTheme.h"
#include "VersionedSaveDialog.h"

#include "mxmversion.h"


namespace mxm
{

bool serializeMixerChannelEntity(int channelIndex, QByteArray* out);
bool revertProjectInPlace(const QByteArray& baselineXml,
	const QByteArray& workingXml,
	bool* didApplyChangesOut);

namespace
{

bool captureWorkingEntityUpdate(const QString& entityKey, WorkingEntityUpdate* out)
{
	if (!out || entityKey.isEmpty())
	{
		return false;
	}

	if (entityKey == QLatin1String("mixer:attrs"))
	{
		const AudioEngine* engine = Engine::audioEngine();
		if (!engine)
		{
			return false;
		}
		QJsonObject obj;
		obj.insert(QStringLiteral("hrtf"), engine->hrtfEnabled() ? QStringLiteral("1") : QStringLiteral("0"));
		out->entityKey = entityKey;
		out->kind = QStringLiteral("mixer_attrs");
		out->sortOrder = -1;
		out->payloadBlob = QJsonDocument(obj).toJson(QJsonDocument::Compact);
		return true;
	}

	if (entityKey.startsWith(QLatin1String("mixerchannel:")))
	{
		bool ok = false;
		const int channelIndex = entityKey.mid(13).toInt(&ok);
		if (!ok || channelIndex < 0)
		{
			return false;
		}
		QByteArray payload;
		if (!serializeMixerChannelEntity(channelIndex, &payload) || payload.isEmpty())
		{
			return false;
		}
		out->entityKey = entityKey;
		out->kind = QStringLiteral("mixerchannel");
		out->sortOrder = -1;
		out->payloadBlob = std::move(payload);
		return true;
	}

	if (entityKey.startsWith(QLatin1String("track:0:")))
	{
		bool ok = false;
		const int trackIndex = entityKey.mid(8).toInt(&ok);
		Song* song = Engine::getSong();
		if (!ok || !song || trackIndex < 0)
		{
			return false;
		}
		const auto& tracks = song->tracks();
		if (static_cast<std::size_t>(trackIndex) >= tracks.size())
		{
			return false;
		}
		Track* track = tracks[static_cast<std::size_t>(trackIndex)];
		if (!track)
		{
			return false;
		}
		QDomDocument doc;
		QDomElement root = doc.createElement(QStringLiteral("trackcontainer"));
		doc.appendChild(root);
		const QDomElement trackEl = track->saveState(doc, root);
		if (trackEl.isNull())
		{
			return false;
		}
		QString xml;
		QTextStream stream(&xml);
		trackEl.save(stream, 0);
		if (xml.isEmpty())
		{
			return false;
		}
		out->entityKey = entityKey;
		out->kind = QStringLiteral("track");
		out->sortOrder = -1;
		out->payloadBlob = xml.toUtf8();
		return true;
	}

	return false;
}

} // namespace

namespace gui
{

namespace
{

SubWindow* subWindowFor(QWidget* w)
{
	if (auto* win = qobject_cast<SubWindow*>(w)) { return win; }
	return w ? qobject_cast<SubWindow*>(w->parentWidget()) : nullptr;
}

constexpr const char* kMainWindowContext = "mxm::gui::MainWindow";

struct WindowTool
{
	const char* icon;
	const char* menuIcon;
	const char* toolbarLabel;
	const char* menuLabel;
	const char* slot;
	Qt::Key key;
	int index;
};

constexpr WindowTool kWindowTools[] = {
	{"songeditor", "songeditor", QT_TRANSLATE_NOOP("mxm::gui::MainWindow", "Song Editor"),
		QT_TRANSLATE_NOOP("mxm::gui::MainWindow", "Song Editor"),
		"1toggleSongEditorWin()", Qt::Key_1, 1},
	{"pattern_track_btn", "pattern_track", QT_TRANSLATE_NOOP("mxm::gui::MainWindow", "Pattern Editor"),
		QT_TRANSLATE_NOOP("mxm::gui::MainWindow", "Pattern Editor"),
		"1togglePatternEditorWin()", Qt::Key_2, 2},
	{"piano", "piano", QT_TRANSLATE_NOOP("mxm::gui::MainWindow", "Piano Roll"),
		QT_TRANSLATE_NOOP("mxm::gui::MainWindow", "Piano Roll"),
		"1togglePianoRollWin()", Qt::Key_3, 3},
	{"automation", "automation", QT_TRANSLATE_NOOP("mxm::gui::MainWindow", "Automation Editor"),
		QT_TRANSLATE_NOOP("mxm::gui::MainWindow", "Automation Editor"),
		"1toggleAutomationEditorWin()", Qt::Key_4, 4},
	{"mixer", "mixer", QT_TRANSLATE_NOOP("mxm::gui::MainWindow", "Mixer"),
		QT_TRANSLATE_NOOP("mxm::gui::MainWindow", "Mixer"),
		"1toggleMixerWin()", Qt::Key_5, 5},
	{"controller", "controller", QT_TRANSLATE_NOOP("mxm::gui::MainWindow", "Show/hide controller rack"),
		QT_TRANSLATE_NOOP("mxm::gui::MainWindow", "Controller Rack"),
		"1toggleControllerRack()", Qt::Key_6, 6},
	{"project_notes", "project_notes", QT_TRANSLATE_NOOP("mxm::gui::MainWindow", "Show/hide project notes"),
		QT_TRANSLATE_NOOP("mxm::gui::MainWindow", "Project Notes"),
		"1toggleProjectNotesWin()", Qt::Key_7, 7},
};

void selectExportFile(FileDialog& dialog, const QString& defaultBaseName, const QString& suffix)
{
	const QString& projectFileName = Engine::getSong()->projectFileName();
	if (!projectFileName.isEmpty())
	{
		const QFileInfo info(projectFileName);
		dialog.setDirectory(info.absolutePath());
		dialog.selectFile(info.completeBaseName() + suffix);
	}
	else
	{
		dialog.setDirectory(ConfigManager::inst()->userProjectsDir());
		dialog.selectFile(defaultBaseName + suffix);
	}
}

} // namespace

MainWindow::MainWindow() :
	m_workspace( nullptr ),
	m_toolsMenu( nullptr ),
	m_pluginBrowser(nullptr),
	m_autoSaveTimer( this ),
	m_contextRefreshTimer( this ),
	m_viewMenu( nullptr ),
	m_metronomeToggle( 0 ),
	m_workingState(new ProjectWorkingState(this)),
	m_historyService(std::make_unique<ProjectHistoryService>()),
	m_session( SessionState::Normal )
{
	setAttribute( Qt::WA_DeleteOnClose );
	connect(m_workingState, &ProjectWorkingState::netChangesReady, this,
		[this](const NetChangeSummary& summary) {
			m_cachedNetChanges = summary;
			if (m_projectContextToolbar)
			{
				m_projectContextToolbar->updateContext(
					m_cachedHasHistory,
					m_cachedActiveRemix,
					m_cachedRemixNames,
					m_cachedVersionNumber,
					m_cachedNetChanges);
			}
		}, Qt::QueuedConnection);
	connect(Engine::audioEngine(), &AudioEngine::audioDeviceChanged, this,
		[this](bool input, const QString& previousDevice, const QString& currentDevice, bool available) {
			const auto direction = input ? tr("input") : tr("output");
			const auto message = !available
				? previousDevice.isEmpty()
					? tr("Warning: audio %1 device is unavailable; recording or playback may be silent.")
						.arg(direction)
					: tr("Warning: audio %1 device is unavailable; recording or playback may be silent: %2")
						.arg(direction, previousDevice)
				: previousDevice.isEmpty() || currentDevice.isEmpty() || previousDevice == currentDevice
					? tr("Audio %1 settings changed: %2")
						.arg(direction, currentDevice.isEmpty() ? previousDevice : currentDevice)
					: tr("Audio %1 device changed from %2 to %3").arg(direction, previousDevice, currentDevice);
			statusBar()->showMessage(message, 8000);
		}, Qt::QueuedConnection);

	auto main_widget = new QWidget(this);
	auto vbox = new QVBoxLayout(main_widget);
	vbox->setSpacing( 0 );
	vbox->setContentsMargins(0, 0, 0, 0);

	auto w = new QWidget(main_widget);
	auto hbox = new QHBoxLayout(w);
	hbox->setSpacing( 0 );
	hbox->setContentsMargins(0, 0, 0, 0);

	ConfigManager* confMgr = ConfigManager::inst();
	bool sideBarOnRight = confMgr->value("ui", "sidebaronright").toInt();

	auto sideBar = new SideBar(Qt::Vertical, w, sideBarOnRight);
	m_sideBar = sideBar;

	auto splitter = new QSplitter(Qt::Horizontal, w);
	splitter->setChildrenCollapsible(false);
	connect(sideBar, &SideBar::panelVisibilityChanged, this, &MainWindow::scheduleWorkspaceLayout);
	connect(splitter, &QSplitter::splitterMoved, this, &MainWindow::scheduleWorkspaceLayout);

	emit initProgress(tr("Preparing plugin browser"));
	m_pluginBrowser = new PluginBrowser(splitter);
	emit initProgress(tr("Preparing file browsers"));

	sideBar->appendTab(new FileBrowser(FileBrowser::Type::Favorites, ConfigManager::inst()->favoriteItems().join("*"), FileItem::defaultFilters(), tr("Favorites"),
		embed::getIconPixmap("star"), splitter, "", ""));
	sideBar->appendTab(m_pluginBrowser);

	sideBar->appendTab(new FileBrowser(FileBrowser::Type::Normal,
		confMgr->userProjectsDir() + "*" + confMgr->factoryProjectsDir(), "*.mmp *.mmpz *.xml *.mid *.mpt",
		tr("Projects"), embed::getIconPixmap("project_file"), splitter,
		confMgr->userProjectsDir(), confMgr->factoryProjectsDir(), LibraryCategory::Projects));

	sideBar->appendTab(new FileBrowser(FileBrowser::Type::Normal,
		confMgr->userSamplesDir() + "*" + confMgr->factorySamplesDir(), FileItem::defaultFilters(), tr("Samples"),
		embed::getIconPixmap("sample_file"), splitter,
		confMgr->userSamplesDir(), confMgr->factorySamplesDir(), LibraryCategory::Samples));

	sideBar->appendTab(new FileBrowser(FileBrowser::Type::Normal,
		confMgr->userPresetsDir() + "*" + confMgr->factoryPresetsDir(), "*.xpf *.cs.xml *.xiz *.lv2", tr("Presets"),
		embed::getIconPixmap("preset_file"), splitter,
		confMgr->userPresetsDir(), confMgr->factoryPresetsDir(), LibraryCategory::Presets));

	m_workspace = new MovableQMdiArea(splitter);
	connect(m_workspace, &QMdiArea::subWindowActivated, this, [this](QMdiSubWindow*) {
		updateWindowToolButtons();
	});

	// Load background
	emit initProgress(tr("Loading background picture"));
	QString backgroundPicFile = ConfigManager::inst()->backgroundPicFile();
	QImage backgroundPic;
	if (!backgroundPicFile.isEmpty()) { backgroundPic = QImage(backgroundPicFile); }
	if (backgroundPicFile.isNull()) { m_workspace->setBackground(Qt::NoBrush); }
	else { m_workspace->setBackground(backgroundPic); }

	m_workspace->setOption( QMdiArea::DontMaximizeSubWindowOnActivation );
	m_workspace->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
	m_workspace->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

	hbox->addWidget(sideBar);
	hbox->addWidget(splitter);
	// If the user wants the sidebar on the right, we move the workspace and
	// the splitter to the "left" side, or the first widgets in their list
	if (sideBarOnRight)
	{
		splitter->insertWidget(0, m_workspace);
		hbox->insertWidget(0, splitter);
	}

	// create global-toolbar (Neo-Machina top master console deck)
	m_toolBar = new QWidget(main_widget);
	m_toolBar->setObjectName("mainToolbar");
	m_toolBar->setMinimumHeight(64);
	m_toolBar->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);

	m_toolBarLayout = new QGridLayout(m_toolBar);
	m_toolBarLayout->setContentsMargins(8, 5, 8, 5);
	m_toolBarLayout->setHorizontalSpacing(4);
	m_toolBarLayout->setVerticalSpacing(3);

	vbox->addWidget( m_toolBar );
	vbox->addWidget( w );
	setCentralWidget( main_widget );

	m_updateTimer.start( 1000 / 60, this );  // 60 fps

	if (ConfigManager::inst()->value("ui", "enableautosave").toInt())
	{
		// Legacy periodic recover.mmp autosave is replaced by continuous SQLite
		// working-state persistence in ProjectWorkingState.
	}

	connect( Engine::getSong(), SIGNAL(playbackStateChanged()),
				this, SLOT(updatePlayPauseIcons()));

	m_contextRefreshTimer.setSingleShot(true);
	m_contextRefreshTimer.setInterval(400);
	connect(&m_contextRefreshTimer, &QTimer::timeout, this, [this] {
		refreshProjectContextToolbar(true);
	});

	connect(Engine::getSong(), &Song::modified, this, [this] {
		if (QThread::currentThread() == thread())
		{
			resetWindowTitle();
			m_contextRefreshTimer.start();
		}
	});
	connect(Engine::getSong(), &Song::projectChanged, this, [this] {
		if (QThread::currentThread() == thread())
		{
			m_contextRefreshTimer.start();
		}
	});
	connect(Engine::getSong(), &Song::projectFileNameChanged, this, &MainWindow::resetWindowTitle);
	connect(Engine::getSong(), &Song::projectLoaded, this, [this] {
		if (!m_suppressProjectLoadedSync && QThread::currentThread() == thread())
		{
			syncWorkingStateForProject(Engine::getSong()->projectFileName());
		}
	});
	connect(Engine::getSong(), &Song::recordingStateChanged, this, &MainWindow::updateRecordingStatus);
	connect(this, &MainWindow::periodicUpdate, this, &MainWindow::updateRecordingStatus);
	connect(this, &MainWindow::periodicUpdate, this, &MainWindow::updateWindowToolButtons);

	m_stopRecordingAction = new QAction(tr("Stop recording"), this);
	m_stopRecordingAction->setObjectName(QStringLiteral("stopRecordingAction"));
	m_stopRecordingAction->setShortcut(Qt::Key_Space);
	// The take can be running while any editor has focus, not only this window.
	m_stopRecordingAction->setShortcutContext(Qt::ApplicationShortcut);
	m_stopRecordingAction->setEnabled(false);
	connect(m_stopRecordingAction, &QAction::triggered, this, [] {
		auto* song = Engine::getSong();
		if (song && song->recording().isActive()) { song->stop(); }
	});
	addAction(m_stopRecordingAction);

	maximized = isMaximized();
	new QShortcut(QKeySequence(Qt::Key_F11), this, SLOT(toggleFullscreen()));

	if (ConfigManager::inst()->value("tooltips", "disabled").toInt())
	{
		qApp->installEventFilter(this);
	}

	installEventFilter(this);
}




MainWindow::~MainWindow()
{
	for( PluginView *view : m_tools )
	{
		delete view->model();
		delete view;
	}
	// TODO: Close tools
	// dependencies are such that the editors must be destroyed BEFORE Song is deletect in Engine::destroy
	//   see issue #2015 on github
	delete getGUI()->automationEditor();
	delete getGUI()->pianoRoll();
	delete getGUI()->songEditor();
	// destroy engine which will do further cleanups etc.
	Engine::destroy();
}




void MainWindow::finalize()
{
	resetWindowTitle();
	setWindowIcon( embed::getIconPixmap( "icon_small" ) );

	auto addAction = [this](QMenu* menu, std::string_view icon, const QString& text,
		auto slot, const QKeySequence& shortcut = {}) -> QAction*
	{
		QAction* action = menu->addAction(embed::getIconPixmap(icon), text, this, slot);
		if (!shortcut.isEmpty()) { action->setShortcut(shortcut); }
		return action;
	};

	// project-popup-menu
	auto project_menu = new QMenu(this);
	menuBar()->addMenu(project_menu)->setText(tr("&File"));

	addAction(project_menu, "project_new", tr("&New"), &MainWindow::createNewProject, QKeySequence::New);
	auto templates_menu = new TemplatesMenu(this);
	project_menu->addMenu(templates_menu);
	addAction(project_menu, "project_open", tr("&Open..."), &MainWindow::openProject, QKeySequence::Open);
	project_menu->addMenu(new RecentProjectsMenu(this));
	addAction(project_menu, "project_save", tr("&Save"), &MainWindow::saveProject, QKeySequence::Save);
	addAction(project_menu, "project_save", tr("Save &As..."), &MainWindow::saveProjectAs,
		keySequence(Qt::CTRL, Qt::SHIFT, Qt::Key_S));
	QAction* historyAction = addAction(
		project_menu,
		"restore",
		tr("Project &History && Remixes..."),
		&MainWindow::onProjectHistory);
	historyAction->setToolTip(tr("Browse saved versions, switch remixes, compare changes, or restore an earlier state."));
	historyAction->setStatusTip(tr("Browse saved versions, switch remixes, compare changes, or restore an earlier state."));
	historyAction->setProperty("accessibleName", tr("Project History and Remixes"));
	QAction* revertAction = addAction(
		project_menu,
		"restore",
		tr("&Discard Changes..."),
		&MainWindow::onRevertToSavedProject);
	revertAction->setToolTip(tr("Discard unsaved working changes and reload the last saved project file."));
	revertAction->setStatusTip(tr("Discard unsaved working changes and reload the last saved project file."));
	revertAction->setProperty("accessibleName", tr("Discard Changes"));
	QAction* portabilityAction = addAction(
		project_menu,
		"project_save",
		tr("Project &Portability && Package..."),
		&MainWindow::onProjectPortability);
	portabilityAction->setToolTip(tr("Inspect project assets and export a single-file self-contained .mxmp package for sharing."));
	portabilityAction->setStatusTip(tr("Inspect project assets and export a single-file self-contained .mxmp package for sharing."));
	portabilityAction->setProperty("accessibleName", tr("Project Portability and Package"));
	addAction(project_menu, "project_save", tr("Save as default template"), &MainWindow::saveProjectAsDefaultTemplate);
	project_menu->addSeparator();
	addAction(project_menu, "project_import", tr("Import..."), &MainWindow::onImportProject);
	addAction(project_menu, "project_export", tr("E&xport..."), &MainWindow::onExportProject,
		keySequence(Qt::CTRL, Qt::Key_E));
	addAction(project_menu, "project_export", tr("Export &Tracks..."), &MainWindow::onExportProjectTracks,
		keySequence(Qt::CTRL, Qt::SHIFT, Qt::Key_E));
	addAction(project_menu, "midi_file", tr("Export &MIDI..."), &MainWindow::onExportProjectMidi,
		keySequence(Qt::CTRL, Qt::Key_M));
	project_menu->addSeparator();
	project_menu->addAction(embed::getIconPixmap("exit"), tr("&Quit"),
		qApp, SLOT(closeAllWindows()))->setShortcut(keySequence(Qt::CTRL, Qt::Key_Q));

	auto edit_menu = new QMenu(this);
	menuBar()->addMenu( edit_menu )->setText( tr( "&Edit" ) );

	m_undoAction = addAction(edit_menu, "edit_undo", tr("Undo"), &MainWindow::undo, QKeySequence::Undo);
	m_redoAction = addAction(edit_menu, "edit_redo", tr("Redo"), &MainWindow::redo, QKeySequence::Redo);
	m_undoAction->setShortcutContext(Qt::ApplicationShortcut);
	m_redoAction->setShortcutContext(Qt::ApplicationShortcut);
	edit_menu->addSeparator();
	addAction(edit_menu, "microtuner", tr("Scales and keymaps"), &MainWindow::toggleMicrotunerWin);
	addAction(edit_menu, "setup_general", tr("Settings"), &MainWindow::showSettingsDialog);

	connect(edit_menu, SIGNAL(aboutToShow()), this, SLOT(updateUndoRedoButtons()));

	m_viewMenu = new QMenu( this );
	menuBar()->addMenu( m_viewMenu )->setText( tr( "&View" ) );
	connect( m_viewMenu, SIGNAL(aboutToShow()),
		 this, SLOT(updateViewMenu()));
	connect( m_viewMenu, SIGNAL(triggered(QAction*)), this,
		SLOT(updateConfig(QAction*)));
	updateViewMenu();


	m_toolsMenu = new QMenu( this );


	// help-popup-menu
	auto help_menu = new QMenu(this);
	menuBar()->addMenu(help_menu)->setText(tr("&Help"));
	addAction(help_menu, "help", tr("Online Help"), &MainWindow::browseHelp);
	help_menu->addSeparator();
	addAction(help_menu, "icon_small", tr("About"), &MainWindow::aboutMXM);

	// create tool-buttons
	auto makeTool = [this](std::string_view icon, const QString& tooltip, const char* slot) {
		return new ToolButton(embed::getIconPixmap(icon), tooltip, this, slot, m_toolBar);
	};
	auto project_new = makeTool("project_new", tr("Create new project"), SLOT(createNewProject()));
	auto project_new_from_template = makeTool("project_new_from_template",
		tr("Create new project from template"), nullptr);
	project_new_from_template->setMenu(templates_menu);
	project_new_from_template->setPopupMode(ToolButton::InstantPopup);
	auto project_open = makeTool("project_open", tr("Open existing project"), SLOT(openProject()));
	auto project_open_recent = makeTool("project_open_recent", tr("Recently opened projects"), nullptr);
	project_open_recent->setMenu(new RecentProjectsMenu(this));
	project_open_recent->setPopupMode(ToolButton::InstantPopup);
	auto project_save = makeTool("project_save", tr("Save current project"), SLOT(saveProject()));
	auto project_export = makeTool("project_export", tr("Export current project"), SLOT(onExportProject()));
	m_metronomeToggle = makeTool("metronome", tr("Metronome"), SLOT(onToggleMetronome()));
	m_metronomeToggle->setCheckable(true);
	m_metronomeToggle->setChecked(Engine::getSong()->metronome().active());

	m_toolBarLayout->setColumnMinimumWidth(0, 5);
	int toolbarCol = 1;
	for (ToolButton* button : {project_new, project_new_from_template, project_open,
			project_open_recent, project_save, project_export, m_metronomeToggle})
	{
		m_toolBarLayout->addWidget(button, 0, toolbarCol++);
	}

	// window-toolbar
	toolbarCol = 1;
	std::size_t winBtnIdx = 0;
	for (const auto& tool : kWindowTools)
	{
		const QString label = QCoreApplication::translate(kMainWindowContext, tool.toolbarLabel);
		auto* button = makeTool(tool.icon, label + QString(" (Ctrl+%1)").arg(toolbarCol), tool.slot);
		button->setShortcut(keySequence(Qt::CTRL, tool.key));
		button->setCheckable(true);
		auto* opacity = new QGraphicsOpacityEffect(button);
		opacity->setOpacity(0.5);
		button->setGraphicsEffect(opacity);
		if (winBtnIdx < m_windowToolButtons.size())
		{
			m_windowToolButtons[winBtnIdx++] = button;
		}
		m_toolBarLayout->addWidget(button, 1, toolbarCol++);
	}
	m_projectContextToolbar = new ProjectContextToolbarWidget(m_toolBar);
	connect(m_projectContextToolbar, &ProjectContextToolbarWidget::historyRequested,
		this, &MainWindow::onProjectHistory);
	connect(m_projectContextToolbar, &ProjectContextToolbarWidget::remixSwitchRequested,
		this, &MainWindow::onRemixSwitchRequested);
	connect(m_projectContextToolbar, &ProjectContextToolbarWidget::newRemixRequested,
		this, &MainWindow::onNewRemixRequested);
	addWidgetToToolBar(m_projectContextToolbar, -1);
	m_toolBarLayout->setColumnStretch(100, 1);

	// Record that the application has initialized, but use the detected defaults on first launch.
	if( !ConfigManager::inst()->value( "app", "configured" ).toInt() )
	{
		ConfigManager::inst()->setValue( "app", "configured", "1" );
	}

	// Offer audio settings only if device discovery could not start playback.
	if (Engine::audioEngine()->audioDevStartFailed())
	{
		QMessageBox::critical(nullptr, "Audio device setup failed",
			tr("Failed to setup audio device for playback. Try adjusting your audio device settings (e.g. the sample rate), then restart MXM."));

		// if so, offer the audio settings section of the setup dialog
		SetupDialog sd( SetupDialog::ConfigTab::AudioSettings, this );
		sd.exec();
	}
	else if (!AudioEngine::isAudioDevNameValid(ConfigManager::inst()->value("audioengine", "audiodev")))
	{
		// Persist the working backend selected by automatic device discovery.
		ConfigManager::inst()->setValue("audioengine", "audiodev", Engine::audioEngine()->audioDevName());
	}

	// Add editor subwindows; concrete positions are computed proportionally
	// once the workspace is shown via applyDefaultWorkspaceLayout().
	addWindowedWidget(getGUI()->automationEditor());
	addWindowedWidget(getGUI()->patternEditor());
	addWindowedWidget(getGUI()->pianoRoll());
	addWindowedWidget(getGUI()->songEditor());

	getGUI()->automationEditor()->parentWidget()->hide();
	getGUI()->patternEditor()->parentWidget()->hide();
	getGUI()->pianoRoll()->parentWidget()->hide();
	getGUI()->getControllerRackView()->parentWidget()->hide();
	getGUI()->getProjectNotes()->parentWidget()->hide();
	getGUI()->songEditor()->parentWidget()->show();
	getGUI()->mixerView()->parentWidget()->show();

	// Sensible default launch geometry when no saved window state overrides it
	if (width() < 960 || height() < 640)
	{
		resize(1360, 840);
	}

	// reset window title every time we change the state of a subwindow to show the correct title
	for( const QMdiSubWindow * subWindow : workspace()->subWindowList() )
	{
		connect( subWindow, SIGNAL(windowStateChanged(Qt::WindowStates,Qt::WindowStates)), this, SLOT(resetWindowTitle()));
	}

	syncWorkingStateForProject(Engine::getSong()->projectFileName());
	updateWindowToolButtons();
}


void MainWindow::initializePluginCatalog()
{
	// PluginFactory can be created before LV2 indexing completes (for example by
	// file-browser startup). Refresh it now that the complete LV2 catalog exists.
	getPluginFactory()->refreshForLv2Catalog();
	m_pluginBrowser->populatePlugins();
	for (const Plugin::Descriptor* desc : getPluginFactory()->descriptors(Plugin::Type::Tool))
	{
		m_toolsMenu->addAction(desc->logo->pixmap(), desc->displayName);
		m_tools.push_back(ToolPlugin::instantiate(desc->name, nullptr)->createView(this));
	}
	if (!m_toolsMenu->isEmpty())
	{
		menuBar()->addMenu(m_toolsMenu)->setText(tr("&Tools"));
		connect(m_toolsMenu, SIGNAL(triggered(QAction*)), this, SLOT(showTool(QAction*)));
	}
}


int MainWindow::addWidgetToToolBar( QWidget * _w, int _row, int _col )
{
	int col = ( _col == -1 ) ? m_toolBarLayout->columnCount() + 7 : _col;
	if( _w->height() > 32 || _row == -1 )
	{
		m_toolBarLayout->addWidget( _w, 0, col, 2, 1 );
	}
	else
	{
		m_toolBarLayout->addWidget( _w, _row, col );
	}
	return( col );
}




void MainWindow::addSpacingToToolBar( int _size )
{
	m_toolBarLayout->setColumnMinimumWidth( m_toolBarLayout->columnCount() +
								7, _size );
}




SubWindow* MainWindow::addWindowedWidget(QWidget *w, Qt::WindowFlags windowFlags)
{
	// wrap the widget in our own *custom* window that patches some errors in QMdiSubWindow
	auto win = new SubWindow(m_workspace->viewport(), windowFlags);
	connect(this, &MainWindow::detachAllSubWindows, win, &SubWindow::setDetached);
	win->setWidget(w);

	if (w)
	{
		// TODO: somehow make this work on any setWidget
		connect(w, &QWidget::destroyed, win, &SubWindow::deleteLater);

		if (w->sizeHint().isValid())
		{
			auto titleBarHeight = win->titleBarHeight();
			auto frameWidth = win->frameWidth();
			QSize delta(2* frameWidth, titleBarHeight + frameWidth);
			win->resize(delta + w->sizeHint());
		}
	}

	m_workspace->addSubWindow(win);
	connect(win, &SubWindow::userGeometryChanged, this, [this]() {
		if (!m_applyingDefaultLayout) { m_autoTileWorkspace = false; }
	});
	return win;
}

void MainWindow::scheduleWorkspaceLayout()
{
	if (!m_autoTileWorkspace) { return; }
	QTimer::singleShot(0, this, [this] {
		if (m_autoTileWorkspace) { applyDefaultWorkspaceLayout(); }
	});
}

void MainWindow::applyDefaultWorkspaceLayout(bool revealDefaults)
{
	if (!m_workspace || !m_workspace->viewport()) { return; }
	const QSize vp = m_workspace->viewport()->size();
	if (vp.width() < 320 || vp.height() < 240) { return; }

	auto* gui = getGUI();
	if (!gui) { return; }

	SubWindow* songWin = subWindowFor(gui->songEditor());
	SubWindow* mixerWin = subWindowFor(gui->mixerView());
	if (!songWin || !mixerWin) { return; }

	QMdiSubWindow* previousActive = m_workspace->activeSubWindow();

	QList<QMdiSubWindow*> otherVisibleWindows;
	if (revealDefaults)
	{
		for (QMdiSubWindow* subWin : m_workspace->subWindowList(QMdiArea::StackingOrder))
		{
			if (subWin && subWin != songWin && subWin != mixerWin && subWin->isVisible())
			{
				otherVisibleWindows.append(subWin);
			}
		}
	}

	m_applyingDefaultLayout = true;

	auto placeSubWindow = [revealDefaults](SubWindow* win, const QRect& target) {
		if (!win || win->isDetached()) { return; }
		if (revealDefaults)
		{
			const auto state = win->windowState();
			if (state & (Qt::WindowMaximized | Qt::WindowMinimized))
			{
				win->setProgrammaticWindowState(
					state & ~(Qt::WindowMaximized | Qt::WindowMinimized));
			}
			win->show();
			win->setProgrammaticGeometry(target);
			return;
		}
		if (win->isVisible() && !win->isMaximized()
			&& !win->isMinimized() && !win->isFullScreen())
		{
			win->setProgrammaticGeometry(target);
		}
	};

	const int w = vp.width();
	const int h = vp.height();
	const int minMixerH = std::min(h / 2, std::max(240, mixerWin->minimumSizeHint().height()));
	const int bottomH = std::clamp(static_cast<int>(h * 0.42), minMixerH, std::max(minMixerH, h - 220));
	const int topH = std::max(180, h - bottomH);

	// Full-width stacked studio layout: Song Editor (58% top) + Mixer (42% bottom)
	placeSubWindow(songWin, QRect(0, 0, w, topH));
	placeSubWindow(mixerWin, QRect(0, topH, w, h - topH));

	if (revealDefaults)
	{
		// Keep other already-open subwindows on top of the default editors in
		// their original stacking order so Layout reset never buries them.
		for (QMdiSubWindow* otherWin : otherVisibleWindows)
		{
			if (otherWin && otherWin->isVisible())
			{
				otherWin->raise();
			}
		}

		if (!otherVisibleWindows.isEmpty())
		{
			if (previousActive && previousActive->isVisible()
				&& previousActive != songWin && previousActive != mixerWin)
			{
				m_workspace->setActiveSubWindow(previousActive);
			}
			else
			{
				m_workspace->setActiveSubWindow(otherVisibleWindows.last());
			}
		}
		else if (!previousActive || !previousActive->isVisible())
		{
			if (songWin->isVisible()) { m_workspace->setActiveSubWindow(songWin); }
			else if (mixerWin->isVisible()) { m_workspace->setActiveSubWindow(mixerWin); }
		}
	}

	m_applyingDefaultLayout = false;
	updateWindowToolButtons();
}

void MainWindow::resetDefaultWorkspaceLayout()
{
	m_autoTileWorkspace = true;
	applyDefaultWorkspaceLayout(true);
}

void MainWindow::showEvent(QShowEvent* se)
{
	QMainWindow::showEvent(se);
	if (m_autoTileWorkspace) { applyDefaultWorkspaceLayout(); }
}

void MainWindow::resizeEvent(QResizeEvent* re)
{
	QMainWindow::resizeEvent(re);
	if (isVisible()) { scheduleWorkspaceLayout(); }
}



void MainWindow::setAllSubWindowsDetached(bool detached)
{
	emit detachAllSubWindows(detached);
}


void MainWindow::resetWindowTitle()
{
	QString title(tr( "Untitled" ));

	if( Engine::getSong()->projectFileName() != "" )
	{
		title = QFileInfo( Engine::getSong()->projectFileName()
							).completeBaseName();
	}

	if( Engine::getSong()->isModified() )
	{
		title += '*';
	}

	if( getSession() == SessionState::Recover )
	{
		title += " - " + tr( "Recover session. Please save your work!" );
	}

	setWindowTitle( title + " - " + tr( "MXM %1" ).arg( MXM_VERSION ) );
}




bool MainWindow::mayChangeProject(bool stopPlayback)
{
	if( stopPlayback )
	{
		Engine::getSong()->stop();
	}

	if( !Engine::getSong()->isModified() && getSession() != SessionState::Recover )
	{
		return( true );
	}

	// Separate message strings for modified and recovered files
	QString messageTitleRecovered = tr( "Recovered project not saved" );
	QString messageRecovered = tr( "This project was recovered from the "
					"previous session. It is currently "
					"unsaved and will be lost if you don't "
					"save it. Do you want to save it now?" );

	QString messageTitleUnsaved = tr( "Project not saved" );
	QString messageUnsaved = tr( "The current project was modified since "
					"last saving. Do you want to save it "
								"now?" );

	const auto& title = getSession() == SessionState::Recover
		? messageTitleRecovered
		: messageTitleUnsaved;

	const auto& text = getSession() == SessionState::Recover
		? messageRecovered
		: messageUnsaved;

	const auto buttons = QMessageBox::Save
		| QMessageBox::Discard
		| QMessageBox::Cancel;

	auto mb = QMessageBox{QMessageBox::Question, title, text, buttons, this};
	int answer = mb.exec();

	if( answer == QMessageBox::Save )
	{
		return( saveProject() );
	}
	else if( answer == QMessageBox::Discard )
	{
		// Explicitly discarded changes must not resurrect on next launch.
		if (m_workingState && m_workingState->isOpen())
		{
			const QString curProjectPath = Engine::getSong()->projectFileName();
			if (curProjectPath.isEmpty())
			{
				const QString oldStore = m_workingState->storeFilePath();
				m_workingState->close();
				ProjectWorkingState::removeStoreFiles(oldStore);
			}
			else
			{
				updateWorkingStateFromDiskBaseline(curProjectPath);
				QByteArray restored;
				m_workingState->revertToSaved(&restored);
			}
		}
		if( getSession() == SessionState::Recover )
		{
			sessionCleanup();
		}
		return( true );
	}

	return( false );
}




void MainWindow::clearKeyModifiers()
{
	m_keyMods.m_ctrl = false;
	m_keyMods.m_shift = false;
	m_keyMods.m_alt = false;
}




void MainWindow::saveWidgetState(QWidget* w, QDomElement& de)
{
	auto* win = subWindowFor(w);
	if (!win) { return; }

	de.setAttribute("visible", bool{win->widget() && win->widget()->isVisible()});
	de.setAttribute("maximized", win->isMaximized());

	QRect normalGeometry = win->getTrueNormalGeometry();
	de.setAttribute("x", normalGeometry.x());
	de.setAttribute("y", normalGeometry.y() );
	de.setAttribute("width", normalGeometry.width());
	de.setAttribute("height", normalGeometry.height());
}

void MainWindow::restoreWidgetState(QWidget* w, const QDomElement& de)
{
	auto* win = subWindowFor(w);
	if (!win) { return; }

	QRect normalGeometry{
		de.attribute("x").toInt(),
		de.attribute("y").toInt(),
		de.attribute("width").toInt(),
		de.attribute("height").toInt(),
	};

	// Clamp restored geometry inside the visible workspace so projects saved on
	// different monitors/DPIs never strand subwindows off-screen.
	if (QMdiArea* area = win->mdiArea(); area && area->viewport())
	{
		const QSize vp = area->viewport()->size();
		if (vp.width() >= 200 && vp.height() >= 200)
		{
			if (normalGeometry.width() > 0)
			{
				normalGeometry.setWidth(std::min(normalGeometry.width(), vp.width()));
			}
			if (normalGeometry.height() > 0)
			{
				normalGeometry.setHeight(std::min(normalGeometry.height(), vp.height()));
			}
			const int maxX = std::max(0, vp.width() - std::max(120, normalGeometry.width()));
			const int maxY = std::max(0, vp.height() - std::max(80, normalGeometry.height()));
			normalGeometry.moveLeft(std::clamp(normalGeometry.x(), 0, maxX));
			normalGeometry.moveTop(std::clamp(normalGeometry.y(), 0, maxY));
		}
	}

	if (auto* mw = getGUI() ? getGUI()->mainWindow() : nullptr)
	{
		mw->m_autoTileWorkspace = false;
	}

	// First restore the window, as attempting to resize a maximized window can cause graphical glitches.
	win->setProgrammaticWindowState(win->windowState() & ~(Qt::WindowMaximized | Qt::WindowMinimized));

	// Then resize it. `QWidget::setGeometry` adjusts the size if it is invalid / under the minimum size.
	win->setProgrammaticGeometry(normalGeometry);

	// Set the window to its correct "maximized?" state.
	auto winState = win->windowState();
	winState.setFlag(Qt::WindowMaximized, de.attribute("maximized").toInt());
	win->setProgrammaticWindowState(winState);

	if (const auto visible = de.attribute("visible"); !visible.isEmpty())
	{
		win->setVisible(visible.toInt());
	}
}

void MainWindow::createNewProject()
{
	if( mayChangeProject(true) )
	{
		m_contextRefreshTimer.stop();
		if (m_workingState)
		{
			m_workingState->close();
		}
		m_historyService = std::make_unique<ProjectHistoryService>();
		if (m_historyDialog)
		{
			m_historyDialog->setHistoryService(m_historyService.get());
		}
		Engine::getSong()->createNewProject();
		resetDefaultWorkspaceLayout();
		syncWorkingStateForProject({});
	}
}




void MainWindow::openProject()
{
	if( mayChangeProject(false) )
	{
		FileDialog ofd(this, tr("Open Project"), "",
			tr("All Project Files (*.mmp *.mmpz *.mpt *.mxmp);;"
			   "MXM Projects (*.mmp *.mmpz);;"
			   "MXM Portable Packages (*.mxmp)"));

		ofd.setDirectory( ConfigManager::inst()->userProjectsDir() );
		ofd.setFileMode( FileDialog::ExistingFiles );
		if( ofd.exec () == QDialog::Accepted &&
						!ofd.selectedFiles().isEmpty() )
		{
			QString selectedFile = ofd.selectedFiles()[0];
			QString projectToOpen = selectedFile;

			if (ProjectPackageService::isPackageFile(selectedFile))
			{
				const QFileInfo pkgInfo(selectedFile);
				const QString defaultDest = QDir(pkgInfo.absolutePath())
					.absoluteFilePath(pkgInfo.completeBaseName());
				const QString destDir = QFileDialog::getExistingDirectory(
					this,
					tr("Select Folder to Unpack Portable Package"),
					defaultDest,
					QFileDialog::ShowDirsOnly | QFileDialog::DontResolveSymlinks);
				if (destDir.isEmpty())
				{
					return;
				}

				const PackageImportResult importRes = ProjectPackageService::importPackage(selectedFile, destDir);
				if (!importRes.success)
				{
					QMessageBox::critical(this, tr("Could Not Open Package"), importRes.userErrorMessage);
					return;
				}
				if (!importRes.warnings.isEmpty())
				{
					QMessageBox::warning(
						this,
						tr("Package Opened with Warnings"),
						tr("The portable package was unpacked with warnings:\n\n• %1")
							.arg(importRes.warnings.join(QStringLiteral("\n• "))));
				}
				projectToOpen = importRes.extractedProjectFilePath;
			}

			Song *song = Engine::getSong();

			song->stop();
			setCursor( Qt::WaitCursor );
			bool loadedDirectDirty = false;
			if (m_workingState && !projectToOpen.isEmpty()
				&& !projectToOpen.endsWith(QStringLiteral(".mpt"), Qt::CaseInsensitive))
			{
				const QString storePath = ProjectWorkingState::storePathForProject(projectToOpen);
				m_workingState->close();
				m_historyService = std::make_unique<ProjectHistoryService>();
				if (m_historyDialog)
				{
					m_historyDialog->setHistoryService(m_historyService.get());
				}
				QString wsErr;
				if (m_workingState->open(storePath, projectToOpen, &wsErr))
				{
					const auto existingSnap = m_workingState->readBranchSnapshot();
					if (existingSnap.has_value() && existingSnap->dirtySinceSave && !existingSnap->stateXml.isEmpty())
					{
						QByteArray diskBaseline;
						QFile file(projectToOpen);
						if (file.open(QIODevice::ReadOnly))
						{
							diskBaseline = file.readAll();
							file.close();
							if (projectToOpen.endsWith(QStringLiteral(".mmpz"), Qt::CaseInsensitive))
							{
								const QByteArray decompressed = qUncompress(diskBaseline);
								if (!decompressed.isEmpty()) { diskBaseline = decompressed; }
							}
						}
						const QFileInfo info(projectToOpen);
						if (!diskBaseline.isEmpty())
						{
							m_workingState->setSavedBaseline(
								diskBaseline,
								info.absoluteFilePath(),
								info.exists() ? info.lastModified().toMSecsSinceEpoch() : 0,
								false);
						}
						QString loadErr;
						loadedDirectDirty = loadProjectXmlPreservingPath(existingSnap->stateXml, projectToOpen, &loadErr);
						if (loadedDirectDirty)
						{
							m_historyService->ensureInitialized(projectToOpen, diskBaseline.isEmpty() ? existingSnap->stateXml : diskBaseline, m_workingState);
							clearWorkingEntityDirty();
							refreshHistoryMetadataCache();
							refreshProjectContextToolbar(false);
							if (m_historyDialog && m_historyDialog->isVisible())
							{
								m_historyDialog->refresh();
							}
						}
					}
				}
			}
			if (!loadedDirectDirty)
			{
				song->loadProject(projectToOpen);
			}
			setCursor( Qt::ArrowCursor );
		}
	}
}




bool MainWindow::saveProject()
{
	if( Engine::getSong()->projectFileName() == "" )
	{
		return( saveProjectAs() );
	}
	else if( this->guiSaveProject() )
	{
		if( getSession() == SessionState::Recover )
		{
			sessionCleanup();
		}
		return true;
	}
	return false;
}




bool MainWindow::saveProjectAs()
{
	auto optionsWidget = new SaveOptionsWidget(Engine::getSong()->getSaveOptions());
	VersionedSaveDialog sfd( this, optionsWidget, tr( "Save Project" ), "",
			tr( "MXM Project" ) + " (*.mmpz *.mmp);;" +
				tr( "MXM Project Template" ) + " (*.mpt)" );
	QString f = Engine::getSong()->projectFileName();
	if( f != "" )
	{
		sfd.setDirectory( QFileInfo( f ).absolutePath() );
		sfd.selectFile( QFileInfo( f ).fileName() );
	}
	else
	{
		sfd.setDirectory( ConfigManager::inst()->userProjectsDir() );
	}

	// Don't write over file with suffix if no suffix is provided.
	QString suffix = ConfigManager::inst()->value( "app",
							"nommpz" ).toInt() == 0
						? "mmpz"
						: "mmp" ;
	sfd.setDefaultSuffix( suffix );

	if( sfd.exec () == FileDialog::Accepted &&
		!sfd.selectedFiles().isEmpty() && sfd.selectedFiles()[0] != "" )
	{
		QString fname = sfd.selectedFiles()[0] ;
		if( sfd.selectedNameFilter().contains( "(*.mpt)" ) )
		{
			// Remove the default suffix
			fname.remove( "." + suffix );
			if( !sfd.selectedFiles()[0].endsWith( ".mpt" ) )
			{
				if( VersionedSaveDialog::fileExistsQuery( fname + ".mpt",
						tr( "Save project template" ) ) )
				{
					fname += ".mpt";
				}
			}
		}
		if( this->guiSaveProjectAs( fname ) )
		{
			if( getSession() == SessionState::Recover )
			{
				sessionCleanup();
			}
			return true;
		}
	}
	return false;
}




void MainWindow::saveProjectAsDefaultTemplate()
{
	QString defaultTemplate = ConfigManager::inst()->userTemplateDir() + "default.mpt";

	QFileInfo fileInfo(defaultTemplate);
	if (fileInfo.exists())
	{
		if (QMessageBox::warning(this,
					 tr("Overwrite default template?"),
					 tr("This will overwrite your current default template."),
					 QMessageBox::Ok,
					 QMessageBox::Cancel) != QMessageBox::Ok)
		{
			return;
		}
	}

	Engine::getSong()->saveProjectFile( defaultTemplate );
}




void MainWindow::showSettingsDialog()
{
	SetupDialog sd(SetupDialog::ConfigTab::GeneralSettings, this);
	sd.exec();
}




void MainWindow::aboutMXM()
{
	AboutDialog(this).exec();
}




void MainWindow::toggleWindow( QWidget *window, bool forceShow )
{
	// All "windows" should be inside a SubWindow, because the use of activeSubWindow() depends on it
	auto parent = dynamic_cast<QMdiSubWindow*>(window->parentWidget());
	if (parent == nullptr) { return; }

	if( forceShow ||
		m_workspace->activeSubWindow() != parent ||
		parent->isHidden() )
	{
		parent->show();
		window->show();
		if (window->isEnabled()) { window->setFocus(); }
		else { m_workspace->setActiveSubWindow(parent); }
	}
	else
	{
		parent->hide();
		refocus();
	}
	updateWindowToolButtons();
}

void MainWindow::updateWindowToolButtons()
{
	auto* gui = getGUI();
	if (!gui) { return; }

	const std::array<QWidget*, 7> widgets = {
		gui->songEditor(),
		gui->patternEditor(),
		gui->pianoRoll(),
		gui->automationEditor(),
		gui->mixerView(),
		gui->getControllerRackView(),
		gui->getProjectNotes()
	};

	for (std::size_t i = 0; i < m_windowToolButtons.size(); ++i)
	{
		ToolButton* button = m_windowToolButtons[i];
		QWidget* w = widgets[i];
		if (!button) { continue; }

		const auto* subWin = subWindowFor(w);
		const bool isOpen = subWin ? (subWin->isVisible() && !subWin->isMinimized())
			: (w && w->isVisible());
		if (button->isChecked() != isOpen)
		{
			button->setChecked(isOpen);
		}
		if (auto* opacity = qobject_cast<QGraphicsOpacityEffect*>(button->graphicsEffect()))
		{
			const qreal targetOpacity = isOpen ? 1.0 : 0.5;
			if (!qFuzzyCompare(opacity->opacity(), targetOpacity))
			{
				opacity->setOpacity(targetOpacity);
			}
		}
	}
}



void MainWindow::toggleFullscreen()
{
	if ( !isFullScreen() )
	{
		maximized = isMaximized();
		showFullScreen();
	}
	else
	{
		maximized ? showMaximized() : showNormal();
	}
}



/*
 * When an editor window with focus is toggled off, attempt to set focus
 * to the next visible editor window, or if none are visible, set focus
 * to the parent window.
 */
void MainWindow::refocus()
{
	const auto gui = getGUI();

	// Attempt to set the focus on the first of these editors that is not hidden...
	for (auto editorParent : { gui->songEditor()->parentWidget(), gui->patternEditor()->parentWidget(),
		gui->pianoRoll()->parentWidget(), gui->automationEditor()->parentWidget() })
	{
		if (!editorParent->isHidden())
		{
			editorParent->setFocus();
			return;
		}
	}

	// ... otherwise set the focus on the main window.
	this->setFocus();
}




void MainWindow::togglePatternEditorWin( bool forceShow )
{
	toggleWindow( getGUI()->patternEditor(), forceShow );
}




void MainWindow::toggleSongEditorWin()
{
	toggleWindow( getGUI()->songEditor() );
}




void MainWindow::toggleProjectNotesWin()
{
	toggleWindow( getGUI()->getProjectNotes() );
}




void MainWindow::togglePianoRollWin()
{
	toggleWindow( getGUI()->pianoRoll() );
}




void MainWindow::toggleAutomationEditorWin()
{
	toggleWindow( getGUI()->automationEditor() );
}




void MainWindow::toggleMixerWin()
{
	toggleWindow( getGUI()->mixerView() );
}



void MainWindow::toggleMicrotunerWin()
{
	toggleWindow( getGUI()->getMicrotunerConfig() );
}




void MainWindow::updateViewMenu()
{
	m_viewMenu->clear();
	// TODO: get current visibility for these and indicate in menu?
	for (const auto& tool : kWindowTools)
	{
		const QString label = QCoreApplication::translate(kMainWindowContext, tool.menuLabel);
		m_viewMenu->addAction(embed::getIconPixmap(tool.menuIcon),
			label + QString("\tCtrl+%1").arg(tool.index), this, tool.slot);
	}

	m_viewMenu->addSeparator();
	m_viewMenu->addAction(embed::getIconPixmap("fullscreen"),
		tr("Fullscreen") + "\tF11", this, SLOT(toggleFullscreen()));
	m_viewMenu->addSeparator();

	auto resetLayoutAction = m_viewMenu->addAction(embed::getIconPixmap("restore"),
		tr("Reset default workspace layout"),
		this, &MainWindow::resetDefaultWorkspaceLayout);
	resetLayoutAction->setShortcut(QKeySequence{Qt::CTRL | Qt::SHIFT | Qt::Key_0});
	resetLayoutAction->setShortcutContext(Qt::ApplicationShortcut);

	m_viewMenu->addSeparator();

	auto detachAllAction = m_viewMenu->addAction(embed::getIconPixmap("detach"),
		tr("Detach all subwindows"),
		this, [this]() { setAllSubWindowsDetached(true); });
	detachAllAction->setShortcut(QKeySequence{Qt::CTRL | Qt::SHIFT | Qt::Key_D});

	auto attachAllAction = m_viewMenu->addAction(embed::getIconPixmap("detach"),
		tr("Attach all subwindows"),
		this, [this]() { setAllSubWindowsDetached(false); });
	attachAllAction->setShortcut(QKeySequence{Qt::CTRL | Qt::ALT | Qt::SHIFT | Qt::Key_D});

	detachAllAction->setShortcutContext(Qt::ApplicationShortcut);
	attachAllAction->setShortcutContext(Qt::ApplicationShortcut);

	m_viewMenu->addSeparator();

	// Look & feel options that are safe to toggle at runtime.
	auto addUiToggle = [this](const QString& text, const char* key) {
		auto* action = new QAction(text, m_viewMenu);
		action->setData(key);
		action->setCheckable(true);
		action->setChecked(ConfigManager::inst()->value("ui", key).toInt());
		m_viewMenu->addAction(action);
	};
	addUiToggle(tr("Smooth scroll"), "smoothscroll");
	addUiToggle(tr("Enable note labels in piano roll"), "printnotelabels");
}




void MainWindow::updateConfig( QAction * _who )
{
	const QString tag = _who->data().toString();
	const bool checked = _who->isChecked();

	const char* key = tag == "smoothscroll" ? "smoothscroll"
		: tag == "printnotelabels" ? "printnotelabels" : nullptr;
	if (key)
	{
		ConfigManager::inst()->setValue("ui", key, QString::number(checked));
	}
}



void MainWindow::onToggleMetronome()
{
	Engine::getSong()->metronome().setActive(m_metronomeToggle->isChecked());
}




void MainWindow::toggleControllerRack()
{
	toggleWindow( getGUI()->getControllerRackView() );
}




void MainWindow::updatePlayPauseIcons()
{
	auto* gui = getGUI();
	Editor* editors[] = {gui->songEditor(), gui->automationEditor(),
		gui->patternEditor(), gui->pianoRoll()};
	for (Editor* editor : editors) { editor->setPauseIcon(false); }
	if (!Engine::getSong()->isPlaying()) { return; }

	Editor* active = nullptr;
	switch (Engine::getSong()->playMode())
	{
		case Song::PlayMode::Song: active = gui->songEditor(); break;
		case Song::PlayMode::AutomationClip: active = gui->automationEditor(); break;
		case Song::PlayMode::Pattern: active = gui->patternEditor(); break;
		case Song::PlayMode::MidiClip: active = gui->pianoRoll(); break;
		default: break;
	}
	if (active) { active->setPauseIcon(true); }
}


void MainWindow::updateUndoRedoButtons()
{
	// when the edit menu is shown, grey out the undo/redo buttons if there's nothing to undo/redo
	// else, un-grey them
	m_undoAction->setEnabled(Engine::projectJournal()->canUndo());
	m_redoAction->setEnabled(Engine::projectJournal()->canRedo());
}



void MainWindow::undo()
{
	Engine::projectJournal()->undo();
}




void MainWindow::redo()
{
	Engine::projectJournal()->redo();
}




void MainWindow::closeEvent( QCloseEvent * _ce )
{
	m_contextRefreshTimer.stop();
	if (m_historyDialog && m_historyDialog->isVisible())
	{
		m_historyDialog->hide();
	}
	Engine::getSong()->stop();

	if (m_workingState && m_workingState->isOpen())
	{
		const QString curProjectPath = Engine::getSong()->projectFileName();
		const bool isDirty = Engine::getSong()->isModified();
		const DirtyWorkingEntities dirty = takeDirtyWorkingEntities();
		bool enqueuedIncremental = false;

		if (!dirty.fullSnapshotRequired
			&& !dirty.entityKeys.isEmpty()
			&& m_workingState->activeBranchHasEntities())
		{
#if QT_VERSION < QT_VERSION_CHECK(6, 6, 0)
			qSetGlobalQHashSeed(0);
#else
			QHashSeed::setDeterministicGlobalSeed();
#endif
			std::vector<WorkingEntityUpdate> updates;
			updates.reserve(static_cast<std::size_t>(dirty.entityKeys.size()));
			bool allCaptured = true;
			{
				ScopedCachedPluginState cacheGuard(true);
				for (const QString& key : dirty.entityKeys)
				{
					WorkingEntityUpdate upd;
					if (!captureWorkingEntityUpdate(key, &upd))
					{
						allCaptured = false;
						break;
					}
					updates.push_back(std::move(upd));
				}
			}
#if QT_VERSION < QT_VERSION_CHECK(6, 6, 0)
			qSetGlobalQHashSeed(-1);
#else
			QHashSeed::resetRandomGlobalSeed();
#endif
			if (allCaptured && !updates.empty())
			{
				const quint64 seq = m_workingState->enqueueEntityUpdates(updates);
				m_workingState->waitForSequence(seq);
				enqueuedIncremental = true;
			}
		}

		if (!enqueuedIncremental
			&& (dirty.fullSnapshotRequired
				|| (!dirty.entityKeys.isEmpty() && !m_workingState->activeBranchHasEntities())))
		{
			const QByteArray liveXml = snapshotCurrentSongXml(nullptr, true);
			if (!liveXml.isEmpty())
			{
				const quint64 seq = m_workingState->enqueueStateUpdate(liveXml);
				m_workingState->waitForSequence(seq);
			}
		}

		const QString oldStore = m_workingState->storeFilePath();
		m_workingState->close();
		if (curProjectPath.isEmpty() && !isDirty)
		{
			// Clean close of an unmodified unsaved project removes its ephemeral store.
			ProjectWorkingState::removeStoreFiles(oldStore);
		}
	}

	sessionCleanup();
	_ce->accept();
}




void MainWindow::sessionCleanup()
{
	// delete recover session files
	QFile::remove( ConfigManager::inst()->recoveryFile() );
	setSession( SessionState::Normal );
}




bool MainWindow::eventFilter(QObject* watched, QEvent* event)
{
	const auto isWinDeactivate = [](QEvent* event) -> bool
	{
		if (event->type() == QEvent::WindowDeactivate) { return true; }

		if (event->type() == QEvent::FocusOut)
		{
			auto* fe = static_cast<QFocusEvent*>(event);
			switch (fe->reason())
			{
			case Qt::ActiveWindowFocusReason: [[fallthrough]];
			case Qt::PopupFocusReason: [[fallthrough]];
			case Qt::OtherFocusReason:
				return true;
			default:
				break;
			}
		}

		return false;
	};

	// Clear modifiers when the window has been unfocused (install event filter on the window itself)
	if (dynamic_cast<MainWindow*>(watched) != nullptr && isWinDeactivate(event))
	{
		clearKeyModifiers();
		return QObject::eventFilter(watched, event);
	}

	// Block tooltips globally (install event filter on QApplication instance)
	if (event->type() == QEvent::ToolTip) { return true; }

	return QObject::eventFilter(watched, event);
}




void MainWindow::keyPressEvent( QKeyEvent * _ke )
{
	switch( _ke->key() )
	{
		case Qt::Key_Control: m_keyMods.m_ctrl = true; break;
		case Qt::Key_Shift: m_keyMods.m_shift = true; break;
		case Qt::Key_Alt: m_keyMods.m_alt = true; break;
		case Qt::Key_Space:
		{
			if (Editor::lastPlayedEditor() != nullptr)
			{
				if (m_keyMods.m_shift) { Editor::lastPlayedEditor()->togglePause(); }
				else { Editor::lastPlayedEditor()->togglePlayStop(); }
			}
			break;
		}
		default:
		{
			InstrumentTrackWindow * w =
						InstrumentTrackView::topLevelInstrumentTrackWindow();
			if( w )
			{
				w->pianoView()->keyPressEvent( _ke );
			}
			if( !_ke->isAccepted() )
			{
				QMainWindow::keyPressEvent( _ke );
			}
		}
	}
}




void MainWindow::keyReleaseEvent( QKeyEvent * _ke )
{
	switch( _ke->key() )
	{
		case Qt::Key_Control: m_keyMods.m_ctrl = false; break;
		case Qt::Key_Shift: m_keyMods.m_shift = false; break;
		case Qt::Key_Alt: m_keyMods.m_alt = false; break;
		default:
			if( InstrumentTrackView::topLevelInstrumentTrackWindow() )
			{
				InstrumentTrackView::topLevelInstrumentTrackWindow()->
					pianoView()->keyReleaseEvent( _ke );
			}
			if( !_ke->isAccepted() )
			{
				QMainWindow::keyReleaseEvent( _ke );
			}
	}
}




void MainWindow::timerEvent( QTimerEvent * _te)
{
	emit periodicUpdate();
}


QLabel* MainWindow::createRecordingStatusOverlay(QWidget* parent)
{
	auto* overlay = new QLabel(parent);
	overlay->setObjectName(QStringLiteral("recordingCountdown"));
	overlay->setAlignment(Qt::AlignCenter);
	overlay->setTextFormat(Qt::RichText);
	overlay->setStyleSheet(QStringLiteral(
		"QLabel#recordingCountdown { color: %1; background: %2; "
		"border: 2px solid %3; border-radius: 12px; padding: 16px 32px; }")
		.arg(theme::cssColor(theme::textPrimary()),
			theme::cssColor(theme::withAlpha(theme::voidBg(), 220)),
			theme::cssColor(theme::signalRed())));
	overlay->hide();
	return overlay;
}


void MainWindow::updateRecordingOverlay(QLabel* overlay, QWidget* host)
{
	auto* song = Engine::getSong();
	if (!song || !overlay || !host) { return; }
	const bool active = song->recording().isActive();
	overlay->setVisible(active);
	if (!active) { return; }

	const QString html = getGUI()->mainWindow()->recordingStatusText();
	if (overlay->text() != html)
	{
		overlay->setText(html);
		overlay->adjustSize();
	}
	overlay->move(host->rect().center() - overlay->rect().center());
	overlay->raise();
}


bool MainWindow::confirmWithDontAskAgain(QWidget* parent, const char* configClass,
	const char* configKey, const QString& title, const QString& message)
{
	if (!ConfigManager::inst()->value(configClass, configKey, "1").toInt())
	{
		return true;
	}

	auto* askAgainCheckBox = new QCheckBox(tr("Don't ask again"), nullptr);
	const auto onCheckedStateChanged = [configClass, configKey](auto state) {
		ConfigManager::inst()->setValue(configClass, configKey,
			state != Qt::Unchecked ? "0" : "1");
	};
#if (QT_VERSION >= QT_VERSION_CHECK(6, 7, 0))
	QObject::connect(askAgainCheckBox, &QCheckBox::checkStateChanged, onCheckedStateChanged);
#else
	QObject::connect(askAgainCheckBox, &QCheckBox::stateChanged, onCheckedStateChanged);
#endif

	QMessageBox mb(parent);
	mb.setText(message);
	mb.setWindowTitle(title);
	mb.setIcon(QMessageBox::Warning);
	mb.addButton(QMessageBox::Cancel);
	mb.addButton(QMessageBox::Ok);
	mb.setCheckBox(askAgainCheckBox);
	mb.setDefaultButton(QMessageBox::Cancel);
	return mb.exec() == QMessageBox::Ok;
}


QString MainWindow::recordingStatusText() const
{
	auto* song = Engine::getSong();
	if (!song) { return {}; }

	const auto& session = song->recording();
	QString text;
	const auto phase = session.phase();
	if (phase == RecordingSession::Phase::CountingIn)
	{
		text = QString::number(session.countInSecondsRemaining());
	}
	else if (phase == RecordingSession::Phase::WaitingForTrigger) { text = tr("WAIT"); }
	else { text = tr("REC"); }

	// Show a visual metronome pulse alongside the state. During count-in its
	// pulse follows the once-per-second audio cues; while waiting for input or
	// capturing it follows the song tempo.
	const auto rate = std::max<sample_rate_t>(Engine::audioEngine()->outputSampleRate(), 1);
	const auto clock = session.sampleClock();
	bool tick = false;
	if (phase == RecordingSession::Phase::CountingIn)
	{
		tick = clock % rate < rate / 8;
	}
	else if (phase == RecordingSession::Phase::WaitingForTrigger || session.isCapturing())
	{
		const auto tempo = std::max<bpm_t>(song->getTempo(), 1);
		const auto beatFrames = std::max<f_cnt_t>(1, static_cast<f_cnt_t>(rate) * 60 / tempo);
		const auto elapsed = session.isCapturing() ? clock - session.captureStartSample() : clock;
		tick = elapsed % beatFrames < std::max<f_cnt_t>(1, beatFrames / 8);
	}

	QString stopHint;
	if (m_stopRecordingAction)
	{
		const auto binding = m_stopRecordingAction->shortcut().toString(QKeySequence::NativeText);
		if (!binding.isEmpty()) { stopHint = tr("%1: STOP").arg(binding); }
	}
	if (stopHint.isEmpty()) { stopHint = tr("STOP"); }

	const auto escapedText = text.toHtmlEscaped();
	const auto tickColor = theme::cssColor(tick ? theme::signalRed() : theme::textSecondary());
	const auto tickGlyph = tick ? QStringLiteral("●") : QStringLiteral("○");
	return QStringLiteral(
		"<div style='font-size:64pt;font-weight:bold;color:%6'>%1 "
		"<span style='font-size:42pt;color:%2'>%3</span></div>"
		"<div style='font-size:11pt;font-weight:normal;color:%7;margin-top:8px'>"
		"%4&nbsp;&nbsp;&nbsp; %5</div>")
		.arg(escapedText, tickColor, tickGlyph, tr("METRONOME"), stopHint,
			theme::cssColor(theme::textPrimary()),
			theme::cssColor(theme::textSecondary()));
}


void MainWindow::updateRecordingStatus()
{
	if (auto* mixer = Engine::mixer()) { mixer->serviceLatencyChanges(); }
	auto* song = Engine::getSong();
	if (!song || !m_stopRecordingAction) { return; }
	song->recording().service();
	m_stopRecordingAction->setEnabled(song->recording().isActive());
}





void MainWindow::showTool( QAction * _idx )
{
	PluginView * p = m_tools[m_toolsMenu->actions().indexOf( _idx )];
	p->show();
	p->parentWidget()->show();
	p->setFocus();
}




void MainWindow::browseHelp()
{
	// file:// alternative for offline help
	QString url = "https://lmms.io/documentation/";
	QDesktopServices::openUrl( url );
	// TODO: Handle error
}




void MainWindow::autoSave()
{
	// Legacy periodic recover.mmp autosave is superseded by continuous SQLite
	// working-state persistence in ProjectWorkingState.
	m_autoSaveTimer.stop();
}

void MainWindow::onExportProjectMidi()
{
	FileDialog efd( this );

	efd.setFileMode( FileDialog::AnyFile );

	QStringList types;
	types << tr("MIDI File (*.mid)");
	efd.setNameFilters( types );
	selectExportFile(efd, tr("untitled"), ".mid");
	efd.setDefaultSuffix( "mid");
	efd.setWindowTitle( tr( "Select file for project-export..." ) );

	efd.setAcceptMode( FileDialog::AcceptSave );


	if( efd.exec() == QDialog::Accepted && !efd.selectedFiles().isEmpty() && !efd.selectedFiles()[0].isEmpty() )
	{
		const QString suffix = ".mid";

		QString export_filename = efd.selectedFiles()[0];
		if (!export_filename.endsWith(suffix)) export_filename += suffix;

		Engine::getSong()->exportProjectMidi(PathUtil::stringToPath(export_filename));
	}
}

void MainWindow::exportProject(bool multiExport)
{
	QString const & projectFileName = Engine::getSong()->projectFileName();

	FileDialog efd( getGUI()->mainWindow() );

	if ( multiExport )
	{
		efd.setFileMode( FileDialog::Directory);
		efd.setWindowTitle( tr( "Select directory for writing exported tracks..." ) );
		if( !projectFileName.isEmpty() )
		{
			efd.setDirectory( QFileInfo( projectFileName ).absolutePath() );
		}
	}
	else
	{
		efd.setFileMode( FileDialog::AnyFile );
		int idx = 0;
		QStringList types;
		while( ProjectRenderer::fileEncodeDevices[idx].m_fileFormat != ProjectRenderer::ExportFileFormat::Count)
		{
			if(ProjectRenderer::fileEncodeDevices[idx].isAvailable()) {
				types << tr(ProjectRenderer::fileEncodeDevices[idx].m_description);
			}
			++idx;
		}
		efd.setNameFilters( types );
		selectExportFile(efd, tr("untitled"), ProjectRenderer::fileEncodeDevices[0].m_extension);
		efd.setWindowTitle( tr( "Select file for project-export..." ) );
	}

	QString suffix = "wav";
	efd.setDefaultSuffix( suffix );
	efd.setAcceptMode( FileDialog::AcceptSave );

	if( efd.exec() == QDialog::Accepted && !efd.selectedFiles().isEmpty() &&
					 !efd.selectedFiles()[0].isEmpty() )
	{

		QString exportFileName = efd.selectedFiles()[0];
		if ( !multiExport )
		{
			int stx = efd.selectedNameFilter().indexOf( "(*." );
			int etx = efd.selectedNameFilter().indexOf( ")" );

			if ( stx > 0 && etx > stx )
			{
				// Get first extension from selected dropdown.
				// i.e. ".wav" from "WAV-File (*.wav), Dummy-File (*.dum)"
				suffix = efd.selectedNameFilter().mid( stx + 2, etx - stx - 2 ).split( " " )[0].trimmed();

				Qt::CaseSensitivity cs = Qt::CaseSensitive;
#if defined(MXM_BUILD_APPLE) || defined(MXM_BUILD_WIN32)
				cs = Qt::CaseInsensitive;
#endif
				exportFileName.remove( "." + suffix, cs );
				if ( efd.selectedFiles()[0].endsWith( suffix ) )
				{
					if( VersionedSaveDialog::fileExistsQuery( exportFileName + suffix,
							tr( "Save project" ) ) )
					{
						exportFileName += suffix;
					}
				}
			}
		}

		ExportProjectDialog epd(exportFileName,
			multiExport ? ExportProjectDialog::Mode::ExportTracks : ExportProjectDialog::Mode::ExportProject,
			getGUI()->mainWindow());
		epd.exec();
	}
}

void MainWindow::handleSaveResult(QString const & filename, bool songSavedSuccessfully)
{
	if (songSavedSuccessfully)
	{
		m_contextRefreshTimer.stop();
		TextFloat::displayMessage( tr( "Project saved" ), tr( "The project %1 is now saved.").arg( filename ),
				embed::getIconPixmap( "project_save", 24, 24 ), 2000 );
		ConfigManager::inst()->addRecentlyOpenedProject(filename);

		if (m_workingState && !filename.isEmpty())
		{
			const QFileInfo info(filename);
			QByteArray savedXml = snapshotCurrentSongXml();
			if (savedXml.isEmpty())
			{
				QFile file(filename);
				if (file.open(QIODevice::ReadOnly))
				{
					savedXml = file.readAll();
					file.close();
					if (filename.endsWith(QStringLiteral(".mmpz"), Qt::CaseInsensitive))
					{
						const QByteArray decompressed = qUncompress(savedXml);
						if (!decompressed.isEmpty()) { savedXml = decompressed; }
					}
				}
			}

			if (!m_workingState->isOpen() || m_workingState->canonicalProjectPath() != info.absoluteFilePath())
			{
				QString openErr;
				const QString storePath = ProjectWorkingState::storePathForProject(filename);
				if (!m_workingState->open(storePath, filename, &openErr))
				{
					statusBar()->showMessage(openErr, 8000);
				}
			}

			if (m_workingState->isOpen())
			{
				m_workingState->resetToBaseline(
					savedXml,
					info.absoluteFilePath(),
					info.exists() ? info.lastModified().toMSecsSinceEpoch() : 0);
				clearWorkingEntityDirty();
				m_cachedNetChanges = NetChangeSummary{};

				if (m_historyService && !savedXml.isEmpty())
				{
					m_historyService->ensureInitialized(filename, savedXml, m_workingState);
					const HistoryOperationResult saveRes = m_historyService->recordSave(
						savedXml, *m_workingState, info.absolutePath());
					if (!saveRes.success && !saveRes.userErrorMessage.isEmpty())
					{
						statusBar()->showMessage(saveRes.userErrorMessage, 8000);
					}
				}
			}
		}

		resetWindowTitle();
		refreshHistoryMetadataCache();
		refreshProjectContextToolbar(false);
		if (m_historyDialog && m_historyDialog->isVisible())
		{
			m_historyDialog->refresh();
		}
	}
	else
	{
		TextFloat::displayMessage( tr( "Project NOT saved." ), tr( "The project %1 was not saved!" ).arg(filename),
				embed::getIconPixmap( "error" ), 4000 );
	}
}

bool MainWindow::guiSaveProject()
{
	Song * song = Engine::getSong();
	bool const songSaveResult = song->guiSaveProject();
	handleSaveResult(song->projectFileName(), songSaveResult);

	return songSaveResult;
}

bool MainWindow::guiSaveProjectAs( const QString & filename )
{
	Song * song = Engine::getSong();
	bool const songSaveResult = song->guiSaveProjectAs(filename);
	handleSaveResult(filename, songSaveResult);

	return songSaveResult;
}

void MainWindow::onExportProject()
{
	exportProject();
}

void MainWindow::onExportProjectTracks()
{
	exportProject(true);
}

void MainWindow::onProjectHistory()
{
	if (m_historyDialog && m_historyDialog->isVisible() && !m_historyDialog->isMinimized())
	{
		m_historyDialog->hide();
		if (m_projectContextToolbar)
		{
			m_projectContextToolbar->setHistoryOpen(false);
		}
		return;
	}

	if (!m_historyDialog)
	{
		m_historyDialog = new ProjectHistoryDialog(m_workingState, m_historyService.get(), this);
		m_historyDialog->setModal(false);
		connect(m_historyDialog, &ProjectHistoryDialog::projectRestoreStarting, this, [this] {
			m_suppressProjectLoadedSync = true;
		});
		connect(m_historyDialog, &ProjectHistoryDialog::projectRestoreFinished, this, [this] {
			m_suppressProjectLoadedSync = false;
		});
		connect(m_historyDialog, &ProjectHistoryDialog::historyChanged, this, [this] {
			refreshHistoryMetadataCache();
			refreshProjectContextToolbar(false);
		});
		connect(m_historyDialog, &ProjectHistoryDialog::visibilityChanged, this, [this](bool visible) {
			if (m_projectContextToolbar)
			{
				m_projectContextToolbar->setHistoryOpen(visible);
			}
		});
	}
	else
	{
		m_historyDialog->setHistoryService(m_historyService.get());
		m_historyDialog->refresh();
	}

	m_historyDialog->show();
	m_historyDialog->raise();
	m_historyDialog->activateWindow();
	if (m_projectContextToolbar)
	{
		m_projectContextToolbar->setHistoryOpen(true);
	}
}

void MainWindow::onProjectPortability()
{
	ProjectPortabilityDialog dialog(this);
	dialog.exec();
}

void MainWindow::syncWorkingStateForProject(const QString& projectFilePath)
{
	m_contextRefreshTimer.stop();
	if (!m_workingState) { return; }

	m_workingState->close();
	m_historyService = std::make_unique<ProjectHistoryService>();
	if (m_historyDialog)
	{
		m_historyDialog->setHistoryService(m_historyService.get());
	}

	QString err;
	if (projectFilePath.isEmpty() || projectFilePath.endsWith(QStringLiteral(".mpt"), Qt::CaseInsensitive))
	{
		const QString oldStore = m_workingState->storeFilePath();
		const QString storePath = ProjectWorkingState::createEphemeralStorePath();
		if (!m_workingState->open(storePath, QString(), &err))
		{
			statusBar()->showMessage(err, 8000);
			m_cachedNetChanges = NetChangeSummary{};
			refreshHistoryMetadataCache();
			refreshProjectContextToolbar(false);
			return;
		}
		if (!oldStore.isEmpty() && oldStore != storePath
			&& QFileInfo(oldStore).fileName().startsWith(QStringLiteral("unsaved-")))
		{
			ProjectWorkingState::removeStoreFiles(oldStore);
		}
		const QByteArray snapshotXml = snapshotCurrentSongXml();
		m_workingState->resetToBaseline(snapshotXml, QString(), 0);
		clearWorkingEntityDirty();
		m_cachedNetChanges = NetChangeSummary{};
		refreshHistoryMetadataCache();
		refreshProjectContextToolbar(false);
		return;
	}

	const QString storePath = ProjectWorkingState::storePathForProject(projectFilePath);
	if (!m_workingState->open(storePath, projectFilePath, &err))
	{
		statusBar()->showMessage(err, 8000);
		m_cachedNetChanges = NetChangeSummary{};
		refreshHistoryMetadataCache();
		refreshProjectContextToolbar(false);
		return;
	}

	// Read the baseline straight from the saved file instead of dumping every
	// loaded plugin's binary state again on the GUI thread after the progress
	// dialog has already closed.
	QByteArray baselineXml;
	{
		QFile file(projectFilePath);
		if (file.open(QIODevice::ReadOnly))
		{
			baselineXml = file.readAll();
			file.close();
			if (projectFilePath.endsWith(QStringLiteral(".mmpz"), Qt::CaseInsensitive))
			{
				const QByteArray decompressed = qUncompress(baselineXml);
				if (!decompressed.isEmpty()) { baselineXml = decompressed; }
			}
		}
	}
	if (baselineXml.isEmpty())
	{
		baselineXml = snapshotCurrentSongXml(nullptr, true);
	}

	const QFileInfo info(projectFilePath);
	const auto existingSnap = m_workingState->readBranchSnapshot();
	const bool hasDirtyWorkingState = existingSnap.has_value()
		&& existingSnap->dirtySinceSave
		&& !existingSnap->stateXml.isEmpty();

	if (hasDirtyWorkingState)
	{
		// Automatically resume the project's last committed working state without prompting.
		m_workingState->setSavedBaseline(
			baselineXml,
			info.absoluteFilePath(),
			info.exists() ? info.lastModified().toMSecsSinceEpoch() : 0,
			false);
		QString loadErr;
		loadProjectXmlPreservingPath(existingSnap->stateXml, projectFilePath, &loadErr);
		m_historyService->ensureInitialized(projectFilePath, baselineXml, m_workingState);
		refreshHistoryMetadataCache();
		refreshProjectContextToolbar(false);
		return;
	}

	m_workingState->resetToBaseline(
		baselineXml,
		info.absoluteFilePath(),
		info.exists() ? info.lastModified().toMSecsSinceEpoch() : 0,
		false);
	clearWorkingEntityDirty();
	m_cachedNetChanges = NetChangeSummary{};

	m_historyService->ensureInitialized(projectFilePath, baselineXml, m_workingState);
	refreshHistoryMetadataCache();
	refreshProjectContextToolbar(false);
	if (m_historyDialog && m_historyDialog->isVisible())
	{
		m_historyDialog->refresh();
	}
}

bool MainWindow::resumeWorkingState(const RecoverableWorkingState& state)
{
	m_contextRefreshTimer.stop();
	if (!m_workingState)
	{
		return false;
	}

	m_workingState->close();
	m_historyService = std::make_unique<ProjectHistoryService>();
	if (m_historyDialog)
	{
		m_historyDialog->setHistoryService(m_historyService.get());
	}

	QString err;
	if (!m_workingState->open(state.storePath, state.canonicalProjectPath, &err, /*forceTakeLock=*/true))
	{
		statusBar()->showMessage(err, 8000);
		return false;
	}

	QString loadErr;
	if (!loadProjectXmlPreservingPath(state.stateXml, state.canonicalProjectPath, &loadErr))
	{
		statusBar()->showMessage(loadErr, 8000);
		return false;
	}

	if (!state.canonicalProjectPath.isEmpty() && QFileInfo::exists(state.canonicalProjectPath))
	{
		updateWorkingStateFromDiskBaseline(state.canonicalProjectPath);
		m_historyService->ensureInitialized(state.canonicalProjectPath, state.stateXml, m_workingState);
	}

	resetWindowTitle();
	clearWorkingEntityDirty();
	refreshHistoryMetadataCache();
	refreshProjectContextToolbar(false);
	statusBar()->showMessage(tr("Resumed your last working state."), 5000);
	return true;
}

QByteArray MainWindow::snapshotCurrentSongXml(QString* errorOut, bool allowCachedPluginState) const
{
	Song* song = Engine::getSong();
	if (!song)
	{
		if (errorOut) { *errorOut = tr("No active project is currently loaded."); }
		return {};
	}

	const QByteArray xml = song->saveProjectToByteArray(allowCachedPluginState);
	if (xml.isEmpty() && errorOut)
	{
		*errorOut = tr("Could not capture the current project state.");
	}
	return xml;
}

bool MainWindow::loadProjectXmlPreservingPath(const QByteArray& xmlBytes,
	const QString& canonicalPath,
	QString* errorOut)
{
	Song* song = Engine::getSong();
	if (!song)
	{
		if (errorOut) { *errorOut = tr("No active project is currently loaded."); }
		return false;
	}

	QTemporaryFile tmp(QDir::tempPath() + QStringLiteral("/mxm-remix-XXXXXX.mmp"));
	tmp.setAutoRemove(true);
	if (!tmp.open())
	{
		if (errorOut) { *errorOut = tr("Could not prepare the remix for loading."); }
		return false;
	}
	if (tmp.write(xmlBytes) != xmlBytes.size())
	{
		if (errorOut) { *errorOut = tr("Could not write the remix to a temporary file."); }
		return false;
	}
	const QString tmpPath = tmp.fileName();
	tmp.close();

	m_suppressProjectLoadedSync = true;
	song->loadProject(tmpPath);
	m_suppressProjectLoadedSync = false;
	if (!canonicalPath.isEmpty())
	{
		song->setProjectFileName(canonicalPath);
	}
	return true;
}

void MainWindow::refreshHistoryMetadataCache()
{
	Song* song = Engine::getSong();
	const QString projectPath = song ? song->projectFileName() : QString();
	const bool hasHistory = !projectPath.isEmpty() && m_historyService && m_historyService->isInitialized();
	m_cachedHasHistory = hasHistory;
	if (!hasHistory)
	{
		m_cachedActiveRemix = tr("Main");
		m_cachedRemixNames = { tr("Main") };
		m_cachedVersionNumber = 0;
		return;
	}

	m_cachedActiveRemix = m_historyService->currentVariationName();
	m_cachedRemixNames.clear();
	for (const ProjectVariation& remix : m_historyService->listVariations(m_workingState))
	{
		m_cachedRemixNames.append(remix.name);
	}
	m_cachedVersionNumber = std::max(1, m_historyService->currentVersionNumber());
}

void MainWindow::refreshProjectContextToolbar(bool snapshotLiveSong)
{
	if (!m_projectContextToolbar)
	{
		return;
	}

	if (snapshotLiveSong && m_workingState && m_workingState->isOpen())
	{
		const DirtyWorkingEntities dirty = takeDirtyWorkingEntities();
		bool enqueuedIncremental = false;
		if (!dirty.fullSnapshotRequired
			&& !dirty.entityKeys.isEmpty()
			&& m_workingState->activeBranchHasEntities())
		{
#if QT_VERSION < QT_VERSION_CHECK(6, 6, 0)
			qSetGlobalQHashSeed(0);
#else
			QHashSeed::setDeterministicGlobalSeed();
#endif
			std::vector<WorkingEntityUpdate> updates;
			updates.reserve(static_cast<std::size_t>(dirty.entityKeys.size()));
			bool allCaptured = true;
			{
				ScopedCachedPluginState cacheGuard(true);
				for (const QString& key : dirty.entityKeys)
				{
					WorkingEntityUpdate upd;
					if (!captureWorkingEntityUpdate(key, &upd))
					{
						allCaptured = false;
						break;
					}
					updates.push_back(std::move(upd));
				}
			}
#if QT_VERSION < QT_VERSION_CHECK(6, 6, 0)
			qSetGlobalQHashSeed(-1);
#else
			QHashSeed::resetRandomGlobalSeed();
#endif
			if (allCaptured && !updates.empty())
			{
				m_workingState->enqueueEntityUpdates(updates);
				enqueuedIncremental = true;
			}
		}

		if (!enqueuedIncremental)
		{
			const QByteArray liveXml = snapshotCurrentSongXml(nullptr, true);
			if (!liveXml.isEmpty())
			{
				m_workingState->enqueueStateUpdate(liveXml);
			}
		}
	}

	m_projectContextToolbar->updateContext(
		m_cachedHasHistory,
		m_cachedActiveRemix,
		m_cachedRemixNames,
		m_cachedVersionNumber,
		m_cachedNetChanges);
}

void MainWindow::onRemixSwitchRequested(const QString& remixName)
{
	Song* song = Engine::getSong();
	if (!song || !m_historyService || !m_historyService->isInitialized() || !m_workingState)
	{
		refreshProjectContextToolbar(false);
		return;
	}

	const QString canonicalPath = song->projectFileName();
	const QByteArray liveXml = snapshotCurrentSongXml();
	if (!liveXml.isEmpty() && m_workingState->isOpen())
	{
		const quint64 seq = m_workingState->enqueueStateUpdate(liveXml);
		m_workingState->waitForSequence(seq);
	}

	const HistoryOperationResult res = m_historyService->switchVariation(
		remixName,
		*m_workingState,
		QFileInfo(canonicalPath).absolutePath());
	if (!res.success)
	{
		statusBar()->showMessage(res.userErrorMessage, 8000);
		refreshProjectContextToolbar(false);
		return;
	}

	if (!res.restoredProjectXml.isEmpty())
	{
		QString loadErr;
		if (!loadProjectXmlPreservingPath(res.restoredProjectXml, canonicalPath, &loadErr))
		{
			statusBar()->showMessage(loadErr, 8000);
			refreshProjectContextToolbar(false);
			return;
		}
	}

	resetWindowTitle();
	refreshHistoryMetadataCache();
	refreshProjectContextToolbar(false);
	statusBar()->showMessage(res.userMessage, 4000);
}

void MainWindow::onNewRemixRequested()
{
	Song* song = Engine::getSong();
	if (!song)
	{
		return;
	}

	if (song->projectFileName().isEmpty())
	{
		const auto answer = QMessageBox::question(
			this,
			tr("New Remix"),
			tr("Save your project first before creating a remix."),
			QMessageBox::Save | QMessageBox::Cancel,
			QMessageBox::Save);
		if (answer != QMessageBox::Save || !saveProjectAs())
		{
			return;
		}
	}

	if (!m_historyService || !m_historyService->isInitialized() || !m_workingState)
	{
		return;
	}

	bool ok = false;
	const QString name = QInputDialog::getText(
		this,
		tr("New Remix"),
		tr("Remix name (e.g. Acoustic Mix, Radio Edit):"),
		QLineEdit::Normal,
		QString(),
		&ok);
	if (!ok || name.trimmed().isEmpty())
	{
		return;
	}

	const QByteArray liveXml = snapshotCurrentSongXml();
	if (!liveXml.isEmpty() && m_workingState->isOpen())
	{
		const quint64 seq = m_workingState->enqueueStateUpdate(liveXml);
		m_workingState->waitForSequence(seq);
	}

	const HistoryOperationResult res = m_historyService->createVariation(
		name.trimmed(),
		*m_workingState,
		QFileInfo(song->projectFileName()).absolutePath());
	if (!res.success)
	{
		statusBar()->showMessage(res.userErrorMessage, 8000);
		return;
	}

	refreshHistoryMetadataCache();
	refreshProjectContextToolbar(false);
	statusBar()->showMessage(res.userMessage, 4000);
}

void MainWindow::updateWorkingStateFromDiskBaseline(const QString& projectFilePath)
{
	if (!m_workingState || !m_workingState->isOpen() || projectFilePath.isEmpty()) { return; }
	QFile file(projectFilePath);
	if (!file.open(QIODevice::ReadOnly)) { return; }
	QByteArray data = file.readAll();
	file.close();
	if (projectFilePath.endsWith(QStringLiteral(".mmpz"), Qt::CaseInsensitive))
	{
		const QByteArray decompressed = qUncompress(data);
		if (!decompressed.isEmpty()) { data = decompressed; }
	}
	const QFileInfo info(projectFilePath);
	m_workingState->setSavedBaseline(
		data,
		info.absoluteFilePath(),
		info.exists() ? info.lastModified().toMSecsSinceEpoch() : 0,
		false);
}

void MainWindow::onRevertToSavedProject()
{
	Song* song = Engine::getSong();
	const QString projectPath = song->projectFileName();
	if (projectPath.isEmpty() || !QFileInfo::exists(projectPath))
	{
		QMessageBox::information(this,
			tr("Discard Changes"),
			tr("This project has not been saved to a file yet, so there is no saved version to reload."));
		return;
	}

	QStringList countParts;
	if (m_cachedNetChanges.additions > 0)
	{
		countParts.append(QStringLiteral("+%1").arg(m_cachedNetChanges.additions));
	}
	if (m_cachedNetChanges.modifications > 0)
	{
		countParts.append(QStringLiteral("~%1").arg(m_cachedNetChanges.modifications));
	}
	if (m_cachedNetChanges.deletions > 0)
	{
		countParts.append(QStringLiteral("-%1").arg(m_cachedNetChanges.deletions));
	}
	const QString remixLabel = m_cachedActiveRemix.trimmed().isEmpty()
		? tr("Main")
		: m_cachedActiveRemix.trimmed();
	const QString scopeLine = countParts.isEmpty()
		? tr("Discard all unsaved changes on remix \"%1\"?").arg(remixLabel)
		: tr("Discard all unsaved changes on remix \"%1\" (%2)?")
			.arg(remixLabel, countParts.join(QLatin1Char(' ')));

	const auto answer = QMessageBox::warning(
		this,
		tr("Discard Changes?"),
		tr("%1\n\n\"%2\" will stay active and reset to \"%3\". Other remixes and saved history will not be reverted.")
			.arg(scopeLine, remixLabel, QFileInfo(projectPath).fileName()),
		QMessageBox::Yes | QMessageBox::Cancel,
		QMessageBox::Cancel);

	if (answer != QMessageBox::Yes)
	{
		return;
	}

	QByteArray baselineXml;
	QFile savedFile(projectPath);
	if (savedFile.open(QIODevice::ReadOnly))
	{
		baselineXml = savedFile.readAll();
		savedFile.close();
		if (projectPath.endsWith(QStringLiteral(".mmpz"), Qt::CaseInsensitive))
		{
			const QByteArray decompressed = qUncompress(baselineXml);
			if (!decompressed.isEmpty()) { baselineXml = decompressed; }
		}
	}

	QByteArray workingXml;
	if (m_workingState && m_workingState->isOpen())
	{
		if (const auto snapshot = m_workingState->readBranchSnapshot();
			snapshot.has_value() && !snapshot->stateXml.isEmpty())
		{
			workingXml = snapshot->stateXml;
		}
	}

	m_contextRefreshTimer.stop();
	song->stop();
	setCursor(Qt::WaitCursor);
	bool didApplyChanges = false;
	const bool revertedInPlace = !baselineXml.isEmpty() && !workingXml.isEmpty()
		&& revertProjectInPlace(baselineXml, workingXml, &didApplyChanges);
	if (!revertedInPlace)
	{
		m_suppressProjectLoadedSync = true;
		song->loadProject(projectPath);
		m_suppressProjectLoadedSync = false;
	}
	m_contextRefreshTimer.stop();
	setCursor(Qt::ArrowCursor);

	if (m_workingState && m_workingState->isOpen() && !baselineXml.isEmpty())
	{
		const QFileInfo info(projectPath);
		m_workingState->resetToBaseline(
			baselineXml,
			info.absoluteFilePath(),
			info.exists() ? info.lastModified().toMSecsSinceEpoch() : 0);
		m_workingState->flush();
	}

	clearWorkingEntityDirty();
	m_cachedNetChanges = NetChangeSummary{};
	refreshHistoryMetadataCache();
	refreshProjectContextToolbar(false);
	resetWindowTitle();
	if (m_historyDialog && m_historyDialog->isVisible())
	{
		m_historyDialog->refresh();
	}
}

void MainWindow::onImportProject()
{
	Song * song = Engine::getSong();

	if (song)
	{
		FileDialog ofd( nullptr, tr( "Import file" ),
				ConfigManager::inst()->userProjectsDir(),
				tr("MIDI sequences") +
				" (*.mid *.midi *.rmi);;" +
				tr("Hydrogen projects") +
				" (*.h2song);;" +
				tr("All file types") +
				" (*.*)");

		ofd.setFileMode( FileDialog::ExistingFiles );
		if( ofd.exec () == QDialog::Accepted && !ofd.selectedFiles().isEmpty() )
		{
			ImportFilter::import( ofd.selectedFiles()[0], song );
		}

		song->setLoadOnLaunch(false);
	}
}

MainWindow::MovableQMdiArea::MovableQMdiArea(QWidget* parent) :
	QMdiArea(parent),
	m_isBeingMoved(false),
	m_lastX(0),
	m_lastY(0)
{}

void MainWindow::MovableQMdiArea::mousePressEvent(QMouseEvent* event)
{
	// Only the left button pans the workspace. Other buttons must not enter
	// drag mode: a right-click opens a context menu (e.g. on the Song Editor
	// record button), and the menu's mouse grab means the matching release
	// never reaches this widget. Starting a drag here would therefore leave
	// the closed-hand cursor and m_isBeingMoved stuck.
	if (event->button() != Qt::LeftButton)
	{
		return;
	}

	const auto pos = position(event);
	m_lastX = pos.x();
	m_lastY = pos.y();
	m_isBeingMoved = true;
	setCursor(Qt::ClosedHandCursor);
}

void MainWindow::MovableQMdiArea::mouseMoveEvent(QMouseEvent* event)
{
	if (m_isBeingMoved == false) { return; }

	// Self-heal if the release was never delivered to this widget, for
	// example because a popup grabbed the mouse during the drag. Without
	// this, the workspace would keep panning on plain mouse movement.
	if ((event->buttons() & Qt::LeftButton) == 0)
	{
		unsetCursor();
		m_isBeingMoved = false;
		return;
	}

	const int minXBoundary = window()->width() - 100;
	const int maxXBoundary = 100;
	const int minYBoundary = window()->height() - 100;
	const int maxYBoundary = 100;
	int minX = minXBoundary, maxX = maxXBoundary;
	int minY = minYBoundary, maxY = maxYBoundary;

	auto subWindows = subWindowList();
	for (auto* curWindow : subWindows)
	{
		if (curWindow->isVisible())
		{
			minX = std::min(minX, curWindow->x());
			maxX = std::max(maxX, curWindow->x() + curWindow->width());
			minY = std::min(minY, curWindow->y());
			maxY = std::max(maxY, curWindow->y() + curWindow->height());
		}
	}

	const auto pos = position(event);
	int scrollX = m_lastX - pos.x();
	int scrollY = m_lastY - pos.y();

	scrollX = scrollX < 0 && minX >= minXBoundary ? 0 : scrollX;
	scrollX = scrollX > 0 && maxX <= maxXBoundary ? 0 : scrollX;
	scrollY = scrollY < 0 && minY >= minYBoundary ? 0 : scrollY;
	scrollY = scrollY > 0 && maxY <= maxYBoundary ? 0 : scrollY;

	for (auto* curWindow : subWindows)
	{
		// if widgets are maximized, then they shouldn't be moved
		// moving a maximized window's normalGeometry is not implemented because of difficulties
		if (curWindow->isMaximized() == false)
		{
			curWindow->move(curWindow->x() - scrollX, curWindow->y() - scrollY);
		}
	}

	m_lastX = pos.x();
	m_lastY = pos.y();
}

void MainWindow::MovableQMdiArea::mouseReleaseEvent(QMouseEvent* event)
{
	if (event->button() != Qt::LeftButton)
	{
		return;
	}

	// Relinquish ownership of the drag cursor rather than forcing an arrow,
	// so the widget falls back to its inherited/default cursor.
	unsetCursor();
	m_isBeingMoved = false;
}

} // namespace gui

} // namespace mxm
