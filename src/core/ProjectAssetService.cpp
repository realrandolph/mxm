/*
 * ProjectAssetService.cpp - shared core service for project asset discovery,
 *                           validation, manifests, transactional collection, and retention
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

#include "ProjectAssetService.h"

#include <algorithm>
#include <map>

#include <QCryptographicHash>
#include <QDir>
#include <QDomElement>
#include <QDomNode>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QRegularExpression>
#include <QSaveFile>
#include <QTemporaryDir>
#include <QTextStream>

#include "DataFile.h"
#include "PathUtil.h"
#include "ProjectSchema.h"
#include "WorkstationPaths.h"

namespace mxm
{

namespace
{

QString computeSha256HexForBytes(const QByteArray& bytes)
{
	return QString::fromLatin1(QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex());
}

QString computeSha256HexForFile(const QString& filePath)
{
	QFile file(filePath);
	if (!file.open(QIODevice::ReadOnly))
	{
		return {};
	}
	QCryptographicHash hash(QCryptographicHash::Sha256);
	if (!hash.addData(&file))
	{
		return {};
	}
	return QString::fromLatin1(hash.result().toHex());
}

bool startsWithLocalPrefix(const QString& rawRef)
{
	const QString localPrefix = PathUtil::basePrefix(PathUtil::Base::LocalDir);
	return !localPrefix.isEmpty() && rawRef.startsWith(localPrefix, Qt::CaseInsensitive);
}

QString normalizeSlashes(QString path)
{
	path.replace(QLatin1Char('\\'), QLatin1Char('/'));
	return path;
}

bool isDriveAbsolutePath(const QString& path)
{
	return path.size() >= 2 && path[0].isLetter() && path[1] == QLatin1Char(':');
}

bool containsParentTraversal(const QString& relativePath)
{
	const QString normalized = normalizeSlashes(relativePath);
	const QStringList parts = normalized.split(QLatin1Char('/'), Qt::SkipEmptyParts);
	for (const QString& part : parts)
	{
		if (part == QStringLiteral(".."))
		{
			return true;
		}
	}
	return false;
}

bool isPathWithinDirectory(const QString& candidatePath, const QString& baseDirPath)
{
	const QString cleanBase = QDir::cleanPath(normalizeSlashes(baseDirPath));
	const QString cleanCand = QDir::cleanPath(normalizeSlashes(candidatePath));
	if (cleanBase.isEmpty() || cleanCand.isEmpty())
	{
		return false;
	}
	const QString prefix = cleanBase.endsWith(QLatin1Char('/')) ? cleanBase : (cleanBase + QLatin1Char('/'));
#ifdef Q_OS_WIN
	return cleanCand.startsWith(prefix, Qt::CaseInsensitive)
		|| cleanCand.compare(cleanBase, Qt::CaseInsensitive) == 0;
#else
	return cleanCand.startsWith(prefix, Qt::CaseSensitive)
		|| cleanCand.compare(cleanBase, Qt::CaseSensitive) == 0;
#endif
}

QString canonicalComparisonKey(const QString& path)
{
	if (path.isEmpty())
	{
		return {};
	}
	QFileInfo fi(path);
	QString resolved = fi.canonicalFilePath();
	if (resolved.isEmpty())
	{
		resolved = QDir::cleanPath(fi.absoluteFilePath());
	}
	return WorkstationPaths::canonicalDedupeKey(resolved);
}

AssetCategory categoryForSchemaRef(const SchemaAssetRefSpec& spec)
{
	if (!spec.bundleable || spec.assetKind == QStringLiteral("vst2_binary"))
	{
		return AssetCategory::PluginOpaque;
	}
	if (spec.assetKind == QStringLiteral("soundfont"))
	{
		return AssetCategory::SoundFont;
	}
	if (spec.assetKind == QStringLiteral("gigasampler")
		|| spec.assetKind == QStringLiteral("gus_patch")
		|| spec.assetKind == QStringLiteral("wavetable"))
	{
		return AssetCategory::InstrumentResource;
	}
	if (spec.assetKind == QStringLiteral("audio_sample"))
	{
		return AssetCategory::AudioSample;
	}
	return AssetCategory::Other;
}

QString buildAssetId(const QString& xmlPath, const QString& attributeName, const QString& suffix = {})
{
	QString base = attributeName.isEmpty() ? xmlPath : (xmlPath + QStringLiteral("/@") + attributeName);
	if (!suffix.isEmpty())
	{
		base += QStringLiteral("#") + suffix;
	}
	return base;
}

QString stripQuotes(QString s)
{
	s = s.trimmed();
	if (s.size() >= 2
		&& ((s.startsWith(QLatin1Char('"')) && s.endsWith(QLatin1Char('"')))
			|| (s.startsWith(QLatin1Char('\'')) && s.endsWith(QLatin1Char('\'')))))
	{
		s = s.mid(1, s.size() - 2).trimmed();
	}
	return s;
}

QString normalizeSubdir(const QString& rawSubdir)
{
	QString subdir = normalizeSlashes(rawSubdir).trimmed();
	while (subdir.startsWith(QLatin1Char('/')))
	{
		subdir.remove(0, 1);
	}
	while (subdir.endsWith(QLatin1Char('/')))
	{
		subdir.chop(1);
	}
	if (subdir.isEmpty() || containsParentTraversal(subdir) || isDriveAbsolutePath(subdir))
	{
		return {};
	}
	return subdir;
}

QString resolveBundleablePath(const QString& rawRef, const QString& projectDir, bool* usedLocalOut, bool* unsafeLocalOut)
{
	*usedLocalOut = false;
	*unsafeLocalOut = false;

	if (startsWithLocalPrefix(rawRef))
	{
		*usedLocalOut = true;
		if (!ProjectAssetService::isSafeLocalReference(rawRef, projectDir))
		{
			*unsafeLocalOut = true;
			return {};
		}
		if (projectDir.isEmpty())
		{
			return {};
		}
		const QString rel = normalizeSlashes(PathUtil::stripPrefix(rawRef));
		const QString candidate = QDir::cleanPath(QDir(projectDir).absoluteFilePath(rel));
		if (QFileInfo(candidate).isFile())
		{
			return candidate;
		}
		return {};
	}

	QString candidate = PathUtil::toAbsolute(rawRef);
	if (!candidate.isEmpty() && QFileInfo(candidate).isFile())
	{
		return QDir::cleanPath(QFileInfo(candidate).absoluteFilePath());
	}

	if (!projectDir.isEmpty())
	{
		const QString normalizedRaw = normalizeSlashes(rawRef);
		if (!QDir::isAbsolutePath(normalizedRaw) && !isDriveAbsolutePath(normalizedRaw)
			&& !containsParentTraversal(normalizedRaw))
		{
			const QString relativeCandidate = QDir::cleanPath(QDir(projectDir).absoluteFilePath(normalizedRaw));
			if (QFileInfo(relativeCandidate).isFile())
			{
				return relativeCandidate;
			}
		}
	}

	// Read-only fallback against WorkstationPaths sample roots. Never writes to
	// or claims these workstation directories as project-owned.
	const QString stripped = normalizeSlashes(PathUtil::stripPrefix(rawRef));
	if (!stripped.isEmpty() && !containsParentTraversal(stripped))
	{
		const QString baseName = QFileInfo(stripped).fileName();
		const QStringList sampleRoots = WorkstationPaths::instance().resolvedPaths(LibraryCategory::Samples, true);
		for (const QString& root : sampleRoots)
		{
			const QString fullCandidate = QDir::cleanPath(QDir(root).absoluteFilePath(stripped));
			if (isPathWithinDirectory(fullCandidate, root) && QFileInfo(fullCandidate).isFile())
			{
				return fullCandidate;
			}
			if (!baseName.isEmpty() && baseName != stripped)
			{
				const QString byNameCandidate = QDir::cleanPath(QDir(root).absoluteFilePath(baseName));
				if (isPathWithinDirectory(byNameCandidate, root) && QFileInfo(byNameCandidate).isFile())
				{
					return byNameCandidate;
				}
			}
		}
	}

	return {};
}

QString allocateUniqueRelPath(const QString& desiredRelPath, const QSet<QString>& usedRelPaths)
{
	const QString normalized = normalizeSlashes(desiredRelPath);
	if (!usedRelPaths.contains(normalized.toLower()))
	{
		return normalized;
	}

	const QFileInfo fi(normalized);
	const QString dir = fi.path();
	const QString baseName = fi.completeBaseName();
	const QString ext = fi.suffix();

	for (int counter = 1; counter < 100000; ++counter)
	{
		const QString candidateName = ext.isEmpty()
			? QStringLiteral("%1-%2").arg(baseName).arg(counter)
			: QStringLiteral("%1-%2.%3").arg(baseName).arg(counter).arg(ext);
		const QString candidate = (dir.isEmpty() || dir == QStringLiteral("."))
			? candidateName
			: (dir + QLatin1Char('/') + candidateName);
		if (!usedRelPaths.contains(candidate.toLower()))
		{
			return candidate;
		}
	}
	return normalized;
}

bool copyFileExact(const QString& srcPath, const QString& dstPath, QString* errorOut)
{
	const QFileInfo dstInfo(dstPath);
	if (!QDir().mkpath(dstInfo.absolutePath()))
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("Could not create folder: %1").arg(dstInfo.absolutePath());
		}
		return false;
	}
	if (QFile::exists(dstPath) && !QFile::remove(dstPath))
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("Could not replace staged file: %1").arg(dstPath);
		}
		return false;
	}
	if (!QFile::copy(srcPath, dstPath))
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("Could not copy asset from '%1' to '%2'.").arg(srcPath, dstPath);
		}
		return false;
	}
	return true;
}

void discoverElementRecursive(
	const QDomElement& elem,
	const QString& xmlPath,
	const QString& projectDir,
	const std::multimap<QString, SchemaAssetRefSpec>& refIndex,
	std::vector<AssetEntry>& outEntries)
{
	const QString tag = elem.tagName();

	if (ProjectSchema::isOpaqueExtensionElement(tag))
	{
		AssetEntry entry;
		entry.id = buildAssetId(xmlPath, {});
		entry.elementName = tag;
		entry.xmlPath = xmlPath;
		entry.status = AssetStatus::ExternalPluginOpaque;
		entry.category = AssetCategory::PluginOpaque;
		entry.detail = QStringLiteral(
			"Plugin-managed state (%1) may reference external files that are not automatically portable.")
			.arg(tag);
		outEntries.push_back(std::move(entry));
	}

	const auto range = refIndex.equal_range(tag);
	for (auto it = range.first; it != range.second; ++it)
	{
		const SchemaAssetRefSpec& spec = it->second;
		const QString rawRef = elem.attribute(spec.attributeName);

		if (rawRef.isEmpty())
		{
			// Check for embedded Base64 audio payloads.
			if (tag == QStringLiteral("sampleclip") && spec.attributeName == QStringLiteral("src"))
			{
				const QString dataAttr = elem.attribute(QStringLiteral("data"));
				if (!dataAttr.isEmpty())
				{
					const QByteArray decoded = QByteArray::fromBase64(dataAttr.toLatin1());
					AssetEntry entry;
					entry.id = buildAssetId(xmlPath, QStringLiteral("data"));
					entry.elementName = tag;
					entry.attributeName = QStringLiteral("data");
					entry.xmlPath = xmlPath;
					entry.status = AssetStatus::Embedded;
					entry.category = AssetCategory::Recording;
					entry.fileSizeBytes = decoded.size();
					entry.sha256Hex = computeSha256HexForBytes(decoded);
					entry.detail = QStringLiteral("Embedded audio data stored directly in the project file.");
					outEntries.push_back(std::move(entry));
				}
			}
			else if ((tag == QStringLiteral("audiofileprocessor") || tag == QStringLiteral("slicert"))
				&& spec.attributeName == QStringLiteral("src"))
			{
				const QString sampleDataAttr = elem.attribute(QStringLiteral("sampledata"));
				if (!sampleDataAttr.isEmpty())
				{
					const QByteArray decoded = QByteArray::fromBase64(sampleDataAttr.toLatin1());
					AssetEntry entry;
					entry.id = buildAssetId(xmlPath, QStringLiteral("sampledata"));
					entry.elementName = tag;
					entry.attributeName = QStringLiteral("sampledata");
					entry.xmlPath = xmlPath;
					entry.status = AssetStatus::Embedded;
					entry.category = AssetCategory::AudioSample;
					entry.fileSizeBytes = decoded.size();
					entry.sha256Hex = computeSha256HexForBytes(decoded);
					entry.detail = QStringLiteral("Embedded sample data stored directly in the project file.");
					outEntries.push_back(std::move(entry));
				}
			}
			continue;
		}

		AssetEntry entry;
		entry.id = buildAssetId(xmlPath, spec.attributeName);
		entry.elementName = tag;
		entry.attributeName = spec.attributeName;
		entry.xmlPath = xmlPath;
		entry.rawReference = rawRef;
		entry.category = categoryForSchemaRef(spec);

		if (!spec.bundleable)
		{
			if (startsWithLocalPrefix(rawRef))
			{
				entry.status = AssetStatus::UnsafePath;
				entry.detail = QStringLiteral("Plugin binary references cannot use local project paths.");
			}
			else
			{
				entry.status = AssetStatus::ExternalPluginOpaque;
				entry.detail = QStringLiteral("External plugin binary is managed by the workstation, not the project.");
			}
			outEntries.push_back(std::move(entry));
			continue;
		}

		bool usedLocal = false;
		bool unsafeLocal = false;
		const QString resolvedPath = resolveBundleablePath(rawRef, projectDir, &usedLocal, &unsafeLocal);
		if (unsafeLocal)
		{
			entry.status = AssetStatus::UnsafePath;
			entry.detail = QStringLiteral("Local project reference escapes the project folder or uses an invalid path.");
			outEntries.push_back(std::move(entry));
			continue;
		}

		if (resolvedPath.isEmpty())
		{
			entry.status = AssetStatus::Missing;
			entry.detail = QStringLiteral("Referenced asset file could not be found.");
			outEntries.push_back(std::move(entry));
			continue;
		}

		const QFileInfo fi(resolvedPath);
		entry.status = AssetStatus::Resolved;
		entry.resolvedAbsolutePath = resolvedPath;
		entry.fileSizeBytes = fi.size();
		entry.sha256Hex = computeSha256HexForFile(resolvedPath);
		if (usedLocal && !projectDir.isEmpty() && isPathWithinDirectory(resolvedPath, projectDir))
		{
			entry.portableRelativePath = normalizeSlashes(QDir(projectDir).relativeFilePath(resolvedPath));
			entry.detail = QStringLiteral("Portable local asset.");
		}
		else
		{
			entry.detail = QStringLiteral("External asset outside this project folder.");
		}

		const bool isSfz = resolvedPath.endsWith(QStringLiteral(".sfz"), Qt::CaseInsensitive);
		outEntries.push_back(std::move(entry));

		if (isSfz)
		{
			const QDir sfzDir = fi.dir();
			const QStringList nestedRefs = ProjectAssetService::parseSfzSampleReferences(resolvedPath);
			int nestedIndex = 0;
			for (const QString& nestedPath : nestedRefs)
			{
				++nestedIndex;
				AssetEntry nested;
				nested.id = buildAssetId(xmlPath, spec.attributeName, QStringLiteral("sfz-%1").arg(nestedIndex));
				nested.elementName = tag;
				nested.attributeName = spec.attributeName;
				nested.xmlPath = xmlPath;
				nested.rawReference = normalizeSlashes(sfzDir.relativeFilePath(nestedPath));
				nested.category = AssetCategory::NestedResource;

				const QFileInfo nestedInfo(nestedPath);
				if (nestedInfo.isFile())
				{
					nested.status = AssetStatus::Resolved;
					nested.resolvedAbsolutePath = QDir::cleanPath(nestedInfo.absoluteFilePath());
					nested.fileSizeBytes = nestedInfo.size();
					nested.sha256Hex = computeSha256HexForFile(nested.resolvedAbsolutePath);
					if (usedLocal && !projectDir.isEmpty() && isPathWithinDirectory(nested.resolvedAbsolutePath, projectDir))
					{
						nested.portableRelativePath = normalizeSlashes(
							QDir(projectDir).relativeFilePath(nested.resolvedAbsolutePath));
						nested.detail = QStringLiteral("Nested SFZ resource inside the project folder.");
					}
					else
					{
						nested.detail = QStringLiteral("Nested SFZ resource outside the project folder.");
					}
				}
				else
				{
					nested.status = AssetStatus::Missing;
					nested.resolvedAbsolutePath = QDir::cleanPath(nestedPath);
					nested.detail = QStringLiteral("Nested SFZ sample file could not be found.");
				}
				outEntries.push_back(std::move(nested));
			}
		}
	}

	std::map<QString, int> childCounts;
	for (QDomNode node = elem.firstChild(); !node.isNull(); node = node.nextSibling())
	{
		if (!node.isElement())
		{
			continue;
		}
		const QDomElement childElem = node.toElement();
		const QString childTag = childElem.tagName();
		const int idx = childCounts[childTag]++;
		const QString childPath = QStringLiteral("%1/%2[%3]").arg(xmlPath, childTag).arg(idx);
		discoverElementRecursive(childElem, childPath, projectDir, refIndex, outEntries);
	}
}

void rewriteElementRecursive(
	QDomElement elem,
	const QString& sourceDir,
	const QString& resourcesSubdir,
	const std::multimap<QString, SchemaAssetRefSpec>& refIndex,
	const QMap<QString, QString>& sourceKeyToTargetRel)
{
	const QString tag = elem.tagName();
	const auto range = refIndex.equal_range(tag);
	for (auto it = range.first; it != range.second; ++it)
	{
		const SchemaAssetRefSpec& spec = it->second;
		if (!spec.bundleable)
		{
			continue;
		}
		const QString rawRef = elem.attribute(spec.attributeName);
		if (rawRef.isEmpty())
		{
			continue;
		}
		bool usedLocal = false;
		bool unsafeLocal = false;
		const QString resolvedPath = resolveBundleablePath(rawRef, sourceDir, &usedLocal, &unsafeLocal);
		if (unsafeLocal || resolvedPath.isEmpty())
		{
			continue;
		}
		const QString key = canonicalComparisonKey(resolvedPath);
		const auto mapIt = sourceKeyToTargetRel.constFind(key);
		if (mapIt != sourceKeyToTargetRel.constEnd())
		{
			const QString localRef = PathUtil::basePrefix(PathUtil::Base::LocalDir)
				+ resourcesSubdir + QLatin1Char('/') + mapIt.value();
			elem.setAttribute(spec.attributeName, localRef);
		}
	}

	for (QDomNode node = elem.firstChild(); !node.isNull(); node = node.nextSibling())
	{
		if (node.isElement())
		{
			rewriteElementRecursive(node.toElement(), sourceDir, resourcesSubdir, refIndex, sourceKeyToTargetRel);
		}
	}
}

bool writeXmlProjectAtomically(const QDomDocument& doc, const QString& targetPath, QString* errorOut)
{
	const QFileInfo fi(targetPath);
	if (!QDir().mkpath(fi.absolutePath()))
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("Could not create project output folder: %1").arg(fi.absolutePath());
		}
		return false;
	}

	QSaveFile saveFile(targetPath);
	if (!saveFile.open(QIODevice::WriteOnly | QIODevice::Truncate))
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("Could not open project file for writing: %1").arg(targetPath);
		}
		return false;
	}

	const QString ext = fi.suffix().toLower();
	if (ext == QStringLiteral("mmpz") || ext == QStringLiteral("xptz"))
	{
		QString xml;
		QTextStream ts(&xml);
		doc.save(ts, 2);
		saveFile.write(qCompress(xml.toUtf8()));
	}
	else
	{
		QTextStream ts(&saveFile);
		doc.save(ts, 2);
	}

	if (!saveFile.commit())
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("Failed to finish writing project file: %1").arg(targetPath);
		}
		return false;
	}
	return true;
}

bool writeBytesAtomically(const QString& targetPath, const QByteArray& data, QString* errorOut)
{
	const QFileInfo fi(targetPath);
	if (!QDir().mkpath(fi.absolutePath()))
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("Could not create folder: %1").arg(fi.absolutePath());
		}
		return false;
	}
	QSaveFile saveFile(targetPath);
	if (!saveFile.open(QIODevice::WriteOnly | QIODevice::Truncate))
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("Could not open file for writing: %1").arg(targetPath);
		}
		return false;
	}
	if (saveFile.write(data) != data.size())
	{
		saveFile.cancelWriting();
		if (errorOut)
		{
			*errorOut = QStringLiteral("Failed writing data to: %1").arg(targetPath);
		}
		return false;
	}
	if (!saveFile.commit())
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("Failed to finalize file: %1").arg(targetPath);
		}
		return false;
	}
	return true;
}

} // namespace

bool AssetManifest::isPortable() const
{
	return missingCount() == 0 && unsafeCount() == 0 && externalCount() == 0;
}

int AssetManifest::missingCount() const
{
	int count = 0;
	for (const AssetEntry& entry : entries)
	{
		if (entry.status == AssetStatus::Missing)
		{
			++count;
		}
	}
	return count;
}

int AssetManifest::unsafeCount() const
{
	int count = 0;
	for (const AssetEntry& entry : entries)
	{
		if (entry.status == AssetStatus::UnsafePath)
		{
			++count;
		}
	}
	return count;
}

int AssetManifest::opaquePluginCount() const
{
	int count = 0;
	for (const AssetEntry& entry : entries)
	{
		if (entry.status == AssetStatus::ExternalPluginOpaque)
		{
			++count;
		}
	}
	return count;
}

int AssetManifest::externalCount() const
{
	int count = 0;
	for (const AssetEntry& entry : entries)
	{
		if (entry.status == AssetStatus::Resolved && entry.portableRelativePath.isEmpty())
		{
			++count;
		}
	}
	return count;
}

QByteArray AssetManifest::toJson() const
{
	QJsonObject root;
	root.insert(QStringLiteral("formatVersion"), static_cast<int>(formatVersion));
	root.insert(QStringLiteral("portable"), isPortable());
	root.insert(QStringLiteral("projectFilePath"), projectFilePath);
	root.insert(QStringLiteral("schemaVersion"), schemaVersion);

	QJsonArray entriesArray;
	for (const AssetEntry& entry : entries)
	{
		QJsonObject obj;
		obj.insert(QStringLiteral("attributeName"), entry.attributeName);
		obj.insert(QStringLiteral("category"), ProjectAssetService::categoryToString(entry.category));
		obj.insert(QStringLiteral("detail"), entry.detail);
		obj.insert(QStringLiteral("elementName"), entry.elementName);
		obj.insert(QStringLiteral("fileSizeBytes"), static_cast<qint64>(entry.fileSizeBytes));
		obj.insert(QStringLiteral("id"), entry.id);
		obj.insert(QStringLiteral("portableRelativePath"), entry.portableRelativePath);
		obj.insert(QStringLiteral("rawReference"), entry.rawReference);
		obj.insert(QStringLiteral("resolvedAbsolutePath"), entry.resolvedAbsolutePath);
		obj.insert(QStringLiteral("sha256Hex"), entry.sha256Hex);
		obj.insert(QStringLiteral("status"), ProjectAssetService::statusToString(entry.status));
		obj.insert(QStringLiteral("xmlPath"), entry.xmlPath);
		entriesArray.append(obj);
	}
	root.insert(QStringLiteral("entries"), entriesArray);

	QByteArray json = QJsonDocument(root).toJson(QJsonDocument::Indented);
	if (!json.endsWith('\n'))
	{
		json.append('\n');
	}
	return json;
}

std::optional<AssetManifest> AssetManifest::fromJson(const QByteArray& json)
{
	QJsonParseError err{};
	const QJsonDocument doc = QJsonDocument::fromJson(json, &err);
	if (err.error != QJsonParseError::NoError || !doc.isObject())
	{
		return std::nullopt;
	}

	const QJsonObject root = doc.object();
	AssetManifest manifest;
	manifest.projectFilePath = root.value(QStringLiteral("projectFilePath")).toString();
	manifest.schemaVersion = root.value(QStringLiteral("schemaVersion")).toString();
	const int fmtVer = root.value(QStringLiteral("formatVersion")).toInt(0);
	manifest.formatVersion = fmtVer >= 0 ? static_cast<unsigned int>(fmtVer) : 0u;

	const QJsonValue entriesVal = root.value(QStringLiteral("entries"));
	if (!entriesVal.isUndefined() && !entriesVal.isArray())
	{
		return std::nullopt;
	}

	const QJsonArray entriesArray = entriesVal.toArray();
	manifest.entries.reserve(static_cast<std::size_t>(entriesArray.size()));
	for (const QJsonValue& item : entriesArray)
	{
		if (!item.isObject())
		{
			return std::nullopt;
		}
		const QJsonObject obj = item.toObject();
		AssetEntry entry;
		entry.id = obj.value(QStringLiteral("id")).toString();
		entry.elementName = obj.value(QStringLiteral("elementName")).toString();
		entry.attributeName = obj.value(QStringLiteral("attributeName")).toString();
		entry.xmlPath = obj.value(QStringLiteral("xmlPath")).toString();
		entry.rawReference = obj.value(QStringLiteral("rawReference")).toString();
		entry.resolvedAbsolutePath = obj.value(QStringLiteral("resolvedAbsolutePath")).toString();
		entry.portableRelativePath = obj.value(QStringLiteral("portableRelativePath")).toString();
		entry.status = ProjectAssetService::statusFromString(obj.value(QStringLiteral("status")).toString());
		entry.category = ProjectAssetService::categoryFromString(obj.value(QStringLiteral("category")).toString());
		entry.fileSizeBytes = obj.value(QStringLiteral("fileSizeBytes")).toVariant().toLongLong();
		entry.sha256Hex = obj.value(QStringLiteral("sha256Hex")).toString();
		entry.detail = obj.value(QStringLiteral("detail")).toString();
		manifest.entries.push_back(std::move(entry));
	}

	return manifest;
}

QString ProjectAssetService::statusToString(AssetStatus status)
{
	switch (status)
	{
	case AssetStatus::Resolved: return QStringLiteral("resolved");
	case AssetStatus::Missing: return QStringLiteral("missing");
	case AssetStatus::UnsafePath: return QStringLiteral("unsafe_path");
	case AssetStatus::ExternalPluginOpaque: return QStringLiteral("external_plugin_opaque");
	case AssetStatus::Embedded: return QStringLiteral("embedded");
	}
	return QStringLiteral("missing");
}

AssetStatus ProjectAssetService::statusFromString(const QString& value)
{
	if (value == QStringLiteral("resolved")) { return AssetStatus::Resolved; }
	if (value == QStringLiteral("missing")) { return AssetStatus::Missing; }
	if (value == QStringLiteral("unsafe_path")) { return AssetStatus::UnsafePath; }
	if (value == QStringLiteral("external_plugin_opaque")) { return AssetStatus::ExternalPluginOpaque; }
	if (value == QStringLiteral("embedded")) { return AssetStatus::Embedded; }
	return AssetStatus::Missing;
}

QString ProjectAssetService::categoryToString(AssetCategory category)
{
	switch (category)
	{
	case AssetCategory::AudioSample: return QStringLiteral("audio_sample");
	case AssetCategory::Recording: return QStringLiteral("recording");
	case AssetCategory::SoundFont: return QStringLiteral("soundfont");
	case AssetCategory::InstrumentResource: return QStringLiteral("instrument_resource");
	case AssetCategory::NestedResource: return QStringLiteral("nested_resource");
	case AssetCategory::PluginOpaque: return QStringLiteral("plugin_opaque");
	case AssetCategory::Other: return QStringLiteral("other");
	}
	return QStringLiteral("other");
}

AssetCategory ProjectAssetService::categoryFromString(const QString& value)
{
	if (value == QStringLiteral("audio_sample")) { return AssetCategory::AudioSample; }
	if (value == QStringLiteral("recording")) { return AssetCategory::Recording; }
	if (value == QStringLiteral("soundfont")) { return AssetCategory::SoundFont; }
	if (value == QStringLiteral("instrument_resource")) { return AssetCategory::InstrumentResource; }
	if (value == QStringLiteral("nested_resource")) { return AssetCategory::NestedResource; }
	if (value == QStringLiteral("plugin_opaque")) { return AssetCategory::PluginOpaque; }
	return AssetCategory::Other;
}

bool ProjectAssetService::isSafeLocalReference(const QString& rawRef, const QString& projectDir)
{
	if (!startsWithLocalPrefix(rawRef) || rawRef.contains(QChar(0)))
	{
		return false;
	}
	const QString rel = normalizeSlashes(PathUtil::stripPrefix(rawRef)).trimmed();
	if (rel.isEmpty() || rel.startsWith(QLatin1Char('/')) || isDriveAbsolutePath(rel) || QDir::isAbsolutePath(rel))
	{
		return false;
	}
	if (containsParentTraversal(rel))
	{
		return false;
	}
	if (projectDir.isEmpty())
	{
		return true;
	}

	const QDir baseDir(projectDir);
	const QString cleanBase = QDir::cleanPath(baseDir.absolutePath());
	const QString cleanTarget = QDir::cleanPath(baseDir.absoluteFilePath(rel));
	if (!isPathWithinDirectory(cleanTarget, cleanBase))
	{
		return false;
	}

	// Prevent symlink escapes when both the directory and target exist.
	const QString canonBase = QFileInfo(cleanBase).canonicalFilePath();
	const QString canonTarget = QFileInfo(cleanTarget).canonicalFilePath();
	if (!canonBase.isEmpty() && !canonTarget.isEmpty() && !isPathWithinDirectory(canonTarget, canonBase))
	{
		return false;
	}

	return true;
}

QStringList ProjectAssetService::parseSfzSampleReferences(const QString& sfzFilePath)
{
	QFile file(sfzFilePath);
	if (!file.open(QIODevice::ReadOnly | QIODevice::Text))
	{
		return {};
	}

	const QDir sfzDir = QFileInfo(sfzFilePath).dir();
	QString defaultPath;
	QStringList results;
	QSet<QString> seenKeys;

	static const QRegularExpression nextOpcodeRx(QStringLiteral("\\s+[A-Za-z_][A-Za-z0-9_]*="));
	static const QRegularExpression defaultPathRx(QStringLiteral("(?:^|\\s)default_path="));
	static const QRegularExpression sampleRx(QStringLiteral("(?:^|\\s)sample="));

	auto extractOpcodeValue = [](const QString& line, qsizetype valueStart) -> QString
	{
		const QString tail = line.mid(valueStart);
		const QRegularExpressionMatch nextMatch = nextOpcodeRx.match(tail);
		const QString rawVal = nextMatch.hasMatch() ? tail.left(nextMatch.capturedStart()) : tail;
		return normalizeSlashes(stripQuotes(rawVal));
	};

	QTextStream in(&file);
	while (!in.atEnd())
	{
		QString line = in.readLine();
		const int commentIdx = line.indexOf(QStringLiteral("//"));
		if (commentIdx >= 0)
		{
			line = line.left(commentIdx);
		}
		line = line.trimmed();
		if (line.isEmpty())
		{
			continue;
		}

		const QRegularExpressionMatch dpMatch = defaultPathRx.match(line);
		if (dpMatch.hasMatch())
		{
			defaultPath = extractOpcodeValue(line, dpMatch.capturedEnd());
			if (!defaultPath.isEmpty() && !defaultPath.endsWith(QLatin1Char('/')))
			{
				defaultPath.append(QLatin1Char('/'));
			}
		}

		const QRegularExpressionMatch sampleMatch = sampleRx.match(line);
		if (sampleMatch.hasMatch())
		{
			const QString rawSample = extractOpcodeValue(line, sampleMatch.capturedEnd());
			if (rawSample.isEmpty() || rawSample.startsWith(QLatin1Char('*')))
			{
				continue;
			}
			QString combined = rawSample;
			if (!QDir::isAbsolutePath(combined) && !isDriveAbsolutePath(combined) && !defaultPath.isEmpty())
			{
				combined = defaultPath + combined;
			}
			const QString resolved = QDir::cleanPath(
				(QDir::isAbsolutePath(combined) || isDriveAbsolutePath(combined))
					? combined
					: sfzDir.absoluteFilePath(combined));
			const QString key = canonicalComparisonKey(resolved);
			if (!seenKeys.contains(key))
			{
				seenKeys.insert(key);
				results.append(resolved);
			}
		}
	}

	return results;
}

AssetManifest ProjectAssetService::discoverAssets(const QDomDocument& doc, const QString& projectDir)
{
	AssetManifest manifest;
	manifest.schemaVersion = ProjectSchema::schemaVersion();
	manifest.formatVersion = ProjectSchema::formatVersion();

	const QDomElement root = doc.documentElement();
	if (root.isNull())
	{
		return manifest;
	}

	std::multimap<QString, SchemaAssetRefSpec> refIndex;
	for (const SchemaAssetRefSpec& spec : ProjectSchema::assetReferences())
	{
		refIndex.emplace(spec.elementName, spec);
	}

	discoverElementRecursive(root, QStringLiteral("/") + root.tagName(), projectDir, refIndex, manifest.entries);
	return manifest;
}

AssetManifest ProjectAssetService::discoverFromProjectFile(const QString& projectFilePath, QString* errorOut)
{
	const QFileInfo fi(projectFilePath);
	if (!fi.isFile())
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("Project file does not exist: %1").arg(projectFilePath);
		}
		return {};
	}

	DataFile dataFile(fi.absoluteFilePath());
	if (dataFile.documentElement().isNull())
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("Could not parse project file: %1").arg(projectFilePath);
		}
		return {};
	}

	AssetManifest manifest = discoverAssets(dataFile, fi.absolutePath());
	manifest.projectFilePath = fi.absoluteFilePath();
	return manifest;
}

AssetCollectionResult ProjectAssetService::collectProjectAssets(
	DataFile& dataFile,
	const QString& sourceProjectPath,
	const QString& targetProjectFilePath,
	const AssetCollectionOptions& options)
{
	AssetCollectionResult result;

	if (targetProjectFilePath.trimmed().isEmpty())
	{
		result.errorMessage = QStringLiteral("Target project file path is empty.");
		return result;
	}

	const QString resourcesSubdir = normalizeSubdir(options.resourcesSubdir);
	if (resourcesSubdir.isEmpty())
	{
		result.errorMessage = QStringLiteral("Invalid resources subfolder name: %1").arg(options.resourcesSubdir);
		return result;
	}

	const QFileInfo targetInfo(targetProjectFilePath);
	const QString targetDir = targetInfo.absolutePath();
	const QString targetPath = targetInfo.absoluteFilePath();
	if (!QDir().mkpath(targetDir))
	{
		result.errorMessage = QStringLiteral("Could not create target folder: %1").arg(targetDir);
		return result;
	}

	const QString sourceDir = sourceProjectPath.isEmpty()
		? QString()
		: QFileInfo(sourceProjectPath).absolutePath();

	// Work on a cloned DOM so dataFile is never partially mutated on failure.
	QDomDocument workDoc = dataFile.cloneNode(true).toDocument();
	if (workDoc.documentElement().isNull())
	{
		result.errorMessage = QStringLiteral("Project document is empty.");
		return result;
	}

	const AssetManifest sourceManifest = discoverAssets(workDoc, sourceDir);

	QTemporaryDir stagingDir(targetDir + QStringLiteral("/.mxm-collect-XXXXXX"));
	if (!stagingDir.isValid())
	{
		result.errorMessage = QStringLiteral("Could not create temporary staging folder in: %1").arg(targetDir);
		return result;
	}

	QMap<QString, QString> shaToRelPath;
	QMap<QString, QString> sourceKeyToTargetRel;
	QSet<QString> usedRelPaths;
	QStringList stagedRelPaths;

	for (const AssetEntry& entry : sourceManifest.entries)
	{
		if (entry.category == AssetCategory::NestedResource)
		{
			continue; // Handled alongside its parent SFZ entry.
		}

		switch (entry.status)
		{
		case AssetStatus::Embedded:
			continue;
		case AssetStatus::UnsafePath:
			result.warnings.append(QStringLiteral("Skipped unsafe path (%1): %2").arg(entry.xmlPath, entry.rawReference));
			continue;
		case AssetStatus::Missing:
			++result.missingCount;
			result.warnings.append(QStringLiteral("Missing asset (%1): %2").arg(entry.xmlPath, entry.rawReference));
			continue;
		case AssetStatus::ExternalPluginOpaque:
			++result.opaqueSkippedCount;
			result.warnings.append(entry.detail.isEmpty()
				? QStringLiteral("Plugin-managed state skipped: %1").arg(entry.elementName)
				: entry.detail);
			continue;
		case AssetStatus::Resolved:
			break;
		}

		const QString sourceKey = canonicalComparisonKey(entry.resolvedAbsolutePath);
		if (sourceKeyToTargetRel.contains(sourceKey))
		{
			++result.reusedCount;
			continue;
		}

		const bool isSfz = entry.resolvedAbsolutePath.endsWith(QStringLiteral(".sfz"), Qt::CaseInsensitive);
		if (!isSfz && !entry.sha256Hex.isEmpty() && shaToRelPath.contains(entry.sha256Hex))
		{
			sourceKeyToTargetRel.insert(sourceKey, shaToRelPath.value(entry.sha256Hex));
			++result.reusedCount;
			continue;
		}

		const QFileInfo srcInfo(entry.resolvedAbsolutePath);
		QString relPath;
		if (isSfz)
		{
			const QString baseFolder = allocateUniqueRelPath(srcInfo.completeBaseName(), usedRelPaths);
			usedRelPaths.insert(baseFolder.toLower());
			relPath = normalizeSlashes(baseFolder + QLatin1Char('/') + srcInfo.fileName());
		}
		else
		{
			relPath = allocateUniqueRelPath(srcInfo.fileName(), usedRelPaths);
		}
		usedRelPaths.insert(relPath.toLower());

		const QString stagedPath = QDir(stagingDir.path()).absoluteFilePath(relPath);
		QString copyError;
		if (!copyFileExact(entry.resolvedAbsolutePath, stagedPath, &copyError))
		{
			result.errorMessage = copyError;
			return result;
		}
		stagedRelPaths.append(relPath);
		sourceKeyToTargetRel.insert(sourceKey, relPath);
		if (!isSfz && !entry.sha256Hex.isEmpty())
		{
			shaToRelPath.insert(entry.sha256Hex, relPath);
		}
		++result.copiedCount;

		if (isSfz && options.includeNestedResources)
		{
			const QDir sfzDir = srcInfo.dir();
			const QString sfzTargetDirRel = QFileInfo(relPath).path();
			const QStringList nestedRefs = parseSfzSampleReferences(entry.resolvedAbsolutePath);
			for (const QString& nestedAbs : nestedRefs)
			{
				const QFileInfo nestedInfo(nestedAbs);
				if (!nestedInfo.isFile())
				{
					++result.missingCount;
					result.warnings.append(QStringLiteral("Missing nested SFZ sample: %1").arg(nestedAbs));
					continue;
				}
				QString nestedRelInsideSfz = normalizeSlashes(sfzDir.relativeFilePath(nestedInfo.absoluteFilePath()));
				if (nestedRelInsideSfz.isEmpty() || containsParentTraversal(nestedRelInsideSfz)
					|| QDir::isAbsolutePath(nestedRelInsideSfz) || isDriveAbsolutePath(nestedRelInsideSfz))
				{
					result.warnings.append(QStringLiteral(
						"Skipped nested SFZ sample outside its instrument folder: %1").arg(nestedAbs));
					continue;
				}
				const QString targetNestedRel = normalizeSlashes(sfzTargetDirRel + QLatin1Char('/') + nestedRelInsideSfz);
				if (usedRelPaths.contains(targetNestedRel.toLower()))
				{
					++result.reusedCount;
					continue;
				}
				usedRelPaths.insert(targetNestedRel.toLower());
				const QString stagedNested = QDir(stagingDir.path()).absoluteFilePath(targetNestedRel);
				if (!copyFileExact(nestedInfo.absoluteFilePath(), stagedNested, &copyError))
				{
					result.errorMessage = copyError;
					return result;
				}
				stagedRelPaths.append(targetNestedRel);
				++result.copiedCount;
			}
		}
	}

	if (options.rewriteXmlReferences)
	{
		std::multimap<QString, SchemaAssetRefSpec> refIndex;
		for (const SchemaAssetRefSpec& spec : ProjectSchema::assetReferences())
		{
			refIndex.emplace(spec.elementName, spec);
		}
		rewriteElementRecursive(
			workDoc.documentElement(), sourceDir, resourcesSubdir, refIndex, sourceKeyToTargetRel);
	}

	// Commit staged assets into <targetDir>/<resourcesSubdir>/ with rollback tracking.
	const QString finalResourcesRoot = QDir(targetDir).absoluteFilePath(resourcesSubdir);
	QStringList createdFiles;
	auto rollbackCreated = [&createdFiles]()
	{
		for (const QString& path : createdFiles)
		{
			QFile::remove(path);
		}
	};

	for (const QString& relPath : stagedRelPaths)
	{
		const QString stagedFile = QDir(stagingDir.path()).absoluteFilePath(relPath);
		const QString finalFile = QDir(finalResourcesRoot).absoluteFilePath(relPath);
		const QFileInfo finalInfo(finalFile);
		if (!QDir().mkpath(finalInfo.absolutePath()))
		{
			rollbackCreated();
			result.errorMessage = QStringLiteral("Could not create resource folder: %1").arg(finalInfo.absolutePath());
			return result;
		}
		if (QFile::exists(finalFile))
		{
			if (!options.overwriteExisting)
			{
				continue;
			}
			QFile::remove(finalFile);
		}
		if (!QFile::rename(stagedFile, finalFile))
		{
			if (!QFile::copy(stagedFile, finalFile))
			{
				rollbackCreated();
				result.errorMessage = QStringLiteral("Could not move collected asset to: %1").arg(finalFile);
				return result;
			}
		}
		createdFiles.append(finalFile);
	}

	QString writeError;
	if (!writeXmlProjectAtomically(workDoc, targetPath, &writeError))
	{
		rollbackCreated();
		result.errorMessage = writeError;
		return result;
	}

	AssetManifest finalManifest = discoverAssets(workDoc, targetDir);
	finalManifest.projectFilePath = targetPath;

	if (options.writeManifestFile)
	{
		const QString manifestPath = QDir(targetDir).absoluteFilePath(
			targetInfo.completeBaseName() + QStringLiteral(".assets.json"));
		if (!writeBytesAtomically(manifestPath, finalManifest.toJson(), &writeError))
		{
			rollbackCreated();
			QFile::remove(targetPath);
			result.errorMessage = writeError;
			return result;
		}
		result.manifestOutputPath = manifestPath;
	}

	// Update caller's DataFile in place only after full commit succeeds so
	// existing QDomElement handles (such as content()/head()) remain valid.
	if (options.rewriteXmlReferences)
	{
		std::multimap<QString, SchemaAssetRefSpec> refIndex;
		for (const SchemaAssetRefSpec& spec : ProjectSchema::assetReferences())
		{
			refIndex.emplace(spec.elementName, spec);
		}
		rewriteElementRecursive(
			dataFile.documentElement(), sourceDir, resourcesSubdir, refIndex, sourceKeyToTargetRel);
	}

	result.success = true;
	result.projectOutputPath = targetPath;
	result.manifest = std::move(finalManifest);
	return result;
}

QSet<QString> ProjectAssetService::computeRetainedAssets(const std::vector<AssetManifest>& manifests)
{
	QSet<QString> retained;
	for (const AssetManifest& manifest : manifests)
	{
		for (const AssetEntry& entry : manifest.entries)
		{
			if (entry.status == AssetStatus::Resolved && !entry.resolvedAbsolutePath.isEmpty())
			{
				retained.insert(canonicalComparisonKey(entry.resolvedAbsolutePath));
			}
		}
	}
	return retained;
}

} // namespace mxm
