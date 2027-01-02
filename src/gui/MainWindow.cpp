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
#include <mutex>
#include <thread>
#include <vector>

#include <QAction>
#include <QActionGroup>
#include <QApplication>
#include <QCheckBox>
#include <QCloseEvent>
#include <QCoreApplication>
#include <QDateTime>
#include <QFile>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QKeyEvent>
#include <QKeySequence>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QDesktopServices>
#include <QDir>
#include <QDomDocument>
#include <QDomElement>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMdiArea>
#include <QMdiSubWindow>
#include <QMenuBar>
#include <QMessageBox>
#include <QProgressDialog>
#include <QPushButton>
#include <QShortcut>
#include <QStatusBar>
#include <QSplitter>
#include <QTextStream>

#include "AudioEngine.h"
#include "AboutDialog.h"
#include "MxmStyle.h"
#include "AutomationEditor.h"
#include "ControllerRackView.h"
#include "DeprecationHelper.h"
#include "embed.h"
#include "Engine.h"
#include "ExportProjectDialog.h"
#include "ExternalModificationBar.h"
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
#include "ProjectImportReportDialog.h"
#include "ProjectImportService.h"
#include "ProjectPackageService.h"
#include "ProjectPortabilityDialog.h"
#include "ProjectSemanticDiff.h"
#include "ProjectStoragePaths.h"
#include "ProjectWorkingState.h"
#include "WorkspaceLayoutController.h"
#include "PluginBrowser.h"
#include "PluginFactory.h"
#include "PluginView.h"
#include "ProjectJournal.h"
#include "ProjectNotes.h"
#include "ProjectRenderer.h"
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

bool isHistoryTransitionSourceKind(ProjectSourceKind sourceKind)
{
	return sourceKind == ProjectSourceKind::RemixSwitch
		|| sourceKind == ProjectSourceKind::VersionRestore
		|| sourceKind == ProjectSourceKind::CreateRemix
		|| sourceKind == ProjectSourceKind::CreateRemixFromVersion;
}

QByteArray readExternalProjectFileXml(const QString& path, QString* errorOut)
{
	QFile file(path);
	if (!file.open(QIODevice::ReadOnly))
	{
		if (errorOut)
		{
			*errorOut = QObject::tr("Could not read %1: %2").arg(path, file.errorString());
		}
		return {};
	}
	QByteArray data = file.readAll();
	file.close();
	if (path.endsWith(QStringLiteral(".mmpz"), Qt::CaseInsensitive)
		|| path.endsWith(QStringLiteral(".xptz"), Qt::CaseInsensitive))
	{
		const QByteArray decompressed = qUncompress(data);
		if (!decompressed.isEmpty())
		{
			data = decompressed;
		}
	}
	if (data.trimmed().isEmpty() && errorOut)
	{
		*errorOut = QObject::tr("The external project file is empty.");
	}
	return data;
}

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

// Returns 0 when no pulse is active, 1 on a beat pulse, 2 on a downbeat pulse.
int metronomePulseState(Song* song)
{
	if (!song || !song->isPlaying() || !song->metronome().active())
	{
		return 0;
	}
	const int beatsPerBar = std::max(1, song->getTimeSigModel().getNumerator());
	const int ticksPerBeat = std::max(1, song->ticksPerBar() / beatsPerBar);
	const int pulseWindow = std::max(1, ticksPerBeat / 4);
	const int tickInBeat = song->getBeatTicks();
	if (tickInBeat < 0 || tickInBeat >= pulseWindow)
	{
		return 0;
	}
	return song->getBeat() == 0 ? 2 : 1;
}

