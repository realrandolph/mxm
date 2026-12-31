/*
 * ProjectWorkingStateTest.cpp - unit tests for SQLite-backed ProjectWorkingState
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

#include <map>

#include <QDir>
#include <QDomDocument>
#include <QFile>
#include <QFileInfo>
#include <QSignalSpy>
#include <QSqlDatabase>
#include <QSqlQuery>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>

#include "ProjectSchema.h"
#include "ProjectStoragePaths.h"
#include "ProjectWorkingState.h"

namespace
{

QByteArray makeProjectXml(int bpm, const QString& trackName, bool includeOpaque = false, const QString& opaqueVal = QStringLiteral("v1"))
{
	QString xml = QStringLiteral(
		"<?xml version=\"1.0\"?>\n"
		"<lmms-project version=\"31\" type=\"song\" creator=\"MXM\" creatorversion=\"1.0\">\n"
		"  <head bpm=\"%1\" timesig_numerator=\"4\" timesig_denominator=\"4\" mastervol=\"100\" masterpitch=\"0\"/>\n"
		"  <song>\n"
		"    <trackcontainer type=\"song\">\n"
		"      <track type=\"0\" name=\"%2\">\n"
		"        <instrumenttrack/>\n"
		"        <midiclip pos=\"0\" len=\"192\"/>\n"
		"      </track>\n")
		.arg(bpm)
		.arg(trackName);

	if (includeOpaque)
	{
		xml += QStringLiteral("      <track type=\"0\" name=\"Synth\">\n"
			"        <instrumenttrack>\n"
			"          <instrument name=\"vestige\">\n"
			"            <vestige chunk=\"%1\"/>\n"
			"          </instrument>\n"
			"        </instrumenttrack>\n"
			"      </track>\n").arg(opaqueVal);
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

QString canonicalizeXml(const QByteArray& xmlBytes)
{
	QDomDocument doc;
	if (!static_cast<bool>(doc.setContent(xmlBytes)))
	{
		return QString::fromUtf8(xmlBytes);
	}
	return mxm::ProjectSchema::canonicalizeXml(doc);
}

std::map<QString, qint64> readEntityTimestamps(const QString& dbPath, const QString& branchName)
{
	std::map<QString, qint64> out;
	const QString conn = QStringLiteral("ws_test_ts_%1").arg(reinterpret_cast<quintptr>(&out));
	{
		QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), conn);
		db.setDatabaseName(dbPath);
		if (db.open())
		{
			QSqlQuery q(db);
			q.prepare(QStringLiteral(
				"SELECT entity_key, updated_at_ms FROM working_objects WHERE branch_name = :b;"));
			q.bindValue(QStringLiteral(":b"), branchName);
			if (q.exec())
			{
				while (q.next())
				{
					out.emplace(q.value(0).toString(), q.value(1).toLongLong());
				}
			}
			db.close();
		}
	}
	QSqlDatabase::removeDatabase(conn);
	return out;
}

QByteArray readRawBranchStateXml(const QString& dbPath, const QString& branchName)
{
	QByteArray out;
	const QString conn = QStringLiteral("ws_test_raw_%1").arg(reinterpret_cast<quintptr>(&out));
	{
		QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), conn);
		db.setDatabaseName(dbPath);
		if (db.open())
		{
			QSqlQuery q(db);
			q.prepare(QStringLiteral("SELECT state_xml FROM branch_state WHERE branch_name = :b;"));
			q.bindValue(QStringLiteral(":b"), branchName);
			if (q.exec() && q.next())
			{
				out = q.value(0).toByteArray();
			}
			db.close();
		}
	}
	QSqlDatabase::removeDatabase(conn);
	return out;
}

} // namespace

class ProjectWorkingStateTest : public QObject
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

	void continuousPersistenceAcrossReopen()
	{
		QTemporaryDir tmp;
		QVERIFY(tmp.isValid());

		const QString projectPath = tmp.filePath(QStringLiteral("demo.mmp"));
		const QString storePath = mxm::ProjectWorkingState::storePathForProject(projectPath, tmp.path());
		const QByteArray savedXml = makeProjectXml(120, QStringLiteral("Kick"));
		const QByteArray editedXml = makeProjectXml(134, QStringLiteral("Snare"));
		writeRawFile(projectPath, savedXml);

		{
			mxm::ProjectWorkingState ws;
			QString err;
			QVERIFY2(ws.open(storePath, projectPath, &err), qPrintable(err));
			QVERIFY(ws.setSavedBaseline(savedXml, projectPath));
			const quint64 seq = ws.enqueueStateUpdate(editedXml);
			QVERIFY(seq > 0);
			QVERIFY(ws.flush());
			QCOMPARE(ws.status().differsFromSaved, true);
			QCOMPARE(ws.status().durability, mxm::DurabilityState::Committed);
			ws.close();
		}

		// Canonical .mmp must remain untouched.
		QCOMPARE(readRawFile(projectPath), savedXml);

		// Reopen and verify working state survived.
		{
			mxm::ProjectWorkingState ws;
			QString err;
			QVERIFY2(ws.open(storePath, projectPath, &err), qPrintable(err));
			const auto snap = ws.readBranchSnapshot();
			QVERIFY(snap.has_value());
			QCOMPARE(canonicalizeXml(snap->stateXml), canonicalizeXml(editedXml));
			QCOMPARE(snap->dirtySinceSave, true);
			ws.close();
		}
	}

	void editBoundaryTrackerCoalescing()
	{
		mxm::EditBoundaryTracker tracker(250, 10000);

		tracker.beginGesture(1000);
		QVERIFY(tracker.inGesture());
		QCOMPARE(tracker.gestureDepth(), 1);
		QVERIFY(!tracker.shouldCheckpoint(1500));

		// Nested gesture does not trigger close yet.
		tracker.beginGesture(2000);
		QCOMPARE(tracker.gestureDepth(), 2);
		QVERIFY(!tracker.endGesture(2200));
		QCOMPARE(tracker.gestureDepth(), 1);

		// Long gesture forces periodic checkpoint after 10s.
		QVERIFY(!tracker.shouldCheckpoint(10999));
		QVERIFY(tracker.shouldCheckpoint(11000));
		tracker.markCheckpointed(11000);
		QVERIFY(!tracker.shouldCheckpoint(12000));

		// Outermost gesture close signals immediate checkpoint boundary.
		QVERIFY(tracker.endGesture(12500));
		QVERIFY(!tracker.inGesture());
		tracker.markCheckpointed(12500);
		QVERIFY(!tracker.hasPendingEdit());

		// Continuous edit stream settles after idleSettleMs.
		tracker.recordContinuousEdit(20000);
		QVERIFY(tracker.hasPendingEdit());
		QVERIFY(!tracker.shouldCheckpoint(20200));
		QVERIFY(tracker.shouldCheckpoint(20250));
	}

	void explicitSaveBarrierAndExternalConflict()
	{
		QTemporaryDir tmp;
		QVERIFY(tmp.isValid());

		const QString projectPath = tmp.filePath(QStringLiteral("barrier.mmp"));
		const QString storePath = mxm::ProjectWorkingState::storePathForProject(projectPath, tmp.path());
		const QByteArray initialXml = makeProjectXml(120, QStringLiteral("Bass"));
		const QByteArray editBeforeSave = makeProjectXml(128, QStringLiteral("Bass"));
		const QByteArray editAfterSave = makeProjectXml(140, QStringLiteral("Lead"));
		writeRawFile(projectPath, initialXml);

		mxm::ProjectWorkingState ws;
		QString err;
		QVERIFY2(ws.open(storePath, projectPath, &err), qPrintable(err));
		QVERIFY(ws.setSavedBaseline(initialXml, projectPath));

		ws.enqueueStateUpdate(editBeforeSave);
		const auto pub = ws.publishToCanonicalFile(projectPath, false, false);
		QVERIFY2(pub.success, qPrintable(pub.errorMessage));
		QVERIFY(!pub.externalConflict);
		QVERIFY(QFileInfo::exists(projectPath));
		QCOMPARE(ws.status().differsFromSaved, false);

		// Post-barrier edit marks working state unsaved again.
		ws.enqueueStateUpdate(editAfterSave);
		QVERIFY(ws.flush());
		QCOMPARE(ws.status().differsFromSaved, true);

		// External modification on disk must be detected instead of overwritten.
		const QByteArray externalXml = makeProjectXml(95, QStringLiteral("External"));
		writeRawFile(projectPath, externalXml);
		const auto conflictPub = ws.publishToCanonicalFile(projectPath, false, false);
		QVERIFY(!conflictPub.success);
		QVERIFY(conflictPub.externalConflict);
		QCOMPARE(readRawFile(projectPath), externalXml);

		ws.close();
	}

	void canonicalFileStateDetectsExternalChanges()
	{
		QTemporaryDir tmp;
		QVERIFY(tmp.isValid());

		const QString projectPath = tmp.filePath(QStringLiteral("state.mmp"));
		const QString storePath = mxm::ProjectWorkingState::storePathForProject(projectPath, tmp.path());
		const QByteArray initialXml = makeProjectXml(120, QStringLiteral("Base"));
		const QByteArray externalXml = makeProjectXml(145, QStringLiteral("External"));
		writeRawFile(projectPath, initialXml);

		mxm::ProjectWorkingState ws;
		QVERIFY(ws.open(storePath, projectPath));
		QCOMPARE(ws.checkCanonicalFileState(projectPath), mxm::CanonicalFileState::Unknown);
		QVERIFY(ws.setSavedBaseline(initialXml, projectPath));
		QCOMPARE(ws.checkCanonicalFileState(projectPath), mxm::CanonicalFileState::Unchanged);

		writeRawFile(projectPath, externalXml);
		QString diskSha;
		QString error;
		QCOMPARE(ws.checkCanonicalFileState(projectPath, &diskSha, &error),
			mxm::CanonicalFileState::Modified);
		QVERIFY2(error.isEmpty(), qPrintable(error));
		QVERIFY(!diskSha.isEmpty());
		QVERIFY(diskSha != mxm::ProjectWorkingState::readLightweightMetadata(storePath).savedBaselineSha256);

		QVERIFY(QFile::remove(projectPath));
		QCOMPARE(ws.checkCanonicalFileState(projectPath), mxm::CanonicalFileState::Missing);

		writeRawFile(projectPath, initialXml);
		QCOMPARE(ws.checkCanonicalFileState(projectPath), mxm::CanonicalFileState::Unchanged);
		ws.close();
	}

	void netChangesAndUndoneEdits()
	{
		QTemporaryDir tmp;
		QVERIFY(tmp.isValid());

		const QString projectPath = tmp.filePath(QStringLiteral("diff.mmp"));
		const QString storePath = mxm::ProjectWorkingState::storePathForProject(projectPath, tmp.path());
		const QByteArray baseXml = makeProjectXml(120, QStringLiteral("Pad"), true, QStringLiteral("v1"));
		const QByteArray changedXml = makeProjectXml(135, QStringLiteral("Pluck"), true, QStringLiteral("v2"));

		mxm::ProjectWorkingState ws;
		QVERIFY(ws.open(storePath, projectPath));
		QVERIFY(ws.setSavedBaseline(baseXml, projectPath));

		ws.enqueueStateUpdate(changedXml);
		QVERIFY(ws.flush());
		const auto summary = ws.computeNetChanges();
		QVERIFY(summary.differsFromSaved);
		QVERIFY(summary.tempoOrTimeSigChanged);
		// Renaming an existing track in place is a modification, not delete+add.
		QCOMPARE(summary.tracksAdded, 0);
		QCOMPARE(summary.tracksRemoved, 0);
		QVERIFY(summary.tracksModified >= 1);
		QCOMPARE(summary.additions, 0);
		QVERIFY(summary.modifications >= 2);
		QCOMPARE(summary.deletions, 0);
		QVERIFY(summary.opaquePluginChanges);

		// Reverting content back to baseline reports no net changes.
		ws.enqueueStateUpdate(baseXml);
		QVERIFY(ws.flush());
		const auto undoneSummary = ws.computeNetChanges();
		QVERIFY(!undoneSummary.differsFromSaved);
		QCOMPARE(undoneSummary.additions, 0);
		QCOMPARE(undoneSummary.modifications, 0);
		QCOMPARE(undoneSummary.deletions, 0);

		// Transient GUI layout elements and root creator* attributes produce zero phantom diffs.
		QString transientStr = QString::fromUtf8(baseXml);
		transientStr.replace(QStringLiteral("creatorversion=\"1.0\""), QStringLiteral("creatorversion=\"2.5\""));
		transientStr.replace(
			QStringLiteral("    <mixer/>\n"),
			QStringLiteral(
				"    <mixer/>\n"
				"    <ControllerRackView visible=\"1\" x=\"10\" y=\"20\"/>\n"
				"    <pianoroll visible=\"1\" width=\"800\" height=\"600\"/>\n"
				"    <automationeditor visible=\"0\"/>\n"));
		ws.enqueueStateUpdate(transientStr.toUtf8());
		QVERIFY(ws.flush());
		const auto guiOnlySummary = ws.computeNetChanges();
		QVERIFY(!guiOnlySummary.differsFromSaved);
		QCOMPARE(guiOnlySummary.additions, 0);
		QCOMPARE(guiOnlySummary.modifications, 0);
		QCOMPARE(guiOnlySummary.deletions, 0);

		// Ephemeral store paths for brand-new unsaved projects are unique.
		const QString eph1 = mxm::ProjectWorkingState::createEphemeralStorePath(tmp.path());
		const QString eph2 = mxm::ProjectWorkingState::createEphemeralStorePath(tmp.path());
		QVERIFY(!eph1.isEmpty());
		QVERIFY(!eph2.isEmpty());
		QVERIFY(eph1 != eph2);

		ws.close();
	}

	void branchSpecificWorkingStatesAcrossSwitchAndRestart()
	{
		QTemporaryDir tmp;
		QVERIFY(tmp.isValid());

		const QString projectPath = tmp.filePath(QStringLiteral("variations.mmp"));
		const QString storePath = mxm::ProjectWorkingState::storePathForProject(projectPath, tmp.path());
		const QByteArray canonicalXml = makeProjectXml(110, QStringLiteral("Base"));
		const QByteArray mainWip = makeProjectXml(118, QStringLiteral("MainWip"));
		const QByteArray altWip = makeProjectXml(145, QStringLiteral("AltWip"));
		writeRawFile(projectPath, canonicalXml);

		{
			mxm::ProjectWorkingState ws;
			QVERIFY(ws.open(storePath, projectPath));
			QVERIFY(ws.setSavedBaseline(canonicalXml, projectPath));
			ws.enqueueStateUpdate(mainWip);
			QVERIFY(ws.flush());

			QByteArray restored;
			QVERIFY(ws.switchBranchState(QStringLiteral("chorus-alt"), canonicalXml, &restored));
			QCOMPARE(canonicalizeXml(restored), canonicalizeXml(canonicalXml));
			ws.enqueueStateUpdate(altWip);
			QVERIFY(ws.flush());

			QCOMPARE(ws.listBranches(), QStringList({ QStringLiteral("chorus-alt"), QStringLiteral("main") }));

			QVERIFY(ws.switchBranchState(QStringLiteral("main"), canonicalXml, &restored));
			QCOMPARE(canonicalizeXml(restored), canonicalizeXml(mainWip));
			ws.close();
		}

		// Canonical .mmp untouched across variation switches.
		QCOMPARE(readRawFile(projectPath), canonicalXml);

		// Both variations persist across restart.
		{
			mxm::ProjectWorkingState ws;
			QVERIFY(ws.open(storePath, projectPath));
			const auto mainSnap = ws.readBranchSnapshot(QStringLiteral("main"));
			const auto altSnap = ws.readBranchSnapshot(QStringLiteral("chorus-alt"));
			QVERIFY(mainSnap.has_value());
			QVERIFY(altSnap.has_value());
			QCOMPARE(canonicalizeXml(mainSnap->stateXml), canonicalizeXml(mainWip));
			QCOMPARE(canonicalizeXml(altSnap->stateXml), canonicalizeXml(altWip));
			ws.close();
		}
	}

	void revertToSavedAndLegacyRecoveryImport()
	{
		QTemporaryDir tmp;
		QVERIFY(tmp.isValid());

		const QString projectPath = tmp.filePath(QStringLiteral("revert.mmp"));
		const QString recoveryPath = tmp.filePath(QStringLiteral("recover.mmp"));
		const QString storePath = mxm::ProjectWorkingState::storePathForProject(projectPath, tmp.path());
		const QByteArray savedXml = makeProjectXml(120, QStringLiteral("Saved"));
		const QByteArray dirtyXml = makeProjectXml(150, QStringLiteral("Dirty"));
		const QByteArray recoveryXml = makeProjectXml(132, QStringLiteral("Recovered"));
		writeRawFile(recoveryPath, recoveryXml);

		QVERIFY(mxm::ProjectWorkingState::hasLegacyRecoveryFile(recoveryPath));

		mxm::ProjectWorkingState ws;
		QVERIFY(ws.open(storePath, projectPath));
		QVERIFY(ws.setSavedBaseline(savedXml, projectPath));
		ws.enqueueStateUpdate(dirtyXml);
		QVERIFY(ws.flush());

		QByteArray revertedXml;
		QVERIFY(ws.revertToSaved(&revertedXml));
		QCOMPARE(revertedXml, savedXml);
		QCOMPARE(ws.status().differsFromSaved, false);
		const auto afterRevert = ws.computeNetChanges();
		QVERIFY(!afterRevert.differsFromSaved);
		QCOMPARE(afterRevert.additions, 0);
		QCOMPARE(afterRevert.modifications, 0);
		QCOMPARE(afterRevert.deletions, 0);

		// resetToBaseline clears pending edits and guarantees zero phantom diff immediately.
		const QByteArray newBaseXml = makeProjectXml(115, QStringLiteral("Fresh"));
		ws.enqueueStateUpdate(dirtyXml);
		QVERIFY(ws.resetToBaseline(newBaseXml, projectPath, 2000));
		QCOMPARE(ws.status().differsFromSaved, false);
		const auto afterReset = ws.computeNetChanges();
		QVERIFY(!afterReset.differsFromSaved);
		QCOMPARE(afterReset.additions, 0);
		QCOMPARE(afterReset.modifications, 0);
		QCOMPARE(afterReset.deletions, 0);

		// Import legacy recover.mmp without deleting it.
		QString err;
		QVERIFY2(ws.importLegacyRecoveryFile(recoveryPath, &err), qPrintable(err));
		QVERIFY(QFileInfo::exists(recoveryPath));
		const auto snap = ws.readBranchSnapshot();
		QVERIFY(snap.has_value());
		QCOMPARE(canonicalizeXml(snap->stateXml), canonicalizeXml(recoveryXml));

		ws.close();
	}

	void corruptDatabaseQuarantineAndLockDetection()
	{
		QTemporaryDir tmp;
		QVERIFY(tmp.isValid());

		const QString corruptPath = tmp.filePath(QStringLiteral("corrupt.sqlite"));
		writeRawFile(corruptPath, QByteArrayLiteral("this is definitely not a valid sqlite database"));

		{
			mxm::ProjectWorkingState ws;
			QString err;
			QVERIFY(!ws.open(corruptPath, {}, &err));
			QVERIFY(!err.isEmpty());
			QVERIFY(!QFileInfo::exists(corruptPath));

			const QStringList quarantined = QDir(tmp.path()).entryList(
				QStringList({ QStringLiteral("corrupt.sqlite.corrupt-*") }), QDir::Files);
			QCOMPARE(quarantined.size(), 1);
		}

		// Concurrent instance lock detection.
		const QString lockPath = tmp.filePath(QStringLiteral("locked.sqlite"));
		mxm::ProjectWorkingState first;
		QVERIFY(first.open(lockPath));

		mxm::ProjectWorkingState second;
		QString lockErr;
		QVERIFY(!second.open(lockPath, {}, &lockErr));
		QVERIFY(!lockErr.isEmpty());
		QCOMPARE(second.status().durability, mxm::DurabilityState::Conflict);

		first.close();
		QVERIFY(second.open(lockPath));
		second.close();
	}

	void patternEditorStepNotesCountExactly()
	{
		QTemporaryDir tmp;
		QVERIFY(tmp.isValid());

		const QByteArray baselineXml =
			"<?xml version=\"1.0\"?>\n"
			"<lmms-project version=\"31\" type=\"song\" creator=\"MXM\">\n"
			"  <head bpm=\"140\" timesig_numerator=\"4\" timesig_denominator=\"4\" mastervol=\"100\" masterpitch=\"0\"/>\n"
			"  <song>\n"
			"    <trackcontainer type=\"song\">\n"
			"      <track type=\"1\" name=\"ClubMix\">\n"
			"        <patterntrack>\n"
			"          <trackcontainer type=\"patternstore\">\n"
			"            <track type=\"0\" name=\"kick_hard01.ogg\">\n"
			"              <instrumenttrack/>\n"
			"              <midiclip pos=\"0\" steps=\"16\" type=\"0\"/>\n"
			"            </track>\n"
			"          </trackcontainer>\n"
			"        </patterntrack>\n"
			"      </track>\n"
			"    </trackcontainer>\n"
			"    <mixer hrtf=\"0\">\n"
			"      <mixerchannel num=\"0\" name=\"Master\" volume=\"1\" channel_layout=\"stereo\"/>\n"
			"    </mixer>\n"
			"  </song>\n"
			"</lmms-project>\n";

		const QByteArray twoStepsXml =
			"<?xml version=\"1.0\"?>\n"
			"<lmms-project version=\"31\" type=\"song\" creator=\"MXM\">\n"
			"  <head bpm=\"140\" timesig_numerator=\"4\" timesig_denominator=\"4\" mastervol=\"100\" masterpitch=\"0\"/>\n"
			"  <song>\n"
			"    <trackcontainer type=\"song\">\n"
			"      <track type=\"1\" name=\"ClubMix\">\n"
			"        <patterntrack>\n"
			"          <trackcontainer type=\"patternstore\">\n"
			"            <track type=\"0\" name=\"kick_hard01.ogg\">\n"
			"              <instrumenttrack/>\n"
			"              <midiclip pos=\"0\" steps=\"16\" type=\"0\">\n"
			"                <note pos=\"0\" len=\"12\" key=\"57\" vol=\"100\" pan=\"0\"/>\n"
			"                <note pos=\"36\" len=\"12\" key=\"57\" vol=\"100\" pan=\"0\"/>\n"
			"              </midiclip>\n"
			"            </track>\n"
			"          </trackcontainer>\n"
			"        </patterntrack>\n"
			"      </track>\n"
			"    </trackcontainer>\n"
			"    <mixer hrtf=\"0\">\n"
			"      <mixerchannel num=\"0\" name=\"Master\" volume=\"1\" channel_layout=\"stereo\"/>\n"
			"    </mixer>\n"
			"  </song>\n"
			"</lmms-project>\n";

		mxm::ProjectWorkingState ws;
		const QString storePath = mxm::ProjectWorkingState::createEphemeralStorePath(tmp.path());
		QVERIFY(ws.open(storePath));
		QVERIFY(ws.resetToBaseline(baselineXml, QString(), 0));

		QVERIFY(ws.waitForSequence(ws.enqueueStateUpdate(twoStepsXml)));
		const auto diff = ws.computeNetChanges();
		QVERIFY(diff.differsFromSaved);
		QCOMPARE(diff.additions, 2);
		QCOMPARE(diff.deletions, 0);
		QCOMPARE(diff.tracksModified, 0);
		QVERIFY2(diff.highlights.join(QLatin1Char(' ')).contains(QStringLiteral("+2")),
			qPrintable(diff.highlights.join(QLatin1Char(' '))));

		ws.close();
	}

	void asyncNetChangesSignalAndItemizedDeltaTags()
	{
		QTemporaryDir tmp;
		QVERIFY(tmp.isValid());

		const QByteArray baselineXml =
			"<?xml version=\"1.0\"?>\n"
			"<lmms-project version=\"31\" type=\"song\" creator=\"MXM\">\n"
			"  <head bpm=\"120\" timesig_numerator=\"4\" timesig_denominator=\"4\" mastervol=\"100\" masterpitch=\"0\"/>\n"
			"  <song>\n"
			"    <trackcontainer type=\"song\">\n"
			"      <track type=\"0\" name=\"Kick\">\n"
			"        <instrumenttrack/>\n"
			"        <midiclip pos=\"0\" len=\"192\"/>\n"
			"      </track>\n"
			"    </trackcontainer>\n"
			"    <mixer hrtf=\"0\">\n"
			"      <mixerchannel num=\"0\" name=\"Master\" volume=\"1\" channel_layout=\"stereo\"/>\n"
			"    </mixer>\n"
			"  </song>\n"
			"</lmms-project>\n";

		const QByteArray updatedXml =
			"<?xml version=\"1.0\"?>\n"
			"<lmms-project version=\"31\" type=\"song\" creator=\"MXM\">\n"
			"  <head bpm=\"128\" timesig_numerator=\"4\" timesig_denominator=\"4\" mastervol=\"100\" masterpitch=\"0\"/>\n"
			"  <song>\n"
			"    <trackcontainer type=\"song\">\n"
			"      <track type=\"0\" name=\"Kick\">\n"
			"        <instrumenttrack/>\n"
			"        <midiclip pos=\"0\" len=\"192\">\n"
			"          <note pos=\"0\" len=\"12\" key=\"57\" vol=\"100\" pan=\"0\"/>\n"
			"          <note pos=\"24\" len=\"12\" key=\"57\" vol=\"100\" pan=\"0\"/>\n"
			"        </midiclip>\n"
			"      </track>\n"
			"    </trackcontainer>\n"
			"    <mixer hrtf=\"1\">\n"
			"      <mixerchannel num=\"0\" name=\"Master\" volume=\"1\" channel_layout=\"5.1\"/>\n"
			"    </mixer>\n"
			"  </song>\n"
			"</lmms-project>\n";

		mxm::ProjectWorkingState ws;
		const QString storePath = mxm::ProjectWorkingState::createEphemeralStorePath(tmp.path());
		QVERIFY(ws.open(storePath));
		QSignalSpy baselineSpy(&ws, &mxm::ProjectWorkingState::netChangesReady);
		QVERIFY(ws.resetToBaseline(baselineXml, QString(), 0));
		QVERIFY(ws.flush());
		QCoreApplication::processEvents();
		QTRY_VERIFY_WITH_TIMEOUT(baselineSpy.count() >= 1, 5000);
		QCoreApplication::processEvents();

		QSignalSpy spy(&ws, &mxm::ProjectWorkingState::netChangesReady);
		QVERIFY(spy.isValid());
		const quint64 seq = ws.enqueueStateUpdate(updatedXml);
		QVERIFY(seq > 0);
		QVERIFY(ws.waitForSequence(seq, 5000));
		QCoreApplication::processEvents();
		QTRY_VERIFY_WITH_TIMEOUT(spy.count() >= 1, 5000);

		const auto summary = spy.last().at(1).value<mxm::NetChangeSummary>();
		QCOMPARE(spy.last().at(0).toULongLong(), ws.sessionGeneration());
		QVERIFY(summary.differsFromSaved);
		QVERIFY(summary.tempoOrTimeSigChanged);
		QCOMPARE(summary.mixerAdded, 0);
		QCOMPARE(summary.mixerModified, 2);
		QCOMPARE(summary.mixerRemoved, 0);
		QCOMPARE(summary.additions, 2);
		QCOMPARE(summary.modifications, 3);
		QCOMPARE(summary.deletions, 0);
		QVERIFY(!summary.highlights.isEmpty());
		const QString joined = summary.highlights.join(QLatin1Char('\n'));
		const QString delta = QString(QChar(u'\u0394'));
		QVERIFY2(joined.contains(delta), qPrintable(joined));
		QVERIFY2(joined.contains(QStringLiteral("+2")), qPrintable(joined));
		QVERIFY2(!joined.contains(QLatin1Char('~')), qPrintable(joined));

		ws.close();
	}

	void findLatestRecoverableStateFindsDirtyCrashState()
	{
		QTemporaryDir tmp;
		QVERIFY(tmp.isValid());

		const QString unsavedStore = mxm::ProjectWorkingState::createEphemeralStorePath(tmp.path());
		const QByteArray baseXml = makeProjectXml(120, QStringLiteral("Default"));
		const QByteArray crashXml = makeProjectXml(145, QStringLiteral("CrashEdit"));

		{
			mxm::ProjectWorkingState ws;
			QVERIFY(ws.open(unsavedStore));
			QVERIFY(ws.resetToBaseline(baseXml, QString(), 0));
			QVERIFY(ws.waitForSequence(ws.enqueueStateUpdate(crashXml)));
			ws.close();
		}

		const auto found = mxm::ProjectWorkingState::findLatestRecoverableState(tmp.path());
		QVERIFY(found.has_value());
		QCOMPARE(found->storePath, unsavedStore);
		QCOMPARE(canonicalizeXml(found->stateXml), canonicalizeXml(crashXml));
		QVERIFY(found->dirtySinceSave);

		mxm::ProjectWorkingState::removeStoreFiles(unsavedStore);
		const auto afterRemove = mxm::ProjectWorkingState::findLatestRecoverableState(tmp.path());
		QVERIFY(!afterRemove.has_value());
	}

	void pointWiseWorkingObjectsDiffAndLegacyFallback()
	{
		QTemporaryDir tmp;
		QVERIFY(tmp.isValid());

		const QString projectPath = tmp.filePath(QStringLiteral("pointwise.mmp"));
		const QString storePath = mxm::ProjectWorkingState::storePathForProject(projectPath, tmp.path());

		const QByteArray initialXml =
			"<?xml version=\"1.0\"?>\n"
			"<lmms-project version=\"31\" type=\"song\" creator=\"MXM\">\n"
			"  <head bpm=\"120\" timesig_numerator=\"4\" timesig_denominator=\"4\" mastervol=\"100\" masterpitch=\"0\"/>\n"
			"  <song>\n"
			"    <trackcontainer type=\"song\">\n"
			"      <track type=\"0\" name=\"Kick\">\n"
			"        <instrumenttrack/>\n"
			"        <midiclip pos=\"0\" len=\"192\"/>\n"
			"      </track>\n"
			"      <track type=\"0\" name=\"Snare\">\n"
			"        <instrumenttrack/>\n"
			"        <midiclip pos=\"0\" len=\"192\"/>\n"
			"      </track>\n"
			"    </trackcontainer>\n"
			"    <mixer hrtf=\"0\">\n"
			"      <mixerchannel num=\"0\" name=\"Master\" volume=\"1\" channel_layout=\"stereo\"/>\n"
			"    </mixer>\n"
			"  </song>\n"
			"</lmms-project>\n";

		const QByteArray hrtfChangedXml =
			"<?xml version=\"1.0\"?>\n"
			"<lmms-project version=\"31\" type=\"song\" creator=\"MXM\">\n"
			"  <head bpm=\"120\" timesig_numerator=\"4\" timesig_denominator=\"4\" mastervol=\"100\" masterpitch=\"0\"/>\n"
			"  <song>\n"
			"    <trackcontainer type=\"song\">\n"
			"      <track type=\"0\" name=\"Kick\">\n"
			"        <instrumenttrack/>\n"
			"        <midiclip pos=\"0\" len=\"192\"/>\n"
			"      </track>\n"
			"      <track type=\"0\" name=\"Snare\">\n"
			"        <instrumenttrack/>\n"
			"        <midiclip pos=\"0\" len=\"192\"/>\n"
			"      </track>\n"
			"    </trackcontainer>\n"
			"    <mixer hrtf=\"1\">\n"
			"      <mixerchannel num=\"0\" name=\"Master\" volume=\"1\" channel_layout=\"stereo\"/>\n"
			"    </mixer>\n"
			"  </song>\n"
			"</lmms-project>\n";

		const QByteArray snareDeletedXml =
			"<?xml version=\"1.0\"?>\n"
			"<lmms-project version=\"31\" type=\"song\" creator=\"MXM\">\n"
			"  <head bpm=\"120\" timesig_numerator=\"4\" timesig_denominator=\"4\" mastervol=\"100\" masterpitch=\"0\"/>\n"
			"  <song>\n"
			"    <trackcontainer type=\"song\">\n"
			"      <track type=\"0\" name=\"Kick\">\n"
			"        <instrumenttrack/>\n"
			"        <midiclip pos=\"0\" len=\"192\">\n"
			"          <note pos=\"0\" len=\"12\" key=\"57\" vol=\"100\" pan=\"0\"/>\n"
			"        </midiclip>\n"
			"      </track>\n"
			"    </trackcontainer>\n"
			"    <mixer hrtf=\"1\">\n"
			"      <mixerchannel num=\"0\" name=\"Master\" volume=\"1\" channel_layout=\"stereo\"/>\n"
			"    </mixer>\n"
			"  </song>\n"
			"</lmms-project>\n";

		mxm::ProjectWorkingState ws;
		QString err;
		QVERIFY2(ws.open(storePath, projectPath, &err), qPrintable(err));
		QVERIFY(ws.setSavedBaseline(initialXml, projectPath));
		QVERIFY(ws.waitForSequence(ws.enqueueStateUpdate(initialXml)));

		// 1. Initial write populates working_objects and leaves branch_state.state_xml empty.
		QCOMPARE(readRawBranchStateXml(storePath, QStringLiteral("main")), QByteArray());
		const auto tsInitial = readEntityTimestamps(storePath, QStringLiteral("main"));
		QVERIFY(tsInitial.count(QStringLiteral("meta:doc")) == 1);
		QVERIFY(tsInitial.count(QStringLiteral("track:0:0")) == 1);
		QVERIFY(tsInitial.count(QStringLiteral("track:0:1")) == 1);
		QVERIFY(tsInitial.count(QStringLiteral("mixer:attrs")) == 1);
		QVERIFY(tsInitial.count(QStringLiteral("mixerchannel:0")) == 1);

		const auto snapInitial = ws.readBranchSnapshot();
		QVERIFY(snapInitial.has_value());
		QCOMPARE(canonicalizeXml(snapInitial->stateXml), canonicalizeXml(initialXml));

		// 2. Editing a single entity updates ONLY that entity's row.
		QThread::msleep(15);
		QVERIFY(ws.waitForSequence(ws.enqueueStateUpdate(hrtfChangedXml)));
		const auto tsAfterHrtf = readEntityTimestamps(storePath, QStringLiteral("main"));
		QCOMPARE(tsAfterHrtf.size(), tsInitial.size());
		for (const auto& [key, oldTs] : tsInitial)
		{
			if (key == QStringLiteral("mixer:attrs"))
			{
				QVERIFY(tsAfterHrtf.at(key) > oldTs);
			}
			else
			{
				QCOMPARE(tsAfterHrtf.at(key), oldTs);
			}
		}

		// 3. Deleting a track removes its row and updating Kick touches only Kick.
		QThread::msleep(15);
		QVERIFY(ws.waitForSequence(ws.enqueueStateUpdate(snareDeletedXml)));
		const auto tsAfterDelete = readEntityTimestamps(storePath, QStringLiteral("main"));
		QVERIFY(tsAfterDelete.count(QStringLiteral("track:0:1")) == 0);
		QVERIFY(tsAfterDelete.at(QStringLiteral("track:0:0")) > tsAfterHrtf.at(QStringLiteral("track:0:0")));
		QCOMPARE(tsAfterDelete.at(QStringLiteral("mixer:attrs")), tsAfterHrtf.at(QStringLiteral("mixer:attrs")));
		QCOMPARE(tsAfterDelete.at(QStringLiteral("mixerchannel:0")), tsAfterHrtf.at(QStringLiteral("mixerchannel:0")));

		// 4. Reassembled XML from readBranchSnapshot() and findLatestRecoverableState() matches canonical XML.
		const auto snapAfterDelete = ws.readBranchSnapshot();
		QVERIFY(snapAfterDelete.has_value());
		QCOMPARE(canonicalizeXml(snapAfterDelete->stateXml), canonicalizeXml(snareDeletedXml));
		ws.close();

		const auto recovered = mxm::ProjectWorkingState::findLatestRecoverableState(tmp.path());
		QVERIFY(recovered.has_value());
		QCOMPARE(canonicalizeXml(recovered->stateXml), canonicalizeXml(snareDeletedXml));

		// 5. Legacy fallback: clearing working_objects and populating branch_state.state_xml still loads.
		{
			const QString conn = QStringLiteral("ws_test_legacy_inject");
			{
				QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), conn);
				db.setDatabaseName(storePath);
				QVERIFY(db.open());
				QSqlQuery del(db);
				QVERIFY(del.exec(QStringLiteral("DELETE FROM working_objects;")));
				QSqlQuery upd(db);
				upd.prepare(QStringLiteral("UPDATE branch_state SET state_xml = :xml WHERE branch_name = 'main';"));
				upd.bindValue(QStringLiteral(":xml"), initialXml);
				QVERIFY(upd.exec());
				db.close();
			}
			QSqlDatabase::removeDatabase(conn);
		}

		mxm::ProjectWorkingState legacyWs;
		QVERIFY2(legacyWs.open(storePath, projectPath, &err), qPrintable(err));
		const auto legacySnap = legacyWs.readBranchSnapshot();
		QVERIFY(legacySnap.has_value());
		QCOMPARE(canonicalizeXml(legacySnap->stateXml), canonicalizeXml(initialXml));
		legacyWs.close();
	}

	void enqueueEntityUpdatesModifiesOnlyTargetRowAndReassembles()
	{
		QTemporaryDir tmp;
		QVERIFY(tmp.isValid());

		const QString projectPath = tmp.filePath(QStringLiteral("incremental.mmp"));
		const QString storePath = mxm::ProjectWorkingState::storePathForProject(projectPath, tmp.path());

		const QByteArray initialXml =
			"<?xml version=\"1.0\"?>\n"
			"<lmms-project version=\"31\" type=\"song\" creator=\"MXM\">\n"
			"  <head bpm=\"120\" timesig_numerator=\"4\" timesig_denominator=\"4\" mastervol=\"100\" masterpitch=\"0\"/>\n"
			"  <song>\n"
			"    <trackcontainer type=\"song\">\n"
			"      <track type=\"0\" name=\"Kick\">\n"
			"        <instrumenttrack/>\n"
			"        <midiclip pos=\"0\" len=\"192\"/>\n"
			"      </track>\n"
			"      <track type=\"0\" name=\"Snare\">\n"
			"        <instrumenttrack/>\n"
			"        <midiclip pos=\"0\" len=\"192\"/>\n"
			"      </track>\n"
			"    </trackcontainer>\n"
			"    <mixer hrtf=\"0\">\n"
			"      <mixerchannel num=\"0\" name=\"Master\" volume=\"1\" channel_layout=\"stereo\"/>\n"
			"    </mixer>\n"
			"  </song>\n"
			"</lmms-project>\n";

		const QByteArray expectedAfterHrtfXml =
			"<?xml version=\"1.0\"?>\n"
			"<lmms-project version=\"31\" type=\"song\" creator=\"MXM\">\n"
			"  <head bpm=\"120\" timesig_numerator=\"4\" timesig_denominator=\"4\" mastervol=\"100\" masterpitch=\"0\"/>\n"
			"  <song>\n"
			"    <trackcontainer type=\"song\">\n"
			"      <track type=\"0\" name=\"Kick\">\n"
			"        <instrumenttrack/>\n"
			"        <midiclip pos=\"0\" len=\"192\"/>\n"
			"      </track>\n"
			"      <track type=\"0\" name=\"Snare\">\n"
			"        <instrumenttrack/>\n"
			"        <midiclip pos=\"0\" len=\"192\"/>\n"
			"      </track>\n"
			"    </trackcontainer>\n"
			"    <mixer hrtf=\"1\">\n"
			"      <mixerchannel num=\"0\" name=\"Master\" volume=\"1\" channel_layout=\"stereo\"/>\n"
			"    </mixer>\n"
			"  </song>\n"
			"</lmms-project>\n";

		const QByteArray updatedKickPayload =
			"<track type=\"0\" name=\"Kick\">\n"
			"  <instrumenttrack/>\n"
			"  <midiclip pos=\"0\" len=\"192\">\n"
			"    <note pos=\"0\" len=\"12\" key=\"57\" vol=\"100\" pan=\"0\"/>\n"
			"  </midiclip>\n"
			"</track>";

		const QByteArray expectedAfterKickXml =
			"<?xml version=\"1.0\"?>\n"
			"<lmms-project version=\"31\" type=\"song\" creator=\"MXM\">\n"
			"  <head bpm=\"120\" timesig_numerator=\"4\" timesig_denominator=\"4\" mastervol=\"100\" masterpitch=\"0\"/>\n"
			"  <song>\n"
			"    <trackcontainer type=\"song\">\n"
			"      <track type=\"0\" name=\"Kick\">\n"
			"        <instrumenttrack/>\n"
			"        <midiclip pos=\"0\" len=\"192\">\n"
			"          <note pos=\"0\" len=\"12\" key=\"57\" vol=\"100\" pan=\"0\"/>\n"
			"        </midiclip>\n"
			"      </track>\n"
			"      <track type=\"0\" name=\"Snare\">\n"
			"        <instrumenttrack/>\n"
			"        <midiclip pos=\"0\" len=\"192\"/>\n"
			"      </track>\n"
			"    </trackcontainer>\n"
			"    <mixer hrtf=\"1\">\n"
			"      <mixerchannel num=\"0\" name=\"Master\" volume=\"1\" channel_layout=\"stereo\"/>\n"
			"    </mixer>\n"
			"  </song>\n"
			"</lmms-project>\n";

		mxm::ProjectWorkingState ws;
		QString err;
		QVERIFY2(ws.open(storePath, projectPath, &err), qPrintable(err));
		QVERIFY(ws.setSavedBaseline(initialXml, projectPath));
		QVERIFY(ws.waitForSequence(ws.enqueueStateUpdate(initialXml)));
		QVERIFY(ws.activeBranchHasEntities());
		QCOMPARE(readRawBranchStateXml(storePath, QStringLiteral("main")), QByteArray());

		const auto tsInitial = readEntityTimestamps(storePath, QStringLiteral("main"));
		QVERIFY(tsInitial.count(QStringLiteral("mixer:attrs")) == 1);
		QVERIFY(tsInitial.count(QStringLiteral("track:0:0")) == 1);
		QVERIFY(tsInitial.count(QStringLiteral("track:0:1")) == 1);

		// 1. Update ONLY mixer:attrs via enqueueEntityUpdates.
		QCoreApplication::processEvents();
		QThread::msleep(15);
		QSignalSpy spy(&ws, &mxm::ProjectWorkingState::netChangesReady);
		QVERIFY(spy.isValid());

		mxm::WorkingEntityUpdate hrtfUpdate;
		hrtfUpdate.entityKey = QStringLiteral("mixer:attrs");
		hrtfUpdate.kind = QStringLiteral("mixer_attrs");
		hrtfUpdate.sortOrder = -1;
		hrtfUpdate.payloadBlob = QByteArrayLiteral("{\"hrtf\":\"1\"}");

		const quint64 hrtfSeq = ws.enqueueEntityUpdates({ hrtfUpdate });
		QVERIFY(hrtfSeq > 0);
		QVERIFY(ws.waitForSequence(hrtfSeq, 5000));
		QTRY_VERIFY_WITH_TIMEOUT(spy.count() >= 1, 5000);

		const auto tsAfterHrtf = readEntityTimestamps(storePath, QStringLiteral("main"));
		QCOMPARE(tsAfterHrtf.size(), tsInitial.size());
		for (const auto& [key, oldTs] : tsInitial)
		{
			if (key == QStringLiteral("mixer:attrs"))
			{
				QVERIFY(tsAfterHrtf.at(key) > oldTs);
			}
			else
			{
				QCOMPARE(tsAfterHrtf.at(key), oldTs);
			}
		}

		const auto snapAfterHrtf = ws.readBranchSnapshot();
		QVERIFY(snapAfterHrtf.has_value());
		QCOMPARE(canonicalizeXml(snapAfterHrtf->stateXml), canonicalizeXml(expectedAfterHrtfXml));
		QCOMPARE(readRawBranchStateXml(storePath, QStringLiteral("main")), QByteArray());

		const auto hrtfSummary = spy.last().at(1).value<mxm::NetChangeSummary>();
		QCOMPARE(spy.last().at(0).toULongLong(), ws.sessionGeneration());
		QVERIFY(hrtfSummary.differsFromSaved);
		QVERIFY(hrtfSummary.mixerChanges >= 1);

		// 2. Update ONLY track:0:0 via enqueueEntityUpdates.
		QThread::msleep(15);
		mxm::WorkingEntityUpdate kickUpdate;
		kickUpdate.entityKey = QStringLiteral("track:0:0");
		kickUpdate.kind = QStringLiteral("track");
		kickUpdate.sortOrder = -1;
		kickUpdate.payloadBlob = updatedKickPayload;

		const quint64 kickSeq = ws.enqueueEntityUpdates({ kickUpdate });
		QVERIFY(kickSeq > 0);
		QVERIFY(ws.waitForSequence(kickSeq, 5000));

		const auto tsAfterKick = readEntityTimestamps(storePath, QStringLiteral("main"));
		QCOMPARE(tsAfterKick.size(), tsAfterHrtf.size());
		for (const auto& [key, oldTs] : tsAfterHrtf)
		{
			if (key == QStringLiteral("track:0:0"))
			{
				QVERIFY(tsAfterKick.at(key) > oldTs);
			}
			else
			{
				QCOMPARE(tsAfterKick.at(key), oldTs);
			}
		}

		const auto snapAfterKick = ws.readBranchSnapshot();
		QVERIFY(snapAfterKick.has_value());
		QCOMPARE(canonicalizeXml(snapAfterKick->stateXml), canonicalizeXml(expectedAfterKickXml));
		QCOMPARE(readRawBranchStateXml(storePath, QStringLiteral("main")), QByteArray());

		ws.close();
	}

	void opaquePluginChangeIsNotDoubleCounted()
	{
		const QByteArray baseXml =
			"<?xml version=\"1.0\"?>\n"
			"<lmms-project version=\"31\" type=\"song\" creator=\"MXM\">\n"
			"  <head bpm=\"120\" timesig_numerator=\"4\" timesig_denominator=\"4\" mastervol=\"100\" masterpitch=\"0\"/>\n"
			"  <song>\n"
			"    <trackcontainer type=\"song\">\n"
			"      <track type=\"0\" name=\"Synth\">\n"
			"        <instrumenttrack>\n"
			"          <instrument name=\"vestige\">\n"
			"            <state data=\"AAAA\"/>\n"
			"          </instrument>\n"
			"        </instrumenttrack>\n"
			"        <midiclip pos=\"0\" len=\"192\"/>\n"
			"      </track>\n"
			"      <track type=\"0\" name=\"EmptyTrack\">\n"
			"        <instrumenttrack/>\n"
			"      </track>\n"
			"    </trackcontainer>\n"
			"    <mixer hrtf=\"0\">\n"
			"      <mixerchannel num=\"0\" name=\"Master\" volume=\"1\" channel_layout=\"stereo\"/>\n"
			"    </mixer>\n"
			"  </song>\n"
			"</lmms-project>\n";

		// 1. Changing only an opaque <state> blob inside a <track> must report ~1 (NOT double-counted).
		const QByteArray opaqueChangedXml =
			"<?xml version=\"1.0\"?>\n"
			"<lmms-project version=\"31\" type=\"song\" creator=\"MXM\">\n"
			"  <head bpm=\"120\" timesig_numerator=\"4\" timesig_denominator=\"4\" mastervol=\"100\" masterpitch=\"0\"/>\n"
			"  <song>\n"
			"    <trackcontainer type=\"song\">\n"
			"      <track type=\"0\" name=\"Synth\">\n"
			"        <instrumenttrack>\n"
			"          <instrument name=\"vestige\">\n"
			"            <state data=\"BBBB\"/>\n"
			"          </instrument>\n"
			"        </instrumenttrack>\n"
			"        <midiclip pos=\"0\" len=\"192\"/>\n"
			"      </track>\n"
			"      <track type=\"0\" name=\"EmptyTrack\">\n"
			"        <instrumenttrack/>\n"
			"      </track>\n"
			"    </trackcontainer>\n"
			"    <mixer hrtf=\"0\">\n"
			"      <mixerchannel num=\"0\" name=\"Master\" volume=\"1\" channel_layout=\"stereo\"/>\n"
			"    </mixer>\n"
			"  </song>\n"
			"</lmms-project>\n";

		const auto opaqueDiff = mxm::ProjectWorkingState::computeNetChangesBetween(baseXml, opaqueChangedXml);
		QVERIFY(opaqueDiff.differsFromSaved);
		QVERIFY(opaqueDiff.opaquePluginChanges);
		QCOMPARE(opaqueDiff.tracksModified, 1);
		QCOMPARE(opaqueDiff.additions, 0);
		QCOMPARE(opaqueDiff.modifications, 1);
		QCOMPARE(opaqueDiff.deletions, 0);

		// 1b. Changing only tempo/BPM reports additions == 0, modifications == 1, deletions == 0.
		QByteArray bpmChangedXml = baseXml;
		bpmChangedXml.replace("bpm=\"120\"", "bpm=\"132\"");
		const auto bpmDiff = mxm::ProjectWorkingState::computeNetChangesBetween(baseXml, bpmChangedXml);
		QVERIFY(bpmDiff.differsFromSaved);
		QVERIFY(bpmDiff.tempoOrTimeSigChanged);
		QCOMPARE(bpmDiff.additions, 0);
		QCOMPARE(bpmDiff.modifications, 1);
		QCOMPARE(bpmDiff.deletions, 0);

		// 1c. Changing only HRTF reports additions == 0, modifications == 1, deletions == 0.
		QByteArray hrtfOnlyXml = baseXml;
		hrtfOnlyXml.replace("hrtf=\"0\"", "hrtf=\"1\"");
		const auto hrtfOnlyDiff = mxm::ProjectWorkingState::computeNetChangesBetween(baseXml, hrtfOnlyXml);
		QVERIFY(hrtfOnlyDiff.differsFromSaved);
		QCOMPARE(hrtfOnlyDiff.mixerChanges, 1);
		QCOMPARE(hrtfOnlyDiff.mixerModified, 1);
		QCOMPARE(hrtfOnlyDiff.additions, 0);
		QCOMPARE(hrtfOnlyDiff.modifications, 1);
		QCOMPARE(hrtfOnlyDiff.deletions, 0);

		// 2. Adding 2 notes to an existing track reports additions == 2, modifications == 0, deletions == 0.
		const QByteArray twoNotesAddedXml =
			"<?xml version=\"1.0\"?>\n"
			"<lmms-project version=\"31\" type=\"song\" creator=\"MXM\">\n"
			"  <head bpm=\"120\" timesig_numerator=\"4\" timesig_denominator=\"4\" mastervol=\"100\" masterpitch=\"0\"/>\n"
			"  <song>\n"
			"    <trackcontainer type=\"song\">\n"
			"      <track type=\"0\" name=\"Synth\">\n"
			"        <instrumenttrack>\n"
			"          <instrument name=\"vestige\">\n"
			"            <state data=\"AAAA\"/>\n"
			"          </instrument>\n"
			"        </instrumenttrack>\n"
			"        <midiclip pos=\"0\" len=\"192\">\n"
			"          <note pos=\"0\" len=\"12\" key=\"60\" vol=\"100\" pan=\"0\"/>\n"
			"          <note pos=\"24\" len=\"12\" key=\"64\" vol=\"100\" pan=\"0\"/>\n"
			"        </midiclip>\n"
			"      </track>\n"
			"      <track type=\"0\" name=\"EmptyTrack\">\n"
			"        <instrumenttrack/>\n"
			"      </track>\n"
			"    </trackcontainer>\n"
			"    <mixer hrtf=\"0\">\n"
			"      <mixerchannel num=\"0\" name=\"Master\" volume=\"1\" channel_layout=\"stereo\"/>\n"
			"    </mixer>\n"
			"  </song>\n"
			"</lmms-project>\n";

		const auto notesDiff = mxm::ProjectWorkingState::computeNetChangesBetween(baseXml, twoNotesAddedXml);
		QVERIFY(notesDiff.differsFromSaved);
		QCOMPARE(notesDiff.additions, 2);
		QCOMPARE(notesDiff.modifications, 0);
		QCOMPARE(notesDiff.deletions, 0);

		// 3. Removing 1 empty track reports additions == 0, modifications == 0, deletions == 1.
		const QByteArray trackRemovedXml =
			"<?xml version=\"1.0\"?>\n"
			"<lmms-project version=\"31\" type=\"song\" creator=\"MXM\">\n"
			"  <head bpm=\"120\" timesig_numerator=\"4\" timesig_denominator=\"4\" mastervol=\"100\" masterpitch=\"0\"/>\n"
			"  <song>\n"
			"    <trackcontainer type=\"song\">\n"
			"      <track type=\"0\" name=\"Synth\">\n"
			"        <instrumenttrack>\n"
			"          <instrument name=\"vestige\">\n"
			"            <state data=\"AAAA\"/>\n"
			"          </instrument>\n"
			"        </instrumenttrack>\n"
			"        <midiclip pos=\"0\" len=\"192\"/>\n"
			"      </track>\n"
			"    </trackcontainer>\n"
			"    <mixer hrtf=\"0\">\n"
			"      <mixerchannel num=\"0\" name=\"Master\" volume=\"1\" channel_layout=\"stereo\"/>\n"
			"    </mixer>\n"
			"  </song>\n"
			"</lmms-project>\n";

		const auto removedDiff = mxm::ProjectWorkingState::computeNetChangesBetween(baseXml, trackRemovedXml);
		QVERIFY(removedDiff.differsFromSaved);
		QCOMPARE(removedDiff.additions, 0);
		QCOMPARE(removedDiff.modifications, 0);
		QCOMPARE(removedDiff.deletions, 1);
	}
};

QTEST_GUILESS_MAIN(ProjectWorkingStateTest)
#include "ProjectWorkingStateTest.moc"
