/*
 * WorkspaceLayoutTest.cpp - unit tests for workspace layout model, storage,
 * project round-trip, legacy compatibility, semantic diff neutrality, and tiler.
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
 *
 */

#include <QCoreApplication>
#include <QDir>
#include <QDomDocument>
#include <QFile>
#include <QJsonArray>
#include <QJsonObject>
#include <QTemporaryDir>
#include <QTest>

#include "DataFile.h"
#include "Engine.h"
#include "ProjectPackageService.h"
#include "ProjectSemanticDiff.h"
#include "Song.h"
#include "WorkspaceLayout.h"

using namespace mxm;

namespace
{

WorkspaceLayoutSnapshot makeCustomSnapshot(const QString& activeId,
	bool songVisible,
	bool mixerVisible,
	bool pianoVisible,
	double songH)
{
	WorkspaceLayoutSnapshot snap;
	snap.activeWindowId = activeId;

	WorkspaceWindowEntry song;
	song.id = QStringLiteral("songeditor");
	song.visible = songVisible;
	song.relX = 0.0;
	song.relY = 0.0;
	song.relWidth = 1.0;
	song.relHeight = songH;
	song.zOrder = 2;

	WorkspaceWindowEntry mixer;
	mixer.id = QStringLiteral("mixer");
	mixer.visible = mixerVisible;
	mixer.relX = 0.0;
	mixer.relY = songH;
	mixer.relWidth = 1.0;
	mixer.relHeight = 1.0 - songH;
	mixer.zOrder = 1;

	WorkspaceWindowEntry piano;
	piano.id = QStringLiteral("pianoroll");
	piano.visible = pianoVisible;
	piano.relX = 0.1;
	piano.relY = 0.1;
	piano.relWidth = 0.7;
	piano.relHeight = 0.6;
	piano.zOrder = 3;

	snap.windows = {song, mixer, piano};
	return snap;
}

bool hasAnyOverlap(const QVector<WorkspaceTiler::TilePlacement>& placements)
{
	for (int i = 0; i < placements.size(); ++i)
	{
		for (int j = i + 1; j < placements.size(); ++j)
		{
			if (placements[i].geometry.intersects(placements[j].geometry))
			{
				return true;
			}
		}
	}
	return false;
}

qint64 rectArea(const QRect& r)
{
	return static_cast<qint64>(r.width()) * static_cast<qint64>(r.height());
}

} // namespace

class WorkspaceLayoutTest : public QObject
{
	Q_OBJECT

private slots:
	void initTestCase()
	{
		Engine::init(true);
	}

	void cleanupTestCase()
	{
		Engine::destroy();
	}

	void testGlobalLayoutDefaultAndPersistence()
	{
		QTemporaryDir tempDir;
		QVERIFY(tempDir.isValid());
		WorkspaceLayoutStorage::ScopedConfigRootOverride overrideRoot(tempDir.path());

		// Clean install returns built-in default with Song Editor + Mixer visible.
		const WorkspaceLayoutSnapshot initial = WorkspaceLayoutStorage::loadGlobalLayout();
		QVERIFY(initial.isValid());
		QVERIFY(initial.findWindow(QStringLiteral("songeditor")) != nullptr);
		QVERIFY(initial.findWindow(QStringLiteral("songeditor"))->visible);
		QVERIFY(initial.findWindow(QStringLiteral("mixer")) != nullptr);
		QVERIFY(initial.findWindow(QStringLiteral("mixer"))->visible);
		QVERIFY(initial.findWindow(QStringLiteral("pianoroll")) != nullptr);
		QVERIFY(!initial.findWindow(QStringLiteral("pianoroll"))->visible);

		// Save custom global preset and reload independently of any project.
		const WorkspaceLayoutSnapshot custom =
			makeCustomSnapshot(QStringLiteral("pianoroll"), true, false, true, 0.45);
		QString err;
		QVERIFY2(WorkspaceLayoutStorage::saveGlobalLayout(custom, &err), qPrintable(err));

		const WorkspaceLayoutSnapshot reloaded = WorkspaceLayoutStorage::loadGlobalLayout();
		QCOMPARE(reloaded, custom);
	}

	void testVisibilityDetectionForRestorableLayouts()
	{
		WorkspaceLayoutSnapshot snapshot = WorkspaceLayoutSnapshot::builtInDefault();
		QVERIFY(snapshot.hasVisibleWindow());

		for (auto& entry : snapshot.windows)
		{
			entry.visible = false;
		}
		QVERIFY(!snapshot.hasVisibleWindow());
	}

