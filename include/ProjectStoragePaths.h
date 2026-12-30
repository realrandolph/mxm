/*
 * ProjectStoragePaths.h - platform-standard per-user application data paths
 *                         and durable project-identity registry for MXM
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

#ifndef MXM_PROJECT_STORAGE_PATHS_H
#define MXM_PROJECT_STORAGE_PATHS_H

#include <functional>

#include <QString>
#include <QStringList>

#include "mxm_export.h"

namespace mxm
{

struct MXM_EXPORT ProjectStorageLocation
{
	QString projectDir;
	QString historyDir;
	QString workingStateFile;
	QString identityFile;
	QString normalizedKey;
	QString directoryName;

	bool isValid() const { return !projectDir.isEmpty(); }
};

struct MXM_EXPORT LegacyMigrationResult
{
	bool ok = true;
	bool migratedHistory = false;
	bool migratedWorkingState = false;
	QString userErrorMessage;
	QString developerDiagnostic;
};

//! Authoritative headless service for resolving per-user application-data
//! storage directories for Project History and working-state databases,
//! maintaining durable human-legible collision-safe project identities, and
//! performing safe non-destructive migration from legacy sidecar layouts.
class MXM_EXPORT ProjectStoragePaths
{
public:
	using HistoryVerifier = std::function<bool(const QString& repoPath)>;

	//! RAII helper for deterministic test isolation of the application data root.
	class MXM_EXPORT ScopedDataRootOverride
	{
	public:
		explicit ScopedDataRootOverride(const QString& rootPath);
		~ScopedDataRootOverride();

		ScopedDataRootOverride(const ScopedDataRootOverride&) = delete;
		ScopedDataRootOverride& operator=(const ScopedDataRootOverride&) = delete;

	private:
		QString m_previous;
	};

	static void setDataRootOverride(const QString& rootPath);
	static QString dataRootOverride();

	//! Platform-standard per-user persistent MXM application data directory.
	//! Linux: $XDG_DATA_HOME/MXM (~/.local/share/MXM)
	//! macOS: ~/Library/Application Support/MXM
	//! Windows: %LOCALAPPDATA%/MXM
	static QString applicationDataRoot(const QString& explicitOverride = {});

	//! Root directory containing all per-project history & working-state folders.
	static QString projectHistoryRoot(const QString& dataRootOverride = {});

	//! Root directory containing ephemeral unsaved session folders.
	static QString unsavedProjectsRoot(const QString& dataRootOverride = {});

	//! Path to the durable project-identity registry JSON file.
	static QString registryFilePath(const QString& dataRootOverride = {});

	//! Infers the application-data root from a grouped working-state store path,
	//! or returns an empty string if the path does not match the grouped layout.
	static QString inferDataRootFromStorePath(const QString& storeFilePath);

	//! Platform-aware canonical/cleaned path key for identity matching.
	static QString normalizeProjectPathKey(const QString& projectFilePath);

	//! Sanitizes a project name or folder qualifier into a readable,
	//! cross-platform filesystem-safe directory name.
	static QString sanitizeDirectoryName(const QString& rawName, int maxLength = 80);

	//! Resolves (and creates/registers if needed) the grouped storage directory
	//! for a canonical project file path.
	static ProjectStorageLocation resolveForProject(
		const QString& projectFilePath,
		const QString& dataRootOverride = {},
		QString* errorOut = nullptr);

	//! Looks up the storage location for a project without creating directories
	//! or modifying the registry on disk.
	static ProjectStorageLocation resolveReadOnlyLookup(
		const QString& projectFilePath,
		const QString& dataRootOverride = {});

	//! Materializes the exact location previously returned by
	//! resolveReadOnlyLookup(). Re-validates under the registry lock that
	//! resolution still selects that directory before creating directories,
	//! writing the identity file, or updating the registry. On mismatch (for
	//! example, a concurrent resolution claimed the directory), fails without
	//! modifying the filesystem or registry.
	static ProjectStorageLocation commitPreviewedLocation(
		const QString& projectFilePath,
		const ProjectStorageLocation& preview,
		const QString& dataRootOverride = {},
		QString* errorOut = nullptr);

	//! Creates a readable ephemeral storage location under Unsaved/ for a new
	//! unsaved project session.
	static ProjectStorageLocation createUnsavedProjectLocation(
		const QString& dataRootOverride = {},
		QString* errorOut = nullptr);

	//! Updates identity mappings for Save As / Copy (allocates a new directory)
	//! or Move / Rename (re-keys the existing directory in place).
	static ProjectStorageLocation rebindProjectPath(
		const QString& oldPath,
		const QString& newPath,
		bool isCopyOrSaveAs,
		const QString& dataRootOverride = {},
		QString* errorOut = nullptr);

	//! Enumerates all working-state SQLite database paths under the grouped
	//! project and unsaved folders (plus legacy working-state folder for recovery).
	static QStringList listProjectWorkingStateFiles(const QString& dataRootOverride = {});

	//! Legacy path helpers — strictly for one-time non-destructive migration
	//! and recovery discovery. Never use for creating new sidecars.
	static QString legacyHistoryPathForProject(const QString& projectFilePath);
	static QString legacyWorkingStatePathForProject(
		const QString& projectFilePath,
		const QString& legacyWorkingStateDir = {});

	//! Safely migrates legacy adjacent `.mxm-history/<slug>-<hash>` and legacy
	//! `working-state/project-<hash>.sqlite` into the target grouped location.
	//! Never fails because a legacy source directory is read-only.
	static LegacyMigrationResult migrateLegacyStorageIfNeeded(
		const QString& projectFilePath,
		const ProjectStorageLocation& target,
		const HistoryVerifier& historyVerifier = {},
		const QString& legacyWorkingStateDir = {});

	//! Actionable MXM-terminology error when application data storage cannot be written.
	static QString unwritableAppDataErrorMessage(const QString& path);
};

} // namespace mxm

#endif // MXM_PROJECT_STORAGE_PATHS_H
