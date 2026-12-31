/*
 * ProjectSessionController.h - authoritative async project session lifecycle controller
 *
 * Copyright (c) 2026 MXM contributors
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
 */

#ifndef MXM_PROJECT_SESSION_CONTROLLER_H
#define MXM_PROJECT_SESSION_CONTROLLER_H

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include <QByteArray>
#include <QObject>
#include <QString>
#include <QTimer>
#include <QtGlobal>

#include "ProjectHistoryService.h"
#include "ProjectImportTypes.h"
#include "ProjectSessionTypes.h"
#include "ProjectWorkingState.h"
#include "mxm_export.h"

namespace mxm
{

//! Coordinates project open, recovery, remix switching, version restore, and
//! discard transitions across background preparation and owning-thread apply.
//! Strictly headless (no Qt Widgets dependency).
class MXM_EXPORT ProjectSessionController : public QObject
{
	Q_OBJECT

public:
	struct LiveSnapshotCapture
	{
		bool isIncremental = false;
		bool hasChanges = false;
		std::vector<WorkingEntityUpdate> entityUpdates;
		QStringList deletedEntityKeys;
		QByteArray fullXml;
		QString opaqueSummary;
	};

	using HistoryRefreshCallback = std::function<void(const ProjectSessionMetadata&)>;
	using LiveSnapshotProvider = std::function<LiveSnapshotCapture(bool allowCachedPluginState, bool hasEntities)>;

	explicit ProjectSessionController(QObject* parent = nullptr);
	~ProjectSessionController() override;

	ProjectSessionController(const ProjectSessionController&) = delete;
	ProjectSessionController& operator=(const ProjectSessionController&) = delete;

	// Lifecycle state & generation
	ProjectLifecycleState state() const;
	bool isBusy() const;
	quint64 currentGeneration() const;
	quint64 baselineRevision() const;
	quint64 workingRevision() const;
	const ProjectSessionMetadata& metadata() const;
	const ProjectLoadPhaseTelemetry& lastTelemetry() const;
	const NetChangeSummary& cachedNetChanges() const;
	void requestCancel();
	bool canCancel() const;

	// Session storage accessors
	ProjectWorkingState* workingState() const;
	ProjectHistoryService* historyService() const;
	void setHistoryServiceRefreshCallback(HistoryRefreshCallback callback);
	void setLiveSnapshotProvider(LiveSnapshotProvider provider);

	// Single authoritative entry point for all project transitions
	quint64 openProject(const ProjectOpenRequest& request);

	// Authoritative edit capture and transition notifications
	void notifyProjectEdited();
	void flushPendingEditsSync();
	void notifySaveSucceeded(const QString& savedPath,
		const QByteArray& savedXml,
		qint64 savedMtimeMs,
		const ProjectSessionMetadata& updatedMeta);
	void notifySaveFailed();
	void notifyInPlaceDiscardSucceeded(const QByteArray& postDiscardLiveXml,
		const ProjectSessionMetadata& updatedMeta);

	// Convenience wrappers returning the assigned generationId
	quint64 requestNewProject();
	quint64 requestTemplateProject(const QString& templatePath);
	quint64 requestOpenFile(const QString& filePath,
		bool allowRecovery = true,
		bool addToRecent = true);
	quint64 requestOpenPackage(const QString& packagePath);
	quint64 requestOpenForeignImport(const ImportReport& report);
	quint64 requestResumeRecovery(const RecoverableWorkingState& recovery);
	quint64 requestSwitchRemix(const QString& remixName);
	quint64 requestRestoreVersion(const QByteArray& restoredXml,
		const QString& canonicalPath,
		const QString& assetBaseDir = {});
	quint64 requestRestoreVersionFromHistory(const QString& versionId,
		const QString& canonicalPath,
		const QString& assetBaseDir = {},
		bool saveSafetyCheckpoint = true);
	quint64 requestCreateRemix(const QString& remixName);
	quint64 requestCreateRemixFromVersion(const QString& versionId,
		const QString& remixName,
		const QString& canonicalPath = {});
	quint64 requestDiscardChanges(const QString& canonicalPath,
		bool inPlaceIfPossible = true);
	quint64 requestSwitchToDiskVersion(const QString& canonicalPath,
		bool saveUnsavedAsRemix);