	void testProjectLayoutStatesAndSemanticDiffNeutrality()
	{
		Song* song = Engine::getSong();
		QVERIFY(song != nullptr);

		// Start from a clean empty project.
		QVERIFY(song->applyEmptyProject().success);
		QVERIFY(!song->hasProjectLayoutPreset());
		QVERIFY(!song->hasCurrentLayoutState());
		QVERIFY(!song->isModified());

		const QByteArray baselineXml = song->saveProjectToByteArray();
		QVERIFY(!baselineXml.isEmpty());

		const WorkspaceLayoutSnapshot presetA =
			makeCustomSnapshot(QStringLiteral("songeditor"), true, true, false, 0.55);
		const WorkspaceLayoutSnapshot currentB =
			makeCustomSnapshot(QStringLiteral("pianoroll"), true, false, true, 0.40);

		// Reload the clean baseline XML so we start with isModified() == false.
		QVERIFY(song->applyProjectPayload(baselineXml, {}, {}, false).success);
		QVERIFY(!song->isModified());

		const QByteArray cleanXml = song->saveProjectToByteArray();
		QVERIFY(!cleanXml.isEmpty());

		// Layout-only mutations must NEVER mark Song dirty.
		QVERIFY(song->applyProjectPayload(cleanXml, {}, {}, false).success);
		QVERIFY(!song->isModified());

		song->setProjectLayoutPreset(presetA);
		QVERIFY(song->hasProjectLayoutPreset());
		QCOMPARE(*song->projectLayoutPreset(), presetA);
		QVERIFY(!song->isModified());

		song->setCurrentLayoutState(currentB);
		QVERIFY(song->hasCurrentLayoutState());
		QCOMPARE(*song->currentLayoutState(), currentB);
		QVERIFY(!song->isModified());

		const QByteArray modifiedLayoutXml = song->saveProjectToByteArray();
		QVERIFY(!modifiedLayoutXml.isEmpty());

		// ProjectSemanticDiff must report 0 musical changes.
		const auto diff = ProjectSemanticDiff::compare(cleanXml, modifiedLayoutXml);
		QCOMPARE(diff.additions, 0);
		QCOMPARE(diff.modifications, 0);
		QCOMPARE(diff.deletions, 0);

		// Reopen from serialized XML: both preset A and current B survive independently.
		QVERIFY(song->applyProjectPayload(modifiedLayoutXml, {}, {}, false).success);
		QVERIFY(song->hasProjectLayoutPreset());
		QVERIFY(song->hasCurrentLayoutState());
		QCOMPARE(*song->projectLayoutPreset(), presetA);
		QCOMPARE(*song->currentLayoutState(), currentB);

		// Removing project preset leaves current state untouched and stays clean.
		song->clearProjectLayoutPreset();
		QVERIFY(!song->hasProjectLayoutPreset());
		QVERIFY(song->hasCurrentLayoutState());
		QCOMPARE(*song->currentLayoutState(), currentB);
		QVERIFY(!song->isModified());

		// New project must NOT leak previous project's layout state.
		QVERIFY(song->applyEmptyProject().success);
		QVERIFY(!song->hasProjectLayoutPreset());
		QVERIFY(!song->hasCurrentLayoutState());
	}

	void testMmpMmpzAndMxmpRoundTrip()
	{
		QTemporaryDir tempDir;
		QVERIFY(tempDir.isValid());

		Song* song = Engine::getSong();
		QVERIFY(song->applyEmptyProject().success);

		const WorkspaceLayoutSnapshot preset =
			makeCustomSnapshot(QStringLiteral("songeditor"), true, true, false, 0.62);
		const WorkspaceLayoutSnapshot current =
			makeCustomSnapshot(QStringLiteral("pianoroll"), true, true, true, 0.48);

		song->setProjectLayoutPreset(preset);
		song->setCurrentLayoutState(current);

		// 1. MMP round-trip
		const QString mmpPath = QDir(tempDir.path()).filePath(QStringLiteral("layout_test.mmp"));
		QVERIFY(song->saveProjectFile(mmpPath, false));
		QFile mmpFile(mmpPath);
		QVERIFY(mmpFile.open(QIODevice::ReadOnly));
		QVERIFY(song->applyProjectPayload(mmpFile.readAll(), mmpPath, tempDir.path(), false).success);
		QVERIFY(song->hasProjectLayoutPreset());
		QVERIFY(song->hasCurrentLayoutState());
		QCOMPARE(*song->projectLayoutPreset(), preset);
		QCOMPARE(*song->currentLayoutState(), current);

		// 2. MMPZ round-trip
		const QString mmpzPath = QDir(tempDir.path()).filePath(QStringLiteral("layout_test.mmpz"));
		QVERIFY(song->saveProjectFile(mmpzPath, false));
		DataFile mmpzData(mmpzPath);
		QByteArray mmpzXml;
		QTextStream ts(&mmpzXml, QIODevice::WriteOnly);
		mmpzData.write(ts);
		ts.flush();
		QVERIFY(song->applyProjectPayload(mmpzXml, mmpzPath, tempDir.path(), false).success);
		QVERIFY(song->hasProjectLayoutPreset());
		QVERIFY(song->hasCurrentLayoutState());
		QCOMPARE(*song->projectLayoutPreset(), preset);
		QCOMPARE(*song->currentLayoutState(), current);

		// 3. MXMP package round-trip
		const QString mxmpPath = QDir(tempDir.path()).filePath(QStringLiteral("layout_test.mxmp"));
		QVERIFY(mmpFile.seek(0));
		const QByteArray mmpBytes = mmpFile.readAll();
		const auto exportRes = ProjectPackageService::exportPackage(mmpPath, mmpBytes, mxmpPath);
		QVERIFY2(exportRes.success, qPrintable(exportRes.userErrorMessage));

		const QString extractDir = QDir(tempDir.path()).filePath(QStringLiteral("unpacked"));
		const auto openRes = ProjectPackageService::importPackage(mxmpPath, extractDir);
		QVERIFY2(openRes.success, qPrintable(openRes.userErrorMessage));
		QFile pkgProjectFile(openRes.extractedProjectFilePath);
		QVERIFY(pkgProjectFile.open(QIODevice::ReadOnly));
		QVERIFY(song->applyProjectPayload(pkgProjectFile.readAll(), openRes.extractedProjectFilePath, extractDir, false).success);
		QVERIFY(song->hasProjectLayoutPreset());
		QVERIFY(song->hasCurrentLayoutState());
		QCOMPARE(*song->projectLayoutPreset(), preset);
		QCOMPARE(*song->currentLayoutState(), current);
	}

