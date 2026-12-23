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
#include "ProjectWorkingState.h"
#include "Song.h"

#include "GuiApplication.h"
#include "MainWindow.h"
#include "TextFloat.h"

namespace mxm
{

namespace
{

template <typename Container>
auto findOrganizationEntry(Container& entries, const QString& id) -> decltype(entries.data())
{
	if (id.isEmpty()) { return nullptr; }
	auto it = std::find_if(entries.begin(), entries.end(),
		[&](const auto& entry) { return entry.id == id; });
	return it == entries.end() ? nullptr : &*it;
}

template <typename Container>
QString allocateUniqueOrganizationId(const Container& entries, const QString& prefix)
{
	for (int idx = 1;; ++idx)
	{
		const QString candidate = QStringLiteral("%1-%2").arg(prefix).arg(idx);
		if (!findOrganizationEntry(entries, candidate)) { return candidate; }
	}
}

template <typename Visit>
bool visitFolderAncestors(const std::vector<TrackContainer::TrackFolder>& folders,
	const QString& startId, Visit&& visit)
{
	QString cursor = startId;
	for (int guard = 0; !cursor.isEmpty() && guard < 64; ++guard)
	{
		const auto* folder = findOrganizationEntry(folders, cursor);
		if (!folder) { break; }
		if (visit(*folder)) { return true; }
		cursor = folder->parentFolderId;
	}
	return false;
}

template <typename Entry, typename WriteExtra>
void saveOrganizationEntries(QDomDocument& doc, QDomElement& parent,
	const QString& containerTag, const QString& entryTag,
	const std::vector<Entry>& entries, WriteExtra&& writeExtra)
{
	if (entries.empty()) { return; }
	QDomElement container = doc.createElement(containerTag);
	container.setAttribute("metadata", 1);
	for (const auto& entry : entries)
	{
		QDomElement el = doc.createElement(entryTag);
		el.setAttribute("id", entry.id);
		el.setAttribute("name", entry.name);
		writeExtra(el, entry);
		el.setAttribute("muted", entry.muted ? 1 : 0);
		el.setAttribute("solo", entry.solo ? 1 : 0);
		if (entry.color.has_value())
		{
			el.setAttribute("color", entry.color->name());
		}
		container.appendChild(el);
	}
	parent.appendChild(container);
}

template <typename Entry, typename ReadExtra>
void loadOrganizationEntries(const QDomElement& container, const QString& entryTag,
	const QString& defaultName, const QString& idPrefix,
	std::vector<Entry>& entries, ReadExtra&& readExtra)
{
	for (QDomNode node = container.firstChild(); !node.isNull(); node = node.nextSibling())
	{
		if (!node.isElement()) { continue; }
		const QDomElement el = node.toElement();
		if (el.tagName() != entryTag) { continue; }
		Entry entry;
		entry.id = el.attribute("id");
		if (entry.id.isEmpty()) { entry.id = allocateUniqueOrganizationId(entries, idPrefix); }
		entry.name = el.attribute("name", defaultName);
		readExtra(el, entry);
		entry.muted = el.attribute("muted", "0").toInt() != 0;
		entry.solo = el.attribute("solo", "0").toInt() != 0;
		if (el.hasAttribute("color")) { entry.color = QColor(el.attribute("color")); }
		entries.push_back(std::move(entry));
	}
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
	saveOrganizationEntries(_doc, _this, QStringLiteral("folders"), QStringLiteral("folder"), m_folders,
		[](QDomElement& el, const TrackFolder& folder)
		{
			if (!folder.parentFolderId.isEmpty())
			{
				el.setAttribute("parent", folder.parentFolderId);
			}
			el.setAttribute("collapsed", folder.collapsed ? 1 : 0);
		});
	saveOrganizationEntries(_doc, _this, QStringLiteral("groups"), QStringLiteral("group"), m_trackGroups,
		[](QDomElement&, const TrackGroup&) {});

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
	const auto guard = AudioEngine::modelChangesGuard();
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
			loadOrganizationEntries(metaEl, QStringLiteral("folder"), tr("Folder"), QStringLiteral("folder"), m_folders,
				[](const QDomElement& el, TrackFolder& folder)
				{
					folder.parentFolderId = el.attribute("parent");
					folder.collapsed = el.attribute("collapsed", "0").toInt() != 0;
				});
		}
		else if (metaEl.tagName() == QStringLiteral("groups"))
		{
			loadOrganizationEntries(metaEl, QStringLiteral("group"), tr("Group"), QStringLiteral("group"), m_trackGroups,
				[](const QDomElement&, TrackGroup&) {});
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
			// Avoid flashing an empty modal dialog for projects that load quickly.
			pd->setMinimumDuration(500);
			pd->setAutoClose(false);
			pd->setAutoReset(false);
			pd->setValue(0);
		}
	}

