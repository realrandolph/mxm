/*
 * ProjectHistoryService.h - headless producer-friendly project version history
 *                           and variation service backed by a local VCS store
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

#ifndef MXM_PROJECT_HISTORY_SERVICE_H
#define MXM_PROJECT_HISTORY_SERVICE_H

#include <optional>
#include <vector>

#include <QByteArray>
#include <QMap>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QtGlobal>

#include "ProjectAssetService.h"
#include "mxm_export.h"

namespace mxm
{

class ProjectWorkingState;

struct ProjectVersionEntry
{
	QString internalId;
	int sequenceNumber = 0;
	int versionNumber = 1;
	bool isVersionBump = false;
	QString versionTitle;
	QString label;
	QString description;
	QString variationName;
	qint64 createdAtMs = 0;
	bool isAutomaticCheckpoint = false;
	bool isCurrent = false;
	bool isBranchOrigin = false;
	QString originRemixName;
	int originVersionNumber = 0;
	int assetCount = 0;
	int missingAssetCount = 0;
};

struct ProjectVariation
{
	QString name;
	QString internalBranchName;
	bool isCurrent = false;
	bool hasUnpublishedWorkingChanges = false;
	int currentVersionNumber = 1;
	int saveCount = 0;
	int versionCount = 0;
	qint64 lastUpdatedMs = 0;
};

struct LightweightHistorySummary
{
	bool initialized = false;
	QString activeInternalBranch;
	QString activeRemixName;
	QStringList remixNames;
	int currentVersionNumber = 0;
	QString userErrorMessage;
};

struct SemanticDiffItem
{
	QString category;
	QString subject;
	QString summary;
};

struct SemanticComparisonResult
{
	bool success = false;
	QString fromLabel;
	QString toLabel;
	bool identical = false;
	std::vector<SemanticDiffItem> items;
	QString summaryText;
	QString userErrorMessage;
};

struct HistoryOperationResult
{
	bool success = false;
	QString versionId;
	QString variationName;
	QString internalBranchName;
	QByteArray restoredProjectXml;
	QByteArray assetManifestJson;
	bool restoredDirtySinceSave = false;
	bool alreadyOnTarget = false;
	QStringList missingAssets;
	QString userMessage;
	QString userErrorMessage;
};

//! Manages producer-friendly project history, named versions, variations,
//! safe restore checkpoints, and semantic comparisons using a local history
//! store hidden behind strict zero-VCS user-facing terminology.
class MXM_EXPORT ProjectHistoryService
{
public:
	ProjectHistoryService() = default;

	static QString repositoryPathForProject(const QString& projectFilePath);
	static QString sanitizeBranchName(const QString& variationName);
	static bool containsForbiddenVcsTerms(const QString& userFacingText);
	static QString translateBackendError(const QString& operationContext, const QString& rawDetail);

	bool initializeHistory(const QString& projectFilePath,
		const QByteArray& initialProjectXml,
		ProjectWorkingState* workingState = nullptr,
		QString* userErrorOut = nullptr);

	bool ensureInitialized(const QString& projectFilePath,
		const QByteArray& initialProjectXml,
		ProjectWorkingState* workingState = nullptr,
		QString* userErrorOut = nullptr);

	bool openHistory(const QString& projectFilePath, QString* userErrorOut = nullptr);

	bool isInitialized() const;
	QString historyRepositoryPath() const;
	QString currentVariationName() const;
	QString currentInternalBranchName() const;
	int currentVersionNumber(const QString& variationName = {}) const;
	LightweightHistorySummary readLightweightSummary() const;
	std::optional<QByteArray> readSavedProjectXmlForCurrentBranch(QString* errorOut = nullptr) const;
	//! Developer-only diagnostic message for logs/tests. Never display in UI.
	QString lastDeveloperDiagnostic() const;

	HistoryOperationResult recordSave(const QByteArray& savedProjectXml,
		ProjectWorkingState& workingState,
		const QString& projectDir = {},
		const QString& note = {});

	HistoryOperationResult createVersion(const QString& label,
		const QString& description,
		ProjectWorkingState& workingState,
		const QString& projectDir = {},
		bool isAutoCheckpoint = false);

	bool updateVersionMetadata(const QString& versionId,
		const QString& name,
		const QString& description,
		QString* userErrorOut = nullptr);

	std::vector<ProjectVersionEntry> listVersions(const QString& variationName = {}) const;
	std::vector<ProjectVersionEntry> listVersionsForRemixView(const QString& variationName = {}) const;

	std::optional<QByteArray> inspectVersionXml(const QString& versionId,
		QString* userErrorOut = nullptr) const;
	std::optional<AssetManifest> inspectVersionAssetManifest(const QString& versionId) const;

	//! Read-only preview used by asynchronous session transitions before Song apply.
	HistoryOperationResult previewVersionRestore(const QString& versionId,
		const QString& projectDir = {}) const;

	HistoryOperationResult restoreVersion(const QString& versionId,
		ProjectWorkingState& workingState,
		const QString& projectDir = {},
		bool saveSafetyCheckpoint = true);

	std::vector<ProjectVariation> listVariations(const ProjectWorkingState* workingState = nullptr) const;

	//! Read-only preview of creating a remix from the current working state.
	HistoryOperationResult previewCreateVariation(const QString& variationName,
		const ProjectWorkingState& workingState) const;

	HistoryOperationResult createVariation(const QString& variationName,
		ProjectWorkingState& workingState,
		const QString& projectDir = {});

	//! Creates a new remix containing an externally modified disk version
	//! without changing the active remix or project HEAD.
	HistoryOperationResult createExternalRemix(const QString& variationName,
		const QByteArray& externalProjectXml,
		ProjectWorkingState& workingState,
		const QString& projectDir = {});

	//! Read-only preview of creating a remix from a historical version.
	HistoryOperationResult previewCreateRemixFromVersion(const QString& versionId,
		const QString& remixName) const;

	HistoryOperationResult createRemixFromVersion(const QString& versionId,
		const QString& remixName,
		ProjectWorkingState& workingState,
		const QString& projectDir = {});

	//! Read-only preview of switching remixes without touching working state or HEAD.
	HistoryOperationResult previewVariationSwitch(const QString& variationName,
		const ProjectWorkingState& workingState) const;

	HistoryOperationResult switchVariation(const QString& variationName,
		ProjectWorkingState& workingState,
		const QString& projectDir = {});

	SemanticComparisonResult compareVersions(const QString& fromVersionId,
		const QString& toVersionId) const;
	SemanticComparisonResult compareWithCurrent(const QString& versionId,
		const ProjectWorkingState& workingState) const;

	QSet<QString> computeAllRetainedAssets(const ProjectWorkingState* workingState = nullptr) const;
	bool detectExternalRepositoryChanges() const;

private:
	bool ensureGitIgnoreFile(QString* userErrorOut) const;
	bool writeSnapshotFiles(const QByteArray& canonicalXml,
		const AssetManifest& manifest,
		const QString& label,
		const QString& description,
		const QString& variationName,
		qint64 timestampMs,
		bool isAutoCheckpoint,
		int versionNumber,
		bool isVersionBump,
		const QString& versionTitle,
		QString* userErrorOut) const;
	bool commitSnapshot(const QString& message, QString* commitIdOut, QString* userErrorOut) const;
	bool verifyCommitExists(const QString& versionId) const;
	bool branchExists(const QString& branchName) const;
	QStringList listInternalBranches() const;
	QString variationDisplayNameForBranch(const QString& branchName) const;
	void saveVariationDisplayName(const QString& branchName, const QString& displayName) const;
	void saveVariationOriginCommit(const QString& branchName, const QString& originCommitId) const;
	QString readVariationOriginCommit(const QString& branchName) const;
	QString resolveBranchForVariationName(const QString& variationName) const;
	QString readCurrentBranch() const;
	QString readHeadId() const;
	QMap<QString, QString> readBranchHeads() const;
	void captureKnownRepositoryState();
	std::optional<QByteArray> readFileAtCommit(const QString& commitId, const QString& relPath) const;
	QString latestCommitForBranch(const QString& branchName) const;
	QByteArray readWorkingXml(const ProjectWorkingState& workingState, const QString& branchName) const;
	QStringList findMissingAssets(const AssetManifest& manifest, const QString& projectDir) const;
	SemanticComparisonResult compareXmlDocuments(const QByteArray& fromXml,
		const QByteArray& toXml,
		const QString& fromLabel,
		const QString& toLabel) const;

	QString m_projectFilePath;
	QString m_repoPath;
	bool m_initialized = false;
	QString m_lastKnownHeadId;
	QMap<QString, QString> m_lastKnownBranchHeads;
	mutable QString m_lastDeveloperDiagnostic;
};

} // namespace mxm

#endif // MXM_PROJECT_HISTORY_SERVICE_H
