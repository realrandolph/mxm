/*
 * ProjectPackageService.h - headless single-file portable package (.mxmp)
 *                           export, inspection, and import service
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

#ifndef MXM_PROJECT_PACKAGE_SERVICE_H
#define MXM_PROJECT_PACKAGE_SERVICE_H

#include <QByteArray>
#include <QString>
#include <QStringList>

#include "mxm_export.h"

namespace mxm
{

inline constexpr const char* kPackageExtension = ".mxmp";

struct PackageExportOptions
{
	bool includeHistory = true;
	bool includeNestedResources = true;
};

struct PackageExportResult
{
	bool success = false;
	QString packagePath;
	int assetCount = 0;
	int missingAssetCount = 0;
	int opaquePluginCount = 0;
	bool historyIncluded = false;
	QStringList warnings;
	QString userErrorMessage;
};

struct PackageInspectResult
{
	bool success = false;
	QString projectName;
	QString mxmVersion;
	unsigned int formatVersion = 0;
	int assetCount = 0;
	int missingAssetCount = 0;
	int opaquePluginCount = 0;
	bool includesHistory = false;
	QStringList entryPaths;
	QString userErrorMessage;
};

struct PackageImportResult
{
	bool success = false;
	QString extractedProjectFilePath;
	QString extractedDirectory;
	bool historyRestored = false;
	int assetCount = 0;
	QStringList warnings;
	QString userErrorMessage;
};

//! Creates, inspects, and extracts single-file self-contained MXM project
//! packages (.mxmp) containing project data, collected resources, manifests,
//! and optionally Project History.
class MXM_EXPORT ProjectPackageService
{
public:
	static bool isPackageFile(const QString& filePath);

	static PackageExportResult exportPackage(
		const QString& sourceProjectPath,
		const QByteArray& projectXml,
		const QString& outputPackagePath,
		const PackageExportOptions& options = {});

	static PackageInspectResult inspectPackage(const QString& packagePath);

	static PackageImportResult importPackage(
		const QString& packagePath,
		const QString& destinationDir);
};

} // namespace mxm

#endif // MXM_PROJECT_PACKAGE_SERVICE_H
