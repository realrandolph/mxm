/*
 * ProjectSchema.h - authoritative .mmp project schema registry, validator and exporter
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

#ifndef MXM_PROJECT_SCHEMA_H
#define MXM_PROJECT_SCHEMA_H

#include <QByteArray>
#include <QDomDocument>
#include <QString>
#include <QStringList>
#include <vector>

#include "mxm_export.h"

namespace mxm
{

enum class SchemaAttrType
{
	String,
	Integer,
	Float,
	Bool,
	Enum,
	Path,
	Base64,
	Color
};

struct SchemaAttributeSpec
{
	QString name;
	SchemaAttrType type = SchemaAttrType::String;
	bool required = false;
	QString defaultValue;
	QStringList enumValues;
	bool isAssetReference = false;
	bool isPluginBinaryReference = false;
	QString description;
};

struct SchemaChildSpec
{
	QString elementName;
	int minOccurs = 0;
	int maxOccurs = -1; // -1 for unbounded
};

struct SchemaElementSpec
{
	QString name;
	QString semanticCategory;
	QString description;
	std::vector<SchemaAttributeSpec> attributes;
	std::vector<SchemaChildSpec> children;
	QStringList identityAttributes;
	bool allowUnknownAttributes = true;
	bool allowUnknownChildren = false;
	bool isOpaqueExtension = false;
};

struct SchemaAssetRefSpec
{
	QString elementName;
	QString attributeName;
	QString assetKind;
	bool bundleable = true;
	bool supportsNestedResources = false;
};

struct SchemaValidationIssue
{
	enum class Severity
	{
		Error,
		Warning
	};

	Severity severity = Severity::Error;
	QString path;
	QString code;
	QString message;
};

struct SchemaValidationResult
{
	std::vector<SchemaValidationIssue> issues;

	bool valid() const
	{
		for (const auto& issue : issues)
		{
			if (issue.severity == SchemaValidationIssue::Severity::Error)
			{
				return false;
			}
		}
		return true;
	}
};

class MXM_EXPORT ProjectSchema
{
public:
	static unsigned int formatVersion();
	static QString schemaVersion();
	static const std::vector<SchemaElementSpec>& elements();
	static const SchemaElementSpec* findElement(const QString& name);
	static const std::vector<SchemaAssetRefSpec>& assetReferences();
	static const std::vector<QString>& supportedDataFileTypes();
	static bool isOpaqueExtensionElement(const QString& name);
	static SchemaValidationResult validate(const QDomDocument& doc);
	static QByteArray toJson();
	static QString canonicalizeXml(const QDomDocument& doc);
	static QString installedSchemaPath(const QString& dataDir = {});
};

} // namespace mxm

#endif // MXM_PROJECT_SCHEMA_H
