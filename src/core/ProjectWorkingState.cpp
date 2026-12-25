/*
 * ProjectWorkingState.cpp - durable SQLite-backed project working-state store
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

#include "ProjectWorkingState.h"

#include <algorithm>
#include <chrono>
#include <map>
#include <utility>
#include <vector>

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QDomDocument>
#include <QDomDocumentType>
#include <QDomElement>
#include <QDomImplementation>
#include <QDomNamedNodeMap>
#include <QDomNodeList>
#include <QDomProcessingInstruction>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QSqlDatabase>
#include <QSqlError>
#include <QSqlQuery>
#include <QSysInfo>
#include <QTextStream>
#include <QUuid>
#include <QVariant>

#include "ConfigManager.h"
#include "DataFile.h"
#include "Engine.h"
#include "ProjectSchema.h"
#include "ProjectStoragePaths.h"
#include "Song.h"

#ifdef Q_OS_UNIX
#include <cerrno>
#include <csignal>
#include <sys/types.h>
#endif

namespace mxm
{

namespace
{

constexpr int kLockHeartbeatStaleMs = 60 * 1000;
constexpr const char* kDefaultBranch = "main";

std::atomic<quint64> g_connectionCounter{1};
std::mutex g_activeLocksMutex;
QSet<QString> g_activeStoreLocks;

std::mutex g_dirtyEntitiesMutex;
QSet<QString> g_dirtyEntityKeys;
bool g_dirtyFullSnapshotRequired = false;

bool shouldSkipDirtyMark()
{
	const Song* song = Engine::getSong();
	return song == nullptr || song->isLoadingProject();
}

qint64 currentTimeMs()
{
	return QDateTime::currentMSecsSinceEpoch();
}

QString normalizeStoreKey(const QString& path)
{
	const QFileInfo info(path);
	const QString canonical = info.canonicalFilePath();
	return canonical.isEmpty() ? QDir::cleanPath(info.absoluteFilePath()) : canonical;
}

QString uniqueConnectionName(const char* prefix)
{
	const quint64 id = g_connectionCounter.fetch_add(1, std::memory_order_relaxed);
	return QStringLiteral("%1_%2_%3")
		.arg(QLatin1String(prefix))
		.arg(QCoreApplication::applicationPid())
		.arg(id);
}

QString sha256Hex(const QByteArray& data)
{
	return QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex());
}

QByteArray readProjectFileAsXml(const QString& filePath, QString* errorOut = nullptr)
{
	QFile file(filePath);
	if (!file.open(QIODevice::ReadOnly))
	{
		if (errorOut)
		{
			*errorOut = QObject::tr("Could not read project file %1: %2")
				.arg(filePath, file.errorString());
		}
		return {};
	}

	QByteArray raw = file.readAll();
	file.close();

	if (filePath.endsWith(QStringLiteral(".mmpz"), Qt::CaseInsensitive)
		|| filePath.endsWith(QStringLiteral(".xptz"), Qt::CaseInsensitive))
	{
		const QByteArray decompressed = qUncompress(raw);
		if (!decompressed.isEmpty())
		{
			return decompressed;
		}
	}
	return raw;
}

QString canonicalizeXmlBytes(const QByteArray& xmlBytes, bool* validXmlOut = nullptr)
{
	if (xmlBytes.isEmpty())
	{
		if (validXmlOut) { *validXmlOut = false; }
		return {};
	}

	QDomDocument doc;
	if (!doc.setContent(xmlBytes))
	{
		if (validXmlOut) { *validXmlOut = false; }
		return {};
	}

	if (validXmlOut) { *validXmlOut = true; }
	return ProjectSchema::canonicalizeXml(doc);
}

QString computeCanonicalSha256(const QByteArray& xmlBytes)
{
	bool validXml = false;
	const QString canonical = canonicalizeXmlBytes(xmlBytes, &validXml);
	if (validXml)
	{
		return sha256Hex(canonical.toUtf8());
	}
	return sha256Hex(xmlBytes);
}

bool isProcessAliveOnThisHost(qint64 pid, const QString& host)
{
	if (pid <= 0)
	{
		return false;
	}
	const QString localHost = QSysInfo::machineHostName();
	if (!host.isEmpty() && host != localHost)
	{
		return true;
	}
#ifdef Q_OS_UNIX
	if (pid == QCoreApplication::applicationPid())
	{
		return true;
	}
	const int rc = ::kill(static_cast<pid_t>(pid), 0);
	return rc == 0 || errno == EPERM;
#else
	Q_UNUSED(pid);
	return true;
#endif
}

bool configurePragmas(QSqlDatabase& db, QString* errorOut)
{
	const char* pragmas[] = {
		"PRAGMA journal_mode=WAL;",
		"PRAGMA synchronous=NORMAL;",
		"PRAGMA busy_timeout=5000;",
		"PRAGMA foreign_keys=ON;"
	};

	for (const char* stmt : pragmas)
	{
		QSqlQuery q(db);
		if (!q.exec(QLatin1String(stmt)))
		{
			if (errorOut)
			{
				*errorOut = QObject::tr("Working-state database configuration failed: %1")
					.arg(q.lastError().text());
			}
			return false;
		}
	}
	return true;
}

bool ensureSchema(QSqlDatabase& db, QString* errorOut)
{
	const char* ddl[] = {
		"CREATE TABLE IF NOT EXISTS meta ("
		"  key TEXT PRIMARY KEY,"
		"  value TEXT NOT NULL"
		");",
		"CREATE TABLE IF NOT EXISTS branch_state ("
		"  branch_name TEXT PRIMARY KEY,"
		"  committed_seq INTEGER NOT NULL,"
		"  format_version INTEGER NOT NULL,"
		"  state_xml BLOB NOT NULL,"
		"  canonical_sha256 TEXT NOT NULL,"
		"  asset_manifest_json BLOB,"
		"  opaque_plugin_summary TEXT,"
		"  dirty_since_save INTEGER NOT NULL,"
		"  updated_at_ms INTEGER NOT NULL"
		");",
		"CREATE TABLE IF NOT EXISTS instance_lock ("
		"  lock_id INTEGER PRIMARY KEY CHECK(lock_id = 1),"
		"  pid INTEGER NOT NULL,"
		"  host TEXT NOT NULL,"
		"  acquired_at_ms INTEGER NOT NULL,"
		"  heartbeat_ms INTEGER NOT NULL"
		");",
		"CREATE TABLE IF NOT EXISTS working_objects ("
		"  branch_name TEXT NOT NULL,"
		"  entity_key TEXT NOT NULL,"
		"  kind TEXT NOT NULL,"
		"  sort_order INTEGER NOT NULL,"
		"  payload_blob BLOB NOT NULL,"
		"  sha256 TEXT NOT NULL,"
		"  updated_at_ms INTEGER NOT NULL,"
		"  PRIMARY KEY (branch_name, entity_key)"
		");",
		"CREATE INDEX IF NOT EXISTS idx_working_objects_branch_order "
		"ON working_objects (branch_name, sort_order);"
	};

	for (const char* stmt : ddl)
	{
		QSqlQuery q(db);
		if (!q.exec(QLatin1String(stmt)))
		{
			if (errorOut)
			{
				*errorOut = QObject::tr("Could not initialize working-state tables: %1")
					.arg(q.lastError().text());
			}
			return false;
		}
	}
	return true;
}

bool writeMeta(QSqlDatabase& db, const QString& key, const QString& value, QString* errorOut = nullptr)
{
	QSqlQuery q(db);
	q.prepare(QStringLiteral(
		"INSERT INTO meta (key, value) VALUES (:k, :v) "
		"ON CONFLICT(key) DO UPDATE SET value = excluded.value;"));
	q.bindValue(QStringLiteral(":k"), key);
	q.bindValue(QStringLiteral(":v"), value);
	if (!q.exec())
	{
		if (errorOut)
		{
			*errorOut = q.lastError().text();
		}
		return false;
	}
	return true;
}

QString readMeta(QSqlDatabase& db, const QString& key, const QString& fallback = {})
{
	QSqlQuery q(db);
	q.prepare(QStringLiteral("SELECT value FROM meta WHERE key = :k;"));
	q.bindValue(QStringLiteral(":k"), key);
	if (q.exec() && q.next())
	{
		return q.value(0).toString();
	}
	return fallback;
}

struct WorkingEntity
{
	QString entityKey;
	QString kind;
	int sortOrder = 0;
	QByteArray payloadBlob;
	QString sha256;
};

struct EntityCacheEntry
{
	QString sha256;
	int sortOrder = 0;
};

using BranchEntityCache = std::map<QString, EntityCacheEntry>;
using BranchEntityCacheMap = std::map<QString, BranchEntityCache>;

QJsonObject attributesToJsonObject(const QDomElement& el)
{
	QJsonObject obj;
	const QDomNamedNodeMap attrs = el.attributes();
	for (int i = 0; i < attrs.count(); ++i)
	{
		const QDomAttr attr = attrs.item(i).toAttr();
		if (!attr.isNull())
		{
			obj.insert(attr.name(), attr.value());
		}
	}
	return obj;
}

void applyJsonObjectToElement(QDomElement& el, const QJsonObject& obj)
{
	for (auto it = obj.constBegin(); it != obj.constEnd(); ++it)
	{
		el.setAttribute(it.key(), it.value().toString());
	}
}

QByteArray jsonObjectToBytes(const QJsonObject& obj)
{
	return QJsonDocument(obj).toJson(QJsonDocument::Compact);
}

QJsonObject bytesToJsonObject(const QByteArray& bytes, bool* okOut = nullptr)
{
	QJsonParseError err;
	const QJsonDocument doc = QJsonDocument::fromJson(bytes, &err);
	if (err.error != QJsonParseError::NoError || !doc.isObject())
	{
		if (okOut) { *okOut = false; }
		return {};
	}
	if (okOut) { *okOut = true; }
	return doc.object();
}

QByteArray serializeElementUtf8(const QDomElement& el)
{
	QString out;
	QTextStream stream(&out);
	el.save(stream, 0);
	return out.toUtf8();
}

QDomElement parseElementFragment(QDomDocument& targetDoc, const QByteArray& payload)
{
	QDomDocument frag;
	if (!static_cast<bool>(frag.setContent(payload)))
	{
		return {};
	}
	const QDomElement el = frag.documentElement();
	if (el.isNull())
	{
		return {};
	}
	return targetDoc.importNode(el, true).toElement();
}

void appendWorkingEntity(std::vector<WorkingEntity>* out,
	const QString& entityKey,
	const QString& kind,
	int sortOrder,
	const QByteArray& payload)
{
	WorkingEntity entity;
	entity.entityKey = entityKey;
	entity.kind = kind;
	entity.sortOrder = sortOrder;
	entity.payloadBlob = payload;
	entity.sha256 = sha256Hex(payload);
	out->push_back(std::move(entity));
}

bool decomposeProjectXml(const QByteArray& xmlBytes, std::vector<WorkingEntity>* out)
{
	if (!out || xmlBytes.isEmpty())
	{
		return false;
	}

	QDomDocument doc;
	if (!static_cast<bool>(doc.setContent(xmlBytes)))
	{
		return false;
	}

	const QDomElement root = doc.documentElement();
	if (root.isNull())
	{
		return false;
	}

	out->clear();
	int sortOrder = 0;

	QJsonObject meta;
	meta.insert(QStringLiteral("root_tag"), root.tagName());
	meta.insert(QStringLiteral("root_attrs"), attributesToJsonObject(root));
	const QDomDocumentType doctype = doc.doctype();
	if (!doctype.isNull())
	{
		meta.insert(QStringLiteral("doctype"), doctype.name());
	}
	for (QDomNode n = doc.firstChild(); !n.isNull(); n = n.nextSibling())
	{
		if (n.isProcessingInstruction())
		{
			const QDomProcessingInstruction pi = n.toProcessingInstruction();
			if (pi.target().compare(QStringLiteral("xml"), Qt::CaseInsensitive) == 0)
			{
				meta.insert(QStringLiteral("xml_decl_target"), pi.target());
				meta.insert(QStringLiteral("xml_decl_data"), pi.data());
				break;
			}
		}
	}
	constexpr int kRootStride = 10000000;
	constexpr int kSongChildStride = 10000;

	appendWorkingEntity(out, QStringLiteral("meta:doc"), QStringLiteral("meta"), 0, jsonObjectToBytes(meta));
	Q_UNUSED(sortOrder);

	bool seenSong = false;
	bool seenMixer = false;
	int nextTcIdx = 0;
	int rootChildIdx = 0;
	std::map<QString, int> rootOtherOcc;

	for (QDomElement child = root.firstChildElement(); !child.isNull(); child = child.nextSiblingElement())
	{
		const int rootBase = (++rootChildIdx) * kRootStride;
		const QString tag = child.tagName();
		if (tag == QStringLiteral("song") && !seenSong)
		{
			seenSong = true;
			appendWorkingEntity(out, QStringLiteral("song:attrs"), QStringLiteral("song_attrs"),
				rootBase, jsonObjectToBytes(attributesToJsonObject(child)));

			int songChildIdx = 0;
			std::map<QString, int> songOtherOcc;
			for (QDomElement songChild = child.firstChildElement(); !songChild.isNull(); songChild = songChild.nextSiblingElement())
			{
				const int songChildBase = rootBase + (++songChildIdx) * kSongChildStride;
				const QString sTag = songChild.tagName();
				if (sTag == QStringLiteral("trackcontainer"))
				{
					const int tcIdx = nextTcIdx++;
					QJsonObject tcMeta;
					tcMeta.insert(QStringLiteral("tc_idx"), tcIdx);
					tcMeta.insert(QStringLiteral("attrs"), attributesToJsonObject(songChild));
					appendWorkingEntity(out,
						QStringLiteral("trackcontainer:%1:attrs").arg(tcIdx),
						QStringLiteral("trackcontainer_attrs"),
						songChildBase,
						jsonObjectToBytes(tcMeta));

					int trackIdx = 0;
					int tcChildOrder = 0;
					std::map<QString, int> tcOtherOcc;
					for (QDomElement tcChild = songChild.firstChildElement(); !tcChild.isNull(); tcChild = tcChild.nextSiblingElement())
					{
						const QString tcTag = tcChild.tagName();
						if (tcTag == QStringLiteral("track"))
						{
							appendWorkingEntity(out,
								QStringLiteral("track:%1:%2").arg(tcIdx).arg(trackIdx++),
								QStringLiteral("track"),
								songChildBase + (++tcChildOrder),
								serializeElementUtf8(tcChild));
						}
						else
						{
							const int occ = tcOtherOcc[tcTag]++;
							appendWorkingEntity(out,
								QStringLiteral("trackcontainer:%1:other:%2:%3").arg(tcIdx).arg(tcTag).arg(occ),
								QStringLiteral("trackcontainer_child"),
								songChildBase + (++tcChildOrder),
								serializeElementUtf8(tcChild));
						}
					}
				}
				else if (sTag == QStringLiteral("mixer") && !seenMixer)
				{
					seenMixer = true;
					appendWorkingEntity(out,
						QStringLiteral("mixer:attrs"),
						QStringLiteral("mixer_attrs"),
						songChildBase,
						jsonObjectToBytes(attributesToJsonObject(songChild)));

					int chIdx = 0;
					int mixerChildOrder = 0;
					QSet<QString> usedChKeys;
					std::map<QString, int> mixerOtherOcc;
					for (QDomElement mChild = songChild.firstChildElement(); !mChild.isNull(); mChild = mChild.nextSiblingElement())
					{
						const QString mTag = mChild.tagName();
						if (mTag == QStringLiteral("mixerchannel"))
						{
							QString num = mChild.attribute(QStringLiteral("num"));
							if (num.isEmpty())
							{
								num = QString::number(chIdx);
							}
							QString key = QStringLiteral("mixerchannel:%1").arg(num);
							if (usedChKeys.contains(key))
							{
								key = QStringLiteral("mixerchannel:%1:%2").arg(num).arg(chIdx);
							}
							usedChKeys.insert(key);
							++chIdx;
							appendWorkingEntity(out,
								key,
								QStringLiteral("mixerchannel"),
								songChildBase + (++mixerChildOrder),
								serializeElementUtf8(mChild));
						}
						else
						{
							const int occ = mixerOtherOcc[mTag]++;
							appendWorkingEntity(out,
								QStringLiteral("mixer:other:%1:%2").arg(mTag).arg(occ),
								QStringLiteral("mixer_child"),
								songChildBase + (++mixerChildOrder),
								serializeElementUtf8(mChild));
						}
					}
				}
				else
				{
					const int occ = songOtherOcc[sTag]++;
					appendWorkingEntity(out,
						QStringLiteral("song:%1:%2").arg(sTag).arg(occ),
						QStringLiteral("song_child"),
						songChildBase,
						serializeElementUtf8(songChild));
				}
			}
		}
		else
		{
			const int occ = rootOtherOcc[tag]++;
			appendWorkingEntity(out,
				QStringLiteral("root:%1:%2").arg(tag).arg(occ),
				QStringLiteral("root_child"),
				rootBase,
				serializeElementUtf8(child));
		}
	}

	return true;
}

QByteArray reassembleProjectXml(QSqlDatabase& db,
	const QString& branchName,
	const QByteArray& legacyStateXml)
{
	QSqlQuery q(db);
	q.prepare(QStringLiteral(
		"SELECT entity_key, kind, sort_order, payload_blob "
		"FROM working_objects WHERE branch_name = :b ORDER BY sort_order ASC;"));
	q.bindValue(QStringLiteral(":b"), branchName);
	if (!q.exec())
	{
		return legacyStateXml;
	}

	std::vector<WorkingEntity> rows;
	const WorkingEntity* metaRow = nullptr;
	int metaIdx = -1;
	while (q.next())
	{
		WorkingEntity row;
		row.entityKey = q.value(0).toString();
		row.kind = q.value(1).toString();
		row.sortOrder = q.value(2).toInt();
		row.payloadBlob = q.value(3).toByteArray();
		if (row.kind == QStringLiteral("meta") && metaIdx < 0)
		{
			metaIdx = static_cast<int>(rows.size());
		}
		rows.push_back(std::move(row));
	}

	if (rows.empty() || metaIdx < 0)
	{
		return legacyStateXml;
	}

	metaRow = &rows[static_cast<std::size_t>(metaIdx)];
	bool metaOk = false;
	const QJsonObject meta = bytesToJsonObject(metaRow->payloadBlob, &metaOk);
	if (!metaOk)
	{
		return legacyStateXml;
	}

	const QString rootTag = meta.value(QStringLiteral("root_tag")).toString();
	if (rootTag.isEmpty())
	{
		return legacyStateXml;
	}

	QDomDocument doc;
	const QString doctypeName = meta.value(QStringLiteral("doctype")).toString();
	if (!doctypeName.isEmpty())
	{
		QDomImplementation impl;
		doc = QDomDocument(impl.createDocumentType(doctypeName, QString(), QString()));
	}

	const QString declTarget = meta.value(QStringLiteral("xml_decl_target")).toString();
	const QString declData = meta.value(QStringLiteral("xml_decl_data")).toString();
	if (!declTarget.isEmpty())
	{
		doc.appendChild(doc.createProcessingInstruction(declTarget, declData));
	}

	QDomElement root = doc.createElement(rootTag);
	applyJsonObjectToElement(root, meta.value(QStringLiteral("root_attrs")).toObject());
	doc.appendChild(root);

	QDomElement songEl;
	QDomElement mixerEl;
	std::map<int, QDomElement> tcMap;

	auto ensureSong = [&]() -> QDomElement& {
		if (songEl.isNull())
		{
			songEl = doc.createElement(QStringLiteral("song"));
			root.appendChild(songEl);
		}
		return songEl;
	};

	auto ensureMixer = [&]() -> QDomElement& {
		if (mixerEl.isNull())
		{
			mixerEl = doc.createElement(QStringLiteral("mixer"));
			ensureSong().appendChild(mixerEl);
		}
		return mixerEl;
	};

	for (const WorkingEntity& row : rows)
	{
		if (row.kind == QStringLiteral("meta"))
		{
			continue;
		}
		else if (row.kind == QStringLiteral("root_child"))
		{
			const QDomElement el = parseElementFragment(doc, row.payloadBlob);
			if (!el.isNull())
			{
				root.appendChild(el);
			}
		}
		else if (row.kind == QStringLiteral("song_attrs"))
		{
			songEl = doc.createElement(QStringLiteral("song"));
			applyJsonObjectToElement(songEl, bytesToJsonObject(row.payloadBlob));
			root.appendChild(songEl);
		}
		else if (row.kind == QStringLiteral("song_child"))
		{
			const QDomElement el = parseElementFragment(doc, row.payloadBlob);
			if (!el.isNull())
			{
				ensureSong().appendChild(el);
			}
		}
		else if (row.kind == QStringLiteral("trackcontainer_attrs"))
		{
			const QJsonObject tcMeta = bytesToJsonObject(row.payloadBlob);
			const int tcIdx = tcMeta.value(QStringLiteral("tc_idx")).toInt();
			QDomElement tcEl = doc.createElement(QStringLiteral("trackcontainer"));
			applyJsonObjectToElement(tcEl, tcMeta.value(QStringLiteral("attrs")).toObject());
			ensureSong().appendChild(tcEl);
			tcMap[tcIdx] = tcEl;
		}
		else if (row.kind == QStringLiteral("track") || row.kind == QStringLiteral("trackcontainer_child"))
		{
			bool idxOk = false;
			const int tcIdx = row.entityKey.section(QLatin1Char(':'), 1, 1).toInt(&idxOk);
			if (idxOk)
			{
				auto it = tcMap.find(tcIdx);
				if (it == tcMap.end())
				{
					QDomElement tcEl = doc.createElement(QStringLiteral("trackcontainer"));
					ensureSong().appendChild(tcEl);
					it = tcMap.emplace(tcIdx, tcEl).first;
				}
				const QDomElement el = parseElementFragment(doc, row.payloadBlob);
				if (!el.isNull())
				{
					it->second.appendChild(el);
				}
			}
		}
		else if (row.kind == QStringLiteral("mixer_attrs"))
		{
			mixerEl = doc.createElement(QStringLiteral("mixer"));
			applyJsonObjectToElement(mixerEl, bytesToJsonObject(row.payloadBlob));
			ensureSong().appendChild(mixerEl);
		}
		else if (row.kind == QStringLiteral("mixerchannel") || row.kind == QStringLiteral("mixer_child"))
		{
			const QDomElement el = parseElementFragment(doc, row.payloadBlob);
			if (!el.isNull())
			{
				ensureMixer().appendChild(el);
			}
		}
	}

	return doc.toByteArray(2);
}

bool writeBranchEntities(QSqlDatabase& db,
	const QString& branchName,
	const QByteArray& xmlBytes,
	qint64 nowMs,
	bool* wroteEntitiesOut,
	QString* errorOut,
	BranchEntityCacheMap* cacheMap = nullptr,
	BranchEntityCache* nextCacheOut = nullptr)
{
	if (wroteEntitiesOut) { *wroteEntitiesOut = false; }

	std::vector<WorkingEntity> entities;
	if (!decomposeProjectXml(xmlBytes, &entities))
	{
		return true;
	}

	BranchEntityCache existing;
	bool loadedFromCache = false;
	if (cacheMap)
	{
		const auto it = cacheMap->find(branchName);
		if (it != cacheMap->end())
		{
			existing = it->second;
			loadedFromCache = true;
		}
	}

	if (!loadedFromCache)
	{
		QSqlQuery sel(db);
		sel.prepare(QStringLiteral(
			"SELECT entity_key, sha256, sort_order FROM working_objects WHERE branch_name = :b;"));
		sel.bindValue(QStringLiteral(":b"), branchName);
		if (!sel.exec())
		{
			if (errorOut) { *errorOut = sel.lastError().text(); }
			return false;
		}
		while (sel.next())
		{
			existing.emplace(
				sel.value(0).toString(),
				EntityCacheEntry{ sel.value(1).toString(), sel.value(2).toInt() });
		}
	}

	QSqlQuery upsert(db);
	upsert.prepare(QStringLiteral(
		"INSERT INTO working_objects "
		"(branch_name, entity_key, kind, sort_order, payload_blob, sha256, updated_at_ms) "
		"VALUES (:b, :k, :kind, :ord, :blob, :sha, :ts) "
		"ON CONFLICT(branch_name, entity_key) DO UPDATE SET "
		"kind = excluded.kind, "
		"sort_order = excluded.sort_order, "
		"payload_blob = excluded.payload_blob, "
		"sha256 = excluded.sha256, "
		"updated_at_ms = excluded.updated_at_ms;"));

	BranchEntityCache nextCache;
	for (const WorkingEntity& entity : entities)
	{
		nextCache.emplace(entity.entityKey, EntityCacheEntry{ entity.sha256, entity.sortOrder });

		const auto it = existing.find(entity.entityKey);
		const bool unchanged = (it != existing.end()
			&& it->second.sha256 == entity.sha256
			&& it->second.sortOrder == entity.sortOrder);
		if (unchanged)
		{
			continue;
		}

		upsert.bindValue(QStringLiteral(":b"), branchName);
		upsert.bindValue(QStringLiteral(":k"), entity.entityKey);
		upsert.bindValue(QStringLiteral(":kind"), entity.kind);
		upsert.bindValue(QStringLiteral(":ord"), entity.sortOrder);
		upsert.bindValue(QStringLiteral(":blob"), entity.payloadBlob);
		upsert.bindValue(QStringLiteral(":sha"), entity.sha256);
		upsert.bindValue(QStringLiteral(":ts"), nowMs);
		if (!upsert.exec())
		{
			if (errorOut) { *errorOut = upsert.lastError().text(); }
			return false;
		}
	}

	QSqlQuery del(db);
	del.prepare(QStringLiteral(
		"DELETE FROM working_objects WHERE branch_name = :b AND entity_key = :k;"));
	for (const auto& [oldKey, oldEntry] : existing)
	{
		Q_UNUSED(oldEntry);
		if (nextCache.find(oldKey) == nextCache.end())
		{
			del.bindValue(QStringLiteral(":b"), branchName);
			del.bindValue(QStringLiteral(":k"), oldKey);
			if (!del.exec())
			{
				if (errorOut) { *errorOut = del.lastError().text(); }
				return false;
			}
		}
	}

	if (nextCacheOut)
	{
		*nextCacheOut = std::move(nextCache);
	}
	if (wroteEntitiesOut) { *wroteEntitiesOut = true; }
	return true;
}

bool quarantineCorruptDatabase(const QString& dbPath, QString* quarantinePathOut)
{
	const QString stamp = QDateTime::currentDateTimeUtc().toString(QStringLiteral("yyyyMMdd-hhmmss"));
	QString target = dbPath + QStringLiteral(".corrupt-") + stamp;
	int suffix = 1;
	while (QFileInfo::exists(target))
	{
		target = dbPath + QStringLiteral(".corrupt-") + stamp + QStringLiteral("-%1").arg(suffix++);
	}

	if (!QFile::rename(dbPath, target))
	{
		return false;
	}

	// Best-effort quarantine of SQLite sidecar files.
	for (const char* ext : { "-wal", "-shm" })
	{
		const QString sidecar = dbPath + QLatin1String(ext);
		if (QFileInfo::exists(sidecar))
		{
			QFile::rename(sidecar, target + QLatin1String(ext));
		}
	}

	if (quarantinePathOut)
	{
		*quarantinePathOut = target;
	}
	return true;
}

QString elementCanonicalXml(const QDomElement& el)
{
	if (el.isNull())
	{
		return {};
	}
	QDomDocument wrapper;
	wrapper.appendChild(wrapper.importNode(el, true));
	return ProjectSchema::canonicalizeXml(wrapper);
}

QString trackIdentityKey(const QDomElement& trackEl, int occurrenceIndex)
{
	const QString type = trackEl.attribute(QStringLiteral("type"));
	const QString name = trackEl.attribute(QStringLiteral("name"));
	return QStringLiteral("%1|%2|%3").arg(type, name).arg(occurrenceIndex);
}

void stripOpaqueElements(QDomElement& el)
{
	QDomNode child = el.firstChild();
	while (!child.isNull())
	{
		QDomNode next = child.nextSibling();
		if (child.isElement())
		{
			QDomElement childEl = child.toElement();
			if (ProjectSchema::isOpaqueExtensionElement(childEl.tagName()))
			{
				el.removeChild(child);
			}
			else
			{
				stripOpaqueElements(childEl);
			}
		}
		child = next;
	}
}

QString trackOwnSettingsCanonicalXml(const QDomElement& trackEl)
{
	if (trackEl.isNull())
	{
		return {};
	}
	QDomDocument wrapper;
	QDomElement copy = wrapper.importNode(trackEl, true).toElement();
	QDomNode child = copy.firstChild();
	while (!child.isNull())
	{
		QDomNode next = child.nextSibling();
		if (child.isElement())
		{
			const QString tag = child.toElement().tagName();
			if (tag == QStringLiteral("midiclip")
				|| tag == QStringLiteral("sampleclip")
				|| tag == QStringLiteral("patternclip")
				|| tag == QStringLiteral("automationclip"))
			{
				copy.removeChild(child);
			}
			else if (tag == QStringLiteral("patterntrack") || tag == QStringLiteral("bbtrack"))
			{
				// Nested patternstore tracks/clips are compared individually; do
				// not double-count the enclosing PatternTrack as modified when a
				// step note or instrument inside the pattern store changes.
				QDomNode ptChild = child.firstChild();
				while (!ptChild.isNull())
				{
					QDomNode ptNext = ptChild.nextSibling();
					if (ptChild.isElement()
						&& (ptChild.toElement().tagName() == QStringLiteral("trackcontainer")
							|| ptChild.toElement().tagName() == QStringLiteral("patternstore")))
					{
						child.removeChild(ptChild);
					}
					ptChild = ptNext;
				}
			}
		}
		child = next;
	}
	stripOpaqueElements(copy);
	wrapper.appendChild(copy);
	return ProjectSchema::canonicalizeXml(wrapper);
}

std::map<QString, QString> extractTrackMap(const QDomDocument& doc)
{
	std::map<QString, QString> tracks;
	std::map<QString, int> seenCounts;
	const QDomNodeList nodes = doc.elementsByTagName(QStringLiteral("track"));
	for (int i = 0; i < nodes.count(); ++i)
	{
		const QDomElement el = nodes.at(i).toElement();
		if (el.isNull())
		{
			continue;
		}
		const QString baseKey = el.attribute(QStringLiteral("type")) + QLatin1Char('|')
			+ el.attribute(QStringLiteral("name"));
		const int count = seenCounts[baseKey]++;
		tracks.emplace(trackIdentityKey(el, count), trackOwnSettingsCanonicalXml(el));
	}
	return tracks;
}

std::map<QString, int> extractNoteCounts(const QDomDocument& doc)
{
	std::map<QString, int> counts;
	const QDomNodeList notes = doc.elementsByTagName(QStringLiteral("note"));
	for (int i = 0; i < notes.count(); ++i)
	{
		const QDomElement el = notes.at(i).toElement();
		if (el.isNull())
		{
			continue;
		}
		counts[elementCanonicalXml(el)] += 1;
	}
	return counts;
}

std::map<QString, int> extractElementCounts(const QDomDocument& doc, const QStringList& tagNames)
{
	std::map<QString, int> counts;
	for (const QString& tag : tagNames)
	{
		counts[tag] = doc.elementsByTagName(tag).count();
	}
	return counts;
}

void collectOpaqueElements(const QDomElement& el, QStringList& out)
{
	if (ProjectSchema::isOpaqueExtensionElement(el.tagName()))
	{
		out.push_back(elementCanonicalXml(el));
		return;
	}
	for (QDomElement child = el.firstChildElement(); !child.isNull(); child = child.nextSiblingElement())
	{
		collectOpaqueElements(child, out);
	}
}

QStringList extractOpaquePluginFingerprints(const QDomDocument& doc)
{
	QStringList out;
	const QDomElement root = doc.documentElement();
	if (!root.isNull())
	{
		collectOpaqueElements(root, out);
	}
	out.sort();
	return out;
}

void stripTransientElementsAndAttrs(QDomElement& elem, bool isRoot)
{
	if (isRoot)
	{
		elem.removeAttribute(QStringLiteral("creatorversion"));
		elem.removeAttribute(QStringLiteral("creatorplatform"));
		elem.removeAttribute(QStringLiteral("creatorplatformtype"));
	}

	const QString selfTag = elem.tagName();
	if (selfTag == QStringLiteral("mixer")
		|| selfTag == QStringLiteral("trackcontainer")
		|| selfTag == QStringLiteral("patternstore")
		|| selfTag == QStringLiteral("projectnotes")
		|| selfTag == QStringLiteral("timeline"))
	{
		elem.removeAttribute(QStringLiteral("visible"));
		elem.removeAttribute(QStringLiteral("x"));
		elem.removeAttribute(QStringLiteral("y"));
		elem.removeAttribute(QStringLiteral("width"));
		elem.removeAttribute(QStringLiteral("height"));
		elem.removeAttribute(QStringLiteral("maximized"));
		elem.removeAttribute(QStringLiteral("minimized"));
	}

	QDomNode child = elem.firstChild();
	while (!child.isNull())
	{
		QDomNode next = child.nextSibling();
		if (child.isElement())
		{
			QDomElement childEl = child.toElement();
			const QString tag = childEl.tagName();
			if (tag == QStringLiteral("ControllerRackView")
				|| tag == QStringLiteral("pianoroll")
				|| tag == QStringLiteral("automationeditor")
				|| childEl.attribute(QStringLiteral("metadata")) == QStringLiteral("1"))
			{
				elem.removeChild(child);
			}
			else
			{
				stripTransientElementsAndAttrs(childEl, false);
			}
		}
		child = next;
	}
}

std::map<QString, QString> extractMixerChannelMap(const QDomDocument& doc)
{
	std::map<QString, QString> channels;
	const QDomNodeList nodes = doc.elementsByTagName(QStringLiteral("mixerchannel"));
	for (int i = 0; i < nodes.count(); ++i)
	{
		const QDomElement el = nodes.at(i).toElement();
		if (el.isNull())
		{
			continue;
		}
		const QString key = el.attribute(QStringLiteral("num"), QString::number(i));
		QDomDocument wrapper;
		QDomElement copy = wrapper.importNode(el, true).toElement();
		stripOpaqueElements(copy);
		wrapper.appendChild(copy);
		channels.emplace(key, ProjectSchema::canonicalizeXml(wrapper));
	}
	return channels;
}

QString formatDeltaTag(int add, int mod, int del)
{
	QStringList parts;
	if (add > 0)
	{
		parts.append(QStringLiteral("+%1").arg(add));
	}
	if (mod > 0)
	{
		parts.append(QStringLiteral("~%1").arg(mod));
	}
	if (del > 0)
	{
		parts.append(QStringLiteral("-%1").arg(del));
	}
	if (parts.isEmpty())
	{
		return {};
	}
	return QStringLiteral("(%1)").arg(parts.join(QLatin1Char(' ')));
}

} // namespace

// ---------------------------------------------------------------------------
// EditBoundaryTracker
// ---------------------------------------------------------------------------

EditBoundaryTracker::EditBoundaryTracker(int idleSettleMs, int longGestureCheckpointMs)
	: m_idleSettleMs(qMax(1, idleSettleMs))
	, m_longGestureCheckpointMs(qMax(1, longGestureCheckpointMs))
{
}

qint64 EditBoundaryTracker::resolveNow(qint64 nowMs)
{
	return nowMs >= 0 ? nowMs : currentTimeMs();
}

void EditBoundaryTracker::beginGesture(qint64 nowMs)
{
	const qint64 t = resolveNow(nowMs);
	if (m_gestureDepth == 0)
	{
		m_gestureStartMs = t;
		m_lastCheckpointMs = t;
	}
	++m_gestureDepth;
	m_hasPendingEdit = true;
	m_lastEditMs = t;
}

bool EditBoundaryTracker::endGesture(qint64 nowMs)
{
	const qint64 t = resolveNow(nowMs);
	if (m_gestureDepth <= 0)
	{
		return false;
	}
	--m_gestureDepth;
	m_lastEditMs = t;
	m_hasPendingEdit = true;
	return m_gestureDepth == 0;
}

void EditBoundaryTracker::recordContinuousEdit(qint64 nowMs)
{
	const qint64 t = resolveNow(nowMs);
	if (!m_hasPendingEdit)
	{
		m_gestureStartMs = t;
		if (m_lastCheckpointMs == 0)
		{
			m_lastCheckpointMs = t;
		}
	}
	m_hasPendingEdit = true;
	m_lastEditMs = t;
}

bool EditBoundaryTracker::shouldCheckpoint(qint64 nowMs) const
{
	if (!m_hasPendingEdit)
	{
		return false;
	}
	const qint64 t = resolveNow(nowMs);
	if (m_gestureDepth > 0)
	{
		return (t - m_lastCheckpointMs) >= m_longGestureCheckpointMs;
	}
	return (t - m_lastEditMs) >= m_idleSettleMs;
}

void EditBoundaryTracker::markCheckpointed(qint64 nowMs)
{
	const qint64 t = resolveNow(nowMs);
	m_lastCheckpointMs = t;
	if (m_gestureDepth == 0)
	{
		m_hasPendingEdit = false;
	}
	else
	{
		m_hasPendingEdit = true;
	}
}

void EditBoundaryTracker::reset()
{
	m_gestureDepth = 0;
	m_hasPendingEdit = false;
	m_lastEditMs = 0;
	m_lastCheckpointMs = 0;
	m_gestureStartMs = 0;
}

// ---------------------------------------------------------------------------
// ProjectWorkingState
// ---------------------------------------------------------------------------

ProjectWorkingState::ProjectWorkingState(QObject* parent)
	: QObject(parent)
{
	qRegisterMetaType<mxm::WorkingStateStatus>();
	qRegisterMetaType<mxm::NetChangeSummary>("mxm::NetChangeSummary");
	qRegisterMetaType<mxm::LightweightWorkingMetadata>("mxm::LightweightWorkingMetadata");
}

ProjectWorkingState::~ProjectWorkingState()
{
	close();
}

QString ProjectWorkingState::defaultStoreDirectory()
{
	return ProjectStoragePaths::projectHistoryRoot();
}

QString ProjectWorkingState::storePathForProject(const QString& canonicalProjectPath, const QString& storeDir)
{
	if (canonicalProjectPath.isEmpty())
	{
		return createEphemeralStorePath(storeDir);
	}

	ProjectStorageLocation loc = ProjectStoragePaths::resolveForProject(canonicalProjectPath, storeDir);
	if (!loc.isValid())
	{
		loc = ProjectStoragePaths::resolveReadOnlyLookup(canonicalProjectPath, storeDir);
	}
	else
	{
		ProjectStoragePaths::migrateLegacyStorageIfNeeded(
			canonicalProjectPath,
			loc,
			{},
			storeDir.isEmpty() ? QString{} : storeDir);
	}
	return loc.workingStateFile;
}

QString ProjectWorkingState::createEphemeralStorePath(const QString& storeDir)
{
	const ProjectStorageLocation loc = ProjectStoragePaths::createUnsavedProjectLocation(storeDir);
	if (loc.isValid())
	{
		return loc.workingStateFile;
	}
	const QString unsavedRoot = ProjectStoragePaths::unsavedProjectsRoot(storeDir);
	const QString timestamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyyMMdd-HHmmss"));
	const QString id = QUuid::createUuid().toString(QUuid::Id128).left(8);
	return QDir(unsavedRoot).filePath(QStringLiteral("Session-%1-%2/working-state.sqlite").arg(timestamp, id));
}

void ProjectWorkingState::removeStoreFiles(const QString& storeFilePath)
{
	if (storeFilePath.isEmpty())
	{
		return;
	}
	QFile::remove(storeFilePath);
	QFile::remove(storeFilePath + QStringLiteral("-wal"));
	QFile::remove(storeFilePath + QStringLiteral("-shm"));
}

LightweightWorkingMetadata ProjectWorkingState::readLightweightMetadata(
	const QString& storeFilePath,
	const QString& branchName)
{
	LightweightWorkingMetadata meta;
	if (storeFilePath.isEmpty() || !QFileInfo::exists(storeFilePath))
	{
		return meta;
	}

	const QString conn = uniqueConnectionName("mxm_ws_lmeta");
	{
		QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), conn);
		db.setDatabaseName(storeFilePath);
		db.setConnectOptions(QStringLiteral("QSQLITE_OPEN_READONLY"));
		if (db.open())
		{
			meta.exists = true;
			meta.canonicalProjectPath = readMeta(db, QStringLiteral("canonical_project_path"));
			meta.activeBranch = readMeta(db, QStringLiteral("active_branch"), QString::fromLatin1(kDefaultBranch));
			if (meta.activeBranch.isEmpty())
			{
				meta.activeBranch = QString::fromLatin1(kDefaultBranch);
			}
			meta.savedBaselineMtimeMs = readMeta(db, QStringLiteral("saved_baseline_mtime_ms")).toLongLong();
			meta.savedBaselineSha256 = readMeta(db, QStringLiteral("saved_baseline_sha256"));

			const QString targetBranch = branchName.isEmpty() ? meta.activeBranch : branchName;
			QSqlQuery stateQ(db);
			stateQ.prepare(QStringLiteral(
				"SELECT dirty_since_save, updated_at_ms, canonical_sha256 "
				"FROM branch_state WHERE branch_name = :b;"));
			stateQ.bindValue(QStringLiteral(":b"), targetBranch);
			if (stateQ.exec() && stateQ.next())
			{
				meta.dirtySinceSave = stateQ.value(0).toInt() != 0;
				meta.updatedAtMs = stateQ.value(1).toLongLong();
				meta.workingCanonicalSha256 = stateQ.value(2).toString();
			}

			QSqlQuery entityCheck(db);
			entityCheck.prepare(QStringLiteral(
				"SELECT 1 FROM working_objects WHERE branch_name = :b LIMIT 1;"));
			entityCheck.bindValue(QStringLiteral(":b"), targetBranch);
			meta.hasEntities = entityCheck.exec() && entityCheck.next();

			db.close();
		}
	}
	QSqlDatabase::removeDatabase(conn);
	return meta;
}

std::optional<RecoverableWorkingState> ProjectWorkingState::findLatestRecoverableState(const QString& storeDir)
{
	const QStringList candidates = ProjectStoragePaths::listProjectWorkingStateFiles(storeDir);
	if (candidates.isEmpty())
	{
		return std::nullopt;
	}

	std::optional<RecoverableWorkingState> best;
	const qint64 nowMs = currentTimeMs();

	for (const QString& path : candidates)
	{
		const QString lockKey = normalizeStoreKey(path);
		{
			std::lock_guard<std::mutex> lockGuard(g_activeLocksMutex);
			if (g_activeStoreLocks.contains(lockKey))
			{
				continue;
			}
		}

		const QString conn = uniqueConnectionName("mxm_ws_scan");
		std::optional<RecoverableWorkingState> candidate;
		{
			QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), conn);
			db.setDatabaseName(path);
			db.setConnectOptions(QStringLiteral("QSQLITE_OPEN_READONLY"));
			if (db.open())
			{
				// Skip stores actively locked by another live MXM process.
				bool lockedByOther = false;
				{
					QSqlQuery lockQ(db);
					if (lockQ.exec(QStringLiteral("SELECT pid, host, heartbeat_ms FROM instance_lock WHERE lock_id = 1;"))
						&& lockQ.next())
					{
						const qint64 lockPid = lockQ.value(0).toLongLong();
						const QString lockHost = lockQ.value(1).toString();
						const qint64 heartbeat = lockQ.value(2).toLongLong();
						const qint64 myPid = QCoreApplication::applicationPid();
						const QString myHost = QSysInfo::machineHostName();
						const bool fresh = (nowMs - heartbeat) < kLockHeartbeatStaleMs;
						if (lockHost == myHost && lockPid != myPid && isProcessAliveOnThisHost(lockPid, lockHost))
						{
							lockedByOther = true;
						}
						else if (lockHost != myHost && fresh)
						{
							lockedByOther = true;
						}
					}
				}

				if (!lockedByOther)
				{
					const QString activeBranch = readMeta(db, QStringLiteral("active_branch"), QString::fromLatin1(kDefaultBranch));
					const QString canonicalPath = readMeta(db, QStringLiteral("canonical_project_path"));
					QSqlQuery stateQ(db);
					stateQ.prepare(QStringLiteral(
						"SELECT state_xml, dirty_since_save, updated_at_ms "
						"FROM branch_state WHERE branch_name = :b;"));
					stateQ.bindValue(QStringLiteral(":b"), activeBranch);
					if (stateQ.exec() && stateQ.next())
					{
						const QByteArray xml = reassembleProjectXml(db, activeBranch, stateQ.value(0).toByteArray());
						const bool dirty = stateQ.value(1).toInt() != 0;
						const qint64 updatedAt = stateQ.value(2).toLongLong();
						if (dirty && !xml.isEmpty())
						{
							RecoverableWorkingState rec;
							rec.storePath = path;
							rec.canonicalProjectPath = canonicalPath;
							rec.activeBranch = activeBranch;
							rec.stateXml = xml;
							rec.updatedAtMs = updatedAt;
							rec.dirtySinceSave = true;
							candidate = std::move(rec);
						}
					}
				}
				db.close();
			}
		}
		QSqlDatabase::removeDatabase(conn);

		if (candidate.has_value() && (!best.has_value() || candidate->updatedAtMs > best->updatedAtMs))
		{
			best = std::move(candidate);
		}
	}

	return best;
}

bool ProjectWorkingState::open(const QString& storeFilePath,
	const QString& canonicalProjectPath,
	QString* errorOut,
	bool forceTakeLock)
{
	close();

	if (storeFilePath.isEmpty())
	{
		if (errorOut)
		{
			*errorOut = tr("Working-state file path is empty.");
		}
		return false;
	}

	const QFileInfo storeInfo(storeFilePath);
	QDir parentDir = storeInfo.absoluteDir();
	if (!parentDir.exists() && !parentDir.mkpath(QStringLiteral(".")))
	{
		const QString msg = tr("Could not create working-state folder %1.").arg(parentDir.absolutePath());
		if (errorOut) { *errorOut = msg; }
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			m_durability = DurabilityState::Error;
			m_lastError = msg;
		}
		emitStatusSnapshot();
		return false;
	}

	const QString lockKey = normalizeStoreKey(storeFilePath);
	bool acquiredInProcessLock = false;
	{
		std::lock_guard<std::mutex> procLock(g_activeLocksMutex);
		if (g_activeStoreLocks.contains(lockKey) && !forceTakeLock)
		{
			const QString msg = tr("This project working state is already open in another session.");
			if (errorOut) { *errorOut = msg; }
			{
				std::lock_guard<std::mutex> lock(m_mutex);
				m_durability = DurabilityState::Conflict;
				m_lastError = msg;
			}
			emitStatusSnapshot();
			return false;
		}
		g_activeStoreLocks.insert(lockKey);
		acquiredInProcessLock = true;
	}

	auto rollbackProcessLock = [&]() {
		if (acquiredInProcessLock)
		{
			std::lock_guard<std::mutex> procLock(g_activeLocksMutex);
			g_activeStoreLocks.remove(lockKey);
			acquiredInProcessLock = false;
		}
	};

	const bool fileExisted = QFileInfo::exists(storeFilePath);
	const qint64 now = currentTimeMs();
	const qint64 pid = QCoreApplication::applicationPid();
	const QString host = QSysInfo::machineHostName();

	QString loadedBranch = QString::fromLatin1(kDefaultBranch);
	QString loadedBaselinePath = canonicalProjectPath;
	QByteArray loadedBaselineXml;
	QString loadedBaselineSha;
	qint64 loadedBaselineMtime = 0;
	QByteArray loadedWorkingXml;
	QString loadedOpaqueSummary;
	quint64 loadedCommittedSeq = 0;
	bool loadedDirty = false;
	qint64 loadedUpdatedAt = 0;
	bool loadedHasEntities = false;

	// Validate integrity (if existing), initialize schema, and acquire instance_lock.
	{
		const QString initConn = uniqueConnectionName("mxm_ws_init");
		bool ok = true;
		QString err;
		bool needsQuarantine = false;

		{
			QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), initConn);
			db.setDatabaseName(storeFilePath);
			if (!db.open())
			{
				ok = false;
				needsQuarantine = fileExisted;
				err = tr("Could not open working-state database: %1").arg(db.lastError().text());
			}
			else if (fileExisted)
			{
				QSqlQuery check(db);
				if (!check.exec(QStringLiteral("PRAGMA quick_check;")) || !check.next()
					|| check.value(0).toString().compare(QStringLiteral("ok"), Qt::CaseInsensitive) != 0)
				{
					ok = false;
					needsQuarantine = true;
					err = tr("Working-state database failed integrity check.");
				}
			}

			if (ok && !configurePragmas(db, &err))
			{
				ok = false;
			}
			if (ok && !ensureSchema(db, &err))
			{
				ok = false;
			}

			if (ok)
			{
				QSqlQuery lockQuery(db);
				if (lockQuery.exec(QStringLiteral(
						"SELECT pid, host, heartbeat_ms FROM instance_lock WHERE lock_id = 1;"))
					&& lockQuery.next())
				{
					const qint64 holderPid = lockQuery.value(0).toLongLong();
					const QString holderHost = lockQuery.value(1).toString();
					const qint64 heartbeat = lockQuery.value(2).toLongLong();
					const bool differentOwner = (holderPid != pid || holderHost != host);
					const bool aliveOrFresh = ((now - heartbeat) < kLockHeartbeatStaleMs)
						|| isProcessAliveOnThisHost(holderPid, holderHost);
					if (differentOwner && aliveOrFresh && !forceTakeLock)
					{
						ok = false;
						err = tr("This project working state is locked by another running session (PID %1 on %2).")
							.arg(holderPid)
							.arg(holderHost.isEmpty() ? tr("local host") : holderHost);
					}
				}
			}

			if (ok)
			{
				QSqlQuery setLock(db);
				setLock.prepare(QStringLiteral(
					"INSERT INTO instance_lock (lock_id, pid, host, acquired_at_ms, heartbeat_ms) "
					"VALUES (1, :pid, :host, :acq, :hb) "
					"ON CONFLICT(lock_id) DO UPDATE SET pid = excluded.pid, host = excluded.host, "
					"acquired_at_ms = excluded.acquired_at_ms, heartbeat_ms = excluded.heartbeat_ms;"));
				setLock.bindValue(QStringLiteral(":pid"), pid);
				setLock.bindValue(QStringLiteral(":host"), host);
				setLock.bindValue(QStringLiteral(":acq"), now);
				setLock.bindValue(QStringLiteral(":hb"), now);
				if (!setLock.exec())
				{
					ok = false;
					err = tr("Could not acquire working-state lock: %1").arg(setLock.lastError().text());
				}
			}

			if (ok)
			{
				loadedBranch = readMeta(db, QStringLiteral("active_branch"), QString::fromLatin1(kDefaultBranch));
				if (loadedBranch.isEmpty())
				{
					loadedBranch = QString::fromLatin1(kDefaultBranch);
				}
				writeMeta(db, QStringLiteral("active_branch"), loadedBranch);

				if (!canonicalProjectPath.isEmpty())
				{
					writeMeta(db, QStringLiteral("canonical_project_path"), canonicalProjectPath);
					loadedBaselinePath = canonicalProjectPath;
				}
				else
				{
					loadedBaselinePath = readMeta(db, QStringLiteral("canonical_project_path"));
				}

				const QString savedXmlB64 = readMeta(db, QStringLiteral("saved_baseline_xml_b64"));
				if (!savedXmlB64.isEmpty())
				{
					loadedBaselineXml = QByteArray::fromBase64(savedXmlB64.toLatin1());
				}
				loadedBaselineSha = readMeta(db, QStringLiteral("saved_baseline_sha256"));
				loadedBaselineMtime = readMeta(db, QStringLiteral("saved_baseline_mtime_ms")).toLongLong();

				QSqlQuery branchQuery(db);
				branchQuery.prepare(QStringLiteral(
					"SELECT committed_seq, state_xml, opaque_plugin_summary, dirty_since_save, updated_at_ms "
					"FROM branch_state WHERE branch_name = :b;"));
				branchQuery.bindValue(QStringLiteral(":b"), loadedBranch);
				if (branchQuery.exec() && branchQuery.next())
				{
					loadedCommittedSeq = branchQuery.value(0).toULongLong();
					loadedWorkingXml = reassembleProjectXml(db, loadedBranch, branchQuery.value(1).toByteArray());
					loadedOpaqueSummary = branchQuery.value(2).toString();
					loadedDirty = branchQuery.value(3).toInt() != 0;
					loadedUpdatedAt = branchQuery.value(4).toLongLong();
				}

				QSqlQuery entityCheck(db);
				entityCheck.prepare(QStringLiteral(
					"SELECT 1 FROM working_objects WHERE branch_name = :b LIMIT 1;"));
				entityCheck.bindValue(QStringLiteral(":b"), loadedBranch);
				loadedHasEntities = entityCheck.exec() && entityCheck.next();
			}

			db.close();
		}
		QSqlDatabase::removeDatabase(initConn);

		if (!ok)
		{
			if (needsQuarantine)
			{
				QString quarantinedPath;
				if (quarantineCorruptDatabase(storeFilePath, &quarantinedPath))
				{
					err = tr("Working-state database was damaged and moved to %1 for recovery.")
						.arg(quarantinedPath);
				}
			}
			rollbackProcessLock();
			if (errorOut) { *errorOut = err; }
			{
				std::lock_guard<std::mutex> lock(m_mutex);
				m_durability = needsQuarantine ? DurabilityState::Error : DurabilityState::Conflict;
				m_lastError = err;
			}
			emitStatusSnapshot();
			return false;
		}
	}

	{
		std::lock_guard<std::mutex> lock(m_mutex);
		m_storeFilePath = storeFilePath;
		const QString inferredRoot = ProjectStoragePaths::inferDataRootFromStorePath(storeFilePath);
		m_storeDir = inferredRoot.isEmpty() ? parentDir.absolutePath() : inferredRoot;
		m_canonicalProjectPath = canonicalProjectPath.isEmpty() ? loadedBaselinePath : canonicalProjectPath;
		m_activeBranch = loadedBranch;
		m_savedBaselinePath = loadedBaselinePath;
		m_savedBaselineXml = loadedBaselineXml;
		m_savedBaselineSha256 = loadedBaselineSha;
		m_savedBaselineMtimeMs = loadedBaselineMtime;
		m_latestWorkingXml = loadedWorkingXml;
		m_latestOpaqueSummary = loadedOpaqueSummary;
		m_latestQueuedSeq = loadedCommittedSeq;
		m_latestCommittedSeq = loadedCommittedSeq;
		m_lastCommittedAtMs = loadedUpdatedAt;
		m_differsFromSaved = loadedDirty;
		m_lastError.clear();
		m_durability = loadedCommittedSeq > 0 ? DurabilityState::Committed : DurabilityState::Idle;
		m_stopRequested = false;
		m_open = true;
		m_holdsProcessLock = true;
		m_queue.clear();
	}
	m_activeBranchHasEntities.store(loadedHasEntities, std::memory_order_release);

	const QString workerConn = uniqueConnectionName("mxm_ws_worker");
	m_worker = std::thread(&ProjectWorkingState::workerLoop, this, storeFilePath, workerConn);
	emitStatusSnapshot();
	return true;
}

void ProjectWorkingState::close()
{
	std::thread workerToJoin;
	bool releaseLock = false;
	QString lockKey;
	QString dbPath;

	{
		std::lock_guard<std::mutex> lock(m_mutex);
		if (!m_open && !m_worker.joinable())
		{
			return;
		}
		m_stopRequested = true;
		lockKey = normalizeStoreKey(m_storeFilePath);
		dbPath = m_storeFilePath;
		releaseLock = m_holdsProcessLock;
		m_holdsProcessLock = false;
		m_open = false;
		workerToJoin = std::move(m_worker);
	}
	m_cv.notify_all();

	if (workerToJoin.joinable())
	{
		workerToJoin.join();
	}

	if (!dbPath.isEmpty() && releaseLock)
	{
		const QString unlockConn = uniqueConnectionName("mxm_ws_unlock");
		{
			QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), unlockConn);
			db.setDatabaseName(dbPath);
			if (db.open())
			{
				QSqlQuery q(db);
				q.prepare(QStringLiteral("DELETE FROM instance_lock WHERE lock_id = 1 AND pid = :pid;"));
				q.bindValue(QStringLiteral(":pid"), QCoreApplication::applicationPid());
				q.exec();
				db.close();
			}
		}
		QSqlDatabase::removeDatabase(unlockConn);

		std::lock_guard<std::mutex> procLock(g_activeLocksMutex);
		g_activeStoreLocks.remove(lockKey);
	}

	{
		std::lock_guard<std::mutex> lock(m_mutex);
		m_queue.clear();
		m_durability = DurabilityState::Closed;
	}
	m_activeBranchHasEntities.store(false, std::memory_order_release);
	emitStatusSnapshot();
}

void ProjectWorkingState::drainAndClose()
{
	close();
}

void ProjectWorkingState::setSessionGeneration(quint64 generationId)
{
	m_sessionGeneration.store(generationId, std::memory_order_release);
}

quint64 ProjectWorkingState::sessionGeneration() const
{
	return m_sessionGeneration.load(std::memory_order_acquire);
}

bool ProjectWorkingState::isOpen() const
{
	std::lock_guard<std::mutex> lock(m_mutex);
	return m_open;
}

QString ProjectWorkingState::storeFilePath() const
{
	std::lock_guard<std::mutex> lock(m_mutex);
	return m_storeFilePath;
}

QString ProjectWorkingState::canonicalProjectPath() const
{
	std::lock_guard<std::mutex> lock(m_mutex);
	return m_canonicalProjectPath;
}

QString ProjectWorkingState::activeBranch() const
{
	std::lock_guard<std::mutex> lock(m_mutex);
	return m_activeBranch;
}

quint64 ProjectWorkingState::enqueueStateUpdate(const QByteArray& projectXml,
	const QByteArray& assetManifestJson,
	const QString& opaqueSummary)
{
	quint64 seq = 0;
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		if (!m_open)
		{
			return 0;
		}

		seq = ++m_latestQueuedSeq;
		const quint64 genId = m_sessionGeneration.load(std::memory_order_acquire);
		const QString branch = m_activeBranch;

		// Do NOT run canonical XML parsing/hashing on the calling GUI thread.
		// Coalesce an older queued full-state update for the same branch so burst edits stay bounded.
		bool coalesced = false;
		if (m_queue.size() >= MAX_PENDING_OPS || !m_queue.empty())
		{
			for (auto it = m_queue.rbegin(); it != m_queue.rend(); ++it)
			{
				if (it->kind == PendingOp::Kind::StateUpdate && it->branchName == branch)
				{
					it->seq = seq;
					it->generationId = genId;
					it->payloadXml = projectXml;
					it->assetManifestJson = assetManifestJson;
					it->opaqueSummary = opaqueSummary;
					it->timestampMs = currentTimeMs();
					it->dirtySinceSave = true;
					coalesced = true;
					break;
				}
			}
		}

		if (!coalesced)
		{
			PendingOp op;
			op.kind = PendingOp::Kind::StateUpdate;
			op.seq = seq;
			op.generationId = genId;
			op.branchName = branch;
			op.payloadXml = projectXml;
			op.assetManifestJson = assetManifestJson;
			op.opaqueSummary = opaqueSummary;
			op.timestampMs = currentTimeMs();
			op.dirtySinceSave = true;
			m_queue.push_back(std::move(op));
		}

		m_latestWorkingXml = projectXml;
		m_latestOpaqueSummary = opaqueSummary;
		if (m_savedBaselineSha256.isEmpty())
		{
			m_differsFromSaved = true;
		}
		m_durability = m_queue.size() > LAGGING_QUEUE_THRESHOLD
			? DurabilityState::Lagging
			: DurabilityState::Pending;
	}
	m_cv.notify_one();
	emitStatusSnapshot();
	return seq;
}

quint64 ProjectWorkingState::enqueueEntityUpdates(const std::vector<WorkingEntityUpdate>& updates,
	const QStringList& deletedKeys,
	const QString& opaqueSummary)
{
	if (updates.empty() && deletedKeys.isEmpty())
	{
		return 0;
	}

	quint64 seq = 0;
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		if (!m_open)
		{
			return 0;
		}

		seq = ++m_latestQueuedSeq;
		const quint64 genId = m_sessionGeneration.load(std::memory_order_acquire);
		const QString branch = m_activeBranch;
		const qint64 now = currentTimeMs();

		// Coalesce into a trailing EntityUpdates op for the same branch if present.
		// No XML parsing, DOM construction, or SHA-256 on the GUI thread.
		if (!m_queue.empty()
			&& m_queue.back().kind == PendingOp::Kind::EntityUpdates
			&& m_queue.back().branchName == branch)
		{
			PendingOp& tail = m_queue.back();
			tail.seq = seq;
			tail.generationId = genId;
			tail.timestampMs = now;
			if (!opaqueSummary.isEmpty())
			{
				tail.opaqueSummary = opaqueSummary;
			}
			for (const WorkingEntityUpdate& upd : updates)
			{
				tail.deletedEntityKeys.removeAll(upd.entityKey);
				bool replaced = false;
				for (WorkingEntityUpdate& existing : tail.entityUpdates)
				{
					if (existing.entityKey == upd.entityKey)
					{
						const int prevSort = existing.sortOrder;
						existing = upd;
						if (existing.sortOrder < 0 && prevSort >= 0)
						{
							existing.sortOrder = prevSort;
						}
						replaced = true;
						break;
					}
				}
				if (!replaced)
				{
					tail.entityUpdates.push_back(upd);
				}
			}
			for (const QString& delKey : deletedKeys)
			{
				tail.entityUpdates.erase(
					std::remove_if(tail.entityUpdates.begin(), tail.entityUpdates.end(),
						[&](const WorkingEntityUpdate& u) { return u.entityKey == delKey; }),
					tail.entityUpdates.end());
				if (!tail.deletedEntityKeys.contains(delKey))
				{
					tail.deletedEntityKeys.push_back(delKey);
				}
			}
		}
		else
		{
			PendingOp op;
			op.kind = PendingOp::Kind::EntityUpdates;
			op.seq = seq;
			op.generationId = genId;
			op.branchName = branch;
			op.entityUpdates = updates;
			op.deletedEntityKeys = deletedKeys;
			op.opaqueSummary = opaqueSummary;
			op.timestampMs = now;
			op.dirtySinceSave = true;
			m_queue.push_back(std::move(op));
		}

		if (!opaqueSummary.isEmpty())
		{
			m_latestOpaqueSummary = opaqueSummary;
		}
		if (m_savedBaselineSha256.isEmpty())
		{
			m_differsFromSaved = true;
		}
		m_durability = m_queue.size() > LAGGING_QUEUE_THRESHOLD
			? DurabilityState::Lagging
			: DurabilityState::Pending;
	}
	m_cv.notify_one();
	emitStatusSnapshot();
	return seq;
}

bool ProjectWorkingState::activeBranchHasEntities() const
{
	return m_activeBranchHasEntities.load(std::memory_order_acquire);
}

bool ProjectWorkingState::waitForSequence(quint64 seq, int timeoutMs)
{
	if (seq == 0)
	{
		return true;
	}

	std::unique_lock<std::mutex> lock(m_mutex);
	const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(qMax(1, timeoutMs));
	const bool done = m_cv.wait_until(lock, deadline, [&]() {
		return m_latestCommittedSeq >= seq
			|| m_durability == DurabilityState::Error
			|| (!m_open && m_queue.empty());
	});
	return done && m_latestCommittedSeq >= seq && m_durability != DurabilityState::Error;
}

bool ProjectWorkingState::flush(int timeoutMs)
{
	quint64 targetSeq = 0;
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		targetSeq = m_latestQueuedSeq;
	}
	return waitForSequence(targetSeq, timeoutMs);
}

WorkingStateStatus ProjectWorkingState::status() const
{
	std::lock_guard<std::mutex> lock(m_mutex);
	WorkingStateStatus st;
	st.durability = m_durability;
	st.differsFromSaved = m_differsFromSaved;
	st.latestQueuedSeq = m_latestQueuedSeq;
	st.latestCommittedSeq = m_latestCommittedSeq;
	st.activeBranch = m_activeBranch;
	st.lastError = m_lastError;
	st.lastCommittedAtMs = m_lastCommittedAtMs;
	return st;
}

std::optional<BranchSnapshot> ProjectWorkingState::readBranchSnapshot(const QString& branchName) const
{
	QString dbPath;
	QString targetBranch;
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		if (m_storeFilePath.isEmpty())
		{
			return std::nullopt;
		}
		dbPath = m_storeFilePath;
		targetBranch = branchName.isEmpty() ? m_activeBranch : branchName;
	}

	std::optional<BranchSnapshot> result;
	const QString conn = uniqueConnectionName("mxm_ws_read");
	{
		QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), conn);
		db.setDatabaseName(dbPath);
		if (db.open())
		{
			configurePragmas(db, nullptr);
			QSqlQuery q(db);
			q.prepare(QStringLiteral(
				"SELECT branch_name, committed_seq, format_version, state_xml, canonical_sha256, "
				"asset_manifest_json, opaque_plugin_summary, dirty_since_save, updated_at_ms "
				"FROM branch_state WHERE branch_name = :b;"));
			q.bindValue(QStringLiteral(":b"), targetBranch);
			if (q.exec() && q.next())
			{
				BranchSnapshot snap;
				snap.branchName = q.value(0).toString();
				snap.committedSeq = q.value(1).toULongLong();
				snap.formatVersion = q.value(2).toUInt();
				snap.stateXml = reassembleProjectXml(db, targetBranch, q.value(3).toByteArray());
				snap.canonicalSha256 = q.value(4).toString();
				snap.assetManifestJson = q.value(5).toByteArray();
				snap.opaquePluginSummary = q.value(6).toString();
				snap.dirtySinceSave = q.value(7).toInt() != 0;
				snap.updatedAtMs = q.value(8).toLongLong();
				result = snap;
			}
			db.close();
		}
	}
	QSqlDatabase::removeDatabase(conn);
	return result;
}

bool ProjectWorkingState::setSavedBaseline(const QByteArray& canonicalProjectXml,
	const QString& canonicalFilePath,
	qint64 fileMtimeMs)
{
	quint64 seq = 0;
	const QString sha = computeCanonicalSha256(canonicalProjectXml);
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		if (!m_open)
		{
			return false;
		}
		seq = ++m_latestQueuedSeq;
		const quint64 genId = m_sessionGeneration.load(std::memory_order_acquire);
		m_savedBaselineXml = canonicalProjectXml;
		m_savedBaselineSha256 = sha;
		m_savedBaselinePath = canonicalFilePath;
		m_savedBaselineMtimeMs = fileMtimeMs;
		if (!canonicalFilePath.isEmpty())
		{
			m_canonicalProjectPath = canonicalFilePath;
		}

		if (m_latestWorkingXml.isEmpty())
		{
			m_differsFromSaved = false;
		}
		else
		{
			m_differsFromSaved = (computeCanonicalSha256(m_latestWorkingXml) != sha);
		}

		PendingOp op;
		op.kind = PendingOp::Kind::SetBaseline;
		op.seq = seq;
		op.generationId = genId;
		op.branchName = m_activeBranch;
		op.payloadXml = canonicalProjectXml;
		op.filePath = canonicalFilePath;
		op.precomputedSha256 = sha;
		op.timestampMs = fileMtimeMs;
		op.dirtySinceSave = m_differsFromSaved;
		m_queue.push_back(std::move(op));
		m_durability = DurabilityState::Pending;
	}
	m_cv.notify_one();
	emitStatusSnapshot();
	return waitForSequence(seq);
}

bool ProjectWorkingState::resetToBaseline(const QByteArray& baselineXml,
	const QString& canonicalFilePath,
	qint64 fileMtimeMs)
{
	if (!flush())
	{
		return false;
	}
	return applyAtomicBaselineAndState(baselineXml, canonicalFilePath, fileMtimeMs, baselineXml);
}

bool ProjectWorkingState::applyAtomicBaselineAndState(const QByteArray& baselineXml,
	const QString& canonicalFilePath,
	qint64 fileMtimeMs,
	const QByteArray& workingXml,
	const QString& precomputedBaselineSha,
	const QString& precomputedWorkingSha,
	bool* differsFromSavedOut,
	QString* errorOut)
{
	quint64 seq = 0;
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		if (!m_open)
		{
			if (errorOut)
			{
				*errorOut = tr("Working-state store is not open.");
			}
			return false;
		}

		seq = ++m_latestQueuedSeq;
		PendingOp op;
		op.kind = PendingOp::Kind::AtomicBaselineAndState;
		op.seq = seq;
		op.generationId = m_sessionGeneration.load(std::memory_order_acquire);
		op.branchName = m_activeBranch;
		op.payloadXml = baselineXml;
		op.secondaryXml = workingXml;
		op.filePath = canonicalFilePath;
		op.precomputedSha256 = precomputedBaselineSha;
		op.precomputedSecondarySha256 = precomputedWorkingSha;
		op.timestampMs = fileMtimeMs;
		op.dirtySinceSave = false;
		m_queue.push_back(std::move(op));
		m_durability = DurabilityState::Pending;
	}
	m_cv.notify_one();
	emitStatusSnapshot();

	const bool ok = waitForSequence(seq);
	if (!ok)
	{
		if (errorOut)
		{
			std::lock_guard<std::mutex> lock(m_mutex);
			*errorOut = m_lastError.isEmpty()
				? tr("Could not persist baseline and working state atomically.")
				: m_lastError;
		}
		return false;
	}

	if (differsFromSavedOut)
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		*differsFromSavedOut = m_differsFromSaved;
	}
	return true;
}

SavePublicationResult ProjectWorkingState::publishToCanonicalFile(const QString& targetFilePath,
	bool withResources,
	bool forceOverwriteExternal)
{
	SavePublicationResult result;

	if (targetFilePath.isEmpty())
	{
		result.errorMessage = tr("No project file path was specified.");
		return result;
	}

	quint64 barrierSeq = 0;
	QString expectedBaselineSha;
	QByteArray xmlToPublish;
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		if (!m_open)
		{
			result.errorMessage = tr("Working-state store is not open.");
			return result;
		}
		barrierSeq = m_latestQueuedSeq;
		expectedBaselineSha = m_savedBaselineSha256;
	}

	if (!waitForSequence(barrierSeq))
	{
		result.errorMessage = tr("Could not finish saving working state before writing the project file.");
		return result;
	}

	if (const auto snap = readBranchSnapshot(); snap.has_value() && !snap->stateXml.isEmpty())
	{
		xmlToPublish = snap->stateXml;
	}
	else
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		xmlToPublish = !m_latestWorkingXml.isEmpty() ? m_latestWorkingXml : m_savedBaselineXml;
	}

	if (xmlToPublish.isEmpty())
	{
		result.errorMessage = tr("There is no project state available to save.");
		return result;
	}

	// Detect external modification on disk before overwriting.
	if (!forceOverwriteExternal && !expectedBaselineSha.isEmpty() && QFileInfo::exists(targetFilePath))
	{
		QString readErr;
		const QByteArray diskXml = readProjectFileAsXml(targetFilePath, &readErr);
		if (diskXml.isEmpty() && !readErr.isEmpty())
		{
			result.externalConflict = true;
			result.externalConflictDetail = tr("Could not verify existing project file on disk: %1").arg(readErr);
			return result;
		}

		const QString diskSha = computeCanonicalSha256(diskXml);
		if (diskSha != expectedBaselineSha)
		{
			result.externalConflict = true;
			result.externalConflictDetail = tr(
				"The project file on disk changed outside this session since it was last saved or opened.");
			return result;
		}
	}

	DataFile dataFile(xmlToPublish);
	if (dataFile.documentElement().isNull())
	{
		result.errorMessage = tr("Current working state could not be converted to a valid project file.");
		return result;
	}

	if (!dataFile.writeFile(targetFilePath, withResources))
	{
		result.errorMessage = tr("Could not write project file %1.").arg(targetFilePath);
		return result;
	}

	const QString resolvedPath = dataFile.nameWithExtension(targetFilePath);
	const QString backupPath = resolvedPath + QStringLiteral(".bak");
	if (QFileInfo::exists(backupPath))
	{
		result.backupPath = backupPath;
	}

	const QFileInfo savedInfo(resolvedPath);
	const qint64 mtimeMs = savedInfo.exists() ? savedInfo.lastModified().toMSecsSinceEpoch() : 0;

	if (!withResources)
	{
		setSavedBaseline(xmlToPublish, resolvedPath, mtimeMs);
	}

	result.success = true;
	result.publishedSeq = barrierSeq;
	return result;
}

bool ProjectWorkingState::switchBranchState(const QString& targetBranch,
	const QByteArray& fallbackXmlIfMissing,
	QByteArray* restoredXmlOut,
	QString* errorOut)
{
	if (targetBranch.isEmpty())
	{
		if (errorOut)
		{
			*errorOut = tr("Target variation name cannot be empty.");
		}
		return false;
	}

	if (!flush())
	{
		if (errorOut)
		{
			*errorOut = tr("Could not flush current working state before switching variations.");
		}
		return false;
	}

	QString dbPath;
	quint64 nextSeq = 0;
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		if (!m_open)
		{
			if (errorOut)
			{
				*errorOut = tr("Working-state store is not open.");
			}
			return false;
		}
		dbPath = m_storeFilePath;
		nextSeq = ++m_latestQueuedSeq;
	}

	// Perform branch switch synchronously on the database after draining the worker queue.
	QByteArray restoredXml;
	bool restoredDirty = false;
	bool restoredHasEntities = false;
	qint64 updatedAt = currentTimeMs();
	bool ok = true;
	QString err;
	const QString conn = uniqueConnectionName("mxm_ws_switch");
	{
		QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), conn);
		db.setDatabaseName(dbPath);
		if (!db.open())
		{
			ok = false;
			err = db.lastError().text();
		}
		else
		{
			configurePragmas(db, nullptr);
			if (!db.transaction())
			{
				ok = false;
				err = db.lastError().text();
			}
			else
			{
				QSqlQuery sel(db);
				sel.prepare(QStringLiteral(
					"SELECT state_xml, dirty_since_save, updated_at_ms "
					"FROM branch_state WHERE branch_name = :b;"));
				sel.bindValue(QStringLiteral(":b"), targetBranch);
				if (sel.exec() && sel.next())
				{
					restoredXml = reassembleProjectXml(db, targetBranch, sel.value(0).toByteArray());
					restoredDirty = sel.value(1).toInt() != 0;
					updatedAt = sel.value(2).toLongLong();
				}
				else
				{
					restoredXml = fallbackXmlIfMissing;
					restoredDirty = false;
					bool wroteEntities = false;
					if (!writeBranchEntities(db, targetBranch, restoredXml, updatedAt, &wroteEntities, &err))
					{
						ok = false;
					}
					if (ok)
					{
						QSqlQuery ins(db);
						ins.prepare(QStringLiteral(
							"INSERT INTO branch_state "
							"(branch_name, committed_seq, format_version, state_xml, canonical_sha256, "
							"asset_manifest_json, opaque_plugin_summary, dirty_since_save, updated_at_ms) "
							"VALUES (:b, :seq, :ver, :xml, :sha, :manifest, :opaque, 0, :ts);"));
						ins.bindValue(QStringLiteral(":b"), targetBranch);
						ins.bindValue(QStringLiteral(":seq"), nextSeq);
						ins.bindValue(QStringLiteral(":ver"), ProjectSchema::formatVersion());
						ins.bindValue(QStringLiteral(":xml"), wroteEntities ? QByteArray("") : restoredXml);
						ins.bindValue(QStringLiteral(":sha"), computeCanonicalSha256(restoredXml));
						ins.bindValue(QStringLiteral(":manifest"), QByteArray());
						ins.bindValue(QStringLiteral(":opaque"), QString());
						ins.bindValue(QStringLiteral(":ts"), updatedAt);
						if (!ins.exec())
						{
							ok = false;
							err = ins.lastError().text();
						}
					}
				}

				if (ok && !writeMeta(db, QStringLiteral("active_branch"), targetBranch, &err))
				{
					ok = false;
				}

				if (ok)
				{
					QSqlQuery entityCheck(db);
					entityCheck.prepare(QStringLiteral(
						"SELECT 1 FROM working_objects WHERE branch_name = :b LIMIT 1;"));
					entityCheck.bindValue(QStringLiteral(":b"), targetBranch);
					restoredHasEntities = entityCheck.exec() && entityCheck.next();
				}

				if (ok)
				{
					ok = db.commit();
					if (!ok) { err = db.lastError().text(); }
				}
				else
				{
					db.rollback();
				}
			}
			db.close();
		}
	}
	QSqlDatabase::removeDatabase(conn);

	if (!ok)
	{
		if (errorOut) { *errorOut = tr("Could not switch working-state variation: %1").arg(err); }
		return false;
	}

	{
		std::lock_guard<std::mutex> lock(m_mutex);
		m_activeBranch = targetBranch;
		m_latestWorkingXml = restoredXml;
		m_differsFromSaved = restoredDirty;
		m_latestCommittedSeq = qMax(m_latestCommittedSeq, nextSeq);
		m_lastCommittedAtMs = updatedAt;
		++m_entityCacheEpoch;
		m_durability = DurabilityState::Committed;
	}
	m_activeBranchHasEntities.store(restoredHasEntities, std::memory_order_release);

	if (restoredXmlOut)
	{
		*restoredXmlOut = restoredXml;
	}
	emitStatusSnapshot();
	return true;
}

QStringList ProjectWorkingState::listBranches() const
{
	QString dbPath;
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		dbPath = m_storeFilePath;
	}
	if (dbPath.isEmpty())
	{
		return {};
	}

	QStringList branches;
	const QString conn = uniqueConnectionName("mxm_ws_list");
	{
		QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), conn);
		db.setDatabaseName(dbPath);
		if (db.open())
		{
			configurePragmas(db, nullptr);
			QSqlQuery q(db);
			if (q.exec(QStringLiteral("SELECT branch_name FROM branch_state ORDER BY branch_name ASC;")))
			{
				while (q.next())
				{
					branches.push_back(q.value(0).toString());
				}
			}
			db.close();
		}
	}
	QSqlDatabase::removeDatabase(conn);
	return branches;
}

NetChangeSummary ProjectWorkingState::computeNetChanges() const
{
	QByteArray baselineXml;
	QByteArray workingXml;
	QString opaqueSummary;
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		baselineXml = m_savedBaselineXml;
		workingXml = m_latestWorkingXml;
		opaqueSummary = m_latestOpaqueSummary;
	}
	return computeNetChangesBetween(baselineXml, workingXml, opaqueSummary);
}

NetChangeSummary ProjectWorkingState::computeNetChangesBetween(const QByteArray& baselineXml,
	const QByteArray& workingXml,
	const QString& opaqueSummary)
{
	NetChangeSummary summary;

	if (workingXml.isEmpty() && baselineXml.isEmpty())
	{
		return summary;
	}
	if (baselineXml.isEmpty())
	{
		summary.differsFromSaved = true;
		summary.highlights.push_back(tr("Project has never been saved to a project file."));
		if (!opaqueSummary.isEmpty())
		{
			summary.opaquePluginChanges = true;
			summary.highlights.push_back(opaqueSummary);
		}
		return summary;
	}

	QDomDocument baseDoc;
	QDomDocument workDoc;
	const bool baseValid = static_cast<bool>(baseDoc.setContent(baselineXml));
	const bool workValid = static_cast<bool>(workDoc.setContent(workingXml));

	if (!baseValid || !workValid)
	{
		if (baselineXml != workingXml)
		{
			summary.differsFromSaved = true;
			summary.modifications = 1;
			summary.highlights.push_back(tr("Project content differs from the last saved file (~1)."));
		}
		return summary;
	}

	QDomElement baseRoot = baseDoc.documentElement();
	QDomElement workRoot = workDoc.documentElement();
	stripTransientElementsAndAttrs(baseRoot, true);
	stripTransientElementsAndAttrs(workRoot, true);

	const QString baseCanon = ProjectSchema::canonicalizeXml(baseDoc);
	const QString workCanon = ProjectSchema::canonicalizeXml(workDoc);
	if (baseCanon == workCanon)
	{
		summary.differsFromSaved = false;
		summary.additions = 0;
		summary.modifications = 0;
		summary.deletions = 0;
		return summary;
	}

	summary.differsFromSaved = true;

	// Head tempo / time signature comparison.
	const QDomElement baseHead = baseRoot.firstChildElement(QStringLiteral("head"));
	const QDomElement workHead = workRoot.firstChildElement(QStringLiteral("head"));
	const QStringList headAttrs = {
		QStringLiteral("bpm"),
		QStringLiteral("timesig_numerator"),
		QStringLiteral("timesig_denominator")
	};
	for (const QString& attr : headAttrs)
	{
		if (baseHead.attribute(attr) != workHead.attribute(attr))
		{
			summary.tempoOrTimeSigChanged = true;
			break;
		}
	}
	if (summary.tempoOrTimeSigChanged)
	{
		summary.modifications += 1;
		summary.highlights.push_back(tr("Tempo or time signature changed (~1)."));
	}

	// Track comparison.
	const auto baseTracks = extractTrackMap(baseDoc);
	const auto workTracks = extractTrackMap(workDoc);
	for (const auto& [key, xml] : workTracks)
	{
		const auto it = baseTracks.find(key);
		if (it == baseTracks.end())
		{
			++summary.tracksAdded;
			summary.additions += 1;
		}
		else if (it->second != xml)
		{
			++summary.tracksModified;
			summary.modifications += 1;
		}
	}
	for (const auto& [key, xml] : baseTracks)
	{
		Q_UNUSED(xml);
		if (workTracks.find(key) == workTracks.end())
		{
			++summary.tracksRemoved;
			summary.deletions += 1;
		}
	}
	if (summary.tracksAdded > 0)
	{
		summary.highlights.push_back(tr("%1 track(s) added (+%1).").arg(summary.tracksAdded));
	}
	if (summary.tracksRemoved > 0)
	{
		summary.highlights.push_back(tr("%1 track(s) removed (-%1).").arg(summary.tracksRemoved));
	}
	if (summary.tracksModified > 0)
	{
		summary.highlights.push_back(tr("%1 track(s) modified (~%1).").arg(summary.tracksModified));
	}

	// Clip count comparison.
	const QStringList clipTags = {
		QStringLiteral("midiclip"),
		QStringLiteral("sampleclip"),
		QStringLiteral("patternclip"),
		QStringLiteral("automationclip")
	};
	const auto baseClips = extractElementCounts(baseDoc, clipTags);
	const auto workClips = extractElementCounts(workDoc, clipTags);
	for (const QString& tag : clipTags)
	{
		const int diff = workClips.at(tag) - baseClips.at(tag);
		if (diff > 0)
		{
			summary.additions += diff;
			summary.clipsAdded += diff;
			summary.clipsChanged += diff;
		}
		else if (diff < 0)
		{
			summary.deletions += (-diff);
			summary.clipsRemoved += (-diff);
			summary.clipsChanged += (-diff);
		}
	}
	if (summary.clipsAdded > 0 || summary.clipsRemoved > 0)
	{
		summary.highlights.push_back(tr("Clips changed %1.")
			.arg(formatDeltaTag(summary.clipsAdded, 0, summary.clipsRemoved)));
	}

	// Note-level comparison (multiset diff of <note> elements so adding two
	// step notes in Pattern Editor reports +2 instead of double-counting
	// enclosing tracks as modified).
	const auto baseNotes = extractNoteCounts(baseDoc);
	const auto workNotes = extractNoteCounts(workDoc);
	int notesAdded = 0;
	int notesRemoved = 0;
	for (const auto& [fp, workCount] : workNotes)
	{
		const auto it = baseNotes.find(fp);
		const int baseCount = (it == baseNotes.end()) ? 0 : it->second;
		if (workCount > baseCount)
		{
			notesAdded += (workCount - baseCount);
		}
	}
	for (const auto& [fp, baseCount] : baseNotes)
	{
		const auto it = workNotes.find(fp);
		const int workCount = (it == workNotes.end()) ? 0 : it->second;
		if (baseCount > workCount)
		{
			notesRemoved += (baseCount - workCount);
		}
	}
	summary.additions += notesAdded;
	summary.deletions += notesRemoved;
	if (notesAdded > 0 || notesRemoved > 0)
	{
		summary.highlights.push_back(tr("Notes changed %1.")
			.arg(formatDeltaTag(notesAdded, 0, notesRemoved)));
	}

	// Mixer comparison.
	const auto baseChannels = extractMixerChannelMap(baseDoc);
	const auto workChannels = extractMixerChannelMap(workDoc);
	for (const auto& [num, xml] : workChannels)
	{
		const auto it = baseChannels.find(num);
		if (it == baseChannels.end())
		{
			++summary.mixerChanges;
			++summary.mixerAdded;
			summary.additions += 1;
		}
		else if (it->second != xml)
		{
			++summary.mixerChanges;
			++summary.mixerModified;
			summary.modifications += 1;
		}
	}
	for (const auto& [num, xml] : baseChannels)
	{
		Q_UNUSED(xml);
		if (workChannels.find(num) == workChannels.end())
		{
			++summary.mixerChanges;
			++summary.mixerRemoved;
			summary.deletions += 1;
		}
	}
	const QDomElement baseMixer = baseDoc.elementsByTagName(QStringLiteral("mixer")).at(0).toElement();
	const QDomElement workMixer = workDoc.elementsByTagName(QStringLiteral("mixer")).at(0).toElement();
	if (attributesToJsonObject(baseMixer) != attributesToJsonObject(workMixer)
		&& summary.mixerChanges == 0)
	{
		summary.mixerChanges = 1;
		summary.mixerModified = 1;
		summary.modifications += 1;
	}
	if (summary.mixerAdded > 0 || summary.mixerModified > 0 || summary.mixerRemoved > 0)
	{
		summary.highlights.push_back(tr("Mixer routing or levels changed %1.")
			.arg(formatDeltaTag(summary.mixerAdded, summary.mixerModified, summary.mixerRemoved)));
	}

	// Opaque plugin state comparison.
	const QStringList baseOpaque = extractOpaquePluginFingerprints(baseDoc);
	const QStringList workOpaque = extractOpaquePluginFingerprints(workDoc);
	if (baseOpaque != workOpaque || !opaqueSummary.isEmpty())
	{
		summary.opaquePluginChanges = true;
		summary.modifications += 1;
		summary.highlights.push_back(opaqueSummary.isEmpty()
			? tr("Internal plugin state changed (~1).")
			: tr("Internal plugin state changed (~1): %1").arg(opaqueSummary));
	}

	if (summary.additions == 0 && summary.modifications == 0 && summary.deletions == 0)
	{
		summary.modifications = 1;
	}

	if (summary.highlights.isEmpty())
	{
		summary.highlights.push_back(tr("Project metadata or settings changed %1.")
			.arg(formatDeltaTag(summary.additions, summary.modifications, summary.deletions)));
	}
	return summary;
}

bool ProjectWorkingState::revertToSaved(QByteArray* restoredSavedXmlOut, QString* errorOut)
{
	quint64 seq = 0;
	QByteArray baseline;
	QString branch;
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		if (!m_open)
		{
			if (errorOut) { *errorOut = tr("Working-state store is not open."); }
			return false;
		}
		if (m_savedBaselineXml.isEmpty())
		{
			if (errorOut) { *errorOut = tr("No saved project version is available to revert to."); }
			return false;
		}
		baseline = m_savedBaselineXml;
		m_savedBaselineSha256 = computeCanonicalSha256(baseline);
		branch = m_activeBranch;
		seq = ++m_latestQueuedSeq;

		PendingOp op;
		op.kind = PendingOp::Kind::RevertToSaved;
		op.seq = seq;
		op.generationId = m_sessionGeneration.load(std::memory_order_acquire);
		op.branchName = branch;
		op.payloadXml = baseline;
		op.timestampMs = currentTimeMs();
		op.dirtySinceSave = false;
		m_queue.push_back(std::move(op));

		m_latestWorkingXml = baseline;
		m_latestOpaqueSummary.clear();
		m_differsFromSaved = false;
		m_durability = DurabilityState::Pending;
	}
	m_cv.notify_one();

	if (!waitForSequence(seq))
	{
		if (errorOut) { *errorOut = tr("Failed to revert working state to the last saved project."); }
		return false;
	}

	if (restoredSavedXmlOut)
	{
		*restoredSavedXmlOut = baseline;
	}
	return true;
}

bool ProjectWorkingState::resetBranchWorkingState(const QString& branchName,
	const QByteArray& savedXml,
	QString* errorOut)
{
	if (branchName.isEmpty() || savedXml.isEmpty())
	{
		if (errorOut) { *errorOut = tr("Branch name and saved project state cannot be empty."); }
		return false;
	}

	quint64 seq = 0;
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		if (!m_open)
		{
			if (errorOut) { *errorOut = tr("Working-state store is not open."); }
			return false;
		}
		seq = ++m_latestQueuedSeq;

		PendingOp op;
		op.kind = PendingOp::Kind::RevertToSaved;
		op.seq = seq;
		op.generationId = m_sessionGeneration.load(std::memory_order_acquire);
		op.branchName = branchName;
		op.payloadXml = savedXml;
		op.timestampMs = currentTimeMs();
		op.dirtySinceSave = false;
		m_queue.push_back(std::move(op));

		if (branchName == m_activeBranch)
		{
			m_latestWorkingXml = savedXml;
			m_latestOpaqueSummary.clear();
			m_differsFromSaved = false;
		}
		m_durability = DurabilityState::Pending;
	}
	m_cv.notify_one();

	if (!waitForSequence(seq))
	{
		if (errorOut) { *errorOut = tr("Failed to reset remix working state."); }
		return false;
	}
	return true;
}

bool ProjectWorkingState::reassociateProjectPath(const QString& newCanonicalPath,
	bool isCopyOrSaveAs,
	QString* newStorePathOut,
	QString* errorOut)
{
	if (newCanonicalPath.isEmpty())
	{
		if (errorOut) { *errorOut = tr("New project file path cannot be empty."); }
		return false;
	}

	if (!flush())
	{
		if (errorOut) { *errorOut = tr("Could not flush working state before updating project path."); }
		return false;
	}

	QString currentStorePath;
	QString currentCanonicalPath;
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		currentStorePath = m_storeFilePath;
		currentCanonicalPath = m_canonicalProjectPath;
	}

	// Only pass an explicit override when the current store actually lives under
	// a custom grouped data root (e.g. unit test overrides).
	const QString inferredRoot = ProjectStoragePaths::inferDataRootFromStorePath(currentStorePath);
	const QString dataRoot = inferredRoot.isEmpty() ? QString{} : inferredRoot;

	const ProjectStorageLocation newLocation = ProjectStoragePaths::rebindProjectPath(
		currentCanonicalPath, newCanonicalPath, isCopyOrSaveAs, dataRoot, errorOut);
	if (!newLocation.isValid())
	{
		return false;
	}
	const QString newStorePath = newLocation.workingStateFile;
	if (newStorePathOut)
	{
		*newStorePathOut = newStorePath;
	}

	if (isCopyOrSaveAs && newStorePath != currentStorePath)
	{
		// Checkpoint WAL before copying so all committed edits are inside the main SQLite file.
		{
			const QString cpConn = uniqueConnectionName("mxm_ws_cp");
			{
				QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), cpConn);
				db.setDatabaseName(currentStorePath);
				if (db.open())
				{
					QSqlQuery cp(db);
					cp.exec(QStringLiteral("PRAGMA wal_checkpoint(TRUNCATE);"));
					db.close();
				}
			}
			QSqlDatabase::removeDatabase(cpConn);
		}

		const QFileInfo info(newStorePath);
		QDir().mkpath(info.absolutePath());
		QFile::remove(newStorePath + QStringLiteral("-wal"));
		QFile::remove(newStorePath + QStringLiteral("-shm"));
		if (QFileInfo::exists(newStorePath) && !QFile::remove(newStorePath))
		{
			if (errorOut) { *errorOut = tr("Could not replace target working-state file %1.").arg(newStorePath); }
			return false;
		}
		if (!QFile::copy(currentStorePath, newStorePath))
		{
			if (errorOut) { *errorOut = tr("Could not copy working state to %1.").arg(newStorePath); }
			return false;
		}
		return open(newStorePath, newCanonicalPath, errorOut);
	}

	quint64 seq = 0;
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		if (!m_open)
		{
			if (errorOut) { *errorOut = tr("Working-state store is not open."); }
			return false;
		}
		m_canonicalProjectPath = newCanonicalPath;
		m_savedBaselinePath = newCanonicalPath;
		seq = ++m_latestQueuedSeq;

		PendingOp op;
		op.kind = PendingOp::Kind::UpdateMeta;
		op.seq = seq;
		op.filePath = newCanonicalPath;
		op.timestampMs = currentTimeMs();
		m_queue.push_back(std::move(op));
		m_durability = DurabilityState::Pending;
	}
	m_cv.notify_one();
	return waitForSequence(seq);
}

bool ProjectWorkingState::hasLegacyRecoveryFile(const QString& recoveryPath)
{
	if (recoveryPath.isEmpty())
	{
		return false;
	}
	const QFileInfo info(recoveryPath);
	return info.exists() && info.isFile() && info.size() > 0;
}

bool ProjectWorkingState::importLegacyRecoveryFile(const QString& recoveryPath, QString* errorOut)
{
	if (!hasLegacyRecoveryFile(recoveryPath))
	{
		if (errorOut)
		{
			*errorOut = tr("Recovery file %1 does not exist or is empty.").arg(recoveryPath);
		}
		return false;
	}

	QString readErr;
	const QByteArray xmlBytes = readProjectFileAsXml(recoveryPath, &readErr);
	if (xmlBytes.isEmpty())
	{
		if (errorOut) { *errorOut = readErr; }
		return false;
	}

	QDomDocument doc;
	if (!doc.setContent(xmlBytes))
	{
		if (errorOut)
		{
			*errorOut = tr("Recovery file %1 does not contain valid project data.").arg(recoveryPath);
		}
		return false;
	}

	const quint64 seq = enqueueStateUpdate(xmlBytes);
	if (seq == 0 || !waitForSequence(seq))
	{
		if (errorOut)
		{
			*errorOut = tr("Could not import recovery file %1 into working state.").arg(recoveryPath);
		}
		return false;
	}
	return true;
}

void ProjectWorkingState::workerLoop(QString dbPath, QString connectionName)
{
	{
		QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connectionName);
		db.setDatabaseName(dbPath);
		if (!db.open())
		{
			{
				std::lock_guard<std::mutex> lock(m_mutex);
				m_durability = DurabilityState::Error;
				m_lastError = tr("Worker could not open working-state database: %1").arg(db.lastError().text());
			}
			m_cv.notify_all();
			emitStatusSnapshot();
		}
		else
		{
			configurePragmas(db, nullptr);
			BranchEntityCacheMap entityCache;
			quint64 observedEpoch = 0;
			while (true)
			{
				PendingOp op;
				QString baselineSha;
				{
					std::unique_lock<std::mutex> lock(m_mutex);
					m_cv.wait(lock, [&]() { return m_stopRequested || !m_queue.empty(); });
					if (m_queue.empty())
					{
						if (m_stopRequested)
						{
							break;
						}
						continue;
					}
					if (m_entityCacheEpoch != observedEpoch)
					{
						entityCache.clear();
						observedEpoch = m_entityCacheEpoch;
					}
					op = std::move(m_queue.front());
					m_queue.pop_front();
					baselineSha = m_savedBaselineSha256;
				}

				QString opErr;
				bool computedDirty = op.dirtySinceSave;
				QByteArray reassembledXml;
				QString computedBaselineSha;
				const bool ok = applyOperationLocked(&db, op, baselineSha, &entityCache, &opErr,
					&computedDirty, &reassembledXml, &computedBaselineSha);
				bool emitDiff = false;
				QByteArray diffBaseXml;
				QByteArray diffWorkXml;
				QString diffOpaqueSummary;
				{
					std::lock_guard<std::mutex> lock(m_mutex);
					if (ok)
					{
						m_latestCommittedSeq = qMax(m_latestCommittedSeq, op.seq);
						m_lastCommittedAtMs = currentTimeMs();
						if (op.kind == PendingOp::Kind::SetBaseline && !computedBaselineSha.isEmpty())
						{
							m_savedBaselineSha256 = computedBaselineSha;
						}
						if (op.kind == PendingOp::Kind::AtomicBaselineAndState)
						{
							m_savedBaselineXml = op.payloadXml;
							m_savedBaselineSha256 = computedBaselineSha;
							m_savedBaselinePath = op.filePath;
							m_savedBaselineMtimeMs = op.timestampMs;
							if (!op.filePath.isEmpty())
							{
								m_canonicalProjectPath = op.filePath;
							}
							m_latestWorkingXml = op.secondaryXml;
							m_latestOpaqueSummary.clear();
						}
						if (op.kind == PendingOp::Kind::EntityUpdates && !reassembledXml.isEmpty())
						{
							m_latestWorkingXml = reassembledXml;
						}
						const bool isActiveBranchOp = (op.branchName == m_activeBranch);
						if (isActiveBranchOp
							&& (op.kind == PendingOp::Kind::StateUpdate
								|| op.kind == PendingOp::Kind::EntityUpdates
								|| op.kind == PendingOp::Kind::RevertToSaved
								|| op.kind == PendingOp::Kind::SetBaseline
								|| op.kind == PendingOp::Kind::AtomicBaselineAndState))
						{
							m_differsFromSaved = computedDirty;
						}
						if (m_queue.empty())
						{
							m_durability = DurabilityState::Committed;
							if (!m_stopRequested && isActiveBranchOp
								&& (op.kind == PendingOp::Kind::StateUpdate
									|| op.kind == PendingOp::Kind::EntityUpdates
									|| op.kind == PendingOp::Kind::SetBaseline
									|| op.kind == PendingOp::Kind::AtomicBaselineAndState
									|| op.kind == PendingOp::Kind::RevertToSaved))
							{
								emitDiff = true;
								diffBaseXml = m_savedBaselineXml;
								diffWorkXml = m_latestWorkingXml;
								diffOpaqueSummary = m_latestOpaqueSummary;
							}
						}
						else if (m_queue.size() > LAGGING_QUEUE_THRESHOLD)
						{
							m_durability = DurabilityState::Lagging;
						}
						else
						{
							m_durability = DurabilityState::Pending;
						}
						m_lastError.clear();
					}
					else
					{
						m_durability = DurabilityState::Error;
						m_lastError = opErr;
					}
				}
				m_cv.notify_all();
				emitStatusSnapshot();
				if (emitDiff)
				{
					std::this_thread::yield();
					bool stopRequested = false;
					{
						std::lock_guard<std::mutex> lock(m_mutex);
						stopRequested = m_stopRequested;
					}
					if (!stopRequested)
					{
						const NetChangeSummary summary = computeNetChangesBetween(
							diffBaseXml, diffWorkXml, diffOpaqueSummary);
						emit netChangesReady(op.generationId, summary);
					}
				}
			}
			db.close();
		}
	}
	QSqlDatabase::removeDatabase(connectionName);
}

bool ProjectWorkingState::applyOperationLocked(void* dbHandle,
	const PendingOp& op,
	const QString& baselineSha,
	void* entityCacheHandle,
	QString* errorOut,
	bool* computedDirtyOut,
	QByteArray* reassembledXmlOut,
	QString* computedBaselineShaOut)
{
	auto* db = static_cast<QSqlDatabase*>(dbHandle);
	auto* entityCache = static_cast<BranchEntityCacheMap*>(entityCacheHandle);
	if (!db || !db->isOpen())
	{
		if (errorOut) { *errorOut = tr("Working-state database connection is closed."); }
		return false;
	}

	const qint64 now = currentTimeMs();
	if (!db->transaction())
	{
		if (errorOut) { *errorOut = db->lastError().text(); }
		return false;
	}

	bool ok = true;
	QString err;
	bool dirty = op.dirtySinceSave;
	bool wroteEntities = false;
	bool isEntityOp = false;
	BranchEntityCache nextBranchCache;
	QByteArray localReassembledXml;

	if (op.kind == PendingOp::Kind::StateUpdate || op.kind == PendingOp::Kind::RevertToSaved)
	{
		const qint64 ts = op.timestampMs > 0 ? op.timestampMs : now;
		const QString canonicalSha = !op.precomputedSha256.isEmpty()
			? op.precomputedSha256
			: computeCanonicalSha256(op.payloadXml);
		if (op.kind == PendingOp::Kind::StateUpdate)
		{
			dirty = baselineSha.isEmpty() ? true : (canonicalSha != baselineSha);
		}
		else
		{
			dirty = false;
		}
		if (!writeBranchEntities(*db, op.branchName, op.payloadXml, ts,
				&wroteEntities, &err, entityCache, &nextBranchCache))
		{
			ok = false;
		}
		if (ok)
		{
			QSqlQuery q(*db);
			q.prepare(QStringLiteral(
				"INSERT INTO branch_state "
				"(branch_name, committed_seq, format_version, state_xml, canonical_sha256, "
				"asset_manifest_json, opaque_plugin_summary, dirty_since_save, updated_at_ms) "
				"VALUES (:b, :seq, :ver, :xml, :sha, :manifest, :opaque, :dirty, :ts) "
				"ON CONFLICT(branch_name) DO UPDATE SET "
				"committed_seq = excluded.committed_seq, "
				"format_version = excluded.format_version, "
				"state_xml = excluded.state_xml, "
				"canonical_sha256 = excluded.canonical_sha256, "
				"asset_manifest_json = excluded.asset_manifest_json, "
				"opaque_plugin_summary = excluded.opaque_plugin_summary, "
				"dirty_since_save = excluded.dirty_since_save, "
				"updated_at_ms = excluded.updated_at_ms;"));
			q.bindValue(QStringLiteral(":b"), op.branchName);
			q.bindValue(QStringLiteral(":seq"), op.seq);
			q.bindValue(QStringLiteral(":ver"), ProjectSchema::formatVersion());
			q.bindValue(QStringLiteral(":xml"), wroteEntities ? QByteArray("") : op.payloadXml);
			q.bindValue(QStringLiteral(":sha"), canonicalSha);
			q.bindValue(QStringLiteral(":manifest"), op.assetManifestJson);
			q.bindValue(QStringLiteral(":opaque"), op.opaqueSummary);
			q.bindValue(QStringLiteral(":dirty"), dirty ? 1 : 0);
			q.bindValue(QStringLiteral(":ts"), ts);
			if (!q.exec())
			{
				ok = false;
				err = q.lastError().text();
			}
		}
	}
	else if (op.kind == PendingOp::Kind::EntityUpdates)
	{
		isEntityOp = true;
		const qint64 ts = op.timestampMs > 0 ? op.timestampMs : now;

		BranchEntityCache existing;
		bool loadedFromCache = false;
		if (entityCache)
		{
			const auto it = entityCache->find(op.branchName);
			if (it != entityCache->end())
			{
				existing = it->second;
				loadedFromCache = true;
			}
		}
		if (!loadedFromCache)
		{
			QSqlQuery sel(*db);
			sel.prepare(QStringLiteral(
				"SELECT entity_key, sha256, sort_order FROM working_objects WHERE branch_name = :b;"));
			sel.bindValue(QStringLiteral(":b"), op.branchName);
			if (!sel.exec())
			{
				ok = false;
				err = sel.lastError().text();
			}
			else
			{
				while (sel.next())
				{
					existing.emplace(
						sel.value(0).toString(),
						EntityCacheEntry{ sel.value(1).toString(), sel.value(2).toInt() });
				}
			}
		}

		if (ok)
		{
			nextBranchCache = existing;

			QSqlQuery upsert(*db);
			upsert.prepare(QStringLiteral(
				"INSERT INTO working_objects "
				"(branch_name, entity_key, kind, sort_order, payload_blob, sha256, updated_at_ms) "
				"VALUES (:b, :k, :kind, :ord, :blob, :sha, :ts) "
				"ON CONFLICT(branch_name, entity_key) DO UPDATE SET "
				"kind = excluded.kind, "
				"sort_order = excluded.sort_order, "
				"payload_blob = excluded.payload_blob, "
				"sha256 = excluded.sha256, "
				"updated_at_ms = excluded.updated_at_ms;"));

			for (const WorkingEntityUpdate& upd : op.entityUpdates)
			{
				int sortOrder = upd.sortOrder;
				const auto existingIt = nextBranchCache.find(upd.entityKey);
				if (sortOrder < 0)
				{
					if (existingIt == nextBranchCache.end())
					{
						ok = false;
						err = tr("Missing sort_order for unknown working entity '%1'.").arg(upd.entityKey);
						break;
					}
					sortOrder = existingIt->second.sortOrder;
				}

				const QString sha = sha256Hex(upd.payloadBlob);
				if (existingIt != nextBranchCache.end()
					&& existingIt->second.sha256 == sha
					&& existingIt->second.sortOrder == sortOrder)
				{
					continue;
				}

				upsert.bindValue(QStringLiteral(":b"), op.branchName);
				upsert.bindValue(QStringLiteral(":k"), upd.entityKey);
				upsert.bindValue(QStringLiteral(":kind"), upd.kind);
				upsert.bindValue(QStringLiteral(":ord"), sortOrder);
				upsert.bindValue(QStringLiteral(":blob"), upd.payloadBlob);
				upsert.bindValue(QStringLiteral(":sha"), sha);
				upsert.bindValue(QStringLiteral(":ts"), ts);
				if (!upsert.exec())
				{
					ok = false;
					err = upsert.lastError().text();
					break;
				}

				nextBranchCache[upd.entityKey] = EntityCacheEntry{ sha, sortOrder };
			}
		}

		if (ok && !op.deletedEntityKeys.isEmpty())
		{
			QSqlQuery del(*db);
			del.prepare(QStringLiteral(
				"DELETE FROM working_objects WHERE branch_name = :b AND entity_key = :k;"));
			for (const QString& delKey : op.deletedEntityKeys)
			{
				del.bindValue(QStringLiteral(":b"), op.branchName);
				del.bindValue(QStringLiteral(":k"), delKey);
				if (!del.exec())
				{
					ok = false;
					err = del.lastError().text();
					break;
				}
				nextBranchCache.erase(delKey);
			}
		}

		if (ok)
		{
			localReassembledXml = reassembleProjectXml(*db, op.branchName, QByteArray());
			if (localReassembledXml.isEmpty())
			{
				ok = false;
				err = tr("Could not reassemble project XML after incremental entity update.");
			}
		}

		if (ok)
		{
			const QString canonicalSha = computeCanonicalSha256(localReassembledXml);
			dirty = baselineSha.isEmpty() ? true : (canonicalSha != baselineSha);
			wroteEntities = !nextBranchCache.empty();

			QSqlQuery q(*db);
			if (!op.opaqueSummary.isEmpty())
			{
				q.prepare(QStringLiteral(
					"UPDATE branch_state SET "
					"committed_seq = :seq, "
					"format_version = :ver, "
					"state_xml = :xml, "
					"canonical_sha256 = :sha, "
					"opaque_plugin_summary = :opaque, "
					"dirty_since_save = :dirty, "
					"updated_at_ms = :ts "
					"WHERE branch_name = :b;"));
				q.bindValue(QStringLiteral(":opaque"), op.opaqueSummary);
			}
			else
			{
				q.prepare(QStringLiteral(
					"UPDATE branch_state SET "
					"committed_seq = :seq, "
					"format_version = :ver, "
					"state_xml = :xml, "
					"canonical_sha256 = :sha, "
					"dirty_since_save = :dirty, "
					"updated_at_ms = :ts "
					"WHERE branch_name = :b;"));
			}
			q.bindValue(QStringLiteral(":b"), op.branchName);
			q.bindValue(QStringLiteral(":seq"), op.seq);
			q.bindValue(QStringLiteral(":ver"), ProjectSchema::formatVersion());
			q.bindValue(QStringLiteral(":xml"), QByteArray(""));
			q.bindValue(QStringLiteral(":sha"), canonicalSha);
			q.bindValue(QStringLiteral(":dirty"), dirty ? 1 : 0);
			q.bindValue(QStringLiteral(":ts"), ts);
			if (!q.exec())
			{
				ok = false;
				err = q.lastError().text();
			}
		}
	}
	else if (op.kind == PendingOp::Kind::SetBaseline)
	{
		const QString sha = !op.precomputedSha256.isEmpty()
			? op.precomputedSha256
			: computeCanonicalSha256(op.payloadXml);
		if (computedBaselineShaOut)
		{
			*computedBaselineShaOut = sha;
		}
		ok = writeMeta(*db, QStringLiteral("saved_baseline_xml_b64"),
				QString::fromLatin1(op.payloadXml.toBase64()), &err)
			&& writeMeta(*db, QStringLiteral("saved_baseline_sha256"), sha, &err)
			&& writeMeta(*db, QStringLiteral("saved_baseline_mtime_ms"),
				QString::number(op.timestampMs), &err);
		if (ok && !op.filePath.isEmpty())
		{
			ok = writeMeta(*db, QStringLiteral("canonical_project_path"), op.filePath, &err);
		}
		if (ok)
		{
			QSqlQuery upd(*db);
			upd.prepare(QStringLiteral(
				"UPDATE branch_state SET dirty_since_save = :dirty, updated_at_ms = :ts "
				"WHERE branch_name = :b;"));
			upd.bindValue(QStringLiteral(":dirty"), op.dirtySinceSave ? 1 : 0);
			upd.bindValue(QStringLiteral(":ts"), now);
			upd.bindValue(QStringLiteral(":b"), op.branchName);
			if (!upd.exec())
			{
				ok = false;
				err = upd.lastError().text();
			}
		}
	}
	else if (op.kind == PendingOp::Kind::AtomicBaselineAndState)
	{
		const qint64 ts = now;
		const QString baselineShaLocal = !op.precomputedSha256.isEmpty()
			? op.precomputedSha256
			: computeCanonicalSha256(op.payloadXml);
		const QString workingShaLocal = !op.precomputedSecondarySha256.isEmpty()
			? op.precomputedSecondarySha256
			: ((op.secondaryXml == op.payloadXml)
				? baselineShaLocal
				: computeCanonicalSha256(op.secondaryXml));

		dirty = baselineShaLocal.isEmpty()
			? !workingShaLocal.isEmpty()
			: (workingShaLocal != baselineShaLocal);

		if (computedBaselineShaOut)
		{
			*computedBaselineShaOut = baselineShaLocal;
		}

		ok = writeMeta(*db, QStringLiteral("saved_baseline_xml_b64"),
				QString::fromLatin1(op.payloadXml.toBase64()), &err)
			&& writeMeta(*db, QStringLiteral("saved_baseline_sha256"), baselineShaLocal, &err)
			&& writeMeta(*db, QStringLiteral("saved_baseline_mtime_ms"),
				QString::number(op.timestampMs), &err);
		if (ok && !op.filePath.isEmpty())
		{
			ok = writeMeta(*db, QStringLiteral("canonical_project_path"), op.filePath, &err);
		}
		if (ok && !writeBranchEntities(*db, op.branchName, op.secondaryXml, ts,
				&wroteEntities, &err, entityCache, &nextBranchCache))
		{
			ok = false;
		}
		if (ok)
		{
			QSqlQuery q(*db);
			q.prepare(QStringLiteral(
				"INSERT INTO branch_state "
				"(branch_name, committed_seq, format_version, state_xml, canonical_sha256, "
				"asset_manifest_json, opaque_plugin_summary, dirty_since_save, updated_at_ms) "
				"VALUES (:b, :seq, :ver, :xml, :sha, :manifest, :opaque, :dirty, :ts) "
				"ON CONFLICT(branch_name) DO UPDATE SET "
				"committed_seq = excluded.committed_seq, "
				"format_version = excluded.format_version, "
				"state_xml = excluded.state_xml, "
				"canonical_sha256 = excluded.canonical_sha256, "
				"asset_manifest_json = excluded.asset_manifest_json, "
				"opaque_plugin_summary = excluded.opaque_plugin_summary, "
				"dirty_since_save = excluded.dirty_since_save, "
				"updated_at_ms = excluded.updated_at_ms;"));
			q.bindValue(QStringLiteral(":b"), op.branchName);
			q.bindValue(QStringLiteral(":seq"), op.seq);
			q.bindValue(QStringLiteral(":ver"), ProjectSchema::formatVersion());
			q.bindValue(QStringLiteral(":xml"), wroteEntities ? QByteArray("") : op.secondaryXml);
			q.bindValue(QStringLiteral(":sha"), workingShaLocal);
			q.bindValue(QStringLiteral(":manifest"), op.assetManifestJson);
			q.bindValue(QStringLiteral(":opaque"), op.opaqueSummary);
			q.bindValue(QStringLiteral(":dirty"), dirty ? 1 : 0);
			q.bindValue(QStringLiteral(":ts"), ts);
			if (!q.exec())
			{
				ok = false;
				err = q.lastError().text();
			}
		}
	}
	else if (op.kind == PendingOp::Kind::UpdateMeta)
	{
		ok = writeMeta(*db, QStringLiteral("canonical_project_path"), op.filePath, &err);
	}

	if (ok)
	{
		QSqlQuery hb(*db);
		hb.prepare(QStringLiteral("UPDATE instance_lock SET heartbeat_ms = :hb WHERE lock_id = 1;"));
		hb.bindValue(QStringLiteral(":hb"), now);
		hb.exec();
		if (!db->commit())
		{
			ok = false;
			err = db->lastError().text();
			if (entityCache)
			{
				entityCache->erase(op.branchName);
			}
		}
		else if (wroteEntities && entityCache)
		{
			(*entityCache)[op.branchName] = std::move(nextBranchCache);
		}
		if (ok && (op.kind == PendingOp::Kind::StateUpdate
			|| op.kind == PendingOp::Kind::RevertToSaved
			|| op.kind == PendingOp::Kind::AtomicBaselineAndState
			|| isEntityOp))
		{
			m_activeBranchHasEntities.store(wroteEntities, std::memory_order_release);
		}
		if (ok && reassembledXmlOut && !localReassembledXml.isEmpty())
		{
			*reassembledXmlOut = std::move(localReassembledXml);
		}
	}
	else
	{
		db->rollback();
		if (entityCache)
		{
			entityCache->erase(op.branchName);
		}
	}

	if (ok && computedDirtyOut)
	{
		*computedDirtyOut = dirty;
	}
	if (!ok && errorOut)
	{
		*errorOut = tr("Could not persist working state: %1").arg(err);
	}
	return ok;
}

void ProjectWorkingState::emitStatusSnapshot()
{
	emit statusChanged(status());
}

void ProjectWorkingState::releaseProcessLock()
{
	std::lock_guard<std::mutex> lock(m_mutex);
	if (!m_holdsProcessLock)
	{
		return;
	}
	const QString lockKey = normalizeStoreKey(m_storeFilePath);
	std::lock_guard<std::mutex> procLock(g_activeLocksMutex);
	g_activeStoreLocks.remove(lockKey);
	m_holdsProcessLock = false;
}

QString ProjectWorkingState::readMetaValue(const QString& key) const
{
	QString dbPath;
	{
		std::lock_guard<std::mutex> lock(m_mutex);
		dbPath = m_storeFilePath;
	}
	if (dbPath.isEmpty())
	{
		return {};
	}
	QString value;
	const QString conn = uniqueConnectionName("mxm_ws_meta");
	{
		QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), conn);
		db.setDatabaseName(dbPath);
		if (db.open())
		{
			value = readMeta(db, key);
			db.close();
		}
	}
	QSqlDatabase::removeDatabase(conn);
	return value;
}

QByteArray ProjectWorkingState::readCurrentWorkingXml() const
{
	std::lock_guard<std::mutex> lock(m_mutex);
	return m_latestWorkingXml;
}

void markWorkingEntityDirty(const QString& entityKey)
{
	if (entityKey.isEmpty() || shouldSkipDirtyMark())
	{
		return;
	}
	std::lock_guard<std::mutex> lock(g_dirtyEntitiesMutex);
	if (!g_dirtyFullSnapshotRequired)
	{
		g_dirtyEntityKeys.insert(entityKey);
	}
}

void markWorkingStateFullDirty()
{
	if (shouldSkipDirtyMark())
	{
		return;
	}
	std::lock_guard<std::mutex> lock(g_dirtyEntitiesMutex);
	g_dirtyFullSnapshotRequired = true;
	g_dirtyEntityKeys.clear();
}

void clearWorkingEntityDirty()
{
	std::lock_guard<std::mutex> lock(g_dirtyEntitiesMutex);
	g_dirtyFullSnapshotRequired = false;
	g_dirtyEntityKeys.clear();
}

DirtyWorkingEntities takeDirtyWorkingEntities()
{
	DirtyWorkingEntities out;
	std::lock_guard<std::mutex> lock(g_dirtyEntitiesMutex);
	out.fullSnapshotRequired = g_dirtyFullSnapshotRequired;
	if (!g_dirtyFullSnapshotRequired && !g_dirtyEntityKeys.isEmpty())
	{
		out.entityKeys = g_dirtyEntityKeys.values();
		out.entityKeys.sort();
	}
	g_dirtyFullSnapshotRequired = false;
	g_dirtyEntityKeys.clear();
	return out;
}

} // namespace mxm
