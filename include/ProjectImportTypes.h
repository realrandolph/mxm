/*
 * ProjectImportTypes.h - headless value types for extensible DAW project import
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

#ifndef MXM_PROJECT_IMPORT_TYPES_H
#define MXM_PROJECT_IMPORT_TYPES_H

#include <QByteArray>
#include <QHash>
#include <QMetaType>
#include <QString>
#include <QStringList>
#include <QVector>
#include <QtGlobal>

namespace mxm
{

enum class ImportDiagnosticSeverity
{
	Info,
	Warning,
	Error
};

enum class ImportDiagnosticCategory
{
	MissingAsset,
	UnavailablePlugin,
	UnsupportedFeature,
	PartialConversion,
	FatalError
};

struct ImportDiagnostic
{
	ImportDiagnosticSeverity severity = ImportDiagnosticSeverity::Warning;
	ImportDiagnosticCategory category = ImportDiagnosticCategory::PartialConversion;
	QString location;
	QString capabilityOrDependency;
	QString detail;
	QString assetKey;
};

struct ImportAssetRequirement
{
	QString key;
	QString originalReference;
	QString displayName;
	QString resolvedSourcePath;
	QString stagedRelativePath;
	bool missing = false;
	bool ambiguous = false;
	QStringList candidatePaths;
};

struct ImportCandidate
{
	QString id;
	QString displayName;
	QString archiveRelativePath;
	qint64 sizeBytes = 0;
};

struct ImportAdapterInfo
{
	QString id;
	QString displayName;
	QStringList fileExtensions;
	QString fileDialogFilter;
};

struct ImportOptions
{
	QString selectedCandidateId;
	QHash<QString, QString> relinkedAssets;
};

struct ImportReport
{
	bool ok = false;
	bool cancelled = false;
	bool fatalError = false;
	QString fatalErrorMessage;

	QString adapterId;
	QString sourcePath;
	QString sourceDisplayName;
	QString sourceVersion;

	QString stagingDir;
	QString assetBaseDir;
	QByteArray nativeProjectXml;

	QVector<ImportDiagnostic> diagnostics;
	QVector<ImportAssetRequirement> assets;

	int countByCategory(ImportDiagnosticCategory cat) const
	{
		int count = 0;
		for (const auto& d : diagnostics)
		{
			if (d.category == cat) { ++count; }
		}
		return count;
	}

	int missingAssetCount() const { return countByCategory(ImportDiagnosticCategory::MissingAsset); }
	int unavailablePluginCount() const { return countByCategory(ImportDiagnosticCategory::UnavailablePlugin); }
	int unsupportedFeatureCount() const { return countByCategory(ImportDiagnosticCategory::UnsupportedFeature); }
	int partialConversionCount() const { return countByCategory(ImportDiagnosticCategory::PartialConversion); }

	bool hasCompatibilityIssues() const
	{
		for (const auto& d : diagnostics)
		{
			if (d.severity == ImportDiagnosticSeverity::Warning || d.severity == ImportDiagnosticSeverity::Error)
			{
				return true;
			}
		}
		for (const auto& a : assets)
		{
			if (a.missing || a.ambiguous)
			{
				return true;
			}
		}
		return false;
	}
};

} // namespace mxm

Q_DECLARE_METATYPE(mxm::ImportDiagnosticSeverity)
Q_DECLARE_METATYPE(mxm::ImportDiagnosticCategory)
Q_DECLARE_METATYPE(mxm::ImportDiagnostic)
Q_DECLARE_METATYPE(mxm::ImportAssetRequirement)
Q_DECLARE_METATYPE(mxm::ImportCandidate)
Q_DECLARE_METATYPE(mxm::ImportAdapterInfo)
Q_DECLARE_METATYPE(mxm::ImportOptions)
Q_DECLARE_METATYPE(mxm::ImportReport)

#endif // MXM_PROJECT_IMPORT_TYPES_H