	void testLegacyProjectCompatibility()
	{
#ifdef MXM_TEST_SOURCE_DIR
		const QString crunkPath = QStringLiteral(MXM_TEST_SOURCE_DIR)
			+ QStringLiteral("/data/projects/shorties/Crunk(Demo).mmp");
		QFile crunkFile(crunkPath);
		QVERIFY2(crunkFile.open(QIODevice::ReadOnly), qPrintable(crunkPath));
		const QByteArray crunkBytes = crunkFile.readAll();

		Song* song = Engine::getSong();
		QVERIFY(song->applyProjectPayload(crunkBytes, crunkPath, {}, false).success);
		// Legacy project MUST populate resumed current layout state without inventing a preset.
		QVERIFY(!song->hasProjectLayoutPreset());
		QVERIFY(song->hasCurrentLayoutState());
		const auto* songWin = song->currentLayoutState()->findWindow(QStringLiteral("songeditor"));
		const auto* mixerWin = song->currentLayoutState()->findWindow(QStringLiteral("mixer"));
		QVERIFY(songWin != nullptr);
		QVERIFY(songWin->visible);
		QVERIFY(mixerWin != nullptr);
		QVERIFY(mixerWin->visible);
#endif

		// Synthetic legacy XML check
		const QByteArray synthetic = QByteArrayLiteral(
			"<?xml version=\"1.0\"?>"
			"<lmms-project version=\"1.0\" type=\"song\">"
			"<head bpm=\"120\" timesig_numerator=\"4\" timesig_denominator=\"4\" mastervol=\"100\" masterpitch=\"0\"/>"
			"<song>"
			"<trackcontainer type=\"song\" x=\"10\" y=\"20\" width=\"700\" height=\"350\" visible=\"1\" maximized=\"0\"/>"
			"<mixer x=\"10\" y=\"380\" width=\"700\" height=\"260\" visible=\"1\" maximized=\"0\"/>"
			"<pianoroll x=\"40\" y=\"40\" width=\"640\" height=\"480\" visible=\"0\" maximized=\"0\"/>"
			"</song>"
			"</lmms-project>");
		QDomDocument doc;
		QVERIFY(static_cast<bool>(doc.setContent(synthetic)));
		const QDomElement songEl = doc.documentElement().firstChildElement(QStringLiteral("song"));
		const WorkspaceLayoutSnapshot legacy = WorkspaceLayoutSnapshot::fromLegacyProjectDom(songEl);
		QVERIFY(legacy.isValid());
		QVERIFY(legacy.findWindow(QStringLiteral("songeditor")) != nullptr);
		QVERIFY(legacy.findWindow(QStringLiteral("mixer")) != nullptr);
		QVERIFY(legacy.findWindow(QStringLiteral("pianoroll")) != nullptr);
		QVERIFY(!legacy.findWindow(QStringLiteral("pianoroll"))->visible);
	}

