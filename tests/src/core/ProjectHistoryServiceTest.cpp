/*
 * ProjectHistoryServiceTest.cpp - unit tests for producer-friendly Git-backed
 *                                 ProjectHistoryService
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
#include <QProcess>
#include <QTemporaryDir>
#include <QTest>

#include "ProjectHistoryService.h"
#include "ProjectStoragePaths.h"
#include "ProjectWorkingState.h"

namespace
{

QByteArray makeProjectXml(int bpm,
	const QString& trackName,
	int clipCount = 1,
	const QString& samplePath = {},
	const QString& opaqueChunk = {})
{
	QString xml = QStringLiteral(
		"<?xml version=\"1.0\"?>\n"
		"<lmms-project version=\"31\" type=\"song\" creator=\"MXM\" creatorversion=\"1.0\">\n"
		"  <head bpm=\"%1\" timesig_numerator=\"4\" timesig_denominator=\"4\" mastervol=\"100\" masterpitch=\"0\"/>\n"
		"  <song>\n"
		"    <trackcontainer type=\"song\">\n"
		"      <track type=\"0\" name=\"%2\">\n"
		"        <instrumenttrack/>\n")
		.arg(bpm)
		.arg(trackName);

	for (int i = 0; i < clipCount; ++i)
	{
		xml += QStringLiteral("        <midiclip pos=\"%1\" len=\"192\"/>\n").arg(i * 192);
	}
	xml += QStringLiteral("      </track>\n");

	if (!samplePath.isEmpty())
	{
		xml += QStringLiteral(
			"      <track type=\"2\" name=\"Audio\">\n"
			"        <sampletrack/>\n"
			"        <sampleclip pos=\"0\" len=\"192\" src=\"%1\"/>\n"
			"      </track>\n").arg(samplePath);
	}

	if (!opaqueChunk.isEmpty())
	{
		xml += QStringLiteral(
			"      <track type=\"0\" name=\"Synth\">\n"
			"        <instrumenttrack>\n"
			"          <instrument name=\"vestige\">\n"
			"            <vestige chunk=\"%1\"/>\n"
			"          </instrument>\n"
			"        </instrumenttrack>\n"
			"      </track>\n").arg(opaqueChunk);
	}

	xml += QStringLiteral(
		"    </trackcontainer>\n"
		"    <mixer/>\n"
		"  </song>\n"
		"</lmms-project>\n");
	return xml.toUtf8();
}

void writeRawFile(const QString& path, const QByteArray& content)
{
	QFile f(path);
	QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
	QCOMPARE(f.write(content), static_cast<qint64>(content.size()));
	f.close();
}

QByteArray readRawFile(const QString& path)
{
	QFile f(path);
	if (!f.open(QIODevice::ReadOnly))
	{
		return {};
	}
	return f.readAll();
}

QString runRawGit(const QString& repoPath, const QStringList& args, int* exitCodeOut = nullptr)
{
	QProcess proc;
	proc.setWorkingDirectory(repoPath);
	QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
	env.insert(QStringLiteral("LC_ALL"), QStringLiteral("C"));
	env.insert(QStringLiteral("GIT_TERMINAL_PROMPT"), QStringLiteral("0"));
	proc.setProcessEnvironment(env);
	QStringList fullArgs = {QStringLiteral("-c"), QStringLiteral("safe.directory=*")};
	fullArgs.append(args);
	proc.start(QStringLiteral("git"), fullArgs);
	if (!proc.waitForStarted(30000) || !proc.waitForFinished(30000))
	{
		if (exitCodeOut)
		{
			*exitCodeOut = -1;
		}
		return {};
	}
	if (exitCodeOut)
	{
		*exitCodeOut = proc.exitCode();
	}
	return QString::fromUtf8(proc.readAllStandardOutput()).trimmed();
}

} // namespace

class ProjectHistoryServiceTest : public QObject
{
	Q_OBJECT

	QTemporaryDir m_appDataRoot;

private slots:
	void initTestCase()
	{
		QVERIFY(m_appDataRoot.isValid());
		mxm::ProjectStoragePaths::setDataRootOverride(m_appDataRoot.path());
	}

	void cleanupTestCase()
	{
		mxm::ProjectStoragePaths::setDataRootOverride({});
	}

	void initializeCreateVersionsAndVerifyStandardGitRepo()
	{
		QTemporaryDir tmp;
		QVERIFY(tmp.isValid());

		const QString projectPath = tmp.filePath(QStringLiteral("demo.mmp"));
		const QByteArray v1Xml = makeProjectXml(120, QStringLiteral("Drums"), 1);
		writeRawFile(projectPath, v1Xml);

		mxm::ProjectWorkingState ws;
		const QString storePath = mxm::ProjectWorkingState::storePathForProject(projectPath, tmp.path());
		QString err;
		QVERIFY2(ws.open(storePath, projectPath, &err), qPrintable(err));
		QVERIFY(ws.setSavedBaseline(v1Xml, projectPath, 1000));

		mxm::ProjectHistoryService history;
		QVERIFY2(history.initializeHistory(projectPath, v1Xml, &ws, &err), qPrintable(err));
		QVERIFY(history.isInitialized());

		const QString repoPath = history.historyRepositoryPath();
		QVERIFY(QFileInfo::exists(QDir(repoPath).filePath(QStringLiteral(".git"))));

		// Create two named versions without overwriting canonical project file.
		const QByteArray v2Xml = makeProjectXml(128, QStringLiteral("Drums"), 2);
		QVERIFY(ws.waitForSequence(ws.enqueueStateUpdate(v2Xml)));
		const auto r2 = history.createVersion(
			QStringLiteral("Faster chorus"),
			QStringLiteral("Bumped tempo to 128"),
			ws,
			tmp.path());
		QVERIFY2(r2.success, qPrintable(r2.userErrorMessage));

		const QByteArray v3Xml = makeProjectXml(132, QStringLiteral("Bass"), 3);
		QVERIFY(ws.waitForSequence(ws.enqueueStateUpdate(v3Xml)));
		const auto r3 = history.createVersion(
			QStringLiteral("Bass line pass"),
			QStringLiteral("Added third clip"),
			ws,
			tmp.path());
		QVERIFY2(r3.success, qPrintable(r3.userErrorMessage));

		// Chronological listing (newest first).
		const auto versions = history.listVersions();
		QCOMPARE(static_cast<int>(versions.size()), 3);
		QCOMPARE(versions[0].label, QStringLiteral("Bass line pass"));
		QVERIFY(versions[0].isCurrent);
		QCOMPARE(versions[1].label, QStringLiteral("Faster chorus"));
		QCOMPARE(versions[2].label, QStringLiteral("Initial version"));

		// Canonical .mmp file was never overwritten.
		QCOMPARE(readRawFile(projectPath), v1Xml);

		// Standard Git CLI succeeds on the underlying repository.
		int exitCode = -1;
		const QString gitLog = runRawGit(repoPath, {QStringLiteral("log"), QStringLiteral("--oneline")}, &exitCode);
		QCOMPARE(exitCode, 0);
		QCOMPARE(gitLog.split(QLatin1Char('\n'), Qt::SkipEmptyParts).size(), 3);

		const QString gitBranches = runRawGit(repoPath, {QStringLiteral("branch")}, &exitCode);
		QCOMPARE(exitCode, 0);
		QVERIFY(gitBranches.contains(QStringLiteral("main")));

		// .gitignore excludes live SQLite state and large audio binaries.
		const QString gitIgnore = QString::fromUtf8(readRawFile(QDir(repoPath).filePath(QStringLiteral(".gitignore"))));
		QVERIFY(gitIgnore.contains(QStringLiteral("*.mxmstate.sqlite")));
		QVERIFY(gitIgnore.contains(QStringLiteral("*.wav")));
	}

	void variationsPreserveWorkingStateAcrossSwitchAndRestart()
	{
		QTemporaryDir tmp;
		QVERIFY(tmp.isValid());

		const QString projectPath = tmp.filePath(QStringLiteral("var-demo.mmp"));
		const QByteArray initialXml = makeProjectXml(110, QStringLiteral("Keys"), 1);
		writeRawFile(projectPath, initialXml);
		const QString storePath = mxm::ProjectWorkingState::storePathForProject(projectPath, tmp.path());

		QString acousticBranch;
		QString clubBranch;
		const QByteArray acousticDraft = makeProjectXml(96, QStringLiteral("Acoustic Guitar"), 2);
		const QByteArray clubDraft = makeProjectXml(136, QStringLiteral("Club Kick"), 4);

		{
			mxm::ProjectWorkingState ws;
			QString err;
			QVERIFY2(ws.open(storePath, projectPath, &err), qPrintable(err));
			QVERIFY(ws.setSavedBaseline(initialXml, projectPath, 1000));

			mxm::ProjectHistoryService history;
			QVERIFY2(history.initializeHistory(projectPath, initialXml, &ws, &err), qPrintable(err));

			const auto v1 = history.createVariation(QStringLiteral("Acoustic Mix"), ws, tmp.path());
			QVERIFY2(v1.success, qPrintable(v1.userErrorMessage));
			acousticBranch = history.currentInternalBranchName();
			QCOMPARE(acousticBranch, QStringLiteral("variation/acoustic-mix"));
			QVERIFY(ws.waitForSequence(ws.enqueueStateUpdate(acousticDraft)));

			// Creating Club Edit inherits Acoustic Mix's unsaved acousticDraft,
			// while resetting Acoustic Mix back to its pre-edit saved state.
			const auto v2 = history.createVariation(QStringLiteral("Club Edit"), ws, tmp.path());
			QVERIFY2(v2.success, qPrintable(v2.userErrorMessage));
			QVERIFY(v2.restoredProjectXml.contains("Acoustic Guitar"));
			clubBranch = history.currentInternalBranchName();
			QCOMPARE(clubBranch, QStringLiteral("variation/club-edit"));
			QVERIFY(ws.waitForSequence(ws.enqueueStateUpdate(clubDraft)));

			// Switch back and forth.
			const auto backToAcoustic = history.switchVariation(QStringLiteral("Acoustic Mix"), ws, tmp.path());
			QVERIFY2(backToAcoustic.success, qPrintable(backToAcoustic.userErrorMessage));
			QVERIFY(!backToAcoustic.restoredProjectXml.contains("Acoustic Guitar"));
			// Make a fresh unsaved edit on Acoustic Mix to confirm switching preserves it.
			QVERIFY(ws.waitForSequence(ws.enqueueStateUpdate(acousticDraft)));

			const auto backToClub = history.switchVariation(QStringLiteral("Club Edit"), ws, tmp.path());
			QVERIFY2(backToClub.success, qPrintable(backToClub.userErrorMessage));
			QVERIFY(backToClub.restoredProjectXml.contains("Club Kick"));

			ws.close();
		}

		// Reopen both services and verify both variations retain unfinished working state.
		{
			mxm::ProjectWorkingState ws;
			QString err;
			QVERIFY2(ws.open(storePath, projectPath, &err), qPrintable(err));

			mxm::ProjectHistoryService history;
			QVERIFY2(history.openHistory(projectPath, &err), qPrintable(err));
			QCOMPARE(history.currentVariationName(), QStringLiteral("Club Edit"));

			const auto clubSnap = ws.readBranchSnapshot(clubBranch);
			QVERIFY(clubSnap.has_value());
			QVERIFY(clubSnap->stateXml.contains("Club Kick"));

			const auto switchAcoustic = history.switchVariation(QStringLiteral("Acoustic Mix"), ws, tmp.path());
			QVERIFY2(switchAcoustic.success, qPrintable(switchAcoustic.userErrorMessage));
			QVERIFY(switchAcoustic.restoredProjectXml.contains("Acoustic Guitar"));

			// Verify real Git branches exist.
			int exitCode = -1;
			const QString branches = runRawGit(
				history.historyRepositoryPath(),
				{QStringLiteral("branch"), QStringLiteral("--list")},
				&exitCode);
			QCOMPARE(exitCode, 0);
			QVERIFY(branches.contains(QStringLiteral("variation/acoustic-mix")));
			QVERIFY(branches.contains(QStringLiteral("variation/club-edit")));

			// Canonical .mmp was never overwritten.
			QCOMPARE(readRawFile(projectPath), initialXml);
		}
	}

	void safeRestoreWithCheckpointAndMissingAssets()
	{
		QTemporaryDir tmp;
		QVERIFY(tmp.isValid());

		const QString projectPath = tmp.filePath(QStringLiteral("restore-demo.mmp"));
		const QString samplePath = tmp.filePath(QStringLiteral("missing-vocal.wav"));
		writeRawFile(samplePath, QByteArray("RIFFtest"));

		const QByteArray v1Xml = makeProjectXml(120, QStringLiteral("Lead"), 1, samplePath);
		writeRawFile(projectPath, v1Xml);

		mxm::ProjectWorkingState ws;
		const QString storePath = mxm::ProjectWorkingState::storePathForProject(projectPath, tmp.path());
		QString err;
		QVERIFY2(ws.open(storePath, projectPath, &err), qPrintable(err));
		QVERIFY(ws.setSavedBaseline(v1Xml, projectPath, 1000));

		mxm::ProjectHistoryService history;
		QVERIFY2(history.initializeHistory(projectPath, v1Xml, &ws, &err), qPrintable(err));

		const auto initialList = history.listVersions();
		QCOMPARE(static_cast<int>(initialList.size()), 1);
		const QString v1Id = initialList[0].internalId;

		// Make unpublished edits and delete the referenced audio file.
		const QByteArray unsavedEdit = makeProjectXml(142, QStringLiteral("Unsaved Synth"), 3);
		QVERIFY(ws.waitForSequence(ws.enqueueStateUpdate(unsavedEdit)));
		QVERIFY(QFile::remove(samplePath));

		const auto restored = history.restoreVersion(v1Id, ws, tmp.path(), true);
		QVERIFY2(restored.success, qPrintable(restored.userErrorMessage));
		QVERIFY(restored.restoredProjectXml.contains("Lead"));
		QVERIFY(!restored.missingAssets.isEmpty());

		// Verify safety checkpoint preserved the unpublished edits.
		const auto afterList = history.listVersions();
		QVERIFY(afterList.size() >= 2);
		QVERIFY(afterList[0].isAutomaticCheckpoint);
		const auto ckptXml = history.inspectVersionXml(afterList[0].internalId);
		QVERIFY(ckptXml.has_value());
		QVERIFY(ckptXml->contains("Unsaved Synth"));

		// Canonical .mmp remains untouched.
		QCOMPARE(readRawFile(projectPath), v1Xml);
	}

	void failedRestoreClearsSuccessFieldsAndPreservesHistory()
	{
		QTemporaryDir tmp;
		QVERIFY(tmp.isValid());

		const QString projectPath = tmp.filePath(QStringLiteral("restore-fail.mmp"));
		const QString samplePath = tmp.filePath(QStringLiteral("missing-vocal.wav"));
		writeRawFile(samplePath, QByteArrayLiteral("RIFFtest"));
		const QByteArray v1Xml = makeProjectXml(120, QStringLiteral("Lead"), 1, samplePath);
		writeRawFile(projectPath, v1Xml);

		mxm::ProjectWorkingState ws;
		const QString storePath = mxm::ProjectWorkingState::storePathForProject(projectPath, tmp.path());
		QString err;
		QVERIFY2(ws.open(storePath, projectPath, &err), qPrintable(err));
		QVERIFY(ws.setSavedBaseline(v1Xml, projectPath, 1000));

		mxm::ProjectHistoryService history;
		QVERIFY2(history.initializeHistory(projectPath, v1Xml, &ws, &err), qPrintable(err));
		const auto initialList = history.listVersions();
		QCOMPARE(static_cast<int>(initialList.size()), 1);
		const QString v1Id = initialList[0].internalId;

		const QByteArray unsavedEdit = makeProjectXml(142, QStringLiteral("Unsaved Synth"), 3);
		QVERIFY(ws.waitForSequence(ws.enqueueStateUpdate(unsavedEdit)));
		QVERIFY(ws.flush());
		QVERIFY(QFile::remove(samplePath));

		// Force the provisional safety-checkpoint snapshot write to fail after the
		// preview has already produced success message and missingAssets.
		const QString repoProjectPath =
			QDir(history.historyRepositoryPath()).filePath(QStringLiteral("project.mmp"));
		QVERIFY(QFile::remove(repoProjectPath));
		QVERIFY(QDir().mkpath(repoProjectPath));

		const auto failed = history.restoreVersion(v1Id, ws, tmp.path(), true);
		QVERIFY(!failed.success);
		QVERIFY(failed.userMessage.isEmpty());
		QVERIFY(failed.missingAssets.isEmpty());
		QVERIFY(failed.restoredProjectXml.isEmpty());
		QVERIFY(!failed.userErrorMessage.isEmpty());

		// History and unpublished working edits remain intact.
		const auto afterList = history.listVersions();
		QCOMPARE(static_cast<int>(afterList.size()), 1);
		QCOMPARE(afterList[0].internalId, v1Id);
		const auto snap = ws.readBranchSnapshot();
		QVERIFY(snap.has_value());
		QVERIFY(snap->stateXml.contains("Unsaved Synth"));
		QCOMPARE(snap->dirtySinceSave, true);

		QDir(repoProjectPath).removeRecursively();
		ws.close();
	}

	void semanticComparisonProducesMusicalDiffs()
	{
		QTemporaryDir tmp;
		QVERIFY(tmp.isValid());

		const QString projectPath = tmp.filePath(QStringLiteral("compare-demo.mmp"));
		const QByteArray v1Xml = makeProjectXml(100, QStringLiteral("Drums"), 1, {}, QStringLiteral("patchA"));
		writeRawFile(projectPath, v1Xml);

		mxm::ProjectWorkingState ws;
		const QString storePath = mxm::ProjectWorkingState::storePathForProject(projectPath, tmp.path());
		QString err;
		QVERIFY2(ws.open(storePath, projectPath, &err), qPrintable(err));

		mxm::ProjectHistoryService history;
		QVERIFY2(history.initializeHistory(projectPath, v1Xml, &ws, &err), qPrintable(err));

		const QByteArray v2Xml = makeProjectXml(128, QStringLiteral("Drums"), 3, {}, QStringLiteral("patchB"));
		QVERIFY(ws.waitForSequence(ws.enqueueStateUpdate(v2Xml)));
		const auto r2 = history.createVersion(QStringLiteral("Updated arrangement"), QString(), ws, tmp.path());
		QVERIFY2(r2.success, qPrintable(r2.userErrorMessage));

		const auto versions = history.listVersions();
		QCOMPARE(static_cast<int>(versions.size()), 2);

		const auto cmp = history.compareVersions(versions[1].internalId, versions[0].internalId);
		QVERIFY2(cmp.success, qPrintable(cmp.userErrorMessage));
		QVERIFY(!cmp.identical);
		QVERIFY(!cmp.items.empty());
		QVERIFY(!mxm::ProjectHistoryService::containsForbiddenVcsTerms(cmp.summaryText));

		bool sawTempo = false;
		bool sawClips = false;
		bool sawPlugins = false;
		for (const auto& item : cmp.items)
		{
			QVERIFY(!mxm::ProjectHistoryService::containsForbiddenVcsTerms(item.category));
			QVERIFY(!mxm::ProjectHistoryService::containsForbiddenVcsTerms(item.subject));
			QVERIFY(!mxm::ProjectHistoryService::containsForbiddenVcsTerms(item.summary));
			if (item.category == QStringLiteral("Tempo & Timing")) { sawTempo = true; }
			if (item.category == QStringLiteral("Clips")) { sawClips = true; }
			if (item.category == QStringLiteral("Plugins & Sounds")) { sawPlugins = true; }
		}
		QVERIFY(sawTempo);
		QVERIFY(sawClips);
		QVERIFY(sawPlugins);
	}

	void strictZeroGitAbstractionAcrossSuccessAndErrors()
	{
		QVERIFY(mxm::ProjectHistoryService::containsForbiddenVcsTerms(QStringLiteral("git commit failed")));
		QVERIFY(mxm::ProjectHistoryService::containsForbiddenVcsTerms(QStringLiteral("Detached HEAD state")));
		QVERIFY(mxm::ProjectHistoryService::containsForbiddenVcsTerms(QStringLiteral("Cannot merge branch")));
		QVERIFY(mxm::ProjectHistoryService::containsForbiddenVcsTerms(QStringLiteral("Missing .git repository")));
		QVERIFY(mxm::ProjectHistoryService::containsForbiddenVcsTerms(QStringLiteral("Bad SHA hash ref")));
		QVERIFY(!mxm::ProjectHistoryService::containsForbiddenVcsTerms(QStringLiteral("Saved version in variation Main.")));

		// Translated backend errors must never leak VCS terms.
		const QStringList rawErrors = {
			QStringLiteral("fatal: A branch named 'foo' already exists"),
			QStringLiteral("error: unable to create '/tmp/.git/index.lock': Permission denied"),
			QStringLiteral("fatal: bad revision 'HEAD~99'"),
			QStringLiteral("fatal: not a git repository"),
			QStringLiteral("error: failed to start git")
		};
		for (const QString& raw : rawErrors)
		{
			const QString translated = mxm::ProjectHistoryService::translateBackendError(QStringLiteral("variation"), raw);
			QVERIFY(!translated.isEmpty());
			QVERIFY2(!mxm::ProjectHistoryService::containsForbiddenVcsTerms(translated), qPrintable(translated));
		}

		// Real service error paths must never leak VCS terms.
		QTemporaryDir tmp;
		QVERIFY(tmp.isValid());
		const QString missingProject = tmp.filePath(QStringLiteral("nope.mmp"));
		mxm::ProjectHistoryService history;
		QString openErr;
		QVERIFY(!history.openHistory(missingProject, &openErr));
		QVERIFY2(!mxm::ProjectHistoryService::containsForbiddenVcsTerms(openErr), qPrintable(openErr));

		const QString projectPath = tmp.filePath(QStringLiteral("clean.mmp"));
		const QByteArray xml = makeProjectXml(120, QStringLiteral("Pad"));
		writeRawFile(projectPath, xml);
		mxm::ProjectWorkingState ws;
		const QString storePath = mxm::ProjectWorkingState::storePathForProject(projectPath, tmp.path());
		QVERIFY(ws.open(storePath, projectPath, nullptr));
		QVERIFY(history.initializeHistory(projectPath, xml, &ws, nullptr));

		const auto badRestore = history.restoreVersion(QStringLiteral("000000000000"), ws, tmp.path());
		QVERIFY(!badRestore.success);
		QVERIFY2(!mxm::ProjectHistoryService::containsForbiddenVcsTerms(badRestore.userErrorMessage),
			qPrintable(badRestore.userErrorMessage));

		const auto dup1 = history.createVariation(QStringLiteral("Alt Take"), ws, tmp.path());
		QVERIFY(dup1.success);
		QVERIFY2(!mxm::ProjectHistoryService::containsForbiddenVcsTerms(dup1.userMessage), qPrintable(dup1.userMessage));

		const auto dup2 = history.createVariation(QStringLiteral("Alt Take"), ws, tmp.path());
		QVERIFY(!dup2.success);
		QVERIFY2(!mxm::ProjectHistoryService::containsForbiddenVcsTerms(dup2.userErrorMessage),
			qPrintable(dup2.userErrorMessage));
	}

	void saveEntriesGroupUnderVersionAndBumpOnNewVersion()
	{
		QTemporaryDir tmp;
		QVERIFY(tmp.isValid());

		const QString projectPath = tmp.filePath(QStringLiteral("grouped.mmp"));
		const QByteArray initialXml = makeProjectXml(120, QStringLiteral("Drums"), 1);
		writeRawFile(projectPath, initialXml);

		mxm::ProjectWorkingState ws;
		const QString storePath = mxm::ProjectWorkingState::storePathForProject(projectPath, tmp.path());
		QString err;
		QVERIFY2(ws.open(storePath, projectPath, &err), qPrintable(err));
		QVERIFY(ws.setSavedBaseline(initialXml, projectPath, 1000));

		mxm::ProjectHistoryService history;
		QVERIFY2(history.ensureInitialized(projectPath, initialXml, &ws, &err), qPrintable(err));
		QCOMPARE(history.currentVersionNumber(), 1);

		// Re-running ensureInitialized opens existing history without duplicating v1.
		mxm::ProjectHistoryService reopened;
		QVERIFY2(reopened.ensureInitialized(projectPath, initialXml, &ws, &err), qPrintable(err));
		QCOMPARE(static_cast<int>(reopened.listVersions().size()), 1);
		QCOMPARE(reopened.currentVersionNumber(), 1);

		// 1. Every recordSave() automatically bumps versionNumber (v1 -> v2 -> v3) on the current remix.
		const QByteArray save1Xml = makeProjectXml(122, QStringLiteral("Drums"), 2);
		const auto s1 = history.recordSave(save1Xml, ws, tmp.path(), QStringLiteral("Tweaked kick"));
		QVERIFY2(s1.success, qPrintable(s1.userErrorMessage));
		QCOMPARE(history.currentVersionNumber(), 2);

		const QByteArray save2Xml = makeProjectXml(124, QStringLiteral("Drums"), 2);
		const auto s2 = history.recordSave(save2Xml, ws, tmp.path());
		QVERIFY2(s2.success, qPrintable(s2.userErrorMessage));
		QCOMPARE(history.currentVersionNumber(), 3);

		auto versions = history.listVersions();
		QCOMPARE(static_cast<int>(versions.size()), 3);

		// Newest first: s2 (v3, empty label), s1 (v2, "Tweaked kick"), initial (v1).
		QCOMPARE(versions[0].versionNumber, 3);
		QVERIFY(versions[0].isVersionBump);
		QCOMPARE(versions[0].label, QString());

		QCOMPARE(versions[1].versionNumber, 2);
		QVERIFY(versions[1].isVersionBump);
		QCOMPARE(versions[1].label, QStringLiteral("Tweaked kick"));

		QCOMPARE(versions[2].versionNumber, 1);
		QVERIFY(versions[2].isVersionBump);

		const QString v1Id = versions[2].internalId;

		// 2. Editable Name & Notes persist across openHistory().
		QVERIFY2(history.updateVersionMetadata(
			s1.versionId,
			QStringLiteral("Punchy Kick Pass"),
			QStringLiteral("Boosted 60Hz and tightened decay"),
			&err), qPrintable(err));

		mxm::ProjectHistoryService reopenedMeta;
		QVERIFY2(reopenedMeta.openHistory(projectPath, &err), qPrintable(err));
		const auto metaVersions = reopenedMeta.listVersions();
		QCOMPARE(metaVersions[1].label, QStringLiteral("Punchy Kick Pass"));
		QCOMPARE(metaVersions[1].description, QStringLiteral("Boosted 60Hz and tightened decay"));

		// 3. Creating a new remix has its own independent version counter (v1 -> v2).
		const auto remixA = history.createVariation(QStringLiteral("Remix A"), ws, tmp.path());
		QVERIFY2(remixA.success, qPrintable(remixA.userErrorMessage));
		QCOMPARE(history.currentVersionNumber(), 1);
		QCOMPARE(history.currentVersionNumber(QStringLiteral("Main")), 3);

		const QByteArray remixASave = makeProjectXml(128, QStringLiteral("Remix A Bass"), 3);
		const auto rAS1 = history.recordSave(remixASave, ws, tmp.path(), QStringLiteral("Bass groove"));
		QVERIFY2(rAS1.success, qPrintable(rAS1.userErrorMessage));
		QCOMPARE(history.currentVersionNumber(), 2);
		QCOMPARE(history.currentVersionNumber(QStringLiteral("Main")), 3);

		// Make unsaved working-state edits on Remix A before branching from an older save.
		const QByteArray unsavedRemixA = makeProjectXml(150, QStringLiteral("Unsaved Remix A Draft"), 4);
		QVERIFY(ws.waitForSequence(ws.enqueueStateUpdate(unsavedRemixA)));

		// 4. createRemixFromVersion() creates a new remix from Main's v1, returns v1 XML,
		//    starts at v1, and preserves Remix A's unsaved working state!
		const auto remixB = history.createRemixFromVersion(v1Id, QStringLiteral("Remix B"), ws, tmp.path());
		QVERIFY2(remixB.success, qPrintable(remixB.userErrorMessage));
		QCOMPARE(history.currentVersionNumber(), 1);
		QVERIFY(remixB.restoredProjectXml.contains("Drums"));
		QVERIFY(!remixB.restoredProjectXml.contains("Unsaved Remix A Draft"));
		QVERIFY2(!mxm::ProjectHistoryService::containsForbiddenVcsTerms(remixB.userMessage),
			qPrintable(remixB.userMessage));

		// Outgoing Remix A's unsaved working state must be preserved.
		const auto remixASnap = ws.readBranchSnapshot(QStringLiteral("variation/remix-a"));
		QVERIFY(remixASnap.has_value());
		QVERIFY(remixASnap->stateXml.contains("Unsaved Remix A Draft"));

		const auto vars = history.listVariations(&ws);
		QCOMPARE(static_cast<int>(vars.size()), 3);
	}

	void remixViewOrdersOldestToNewestWithBranchOriginAnchor()
	{
		QTemporaryDir tmp;
		QVERIFY(tmp.isValid());

		const QString projectPath = tmp.filePath(QStringLiteral("remix-order.mmp"));
		const QByteArray mainV1Xml = makeProjectXml(120, QStringLiteral("Drums"), 1);
		writeRawFile(projectPath, mainV1Xml);

		mxm::ProjectWorkingState ws;
		const QString storePath = mxm::ProjectWorkingState::storePathForProject(projectPath, tmp.path());
		QString err;
		QVERIFY2(ws.open(storePath, projectPath, &err), qPrintable(err));
		QVERIFY(ws.setSavedBaseline(mainV1Xml, projectPath, 1000));

		mxm::ProjectHistoryService history;
		QVERIFY2(history.ensureInitialized(projectPath, mainV1Xml, &ws, &err), qPrintable(err));

		const auto mainV2 = history.recordSave(makeProjectXml(121, QStringLiteral("Drums"), 2), ws, tmp.path(), QStringLiteral("Main two"));
		QVERIFY2(mainV2.success, qPrintable(mainV2.userErrorMessage));
		const auto mainV3 = history.recordSave(makeProjectXml(122, QStringLiteral("Drums"), 3), ws, tmp.path(), QStringLiteral("Main three"));
		QVERIFY2(mainV3.success, qPrintable(mainV3.userErrorMessage));

		// Root remix (Main) shows its own saves newest at top -> oldest at bottom, no branch origin.
		const auto mainView = history.listVersionsForRemixView(QStringLiteral("Main"));
		QCOMPARE(static_cast<int>(mainView.size()), 3);
		QCOMPARE(mainView[0].versionNumber, 3);
		QCOMPARE(mainView[1].versionNumber, 2);
		QCOMPARE(mainView[2].versionNumber, 1);
		for (const auto& entry : mainView)
		{
			QVERIFY(!entry.isBranchOrigin);
		}
		const QString mainV1Id = mainView[2].internalId;

		// Create Remix B from Main v3 and add two saves (v2, v3).
		const auto remixB = history.createVariation(QStringLiteral("Remix B"), ws, tmp.path());
		QVERIFY2(remixB.success, qPrintable(remixB.userErrorMessage));

		const auto remixBV1Only = history.listVersionsForRemixView(QStringLiteral("Remix B"));
		QCOMPARE(static_cast<int>(remixBV1Only.size()), 2);
		QCOMPARE(remixBV1Only[0].versionNumber, 1);
		QCOMPARE(remixBV1Only[0].variationName, QStringLiteral("Remix B"));
		QVERIFY(!remixBV1Only[0].isBranchOrigin);
		QVERIFY(remixBV1Only[1].isBranchOrigin);
		QCOMPARE(remixBV1Only[1].internalId, mainV3.versionId);
		QCOMPARE(remixBV1Only[1].originRemixName, QStringLiteral("Main"));
		QCOMPARE(remixBV1Only[1].originVersionNumber, 3);

		const auto bV2 = history.recordSave(makeProjectXml(126, QStringLiteral("Bass"), 2), ws, tmp.path(), QStringLiteral("B two"));
		QVERIFY2(bV2.success, qPrintable(bV2.userErrorMessage));
		const auto bV3 = history.recordSave(makeProjectXml(128, QStringLiteral("Bass"), 3), ws, tmp.path(), QStringLiteral("B three"));
		QVERIFY2(bV3.success, qPrintable(bV3.userErrorMessage));

		const auto remixBView = history.listVersionsForRemixView();
		QCOMPARE(static_cast<int>(remixBView.size()), 4);
		// Top -> bottom: Remix B v3, Remix B v2, Remix B v1, Main v3 (branch origin)
		QCOMPARE(remixBView[0].versionNumber, 3);
		QCOMPARE(remixBView[0].variationName, QStringLiteral("Remix B"));
		QVERIFY(remixBView[0].isCurrent);
		QVERIFY(!remixBView[0].isBranchOrigin);

		QCOMPARE(remixBView[1].versionNumber, 2);
		QCOMPARE(remixBView[1].variationName, QStringLiteral("Remix B"));
		QVERIFY(!remixBView[1].isBranchOrigin);

		QCOMPARE(remixBView[2].versionNumber, 1);
		QCOMPARE(remixBView[2].variationName, QStringLiteral("Remix B"));
		QVERIFY(!remixBView[2].isBranchOrigin);

		QVERIFY(remixBView[3].isBranchOrigin);
		QCOMPARE(remixBView[3].internalId, mainV3.versionId);
		QCOMPARE(remixBView[3].originRemixName, QStringLiteral("Main"));
		QCOMPARE(remixBView[3].originVersionNumber, 3);

		// Remix D branched from Remix B v3 should anchor on Remix B v3 (not Main).
		const auto remixD = history.createVariation(QStringLiteral("Remix D"), ws, tmp.path());
		QVERIFY2(remixD.success, qPrintable(remixD.userErrorMessage));
		const auto dV2 = history.recordSave(makeProjectXml(134, QStringLiteral("Lead"), 2), ws, tmp.path(), QStringLiteral("D two"));
		QVERIFY2(dV2.success, qPrintable(dV2.userErrorMessage));

		const auto remixDView = history.listVersionsForRemixView(QStringLiteral("Remix D"));
		QCOMPARE(static_cast<int>(remixDView.size()), 3);
		QCOMPARE(remixDView[0].versionNumber, 2);
		QCOMPARE(remixDView[1].versionNumber, 1);
		QVERIFY(remixDView[2].isBranchOrigin);
		QCOMPARE(remixDView[2].internalId, bV3.versionId);
		QCOMPARE(remixDView[2].originRemixName, QStringLiteral("Remix B"));
		QCOMPARE(remixDView[2].originVersionNumber, 3);

		// Remix C branched from historical Main v1 should anchor on Main v1.
		const auto remixC = history.createRemixFromVersion(mainV1Id, QStringLiteral("Remix C"), ws, tmp.path());
		QVERIFY2(remixC.success, qPrintable(remixC.userErrorMessage));
		const auto remixCView = history.listVersionsForRemixView(QStringLiteral("Remix C"));
		QCOMPARE(static_cast<int>(remixCView.size()), 2);
		QCOMPARE(remixCView[0].versionNumber, 1);
		QCOMPARE(remixCView[0].variationName, QStringLiteral("Remix C"));
		QVERIFY(remixCView[1].isBranchOrigin);
		QCOMPARE(remixCView[1].internalId, mainV1Id);
		QCOMPARE(remixCView[1].originRemixName, QStringLiteral("Main"));
		QCOMPARE(remixCView[1].originVersionNumber, 1);

		// Verify legacy repo fallback when mxm.variation.*.origin is absent.
		int exitCode = -1;
		runRawGit(history.historyRepositoryPath(),
			{QStringLiteral("config"), QStringLiteral("--unset"), QStringLiteral("mxm.variation.variation-remix-b.origin")},
			&exitCode);
		QCOMPARE(exitCode, 0);

		const auto fallbackBView = history.listVersionsForRemixView(QStringLiteral("Remix B"));
		QCOMPARE(static_cast<int>(fallbackBView.size()), 4);
		QCOMPARE(fallbackBView[0].versionNumber, 3);
		QCOMPARE(fallbackBView[1].versionNumber, 2);
		QCOMPARE(fallbackBView[2].versionNumber, 1);
		QVERIFY(fallbackBView[3].isBranchOrigin);
		QCOMPARE(fallbackBView[3].internalId, mainV3.versionId);
		QCOMPARE(fallbackBView[3].originRemixName, QStringLiteral("Main"));
		QCOMPARE(fallbackBView[3].originVersionNumber, 3);
	}
	void createExternalRemixPreservesExternalVersionWithoutChangingActiveRemix()
	{
		QTemporaryDir tmp;
		QVERIFY(tmp.isValid());

		const QString projectPath = tmp.filePath(QStringLiteral("external-remix.mmp"));
		const QByteArray baseXml = makeProjectXml(120, QStringLiteral("MainBase"));
		const QByteArray dirtyXml = makeProjectXml(135, QStringLiteral("LocalDirty"));
		const QByteArray externalXml = makeProjectXml(155, QStringLiteral("ExternalDiskVersion"), 2);
		writeRawFile(projectPath, baseXml);

		mxm::ProjectWorkingState ws;
		const QString storePath = mxm::ProjectWorkingState::storePathForProject(projectPath, tmp.path());
		QString err;
		QVERIFY2(ws.open(storePath, projectPath, &err), qPrintable(err));
		QVERIFY(ws.setSavedBaseline(baseXml, projectPath, 1000));

		mxm::ProjectHistoryService history;
		QVERIFY2(history.initializeHistory(projectPath, baseXml, &ws, &err), qPrintable(err));
		QVERIFY(ws.waitForSequence(ws.enqueueStateUpdate(dirtyXml)));
		QVERIFY(ws.flush());

		const auto result = history.createExternalRemix(
			QStringLiteral("External Snapshot"), externalXml, ws, tmp.path());
		QVERIFY2(result.success, qPrintable(result.userErrorMessage));
		QCOMPARE(result.variationName, QStringLiteral("External Snapshot"));
		QVERIFY(!result.internalBranchName.isEmpty());

		// Active remix, HEAD, and local unsaved working state must be untouched.
		QCOMPARE(history.currentVariationName(), QStringLiteral("Main"));
		QCOMPARE(ws.activeBranch(), QStringLiteral("main"));
		const auto mainSnap = ws.readBranchSnapshot();
		QVERIFY(mainSnap.has_value());
		QVERIFY(mainSnap->stateXml.contains("LocalDirty"));
		QCOMPARE(mainSnap->dirtySinceSave, true);

		const auto externalSnap = ws.readBranchSnapshot(result.internalBranchName);
		QVERIFY(externalSnap.has_value());
		QVERIFY(externalSnap->stateXml.contains("ExternalDiskVersion"));
		QCOMPARE(externalSnap->dirtySinceSave, false);

		const auto variations = history.listVariations(&ws);
		QCOMPARE(static_cast<int>(variations.size()), 2);
		bool foundExternal = false;
		for (const auto& variation : variations)
		{
			if (variation.name == QStringLiteral("External Snapshot"))
			{
				foundExternal = true;
				QVERIFY(!variation.isCurrent);
				QVERIFY(!variation.hasUnpublishedWorkingChanges);
				QCOMPARE(variation.currentVersionNumber, 1);
			}
			else
			{
				QCOMPARE(variation.name, QStringLiteral("Main"));
				QVERIFY(variation.isCurrent);
				QVERIFY(variation.hasUnpublishedWorkingChanges);
			}
		}
		QVERIFY(foundExternal);

		const auto versions = history.listVersions(QStringLiteral("External Snapshot"));
		QVERIFY(!versions.empty());
		const auto externalXmlOpt = history.inspectVersionXml(versions.front().internalId);
		QVERIFY(externalXmlOpt.has_value());
		QVERIFY(externalXmlOpt->contains("ExternalDiskVersion"));

		// A duplicate display name gets a unique suffix without disturbing the first.
		const auto duplicate = history.createExternalRemix(
			QStringLiteral("External Snapshot"), externalXml, ws, tmp.path());
		QVERIFY2(duplicate.success, qPrintable(duplicate.userErrorMessage));
		QCOMPARE(duplicate.variationName, QStringLiteral("External Snapshot (2)"));
		QVERIFY(duplicate.internalBranchName != result.internalBranchName);

		ws.close();
	}

	void previewsAreReadOnlyBeforeCommit()
	{
		QTemporaryDir tmp;
		QVERIFY(tmp.isValid());

		const QString projectPath = tmp.filePath(QStringLiteral("preview-readonly.mmp"));
		const QByteArray v1Xml = makeProjectXml(120, QStringLiteral("V1Marker"), 1);
		writeRawFile(projectPath, v1Xml);

		mxm::ProjectWorkingState ws;
		const QString storePath = mxm::ProjectWorkingState::storePathForProject(projectPath, tmp.path());
		QString err;
		QVERIFY2(ws.open(storePath, projectPath, &err), qPrintable(err));
		QVERIFY(ws.setSavedBaseline(v1Xml, projectPath, 1000));

		mxm::ProjectHistoryService history;
		QVERIFY2(history.initializeHistory(projectPath, v1Xml, &ws, &err), qPrintable(err));

		const QByteArray v2Xml = makeProjectXml(132, QStringLiteral("V2Marker"), 2);
		const auto saved2 = history.recordSave(v2Xml, ws, tmp.path(), QStringLiteral("Second"));
		QVERIFY2(saved2.success, qPrintable(saved2.userErrorMessage));

		const auto remixA = history.createVariation(QStringLiteral("Remix A"), ws, tmp.path());
		QVERIFY2(remixA.success, qPrintable(remixA.userErrorMessage));
		const auto backToMain = history.switchVariation(QStringLiteral("Main"), ws, tmp.path());
		QVERIFY2(backToMain.success, qPrintable(backToMain.userErrorMessage));

		const QByteArray dirtyXml = makeProjectXml(150, QStringLiteral("DirtyPreview"));
		QVERIFY(ws.waitForSequence(ws.enqueueStateUpdate(dirtyXml)));
		QVERIFY(ws.flush());

		const QString oldBranch = history.currentInternalBranchName();
		const auto versionsBefore = history.listVersions();
		QVERIFY(!versionsBefore.empty());
		const QString oldHeadId = versionsBefore.front().internalId;
		const auto variationsBefore = history.listVariations(&ws);
		const auto snapshotBefore = ws.readBranchSnapshot();
		QVERIFY(snapshotBefore.has_value());
		QVERIFY(snapshotBefore->stateXml.contains("DirtyPreview"));

		const auto switchPreview = history.previewVariationSwitch(QStringLiteral("Remix A"), ws);
		QVERIFY2(switchPreview.success, qPrintable(switchPreview.userErrorMessage));
		QCOMPARE(switchPreview.internalBranchName, QStringLiteral("variation/remix-a"));
		QVERIFY(!switchPreview.restoredProjectXml.isEmpty());

		const auto restorePreview = history.previewVersionRestore(saved2.versionId, tmp.path());
		QVERIFY2(restorePreview.success, qPrintable(restorePreview.userErrorMessage));
		QVERIFY(restorePreview.restoredProjectXml.contains("V2Marker"));

		const auto createPreview = history.previewCreateVariation(QStringLiteral("Remix B"), ws);
		QVERIFY2(createPreview.success, qPrintable(createPreview.userErrorMessage));
		QVERIFY(createPreview.restoredProjectXml.contains("DirtyPreview"));

		const auto fromVersionPreview =
			history.previewCreateRemixFromVersion(saved2.versionId, QStringLiteral("Remix C"));
		QVERIFY2(fromVersionPreview.success, qPrintable(fromVersionPreview.userErrorMessage));
		QVERIFY(fromVersionPreview.restoredProjectXml.contains("V2Marker"));

		// None of the previews may mutate working state, branches, or HEAD.
		QCOMPARE(ws.activeBranch(), oldBranch);
		QCOMPARE(history.currentInternalBranchName(), oldBranch);
		const auto snapshotAfter = ws.readBranchSnapshot();
		QVERIFY(snapshotAfter.has_value());
		QVERIFY(snapshotAfter->stateXml.contains("DirtyPreview"));
		QCOMPARE(snapshotAfter->dirtySinceSave, true);
		const auto versionsAfter = history.listVersions();
		QCOMPARE(static_cast<int>(versionsAfter.size()), static_cast<int>(versionsBefore.size()));
		QCOMPARE(versionsAfter.front().internalId, oldHeadId);
		const auto variationsAfter = history.listVariations(&ws);
		QCOMPARE(static_cast<int>(variationsAfter.size()), static_cast<int>(variationsBefore.size()));
		for (const auto& variation : variationsAfter)
		{
			QVERIFY(variation.name != QStringLiteral("Remix B"));
			QVERIFY(variation.name != QStringLiteral("Remix C"));
		}

		ws.close();
	}
};

QTEST_GUILESS_MAIN(ProjectHistoryServiceTest)
#include "ProjectHistoryServiceTest.moc"
