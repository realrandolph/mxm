/*
 * ProjectSessionTypes.h - shared value types for project session lifecycle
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

#ifndef MXM_PROJECT_SESSION_TYPES_H
#define MXM_PROJECT_SESSION_TYPES_H

#include <functional>

#include <QByteArray>
#include <QMetaType>
#include <QString>
#include <QStringList>
#include <QtGlobal>

namespace mxm
{

enum class ProjectSourceKind
{
	New,
	Template,
	CanonicalFile,
	WorkingState,
	Package,
	ForeignImport,
	Recovery,
	RemixSwitch,
	VersionRestore,
	DiscardReload,
	CreateRemix,
	CreateRemixFromVersion,
	SwitchToDisk
};

enum class ProjectLifecycleState
{
	Idle,
	Preparing,
	Applying,
	Finalizing,
	Ready,
	Failed,
	Cancelled
};

struct ProjectLoadCallbacks
{
	std::function<void(const QString& phaseLabel)> onPhase;
	std::function<void(int current, int total, const QString& itemLabel)> onProgress;
	std::function<bool()> isCancelled;
};

struct ProjectLoadPhaseTelemetry
{
	quint64 generationId = 0;
	qint64 prepareMs = 0;
	qint64 canonicalReadMs = 0;
	qint64 storeAcquireMs = 0;
	qint64 historyMetaMs = 0;
	qint64 applyModelMs = 0;
	qint64 finalizeMs = 0;
	qint64 totalMs = 0;
	qulonglong prepareThreadId = 0;
	qulonglong applyThreadId = 0;
	int canonicalReads = 0;
	int canonicalDecodes = 0;
	int snapshotReassemblies = 0;
	int storeOpens = 0;
	int storeCloses = 0;
	int modelApplications = 0;
};

struct ProjectSessionMetadata
{
	quint64 generationId = 0;
	QString canonicalProjectPath;
	QString storePath;
	bool hasHistory = false;
	QString activeRemix;
	QStringList remixNames;
	int currentVersionNumber = 0;
	bool differsFromSaved = false;
	qint64 lastSavedMtimeMs = 0;
	qint64 lastWorkingUpdateMs = 0;
};

struct PendingHistoryCommit
{
	enum class Kind
	{
		None,
		SwitchVariation,
		RestoreVersion,
		CreateVariation,
		CreateRemixFromVersion,
		SaveUnsavedAsRemix
	};

	Kind kind = Kind::None;
	QString versionId;
	QString targetVariationName;
	QString internalBranchName;
	QString remixName;
	QString projectDir;
	bool saveSafetyCheckpoint = true;
};

struct ProjectOpenRequest
{
	quint64 generationId = 0;
	ProjectSourceKind sourceKind = ProjectSourceKind::CanonicalFile;
	QString requestedPath;
	QString canonicalProjectPath;
	QString assetResolutionBase;
	QString targetRemix;
	QString historyVersionId;
	QString newRemixName;
	QByteArray directPayloadXml;
	bool saveUnsavedAsRemix = false;
	bool saveHistorySafetyCheckpoint = true;
	bool forceTakeLock = false;
	bool addToRecent = true;
	bool allowRecovery = true;
};

struct PreparedProject
{
	quint64 generationId = 0;
	ProjectSourceKind sourceKind = ProjectSourceKind::CanonicalFile;
	QString canonicalProjectPath;
	QString assetResolutionBase;
	QString storePath;
	QByteArray payloadXml;
	QByteArray baselineXml;
	QString baselineSha256;
	QString payloadSha256;
	QStringList missingAssets;
	QString userMessage;
	qint64 baselineMtimeMs = 0;
	bool isDirty = false;
	bool isPackage = false;
	bool addToRecent = true;
	QStringList warnings;
	PendingHistoryCommit historyCommit;
	ProjectSessionMetadata metadata;
	ProjectLoadPhaseTelemetry telemetry;
};

struct ProjectApplyResult
{
	bool success = false;
	bool cancelled = false;
	bool fatalError = false;
	QString errorMessage;
	QStringList warnings;
	int tracksApplied = 0;
};

struct ProjectTransitionResult
{
	quint64 generationId = 0;
	ProjectLifecycleState outcome = ProjectLifecycleState::Idle;
	ProjectSourceKind sourceKind = ProjectSourceKind::CanonicalFile;
	QString canonicalProjectPath;
	QString errorMessage;
	QString userMessage;
	QStringList missingAssets;
	QStringList warnings;
	ProjectSessionMetadata metadata;
	ProjectLoadPhaseTelemetry telemetry;
};

} // namespace mxm

Q_DECLARE_METATYPE(mxm::ProjectLifecycleState)
Q_DECLARE_METATYPE(mxm::ProjectSessionMetadata)
Q_DECLARE_METATYPE(mxm::ProjectTransitionResult)
Q_DECLARE_METATYPE(mxm::PreparedProject)

#endif // MXM_PROJECT_SESSION_TYPES_H