	void testIntelligentTilerDeterminismAndQuality()
	{
		const QVector<QSize> viewports = {
			QSize(1024, 700),
			QSize(1440, 900),
			QSize(1920, 1080),
		};

		auto spec = [](const char* id, WorkspaceWindowRole role, QSize minSize) {
			WorkspaceTiler::TileWindowSpec s;
			s.id = QLatin1String(id);
			s.role = role;
			s.minSize = minSize;
			s.frameOverhead = QSize(6, 28);
			return s;
		};

		const QVector<QVector<WorkspaceTiler::TileWindowSpec>> cases = {
			{ spec("songeditor", WorkspaceWindowRole::SongEditor, QSize(360, 180)) },
			{ spec("songeditor", WorkspaceWindowRole::SongEditor, QSize(360, 180)),
			  spec("mixer", WorkspaceWindowRole::Mixer, QSize(340, 180)) },
			{ spec("songeditor", WorkspaceWindowRole::SongEditor, QSize(360, 180)),
			  spec("pianoroll", WorkspaceWindowRole::PianoRoll, QSize(360, 200)),
			  spec("mixer", WorkspaceWindowRole::Mixer, QSize(340, 180)) },
			{ spec("songeditor", WorkspaceWindowRole::SongEditor, QSize(360, 180)),
			  spec("pianoroll", WorkspaceWindowRole::PianoRoll, QSize(360, 200)),
			  spec("automationeditor", WorkspaceWindowRole::AutomationEditor, QSize(320, 160)),
			  spec("mixer", WorkspaceWindowRole::Mixer, QSize(340, 180)),
			  spec("controllerrack", WorkspaceWindowRole::ControllerRack, QSize(220, 140)) },
			{ spec("songeditor", WorkspaceWindowRole::SongEditor, QSize(320, 160)),
			  spec("pianoroll", WorkspaceWindowRole::PianoRoll, QSize(320, 160)),
			  spec("patterneditor", WorkspaceWindowRole::PatternEditor, QSize(280, 140)),
			  spec("automationeditor", WorkspaceWindowRole::AutomationEditor, QSize(280, 140)),
			  spec("mixer", WorkspaceWindowRole::Mixer, QSize(300, 160)),
			  spec("controllerrack", WorkspaceWindowRole::ControllerRack, QSize(200, 120)),
			  spec("projectnotes", WorkspaceWindowRole::ProjectNotes, QSize(200, 120)) },
		};

		for (const auto& vp : viewports)
		{
			for (const auto& openWindows : cases)
			{
				const auto r1 = WorkspaceTiler::computeLayout(vp, openWindows);
				const auto r2 = WorkspaceTiler::computeLayout(vp, openWindows);
				QCOMPARE(r1.placements.size(), openWindows.size());
				QCOMPARE(r2.placements.size(), openWindows.size());
				QVERIFY(!hasAnyOverlap(r1.placements));

				// Deterministic output.
				for (int i = 0; i < r1.placements.size(); ++i)
				{
					QCOMPARE(r1.placements[i].id, r2.placements[i].id);
					QCOMPARE(r1.placements[i].geometry, r2.placements[i].geometry);
					QVERIFY(QRect(QPoint(0, 0), vp).contains(r1.placements[i].geometry));
				}

				// Priority check: Song Editor should receive larger area than utility panels.
				const auto* songPlacement = r1.findPlacement(QStringLiteral("songeditor"));
				const auto* notesPlacement = r1.findPlacement(QStringLiteral("projectnotes"));
				if (songPlacement && notesPlacement)
				{
					QVERIFY(rectArea(songPlacement->geometry) > rectArea(notesPlacement->geometry));
				}
			}
		}

		// Infeasible minimum sizes must report feasible == false with feedbackMessage.
		const QVector<WorkspaceTiler::TileWindowSpec> tooMany = {
			spec("songeditor", WorkspaceWindowRole::SongEditor, QSize(500, 400)),
			spec("pianoroll", WorkspaceWindowRole::PianoRoll, QSize(500, 400)),
			spec("mixer", WorkspaceWindowRole::Mixer, QSize(500, 400)),
		};
		const auto infeasible = WorkspaceTiler::computeLayout(QSize(600, 400), tooMany);
		QVERIFY(!infeasible.feasible);
		QVERIFY(!infeasible.feedbackMessage.isEmpty());
	}

	void testViewportClampingAndRelativeAdaptation()
	{
		WorkspaceWindowEntry offscreen;
		offscreen.id = QStringLiteral("pianoroll");
		offscreen.visible = true;
		offscreen.relX = 0.95;
		offscreen.relY = 0.92;
		offscreen.relWidth = 0.80;
		offscreen.relHeight = 0.70;

		const QSize smallVp(640, 480);
		const QRect resolved = WorkspaceLayoutSnapshot::resolveWindowRect(offscreen, smallVp, QSize(200, 140));
		QVERIFY(QRect(QPoint(0, 0), smallVp).contains(resolved));
		QVERIFY(resolved.width() >= 200);
		QVERIFY(resolved.height() >= 140);
	}

