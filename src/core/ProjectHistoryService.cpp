/*
 * ProjectHistoryService.cpp - headless producer-friendly project version history
 *                             and variation service backed by embedded libgit2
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
#include <cstddef>
#include <map>
#include <memory>

#include <git2.h>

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
#include <QRegularExpression>
#include <QSaveFile>

#include "ProjectSchema.h"
#include "ProjectStoragePaths.h"
#include "ProjectWorkingState.h"

namespace mxm
{

namespace
{

constexpr const char* kProjectFileName = "project.mmp";
constexpr const char* kAssetManifestFileName = "asset-manifest.json";
constexpr const char* kVersionMetaFileName = "version-meta.json";
constexpr const char* kGitIgnoreFileName = ".gitignore";
constexpr const char* kMainBranch = "main";
constexpr const char* kDefaultMainVariationName = "Main";
constexpr const char* kAuthorName = "MXM Producer";
constexpr const char* kAuthorEmail = "local@mxm.invalid";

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

// Process-lifetime libgit2 runtime guard.
struct LibGit2Runtime
{
	LibGit2Runtime() { git_libgit2_init(); }
	~LibGit2Runtime() { git_libgit2_shutdown(); }
	LibGit2Runtime(const LibGit2Runtime&) = delete;
	LibGit2Runtime& operator=(const LibGit2Runtime&) = delete;
};

void ensureLibGit2Initialized()
{
	static LibGit2Runtime s_runtime;
	(void)s_runtime;
}

struct GitRepoDeleter { void operator()(git_repository* p) const noexcept { if (p) { git_repository_free(p); } } };
struct GitIndexDeleter { void operator()(git_index* p) const noexcept { if (p) { git_index_free(p); } } };
struct GitTreeDeleter { void operator()(git_tree* p) const noexcept { if (p) { git_tree_free(p); } } };
struct GitTreeEntryDeleter { void operator()(git_tree_entry* p) const noexcept { if (p) { git_tree_entry_free(p); } } };
struct GitCommitDeleter { void operator()(git_commit* p) const noexcept { if (p) { git_commit_free(p); } } };
struct GitRefDeleter { void operator()(git_reference* p) const noexcept { if (p) { git_reference_free(p); } } };
struct GitObjDeleter { void operator()(git_object* p) const noexcept { if (p) { git_object_free(p); } } };
struct GitSigDeleter { void operator()(git_signature* p) const noexcept { if (p) { git_signature_free(p); } } };
struct GitRevwalkDeleter { void operator()(git_revwalk* p) const noexcept { if (p) { git_revwalk_free(p); } } };
struct GitBlobDeleter { void operator()(git_blob* p) const noexcept { if (p) { git_blob_free(p); } } };
struct GitConfigDeleter { void operator()(git_config* p) const noexcept { if (p) { git_config_free(p); } } };
struct GitBranchIterDeleter { void operator()(git_branch_iterator* p) const noexcept { if (p) { git_branch_iterator_free(p); } } };

using GitRepoPtr = std::unique_ptr<git_repository, GitRepoDeleter>;
using GitIndexPtr = std::unique_ptr<git_index, GitIndexDeleter>;
using GitTreePtr = std::unique_ptr<git_tree, GitTreeDeleter>;
using GitTreeEntryPtr = std::unique_ptr<git_tree_entry, GitTreeEntryDeleter>;
using GitCommitPtr = std::unique_ptr<git_commit, GitCommitDeleter>;
using GitRefPtr = std::unique_ptr<git_reference, GitRefDeleter>;
using GitObjPtr = std::unique_ptr<git_object, GitObjDeleter>;
using GitSigPtr = std::unique_ptr<git_signature, GitSigDeleter>;
using GitRevwalkPtr = std::unique_ptr<git_revwalk, GitRevwalkDeleter>;
using GitBlobPtr = std::unique_ptr<git_blob, GitBlobDeleter>;
using GitConfigPtr = std::unique_ptr<git_config, GitConfigDeleter>;
using GitBranchIterPtr = std::unique_ptr<git_branch_iterator, GitBranchIterDeleter>;

struct GitBufGuard
{
	git_buf buf = GIT_BUF_INIT;
	GitBufGuard() = default;
	~GitBufGuard() { git_buf_dispose(&buf); }
	GitBufGuard(const GitBufGuard&) = delete;
	GitBufGuard& operator=(const GitBufGuard&) = delete;
};

QString lastGitErrorMessage()
{
	const git_error* err = git_error_last();
	if (err && err->message)
	{
		return QString::fromUtf8(err->message);
	}
	return {};
}

QString oidToHex(const git_oid& oid)
{
	char hex[GIT_OID_HEXSZ + 1];
	git_oid_tostr(hex, sizeof(hex), &oid);
	return QString::fromLatin1(hex);
}

GitRepoPtr openRepo(const QString& repoPath, QString* diagOut = nullptr)
{
	ensureLibGit2Initialized();
	if (repoPath.isEmpty())
	{
		return nullptr;
	}
	git_repository* raw = nullptr;
	const QByteArray pathUtf8 = QDir::cleanPath(repoPath).toUtf8();
	if (git_repository_open(&raw, pathUtf8.constData()) != 0)
	{
		if (diagOut)
		{
			*diagOut = lastGitErrorMessage();
		}
		return nullptr;
	}
	return GitRepoPtr(raw);
}

GitConfigPtr openLocalConfig(git_repository* repo, QString* diagOut = nullptr)
{
	if (!repo)
	{
		return nullptr;
	}
	git_config* rawCfg = nullptr;
	if (git_repository_config(&rawCfg, repo) != 0)
	{
		if (diagOut)
		{
			*diagOut = lastGitErrorMessage();
		}
		return nullptr;
	}
	GitConfigPtr cfg(rawCfg);

	git_config* rawLocal = nullptr;
	if (git_config_open_level(&rawLocal, cfg.get(), GIT_CONFIG_LEVEL_LOCAL) != 0)
	{
		if (diagOut)
		{
			*diagOut = lastGitErrorMessage();
		}
		return nullptr;
	}
	return GitConfigPtr(rawLocal);
}

GitCommitPtr lookupCommit(git_repository* repo, const QString& id)
{
	if (!repo)
	{
		return nullptr;
	}
	const QByteArray utf8 = id.trimmed().toUtf8();
	if (utf8.isEmpty())
	{
		return nullptr;
	}
	git_oid oid{};
	if (git_oid_fromstrp(&oid, utf8.constData()) != 0)
	{
		return nullptr;
	}
	git_commit* raw = nullptr;
	const std::size_t len = static_cast<std::size_t>(utf8.size());
	const int rc = (len < GIT_OID_HEXSZ)
		? git_commit_lookup_prefix(&raw, repo, &oid, len)
		: git_commit_lookup(&raw, repo, &oid);
	if (rc != 0)
	{
		return nullptr;
	}
	return GitCommitPtr(raw);
}

GitCommitPtr lookupBranchTipCommit(git_repository* repo, const QString& branchName)
{
	if (!repo || branchName.isEmpty())
	{
		return nullptr;
	}
	git_reference* rawRef = nullptr;
	const QByteArray branchUtf8 = branchName.toUtf8();
	if (git_branch_lookup(&rawRef, repo, branchUtf8.constData(), GIT_BRANCH_LOCAL) != 0)
	{
		return nullptr;
	}
	GitRefPtr ref(rawRef);

	git_object* rawObj = nullptr;
	if (git_reference_peel(&rawObj, ref.get(), GIT_OBJECT_COMMIT) != 0)
	{
		return nullptr;
	}
	GitObjPtr obj(rawObj);
	return GitCommitPtr(reinterpret_cast<git_commit*>(obj.release()));
}

GitCommitPtr lookupHeadCommit(git_repository* repo)
{
	if (!repo)
	{
		return nullptr;
	}
	git_reference* rawHead = nullptr;
	if (git_repository_head(&rawHead, repo) != 0)
	{
		return nullptr;
	}
	GitRefPtr headRef(rawHead);

	git_object* rawObj = nullptr;
	if (git_reference_peel(&rawObj, headRef.get(), GIT_OBJECT_COMMIT) != 0)
	{
		return nullptr;
	}
	GitObjPtr obj(rawObj);
	return GitCommitPtr(reinterpret_cast<git_commit*>(obj.release()));
}

std::optional<QByteArray> readBlobFromCommit(git_repository* repo, git_commit* commit, const char* relPath)
{
	if (!repo || !commit || !relPath)
	{
		return std::nullopt;
	}
	git_tree* rawTree = nullptr;
	if (git_commit_tree(&rawTree, commit) != 0)
	{
		return std::nullopt;
	}
	GitTreePtr tree(rawTree);

	git_tree_entry* rawEntry = nullptr;
	if (git_tree_entry_bypath(&rawEntry, tree.get(), relPath) != 0)
	{
		return std::nullopt;
	}
	GitTreeEntryPtr entry(rawEntry);

	const git_oid* blobOid = git_tree_entry_id(entry.get());
	if (!blobOid)
	{
		return std::nullopt;
	}
	git_blob* rawBlob = nullptr;
	if (git_blob_lookup(&rawBlob, repo, blobOid) != 0)
	{
		return std::nullopt;
	}
	GitBlobPtr blob(rawBlob);

	const void* data = git_blob_rawcontent(blob.get());
	const git_object_size_t size = git_blob_rawsize(blob.get());
	if (size == 0)
	{
		return QByteArray();
	}
	if (!data)
	{
		return std::nullopt;
	}
	return QByteArray(static_cast<const char*>(data), static_cast<qsizetype>(size));
}

bool checkoutHeadForce(git_repository* repo, QString* diagOut)
{
	git_checkout_options opts = GIT_CHECKOUT_OPTIONS_INIT;
	opts.checkout_strategy = GIT_CHECKOUT_FORCE;
	if (git_checkout_head(repo, &opts) != 0)
	{
		if (diagOut)
		{
			*diagOut = lastGitErrorMessage();
		}
		return false;
	}
	return true;
}

bool restoreBranchTipAndWorktree(const QString& repoPath,
	const QString& branchName,
	const QString& commitId,
	QString* diagOut)
{
	QString diag;
	GitRepoPtr repo = openRepo(repoPath, &diag);
	if (!repo)
	{
		if (diagOut)
		{
			*diagOut = diag;
		}
		return false;
	}

	const QByteArray commitUtf8 = commitId.trimmed().toUtf8();
	git_oid oid{};
	if (commitUtf8.isEmpty()
		|| git_oid_fromstr(&oid, commitUtf8.constData()) != 0)
	{
		if (diagOut)
		{
			*diagOut = QStringLiteral("Previous history tip is unavailable.");
		}
		return false;
	}

	if (!branchName.trimmed().isEmpty())
	{
		const QByteArray refName = QStringLiteral("refs/heads/%1").arg(branchName).toUtf8();
		git_reference* rawRef = nullptr;
		if (git_reference_create(&rawRef, repo.get(), refName.constData(), &oid, 1,
				"restore previous history tip") != 0)
		{
			if (diagOut)
			{
				*diagOut = lastGitErrorMessage();
			}
			return false;
		}
		GitRefPtr ref(rawRef);
		if (git_repository_set_head(repo.get(), refName.constData()) != 0)
		{
			if (diagOut)
			{
				*diagOut = lastGitErrorMessage();
			}
			return false;
		}
	}
	else if (git_repository_set_head_detached(repo.get(), &oid) != 0)
	{
		if (diagOut)
		{
			*diagOut = lastGitErrorMessage();
		}
		return false;
	}

	if (!checkoutHeadForce(repo.get(), &diag))
	{
		if (diagOut)
		{
			*diagOut = diag;
		}
		return false;
	}
	return true;
}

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
	bool isAutoCheckpoint,
	int versionNumber,
	bool isVersionBump,
	const QString& versionTitle)
{
	QJsonObject obj;
	obj.insert(QStringLiteral("label"), label);
	obj.insert(QStringLiteral("description"), description);
	obj.insert(QStringLiteral("variationName"), variationName);
	obj.insert(QStringLiteral("createdAtMs"), timestampMs);
	obj.insert(QStringLiteral("isAutoCheckpoint"), isAutoCheckpoint);
	obj.insert(QStringLiteral("versionNumber"), versionNumber >= 1 ? versionNumber : 1);
	obj.insert(QStringLiteral("isVersionBump"), isVersionBump);
	obj.insert(QStringLiteral("versionTitle"), versionTitle);
	return QJsonDocument(obj).toJson(QJsonDocument::Indented);
}

struct ParsedVersionMeta
{
	QString label;
	QString description;
	QString variationName;
	qint64 createdAtMs = 0;
	bool isAutoCheckpoint = false;
	int versionNumber = 1;
	bool isVersionBump = false;
	QString versionTitle;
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
	const int parsedVersion = obj.value(QStringLiteral("versionNumber")).toInt(1);
	meta.versionNumber = parsedVersion >= 1 ? parsedVersion : 1;
	meta.isVersionBump = obj.value(QStringLiteral("isVersionBump")).toBool(false);
	meta.versionTitle = obj.value(QStringLiteral("versionTitle")).toString();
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
	return name.isEmpty() ? QStringLiteral("Remix") : name;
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

void clearHistorySuccessFields(HistoryOperationResult& result)
{
	result.success = false;
	result.restoredProjectXml.clear();
	result.assetManifestJson.clear();
	result.missingAssets.clear();
	result.userMessage.clear();
	result.alreadyOnTarget = false;
}

void saveVariationOriginCommitOnRepo(
	git_repository* repo,
	const QString& branchName,
	const QString& originCommitId,
	QString* diagnosticOut)
{
	const QString trimmed = originCommitId.trimmed();
	if (!repo || branchName.trimmed().isEmpty() || trimmed.isEmpty())
	{
		return;
	}
	QString diag;
	GitConfigPtr cfg = openLocalConfig(repo, &diag);
	if (!cfg)
	{
		if (diagnosticOut)
		{
			*diagnosticOut = diag;
		}
		return;
	}
	const QByteArray keyUtf8 = QStringLiteral("mxm.variation.%1.origin")
		.arg(sanitizeConfigKeySegment(branchName)).toUtf8();
	const QByteArray valUtf8 = trimmed.toUtf8();
	if (git_config_set_string(cfg.get(), keyUtf8.constData(), valUtf8.constData()) != 0)
	{
		if (diagnosticOut)
		{
			*diagnosticOut = lastGitErrorMessage();
		}
	}
}

QString readVariationOriginCommitFromConfig(git_config* cfg, const QString& branchName)
{
	if (!cfg || branchName.trimmed().isEmpty())
	{
		return {};
	}
	const QByteArray keyUtf8 = QStringLiteral("mxm.variation.%1.origin")
		.arg(sanitizeConfigKeySegment(branchName)).toUtf8();
	GitBufGuard buf;
	if (git_config_get_string_buf(&buf.buf, cfg, keyUtf8.constData()) == 0 && buf.buf.ptr)
	{
		return QString::fromUtf8(buf.buf.ptr, static_cast<qsizetype>(buf.buf.size)).trimmed();
	}
	return {};
}

} // namespace

QString ProjectHistoryService::repositoryPathForProject(const QString& projectFilePath)
{
	if (projectFilePath.isEmpty())
	{
		return {};
	}
	return ProjectStoragePaths::resolveReadOnlyLookup(projectFilePath).historyDir;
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
		return QStringLiteral("A remix or version with that name already exists. Please choose a different name.");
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
	if (ctx.contains(QStringLiteral("remix")) || ctx.contains(QStringLiteral("variation")))
	{
		return QStringLiteral("Could not update project remixes. Your current work has not been overwritten.");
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
	int versionNumber,
	bool isVersionBump,
	const QString& versionTitle,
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
	const QByteArray metaJson = buildVersionMetaJson(
		label,
		description,
		variationName,
		timestampMs,
		isAutoCheckpoint,
		versionNumber,
		isVersionBump,
		versionTitle);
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
	QString diag;
	GitRepoPtr repo = openRepo(m_repoPath, &diag);
	if (!repo)
	{
		m_lastDeveloperDiagnostic = diag;
		if (userErrorOut)
		{
			*userErrorOut = translateBackendError(QStringLiteral("save version"), diag);
		}
		return false;
	}

	git_index* rawIndex = nullptr;
	if (git_repository_index(&rawIndex, repo.get()) != 0)
	{
		diag = lastGitErrorMessage();
		m_lastDeveloperDiagnostic = diag;
		if (userErrorOut)
		{
			*userErrorOut = translateBackendError(QStringLiteral("save version"), diag);
		}
		return false;
	}
	GitIndexPtr index(rawIndex);

	const char* trackedFiles[] = {
		kGitIgnoreFileName,
		kProjectFileName,
		kAssetManifestFileName,
		kVersionMetaFileName
	};
	for (const char* relPath : trackedFiles)
	{
		if (git_index_add_bypath(index.get(), relPath) != 0)
		{
			diag = lastGitErrorMessage();
			m_lastDeveloperDiagnostic = diag;
			if (userErrorOut)
			{
				*userErrorOut = translateBackendError(QStringLiteral("save version"), diag);
			}
			return false;
		}
	}

	if (git_index_write(index.get()) != 0)
	{
		diag = lastGitErrorMessage();
		m_lastDeveloperDiagnostic = diag;
		if (userErrorOut)
		{
			*userErrorOut = translateBackendError(QStringLiteral("save version"), diag);
		}
		return false;
	}

	git_oid treeOid{};
	if (git_index_write_tree(&treeOid, index.get()) != 0)
	{
		diag = lastGitErrorMessage();
		m_lastDeveloperDiagnostic = diag;
		if (userErrorOut)
		{
			*userErrorOut = translateBackendError(QStringLiteral("save version"), diag);
		}
		return false;
	}

	git_tree* rawTree = nullptr;
	if (git_tree_lookup(&rawTree, repo.get(), &treeOid) != 0)
	{
		diag = lastGitErrorMessage();
		m_lastDeveloperDiagnostic = diag;
		if (userErrorOut)
		{
			*userErrorOut = translateBackendError(QStringLiteral("save version"), diag);
		}
		return false;
	}
	GitTreePtr tree(rawTree);

	git_signature* rawSig = nullptr;
	if (git_signature_now(&rawSig, kAuthorName, kAuthorEmail) != 0)
	{
		diag = lastGitErrorMessage();
		m_lastDeveloperDiagnostic = diag;
		if (userErrorOut)
		{
			*userErrorOut = translateBackendError(QStringLiteral("save version"), diag);
		}
		return false;
	}
	GitSigPtr sig(rawSig);

	GitCommitPtr parentCommit = lookupHeadCommit(repo.get());
	const git_commit* parents[1] = { parentCommit.get() };
	const std::size_t parentCount = parentCommit ? 1 : 0;

	const QString safeMsg = message.trimmed().isEmpty() ? QStringLiteral("Project version") : message.trimmed();
	const QByteArray msgUtf8 = safeMsg.toUtf8();

	git_oid commitOid{};
	if (git_commit_create(&commitOid,
		repo.get(),
		"HEAD",
		sig.get(),
		sig.get(),
		"UTF-8",
		msgUtf8.constData(),
		tree.get(),
		parentCount,
		parentCount > 0 ? parents : nullptr) != 0)
	{
		diag = lastGitErrorMessage();
		m_lastDeveloperDiagnostic = diag;
		if (userErrorOut)
		{
			*userErrorOut = translateBackendError(QStringLiteral("save version"), diag);
		}
		return false;
	}

	const QString id = oidToHex(commitOid);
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
	GitRepoPtr repo = openRepo(m_repoPath);
	if (!repo)
	{
		return false;
	}
	return lookupCommit(repo.get(), versionId) != nullptr;
}

bool ProjectHistoryService::branchExists(const QString& branchName) const
{
	if (branchName.isEmpty())
	{
		return false;
	}
	GitRepoPtr repo = openRepo(m_repoPath);
	if (!repo)
	{
		return false;
	}
	git_reference* rawRef = nullptr;
	const QByteArray branchUtf8 = branchName.toUtf8();
	if (git_branch_lookup(&rawRef, repo.get(), branchUtf8.constData(), GIT_BRANCH_LOCAL) != 0)
	{
		return false;
	}
	GitRefPtr ref(rawRef);
	return true;
}

QStringList ProjectHistoryService::listInternalBranches() const
{
	QStringList branches;
	GitRepoPtr repo = openRepo(m_repoPath);
	if (!repo)
	{
		return branches;
	}
	git_branch_iterator* rawIter = nullptr;
	if (git_branch_iterator_new(&rawIter, repo.get(), GIT_BRANCH_LOCAL) != 0)
	{
		return branches;
	}
	GitBranchIterPtr iter(rawIter);

	git_reference* rawRef = nullptr;
	git_branch_t type = GIT_BRANCH_LOCAL;
	while (git_branch_next(&rawRef, &type, iter.get()) == 0)
	{
		GitRefPtr ref(rawRef);
		const char* name = nullptr;
		if (git_branch_name(&name, ref.get()) == 0 && name)
		{
			branches.append(QString::fromUtf8(name));
		}
		rawRef = nullptr;
	}
	branches.sort();
	return branches;
}

QString ProjectHistoryService::variationDisplayNameForBranch(const QString& branchName) const
{
	GitRepoPtr repo = openRepo(m_repoPath);
	if (repo)
	{
		GitConfigPtr cfg = openLocalConfig(repo.get());
		if (cfg)
		{
			const QByteArray keyUtf8 = QStringLiteral("mxm.variation.%1.name")
				.arg(sanitizeConfigKeySegment(branchName)).toUtf8();
			GitBufGuard buf;
			if (git_config_get_string_buf(&buf.buf, cfg.get(), keyUtf8.constData()) == 0 && buf.buf.ptr)
			{
				const QString stored = QString::fromUtf8(buf.buf.ptr, static_cast<qsizetype>(buf.buf.size)).trimmed();
				if (!stored.isEmpty())
				{
					return stored;
				}
			}
		}

		GitCommitPtr tip = lookupBranchTipCommit(repo.get(), branchName);
		if (tip)
		{
			const auto metaData = readBlobFromCommit(repo.get(), tip.get(), kVersionMetaFileName);
			if (metaData.has_value())
			{
				const ParsedVersionMeta meta = parseVersionMetaJson(*metaData);
				if (meta.valid && !meta.variationName.isEmpty())
				{
					return meta.variationName;
				}
			}
		}
	}
	return friendlyVariationFromBranch(branchName);
}

void ProjectHistoryService::saveVariationDisplayName(const QString& branchName, const QString& displayName) const
{
	QString diag;
	GitRepoPtr repo = openRepo(m_repoPath, &diag);
	if (!repo)
	{
		m_lastDeveloperDiagnostic = diag;
		return;
	}
	GitConfigPtr cfg = openLocalConfig(repo.get(), &diag);
	if (!cfg)
	{
		m_lastDeveloperDiagnostic = diag;
		return;
	}
	const QByteArray keyUtf8 = QStringLiteral("mxm.variation.%1.name")
		.arg(sanitizeConfigKeySegment(branchName)).toUtf8();
	const QByteArray valUtf8 = displayName.trimmed().toUtf8();
	if (git_config_set_string(cfg.get(), keyUtf8.constData(), valUtf8.constData()) != 0)
	{
		m_lastDeveloperDiagnostic = lastGitErrorMessage();
	}
}

void ProjectHistoryService::saveVariationOriginCommit(const QString& branchName, const QString& originCommitId) const
{
	const QString trimmed = originCommitId.trimmed();
	if (branchName.trimmed().isEmpty() || trimmed.isEmpty())
	{
		return;
	}
	QString diag;
	GitRepoPtr repo = openRepo(m_repoPath, &diag);
	if (!repo)
	{
		m_lastDeveloperDiagnostic = diag;
		return;
	}
	saveVariationOriginCommitOnRepo(repo.get(), branchName, trimmed, &diag);
	if (!diag.isEmpty())
	{
		m_lastDeveloperDiagnostic = diag;
	}
}

QString ProjectHistoryService::readVariationOriginCommit(const QString& branchName) const
{
	if (branchName.trimmed().isEmpty())
	{
		return {};
	}
	GitRepoPtr repo = openRepo(m_repoPath);
	if (!repo)
	{
		return {};
	}
	GitConfigPtr cfg = openLocalConfig(repo.get());
	return readVariationOriginCommitFromConfig(cfg.get(), branchName);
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
	return sanitizeBranchName(trimmed);
}

QString ProjectHistoryService::readCurrentBranch() const
{
	GitRepoPtr repo = openRepo(m_repoPath);
	if (!repo)
	{
		return {};
	}
	git_reference* rawHead = nullptr;
	if (git_repository_head(&rawHead, repo.get()) != 0)
	{
		return {};
	}
	GitRefPtr head(rawHead);
	if (git_repository_head_detached(repo.get()) == 1)
	{
		return {};
	}
	const char* shorthand = git_reference_shorthand(head.get());
	return shorthand ? QString::fromUtf8(shorthand) : QString();
}

QString ProjectHistoryService::readHeadId() const
{
	GitRepoPtr repo = openRepo(m_repoPath);
	if (!repo)
	{
		return {};
	}
	GitCommitPtr headCommit = lookupHeadCommit(repo.get());
	if (!headCommit)
	{
		return {};
	}
	const git_oid* oid = git_commit_id(headCommit.get());
	return oid ? oidToHex(*oid) : QString();
}

QMap<QString, QString> ProjectHistoryService::readBranchHeads() const
{
	QMap<QString, QString> heads;
	GitRepoPtr repo = openRepo(m_repoPath);
	if (!repo)
	{
		return heads;
	}
	git_branch_iterator* rawIter = nullptr;
	if (git_branch_iterator_new(&rawIter, repo.get(), GIT_BRANCH_LOCAL) != 0)
	{
		return heads;
	}
	GitBranchIterPtr iter(rawIter);

	git_reference* rawRef = nullptr;
	git_branch_t type = GIT_BRANCH_LOCAL;
	while (git_branch_next(&rawRef, &type, iter.get()) == 0)
	{
		GitRefPtr ref(rawRef);
		const char* name = nullptr;
		if (git_branch_name(&name, ref.get()) == 0 && name)
		{
			git_object* rawObj = nullptr;
			if (git_reference_peel(&rawObj, ref.get(), GIT_OBJECT_COMMIT) == 0)
			{
				GitObjPtr obj(rawObj);
				const git_oid* oid = git_object_id(obj.get());
				if (oid)
				{
					heads.insert(QString::fromUtf8(name), oidToHex(*oid));
				}
			}
		}
		rawRef = nullptr;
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
	GitRepoPtr repo = openRepo(m_repoPath);
	if (!repo)
	{
		return std::nullopt;
	}
	GitCommitPtr commit = lookupCommit(repo.get(), commitId);
	if (!commit)
	{
		return std::nullopt;
	}
	const QByteArray relUtf8 = relPath.toUtf8();
	return readBlobFromCommit(repo.get(), commit.get(), relUtf8.constData());
}

QString ProjectHistoryService::latestCommitForBranch(const QString& branchName) const
{
	GitRepoPtr repo = openRepo(m_repoPath);
	if (!repo)
	{
		return {};
	}
	GitCommitPtr commit = lookupBranchTipCommit(repo.get(), branchName);
	if (!commit)
	{
		return {};
	}
	const git_oid* oid = git_commit_id(commit.get());
	return oid ? oidToHex(*oid) : QString();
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
	ensureLibGit2Initialized();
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

	QString storageErr;
	const ProjectStorageLocation location = ProjectStoragePaths::resolveForProject(
		m_projectFilePath, {}, &storageErr);
	if (!location.isValid())
	{
		m_lastDeveloperDiagnostic = QStringLiteral("Failed to resolve project storage: %1").arg(storageErr);
		if (userErrorOut)
		{
			*userErrorOut = storageErr.isEmpty()
				? ProjectStoragePaths::unwritableAppDataErrorMessage(ProjectStoragePaths::projectHistoryRoot())
				: storageErr;
		}
		return false;
	}

	const auto verifyRepo = [](const QString& path) {
		return openRepo(path) != nullptr;
	};
	const LegacyMigrationResult migration = ProjectStoragePaths::migrateLegacyStorageIfNeeded(
		m_projectFilePath, location, verifyRepo);
	if (!migration.ok)
	{
		m_lastDeveloperDiagnostic = migration.developerDiagnostic;
		if (userErrorOut)
		{
			*userErrorOut = migration.userErrorMessage.isEmpty()
				? translateBackendError(QStringLiteral("history setup"), migration.developerDiagnostic)
				: migration.userErrorMessage;
		}
		return false;
	}

	m_repoPath = location.historyDir;

	if (verifyRepo(m_repoPath))
	{
		return openHistory(m_projectFilePath, userErrorOut);
	}

	if (!QDir().mkpath(m_repoPath))
	{
		m_lastDeveloperDiagnostic = QStringLiteral("Failed to create history directory: %1").arg(m_repoPath);
		if (userErrorOut)
		{
			*userErrorOut = ProjectStoragePaths::unwritableAppDataErrorMessage(m_repoPath);
		}
		return false;
	}

	git_repository_init_options initOpts = GIT_REPOSITORY_INIT_OPTIONS_INIT;
	initOpts.flags = GIT_REPOSITORY_INIT_MKPATH;
	initOpts.initial_head = kMainBranch;

	git_repository* rawRepo = nullptr;
	const QByteArray pathUtf8 = QDir::cleanPath(m_repoPath).toUtf8();
	if (git_repository_init_ext(&rawRepo, pathUtf8.constData(), &initOpts) != 0)
	{
		const QString diag = lastGitErrorMessage();
		m_lastDeveloperDiagnostic = diag;
		if (userErrorOut)
		{
			*userErrorOut = translateBackendError(QStringLiteral("history setup"), diag);
		}
		return false;
	}
	{
		GitRepoPtr repo(rawRepo);
		GitConfigPtr cfg = openLocalConfig(repo.get());
		if (cfg)
		{
			git_config_set_string(cfg.get(), "user.name", kAuthorName);
			git_config_set_string(cfg.get(), "user.email", kAuthorEmail);
			git_config_set_bool(cfg.get(), "core.autocrlf", 0);
		}
	}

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
		1,
		true,
		QStringLiteral("Version 1"),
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

bool ProjectHistoryService::ensureInitialized(const QString& projectFilePath,
	const QByteArray& initialProjectXml,
	ProjectWorkingState* workingState,
	QString* userErrorOut)
{
	if (projectFilePath.isEmpty())
	{
		if (userErrorOut)
		{
			*userErrorOut = QStringLiteral("Please save the project to a file before enabling Project History.");
		}
		return false;
	}

	const QFileInfo info(projectFilePath);
	const QString absPath = info.absoluteFilePath();
	const ProjectStorageLocation lookup = ProjectStoragePaths::resolveReadOnlyLookup(absPath);
	const auto verifyRepo = [](const QString& path) {
		return openRepo(path) != nullptr;
	};
	const QString legacyRepo = ProjectStoragePaths::legacyHistoryPathForProject(absPath);
	const bool hasTargetRepo = verifyRepo(lookup.historyDir);
	const bool hasLegacyRepo = !legacyRepo.isEmpty() && QFileInfo(legacyRepo).isDir() && verifyRepo(legacyRepo);

	if (hasTargetRepo || hasLegacyRepo)
	{
		if (openHistory(projectFilePath, userErrorOut))
		{
			return true;
		}
		if (userErrorOut && (userErrorOut->isEmpty()
			|| *userErrorOut == QStringLiteral("Project History has not been enabled for this project yet.")))
		{
			*userErrorOut = translateBackendError(QStringLiteral("history setup"), m_lastDeveloperDiagnostic);
		}
		return false;
	}
	return initializeHistory(projectFilePath, initialProjectXml, workingState, userErrorOut);
}

bool ProjectHistoryService::openHistory(const QString& projectFilePath, QString* userErrorOut)
{
	ensureLibGit2Initialized();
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
	const QString absPath = info.absoluteFilePath();
	const ProjectStorageLocation lookup = ProjectStoragePaths::resolveReadOnlyLookup(absPath);
	QString repoPath = lookup.historyDir;

	const auto verifyRepo = [](const QString& path) {
		return openRepo(path) != nullptr;
	};

	QString diag;
	GitRepoPtr repo = openRepo(repoPath, &diag);
	if (!repo)
	{
		// Check for legacy adjacent .mxm-history/<slug>-<hash> repository and migrate non-destructively.
		const QString legacyRepo = ProjectStoragePaths::legacyHistoryPathForProject(absPath);
		if (!legacyRepo.isEmpty() && QFileInfo(legacyRepo).isDir() && verifyRepo(legacyRepo))
		{
			QString storageErr;
			const ProjectStorageLocation target = ProjectStoragePaths::resolveForProject(
				absPath, {}, &storageErr);
			if (!target.isValid())
			{
				m_initialized = false;
				m_lastDeveloperDiagnostic = storageErr;
				if (userErrorOut)
				{
					*userErrorOut = storageErr.isEmpty()
						? ProjectStoragePaths::unwritableAppDataErrorMessage(ProjectStoragePaths::projectHistoryRoot())
						: storageErr;
				}
				return false;
			}
			const LegacyMigrationResult migration = ProjectStoragePaths::migrateLegacyStorageIfNeeded(
				absPath, target, verifyRepo);
			if (!migration.ok)
			{
				m_initialized = false;
				m_lastDeveloperDiagnostic = migration.developerDiagnostic;
				if (userErrorOut)
				{
					*userErrorOut = migration.userErrorMessage.isEmpty()
						? ProjectStoragePaths::unwritableAppDataErrorMessage(target.projectDir)
						: migration.userErrorMessage;
				}
				return false;
			}
			repoPath = target.historyDir;
			diag.clear();
			repo = openRepo(repoPath, &diag);
		}
	}

	if (!repo)
	{
		m_initialized = false;
		m_lastDeveloperDiagnostic = diag.isEmpty()
			? QStringLiteral("No history storage at %1").arg(repoPath)
			: diag;
		if (userErrorOut)
		{
			*userErrorOut = QStringLiteral("Project History has not been enabled for this project yet.");
		}
		return false;
	}

	m_projectFilePath = absPath;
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

int ProjectHistoryService::currentVersionNumber(const QString& variationName) const
{
	if (!m_initialized)
	{
		return 1;
	}

	QString targetBranch;
	if (!variationName.trimmed().isEmpty())
	{
		targetBranch = resolveBranchForVariationName(variationName);
		if (!branchExists(targetBranch))
		{
			return 1;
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

	GitRepoPtr repo = openRepo(m_repoPath);
	if (!repo)
	{
		return 1;
	}
	GitCommitPtr tip = lookupBranchTipCommit(repo.get(), targetBranch);
	if (!tip)
	{
		return 1;
	}
	const auto metaBytes = readBlobFromCommit(repo.get(), tip.get(), kVersionMetaFileName);
	if (metaBytes.has_value())
	{
		const ParsedVersionMeta meta = parseVersionMetaJson(*metaBytes);
		if (meta.valid && meta.versionNumber >= 1)
		{
			return meta.versionNumber;
		}
	}
	return 1;
}

LightweightHistorySummary ProjectHistoryService::readLightweightSummary() const
{
	LightweightHistorySummary summary;
	if (!m_initialized)
	{
		summary.userErrorMessage = QStringLiteral("Project History has not been enabled for this project yet.");
		return summary;
	}

	QString diag;
	GitRepoPtr repo = openRepo(m_repoPath, &diag);
	if (!repo)
	{
		m_lastDeveloperDiagnostic = diag;
		summary.userErrorMessage = translateBackendError(QStringLiteral("history summary"), diag);
		return summary;
	}

	QString activeBranch;
	{
		git_reference* rawHead = nullptr;
		if (git_repository_head(&rawHead, repo.get()) == 0)
		{
			GitRefPtr head(rawHead);
			if (git_repository_head_detached(repo.get()) != 1)
			{
				const char* shorthand = git_reference_shorthand(head.get());
				if (shorthand)
				{
					activeBranch = QString::fromUtf8(shorthand);
				}
			}
		}
	}
	if (activeBranch.isEmpty())
	{
		activeBranch = QString::fromLatin1(kMainBranch);
	}
	summary.activeInternalBranch = activeBranch;

	GitConfigPtr cfg = openLocalConfig(repo.get());
	QStringList internalBranches;
	{
		git_branch_iterator* rawIter = nullptr;
		if (git_branch_iterator_new(&rawIter, repo.get(), GIT_BRANCH_LOCAL) == 0)
		{
			GitBranchIterPtr iter(rawIter);
			git_reference* rawRef = nullptr;
			git_branch_t type = GIT_BRANCH_LOCAL;
			while (git_branch_next(&rawRef, &type, iter.get()) == 0)
			{
				GitRefPtr ref(rawRef);
				const char* name = nullptr;
				if (git_branch_name(&name, ref.get()) == 0 && name)
				{
					internalBranches.append(QString::fromUtf8(name));
				}
				rawRef = nullptr;
			}
		}
	}
	internalBranches.sort();

	auto readDisplayNameFromRepo = [&](const QString& branch, const ParsedVersionMeta* tipMeta) -> QString {
		if (cfg)
		{
			const QByteArray keyUtf8 = QStringLiteral("mxm.variation.%1.name")
				.arg(sanitizeConfigKeySegment(branch)).toUtf8();
			GitBufGuard buf;
			if (git_config_get_string_buf(&buf.buf, cfg.get(), keyUtf8.constData()) == 0 && buf.buf.ptr)
			{
				const QString stored = QString::fromUtf8(buf.buf.ptr, static_cast<qsizetype>(buf.buf.size)).trimmed();
				if (!stored.isEmpty())
				{
					return stored;
				}
			}
		}
		if (tipMeta && tipMeta->valid && !tipMeta->variationName.isEmpty())
		{
			return tipMeta->variationName;
		}
		return friendlyVariationFromBranch(branch);
	};

	summary.currentVersionNumber = 1;
	for (const QString& branch : internalBranches)
	{
		const bool isActive = (branch == activeBranch);
		std::optional<ParsedVersionMeta> tipMeta;
		if (isActive || !cfg)
		{
			GitCommitPtr tip = lookupBranchTipCommit(repo.get(), branch);
			if (tip)
			{
				const auto metaBytes = readBlobFromCommit(repo.get(), tip.get(), kVersionMetaFileName);
				if (metaBytes.has_value())
				{
					tipMeta = parseVersionMetaJson(*metaBytes);
				}
			}
		}

		const QString displayName = readDisplayNameFromRepo(branch, tipMeta ? &(*tipMeta) : nullptr);
		summary.remixNames.append(displayName);
		if (isActive)
		{
			summary.activeRemixName = displayName;
			if (tipMeta && tipMeta->valid && tipMeta->versionNumber >= 1)
			{
				summary.currentVersionNumber = tipMeta->versionNumber;
			}
		}
	}

	if (summary.activeRemixName.isEmpty())
	{
		summary.activeRemixName = readDisplayNameFromRepo(activeBranch, nullptr);
	}
	summary.initialized = true;
	return summary;
}

std::optional<QByteArray> ProjectHistoryService::readSavedProjectXmlForCurrentBranch(QString* errorOut) const
{
	if (!m_initialized)
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("Project History has not been enabled for this project yet.");
		}
		return std::nullopt;
	}

	QString diag;
	GitRepoPtr repo = openRepo(m_repoPath, &diag);
	if (!repo)
	{
		m_lastDeveloperDiagnostic = diag;
		if (errorOut)
		{
			*errorOut = translateBackendError(QStringLiteral("load remix"), diag);
		}
		return std::nullopt;
	}

	QString branch;
	{
		git_reference* rawHead = nullptr;
		if (git_repository_head(&rawHead, repo.get()) == 0)
		{
			GitRefPtr head(rawHead);
			if (git_repository_head_detached(repo.get()) != 1)
			{
				const char* shorthand = git_reference_shorthand(head.get());
				if (shorthand)
				{
					branch = QString::fromUtf8(shorthand);
				}
			}
		}
	}
	if (branch.isEmpty())
	{
		branch = QString::fromLatin1(kMainBranch);
	}

	GitCommitPtr tip = lookupBranchTipCommit(repo.get(), branch);
	if (!tip)
	{
		m_lastDeveloperDiagnostic = QStringLiteral("Could not resolve tip for branch '%1'").arg(branch);
		if (errorOut)
		{
			*errorOut = QStringLiteral("Could not load saved project data for the active remix.");
		}
		return std::nullopt;
	}

	const auto xml = readBlobFromCommit(repo.get(), tip.get(), kProjectFileName);
	if (!xml.has_value())
	{
		m_lastDeveloperDiagnostic = QStringLiteral("Missing %1 at tip of branch '%2'")
			.arg(QLatin1String(kProjectFileName), branch);
		if (errorOut)
		{
			*errorOut = QStringLiteral("Could not load saved project data for the active remix.");
		}
		return std::nullopt;
	}
	return xml;
}

QString ProjectHistoryService::lastDeveloperDiagnostic() const
{
	return m_lastDeveloperDiagnostic;
}

HistoryOperationResult ProjectHistoryService::recordSave(const QByteArray& savedProjectXml,
	ProjectWorkingState& workingState,
	const QString& projectDir,
	const QString& note)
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
	const QByteArray rawXml = savedProjectXml.isEmpty()
		? readWorkingXml(workingState, branchForRead)
		: savedProjectXml;
	if (rawXml.isEmpty())
	{
		result.userErrorMessage = QStringLiteral("Could not read the saved project state for Project History.");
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

	const QString varName = variationDisplayNameForBranch(branchForRead);
	const int verNum = currentVersionNumber(branchForRead) + 1;
	const QString safeLabel = note.trimmed();
	const QString verTitle = safeLabel.isEmpty()
		? QStringLiteral("Version %1").arg(verNum)
		: safeLabel;
	const QString commitMsg = safeLabel.isEmpty()
		? QStringLiteral("v%1").arg(verNum)
		: safeLabel;
	const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();

	QString err;
	if (!writeSnapshotFiles(canonicalXml,
		manifest,
		safeLabel,
		QString(),
		varName,
		nowMs,
		false,
		verNum,
		true,
		verTitle,
		&err))
	{
		result.userErrorMessage = err;
		return result;
	}

	QString commitId;
	if (!commitSnapshot(commitMsg, &commitId, &err))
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
		QStringLiteral("Saved v%1 in remix \"%2\".").arg(verNum).arg(varName),
		QStringLiteral("Saved snapshot to Project History."));
	return result;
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

	const int currentVer = currentVersionNumber(branchForRead);
	QString currentTitle = QStringLiteral("Version %1").arg(currentVer);
	const auto existing = listVersions(branchForRead);
	if (!existing.empty() && !existing[0].versionTitle.isEmpty())
	{
		currentTitle = existing[0].versionTitle;
	}

	int versionNumber = currentVer;
	bool isVersionBump = false;
	QString versionTitle = currentTitle.isEmpty()
		? QStringLiteral("Version %1").arg(currentVer)
		: currentTitle;

	if (!isAutoCheckpoint)
	{
		versionNumber = currentVer + 1;
		isVersionBump = true;
		versionTitle = label.trimmed().isEmpty()
			? QStringLiteral("Version %1").arg(versionNumber)
			: label.trimmed();
	}

	const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();

	QString err;
	if (!writeSnapshotFiles(canonicalXml,
		manifest,
		safeLabel,
		description.trimmed(),
		varName,
		nowMs,
		isAutoCheckpoint,
		versionNumber,
		isVersionBump,
		versionTitle,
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
		QStringLiteral("Saved version \"%1\" in remix \"%2\".").arg(safeLabel, varName),
		QStringLiteral("Saved new version to Project History."));
	return result;
}

bool ProjectHistoryService::updateVersionMetadata(const QString& versionId,
	const QString& name,
	const QString& description,
	QString* userErrorOut)
{
	if (!m_initialized)
	{
		if (userErrorOut)
		{
			*userErrorOut = QStringLiteral("Project History has not been enabled for this project yet.");
		}
		return false;
	}

	QString diag;
	GitRepoPtr repo = openRepo(m_repoPath, &diag);
	if (!repo)
	{
		m_lastDeveloperDiagnostic = diag;
		if (userErrorOut)
		{
			*userErrorOut = translateBackendError(QStringLiteral("update version"), diag);
		}
		return false;
	}

	GitCommitPtr commit = lookupCommit(repo.get(), versionId);
	if (!commit)
	{
		if (userErrorOut)
		{
			*userErrorOut = QStringLiteral("The selected version could not be found in Project History.");
		}
		return false;
	}

	const git_oid* oid = git_commit_id(commit.get());
	const QString fullId = oid ? oidToHex(*oid) : versionId.trimmed();

	GitConfigPtr cfg = openLocalConfig(repo.get(), &diag);
	if (!cfg)
	{
		m_lastDeveloperDiagnostic = diag;
		if (userErrorOut)
		{
			*userErrorOut = translateBackendError(QStringLiteral("update version"), diag);
		}
		return false;
	}

	const QByteArray nameKey = QStringLiteral("mxm.save.%1.name").arg(fullId).toUtf8();
	const QByteArray nameVal = name.trimmed().toUtf8();
	const QByteArray descKey = QStringLiteral("mxm.save.%1.desc").arg(fullId).toUtf8();
	const QByteArray descVal = description.trimmed().toUtf8();

	if (git_config_set_string(cfg.get(), nameKey.constData(), nameVal.constData()) != 0
		|| git_config_set_string(cfg.get(), descKey.constData(), descVal.constData()) != 0)
	{
		diag = lastGitErrorMessage();
		m_lastDeveloperDiagnostic = diag;
		if (userErrorOut)
		{
			*userErrorOut = translateBackendError(QStringLiteral("update version"), diag);
		}
		return false;
	}
	return true;
}

namespace
{

ProjectVersionEntry buildVersionEntryFromCommit(git_repository* repo,
	git_commit* commit,
	const git_oid& oid,
	const QString& displayVarName,
	git_config* localCfg,
	const QString& headId,
	int sequenceNumber,
	QString* rawMetaVariationNameOut = nullptr)
{
	ProjectVersionEntry entry;
	entry.internalId = oidToHex(oid);
	entry.sequenceNumber = sequenceNumber;
	entry.createdAtMs = static_cast<qint64>(git_commit_time(commit)) * 1000LL;
	const char* summary = git_commit_summary(commit);
	entry.label = summary ? QString::fromUtf8(summary).trimmed() : QString();
	entry.variationName = displayVarName;
	entry.isCurrent = (!headId.isEmpty() && entry.internalId == headId);

	if (rawMetaVariationNameOut)
	{
		rawMetaVariationNameOut->clear();
	}

	const auto metaBytes = readBlobFromCommit(repo, commit, kVersionMetaFileName);
	if (metaBytes.has_value())
	{
		const ParsedVersionMeta meta = parseVersionMetaJson(*metaBytes);
		if (meta.valid)
		{
			entry.label = meta.label;
			entry.description = meta.description;
			if (!meta.variationName.isEmpty())
			{
				entry.variationName = meta.variationName;
				if (rawMetaVariationNameOut)
				{
					*rawMetaVariationNameOut = meta.variationName;
				}
			}
			if (meta.createdAtMs > 0)
			{
				entry.createdAtMs = meta.createdAtMs;
			}
			entry.isAutomaticCheckpoint = meta.isAutoCheckpoint;
			entry.versionNumber = meta.versionNumber >= 1 ? meta.versionNumber : 1;
			entry.isVersionBump = meta.isVersionBump;
			entry.versionTitle = meta.versionTitle;
		}
	}

	if (localCfg)
	{
		const QByteArray nameKey = QStringLiteral("mxm.save.%1.name").arg(entry.internalId).toUtf8();
		GitBufGuard nameBuf;
		if (git_config_get_string_buf(&nameBuf.buf, localCfg, nameKey.constData()) == 0 && nameBuf.buf.ptr)
		{
			entry.label = QString::fromUtf8(nameBuf.buf.ptr, static_cast<qsizetype>(nameBuf.buf.size)).trimmed();
		}

		const QByteArray descKey = QStringLiteral("mxm.save.%1.desc").arg(entry.internalId).toUtf8();
		GitBufGuard descBuf;
		if (git_config_get_string_buf(&descBuf.buf, localCfg, descKey.constData()) == 0 && descBuf.buf.ptr)
		{
			entry.description = QString::fromUtf8(descBuf.buf.ptr, static_cast<qsizetype>(descBuf.buf.size)).trimmed();
		}
	}

	if (entry.versionNumber < 1)
	{
		entry.versionNumber = 1;
	}
	if (entry.versionTitle.isEmpty())
	{
		entry.versionTitle = QStringLiteral("Version %1").arg(entry.versionNumber);
	}

	const auto manifestBytes = readBlobFromCommit(repo, commit, kAssetManifestFileName);
	if (manifestBytes.has_value())
	{
		const auto manifest = AssetManifest::fromJson(*manifestBytes);
		if (manifest.has_value())
		{
			entry.assetCount = static_cast<int>(manifest->entries.size());
			entry.missingAssetCount = manifest->missingCount();
		}
	}

	return entry;
}

} // namespace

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

	GitRepoPtr repo = openRepo(m_repoPath);
	if (!repo)
	{
		return entries;
	}

	git_revwalk* rawWalk = nullptr;
	if (git_revwalk_new(&rawWalk, repo.get()) != 0)
	{
		m_lastDeveloperDiagnostic = lastGitErrorMessage();
		return entries;
	}
	GitRevwalkPtr walk(rawWalk);
	git_revwalk_sorting(walk.get(), GIT_SORT_TIME | GIT_SORT_TOPOLOGICAL);

	const QByteArray refName = QStringLiteral("refs/heads/%1").arg(targetBranch).toUtf8();
	if (git_revwalk_push_ref(walk.get(), refName.constData()) != 0)
	{
		return entries;
	}

	std::vector<git_oid> oids;
	git_oid oid{};
	while (git_revwalk_next(&oid, walk.get()) == 0)
	{
		oids.push_back(oid);
	}

	const int totalCount = static_cast<int>(oids.size());
	entries.reserve(oids.size());

	GitConfigPtr localCfg = openLocalConfig(repo.get());

	for (int i = 0; i < totalCount; ++i)
	{
		git_commit* rawCommit = nullptr;
		if (git_commit_lookup(&rawCommit, repo.get(), &oids[static_cast<std::size_t>(i)]) != 0)
		{
			continue;
		}
		GitCommitPtr commit(rawCommit);
		entries.push_back(buildVersionEntryFromCommit(
			repo.get(),
			commit.get(),
			oids[static_cast<std::size_t>(i)],
			displayVarName,
			localCfg.get(),
			headId,
			totalCount - i));
	}

	return entries;
}

std::vector<ProjectVersionEntry> ProjectHistoryService::listVersionsForRemixView(const QString& variationName) const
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

	GitRepoPtr repo = openRepo(m_repoPath);
	if (!repo)
	{
		return entries;
	}

	GitCommitPtr current = lookupBranchTipCommit(repo.get(), targetBranch);
	if (!current)
	{
		return entries;
	}

	const QString headId = readHeadId();
	const QString displayVarName = variationDisplayNameForBranch(targetBranch);
	GitConfigPtr localCfg = openLocalConfig(repo.get());
	const QString originCommitId = readVariationOriginCommitFromConfig(localCfg.get(), targetBranch);

	// Walk first-parent history from newest to oldest so ordering is strictly
	// chronological along this remix even when multiple saves share a timestamp.
	// Stop at the single branch-origin commit (if any) rather than mixing in
	// earlier ancestor commits from the parent remix.
	while (current)
	{
		const git_oid* oid = git_commit_id(current.get());
		if (!oid)
		{
			break;
		}

		QString rawMetaVarName;
		ProjectVersionEntry entry = buildVersionEntryFromCommit(
			repo.get(),
			current.get(),
			*oid,
			displayVarName,
			localCfg.get(),
			headId,
			0,
			&rawMetaVarName);

		const bool matchesRecordedOrigin = !originCommitId.isEmpty()
			&& entry.internalId.compare(originCommitId, Qt::CaseInsensitive) == 0;
		const bool matchesParentByMeta = originCommitId.isEmpty()
			&& !rawMetaVarName.isEmpty()
			&& rawMetaVarName.compare(displayVarName, Qt::CaseInsensitive) != 0;

		if (matchesRecordedOrigin || matchesParentByMeta)
		{
			entry.isBranchOrigin = true;
			entry.originRemixName = rawMetaVarName.isEmpty() ? entry.variationName : rawMetaVarName;
			entry.originVersionNumber = entry.versionNumber;
			entries.push_back(std::move(entry));
			break;
		}

		entries.push_back(std::move(entry));

		if (git_commit_parentcount(current.get()) == 0)
		{
			break;
		}
		git_commit* rawParent = nullptr;
		if (git_commit_parent(&rawParent, current.get(), 0) != 0)
		{
			break;
		}
		current.reset(rawParent);
	}

	// Assign sequence numbers to this remix's own commits (newest highest, oldest 1;
	// branch-origin anchor stays 0).
	const bool hasOrigin = !entries.empty() && entries.back().isBranchOrigin;
	const int ownCount = static_cast<int>(entries.size()) - (hasOrigin ? 1 : 0);
	for (int i = 0; i < ownCount; ++i)
	{
		entries[static_cast<std::size_t>(i)].sequenceNumber = ownCount - i;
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

HistoryOperationResult ProjectHistoryService::previewVersionRestore(const QString& versionId,
	const QString& projectDir) const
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

	result.success = true;
	result.versionId = versionId.trimmed();
	result.variationName = currentVariationName();
	result.restoredProjectXml = *restoredXmlOpt;
	result.assetManifestJson = manifestJson;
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

HistoryOperationResult ProjectHistoryService::restoreVersion(const QString& versionId,
	ProjectWorkingState& workingState,
	const QString& projectDir,
	bool saveSafetyCheckpoint)
{
	HistoryOperationResult result = previewVersionRestore(versionId, projectDir);
	if (!result.success)
	{
		return result;
	}

	const QString resolvedProjectDir = projectDir.isEmpty()
		? QFileInfo(m_projectFilePath).absolutePath()
		: projectDir;

	if (workingState.isOpen())
	{
		workingState.flush();
	}

	// Create the safety checkpoint provisionally: snapshot the current history tip
	// before committing so a later working-state failure can roll history back.
	bool provisionalCheckpointCreated = false;
	QString checkpointBranch;
	QString checkpointTipId;
	if (saveSafetyCheckpoint && workingState.isOpen())
	{
		const QString curBranch = readCurrentBranch();
		const QString tipBranch = curBranch.isEmpty()
			? QString::fromLatin1(kMainBranch)
			: curBranch;
		const QString tipId = latestCommitForBranch(tipBranch);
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
			checkpointBranch = curBranch;
			checkpointTipId = curBranch.isEmpty()
				? readHeadId()
				: (tipId.isEmpty() ? readHeadId() : tipId);
			const HistoryOperationResult ckpt = createVersion(
				QStringLiteral("Safety checkpoint before restore"),
				QStringLiteral("Saved automatically before restoring an earlier version."),
				workingState,
				resolvedProjectDir,
				true);
			if (!ckpt.success)
			{
				if (!checkpointTipId.isEmpty())
				{
					QString rollbackDiag;
					if (!restoreBranchTipAndWorktree(
							m_repoPath, checkpointBranch, checkpointTipId, &rollbackDiag))
					{
						m_lastDeveloperDiagnostic = QStringLiteral(
							"Failed to roll back partial safety checkpoint (%1): %2")
							.arg(ckpt.userErrorMessage, rollbackDiag);
					}
					captureKnownRepositoryState();
				}
				clearHistorySuccessFields(result);
				result.userErrorMessage = ckpt.userErrorMessage;
				return result;
			}
			provisionalCheckpointCreated = true;
		}
	}

	if (workingState.isOpen())
	{
		const auto previousSnap = workingState.readBranchSnapshot();
		const quint64 seq = workingState.enqueueStateUpdate(
			result.restoredProjectXml, result.assetManifestJson);
		if (seq == 0 || !workingState.waitForSequence(seq))
		{
			// Best-effort rollback of the working snapshot so a storage failure
			// never leaves the working state diverged from the applied Song.
			if (previousSnap.has_value() && !previousSnap->stateXml.isEmpty())
			{
				const quint64 rollbackSeq = workingState.enqueueStateUpdate(
					previousSnap->stateXml,
					previousSnap->assetManifestJson,
					previousSnap->opaquePluginSummary);
				if (rollbackSeq != 0)
				{
					workingState.waitForSequence(rollbackSeq);
				}
			}
			bool historyRollbackOk = true;
			if (provisionalCheckpointCreated && !checkpointTipId.isEmpty())
			{
				QString rollbackDiag;
				historyRollbackOk = restoreBranchTipAndWorktree(
					m_repoPath, checkpointBranch, checkpointTipId, &rollbackDiag);
				if (!historyRollbackOk)
				{
					m_lastDeveloperDiagnostic = QStringLiteral(
						"Failed to roll back provisional safety checkpoint: %1").arg(rollbackDiag);
				}
				else
				{
					captureKnownRepositoryState();
				}
			}
			clearHistorySuccessFields(result);
			result.userErrorMessage = historyRollbackOk
				? QStringLiteral("Could not update the working project state for the restored version.")
				: QStringLiteral("Could not update the working project state for the restored version, and the provisional safety checkpoint could not be rolled back.");
			return result;
		}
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

	GitRepoPtr repo = openRepo(m_repoPath);
	for (const QString& branch : branches)
	{
		ProjectVariation var;
		var.internalBranchName = branch;
		var.name = variationDisplayNameForBranch(branch);
		var.isCurrent = (branch == currentBranch);

		if (repo)
		{
			git_revwalk* rawWalk = nullptr;
			if (git_revwalk_new(&rawWalk, repo.get()) == 0)
			{
				GitRevwalkPtr walk(rawWalk);
				git_revwalk_sorting(walk.get(), GIT_SORT_TIME | GIT_SORT_TOPOLOGICAL);
				const QByteArray refName = QStringLiteral("refs/heads/%1").arg(branch).toUtf8();
				if (git_revwalk_push_ref(walk.get(), refName.constData()) == 0)
				{
					int count = 0;
					int tipVersion = 1;
					bool gotTipVersion = false;
					git_oid oid{};
					while (git_revwalk_next(&oid, walk.get()) == 0)
					{
						++count;
						if (!gotTipVersion)
						{
							git_commit* rawCommit = nullptr;
							if (git_commit_lookup(&rawCommit, repo.get(), &oid) == 0)
							{
								GitCommitPtr commit(rawCommit);
								const auto metaBytes = readBlobFromCommit(repo.get(), commit.get(), kVersionMetaFileName);
								if (metaBytes.has_value())
								{
									const ParsedVersionMeta meta = parseVersionMetaJson(*metaBytes);
									if (meta.valid && meta.versionNumber >= 1)
									{
										tipVersion = meta.versionNumber;
									}
								}
							}
							gotTipVersion = true;
						}
					}
					var.saveCount = count;
					var.versionCount = count;
					var.currentVersionNumber = tipVersion;
				}
			}

			GitCommitPtr tip = lookupBranchTipCommit(repo.get(), branch);
			if (tip)
			{
				var.lastUpdatedMs = static_cast<qint64>(git_commit_time(tip.get())) * 1000LL;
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

HistoryOperationResult ProjectHistoryService::previewCreateVariation(const QString& variationName,
	const ProjectWorkingState& workingState) const
{
	HistoryOperationResult result;
	if (!m_initialized)
	{
		result.userErrorMessage = QStringLiteral("Project History has not been enabled for this project yet.");
		return result;
	}

	const QString trimmed = variationName.trimmed();
	if (trimmed.isEmpty())
	{
		result.userErrorMessage = QStringLiteral("Please enter a name for the new remix.");
		return result;
	}

	const QString newBranch = sanitizeBranchName(trimmed);
	if (branchExists(newBranch))
	{
		result.userErrorMessage = QStringLiteral("A remix with this name already exists. Please choose a different name.");
		return result;
	}

	const QString oldBranch = readCurrentBranch();
	const QString oldBranchSafe = oldBranch.isEmpty() ? QString::fromLatin1(kMainBranch) : oldBranch;
	const QByteArray seedXml = readWorkingXml(workingState, oldBranchSafe);
	if (seedXml.isEmpty())
	{
		result.userErrorMessage = QStringLiteral("Could not read the current project state to create a remix.");
		return result;
	}

	result.success = true;
	result.internalBranchName = newBranch;
	result.variationName = trimmed;
	result.restoredProjectXml = seedXml;
	result.restoredDirtySinceSave = false;
	result.userMessage = sanitizeUserMessage(
		QStringLiteral("Created remix \"%1\".").arg(trimmed),
		QStringLiteral("Created and switched to the new remix."));
	return result;
}

HistoryOperationResult ProjectHistoryService::createVariation(const QString& variationName,
	ProjectWorkingState& workingState,
	const QString& projectDir)
{
	HistoryOperationResult result;
	if (!m_initialized)
	{
		result.userErrorMessage = QStringLiteral("Project History has not been enabled for this project yet.");
		return result;
	}

	const QString trimmed = variationName.trimmed();
	if (trimmed.isEmpty())
	{
		result.userErrorMessage = QStringLiteral("Please enter a name for the new remix.");
		return result;
	}

	const QString newBranch = sanitizeBranchName(trimmed);
	if (branchExists(newBranch))
	{
		result.userErrorMessage = QStringLiteral("A remix with this name already exists. Please choose a different name.");
		return result;
	}

	if (workingState.isOpen())
	{
		workingState.flush();
	}

	const QString oldBranch = readCurrentBranch();
	const QString oldBranchSafe = oldBranch.isEmpty() ? QString::fromLatin1(kMainBranch) : oldBranch;
	const QString oldDisplayName = variationDisplayNameForBranch(oldBranchSafe);
	const QByteArray seedXml = readWorkingXml(workingState, oldBranchSafe);

	QString diag;
	GitRepoPtr repo = openRepo(m_repoPath, &diag);
	if (!repo)
	{
		m_lastDeveloperDiagnostic = diag;
		result.userErrorMessage = translateBackendError(QStringLiteral("create remix"), diag);
		return result;
	}

	GitCommitPtr headCommit = lookupHeadCommit(repo.get());
	if (!headCommit)
	{
		diag = lastGitErrorMessage();
		m_lastDeveloperDiagnostic = diag;
		result.userErrorMessage = translateBackendError(QStringLiteral("create remix"), diag);
		return result;
	}

	const QByteArray newBranchUtf8 = newBranch.toUtf8();
	git_reference* rawNewRef = nullptr;
	if (git_branch_create(&rawNewRef, repo.get(), newBranchUtf8.constData(), headCommit.get(), 0) != 0)
	{
		diag = lastGitErrorMessage();
		m_lastDeveloperDiagnostic = diag;
		result.userErrorMessage = translateBackendError(QStringLiteral("create remix"), diag);
		return result;
	}
	GitRefPtr newRef(rawNewRef);

	const QByteArray newRefFull = QStringLiteral("refs/heads/%1").arg(newBranch).toUtf8();
	if (git_repository_set_head(repo.get(), newRefFull.constData()) != 0
		|| !checkoutHeadForce(repo.get(), &diag))
	{
		if (diag.isEmpty())
		{
			diag = lastGitErrorMessage();
		}
		if (!oldBranch.isEmpty())
		{
			const QByteArray oldRefFull = QStringLiteral("refs/heads/%1").arg(oldBranch).toUtf8();
			git_repository_set_head(repo.get(), oldRefFull.constData());
			checkoutHeadForce(repo.get(), nullptr);
		}
		git_branch_delete(newRef.get());
		m_lastDeveloperDiagnostic = diag;
		result.userErrorMessage = translateBackendError(QStringLiteral("create remix"), diag);
		return result;
	}

	saveVariationDisplayName(newBranch, trimmed);
	if (const git_oid* headOid = git_commit_id(headCommit.get()))
	{
		QString originDiag;
		saveVariationOriginCommitOnRepo(repo.get(), newBranch, oidToHex(*headOid), &originDiag);
		if (!originDiag.isEmpty())
		{
			m_lastDeveloperDiagnostic = originDiag;
		}
	}

	const QString resolvedProjectDir = projectDir.isEmpty()
		? QFileInfo(m_projectFilePath).absolutePath()
		: projectDir;
	QDomDocument seedDoc;
	const QByteArray canonicalSeedXml = canonicalizeProjectXmlBytes(seedXml, &seedDoc);
	AssetManifest seedManifest;
	if (!seedDoc.isNull())
	{
		seedManifest = ProjectAssetService::discoverAssets(seedDoc, resolvedProjectDir);
	}
	seedManifest.projectFilePath = m_projectFilePath;

	QString snapErr;
	QString initialCommitId;
	const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
	if (!writeSnapshotFiles(canonicalSeedXml,
			seedManifest,
			QString(),
			QStringLiteral("Created from %1").arg(oldDisplayName),
			trimmed,
			nowMs,
			false,
			1,
			true,
			QStringLiteral("Version 1"),
			&snapErr)
		|| !commitSnapshot(QStringLiteral("v1"), &initialCommitId, &snapErr))
	{
		if (!oldBranch.isEmpty())
		{
			const QByteArray oldRefFull = QStringLiteral("refs/heads/%1").arg(oldBranch).toUtf8();
			git_repository_set_head(repo.get(), oldRefFull.constData());
			checkoutHeadForce(repo.get(), nullptr);
		}
		git_branch_delete(newRef.get());
		result.userErrorMessage = snapErr;
		return result;
	}

	QByteArray restoredXml;
	if (workingState.isOpen())
	{
		QString wsErr;
		if (!workingState.switchBranchState(newBranch, seedXml, &restoredXml, &wsErr))
		{
			// Roll back branch switch so working state and history remain consistent.
			if (!oldBranch.isEmpty())
			{
				const QByteArray oldRefFull = QStringLiteral("refs/heads/%1").arg(oldBranch).toUtf8();
				git_repository_set_head(repo.get(), oldRefFull.constData());
				checkoutHeadForce(repo.get(), nullptr);
			}
			git_branch_delete(newRef.get());
			m_lastDeveloperDiagnostic = QStringLiteral("WorkingState switch failed: %1").arg(wsErr);
			result.userErrorMessage = translateBackendError(QStringLiteral("create remix"), wsErr);
			return result;
		}
		// Unsaved changes from the source remix are inherited by the new remix;
		// reset the source remix's working state back to its last saved commit.
		if (oldBranchSafe != newBranch)
		{
			if (const auto oldSavedXmlOpt = readBlobFromCommit(repo.get(), headCommit.get(), kProjectFileName))
			{
				workingState.resetBranchWorkingState(oldBranchSafe, *oldSavedXmlOpt);
			}
		}
	}
	else
	{
		restoredXml = seedXml;
	}

	captureKnownRepositoryState();

	result.success = true;
	result.versionId = initialCommitId;
	result.variationName = trimmed;
	result.restoredProjectXml = restoredXml;
	result.userMessage = sanitizeUserMessage(
		QStringLiteral("Created remix \"%1\".").arg(trimmed),
		QStringLiteral("Created and switched to the new remix."));
	return result;
}

HistoryOperationResult ProjectHistoryService::createExternalRemix(const QString& variationName,
	const QByteArray& externalProjectXml,
	ProjectWorkingState& workingState,
	const QString& projectDir)
{
	HistoryOperationResult result;
	if (!m_initialized)
	{
		result.userErrorMessage = QStringLiteral("Project History has not been enabled for this project yet.");
		return result;
	}
	if (externalProjectXml.trimmed().isEmpty())
	{
		result.userErrorMessage = QStringLiteral("The external project version contains no data.");
		return result;
	}

	const QString oldBranch = readCurrentBranch();
	if (oldBranch.isEmpty())
	{
		result.userErrorMessage = QStringLiteral("Could not determine the active project remix.");
		return result;
	}
	if (workingState.isOpen())
	{
		workingState.flush();
	}

	QDomDocument doc;
	const QByteArray canonicalXml = canonicalizeProjectXmlBytes(externalProjectXml, &doc);
	if (doc.isNull())
	{
		result.userErrorMessage = QStringLiteral("The external project file could not be read as a valid project.");
		return result;
	}

	const QString baseName = variationName.trimmed().isEmpty()
		? QStringLiteral("External Remix %1").arg(
			QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH-mm-ss")))
		: variationName.trimmed();
	QString displayName = baseName;
	for (int suffix = 2; branchExists(sanitizeBranchName(displayName)); ++suffix)
	{
		displayName = QStringLiteral("%1 (%2)").arg(baseName).arg(suffix);
	}
	const QString newBranch = sanitizeBranchName(displayName);

	QString diag;
	GitRepoPtr repo = openRepo(m_repoPath, &diag);
	if (!repo)
	{
		m_lastDeveloperDiagnostic = diag;
		result.userErrorMessage = translateBackendError(QStringLiteral("create remix"), diag);
		return result;
	}

	GitCommitPtr baseCommit = lookupBranchTipCommit(repo.get(), oldBranch);
	if (!baseCommit)
	{
		diag = lastGitErrorMessage();
		m_lastDeveloperDiagnostic = diag;
		result.userErrorMessage = translateBackendError(QStringLiteral("create remix"), diag);
		return result;
	}

	const QByteArray newBranchUtf8 = newBranch.toUtf8();
	git_reference* rawNewRef = nullptr;
	if (git_branch_create(&rawNewRef, repo.get(), newBranchUtf8.constData(), baseCommit.get(), 0) != 0)
	{
		diag = lastGitErrorMessage();
		m_lastDeveloperDiagnostic = diag;
		result.userErrorMessage = translateBackendError(QStringLiteral("create remix"), diag);
		return result;
	}
	GitRefPtr newRef(rawNewRef);

	const QByteArray oldRefFull = QStringLiteral("refs/heads/%1").arg(oldBranch).toUtf8();
	const QByteArray newRefFull = QStringLiteral("refs/heads/%1").arg(newBranch).toUtf8();
	const auto restoreOldHead = [&]() -> bool {
		if (git_repository_set_head(repo.get(), oldRefFull.constData()) != 0)
		{
			return false;
		}
		return checkoutHeadForce(repo.get(), nullptr);
	};
	const auto rollbackNewBranch = [&]() {
		restoreOldHead();
		git_branch_delete(newRef.get());
	};

	if (git_repository_set_head(repo.get(), newRefFull.constData()) != 0
		|| !checkoutHeadForce(repo.get(), &diag))
	{
		if (diag.isEmpty())
		{
			diag = lastGitErrorMessage();
		}
		rollbackNewBranch();
		m_lastDeveloperDiagnostic = diag;
		result.userErrorMessage = translateBackendError(QStringLiteral("create remix"), diag);
		return result;
	}

	saveVariationDisplayName(newBranch, displayName);
	if (const git_oid* baseOid = git_commit_id(baseCommit.get()))
	{
		QString originDiag;
		saveVariationOriginCommitOnRepo(repo.get(), newBranch, oidToHex(*baseOid), &originDiag);
		if (!originDiag.isEmpty())
		{
			m_lastDeveloperDiagnostic = originDiag;
		}
	}

	const QString resolvedProjectDir = projectDir.isEmpty()
		? QFileInfo(m_projectFilePath).absolutePath()
		: projectDir;
	AssetManifest manifest = ProjectAssetService::discoverAssets(doc, resolvedProjectDir);
	manifest.projectFilePath = m_projectFilePath;

	QString snapErr;
	QString initialCommitId;
	const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
	if (!writeSnapshotFiles(canonicalXml,
			manifest,
			QString(),
			QStringLiteral("External disk version"),
			displayName,
			nowMs,
			false,
			1,
			true,
			QStringLiteral("Version 1"),
			&snapErr)
		|| !commitSnapshot(QStringLiteral("v1"), &initialCommitId, &snapErr))
	{
		rollbackNewBranch();
		result.userErrorMessage = snapErr;
		return result;
	}

	if (workingState.isOpen())
	{
		QString wsErr;
		if (!workingState.resetBranchWorkingState(newBranch, externalProjectXml, &wsErr))
		{
			rollbackNewBranch();
			m_lastDeveloperDiagnostic = QStringLiteral("WorkingState snapshot failed: %1").arg(wsErr);
			result.userErrorMessage = translateBackendError(QStringLiteral("create remix"), wsErr);
			return result;
		}
	}

	if (!restoreOldHead())
	{
		const QString restoreDiag = lastGitErrorMessage();
		m_lastDeveloperDiagnostic = restoreDiag;
		result.userErrorMessage = translateBackendError(QStringLiteral("restore active remix"), restoreDiag);
		return result;
	}
	captureKnownRepositoryState();

	result.success = true;
	result.versionId = initialCommitId;
	result.variationName = displayName;
	result.internalBranchName = newBranch;
	result.restoredProjectXml = externalProjectXml;
	result.missingAssets = findMissingAssets(manifest, resolvedProjectDir);
	result.userMessage = sanitizeUserMessage(
		QStringLiteral("Created remix \"%1\" for the external project version.").arg(displayName),
		QStringLiteral("Created a remix for the external project version."));
	return result;
}

HistoryOperationResult ProjectHistoryService::previewCreateRemixFromVersion(const QString& versionId,
	const QString& remixName) const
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

	const QString trimmed = remixName.trimmed();
	if (trimmed.isEmpty())
	{
		result.userErrorMessage = QStringLiteral("Please enter a name for the new remix.");
		return result;
	}

	const QString newBranch = sanitizeBranchName(trimmed);
	if (branchExists(newBranch))
	{
		result.userErrorMessage = QStringLiteral("A remix with this name already exists. Please choose a different name.");
		return result;
	}

	QString err;
	const auto versionXmlOpt = inspectVersionXml(versionId, &err);
	if (!versionXmlOpt.has_value())
	{
		result.userErrorMessage = err;
		return result;
	}

	result.success = true;
	result.internalBranchName = newBranch;
	result.variationName = trimmed;
	result.restoredProjectXml = *versionXmlOpt;
	result.restoredDirtySinceSave = false;
	result.userMessage = sanitizeUserMessage(
		QStringLiteral("Created remix \"%1\" from the selected version.").arg(trimmed),
		QStringLiteral("Created remix from the selected version."));
	return result;
}

HistoryOperationResult ProjectHistoryService::createRemixFromVersion(const QString& versionId,
	const QString& remixName,
	ProjectWorkingState& workingState,
	const QString& projectDir)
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

	const QString trimmed = remixName.trimmed();
	if (trimmed.isEmpty())
	{
		result.userErrorMessage = QStringLiteral("Please enter a name for the new remix.");
		return result;
	}

	const QString newBranch = sanitizeBranchName(trimmed);
	if (branchExists(newBranch))
	{
		result.userErrorMessage = QStringLiteral("A remix with this name already exists. Please choose a different name.");
		return result;
	}

	if (workingState.isOpen())
	{
		workingState.flush();
	}

	QString err;
	const auto versionXmlOpt = inspectVersionXml(versionId, &err);
	if (!versionXmlOpt.has_value())
	{
		result.userErrorMessage = err;
		return result;
	}
	const QByteArray versionXml = *versionXmlOpt;

	const QString oldBranch = readCurrentBranch();
	QString diag;
	GitRepoPtr repo = openRepo(m_repoPath, &diag);
	if (!repo)
	{
		m_lastDeveloperDiagnostic = diag;
		result.userErrorMessage = translateBackendError(QStringLiteral("create remix"), diag);
		return result;
	}

	GitCommitPtr baseCommit = lookupCommit(repo.get(), versionId);
	if (!baseCommit)
	{
		result.userErrorMessage = QStringLiteral("The selected version could not be found in Project History.");
		return result;
	}

	QString sourceDesc = QStringLiteral("saved version");
	if (const auto metaBytes = readBlobFromCommit(repo.get(), baseCommit.get(), kVersionMetaFileName))
	{
		const ParsedVersionMeta meta = parseVersionMetaJson(*metaBytes);
		if (meta.valid)
		{
			if (!meta.label.isEmpty())
			{
				sourceDesc = QStringLiteral("v%1 (%2)").arg(meta.versionNumber).arg(meta.label);
			}
			else
			{
				sourceDesc = QStringLiteral("v%1").arg(meta.versionNumber);
			}
		}
	}

	const QByteArray newBranchUtf8 = newBranch.toUtf8();
	git_reference* rawNewRef = nullptr;
	if (git_branch_create(&rawNewRef, repo.get(), newBranchUtf8.constData(), baseCommit.get(), 0) != 0)
	{
		diag = lastGitErrorMessage();
		m_lastDeveloperDiagnostic = diag;
		result.userErrorMessage = translateBackendError(QStringLiteral("create remix"), diag);
		return result;
	}
	GitRefPtr newRef(rawNewRef);

	const QByteArray newRefFull = QStringLiteral("refs/heads/%1").arg(newBranch).toUtf8();
	if (git_repository_set_head(repo.get(), newRefFull.constData()) != 0
		|| !checkoutHeadForce(repo.get(), &diag))
	{
		if (diag.isEmpty())
		{
			diag = lastGitErrorMessage();
		}
		if (!oldBranch.isEmpty())
		{
			const QByteArray oldRefFull = QStringLiteral("refs/heads/%1").arg(oldBranch).toUtf8();
			git_repository_set_head(repo.get(), oldRefFull.constData());
			checkoutHeadForce(repo.get(), nullptr);
		}
		git_branch_delete(newRef.get());
		m_lastDeveloperDiagnostic = diag;
		result.userErrorMessage = translateBackendError(QStringLiteral("create remix"), diag);
		return result;
	}

	saveVariationDisplayName(newBranch, trimmed);
	if (const git_oid* baseOid = git_commit_id(baseCommit.get()))
	{
		QString originDiag;
		saveVariationOriginCommitOnRepo(repo.get(), newBranch, oidToHex(*baseOid), &originDiag);
		if (!originDiag.isEmpty())
		{
			m_lastDeveloperDiagnostic = originDiag;
		}
	}

	const QString resolvedProjectDir = projectDir.isEmpty()
		? QFileInfo(m_projectFilePath).absolutePath()
		: projectDir;
	QDomDocument doc;
	const QByteArray canonicalXml = canonicalizeProjectXmlBytes(versionXml, &doc);
	AssetManifest manifest;
	if (!doc.isNull())
	{
		manifest = ProjectAssetService::discoverAssets(doc, resolvedProjectDir);
	}
	manifest.projectFilePath = m_projectFilePath;

	QString snapErr;
	QString initialCommitId;
	const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
	if (!writeSnapshotFiles(canonicalXml,
			manifest,
			QString(),
			QStringLiteral("Created from %1").arg(sourceDesc),
			trimmed,
			nowMs,
			false,
			1,
			true,
			QStringLiteral("Version 1"),
			&snapErr)
		|| !commitSnapshot(QStringLiteral("v1"), &initialCommitId, &snapErr))
	{
		if (!oldBranch.isEmpty())
		{
			const QByteArray oldRefFull = QStringLiteral("refs/heads/%1").arg(oldBranch).toUtf8();
			git_repository_set_head(repo.get(), oldRefFull.constData());
			checkoutHeadForce(repo.get(), nullptr);
		}
		git_branch_delete(newRef.get());
		result.userErrorMessage = snapErr;
		return result;
	}

	QByteArray restoredXml;
	if (workingState.isOpen())
	{
		QString wsErr;
		if (!workingState.switchBranchState(newBranch, versionXml, &restoredXml, &wsErr))
		{
			if (!oldBranch.isEmpty())
			{
				const QByteArray oldRefFull = QStringLiteral("refs/heads/%1").arg(oldBranch).toUtf8();
				git_repository_set_head(repo.get(), oldRefFull.constData());
				checkoutHeadForce(repo.get(), nullptr);
			}
			git_branch_delete(newRef.get());
			m_lastDeveloperDiagnostic = QStringLiteral("WorkingState switch failed: %1").arg(wsErr);
			result.userErrorMessage = translateBackendError(QStringLiteral("create remix"), wsErr);
			return result;
		}
	}
	else
	{
		restoredXml = versionXml;
	}

	captureKnownRepositoryState();

	result.success = true;
	result.versionId = initialCommitId;
	result.variationName = trimmed;
	result.restoredProjectXml = restoredXml;
	result.missingAssets = findMissingAssets(manifest, resolvedProjectDir);
	result.userMessage = sanitizeUserMessage(
		QStringLiteral("Created remix \"%1\" from %2.").arg(trimmed, sourceDesc),
		QStringLiteral("Created remix from the selected version."));
	return result;
}

HistoryOperationResult ProjectHistoryService::previewVariationSwitch(const QString& variationName,
	const ProjectWorkingState& workingState) const
{
	HistoryOperationResult result;
	if (!m_initialized)
	{
		result.userErrorMessage = QStringLiteral("Project History has not been enabled for this project yet.");
		return result;
	}

	const QString targetBranch = resolveBranchForVariationName(variationName);
	if (!branchExists(targetBranch))
	{
		result.userErrorMessage = QStringLiteral("The selected remix could not be found.");
		return result;
	}

	const QString displayName = variationDisplayNameForBranch(targetBranch);
	const QString oldBranch = readCurrentBranch();
	result.internalBranchName = targetBranch;
	result.variationName = displayName;
	if (oldBranch == targetBranch)
	{
		result.success = true;
		result.alreadyOnTarget = true;
		result.restoredProjectXml = readWorkingXml(workingState, targetBranch);
		result.restoredDirtySinceSave = workingState.isOpen()
			? workingState.status().differsFromSaved
			: false;
		result.userMessage = sanitizeUserMessage(
			QStringLiteral("Already on remix \"%1\".").arg(displayName),
			QStringLiteral("Already on the selected remix."));
		return result;
	}

	QByteArray restoredXml;
	bool hasWorkingSnapshot = false;
	if (workingState.isOpen())
	{
		const auto snap = workingState.readBranchSnapshot(targetBranch);
		if (snap.has_value() && !snap->stateXml.isEmpty())
		{
			restoredXml = snap->stateXml;
			result.restoredDirtySinceSave = snap->dirtySinceSave;
			hasWorkingSnapshot = true;
		}
	}
	if (!hasWorkingSnapshot)
	{
		const QString targetTip = latestCommitForBranch(targetBranch);
		if (!targetTip.isEmpty())
		{
			const auto tipXmlOpt = readFileAtCommit(targetTip, QString::fromLatin1(kProjectFileName));
			if (tipXmlOpt.has_value())
			{
				restoredXml = *tipXmlOpt;
			}
		}
		result.restoredDirtySinceSave = false;
	}

	result.success = true;
	result.restoredProjectXml = restoredXml;
	result.userMessage = sanitizeUserMessage(
		QStringLiteral("Switched to remix \"%1\".").arg(displayName),
		QStringLiteral("Switched to the selected remix."));
	return result;
}

HistoryOperationResult ProjectHistoryService::switchVariation(const QString& variationName,
	ProjectWorkingState& workingState,
	const QString& projectDir)
{
	Q_UNUSED(projectDir);
	const HistoryOperationResult preview = previewVariationSwitch(variationName, workingState);
	if (!preview.success || preview.alreadyOnTarget)
	{
		return preview;
	}

	HistoryOperationResult result = preview;
	const QString targetBranch = preview.internalBranchName;
	const QString displayName = preview.variationName;
	const QString oldBranch = readCurrentBranch();

	auto failSwitch = [&](const QString& userMessage, const QString& diagnostic) {
		if (!diagnostic.isEmpty())
		{
			m_lastDeveloperDiagnostic = diagnostic;
		}
		clearHistorySuccessFields(result);
		result.userErrorMessage = userMessage;
		return result;
	};

	if (workingState.isOpen() && !workingState.flush())
	{
		return failSwitch(
			QStringLiteral("Could not flush the current working state before switching remixes."),
			QStringLiteral("WorkingState flush failed before switching remix."));
	}

	const QString previousWorkingBranch = workingState.isOpen()
		? workingState.activeBranch()
		: oldBranch;
	QByteArray restoredXml;
	if (workingState.isOpen())
	{
		QString wsErr;
		if (!workingState.switchBranchState(targetBranch, preview.restoredProjectXml, &restoredXml, &wsErr))
		{
			return failSwitch(
				translateBackendError(QStringLiteral("switch remix"), wsErr),
				QStringLiteral("WorkingState switch failed: %1").arg(wsErr));
		}
	}
	else
	{
		restoredXml = preview.restoredProjectXml;
	}

	QString diag;
	GitRepoPtr repo = openRepo(m_repoPath, &diag);
	const QByteArray targetRefFull = QStringLiteral("refs/heads/%1").arg(targetBranch).toUtf8();
	if (!repo
		|| git_repository_set_head(repo.get(), targetRefFull.constData()) != 0)
	{
		if (diag.isEmpty())
		{
			diag = lastGitErrorMessage();
		}
		bool workingRollbackOk = true;
		QString workingRollbackError;
		if (workingState.isOpen())
		{
			const QString rollbackBranch = !previousWorkingBranch.isEmpty()
				? previousWorkingBranch
				: oldBranch;
			if (rollbackBranch.isEmpty())
			{
				workingRollbackOk = false;
				workingRollbackError = QStringLiteral("Previous working state branch is unknown.");
			}
			else
			{
				QByteArray rollbackXml;
				if (!workingState.switchBranchState(rollbackBranch, {}, &rollbackXml, &workingRollbackError))
				{
					workingRollbackOk = false;
				}
			}
		}
		if (!workingRollbackOk)
		{
			return failSwitch(
				QStringLiteral("Could not switch remixes and the previous working state could not be restored: %1")
					.arg(workingRollbackError),
				QStringLiteral("History switch failed (%1); working-state rollback failed (%2)")
					.arg(diag, workingRollbackError));
		}
		return failSwitch(
			translateBackendError(QStringLiteral("switch remix"), diag),
			diag);
	}

	captureKnownRepositoryState();

	result.success = true;
	result.variationName = displayName;
	result.restoredProjectXml = restoredXml;
	result.userMessage = sanitizeUserMessage(
		QStringLiteral("Switched to remix \"%1\".").arg(displayName),
		QStringLiteral("Switched to the selected remix."));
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
		GitRepoPtr repo = openRepo(m_repoPath);
		if (repo)
		{
			git_revwalk* rawWalk = nullptr;
			if (git_revwalk_new(&rawWalk, repo.get()) == 0)
			{
				GitRevwalkPtr walk(rawWalk);
				if (git_revwalk_push_glob(walk.get(), "refs/heads/*") == 0)
				{
					git_oid oid{};
					while (git_revwalk_next(&oid, walk.get()) == 0)
					{
						git_commit* rawCommit = nullptr;
						if (git_commit_lookup(&rawCommit, repo.get(), &oid) != 0)
						{
							continue;
						}
						GitCommitPtr commit(rawCommit);
						const auto manifestBytes = readBlobFromCommit(repo.get(), commit.get(), kAssetManifestFileName);
						if (!manifestBytes.has_value())
						{
							continue;
						}
						const auto manifest = AssetManifest::fromJson(*manifestBytes);
						if (manifest.has_value())
						{
							manifests.push_back(*manifest);
						}
					}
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
