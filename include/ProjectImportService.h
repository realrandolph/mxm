/*
 * ProjectImportService.h - extensible registry & staging service for DAW project import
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

#ifndef MXM_PROJECT_IMPORT_SERVICE_H
#define MXM_PROJECT_IMPORT_SERVICE_H

#include <memory>
#include <mutex>
#include <vector>

#include <QHash>
#include <QString>
#include <QVector>

#include "ProjectImportAdapter.h"
#include "ProjectImportTypes.h"
#include "ProjectSessionTypes.h"
#include "mxm_export.h"

namespace mxm
{

//! Registry and staging coordinator for extensible DAW project import adapters.
//! Adding a new DAW format requires only implementing IProjectImportAdapter and
//! registering it — zero edits to ProjectSessionController, NativeProjectBuilder,
//! or existing adapters.
class MXM_EXPORT ProjectImportService
{
public:
	//! Global singleton pre-populated with built-in adapters (Ableton Live).
	static ProjectImportService& instance();

	//! Standalone constructor (useful for isolated unit tests).
	ProjectImportService() = default;

	//! Registers an adapter (replaces any prior adapter with the same info().id).
	void registerAdapter(std::unique_ptr<IProjectImportAdapter> adapter);

	//! Returns metadata for all registered adapters in registration order.
	QVector<ImportAdapterInfo> adapters() const;

	//! Finds an adapter by its unique ID (e.g. "ableton-live").
	IProjectImportAdapter* findAdapterById(const QString& adapterId) const;

	//! Finds the first registered adapter that can handle @p sourcePath.
	IProjectImportAdapter* findAdapterForFile(const QString& sourcePath) const;

	//! Inspects selectable project candidates inside @p sourcePath.
	bool inspectCandidates(
		const QString& adapterId,
		const QString& sourcePath,
		QVector<ImportCandidate>& candidatesOut,
		QString* errorOut = nullptr) const;

	//! Runs conversion into an isolated staging directory under appDataRoot.
	//! Automatically removes the staging directory on cancellation or fatal error.
	ImportReport prepareImport(
		const QString& adapterId,
		const QString& sourcePath,
		const ImportOptions& options = {},
		const ProjectLoadCallbacks& callbacks = {}) const;

	//! Re-runs conversion with an updated relink map and cleans up the prior
	//! staging directory (if distinct).
	ImportReport relinkAndRebuild(
		const ImportReport& priorReport,
		const QHash<QString, QString>& relinkedAssets,
		const ProjectLoadCallbacks& callbacks = {}) const;

	//! Copies staged resources into a persistent MXM-managed directory under
	//! <appDataRoot>/Imported Assets/<sanitized-name>-<id>/ so media survives
	//! staging cleanup, save/reopen, and recovery.
	static bool promoteStagedAssetsToManagedDir(
		const QString& stagingDir,
		const QString& projectName,
		QString* managedAssetsDirOut,
		QString* errorOut = nullptr);

	//! Safely removes a staging directory (strictly refuses paths outside
	//! the "Import Staging" root).
	static void cleanupStaging(const QString& stagingDir);

	//! Returns the root directory used for isolated import staging folders.
	static QString stagingRootDir();

	//! Returns the root directory used for persistent imported asset folders.
	static QString managedAssetsRootDir();

private:
	mutable std::mutex m_mutex;
	std::vector<std::unique_ptr<IProjectImportAdapter>> m_adapters;
};

} // namespace mxm

#endif // MXM_PROJECT_IMPORT_SERVICE_H