	void testDetachedGeometryCoordinateConversionAndSnapshotRoundTrip()
	{
		const QPoint viewportOrigin(120, 80);
		const QSize viewportSize(1280, 760);
		const QRect viewportRect(160, 95, 640, 380);
		const QRect globalRect =
			WorkspaceLayoutSnapshot::viewportRectToGlobal(viewportRect, viewportOrigin);
		QCOMPARE(globalRect, QRect(280, 175, 640, 380));
		QCOMPARE(WorkspaceLayoutSnapshot::globalRectToViewport(globalRect, viewportOrigin), viewportRect);

		// Raw conversion preserves off-viewport geometries; normalization happens separately.
		const QRect offscreenViewport(-80, -40, 300, 200);
		const QRect offscreenGlobal =
			WorkspaceLayoutSnapshot::viewportRectToGlobal(offscreenViewport, viewportOrigin);
		QCOMPARE(WorkspaceLayoutSnapshot::globalRectToViewport(offscreenGlobal, viewportOrigin), offscreenViewport);

		WorkspaceWindowEntry detached;
		detached.id = QStringLiteral("pianoroll");
		detached.visible = true;
		detached.maximized = true;
		detached.detached = true;
		detached.zOrder = 2;
		WorkspaceLayoutSnapshot::setRelativeGeometry(detached, viewportRect, viewportSize);

		const QRect resolved =
			WorkspaceLayoutSnapshot::resolveWindowRect(detached, viewportSize, QSize(100, 80));
		QCOMPARE(resolved, viewportRect);
		QCOMPARE(WorkspaceLayoutSnapshot::viewportRectToGlobal(resolved, viewportOrigin), globalRect);

		WorkspaceLayoutSnapshot snapshot;
		snapshot.activeWindowId = detached.id;
		snapshot.windows = {detached};

		QDomDocument doc;
		const QDomElement root = snapshot.toXml(doc, QStringLiteral("layout"));
		doc.appendChild(root);
		QCOMPARE(WorkspaceLayoutSnapshot::fromXml(root), snapshot);
		QCOMPARE(WorkspaceLayoutSnapshot::fromJson(snapshot.toJson()), snapshot);
	}

