/*
 * TrackContainer.cpp - implementation of base class for all trackcontainers
 *                      like Song-Editor, Pattern Editor...
 *
 * Copyright (c) 2004-2014 Tobias Doerffel <tobydox/at/users.sourceforge.net>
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
#include <QHash>
#include <QProgressDialog>
#include <QDomElement>
#include <QWriteLocker>

#include <algorithm>
#include <utility>

#include "AudioEngine.h"
#include "AutomationClip.h"
#include "embed.h"
#include "Engine.h"
#include "TrackContainer.h"
#include "PatternClip.h"
#include "PatternStore.h"
#include "PatternTrack.h"
#include "Song.h"

#include "GuiApplication.h"
#include "MainWindow.h"
#include "TextFloat.h"

namespace mxm
{

namespace
{

AudioEngine::RequestChangesGuard audioChangesGuard()
{
	if (auto* audioEngine = Engine::audioEngine())
	{
		return audioEngine->requestChangesGuard();
	}
	return AudioEngine::RequestChangesGuard{};
}

}


TrackContainer::TrackContainer() :
	Model( nullptr ),
	JournallingObject(),
	m_tracksMutex(),
	m_tracks()
{
}




TrackContainer::~TrackContainer()
{
	clearAllTracks();
}




void TrackContainer::saveSettings( QDomDocument & _doc, QDomElement & _this )
{
	_this.setTagName( classNodeName() );
	_this.setAttribute( "type", nodeName() );

	// Persist organizational folders and track groups (independent of audio buses).
	if (!m_folders.empty())
	{
		QDomElement foldersEl = _doc.createElement("folders");
		foldersEl.setAttribute("metadata", 1);
		for (const auto& folder : m_folders)
		{
			QDomElement el = _doc.createElement("folder");
			el.setAttribute("id", folder.id);
			el.setAttribute("name", folder.name);
			if (!folder.parentFolderId.isEmpty())
			{
				el.setAttribute("parent", folder.parentFolderId);
			}
			el.setAttribute("collapsed", folder.collapsed ? 1 : 0);
			el.setAttribute("muted", folder.muted ? 1 : 0);
			el.setAttribute("solo", folder.solo ? 1 : 0);
			if (folder.color.has_value())
			{
				el.setAttribute("color", folder.color->name());
			}
			foldersEl.appendChild(el);
		}
		_this.appendChild(foldersEl);
	}

	if (!m_trackGroups.empty())
	{
		QDomElement groupsEl = _doc.createElement("groups");
		groupsEl.setAttribute("metadata", 1);
		for (const auto& group : m_trackGroups)
		{
			QDomElement el = _doc.createElement("group");
			el.setAttribute("id", group.id);
			el.setAttribute("name", group.name);
			el.setAttribute("muted", group.muted ? 1 : 0);
			el.setAttribute("solo", group.solo ? 1 : 0);
			if (group.color.has_value())
			{
				el.setAttribute("color", group.color->name());
			}
			groupsEl.appendChild(el);
		}
		_this.appendChild(groupsEl);
	}

	// save settings of each track
	m_tracksMutex.lockForRead();
	for (const auto& track : m_tracks)
	{
		track->saveState(_doc, _this);
	}
	m_tracksMutex.unlock();
}




void TrackContainer::loadSettings( const QDomElement & _this )
{
	const auto guard = audioChangesGuard();
	const bool journalRestore = _this.parentNode().nodeName() == "journaldata";
	// Journal restoration of organization metadata keeps existing Track objects
	// alive (and their views valid); their membership is restored from the
	// saved track nodes below.
	m_folders.clear();
	m_trackGroups.clear();

	// First restore organizational metadata (<folders>, <groups>) so tracks
	// referencing folderId/groupId resolve immediately on creation.
	for (QDomNode metaNode = _this.firstChild(); !metaNode.isNull(); metaNode = metaNode.nextSibling())
	{
		if (!metaNode.isElement()) { continue; }
		const QDomElement metaEl = metaNode.toElement();
		if (metaEl.tagName() == QStringLiteral("folders"))
		{
			for (QDomNode fn = metaEl.firstChild(); !fn.isNull(); fn = fn.nextSibling())
			{
				if (!fn.isElement()) { continue; }
				const QDomElement fe = fn.toElement();
				if (fe.tagName() != QStringLiteral("folder")) { continue; }
				TrackFolder folder;
				folder.id = fe.attribute("id");
				if (folder.id.isEmpty()) { folder.id = allocateUniqueFolderId(); }
				folder.name = fe.attribute("name", tr("Folder"));
				folder.parentFolderId = fe.attribute("parent");
				folder.collapsed = fe.attribute("collapsed", "0").toInt() != 0;
				folder.muted = fe.attribute("muted", "0").toInt() != 0;
				folder.solo = fe.attribute("solo", "0").toInt() != 0;
				if (fe.hasAttribute("color")) { folder.color = QColor(fe.attribute("color")); }
				m_folders.push_back(std::move(folder));
			}
		}
		else if (metaEl.tagName() == QStringLiteral("groups"))
		{
			for (QDomNode gn = metaEl.firstChild(); !gn.isNull(); gn = gn.nextSibling())
			{
				if (!gn.isElement()) { continue; }
				const QDomElement ge = gn.toElement();
				if (ge.tagName() != QStringLiteral("group")) { continue; }
				TrackGroup group;
				group.id = ge.attribute("id");
				if (group.id.isEmpty()) { group.id = allocateUniqueGroupId(); }
				group.name = ge.attribute("name", tr("Group"));
				group.muted = ge.attribute("muted", "0").toInt() != 0;
				group.solo = ge.attribute("solo", "0").toInt() != 0;
				if (ge.hasAttribute("color")) { group.color = QColor(ge.attribute("color")); }
				m_trackGroups.push_back(std::move(group));
			}
		}
	}

	static QProgressDialog * pd = nullptr;
	bool was_null = ( pd == nullptr );
	if (!journalRestore && gui::getGUI() != nullptr)
	{
		if( pd == nullptr )
		{
			pd = new QProgressDialog( tr( "Loading project..." ),
						tr( "Cancel" ), 0,
						Engine::getSong()->getLoadingTrackCount(),
						gui::getGUI()->mainWindow());
			pd->setWindowModality( Qt::ApplicationModal );
			pd->setWindowTitle( tr( "Please wait..." ) );
			pd->show();
		}
	}

	QDomNode node = _this.firstChild();
	std::size_t restoredTrackIndex = 0;
	while( !node.isNull() )
	{
		if( pd != nullptr )
		{
			pd->setValue( pd->value() + 1 );
			QCoreApplication::instance()->processEvents(
						QEventLoop::AllEvents, 100 );
			if( pd->wasCanceled() )
			{
				if (gui::getGUI() != nullptr)
				{
					gui::TextFloat::displayMessage( tr( "Loading cancelled" ),
					tr( "Project loading was cancelled." ),
					embed::getIconPixmap( "project_file", 24, 24 ),
					2000 );
				}
				Engine::getSong()->loadingCancelled();
				break;
			}
		}

		if( node.isElement() &&
			!node.toElement().attribute( "metadata" ).toInt() )
		{
			if( journalRestore )
			{
				if( restoredTrackIndex < m_tracks.size() && m_tracks[restoredTrackIndex] )
				{
					m_tracks[restoredTrackIndex]->loadOrganizationSettings( node.toElement() );
				}
				++restoredTrackIndex;
			}
			else
			{
				QString trackName = node.toElement().hasAttribute( "name" ) ?
							node.toElement().attribute( "name" ) :
							node.firstChild().toElement().attribute( "name" );
				if( pd != nullptr )
				{
					pd->setLabelText( tr("Loading Track %1 (%2/Total %3)").arg( trackName ).
							  arg( pd->value() + 1 ).arg( Engine::getSong()->getLoadingTrackCount() ) );
				}
				Track::create( node.toElement(), this );
			}
		}
		node = node.nextSibling();
	}

	if( pd != nullptr )
	{
		if( was_null )
		{
			delete pd;
			pd = nullptr;
		}
	}

	// Restored folders/groups and collapsed states must reach the views even
	// though metadata and tracks were loaded directly from XML.
	emit organizationChanged();
}




int TrackContainer::countTracks( Track::Type _tt ) const
{
	int cnt = 0;
	m_tracksMutex.lockForRead();
	for (const auto& track : m_tracks)
	{
		if (track->type() == _tt || _tt == Track::Type::Count)
		{
			++cnt;
		}
	}
	m_tracksMutex.unlock();
	return( cnt );
}




void TrackContainer::addTrack( Track * _track )
{
	if( _track->type() != Track::Type::HiddenAutomation )
	{
		_track->lock();
		m_tracksMutex.lockForWrite();
		m_tracks.push_back( _track );
		m_tracksMutex.unlock();
		_track->unlock();
		emit trackAdded( _track );
	}
}




void TrackContainer::removeTrack( Track * _track )
{
	// need a read locker to ensure that m_tracks doesn't change after reading index.
	//   After checking that index != -1, we need to upgrade the lock to a write locker before changing m_tracks.
	//   But since Qt offers no function to promote a read lock to a write lock, we must start with the write locker.
	QWriteLocker lockTracksAccess(&m_tracksMutex);
	auto it = std::find(m_tracks.begin(), m_tracks.end(), _track);
	if (it != m_tracks.end())
	{
		// If the track is solo, all other tracks are muted. Change this before removing the solo track:
		if (_track->isSolo()) {
			_track->setSolo(false);
		}
		m_tracks.erase(it);
		lockTracksAccess.unlock();

		if( Engine::getSong() )
		{
			Engine::getSong()->setModified();
		}
		emit trackRemoved();
	}
}

void TrackContainer::moveTrack(Track* track, int indexTo)
{
	m_tracks.erase(std::find(m_tracks.begin(), m_tracks.end(), track));
	m_tracks.insert(m_tracks.begin() + indexTo, track);

	emit trackMoved();
}



void TrackContainer::updateAfterTrackAdd()
{
}




void TrackContainer::clearAllTracks()
{
	auto tracks = std::move(m_tracks);
	m_tracks.clear();
	for (Track* track : tracks)
	{
		delete track;
		emit trackRemoved();
	}
	clearOrganization();
}

void TrackContainer::clearOrganization()
{
	if (m_folders.empty() && m_trackGroups.empty()) { return; }
	const auto guard = audioChangesGuard();
	if (m_folders.empty() && m_trackGroups.empty()) { return; }
	m_folders.clear();
	m_trackGroups.clear();
	emit organizationChanged();
}

QString TrackContainer::allocateUniqueFolderId() const
{
	int idx = 1;
	while (true)
	{
		const QString candidate = QStringLiteral("folder-%1").arg(idx++);
		if (!findFolder(candidate)) { return candidate; }
	}
}

QString TrackContainer::allocateUniqueGroupId() const
{
	int idx = 1;
	while (true)
	{
		const QString candidate = QStringLiteral("group-%1").arg(idx++);
		if (!findTrackGroup(candidate)) { return candidate; }
	}
}

TrackContainer::TrackFolder* TrackContainer::findFolderMutable(const QString& folderId)
{
	if (folderId.isEmpty()) { return nullptr; }
	for (auto& f : m_folders)
	{
		if (f.id == folderId) { return &f; }
	}
	return nullptr;
}

const TrackContainer::TrackFolder* TrackContainer::findFolder(const QString& folderId) const
{
	if (folderId.isEmpty()) { return nullptr; }
	for (const auto& f : m_folders)
	{
		if (f.id == folderId) { return &f; }
	}
	return nullptr;
}

TrackContainer::TrackGroup* TrackContainer::findTrackGroupMutable(const QString& groupId)
{
	if (groupId.isEmpty()) { return nullptr; }
	for (auto& g : m_trackGroups)
	{
		if (g.id == groupId) { return &g; }
	}
	return nullptr;
}

const TrackContainer::TrackGroup* TrackContainer::findTrackGroup(const QString& groupId) const
{
	if (groupId.isEmpty()) { return nullptr; }
	for (const auto& g : m_trackGroups)
	{
		if (g.id == groupId) { return &g; }
	}
	return nullptr;
}

bool TrackContainer::wouldCreateFolderCycle(const QString& folderId, const QString& candidateParentId) const
{
	QString cursor = candidateParentId;
	int guard = 0;
	while (!cursor.isEmpty() && guard++ < 64)
	{
		if (cursor == folderId) { return true; }
		const TrackFolder* parent = findFolder(cursor);
		if (!parent) { break; }
		cursor = parent->parentFolderId;
	}
	return false;
}

QString TrackContainer::createFolder(const QString& name, const QString& parentFolderId, const QString& explicitId)
{
	const auto guard = audioChangesGuard();
	QString id = (!explicitId.isEmpty() && !findFolder(explicitId)) ? explicitId : allocateUniqueFolderId();
	TrackFolder folder;
	folder.id = id;
	folder.name = name.trimmed().isEmpty() ? tr("Folder") : name.trimmed();
	if (!parentFolderId.isEmpty() && findFolder(parentFolderId))
	{
		folder.parentFolderId = parentFolderId;
	}
	addJournalCheckPoint();
	m_folders.push_back(std::move(folder));
	if (auto* song = Engine::getSong()) { song->setModified(); }
	emit organizationChanged();
	return id;
}

bool TrackContainer::removeFolder(const QString& folderId)
{
	const auto guard = audioChangesGuard();
	const auto it = std::find_if(m_folders.begin(), m_folders.end(),
		[&](const TrackFolder& f) { return f.id == folderId; });
	if (it == m_folders.end()) { return false; }

	addJournalCheckPoint();
	const QString reparentTo = it->parentFolderId;
	m_folders.erase(it);

	for (auto& child : m_folders)
	{
		if (child.parentFolderId == folderId)
		{
			child.parentFolderId = reparentTo;
		}
	}
	for (Track* track : m_tracks)
	{
		if (track && track->folderId() == folderId)
		{
			track->saveJournallingState(false);
			track->setFolderId(reparentTo);
			track->restoreJournallingState();
		}
	}
	if (auto* song = Engine::getSong()) { song->setModified(); }
	emit organizationChanged();
	return true;
}

bool TrackContainer::setFolderName(const QString& folderId, const QString& name)
{
	const auto guard = audioChangesGuard();
	TrackFolder* folder = findFolderMutable(folderId);
	const QString trimmed = name.trimmed();
	if (!folder || trimmed.isEmpty()) { return false; }
	if (folder->name == trimmed) { return true; }
	addJournalCheckPoint();
	folder->name = trimmed;
	if (auto* song = Engine::getSong()) { song->setModified(); }
	emit organizationChanged();
	return true;
}

bool TrackContainer::setFolderParent(const QString& folderId, const QString& parentFolderId)
{
	const auto guard = audioChangesGuard();
	TrackFolder* folder = findFolderMutable(folderId);
	if (!folder) { return false; }
	if (!parentFolderId.isEmpty() && (!findFolder(parentFolderId) || wouldCreateFolderCycle(folderId, parentFolderId)))
	{
		return false;
	}
	if (folder->parentFolderId == parentFolderId) { return true; }
	addJournalCheckPoint();
	folder->parentFolderId = parentFolderId;
	if (auto* song = Engine::getSong()) { song->setModified(); }
	emit organizationChanged();
	return true;
}

bool TrackContainer::setFolderCollapsed(const QString& folderId, bool collapsed)
{
	const auto guard = audioChangesGuard();
	TrackFolder* folder = findFolderMutable(folderId);
	if (!folder) { return false; }
	if (folder->collapsed == collapsed) { return true; }
	addJournalCheckPoint();
	folder->collapsed = collapsed;
	if (auto* song = Engine::getSong()) { song->setModified(); }
	emit organizationChanged();
	return true;
}

bool TrackContainer::setFolderMuted(const QString& folderId, bool muted)
{
	const auto guard = audioChangesGuard();
	TrackFolder* folder = findFolderMutable(folderId);
	if (!folder) { return false; }
	if (folder->muted == muted) { return true; }
	addJournalCheckPoint();
	folder->muted = muted;
	if (auto* song = Engine::getSong()) { song->setModified(); }
	emit organizationChanged();
	return true;
}

bool TrackContainer::setFolderSolo(const QString& folderId, bool solo)
{
	const auto guard = audioChangesGuard();
	TrackFolder* folder = findFolderMutable(folderId);
	if (!folder) { return false; }
	if (folder->solo == solo) { return true; }
	addJournalCheckPoint();
	folder->solo = solo;
	if (auto* song = Engine::getSong()) { song->setModified(); }
	emit organizationChanged();
	return true;
}

bool TrackContainer::isTrackInFolder(const Track* track, const QString& folderId) const
{
	if (!track || folderId.isEmpty()) { return false; }
	QString cursor = track->folderId();
	int guard = 0;
	while (!cursor.isEmpty() && guard++ < 64)
	{
		if (cursor == folderId) { return true; }
		const TrackFolder* f = findFolder(cursor);
		if (!f) { break; }
		cursor = f->parentFolderId;
	}
	return false;
}

bool TrackContainer::isTrackHiddenByCollapsedFolder(const Track* track) const
{
	if (!track) { return false; }
	QString cursor = track->folderId();
	int guard = 0;
	while (!cursor.isEmpty() && guard++ < 64)
	{
		const TrackFolder* f = findFolder(cursor);
		if (!f) { break; }
		if (f->collapsed) { return true; }
		cursor = f->parentFolderId;
	}
	return false;
}

int TrackContainer::folderDepth(const Track* track) const
{
	if (!track) { return 0; }
	int depth = 0;
	QString cursor = track->folderId();
	while (!cursor.isEmpty() && depth < 16)
	{
		const TrackFolder* f = findFolder(cursor);
		if (!f) { break; }
		++depth;
		cursor = f->parentFolderId;
	}
	return depth;
}

QString TrackContainer::createTrackGroup(const QString& name, const QString& explicitId)
{
	const auto guard = audioChangesGuard();
	QString id = (!explicitId.isEmpty() && !findTrackGroup(explicitId)) ? explicitId : allocateUniqueGroupId();
	TrackGroup group;
	group.id = id;
	group.name = name.trimmed().isEmpty() ? tr("Group") : name.trimmed();
	addJournalCheckPoint();
	m_trackGroups.push_back(std::move(group));
	if (auto* song = Engine::getSong()) { song->setModified(); }
	emit organizationChanged();
	return id;
}

bool TrackContainer::removeTrackGroup(const QString& groupId)
{
	const auto guard = audioChangesGuard();
	const auto it = std::find_if(m_trackGroups.begin(), m_trackGroups.end(),
		[&](const TrackGroup& g) { return g.id == groupId; });
	if (it == m_trackGroups.end()) { return false; }
	addJournalCheckPoint();
	m_trackGroups.erase(it);
	for (Track* track : m_tracks)
	{
		if (track && track->groupId() == groupId)
		{
			track->saveJournallingState(false);
			track->setGroupId({});
			track->restoreJournallingState();
		}
	}
	if (auto* song = Engine::getSong()) { song->setModified(); }
	emit organizationChanged();
	return true;
}

bool TrackContainer::setTrackGroupName(const QString& groupId, const QString& name)
{
	const auto guard = audioChangesGuard();
	TrackGroup* group = findTrackGroupMutable(groupId);
	const QString trimmed = name.trimmed();
	if (!group || trimmed.isEmpty()) { return false; }
	if (group->name == trimmed) { return true; }
	addJournalCheckPoint();
	group->name = trimmed;
	if (auto* song = Engine::getSong()) { song->setModified(); }
	emit organizationChanged();
	return true;
}

bool TrackContainer::setTrackGroupMuted(const QString& groupId, bool muted)
{
	const auto guard = audioChangesGuard();
	TrackGroup* group = findTrackGroupMutable(groupId);
	if (!group) { return false; }
	if (group->muted == muted) { return true; }
	addJournalCheckPoint();
	group->muted = muted;
	if (auto* song = Engine::getSong()) { song->setModified(); }
	emit organizationChanged();
	return true;
}

bool TrackContainer::setTrackGroupSolo(const QString& groupId, bool solo)
{
	const auto guard = audioChangesGuard();
	TrackGroup* group = findTrackGroupMutable(groupId);
	if (!group) { return false; }
	if (group->solo == solo) { return true; }
	addJournalCheckPoint();
	group->solo = solo;
	if (auto* song = Engine::getSong()) { song->setModified(); }
	emit organizationChanged();
	return true;
}

bool TrackContainer::isTrackEffectivelyMuted(const Track* track) const
{
	if (!track) { return true; }
	if (track->isMuted()) { return true; }

	// Any muted ancestor folder mutes the track.
	bool inSoloedFolder = false;
	QString cursor = track->folderId();
	int guard = 0;
	while (!cursor.isEmpty() && guard++ < 64)
	{
		const TrackFolder* f = findFolder(cursor);
		if (!f) { break; }
		if (f->muted) { return true; }
		if (f->solo) { inSoloedFolder = true; }
		cursor = f->parentFolderId;
	}

	// Any muted organizational track group mutes the track.
	bool inSoloedGroup = false;
	if (const TrackGroup* g = findTrackGroup(track->groupId()))
	{
		if (g->muted) { return true; }
		if (g->solo) { inSoloedGroup = true; }
	}

	// If any folder or organizational group is soloed, non-soloed tracks
	// (other than automation tracks) are effectively muted.
	bool anyOrgSolo = false;
	for (const auto& f : m_folders)
	{
		if (f.solo) { anyOrgSolo = true; break; }
	}
	if (!anyOrgSolo)
	{
		for (const auto& g : m_trackGroups)
		{
			if (g.solo) { anyOrgSolo = true; break; }
		}
	}

	if (anyOrgSolo && !track->isAutomationTrack())
	{
		if (!inSoloedFolder && !inSoloedGroup && !track->isSolo())
		{
			return true;
		}
	}

	return false;
}

void TrackContainer::triggerMuteGroup(Track* sourceTrack)
{
	if (!sourceTrack) { return; }
	const int mg = sourceTrack->muteGroup();
	if (mg <= 0) { return; }

	m_tracksMutex.lockForRead();
	for (Track* other : m_tracks)
	{
		if (other && other != sourceTrack && other->muteGroup() == mg)
		{
			other->chokeForMuteGroup();
		}
	}
	m_tracksMutex.unlock();
}

void TrackContainer::setMuteGroupMuted(int muteGroup, bool muted)
{
	if (muteGroup <= 0 || muteGroup > Track::MaxMuteGroups) { return; }
	m_tracksMutex.lockForRead();
	std::vector<Track*> targets;
	for (Track* track : m_tracks)
	{
		if (track && track->muteGroup() == muteGroup)
		{
			targets.push_back(track);
		}
	}
	m_tracksMutex.unlock();

	for (Track* track : targets)
	{
		track->setMuted(muted);
	}
}




bool TrackContainer::isEmpty() const
{
	for (const auto& track : m_tracks)
	{
		if (!track->getClips().empty())
		{
			return false;
		}
	}
	return true;
}



AutomatedValueMap TrackContainer::automatedValuesAt(TimePos time, int clipNum) const
{
	return automatedValuesFromTracks(tracks(), time, clipNum);
}


AutomatedValueMap TrackContainer::automatedValuesFromTracks(const TrackList &tracks, TimePos time, int clipNum)
{
	Track::clipVector clips;

	for (Track* track: tracks)
	{
		if (track->isEffectivelyMuted()) {
			continue;
		}

		switch(track->type())
		{
		case Track::Type::Automation:
		case Track::Type::HiddenAutomation:
		case Track::Type::Pattern:
			if (clipNum < 0) {
				track->getClipsInRange(clips, 0, time);
			} else {
				Q_ASSERT(track->numOfClips() > clipNum);
				clips.push_back(track->getClip(clipNum));
			}
		default:
			break;
		}
	}

	// Compact per-target blend state. Active sources accumulate into
	// sum/count; a source that has already ended only supplies the value it
	// held at its end, and only when no source is active for that target.
	// Because active contributions are summed rather than assigned, the
	// order in which clips are visited no longer changes blended outputs.
	struct BlendState
	{
		double activeSum = 0.0;
		int activeCount = 0;
		double heldSum = 0.0;
		int heldCount = 0;
		tick_t heldEnd = -1;
	};
	QHash<AutomatableModel*, BlendState> blends;

	const auto addContribution = [&blends](
		AutomatableModel* model, float value, bool active, tick_t endPosition)
	{
		if (model == nullptr) { return; }
		BlendState& state = blends[model];
		if (active)
		{
			state.activeSum += value;
			++state.activeCount;
			return;
		}

		// Ended clips never enter the active average. Remember the held value
		// of the clip(s) that stopped last so a single source keeps its old
		// held result; a later-starting clip simply replaces an older hold.
		if (endPosition > state.heldEnd)
		{
			state.heldEnd = endPosition;
			state.heldSum = value;
			state.heldCount = 1;
		}
		else if (endPosition == state.heldEnd)
		{
			state.heldSum += value;
			++state.heldCount;
		}
	};

	Q_ASSERT(std::is_sorted(clips.begin(), clips.end(), Clip::comparePosition));

	for(Clip* clip : clips)
	{
		if (clip->isMuted() || clip->startPosition() > time) {
			continue;
		}

		// A clip contributes only inside [startPosition, endPosition). At its
		// end the clip stops contributing; the model keeps whatever value was
		// last written, so that value is not blended into future clips.
		const bool active = time < clip->endPosition();

		if (auto* p = dynamic_cast<AutomationClip *>(clip))
		{
			if (! p->hasAutomation()) {
				continue;
			}
			TimePos relTime = time - p->startPosition() - p->startTimeOffset();
			if (!p->isInPattern()) {
				relTime = std::min(static_cast<int>(relTime), p->length() - p->startTimeOffset());
			}
			float value = p->valueAt(relTime);

			// Explicit clip targets (including legacy project links) override the
			// track fallback; visitTargets() resolves that precedence.
			p->visitTargets([&](AutomatableModel* model)
			{
				addContribution(model, value, active, clip->endPosition());
			});
		}
		else if (auto* pattern = dynamic_cast<PatternClip*>(clip))
		{
			// A PatternClip only participates while it is playing. Its value is
			// the PatternStore's own equal-weight blend, contributed as one
			// source to the Song-level blend; overlapping pattern clips are no
			// longer resolved by track index.
			if (!active) {
				continue;
			}

			auto patIndex = dynamic_cast<class PatternTrack*>(pattern->getTrack())->patternIndex();
			auto patStore = Engine::patternStore();

			TimePos patTime = time - clip->startPosition();
			patTime = std::min(patTime, clip->length());
			patTime = patTime % (patStore->lengthOfPattern(patIndex) * TimePos::ticksPerBar());

			auto patValues = patStore->automatedValuesAt(patTime, patIndex);
			for (auto it=patValues.begin(); it != patValues.end(); it++)
			{
				addContribution(it.key(), it.value(), true, clip->endPosition());
			}
		}
		else
		{
			continue;
		}
	}

	AutomatedValueMap valueMap;
	for (auto it = blends.cbegin(); it != blends.cend(); ++it)
	{
		const BlendState& state = it.value();
		if (state.activeCount > 0)
		{
			valueMap.insert(it.key(),
				static_cast<float>(state.activeSum / state.activeCount));
		}
		else if (state.heldCount > 0)
		{
			valueMap.insert(it.key(),
				static_cast<float>(state.heldSum / state.heldCount));
		}
	}

	return valueMap;
};


} // namespace mxm
