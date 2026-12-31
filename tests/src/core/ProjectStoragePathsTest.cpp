/*
 * ProjectStoragePathsTest.cpp - unit tests for platform-standard app-data
 *                               project history & working-state storage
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

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QTest>

#include <git2.h>

#include "ConfigManager.h"
#include "Engine.h"
#include "ProjectHistoryService.h"
#include "ProjectStoragePaths.h"
#include "ProjectWorkingState.h"

namespace
{

QByteArray makeProjectXml(int bpm, const QString& trackName)
{
	const QString xml = QStringLiteral(
		"<?xml version=\"1.0\"?>\n"
		"<lmms-project version=\"31\" type=\"song\" creator=\"MXM\" creatorversion=\"1.0\">\n"
		"  <head bpm=\"%1\" timesig_numerator=\"4\" timesig_denominator=\"4\" mastervol=\"100\" masterpitch=\"0\"/>\n"
		"  <song>\n"
		"    <trackcontainer type=\"song\">\n"
		"      <track type=\"0\" name=\"%2\">\n"
		"        <instrumenttrack/>\n"
		"        <midiclip pos=\"0\" len=\"192\"/>\n"
		"      </track>\n"
		"    </trackcontainer>\n"
		"    <mixer/>\n"
		"  </song>\n"
		"</lmms-project>\n")
		.arg(bpm)
		.arg(trackName);
	return xml.toUtf8();
}

void writeFile(const QString& path, const QByteArray& bytes)
{
	const QFileInfo fi(path);
	QVERIFY(QDir().mkpath(fi.absolutePath()));
	QFile f(path);
	QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
	QCOMPARE(f.write(bytes), static_cast<qint64>(bytes.size()));
	f.close();
}

QByteArray readFileBytes(const QString& path)
{
	QFile f(path);
	if (!f.open(QIODevice::ReadOnly))
	{
		return {};
	}
	return f.readAll();
}

void createLegacyGitHistoryRepo(const QString& legacyRepoPath, const QByteArray& xml, const QString& label)
{
	git_libgit2_init();
	QVERIFY(QDir().mkpath(legacyRepoPath));

	git_repository_init_options opts = GIT_REPOSITORY_INIT_OPTIONS_INIT;
	opts.flags = GIT_REPOSITORY_INIT_MKPATH;
	opts.initial_head = "main";

	git_repository* repo = nullptr;
	const QByteArray repoUtf8 = QDir::cleanPath(legacyRepoPath).toUtf8();
	QCOMPARE(git_repository_init_ext(&repo, repoUtf8.constData(), &opts), 0);

	writeFile(QDir(legacyRepoPath).filePath(QStringLiteral("project.mmp")), xml);
	const QJsonObject meta{
		{QStringLiteral("label"), label},
		{QStringLiteral("description"), QStringLiteral("Legacy migrated version")},
		{QStringLiteral("variationName"), QStringLiteral("Main")},
		{QStringLiteral("createdAtMs"), 1700000000000LL},
		{QStringLiteral("isAutoCheckpoint"), false},
		{QStringLiteral("versionNumber"), 1},
		{QStringLiteral("isVersionBump"), true},
		{QStringLiteral("versionTitle"), QStringLiteral("Version 1")}
	};
	writeFile(
		QDir(legacyRepoPath).filePath(QStringLiteral("version-meta.json")),
		QJsonDocument(meta).toJson(QJsonDocument::Indented));
	writeFile(QDir(legacyRepoPath).filePath(QStringLiteral("asset-manifest.json")), QByteArray("{}"));

	git_index* index = nullptr;
	QCOMPARE(git_repository_index(&index, repo), 0);
	QCOMPARE(git_index_add_bypath(index, "project.mmp"), 0);
	QCOMPARE(git_index_add_bypath(index, "version-meta.json"), 0);
	QCOMPARE(git_index_add_bypath(index, "asset-manifest.json"), 0);
	QCOMPARE(git_index_write(index), 0);

	git_oid treeId{};
	QCOMPARE(git_index_write_tree(&treeId, index), 0);
	git_tree* tree = nullptr;
	QCOMPARE(git_tree_lookup(&tree, repo, &treeId), 0);

	git_signature* sig = nullptr;
	QCOMPARE(git_signature_now(&sig, "MXM Producer", "local@mxm.invalid"), 0);

	git_oid commitId{};
	QCOMPARE(git_commit_create_v(&commitId, repo, "HEAD", sig, sig, nullptr, label.toUtf8().constData(), tree, 0), 0);

	git_signature_free(sig);
	git_tree_free(tree);
	git_index_free(index);
	git_repository_free(repo);
}

void createLegacyWorkingStateDb(const QString& legacyDbPath, const QString& projectPath, const QByteArray& dirtyXml)
{
	const QFileInfo fi(legacyDbPath);
	QVERIFY(QDir().mkpath(fi.absolutePath()));

	const QString connName = QStringLiteral("legacy_ws_seed");
	{
		QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), connName);
		db.setDatabaseName(legacyDbPath);
		QVERIFY(db.open());

		QSqlQuery q(db);
		QVERIFY(q.exec(QStringLiteral("PRAGMA journal_mode=WAL;")));
		QVERIFY(q.exec(QStringLiteral(
			"CREATE TABLE meta (key TEXT PRIMARY KEY, value TEXT NOT NULL);")));
		QVERIFY(q.exec(QStringLiteral(
			"CREATE TABLE branch_state ("
			"  branch_name TEXT PRIMARY KEY,"
			"  committed_seq INTEGER NOT NULL,"
			"  format_version INTEGER NOT NULL,"
			"  state_xml BLOB NOT NULL,"
			"  canonical_sha256 TEXT NOT NULL,"
			"  asset_manifest_json BLOB,"
			"  opaque_plugin_summary TEXT,"
			"  dirty_since_save INTEGER NOT NULL,"
			"  updated_at_ms INTEGER NOT NULL"
			");")));
		QVERIFY(q.exec(QStringLiteral(
			"CREATE TABLE instance_lock ("
			"  lock_id INTEGER PRIMARY KEY CHECK(lock_id = 1),"
			"  pid INTEGER NOT NULL, host TEXT NOT NULL,"
			"  acquired_at_ms INTEGER NOT NULL, heartbeat_ms INTEGER NOT NULL"
			");")));
		QVERIFY(q.exec(QStringLiteral(
			"CREATE TABLE working_objects ("
			"  branch_name TEXT NOT NULL, entity_key TEXT NOT NULL,"
			"  kind TEXT NOT NULL, sort_order INTEGER NOT NULL,"
			"  payload_blob BLOB NOT NULL, sha256 TEXT NOT NULL,"
			"  updated_at_ms INTEGER NOT NULL,"
			"  PRIMARY KEY (branch_name, entity_key)"
			");")));

		QSqlQuery metaQ(db);
		metaQ.prepare(QStringLiteral("INSERT INTO meta (key, value) VALUES (:k, :v);"));
		metaQ.bindValue(QStringLiteral(":k"), QStringLiteral("active_branch"));
		metaQ.bindValue(QStringLiteral(":v"), QStringLiteral("main"));
		QVERIFY(metaQ.exec());
		metaQ.bindValue(QStringLiteral(":k"), QStringLiteral("canonical_project_path"));
		metaQ.bindValue(QStringLiteral(":v"), projectPath);
		QVERIFY(metaQ.exec());

		QSqlQuery stateQ(db);
		stateQ.prepare(QStringLiteral(
			"INSERT INTO branch_state "
			"(branch_name, committed_seq, format_version, state_xml, canonical_sha256, "
			" asset_manifest_json, opaque_plugin_summary, dirty_since_save, updated_at_ms) "
			"VALUES ('main', 3, 31, :xml, 'abc', '', '', 1, 1700000005000);"));
		stateQ.bindValue(QStringLiteral(":xml"), dirtyXml);
		QVERIFY(stateQ.exec());

		// Leave database open with WAL mode active without explicit truncate to simulate
		// a legacy DB with WAL/SHM sidecars.
		db.close();
	}
	QSqlDatabase::removeDatabase(connName);
}

} // namespace

class ProjectStoragePathsTest : public QObject
{
	Q_OBJECT

private slots:
	void initTestCase()
	{
		mxm::Engine::init(true);
	}

	void cleanupTestCase()
	{
		mxm::ProjectStoragePaths::setDataRootOverride({});
		mxm::Engine::destroy();
	}

	void pathResolutionIsIndependentOfWorkingDir()
	{
		QTemporaryDir appData;
		QTemporaryDir projectDir;
		QTemporaryDir workingDirA;
		QTemporaryDir workingDirB;
		QVERIFY(appData.isValid() && projectDir.isValid() && workingDirA.isValid() && workingDirB.isValid());

		mxm::ProjectStoragePaths::ScopedDataRootOverride guard(appData.path());

		const QString projectPath = projectDir.filePath(QStringLiteral("MySong.mmp"));
		writeFile(projectPath, makeProjectXml(120, QStringLiteral("Kick")));

		const QString prevWorkingDir = mxm::ConfigManager::inst()->workingDir();
		mxm::ConfigManager::inst()->setWorkingDir(workingDirA.path());

		const QString storeA = mxm::ProjectWorkingState::storePathForProject(projectPath);
		const QString histA = mxm::ProjectHistoryService::repositoryPathForProject(projectPath);

		mxm::ConfigManager::inst()->setWorkingDir(workingDirB.path());
		const QString storeB = mxm::ProjectWorkingState::storePathForProject(projectPath);
		const QString histB = mxm::ProjectHistoryService::repositoryPathForProject(projectPath);

		mxm::ConfigManager::inst()->setWorkingDir(prevWorkingDir);

		QCOMPARE(storeA, storeB);
		QCOMPARE(histA, histB);
		QVERIFY(storeA.startsWith(mxm::ProjectStoragePaths::projectHistoryRoot()));
		QVERIFY(histA.startsWith(mxm::ProjectStoragePaths::projectHistoryRoot()));
		QVERIFY(!storeA.startsWith(workingDirA.path()));
		QVERIFY(!storeA.startsWith(workingDirB.path()));
		QVERIFY(!histA.startsWith(projectDir.path()));
		QVERIFY(storeA.contains(QStringLiteral("MySong")));
		QVERIFY(histA.contains(QStringLiteral("MySong")));
		QVERIFY(storeA.endsWith(QStringLiteral("/working-state.sqlite")));
		QVERIFY(histA.endsWith(QStringLiteral("/history")));
		QCOMPARE(QFileInfo(storeA).absolutePath(), QFileInfo(histA).absolutePath());
	}

	void sanitizeDirectoryNamesHandlesSpecialAndReservedNames()
	{
		QCOMPARE(mxm::ProjectStoragePaths::sanitizeDirectoryName(QStringLiteral("Crunk(Demo)")),
			QStringLiteral("Crunk(Demo)"));
		QCOMPARE(mxm::ProjectStoragePaths::sanitizeDirectoryName(QStringLiteral("CON")),
			QStringLiteral("CON_project"));
		QCOMPARE(mxm::ProjectStoragePaths::sanitizeDirectoryName(QStringLiteral("nul.mmp")),
			QStringLiteral("nul.mmp_project"));
		QCOMPARE(mxm::ProjectStoragePaths::sanitizeDirectoryName(QStringLiteral("Bad:Name*?<>|\"/\\..  ")),
			QStringLiteral("Bad_Name________"));
		QCOMPARE(mxm::ProjectStoragePaths::sanitizeDirectoryName(QStringLiteral("   ...")),
			QStringLiteral("Project"));
		const QString longName = QString(200, QLatin1Char('A'));
		QVERIFY(mxm::ProjectStoragePaths::sanitizeDirectoryName(longName, 80).size() <= 80);
	}

	void identicalBasenamesDisambiguateAndRecoverFromCorruptRegistry()
	{
		QTemporaryDir appData;
		QTemporaryDir root;
		QVERIFY(appData.isValid() && root.isValid());
		mxm::ProjectStoragePaths::ScopedDataRootOverride guard(appData.path());

		const QString projA = root.filePath(QStringLiteral("AlbumOne/Track.mmp"));
		const QString projB = root.filePath(QStringLiteral("AlbumTwo/Track.mmp"));
		const QString projC = root.filePath(QStringLiteral("Other/AlbumTwo/Track.mmp"));
		writeFile(projA, makeProjectXml(110, QStringLiteral("TrackA")));
		writeFile(projB, makeProjectXml(120, QStringLiteral("TrackB")));
		writeFile(projC, makeProjectXml(130, QStringLiteral("TrackC")));

		QString err;
		const auto locA = mxm::ProjectStoragePaths::resolveForProject(projA, {}, &err);
		QVERIFY2(locA.isValid(), qPrintable(err));
		const auto locB = mxm::ProjectStoragePaths::resolveForProject(projB, {}, &err);
		QVERIFY2(locB.isValid(), qPrintable(err));
		const auto locC = mxm::ProjectStoragePaths::resolveForProject(projC, {}, &err);
		QVERIFY2(locC.isValid(), qPrintable(err));

		QVERIFY(locA.projectDir != locB.projectDir);
		QVERIFY(locA.projectDir != locC.projectDir);
		QVERIFY(locB.projectDir != locC.projectDir);
		QCOMPARE(locA.directoryName, QStringLiteral("Track"));
		QVERIFY(locB.directoryName.contains(QStringLiteral("AlbumTwo")));
		QVERIFY(locC.directoryName.contains(QStringLiteral("AlbumTwo")));

		// Reopening always returns the exact same directory.
		QCOMPARE(mxm::ProjectStoragePaths::resolveForProject(projA).projectDir, locA.projectDir);
		QCOMPARE(mxm::ProjectStoragePaths::resolveForProject(projB).projectDir, locB.projectDir);
		QCOMPARE(mxm::ProjectStoragePaths::resolveForProject(projC).projectDir, locC.projectDir);

		// Corrupt registry.json and verify recovery via project-identity.json files.
		writeFile(mxm::ProjectStoragePaths::registryFilePath(), QByteArray("{corrupt json!"));
		QCOMPARE(mxm::ProjectStoragePaths::resolveForProject(projA).projectDir, locA.projectDir);
		QCOMPARE(mxm::ProjectStoragePaths::resolveForProject(projB).projectDir, locB.projectDir);
		QCOMPARE(mxm::ProjectStoragePaths::resolveForProject(projC).projectDir, locC.projectDir);
	}

	void commitPreviewedLocationMaterializesExactPreview()
	{
		QTemporaryDir appData;
		QTemporaryDir root;
		QVERIFY(appData.isValid() && root.isValid());
		mxm::ProjectStoragePaths::ScopedDataRootOverride guard(appData.path());

		const QString projectPath = root.filePath(QStringLiteral("Folder/Track.mmp"));
		writeFile(projectPath, makeProjectXml(120, QStringLiteral("Track")));

		const auto preview = mxm::ProjectStoragePaths::resolveReadOnlyLookup(projectPath);
		QVERIFY(preview.isValid());
		QVERIFY(!QFileInfo::exists(preview.projectDir));

		QString err;
		const auto committed = mxm::ProjectStoragePaths::commitPreviewedLocation(projectPath, preview, {}, &err);
		QVERIFY2(committed.isValid(), qPrintable(err));
		QCOMPARE(committed.directoryName, preview.directoryName);
		QCOMPARE(committed.normalizedKey, preview.normalizedKey);
		QCOMPARE(committed.projectDir, preview.projectDir);
		QCOMPARE(committed.historyDir, preview.historyDir);
		QCOMPARE(committed.identityFile, preview.identityFile);
		QVERIFY(QFileInfo::exists(preview.projectDir));
		QVERIFY(QFileInfo::exists(preview.identityFile));
		QCOMPARE(mxm::ProjectStoragePaths::resolveForProject(projectPath).projectDir, preview.projectDir);
	}

	void commitPreviewedLocationRejectsStalePreviewWithoutSideEffects()
	{
		QTemporaryDir appData;
		QTemporaryDir root;
		QVERIFY(appData.isValid() && root.isValid());
		mxm::ProjectStoragePaths::ScopedDataRootOverride guard(appData.path());

		const QString projA = root.filePath(QStringLiteral("FolderA/Track.mmp"));
		const QString projB = root.filePath(QStringLiteral("FolderB/Track.mmp"));
		writeFile(projA, makeProjectXml(120, QStringLiteral("TrackA")));
		writeFile(projB, makeProjectXml(121, QStringLiteral("TrackB")));

		const auto previewA = mxm::ProjectStoragePaths::resolveReadOnlyLookup(projA);
		QVERIFY(previewA.isValid());
		QCOMPARE(previewA.directoryName, QStringLiteral("Track"));
		QVERIFY(!QFileInfo::exists(previewA.projectDir));

		// Concurrent resolution of another project claims the previewed directory.
		QString resolveErr;
		const auto locB = mxm::ProjectStoragePaths::resolveForProject(projB, {}, &resolveErr);
		QVERIFY2(locB.isValid(), qPrintable(resolveErr));
		QCOMPARE(locB.directoryName, previewA.directoryName);
		QCOMPARE(locB.projectDir, previewA.projectDir);

		const QString registryPath = mxm::ProjectStoragePaths::registryFilePath();
		const QByteArray registryBefore = readFileBytes(registryPath);
		const QByteArray identityBBefore = readFileBytes(locB.identityFile);
		QVERIFY(!registryBefore.isEmpty());
		QVERIFY(!identityBBefore.isEmpty());
		const QString historyRoot = mxm::ProjectStoragePaths::projectHistoryRoot();
		const QStringList rootEntriesBefore = QDir(historyRoot).entryList(
			QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System,
			QDir::Name);

		QString commitErr;
		const auto committedA = mxm::ProjectStoragePaths::commitPreviewedLocation(projA, previewA, {}, &commitErr);
		QVERIFY(!committedA.isValid());
		QVERIFY(!commitErr.isEmpty());

		QCOMPARE(readFileBytes(registryPath), registryBefore);
		QCOMPARE(readFileBytes(locB.identityFile), identityBBefore);
		const QStringList rootEntriesAfter = QDir(historyRoot).entryList(
			QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System,
			QDir::Name);
		QCOMPARE(rootEntriesAfter, rootEntriesBefore);

		// No fresh directory was allocated or created for A on the failed commit.
		const auto locAAfter = mxm::ProjectStoragePaths::resolveReadOnlyLookup(projA);
		QVERIFY(locAAfter.directoryName != previewA.directoryName);
		QVERIFY(!QFileInfo::exists(locAAfter.projectDir));
	}

	void readOnlyProjectDirectoryAndBundledDemoSucceedWithoutSidecars()
	{
		QTemporaryDir appData;
		QTemporaryDir roContainer;
		QVERIFY(appData.isValid() && roContainer.isValid());
		mxm::ProjectStoragePaths::ScopedDataRootOverride guard(appData.path());

		const QString roDirPath = roContainer.filePath(QStringLiteral("Factory"));
		QVERIFY(QDir().mkpath(roDirPath));
		const QString roProjectPath = QDir(roDirPath).filePath(QStringLiteral("Crunk(Demo).mmp"));
		const QByteArray xml = makeProjectXml(125, QStringLiteral("Synth"));
		writeFile(roProjectPath, xml);

		QFile roFile(roProjectPath);
		roFile.setPermissions(QFileDevice::ReadOwner | QFileDevice::ReadGroup | QFileDevice::ReadOther);
		QFile dirHandle(roDirPath);
		dirHandle.setPermissions(
			QFileDevice::ReadOwner | QFileDevice::ExeOwner
			| QFileDevice::ReadGroup | QFileDevice::ExeGroup
			| QFileDevice::ReadOther | QFileDevice::ExeOther);

		auto restorePerms = [&]() {
			dirHandle.setPermissions(
				QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner);
			roFile.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
		};

		mxm::ProjectWorkingState ws;
		const QString storePath = mxm::ProjectWorkingState::storePathForProject(roProjectPath);
		QString err;
		const bool wsOk = ws.open(storePath, roProjectPath, &err);
		QVERIFY2(wsOk, qPrintable(err));
		QVERIFY(ws.setSavedBaseline(xml, roProjectPath, 1000));

		mxm::ProjectHistoryService history;
		const bool histOk = history.ensureInitialized(roProjectPath, xml, &ws, &err);
		QVERIFY2(histOk, qPrintable(err));
		QVERIFY(history.isInitialized());

		// No sidecars created alongside the read-only project file.
		QVERIFY(!QFileInfo::exists(QDir(roDirPath).filePath(QStringLiteral(".mxm-history"))));
		QVERIFY(!QFileInfo::exists(roProjectPath + QStringLiteral(".sqlite")));
		QVERIFY(history.historyRepositoryPath().startsWith(appData.path()));
		QVERIFY(storePath.startsWith(appData.path()));

		ws.close();
		restorePerms();
	}

	void migratesLegacyHistoryAndWorkingStateIncludingInterruptedAttempts()
	{
		QTemporaryDir appData;
		QTemporaryDir projDir;
		QTemporaryDir legacyWsDir;
		QVERIFY(appData.isValid() && projDir.isValid() && legacyWsDir.isValid());
		mxm::ProjectStoragePaths::ScopedDataRootOverride guard(appData.path());

		const QString projectPath = projDir.filePath(QStringLiteral("LegacyBeat.mmp"));
		const QByteArray savedXml = makeProjectXml(118, QStringLiteral("OldDrums"));
		const QByteArray dirtyXml = makeProjectXml(136, QStringLiteral("RecoveredLead"));
		writeFile(projectPath, savedXml);

		// Create legacy adjacent .mxm-history/<slug>-<hash> repo.
		const QString legacyRepoPath = mxm::ProjectStoragePaths::legacyHistoryPathForProject(projectPath);
		createLegacyGitHistoryRepo(legacyRepoPath, savedXml, QStringLiteral("Legacy V1"));

		// Create legacy hashed working-state DB.
		const QString legacyDbPath = mxm::ProjectStoragePaths::legacyWorkingStatePathForProject(
			projectPath, legacyWsDir.path());
		createLegacyWorkingStateDb(legacyDbPath, projectPath, dirtyXml);

		// Resolve target and plant stale .migrating leftovers to simulate interrupted prior migration.
		const auto target = mxm::ProjectStoragePaths::resolveForProject(projectPath);
		QVERIFY(target.isValid());
		writeFile(target.projectDir + QStringLiteral("/history.migrating/stale.txt"), QByteArray("junk"));
		writeFile(target.workingStateFile + QStringLiteral(".migrating"), QByteArray("corrupt partial"));

		const auto mig = mxm::ProjectStoragePaths::migrateLegacyStorageIfNeeded(
			projectPath, target, {}, legacyWsDir.path());
		QVERIFY2(mig.ok, qPrintable(mig.developerDiagnostic));
		QVERIFY(mig.migratedHistory);
		QVERIFY(mig.migratedWorkingState);
		QVERIFY(!QFileInfo::exists(target.projectDir + QStringLiteral("/history.migrating")));
		QVERIFY(!QFileInfo::exists(target.workingStateFile + QStringLiteral(".migrating")));

		// Legacy repo remains intact (non-destructive) and got a migrated marker.
		QVERIFY(QFileInfo::exists(QDir(legacyRepoPath).filePath(QStringLiteral(".git"))));
		QVERIFY(QFileInfo::exists(QDir(legacyRepoPath).filePath(QStringLiteral(".mxm-migrated"))));

		// New history opens cleanly with migrated version intact.
		mxm::ProjectHistoryService history;
		QString err;
		QVERIFY2(history.openHistory(projectPath, &err), qPrintable(err));
		const auto versions = history.listVersions();
		QCOMPARE(static_cast<int>(versions.size()), 1);
		QCOMPARE(versions[0].label, QStringLiteral("Legacy V1"));

		// New working-state database preserves dirty recovery state.
		mxm::ProjectWorkingState ws;
		QVERIFY2(ws.open(target.workingStateFile, projectPath, &err), qPrintable(err));
		const auto snap = ws.readBranchSnapshot();
		QVERIFY(snap.has_value());
		QVERIFY(snap->dirtySinceSave);
		QVERIFY(snap->stateXml.contains("RecoveredLead"));
		ws.close();
	}

	void saveAsRenameAndUnsavedSessionLifecycle()
	{
		QTemporaryDir appData;
		QTemporaryDir projDir;
		QVERIFY(appData.isValid() && projDir.isValid());
		mxm::ProjectStoragePaths::ScopedDataRootOverride guard(appData.path());

		const QString origPath = projDir.filePath(QStringLiteral("Original.mmp"));
		const QString saveAsPath = projDir.filePath(QStringLiteral("Copy.mmp"));
		const QString renamedPath = projDir.filePath(QStringLiteral("Renamed.mmp"));
		const QByteArray xml = makeProjectXml(122, QStringLiteral("Bass"));
		writeFile(origPath, xml);

		const auto origLoc = mxm::ProjectStoragePaths::resolveForProject(origPath);
		QVERIFY(origLoc.isValid());

		// Save As / Copy allocates a new distinct directory and leaves original untouched.
		const auto copyLoc = mxm::ProjectStoragePaths::rebindProjectPath(origPath, saveAsPath, true);
		QVERIFY(copyLoc.isValid());
		QVERIFY(copyLoc.projectDir != origLoc.projectDir);
		QCOMPARE(mxm::ProjectStoragePaths::resolveForProject(origPath).projectDir, origLoc.projectDir);

		// Move / Rename re-keys existing directory in place.
		const auto renamedLoc = mxm::ProjectStoragePaths::rebindProjectPath(origPath, renamedPath, false);
		QVERIFY(renamedLoc.isValid());
		QCOMPARE(renamedLoc.projectDir, origLoc.projectDir);
		QCOMPARE(mxm::ProjectStoragePaths::resolveForProject(renamedPath).projectDir, origLoc.projectDir);

		// Unsaved session creates readable folder under Unsaved/ and is discovered by recovery.
		const QString unsavedStore = mxm::ProjectWorkingState::createEphemeralStorePath();
		QVERIFY(unsavedStore.startsWith(mxm::ProjectStoragePaths::unsavedProjectsRoot()));
		QVERIFY(unsavedStore.endsWith(QStringLiteral("/working-state.sqlite")));
		{
			mxm::ProjectWorkingState ws;
			QString err;
			QVERIFY2(ws.open(unsavedStore, {}, &err), qPrintable(err));
			QVERIFY(ws.waitForSequence(ws.enqueueStateUpdate(xml)));
			ws.close();
		}
		const auto rec = mxm::ProjectWorkingState::findLatestRecoverableState();
		QVERIFY(rec.has_value());
		QCOMPARE(rec->storePath, unsavedStore);
		mxm::ProjectWorkingState::removeStoreFiles(unsavedStore);
	}

	void unwritableAppDataReportsActionableMxmError()
	{
		QTemporaryDir tmp;
		QVERIFY(tmp.isValid());
		// Create a regular file where the app-data root directory is expected so mkpath fails
		// reliably even when running under root in containers.
		const QString blockerFile = tmp.filePath(QStringLiteral("not-a-dir"));
		writeFile(blockerFile, QByteArray("blocker"));

		mxm::ProjectStoragePaths::ScopedDataRootOverride guard(blockerFile);
		const QString projectPath = tmp.filePath(QStringLiteral("Blocked.mmp"));
		writeFile(projectPath, makeProjectXml(120, QStringLiteral("Pad")));

		QString err;
		const auto loc = mxm::ProjectStoragePaths::resolveForProject(projectPath, {}, &err);
		QVERIFY(!loc.isValid());
		QVERIFY(!err.isEmpty());
		QVERIFY(!mxm::ProjectHistoryService::containsForbiddenVcsTerms(err));
		QVERIFY(err.contains(QStringLiteral("Project History")));
		QVERIFY(err.contains(QStringLiteral("permissions")));

		mxm::ProjectHistoryService history;
		QString histErr;
		QVERIFY(!history.initializeHistory(projectPath, makeProjectXml(120, QStringLiteral("Pad")), nullptr, &histErr));
		QVERIFY(!histErr.isEmpty());
		QVERIFY(!mxm::ProjectHistoryService::containsForbiddenVcsTerms(histErr));
	}
};

QTEST_GUILESS_MAIN(ProjectStoragePathsTest)
#include "ProjectStoragePathsTest.moc"
