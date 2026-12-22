/*
 * ProjectHistoryService.cpp - headless producer-friendly project version history
 *                             and variation service backed by a local VCS store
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

#include "ProjectHistoryService.h"

#include <algorithm>
#include <map>

#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QDomDocument>
#include <QDomElement>
#include <QDomNamedNodeMap>
#include <QDomNodeList>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QSaveFile>

#include "ProjectSchema.h"
#include "ProjectWorkingState.h"

namespace mxm
{

namespace
{

constexpr int kProcessTimeoutMs = 30000;
constexpr const char* kProjectFileName = "project.mmp";
constexpr const char* kAssetManifestFileName = "asset-manifest.json";
constexpr const char* kVersionMetaFileName = "version-meta.json";
constexpr const char* kGitIgnoreFileName = ".gitignore";
constexpr const char* kMainBranch = "main";
constexpr const char* kDefaultMainVariationName = "Main";

const char* kGitIgnoreContents =
	"# Live working-state databases\n"
	"*.mxmstate.sqlite*\n"
	"*.sqlite*\n"
	"\n"
	"# Temporary and backup files\n"
	"*.bak\n"
	"*.tmp\n"
	"\n"
	"# Large binary audio and instrument files\n"
	"*.wav\n"
	"*.flac\n"
	"*.ogg\n"
	"*.mp3\n"
	"*.aif\n"
	"*.aiff\n"
	"*.sf2\n"
	"*.gig\n"
	"resources/\n";

QString sanitizeConfigKeySegment(const QString& input)
{
	QString out;
	out.reserve(input.size());
	for (const QChar ch : input.toLower())
	{
		if (ch.isLetterOrNumber())
		{
			out.append(ch);
		}
		else
		{
			out.append(QLatin1Char('-'));
		}
	}
	return out;
}

QByteArray canonicalizeProjectXmlBytes(const QByteArray& rawXml, QDomDocument* outDoc = nullptr)
{
	QDomDocument doc;
	if (!doc.setContent(rawXml))
	{
		return rawXml;
	}
	if (outDoc)
	{
		*outDoc = doc;
	}
	return ProjectSchema::canonicalizeXml(doc).toUtf8();
}

QByteArray buildVersionMetaJson(const QString& label,
	const QString& description,
	const QString& variationName,
	qint64 timestampMs,
	bool isAutoCheckpoint)
{
	QJsonObject obj;
	obj.insert(QStringLiteral("label"), label);
	obj.insert(QStringLiteral("description"), description);
	obj.insert(QStringLiteral("variationName"), variationName);
	obj.insert(QStringLiteral("createdAtMs"), timestampMs);
	obj.insert(QStringLiteral("isAutoCheckpoint"), isAutoCheckpoint);
	return QJsonDocument(obj).toJson(QJsonDocument::Indented);
}

struct ParsedVersionMeta
{
	QString label;
	QString description;
	QString variationName;
	qint64 createdAtMs = 0;
	bool isAutoCheckpoint = false;
	bool valid = false;
};

ParsedVersionMeta parseVersionMetaJson(const QByteArray& json)
{
	ParsedVersionMeta meta;
	const QJsonDocument doc = QJsonDocument::fromJson(json);
	if (!doc.isObject())
	{
		return meta;
	}
	const QJsonObject obj = doc.object();
	meta.label = obj.value(QStringLiteral("label")).toString();
	meta.description = obj.value(QStringLiteral("description")).toString();
	meta.variationName = obj.value(QStringLiteral("variationName")).toString();
	meta.createdAtMs = obj.value(QStringLiteral("createdAtMs")).toVariant().toLongLong();
	meta.isAutoCheckpoint = obj.value(QStringLiteral("isAutoCheckpoint")).toBool();
	meta.valid = true;
	return meta;
}

bool writeFileAtomically(const QString& path, const QByteArray& data, QString* errorOut)
{
	QSaveFile file(path);
	if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
	{
		if (errorOut)
		{
			*errorOut = file.errorString();
		}
		return false;
	}
	if (file.write(data) != data.size())
	{
		if (errorOut)
		{
			*errorOut = file.errorString();
		}
		file.cancelWriting();
		return false;
	}
	if (!file.commit())
	{
		if (errorOut)
		{
			*errorOut = file.errorString();
		}
		return false;
	}
	return true;
}

QString friendlyVariationFromBranch(const QString& branchName)
{
	if (branchName == QLatin1String(kMainBranch))
	{
		return QString::fromLatin1(kDefaultMainVariationName);
	}
	QString name = branchName;
	if (name.startsWith(QStringLiteral("variation/")))
	{
		name = name.mid(10);
	}
	name.replace(QLatin1Char('-'), QLatin1Char(' '));
	name.replace(QLatin1Char('_'), QLatin1Char(' '));
	if (!name.isEmpty())
	{
		name[0] = name[0].toUpper();
	}
	return name.isEmpty() ? QStringLiteral("Variation") : name;
}

QString buildTrackKey(const QDomElement& trackElem, int fallbackIndex)
{
	const QString name = trackElem.attribute(QStringLiteral("name")).trimmed();
	if (!name.isEmpty())
	{
		return name;
	}
	return QStringLiteral("Track %1").arg(fallbackIndex + 1);
}

QStringList collectElementAttributesFingerprint(const QDomElement& elem)
{
	QStringList parts;
	const QDomNamedNodeMap attrs = elem.attributes();
	for (int i = 0; i < attrs.count(); ++i)
	{
		const QDomNode attr = attrs.item(i);
		parts.append(QStringLiteral("%1=%2").arg(attr.nodeName(), attr.nodeValue()));
	}
	parts.sort();
	return parts;
}

bool containsOpaquePluginState(const QDomElement& elem)
{
	static const QStringList kOpaqueTags = {
		QStringLiteral("vestige"),
		QStringLiteral("lv2plugin"),
		QStringLiteral("vst3plugin"),
		QStringLiteral("ladspaplugin"),
		QStringLiteral("sf2player")
	};
	const QString tag = elem.tagName().toLower();
	if (kOpaqueTags.contains(tag))
	{
		return true;
	}
	QDomElement child = elem.firstChildElement();
	while (!child.isNull())
	{
		if (containsOpaquePluginState(child))
		{
			return true;
		}
		child = child.nextSiblingElement();
	}
	return false;
}

QByteArray serializeElementCanonical(const QDomElement& elem)
{
	QDomDocument tmp;
	tmp.appendChild(tmp.importNode(elem, true));
	return ProjectSchema::canonicalizeXml(tmp).toUtf8();
}

int countClipsInTrack(const QDomElement& trackElem)
{
	int count = 0;
	QDomElement child = trackElem.firstChildElement();
	while (!child.isNull())
	{
		const QString tag = child.tagName().toLower();
		if (tag == QStringLiteral("midiclip")
			|| tag == QStringLiteral("sampleclip")
			|| tag == QStringLiteral("automationclip")
			|| tag == QStringLiteral("patternclip"))
		{
			++count;
		}
		child = child.nextSiblingElement();
	}
	return count;
}

QString collectClipsSignature(const QDomElement& trackElem)
{
	QStringList sigs;
	QDomElement child = trackElem.firstChildElement();
	while (!child.isNull())
	{
		const QString tag = child.tagName().toLower();
		if (tag == QStringLiteral("midiclip")
			|| tag == QStringLiteral("sampleclip")
			|| tag == QStringLiteral("automationclip")
			|| tag == QStringLiteral("patternclip"))
		{
			sigs.append(QString::fromUtf8(serializeElementCanonical(child)));
		}
		child = child.nextSiblingElement();
	}
	sigs.sort();
	return sigs.join(QLatin1Char('\n'));
}

QString sanitizeUserMessage(const QString& candidate, const QString& fallback)
{
	if (candidate.isEmpty() || ProjectHistoryService::containsForbiddenVcsTerms(candidate))
	{
		return fallback;
	}
	return candidate;
}

} // namespace

QString ProjectHistoryService::repositoryPathForProject(const QString& projectFilePath)
{
	if (projectFilePath.isEmpty())
	{
		return {};
	}
	const QFileInfo info(projectFilePath);
	const QString canonicalDir = info.absolutePath();
	const QString normalizedPath = QDir::cleanPath(info.absoluteFilePath());
	const QString baseName = info.completeBaseName().isEmpty()
		? QStringLiteral("project")
		: info.completeBaseName();
	const QByteArray digest = QCryptographicHash::hash(
		normalizedPath.toUtf8(),
		QCryptographicHash::Sha256).toHex().left(12);
	QString slug;
	slug.reserve(baseName.size());
	for (const QChar ch : baseName.toLower())
	{
		if (ch.isLetterOrNumber() || ch == QLatin1Char('-') || ch == QLatin1Char('_'))
		{
			slug.append(ch);
		}
		else
		{
			slug.append(QLatin1Char('-'));
		}
	}
	while (slug.contains(QStringLiteral("--")))
	{
		slug.replace(QStringLiteral("--"), QStringLiteral("-"));
	}
	slug = slug.trimmed();
	if (slug.isEmpty())
	{
		slug = QStringLiteral("project");
	}
	const QString projectKey = QStringLiteral("%1-%2").arg(slug, QString::fromLatin1(digest));
	return QDir(canonicalDir).filePath(QStringLiteral(".mxm-history/%1").arg(projectKey));
}

QString ProjectHistoryService::sanitizeBranchName(const QString& variationName)
{
	const QString trimmed = variationName.trimmed();
	if (trimmed.isEmpty() || trimmed.compare(QStringLiteral("main"), Qt::CaseInsensitive) == 0)
	{
		return QString::fromLatin1(kMainBranch);
	}

	QString slug;
	slug.reserve(trimmed.size());
	bool lastWasDash = false;
	for (const QChar ch : trimmed.toLower())
	{
		if ((ch >= QLatin1Char('a') && ch <= QLatin1Char('z'))
			|| (ch >= QLatin1Char('0') && ch <= QLatin1Char('9')))
		{
			slug.append(ch);
			lastWasDash = false;
		}
		else if (!lastWasDash && !slug.isEmpty())
		{
			slug.append(QLatin1Char('-'));
			lastWasDash = true;
		}
	}
	while (slug.endsWith(QLatin1Char('-')))
	{
		slug.chop(1);
	}
	if (slug.isEmpty())
	{
		const QByteArray digest = QCryptographicHash::hash(
			trimmed.toUtf8(),
			QCryptographicHash::Sha256).toHex().left(8);
		slug = QStringLiteral("v-%1").arg(QString::fromLatin1(digest));
	}
	return QStringLiteral("variation/%1").arg(slug);
}

bool ProjectHistoryService::containsForbiddenVcsTerms(const QString& userFacingText)
{
	if (userFacingText.isEmpty())
	{
		return false;
	}
	static const QRegularExpression kForbiddenWords(
		QStringLiteral("\\b(git|commits?|staging|head|refs?|sha|hash|branch(?:es)?|rebase|merge|detached|repository|repo|porcelain|plumbing)\\b"),
		QRegularExpression::CaseInsensitiveOption);
	if (kForbiddenWords.match(userFacingText).hasMatch())
	{
		return true;
	}
	static const QRegularExpression kDotGit(
		QStringLiteral("(^|[^a-zA-Z0-9_])\\.git([^a-zA-Z0-9_]|$)"),
		QRegularExpression::CaseInsensitiveOption);
	return kDotGit.match(userFacingText).hasMatch();
}

QString ProjectHistoryService::translateBackendError(const QString& operationContext, const QString& rawDetail)
{
	const QString lower = rawDetail.toLower();
	const QString ctx = operationContext.trimmed().toLower();

	if (lower.contains(QStringLiteral("already exists")))
	{
		return QStringLiteral("A variation or version with that name already exists. Please choose a different name.");
	}
	if (lower.contains(QStringLiteral("permission denied")) || lower.contains(QStringLiteral("read-only")))
	{
		return QStringLiteral("Project History storage is not writable. Check folder permissions and try again.");
	}
	if (lower.contains(QStringLiteral("no space")) || lower.contains(QStringLiteral("disk full")))
	{
		return QStringLiteral("There is not enough free disk space to update Project History.");
	}
	if (lower.contains(QStringLiteral("not found")) || lower.contains(QStringLiteral("unknown revision"))
		|| lower.contains(QStringLiteral("bad revision")) || lower.contains(QStringLiteral("bad object")))
	{
		return QStringLiteral("The selected version could not be found in Project History.");
	}
	if (lower.contains(QStringLiteral("index.lock")) || lower.contains(QStringLiteral("unable to create")))
	{
		return QStringLiteral("Project History storage is currently busy. Please wait a moment and try again.");
	}
	if (lower.contains(QStringLiteral("not installed")) || lower.contains(QStringLiteral("failed to start")))
	{
		return QStringLiteral("The local history engine could not be started on this system.");
	}
	if (ctx.contains(QStringLiteral("variation")))
	{
		return QStringLiteral("Could not update project variations. Your current work has not been overwritten.");
	}
	if (ctx.contains(QStringLiteral("restore")))
	{
		return QStringLiteral("Could not restore the selected version. Your current work has not been overwritten.");
	}
	if (ctx.contains(QStringLiteral("compare")))
	{
		return QStringLiteral("Could not compare the selected versions right now.");
	}
	return QStringLiteral("Project History could not complete this operation. Your project file was not modified.");
}

ProjectHistoryService::ProcessResult ProjectHistoryService::runGit(
	const QStringList& args,
	const QString& workingDirOverride) const
{
	ProcessResult res;
	QProcess proc;
	const QString workDir = workingDirOverride.isEmpty() ? m_repoPath : workingDirOverride;
	if (!workDir.isEmpty())
	{
		proc.setWorkingDirectory(workDir);
	}

	QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
	env.insert(QStringLiteral("LC_ALL"), QStringLiteral("C"));
	env.insert(QStringLiteral("GIT_TERMINAL_PROMPT"), QStringLiteral("0"));
	env.insert(QStringLiteral("GIT_CONFIG_NOSYSTEM"), QStringLiteral("1"));
	proc.setProcessEnvironment(env);

	QStringList fullArgs = {
		QStringLiteral("-c"), QStringLiteral("safe.directory=*"),
		QStringLiteral("-c"), QStringLiteral("user.name=MXM Producer"),
		QStringLiteral("-c"), QStringLiteral("user.email=local@mxm.invalid"),
		QStringLiteral("-c"), QStringLiteral("core.autocrlf=false"),
		QStringLiteral("-c"), QStringLiteral("core.safecrlf=false"),
		QStringLiteral("-c"), QStringLiteral("init.defaultBranch=main")
	};
	fullArgs.append(args);

	proc.start(QStringLiteral("git"), fullArgs);
	if (!proc.waitForStarted(kProcessTimeoutMs))
	{
		res.started = false;
		m_lastDeveloperDiagnostic = QStringLiteral("git failed to start: %1").arg(proc.errorString());
		return res;
	}
	res.started = true;
	if (!proc.waitForFinished(kProcessTimeoutMs))
	{
		proc.kill();
		proc.waitForFinished(2000);
		res.timedOut = true;
		m_lastDeveloperDiagnostic = QStringLiteral("git timed out for args: %1").arg(args.join(QLatin1Char(' ')));
		return res;
	}
	res.exitCode = proc.exitCode();
	res.stdoutData = proc.readAllStandardOutput();
	res.stderrData = proc.readAllStandardError();
	if (res.exitCode != 0)
	{
		m_lastDeveloperDiagnostic = QStringLiteral("git %1 exited %2: %3")
			.arg(args.value(0))
			.arg(res.exitCode)
			.arg(QString::fromUtf8(res.stderrData).trimmed());
	}
	return res;
}

bool ProjectHistoryService::ensureGitIgnoreFile(QString* userErrorOut) const
{
	const QString path = QDir(m_repoPath).filePath(QString::fromLatin1(kGitIgnoreFileName));
	QString err;
	if (!writeFileAtomically(path, QByteArray(kGitIgnoreContents), &err))
	{
		m_lastDeveloperDiagnostic = QStringLiteral("Failed to write .gitignore: %1").arg(err);
		if (userErrorOut)
		{
			*userErrorOut = translateBackendError(QStringLiteral("history setup"), err);
		}
		return false;
	}
	return true;
}

bool ProjectHistoryService::writeSnapshotFiles(const QByteArray& canonicalXml,
	const AssetManifest& manifest,
	const QString& label,
	const QString& description,
	const QString& variationName,
	qint64 timestampMs,
	bool isAutoCheckpoint,
	QString* userErrorOut) const
{
	if (!ensureGitIgnoreFile(userErrorOut))
	{
		return false;
	}

	QString err;
	const QDir dir(m_repoPath);
	if (!writeFileAtomically(dir.filePath(QString::fromLatin1(kProjectFileName)), canonicalXml, &err))
	{
		m_lastDeveloperDiagnostic = QStringLiteral("Failed to write project snapshot: %1").arg(err);
		if (userErrorOut)
		{
			*userErrorOut = translateBackendError(QStringLiteral("save version"), err);
		}
		return false;
	}
	if (!writeFileAtomically(dir.filePath(QString::fromLatin1(kAssetManifestFileName)), manifest.toJson(), &err))
	{
		m_lastDeveloperDiagnostic = QStringLiteral("Failed to write asset manifest: %1").arg(err);
		if (userErrorOut)
		{
			*userErrorOut = translateBackendError(QStringLiteral("save version"), err);
		}
		return false;
	}
	const QByteArray metaJson = buildVersionMetaJson(label, description, variationName, timestampMs, isAutoCheckpoint);
	if (!writeFileAtomically(dir.filePath(QString::fromLatin1(kVersionMetaFileName)), metaJson, &err))
	{
		m_lastDeveloperDiagnostic = QStringLiteral("Failed to write version metadata: %1").arg(err);
		if (userErrorOut)
		{
			*userErrorOut = translateBackendError(QStringLiteral("save version"), err);
		}
		return false;
	}
	return true;
}

bool ProjectHistoryService::commitSnapshot(const QString& message,
	QString* commitIdOut,
	QString* userErrorOut) const
{
	const ProcessResult addRes = runGit({
		QStringLiteral("add"),
		QString::fromLatin1(kGitIgnoreFileName),
		QString::fromLatin1(kProjectFileName),
		QString::fromLatin1(kAssetManifestFileName),
		QString::fromLatin1(kVersionMetaFileName)
	});
	if (!addRes.started || addRes.timedOut || addRes.exitCode != 0)
	{
		if (userErrorOut)
		{
			*userErrorOut = translateBackendError(
				QStringLiteral("save version"),
				addRes.started ? QString::fromUtf8(addRes.stderrData) : QStringLiteral("failed to start"));
		}
		return false;
	}

	const QString safeMsg = message.trimmed().isEmpty() ? QStringLiteral("Project version") : message.trimmed();
	const ProcessResult commitRes = runGit({
		QStringLiteral("commit"),
		QStringLiteral("--allow-empty"),
		QStringLiteral("-m"),
		safeMsg
	});
	if (!commitRes.started || commitRes.timedOut || commitRes.exitCode != 0)
	{
		if (userErrorOut)
		{
			*userErrorOut = translateBackendError(
				QStringLiteral("save version"),
				commitRes.started ? QString::fromUtf8(commitRes.stderrData) : QStringLiteral("failed to start"));
		}
		return false;
	}

	const QString id = readHeadId();
	if (commitIdOut)
	{
		*commitIdOut = id;
	}
	return !id.isEmpty();
}

bool ProjectHistoryService::verifyCommitExists(const QString& versionId) const
{
	if (!m_initialized || versionId.trimmed().isEmpty())
	{
		return false;
	}
	const ProcessResult res = runGit({
		QStringLiteral("cat-file"),
		QStringLiteral("-t"),
		versionId.trimmed()
	});
	return res.started
		&& !res.timedOut
		&& res.exitCode == 0
		&& QString::fromUtf8(res.stdoutData).trimmed() == QStringLiteral("commit");
}

bool ProjectHistoryService::branchExists(const QString& branchName) const
{
	if (branchName.isEmpty())
	{
		return false;
	}
	const ProcessResult res = runGit({
		QStringLiteral("show-ref"),
		QStringLiteral("--verify"),
		QStringLiteral("--quiet"),
		QStringLiteral("refs/heads/%1").arg(branchName)
	});
	return res.started && !res.timedOut && res.exitCode == 0;
}

QStringList ProjectHistoryService::listInternalBranches() const
{
	QStringList branches;
	const ProcessResult res = runGit({
		QStringLiteral("for-each-ref"),
		QStringLiteral("--format=%(refname:short)"),
		QStringLiteral("refs/heads")
	});
	if (!res.started || res.timedOut || res.exitCode != 0)
	{
		return branches;
	}
	const QString output = QString::fromUtf8(res.stdoutData);
	for (const QString& line : output.split(QLatin1Char('\n'), Qt::SkipEmptyParts))
	{
		const QString trimmed = line.trimmed();
		if (!trimmed.isEmpty())
		{
			branches.append(trimmed);
		}
	}
	return branches;
}

QString ProjectHistoryService::variationDisplayNameForBranch(const QString& branchName) const
{
	const QString key = QStringLiteral("mxm.variation.%1.name").arg(sanitizeConfigKeySegment(branchName));
	const ProcessResult res = runGit({
		QStringLiteral("config"),
		QStringLiteral("--local"),
		QStringLiteral("--get"),
		key
	});
	if (res.started && !res.timedOut && res.exitCode == 0)
	{
		const QString stored = QString::fromUtf8(res.stdoutData).trimmed();
		if (!stored.isEmpty())
		{
			return stored;
		}
	}

	const QString tip = latestCommitForBranch(branchName);
	if (!tip.isEmpty())
	{
		const auto metaData = readFileAtCommit(tip, QString::fromLatin1(kVersionMetaFileName));
		if (metaData.has_value())
		{
			const ParsedVersionMeta meta = parseVersionMetaJson(*metaData);
			if (meta.valid && !meta.variationName.isEmpty())
			{
				return meta.variationName;
			}
		}
	}
	return friendlyVariationFromBranch(branchName);
}

void ProjectHistoryService::saveVariationDisplayName(const QString& branchName, const QString& displayName) const
{
	const QString key = QStringLiteral("mxm.variation.%1.name").arg(sanitizeConfigKeySegment(branchName));
	runGit({
		QStringLiteral("config"),
		QStringLiteral("--local"),
		key,
		displayName.trimmed()
	});
}

QString ProjectHistoryService::resolveBranchForVariationName(const QString& variationName) const
{
	const QString trimmed = variationName.trimmed();
	if (trimmed.isEmpty())
	{
		return {};
	}
	const QStringList branches = listInternalBranches();
	for (const QString& branch : branches)
	{
		if (branch == trimmed)
		{
			return branch;
		}
		if (variationDisplayNameForBranch(branch).compare(trimmed, Qt::CaseInsensitive) == 0)
		{
			return branch;
		}
	}
	const QString sanitized = sanitizeBranchName(trimmed);
	if (branches.contains(sanitized))
	{
		return sanitized;
	}
	return sanitized;
}

QString ProjectHistoryService::readCurrentBranch() const
{
	const ProcessResult res = runGit({
		QStringLiteral("symbolic-ref"),
		QStringLiteral("--short"),
		QStringLiteral("HEAD")
	});
	if (res.started && !res.timedOut && res.exitCode == 0)
	{
		return QString::fromUtf8(res.stdoutData).trimmed();
	}
	return {};
}

QString ProjectHistoryService::readHeadId() const
{
	const ProcessResult res = runGit({
		QStringLiteral("rev-parse"),
		QStringLiteral("HEAD")
	});
	if (res.started && !res.timedOut && res.exitCode == 0)
	{
		return QString::fromUtf8(res.stdoutData).trimmed();
	}
	return {};
}

QMap<QString, QString> ProjectHistoryService::readBranchHeads() const
{
	QMap<QString, QString> heads;
	const ProcessResult res = runGit({
		QStringLiteral("for-each-ref"),
		QStringLiteral("--format=%(refname:short)\t%(objectname)"),
		QStringLiteral("refs/heads")
	});
	if (!res.started || res.timedOut || res.exitCode != 0)
	{
		return heads;
	}
	const QString output = QString::fromUtf8(res.stdoutData);
	for (const QString& line : output.split(QLatin1Char('\n'), Qt::SkipEmptyParts))
	{
		const QStringList parts = line.split(QLatin1Char('\t'));
		if (parts.size() == 2)
		{
			heads.insert(parts[0].trimmed(), parts[1].trimmed());
		}
	}
	return heads;
}

void ProjectHistoryService::captureKnownRepositoryState()
{
	m_lastKnownHeadId = readHeadId();
	m_lastKnownBranchHeads = readBranchHeads();
}

std::optional<QByteArray> ProjectHistoryService::readFileAtCommit(
	const QString& commitId,
	const QString& relPath) const
{
	const ProcessResult res = runGit({
		QStringLiteral("show"),
		QStringLiteral("%1:%2").arg(commitId, relPath)
	});
	if (!res.started || res.timedOut || res.exitCode != 0)
	{
		return std::nullopt;
	}
	return res.stdoutData;
}

QString ProjectHistoryService::latestCommitForBranch(const QString& branchName) const
{
	const ProcessResult res = runGit({
		QStringLiteral("rev-list"),
		QStringLiteral("-n"),
		QStringLiteral("1"),
		branchName
	});
	if (res.started && !res.timedOut && res.exitCode == 0)
	{
		return QString::fromUtf8(res.stdoutData).trimmed();
	}
	return {};
}

QByteArray ProjectHistoryService::readWorkingXml(
	const ProjectWorkingState& workingState,
	const QString& branchName) const
{
	if (workingState.isOpen())
	{
		const auto snap = workingState.readBranchSnapshot(branchName);
		if (snap.has_value() && !snap->stateXml.isEmpty())
		{
			return snap->stateXml;
		}
		const auto activeSnap = workingState.readBranchSnapshot();
		if (activeSnap.has_value() && !activeSnap->stateXml.isEmpty())
		{
			return activeSnap->stateXml;
		}
	}
	const QString tip = latestCommitForBranch(branchName);
	if (!tip.isEmpty())
	{
		const auto xml = readFileAtCommit(tip, QString::fromLatin1(kProjectFileName));
		if (xml.has_value())
		{
			return *xml;
		}
	}
	return {};
}

QStringList ProjectHistoryService::findMissingAssets(
	const AssetManifest& manifest,
	const QString& projectDir) const
{
	QStringList missing;
	QSet<QString> seen;
	for (const AssetEntry& entry : manifest.entries)
	{
		if (entry.status == AssetStatus::ExternalPluginOpaque || entry.status == AssetStatus::Embedded)
		{
			continue;
		}
		bool exists = false;
		if (!entry.resolvedAbsolutePath.isEmpty())
		{
			exists = QFileInfo::exists(entry.resolvedAbsolutePath);
		}
		else if (!projectDir.isEmpty() && !entry.rawReference.isEmpty())
		{
			const QString candidate = QDir(projectDir).filePath(entry.rawReference);
			exists = QFileInfo::exists(candidate);
		}
		if (entry.status == AssetStatus::Missing || !exists)
		{
			const QString label = !entry.rawReference.isEmpty()
				? entry.rawReference
				: entry.resolvedAbsolutePath;
			if (!label.isEmpty() && !seen.contains(label))
			{
				seen.insert(label);
				missing.append(label);
			}
		}
	}
	return missing;
}

bool ProjectHistoryService::initializeHistory(const QString& projectFilePath,
	const QByteArray& initialProjectXml,
	ProjectWorkingState* workingState,
	QString* userErrorOut)
{
	m_lastDeveloperDiagnostic.clear();
	if (projectFilePath.isEmpty())
	{
		if (userErrorOut)
		{
			*userErrorOut = QStringLiteral("Please save the project to a file before enabling Project History.");
		}
		return false;
	}

	const QFileInfo projectInfo(projectFilePath);
	const QString projectDir = projectInfo.absolutePath();
	m_projectFilePath = projectInfo.absoluteFilePath();
	m_repoPath = repositoryPathForProject(m_projectFilePath);

	if (QFileInfo::exists(QDir(m_repoPath).filePath(QStringLiteral(".git"))))
	{
		return openHistory(m_projectFilePath, userErrorOut);
	}

	if (!QDir().mkpath(m_repoPath))
	{
		m_lastDeveloperDiagnostic = QStringLiteral("Failed to create history directory: %1").arg(m_repoPath);
		if (userErrorOut)
		{
			*userErrorOut = translateBackendError(QStringLiteral("history setup"), QStringLiteral("permission denied"));
		}
		return false;
	}

	ProcessResult initRes = runGit({QStringLiteral("init"), QStringLiteral("-b"), QString::fromLatin1(kMainBranch)});
	if (!initRes.started)
	{
		if (userErrorOut)
		{
			*userErrorOut = translateBackendError(QStringLiteral("history setup"), QStringLiteral("failed to start"));
		}
		return false;
	}
	if (initRes.exitCode != 0)
	{
		// Fallback for older Git versions without `init -b`.
		initRes = runGit({QStringLiteral("init")});
		if (!initRes.started || initRes.timedOut || initRes.exitCode != 0)
		{
			if (userErrorOut)
			{
				*userErrorOut = translateBackendError(
					QStringLiteral("history setup"),
					QString::fromUtf8(initRes.stderrData));
			}
			return false;
		}
		runGit({QStringLiteral("symbolic-ref"), QStringLiteral("HEAD"), QStringLiteral("refs/heads/main")});
	}

	runGit({QStringLiteral("config"), QStringLiteral("--local"), QStringLiteral("user.name"), QStringLiteral("MXM Producer")});
	runGit({QStringLiteral("config"), QStringLiteral("--local"), QStringLiteral("user.email"), QStringLiteral("local@mxm.invalid")});

	QByteArray xmlToSave = initialProjectXml;
	if (xmlToSave.isEmpty() && workingState && workingState->isOpen())
	{
		const auto snap = workingState->readBranchSnapshot();
		if (snap.has_value())
		{
			xmlToSave = snap->stateXml;
		}
	}

	QDomDocument doc;
	const QByteArray canonicalXml = canonicalizeProjectXmlBytes(xmlToSave, &doc);
	AssetManifest manifest;
	if (!doc.isNull())
	{
		manifest = ProjectAssetService::discoverAssets(doc, projectDir);
	}
	manifest.projectFilePath = m_projectFilePath;

	const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
	if (!writeSnapshotFiles(canonicalXml,
		manifest,
		QStringLiteral("Initial version"),
		QStringLiteral("Project History enabled."),
		QString::fromLatin1(kDefaultMainVariationName),
		nowMs,
		false,
		userErrorOut))
	{
		return false;
	}

	QString commitId;
	if (!commitSnapshot(QStringLiteral("Initial version"), &commitId, userErrorOut))
	{
		return false;
	}

	saveVariationDisplayName(QString::fromLatin1(kMainBranch), QString::fromLatin1(kDefaultMainVariationName));
	m_initialized = true;
	captureKnownRepositoryState();
	return true;
}

bool ProjectHistoryService::openHistory(const QString& projectFilePath, QString* userErrorOut)
{
	m_lastDeveloperDiagnostic.clear();
	if (projectFilePath.isEmpty())
	{
		if (userErrorOut)
		{
			*userErrorOut = QStringLiteral("No project file is currently open.");
		}
		return false;
	}

	const QFileInfo info(projectFilePath);
	const QString repoPath = repositoryPathForProject(info.absoluteFilePath());
	if (!QFileInfo::exists(QDir(repoPath).filePath(QStringLiteral(".git"))))
	{
		m_initialized = false;
		m_lastDeveloperDiagnostic = QStringLiteral("No history storage at %1").arg(repoPath);
		if (userErrorOut)
		{
			*userErrorOut = QStringLiteral("Project History has not been enabled for this project yet.");
		}
		return false;
	}

	m_projectFilePath = info.absoluteFilePath();
	m_repoPath = repoPath;
	m_initialized = true;
	captureKnownRepositoryState();
	return true;
}

bool ProjectHistoryService::isInitialized() const
{
	return m_initialized;
}

QString ProjectHistoryService::historyRepositoryPath() const
{
	return m_repoPath;
}

QString ProjectHistoryService::currentVariationName() const
{
	if (!m_initialized)
	{
		return {};
	}
	const QString branch = readCurrentBranch();
	if (branch.isEmpty())
	{
		return QString::fromLatin1(kDefaultMainVariationName);
	}
	return variationDisplayNameForBranch(branch);
}

QString ProjectHistoryService::currentInternalBranchName() const
{
	if (!m_initialized)
	{
		return {};
	}
	return readCurrentBranch();
}

QString ProjectHistoryService::lastDeveloperDiagnostic() const
{
	return m_lastDeveloperDiagnostic;
}

HistoryOperationResult ProjectHistoryService::createVersion(const QString& label,
	const QString& description,
	ProjectWorkingState& workingState,
	const QString& projectDir,
	bool isAutoCheckpoint)
{
	HistoryOperationResult result;
	if (!m_initialized)
	{
		result.userErrorMessage = QStringLiteral("Project History has not been enabled for this project yet.");
		return result;
	}

	if (workingState.isOpen())
	{
		workingState.flush();
	}

	const QString currentBranch = readCurrentBranch();
	const QString branchForRead = currentBranch.isEmpty() ? QString::fromLatin1(kMainBranch) : currentBranch;
	const QByteArray rawXml = readWorkingXml(workingState, branchForRead);
	if (rawXml.isEmpty())
	{
		result.userErrorMessage = QStringLiteral("Could not read the current project state to save a version.");
		return result;
	}

	const QString resolvedProjectDir = projectDir.isEmpty()
		? QFileInfo(m_projectFilePath).absolutePath()
		: projectDir;

	QDomDocument doc;
	const QByteArray canonicalXml = canonicalizeProjectXmlBytes(rawXml, &doc);
	AssetManifest manifest;
	if (!doc.isNull())
	{
		manifest = ProjectAssetService::discoverAssets(doc, resolvedProjectDir);
	}
	manifest.projectFilePath = m_projectFilePath;

	const QString safeLabel = label.trimmed().isEmpty()
		? (isAutoCheckpoint ? QStringLiteral("Automatic checkpoint") : QStringLiteral("Saved version"))
		: label.trimmed();
	const QString varName = variationDisplayNameForBranch(branchForRead);
	const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();

	QString err;
	if (!writeSnapshotFiles(canonicalXml,
		manifest,
		safeLabel,
		description.trimmed(),
		varName,
		nowMs,
		isAutoCheckpoint,
		&err))
	{
		result.userErrorMessage = err;
		return result;
	}

	QString commitId;
	if (!commitSnapshot(safeLabel, &commitId, &err))
	{
		result.userErrorMessage = err;
		return result;
	}

	captureKnownRepositoryState();

	result.success = true;
	result.versionId = commitId;
	result.variationName = varName;
	result.missingAssets = findMissingAssets(manifest, resolvedProjectDir);
	result.userMessage = sanitizeUserMessage(
		QStringLiteral("Saved version \"%1\" in variation \"%2\".").arg(safeLabel, varName),
		QStringLiteral("Saved new version to Project History."));
	return result;
}

std::vector<ProjectVersionEntry> ProjectHistoryService::listVersions(const QString& variationName) const
{
	std::vector<ProjectVersionEntry> entries;
	if (!m_initialized)
	{
		return entries;
	}

	QString targetBranch;
	if (!variationName.trimmed().isEmpty())
	{
		targetBranch = resolveBranchForVariationName(variationName);
		if (!branchExists(targetBranch))
		{
			return entries;
		}
	}
	else
	{
		targetBranch = readCurrentBranch();
		if (targetBranch.isEmpty())
		{
			targetBranch = QString::fromLatin1(kMainBranch);
		}
	}

	const QString headId = readHeadId();
	const QString displayVarName = variationDisplayNameForBranch(targetBranch);

	const ProcessResult res = runGit({
		QStringLiteral("log"),
		QStringLiteral("--format=%H\t%ct\t%s"),
		targetBranch
	});
	if (!res.started || res.timedOut || res.exitCode != 0)
	{
		return entries;
	}

	const QStringList lines = QString::fromUtf8(res.stdoutData).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
	const int totalCount = static_cast<int>(lines.size());
	entries.reserve(static_cast<std::size_t>(totalCount));

	for (int i = 0; i < totalCount; ++i)
	{
		const QStringList parts = lines[i].split(QLatin1Char('\t'));
		if (parts.size() < 3)
		{
			continue;
		}

		ProjectVersionEntry entry;
		entry.internalId = parts[0].trimmed();
		entry.sequenceNumber = totalCount - i;
		entry.createdAtMs = parts[1].trimmed().toLongLong() * 1000LL;
		entry.label = parts.mid(2).join(QLatin1Char('\t')).trimmed();
		entry.variationName = displayVarName;
		entry.isCurrent = (!headId.isEmpty() && entry.internalId == headId);

		const auto metaBytes = readFileAtCommit(entry.internalId, QString::fromLatin1(kVersionMetaFileName));
		if (metaBytes.has_value())
		{
			const ParsedVersionMeta meta = parseVersionMetaJson(*metaBytes);
			if (meta.valid)
			{
				if (!meta.label.isEmpty())
				{
					entry.label = meta.label;
				}
				entry.description = meta.description;
				if (!meta.variationName.isEmpty())
				{
					entry.variationName = meta.variationName;
				}
				if (meta.createdAtMs > 0)
				{
					entry.createdAtMs = meta.createdAtMs;
				}
				entry.isAutomaticCheckpoint = meta.isAutoCheckpoint;
			}
		}

		const auto manifest = inspectVersionAssetManifest(entry.internalId);
		if (manifest.has_value())
		{
			entry.assetCount = static_cast<int>(manifest->entries.size());
			entry.missingAssetCount = manifest->missingCount();
		}

		entries.push_back(std::move(entry));
	}

	return entries;
}

std::optional<QByteArray> ProjectHistoryService::inspectVersionXml(
	const QString& versionId,
	QString* userErrorOut) const
{
	if (!m_initialized)
	{
		if (userErrorOut)
		{
			*userErrorOut = QStringLiteral("Project History has not been enabled for this project yet.");
		}
		return std::nullopt;
	}
	if (!verifyCommitExists(versionId))
	{
		if (userErrorOut)
		{
			*userErrorOut = QStringLiteral("The selected version could not be found in Project History.");
		}
		return std::nullopt;
	}
	const auto data = readFileAtCommit(versionId.trimmed(), QString::fromLatin1(kProjectFileName));
	if (!data.has_value())
	{
		if (userErrorOut)
		{
			*userErrorOut = QStringLiteral("Could not load project data for the selected version.");
		}
		return std::nullopt;
	}
	return data;
}

std::optional<AssetManifest> ProjectHistoryService::inspectVersionAssetManifest(const QString& versionId) const
{
	if (!m_initialized || !verifyCommitExists(versionId))
	{
		return std::nullopt;
	}
	const auto data = readFileAtCommit(versionId.trimmed(), QString::fromLatin1(kAssetManifestFileName));
	if (!data.has_value())
	{
		return std::nullopt;
	}
	return AssetManifest::fromJson(*data);
}

HistoryOperationResult ProjectHistoryService::restoreVersion(const QString& versionId,
	ProjectWorkingState& workingState,
	const QString& projectDir,
	bool saveSafetyCheckpoint)
{
	HistoryOperationResult result;
	if (!m_initialized)
	{
		result.userErrorMessage = QStringLiteral("Project History has not been enabled for this project yet.");
		return result;
	}
	if (!verifyCommitExists(versionId))
	{
		result.userErrorMessage = QStringLiteral("The selected version could not be found in Project History.");
		return result;
	}

	const QString resolvedProjectDir = projectDir.isEmpty()
		? QFileInfo(m_projectFilePath).absolutePath()
		: projectDir;

	if (workingState.isOpen())
	{
		workingState.flush();
	}

	// Save an automatic safety checkpoint if the current working state has unpublished edits.
	if (saveSafetyCheckpoint && workingState.isOpen())
	{
		const QString curBranch = readCurrentBranch();
		const QString tipId = latestCommitForBranch(curBranch.isEmpty() ? QString::fromLatin1(kMainBranch) : curBranch);
		const auto currentSnap = workingState.readBranchSnapshot();
		const bool hasSnap = currentSnap.has_value() && !currentSnap->stateXml.isEmpty();
		bool differsFromTip = false;
		if (hasSnap && !tipId.isEmpty())
		{
			const auto tipXml = readFileAtCommit(tipId, QString::fromLatin1(kProjectFileName));
			const QByteArray curCanonical = canonicalizeProjectXmlBytes(currentSnap->stateXml);
			differsFromTip = !tipXml.has_value() || (curCanonical != *tipXml);
		}
		if (workingState.status().differsFromSaved || differsFromTip)
		{
			const HistoryOperationResult ckpt = createVersion(
				QStringLiteral("Safety checkpoint before restore"),
				QStringLiteral("Saved automatically before restoring an earlier version."),
				workingState,
				resolvedProjectDir,
				true);
			if (!ckpt.success)
			{
				result.userErrorMessage = ckpt.userErrorMessage;
				return result;
			}
		}
	}

	QString err;
	const auto restoredXmlOpt = inspectVersionXml(versionId, &err);
	if (!restoredXmlOpt.has_value())
	{
		result.userErrorMessage = err;
		return result;
	}

	QByteArray manifestJson;
	const auto manifestOpt = inspectVersionAssetManifest(versionId);
	if (manifestOpt.has_value())
	{
		manifestJson = manifestOpt->toJson();
		result.missingAssets = findMissingAssets(*manifestOpt, resolvedProjectDir);
	}

	if (workingState.isOpen())
	{
		const quint64 seq = workingState.enqueueStateUpdate(*restoredXmlOpt, manifestJson);
		workingState.waitForSequence(seq);
	}

	result.success = true;
	result.versionId = versionId.trimmed();
	result.variationName = currentVariationName();
	result.restoredProjectXml = *restoredXmlOpt;
	if (result.missingAssets.isEmpty())
	{
		result.userMessage = QStringLiteral("Version restored. Save the project when you are ready to update the project file.");
	}
	else
	{
		result.userMessage = QStringLiteral(
			"Version restored with %1 missing audio or resource file(s). Save the project when you are ready to update the project file.")
			.arg(result.missingAssets.size());
	}
	return result;
}

std::vector<ProjectVariation> ProjectHistoryService::listVariations(const ProjectWorkingState* workingState) const
{
	std::vector<ProjectVariation> result;
	if (!m_initialized)
	{
		return result;
	}

	const QString currentBranch = readCurrentBranch();
	const QStringList branches = listInternalBranches();
	result.reserve(static_cast<std::size_t>(branches.size()));

	for (const QString& branch : branches)
	{
		ProjectVariation var;
		var.internalBranchName = branch;
		var.name = variationDisplayNameForBranch(branch);
		var.isCurrent = (branch == currentBranch);

		const ProcessResult countRes = runGit({
			QStringLiteral("rev-list"),
			QStringLiteral("--count"),
			branch
		});
		if (countRes.started && !countRes.timedOut && countRes.exitCode == 0)
		{
			var.versionCount = QString::fromUtf8(countRes.stdoutData).trimmed().toInt();
		}

		const QString tipId = latestCommitForBranch(branch);
		if (!tipId.isEmpty())
		{
			const ProcessResult dateRes = runGit({
				QStringLiteral("log"),
				QStringLiteral("-n"),
				QStringLiteral("1"),
				QStringLiteral("--format=%ct"),
				tipId
			});
			if (dateRes.started && !dateRes.timedOut && dateRes.exitCode == 0)
			{
				var.lastUpdatedMs = QString::fromUtf8(dateRes.stdoutData).trimmed().toLongLong() * 1000LL;
			}
		}

		if (workingState && workingState->isOpen())
		{
			const auto snap = workingState->readBranchSnapshot(branch);
			if (snap.has_value())
			{
				var.hasUnpublishedWorkingChanges = snap->dirtySinceSave;
				if (snap->updatedAtMs > var.lastUpdatedMs)
				{
					var.lastUpdatedMs = snap->updatedAtMs;
				}
			}
		}

		result.push_back(std::move(var));
	}

	return result;
}

HistoryOperationResult ProjectHistoryService::createVariation(const QString& variationName,
	ProjectWorkingState& workingState,
	const QString& projectDir)
{
	Q_UNUSED(projectDir);
	HistoryOperationResult result;
	if (!m_initialized)
	{
		result.userErrorMessage = QStringLiteral("Project History has not been enabled for this project yet.");
		return result;
	}

	const QString trimmed = variationName.trimmed();
	if (trimmed.isEmpty())
	{
		result.userErrorMessage = QStringLiteral("Please enter a name for the new variation.");
		return result;
	}

	const QString newBranch = sanitizeBranchName(trimmed);
	if (branchExists(newBranch))
	{
		result.userErrorMessage = QStringLiteral("A variation with this name already exists. Please choose a different name.");
		return result;
	}

	if (workingState.isOpen())
	{
		workingState.flush();
	}

	const QString oldBranch = readCurrentBranch();
	const QByteArray seedXml = readWorkingXml(workingState, oldBranch.isEmpty() ? QString::fromLatin1(kMainBranch) : oldBranch);

	const ProcessResult checkoutRes = runGit({
		QStringLiteral("checkout"),
		QStringLiteral("-b"),
		newBranch
	});
	if (!checkoutRes.started || checkoutRes.timedOut || checkoutRes.exitCode != 0)
	{
		result.userErrorMessage = translateBackendError(
			QStringLiteral("create variation"),
			checkoutRes.started ? QString::fromUtf8(checkoutRes.stderrData) : QStringLiteral("failed to start"));
		return result;
	}

	saveVariationDisplayName(newBranch, trimmed);

	QByteArray restoredXml;
	if (workingState.isOpen())
	{
		QString wsErr;
		if (!workingState.switchBranchState(newBranch, seedXml, &restoredXml, &wsErr))
		{
			// Roll back Git branch switch so working state and history remain consistent.
			if (!oldBranch.isEmpty())
			{
				runGit({QStringLiteral("checkout"), oldBranch});
			}
			m_lastDeveloperDiagnostic = QStringLiteral("WorkingState switch failed: %1").arg(wsErr);
			result.userErrorMessage = translateBackendError(QStringLiteral("create variation"), wsErr);
			return result;
		}
	}
	else
	{
		restoredXml = seedXml;
	}

	captureKnownRepositoryState();

	result.success = true;
	result.variationName = trimmed;
	result.restoredProjectXml = restoredXml;
	result.userMessage = sanitizeUserMessage(
		QStringLiteral("Created and switched to variation \"%1\".").arg(trimmed),
		QStringLiteral("Created and switched to the new variation."));
	return result;
}

HistoryOperationResult ProjectHistoryService::switchVariation(const QString& variationName,
	ProjectWorkingState& workingState,
	const QString& projectDir)
{
	Q_UNUSED(projectDir);
	HistoryOperationResult result;
	if (!m_initialized)
	{
		result.userErrorMessage = QStringLiteral("Project History has not been enabled for this project yet.");
		return result;
	}

	const QString targetBranch = resolveBranchForVariationName(variationName);
	if (!branchExists(targetBranch))
	{
		result.userErrorMessage = QStringLiteral("The selected variation could not be found.");
		return result;
	}

	const QString displayName = variationDisplayNameForBranch(targetBranch);
	const QString oldBranch = readCurrentBranch();
	if (oldBranch == targetBranch)
	{
		result.success = true;
		result.variationName = displayName;
		result.restoredProjectXml = readWorkingXml(workingState, targetBranch);
		result.userMessage = sanitizeUserMessage(
			QStringLiteral("Already on variation \"%1\".").arg(displayName),
			QStringLiteral("Already on the selected variation."));
		return result;
	}

	if (workingState.isOpen())
	{
		workingState.flush();
	}

	QByteArray fallbackXml;
	const QString targetTip = latestCommitForBranch(targetBranch);
	if (!targetTip.isEmpty())
	{
		const auto tipXmlOpt = readFileAtCommit(targetTip, QString::fromLatin1(kProjectFileName));
		if (tipXmlOpt.has_value())
		{
			fallbackXml = *tipXmlOpt;
		}
	}

	QByteArray restoredXml;
	if (workingState.isOpen())
	{
		QString wsErr;
		if (!workingState.switchBranchState(targetBranch, fallbackXml, &restoredXml, &wsErr))
		{
			m_lastDeveloperDiagnostic = QStringLiteral("WorkingState switch failed: %1").arg(wsErr);
			result.userErrorMessage = translateBackendError(QStringLiteral("switch variation"), wsErr);
			return result;
		}
	}
	else
	{
		restoredXml = fallbackXml;
	}

	const ProcessResult checkoutRes = runGit({
		QStringLiteral("checkout"),
		targetBranch
	});
	if (!checkoutRes.started || checkoutRes.timedOut || checkoutRes.exitCode != 0)
	{
		if (workingState.isOpen() && !oldBranch.isEmpty())
		{
			QByteArray rollbackXml;
			workingState.switchBranchState(oldBranch, {}, &rollbackXml, nullptr);
		}
		result.userErrorMessage = translateBackendError(
			QStringLiteral("switch variation"),
			checkoutRes.started ? QString::fromUtf8(checkoutRes.stderrData) : QStringLiteral("failed to start"));
		return result;
	}

	captureKnownRepositoryState();

	result.success = true;
	result.variationName = displayName;
	result.restoredProjectXml = restoredXml;
	result.userMessage = sanitizeUserMessage(
		QStringLiteral("Switched to variation \"%1\".").arg(displayName),
		QStringLiteral("Switched to the selected variation."));
	return result;
}

SemanticComparisonResult ProjectHistoryService::compareXmlDocuments(const QByteArray& fromXml,
	const QByteArray& toXml,
	const QString& fromLabel,
	const QString& toLabel) const
{
	SemanticComparisonResult result;
	result.fromLabel = fromLabel;
	result.toLabel = toLabel;

	QDomDocument fromDoc;
	QDomDocument toDoc;
	if (!fromDoc.setContent(fromXml) || !toDoc.setContent(toXml))
	{
		result.userErrorMessage = QStringLiteral("Could not compare the selected versions because the project data could not be read.");
		return result;
	}

	const QString fromCanon = ProjectSchema::canonicalizeXml(fromDoc);
	const QString toCanon = ProjectSchema::canonicalizeXml(toDoc);
	if (fromCanon == toCanon)
	{
		result.success = true;
		result.identical = true;
		result.summaryText = QStringLiteral("No musical or structural differences found.");
		return result;
	}

	const QDomElement fromRoot = fromDoc.documentElement();
	const QDomElement toRoot = toDoc.documentElement();

	// 1. Tempo & Timing
	const QDomElement fromSettings = fromRoot.firstChildElement(QStringLiteral("head"));
	const QDomElement toSettings = toRoot.firstChildElement(QStringLiteral("head"));
	if (!fromSettings.isNull() || !toSettings.isNull())
	{
		const auto compareAttr = [&](const QString& attr, const QString& label)
		{
			const QString a = fromSettings.attribute(attr);
			const QString b = toSettings.attribute(attr);
			if (a != b)
			{
				result.items.push_back({
					QStringLiteral("Tempo & Timing"),
					label,
					QStringLiteral("Changed from %1 to %2").arg(
						a.isEmpty() ? QStringLiteral("(default)") : a,
						b.isEmpty() ? QStringLiteral("(default)") : b)
				});
			}
		};
		compareAttr(QStringLiteral("bpm"), QStringLiteral("Tempo (BPM)"));
		compareAttr(QStringLiteral("timesig_numerator"), QStringLiteral("Time signature numerator"));
		compareAttr(QStringLiteral("timesig_denominator"), QStringLiteral("Time signature denominator"));
		compareAttr(QStringLiteral("mastervol"), QStringLiteral("Master volume"));
		compareAttr(QStringLiteral("masterpitch"), QStringLiteral("Master pitch"));
	}

	// 2. Tracks, Clips & Plugins
	const auto collectTracks = [](const QDomElement& root) -> std::map<QString, QDomElement>
	{
		std::map<QString, QDomElement> map;
		const QDomNodeList list = root.elementsByTagName(QStringLiteral("track"));
		for (int i = 0; i < list.count(); ++i)
		{
			const QDomElement elem = list.at(i).toElement();
			const QString baseKey = buildTrackKey(elem, i);
			QString key = baseKey;
			int suffix = 2;
			while (map.count(key) > 0)
			{
				key = QStringLiteral("%1 (%2)").arg(baseKey).arg(suffix++);
			}
			map.emplace(key, elem);
		}
		return map;
	};

	const auto fromTracks = collectTracks(fromRoot);
	const auto toTracks = collectTracks(toRoot);

	for (const auto& [name, toElem] : toTracks)
	{
		if (fromTracks.count(name) == 0)
		{
			const int clipCount = countClipsInTrack(toElem);
			result.items.push_back({
				QStringLiteral("Tracks"),
				name,
				clipCount > 0
					? QStringLiteral("Added track with %1 clip(s)").arg(clipCount)
					: QStringLiteral("Added track")
			});
			continue;
		}
		const QDomElement& fromElem = fromTracks.at(name);

		if (fromElem.attribute(QStringLiteral("muted")) != toElem.attribute(QStringLiteral("muted")))
		{
			const bool nowMuted = (toElem.attribute(QStringLiteral("muted")) == QStringLiteral("1"));
			result.items.push_back({
				QStringLiteral("Tracks"),
				name,
				nowMuted ? QStringLiteral("Muted") : QStringLiteral("Unmuted")
			});
		}
		if (fromElem.attribute(QStringLiteral("solo")) != toElem.attribute(QStringLiteral("solo")))
		{
			const bool nowSolo = (toElem.attribute(QStringLiteral("solo")) == QStringLiteral("1"));
			result.items.push_back({
				QStringLiteral("Tracks"),
				name,
				nowSolo ? QStringLiteral("Soloed") : QStringLiteral("Unsoloed")
			});
		}

		const int fromClips = countClipsInTrack(fromElem);
		const int toClips = countClipsInTrack(toElem);
		const QString fromClipSig = collectClipsSignature(fromElem);
		const QString toClipSig = collectClipsSignature(toElem);
		if (fromClipSig != toClipSig)
		{
			if (fromClips != toClips)
			{
				result.items.push_back({
					QStringLiteral("Clips"),
					name,
					QStringLiteral("Clip count changed from %1 to %2").arg(fromClips).arg(toClips)
				});
			}
			else
			{
				result.items.push_back({
					QStringLiteral("Clips"),
					name,
					QStringLiteral("Clip arrangement or notes changed")
				});
			}
		}

		const QByteArray fromTrackBytes = serializeElementCanonical(fromElem);
		const QByteArray toTrackBytes = serializeElementCanonical(toElem);
		if (fromTrackBytes != toTrackBytes)
		{
			const bool opaqueChanged = containsOpaquePluginState(fromElem) || containsOpaquePluginState(toElem);
			if (opaqueChanged)
			{
				result.items.push_back({
					QStringLiteral("Plugins & Sounds"),
					name,
					QStringLiteral("Instrument or plugin settings changed")
				});
			}
			else if (fromClipSig == toClipSig
				&& collectElementAttributesFingerprint(fromElem) != collectElementAttributesFingerprint(toElem))
			{
				result.items.push_back({
					QStringLiteral("Tracks"),
					name,
					QStringLiteral("Track settings updated")
				});
			}
		}
	}

	for (const auto& [name, fromElem] : fromTracks)
	{
		Q_UNUSED(fromElem);
		if (toTracks.count(name) == 0)
		{
			result.items.push_back({
				QStringLiteral("Tracks"),
				name,
				QStringLiteral("Removed track")
			});
		}
	}

	// 3. Mixer channels
	const auto collectMixerChannels = [](const QDomElement& root) -> std::map<QString, QDomElement>
	{
		std::map<QString, QDomElement> map;
		const QDomNodeList list = root.elementsByTagName(QStringLiteral("mixerchannel"));
		for (int i = 0; i < list.count(); ++i)
		{
			const QDomElement elem = list.at(i).toElement();
			const QString num = elem.attribute(QStringLiteral("num"), QString::number(i));
			map.emplace(num, elem);
		}
		return map;
	};

	const auto fromMixer = collectMixerChannels(fromRoot);
	const auto toMixer = collectMixerChannels(toRoot);
	for (const auto& [num, toChan] : toMixer)
	{
		const QString chanName = toChan.attribute(QStringLiteral("name")).isEmpty()
			? QStringLiteral("Channel %1").arg(num)
			: toChan.attribute(QStringLiteral("name"));
		if (fromMixer.count(num) == 0)
		{
			result.items.push_back({
				QStringLiteral("Mixer"),
				chanName,
				QStringLiteral("Added mixer channel")
			});
			continue;
		}
		if (serializeElementCanonical(fromMixer.at(num)) != serializeElementCanonical(toChan))
		{
			result.items.push_back({
				QStringLiteral("Mixer"),
				chanName,
				QStringLiteral("Mixer levels, routing, or effects changed")
			});
		}
	}
	for (const auto& [num, fromChan] : fromMixer)
	{
		if (toMixer.count(num) == 0)
		{
			const QString chanName = fromChan.attribute(QStringLiteral("name")).isEmpty()
				? QStringLiteral("Channel %1").arg(num)
				: fromChan.attribute(QStringLiteral("name"));
			result.items.push_back({
				QStringLiteral("Mixer"),
				chanName,
				QStringLiteral("Removed mixer channel")
			});
		}
	}

	if (result.items.empty())
	{
		result.items.push_back({
			QStringLiteral("Project Data"),
			QStringLiteral("Other settings"),
			QStringLiteral("Project details were updated")
		});
	}

	result.success = true;
	result.identical = false;
	result.summaryText = QStringLiteral("%1 difference(s) found between \"%2\" and \"%3\".")
		.arg(result.items.size())
		.arg(fromLabel, toLabel);
	if (containsForbiddenVcsTerms(result.summaryText))
	{
		result.summaryText = QStringLiteral("%1 difference(s) found.").arg(result.items.size());
	}
	return result;
}

SemanticComparisonResult ProjectHistoryService::compareVersions(
	const QString& fromVersionId,
	const QString& toVersionId) const
{
	SemanticComparisonResult result;
	if (!m_initialized)
	{
		result.userErrorMessage = QStringLiteral("Project History has not been enabled for this project yet.");
		return result;
	}

	QString err;
	const auto fromXml = inspectVersionXml(fromVersionId, &err);
	if (!fromXml.has_value())
	{
		result.userErrorMessage = err;
		return result;
	}
	const auto toXml = inspectVersionXml(toVersionId, &err);
	if (!toXml.has_value())
	{
		result.userErrorMessage = err;
		return result;
	}

	QString fromLabel = QStringLiteral("Earlier version");
	QString toLabel = QStringLiteral("Later version");
	if (const auto m1 = readFileAtCommit(fromVersionId.trimmed(), QString::fromLatin1(kVersionMetaFileName)))
	{
		const auto parsed = parseVersionMetaJson(*m1);
		if (parsed.valid && !parsed.label.isEmpty() && !containsForbiddenVcsTerms(parsed.label))
		{
			fromLabel = parsed.label;
		}
	}
	if (const auto m2 = readFileAtCommit(toVersionId.trimmed(), QString::fromLatin1(kVersionMetaFileName)))
	{
		const auto parsed = parseVersionMetaJson(*m2);
		if (parsed.valid && !parsed.label.isEmpty() && !containsForbiddenVcsTerms(parsed.label))
		{
			toLabel = parsed.label;
		}
	}

	return compareXmlDocuments(*fromXml, *toXml, fromLabel, toLabel);
}

SemanticComparisonResult ProjectHistoryService::compareWithCurrent(
	const QString& versionId,
	const ProjectWorkingState& workingState) const
{
	SemanticComparisonResult result;
	if (!m_initialized)
	{
		result.userErrorMessage = QStringLiteral("Project History has not been enabled for this project yet.");
		return result;
	}

	QString err;
	const auto versionXml = inspectVersionXml(versionId, &err);
	if (!versionXml.has_value())
	{
		result.userErrorMessage = err;
		return result;
	}

	const QString curBranch = readCurrentBranch();
	const QByteArray currentXml = readWorkingXml(
		workingState,
		curBranch.isEmpty() ? QString::fromLatin1(kMainBranch) : curBranch);
	if (currentXml.isEmpty())
	{
		result.userErrorMessage = QStringLiteral("Could not read the current project state for comparison.");
		return result;
	}

	QString versionLabel = QStringLiteral("Saved version");
	if (const auto metaBytes = readFileAtCommit(versionId.trimmed(), QString::fromLatin1(kVersionMetaFileName)))
	{
		const auto parsed = parseVersionMetaJson(*metaBytes);
		if (parsed.valid && !parsed.label.isEmpty() && !containsForbiddenVcsTerms(parsed.label))
		{
			versionLabel = parsed.label;
		}
	}

	return compareXmlDocuments(*versionXml, currentXml, versionLabel, QStringLiteral("Current work"));
}

QSet<QString> ProjectHistoryService::computeAllRetainedAssets(const ProjectWorkingState* workingState) const
{
	std::vector<AssetManifest> manifests;
	const QString projectDir = m_projectFilePath.isEmpty()
		? QString()
		: QFileInfo(m_projectFilePath).absolutePath();

	if (m_initialized)
	{
		const ProcessResult res = runGit({
			QStringLiteral("rev-list"),
			QStringLiteral("--all")
		});
		if (res.started && !res.timedOut && res.exitCode == 0)
		{
			const QStringList commits = QString::fromUtf8(res.stdoutData).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
			for (const QString& commit : commits)
			{
				const auto manifest = inspectVersionAssetManifest(commit.trimmed());
				if (manifest.has_value())
				{
					manifests.push_back(*manifest);
				}
			}
		}
	}

	if (workingState && workingState->isOpen())
	{
		const QStringList branches = workingState->listBranches();
		for (const QString& branch : branches)
		{
			const auto snap = workingState->readBranchSnapshot(branch);
			if (!snap.has_value())
			{
				continue;
			}
			if (!snap->assetManifestJson.isEmpty())
			{
				const auto manifest = AssetManifest::fromJson(snap->assetManifestJson);
				if (manifest.has_value())
				{
					manifests.push_back(*manifest);
					continue;
				}
			}
			if (!snap->stateXml.isEmpty())
			{
				QDomDocument doc;
				if (doc.setContent(snap->stateXml))
				{
					manifests.push_back(ProjectAssetService::discoverAssets(doc, projectDir));
				}
			}
		}
	}

	return ProjectAssetService::computeRetainedAssets(manifests);
}

bool ProjectHistoryService::detectExternalRepositoryChanges() const
{
	if (!m_initialized)
	{
		return false;
	}
	const QString curHead = readHeadId();
	const QMap<QString, QString> curHeads = readBranchHeads();
	return (curHead != m_lastKnownHeadId) || (curHeads != m_lastKnownBranchHeads);
}

} // namespace mxm