namespace
{

struct TrackedImportThread
{
	std::thread thread;
	std::shared_ptr<std::atomic<bool>> done;
};

struct ImportThreadRegistry
{
	std::mutex mutex;
	std::vector<TrackedImportThread> threads;
};

ImportThreadRegistry& importThreadRegistry()
{
	static ImportThreadRegistry registry;
	return registry;
}

void reapFinishedImportThreads()
{
	std::vector<std::thread> toJoin;
	{
		auto& reg = importThreadRegistry();
		std::lock_guard<std::mutex> lock(reg.mutex);
		auto it = reg.threads.begin();
		while (it != reg.threads.end())
		{
			if (it->done && it->done->load(std::memory_order_acquire))
			{
				if (it->thread.joinable())
				{
					toJoin.push_back(std::move(it->thread));
				}
				it = reg.threads.erase(it);
			}
			else
			{
				++it;
			}
		}
	}
	for (auto& t : toJoin)
	{
		if (t.joinable()) { t.join(); }
	}
}

void joinAllImportThreads()
{
	std::vector<std::thread> toJoin;
	{
		auto& reg = importThreadRegistry();
		std::lock_guard<std::mutex> lock(reg.mutex);
		for (auto& entry : reg.threads)
		{
			if (entry.thread.joinable())
			{
				toJoin.push_back(std::move(entry.thread));
			}
		}
		reg.threads.clear();
	}
	for (auto& t : toJoin)
	{
		if (t.joinable()) { t.join(); }
	}
}

enum class MetronomeVisualState
{
	Off = 0,
	Armed = 1,
	PulseBeat = 2,
	PulseDownbeat = 3
};

void updateMetronomeButtonVisual(ToolButton* button)
{
	if (!button) { return; }
	Song* song = Engine::getSong();
	const bool active = song && song->metronome().active();
	if (button->isChecked() != active)
	{
		button->setChecked(active);
	}

	MetronomeVisualState state = MetronomeVisualState::Off;
	if (active)
	{
		state = MetronomeVisualState::Armed;
		switch (metronomePulseState(song))
		{
		case 2:
			state = MetronomeVisualState::PulseDownbeat;
			break;
		case 1:
			state = MetronomeVisualState::PulseBeat;
			break;
		default:
			break;
		}
	}

	const int stateVal = static_cast<int>(state);
	if (button->property("metronomeVisualState").isValid()
		&& button->property("metronomeVisualState").toInt() == stateVal)
	{
		return;
	}
	button->setProperty("metronomeVisualState", stateVal);

	QColor border = theme::hairline();
	QColor bg = theme::recessedBg();
	switch (state)
	{
	case MetronomeVisualState::Off:
		border = theme::hairline();
		bg = theme::recessedBg();
		break;
	case MetronomeVisualState::Armed:
		border = theme::semanticColor(theme::SemanticState::Selection);
		bg = theme::withAlpha(theme::semanticColor(theme::SemanticState::Selection), 28);
		break;
	case MetronomeVisualState::PulseBeat:
		border = theme::semanticColor(theme::SemanticState::Active);
		bg = theme::withAlpha(theme::semanticColor(theme::SemanticState::Active), 64);
		break;
	case MetronomeVisualState::PulseDownbeat:
		border = theme::semanticColor(theme::SemanticState::Warning);
		bg = theme::withAlpha(theme::semanticColor(theme::SemanticState::Warning), 84);
		break;
	}

	button->setStyleSheet(QStringLiteral(
		"QToolButton#metronomeToggleButton {"
		"  background: %1;"
		"  border: 1px solid %2;"
		"  border-radius: 3px;"
		"  padding: 4px;"
		"}"
		"QToolButton#metronomeToggleButton:hover {"
		"  background: %3;"
		"  border-color: %4;"
		"}"
		"QToolButton#metronomeToggleButton:focus {"
		"  border-color: %5;"
		"}")
		.arg(theme::cssColor(bg),
			theme::cssColor(border),
			theme::cssColor(theme::surfaceBg()),
			theme::cssColor(theme::hairlineBright()),
			theme::cssColor(theme::semanticColor(theme::SemanticState::Focus))));
}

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
	{"controller", "controller", QT_TRANSLATE_NOOP("mxm::gui::MainWindow", "Controller Rack"),
		QT_TRANSLATE_NOOP("mxm::gui::MainWindow", "Controller Rack"),
		"1toggleControllerRack()", Qt::Key_6, 6},
	{"project_notes", "project_notes", QT_TRANSLATE_NOOP("mxm::gui::MainWindow", "Project Notes"),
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
	m_loadProgressDelayTimer( this ),
	m_externalFileCheckTimer( this ),
	m_viewMenu( nullptr ),
	m_metronomeToggle( 0 ),
	m_sessionController(new ProjectSessionController(this)),
	m_session( SessionState::Normal )
{
	setAttribute( Qt::WA_DeleteOnClose );
	// Create the status bar before the workspace is first laid out so the
	// workspace viewport never shrinks underneath restored subwindow geometry.
	statusBar()->setSizeGripEnabled(false);
	m_layoutController = new WorkspaceLayoutController(this);
	connect(m_layoutController, &WorkspaceLayoutController::feedbackMessage, this,
		[this](const QString& message, int timeoutMs) {
			if (statusBar())
			{
				statusBar()->showMessage(message, timeoutMs);
			}
		});
	m_loadProgressDelayTimer.setSingleShot(true);
	m_loadProgressDelayTimer.setInterval(250);
	connect(&m_loadProgressDelayTimer, &QTimer::timeout, this, [this] {
		if ((m_sessionController && m_sessionController->isBusy()) || m_activeImportCancelFlag)
		{
			ensureLoadProgressDialog();
			m_loadProgressDialog->show();
		}
	});
	connect(m_sessionController, &ProjectSessionController::stateChanged, this,
		[this](ProjectLifecycleState state, quint64 gen) {
			if (state == ProjectLifecycleState::Preparing)
			{
				if (!m_loadWaitCursorActive)
				{
					QApplication::setOverrideCursor(Qt::WaitCursor);
					m_loadWaitCursorActive = true;
				}
				m_activeLoadGeneration = gen;
				m_loadProgressDelayTimer.start();
			}
			else if (state == ProjectLifecycleState::Ready
				|| state == ProjectLifecycleState::Failed
				|| state == ProjectLifecycleState::Cancelled
				|| state == ProjectLifecycleState::Idle)
			{
				finishLoadProgressUi();
				if (m_projectContextToolbar)
				{
					m_projectContextToolbar->setLoading(false);
					refreshProjectContextToolbar();
				}
			}
			if (m_externalModificationBar)
			{
				m_externalModificationBar->setBusy(
					state == ProjectLifecycleState::Preparing
					|| state == ProjectLifecycleState::Applying
					|| state == ProjectLifecycleState::Finalizing);
			}
		});
	connect(m_sessionController, &ProjectSessionController::progressChanged, this,
		[this](quint64 gen, ProjectLifecycleState phase, int current, int total,
			const QString& label, bool cancellable) {
			if (!m_sessionController || (gen != 0 && gen != m_sessionController->currentGeneration()))
			{
				return;
			}
			updateLoadProgressDialog(gen, phase, current, total, label, cancellable);
		});
	m_sessionController->setLiveSnapshotProvider(
		[this](bool allowCachedPluginState, bool hasEntities) -> ProjectSessionController::LiveSnapshotCapture {
			ProjectSessionController::LiveSnapshotCapture capture;
			const DirtyWorkingEntities dirty = takeDirtyWorkingEntities();
			if (!dirty.fullSnapshotRequired && dirty.entityKeys.isEmpty())
			{
				// Never trigger a blind full snapshot when there are zero dirty entities.
				return capture;
			}
			if (!dirty.fullSnapshotRequired && !dirty.entityKeys.isEmpty() && hasEntities)
			{
				std::vector<WorkingEntityUpdate> updates;
				updates.reserve(static_cast<std::size_t>(dirty.entityKeys.size()));
				bool allCaptured = true;
				{
					ScopedCachedPluginState cacheGuard(allowCachedPluginState);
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
				if (allCaptured && !updates.empty())
				{
					capture.isIncremental = true;
					capture.hasChanges = true;
					capture.entityUpdates = std::move(updates);
					return capture;
				}
			}

			const QByteArray liveXml = snapshotCurrentSongXml(nullptr, allowCachedPluginState);
			if (!liveXml.isEmpty())
			{
				capture.isIncremental = false;
				capture.hasChanges = true;
				capture.fullXml = liveXml;
			}
			return capture;
		});
	connect(m_sessionController, &ProjectSessionController::metadataChanged, this,
		[this](const ProjectSessionMetadata& meta) {
			const bool changed = (m_cachedHasHistory != meta.hasHistory)
				|| (m_cachedActiveRemix != (meta.activeRemix.isEmpty() ? tr("Main") : meta.activeRemix))
				|| (m_cachedRemixNames != (meta.remixNames.isEmpty()
					? QStringList{ meta.activeRemix.isEmpty() ? tr("Main") : meta.activeRemix }
					: meta.remixNames))
				|| (m_cachedVersionNumber != (meta.hasHistory ? std::max(1, meta.currentVersionNumber) : 0));
			applySessionMetadata(meta);
			if (changed)
			{
				refreshProjectContextToolbar();
			}
		});
	connect(m_sessionController, &ProjectSessionController::netChangesReady, this,
		[this](quint64 gen, const NetChangeSummary&) {
			if (!m_sessionController || gen != m_sessionController->currentGeneration())
			{
				return;
			}
			refreshProjectContextToolbar();
		});
	connect(m_sessionController, &ProjectSessionController::projectReady, this,
		[this](const ProjectTransitionResult& result) {
			finishLoadProgressUi();
			applySessionMetadata(result.metadata);
			resetWindowTitle();
			refreshProjectContextToolbar();
			if (m_layoutController)
			{
				m_layoutController->restoreLayoutForLoadedProject(result.sourceKind);
			}
			if (!result.userMessage.isEmpty())
			{
				statusBar()->showMessage(result.userMessage, 5000);
			}
			if (!result.warnings.isEmpty())
			{
				statusBar()->showMessage(result.warnings.join(QStringLiteral(" — ")), 8000);
			}
			if (m_historyDialog)
			{
				if (!m_historyDialog->isAttachedToProject(workingState(), historyService())
					|| m_historyDialogWorkingState != workingState())
				{
					m_historyDialog->detachProjectSession();
					m_historyDialog->deleteLater();
					m_historyDialog = nullptr;
					m_historyDialogWorkingState = nullptr;
				}
				else
				{
					m_historyDialog->setWorkingState(workingState());
					m_historyDialog->setHistoryService(historyService());
					m_historyDialog->setSessionController(m_sessionController);
					if (m_historyDialog->isVisible())
					{
						m_historyDialog->refresh();
					}
				}
			}
			checkProjectFileForExternalModification(true);
		});
	connect(m_sessionController, &ProjectSessionController::projectFailed, this,
		[this](const ProjectTransitionResult& result) {
			const bool historyTransition = isHistoryTransitionSourceKind(result.sourceKind);
			const QString msg = result.errorMessage.isEmpty()
				? (historyTransition
					? tr("The project history operation could not be completed.")
					: tr("Could not open the requested project."))
				: result.errorMessage;
			statusBar()->showMessage(msg, 10000);
			if (historyTransition)
			{
				// Project History operations present their error inline in the
				// history dialog; avoid a misleading "Could Not Open Project" modal.
				return;
			}
			QString title = tr("Could Not Open Project");
			if (result.sourceKind == ProjectSourceKind::DiscardReload)
			{
				title = tr("Could Not Reload Project");
			}
			else if (result.sourceKind == ProjectSourceKind::SwitchToDisk)
			{
				title = tr("Could Not Load Disk Version");
			}
			QMessageBox::warning(this, title, msg);
		});
	connect(m_sessionController, &ProjectSessionController::projectCancelled, this,
		[this](const ProjectTransitionResult&) {
			statusBar()->showMessage(tr("Project loading cancelled."), 5000);
		});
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

	// Created before SongEditor so SongEditor can place it directly inside clockBay.
	m_metronomeToggle = new ToolButton(embed::getIconPixmap("metronome"),
		tr("Metronome (Click Track)"), this, SLOT(onToggleMetronome()), m_toolBar);
	m_metronomeToggle->setObjectName(QStringLiteral("metronomeToggleButton"));
	m_metronomeToggle->setAccessibleName(tr("Metronome"));
	m_metronomeToggle->setCheckable(true);
	m_metronomeToggle->setFixedSize(32, 32);
	m_metronomeToggle->hide();
	updateMetronomeButtonVisual(m_metronomeToggle);

	m_externalModificationBar = new ExternalModificationBar(main_widget);
	connect(m_externalModificationBar, &ExternalModificationBar::switchToDiskRequested,
		this, &MainWindow::onSwitchToDiskRequested);
	connect(m_externalModificationBar, &ExternalModificationBar::dismissRequested,
		this, [this] {
			m_externalWarningDismissed = true;
			applyExternalModificationBarState();
		});
	vbox->addWidget( m_toolBar );
	vbox->addWidget( m_externalModificationBar );
	vbox->addWidget( w );
	setCentralWidget( main_widget );

	m_updateTimer.start( 1000 / 60, this );  // 60 fps
	m_externalFileCheckTimer.setInterval(1200);
	connect(&m_externalFileCheckTimer, &QTimer::timeout, this, [this] {
		if (!m_sessionController || m_sessionController->isBusy())
		{
			return;
		}
		checkProjectFileForExternalModification(false);
	});
	m_externalFileCheckTimer.start();

	if (ConfigManager::inst()->value("ui", "enableautosave").toInt())
	{
		// Legacy periodic recover.mmp autosave is replaced by continuous SQLite
		// working-state persistence in ProjectWorkingState.
	}

	connect( Engine::getSong(), SIGNAL(playbackStateChanged()),
				this, SLOT(updatePlayPauseIcons()));

	connect(Engine::getSong(), &Song::modified, this, [this] {
		if (QThread::currentThread() == thread())
		{
			resetWindowTitle();
			if (m_sessionController)
			{
				m_sessionController->notifyProjectEdited();
			}
		}
	});
	connect(Engine::getSong(), &Song::projectChanged, this, [this] {
		if (QThread::currentThread() == thread() && m_sessionController)
		{
			m_sessionController->notifyProjectEdited();
		}
	});
	connect(Engine::getSong(), &Song::projectFileNameChanged, this, &MainWindow::resetWindowTitle);
	connect(ConfigManager::inst(), &ConfigManager::themeChanged,
		this, &MainWindow::reloadThemeUi);
	connect(Engine::getSong(), &Song::recordingStateChanged, this, &MainWindow::updateRecordingStatus);
	connect(this, &MainWindow::periodicUpdate, this, &MainWindow::updateRecordingStatus);
	connect(this, &MainWindow::periodicUpdate, this, &MainWindow::updateWindowToolButtons);
	connect(this, &MainWindow::periodicUpdate, this, [this] {
		updateMetronomeButtonVisual(m_metronomeToggle);
	});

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
	if (m_activeImportCancelFlag)
	{
		m_activeImportCancelFlag->store(true, std::memory_order_relaxed);
		m_activeImportCancelFlag.reset();
	}
	joinAllImportThreads();
	finishLoadProgressUi();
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
	QMenu* importProjectMenu = project_menu->addMenu(
		embed::getIconPixmap("project_import"), tr("Import &Project"));
	importProjectMenu->setObjectName(QStringLiteral("importProjectMenu"));
	importProjectMenu->setToolTip(tr("Import a full project from another DAW as an editable MXM project."));
	const auto importAdapters = ProjectImportService::instance().adapters();
	for (const auto& adapter : importAdapters)
	{
		const QString adapterId = adapter.id;
		QAction* adapterAction = importProjectMenu->addAction(
			embed::getIconPixmap("project_import"),
			tr("%1...").arg(adapter.displayName));
		adapterAction->setToolTip(tr("Import a %1 project into MXM.").arg(adapter.displayName));
		adapterAction->setProperty("accessibleName", tr("Import %1 Project").arg(adapter.displayName));
		connect(adapterAction, &QAction::triggered, this, [this, adapterId] {
			importForeignProject(adapterId);
		});
	}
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
	menuBar()->addMenu(m_toolsMenu)->setText(tr("&Tools"));
	connect(m_toolsMenu, SIGNAL(triggered(QAction*)), this, SLOT(showTool(QAction*)));
	QAction* loadingToolsAction = m_toolsMenu->addAction(tr("Loading tools..."));
	loadingToolsAction->setEnabled(false);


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

	// Left navigation bay: two independent rows so the 6 project buttons and
	// 7 window-toggle buttons share exact left/right edges without cross-row
	// column width fighting.
	auto* leftNavBay = new QWidget(m_toolBar);
	leftNavBay->setObjectName(QStringLiteral("leftNavBay"));
	auto* leftNavLayout = new QVBoxLayout(leftNavBay);
	leftNavLayout->setContentsMargins(0, 0, 0, 0);
	leftNavLayout->setSpacing(4);

	auto* fileRow = new QHBoxLayout();
	fileRow->setContentsMargins(0, 0, 0, 0);
	fileRow->setSpacing(3);
	const QString fileButtonStyle = QStringLiteral(
		"QToolButton {"
		"  background: %1;"
		"  border: 1px solid %2;"
		"  border-radius: 3px;"
		"  padding: 2px 4px;"
		"}"
		"QToolButton:hover {"
		"  background: %3;"
		"  border-color: %4;"
		"}"
		"QToolButton:pressed {"
		"  background: %5;"
		"  border-color: %6;"
		"}"
		"QToolButton:focus {"
		"  border-color: %7;"
		"}"
		"QToolButton::menu-indicator {"
		"  subcontrol-origin: padding;"
		"  subcontrol-position: right bottom;"
		"  right: 2px;"
		"  bottom: 2px;"
		"  width: 7px;"
		"  height: 7px;"
		"}")
		.arg(theme::cssColor(theme::surfaceBg()),
			theme::cssColor(theme::hairline()),
			theme::cssColor(theme::hoverBg()),
			theme::cssColor(theme::hairlineBright()),
			theme::cssColor(theme::recessedBg()),
			theme::cssColor(theme::semanticColor(theme::SemanticState::Selection)),
			theme::cssColor(theme::semanticColor(theme::SemanticState::Focus)));

	for (ToolButton* button : {project_new, project_new_from_template, project_open,
			project_open_recent, project_save, project_export})
	{
		button->setParent(leftNavBay);
		button->setFixedHeight(26);
		button->setMinimumWidth(28);
		button->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
		button->setStyleSheet(fileButtonStyle);
		fileRow->addWidget(button, 1);
	}
	leftNavLayout->addLayout(fileRow);

	// window-toolbar
	const QString windowButtonStyle = QStringLiteral(
		"QToolButton {"
		"  background: transparent;"
		"  border: 1px solid %1;"
		"  border-radius: 3px;"
		"  padding: 2px;"
		"}"
		"QToolButton:hover {"
		"  background: %2;"
		"  border-color: %3;"
		"}"
		"QToolButton:focus {"
		"  border-color: %4;"
		"}"
		"QToolButton:checked {"
		"  background: %5;"
		"  border: 1px solid %6;"
		"}"
		"QToolButton:hover:checked {"
		"  background: %7;"
		"  border-color: %4;"
		"}")
		.arg(theme::cssColor(theme::hairline()),
			theme::cssColor(theme::surfaceBg()),
			theme::cssColor(theme::hairlineBright()),
			theme::cssColor(theme::semanticColor(theme::SemanticState::Focus)),
			theme::cssColor(theme::withAlpha(theme::semanticColor(theme::SemanticState::Selection), 34)),
			theme::cssColor(theme::semanticColor(theme::SemanticState::Selection)),
			theme::cssColor(theme::withAlpha(theme::semanticColor(theme::SemanticState::Selection), 54)));

	auto* windowRow = new QHBoxLayout();
	windowRow->setContentsMargins(0, 0, 0, 0);
	windowRow->setSpacing(3);
	int winCol = 1;
	std::size_t winBtnIdx = 0;
	for (const auto& tool : kWindowTools)
	{
		const QString label = QCoreApplication::translate(kMainWindowContext, tool.toolbarLabel);
		auto* button = makeTool(tool.icon, label + QString(" (Ctrl+%1)").arg(winCol++), tool.slot);
		button->setParent(leftNavBay);
		button->setAccessibleName(label);
		button->setShortcut(keySequence(Qt::CTRL, tool.key));
		button->setCheckable(true);
		button->setFixedSize(28, 26);
		button->setStyleSheet(windowButtonStyle);
		if (winBtnIdx < m_windowToolButtons.size())
		{
			m_windowToolButtons[winBtnIdx++] = button;
		}
		windowRow->addWidget(button);
	}
	leftNavLayout->addLayout(windowRow);

	m_toolBarLayout->setContentsMargins(6, 4, 8, 4);
	m_toolBarLayout->setHorizontalSpacing(4);
	m_toolBarLayout->setVerticalSpacing(2);
	m_toolBarLayout->addWidget(leftNavBay, 0, 0, 2, 1, Qt::AlignVCenter);

	auto* navDivider = new QFrame(m_toolBar);
	navDivider->setFrameShape(QFrame::VLine);
	navDivider->setStyleSheet(QStringLiteral("color: %1;").arg(theme::cssColor(theme::hairline())));
	m_toolBarLayout->addWidget(navDivider, 0, 1, 2, 1, Qt::AlignVCenter);
	navDivider->setFixedHeight(46);

	m_projectContextToolbar = new ProjectContextToolbarWidget(m_toolBar);
	connect(m_projectContextToolbar, &ProjectContextToolbarWidget::historyRequested,
		this, &MainWindow::onProjectHistory);
	connect(m_projectContextToolbar, &ProjectContextToolbarWidget::remixSwitchRequested,
		this, &MainWindow::onRemixSwitchRequested);
	connect(m_projectContextToolbar, &ProjectContextToolbarWidget::newRemixRequested,
		this, &MainWindow::onNewRemixRequested);

	// Transport/console bays added later by SongEditor occupy columns 2..98.
	// Stretch column 99 keeps Project Remixes anchored strictly at the far right (col 100).
	m_nextToolBarCol = 2;
	m_toolBarLayout->setColumnStretch(99, 1);
	m_toolBarLayout->addWidget(m_projectContextToolbar, 0, 100, 2, 1, Qt::AlignRight | Qt::AlignVCenter);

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

	// Add editor subwindows; concrete positions are restored authoritatively
	// by WorkspaceLayoutController once the workspace viewport is ready.
	addWindowedWidget(getGUI()->automationEditor());
	addWindowedWidget(getGUI()->patternEditor());
	addWindowedWidget(getGUI()->pianoRoll());
	addWindowedWidget(getGUI()->songEditor());

	// Keep the workspace empty until the initial project (or recovery) has
	// loaded and its authoritative layout has been restored.
	for (QMdiSubWindow* subWindow : workspace()->subWindowList())
	{
		if (subWindow) { subWindow->hide(); }
	}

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

	updateWindowToolButtons();
	if (m_projectContextToolbar)
	{
		m_projectContextToolbar->setLoading(true);
	}
}


void MainWindow::initializePluginCatalog()
{
	// PluginFactory can be created before LV2 indexing completes (for example by
	// file-browser startup). Refresh it now that the complete LV2 catalog exists.
	getPluginFactory()->refreshForLv2Catalog();
	m_pluginBrowser->populatePlugins();
	m_toolsMenu->clear();
	for (const Plugin::Descriptor* desc : getPluginFactory()->descriptors(Plugin::Type::Tool))
	{
		m_toolsMenu->addAction(desc->logo->pixmap(), desc->displayName);
		m_tools.push_back(ToolPlugin::instantiate(desc->name, nullptr)->createView(this));
	}
	if (m_toolsMenu->isEmpty())
	{
		QAction* noToolsAction = m_toolsMenu->addAction(tr("No tools available"));
		noToolsAction->setEnabled(false);
	}
}


int MainWindow::addWidgetToToolBar( QWidget * _w, int _row, int _col )
{
	int col = ( _col == -1 ) ? m_nextToolBarCol++ : _col;
	if (col >= m_nextToolBarCol)
	{
		m_nextToolBarCol = col + 1;
	}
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
	m_toolBarLayout->setColumnMinimumWidth( m_nextToolBarCol++, _size );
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
	return win;
}

void MainWindow::showEvent(QShowEvent* se)
{
	QMainWindow::showEvent(se);
	if (m_layoutController)
	{
		m_layoutController->applyPendingLayoutIfReady();
	}
}

void MainWindow::resizeEvent(QResizeEvent* re)
{
	QMainWindow::resizeEvent(re);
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
		if (ProjectWorkingState* ws = workingState(); ws && ws->isOpen())
		{
			const QString curProjectPath = Engine::getSong()->projectFileName();
			if (curProjectPath.isEmpty())
			{
				const QString oldStore = ws->storeFilePath();
				ws->close();
				ProjectWorkingState::removeStoreFiles(oldStore);
			}
			else
			{
				updateWorkingStateFromDiskBaseline(curProjectPath);
				QByteArray restored;
				ws->revertToSaved(&restored);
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

void MainWindow::restoreWidgetState(QWidget*, const QDomElement&)
{
	// Geometry and visibility restoration is handled authoritatively by
	// WorkspaceLayoutController after projectReady so competing per-widget
	// restore calls never override saved or preset workspace layouts.
}

void MainWindow::createNewProject()
{
	if( mayChangeProject(true) )
	{
		if (m_sessionController)
		{
			m_sessionController->requestNewProject();
		}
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
			const QString selectedFile = ofd.selectedFiles()[0];
			if (!m_sessionController || selectedFile.isEmpty())
			{
				return;
			}
			if (ProjectPackageService::isPackageFile(selectedFile))
			{
				m_sessionController->requestOpenPackage(selectedFile);
			}
			else
			{
				m_sessionController->requestOpenFile(selectedFile);
			}
		}
	}
}




bool MainWindow::saveProject()
{
	if( Engine::getSong()->projectFileName() == "" )
	{
		return( saveProjectAs() );
	}
	else if( resolveExternalModificationForSave() && this->guiSaveProject() )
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

	auto* layoutMenu = m_viewMenu->addMenu(tr("Layout"));
	const bool hasProjectPreset = m_layoutController && m_layoutController->hasProjectLayoutPreset();

	auto* saveGlobalAction = layoutMenu->addAction(tr("Save as Global Layout"));
	connect(saveGlobalAction, &QAction::triggered, this, [this]() {
		if (m_layoutController) { m_layoutController->saveAsGlobalLayout(); }
	});

	auto* saveProjectAction = layoutMenu->addAction(tr("Save as Project Layout"));
	connect(saveProjectAction, &QAction::triggered, this, [this]() {
		if (m_layoutController) { m_layoutController->saveAsProjectLayout(); }
	});

	layoutMenu->addSeparator();

	auto* applyGlobalAction = layoutMenu->addAction(tr("Apply Global Layout"));
	connect(applyGlobalAction, &QAction::triggered, this, [this]() {
		if (m_layoutController) { m_layoutController->applyGlobalLayout(); }
	});

	auto* applyProjectAction = layoutMenu->addAction(tr("Apply Project Layout"));
	applyProjectAction->setEnabled(hasProjectPreset);
	connect(applyProjectAction, &QAction::triggered, this, [this]() {
		if (m_layoutController) { m_layoutController->applyProjectLayout(); }
	});

	auto* removeProjectAction = layoutMenu->addAction(tr("Remove Project Layout"));
	removeProjectAction->setEnabled(hasProjectPreset);
	connect(removeProjectAction, &QAction::triggered, this, [this]() {
		if (m_layoutController) { m_layoutController->removeProjectLayout(); }
	});

	layoutMenu->addSeparator();

	auto* tileOpenAction = layoutMenu->addAction(tr("Tile Open Windows"));
	connect(tileOpenAction, &QAction::triggered, this, [this]() {
		if (m_layoutController) { m_layoutController->tileOpenWindows(); }
	});

	m_viewMenu->addSeparator();

	auto* themesMenu = m_viewMenu->addMenu(tr("Themes"));
	auto* themeGroup = new QActionGroup(themesMenu);
	themeGroup->setExclusive(true);
	const QList<ConfigManager::ThemeOption> themes = ConfigManager::inst()->availableThemes();
	for (const ConfigManager::ThemeOption& theme : themes)
	{
		QAction* themeAction = themesMenu->addAction(theme.displayName);
		themeAction->setCheckable(true);
		themeAction->setChecked(theme.current);
		themeAction->setData(theme.path);
		themeGroup->addAction(themeAction);
		const QString themePath = theme.path;
		connect(themeAction, &QAction::triggered, this, [this, themePath]() {
			selectTheme(themePath);
		});
	}
	if (themes.isEmpty())
	{
		themesMenu->addAction(tr("No themes available"))->setEnabled(false);
	}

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
	updateMetronomeButtonVisual(m_metronomeToggle);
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
	static bool closing = false;
	if (closing)
	{
		_ce->accept();
		return;
	}
	closing = true;

	if (m_historyDialog && m_historyDialog->isVisible())
	{
		m_historyDialog->hide();
	}

	// Unmap the window immediately before stopping audio and flushing working state
	// so both File -> Quit and clicking the window close button feel instantaneous.
	hide();
	QCoreApplication::processEvents(QEventLoop::ExcludeUserInputEvents);

	Engine::getSong()->stop();

	if (ProjectWorkingState* ws = workingState(); ws && ws->isOpen())
	{
		const QString curProjectPath = Engine::getSong()->projectFileName();
		const bool isDirty = Engine::getSong()->isModified();
		const DirtyWorkingEntities dirty = takeDirtyWorkingEntities();
		bool enqueuedIncremental = false;

		if (!dirty.fullSnapshotRequired
			&& !dirty.entityKeys.isEmpty()
			&& ws->activeBranchHasEntities())
		{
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
			if (allCaptured && !updates.empty())
			{
				const quint64 seq = ws->enqueueEntityUpdates(updates);
				ws->waitForSequence(seq);
				enqueuedIncremental = true;
			}
		}

		if (!enqueuedIncremental
			&& (dirty.fullSnapshotRequired
				|| (!dirty.entityKeys.isEmpty() && !ws->activeBranchHasEntities())))
		{
			const QByteArray liveXml = snapshotCurrentSongXml(nullptr, true);
			if (!liveXml.isEmpty())
			{
				const quint64 seq = ws->enqueueStateUpdate(liveXml);
				ws->waitForSequence(seq);
			}
		}

		const QString oldStore = ws->storeFilePath();
		ws->close();
		if (curProjectPath.isEmpty() && !isDirty)
		{
			// Clean close of an unmodified unsaved project removes its ephemeral store.
			ProjectWorkingState::removeStoreFiles(oldStore);
		}
	}

	if (m_sessionController)
	{
		m_sessionController->shutdownAsyncOrWait(true);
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
		TextFloat::displayMessage( tr( "Project saved" ), tr( "The project %1 is now saved.").arg( filename ),
				embed::getIconPixmap( "project_save", 24, 24 ), 2000 );
		ConfigManager::inst()->addRecentlyOpenedProject(filename);

		ProjectWorkingState* ws = workingState();
		ProjectHistoryService* hs = historyService();
		QByteArray savedXml;
		qint64 savedMtimeMs = 0;
		if (ws && !filename.isEmpty())
		{
			const QFileInfo info(filename);
			savedMtimeMs = info.exists() ? info.lastModified().toMSecsSinceEpoch() : 0;
			savedXml = snapshotCurrentSongXml();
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

			if (!ws->isOpen()
				|| ProjectStoragePaths::normalizeProjectPathKey(ws->canonicalProjectPath())
					!= ProjectStoragePaths::normalizeProjectPathKey(info.absoluteFilePath()))
			{
				QString openErr;
				const QString storePath = ProjectWorkingState::storePathForProject(filename);
				if (!ws->open(storePath, filename, &openErr))
				{
					statusBar()->showMessage(openErr, 8000);
				}
			}

			if (ws->isOpen() && hs && !savedXml.isEmpty())
			{
				hs->ensureInitialized(filename, savedXml, ws);
				const HistoryOperationResult saveRes = hs->recordSave(
					savedXml, *ws, info.absolutePath());
				if (!saveRes.success && !saveRes.userErrorMessage.isEmpty())
				{
					statusBar()->showMessage(saveRes.userErrorMessage, 8000);
				}
			}
		}

		refreshMetadataFromHistoryService();
		if (m_sessionController)
		{
			m_sessionController->notifySaveSucceeded(
				QFileInfo(filename).absoluteFilePath(),
				savedXml,
				savedMtimeMs,
				m_sessionController->metadata());
		}

		resetExternalModificationTracking();
		resetWindowTitle();
		refreshProjectContextToolbar();
		if (m_historyDialog && m_historyDialog->isVisible())
		{
			m_historyDialog->refresh();
		}
	}
	else
	{
		if (m_sessionController)
		{
			m_sessionController->notifySaveFailed();
		}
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

	ProjectWorkingState* ws = workingState();
	ProjectHistoryService* hs = historyService();
	if (m_historyDialog
		&& (!m_historyDialog->isAttachedToProject(ws, hs)
			|| m_historyDialogWorkingState != ws))
	{
		m_historyDialog->detachProjectSession();
		delete m_historyDialog;
		m_historyDialog = nullptr;
		m_historyDialogWorkingState = nullptr;
	}

	if (!m_historyDialog)
	{
		m_historyDialog = new ProjectHistoryDialog(ws, hs, this);
		m_historyDialogWorkingState = ws;
		m_historyDialog->setModal(false);
		connect(m_historyDialog, &ProjectHistoryDialog::historyChanged, this, [this] {
			refreshMetadataFromHistoryService();
			refreshProjectContextToolbar();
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
		m_historyDialog->setHistoryService(hs);
		m_historyDialog->refresh();
	}
	m_historyDialog->setSessionController(m_sessionController);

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

void MainWindow::applySessionMetadata(const ProjectSessionMetadata& metadata)
{
	m_cachedHasHistory = metadata.hasHistory;
	m_cachedActiveRemix = metadata.activeRemix.isEmpty() ? tr("Main") : metadata.activeRemix;
	m_cachedRemixNames = metadata.remixNames.isEmpty()
		? QStringList{ m_cachedActiveRemix }
		: metadata.remixNames;
	m_cachedVersionNumber = metadata.hasHistory ? std::max(1, metadata.currentVersionNumber) : 0;
}

void MainWindow::refreshMetadataFromHistoryService()
{
	if (!m_sessionController)
	{
		return;
	}
	ProjectHistoryService* hs = historyService();
	ProjectWorkingState* ws = workingState();
	Song* song = Engine::getSong();
	const QString projectPath = song ? song->projectFileName() : QString();

	ProjectSessionMetadata meta = m_sessionController->metadata();
	meta.canonicalProjectPath = projectPath;
	meta.storePath = ws ? ws->storeFilePath() : QString();

	if (hs && hs->isInitialized() && !projectPath.isEmpty())
	{
		const LightweightHistorySummary summary = hs->readLightweightSummary();
		meta.hasHistory = summary.initialized;
		meta.activeRemix = summary.activeRemixName.isEmpty() ? tr("Main") : summary.activeRemixName;
		meta.remixNames = summary.remixNames.isEmpty()
			? QStringList{ meta.activeRemix }
			: summary.remixNames;
		meta.currentVersionNumber = summary.initialized ? std::max(1, summary.currentVersionNumber) : 0;
	}
	else
	{
		meta.hasHistory = false;
		meta.activeRemix = tr("Main");
		meta.remixNames = { tr("Main") };
		meta.currentVersionNumber = 0;
	}

	m_sessionController->updateCachedMetadata(meta);
}

void MainWindow::refreshHistoryMetadataCache()
{
	if (!m_sessionController)
	{
		m_cachedHasHistory = false;
		m_cachedActiveRemix = tr("Main");
		m_cachedRemixNames = { tr("Main") };
		m_cachedVersionNumber = 0;
		return;
	}
	applySessionMetadata(m_sessionController->metadata());
}

void MainWindow::ensureLoadProgressDialog()
{
	if (m_loadProgressDialog)
	{
		return;
	}
	m_loadProgressDialog = new QProgressDialog(tr("Preparing project..."), tr("Cancel"), 0, 0, this);
	m_loadProgressDialog->setWindowTitle(tr("Loading Project"));
	m_loadProgressDialog->setWindowModality(Qt::WindowModal);
	// The delayed show timer controls when progress appears. Keep
	// QProgressDialog's own auto-show timer from popping it up earlier.
	m_loadProgressDialog->setMinimumDuration(60 * 60 * 1000);
	m_loadProgressDialog->setAutoClose(false);
	m_loadProgressDialog->setAutoReset(false);
	m_loadCancelButton = new QPushButton(tr("Cancel"), m_loadProgressDialog);
	m_loadProgressDialog->setCancelButton(m_loadCancelButton);
	connect(m_loadProgressDialog, &QProgressDialog::canceled, this, [this] {
		if (m_activeImportCancelFlag)
		{
			m_activeImportCancelFlag->store(true, std::memory_order_relaxed);
		}
		if (m_sessionController)
		{
			m_sessionController->requestCancel();
		}
	});
}

void MainWindow::updateLoadProgressDialog(quint64 gen,
	ProjectLifecycleState phase,
	int current,
	int total,
	const QString& label,
	bool cancellable)
{
	Q_UNUSED(gen);
	Q_UNUSED(phase);
	ensureLoadProgressDialog();
	if (!label.isEmpty())
	{
		m_loadProgressDialog->setLabelText(label);
	}
	if (total <= 0)
	{
		m_loadProgressDialog->setRange(0, 0);
	}
	else
	{
		m_loadProgressDialog->setRange(0, total);
		m_loadProgressDialog->setValue(std::clamp(current, 0, total));
	}
	if (m_loadCancelButton)
	{
		m_loadCancelButton->setEnabled(cancellable);
	}
}

void MainWindow::finishLoadProgressUi()
{
	m_loadProgressDelayTimer.stop();
	if (m_loadProgressDialog)
	{
		m_loadProgressDialog->hide();
		m_loadProgressDialog->reset();
	}
	if (m_loadWaitCursorActive)
	{
		QApplication::restoreOverrideCursor();
		m_loadWaitCursorActive = false;
	}
}

void MainWindow::refreshProjectContextToolbar()
{
	if (!m_projectContextToolbar)
	{
		return;
	}

	const NetChangeSummary summary = m_sessionController
		? m_sessionController->cachedNetChanges()
		: NetChangeSummary{};

	m_projectContextToolbar->updateContext(
		m_cachedHasHistory,
		m_cachedActiveRemix,
		m_cachedRemixNames,
		m_cachedVersionNumber,
		summary);
}

void MainWindow::selectTheme(const QString& themeDirectory)
{
	QString error;
	if (!ConfigManager::inst()->applyThemeDirectory(themeDirectory, &error))
	{
		QMessageBox::warning(this,
			tr("Theme"),
			error.isEmpty() ? tr("The selected theme could not be applied.") : error);
	}
}

void MainWindow::reloadThemeUi(const QString& themeDirectory)
{
	MxmStyle::reloadActiveTheme();
	embed::refreshThemePixmaps();
	setWindowIcon(embed::getIconPixmap("icon_small"));
	const QFileInfo info(QDir(themeDirectory).absolutePath());
	QString displayName = info.fileName();
	for (const ConfigManager::ThemeOption& theme : ConfigManager::inst()->availableThemes())
	{
		if (QDir::cleanPath(theme.path) == QDir::cleanPath(themeDirectory))
		{
			displayName = theme.displayName;
			break;
		}
	}
	if (!displayName.isEmpty())
	{
		statusBar()->showMessage(tr("Theme changed to %1").arg(displayName), 3000);
	}
}

void MainWindow::onRemixSwitchRequested(const QString& remixName)
{
	ProjectHistoryService* hs = historyService();
	if (!m_sessionController || !hs || !hs->isInitialized() || !workingState())
	{
		refreshProjectContextToolbar();
		return;
	}
	if (m_sessionController->isBusy())
	{
		statusBar()->showMessage(tr("A project transition is already in progress. Please wait for it to finish."), 4000);
		refreshProjectContextToolbar();
		return;
	}

	m_sessionController->flushPendingEditsSync();
	m_sessionController->requestSwitchRemix(remixName);
}

void MainWindow::onNewRemixRequested()
{
	if (!m_sessionController)
	{
		return;
	}
	if (m_sessionController->isBusy())
	{
		statusBar()->showMessage(tr("A project transition is already in progress. Please wait for it to finish."), 4000);
		return;
	}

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

	ProjectHistoryService* hs = historyService();
	if (!hs || !hs->isInitialized() || !workingState())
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

	m_sessionController->flushPendingEditsSync();
	m_sessionController->requestCreateRemix(name.trimmed());
	refreshProjectContextToolbar();
}

void MainWindow::resetExternalModificationTracking()
{
	m_externalObservedPath.clear();
	m_externalObservedMtimeMs = -1;
	m_externalObservedSize = -1;
	m_externalModificationActive = false;
	m_externalWarningDismissed = false;
	m_externalDiskMissing = false;
	m_externalModificationFingerprint.clear();
	if (m_externalModificationBar)
	{
		m_externalModificationBar->hideWarning();
	}
}

void MainWindow::applyExternalModificationBarState()
{
	if (!m_externalModificationBar)
	{
		return;
	}
	if (!m_externalModificationActive || m_externalWarningDismissed)
	{
		m_externalModificationBar->hideWarning();
		return;
	}

	const QFileInfo info(m_externalObservedPath);
	const QString displayName = info.fileName().isEmpty()
		? tr("project file")
		: info.fileName();
	const QString message = m_externalDiskMissing
		? tr("The project file \"%1\" is no longer on disk.").arg(displayName)
		: tr("The project file \"%1\" was modified on disk outside MXM.").arg(displayName);
	const bool busy = m_sessionController && m_sessionController->isBusy();
	m_externalModificationBar->showWarning(message, !m_externalDiskMissing);
	m_externalModificationBar->setBusy(busy);
}

void MainWindow::checkProjectFileForExternalModification(bool forceDiskRead)
{
	ProjectWorkingState* ws = workingState();
	Song* song = Engine::getSong();
	QString canonicalPath;
	if (song && !song->projectFileName().isEmpty())
	{
		canonicalPath = QFileInfo(song->projectFileName()).absoluteFilePath();
	}
	if (canonicalPath.isEmpty() && m_sessionController)
	{
		const QString metaPath = m_sessionController->metadata().canonicalProjectPath;
		if (!metaPath.isEmpty())
		{
			canonicalPath = QFileInfo(metaPath).absoluteFilePath();
		}
	}
	if (!ws || !ws->isOpen() || canonicalPath.isEmpty())
	{
		resetExternalModificationTracking();
		return;
	}

	const QFileInfo info(canonicalPath);
	const bool exists = info.exists();
	const qint64 mtimeMs = exists ? info.lastModified().toMSecsSinceEpoch() : -1;
	const qint64 size = exists ? info.size() : -1;
	const bool sameObserved = m_externalObservedPath == canonicalPath
		&& m_externalObservedMtimeMs == mtimeMs
		&& m_externalObservedSize == size;
	if (!forceDiskRead && sameObserved)
	{
		return;
	}

	QString diskSha;
	QString error;
	const CanonicalFileState state = ws->checkCanonicalFileState(canonicalPath, &diskSha, &error);
	const bool modified = state == CanonicalFileState::Modified
		|| state == CanonicalFileState::Missing;
	const QString fingerprint = state == CanonicalFileState::Missing
		? QStringLiteral("missing")
		: (diskSha.isEmpty() ? QStringLiteral("unreadable") : diskSha);
	if (modified)
	{
		if (m_externalModificationFingerprint != fingerprint)
		{
			m_externalModificationFingerprint = fingerprint;
			m_externalWarningDismissed = false;
		}
		m_externalModificationActive = true;
		m_externalDiskMissing = state == CanonicalFileState::Missing;
	}
	else
	{
		m_externalModificationActive = false;
		m_externalDiskMissing = false;
		m_externalWarningDismissed = false;
		m_externalModificationFingerprint.clear();
	}

	m_externalObservedPath = canonicalPath;
	m_externalObservedMtimeMs = mtimeMs;
	m_externalObservedSize = size;
	applyExternalModificationBarState();
}

bool MainWindow::resolveExternalModificationForSave()
{
	checkProjectFileForExternalModification(true);
	if (!m_externalModificationActive)
	{
		return true;
	}

	const QString externalPath = m_externalObservedPath;
	const QFileInfo info(externalPath);
	const QString displayName = info.fileName().isEmpty()
		? tr("project file")
		: info.fileName();
	const QString text = m_externalDiskMissing
		? tr("The project file \"%1\" is no longer on disk.\n\n"
			"Choose how to save the current project:").arg(displayName)
		: tr("The project file \"%1\" was modified externally on disk since it was last opened or saved.\n\n"
			"Choose how to save the current project:").arg(displayName);

	QMessageBox box(QMessageBox::Warning,
		tr("Project File Modified on Disk"),
		text,
		QMessageBox::NoButton,
		this);
	QPushButton* overwriteButton = box.addButton(tr("Overwrite"), QMessageBox::DestructiveRole);
	QPushButton* remixButton = m_externalDiskMissing
		? nullptr
		: box.addButton(tr("Save, && Create Remix for External"), QMessageBox::ActionRole);
	QPushButton* cancelButton = box.addButton(QMessageBox::Cancel);
	overwriteButton->setToolTip(tr("Replace the external disk version with your current project."));
	if (remixButton)
	{
		remixButton->setToolTip(tr(
			"Save your current project over the disk file and create a new remix preserving the external disk version."));
	}
	box.setDefaultButton(cancelButton);
	box.setEscapeButton(cancelButton);
	box.exec();

	if (box.clickedButton() == overwriteButton)
	{
		return true;
	}
	if (remixButton && box.clickedButton() == remixButton)
	{
		ProjectWorkingState* ws = workingState();
		ProjectHistoryService* hs = historyService();
		if (!ws || !ws->isOpen() || !hs || !hs->isInitialized())
		{
			QMessageBox::warning(this,
				tr("Could Not Create Remix"),
				tr("Project History is not available for this project."));
			return false;
		}
		QString readError;
		const QByteArray externalXml = readExternalProjectFileXml(externalPath, &readError);
		if (externalXml.isEmpty())
		{
			QMessageBox::warning(this,
				tr("Could Not Create Remix"),
				readError.isEmpty()
					? tr("The external project file could not be read.")
					: readError);
			return false;
		}
		const HistoryOperationResult remixResult = hs->createExternalRemix(
			QString(), externalXml, *ws, QFileInfo(externalPath).absolutePath());
		if (!remixResult.success)
		{
			QMessageBox::warning(this,
				tr("Could Not Create Remix"),
				remixResult.userErrorMessage.isEmpty()
					? tr("The external version could not be preserved as a remix.")
					: remixResult.userErrorMessage);
			return false;
		}
		statusBar()->showMessage(remixResult.userMessage, 5000);
		return true;
	}
	return false;
}

void MainWindow::onSwitchToDiskRequested()
{
	checkProjectFileForExternalModification(true);
	if (!m_externalModificationActive)
	{
		return;
	}
	if (m_sessionController && m_sessionController->isBusy())
	{
		statusBar()->showMessage(tr("A project transition is already in progress. Please wait for it to finish."), 4000);
		return;
	}
	if (m_externalDiskMissing)
	{
		QMessageBox::information(this,
			tr("Disk Version Unavailable"),
			tr("The project file is no longer present on disk, so there is no disk version to load."));
		return;
	}

	m_externalWarningDismissed = false;
	applyExternalModificationBarState();

	const QFileInfo info(m_externalObservedPath);
	const QString displayName = info.fileName().isEmpty()
		? tr("project file")
		: info.fileName();
	bool switchRequested = false;
	bool saveUnsavedAsRemix = false;
	{
		QMessageBox box(QMessageBox::Warning,
			tr("Switch to Disk Version?"),
			tr("The project file \"%1\" was modified on disk outside MXM.\n\n"
				"Switch to the disk version and choose what to do with your current project state:").arg(displayName),
			QMessageBox::NoButton,
			this);
		QPushButton* discardButton = box.addButton(tr("Discard && Switch"), QMessageBox::DestructiveRole);
		QPushButton* remixButton = box.addButton(tr("Save Remix && Switch"), QMessageBox::ActionRole);
		QPushButton* cancelButton = box.addButton(QMessageBox::Cancel);
		discardButton->setToolTip(tr("Discard unsaved changes and switch to the disk version."));
		remixButton->setToolTip(tr("Save unsaved changes as a new remix, then switch to the disk version."));
		remixButton->setProperty("role", QStringLiteral("primary"));
		box.setDefaultButton(cancelButton);
		box.setEscapeButton(cancelButton);
		box.exec();

		switchRequested = (box.clickedButton() == discardButton || box.clickedButton() == remixButton);
		saveUnsavedAsRemix = (box.clickedButton() == remixButton);
	}

	if (switchRequested)
	{
		// Let the dialog fully finish closing/destroying before the async
		// transition can create any progress dialog.
		performSwitchToDisk(saveUnsavedAsRemix);
	}
}

void MainWindow::performSwitchToDisk(bool saveUnsavedAsRemix)
{
	if (!m_sessionController || m_sessionController->isBusy())
	{
		statusBar()->showMessage(tr("A project transition is already in progress. Please wait for it to finish."), 4000);
		return;
	}
	finishLoadProgressUi();
	Song* song = Engine::getSong();
	QString path = song ? song->projectFileName() : QString();
	if (path.isEmpty())
	{
		path = m_sessionController->metadata().canonicalProjectPath;
	}
	if (path.isEmpty())
	{
		return;
	}
	m_sessionController->flushPendingEditsSync();
	m_sessionController->requestSwitchToDiskVersion(QFileInfo(path).absoluteFilePath(), saveUnsavedAsRemix);
}

void MainWindow::updateWorkingStateFromDiskBaseline(const QString& projectFilePath)
{
	ProjectWorkingState* ws = workingState();
	if (!ws || !ws->isOpen() || projectFilePath.isEmpty()) { return; }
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
	ws->setSavedBaseline(
		data,
		info.absoluteFilePath(),
		info.exists() ? info.lastModified().toMSecsSinceEpoch() : 0);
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

	const NetChangeSummary netChanges = m_sessionController
		? m_sessionController->cachedNetChanges()
		: NetChangeSummary{};
	const QString countsText = ProjectSemanticDiff::formatChangeCounts(netChanges);
	const QString remixLabel = m_cachedActiveRemix.trimmed().isEmpty()
		? tr("Main")
		: m_cachedActiveRemix.trimmed();
	const QString scopeLine = countsText.isEmpty()
		? tr("Discard all unsaved changes on remix \"%1\"?").arg(remixLabel)
		: tr("Discard all unsaved changes on remix \"%1\" (%2)?")
			.arg(remixLabel, countsText);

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

	ProjectWorkingState* ws = workingState();
	QByteArray workingXml;
	if (ws && ws->isOpen())
	{
		if (const auto snapshot = ws->readBranchSnapshot();
			snapshot.has_value() && !snapshot->stateXml.isEmpty())
		{
			workingXml = snapshot->stateXml;
		}
	}

	song->stop();
	bool didApplyChanges = false;
	const bool revertedInPlace = !baselineXml.isEmpty() && !workingXml.isEmpty()
		&& revertProjectInPlace(baselineXml, workingXml, &didApplyChanges);
	if (!revertedInPlace)
	{
		if (m_sessionController)
		{
			m_sessionController->requestDiscardChanges(projectPath, false);
		}
		return;
	}

	// Rebaseline to the normalized post-discard live snapshot (NOT raw legacy disk XML).
	const QByteArray postDiscardLiveXml = snapshotCurrentSongXml(nullptr, true);
	refreshMetadataFromHistoryService();
	if (m_sessionController)
	{
		ProjectSessionMetadata meta = m_sessionController->metadata();
		const QFileInfo info(projectPath);
		meta.canonicalProjectPath = info.absoluteFilePath();
		meta.lastSavedMtimeMs = info.exists() ? info.lastModified().toMSecsSinceEpoch() : 0;
		m_sessionController->notifyInPlaceDiscardSucceeded(
			postDiscardLiveXml.isEmpty() ? baselineXml : postDiscardLiveXml,
			meta);
	}

	resetExternalModificationTracking();
	refreshProjectContextToolbar();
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

void MainWindow::importForeignProject(const QString& adapterId)
{
	if (!m_sessionController)
	{
		return;
	}

	IProjectImportAdapter* adapter = ProjectImportService::instance().findAdapterById(adapterId);
	if (!adapter)
	{
		QMessageBox::warning(this, tr("Import Unavailable"),
			tr("The requested project import format is not available."));
		return;
	}

	const ImportAdapterInfo adapterInfo = adapter->info();
	const QString filter = adapterInfo.fileDialogFilter.isEmpty()
		? tr("All Files (*.*)")
		: adapterInfo.fileDialogFilter;

	FileDialog ofd(this,
		tr("Import %1 Project").arg(adapterInfo.displayName),
		ConfigManager::inst()->userProjectsDir(),
		filter);
	ofd.setFileMode(FileDialog::ExistingFile);
	if (ofd.exec() != QDialog::Accepted || ofd.selectedFiles().isEmpty())
	{
		return;
	}

	const QString sourcePath = ofd.selectedFiles().first();
	if (sourcePath.isEmpty())
	{
		return;
	}

	QVector<ImportCandidate> candidates;
	QString inspectError;
	if (!ProjectImportService::instance().inspectCandidates(adapterId, sourcePath, candidates, &inspectError))
	{
		QMessageBox::warning(this,
			tr("Could Not Inspect Project"),
			inspectError.isEmpty()
				? tr("The selected file could not be read as a valid %1 project.").arg(adapterInfo.displayName)
				: inspectError);
		return;
	}

	ImportOptions options;
	if (candidates.size() > 1)
	{
		QDialog chooser(this);
		chooser.setObjectName(QStringLiteral("importCandidateDialog"));
		chooser.setWindowTitle(tr("Select Project to Import"));
		chooser.setAccessibleName(tr("Select Project to Import Dialog"));
		chooser.setMinimumSize(420, 280);
		chooser.setStyleSheet(QStringLiteral(
			"QDialog#importCandidateDialog { background-color: %1; color: %2; }"
			"QListWidget { background-color: %3; border: 1px solid %4; border-radius: 3px; color: %2; }"
			"QListWidget:focus { border: 1px solid %5; }"
			"QPushButton { background-color: %6; color: %2; border: 1px solid %4; border-radius: 3px; padding: 5px 12px; }"
			"QPushButton:focus { border: 1px solid %5; }")
			.arg(theme::cssColor(theme::chassisBg()),
				theme::cssColor(theme::textPrimary()),
				theme::cssColor(theme::recessedBg()),
				theme::cssColor(theme::hairline()),
				theme::cssColor(theme::semanticColor(theme::SemanticState::Focus)),
				theme::cssColor(theme::surfaceBg())));

		auto* layout = new QVBoxLayout(&chooser);
		layout->setContentsMargins(theme::SpaceLG, theme::SpaceLG, theme::SpaceLG, theme::SpaceLG);
		layout->setSpacing(theme::SpaceMD);

		auto* promptLabel = new QLabel(
			tr("This archive contains multiple projects. Choose the one to import:"), &chooser);
		promptLabel->setWordWrap(true);
		layout->addWidget(promptLabel);

		auto* listWidget = new QListWidget(&chooser);
		listWidget->setAccessibleName(tr("Available projects in archive"));
		listWidget->setToolTip(tr("Select the project to convert into a native MXM project."));
		for (const auto& candidate : candidates)
		{
			auto* item = new QListWidgetItem(candidate.displayName, listWidget);
			item->setData(Qt::UserRole, candidate.id);
			if (!candidate.archiveRelativePath.isEmpty())
			{
				item->setToolTip(candidate.archiveRelativePath);
			}
		}
		listWidget->setCurrentRow(0);
		layout->addWidget(listWidget, 1);

		auto* btnRow = new QHBoxLayout();
		btnRow->addStretch(1);
		auto* cancelBtn = new QPushButton(tr("Cancel"), &chooser);
		cancelBtn->setAccessibleName(tr("Cancel project selection"));
		auto* okBtn = new QPushButton(tr("Import Selected"), &chooser);
		okBtn->setAccessibleName(tr("Import selected project"));
		okBtn->setDefault(true);
		btnRow->addWidget(cancelBtn);
		btnRow->addWidget(okBtn);
		layout->addLayout(btnRow);

		connect(cancelBtn, &QPushButton::clicked, &chooser, &QDialog::reject);
		connect(okBtn, &QPushButton::clicked, &chooser, &QDialog::accept);
		connect(listWidget, &QListWidget::itemDoubleClicked, &chooser, &QDialog::accept);

		if (chooser.exec() != QDialog::Accepted || !listWidget->currentItem())
		{
			return;
		}
		options.selectedCandidateId = listWidget->currentItem()->data(Qt::UserRole).toString();
	}
	else if (candidates.size() == 1)
	{
		options.selectedCandidateId = candidates.front().id;
	}

	if (m_activeImportCancelFlag)
	{
		m_activeImportCancelFlag->store(true, std::memory_order_relaxed);
	}
	auto cancelFlag = std::make_shared<std::atomic<bool>>(false);
	m_activeImportCancelFlag = cancelFlag;

	if (!m_loadWaitCursorActive)
	{
		QApplication::setOverrideCursor(Qt::WaitCursor);
		m_loadWaitCursorActive = true;
	}
	updateLoadProgressDialog(
		0,
		ProjectLifecycleState::Preparing,
		0,
		0,
		tr("Preparing %1 project...").arg(adapterInfo.displayName),
		true);
	m_loadProgressDelayTimer.start();

	reapFinishedImportThreads();
	auto doneFlag = std::make_shared<std::atomic<bool>>(false);
	QPointer<MainWindow> self(this);
	std::thread worker([self, adapterId, sourcePath, options, cancelFlag, doneFlag]() mutable {
		ProjectLoadCallbacks callbacks;
		callbacks.isCancelled = [cancelFlag]() {
			return cancelFlag->load(std::memory_order_relaxed);
		};
		callbacks.onPhase = [self, cancelFlag](const QString& label) {
			if (cancelFlag->load(std::memory_order_relaxed) || !self)
			{
				return;
			}
			QMetaObject::invokeMethod(self.data(), [self, cancelFlag, label] {
				if (self && self->m_activeImportCancelFlag == cancelFlag
					&& !cancelFlag->load(std::memory_order_relaxed))
				{
					self->updateLoadProgressDialog(
						0, ProjectLifecycleState::Preparing, 0, 0, label, true);
				}
			}, Qt::QueuedConnection);
		};
		callbacks.onProgress = [self, cancelFlag](int current, int total, const QString& label) {
			if (cancelFlag->load(std::memory_order_relaxed) || !self)
			{
				return;
			}
			QMetaObject::invokeMethod(self.data(), [self, cancelFlag, current, total, label] {
				if (self && self->m_activeImportCancelFlag == cancelFlag
					&& !cancelFlag->load(std::memory_order_relaxed))
				{
					self->updateLoadProgressDialog(
						0, ProjectLifecycleState::Preparing, current, total, label, true);
				}
			}, Qt::QueuedConnection);
		};

		ImportReport report = ProjectImportService::instance().prepareImport(
			adapterId, sourcePath, options, callbacks);

		if (!self)
		{
			ProjectImportService::cleanupStaging(report.stagingDir);
			doneFlag->store(true, std::memory_order_release);
			return;
		}

		QMetaObject::invokeMethod(self.data(), [self, report = std::move(report), cancelFlag]() mutable {
			if (!self)
			{
				ProjectImportService::cleanupStaging(report.stagingDir);
				return;
			}

			if (self->m_activeImportCancelFlag == cancelFlag)
			{
				self->m_activeImportCancelFlag.reset();
			}
			self->finishLoadProgressUi();

			if (report.cancelled || cancelFlag->load(std::memory_order_relaxed))
			{
				ProjectImportService::cleanupStaging(report.stagingDir);
				if (self->statusBar())
				{
					self->statusBar()->showMessage(tr("Project import cancelled."), 5000);
				}
				return;
			}

			if (report.fatalError || !report.ok)
			{
				ProjectImportService::cleanupStaging(report.stagingDir);
				const QString msg = report.fatalErrorMessage.isEmpty()
					? tr("The selected project could not be imported.")
					: report.fatalErrorMessage;
				if (self->statusBar())
				{
					self->statusBar()->showMessage(msg, 10000);
				}
				QMessageBox::warning(self, tr("Could Not Import Project"), msg);
				return;
			}

			if (report.hasCompatibilityIssues())
			{
				ProjectImportReportDialog dialog(report, self);
				dialog.setRelinkCallback([](const ImportReport& prior, const QHash<QString, QString>& relinked) {
					return ProjectImportService::instance().relinkAndRebuild(prior, relinked);
				});
				if (dialog.exec() != QDialog::Accepted)
				{
					ProjectImportService::cleanupStaging(dialog.currentReport().stagingDir);
					if (self->statusBar())
					{
						self->statusBar()->showMessage(tr("Project import cancelled."), 5000);
					}
					return;
				}
				report = dialog.currentReport();
			}

			const QString stagingDirToClean = report.stagingDir;
			if (!report.assetBaseDir.isEmpty())
			{
				QString managedAssetsDir;
				QString promoteError;
				if (!ProjectImportService::promoteStagedAssetsToManagedDir(
						report.assetBaseDir, report.sourceDisplayName, &managedAssetsDir, &promoteError))
				{
					ProjectImportService::cleanupStaging(stagingDirToClean);
					const QString msg = promoteError.isEmpty()
						? tr("Could not copy imported media into MXM-managed storage.")
						: promoteError;
					QMessageBox::warning(self, tr("Could Not Import Project"), msg);
					return;
				}
				ProjectImportService::cleanupStaging(stagingDirToClean);
				report.assetBaseDir = managedAssetsDir;
				report.stagingDir.clear();
			}
			else if (!stagingDirToClean.isEmpty())
			{
				ProjectImportService::cleanupStaging(stagingDirToClean);
				report.stagingDir.clear();
			}

			if (self->m_sessionController)
			{
				self->m_sessionController->flushPendingEditsSync();
				self->m_sessionController->requestOpenForeignImport(report);
			}
		}, Qt::QueuedConnection);

		doneFlag->store(true, std::memory_order_release);
	});
	{
		auto& reg = importThreadRegistry();
		std::lock_guard<std::mutex> lock(reg.mutex);
		reg.threads.push_back(TrackedImportThread{std::move(worker), doneFlag});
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
