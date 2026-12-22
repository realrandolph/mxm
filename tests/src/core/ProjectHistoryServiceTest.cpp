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

private slots:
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

			const auto v2 = history.createVariation(QStringLiteral("Club Edit"), ws, tmp.path());
			QVERIFY2(v2.success, qPrintable(v2.userErrorMessage));
			clubBranch = history.currentInternalBranchName();
			QCOMPARE(clubBranch, QStringLiteral("variation/club-edit"));
			QVERIFY(ws.waitForSequence(ws.enqueueStateUpdate(clubDraft)));

			// Switch back and forth.
			const auto backToAcoustic = history.switchVariation(QStringLiteral("Acoustic Mix"), ws, tmp.path());
			QVERIFY2(backToAcoustic.success, qPrintable(backToAcoustic.userErrorMessage));
			QVERIFY(backToAcoustic.restoredProjectXml.contains("Acoustic Guitar"));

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

		// Two normal saves stay grouped under v1.
		const QByteArray save1Xml = makeProjectXml(122, QStringLiteral("Drums"), 2);
		const auto s1 = history.recordSave(save1Xml, ws, tmp.path(), QStringLiteral("Tweaked kick"));
		QVERIFY2(s1.success, qPrintable(s1.userErrorMessage));
		QCOMPARE(history.currentVersionNumber(), 1);

		const QByteArray save2Xml = makeProjectXml(124, QStringLiteral("Drums"), 2);
		const auto s2 = history.recordSave(save2Xml, ws, tmp.path());
		QVERIFY2(s2.success, qPrintable(s2.userErrorMessage));
		QCOMPARE(history.currentVersionNumber(), 1);

		// Explicit "Save as New Version" bumps to v2.
		QVERIFY(ws.waitForSequence(ws.enqueueStateUpdate(makeProjectXml(128, QStringLiteral("Bass"), 3))));
		const auto v2 = history.createVersion(
			QStringLiteral("Chorus Lift"),
			QStringLiteral("Full chorus arrangement"),
			ws,
			tmp.path());
		QVERIFY2(v2.success, qPrintable(v2.userErrorMessage));
		QCOMPARE(history.currentVersionNumber(), 2);

		// Another normal save stays inside v2 and inherits its title.
		const QByteArray save3Xml = makeProjectXml(128, QStringLiteral("Bass"), 4);
		const auto s3 = history.recordSave(save3Xml, ws, tmp.path(), QStringLiteral("Balanced bass"));
		QVERIFY2(s3.success, qPrintable(s3.userErrorMessage));
		QCOMPARE(history.currentVersionNumber(), 2);

		const auto versions = history.listVersions();
		QCOMPARE(static_cast<int>(versions.size()), 5);

		// Newest first: s3 (v2 save), v2 (bump), s2 (v1 save), s1 (v1 save), initial (v1 bump).
		QCOMPARE(versions[0].versionNumber, 2);
		QVERIFY(!versions[0].isVersionBump);
		QCOMPARE(versions[0].versionTitle, QStringLiteral("Chorus Lift"));
		QCOMPARE(versions[0].label, QStringLiteral("Balanced bass"));

		QCOMPARE(versions[1].versionNumber, 2);
		QVERIFY(versions[1].isVersionBump);
		QCOMPARE(versions[1].versionTitle, QStringLiteral("Chorus Lift"));

		QCOMPARE(versions[2].versionNumber, 1);
		QVERIFY(!versions[2].isVersionBump);
		QCOMPARE(versions[2].versionTitle, QStringLiteral("Version 1"));
		QCOMPARE(versions[2].label, QStringLiteral("Saved"));

		QCOMPARE(versions[3].versionNumber, 1);
		QVERIFY(!versions[3].isVersionBump);
		QCOMPARE(versions[3].versionTitle, QStringLiteral("Version 1"));
		QCOMPARE(versions[3].label, QStringLiteral("Tweaked kick"));

		QCOMPARE(versions[4].versionNumber, 1);
		QVERIFY(versions[4].isVersionBump);
		QCOMPARE(versions[4].versionTitle, QStringLiteral("Version 1"));

		const auto vars = history.listVariations(&ws);
		QCOMPARE(static_cast<int>(vars.size()), 1);
		QCOMPARE(vars[0].currentVersionNumber, 2);
		QCOMPARE(vars[0].saveCount, 5);
		QCOMPARE(vars[0].versionCount, 5);
	}
};

QTEST_GUILESS_MAIN(ProjectHistoryServiceTest)
#include "ProjectHistoryServiceTest.moc"