	// Metadata & cache helpers
	void updateCachedMetadata(const ProjectSessionMetadata& meta);
	void updateCachedNetChanges(quint64 generationId, const NetChangeSummary& summary);
	void invalidateHistoryCache();

	// Clean application shutdown (drains pending writes without leaking threads)
	void shutdownAsyncOrWait(bool waitForFlush = false);

	// Static headless preparation helper (reused by CLI --render and unit tests)
	static PreparedProject prepareProjectSync(
		const ProjectOpenRequest& request,
		ProjectWorkingState* targetWorkingState,
		ProjectHistoryService* targetHistoryService,
		const ProjectLoadCallbacks& callbacks = {},
		QString* errorOut = nullptr,
		std::atomic<bool>* cancelFlag = nullptr);

signals:
	void stateChanged(mxm::ProjectLifecycleState state, quint64 generationId);
	void progressChanged(quint64 generationId,
		mxm::ProjectLifecycleState phase,
		int current,
		int total,
		const QString& label,
		bool cancellable);
	void metadataChanged(const mxm::ProjectSessionMetadata& metadata);
	void netChangesReady(quint64 generationId, const mxm::NetChangeSummary& summary);
	void projectReady(const mxm::ProjectTransitionResult& result);
	void projectFailed(const mxm::ProjectTransitionResult& result);
	void projectCancelled(const mxm::ProjectTransitionResult& result);

private:
	struct TrackedThread
	{
		std::thread thread;
		std::shared_ptr<std::atomic<bool>> finished;
	};

	void applyPreparedProject(
		const PreparedProject& prepared,
		const std::shared_ptr<ProjectWorkingState>& nextWorkingState,
		const std::shared_ptr<ProjectHistoryService>& nextHistoryService,
		const QString& prepareError,
		const std::shared_ptr<std::atomic<bool>>& cancelFlag);

	void attachWorkingStateSignals(const std::shared_ptr<ProjectWorkingState>& ws);
	void disposeWorkingStateAsync(std::shared_ptr<ProjectWorkingState> ws);
	void trackBackgroundThread(std::thread thread,
		std::shared_ptr<std::atomic<bool>> finished);
	void pruneFinishedThreads();
	void joinAllBackgroundThreads();
	void setState(ProjectLifecycleState newState, quint64 generationId);
	void captureAndEnqueueEdits(bool allowCachedPluginState);
	void publishCleanSummary(quint64 generationId);
	void restoreEditCaptureAfterLoad(quint64 generationId, bool restorePendingTimer = false);

	ProjectLifecycleState m_state = ProjectLifecycleState::Idle;
	quint64 m_currentGeneration = 0;
	quint64 m_baselineRevision = 0;
	quint64 m_workingRevision = 0;
	quint64 m_lastPublishedWorkingRevision = 0;
	std::atomic<quint64> m_latestRequestedGeneration{0};
	std::shared_ptr<std::atomic<bool>> m_activeCancelFlag;

	QTimer m_editCaptureTimer;
	bool m_suppressEditCapture = false;
	bool m_loadSuppressionActive = false;
	bool m_suppressEditCaptureBeforeLoad = false;
	bool m_editCaptureTimerWasActiveBeforeLoad = false;

	std::shared_ptr<ProjectWorkingState> m_workingState;
	std::shared_ptr<ProjectHistoryService> m_historyService;
	QMetaObject::Connection m_netChangesConnection;

	ProjectSessionMetadata m_metadata;
	ProjectLoadPhaseTelemetry m_lastTelemetry;
	NetChangeSummary m_cachedNetChanges;
	HistoryRefreshCallback m_historyRefreshCallback;
	LiveSnapshotProvider m_liveSnapshotProvider;

	std::mutex m_threadsMutex;
	std::vector<TrackedThread> m_backgroundThreads;
};

} // namespace mxm

#endif // MXM_PROJECT_SESSION_CONTROLLER_H
