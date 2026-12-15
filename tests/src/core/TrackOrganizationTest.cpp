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
#include <QtTest>

#include "Engine.h"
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

	void nestedFoldersCollapseAndCyclePrevention()
	{
		DummyContainer tc;
		auto* kick = new DummyTrack(&tc, QStringLiteral("Kick"));
		auto* hat = new DummyTrack(&tc, QStringLiteral("Hat"));
		auto* bass = new DummyTrack(&tc, QStringLiteral("Bass"));

		const QString drumsId = tc.createFolder(QStringLiteral("Drums"));
		const QString percId = tc.createFolder(QStringLiteral("Tops"), drumsId);
		QVERIFY(!drumsId.isEmpty());
		QVERIFY(!percId.isEmpty());

		// Cycle prevention: parent cannot be moved under its own descendant.
		QVERIFY(!tc.setFolderParent(drumsId, percId));
		QVERIFY(!tc.setFolderParent(drumsId, drumsId));

		kick->setFolderId(drumsId);
		hat->setFolderId(percId);

		QCOMPARE(tc.folderDepth(kick), 1);
		QCOMPARE(tc.folderDepth(hat), 2);
		QCOMPARE(tc.folderDepth(bass), 0);
		QVERIFY(tc.isTrackInFolder(hat, drumsId));
		QVERIFY(tc.isTrackInFolder(hat, percId));
		QVERIFY(!tc.isTrackInFolder(bass, drumsId));

		// Collapsing parent folder hides nested child tracks too.
		QVERIFY(!tc.isTrackHiddenByCollapsedFolder(kick));
		QVERIFY(!tc.isTrackHiddenByCollapsedFolder(hat));
		QVERIFY(tc.setFolderCollapsed(drumsId, true));
		QVERIFY(tc.isTrackHiddenByCollapsedFolder(kick));
		QVERIFY(tc.isTrackHiddenByCollapsedFolder(hat));
		QVERIFY(!tc.isTrackHiddenByCollapsedFolder(bass));

		// Removing a parent folder reparents children cleanly without losing tracks.
		QVERIFY(tc.removeFolder(drumsId));
		QCOMPARE(kick->folderId(), QString());
		QCOMPARE(tc.findFolder(percId)->parentFolderId, QString());
	}

	void folderAndGroupMuteSoloPrecedenceAndMuteGroups()
	{
		DummyContainer tc;
		auto* openHat = new DummyTrack(&tc, QStringLiteral("Open Hat"));
		auto* closedHat = new DummyTrack(&tc, QStringLiteral("Closed Hat"));
		auto* lead = new DummyTrack(&tc, QStringLiteral("Lead"));

		const QString drumsFolder = tc.createFolder(QStringLiteral("Drums"));
		openHat->setFolderId(drumsFolder);
		closedHat->setFolderId(drumsFolder);

		const QString synthGroup = tc.createTrackGroup(QStringLiteral("Synths"));
		lead->setGroupId(synthGroup);

		// Folder mute affects member tracks without altering track's own mute switch.
		tc.setFolderMuted(drumsFolder, true);
		QVERIFY(!openHat->isMuted());
		QVERIFY(openHat->isEffectivelyMuted());
		QVERIFY(closedHat->isEffectivelyMuted());
		QVERIFY(!lead->isEffectivelyMuted());
		tc.setFolderMuted(drumsFolder, false);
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

	void xmlPersistenceRoundTrip()
	{
		DummyContainer src;
		const QString fid = src.createFolder(QStringLiteral("Strings"), {}, QStringLiteral("f-strings"));
		const QString gid = src.createTrackGroup(QStringLiteral("Orchestra"), QStringLiteral("g-orch"));
		src.setFolderCollapsed(fid, true);
		src.setFolderMuted(fid, true);
		src.setTrackGroupSolo(gid, true);

		QDomDocument doc;
		QDomElement root = doc.createElement(QStringLiteral("trackcontainer"));
		doc.appendChild(root);
		src.saveSettings(doc, root);

		DummyContainer dst;
		dst.loadSettings(root);

		const auto* f = dst.findFolder(QStringLiteral("f-strings"));
		QVERIFY(f != nullptr);
		QCOMPARE(f->name, QStringLiteral("Strings"));
		QVERIFY(f->collapsed);
		QVERIFY(f->muted);

		const auto* g = dst.findTrackGroup(QStringLiteral("g-orch"));
		QVERIFY(g != nullptr);
		QCOMPARE(g->name, QStringLiteral("Orchestra"));
		QVERIFY(g->solo);
	}
};

QTEST_GUILESS_MAIN(TrackOrganizationTest)
#include "TrackOrganizationTest.moc"
