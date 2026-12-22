/*
 * ProjectAssetService.h - shared core service for project asset discovery,
 *                         validation, manifests, transactional collection, and retention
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

#ifndef MXM_PROJECT_ASSET_SERVICE_H
#define MXM_PROJECT_ASSET_SERVICE_H

#include <optional>
#include <vector>

#include <QByteArray>
#include <QDomDocument>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QtGlobal>

#include "mxm_export.h"

namespace mxm
{

class DataFile;

enum class AssetStatus
{
	Resolved,
	Missing,
	UnsafePath,
	ExternalPluginOpaque,
	Embedded
};

enum class AssetCategory
{
	AudioSample,
	Recording,
	SoundFont,
	InstrumentResource,
	NestedResource,
	PluginOpaque,
	Other
};

struct AssetEntry
{
	QString id;
	QString elementName;
	QString attributeName;
	QString xmlPath;
	QString rawReference;
	QString resolvedAbsolutePath;
	QString portableRelativePath;
	AssetStatus status = AssetStatus::Missing;
	AssetCategory category = AssetCategory::Other;
	qint64 fileSizeBytes = -1;
	QString sha256Hex;
	QString detail;
};

struct MXM_EXPORT AssetManifest
{
	QString projectFilePath;
	QString schemaVersion;
	unsigned int formatVersion = 0;
	std::vector<AssetEntry> entries;

	bool isPortable() const;
	int missingCount() const;
	int unsafeCount() const;
	int opaquePluginCount() const;
	int externalCount() const;

	QByteArray toJson() const;
	static std::optional<AssetManifest> fromJson(const QByteArray& json);
};

struct AssetCollectionOptions
{
	QString resourcesSubdir = QStringLiteral("resources");
	bool rewriteXmlReferences = true;
	bool overwriteExisting = false;
	bool includeNestedResources = true;
	bool writeManifestFile = true;
};

struct AssetCollectionResult
{
	bool success = false;
	QString projectOutputPath;
	QString manifestOutputPath;
	AssetManifest manifest;
	int copiedCount = 0;
	int reusedCount = 0;
	int missingCount = 0;
	int opaqueSkippedCount = 0;
	QStringList warnings;
	QString errorMessage;
};

class MXM_EXPORT ProjectAssetService
{
public:
	static AssetManifest discoverAssets(const QDomDocument& doc, const QString& projectDir = {});
	static AssetManifest discoverFromProjectFile(const QString& projectFilePath, QString* errorOut = nullptr);

	static AssetCollectionResult collectProjectAssets(
		DataFile& dataFile,
		const QString& sourceProjectPath,
		const QString& targetProjectFilePath,
		const AssetCollectionOptions& options = {});

	static bool isSafeLocalReference(const QString& rawRef, const QString& projectDir);
	static QStringList parseSfzSampleReferences(const QString& sfzFilePath);
	static QSet<QString> computeRetainedAssets(const std::vector<AssetManifest>& manifests);

	static QString statusToString(AssetStatus status);
	static AssetStatus statusFromString(const QString& value);
	static QString categoryToString(AssetCategory category);
	static AssetCategory categoryFromString(const QString& value);
};

} // namespace mxm

#endif // MXM_PROJECT_ASSET_SERVICE_H
