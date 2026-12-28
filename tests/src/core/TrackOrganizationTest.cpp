/*
 * TrackOrganizationTest.cpp - Unit tests for track folders, groups & mute groups (#13)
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

#include <QDomDocument>
#include <QTextStream>
#include <QtTest>

#include "DataFile.h"
#include "Engine.h"
#include "ProjectJournal.h"
#include "Track.h"
#include "TrackContainer.h"

using namespace mxm;

namespace
{

class DummyTrack : public Track
{
public:
	explicit DummyTrack(TrackContainer* tc, const QString& name)
		: Track(Track::Type::Event, tc)
	{
		setName(name);
	}

	bool play(const TimePos&, const f_cnt_t, const f_cnt_t, int) override { return false; }
	gui::TrackView* createView(gui::TrackContainerView*) override { return nullptr; }
	Clip* createClip(const TimePos&) override { return nullptr; }
	void saveTrackSpecificSettings(QDomDocument&, QDomElement&, bool) override {}
	void loadTrackSpecificSettings(const QDomElement&) override {}
	QString nodeName() const override { return QStringLiteral("dummytrack"); }

	void chokeForMuteGroup() override { ++chokeCount; }
	int chokeCount = 0;
};

class DummyContainer : public TrackContainer
{
public:
	QString nodeName() const override { return QStringLiteral("song"); }
};

} // namespace

class TrackOrganizationTest : public QObject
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

	void nestedGroupsCollapseAndCyclePrevention()
	{
		DummyContainer tc;
		auto* kick = new DummyTrack(&tc, QStringLiteral("Kick"));
		auto* hat = new DummyTrack(&tc, QStringLiteral("Hat"));
		auto* bass = new DummyTrack(&tc, QStringLiteral("Bass"));

		const QString drumsId = tc.createTrackGroup(QStringLiteral("Drums"));
		const QString percId = tc.createTrackGroup(QStringLiteral("Tops"), drumsId);
		QVERIFY(!drumsId.isEmpty());
		QVERIFY(!percId.isEmpty());
		QCOMPARE(tc.groupDepthById(drumsId), 0);
		QCOMPARE(tc.groupDepthById(percId), 1);

		// Cycle prevention: parent cannot be moved under its own descendant.
		QVERIFY(!tc.setTrackGroupParent(drumsId, percId));
		QVERIFY(!tc.setTrackGroupParent(drumsId, drumsId));

		kick->setGroupId(drumsId);
		hat->setGroupId(percId);

		QCOMPARE(tc.groupDepth(kick), 1);
		QCOMPARE(tc.groupDepth(hat), 2);
		QCOMPARE(tc.groupDepth(bass), 0);
		QVERIFY(tc.isTrackInGroup(hat, drumsId));
		QVERIFY(tc.isTrackInGroup(hat, percId));
		QVERIFY(!tc.isTrackInGroup(bass, drumsId));

		// Collapsing parent group hides nested child tracks too.
		QVERIFY(!tc.isTrackHiddenByCollapsedGroup(kick));
		QVERIFY(!tc.isTrackHiddenByCollapsedGroup(hat));
		QVERIFY(tc.setTrackGroupCollapsed(drumsId, true));
		QVERIFY(tc.isTrackHiddenByCollapsedGroup(kick));
		QVERIFY(tc.isTrackHiddenByCollapsedGroup(hat));
		QVERIFY(!tc.isTrackHiddenByCollapsedGroup(bass));

		// Removing a parent group reparents children cleanly without losing tracks.
		QVERIFY(tc.removeTrackGroup(drumsId));
		QCOMPARE(kick->groupId(), QString());
		QCOMPARE(tc.findTrackGroup(percId)->parentGroupId, QString());
	}

	void groupMuteSoloPrecedenceAndMuteGroups()
	{
		DummyContainer tc;
		auto* openHat = new DummyTrack(&tc, QStringLiteral("Open Hat"));
		auto* closedHat = new DummyTrack(&tc, QStringLiteral("Closed Hat"));
		auto* lead = new DummyTrack(&tc, QStringLiteral("Lead"));

		const QString drumsGroup = tc.createTrackGroup(QStringLiteral("Drums"));
		const QString hatsGroup = tc.createTrackGroup(QStringLiteral("Hats"), drumsGroup);
		openHat->setGroupId(hatsGroup);
		closedHat->setGroupId(hatsGroup);

		const QString synthGroup = tc.createTrackGroup(QStringLiteral("Synths"));
		lead->setGroupId(synthGroup);

		// Ancestor group mute affects member tracks without altering track's own mute switch.
		tc.setTrackGroupMuted(drumsGroup, true);
		QVERIFY(!openHat->isMuted());
		QVERIFY(openHat->isEffectivelyMuted());
		QVERIFY(closedHat->isEffectivelyMuted());
		QVERIFY(!lead->isEffectivelyMuted());
		tc.setTrackGroupMuted(drumsGroup, false);
		QVERIFY(!openHat->isEffectivelyMuted());

		// Group solo mutes non-group tracks while keeping group members audible.
		tc.setTrackGroupSolo(synthGroup, true);
		QVERIFY(openHat->isEffectivelyMuted());
		QVERIFY(closedHat->isEffectivelyMuted());
		QVERIFY(!lead->isEffectivelyMuted());
		tc.setTrackGroupSolo(synthGroup, false);
		QVERIFY(!openHat->isEffectivelyMuted());

		// Mute groups (choke groups) silence sibling tracks without choking self or unrelated tracks.
		openHat->setMuteGroup(1);
		closedHat->setMuteGroup(1);
		lead->setMuteGroup(2);

		tc.triggerMuteGroup(closedHat);
		QCOMPARE(openHat->chokeCount, 1);
		QCOMPARE(closedHat->chokeCount, 0);
		QCOMPARE(lead->chokeCount, 0);

		tc.setMuteGroupMuted(1, true);
		QVERIFY(openHat->isMuted());
		QVERIFY(closedHat->isMuted());
		QVERIFY(!lead->isMuted());
	}

	void xmlPersistenceRoundTripAndLegacyFolderMigration()
	{
		DummyContainer src;
		const QString parentId = src.createTrackGroup(QStringLiteral("Strings"), {}, QStringLiteral("g-strings"));
		const QString childId = src.createTrackGroup(QStringLiteral("Violins"), parentId, QStringLiteral("g-violins"));
		src.setTrackGroupCollapsed(parentId, true);
		src.setTrackGroupMuted(parentId, true);
		src.setTrackGroupSolo(childId, true);

		QDomDocument doc;
		QDomElement root = doc.createElement(QStringLiteral("trackcontainer"));
		doc.appendChild(root);
		src.saveSettings(doc, root);

		// Verify save emits ONLY <groups>, never legacy <folders>, and never marks
		// <groups> with metadata="1" (which DataFile::cleanMetaNodes strips).
		QVERIFY(root.firstChildElement(QStringLiteral("folders")).isNull());
		const QDomElement groupsEl = root.firstChildElement(QStringLiteral("groups"));
		QVERIFY(!groupsEl.isNull());
		QVERIFY(!groupsEl.hasAttribute(QStringLiteral("metadata")));

		DummyContainer dst;
		dst.loadSettings(root);

		const auto* g = dst.findTrackGroup(QStringLiteral("g-strings"));
		QVERIFY(g != nullptr);
		QCOMPARE(g->name, QStringLiteral("Strings"));
		QVERIFY(g->collapsed);
		QVERIFY(g->muted);

		const auto* sub = dst.findTrackGroup(QStringLiteral("g-violins"));
		QVERIFY(sub != nullptr);
		QCOMPARE(sub->parentGroupId, QStringLiteral("g-strings"));
		QVERIFY(sub->solo);

		// Legacy <folders> XML migrates seamlessly into TrackGroups.
		QDomDocument legacyDoc;
		const QString legacyXml = QStringLiteral(
			"<trackcontainer type=\"song\">"
			"  <folders metadata=\"1\">"
			"    <folder id=\"f-drums\" name=\"Drums\" collapsed=\"1\" muted=\"1\" solo=\"0\"/>"
			"    <folder id=\"f-tops\" name=\"Tops\" parent=\"f-drums\" collapsed=\"0\" muted=\"0\" solo=\"1\"/>"
			"  </folders>"
			"</trackcontainer>");
		QVERIFY(legacyDoc.setContent(legacyXml));

		DummyContainer migrated;
		migrated.loadSettings(legacyDoc.documentElement());
		const auto* md = migrated.findTrackGroup(QStringLiteral("f-drums"));
		const auto* mt = migrated.findTrackGroup(QStringLiteral("f-tops"));
		QVERIFY(md != nullptr);
		QVERIFY(mt != nullptr);
		QCOMPARE(md->name, QStringLiteral("Drums"));
		QVERIFY(md->collapsed);
		QVERIFY(md->muted);
		QCOMPARE(mt->parentGroupId, QStringLiteral("f-drums"));
		QVERIFY(mt->solo);

		// Legacy track/@folderId attribute maps cleanly to Track::groupId().
		DummyTrack legacyTrack(&migrated, QStringLiteral("Legacy Kick"));
		QDomDocument trackDoc;
		QVERIFY(trackDoc.setContent(QStringLiteral("<track type=\"4\" name=\"Legacy Kick\" folderId=\"f-drums\"/>")));
		legacyTrack.loadSettings(trackDoc.documentElement());
		QCOMPARE(legacyTrack.groupId(), QStringLiteral("f-drums"));
	}

	void groupsSurviveDataFileCleanMetaNodesAndDropDanglingIds()
	{
		DataFile dataFile(DataFile::Type::SongProject);
		QDomElement tcEl = dataFile.createElement(QStringLiteral("trackcontainer"));
		tcEl.setAttribute(QStringLiteral("type"), QStringLiteral("song"));
		dataFile.content().appendChild(tcEl);

		DummyContainer src;
		const QString rootGroup = src.createTrackGroup(QStringLiteral("Drums"));
		const QString subGroup = src.createTrackGroup(QStringLiteral("Hats"), rootGroup);
		src.saveSettings(dataFile, tcEl);

		// Simulate DataFile::write() which invokes cleanMetaNodes().
		QString written;
		QTextStream stream(&written);
		dataFile.write(stream);

		QDomDocument parsed;
		QVERIFY(static_cast<bool>(parsed.setContent(written)));
		const QDomElement parsedTc = parsed.documentElement()
			.firstChildElement(QStringLiteral("song"))
			.firstChildElement(QStringLiteral("trackcontainer"));
		QVERIFY(!parsedTc.isNull());
		QVERIFY(!parsedTc.firstChildElement(QStringLiteral("groups")).isNull());

		DummyContainer reloaded;
		reloaded.loadSettings(parsedTc);
		QVERIFY(reloaded.findTrackGroup(rootGroup) != nullptr);
		QVERIFY(reloaded.findTrackGroup(subGroup) != nullptr);
		QCOMPARE(reloaded.findTrackGroup(subGroup)->parentGroupId, rootGroup);

		// Dangling groupId referencing nonexistent group must be cleared on load.
		DummyTrack orphanTrack(&reloaded, QStringLiteral("Orphan"));
		QDomDocument orphanDoc;
		QVERIFY(static_cast<bool>(orphanDoc.setContent(
			QStringLiteral("<track type=\"4\" name=\"Orphan\" groupId=\"group-99\"/>"))));
		orphanTrack.loadSettings(orphanDoc.documentElement());
		QVERIFY(orphanTrack.groupId().isEmpty());

		// In-memory collision guard: createTrackGroup() must skip IDs held by tracks.
		DummyContainer collisionTc;
		DummyTrack held(&collisionTc, QStringLiteral("Held"));
		held.setGroupId(QStringLiteral("group-1"));
		const QString freshId = collisionTc.createTrackGroup(QStringLiteral("Fresh"));
		QVERIFY(freshId != QStringLiteral("group-1"));
		QVERIFY(!collisionTc.isTrackInGroup(&held, freshId));
	}

	void collapseToggleDoesNotCreateUndoCheckpoint()
	{
		DummyContainer tc;
		const QString gid = tc.createTrackGroup(QStringLiteral("Synth"));
		QVERIFY(!gid.isEmpty());

		ProjectJournal* journal = Engine::projectJournal();
		QVERIFY(journal != nullptr);
		journal->clearJournal();
		QVERIFY(!journal->canUndo());

		QVERIFY(tc.setTrackGroupCollapsed(gid, true));
		QVERIFY(tc.findTrackGroup(gid)->collapsed);
		QVERIFY(!journal->canUndo());

		QVERIFY(tc.setTrackGroupCollapsed(gid, false));
		QVERIFY(!tc.findTrackGroup(gid)->collapsed);
		QVERIFY(!journal->canUndo());
	}

	void groupMuteSoloUndoRedoUsesLightweightSnapshot()
	{
		DummyContainer tc;
		DummyTrack t1(&tc, QStringLiteral("Kick"));
		const QString gid = tc.createTrackGroup(QStringLiteral("Drums"));
		t1.setGroupId(gid);

		ProjectJournal* journal = Engine::projectJournal();
		QVERIFY(journal != nullptr);
		journal->clearJournal();

		QVERIFY(tc.setTrackGroupMuted(gid, true));
		QVERIFY(tc.findTrackGroup(gid)->muted);
		QVERIFY(tc.isTrackEffectivelyMuted(&t1));
		QVERIFY(journal->canUndo());

		journal->undo();
		QVERIFY(tc.findTrackGroup(gid) != nullptr);
		QVERIFY(!tc.findTrackGroup(gid)->muted);
		QVERIFY(!tc.isTrackEffectivelyMuted(&t1));
		QCOMPARE(t1.groupId(), gid);

		journal->redo();
		QVERIFY(tc.findTrackGroup(gid) != nullptr);
		QVERIFY(tc.findTrackGroup(gid)->muted);
		QVERIFY(tc.isTrackEffectivelyMuted(&t1));
		QCOMPARE(t1.groupId(), gid);
	}

	void removeTrackGroupEmitsOnceAndClearsMemberTracks()
	{
		DummyContainer tc;
		DummyTrack t1(&tc, QStringLiteral("Kick"));
		DummyTrack t2(&tc, QStringLiteral("Snare"));
		DummyTrack t3(&tc, QStringLiteral("Hat"));
		DummyTrack outside(&tc, QStringLiteral("Bass"));

		const QString gid = tc.createTrackGroup(QStringLiteral("Drums"));
		t1.setGroupId(gid);
		t2.setGroupId(gid);
		t3.setGroupId(gid);

		QSignalSpy orgSpy(&tc, &TrackContainer::organizationChanged);
		QVERIFY(orgSpy.isValid());

		QVERIFY(tc.removeTrackGroup(gid));
		QCOMPARE(orgSpy.count(), 1);
		QVERIFY(t1.groupId().isEmpty());
		QVERIFY(t2.groupId().isEmpty());
		QVERIFY(t3.groupId().isEmpty());
		QVERIFY(outside.groupId().isEmpty());
		QVERIFY(tc.findTrackGroup(gid) == nullptr);
	}
};

QTEST_GUILESS_MAIN(TrackOrganizationTest)
#include "TrackOrganizationTest.moc"