	void testDetachedGeometryPolicyRoundTripsAndOffscreenPositions()
	{
		const QSize viewportSize(1280, 760);
		const QPoint viewportOrigin(120, 80);

		auto verifyDetachedRoundTrip = [&](const QRect& rect) {
			WorkspaceWindowEntry entry;
			entry.id = QStringLiteral("pianoroll");
			entry.visible = true;
			entry.detached = true;
			entry.zOrder = 4;
			WorkspaceLayoutSnapshot::setRelativeGeometry(entry, rect, viewportSize);
			QVERIFY(entry.hasDetachedGeometry());
			QCOMPARE(entry.detachedX, rect.x());
			QCOMPARE(entry.detachedY, rect.y());
			QCOMPARE(entry.detachedWidth, rect.width());
			QCOMPARE(entry.detachedHeight, rect.height());
			QCOMPARE(WorkspaceLayoutSnapshot::resolveWindowRect(entry, viewportSize, QSize(160, 100)), rect);
			QCOMPARE(
				WorkspaceLayoutSnapshot::viewportRectToGlobal(
					WorkspaceLayoutSnapshot::resolveWindowRect(entry, viewportSize, QSize(160, 100)),
					viewportOrigin),
				WorkspaceLayoutSnapshot::viewportRectToGlobal(rect, viewportOrigin));

			WorkspaceLayoutSnapshot snapshot;
			snapshot.activeWindowId = entry.id;
			snapshot.windows = {entry};

			QDomDocument doc;
			const QDomElement root = snapshot.toXml(doc, QStringLiteral("layout"));
			doc.appendChild(root);
			const WorkspaceLayoutSnapshot fromXml = WorkspaceLayoutSnapshot::fromXml(root);
			QCOMPARE(fromXml, snapshot);
			const WorkspaceLayoutSnapshot fromJson = WorkspaceLayoutSnapshot::fromJson(snapshot.toJson());
			QCOMPARE(fromJson, snapshot);

			const auto* xmlEntry = fromXml.findWindow(entry.id);
			const auto* jsonEntry = fromJson.findWindow(entry.id);
			QVERIFY(xmlEntry != nullptr);
			QVERIFY(jsonEntry != nullptr);
			QVERIFY(xmlEntry->hasDetachedGeometry());
			QVERIFY(jsonEntry->hasDetachedGeometry());
			QCOMPARE(WorkspaceLayoutSnapshot::resolveWindowRect(*xmlEntry, viewportSize, QSize(160, 100)), rect);
			QCOMPARE(WorkspaceLayoutSnapshot::resolveWindowRect(*jsonEntry, viewportSize, QSize(160, 100)), rect);

			// Detached offsets are screen-space relative to the workspace origin:
			// changing the viewport size must not reposition or resize the window.
			const QSize largerVp(2560, 1440);
			QCOMPARE(WorkspaceLayoutSnapshot::resolveWindowRect(entry, largerVp, QSize(160, 100)), rect);
		};

		// Left/above the workspace.
		verifyDetachedRoundTrip(QRect(-320, -180, 640, 420));
		// Second monitor to the right/below the workspace.
		verifyDetachedRoundTrip(QRect(2100, 140, 900, 640));
		// Oversized beyond viewport bounds.
		verifyDetachedRoundTrip(QRect(40, 30, 2560, 1520));

		// Attached windows retain viewport-clamped normalized behavior and clear
		// any stale detached pixel geometry.
		WorkspaceWindowEntry attached;
		attached.id = QStringLiteral("mixer");
		attached.detached = false;
		WorkspaceLayoutSnapshot::setRelativeGeometry(attached, QRect(-200, -100, 2400, 1600), viewportSize);
		QVERIFY(!attached.hasDetachedGeometry());
		QVERIFY(attached.relX >= 0.0 && attached.relX <= 1.0);
		QVERIFY(attached.relY >= 0.0 && attached.relY <= 1.0);
		QVERIFY(attached.relWidth >= 0.0 && attached.relWidth <= 1.0);
		QVERIFY(attached.relHeight >= 0.0 && attached.relHeight <= 1.0);
		const QRect attachedResolved =
			WorkspaceLayoutSnapshot::resolveWindowRect(attached, viewportSize, QSize(160, 100));
		QVERIFY(QRect(QPoint(0, 0), viewportSize).contains(attachedResolved));

		// Backward compatibility: legacy detached XML/JSON with only normalized fields.
		const QByteArray legacyXml = QByteArrayLiteral(
			"<layout schema=\"1\" active=\"pianoroll\">"
			"<window id=\"pianoroll\" visible=\"1\" maximized=\"0\" minimized=\"0\" detached=\"1\""
			" rx=\"0.8\" ry=\"0.7\" rw=\"0.5\" rh=\"0.4\" z=\"1\"/>"
			"</layout>");
		QDomDocument legacyDoc;
		QVERIFY(static_cast<bool>(legacyDoc.setContent(legacyXml)));
		const WorkspaceLayoutSnapshot legacy =
			WorkspaceLayoutSnapshot::fromXml(legacyDoc.documentElement());
		const auto* legacyEntry = legacy.findWindow(QStringLiteral("pianoroll"));
		QVERIFY(legacyEntry != nullptr);
		QVERIFY(legacyEntry->detached);
		QVERIFY(!legacyEntry->hasDetachedGeometry());
		QCOMPARE(WorkspaceLayoutSnapshot::resolveWindowRect(*legacyEntry, viewportSize, QSize(160, 100)),
			QRect(1024, 532, 640, 304));

		QJsonObject legacyJson;
		legacyJson.insert(QStringLiteral("schemaVersion"), 1);
		legacyJson.insert(QStringLiteral("activeWindowId"), QStringLiteral("pianoroll"));
		QJsonObject legacyWin;
		legacyWin.insert(QStringLiteral("id"), QStringLiteral("pianoroll"));
		legacyWin.insert(QStringLiteral("visible"), true);
		legacyWin.insert(QStringLiteral("detached"), true);
		legacyWin.insert(QStringLiteral("relX"), -0.25);
		legacyWin.insert(QStringLiteral("relY"), -0.2);
		legacyWin.insert(QStringLiteral("relWidth"), 1.4);
		legacyWin.insert(QStringLiteral("relHeight"), 1.3);
		legacyWin.insert(QStringLiteral("zOrder"), 1);
		QJsonArray legacyWindows;
		legacyWindows.append(legacyWin);
		legacyJson.insert(QStringLiteral("windows"), legacyWindows);
		const WorkspaceLayoutSnapshot legacyJsonSnap =
			WorkspaceLayoutSnapshot::fromJson(legacyJson);
		const auto* legacyJsonEntry = legacyJsonSnap.findWindow(QStringLiteral("pianoroll"));
		QVERIFY(legacyJsonEntry != nullptr);
		QVERIFY(!legacyJsonEntry->hasDetachedGeometry());
		QCOMPARE(WorkspaceLayoutSnapshot::resolveWindowRect(*legacyJsonEntry, viewportSize, QSize(160, 100)),
			QRect(-320, -152, 1792, 988));
	}

