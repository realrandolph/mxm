/*
 * ProjectSessionController.cpp - authoritative async project session lifecycle controller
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

#include "ProjectSessionController.h"

#include <utility>

#include <QCryptographicHash>
#include <QDateTime>
#include <QDebug>
#include <QDir>
#include <QDomDocument>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QMetaObject>
#include <QThread>

#include "ConfigManager.h"
#include "Engine.h"
#include "ProjectImportService.h"
#include "ProjectPackageService.h"
#include "ProjectSchema.h"
#include "ProjectSemanticDiff.h"
#include "Song.h"

namespace mxm
{

namespace
{

qulonglong currentThreadIdValue()
{
	return reinterpret_cast<qulonglong>(QThread::currentThreadId());
}

QString sha256Hex(const QByteArray& data)
{
	return QString::fromLatin1(
		QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex());
}

QString computeCanonicalSha256(const QByteArray& xmlBytes)
{
	if (xmlBytes.isEmpty())
	{
		return {};
	}

	QDomDocument doc;
	if (static_cast<bool>(doc.setContent(xmlBytes)))
	{
		const QString canonical = ProjectSchema::canonicalizeXml(doc);
		return sha256Hex(canonical.toUtf8());
	}
	return sha256Hex(xmlBytes);
}

QString normalizeFilePath(const QString& path)
{
	if (path.isEmpty())
	{
		return {};
	}
	const QFileInfo info(path);
	const QString canonical = info.canonicalFilePath();
	return canonical.isEmpty() ? QDir::cleanPath(info.absoluteFilePath()) : canonical;
}

bool pathsReferToSameFile(const QString& a, const QString& b)
{
	if (a.isEmpty() || b.isEmpty())
	{
		return false;
	}
	return normalizeFilePath(a) == normalizeFilePath(b);
}

QByteArray readAndDecodeProjectFile(
	const QString& filePath,
	ProjectLoadPhaseTelemetry& telemetry,
	QString* errorOut)
{
	QElapsedTimer timer;
	timer.start();

	QFile file(filePath);
	if (!file.open(QIODevice::ReadOnly))
	{
		if (errorOut)
		{
			*errorOut = QObject::tr("Could not read project file %1: %2")
				.arg(filePath, file.errorString());
		}
		telemetry.canonicalReadMs += timer.elapsed();
		return {};
	}

	++telemetry.canonicalReads;
	const QByteArray raw = file.readAll();
	file.close();

	QByteArray decoded = raw;
	if (filePath.endsWith(QStringLiteral(".mmpz"), Qt::CaseInsensitive)
		|| filePath.endsWith(QStringLiteral(".xptz"), Qt::CaseInsensitive))
	{
		const QByteArray uncompressed = qUncompress(raw);
		if (!uncompressed.isEmpty())
		{
			decoded = uncompressed;
			++telemetry.canonicalDecodes;
		}
	}

	telemetry.canonicalReadMs += timer.elapsed();
	return decoded;
}

QString computeDiskBaselineSha256(const QString& filePath)
{
	if (filePath.isEmpty() || !QFileInfo::exists(filePath))
	{
		return {};
	}
	ProjectLoadPhaseTelemetry telemetry;
	const QByteArray diskXml = readAndDecodeProjectFile(filePath, telemetry, nullptr);
	if (diskXml.isEmpty())
	{
		return {};
	}
	return computeCanonicalSha256(diskXml);
}

void populateMetadataFromHistory(
	ProjectSessionMetadata& meta,
	ProjectHistoryService* historyService,
	const QString& canonicalPath,
	const QByteArray& initialXml,
	ProjectWorkingState* workingState,
	bool initializeIfNeeded,
	QStringList& warnings,
	ProjectLoadPhaseTelemetry& telemetry)
{
	if (!historyService || canonicalPath.isEmpty())
	{
		return;
	}

	QElapsedTimer timer;
	timer.start();

	QString historyError;
	bool ready = false;
	if (initializeIfNeeded)
	{
		ready = historyService->ensureInitialized(
			canonicalPath, initialXml, workingState, &historyError);
	}
	else
	{
		ready = historyService->isInitialized()
			|| historyService->openHistory(canonicalPath, &historyError);
	}

	if (!ready)
	{
		meta.hasHistory = false;
		if (!historyError.isEmpty())
		{
			warnings.append(historyError);
		}
		else
		{
			warnings.append(QObject::tr("Project history could not be opened for this project."));
		}
		telemetry.historyMetaMs += timer.elapsed();
		return;
	}

	const LightweightHistorySummary summary = historyService->readLightweightSummary();
	meta.hasHistory = summary.initialized;
	meta.activeRemix = summary.activeRemixName;
	meta.remixNames = summary.remixNames;
	meta.currentVersionNumber = summary.currentVersionNumber;
	if (!summary.userErrorMessage.isEmpty())
	{
		warnings.append(summary.userErrorMessage);
	}

	telemetry.historyMetaMs += timer.elapsed();
}

void applyHistorySummaryToMetadata(
	ProjectSessionMetadata& meta,
	ProjectHistoryService* historyService,
	QStringList* warnings)
{
	if (!historyService || !historyService->isInitialized())
	{
		return;
	}
	const LightweightHistorySummary summary = historyService->readLightweightSummary();
	if (!summary.userErrorMessage.isEmpty() && warnings)
	{
		warnings->append(summary.userErrorMessage);
	}
	if (!summary.initialized)
	{
		return;
	}
	meta.hasHistory = true;
	meta.activeRemix = summary.activeRemixName;
	meta.remixNames = summary.remixNames;
	meta.currentVersionNumber = summary.currentVersionNumber;
}

QString resolveHistoryProjectDir(const QString& canonicalPath, const QString& assetBase)
{
	if (!assetBase.isEmpty())
	{
		return assetBase;
	}
	return canonicalPath.isEmpty() ? QString() : QFileInfo(canonicalPath).absolutePath();
}

void logLifecycleTelemetry(const ProjectTransitionResult& result)
{
	if (qEnvironmentVariableIntValue("MXM_LOG_LIFECYCLE") != 1)
	{
		return;
	}

	const auto& t = result.telemetry;
	qInfo().noquote() << QStringLiteral(
		"[mxm.lifecycle] gen=%1 outcome=%2 source=%3 total=%4ms "
		"(prepare=%5ms read=%6ms store=%7ms history=%8ms apply=%9ms finalize=%10ms) "
		"reads=%11 decodes=%12 reassemblies=%13 storeOpens=%14 storeCloses=%15 modelApps=%16 "
		"prepTid=%17 applyTid=%18 path=%19")
		.arg(result.generationId)
		.arg(static_cast<int>(result.outcome))
		.arg(static_cast<int>(result.sourceKind))
		.arg(t.totalMs)
		.arg(t.prepareMs)
		.arg(t.canonicalReadMs)
		.arg(t.storeAcquireMs)
		.arg(t.historyMetaMs)
		.arg(t.applyModelMs)
		.arg(t.finalizeMs)
		.arg(t.canonicalReads)
		.arg(t.canonicalDecodes)
		.arg(t.snapshotReassemblies)
		.arg(t.storeOpens)
		.arg(t.storeCloses)
		.arg(t.modelApplications)
		.arg(t.prepareThreadId)
		.arg(t.applyThreadId)
		.arg(result.canonicalProjectPath);
}

bool checkCancelled(
	std::atomic<bool>* cancelFlag,
	const ProjectLoadCallbacks& callbacks)
{
	if (cancelFlag && cancelFlag->load(std::memory_order_acquire))
	{
		return true;
	}
	return callbacks.isCancelled && callbacks.isCancelled();
}

} // namespace

ProjectSessionController::ProjectSessionController(QObject* parent)
	: QObject(parent)
	, m_editCaptureTimer(this)
{
	qRegisterMetaType<mxm::ProjectLifecycleState>("mxm::ProjectLifecycleState");
	qRegisterMetaType<mxm::ProjectSessionMetadata>("mxm::ProjectSessionMetadata");
	qRegisterMetaType<mxm::ProjectTransitionResult>("mxm::ProjectTransitionResult");
	qRegisterMetaType<mxm::PreparedProject>("mxm::PreparedProject");

	m_editCaptureTimer.setSingleShot(true);
	m_editCaptureTimer.setInterval(300);
	connect(&m_editCaptureTimer, &QTimer::timeout, this, [this]() {
		captureAndEnqueueEdits(true);
	});
}

ProjectSessionController::~ProjectSessionController()
{
	m_editCaptureTimer.stop();
	if (m_activeCancelFlag)
	{
		m_activeCancelFlag->store(true, std::memory_order_release);
	}
	if (m_netChangesConnection)
	{
		QObject::disconnect(m_netChangesConnection);
	}
	if (m_workingState)
	{
		disposeWorkingStateAsync(std::move(m_workingState));
	}
	joinAllBackgroundThreads();
}

ProjectLifecycleState ProjectSessionController::state() const
{
	return m_state;
}

bool ProjectSessionController::isBusy() const
{
	return m_state == ProjectLifecycleState::Preparing
		|| m_state == ProjectLifecycleState::Applying
		|| m_state == ProjectLifecycleState::Finalizing;
}

quint64 ProjectSessionController::currentGeneration() const
{
	return m_currentGeneration;
}

quint64 ProjectSessionController::baselineRevision() const
{
	return m_baselineRevision;
}

quint64 ProjectSessionController::workingRevision() const
{
	return m_workingRevision;
}

const ProjectSessionMetadata& ProjectSessionController::metadata() const
{
	return m_metadata;
}

const ProjectLoadPhaseTelemetry& ProjectSessionController::lastTelemetry() const
{
	return m_lastTelemetry;
}

const NetChangeSummary& ProjectSessionController::cachedNetChanges() const
{
	return m_cachedNetChanges;
}

void ProjectSessionController::requestCancel()
{
	if (!canCancel())
	{
		return;
	}
	if (m_activeCancelFlag)
	{
		m_activeCancelFlag->store(true, std::memory_order_release);
	}
}

bool ProjectSessionController::canCancel() const
{
	return m_state == ProjectLifecycleState::Preparing
		|| m_state == ProjectLifecycleState::Applying;
}

ProjectWorkingState* ProjectSessionController::workingState() const
{
	return m_workingState.get();
}

ProjectHistoryService* ProjectSessionController::historyService() const
{
	return m_historyService.get();
}

void ProjectSessionController::setHistoryServiceRefreshCallback(HistoryRefreshCallback callback)
{
	m_historyRefreshCallback = std::move(callback);
}

void ProjectSessionController::setLiveSnapshotProvider(LiveSnapshotProvider provider)
{
	m_liveSnapshotProvider = std::move(provider);
}

quint64 ProjectSessionController::openProject(const ProjectOpenRequest& request)
{
	pruneFinishedThreads();

	// Cancel any pending debounced capture from the outgoing session.
	const bool hadPendingEditCapture = m_editCaptureTimer.isActive();
	m_editCaptureTimer.stop();
	if (!m_loadSuppressionActive)
	{
		m_suppressEditCaptureBeforeLoad = m_suppressEditCapture;
		m_editCaptureTimerWasActiveBeforeLoad = hadPendingEditCapture;
		m_loadSuppressionActive = true;
	}
	m_suppressEditCapture = true;

	// Cancel any in-flight preparation for an older generation.
	if (m_activeCancelFlag)
	{
		m_activeCancelFlag->store(true, std::memory_order_release);
	}

	const quint64 gen = ++m_currentGeneration;
	m_latestRequestedGeneration.store(gen, std::memory_order_release);

	auto cancelFlag = std::make_shared<std::atomic<bool>>(false);
	m_activeCancelFlag = cancelFlag;

	ProjectOpenRequest req = request;
	req.generationId = gen;

	setState(ProjectLifecycleState::Preparing, gen);
	emit progressChanged(
		gen,
		ProjectLifecycleState::Preparing,
		-1,
		-1,
		tr("Preparing project..."),
		true);

	const QString targetCanonical = req.canonicalProjectPath.isEmpty()
		? req.requestedPath
		: req.canonicalProjectPath;

	const bool isSameProjectStore =
		m_workingState
		&& m_workingState->isOpen()
		&& (req.sourceKind == ProjectSourceKind::RemixSwitch
			|| req.sourceKind == ProjectSourceKind::VersionRestore
			|| req.sourceKind == ProjectSourceKind::DiscardReload
			|| req.sourceKind == ProjectSourceKind::CreateRemix
			|| req.sourceKind == ProjectSourceKind::CreateRemixFromVersion
			|| req.sourceKind == ProjectSourceKind::SwitchToDisk
			|| pathsReferToSameFile(m_workingState->canonicalProjectPath(), targetCanonical));

	std::shared_ptr<ProjectWorkingState> targetWorkingState;
	std::shared_ptr<ProjectHistoryService> targetHistoryService;

	if (isSameProjectStore)
	{
		targetWorkingState = m_workingState;
		targetHistoryService = m_historyService
			? m_historyService
			: std::make_shared<ProjectHistoryService>();
	}
	else
	{
		// Keep the outgoing working state and history attached until the new
		// project has been successfully applied and finalized. They are swapped
		// and disposed only on success, so a failed or cancelled open leaves the
		// current session fully usable.
		targetWorkingState = std::make_shared<ProjectWorkingState>();
		targetHistoryService = std::make_shared<ProjectHistoryService>();
	}

	auto finished = std::make_shared<std::atomic<bool>>(false);
	std::thread worker([this,
		req,
		targetWorkingState,
		targetHistoryService,
		cancelFlag,
		isSameProjectStore,
		finished]()
	{
		const auto finishGuard = [finished]() {
			finished->store(true, std::memory_order_release);
		};

		ProjectLoadCallbacks callbacks;
		callbacks.onPhase = [this, gen = req.generationId, cancelFlag](const QString& label) {
			if (cancelFlag->load(std::memory_order_acquire)
				|| gen != m_latestRequestedGeneration.load(std::memory_order_acquire))
			{
				return;
			}
			QMetaObject::invokeMethod(
				this,
				[this, gen, label]() {
					if (gen != m_currentGeneration)
					{
						return;
					}
					emit progressChanged(
						gen,
						ProjectLifecycleState::Preparing,
						-1,
						-1,
						label,
						canCancel());
				},
				Qt::QueuedConnection);
		};
		callbacks.isCancelled = [this, gen = req.generationId, cancelFlag]() {
			return cancelFlag->load(std::memory_order_acquire)
				|| gen != m_latestRequestedGeneration.load(std::memory_order_acquire);
		};

		QString prepareError;
		PreparedProject prepared = prepareProjectSync(
			req,
			targetWorkingState.get(),
			targetHistoryService.get(),
			callbacks,
			&prepareError,
			cancelFlag.get());

		const bool wasCancelled = cancelFlag->load(std::memory_order_acquire);
		const bool isLatest = req.generationId == m_latestRequestedGeneration.load(std::memory_order_acquire);

		if (!isLatest && !isSameProjectStore && targetWorkingState)
		{
			targetWorkingState->drainAndClose();
		}

		if (isLatest)
		{
			QMetaObject::invokeMethod(
				this,
				[this,
					prepared = std::move(prepared),
					targetWorkingState,
					targetHistoryService,
					prepareError,
					cancelFlag,
					wasCancelled]()
				{
					if (wasCancelled && prepareError.isEmpty() && prepared.generationId == m_currentGeneration)
					{
						cancelFlag->store(true, std::memory_order_release);
					}
					applyPreparedProject(
						prepared,
						targetWorkingState,
						targetHistoryService,
						prepareError,
						cancelFlag);
				},
				Qt::QueuedConnection);
		}

		finishGuard();
	});

	trackBackgroundThread(std::move(worker), finished);
	return gen;
}

quint64 ProjectSessionController::requestNewProject()
{
	ProjectOpenRequest req;
	req.sourceKind = ProjectSourceKind::New;
	req.addToRecent = false;
	req.allowRecovery = false;
	return openProject(req);
}

quint64 ProjectSessionController::requestTemplateProject(const QString& templatePath)
{
	ProjectOpenRequest req;
	req.sourceKind = ProjectSourceKind::Template;
	req.requestedPath = templatePath;
	req.addToRecent = false;
	req.allowRecovery = false;
	return openProject(req);
}

quint64 ProjectSessionController::requestOpenFile(
	const QString& filePath,
	bool allowRecovery,
	bool addToRecent)
{
	ProjectOpenRequest req;
	req.sourceKind = ProjectSourceKind::CanonicalFile;
	req.requestedPath = filePath;
	req.canonicalProjectPath = filePath;
	req.allowRecovery = allowRecovery;
	req.addToRecent = addToRecent;
	return openProject(req);
}

quint64 ProjectSessionController::requestOpenPackage(const QString& packagePath)
{
	ProjectOpenRequest req;
	req.sourceKind = ProjectSourceKind::Package;
	req.requestedPath = packagePath;
	req.addToRecent = true;
	req.allowRecovery = true;
	return openProject(req);
}

quint64 ProjectSessionController::requestOpenForeignImport(const ImportReport& report)
{
	ProjectOpenRequest req;
	req.sourceKind = ProjectSourceKind::ForeignImport;
	req.requestedPath = report.sourcePath;
	req.assetResolutionBase = report.assetBaseDir;
	req.directPayloadXml = report.nativeProjectXml;
	req.addToRecent = false;
	req.allowRecovery = false;
	return openProject(req);
}

quint64 ProjectSessionController::requestResumeRecovery(const RecoverableWorkingState& recovery)
{
	ProjectOpenRequest req;
	req.sourceKind = ProjectSourceKind::Recovery;
	req.requestedPath = recovery.storePath;
	req.canonicalProjectPath = recovery.canonicalProjectPath;
	req.targetRemix = recovery.activeBranch;
	req.addToRecent = !recovery.canonicalProjectPath.isEmpty();
	req.allowRecovery = true;
	return openProject(req);
}

quint64 ProjectSessionController::requestSwitchRemix(const QString& remixName)
{
	flushPendingEditsSync();
	if (m_workingState && m_workingState->isOpen())
	{
		m_workingState->flush();
	}
	ProjectOpenRequest req;
	req.sourceKind = ProjectSourceKind::RemixSwitch;
	req.canonicalProjectPath = m_metadata.canonicalProjectPath;
	req.requestedPath = m_metadata.canonicalProjectPath;
	req.targetRemix = remixName;
	req.addToRecent = false;
	req.allowRecovery = false;
	return openProject(req);
}

quint64 ProjectSessionController::requestRestoreVersion(
	const QByteArray& restoredXml,
	const QString& canonicalPath,
	const QString& assetBaseDir)
{
	ProjectOpenRequest req;
	req.sourceKind = ProjectSourceKind::VersionRestore;
	req.canonicalProjectPath = canonicalPath;
	req.requestedPath = canonicalPath;
	req.assetResolutionBase = assetBaseDir;
	req.directPayloadXml = restoredXml;
	req.addToRecent = false;
	req.allowRecovery = false;
	return openProject(req);
}

quint64 ProjectSessionController::requestRestoreVersionFromHistory(
	const QString& versionId,
	const QString& canonicalPath,
	const QString& assetBaseDir,
	bool saveSafetyCheckpoint)
{
	flushPendingEditsSync();
	if (m_workingState && m_workingState->isOpen())
	{
		m_workingState->flush();
	}
	ProjectOpenRequest req;
	req.sourceKind = ProjectSourceKind::VersionRestore;
	req.canonicalProjectPath = canonicalPath;
	req.requestedPath = canonicalPath;
	req.assetResolutionBase = assetBaseDir;
	req.historyVersionId = versionId;
	req.saveHistorySafetyCheckpoint = saveSafetyCheckpoint;
	req.addToRecent = false;
	req.allowRecovery = false;
	return openProject(req);
}

quint64 ProjectSessionController::requestCreateRemix(const QString& remixName)
{
	flushPendingEditsSync();
	if (m_workingState && m_workingState->isOpen())
	{
		m_workingState->flush();
	}
	QString canonicalPath = m_metadata.canonicalProjectPath;
	if (canonicalPath.isEmpty() && m_workingState)
	{
		canonicalPath = m_workingState->canonicalProjectPath();
	}
	ProjectOpenRequest req;
	req.sourceKind = ProjectSourceKind::CreateRemix;
	req.canonicalProjectPath = canonicalPath;
	req.requestedPath = canonicalPath;
	req.newRemixName = remixName;
	req.addToRecent = false;
	req.allowRecovery = false;
	return openProject(req);
}

quint64 ProjectSessionController::requestCreateRemixFromVersion(
	const QString& versionId,
	const QString& remixName,
	const QString& canonicalPath)
{
	flushPendingEditsSync();
	if (m_workingState && m_workingState->isOpen())
	{
		m_workingState->flush();
	}
	QString resolvedPath = canonicalPath;
	if (resolvedPath.isEmpty())
	{
		resolvedPath = m_metadata.canonicalProjectPath;
	}
	if (resolvedPath.isEmpty() && m_workingState)
	{
		resolvedPath = m_workingState->canonicalProjectPath();
	}
	ProjectOpenRequest req;
	req.sourceKind = ProjectSourceKind::CreateRemixFromVersion;
	req.canonicalProjectPath = resolvedPath;
	req.requestedPath = resolvedPath;
	req.historyVersionId = versionId;
	req.newRemixName = remixName;
	req.addToRecent = false;
	req.allowRecovery = false;
	return openProject(req);
}

quint64 ProjectSessionController::requestDiscardChanges(
	const QString& canonicalPath,
	bool inPlaceIfPossible)
{
	Q_UNUSED(inPlaceIfPossible);
	ProjectOpenRequest req;
	req.sourceKind = ProjectSourceKind::DiscardReload;
	req.canonicalProjectPath = canonicalPath;
	req.requestedPath = canonicalPath;
	req.addToRecent = false;
	req.allowRecovery = false;
	return openProject(req);
}

quint64 ProjectSessionController::requestSwitchToDiskVersion(const QString& canonicalPath,
	bool saveUnsavedAsRemix)
{
	flushPendingEditsSync();
	if (m_workingState && m_workingState->isOpen())
	{
		m_workingState->flush();
	}
	QString resolvedPath = canonicalPath;
	if (resolvedPath.isEmpty())
	{
		resolvedPath = m_metadata.canonicalProjectPath;
	}
	if (resolvedPath.isEmpty() && m_workingState)
	{
		resolvedPath = m_workingState->canonicalProjectPath();
	}
	ProjectOpenRequest req;
	req.sourceKind = ProjectSourceKind::SwitchToDisk;
	req.canonicalProjectPath = resolvedPath;
	req.requestedPath = resolvedPath;
	req.saveUnsavedAsRemix = saveUnsavedAsRemix;
	req.addToRecent = false;
	req.allowRecovery = false;
	return openProject(req);
}

void ProjectSessionController::updateCachedMetadata(const ProjectSessionMetadata& meta)
{
	m_metadata = meta;
	m_metadata.generationId = m_currentGeneration;
	emit metadataChanged(m_metadata);
}

void ProjectSessionController::updateCachedNetChanges(
	quint64 generationId,
	const NetChangeSummary& summary)
{
	if (generationId != m_currentGeneration)
	{
		return;
	}
	if (summary.baselineRevision != 0 && summary.baselineRevision != m_baselineRevision)
	{
		return;
	}
	if (summary.workingRevision < m_lastPublishedWorkingRevision)
	{
		return;
	}
	m_lastPublishedWorkingRevision = summary.workingRevision;
	m_cachedNetChanges = summary;
	m_metadata.differsFromSaved = summary.hasChanges();
	emit netChangesReady(generationId, summary);
}

void ProjectSessionController::notifyProjectEdited()
{
	if (m_suppressEditCapture || isBusy())
	{
		return;
	}
	if (!m_workingState || !m_workingState->isOpen())
	{
		return;
	}
	if (!m_cachedNetChanges.pending)
	{
		m_cachedNetChanges.pending = true;
		emit netChangesReady(m_currentGeneration, m_cachedNetChanges);
	}
	m_editCaptureTimer.start();
}

void ProjectSessionController::flushPendingEditsSync()
{
	const bool hadPendingTimer = m_editCaptureTimer.isActive();
	m_editCaptureTimer.stop();
	if (m_suppressEditCapture || isBusy() || !m_workingState || !m_workingState->isOpen())
	{
		return;
	}
	if (hadPendingTimer || m_liveSnapshotProvider)
	{
		captureAndEnqueueEdits(true);
		m_workingState->flush();
	}
}

void ProjectSessionController::captureAndEnqueueEdits(bool allowCachedPluginState)
{
	if (m_suppressEditCapture || isBusy())
	{
		return;
	}
	if (!m_workingState || !m_workingState->isOpen())
	{
		return;
	}
	if (!m_liveSnapshotProvider)
	{
		return;
	}

	const bool hasEntities = m_workingState->activeBranchHasEntities();
	const LiveSnapshotCapture capture = m_liveSnapshotProvider(allowCachedPluginState, hasEntities);
	if (!capture.hasChanges)
	{
		if (m_cachedNetChanges.pending)
		{
			m_cachedNetChanges.pending = false;
			emit netChangesReady(m_currentGeneration, m_cachedNetChanges);
		}
		return;
	}

	const quint64 workRev = ++m_workingRevision;
	if (capture.isIncremental)
	{
		m_workingState->enqueueEntityUpdates(
			capture.entityUpdates,
			capture.deletedEntityKeys,
			capture.opaqueSummary,
			m_baselineRevision,
			workRev);
	}
	else if (!capture.fullXml.isEmpty())
	{
		m_workingState->enqueueStateUpdate(
			capture.fullXml,
			{},
			capture.opaqueSummary,
			m_baselineRevision,
			workRev);
	}
}

void ProjectSessionController::publishCleanSummary(quint64 generationId)
{
	m_cachedNetChanges = NetChangeSummary{};
	m_cachedNetChanges.baselineRevision = m_baselineRevision;
	m_cachedNetChanges.workingRevision = 0;
	m_cachedNetChanges.differsFromSaved = false;
	m_cachedNetChanges.pending = false;
	m_lastPublishedWorkingRevision = 0;
	m_metadata.differsFromSaved = false;
	emit netChangesReady(generationId, m_cachedNetChanges);
	emit metadataChanged(m_metadata);
}

void ProjectSessionController::notifySaveSucceeded(const QString& savedPath,
	const QByteArray& savedXml,
	qint64 savedMtimeMs,
	const ProjectSessionMetadata& updatedMeta)
{
	m_editCaptureTimer.stop();
	const bool prevSuppress = m_suppressEditCapture;
	m_suppressEditCapture = true;

	const quint64 nextBaseRev = ++m_baselineRevision;
	m_workingRevision = 0;
	m_lastPublishedWorkingRevision = 0;

	bool storeOk = true;
	if (m_workingState && m_workingState->isOpen() && !savedXml.isEmpty())
	{
		m_workingState->setSessionGeneration(m_currentGeneration);
		m_workingState->setBaselineRevision(nextBaseRev);
		const QString diskFileSha = computeDiskBaselineSha256(savedPath);
		storeOk = m_workingState->resetToBaseline(
			savedXml, savedPath, savedMtimeMs, nextBaseRev, diskFileSha);
	}

	clearWorkingEntityDirty();
	m_metadata = updatedMeta;
	m_metadata.generationId = m_currentGeneration;
	if (!savedPath.isEmpty())
	{
		m_metadata.canonicalProjectPath = savedPath;
	}
	if (savedMtimeMs > 0)
	{
		m_metadata.lastSavedMtimeMs = savedMtimeMs;
	}

	if (storeOk)
	{
		publishCleanSummary(m_currentGeneration);
	}
	else
	{
		// Do not silently turn unsaved changes into a clean state on storage failure.
		emit metadataChanged(m_metadata);
	}
	m_suppressEditCapture = prevSuppress;
}

void ProjectSessionController::notifySaveFailed()
{
	// Preserve current m_cachedNetChanges and dirty state intact.
	emit netChangesReady(m_currentGeneration, m_cachedNetChanges);
}

void ProjectSessionController::notifyInPlaceDiscardSucceeded(const QByteArray& postDiscardLiveXml,
	const ProjectSessionMetadata& updatedMeta)
{
	m_editCaptureTimer.stop();
	const bool prevSuppress = m_suppressEditCapture;
	m_suppressEditCapture = true;

	const quint64 nextBaseRev = ++m_baselineRevision;
	m_workingRevision = 0;
	m_lastPublishedWorkingRevision = 0;

	bool storeOk = true;
	if (m_workingState && m_workingState->isOpen() && !postDiscardLiveXml.isEmpty())
	{
		m_workingState->setSessionGeneration(m_currentGeneration);
		m_workingState->setBaselineRevision(nextBaseRev);
		const QString diskFileSha = computeDiskBaselineSha256(updatedMeta.canonicalProjectPath);
		storeOk = m_workingState->resetToBaseline(
			postDiscardLiveXml,
			updatedMeta.canonicalProjectPath,
			updatedMeta.lastSavedMtimeMs,
			nextBaseRev,
			diskFileSha);
		if (storeOk)
		{
			m_workingState->flush();
		}
	}

	clearWorkingEntityDirty();
	m_metadata = updatedMeta;
	m_metadata.generationId = m_currentGeneration;
	if (storeOk)
	{
		publishCleanSummary(m_currentGeneration);
	}
	else
	{
		emit metadataChanged(m_metadata);
	}
	m_suppressEditCapture = prevSuppress;
}

void ProjectSessionController::invalidateHistoryCache()
{
	if (m_historyRefreshCallback)
	{
		m_historyRefreshCallback(m_metadata);
	}
}

void ProjectSessionController::shutdownAsyncOrWait(bool waitForFlush)
{
	m_editCaptureTimer.stop();
	m_loadSuppressionActive = false;
	m_suppressEditCapture = true;
	if (m_activeCancelFlag)
	{
		m_activeCancelFlag->store(true, std::memory_order_release);
	}
	if (m_netChangesConnection)
	{
		QObject::disconnect(m_netChangesConnection);
	}
	if (m_workingState)
	{
		if (waitForFlush)
		{
			m_workingState->flush();
			m_workingState->close();
			m_workingState.reset();
		}
		else
		{
			disposeWorkingStateAsync(std::move(m_workingState));
		}
	}
	joinAllBackgroundThreads();
}

PreparedProject ProjectSessionController::prepareProjectSync(
	const ProjectOpenRequest& request,
	ProjectWorkingState* targetWorkingState,
	ProjectHistoryService* targetHistoryService,
	const ProjectLoadCallbacks& callbacks,
	QString* errorOut,
	std::atomic<bool>* cancelFlag)
{
	QElapsedTimer totalTimer;
	totalTimer.start();

	PreparedProject prepared;
	prepared.generationId = request.generationId;
	prepared.sourceKind = request.sourceKind;
	prepared.telemetry.generationId = request.generationId;
	prepared.telemetry.prepareThreadId = currentThreadIdValue();
	prepared.metadata.generationId = request.generationId;

	auto fail = [&](const QString& message) {
		if (errorOut)
		{
			*errorOut = message;
		}
		prepared.telemetry.prepareMs = totalTimer.elapsed();
		return prepared;
	};

	auto openStore = [&](const QString& storePath, const QString& canonicalPath) -> bool {
		if (!targetWorkingState)
		{
			return true;
		}
		if (targetWorkingState->isOpen())
		{
			if (normalizeFilePath(targetWorkingState->storeFilePath()) == normalizeFilePath(storePath))
			{
				return true;
			}
			// Never repoint an already-open live working state during prepare.
			prepared.warnings.append(QObject::tr(
				"Working state is already open for a different project."));
			return false;
		}

		QElapsedTimer storeTimer;
		storeTimer.start();
		QString storeError;
		const bool opened = targetWorkingState->open(
			storePath,
			canonicalPath,
			&storeError,
			request.forceTakeLock);
		prepared.telemetry.storeAcquireMs += storeTimer.elapsed();
		if (opened)
		{
			++prepared.telemetry.storeOpens;
		}
		else if (!storeError.isEmpty())
		{
			prepared.warnings.append(storeError);
		}
		return opened;
	};

	if (checkCancelled(cancelFlag, callbacks))
	{
		prepared.telemetry.prepareMs = totalTimer.elapsed();
		return prepared;
	}

	ProjectSourceKind effectiveKind = request.sourceKind;
	QString effectivePath = request.requestedPath;
	QString effectiveCanonicalPath = request.canonicalProjectPath;

	if (effectiveKind == ProjectSourceKind::Package)
	{
		if (callbacks.onPhase)
		{
			callbacks.onPhase(QObject::tr("Unpacking portable project package..."));
		}
		const QFileInfo pkgInfo(request.requestedPath);
		const QString destDir = !request.canonicalProjectPath.isEmpty()
			? request.canonicalProjectPath
			: QDir(pkgInfo.absolutePath()).absoluteFilePath(pkgInfo.completeBaseName());

		const PackageImportResult importRes = ProjectPackageService::importPackage(
			request.requestedPath, destDir);
		if (!importRes.success)
		{
			return fail(importRes.userErrorMessage.isEmpty()
				? QObject::tr("Could not unpack project package.")
				: importRes.userErrorMessage);
		}
		prepared.warnings.append(importRes.warnings);
		prepared.isPackage = true;
		effectivePath = importRes.extractedProjectFilePath;
		effectiveCanonicalPath = importRes.extractedProjectFilePath;
		effectiveKind = ProjectSourceKind::CanonicalFile;
	}

	if (checkCancelled(cancelFlag, callbacks))
	{
		prepared.telemetry.prepareMs = totalTimer.elapsed();
		return prepared;
	}

	switch (effectiveKind)
	{
	case ProjectSourceKind::Package:
		// Already unpacked into effectivePath and transitioned to CanonicalFile above.
		break;
	case ProjectSourceKind::New:
	{
		prepared.canonicalProjectPath.clear();
		prepared.assetResolutionBase.clear();
		prepared.addToRecent = false;
		prepared.isDirty = false;
		prepared.storePath = ProjectWorkingState::createEphemeralStorePath();
		openStore(prepared.storePath, {});
		prepared.metadata.storePath = prepared.storePath;
		break;
	}
	case ProjectSourceKind::ForeignImport:
	{
		if (callbacks.onPhase)
		{
			callbacks.onPhase(QObject::tr("Preparing imported project..."));
		}
		if (request.directPayloadXml.isEmpty())
		{
			return fail(QObject::tr("Imported project contains no data."));
		}
		prepared.payloadXml = request.directPayloadXml;
		prepared.baselineXml = request.directPayloadXml;
		prepared.baselineSha256 = computeCanonicalSha256(request.directPayloadXml);
		prepared.payloadSha256 = prepared.baselineSha256;
		prepared.canonicalProjectPath.clear();
		prepared.assetResolutionBase = request.assetResolutionBase;
		prepared.addToRecent = false;
		prepared.isDirty = false;
		prepared.storePath = ProjectWorkingState::createEphemeralStorePath();
		if (openStore(prepared.storePath, {}) && targetWorkingState)
		{
			targetWorkingState->applyAtomicBaselineAndState(
				request.directPayloadXml,
				{},
				0,
				request.directPayloadXml,
				prepared.baselineSha256,
				prepared.payloadSha256);
		}
		prepared.metadata.storePath = prepared.storePath;
		break;
	}
	case ProjectSourceKind::Template:
	{
		if (callbacks.onPhase)
		{
			callbacks.onPhase(QObject::tr("Reading template..."));
		}
		QString readError;
		const QByteArray templateXml = readAndDecodeProjectFile(
			effectivePath, prepared.telemetry, &readError);
		if (templateXml.isEmpty())
		{
			return fail(readError.isEmpty()
				? QObject::tr("Template file is empty.")
				: readError);
		}
		prepared.payloadXml = templateXml;
		prepared.baselineXml = templateXml;
		prepared.baselineSha256 = computeCanonicalSha256(templateXml);
		prepared.payloadSha256 = prepared.baselineSha256;
		prepared.canonicalProjectPath.clear();
		prepared.assetResolutionBase = QFileInfo(effectivePath).absolutePath();
		prepared.addToRecent = false;
		prepared.isDirty = false;
		prepared.storePath = ProjectWorkingState::createEphemeralStorePath();
		if (openStore(prepared.storePath, {}) && targetWorkingState)
		{
			targetWorkingState->applyAtomicBaselineAndState(
				templateXml, {}, 0, templateXml, prepared.baselineSha256, prepared.payloadSha256);
		}
		prepared.metadata.storePath = prepared.storePath;
		break;
	}
	case ProjectSourceKind::CanonicalFile:
	case ProjectSourceKind::WorkingState:
	{
		if (callbacks.onPhase)
		{
			callbacks.onPhase(QObject::tr("Reading project file..."));
		}
		const QString canonicalPath = effectiveCanonicalPath.isEmpty()
			? effectivePath
			: effectiveCanonicalPath;
		const QFileInfo fileInfo(canonicalPath);
		QString readError;
		const QByteArray diskXml = readAndDecodeProjectFile(
			canonicalPath, prepared.telemetry, &readError);
		if (diskXml.isEmpty())
		{
			return fail(readError.isEmpty()
				? QObject::tr("Project file is empty.")
				: readError);
		}
		if (checkCancelled(cancelFlag, callbacks))
		{
			prepared.telemetry.prepareMs = totalTimer.elapsed();
			return prepared;
		}

		const QString baselineSha = computeCanonicalSha256(diskXml);
		const qint64 baselineMtimeMs = fileInfo.lastModified().toMSecsSinceEpoch();
		const QString storePath = ProjectWorkingState::storePathForProject(canonicalPath);

		// Lightweight metadata lookup first (zero XML reassembly).
		const LightweightWorkingMetadata lightMeta =
			ProjectWorkingState::readLightweightMetadata(storePath);

		const bool storeOpened = openStore(storePath, canonicalPath);

		prepared.canonicalProjectPath = canonicalPath;
		prepared.assetResolutionBase = request.assetResolutionBase.isEmpty()
			? fileInfo.absolutePath()
			: request.assetResolutionBase;
		prepared.storePath = storePath;
		prepared.baselineXml = diskXml;
		prepared.baselineSha256 = baselineSha;
		prepared.baselineMtimeMs = baselineMtimeMs;
		prepared.addToRecent = request.addToRecent;

		bool usedWorkingState = false;
		bool usedCleanActiveRemixSnapshot = false;
		const bool diskModifiedExternally =
			lightMeta.exists
			&& !lightMeta.savedBaselineSha256.isEmpty()
			&& lightMeta.savedBaselineSha256 != baselineSha;
		if (storeOpened && targetWorkingState
			&& lightMeta.exists && lightMeta.dirtySinceSave)
		{
			// Check whether opening/migrating the store safely repaired a legacy false-dirty DB.
			const bool stillDirtyAfterMigration = targetWorkingState->status().differsFromSaved;
			if (request.allowRecovery && stillDirtyAfterMigration)
			{
				if (callbacks.onPhase)
				{
					callbacks.onPhase(QObject::tr("Loading saved working changes..."));
				}
				const auto snap = targetWorkingState->readBranchSnapshot();
				++prepared.telemetry.snapshotReassemblies;
				if (snap && !snap->stateXml.isEmpty())
				{
					prepared.payloadXml = snap->stateXml;
					prepared.payloadSha256 = snap->canonicalSha256.isEmpty()
						? computeCanonicalSha256(snap->stateXml)
						: snap->canonicalSha256;
					prepared.isDirty = true;
					prepared.sourceKind = ProjectSourceKind::WorkingState;
					usedWorkingState = true;
				}
			}
		}
		else if (!usedWorkingState && request.allowRecovery && storeOpened && targetWorkingState
			&& lightMeta.exists && !lightMeta.dirtySinceSave
			&& !lightMeta.activeBranch.isEmpty()
			&& lightMeta.activeBranch.compare(QStringLiteral("main"), Qt::CaseInsensitive) != 0)
		{
			// A clean remix can legitimately differ from the canonical disk file
			// (disk still holds Main). Restore the active remix snapshot on reopen
			// instead of replacing it with the disk project.
			const auto snap = targetWorkingState->readBranchSnapshot(lightMeta.activeBranch);
			++prepared.telemetry.snapshotReassemblies;
			if (snap && !snap->stateXml.isEmpty())
			{
				const QString snapSha = snap->canonicalSha256.isEmpty()
					? computeCanonicalSha256(snap->stateXml)
					: snap->canonicalSha256;
				if (snapSha != baselineSha)
				{
					prepared.payloadXml = snap->stateXml;
					prepared.payloadSha256 = snapSha;
					prepared.isDirty = false;
					usedWorkingState = true;
					usedCleanActiveRemixSnapshot = true;
				}
			}
		}

		if (usedWorkingState && diskModifiedExternally)
		{
			prepared.baselineSha256 = lightMeta.savedBaselineSha256;
			prepared.baselineMtimeMs = lightMeta.savedBaselineMtimeMs;
			prepared.warnings.append(usedCleanActiveRemixSnapshot
				? QObject::tr("The project file was modified outside MXM. The active remix was kept; use Switch to Disk to load the disk version.")
				: QObject::tr("The project file was modified outside MXM. Your unsaved working changes were kept; use Switch to Disk to load the disk version."));
		}

		if (!usedWorkingState)
		{
			prepared.payloadXml = diskXml;
			prepared.payloadSha256 = baselineSha;
			prepared.isDirty = false;
			// Note: clean-open semantic baseline reconciliation happens in applyPreparedProject()
			// using the exact post-apply live Song snapshot so legacy migrations/defaults never
			// produce false diffs. Here we only avoid redundant writes if already clean & matching.
		}

		prepared.metadata.canonicalProjectPath = canonicalPath;
		prepared.metadata.storePath = storePath;
		prepared.metadata.differsFromSaved = prepared.isDirty;
		prepared.metadata.lastSavedMtimeMs = baselineMtimeMs;
		prepared.metadata.lastWorkingUpdateMs = lightMeta.updatedAtMs;
		prepared.metadata.activeRemix = lightMeta.activeBranch;

		if (callbacks.onPhase)
		{
			callbacks.onPhase(QObject::tr("Opening project history..."));
		}
		populateMetadataFromHistory(
			prepared.metadata,
			targetHistoryService,
			canonicalPath,
			diskXml,
			targetWorkingState,
			true,
			prepared.warnings,
			prepared.telemetry);
		break;
	}
	case ProjectSourceKind::Recovery:
	{
		if (callbacks.onPhase)
		{
			callbacks.onPhase(QObject::tr("Reading recovered project state..."));
		}
		const QString storePath = effectivePath;
		const QString canonicalPath = effectiveCanonicalPath;
		if (!openStore(storePath, canonicalPath) || !targetWorkingState)
		{
			const QString detail = prepared.warnings.isEmpty()
				? QString()
				: QStringLiteral("\n\n%1").arg(prepared.warnings.last());
			return fail(QObject::tr("Could not open recovery store.%1").arg(detail));
		}

		const auto snap = targetWorkingState->readBranchSnapshot(request.targetRemix);
		++prepared.telemetry.snapshotReassemblies;
		if (!snap || snap->stateXml.isEmpty())
		{
			return fail(QObject::tr("Recovery state contains no project data."));
		}

		prepared.payloadXml = snap->stateXml;
		prepared.payloadSha256 = snap->canonicalSha256.isEmpty()
			? computeCanonicalSha256(snap->stateXml)
			: snap->canonicalSha256;
		prepared.canonicalProjectPath = canonicalPath;
		prepared.storePath = storePath;
		prepared.isDirty = true;
		prepared.addToRecent = request.addToRecent && !canonicalPath.isEmpty();

		if (!canonicalPath.isEmpty())
		{
			const QFileInfo fileInfo(canonicalPath);
			prepared.assetResolutionBase = request.assetResolutionBase.isEmpty()
				? fileInfo.absolutePath()
				: request.assetResolutionBase;
			if (fileInfo.exists())
			{
				QString readError;
				prepared.baselineXml = readAndDecodeProjectFile(
					canonicalPath, prepared.telemetry, &readError);
				prepared.baselineSha256 = computeCanonicalSha256(prepared.baselineXml);
				prepared.baselineMtimeMs = fileInfo.lastModified().toMSecsSinceEpoch();
			}
		}

		prepared.metadata.canonicalProjectPath = canonicalPath;
		prepared.metadata.storePath = storePath;
		prepared.metadata.differsFromSaved = true;
		prepared.metadata.activeRemix = snap->branchName;
		prepared.metadata.lastSavedMtimeMs = prepared.baselineMtimeMs;
		prepared.metadata.lastWorkingUpdateMs = snap->updatedAtMs;

		populateMetadataFromHistory(
			prepared.metadata,
			targetHistoryService,
			canonicalPath,
			prepared.baselineXml,
			targetWorkingState,
			false,
			prepared.warnings,
			prepared.telemetry);
		break;
	}
	case ProjectSourceKind::RemixSwitch:
	{
		if (callbacks.onPhase)
		{
			callbacks.onPhase(QObject::tr("Switching remix..."));
		}
		const QString canonicalPath = effectiveCanonicalPath;
		if (!targetWorkingState || !targetWorkingState->isOpen())
		{
			return fail(QObject::tr("Working state is not available for switching remixes."));
		}
		if (!targetHistoryService)
		{
			return fail(QObject::tr("Project history is not available for switching remixes."));
		}
		if (!targetHistoryService->isInitialized())
		{
			QString historyError;
			if (!targetHistoryService->openHistory(canonicalPath, &historyError))
			{
				return fail(historyError.isEmpty()
					? QObject::tr("Project history could not be opened for this project.")
					: historyError);
			}
		}
		if (checkCancelled(cancelFlag, callbacks))
		{
			prepared.telemetry.prepareMs = totalTimer.elapsed();
			return prepared;
		}

		// Read-only preview: no working-state branch switch and no history HEAD
		// update until the Song model has been applied successfully.
		const HistoryOperationResult preview =
			targetHistoryService->previewVariationSwitch(request.targetRemix, *targetWorkingState);
		if (!preview.success)
		{
			return fail(preview.userErrorMessage.isEmpty()
				? QObject::tr("Could not switch to the selected remix.")
				: preview.userErrorMessage);
		}
		if (preview.restoredProjectXml.isEmpty())
		{
			return fail(QObject::tr("No project data is available for the selected remix."));
		}

		prepared.canonicalProjectPath = canonicalPath;
		prepared.assetResolutionBase = !request.assetResolutionBase.isEmpty()
			? request.assetResolutionBase
			: (canonicalPath.isEmpty() ? QString() : QFileInfo(canonicalPath).absolutePath());
		prepared.storePath = targetWorkingState->storeFilePath();
		prepared.payloadXml = preview.restoredProjectXml;
		prepared.payloadSha256 = computeCanonicalSha256(preview.restoredProjectXml);
		prepared.addToRecent = false;
		prepared.isDirty = preview.restoredDirtySinceSave;
		prepared.userMessage = preview.userMessage;
		prepared.historyCommit.kind = PendingHistoryCommit::Kind::SwitchVariation;
		prepared.historyCommit.targetVariationName = preview.internalBranchName.isEmpty()
			? request.targetRemix
			: preview.internalBranchName;
		prepared.historyCommit.internalBranchName = preview.internalBranchName;
		prepared.historyCommit.projectDir =
			resolveHistoryProjectDir(canonicalPath, request.assetResolutionBase);

		prepared.metadata.canonicalProjectPath = canonicalPath;
		prepared.metadata.storePath = prepared.storePath;
		populateMetadataFromHistory(
			prepared.metadata,
			targetHistoryService,
			canonicalPath,
			{},
			targetWorkingState,
			false,
			prepared.warnings,
			prepared.telemetry);
		prepared.metadata.activeRemix = preview.variationName.isEmpty()
			? request.targetRemix
			: preview.variationName;
		prepared.metadata.currentVersionNumber =
			targetHistoryService->currentVersionNumber(preview.internalBranchName);
		prepared.metadata.differsFromSaved = prepared.isDirty;
		break;
	}
	case ProjectSourceKind::VersionRestore:
	{
		if (callbacks.onPhase)
		{
			callbacks.onPhase(QObject::tr("Preparing restored version..."));
		}
		const QString canonicalPath = effectiveCanonicalPath;
		const bool restoreFromHistory = !request.historyVersionId.trimmed().isEmpty();
		if (!restoreFromHistory && request.directPayloadXml.isEmpty())
		{
			return fail(QObject::tr("Restored version contains no project data."));
		}

		prepared.canonicalProjectPath = canonicalPath;
		prepared.assetResolutionBase = !request.assetResolutionBase.isEmpty()
			? request.assetResolutionBase
			: (canonicalPath.isEmpty() ? QString() : QFileInfo(canonicalPath).absolutePath());
		prepared.addToRecent = false;
		prepared.isDirty = true;
		if (targetWorkingState && targetWorkingState->isOpen())
		{
			prepared.storePath = targetWorkingState->storeFilePath();
		}

		if (restoreFromHistory)
		{
			if (!targetHistoryService)
			{
				return fail(QObject::tr("Project history is not available for restoring a version."));
			}
			if (!targetHistoryService->isInitialized())
			{
				QString historyError;
				if (!targetHistoryService->openHistory(canonicalPath, &historyError))
				{
					return fail(historyError.isEmpty()
						? QObject::tr("Project history could not be opened for this project.")
						: historyError);
				}
			}
			if (checkCancelled(cancelFlag, callbacks))
			{
				prepared.telemetry.prepareMs = totalTimer.elapsed();
				return prepared;
			}
			const QString projectDir =
				resolveHistoryProjectDir(canonicalPath, request.assetResolutionBase);
			const HistoryOperationResult preview =
				targetHistoryService->previewVersionRestore(request.historyVersionId, projectDir);
			if (!preview.success)
			{
				return fail(preview.userErrorMessage.isEmpty()
					? QObject::tr("Could not restore the selected version.")
					: preview.userErrorMessage);
			}
			if (preview.restoredProjectXml.isEmpty())
			{
				return fail(QObject::tr("Restored version contains no project data."));
			}
			prepared.payloadXml = preview.restoredProjectXml;
			prepared.payloadSha256 = computeCanonicalSha256(preview.restoredProjectXml);
			prepared.missingAssets = preview.missingAssets;
			prepared.userMessage = preview.userMessage;
			prepared.historyCommit.kind = PendingHistoryCommit::Kind::RestoreVersion;
			prepared.historyCommit.versionId = request.historyVersionId.trimmed();
			prepared.historyCommit.projectDir = projectDir;
			prepared.historyCommit.saveSafetyCheckpoint = request.saveHistorySafetyCheckpoint;
		}
		else
		{
			prepared.payloadXml = request.directPayloadXml;
			prepared.payloadSha256 = computeCanonicalSha256(request.directPayloadXml);
		}

		prepared.metadata.canonicalProjectPath = canonicalPath;
		prepared.metadata.storePath = prepared.storePath;
		prepared.metadata.differsFromSaved = true;
		populateMetadataFromHistory(
			prepared.metadata,
			targetHistoryService,
			canonicalPath,
			{},
			targetWorkingState,
			false,
			prepared.warnings,
			prepared.telemetry);
		break;
	}
	case ProjectSourceKind::SwitchToDisk:
	{
		if (callbacks.onPhase)
		{
			callbacks.onPhase(QObject::tr("Loading disk version..."));
		}
		const QString canonicalPath = effectiveCanonicalPath.isEmpty()
			? effectivePath
			: effectiveCanonicalPath;
		const QFileInfo fileInfo(canonicalPath);
		QString readError;
		const QByteArray diskXml = readAndDecodeProjectFile(
			canonicalPath, prepared.telemetry, &readError);
		if (diskXml.isEmpty())
		{
			return fail(readError.isEmpty()
				? QObject::tr("The project file on disk is empty.")
				: readError);
		}
		if (checkCancelled(cancelFlag, callbacks))
		{
			prepared.telemetry.prepareMs = totalTimer.elapsed();
			return prepared;
		}

		const QString baselineSha = computeCanonicalSha256(diskXml);
		const qint64 baselineMtimeMs = fileInfo.lastModified().toMSecsSinceEpoch();
		const QString storePath = ProjectWorkingState::storePathForProject(canonicalPath);
		if (!openStore(storePath, canonicalPath) || !targetWorkingState || !targetWorkingState->isOpen())
		{
			return fail(QObject::tr("Working state is not available for switching to the disk version."));
		}

		prepared.canonicalProjectPath = canonicalPath;
		prepared.assetResolutionBase = request.assetResolutionBase.isEmpty()
			? fileInfo.absolutePath()
			: request.assetResolutionBase;
		prepared.storePath = storePath;
		prepared.baselineXml = diskXml;
		prepared.payloadXml = diskXml;
		prepared.baselineSha256 = baselineSha;
		prepared.payloadSha256 = baselineSha;
		prepared.baselineMtimeMs = baselineMtimeMs;
		prepared.isDirty = false;
		prepared.addToRecent = false;

		if (request.saveUnsavedAsRemix)
		{
			if (!targetHistoryService)
			{
				return fail(QObject::tr("Project history is not available for saving unsaved changes as a remix."));
			}
			if (!targetHistoryService->isInitialized())
			{
				QString historyError;
				if (!targetHistoryService->openHistory(canonicalPath, &historyError))
				{
					return fail(historyError.isEmpty()
						? QObject::tr("Project history could not be opened for this project.")
						: historyError);
				}
			}

			const QString baseName = request.newRemixName.trimmed().isEmpty()
				? QObject::tr("Unsaved Remix %1").arg(
					QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH-mm-ss")))
				: request.newRemixName.trimmed();
			QString candidate = baseName;
			HistoryOperationResult preview;
			for (int suffix = 2; suffix < 1000; ++suffix)
			{
				preview = targetHistoryService->previewCreateVariation(candidate, *targetWorkingState);
				if (preview.success)
				{
					break;
				}
				if (!preview.userErrorMessage.contains(QStringLiteral("already exists"), Qt::CaseInsensitive))
				{
					return fail(preview.userErrorMessage.isEmpty()
						? QObject::tr("Could not prepare the remix for unsaved changes.")
						: preview.userErrorMessage);
				}
				candidate = QStringLiteral("%1 (%2)").arg(baseName).arg(suffix);
			}
			if (!preview.success)
			{
				return fail(QObject::tr("Could not find an available name for the unsaved-changes remix."));
			}

			const QString oldBranch = targetHistoryService->currentInternalBranchName();
			if (oldBranch.isEmpty())
			{
				return fail(QObject::tr("Could not determine the active project remix."));
			}
			prepared.historyCommit.kind = PendingHistoryCommit::Kind::SaveUnsavedAsRemix;
			prepared.historyCommit.remixName = candidate;
			prepared.historyCommit.targetVariationName = oldBranch;
			prepared.historyCommit.projectDir =
				resolveHistoryProjectDir(canonicalPath, request.assetResolutionBase);
		}

		prepared.metadata.canonicalProjectPath = canonicalPath;
		prepared.metadata.storePath = storePath;
		prepared.metadata.differsFromSaved = false;
		prepared.metadata.lastSavedMtimeMs = baselineMtimeMs;
		prepared.metadata.activeRemix = targetWorkingState->activeBranch();
		populateMetadataFromHistory(
			prepared.metadata,
			targetHistoryService,
			canonicalPath,
			diskXml,
			targetWorkingState,
			false,
			prepared.warnings,
			prepared.telemetry);
		break;
	}
	case ProjectSourceKind::DiscardReload:
	{
		if (callbacks.onPhase)
		{
			callbacks.onPhase(QObject::tr("Reloading saved project..."));
		}
		const QString canonicalPath = effectiveCanonicalPath.isEmpty()
			? effectivePath
			: effectiveCanonicalPath;
		const QFileInfo fileInfo(canonicalPath);
		QString readError;
		const QByteArray diskXml = readAndDecodeProjectFile(
			canonicalPath, prepared.telemetry, &readError);
		if (diskXml.isEmpty())
		{
			return fail(readError.isEmpty()
				? QObject::tr("Saved project file is empty.")
				: readError);
		}

		const QString baselineSha = computeCanonicalSha256(diskXml);
		const qint64 baselineMtimeMs = fileInfo.lastModified().toMSecsSinceEpoch();
		const QString storePath = ProjectWorkingState::storePathForProject(canonicalPath);
		// Validate/open the store only; the destructive baseline reset runs in
		// finalize after Song apply succeeds so failed or cancelled reloads leave
		// the existing dirty working snapshot intact.
		openStore(storePath, canonicalPath);

		prepared.canonicalProjectPath = canonicalPath;
		prepared.assetResolutionBase = request.assetResolutionBase.isEmpty()
			? fileInfo.absolutePath()
			: request.assetResolutionBase;
		prepared.storePath = storePath;
		prepared.baselineXml = diskXml;
		prepared.payloadXml = diskXml;
		prepared.baselineSha256 = baselineSha;
		prepared.payloadSha256 = baselineSha;
		prepared.baselineMtimeMs = baselineMtimeMs;
		prepared.isDirty = false;
		prepared.addToRecent = false;

		prepared.metadata.canonicalProjectPath = canonicalPath;
		prepared.metadata.storePath = storePath;
		prepared.metadata.differsFromSaved = false;
		prepared.metadata.lastSavedMtimeMs = baselineMtimeMs;
		populateMetadataFromHistory(
			prepared.metadata,
			targetHistoryService,
			canonicalPath,
			diskXml,
			targetWorkingState,
			false,
			prepared.warnings,
			prepared.telemetry);
		break;
	}
	case ProjectSourceKind::CreateRemix:
	{
		if (callbacks.onPhase)
		{
			callbacks.onPhase(QObject::tr("Preparing new remix..."));
		}
		QString canonicalPath = effectiveCanonicalPath;
		if (canonicalPath.isEmpty() && targetWorkingState)
		{
			canonicalPath = targetWorkingState->canonicalProjectPath();
		}
		if (!targetWorkingState || !targetWorkingState->isOpen())
		{
			return fail(QObject::tr("Working state is not available for creating a remix."));
		}
		if (!targetHistoryService)
		{
			return fail(QObject::tr("Project history is not available for creating a remix."));
		}
		if (!targetHistoryService->isInitialized())
		{
			QString historyError;
			if (!targetHistoryService->openHistory(canonicalPath, &historyError))
			{
				return fail(historyError.isEmpty()
					? QObject::tr("Project history could not be opened for this project.")
					: historyError);
			}
		}
		if (checkCancelled(cancelFlag, callbacks))
		{
			prepared.telemetry.prepareMs = totalTimer.elapsed();
			return prepared;
		}
		const QString remixName = request.newRemixName.trimmed();
		const HistoryOperationResult preview =
			targetHistoryService->previewCreateVariation(remixName, *targetWorkingState);
		if (!preview.success)
		{
			return fail(preview.userErrorMessage.isEmpty()
				? QObject::tr("Could not create the new remix.")
				: preview.userErrorMessage);
		}
		if (preview.restoredProjectXml.isEmpty())
		{
			return fail(QObject::tr("No project data is available for the new remix."));
		}

		prepared.canonicalProjectPath = canonicalPath;
		prepared.assetResolutionBase = !request.assetResolutionBase.isEmpty()
			? request.assetResolutionBase
			: (canonicalPath.isEmpty() ? QString() : QFileInfo(canonicalPath).absolutePath());
		prepared.storePath = targetWorkingState->storeFilePath();
		prepared.payloadXml = preview.restoredProjectXml;
		prepared.payloadSha256 = computeCanonicalSha256(preview.restoredProjectXml);
		prepared.addToRecent = false;
		prepared.isDirty = false;
		prepared.userMessage = preview.userMessage;
		prepared.historyCommit.kind = PendingHistoryCommit::Kind::CreateVariation;
		prepared.historyCommit.remixName = remixName;
		prepared.historyCommit.internalBranchName = preview.internalBranchName;
		prepared.historyCommit.projectDir =
			resolveHistoryProjectDir(canonicalPath, request.assetResolutionBase);

		prepared.metadata.canonicalProjectPath = canonicalPath;
		prepared.metadata.storePath = prepared.storePath;
		populateMetadataFromHistory(
			prepared.metadata,
			targetHistoryService,
			canonicalPath,
			{},
			targetWorkingState,
			false,
			prepared.warnings,
			prepared.telemetry);
		prepared.metadata.activeRemix = preview.variationName;
		prepared.metadata.currentVersionNumber = 1;
		prepared.metadata.differsFromSaved = false;
		break;
	}
	case ProjectSourceKind::CreateRemixFromVersion:
	{
		if (callbacks.onPhase)
		{
			callbacks.onPhase(QObject::tr("Preparing new remix from save..."));
		}
		QString canonicalPath = effectiveCanonicalPath;
		if (canonicalPath.isEmpty() && targetWorkingState)
		{
			canonicalPath = targetWorkingState->canonicalProjectPath();
		}
		if (!targetWorkingState || !targetWorkingState->isOpen())
		{
			return fail(QObject::tr("Working state is not available for creating a remix."));
		}
		if (!targetHistoryService)
		{
			return fail(QObject::tr("Project history is not available for creating a remix."));
		}
		if (!targetHistoryService->isInitialized())
		{
			QString historyError;
			if (!targetHistoryService->openHistory(canonicalPath, &historyError))
			{
				return fail(historyError.isEmpty()
					? QObject::tr("Project history could not be opened for this project.")
					: historyError);
			}
		}
		if (checkCancelled(cancelFlag, callbacks))
		{
			prepared.telemetry.prepareMs = totalTimer.elapsed();
			return prepared;
		}
		const QString remixName = request.newRemixName.trimmed();
		const HistoryOperationResult preview =
			targetHistoryService->previewCreateRemixFromVersion(
				request.historyVersionId, remixName);
		if (!preview.success)
		{
			return fail(preview.userErrorMessage.isEmpty()
				? QObject::tr("Could not create the new remix.")
				: preview.userErrorMessage);
		}
		if (preview.restoredProjectXml.isEmpty())
		{
			return fail(QObject::tr("No project data is available for the new remix."));
		}

		prepared.canonicalProjectPath = canonicalPath;
		prepared.assetResolutionBase = !request.assetResolutionBase.isEmpty()
			? request.assetResolutionBase
			: (canonicalPath.isEmpty() ? QString() : QFileInfo(canonicalPath).absolutePath());
		prepared.storePath = targetWorkingState->storeFilePath();
		prepared.payloadXml = preview.restoredProjectXml;
		prepared.payloadSha256 = computeCanonicalSha256(preview.restoredProjectXml);
		prepared.addToRecent = false;
		prepared.isDirty = false;
		prepared.userMessage = preview.userMessage;
		prepared.historyCommit.kind = PendingHistoryCommit::Kind::CreateRemixFromVersion;
		prepared.historyCommit.versionId = request.historyVersionId.trimmed();
		prepared.historyCommit.remixName = remixName;
		prepared.historyCommit.internalBranchName = preview.internalBranchName;
		prepared.historyCommit.projectDir =
			resolveHistoryProjectDir(canonicalPath, request.assetResolutionBase);

		prepared.metadata.canonicalProjectPath = canonicalPath;
		prepared.metadata.storePath = prepared.storePath;
		populateMetadataFromHistory(
			prepared.metadata,
			targetHistoryService,
			canonicalPath,
			{},
			targetWorkingState,
			false,
			prepared.warnings,
			prepared.telemetry);
		prepared.metadata.activeRemix = preview.variationName;
		prepared.metadata.currentVersionNumber = 1;
		prepared.metadata.differsFromSaved = false;
		break;
	}
	}

	prepared.telemetry.prepareMs = totalTimer.elapsed();
	return prepared;
}

void ProjectSessionController::applyPreparedProject(
	const PreparedProject& prepared,
	const std::shared_ptr<ProjectWorkingState>& nextWorkingState,
	const std::shared_ptr<ProjectHistoryService>& nextHistoryService,
	const QString& prepareError,
	const std::shared_ptr<std::atomic<bool>>& cancelFlag)
{
	const quint64 gen = prepared.generationId;
	if (gen != m_currentGeneration)
	{
		if (nextWorkingState && nextWorkingState != m_workingState)
		{
			disposeWorkingStateAsync(nextWorkingState);
		}
		restoreEditCaptureAfterLoad(gen, true);
		return;
	}

	ProjectTransitionResult transitionResult;
	transitionResult.generationId = gen;
	transitionResult.sourceKind = prepared.sourceKind;
	transitionResult.canonicalProjectPath = prepared.canonicalProjectPath;
	transitionResult.userMessage = prepared.userMessage;
	transitionResult.missingAssets = prepared.missingAssets;
	transitionResult.warnings = prepared.warnings;
	transitionResult.metadata = prepared.metadata;
	transitionResult.telemetry = prepared.telemetry;

	const auto clearSuccessFields = [&transitionResult]() {
		transitionResult.userMessage.clear();
		transitionResult.missingAssets.clear();
	};

	if (cancelFlag && cancelFlag->load(std::memory_order_acquire))
	{
		if (nextWorkingState && nextWorkingState != m_workingState)
		{
			disposeWorkingStateAsync(nextWorkingState);
		}
		clearSuccessFields();
		transitionResult.outcome = ProjectLifecycleState::Cancelled;
		transitionResult.errorMessage = tr("Project loading was cancelled.");
		transitionResult.telemetry.totalMs = transitionResult.telemetry.prepareMs;
		m_lastTelemetry = transitionResult.telemetry;
		setState(ProjectLifecycleState::Cancelled, gen);
		restoreEditCaptureAfterLoad(gen, true);
		logLifecycleTelemetry(transitionResult);
		emit projectCancelled(transitionResult);
		return;
	}

	if (!prepareError.isEmpty())
	{
		if (nextWorkingState && nextWorkingState != m_workingState)
		{
			disposeWorkingStateAsync(nextWorkingState);
		}
		clearSuccessFields();
		transitionResult.outcome = ProjectLifecycleState::Failed;
		transitionResult.errorMessage = prepareError;
		transitionResult.telemetry.totalMs = transitionResult.telemetry.prepareMs;
		m_lastTelemetry = transitionResult.telemetry;
		setState(ProjectLifecycleState::Failed, gen);
		restoreEditCaptureAfterLoad(gen, true);
		logLifecycleTelemetry(transitionResult);
		emit projectFailed(transitionResult);
		return;
	}

	Song* song = Engine::getSong();
	if (!song)
	{
		if (nextWorkingState && nextWorkingState != m_workingState)
		{
			disposeWorkingStateAsync(nextWorkingState);
		}
		clearSuccessFields();
		transitionResult.outcome = ProjectLifecycleState::Failed;
		transitionResult.errorMessage = tr("Audio engine song model is not available.");
		transitionResult.telemetry.totalMs = transitionResult.telemetry.prepareMs;
		m_lastTelemetry = transitionResult.telemetry;
		setState(ProjectLifecycleState::Failed, gen);
		restoreEditCaptureAfterLoad(gen, true);
		logLifecycleTelemetry(transitionResult);
		emit projectFailed(transitionResult);
		return;
	}

	// Snapshot the currently applied model for the same-store history operations
	// whose working-state/HEAD transition is committed only after Song apply.
	QByteArray rollbackSongXml;
	QString rollbackCanonicalPath;
	QString rollbackAssetBase;
	bool rollbackIsDirty = false;
	if (prepared.historyCommit.kind != PendingHistoryCommit::Kind::None)
	{
		rollbackSongXml = song->saveProjectToByteArray(true);
		rollbackCanonicalPath = m_metadata.canonicalProjectPath;
		if (rollbackCanonicalPath.isEmpty() && m_workingState)
		{
			rollbackCanonicalPath = m_workingState->canonicalProjectPath();
		}
		rollbackAssetBase = rollbackCanonicalPath.isEmpty()
			? QString()
			: QFileInfo(rollbackCanonicalPath).absolutePath();
		rollbackIsDirty = m_metadata.differsFromSaved || m_cachedNetChanges.hasChanges();
	}

	// Phase 2: Applying (cancellable)
	setState(ProjectLifecycleState::Applying, gen);
	emit progressChanged(
		gen,
		ProjectLifecycleState::Applying,
		0,
		-1,
		tr("Applying project..."),
		true);

	ProjectLoadCallbacks applyCallbacks;
	applyCallbacks.onPhase = [this, gen](const QString& label) {
		if (gen != m_currentGeneration)
		{
			return;
		}
		emit progressChanged(
			gen,
			ProjectLifecycleState::Applying,
			-1,
			-1,
			label,
			canCancel());
	};
	applyCallbacks.onProgress = [this, gen](int current, int total, const QString& label) {
		if (gen != m_currentGeneration)
		{
			return;
		}
		emit progressChanged(
			gen,
			ProjectLifecycleState::Applying,
			current,
			total,
			label,
			canCancel());
	};
	applyCallbacks.isCancelled = [this, gen, cancelFlag]() {
		return gen != m_currentGeneration
			|| (cancelFlag && cancelFlag->load(std::memory_order_acquire));
	};

	QElapsedTimer applyTimer;
	applyTimer.start();

	ProjectApplyResult applyRes;
	if (prepared.sourceKind == ProjectSourceKind::New)
	{
		applyRes = song->applyEmptyProject(applyCallbacks);
	}
	else
	{
		applyRes = song->applyProjectPayload(
			prepared.payloadXml,
			prepared.canonicalProjectPath,
			prepared.assetResolutionBase,
			prepared.isDirty,
			applyCallbacks);
	}

	transitionResult.telemetry.applyModelMs = applyTimer.elapsed();
	transitionResult.telemetry.modelApplications = 1;
	transitionResult.telemetry.applyThreadId = currentThreadIdValue();
	transitionResult.warnings.append(applyRes.warnings);

	if (applyRes.cancelled)
	{
		if (nextWorkingState && nextWorkingState != m_workingState)
		{
			disposeWorkingStateAsync(nextWorkingState);
		}
		clearSuccessFields();
		transitionResult.outcome = ProjectLifecycleState::Cancelled;
		transitionResult.errorMessage = applyRes.errorMessage.isEmpty()
			? tr("Project loading was cancelled.")
			: applyRes.errorMessage;
		transitionResult.telemetry.totalMs =
			transitionResult.telemetry.prepareMs + transitionResult.telemetry.applyModelMs;
		m_lastTelemetry = transitionResult.telemetry;
		setState(ProjectLifecycleState::Cancelled, gen);
		restoreEditCaptureAfterLoad(gen, true);
		logLifecycleTelemetry(transitionResult);
		emit projectCancelled(transitionResult);
		return;
	}

	if (!applyRes.success)
	{
		if (nextWorkingState && nextWorkingState != m_workingState)
		{
			disposeWorkingStateAsync(nextWorkingState);
		}
		clearSuccessFields();
		transitionResult.outcome = ProjectLifecycleState::Failed;
		transitionResult.errorMessage = applyRes.errorMessage.isEmpty()
			? tr("Project could not be loaded.")
			: applyRes.errorMessage;
		transitionResult.telemetry.totalMs =
			transitionResult.telemetry.prepareMs + transitionResult.telemetry.applyModelMs;
		m_lastTelemetry = transitionResult.telemetry;
		setState(ProjectLifecycleState::Failed, gen);
		restoreEditCaptureAfterLoad(gen, true);
		logLifecycleTelemetry(transitionResult);
		emit projectFailed(transitionResult);
		return;
	}

	// Phase 3: Finalizing (noninterruptible commit phase)
	setState(ProjectLifecycleState::Finalizing, gen);
	emit progressChanged(
		gen,
		ProjectLifecycleState::Finalizing,
		-1,
		-1,
		tr("Finalizing project..."),
		false);

	QElapsedTimer finalizeTimer;
	finalizeTimer.start();

	ProjectHistoryService* commitHistory = nextHistoryService
		? nextHistoryService.get()
		: m_historyService.get();
	bool historyCommitted = false;
	if (prepared.historyCommit.kind != PendingHistoryCommit::Kind::None)
	{
		ProjectWorkingState* commitWorkingState =
			(nextWorkingState && nextWorkingState->isOpen())
				? nextWorkingState.get()
				: m_workingState.get();
		HistoryOperationResult commitRes;
		if (!commitHistory || !commitHistory->isInitialized())
		{
			commitRes.userErrorMessage = tr("Project history is not available for this operation.");
		}
		else if (!commitWorkingState || !commitWorkingState->isOpen())
		{
			commitRes.userErrorMessage = tr("Working state is not available for this operation.");
		}
		else
		{
			const PendingHistoryCommit& pending = prepared.historyCommit;
			switch (pending.kind)
			{
			case PendingHistoryCommit::Kind::SwitchVariation:
				commitRes = commitHistory->switchVariation(
					pending.targetVariationName, *commitWorkingState, pending.projectDir);
				break;
			case PendingHistoryCommit::Kind::RestoreVersion:
				commitRes = commitHistory->restoreVersion(
					pending.versionId,
					*commitWorkingState,
					pending.projectDir,
					pending.saveSafetyCheckpoint);
				break;
			case PendingHistoryCommit::Kind::CreateVariation:
				commitRes = commitHistory->createVariation(
					pending.remixName, *commitWorkingState, pending.projectDir);
				break;
			case PendingHistoryCommit::Kind::CreateRemixFromVersion:
				commitRes = commitHistory->createRemixFromVersion(
					pending.versionId,
					pending.remixName,
					*commitWorkingState,
					pending.projectDir);
				break;
			case PendingHistoryCommit::Kind::SaveUnsavedAsRemix:
				commitRes = commitHistory->createVariation(
					pending.remixName, *commitWorkingState, pending.projectDir);
				if (commitRes.success)
				{
					HistoryOperationResult backRes = commitHistory->switchVariation(
						pending.targetVariationName, *commitWorkingState, pending.projectDir);
					if (!backRes.success)
					{
						const QString backError = backRes.userErrorMessage;
						commitRes = backRes;
						commitRes.userErrorMessage = tr(
							"Saved unsaved changes as remix \"%1\", but could not restore the previous remix state: %2")
							.arg(pending.remixName, backError);
					}
					else
					{
						commitRes = backRes;
						commitRes.userMessage = tr(
							"Saved unsaved changes as remix \"%1\" and loaded the disk version.")
							.arg(pending.remixName);
					}
				}
				break;
			case PendingHistoryCommit::Kind::None:
				break;
			}
		}

		if (!commitRes.success)
		{
			// The Song model was already applied, but the working state/HEAD
			// transition failed (and was rolled back internally by the history
			// service). Restore the previous Song model so the session stays
			// coherent across Song, working state, and history.
			if (!rollbackSongXml.isEmpty())
			{
				const ProjectApplyResult rollbackRes = song->applyProjectPayload(
					rollbackSongXml,
					rollbackCanonicalPath,
					rollbackAssetBase,
					rollbackIsDirty);
				if (!rollbackRes.success)
				{
					transitionResult.warnings.append(rollbackRes.errorMessage);
				}
			}
			if (nextWorkingState && nextWorkingState != m_workingState)
			{
				disposeWorkingStateAsync(nextWorkingState);
			}
			transitionResult.metadata = m_metadata;
			clearSuccessFields();
			transitionResult.outcome = ProjectLifecycleState::Failed;
			transitionResult.errorMessage = commitRes.userErrorMessage.isEmpty()
				? tr("Could not update project history for this operation.")
				: commitRes.userErrorMessage;
			transitionResult.telemetry.finalizeMs = finalizeTimer.elapsed();
			transitionResult.telemetry.totalMs = transitionResult.telemetry.prepareMs
				+ transitionResult.telemetry.applyModelMs
				+ transitionResult.telemetry.finalizeMs;
			m_lastTelemetry = transitionResult.telemetry;
			setState(ProjectLifecycleState::Failed, gen);
			restoreEditCaptureAfterLoad(gen, true);
			logLifecycleTelemetry(transitionResult);
			emit projectFailed(transitionResult);
			return;
		}

		transitionResult.missingAssets = commitRes.missingAssets;
		if (!commitRes.userMessage.isEmpty())
		{
			transitionResult.userMessage = commitRes.userMessage;
		}
		historyCommitted = true;
	}

	const bool swappedWorkingState = (nextWorkingState && nextWorkingState != m_workingState);
	if (swappedWorkingState)
	{
		if (m_netChangesConnection)
		{
			QObject::disconnect(m_netChangesConnection);
		}
		if (m_workingState)
		{
			disposeWorkingStateAsync(std::move(m_workingState));
		}
		m_workingState = nextWorkingState;
		m_cachedNetChanges = NetChangeSummary{};
	}

	if (nextHistoryService && nextHistoryService != m_historyService)
	{
		m_historyService = nextHistoryService;
	}

	const quint64 nextBaseRev = ++m_baselineRevision;
	m_workingRevision = 0;
	m_lastPublishedWorkingRevision = 0;

	if (m_workingState)
	{
		m_workingState->setSessionGeneration(gen);
		m_workingState->setBaselineRevision(nextBaseRev);
		if (swappedWorkingState || !m_netChangesConnection)
		{
			attachWorkingStateSignals(m_workingState);
		}
	}

	m_metadata = prepared.metadata;
	m_metadata.generationId = gen;
	if (historyCommitted && commitHistory)
	{
		applyHistorySummaryToMetadata(m_metadata, commitHistory, &transitionResult.warnings);
	}

	// Reconcile semantic comparison baseline strictly from the fully applied model.
	if (!prepared.isDirty)
	{
		QByteArray postApplyXml = song->saveProjectToByteArray(true);
		if (postApplyXml.isEmpty())
		{
			postApplyXml = prepared.payloadXml;
		}
		if (m_workingState && m_workingState->isOpen() && !postApplyXml.isEmpty())
		{
			QString applyError;
			const bool isSavedFile = !prepared.canonicalProjectPath.isEmpty();
			const bool isCleanHistoryTransition =
				prepared.historyCommit.kind == PendingHistoryCommit::Kind::SwitchVariation
				|| prepared.historyCommit.kind == PendingHistoryCommit::Kind::CreateVariation
				|| prepared.historyCommit.kind == PendingHistoryCommit::Kind::CreateRemixFromVersion;
			const QString semanticBaselineSha =
				(isSavedFile && !prepared.baselineXml.isEmpty() && postApplyXml == prepared.baselineXml)
					? prepared.baselineSha256
					: QString();
			const QString canonicalFileSha =
				(!isCleanHistoryTransition && isSavedFile) ? prepared.baselineSha256 : QString();
			const qint64 canonicalFileMtime =
				(!isCleanHistoryTransition && isSavedFile) ? prepared.baselineMtimeMs : -1;
			const bool ok = m_workingState->applyAtomicBaselineAndState(
				postApplyXml,
				isSavedFile ? prepared.canonicalProjectPath : QString(),
				isSavedFile ? prepared.baselineMtimeMs : 0,
				postApplyXml,
				semanticBaselineSha,
				QString(),
				nullptr,
				&applyError,
				nextBaseRev,
				canonicalFileSha,
				canonicalFileMtime,
				isCleanHistoryTransition);
			if (!ok && !applyError.isEmpty())
			{
				transitionResult.warnings.append(applyError);
			}
		}
		m_cachedNetChanges = NetChangeSummary{};
		m_cachedNetChanges.baselineRevision = nextBaseRev;
		m_cachedNetChanges.workingRevision = 0;
		m_cachedNetChanges.differsFromSaved = false;
		m_cachedNetChanges.pending = false;
		m_metadata.differsFromSaved = false;
	}
	else
	{
		// Dirty open (WorkingState, Recovery, VersionRestore, dirty RemixSwitch):
		// NEVER overwrite the saved baseline with recovered/restored edits!
		QByteArray baselineXml = prepared.baselineXml;
		bool baselineReconciled = false;

		if (prepared.historyCommit.kind == PendingHistoryCommit::Kind::SwitchVariation
			&& commitHistory && commitHistory->isInitialized()
			&& m_workingState && m_workingState->isOpen())
		{
			QString savedReadError;
			const auto targetSavedXml = commitHistory->readSavedProjectXmlForCurrentBranch(&savedReadError);
			if (targetSavedXml.has_value() && !targetSavedXml->isEmpty())
			{
				const QString savedSha = computeCanonicalSha256(*targetSavedXml);
				QString applyError;
				const bool ok = m_workingState->applyAtomicBaselineAndState(
					*targetSavedXml,
					prepared.canonicalProjectPath,
					0,
					prepared.payloadXml,
					savedSha,
					prepared.payloadSha256,
					nullptr,
					&applyError,
					nextBaseRev,
					{},
					-1,
					true);
				if (!ok && !applyError.isEmpty())
				{
					transitionResult.warnings.append(applyError);
				}
				NetChangeSummary summary = ProjectSemanticDiff::compare(
					*targetSavedXml, prepared.payloadXml);
				summary.baselineRevision = nextBaseRev;
				summary.workingRevision = 0;
				summary.pending = false;
				m_cachedNetChanges = summary;
				m_metadata.differsFromSaved = summary.hasChanges();
				baselineReconciled = true;
			}
		}

		if (!baselineReconciled && m_workingState && m_workingState->isOpen()
			&& (baselineXml.isEmpty()
				|| prepared.sourceKind == ProjectSourceKind::WorkingState))
		{
			// For VersionRestore / RemixSwitch where prepared.baselineXml was not
			// read from disk, or dirty working-state opens whose disk file changed
			// externally, compare against the store's saved baseline.
			NetChangeSummary summary = m_workingState->computeNetChanges();
			summary.baselineRevision = nextBaseRev;
			summary.workingRevision = 0;
			summary.pending = false;
			m_cachedNetChanges = summary;
			m_metadata.differsFromSaved = summary.hasChanges();
			baselineReconciled = true;
		}
		if (!baselineReconciled)
		{
			NetChangeSummary summary = ProjectSemanticDiff::compare(baselineXml, prepared.payloadXml);
			summary.baselineRevision = nextBaseRev;
			summary.workingRevision = 0;
			summary.pending = false;
			m_cachedNetChanges = summary;
			m_metadata.differsFromSaved = summary.hasChanges();
		}
	}

	clearWorkingEntityDirty();
	restoreEditCaptureAfterLoad(gen);

	if (prepared.addToRecent && !prepared.canonicalProjectPath.isEmpty())
	{
		ConfigManager::inst()->addRecentlyOpenedProject(prepared.canonicalProjectPath);
	}

	transitionResult.telemetry.finalizeMs = finalizeTimer.elapsed();
	transitionResult.telemetry.totalMs = transitionResult.telemetry.prepareMs
		+ transitionResult.telemetry.applyModelMs
		+ transitionResult.telemetry.finalizeMs;
	transitionResult.metadata = m_metadata;
	transitionResult.outcome = ProjectLifecycleState::Ready;
	m_lastTelemetry = transitionResult.telemetry;

	setState(ProjectLifecycleState::Ready, gen);
	logLifecycleTelemetry(transitionResult);
	emit netChangesReady(gen, m_cachedNetChanges);
	emit metadataChanged(m_metadata);
	emit projectReady(transitionResult);
}

void ProjectSessionController::attachWorkingStateSignals(
	const std::shared_ptr<ProjectWorkingState>& ws)
{
	if (!ws)
	{
		return;
	}
	if (m_netChangesConnection)
	{
		QObject::disconnect(m_netChangesConnection);
	}
	m_netChangesConnection = connect(
		ws.get(),
		&ProjectWorkingState::netChangesReady,
		this,
		[this](quint64 emitGen, const NetChangeSummary& summary) {
			if (emitGen != m_currentGeneration)
			{
				return;
			}
			if (summary.baselineRevision != 0 && summary.baselineRevision != m_baselineRevision)
			{
				return;
			}
			if (summary.workingRevision < m_lastPublishedWorkingRevision)
			{
				return;
			}
			m_lastPublishedWorkingRevision = summary.workingRevision;
			m_cachedNetChanges = summary;
			const bool nextDiffersFromSaved = summary.hasChanges();
			const bool metaChanged = (m_metadata.differsFromSaved != nextDiffersFromSaved);
			m_metadata.differsFromSaved = nextDiffersFromSaved;
			emit netChangesReady(emitGen, summary);
			if (metaChanged)
			{
				emit metadataChanged(m_metadata);
			}
		},
		Qt::QueuedConnection);
}

void ProjectSessionController::disposeWorkingStateAsync(std::shared_ptr<ProjectWorkingState> ws)
{
	if (!ws)
	{
		return;
	}
	auto finished = std::make_shared<std::atomic<bool>>(false);
	std::thread disposalThread([ws = std::move(ws), finished]() mutable {
		ws->drainAndClose();
		ws.reset();
		finished->store(true, std::memory_order_release);
	});
	trackBackgroundThread(std::move(disposalThread), finished);
}

void ProjectSessionController::trackBackgroundThread(
	std::thread thread,
	std::shared_ptr<std::atomic<bool>> finished)
{
	pruneFinishedThreads();
	std::lock_guard<std::mutex> lock(m_threadsMutex);
	m_backgroundThreads.push_back(TrackedThread{std::move(thread), std::move(finished)});
}

void ProjectSessionController::pruneFinishedThreads()
{
	std::vector<std::thread> toJoin;
	{
		std::lock_guard<std::mutex> lock(m_threadsMutex);
		auto it = m_backgroundThreads.begin();
		while (it != m_backgroundThreads.end())
		{
			if (it->finished && it->finished->load(std::memory_order_acquire))
			{
				if (it->thread.joinable())
				{
					toJoin.push_back(std::move(it->thread));
				}
				it = m_backgroundThreads.erase(it);
			}
			else
			{
				++it;
			}
		}
	}
	for (auto& t : toJoin)
	{
		t.join();
	}
}

void ProjectSessionController::joinAllBackgroundThreads()
{
	std::vector<TrackedThread> pending;
	{
		std::lock_guard<std::mutex> lock(m_threadsMutex);
		pending.swap(m_backgroundThreads);
	}
	for (auto& entry : pending)
	{
		if (entry.thread.joinable())
		{
			entry.thread.join();
		}
	}
}

void ProjectSessionController::setState(ProjectLifecycleState newState, quint64 generationId)
{
	m_state = newState;
	emit stateChanged(newState, generationId);
}

void ProjectSessionController::restoreEditCaptureAfterLoad(quint64 generationId,
	bool restorePendingTimer)
{
	if (generationId != m_currentGeneration || !m_loadSuppressionActive)
	{
		return;
	}
	const bool hadPendingTimer = m_editCaptureTimerWasActiveBeforeLoad;
	m_editCaptureTimerWasActiveBeforeLoad = false;
	m_suppressEditCapture = m_suppressEditCaptureBeforeLoad;
	m_loadSuppressionActive = false;
	if (restorePendingTimer && hadPendingTimer
		&& !m_suppressEditCapture
		&& m_workingState && m_workingState->isOpen()
		&& m_liveSnapshotProvider)
	{
		m_editCaptureTimer.start();
	}
}

} // namespace mxm