	QDomNode node = _this.firstChild();
	std::size_t restoredTrackIndex = 0;
	while( !node.isNull() )
	{
		if( pd != nullptr )
		{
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
				if (pd) { pd->setValue(pd->value() + 1); }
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
		if (this == Engine::getSong() || this == Engine::patternStore())
		{
			markWorkingStateFullDirty();
		}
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
		if (this == Engine::getSong() || this == Engine::patternStore())
		{
			markWorkingStateFullDirty();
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
	const auto guard = AudioEngine::modelChangesGuard();
	if (m_folders.empty() && m_trackGroups.empty()) { return; }
	m_folders.clear();
	m_trackGroups.clear();
	emit organizationChanged();
}

template <typename Entry, typename Class>
bool TrackContainer::setOrganizationFlag(std::vector<Entry>& entries, const QString& id,
	bool Class::*member, bool value)
{
	const auto guard = AudioEngine::modelChangesGuard();
	Entry* entry = findOrganizationEntry(entries, id);
	if (!entry) { return false; }
	if ((*entry).*member == value) { return true; }
	commitOrganizationChange([&] { (*entry).*member = value; });
	return true;
}

template <typename Entry>
bool TrackContainer::setOrganizationName(std::vector<Entry>& entries, const QString& id, const QString& name)
{
	const auto guard = AudioEngine::modelChangesGuard();
	Entry* entry = findOrganizationEntry(entries, id);
	const QString trimmed = name.trimmed();
	if (!entry || trimmed.isEmpty()) { return false; }
	if (entry->name == trimmed) { return true; }
	commitOrganizationChange([&] { entry->name = trimmed; });
	return true;
}

template <typename Entry, typename Init>
QString TrackContainer::createOrganizationEntry(std::vector<Entry>& entries, const QString& prefix,
	const QString& defaultName, const QString& name, const QString& explicitId, Init&& init)
{
	const auto guard = AudioEngine::modelChangesGuard();
	const QString id = (!explicitId.isEmpty() && !findOrganizationEntry(entries, explicitId))
		? explicitId : allocateUniqueOrganizationId(entries, prefix);
	Entry entry;
	entry.id = id;
	const QString trimmed = name.trimmed();
	entry.name = trimmed.isEmpty() ? defaultName : trimmed;
	init(entry);
	commitOrganizationChange([&] { entries.push_back(std::move(entry)); });
	return id;
}

template <typename Entry, typename OnRemoved>
bool TrackContainer::removeOrganizationEntry(std::vector<Entry>& entries, const QString& id, OnRemoved&& onRemoved)
{
	const auto guard = AudioEngine::modelChangesGuard();
	const auto it = std::find_if(entries.begin(), entries.end(),
		[&](const Entry& entry) { return entry.id == id; });
	if (it == entries.end()) { return false; }
	commitOrganizationChange([&]
	{
		const Entry removed = *it;
		entries.erase(it);
		onRemoved(removed);
	});
	return true;
}

template <typename Fn>
void TrackContainer::commitOrganizationChange(Fn&& mutate)
{
	addJournalCheckPoint();
	mutate();
	if (auto* song = Engine::getSong()) { song->setModified(); }
	emit organizationChanged();
}

const TrackContainer::TrackFolder* TrackContainer::findFolder(const QString& folderId) const
{
	return findOrganizationEntry(m_folders, folderId);
}

const TrackContainer::TrackGroup* TrackContainer::findTrackGroup(const QString& groupId) const
{
	return findOrganizationEntry(m_trackGroups, groupId);
}

QString TrackContainer::createFolder(const QString& name, const QString& parentFolderId, const QString& explicitId)
{
	return createOrganizationEntry(m_folders, QStringLiteral("folder"), tr("Folder"), name, explicitId,
		[&](TrackFolder& folder)
		{
			if (!parentFolderId.isEmpty() && findFolder(parentFolderId))
			{
				folder.parentFolderId = parentFolderId;
			}
		});
}

bool TrackContainer::removeFolder(const QString& folderId)
{
	return removeOrganizationEntry(m_folders, folderId, [&](const TrackFolder& removed)
	{
		for (auto& child : m_folders)
		{
			if (child.parentFolderId == folderId)
			{
				child.parentFolderId = removed.parentFolderId;
			}
		}
		for (Track* track : m_tracks)
		{
			if (track && track->folderId() == folderId)
			{
				track->saveJournallingState(false);
				track->setFolderId(removed.parentFolderId);
				track->restoreJournallingState();
			}
		}
	});
}

bool TrackContainer::setFolderName(const QString& folderId, const QString& name)
{
	return setOrganizationName(m_folders, folderId, name);
}

bool TrackContainer::setFolderParent(const QString& folderId, const QString& parentFolderId)
{
	const auto guard = AudioEngine::modelChangesGuard();
	TrackFolder* folder = findOrganizationEntry(m_folders, folderId);
	if (!folder) { return false; }
	if (!parentFolderId.isEmpty() && (!findFolder(parentFolderId)
		|| visitFolderAncestors(m_folders, parentFolderId,
			[&](const TrackFolder& ancestor) { return ancestor.id == folderId; })))
	{
		return false;
	}
	if (folder->parentFolderId == parentFolderId) { return true; }
	commitOrganizationChange([&] { folder->parentFolderId = parentFolderId; });
	return true;
}

bool TrackContainer::setFolderCollapsed(const QString& folderId, bool collapsed)
{
	return setOrganizationFlag(m_folders, folderId, &TrackFolder::collapsed, collapsed);
}

bool TrackContainer::setFolderMuted(const QString& folderId, bool muted)
{
	return setOrganizationFlag(m_folders, folderId, &TrackFolder::muted, muted);
}

bool TrackContainer::setFolderSolo(const QString& folderId, bool solo)
{
	return setOrganizationFlag(m_folders, folderId, &TrackFolder::solo, solo);
}

bool TrackContainer::isTrackInFolder(const Track* track, const QString& folderId) const
{
	return track && !folderId.isEmpty()
		&& visitFolderAncestors(m_folders, track->folderId(),
			[&](const TrackFolder& folder) { return folder.id == folderId; });
}

bool TrackContainer::isTrackHiddenByCollapsedFolder(const Track* track) const
{
	return track && visitFolderAncestors(m_folders, track->folderId(),
		[](const TrackFolder& folder) { return folder.collapsed; });
}

int TrackContainer::folderDepth(const Track* track) const
{
	if (!track) { return 0; }
	int depth = 0;
	visitFolderAncestors(m_folders, track->folderId(), [&](const TrackFolder&)
	{
		return ++depth >= 16;
	});
	return depth;
}

QString TrackContainer::createTrackGroup(const QString& name, const QString& explicitId)
{
	return createOrganizationEntry(m_trackGroups, QStringLiteral("group"), tr("Group"), name, explicitId,
		[](TrackGroup&) {});
}

bool TrackContainer::removeTrackGroup(const QString& groupId)
{
	return removeOrganizationEntry(m_trackGroups, groupId, [&](const TrackGroup&)
	{
		for (Track* track : m_tracks)
		{
			if (track && track->groupId() == groupId)
			{
				track->saveJournallingState(false);
				track->setGroupId({});
				track->restoreJournallingState();
			}
		}
	});
}

bool TrackContainer::setTrackGroupName(const QString& groupId, const QString& name)
{
	return setOrganizationName(m_trackGroups, groupId, name);
}

bool TrackContainer::setTrackGroupMuted(const QString& groupId, bool muted)
{
	return setOrganizationFlag(m_trackGroups, groupId, &TrackGroup::muted, muted);
}

bool TrackContainer::setTrackGroupSolo(const QString& groupId, bool solo)
{
	return setOrganizationFlag(m_trackGroups, groupId, &TrackGroup::solo, solo);
}

bool TrackContainer::isTrackEffectivelyMuted(const Track* track) const
{
	if (!track) { return true; }
	if (track->isMuted()) { return true; }

	// Any muted ancestor folder mutes the track.
	bool inSoloedFolder = false;
	if (visitFolderAncestors(m_folders, track->folderId(), [&](const TrackFolder& folder)
	{
		if (folder.muted) { return true; }
		if (folder.solo) { inSoloedFolder = true; }
		return false;
	}))
	{
		return true;
	}

	// Any muted organizational track group mutes the track.
	bool inSoloedGroup = false;
	if (const TrackGroup* group = findTrackGroup(track->groupId()))
	{
		if (group->muted) { return true; }
		if (group->solo) { inSoloedGroup = true; }
	}

	// If any folder or organizational group is soloed, non-soloed tracks
	// (other than automation tracks) are effectively muted.
	const bool anyOrgSolo =
		std::any_of(m_folders.begin(), m_folders.end(), [](const TrackFolder& f) { return f.solo; })
		|| std::any_of(m_trackGroups.begin(), m_trackGroups.end(), [](const TrackGroup& g) { return g.solo; });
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
	if (mg <= 0 || mg > Track::MaxMuteGroups) { return; }

	// Lock-free broadcast: active voices capture both counters when they
	// start and choke themselves when the group counter races ahead of their
	// own track counter. Nothing is locked or deleted on the render thread.
	sourceTrack->m_muteGroupTriggers.fetch_add(1, std::memory_order_relaxed);
	m_muteGroupTriggers[mg].fetch_add(1, std::memory_order_release);
	if (AudioEngine::isRenderingThread()) { return; }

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