	void testTilerMixerCapAndUltrawideSideCap()
	{
		auto spec = [](const char* id, WorkspaceWindowRole role, QSize minSize) {
			WorkspaceTiler::TileWindowSpec s;
			s.id = QLatin1String(id);
			s.role = role;
			s.minSize = minSize;
			s.frameOverhead = QSize(6, 28);
			return s;
		};

		const QSize vp(1920, 1080);

		// SongEditor + Mixer: Mixer height <= 35% of viewport; SongEditor is larger and wide.
		{
			const auto res = WorkspaceTiler::computeLayout(vp, {
				spec("songeditor", WorkspaceWindowRole::SongEditor, QSize(360, 180)),
				spec("mixer", WorkspaceWindowRole::Mixer, QSize(340, 180)),
			});
			QVERIFY(res.feasible);
			const auto* song = res.findPlacement(QStringLiteral("songeditor"));
			const auto* mixer = res.findPlacement(QStringLiteral("mixer"));
			QVERIFY(song != nullptr);
			QVERIFY(mixer != nullptr);
			QVERIFY2(mixer->geometry.height() <= vp.height() * 0.35,
				qPrintable(QStringLiteral("Mixer height %1 exceeds 35% of %2").arg(mixer->geometry.height()).arg(vp.height())));
			QVERIFY(rectArea(song->geometry) > rectArea(mixer->geometry));
			QVERIFY(static_cast<double>(song->geometry.width()) / song->geometry.height() >= 1.8);
		}

		// SongEditor + PianoRoll + Mixer: Mixer height <= 30% of viewport; wide editors stacked full width.
		{
			const auto res = WorkspaceTiler::computeLayout(vp, {
				spec("songeditor", WorkspaceWindowRole::SongEditor, QSize(360, 180)),
				spec("pianoroll", WorkspaceWindowRole::PianoRoll, QSize(360, 200)),
				spec("mixer", WorkspaceWindowRole::Mixer, QSize(340, 180)),
			});
			QVERIFY(res.feasible);
			const auto* song = res.findPlacement(QStringLiteral("songeditor"));
			const auto* piano = res.findPlacement(QStringLiteral("pianoroll"));
			const auto* mixer = res.findPlacement(QStringLiteral("mixer"));
			QVERIFY(song != nullptr);
			QVERIFY(piano != nullptr);
			QVERIFY(mixer != nullptr);
			QVERIFY2(mixer->geometry.height() <= vp.height() * 0.30,
				qPrintable(QStringLiteral("Mixer height %1 exceeds 30% of %2").arg(mixer->geometry.height()).arg(vp.height())));
			QCOMPARE(song->geometry.width(), vp.width());
			QCOMPARE(piano->geometry.width(), vp.width());
			QVERIFY(rectArea(song->geometry) > rectArea(mixer->geometry));
			QVERIFY(rectArea(piano->geometry) > rectArea(mixer->geometry));
		}

		// Ultrawide viewport caps side panel width at 460 px so wide editors get the extra space.
		{
			const QSize ultrawide(3440, 1440);
			const auto res = WorkspaceTiler::computeLayout(ultrawide, {
				spec("songeditor", WorkspaceWindowRole::SongEditor, QSize(360, 180)),
				spec("controllerrack", WorkspaceWindowRole::ControllerRack, QSize(220, 140)),
				spec("projectnotes", WorkspaceWindowRole::ProjectNotes, QSize(220, 140)),
			});
			QVERIFY(res.feasible);
			QVERIFY(!hasAnyOverlap(res.placements));
			const auto* song = res.findPlacement(QStringLiteral("songeditor"));
			const auto* ctrl = res.findPlacement(QStringLiteral("controllerrack"));
			const auto* notes = res.findPlacement(QStringLiteral("projectnotes"));
			QVERIFY(song != nullptr);
			QVERIFY(ctrl != nullptr);
			QVERIFY(notes != nullptr);
			QVERIFY2(ctrl->geometry.width() <= 460,
				qPrintable(QStringLiteral("Side panel width %1 exceeded 460px cap").arg(ctrl->geometry.width())));
			QVERIFY(notes->geometry.width() <= 460);
			QCOMPARE(song->geometry.width(), ultrawide.width() - ctrl->geometry.width());
		}

		// Consistent wideRegion side-by-side split decision: when mainRegion.height() * 2.6 > width,
		// reserving the mixer strip brings wideRegion.height() * 2.6 <= width so side-by-side must be
		// used consistently for both feasibility/height reservation and final placement.
		{
			const QSize borderlineVp(1500, 620);
			const auto res = WorkspaceTiler::computeLayout(borderlineVp, {
				spec("songeditor", WorkspaceWindowRole::SongEditor, QSize(360, 240)),
				spec("pianoroll", WorkspaceWindowRole::PianoRoll, QSize(360, 240)),
				spec("mixer", WorkspaceWindowRole::Mixer, QSize(340, 180)),
			});
			QVERIFY(res.feasible);
			QVERIFY(!hasAnyOverlap(res.placements));
			const auto* song = res.findPlacement(QStringLiteral("songeditor"));
			const auto* piano = res.findPlacement(QStringLiteral("pianoroll"));
			const auto* mixer = res.findPlacement(QStringLiteral("mixer"));
			QVERIFY(song != nullptr);
			QVERIFY(piano != nullptr);
			QVERIFY(mixer != nullptr);
			QCOMPARE(song->geometry.y(), piano->geometry.y());
			QCOMPARE(song->geometry.height(), piano->geometry.height());
			QCOMPARE(song->geometry.width() + piano->geometry.width(), borderlineVp.width());
		}
	}

