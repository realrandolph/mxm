/*
 * ProjectSessionControllerTest.cpp - unit tests for ProjectSessionController
 *                                    and session lifecycle helpers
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

#include <atomic>

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QDomDocument>
#include <QFile>
#include <QFileInfo>
#include <QSignalSpy>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QTest>
#include <QVariant>

#include "Engine.h"
#include "ConfigManager.h"
#include "ProjectHistoryService.h"
#include "ProjectSchema.h"
#include "ProjectSemanticDiff.h"
#include "ProjectSessionController.h"
#include "ProjectStoragePaths.h"
#include "ProjectWorkingState.h"
#include "Song.h"

namespace
{

QByteArray makeProjectXml(int bpm, const QString& trackName, bool includeOrgChildren = false)
{
	QString xml = QStringLiteral(
		"<?xml version=\"1.0\"?>\n"
		"<lmms-project version=\"31\" type=\"song\" creator=\"MXM\" creatorversion=\"1.0\">\n"
		"  <head bpm=\"%1\" timesig_numerator=\"4\" timesig_denominator=\"4\" mastervol=\"100\" masterpitch=\"0\"/>\n"
		"  <song>\n"
		"    <trackcontainer type=\"song\">\n")
		.arg(bpm);

	if (includeOrgChildren)
	{
		xml += QStringLiteral(
			"      <folders/>\n"
			"      <groups/>\n");
	}

	xml += QStringLiteral(
		"      <track type=\"0\" name=\"%1\">\n"
		"        <instrumenttrack/>\n"
		"        <midiclip pos=\"0\" len=\"192\"/>\n"
		"      </track>\n"
		"    </trackcontainer>\n"
		"    <mixer/>\n"
		"  </song>\n"
		"</lmms-project>\n")
		.arg(trackName);

	return xml.toUtf8();
}

QByteArray makeLargeProjectXml(int trackCount)
{
	QString xml = QStringLiteral(
		"<?xml version=\"1.0\"?>\n"
		"<lmms-project version=\"31\" type=\"song\" creator=\"MXM\" creatorversion=\"1.0\">\n"
		"  <head bpm=\"120\" timesig_numerator=\"4\" timesig_denominator=\"4\" mastervol=\"100\" masterpitch=\"0\"/>\n"
		"  <song>\n"
		"    <trackcontainer type=\"song\">\n");
	for (int i = 0; i < trackCount; ++i)
	{
		xml += QStringLiteral(
			"      <track type=\"0\" name=\"Track%1\">\n"
			"        <instrumenttrack/>\n"
			"        <midiclip pos=\"0\" len=\"192\"/>\n"
			"      </track>\n").arg(i);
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

QString canonicalSha256(const QByteArray& xml)
{
	QDomDocument doc;
	if (!doc.setContent(xml))
	{
		return {};
	}
	return QString::fromLatin1(
		QCryptographicHash::hash(
			mxm::ProjectSchema::canonicalizeXml(doc).toUtf8(),
			QCryptographicHash::Sha256).toHex());
}

struct ScopedStoreCleanup
{
	QString path;
	~ScopedStoreCleanup()
	{
		if (!path.isEmpty())
		{
			mxm::ProjectWorkingState::removeStoreFiles(path);
		}
	}
};

} // namespace

class ProjectSessionControllerTest : public QObject
{
	Q_OBJECT

	QTemporaryDir m_testWorkingDir;
	QTemporaryDir m_appDataRoot;
	QString m_prevWorkingDir;

private slots:
	void initTestCase()
	{
		QVERIFY(qobject_cast<QCoreApplication*>(QCoreApplication::instance()) != nullptr);
		QVERIFY(m_testWorkingDir.isValid());
		QVERIFY(m_appDataRoot.isValid());
		mxm::ProjectStoragePaths::setDataRootOverride(m_appDataRoot.path());
		mxm::Engine::init(true);
		m_prevWorkingDir = mxm::ConfigManager::inst()->workingDir();
		mxm::ConfigManager::inst()->setWorkingDir(m_testWorkingDir.path());
	}

	void cleanupTestCase()
	{
		if (!m_prevWorkingDir.isEmpty())
		{
			mxm::ConfigManager::inst()->setWorkingDir(m_prevWorkingDir);
		}
		mxm::Engine::destroy();
		mxm::ProjectStoragePaths::setDataRootOverride({});
	}

	void prepareCleanCanonicalFileUsesSingleReadAndStoreOpen()
	{
		QTemporaryDir tmp;
		QVERIFY(tmp.isValid());

		const QString projectPath = tmp.filePath(QStringLiteral("clean.mmp"));
		const QByteArray xml = makeProjectXml(120, QStringLiteral("Kick"));
		writeRawFile(projectPath, xml);

		const QString storePath = mxm::ProjectWorkingState::storePathForProject(projectPath);
		ScopedStoreCleanup cleanup{storePath};

		mxm::ProjectOpenRequest req;
		req.generationId = 1;
		req.sourceKind = mxm::ProjectSourceKind::CanonicalFile;
		req.requestedPath = projectPath;
		req.canonicalProjectPath = projectPath;
		req.allowRecovery = true;

		mxm::ProjectWorkingState ws;
		mxm::ProjectHistoryService history;
		QString err;
		const mxm::PreparedProject prepared =
			mxm::ProjectSessionController::prepareProjectSync(req, &ws, &history, {}, &err);
		ws.close();

		QVERIFY2(err.isEmpty(), qPrintable(err));
		QVERIFY(!prepared.payloadXml.isEmpty());
		QCOMPARE(prepared.isDirty, false);
		QCOMPARE(prepared.sourceKind, mxm::ProjectSourceKind::CanonicalFile);
		QCOMPARE(prepared.telemetry.canonicalReads, 1);
		QCOMPARE(prepared.telemetry.storeOpens, 1);
		QCOMPARE(prepared.telemetry.snapshotReassemblies, 0);
	}

	void prepareDirtyWorkingStateResumesWithoutDoubleRead()
	{
		QTemporaryDir tmp;
		QVERIFY(tmp.isValid());

		const QString projectPath = tmp.filePath(QStringLiteral("dirty.mmp"));
		const QByteArray diskXml = makeProjectXml(120, QStringLiteral("SavedTrack"));
		const QByteArray dirtyXml = makeProjectXml(142, QStringLiteral("DirtyUnsavedTrack"));
		writeRawFile(projectPath, diskXml);

		const QString storePath = mxm::ProjectWorkingState::storePathForProject(projectPath);
		ScopedStoreCleanup cleanup{storePath};
		const qint64 mtimeMs = QFileInfo(projectPath).lastModified().toMSecsSinceEpoch();

		{
			mxm::ProjectWorkingState seed;
			QString err;
			QVERIFY2(seed.open(storePath, projectPath, &err), qPrintable(err));
			bool differs = false;
			QVERIFY2(seed.applyAtomicBaselineAndState(
				diskXml, projectPath, mtimeMs, dirtyXml, {}, {}, &differs, &err),
				qPrintable(err));
			QVERIFY(differs);
			seed.close();
		}

		// Recovery enabled: resumes dirty working state with single read and single store open.
		{
			mxm::ProjectOpenRequest req;
			req.generationId = 2;
			req.sourceKind = mxm::ProjectSourceKind::CanonicalFile;
			req.requestedPath = projectPath;
			req.canonicalProjectPath = projectPath;
			req.allowRecovery = true;

			mxm::ProjectWorkingState ws;
			mxm::ProjectHistoryService history;
			QString err;
			const mxm::PreparedProject prepared =
				mxm::ProjectSessionController::prepareProjectSync(req, &ws, &history, {}, &err);
			ws.close();

			QVERIFY2(err.isEmpty(), qPrintable(err));
			QCOMPARE(prepared.sourceKind, mxm::ProjectSourceKind::WorkingState);
			QCOMPARE(prepared.isDirty, true);
			QCOMPARE(prepared.telemetry.canonicalReads, 1);
			QCOMPARE(prepared.telemetry.storeOpens, 1);
			QVERIFY(prepared.payloadXml.contains("DirtyUnsavedTrack"));
		}

		// Recovery disabled (discard/clean open): selects canonical file with isDirty == false.
		{
			mxm::ProjectOpenRequest req;
			req.generationId = 3;
			req.sourceKind = mxm::ProjectSourceKind::CanonicalFile;
			req.requestedPath = projectPath;
			req.canonicalProjectPath = projectPath;
			req.allowRecovery = false;

			mxm::ProjectWorkingState ws;
			mxm::ProjectHistoryService history;
			QString err;
			const mxm::PreparedProject prepared =
				mxm::ProjectSessionController::prepareProjectSync(req, &ws, &history, {}, &err);
			ws.close();

			QVERIFY2(err.isEmpty(), qPrintable(err));
			QCOMPARE(prepared.sourceKind, mxm::ProjectSourceKind::CanonicalFile);
			QCOMPARE(prepared.isDirty, false);
			QVERIFY(prepared.payloadXml.contains("SavedTrack"));
			QVERIFY(!prepared.payloadXml.contains("DirtyUnsavedTrack"));
		}
	}

	void prepareNewAndTemplateTreatTemplateAsUnsaved()
	{
		QTemporaryDir tmp;
		QVERIFY(tmp.isValid());

		// New project.
		{
			mxm::ProjectOpenRequest req;
			req.generationId = 4;
			req.sourceKind = mxm::ProjectSourceKind::New;

			mxm::ProjectWorkingState ws;
			QString err;
			const mxm::PreparedProject prepared =
				mxm::ProjectSessionController::prepareProjectSync(req, &ws, nullptr, {}, &err);
			ws.close();
			ScopedStoreCleanup cleanup{prepared.storePath};

			QVERIFY2(err.isEmpty(), qPrintable(err));
			QVERIFY(prepared.canonicalProjectPath.isEmpty());
			QCOMPARE(prepared.addToRecent, false);
			QVERIFY(prepared.payloadXml.isEmpty());
		}

		// Template project.
		{
			const QString templatePath = tmp.filePath(QStringLiteral("starter.mpt"));
			const QByteArray templateXml = makeProjectXml(128, QStringLiteral("TemplatePad"));
			writeRawFile(templatePath, templateXml);

			mxm::ProjectOpenRequest req;
			req.generationId = 5;
			req.sourceKind = mxm::ProjectSourceKind::Template;
			req.requestedPath = templatePath;

			mxm::ProjectWorkingState ws;
			QString err;
			const mxm::PreparedProject prepared =
				mxm::ProjectSessionController::prepareProjectSync(req, &ws, nullptr, {}, &err);
			ws.close();
			ScopedStoreCleanup cleanup{prepared.storePath};

			QVERIFY2(err.isEmpty(), qPrintable(err));
			QVERIFY(prepared.canonicalProjectPath.isEmpty());
			QCOMPARE(prepared.addToRecent, false);
			QVERIFY(!prepared.payloadXml.isEmpty());
			QVERIFY(prepared.payloadXml.contains("TemplatePad"));
		}
	}

	void prepareRejectsCorruptXmlAndCancellation()
	{
		QTemporaryDir tmp;
		QVERIFY(tmp.isValid());

		// Missing/unreadable file returns error cleanly.
		{
			mxm::ProjectOpenRequest req;
			req.generationId = 6;
			req.sourceKind = mxm::ProjectSourceKind::CanonicalFile;
			req.requestedPath = tmp.filePath(QStringLiteral("does-not-exist.mmp"));

			QString err;
			const mxm::PreparedProject prepared =
				mxm::ProjectSessionController::prepareProjectSync(req, nullptr, nullptr, {}, &err);
			QVERIFY(prepared.payloadXml.isEmpty());
			QVERIFY(!err.isEmpty());
		}

		// Corrupt XML is rejected cleanly by Song::applyProjectPayload without throwing or hanging.
		{
			const QByteArray corruptXml = QByteArrayLiteral("<lmms-project><not-closed");
			const mxm::ProjectApplyResult res = mxm::Engine::getSong()->applyProjectPayload(
				corruptXml, {}, {}, false);
			QCOMPARE(res.success, false);
			QCOMPARE(res.fatalError, true);
			QVERIFY(!res.errorMessage.isEmpty());
		}

		// Pre-set cancellation flag returns cleanly without opening stores or reading files.
		{
			const QString projectPath = tmp.filePath(QStringLiteral("cancel.mmp"));
			writeRawFile(projectPath, makeProjectXml(120, QStringLiteral("CancelTrack")));

			mxm::ProjectOpenRequest req;
			req.generationId = 7;
			req.sourceKind = mxm::ProjectSourceKind::CanonicalFile;
			req.requestedPath = projectPath;
			req.canonicalProjectPath = projectPath;

			std::atomic<bool> cancel{true};
			mxm::ProjectWorkingState ws;
			QString err;
			const mxm::PreparedProject prepared =
				mxm::ProjectSessionController::prepareProjectSync(
					req, &ws, nullptr, {}, &err, &cancel);

			QVERIFY(prepared.payloadXml.isEmpty());
			QVERIFY(!ws.isOpen());
			QCOMPARE(prepared.telemetry.canonicalReads, 0);
			QCOMPARE(prepared.telemetry.storeOpens, 0);
		}
	}

	void staleGenerationNetChangesAreRejected()
	{
		mxm::ProjectSessionController controller;
		const quint64 currentGen = controller.currentGeneration();
		const quint64 staleGen = currentGen + 42;

		QSignalSpy spy(&controller, &mxm::ProjectSessionController::netChangesReady);
		QVERIFY(spy.isValid());

		mxm::NetChangeSummary staleSummary;
		staleSummary.differsFromSaved = true;
		staleSummary.additions = 9;
		controller.updateCachedNetChanges(staleGen, staleSummary);

		QCOMPARE(spy.count(), 0);
		QCOMPARE(controller.cachedNetChanges().differsFromSaved, false);
		QCOMPARE(controller.cachedNetChanges().additions, 0);

		mxm::NetChangeSummary freshSummary;
		freshSummary.differsFromSaved = true;
		freshSummary.additions = 3;
		controller.updateCachedNetChanges(currentGen, freshSummary);

		QCOMPARE(spy.count(), 1);
		QCOMPARE(controller.cachedNetChanges().differsFromSaved, true);
		QCOMPARE(controller.cachedNetChanges().additions, 3);
	}

	void atomicBaselineAndStateComputesAuthoritativeDirtyState()
	{
		QTemporaryDir tmp;
		QVERIFY(tmp.isValid());

		const QString projectPath = tmp.filePath(QStringLiteral("atomic.mmp"));
		const QString storePath = mxm::ProjectWorkingState::storePathForProject(projectPath, tmp.path());
		const QByteArray baseXml = makeProjectXml(120, QStringLiteral("Base"));
		const QByteArray editedXml = makeProjectXml(135, QStringLiteral("Edited"));

		mxm::ProjectWorkingState ws;
		QString err;
		QVERIFY2(ws.open(storePath, projectPath, &err), qPrintable(err));

		// Equal baseline and working XML -> clean.
		bool differsClean = true;
		QVERIFY2(ws.applyAtomicBaselineAndState(
			baseXml, projectPath, 1000, baseXml, {}, {}, &differsClean, &err),
			qPrintable(err));
		QCOMPARE(differsClean, false);

		const mxm::LightweightWorkingMetadata cleanMeta =
			mxm::ProjectWorkingState::readLightweightMetadata(storePath);
		QVERIFY(cleanMeta.exists);
		QCOMPARE(cleanMeta.dirtySinceSave, false);

		// Differing working XML -> dirty with materialized entities.
		bool differsDirty = false;
		QVERIFY2(ws.applyAtomicBaselineAndState(
			baseXml, projectPath, 1000, editedXml, {}, {}, &differsDirty, &err),
			qPrintable(err));
		QCOMPARE(differsDirty, true);

		const mxm::LightweightWorkingMetadata dirtyMeta =
			mxm::ProjectWorkingState::readLightweightMetadata(storePath);
		QVERIFY(dirtyMeta.exists);
		QCOMPARE(dirtyMeta.dirtySinceSave, true);
		QCOMPARE(dirtyMeta.hasEntities, true);

		ws.close();
	}

	void lightweightHistorySummaryReadsVersionAndRemixesWithoutFullWalk()
	{
		QTemporaryDir tmp;
		QVERIFY(tmp.isValid());

		const QString projectPath = tmp.filePath(QStringLiteral("summary.mmp"));
		const QByteArray v1Xml = makeProjectXml(120, QStringLiteral("Drums"));
		const QByteArray v2Xml = makeProjectXml(124, QStringLiteral("Bass"));
		writeRawFile(projectPath, v1Xml);

		mxm::ProjectWorkingState ws;
		const QString storePath = mxm::ProjectWorkingState::storePathForProject(projectPath, tmp.path());
		QString err;
		QVERIFY2(ws.open(storePath, projectPath, &err), qPrintable(err));
		QVERIFY(ws.setSavedBaseline(v1Xml, projectPath, 1000));

		mxm::ProjectHistoryService history;
		QVERIFY2(history.initializeHistory(projectPath, v1Xml, &ws, &err), qPrintable(err));

		// Record a second save on Main -> version 2.
		const auto save2 = history.recordSave(v2Xml, ws, tmp.path(), QStringLiteral("Added bass"));
		QVERIFY2(save2.success, qPrintable(save2.userErrorMessage));
		QCOMPARE(history.currentVersionNumber(), 2);

		// Create an extra remix and verify summary reflects it.
		const auto remix = history.createVariation(QStringLiteral("Dub Mix"), ws, tmp.path());
		QVERIFY2(remix.success, qPrintable(remix.userErrorMessage));

		// Switch back to Main so currentVersionNumber == 2.
		const auto backToMain = history.switchVariation(QStringLiteral("Main"), ws, tmp.path());
		QVERIFY2(backToMain.success, qPrintable(backToMain.userErrorMessage));

		const mxm::LightweightHistorySummary summary = history.readLightweightSummary();
		QCOMPARE(summary.initialized, true);
		QCOMPARE(summary.activeRemixName, QStringLiteral("Main"));
		QVERIFY(summary.remixNames.contains(QStringLiteral("Main")));
		QVERIFY(summary.remixNames.contains(QStringLiteral("Dub Mix")));
		QCOMPARE(summary.currentVersionNumber, 2);

		ws.close();
	}

	void nonterminatingTrackCountScanFix()
	{
		const QByteArray xmlWithOrgChildren = makeProjectXml(126, QStringLiteral("Lead"), true);
		const mxm::ProjectApplyResult res = mxm::Engine::getSong()->applyProjectPayload(
			xmlWithOrgChildren, {}, {}, false);
		QVERIFY2(res.success, qPrintable(res.errorMessage));
		QCOMPARE(res.cancelled, false);
		QCOMPARE(res.fatalError, false);
	}

	void crunkDemoCleanOpenReopenAndNoOpSnapshot()
	{
#ifndef MXM_TEST_SOURCE_DIR
		QSKIP("MXM_TEST_SOURCE_DIR not defined");
#else
		const QString crunkPath = QString::fromUtf8(MXM_TEST_SOURCE_DIR)
			+ QStringLiteral("/data/projects/shorties/Crunk(Demo).mmp");
		const QFileInfo beforeInfo(crunkPath);
		QVERIFY2(beforeInfo.exists(), qPrintable(crunkPath));
		const qint64 beforeSize = beforeInfo.size();
		const qint64 beforeMtime = beforeInfo.lastModified().toMSecsSinceEpoch();

		const QString storePath = mxm::ProjectWorkingState::storePathForProject(crunkPath);
		ScopedStoreCleanup cleanup{storePath};
		mxm::ProjectWorkingState::removeStoreFiles(storePath);

		mxm::ProjectSessionController controller;
		QSignalSpy readySpy(&controller, &mxm::ProjectSessionController::projectReady);
		QSignalSpy failedSpy(&controller, &mxm::ProjectSessionController::projectFailed);

		const quint64 gen1 = controller.requestOpenFile(crunkPath, true, false);
		QTRY_VERIFY_WITH_TIMEOUT(readySpy.count() == 1 || failedSpy.count() == 1, 20000);
		QCOMPARE(failedSpy.count(), 0);
		QCOMPARE(controller.currentGeneration(), gen1);

		const auto& summary1 = controller.cachedNetChanges();
		QCOMPARE(summary1.additions, 0);
		QCOMPARE(summary1.modifications, 0);
		QCOMPARE(summary1.deletions, 0);
		QCOMPARE(summary1.differsFromSaved, false);
		QCOMPARE(summary1.pending, false);
		QCOMPARE(controller.metadata().differsFromSaved, false);
		if (controller.metadata().hasHistory)
		{
			QCOMPARE(controller.metadata().currentVersionNumber, 1);
		}
		QVERIFY(controller.workingState() != nullptr);
		QCOMPARE(controller.workingState()->status().differsFromSaved, false);

		// Wait beyond debounce interval and trigger a no-op full snapshot.
		QTest::qWait(400);
		const QByteArray noOpXml = mxm::Engine::getSong()->saveProjectToByteArray(true);
		QVERIFY(!noOpXml.isEmpty());
		const quint64 seq = controller.workingState()->enqueueStateUpdate(
			noOpXml, {}, {}, controller.baselineRevision(), 1);
		QVERIFY(controller.workingState()->waitForSequence(seq, 10000));
		QCoreApplication::processEvents();

		QCOMPARE(controller.cachedNetChanges().additions, 0);
		QCOMPARE(controller.cachedNetChanges().modifications, 0);
		QCOMPARE(controller.cachedNetChanges().deletions, 0);
		QCOMPARE(controller.cachedNetChanges().differsFromSaved, false);
		QCOMPARE(controller.workingState()->status().differsFromSaved, false);

		// Source file must remain completely untouched.
		const QFileInfo afterInfo(crunkPath);
		QCOMPARE(afterInfo.size(), beforeSize);
		QCOMPARE(afterInfo.lastModified().toMSecsSinceEpoch(), beforeMtime);

		// Close and reopen a second time -> still v1, 0/0/0, clean.
		controller.shutdownAsyncOrWait(true);

		mxm::ProjectSessionController controller2;
		QSignalSpy readySpy2(&controller2, &mxm::ProjectSessionController::projectReady);
		QSignalSpy failedSpy2(&controller2, &mxm::ProjectSessionController::projectFailed);

		controller2.requestOpenFile(crunkPath, true, false);
		QTRY_VERIFY_WITH_TIMEOUT(readySpy2.count() == 1 || failedSpy2.count() == 1, 20000);
		QCOMPARE(failedSpy2.count(), 0);
		QCOMPARE(controller2.cachedNetChanges().additions, 0);
		QCOMPARE(controller2.cachedNetChanges().modifications, 0);
		QCOMPARE(controller2.cachedNetChanges().deletions, 0);
		QCOMPARE(controller2.cachedNetChanges().differsFromSaved, false);
		QCOMPARE(controller2.workingState()->status().differsFromSaved, false);
		if (controller2.metadata().hasHistory)
		{
			QCOMPARE(controller2.metadata().currentVersionNumber, 1);
		}
		controller2.shutdownAsyncOrWait(true);
#endif
	}

	void staleRevisionAndSaveFailureLifecycle()
	{
		mxm::ProjectSessionController controller;
		QSignalSpy readySpy(&controller, &mxm::ProjectSessionController::projectReady);
		controller.requestNewProject();
		QTRY_VERIFY_WITH_TIMEOUT(readySpy.count() == 1, 10000);

		const quint64 gen = controller.currentGeneration();
		const quint64 baseRev1 = controller.baselineRevision();
		QVERIFY(baseRev1 > 0);
		QCOMPARE(controller.cachedNetChanges().additions, 0);
		QCOMPARE(controller.cachedNetChanges().modifications, 0);
		QCOMPARE(controller.cachedNetChanges().deletions, 0);

		// Publish working revision 2.
		mxm::NetChangeSummary rev2;
		rev2.baselineRevision = baseRev1;
		rev2.workingRevision = 2;
		rev2.differsFromSaved = true;
		rev2.additions = 3;
		rev2.modifications = 1;
		controller.updateCachedNetChanges(gen, rev2);
		QCOMPARE(controller.cachedNetChanges().additions, 3);
		QCOMPARE(controller.cachedNetChanges().modifications, 1);

		// Stale lower workingRevision in SAME generation must be ignored.
		mxm::NetChangeSummary staleWork;
		staleWork.baselineRevision = baseRev1;
		staleWork.workingRevision = 1;
		staleWork.differsFromSaved = false;
		staleWork.additions = 99;
		controller.updateCachedNetChanges(gen, staleWork);
		QCOMPARE(controller.cachedNetChanges().additions, 3);
		QCOMPARE(controller.cachedNetChanges().modifications, 1);

		// Save failure must preserve non-zero counts.
		controller.notifySaveFailed();
		QCOMPARE(controller.cachedNetChanges().additions, 3);
		QCOMPARE(controller.cachedNetChanges().modifications, 1);
		QCOMPARE(controller.cachedNetChanges().differsFromSaved, true);

		// Save success resets to clean zero and increments baselineRevision.
		const QByteArray savedXml = makeProjectXml(120, QStringLiteral("Synth"));
		controller.notifySaveSucceeded(QString(), savedXml, 1000, controller.metadata());
		const quint64 baseRev2 = controller.baselineRevision();
		QVERIFY(baseRev2 > baseRev1);
		QCOMPARE(controller.cachedNetChanges().additions, 0);
		QCOMPARE(controller.cachedNetChanges().modifications, 0);
		QCOMPARE(controller.cachedNetChanges().deletions, 0);
		QCOMPARE(controller.cachedNetChanges().differsFromSaved, false);

		// Stale result from previous baselineRevision in SAME generation must be ignored.
		controller.updateCachedNetChanges(gen, rev2);
		QCOMPARE(controller.cachedNetChanges().additions, 0);
		QCOMPARE(controller.cachedNetChanges().differsFromSaved, false);

		// In-place discard increments baselineRevision and keeps clean zero.
		controller.notifyInPlaceDiscardSucceeded(savedXml, controller.metadata());
		QVERIFY(controller.baselineRevision() > baseRev2);
		QCOMPARE(controller.cachedNetChanges().differsFromSaved, false);

		controller.shutdownAsyncOrWait(true);
	}

	void legacyFalseDirtyDbRepairedSafely()
	{
#ifndef MXM_TEST_SOURCE_DIR
		QSKIP("MXM_TEST_SOURCE_DIR not defined");
#else
		const QString crunkPath = QString::fromUtf8(MXM_TEST_SOURCE_DIR)
			+ QStringLiteral("/data/projects/shorties/Crunk(Demo).mmp");
		QFile crunkFile(crunkPath);
		QVERIFY(crunkFile.open(QIODevice::ReadOnly));
		const QByteArray legacyXml = crunkFile.readAll();
		crunkFile.close();
		const QByteArray upgradedXml = mxm::ProjectSemanticDiff::normalizeToCurrentProjectXml(legacyXml);
		QVERIFY(!upgradedXml.isEmpty());

		QTemporaryDir tmp;
		QVERIFY(tmp.isValid());
		const QString fakeProject = tmp.filePath(QStringLiteral("legacy.mmp"));
		writeRawFile(fakeProject, legacyXml);
		const QString storePath = tmp.filePath(QStringLiteral("legacy.sqlite"));

		// Seed a v1 store marked dirty_since_save = 1 with unupgraded baseline vs upgraded working XML.
		{
			mxm::ProjectWorkingState ws;
			QString err;
			QVERIFY2(ws.open(storePath, fakeProject, &err), qPrintable(err));
			QVERIFY(ws.applyAtomicBaselineAndState(legacyXml, fakeProject, 0, upgradedXml));
			ws.close();
		}
		{
			const QString conn = QStringLiteral("mxm_test_legacy_dirty_v1");
			{
				QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), conn);
				db.setDatabaseName(storePath);
				QVERIFY(db.open());
				QSqlQuery q(db);
				QVERIFY(q.exec(QStringLiteral(
					"INSERT OR REPLACE INTO meta (key, value) VALUES ('semantic_schema_version', '1');")));
				QVERIFY(q.exec(QStringLiteral(
					"UPDATE branch_state SET dirty_since_save = 1 WHERE branch_name = 'main';")));
				db.close();
			}
			QSqlDatabase::removeDatabase(conn);
		}

		// Opening must safely repair the false-positive dirty flag to 0.
		mxm::ProjectWorkingState reopened;
		QString err;
		QVERIFY2(reopened.open(storePath, fakeProject, &err), qPrintable(err));
		QCOMPARE(reopened.status().differsFromSaved, false);
		const auto light = mxm::ProjectWorkingState::readLightweightMetadata(storePath);
		QCOMPARE(light.dirtySinceSave, false);
		QCOMPARE(light.semanticSchemaVersion, mxm::ProjectSemanticDiff::kSemanticSchemaVersion);
		reopened.close();
#endif
	}

	void genuineDirtyRecoveryAndDeltaFormatting()
	{
		QTemporaryDir tmp;
		QVERIFY(tmp.isValid());
		const QString projectPath = tmp.filePath(QStringLiteral("edited.mmp"));
		const QByteArray baseXml = makeProjectXml(120, QStringLiteral("Bass"));
		const QByteArray editedXml = makeProjectXml(140, QStringLiteral("Bass"));
		writeRawFile(projectPath, baseXml);
		const QString storePath = tmp.filePath(QStringLiteral("edited.sqlite"));

		{
			mxm::ProjectWorkingState ws;
			QString err;
			QVERIFY2(ws.open(storePath, projectPath, &err), qPrintable(err));
			QVERIFY(ws.applyAtomicBaselineAndState(baseXml, projectPath, 0, editedXml));
			QCOMPARE(ws.status().differsFromSaved, true);
			ws.close();
		}

		// Reopen: genuine user edit must remain dirty and accurately counted.
		mxm::ProjectWorkingState reopened;
		QString err;
		QVERIFY2(reopened.open(storePath, projectPath, &err), qPrintable(err));
		QCOMPARE(reopened.status().differsFromSaved, true);
		const mxm::NetChangeSummary diff = reopened.computeNetChanges();
		QCOMPARE(diff.differsFromSaved, true);
		QCOMPARE(diff.modifications, 1);
		QCOMPARE(mxm::ProjectSemanticDiff::formatChangeCounts(diff),
			mxm::ProjectSemanticDiff::deltaSymbol() + QLatin1Char('1'));
		QVERIFY(!mxm::ProjectSemanticDiff::formatChangeCounts(diff).contains(QLatin1Char('~')));
		reopened.close();
	}

	void legacyDirtyDbWithModifiedDiskUpgradesSchemaVersion()
	{
		QTemporaryDir tmp;
		QVERIFY(tmp.isValid());
		const QString projectPath = tmp.filePath(QStringLiteral("diverged.mmp"));
		const QByteArray baseXml = makeProjectXml(120, QStringLiteral("Lead"));
		const QByteArray editedXml = makeProjectXml(135, QStringLiteral("Lead"));
		const QByteArray newerDiskXml = makeProjectXml(150, QStringLiteral("Lead"));
		writeRawFile(projectPath, baseXml);
		const QString storePath = tmp.filePath(QStringLiteral("diverged.sqlite"));

		{
			mxm::ProjectWorkingState ws;
			QString err;
			QVERIFY2(ws.open(storePath, projectPath, &err), qPrintable(err));
			QVERIFY(ws.applyAtomicBaselineAndState(baseXml, projectPath, 0, editedXml));
			ws.close();
		}

		// Force legacy schema version and modify the on-disk project file so disk != baseline.
		{
			const QString conn = QStringLiteral("mxm_test_legacy_dirty_diverged");
			{
				QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), conn);
				db.setDatabaseName(storePath);
				QVERIFY(db.open());
				QSqlQuery q(db);
				QVERIFY(q.exec(QStringLiteral(
					"INSERT OR REPLACE INTO meta (key, value) VALUES ('semantic_schema_version', '1');")));
				QVERIFY(q.exec(QStringLiteral(
					"UPDATE branch_state SET dirty_since_save = 1 WHERE branch_name = 'main';")));
				db.close();
			}
			QSqlDatabase::removeDatabase(conn);
		}
		writeRawFile(projectPath, newerDiskXml);

		// Reopening must keep genuine dirty edits AND persist the upgraded schema version
		// so future opens do not repeatedly re-run migration/diffing.
		mxm::ProjectWorkingState reopened;
		QString err;
		QVERIFY2(reopened.open(storePath, projectPath, &err), qPrintable(err));
		QCOMPARE(reopened.status().differsFromSaved, true);
		const auto light = mxm::ProjectWorkingState::readLightweightMetadata(storePath);
		QCOMPARE(light.dirtySinceSave, true);
		QCOMPARE(light.semanticSchemaVersion, mxm::ProjectSemanticDiff::kSemanticSchemaVersion);
		reopened.close();
	}

	void remixSwitchRestoresTargetBranchAndPayload()
	{
		QTemporaryDir tmp;
		QVERIFY(tmp.isValid());
		const QString projectPath = tmp.filePath(QStringLiteral("remixes.mmp"));
		writeRawFile(projectPath, makeProjectXml(110, QStringLiteral("BaseMarker")));
		const QString storePath = mxm::ProjectWorkingState::storePathForProject(projectPath);
		ScopedStoreCleanup cleanup{storePath};

		mxm::ProjectSessionController controller;
		QSignalSpy readySpy(&controller, &mxm::ProjectSessionController::projectReady);
		QSignalSpy failedSpy(&controller, &mxm::ProjectSessionController::projectFailed);
		controller.requestOpenFile(projectPath, true, false);
		QTRY_VERIFY_WITH_TIMEOUT(readySpy.count() == 1 || failedSpy.count() == 1, 20000);
		QCOMPARE(failedSpy.count(), 0);

		mxm::ProjectWorkingState* ws = controller.workingState();
		mxm::ProjectHistoryService* history = controller.historyService();
		QVERIFY(ws != nullptr);
		QVERIFY(ws->isOpen());
		QVERIFY(history != nullptr);
		QVERIFY(history->isInitialized());

		const auto remixA = history->createVariation(QStringLiteral("Remix A"), *ws, tmp.path());
		QVERIFY2(remixA.success, qPrintable(remixA.userErrorMessage));
		const QString remixABranch = history->currentInternalBranchName();
		const QByteArray remixAXml = makeProjectXml(121, QStringLiteral("RemixAMarker"));
		QVERIFY(ws->waitForSequence(ws->enqueueStateUpdate(remixAXml)));
		QVERIFY(ws->flush());

		const auto toMain = history->switchVariation(QStringLiteral("Main"), *ws, tmp.path());
		QVERIFY2(toMain.success, qPrintable(toMain.userErrorMessage));
		const auto remixB = history->createVariation(QStringLiteral("Remix B"), *ws, tmp.path());
		QVERIFY2(remixB.success, qPrintable(remixB.userErrorMessage));
		const QByteArray remixBXml = makeProjectXml(133, QStringLiteral("RemixBMarker"));
		QVERIFY(ws->waitForSequence(ws->enqueueStateUpdate(remixBXml)));
		QVERIFY(ws->flush());
		const auto backToMain = history->switchVariation(QStringLiteral("Main"), *ws, tmp.path());
		QVERIFY2(backToMain.success, qPrintable(backToMain.userErrorMessage));
		QVERIFY(history->currentVariationName() != QStringLiteral("Remix A"));

		const quint64 gen = controller.requestSwitchRemix(QStringLiteral("Remix A"));
		QTRY_VERIFY_WITH_TIMEOUT(readySpy.count() == 2 || failedSpy.count() == 1, 20000);
		QCOMPARE(failedSpy.count(), 0);
		QCOMPARE(controller.currentGeneration(), gen);
		QCOMPARE(history->currentInternalBranchName(), remixABranch);
		QCOMPARE(ws->status().activeBranch, remixABranch);

		const auto targetSnap = ws->readBranchSnapshot();
		QVERIFY(targetSnap.has_value());
		QVERIFY(targetSnap->stateXml.contains("RemixAMarker"));
		QVERIFY(!targetSnap->stateXml.contains("RemixBMarker"));
		QCOMPARE(ws->status().differsFromSaved, true);
		QVERIFY(controller.metadata().differsFromSaved);

		const QByteArray appliedXml = mxm::Engine::getSong()->saveProjectToByteArray(true);
		QVERIFY(appliedXml.contains("RemixAMarker"));
		QVERIFY(!appliedXml.contains("RemixBMarker"));

		controller.shutdownAsyncOrWait(true);
	}

	void failedAndCancelledOpensPreserveSessionAndEditCapture()
	{
		QTemporaryDir tmp;
		QVERIFY(tmp.isValid());
		const QString projectA = tmp.filePath(QStringLiteral("project-a.mmp"));
		writeRawFile(projectA, makeProjectXml(120, QStringLiteral("ProjectA")));
		const QString storeA = mxm::ProjectWorkingState::storePathForProject(projectA);
		ScopedStoreCleanup cleanupA{storeA};

		mxm::ProjectSessionController controller;
		QSignalSpy readySpy(&controller, &mxm::ProjectSessionController::projectReady);
		QSignalSpy failedSpy(&controller, &mxm::ProjectSessionController::projectFailed);
		QSignalSpy cancelledSpy(&controller, &mxm::ProjectSessionController::projectCancelled);
		controller.requestOpenFile(projectA, true, false);
		QTRY_VERIFY_WITH_TIMEOUT(readySpy.count() == 1 || failedSpy.count() == 1, 20000);
		QCOMPARE(failedSpy.count(), 0);

		mxm::ProjectWorkingState* oldWs = controller.workingState();
		mxm::ProjectHistoryService* oldHistory = controller.historyService();
		QVERIFY(oldWs != nullptr);
		QVERIFY(oldWs->isOpen());
		QVERIFY(oldHistory != nullptr);
		const QString oldStorePath = oldWs->storeFilePath();

		QByteArray editXml = makeProjectXml(130, QStringLiteral("EditAfterFailure"));
		int captures = 0;
		controller.setLiveSnapshotProvider(
			[&](bool, bool) -> mxm::ProjectSessionController::LiveSnapshotCapture {
				mxm::ProjectSessionController::LiveSnapshotCapture capture;
				capture.isIncremental = false;
				capture.hasChanges = true;
				capture.fullXml = editXml;
				++captures;
				return capture;
			});

		// Non-same-store failed open must keep the old working state/history usable.
		const QString missingB = tmp.filePath(QStringLiteral("missing-b.mmp"));
		controller.requestOpenFile(missingB, true, false);
		QTRY_VERIFY_WITH_TIMEOUT(failedSpy.count() == 1 || readySpy.count() == 2, 20000);
		QCOMPARE(failedSpy.count(), 1);
		QCOMPARE(controller.workingState(), oldWs);
		QVERIFY(oldWs->isOpen());
		QCOMPARE(controller.historyService(), oldHistory);
		QCOMPARE(oldWs->storeFilePath(), oldStorePath);

		controller.notifyProjectEdited();
		QTRY_VERIFY_WITH_TIMEOUT(captures >= 1, 2000);
		QVERIFY(oldWs->flush());
		QVERIFY(oldWs->readBranchSnapshot().has_value());
		QVERIFY(oldWs->readBranchSnapshot()->stateXml.contains("EditAfterFailure"));

		editXml = makeProjectXml(131, QStringLiteral("EditAfterSyncFlush"));
		const int capturesBeforeFlush = captures;
		controller.notifyProjectEdited();
		controller.flushPendingEditsSync();
		QCOMPARE(captures, capturesBeforeFlush + 1);
		QVERIFY(oldWs->readBranchSnapshot()->stateXml.contains("EditAfterSyncFlush"));

		// Same-store failed reload must also restore edit capture suppression.
		QVERIFY(QFile::remove(projectA));
		editXml = makeProjectXml(132, QStringLiteral("EditAfterSameStoreFailure"));
		const int capturesBeforeSameStore = captures;
		controller.requestDiscardChanges(projectA, false);
		QTRY_VERIFY_WITH_TIMEOUT(failedSpy.count() == 2 || readySpy.count() == 2, 20000);
		QCOMPARE(failedSpy.count(), 2);
		QCOMPARE(controller.workingState(), oldWs);
		QVERIFY(oldWs->isOpen());
		QCOMPARE(controller.historyService(), oldHistory);
		controller.notifyProjectEdited();
		controller.flushPendingEditsSync();
		QCOMPARE(captures, capturesBeforeSameStore + 1);
		QVERIFY(oldWs->readBranchSnapshot()->stateXml.contains("EditAfterSameStoreFailure"));

		// Cancelled open must dispose its replacement state but retain the old session.
		const QString projectC = tmp.filePath(QStringLiteral("cancel-c.mmp"));
		writeRawFile(projectC, makeLargeProjectXml(5000));
		editXml = makeProjectXml(134, QStringLiteral("EditAfterCancel"));
		controller.requestOpenFile(projectC, true, false);
		controller.requestCancel();
		QTRY_VERIFY_WITH_TIMEOUT(
			cancelledSpy.count() == 1 || failedSpy.count() >= 3 || readySpy.count() >= 2,
			20000);
		QCOMPARE(cancelledSpy.count(), 1);
		QCOMPARE(failedSpy.count(), 2);
		QCOMPARE(readySpy.count(), 1);
		QCOMPARE(controller.workingState(), oldWs);
		QVERIFY(oldWs->isOpen());
		QCOMPARE(controller.historyService(), oldHistory);

		const int capturesBeforeCancel = captures;
		controller.notifyProjectEdited();
		controller.flushPendingEditsSync();
		QCOMPARE(captures, capturesBeforeCancel + 1);
		QVERIFY(oldWs->readBranchSnapshot()->stateXml.contains("EditAfterCancel"));

		controller.shutdownAsyncOrWait(true);
	}

	void externalFileEditKeepsDirtyWorkingStateAndFlagsDiskChange()
	{
		QTemporaryDir tmp;
		QVERIFY(tmp.isValid());
		const QString projectPath = tmp.filePath(QStringLiteral("external.mmp"));
		const QByteArray baseXml = makeProjectXml(120, QStringLiteral("OriginalBase"));
		const QByteArray dirtyXml = makeProjectXml(142, QStringLiteral("UnsavedBeforeExternal"));
		// Disk now contains exactly the local dirty content. Recovery must still
		// report dirty relative to the stored saved baseline, not the external file.
		const QByteArray externalXml = dirtyXml;
		writeRawFile(projectPath, baseXml);
		const QString storePath = mxm::ProjectWorkingState::storePathForProject(projectPath);
		ScopedStoreCleanup cleanup{storePath};

		{
			mxm::ProjectWorkingState seed;
			QString err;
			QVERIFY2(seed.open(storePath, projectPath, &err), qPrintable(err));
			bool differs = false;
			QVERIFY2(seed.applyAtomicBaselineAndState(
				baseXml, projectPath, 0, dirtyXml, {}, {}, &differs, &err),
				qPrintable(err));
			QVERIFY(differs);
			seed.close();
		}
		writeRawFile(projectPath, externalXml);

		mxm::ProjectSessionController controller;
		QSignalSpy readySpy(&controller, &mxm::ProjectSessionController::projectReady);
		QSignalSpy failedSpy(&controller, &mxm::ProjectSessionController::projectFailed);
		controller.requestOpenFile(projectPath, true, false);
		QTRY_VERIFY_WITH_TIMEOUT(readySpy.count() == 1 || failedSpy.count() == 1, 20000);
		QCOMPARE(failedSpy.count(), 0);
		const mxm::ProjectTransitionResult result =
			readySpy.at(0).at(0).value<mxm::ProjectTransitionResult>();
		const QString warningText = result.warnings.join(QStringLiteral(" "));
		QVERIFY2(warningText.contains(QStringLiteral("modified outside MXM")), qPrintable(warningText));

		const QByteArray liveXml = mxm::Engine::getSong()->saveProjectToByteArray(true);
		QVERIFY(liveXml.contains("UnsavedBeforeExternal"));

		mxm::ProjectWorkingState* ws = controller.workingState();
		QVERIFY(ws != nullptr);
		QVERIFY(ws->isOpen());
		QCOMPARE(ws->listBranches(), QStringList{ QStringLiteral("main") });
		const auto activeSnap = ws->readBranchSnapshot();
		QVERIFY(activeSnap.has_value());
		QVERIFY(activeSnap->stateXml.contains("UnsavedBeforeExternal"));
		QCOMPARE(activeSnap->dirtySinceSave, true);
		QCOMPARE(ws->status().differsFromSaved, true);
		QCOMPARE(controller.metadata().differsFromSaved, true);
		QVERIFY(controller.cachedNetChanges().hasChanges());

		QString diskSha;
		QString diskErr;
		QCOMPARE(ws->checkCanonicalFileState(projectPath, &diskSha, &diskErr),
			mxm::CanonicalFileState::Modified);
		QVERIFY2(diskErr.isEmpty(), qPrintable(diskErr));
		QCOMPARE(diskSha, canonicalSha256(externalXml));

		controller.shutdownAsyncOrWait(true);
	}

	void switchToDiskSaveRemixPreservesUnsavedChangesAndLoadsDiskVersion()
	{
		QTemporaryDir tmp;
		QVERIFY(tmp.isValid());
		const QString projectPath = tmp.filePath(QStringLiteral("switch-remix.mmp"));
		const QByteArray baseXml = makeProjectXml(120, QStringLiteral("DiskBase"));
		const QByteArray dirtyXml = makeProjectXml(142, QStringLiteral("UnsavedLocalEdit"));
		const QByteArray externalXml = makeProjectXml(155, QStringLiteral("ExternalDiskEdit"));
		writeRawFile(projectPath, baseXml);
		const QString storePath = mxm::ProjectWorkingState::storePathForProject(projectPath);
		ScopedStoreCleanup cleanup{storePath};

		mxm::ProjectSessionController controller;
		QSignalSpy readySpy(&controller, &mxm::ProjectSessionController::projectReady);
		QSignalSpy failedSpy(&controller, &mxm::ProjectSessionController::projectFailed);
		controller.requestOpenFile(projectPath, true, false);
		QTRY_VERIFY_WITH_TIMEOUT(readySpy.count() == 1 || failedSpy.count() == 1, 20000);
		QCOMPARE(failedSpy.count(), 0);
		mxm::ProjectWorkingState* ws = controller.workingState();
		QVERIFY(ws != nullptr);
		QVERIFY(ws->isOpen());
		QVERIFY(ws->waitForSequence(ws->enqueueStateUpdate(dirtyXml)));
		QVERIFY(ws->flush());
		QCOMPARE(ws->status().differsFromSaved, true);
		writeRawFile(projectPath, externalXml);

		controller.requestSwitchToDiskVersion(projectPath, true);
		QTRY_VERIFY_WITH_TIMEOUT(readySpy.count() == 2 || failedSpy.count() == 1, 20000);
		QCOMPARE(failedSpy.count(), 0);
		QCOMPARE(readySpy.count(), 2);
		const mxm::ProjectTransitionResult result =
			readySpy.at(1).at(0).value<mxm::ProjectTransitionResult>();
		QVERIFY2(result.userMessage.contains(QStringLiteral("Saved unsaved changes as remix")),
			qPrintable(result.userMessage));

		const QByteArray liveXml = mxm::Engine::getSong()->saveProjectToByteArray(true);
		QVERIFY(liveXml.contains("ExternalDiskEdit"));
		QVERIFY(!liveXml.contains("UnsavedLocalEdit"));
		QCOMPARE(ws->activeBranch(), QStringLiteral("main"));
		const auto activeSnap = ws->readBranchSnapshot();
		QVERIFY(activeSnap.has_value());
		QVERIFY(activeSnap->stateXml.contains("ExternalDiskEdit"));
		QCOMPARE(activeSnap->dirtySinceSave, false);
		QCOMPARE(ws->status().differsFromSaved, false);
		const mxm::LightweightWorkingMetadata light =
			mxm::ProjectWorkingState::readLightweightMetadata(storePath);
		QCOMPARE(light.savedBaselineSha256, canonicalSha256(externalXml));
		QString diskErr;
		QCOMPARE(ws->checkCanonicalFileState(projectPath, nullptr, &diskErr),
			mxm::CanonicalFileState::Unchanged);
		QVERIFY2(diskErr.isEmpty(), qPrintable(diskErr));

		mxm::ProjectHistoryService* history = controller.historyService();
		QVERIFY(history != nullptr);
		QVERIFY(history->isInitialized());
		const auto variations = history->listVariations(ws);
		QCOMPARE(variations.size(), std::size_t{2});
		QString remixName;
		for (const auto& variation : variations)
		{
			if (variation.name.compare(QStringLiteral("Main"), Qt::CaseInsensitive) != 0)
			{
				remixName = variation.name;
				const auto remixSnap = ws->readBranchSnapshot(variation.internalBranchName);
				QVERIFY(remixSnap.has_value());
				QVERIFY(remixSnap->stateXml.contains("UnsavedLocalEdit"));
				QCOMPARE(remixSnap->dirtySinceSave, false);
			}
		}
		QVERIFY2(remixName.startsWith(QStringLiteral("Unsaved Remix ")), qPrintable(remixName));
		const auto versions = history->listVersions(remixName);
		QVERIFY(!versions.empty());
		const auto savedRemixXml = history->inspectVersionXml(versions.front().internalId);
		QVERIFY(savedRemixXml.has_value());
		QVERIFY(savedRemixXml->contains("UnsavedLocalEdit"));

		controller.shutdownAsyncOrWait(true);
	}

	void switchToDiskDiscardLoadsDiskVersionAndClearsDirtyState()
	{
		QTemporaryDir tmp;
		QVERIFY(tmp.isValid());
		const QString projectPath = tmp.filePath(QStringLiteral("switch-discard.mmp"));
		const QByteArray baseXml = makeProjectXml(120, QStringLiteral("DiskBase"));
		const QByteArray dirtyXml = makeProjectXml(142, QStringLiteral("UnsavedLocalEdit"));
		const QByteArray externalXml = makeProjectXml(155, QStringLiteral("ExternalDiskEdit"));
		writeRawFile(projectPath, baseXml);
		const QString storePath = mxm::ProjectWorkingState::storePathForProject(projectPath);
		ScopedStoreCleanup cleanup{storePath};

		mxm::ProjectSessionController controller;
		QSignalSpy readySpy(&controller, &mxm::ProjectSessionController::projectReady);
		QSignalSpy failedSpy(&controller, &mxm::ProjectSessionController::projectFailed);
		controller.requestOpenFile(projectPath, true, false);
		QTRY_VERIFY_WITH_TIMEOUT(readySpy.count() == 1 || failedSpy.count() == 1, 20000);
		QCOMPARE(failedSpy.count(), 0);
		mxm::ProjectWorkingState* ws = controller.workingState();
		QVERIFY(ws != nullptr);
		QVERIFY(ws->isOpen());
		QVERIFY(ws->waitForSequence(ws->enqueueStateUpdate(dirtyXml)));
		QVERIFY(ws->flush());
		writeRawFile(projectPath, externalXml);

		controller.requestSwitchToDiskVersion(projectPath, false);
		QTRY_VERIFY_WITH_TIMEOUT(readySpy.count() == 2 || failedSpy.count() == 1, 20000);
		QCOMPARE(failedSpy.count(), 0);
		QCOMPARE(readySpy.count(), 2);

		const QByteArray liveXml = mxm::Engine::getSong()->saveProjectToByteArray(true);
		QVERIFY(liveXml.contains("ExternalDiskEdit"));
		QVERIFY(!liveXml.contains("UnsavedLocalEdit"));
		const auto activeSnap = ws->readBranchSnapshot();
		QVERIFY(activeSnap.has_value());
		QVERIFY(activeSnap->stateXml.contains("ExternalDiskEdit"));
		QVERIFY(!activeSnap->stateXml.contains("UnsavedLocalEdit"));
		QCOMPARE(activeSnap->dirtySinceSave, false);
		QCOMPARE(ws->status().differsFromSaved, false);
		const mxm::LightweightWorkingMetadata light =
			mxm::ProjectWorkingState::readLightweightMetadata(storePath);
		QCOMPARE(light.savedBaselineSha256, canonicalSha256(externalXml));
		QCOMPARE(ws->checkCanonicalFileState(projectPath),
			mxm::CanonicalFileState::Unchanged);
		mxm::ProjectHistoryService* history = controller.historyService();
		QVERIFY(history != nullptr);
		QCOMPARE(history->listVariations(ws).size(), std::size_t{1});

		controller.shutdownAsyncOrWait(true);
	}

	void cancelledAndFailedRemixSwitchPreserveSessionState()
	{
		QTemporaryDir tmp;
		QVERIFY(tmp.isValid());
		const QString projectPath = tmp.filePath(QStringLiteral("switch-rollback.mmp"));
		writeRawFile(projectPath, makeProjectXml(110, QStringLiteral("BaseMarker")));
		const QString storePath = mxm::ProjectWorkingState::storePathForProject(projectPath);
		ScopedStoreCleanup cleanup{storePath};

		mxm::ProjectSessionController controller;
		QSignalSpy readySpy(&controller, &mxm::ProjectSessionController::projectReady);
		QSignalSpy failedSpy(&controller, &mxm::ProjectSessionController::projectFailed);
		QSignalSpy cancelledSpy(&controller, &mxm::ProjectSessionController::projectCancelled);
		controller.requestOpenFile(projectPath, true, false);
		QTRY_VERIFY_WITH_TIMEOUT(readySpy.count() == 1 || failedSpy.count() == 1, 20000);
		QCOMPARE(failedSpy.count(), 0);

		mxm::ProjectWorkingState* ws = controller.workingState();
		mxm::ProjectHistoryService* history = controller.historyService();
		QVERIFY(ws != nullptr);
		QVERIFY(ws->isOpen());
		QVERIFY(history != nullptr);
		QVERIFY(history->isInitialized());

		// Create two remix branches; one gets a corrupt working snapshot to force
		// Song apply failure, the other a large valid snapshot for cancellation.
		const auto remixA = history->createVariation(QStringLiteral("Remix A"), *ws, tmp.path());
		QVERIFY2(remixA.success, qPrintable(remixA.userErrorMessage));
		const auto backToMain1 = history->switchVariation(QStringLiteral("Main"), *ws, tmp.path());
		QVERIFY2(backToMain1.success, qPrintable(backToMain1.userErrorMessage));
		const auto remixB = history->createVariation(QStringLiteral("Remix B"), *ws, tmp.path());
		QVERIFY2(remixB.success, qPrintable(remixB.userErrorMessage));
		const QByteArray largeXml = makeLargeProjectXml(600);
		QVERIFY(ws->waitForSequence(ws->enqueueStateUpdate(largeXml)));
		QVERIFY(ws->flush());
		const auto backToMain2 = history->switchVariation(QStringLiteral("Main"), *ws, tmp.path());
		QVERIFY2(backToMain2.success, qPrintable(backToMain2.userErrorMessage));

		const QByteArray mainDirtyXml = makeProjectXml(111, QStringLiteral("MainCurrentEdit"));
		QVERIFY(ws->waitForSequence(ws->enqueueStateUpdate(mainDirtyXml)));
		QVERIFY(ws->flush());

		// Corrupt Remix A's persisted working snapshot so Song apply fails.
		{
			const QString conn = QStringLiteral("mxm_test_corrupt_remix_a");
			{
				QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), conn);
				db.setDatabaseName(storePath);
				QVERIFY(db.open());
				QSqlQuery q(db);
				q.prepare(QStringLiteral(
					"UPDATE branch_state SET state_xml = :xml WHERE branch_name = :b;"));
				q.bindValue(QStringLiteral(":xml"), QByteArrayLiteral("<lmms-project><broken"));
				q.bindValue(QStringLiteral(":b"), QStringLiteral("variation/remix-a"));
				QVERIFY(q.exec());
				q.prepare(QStringLiteral(
					"DELETE FROM working_objects WHERE branch_name = :b;"));
				q.bindValue(QStringLiteral(":b"), QStringLiteral("variation/remix-a"));
				QVERIFY(q.exec());
				db.close();
			}
			QSqlDatabase::removeDatabase(conn);
		}

		const QString oldBranch = history->currentInternalBranchName();
		QCOMPARE(oldBranch, QStringLiteral("main"));
		const auto versionsBefore = history->listVersions();
		QVERIFY(!versionsBefore.empty());
		const QString oldHeadVersionId = versionsBefore.front().internalId;
		const QByteArray oldSongXml = mxm::Engine::getSong()->saveProjectToByteArray(true);
		QVERIFY(oldSongXml.contains("BaseMarker"));

		auto assertOldSessionIntact = [&]() {
			QCOMPARE(controller.workingState(), ws);
			QVERIFY(ws->isOpen());
			QCOMPARE(ws->activeBranch(), QStringLiteral("main"));
			QCOMPARE(ws->status().activeBranch, QStringLiteral("main"));
			QCOMPARE(history->currentInternalBranchName(), QStringLiteral("main"));
			const auto versions = history->listVersions();
			QVERIFY(!versions.empty());
			QCOMPARE(versions.front().internalId, oldHeadVersionId);
			QCOMPARE(static_cast<int>(history->listVariations(ws).size()), 3);
			const auto snap = ws->readBranchSnapshot();
			QVERIFY(snap.has_value());
			QVERIFY(snap->stateXml.contains("MainCurrentEdit"));
			QVERIFY(!snap->stateXml.contains("Remix"));
			QCOMPARE(ws->status().differsFromSaved, true);
			const QByteArray songXml = mxm::Engine::getSong()->saveProjectToByteArray(true);
			QVERIFY(songXml.contains("BaseMarker"));
			QVERIFY(!songXml.contains("Remix"));
			QVERIFY(!songXml.contains("MainCurrentEdit"));
		};

		// Failed same-store swap: prepare must not switch branch/HEAD, and Song
		// remains the old model after apply fails.
		controller.requestSwitchRemix(QStringLiteral("Remix A"));
		QTRY_VERIFY_WITH_TIMEOUT(failedSpy.count() == 1 || readySpy.count() == 2, 20000);
		QCOMPARE(failedSpy.count(), 1);
		assertOldSessionIntact();

		// Cancelled same-store swap during Applying: still no working-state/HEAD
		// mutation despite prepare having completed.
		quint64 targetGen = 0;
		const QMetaObject::Connection cancelConn = QObject::connect(
			&controller,
			&mxm::ProjectSessionController::progressChanged,
			&controller,
			[&](quint64 gen,
				mxm::ProjectLifecycleState phase,
				int,
				int,
				const QString&,
				bool) {
				if (targetGen != 0
					&& gen == targetGen
					&& phase == mxm::ProjectLifecycleState::Applying)
				{
					controller.requestCancel();
				}
			});
		targetGen = controller.requestSwitchRemix(QStringLiteral("Remix B"));
		QTRY_VERIFY_WITH_TIMEOUT(cancelledSpy.count() == 1 || failedSpy.count() == 2, 20000);
		QObject::disconnect(cancelConn);
		QCOMPARE(cancelledSpy.count(), 1);
		QCOMPARE(failedSpy.count(), 1);
		assertOldSessionIntact();

		controller.shutdownAsyncOrWait(true);
	}

	void failedAndCancelledDiscardReloadPreserveDirtyWorkingSnapshot()
	{
		QTemporaryDir tmp;
		QVERIFY(tmp.isValid());
		const QString projectPath = tmp.filePath(QStringLiteral("discard-rollback.mmp"));
		writeRawFile(projectPath, makeProjectXml(120, QStringLiteral("DiskBaseMarker")));
		const QString storePath = mxm::ProjectWorkingState::storePathForProject(projectPath);
		ScopedStoreCleanup cleanup{storePath};

		mxm::ProjectSessionController controller;
		QSignalSpy readySpy(&controller, &mxm::ProjectSessionController::projectReady);
		QSignalSpy failedSpy(&controller, &mxm::ProjectSessionController::projectFailed);
		QSignalSpy cancelledSpy(&controller, &mxm::ProjectSessionController::projectCancelled);
		controller.requestOpenFile(projectPath, true, false);
		QTRY_VERIFY_WITH_TIMEOUT(readySpy.count() == 1 || failedSpy.count() == 1, 20000);
		QCOMPARE(failedSpy.count(), 0);

		mxm::ProjectWorkingState* ws = controller.workingState();
		QVERIFY(ws != nullptr);
		QVERIFY(ws->isOpen());
		const QByteArray dirtyXml = makeProjectXml(126, QStringLiteral("WorkingDirtyKeep"));
		QVERIFY(ws->waitForSequence(ws->enqueueStateUpdate(dirtyXml)));
		QVERIFY(ws->flush());
		QCOMPARE(ws->status().differsFromSaved, true);
		QVERIFY(ws->readBranchSnapshot().has_value());
		QVERIFY(ws->readBranchSnapshot()->stateXml.contains("WorkingDirtyKeep"));

		auto assertDirtySnapshotIntact = [&]() {
			QCOMPARE(controller.workingState(), ws);
			QVERIFY(ws->isOpen());
			QCOMPARE(ws->activeBranch(), QStringLiteral("main"));
			QCOMPARE(ws->status().differsFromSaved, true);
			const auto snap = ws->readBranchSnapshot();
			QVERIFY(snap.has_value());
			QVERIFY(snap->stateXml.contains("WorkingDirtyKeep"));
			QVERIFY(!snap->stateXml.contains("DiskBaseMarker"));
			const QByteArray songXml = mxm::Engine::getSong()->saveProjectToByteArray(true);
			QVERIFY(songXml.contains("DiskBaseMarker"));
			QVERIFY(!songXml.contains("DiskNewMarker"));
			QVERIFY(!songXml.contains("<broken"));
		};

		// Failed discard: prepare reads corrupt disk data but must not reset the
		// live dirty working snapshot before Song apply succeeds.
		writeRawFile(projectPath, QByteArrayLiteral("<lmms-project><broken"));
		controller.requestDiscardChanges(projectPath, false);
		QTRY_VERIFY_WITH_TIMEOUT(failedSpy.count() == 1 || readySpy.count() == 2, 20000);
		QCOMPARE(failedSpy.count(), 1);
		assertDirtySnapshotIntact();

		// Cancelled discard during Applying must also keep the dirty snapshot.
		writeRawFile(projectPath, makeProjectXml(142, QStringLiteral("DiskNewMarker")));
		quint64 targetGen = 0;
		const QMetaObject::Connection cancelConn = QObject::connect(
			&controller,
			&mxm::ProjectSessionController::progressChanged,
			&controller,
			[&](quint64 gen,
				mxm::ProjectLifecycleState phase,
				int,
				int,
				const QString&,
				bool) {
				if (targetGen != 0
					&& gen == targetGen
					&& phase == mxm::ProjectLifecycleState::Applying)
				{
					controller.requestCancel();
				}
			});
		targetGen = controller.requestDiscardChanges(projectPath, false);
		QTRY_VERIFY_WITH_TIMEOUT(cancelledSpy.count() == 1 || failedSpy.count() == 2, 20000);
		QObject::disconnect(cancelConn);
		QCOMPARE(cancelledSpy.count(), 1);
		QCOMPARE(failedSpy.count(), 1);
		assertDirtySnapshotIntact();

		controller.shutdownAsyncOrWait(true);
	}

	void versionRestoreFailureAndCancelKeepWorkingStateCoherent()
	{
		QTemporaryDir tmp;
		QVERIFY(tmp.isValid());
		const QString projectPath = tmp.filePath(QStringLiteral("restore-rollback.mmp"));
		const QByteArray v1Xml = makeProjectXml(120, QStringLiteral("V1Marker"));
		writeRawFile(projectPath, v1Xml);
		const QString storePath = mxm::ProjectWorkingState::storePathForProject(projectPath);
		ScopedStoreCleanup cleanup{storePath};

		mxm::ProjectSessionController controller;
		QSignalSpy readySpy(&controller, &mxm::ProjectSessionController::projectReady);
		QSignalSpy failedSpy(&controller, &mxm::ProjectSessionController::projectFailed);
		QSignalSpy cancelledSpy(&controller, &mxm::ProjectSessionController::projectCancelled);
		controller.requestOpenFile(projectPath, true, false);
		QTRY_VERIFY_WITH_TIMEOUT(readySpy.count() == 1 || failedSpy.count() == 1, 20000);
		QCOMPARE(failedSpy.count(), 0);

		mxm::ProjectWorkingState* ws = controller.workingState();
		mxm::ProjectHistoryService* history = controller.historyService();
		QVERIFY(ws != nullptr);
		QVERIFY(ws->isOpen());
		QVERIFY(history != nullptr);
		QVERIFY(history->isInitialized());

		const QByteArray v2Xml = makeProjectXml(132, QStringLiteral("V2Marker"));
		const auto saved2 = history->recordSave(v2Xml, *ws, tmp.path(), QStringLiteral("Second"));
		QVERIFY2(saved2.success, qPrintable(saved2.userErrorMessage));
		const QString v2Id = saved2.versionId;
		const QByteArray unsavedXml = makeProjectXml(140, QStringLiteral("UnsavedBeforeRestore"));
		QVERIFY(ws->waitForSequence(ws->enqueueStateUpdate(unsavedXml)));
		QVERIFY(ws->flush());
		QCOMPARE(ws->status().differsFromSaved, true);

		const QString oldBranch = history->currentInternalBranchName();
		const auto versionsBefore = history->listVersions();
		QVERIFY(versionsBefore.size() >= 2);
		const QString oldTipId = versionsBefore.front().internalId;
		const int oldVersionNumber = history->currentVersionNumber();

		auto assertUnpublishedWorkIntact = [&]() {
			QCOMPARE(controller.workingState(), ws);
			QVERIFY(ws->isOpen());
			QCOMPARE(ws->activeBranch(), oldBranch);
			QCOMPARE(ws->status().activeBranch, oldBranch);
			const auto snap = ws->readBranchSnapshot();
			QVERIFY(snap.has_value());
			QVERIFY(snap->stateXml.contains("UnsavedBeforeRestore"));
			QCOMPARE(ws->status().differsFromSaved, true);
			QCOMPARE(history->currentInternalBranchName(), oldBranch);
			const auto versions = history->listVersions();
			QCOMPARE(static_cast<int>(versions.size()), static_cast<int>(versionsBefore.size()));
			QCOMPARE(versions.front().internalId, oldTipId);
			QCOMPARE(history->currentVersionNumber(), oldVersionNumber);
			const QByteArray songXml = mxm::Engine::getSong()->saveProjectToByteArray(true);
			QVERIFY(songXml.contains("V1Marker"));
			QVERIFY(!songXml.contains("V2Marker"));
			QVERIFY(!songXml.contains("UnsavedBeforeRestore"));
		};

		// Cancelled history version restore during Applying must not create the
		// safety checkpoint or overwrite the working snapshot.
		quint64 targetGen = 0;
		const QMetaObject::Connection cancelConn = QObject::connect(
			&controller,
			&mxm::ProjectSessionController::progressChanged,
			&controller,
			[&](quint64 gen,
				mxm::ProjectLifecycleState phase,
				int,
				int,
				const QString&,
				bool) {
				if (targetGen != 0
					&& gen == targetGen
					&& phase == mxm::ProjectLifecycleState::Applying)
				{
					controller.requestCancel();
				}
			});
		targetGen = controller.requestRestoreVersionFromHistory(
			v2Id, projectPath, tmp.path(), true);
		QTRY_VERIFY_WITH_TIMEOUT(cancelledSpy.count() == 1 || failedSpy.count() == 1, 20000);
		QObject::disconnect(cancelConn);
		QCOMPARE(cancelledSpy.count(), 1);
		QCOMPARE(failedSpy.count(), 0);
		assertUnpublishedWorkIntact();

		// Failed direct XML restore apply leaves working state/history untouched.
		controller.requestRestoreVersion(
			QByteArrayLiteral("<lmms-project><broken"), projectPath, tmp.path());
		QTRY_VERIFY_WITH_TIMEOUT(failedSpy.count() == 1 || readySpy.count() == 2, 20000);
		QCOMPARE(failedSpy.count(), 1);
		assertUnpublishedWorkIntact();

		// Failed history restore preview (bad version id) also does nothing.
		controller.requestRestoreVersionFromHistory(
			QStringLiteral("000000000000"), projectPath, tmp.path(), true);
		QTRY_VERIFY_WITH_TIMEOUT(failedSpy.count() == 2 || readySpy.count() == 2, 20000);
		QCOMPARE(failedSpy.count(), 2);
		assertUnpublishedWorkIntact();

		// Successful history restore commits the safety checkpoint and restored
		// working snapshot only in the finalize/commit phase.
		controller.requestRestoreVersionFromHistory(v2Id, projectPath, tmp.path(), true);
		QTRY_VERIFY_WITH_TIMEOUT(readySpy.count() == 2 || failedSpy.count() == 3, 20000);
		QCOMPARE(failedSpy.count(), 2);
		QCOMPARE(readySpy.count(), 2);

		const QByteArray restoredSongXml = mxm::Engine::getSong()->saveProjectToByteArray(true);
		QVERIFY(restoredSongXml.contains("V2Marker"));
		QVERIFY(!restoredSongXml.contains("UnsavedBeforeRestore"));
		const auto restoredSnap = ws->readBranchSnapshot();
		QVERIFY(restoredSnap.has_value());
		QVERIFY(restoredSnap->stateXml.contains("V2Marker"));
		QVERIFY(!restoredSnap->stateXml.contains("UnsavedBeforeRestore"));

		const auto versionsAfter = history->listVersions();
		QCOMPARE(static_cast<int>(versionsAfter.size()), static_cast<int>(versionsBefore.size()) + 1);
		QVERIFY(versionsAfter.front().isAutomaticCheckpoint);
		const auto checkpointXml = history->inspectVersionXml(versionsAfter.front().internalId);
		QVERIFY(checkpointXml.has_value());
		QVERIFY(checkpointXml->contains("UnsavedBeforeRestore"));

		controller.shutdownAsyncOrWait(true);
	}

	void cleanActiveRemixSurvivesReopenWithoutDiskOverwrite()
	{
		QTemporaryDir tmp;
		QVERIFY(tmp.isValid());
		const QString projectPath = tmp.filePath(QStringLiteral("clean-remix-reopen.mmp"));
		const QByteArray diskXml = makeProjectXml(120, QStringLiteral("DiskMainMarker"));
		const QByteArray remixDraftXml = makeProjectXml(132, QStringLiteral("RemixADraftMarker"));
		writeRawFile(projectPath, diskXml);
		const QString storePath = mxm::ProjectWorkingState::storePathForProject(projectPath);
		ScopedStoreCleanup cleanup{storePath};
		const QString diskSha = canonicalSha256(diskXml);

		{
			mxm::ProjectSessionController controller;
			QSignalSpy readySpy(&controller, &mxm::ProjectSessionController::projectReady);
			QSignalSpy failedSpy(&controller, &mxm::ProjectSessionController::projectFailed);
			controller.requestOpenFile(projectPath, true, false);
			QTRY_VERIFY_WITH_TIMEOUT(readySpy.count() == 1 || failedSpy.count() == 1, 20000);
			QCOMPARE(failedSpy.count(), 0);
			mxm::ProjectWorkingState* ws = controller.workingState();
			QVERIFY(ws != nullptr);
			QVERIFY(ws->isOpen());
			QVERIFY(ws->waitForSequence(ws->enqueueStateUpdate(remixDraftXml)));
			QVERIFY(ws->flush());

			controller.requestCreateRemix(QStringLiteral("Remix A"));
			QTRY_VERIFY_WITH_TIMEOUT(readySpy.count() == 2 || failedSpy.count() == 1, 20000);
			QCOMPARE(failedSpy.count(), 0);
			QCOMPARE(readySpy.count(), 2);
			QCOMPARE(ws->activeBranch(), QStringLiteral("variation/remix-a"));
			const auto snap = ws->readBranchSnapshot();
			QVERIFY(snap.has_value());
			QVERIFY(snap->stateXml.contains("RemixADraftMarker"));
			QCOMPARE(snap->dirtySinceSave, false);
			controller.shutdownAsyncOrWait(true);
		}

		mxm::ProjectSessionController reopened;
		QSignalSpy readySpy(&reopened, &mxm::ProjectSessionController::projectReady);
		QSignalSpy failedSpy(&reopened, &mxm::ProjectSessionController::projectFailed);
		reopened.requestOpenFile(projectPath, true, false);
		QTRY_VERIFY_WITH_TIMEOUT(readySpy.count() == 1 || failedSpy.count() == 1, 20000);
		QCOMPARE(failedSpy.count(), 0);
		QCOMPARE(readySpy.count(), 1);
		const mxm::ProjectTransitionResult result =
			readySpy.at(0).at(0).value<mxm::ProjectTransitionResult>();
		const QString warningText = result.warnings.join(QStringLiteral(" "));
		QVERIFY2(!warningText.contains(QStringLiteral("modified outside MXM")), qPrintable(warningText));

		const QByteArray liveXml = mxm::Engine::getSong()->saveProjectToByteArray(true);
		QVERIFY(liveXml.contains("RemixADraftMarker"));
		QVERIFY(!liveXml.contains("DiskMainMarker"));

		mxm::ProjectWorkingState* ws = reopened.workingState();
		QVERIFY(ws != nullptr);
		QVERIFY(ws->isOpen());
		QCOMPARE(ws->activeBranch(), QStringLiteral("variation/remix-a"));
		const auto snap = ws->readBranchSnapshot();
		QVERIFY(snap.has_value());
		QVERIFY(snap->stateXml.contains("RemixADraftMarker"));
		QCOMPARE(snap->dirtySinceSave, false);
		const mxm::LightweightWorkingMetadata light =
			mxm::ProjectWorkingState::readLightweightMetadata(storePath);
		QCOMPARE(light.savedBaselineSha256, diskSha);
		QCOMPARE(ws->checkCanonicalFileState(projectPath),
			mxm::CanonicalFileState::Unchanged);
		reopened.shutdownAsyncOrWait(true);
	}

	void dirtyRemixSwitchUsesTargetBranchSavedBaseline()
	{
		QTemporaryDir tmp;
		QVERIFY(tmp.isValid());
		const QString projectPath = tmp.filePath(QStringLiteral("dirty-remix-baseline.mmp"));
		const QByteArray baseXml = makeProjectXml(120, QStringLiteral("BaseMarker"));
		const QByteArray remixV1Xml = makeProjectXml(132, QStringLiteral("RemixV1Marker"));
		writeRawFile(projectPath, baseXml);
		const QString storePath = mxm::ProjectWorkingState::storePathForProject(projectPath);
		ScopedStoreCleanup cleanup{storePath};

		mxm::ProjectSessionController controller;
		QSignalSpy readySpy(&controller, &mxm::ProjectSessionController::projectReady);
		QSignalSpy failedSpy(&controller, &mxm::ProjectSessionController::projectFailed);
		controller.requestOpenFile(projectPath, true, false);
		QTRY_VERIFY_WITH_TIMEOUT(readySpy.count() == 1 || failedSpy.count() == 1, 20000);
		QCOMPARE(failedSpy.count(), 0);
		mxm::ProjectWorkingState* ws = controller.workingState();
		QVERIFY(ws != nullptr);
		QVERIFY(ws->isOpen());
		QVERIFY(ws->waitForSequence(ws->enqueueStateUpdate(remixV1Xml)));
		QVERIFY(ws->flush());
		controller.requestCreateRemix(QStringLiteral("Remix A"));
		QTRY_VERIFY_WITH_TIMEOUT(readySpy.count() == 2 || failedSpy.count() == 1, 20000);
		QCOMPARE(failedSpy.count(), 0);

		// Make Remix A dirty by editing it back to the exact clean Main content.
		QVERIFY(ws->waitForSequence(ws->enqueueStateUpdate(baseXml)));
		QVERIFY(ws->flush());
		QCOMPARE(ws->status().differsFromSaved, true);

		controller.requestSwitchRemix(QStringLiteral("Main"));
		QTRY_VERIFY_WITH_TIMEOUT(readySpy.count() == 3 || failedSpy.count() == 1, 20000);
		QCOMPARE(failedSpy.count(), 0);
		controller.requestSwitchRemix(QStringLiteral("Remix A"));
		QTRY_VERIFY_WITH_TIMEOUT(readySpy.count() == 4 || failedSpy.count() == 1, 20000);
		QCOMPARE(failedSpy.count(), 0);
		QCOMPARE(readySpy.count(), 4);

		QCOMPARE(ws->status().differsFromSaved, true);
		QCOMPARE(controller.metadata().differsFromSaved, true);
		QVERIFY(controller.cachedNetChanges().hasChanges());
		const QByteArray liveXml = mxm::Engine::getSong()->saveProjectToByteArray(true);
		QVERIFY(liveXml.contains("BaseMarker"));
		controller.shutdownAsyncOrWait(true);
	}

	void cleanHistoryTransitionsPreserveCanonicalBaselineIdentity()
	{
		QTemporaryDir tmp;
		QVERIFY(tmp.isValid());
		const QString projectPath = tmp.filePath(QStringLiteral("clean-history.mmp"));
		const QByteArray diskXml = makeProjectXml(120, QStringLiteral("DiskMainMarker"));
		writeRawFile(projectPath, diskXml);
		const QString storePath = mxm::ProjectWorkingState::storePathForProject(projectPath);
		ScopedStoreCleanup cleanup{storePath};
		const qint64 diskMtime = QFileInfo(projectPath).lastModified().toMSecsSinceEpoch();
		const QString diskSha = canonicalSha256(diskXml);
		QVERIFY(!diskSha.isEmpty());

		mxm::ProjectSessionController controller;
		QSignalSpy readySpy(&controller, &mxm::ProjectSessionController::projectReady);
		QSignalSpy failedSpy(&controller, &mxm::ProjectSessionController::projectFailed);
		controller.requestOpenFile(projectPath, true, false);
		QTRY_VERIFY_WITH_TIMEOUT(readySpy.count() == 1 || failedSpy.count() == 1, 20000);
		QCOMPARE(failedSpy.count(), 0);
		QCOMPARE(readySpy.count(), 1);

		mxm::ProjectWorkingState* ws = controller.workingState();
		mxm::ProjectHistoryService* history = controller.historyService();
		QVERIFY(ws != nullptr);
		QVERIFY(ws->isOpen());
		QVERIFY(history != nullptr);
		QVERIFY(history->isInitialized());

		mxm::LightweightWorkingMetadata light =
			mxm::ProjectWorkingState::readLightweightMetadata(storePath);
		QCOMPARE(light.savedBaselineSha256, diskSha);
		QCOMPARE(light.savedBaselineMtimeMs, diskMtime);

		// Create a remix from an unsaved Main draft. The new remix starts clean
		// relative to its own saved version, but the canonical disk file is still DiskMainMarker.
		const QByteArray remixDraftXml = makeProjectXml(126, QStringLiteral("RemixADraftMarker"));
		const QByteArray remixEditedXml = makeProjectXml(132, QStringLiteral("RemixAEditedMarker"));
		QVERIFY(ws->waitForSequence(ws->enqueueStateUpdate(remixDraftXml)));
		QVERIFY(ws->flush());
		QCOMPARE(ws->status().differsFromSaved, true);

		controller.requestCreateRemix(QStringLiteral("Remix A"));
		QTRY_VERIFY_WITH_TIMEOUT(readySpy.count() == 2 || failedSpy.count() == 1, 20000);
		QCOMPARE(failedSpy.count(), 0);
		QCOMPARE(readySpy.count(), 2);
		QCOMPARE(history->currentVariationName(), QStringLiteral("Remix A"));
		QCOMPARE(ws->status().differsFromSaved, false);
		light = mxm::ProjectWorkingState::readLightweightMetadata(storePath);
		QCOMPARE(light.savedBaselineSha256, diskSha);
		QCOMPARE(light.savedBaselineMtimeMs, diskMtime);
		QCOMPARE(light.dirtySinceSave, false);
		QCOMPARE(readRawFile(projectPath), diskXml);

		// Switch to clean Main and back to clean Remix A (whose content differs from disk).
		controller.requestSwitchRemix(QStringLiteral("Main"));
		QTRY_VERIFY_WITH_TIMEOUT(readySpy.count() == 3 || failedSpy.count() == 1, 20000);
		QCOMPARE(failedSpy.count(), 0);
		QCOMPARE(readySpy.count(), 3);
		QCOMPARE(ws->status().differsFromSaved, false);
		light = mxm::ProjectWorkingState::readLightweightMetadata(storePath);
		QCOMPARE(light.savedBaselineSha256, diskSha);
		QCOMPARE(light.savedBaselineMtimeMs, diskMtime);

		controller.requestSwitchRemix(QStringLiteral("Remix A"));
		QTRY_VERIFY_WITH_TIMEOUT(readySpy.count() == 4 || failedSpy.count() == 1, 20000);
		QCOMPARE(failedSpy.count(), 0);
		QCOMPARE(readySpy.count(), 4);
		QCOMPARE(ws->status().differsFromSaved, false);
		light = mxm::ProjectWorkingState::readLightweightMetadata(storePath);
		QCOMPARE(light.savedBaselineSha256, diskSha);
		QCOMPARE(light.savedBaselineMtimeMs, diskMtime);
		const QByteArray remixASong = mxm::Engine::getSong()->saveProjectToByteArray(true);
		QVERIFY(remixASong.contains("RemixADraftMarker"));

		// Edit the active remix and reopen without saving: edits must be restored,
		// not diverted into an external-edit backup branch.
		QVERIFY(ws->waitForSequence(ws->enqueueStateUpdate(remixEditedXml)));
		QVERIFY(ws->flush());
		QCOMPARE(ws->status().differsFromSaved, true);
		controller.shutdownAsyncOrWait(true);

		mxm::ProjectSessionController reopened;
		QSignalSpy readySpy2(&reopened, &mxm::ProjectSessionController::projectReady);
		QSignalSpy failedSpy2(&reopened, &mxm::ProjectSessionController::projectFailed);
		reopened.requestOpenFile(projectPath, true, false);
		QTRY_VERIFY_WITH_TIMEOUT(readySpy2.count() == 1 || failedSpy2.count() == 1, 20000);
		QCOMPARE(failedSpy2.count(), 0);
		QCOMPARE(readySpy2.count(), 1);
		const mxm::ProjectTransitionResult openResult =
			readySpy2.at(0).at(0).value<mxm::ProjectTransitionResult>();
		const QString warningText = openResult.warnings.join(QStringLiteral(" "));
		QVERIFY2(!warningText.contains(QStringLiteral("modified outside MXM")), qPrintable(warningText));
		QVERIFY2(!warningText.contains(QStringLiteral("external-edit-backup")), qPrintable(warningText));

		mxm::ProjectWorkingState* ws2 = reopened.workingState();
		QVERIFY(ws2 != nullptr);
		QVERIFY(ws2->isOpen());
		for (const QString& branch : ws2->listBranches())
		{
			QVERIFY2(!branch.startsWith(QStringLiteral("external-edit-backup")), qPrintable(branch));
		}
		const QByteArray reopenedSong = mxm::Engine::getSong()->saveProjectToByteArray(true);
		QVERIFY(reopenedSong.contains("RemixAEditedMarker"));
		QVERIFY(!reopenedSong.contains("RemixADraftMarker"));
		QCOMPARE(ws2->status().differsFromSaved, true);
		light = mxm::ProjectWorkingState::readLightweightMetadata(storePath);
		QCOMPARE(light.savedBaselineSha256, diskSha);
		QCOMPARE(light.savedBaselineMtimeMs, diskMtime);

		// Publishing the edited remix must not report a spurious external conflict.
		const mxm::SavePublicationResult pub = ws2->publishToCanonicalFile(projectPath);
		QVERIFY2(pub.success, qPrintable(pub.errorMessage));
		QVERIFY(!pub.externalConflict);
		const QByteArray publishedDiskXml = readRawFile(projectPath);
		QVERIFY(publishedDiskXml.contains("RemixAEditedMarker"));
		light = mxm::ProjectWorkingState::readLightweightMetadata(storePath);
		QCOMPARE(light.savedBaselineSha256, canonicalSha256(publishedDiskXml));

		reopened.shutdownAsyncOrWait(true);
	}

	void cleanCreateRemixFromVersionPreservesCanonicalBaselineIdentity()
	{
		QTemporaryDir tmp;
		QVERIFY(tmp.isValid());
		const QString projectPath = tmp.filePath(QStringLiteral("clean-remix-version.mmp"));
		const QByteArray diskXml = makeProjectXml(120, QStringLiteral("DiskV1Marker"));
		writeRawFile(projectPath, diskXml);
		const QString storePath = mxm::ProjectWorkingState::storePathForProject(projectPath);
		ScopedStoreCleanup cleanup{storePath};
		const qint64 diskMtime = QFileInfo(projectPath).lastModified().toMSecsSinceEpoch();
		const QString diskSha = canonicalSha256(diskXml);

		mxm::ProjectSessionController controller;
		QSignalSpy readySpy(&controller, &mxm::ProjectSessionController::projectReady);
		QSignalSpy failedSpy(&controller, &mxm::ProjectSessionController::projectFailed);
		controller.requestOpenFile(projectPath, true, false);
		QTRY_VERIFY_WITH_TIMEOUT(readySpy.count() == 1 || failedSpy.count() == 1, 20000);
		QCOMPARE(failedSpy.count(), 0);

		mxm::ProjectWorkingState* ws = controller.workingState();
		mxm::ProjectHistoryService* history = controller.historyService();
		QVERIFY(ws != nullptr);
		QVERIFY(ws->isOpen());
		QVERIFY(history != nullptr);
		QVERIFY(history->isInitialized());

		const QByteArray v2Xml = makeProjectXml(135, QStringLiteral("V2Marker"));
		const auto saved2 = history->recordSave(v2Xml, *ws, tmp.path(), QStringLiteral("Second"));
		QVERIFY2(saved2.success, qPrintable(saved2.userErrorMessage));
		QCOMPARE(readRawFile(projectPath), diskXml);

		controller.requestCreateRemixFromVersion(saved2.versionId, QStringLiteral("Remix V2"), projectPath);
		QTRY_VERIFY_WITH_TIMEOUT(readySpy.count() == 2 || failedSpy.count() == 1, 20000);
		QCOMPARE(failedSpy.count(), 0);
		QCOMPARE(history->currentVariationName(), QStringLiteral("Remix V2"));
		QCOMPARE(ws->status().differsFromSaved, false);
		mxm::LightweightWorkingMetadata light =
			mxm::ProjectWorkingState::readLightweightMetadata(storePath);
		QCOMPARE(light.savedBaselineSha256, diskSha);
		QCOMPARE(light.savedBaselineMtimeMs, diskMtime);
		QCOMPARE(light.dirtySinceSave, false);

		const QByteArray editedXml = makeProjectXml(146, QStringLiteral("RemixV2EditedMarker"));
		QVERIFY(ws->waitForSequence(ws->enqueueStateUpdate(editedXml)));
		QVERIFY(ws->flush());
		QCOMPARE(ws->status().differsFromSaved, true);
		controller.shutdownAsyncOrWait(true);

		mxm::ProjectSessionController reopened;
		QSignalSpy readySpy2(&reopened, &mxm::ProjectSessionController::projectReady);
		QSignalSpy failedSpy2(&reopened, &mxm::ProjectSessionController::projectFailed);
		reopened.requestOpenFile(projectPath, true, false);
		QTRY_VERIFY_WITH_TIMEOUT(readySpy2.count() == 1 || failedSpy2.count() == 1, 20000);
		QCOMPARE(failedSpy2.count(), 0);
		const mxm::ProjectTransitionResult openResult =
			readySpy2.at(0).at(0).value<mxm::ProjectTransitionResult>();
		const QString warningText = openResult.warnings.join(QStringLiteral(" "));
		QVERIFY2(!warningText.contains(QStringLiteral("external-edit-backup")), qPrintable(warningText));
		mxm::ProjectWorkingState* ws2 = reopened.workingState();
		QVERIFY(ws2 != nullptr);
		QVERIFY(ws2->isOpen());
		for (const QString& branch : ws2->listBranches())
		{
			QVERIFY2(!branch.startsWith(QStringLiteral("external-edit-backup")), qPrintable(branch));
		}
		const QByteArray reopenedSong = mxm::Engine::getSong()->saveProjectToByteArray(true);
		QVERIFY(reopenedSong.contains("RemixV2EditedMarker"));
		QCOMPARE(ws2->status().differsFromSaved, true);
		light = mxm::ProjectWorkingState::readLightweightMetadata(storePath);
		QCOMPARE(light.savedBaselineSha256, diskSha);
		QCOMPARE(light.savedBaselineMtimeMs, diskMtime);

		reopened.shutdownAsyncOrWait(true);
	}

	void failedHistoryCommitClearsSuccessFieldsAndRestoresModel()
	{
		QTemporaryDir tmp;
		QVERIFY(tmp.isValid());
		const QString projectPath = tmp.filePath(QStringLiteral("history-commit-fail.mmp"));
		const QString samplePath = tmp.filePath(QStringLiteral("missing-sample.wav"));
		writeRawFile(samplePath, QByteArrayLiteral("RIFFtest"));
		const QByteArray projectXml = QStringLiteral(
			"<?xml version=\"1.0\"?>\n"
			"<lmms-project version=\"31\" type=\"song\" creator=\"MXM\" creatorversion=\"1.0\">\n"
			"  <head bpm=\"120\" timesig_numerator=\"4\" timesig_denominator=\"4\" mastervol=\"100\" masterpitch=\"0\"/>\n"
			"  <song>\n"
			"    <trackcontainer type=\"song\">\n"
			"      <track type=\"0\" name=\"Lead\">\n"
			"        <instrumenttrack/>\n"
			"        <midiclip pos=\"0\" len=\"192\"/>\n"
			"      </track>\n"
			"      <track type=\"2\" name=\"Audio\">\n"
			"        <sampletrack/>\n"
			"        <sampleclip pos=\"0\" len=\"192\" src=\"%1\"/>\n"
			"      </track>\n"
			"    </trackcontainer>\n"
			"    <mixer/>\n"
			"  </song>\n"
			"</lmms-project>\n").arg(samplePath).toUtf8();
		writeRawFile(projectPath, projectXml);
		const QString storePath = mxm::ProjectWorkingState::storePathForProject(projectPath);
		ScopedStoreCleanup cleanup{storePath};

		mxm::ProjectSessionController controller;
		QSignalSpy readySpy(&controller, &mxm::ProjectSessionController::projectReady);
		QSignalSpy failedSpy(&controller, &mxm::ProjectSessionController::projectFailed);
		controller.requestOpenFile(projectPath, true, false);
		QTRY_VERIFY_WITH_TIMEOUT(readySpy.count() == 1 || failedSpy.count() == 1, 20000);
		QCOMPARE(failedSpy.count(), 0);

		mxm::ProjectHistoryService* history = controller.historyService();
		QVERIFY(history != nullptr);
		QVERIFY(history->isInitialized());
		const auto versions = history->listVersions();
		QVERIFY(!versions.empty());
		const QString v1Id = versions.front().internalId;
		const QString historyRepoPath = history->historyRepositoryPath();
		QVERIFY(!historyRepoPath.isEmpty());

		// Delete the referenced sample so the restore preview carries missingAssets
		// and a success userMessage before the finalize commit fails.
		QVERIFY(QFile::remove(samplePath));

		quint64 targetGen = 0;
		const QMetaObject::Connection sabotageConn = QObject::connect(
			&controller,
			&mxm::ProjectSessionController::progressChanged,
			&controller,
			[&](quint64 gen,
				mxm::ProjectLifecycleState phase,
				int,
				int,
				const QString&,
				bool) {
				if (targetGen != 0
					&& gen == targetGen
					&& phase == mxm::ProjectLifecycleState::Applying)
				{
					QDir(historyRepoPath).removeRecursively();
				}
			});
		targetGen = controller.requestRestoreVersionFromHistory(
			v1Id, projectPath, tmp.path(), false);
		QTRY_VERIFY_WITH_TIMEOUT(failedSpy.count() == 1 || readySpy.count() == 2, 20000);
		QObject::disconnect(sabotageConn);
		QCOMPARE(readySpy.count(), 1);
		QCOMPARE(failedSpy.count(), 1);
		const mxm::ProjectTransitionResult failed =
			failedSpy.at(0).at(0).value<mxm::ProjectTransitionResult>();
		QVERIFY(!failed.errorMessage.isEmpty());
		QVERIFY2(failed.userMessage.isEmpty(), qPrintable(failed.userMessage));
		QVERIFY(failed.missingAssets.isEmpty());
		const QByteArray restoredSong = mxm::Engine::getSong()->saveProjectToByteArray(true);
		QVERIFY(restoredSong.contains("Lead"));

		controller.shutdownAsyncOrWait(true);
	}
};

QTEST_GUILESS_MAIN(ProjectSessionControllerTest)
#include "ProjectSessionControllerTest.moc"
