/*
 * MainWindow.h - declaration of class MainWindow, the main window of MXM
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

#ifndef MXM_GUI_MAIN_WINDOW_H
#define MXM_GUI_MAIN_WINDOW_H

#include <array>
#include <atomic>
#include <memory>

#include <QBasicTimer>
#include <QTimer>
#include <QList>
#include <QMainWindow>
#include <QMdiArea>
#include <QPointer>

#include "ConfigManager.h"
#include "ProjectSessionController.h"
#include "ProjectWorkingState.h"

class QAction;
class QDomElement;
class QGridLayout;
class QLabel;
class QProgressDialog;
class QPushButton;

namespace mxm
{

class ProjectHistoryService;
class Song;

namespace gui
{

// Returns 0 when no pulse is active, 1 on a beat pulse, 2 on a downbeat pulse.
MXM_EXPORT int metronomePulseState(Song* song);

class ExternalModificationBar;
class PluginView;
class PluginBrowser;
class ProjectContextToolbarWidget;
class ProjectHistoryDialog;
class SideBar;
class SubWindow;
class ToolButton;
class WorkspaceLayoutController;


class MainWindow : public QMainWindow
{
	Q_OBJECT
public:
	QMdiArea* workspace()
	{
		return static_cast<QMdiArea*>(m_workspace);
	}

	QWidget* toolBar()
	{
		return m_toolBar;
	}

	ToolButton* metronomeButton() const
	{
		return m_metronomeToggle;
	}

	//! Creates the shared recording-status overlay shown inside an editor.
	static QLabel* createRecordingStatusOverlay(QWidget* parent);
	//! Updates visibility, text, and centered placement of an editor recording overlay.
	static void updateRecordingOverlay(QLabel* overlay, QWidget* host);
	//! Warning confirmation dialog with a persisted "Don't ask again" checkbox.
	static bool confirmWithDontAskAgain(QWidget* parent, const char* configClass,
		const char* configKey, const QString& title, const QString& message);
	//! HTML describing the current recording session, including the stop binding.
	QString recordingStatusText() const;

	int addWidgetToToolBar( QWidget * _w, int _row = -1, int _col = -1 );
	void addSpacingToToolBar( int _size );

	// wrap the widget with a window decoration and add it to the workspace
	MXM_EXPORT SubWindow* addWindowedWidget(QWidget *w, Qt::WindowFlags windowFlags = QFlag(0));


	void refocus();
	void initializePluginCatalog();

	///
	/// \brief	Asks whether changes made to the project are to be saved.
	///
	/// Opens a dialog giving the user the choice to (a) confirm his choice
	/// (such as opening a new file), (b) save the current project before
	/// proceeding or (c) cancel the process.
	///
	/// Every function that replaces the current file (e.g. creates new file,
	/// opens another file...) must call this before and may only proceed if
	/// this function returns true.
	///
	/// \param	stopPlayback whether playback should be stopped upon prompting.  If set to false, the caller should ensure that Engine::getSong()->stop() is called before unloading/loading a song.
	///
	/// \return	true if the user allows the software to proceed, false if they
	///         cancel the action.
	///
	bool mayChangeProject(bool stopPlayback);

	// Auto save timer intervals. The slider in SetupDialog.cpp wants
	// minutes and the rest milliseconds.
	static const int DEFAULT_SAVE_INTERVAL_MINUTES = 2;
	static const int DEFAULT_AUTO_SAVE_INTERVAL = DEFAULT_SAVE_INTERVAL_MINUTES * 60 * 1000;

	static const int m_autoSaveShortTime = 10 * 1000; // 10s short loop

	void autoSaveTimerReset( int msec = ConfigManager::inst()->
					value( "ui", "saveinterval" ).toInt()
						* 60 * 1000 )
	{
		if( msec < m_autoSaveShortTime ) // No 'saveinterval' in .mxmrc.xml
		{
			msec = DEFAULT_AUTO_SAVE_INTERVAL;
		}
		m_autoSaveTimer.start( msec );
	}

	int getAutoSaveTimerInterval()
	{
		return m_autoSaveTimer.interval();
	}

	enum class SessionState
	{
		Normal,
		Recover
	};

	void setSession( SessionState session )
	{
		m_session = session;
	}

	SessionState getSession()
	{
		return m_session;
	}

	void sessionCleanup();

	void clearKeyModifiers();

	bool isShiftPressed() const { return m_keyMods.m_shift; }

	static void saveWidgetState( QWidget * _w, QDomElement & _de );
	static void restoreWidgetState( QWidget * _w, const QDomElement & _de );
	void setAllSubWindowsDetached(bool detached);
	WorkspaceLayoutController* layoutController() const { return m_layoutController; }
	ProjectSessionController* sessionController() const { return m_sessionController; }
	ProjectWorkingState* workingState() const
	{
		return m_sessionController ? m_sessionController->workingState() : nullptr;
	}

	bool eventFilter(QObject* watched, QEvent* event) override;

signals:
	void detachAllSubWindows(bool detached);

public slots:
	void resetWindowTitle();

	void createNewProject();
	void openProject();
	bool saveProject();
	bool saveProjectAs();
	void saveProjectAsDefaultTemplate();
	void showSettingsDialog();
	void aboutMXM();
	void toggleAutomationEditorWin();
	void togglePatternEditorWin(bool forceShow = false);
	void toggleSongEditorWin();
	void toggleProjectNotesWin();
	void toggleMicrotunerWin();
	void toggleMixerWin();
	void togglePianoRollWin();
	void toggleControllerRack();
	void toggleFullscreen();

	void updatePlayPauseIcons();

	void updateUndoRedoButtons();
	void undo();
	void redo();

	void autoSave();

private slots:
	void onExportProjectMidi();

protected:
	void closeEvent( QCloseEvent * _ce ) override;
	void keyPressEvent( QKeyEvent * _ke ) override;
	void keyReleaseEvent( QKeyEvent * _ke ) override;
	void resizeEvent( QResizeEvent * _re ) override;
	void showEvent( QShowEvent * _se ) override;
	void timerEvent( QTimerEvent * _ev ) override;


private:
	MainWindow();
	~MainWindow() override;

	void finalize();

	void toggleWindow( QWidget *window, bool forceShow = false );

	void exportProject(bool multiExport = false);
	void handleSaveResult(QString const & filename, bool songSavedSuccessfully);
	bool guiSaveProject();
	bool guiSaveProjectAs( const QString & filename );
	void updateWorkingStateFromDiskBaseline(const QString& projectFilePath);
	QByteArray snapshotCurrentSongXml(QString* errorOut = nullptr, bool allowCachedPluginState = false) const;
	void applySessionMetadata(const ProjectSessionMetadata& metadata);
	void refreshMetadataFromHistoryService();
	void refreshProjectContextToolbar();
	void refreshHistoryMetadataCache();
	void updateWindowToolButtons();
	void ensureLoadProgressDialog();
	void updateLoadProgressDialog(quint64 gen, ProjectLifecycleState phase, int current, int total, const QString& label, bool cancellable);
	void finishLoadProgressUi();
	ProjectHistoryService* historyService() const
	{
		return m_sessionController ? m_sessionController->historyService() : nullptr;
	}
	void onRemixSwitchRequested(const QString& remixName);
	void onNewRemixRequested();
	void selectTheme(const QString& themeDirectory);
	void reloadThemeUi(const QString& themeDirectory);
	void checkProjectFileForExternalModification(bool forceDiskRead = false);
	void resetExternalModificationTracking();
	void applyExternalModificationBarState();
	bool resolveExternalModificationForSave();
	void onSwitchToDiskRequested();
	void performSwitchToDisk(bool saveUnsavedAsRemix);

	class MovableQMdiArea : public QMdiArea
	{
	public:
		MovableQMdiArea(QWidget* parent = nullptr);
		~MovableQMdiArea() {}
	protected:
		void mousePressEvent(QMouseEvent* event) override;
		void mouseMoveEvent(QMouseEvent* event) override;
		void mouseReleaseEvent(QMouseEvent* event) override;
	private:
		bool m_isBeingMoved;
		int m_lastX;
		int m_lastY;
	};

	MovableQMdiArea * m_workspace;
	SideBar * m_sideBar = nullptr;

	QWidget * m_toolBar;
	QGridLayout * m_toolBarLayout;
	int m_nextToolBarCol = 2;
	WorkspaceLayoutController* m_layoutController = nullptr;

	struct keyModifiers
	{
		keyModifiers() :
			m_ctrl( false ),
			m_shift( false ),
			m_alt( false )
		{
		}
		bool m_ctrl;
		bool m_shift;
		bool m_alt;
	} m_keyMods;

	QMenu * m_toolsMenu;
	PluginBrowser * m_pluginBrowser;
	QAction * m_undoAction;
	QAction * m_redoAction;
	QList<PluginView *> m_tools;

	QBasicTimer m_updateTimer;
	QTimer m_autoSaveTimer;
	QTimer m_loadProgressDelayTimer;
	QTimer m_externalFileCheckTimer;
	ExternalModificationBar* m_externalModificationBar = nullptr;
	QString m_externalObservedPath;
	qint64 m_externalObservedMtimeMs = -1;
	qint64 m_externalObservedSize = -1;
	bool m_externalModificationActive = false;
	bool m_externalWarningDismissed = false;
	bool m_externalDiskMissing = false;
	QString m_externalModificationFingerprint;

	friend class GuiApplication;

	QMenu * m_viewMenu;

	ToolButton * m_metronomeToggle;
	std::array<ToolButton*, 7> m_windowToolButtons{};
	QAction* m_stopRecordingAction = nullptr;
	ProjectSessionController* m_sessionController = nullptr;
	ProjectContextToolbarWidget* m_projectContextToolbar = nullptr;
	QPointer<ProjectHistoryDialog> m_historyDialog;
	ProjectWorkingState* m_historyDialogWorkingState = nullptr;
	QProgressDialog* m_loadProgressDialog = nullptr;
	QPushButton* m_loadCancelButton = nullptr;
	bool m_loadWaitCursorActive = false;
	quint64 m_activeLoadGeneration = 0;
	std::shared_ptr<std::atomic<bool>> m_activeImportCancelFlag;
	bool m_cachedHasHistory = false;
	QString m_cachedActiveRemix;
	QStringList m_cachedRemixNames;
	int m_cachedVersionNumber = 0;

	SessionState m_session;
	
	bool maximized;

private slots:
	void browseHelp();
	void showTool( QAction * _idx );
	void updateViewMenu();
	void updateConfig( QAction * _who );
	void onToggleMetronome();
	void onExportProject();
	void onExportProjectTracks();
	void onImportProject();
	void importForeignProject(const QString& adapterId);
	void onProjectHistory();
	void onProjectPortability();
	void onRevertToSavedProject();
	void updateRecordingStatus();

signals:
	void periodicUpdate();
	void initProgress(const QString &msg);

} ;

} // namespace gui

} // namespace mxm

#endif // MXM_GUI_MAIN_WINDOW_H