	void testSnapResizeRect()
	{
		const QSize vp(1200, 800);
		const QVector<QRect> siblings = {
			QRect(500, 100, 300, 400),
		};
		const QSize minSize(200, 150);
		const QSize maxSize(1200, 800);

		// Snap right edge flush to sibling's left edge (500).
		{
			WorkspaceTiler::ResizeSnapOptions opts;
			opts.snapThresholdPx = 12;
			opts.snapRight = true;
			const QRect snapped = WorkspaceTiler::snapResizeRect(
				QRect(100, 100, 392, 300), vp, siblings, minSize, maxSize, opts);
			QCOMPARE(snapped.x(), 100);
			QCOMPARE(snapped.x() + snapped.width(), 500);
			QCOMPARE(snapped.y(), 100);
			QCOMPARE(snapped.height(), 300);
		}

		// Snap left edge flush to sibling's right edge (800).
		{
			WorkspaceTiler::ResizeSnapOptions opts;
			opts.snapThresholdPx = 12;
			opts.snapLeft = true;
			const QRect snapped = WorkspaceTiler::snapResizeRect(
				QRect(808, 120, 300, 260), vp, siblings, minSize, maxSize, opts);
			QCOMPARE(snapped.x(), 800);
			QCOMPARE(snapped.x() + snapped.width(), 1108);
		}

		// Snap to parent viewport boundaries (0, width, height).
		{
			WorkspaceTiler::ResizeSnapOptions opts;
			opts.snapThresholdPx = 12;
			opts.snapLeft = true;
			opts.snapTop = true;
			const QRect tl = WorkspaceTiler::snapResizeRect(
				QRect(7, 9, 300, 250), vp, {}, minSize, maxSize, opts);
			QCOMPARE(tl.x(), 0);
			QCOMPARE(tl.y(), 0);
			QCOMPARE(tl.x() + tl.width(), 307);
			QCOMPARE(tl.y() + tl.height(), 259);

			opts.snapLeft = false;
			opts.snapTop = false;
			opts.snapRight = true;
			opts.snapBottom = true;
			const QRect br = WorkspaceTiler::snapResizeRect(
				QRect(800, 500, 393, 291), vp, {}, minSize, maxSize, opts);
			QCOMPARE(br.x() + br.width(), 1200);
			QCOMPARE(br.y() + br.height(), 800);
		}

		// Corner snap to sibling edges (both X and Y).
		{
			WorkspaceTiler::ResizeSnapOptions opts;
			opts.snapThresholdPx = 12;
			opts.snapRight = true;
			opts.snapBottom = true;
			const QRect corner = WorkspaceTiler::snapResizeRect(
				QRect(100, 100, 394, 393), vp, siblings, minSize, maxSize, opts);
			QCOMPARE(corner.x() + corner.width(), 500);
			QCOMPARE(corner.y() + corner.height(), 500);
		}

		// Respect snapThresholdPx (outside threshold => unchanged).
		{
			WorkspaceTiler::ResizeSnapOptions opts;
			opts.snapThresholdPx = 12;
			opts.snapRight = true;
			const QRect proposed(100, 100, 380, 300); // right = 480, distance to 500 = 20 > 12
			const QRect snapped = WorkspaceTiler::snapResizeRect(
				proposed, vp, siblings, minSize, maxSize, opts);
			QCOMPARE(snapped, proposed);
		}

		// Never violate minSize (candidate snap would shrink width below 200).
		{
			WorkspaceTiler::ResizeSnapOptions opts;
			opts.snapThresholdPx = 12;
			opts.snapRight = true;
			const QRect proposed(310, 100, 200, 300); // right = 510, sibling left = 500 -> would yield width 190 < 200
			const QRect snapped = WorkspaceTiler::snapResizeRect(
				proposed, vp, siblings, minSize, maxSize, opts);
			QCOMPARE(snapped, proposed);
		}
	}
};

QTEST_MAIN(WorkspaceLayoutTest)
#include "WorkspaceLayoutTest.moc"
