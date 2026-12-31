/*
 * ProjectWorkingState.h - durable SQLite-backed project working-state store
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

#ifndef MXM_PROJECT_WORKING_STATE_H
#define MXM_PROJECT_WORKING_STATE_H

#include <atomic>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

#include <QByteArray>
#include <QMetaType>
#include <QObject>
#include <QString>
#include <QStringList>
#include <QtGlobal>

#include "mxm_export.h"

namespace mxm
{

struct MXM_EXPORT WorkingEntityUpdate
{
	QString entityKey;      // e.g. "mixer:attrs", "mixerchannel:0", "track:0:5"
	QString kind;           // "mixer_attrs", "mixerchannel", "track"
	int sortOrder = -1;     // -1 preserves existing sort_order in DB
	QByteArray payloadBlob;
};

struct DirtyWorkingEntities
{
	QStringList entityKeys;
	bool fullSnapshotRequired = false;
};

MXM_EXPORT void markWorkingEntityDirty(const QString& entityKey);
MXM_EXPORT void markWorkingStateFullDirty();
MXM_EXPORT void clearWorkingEntityDirty();
MXM_EXPORT DirtyWorkingEntities takeDirtyWorkingEntities();

enum class DurabilityState
{
	Closed,
	Idle,
	Pending,
	Committed,
	Lagging,
	Error,
	Conflict
};

struct WorkingStateStatus
{
	DurabilityState durability = DurabilityState::Closed;
	bool differsFromSaved = false;
	quint64 latestQueuedSeq = 0;
	quint64 latestCommittedSeq = 0;
	QString activeBranch = QStringLiteral("main");
	QString lastError;
	qint64 lastCommittedAtMs = 0;
};

struct BranchSnapshot
{
	QString branchName;
	quint64 committedSeq = 0;
	unsigned int formatVersion = 0;
	QByteArray stateXml;
	QString canonicalSha256;
	QByteArray assetManifestJson;
	QString opaquePluginSummary;
	bool dirtySinceSave = false;
	qint64 updatedAtMs = 0;
};

struct LightweightWorkingMetadata
{
	bool exists = false;
	QString canonicalProjectPath;
	QString activeBranch;
	bool dirtySinceSave = false;
	bool hasEntities = false;
	qint64 updatedAtMs = 0;
	qint64 savedBaselineMtimeMs = 0;
	QString savedBaselineSha256;
	QString semanticBaselineSha256;
	int semanticSchemaVersion = 0;
	QString workingCanonicalSha256;
};

struct NetChangeSummary
{
	bool differsFromSaved = false;
	bool pending = false;
	quint64 baselineRevision = 0;
	quint64 workingRevision = 0;
	int additions = 0;
	int modifications = 0;
	int deletions = 0;
	int tracksAdded = 0;
	int tracksRemoved = 0;
	int tracksModified = 0;
	int clipsChanged = 0;
	int clipsAdded = 0;
	int clipsModified = 0;
	int clipsRemoved = 0;
	int notesAdded = 0;
	int notesModified = 0;
	int notesRemoved = 0;
	int automationAdded = 0;
	int automationModified = 0;
	int automationRemoved = 0;
	int mixerChanges = 0;
	int mixerAdded = 0;
	int mixerModified = 0;
	int mixerRemoved = 0;
	int effectsAdded = 0;
	int effectsModified = 0;
	int effectsRemoved = 0;
	int controllersAdded = 0;
	int controllersModified = 0;
	int controllersRemoved = 0;
	int settingsModified = 0;
	bool tempoOrTimeSigChanged = false;
	bool opaquePluginChanges = false;
	QStringList highlights;

	bool hasChanges() const
	{
		return differsFromSaved || (additions + modifications + deletions) > 0;
	}
};

struct SavePublicationResult
{
	bool success = false;
	bool externalConflict = false;
	QString externalConflictDetail;
	QString backupPath;
	QString errorMessage;
	quint64 publishedSeq = 0;
};

enum class CanonicalFileState
{
	Unknown,
	Unchanged,
	Modified,
	Missing
};

struct RecoverableWorkingState
{
	QString storePath;
	QString canonicalProjectPath;
	QString activeBranch;
	QByteArray stateXml;
	qint64 updatedAtMs = 0;
	bool dirtySinceSave = false;
};

//! Coalesces rapid edit streams into durable checkpoint boundaries without flooding SQLite.
class MXM_EXPORT EditBoundaryTracker
{
public:
	explicit EditBoundaryTracker(int idleSettleMs = 250, int longGestureCheckpointMs = 10000);

	void beginGesture(qint64 nowMs = -1);
	//! Closes one gesture nesting level. Returns true when the outermost gesture closes.
	bool endGesture(qint64 nowMs = -1);
	//! Records a continuous edit (e.g. keyboard repeat, MIDI input, or plugin parameter stream).
	void recordContinuousEdit(qint64 nowMs = -1);

	bool shouldCheckpoint(qint64 nowMs = -1) const;
	void markCheckpointed(qint64 nowMs = -1);

	bool inGesture() const { return m_gestureDepth > 0; }
	int gestureDepth() const { return m_gestureDepth; }
	bool hasPendingEdit() const { return m_hasPendingEdit; }
	int idleSettleMs() const { return m_idleSettleMs; }
	int longGestureCheckpointMs() const { return m_longGestureCheckpointMs; }

	void reset();

private:
	static qint64 resolveNow(qint64 nowMs);

	int m_idleSettleMs = 250;
	int m_longGestureCheckpointMs = 10000;
	int m_gestureDepth = 0;
	bool m_hasPendingEdit = false;
	qint64 m_lastEditMs = 0;
	qint64 m_lastCheckpointMs = 0;
	qint64 m_gestureStartMs = 0;
};

//! Durable background-threaded SQLite store for continuously persisted project working state.
class MXM_EXPORT ProjectWorkingState : public QObject
{
	Q_OBJECT

public:
	static constexpr std::size_t MAX_PENDING_OPS = 256;
	static constexpr std::size_t LAGGING_QUEUE_THRESHOLD = 8;

	explicit ProjectWorkingState(QObject* parent = nullptr);
	~ProjectWorkingState() override;

	ProjectWorkingState(const ProjectWorkingState&) = delete;
	ProjectWorkingState& operator=(const ProjectWorkingState&) = delete;

	static QString defaultStoreDirectory();
	static QString storePathForProject(const QString& canonicalProjectPath, const QString& storeDir = {});
	static QString createEphemeralStorePath(const QString& storeDir = {});
	static std::optional<RecoverableWorkingState> findLatestRecoverableState(const QString& storeDir = {});
	static LightweightWorkingMetadata readLightweightMetadata(const QString& storeFilePath,
		const QString& branchName = {});
	static void removeStoreFiles(const QString& storeFilePath);

	bool open(const QString& storeFilePath,
		const QString& canonicalProjectPath = {},
		QString* errorOut = nullptr,
		bool forceTakeLock = false);
	void close();
	//! Same behavior as close(), intended to be called from a background disposal thread.
	void drainAndClose();
	bool isOpen() const;
	QString storeFilePath() const;
	QString canonicalProjectPath() const;
	QString activeBranch() const;

	void setSessionGeneration(quint64 generationId);
	quint64 sessionGeneration() const;

	void setBaselineRevision(quint64 baselineRevision);
	quint64 baselineRevision() const;

	quint64 enqueueStateUpdate(const QByteArray& projectXml,
		const QByteArray& assetManifestJson = {},
		const QString& opaqueSummary = {},
		quint64 baselineRevision = 0,
		quint64 workingRevision = 0);

	quint64 enqueueEntityUpdates(const std::vector<WorkingEntityUpdate>& updates,
		const QStringList& deletedKeys = {},
		const QString& opaqueSummary = {},
		quint64 baselineRevision = 0,
		quint64 workingRevision = 0);

	bool activeBranchHasEntities() const;

	bool waitForSequence(quint64 seq, int timeoutMs = 10000);
	bool flush(int timeoutMs = 10000);

	WorkingStateStatus status() const;
	std::optional<BranchSnapshot> readBranchSnapshot(const QString& branchName = {}) const;

	bool setSavedBaseline(const QByteArray& canonicalProjectXml,
		const QString& canonicalFilePath,
		qint64 fileMtimeMs = 0,
		quint64 baselineRevision = 0);

	bool resetToBaseline(const QByteArray& baselineXml,
		const QString& canonicalFilePath,
		qint64 fileMtimeMs = 0,
		quint64 baselineRevision = 0,
		const QString& canonicalFileSha256 = {});

	bool applyAtomicBaselineAndState(const QByteArray& baselineXml,
		const QString& canonicalFilePath,
		qint64 fileMtimeMs,
		const QByteArray& workingXml,
		const QString& precomputedBaselineSha = {},
		const QString& precomputedWorkingSha = {},
		bool* differsFromSavedOut = nullptr,
		QString* errorOut = nullptr,
		quint64 baselineRevision = 0,
		const QString& canonicalFileSha256 = {},
		qint64 canonicalFileMtimeMs = -1,
		bool preserveCanonicalFileIdentity = false);

	SavePublicationResult publishToCanonicalFile(const QString& targetFilePath,
		bool withResources = false,
		bool forceOverwriteExternal = false);

	//! Compares the canonical project file on disk with the persisted baseline
	//! file identity recorded for this working-state store.
	CanonicalFileState checkCanonicalFileState(const QString& targetFilePath,
		QString* diskSha256Out = nullptr,
		QString* errorOut = nullptr) const;

	bool switchBranchState(const QString& targetBranch,
		const QByteArray& fallbackXmlIfMissing,
		QByteArray* restoredXmlOut,
		QString* errorOut = nullptr);

	QStringList listBranches() const;
	NetChangeSummary computeNetChanges() const;
	static NetChangeSummary computeNetChangesBetween(const QByteArray& baselineXml,
		const QByteArray& workingXml,
		const QString& opaqueSummary = {});

	bool revertToSaved(QByteArray* restoredSavedXmlOut, QString* errorOut = nullptr);
	bool resetBranchWorkingState(const QString& branchName,
		const QByteArray& savedXml,
		QString* errorOut = nullptr);
	bool reassociateProjectPath(const QString& newCanonicalPath,
		bool isCopyOrSaveAs,
		QString* newStorePathOut = nullptr,
		QString* errorOut = nullptr);

	static bool hasLegacyRecoveryFile(const QString& recoveryPath);
	bool importLegacyRecoveryFile(const QString& recoveryPath, QString* errorOut = nullptr);

signals:
	void statusChanged(const mxm::WorkingStateStatus& status);
	void netChangesReady(quint64 generationId, const mxm::NetChangeSummary& summary);

private:
	struct PendingOp
	{
		enum class Kind
		{
			StateUpdate,
			EntityUpdates,
			SetBaseline,
			AtomicBaselineAndState,
			SwitchBranch,
			RevertToSaved,
			UpdateMeta
		};

		Kind kind = Kind::StateUpdate;
		quint64 seq = 0;
		quint64 generationId = 0;
		quint64 baselineRevision = 0;
		quint64 workingRevision = 0;
		QString branchName;
		QByteArray payloadXml;
		QByteArray secondaryXml;
		QByteArray assetManifestJson;
		QString opaqueSummary;
		QString filePath;
		QString precomputedSha256;
		QString precomputedSecondarySha256;
		QString precomputedCanonicalFileSha256;
		qint64 timestampMs = 0;
		qint64 canonicalFileMtimeMs = -1;
		bool preserveCanonicalFileIdentity = false;
		bool dirtySinceSave = true;
		std::vector<WorkingEntityUpdate> entityUpdates;
		QStringList deletedEntityKeys;
	};

	void workerLoop(QString dbPath, QString connectionName);
	bool applyOperationLocked(void* dbHandle,
		const PendingOp& op,
		const QByteArray& baselineXml,
		const QByteArray& currentWorkingXml,
		void* entityCacheHandle,
		QString* errorOut,
		bool* computedDirtyOut = nullptr,
		QByteArray* reassembledXmlOut = nullptr,
		QString* computedBaselineShaOut = nullptr,
		QString* computedSemanticBaselineShaOut = nullptr,
		NetChangeSummary* computedSummaryOut = nullptr,
		qint64* computedBaselineMtimeOut = nullptr);
	void emitStatusSnapshot();
	void releaseProcessLock();
	QString readMetaValue(const QString& key) const;
	QByteArray readCurrentWorkingXml() const;

	mutable std::mutex m_mutex;
	std::condition_variable m_cv;
	std::deque<PendingOp> m_queue;
	std::thread m_worker;
	bool m_stopRequested = false;
	bool m_open = false;
	bool m_holdsProcessLock = false;

	QString m_storeFilePath;
	QString m_storeDir;
	QString m_canonicalProjectPath;
	QString m_activeBranch = QStringLiteral("main");
	QString m_lastError;
	DurabilityState m_durability = DurabilityState::Closed;

	quint64 m_latestQueuedSeq = 0;
	quint64 m_latestCommittedSeq = 0;
	qint64 m_lastCommittedAtMs = 0;

	QByteArray m_savedBaselineXml;
	QString m_savedBaselineSha256;
	QString m_semanticBaselineSha256;
	QString m_savedBaselinePath;
	qint64 m_savedBaselineMtimeMs = 0;
	bool m_differsFromSaved = false;

	QByteArray m_latestWorkingXml;
	QString m_latestOpaqueSummary;
	quint64 m_entityCacheEpoch = 0;
	std::atomic<bool> m_activeBranchHasEntities{false};
	std::atomic<quint64> m_sessionGeneration{0};
	std::atomic<quint64> m_baselineRevision{0};
};

} // namespace mxm

Q_DECLARE_METATYPE(mxm::WorkingStateStatus)
Q_DECLARE_METATYPE(mxm::NetChangeSummary)
Q_DECLARE_METATYPE(mxm::LightweightWorkingMetadata)

#endif // MXM_PROJECT_WORKING_STATE_H
