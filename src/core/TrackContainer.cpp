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


#include <QHash>
#include <QDomElement>
#include <QReadLocker>
#include <QWriteLocker>

#include <algorithm>
#include <utility>

#include "AudioEngine.h"
#include "AutomationClip.h"
#include "Engine.h"
#include "TrackContainer.h"
#include "PatternClip.h"
#include "PatternStore.h"
#include "PatternTrack.h"
#include "ProjectWorkingState.h"
#include "Song.h"

namespace mxm
{

namespace
{

thread_local const ProjectLoadCallbacks* g_trackLoadCallbacks = nullptr;
thread_local int g_trackLoadApplied = 0;

template <typename Container>
auto findOrganizationEntry(Container& entries, const QString& id) -> decltype(entries.data())
{
	if (id.isEmpty()) { return nullptr; }
	auto it = std::find_if(entries.begin(), entries.end(),
		[&](const auto& entry) { return entry.id == id; });
	return it == entries.end() ? nullptr : &*it;
}

template <typename Container>
QString allocateUniqueOrganizationId(const Container& entries,
	const std::vector<Track*>& tracks,
	const QString& prefix)
{
	for (int idx = 1;; ++idx)
	{
		const QString candidate = QStringLiteral("%1-%2").arg(prefix).arg(idx);
		if (findOrganizationEntry(entries, candidate)) { continue; }
		const bool usedByTrack = std::any_of(tracks.begin(), tracks.end(),
			[&](const Track* track) { return track && track->groupId() == candidate; });
		if (!usedByTrack) { return candidate; }
	}
}

template <typename Visit>
bool visitGroupAncestors(const std::vector<TrackContainer::TrackGroup>& groups,
	const QString& startId, Visit&& visit)
{
	QString cursor = startId;
	for (int guard = 0; !cursor.isEmpty() && guard < 64; ++guard)
	{
		const auto* group = findOrganizationEntry(groups, cursor);
		if (!group) { break; }
		if (visit(*group)) { return true; }
		cursor = group->parentGroupId;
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
	// Do NOT mark with metadata="1": DataFile::cleanMetaNodes() strips all
	// metadata="1" nodes during project save and working-state serialization.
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
		if (entry.id.isEmpty()) { entry.id = allocateUniqueOrganizationId(entries, {}, idPrefix); }
		entry.name = el.attribute("name", defaultName);
		readExtra(el, entry);
		entry.muted = el.attribute("muted", "0").toInt() != 0;
		entry.solo = el.attribute("solo", "0").toInt() != 0;
		if (el.hasAttribute("color")) { entry.color = QColor(el.attribute("color")); }
		entries.push_back(std::move(entry));
	}
}

}


ScopedTrackLoadCallbacks::ScopedTrackLoadCallbacks(const ProjectLoadCallbacks* callbacks)
	: m_previous(g_trackLoadCallbacks)
{
	if (m_previous == nullptr)
	{
		g_trackLoadApplied = 0;
	}
	g_trackLoadCallbacks = callbacks;
}

ScopedTrackLoadCallbacks::~ScopedTrackLoadCallbacks()
{
	g_trackLoadCallbacks = m_previous;
	if (m_previous == nullptr)
	{
		g_trackLoadApplied = 0;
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

	// Persist unified organizational track groups (independent of audio buses).
	saveOrganizationEntries(_doc, _this, QStringLiteral("groups"), QStringLiteral("group"), m_trackGroups,
		[](QDomElement& el, const TrackGroup& group)
		{
			if (!group.parentGroupId.isEmpty())
			{
				el.setAttribute("parent", group.parentGroupId);
			}
			el.setAttribute("collapsed", group.collapsed ? 1 : 0);
		});

	// save settings of each track (lightweight organization-only stubs for
	// undo/redo journal snapshots so toggling group controls never stalls audio
	// or re-serializes every clip and plugin blob in the song).
	const bool journalSnapshot = _this.parentNode().nodeName() == QLatin1String("journaldata");
	m_tracksMutex.lockForRead();
	for (const auto& track : m_tracks)
	{
		if (journalSnapshot)
		{
			QDomElement trackStub = _doc.createElement(QStringLiteral("track"));
			if (!track->groupId().isEmpty())
			{
				trackStub.setAttribute(QStringLiteral("groupId"), track->groupId());
			}
			const int mg = track->muteGroup();
			if (mg > 0)
			{
				trackStub.setAttribute(QStringLiteral("muteGroup"), mg);
			}
			_this.appendChild(trackStub);
		}
		else
		{
			track->saveState(_doc, _this);
		}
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
	m_trackGroups.clear();

	// First restore organizational metadata (<groups>, plus legacy <folders>
	// imported seamlessly into m_trackGroups) so tracks referencing
	// groupId/folderId resolve immediately on creation.
	const auto loadGroupMeta = [this](const QDomElement& el, TrackGroup& group)
	{
		group.parentGroupId = el.attribute("parent");
		group.collapsed = el.attribute("collapsed", "0").toInt() != 0;
	};
	for (QDomNode metaNode = _this.firstChild(); !metaNode.isNull(); metaNode = metaNode.nextSibling())
	{
		if (!metaNode.isElement()) { continue; }
		const QDomElement metaEl = metaNode.toElement();
		if (metaEl.tagName() == QStringLiteral("groups"))
		{
			loadOrganizationEntries(metaEl, QStringLiteral("group"), tr("Group"), QStringLiteral("group"), m_trackGroups, loadGroupMeta);
		}
		else if (metaEl.tagName() == QStringLiteral("folders"))
		{
			std::vector<TrackGroup> legacyFolders;
			loadOrganizationEntries(metaEl, QStringLiteral("folder"), tr("Group"), QStringLiteral("group"), legacyFolders, loadGroupMeta);
			for (auto& folder : legacyFolders)
			{
				if (!findOrganizationEntry(m_trackGroups, folder.id))
				{
					m_trackGroups.push_back(std::move(folder));
				}
			}
		}
	}

	const int totalTracks = Engine::getSong() ? Engine::getSong()->getLoadingTrackCount() : 0;

	QDomNode node = _this.firstChild();
	std::size_t restoredTrackIndex = 0;
	while( !node.isNull() )
	{
		if (!journalRestore && g_trackLoadCallbacks != nullptr
			&& g_trackLoadCallbacks->isCancelled
			&& g_trackLoadCallbacks->isCancelled())
		{
			if (auto* song = Engine::getSong())
			{
				song->loadingCancelled();
			}
			break;
		}

		const QDomElement childEl = node.toElement();
		if (node.isElement()
			&& !childEl.attribute("metadata").toInt()
			&& childEl.tagName() != QStringLiteral("groups")
			&& childEl.tagName() != QStringLiteral("folders"))
		{
			if( journalRestore )
			{
				if( restoredTrackIndex < m_tracks.size() && m_tracks[restoredTrackIndex] )
				{
					m_tracks[restoredTrackIndex]->loadOrganizationSettings( childEl );
				}
				++restoredTrackIndex;
			}
			else
			{
				if (g_trackLoadCallbacks != nullptr && g_trackLoadCallbacks->onProgress)
				{
					const QString trackName = childEl.hasAttribute("name")
						? childEl.attribute("name")
						: childEl.firstChild().toElement().attribute("name");
					g_trackLoadCallbacks->onProgress(g_trackLoadApplied, totalTracks, trackName);
				}
				Track::create( childEl, this );
				if (g_trackLoadCallbacks != nullptr)
				{
					++g_trackLoadApplied;
				}
			}
		}
		node = node.nextSibling();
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
	if (m_trackGroups.empty()) { return; }
	const auto guard = AudioEngine::modelChangesGuard();
	if (m_trackGroups.empty()) { return; }
	m_trackGroups.clear();
	emit organizationChanged();
}

template <typename Entry, typename Class>
bool TrackContainer::setOrganizationFlag(std::vector<Entry>& entries, const QString& id,
	bool Class::*member, bool value)
{
	Entry* entry = findOrganizationEntry(entries, id);
	if (!entry) { return false; }
	if ((*entry).*member == value) { return true; }
	commitOrganizationChange([&] { (*entry).*member = value; });
	return true;
}

template <typename Entry>
bool TrackContainer::setOrganizationName(std::vector<Entry>& entries, const QString& id, const QString& name)
{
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
	const QString id = (!explicitId.isEmpty() && !findOrganizationEntry(entries, explicitId))
		? explicitId : allocateUniqueOrganizationId(entries, m_tracks, prefix);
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
	// Capture the lightweight undo checkpoint, notify Song, and emit UI updates
	// strictly OUTSIDE AudioEngine::modelChangesGuard() so muting/soloing or
	// editing groups never blocks the real-time audio rendering thread.
	addJournalCheckPoint();
	{
		const auto guard = AudioEngine::modelChangesGuard();
		mutate();
	}
	if (auto* song = Engine::getSong()) { song->setModified(); }
	emit organizationChanged();
}

const TrackContainer::TrackGroup* TrackContainer::findTrackGroup(const QString& groupId) const
{
	return findOrganizationEntry(m_trackGroups, groupId);
}

QString TrackContainer::createTrackGroup(const QString& name, const QString& parentGroupId, const QString& explicitId)
{
	return createOrganizationEntry(m_trackGroups, QStringLiteral("group"), tr("Group"), name, explicitId,
		[&](TrackGroup& group)
		{
			if (!parentGroupId.isEmpty() && findTrackGroup(parentGroupId))
			{
				group.parentGroupId = parentGroupId;
			}
		});
}

bool TrackContainer::removeTrackGroup(const QString& groupId)
{
	return removeOrganizationEntry(m_trackGroups, groupId, [&](const TrackGroup& removed)
	{
		for (auto& child : m_trackGroups)
		{
			if (child.parentGroupId == groupId)
			{
				child.parentGroupId = removed.parentGroupId;
			}
		}
		QReadLocker tracksLock(&m_tracksMutex);
		for (Track* track : m_tracks)
		{
			if (track && track->m_groupId == groupId)
			{
				track->m_groupId = removed.parentGroupId;
			}
		}
	});
}

bool TrackContainer::setTrackGroupName(const QString& groupId, const QString& name)
{
	return setOrganizationName(m_trackGroups, groupId, name);
}

bool TrackContainer::setTrackGroupParent(const QString& groupId, const QString& parentGroupId)
{
	TrackGroup* group = findOrganizationEntry(m_trackGroups, groupId);
	if (!group) { return false; }
	if (!parentGroupId.isEmpty() && (!findTrackGroup(parentGroupId)
		|| visitGroupAncestors(m_trackGroups, parentGroupId,
			[&](const TrackGroup& ancestor) { return ancestor.id == groupId; })))
	{
		return false;
	}
	if (group->parentGroupId == parentGroupId) { return true; }
	commitOrganizationChange([&] { group->parentGroupId = parentGroupId; });
	return true;
}

bool TrackContainer::setTrackGroupCollapsed(const QString& groupId, bool collapsed)
{
	{
		const auto guard = AudioEngine::modelChangesGuard();
		TrackGroup* group = findOrganizationEntry(m_trackGroups, groupId);
		if (!group) { return false; }
		if (group->collapsed == collapsed) { return true; }
		group->collapsed = collapsed;
	}
	// Collapsing/expanding is strictly a UI state toggle: never record an undo
	// journal entry or mark the project dirty. Emit outside the audio guard.
	emit organizationChanged();
	return true;
}

bool TrackContainer::setTrackGroupMuted(const QString& groupId, bool muted)
{
	return setOrganizationFlag(m_trackGroups, groupId, &TrackGroup::muted, muted);
}

bool TrackContainer::setTrackGroupSolo(const QString& groupId, bool solo)
{
	return setOrganizationFlag(m_trackGroups, groupId, &TrackGroup::solo, solo);
}

bool TrackContainer::isTrackInGroup(const Track* track, const QString& groupId) const
{
	return track && !groupId.isEmpty()
		&& visitGroupAncestors(m_trackGroups, track->groupId(),
			[&](const TrackGroup& group) { return group.id == groupId; });
}

bool TrackContainer::isTrackHiddenByCollapsedGroup(const Track* track) const
{
	return track && visitGroupAncestors(m_trackGroups, track->groupId(),
		[](const TrackGroup& group) { return group.collapsed; });
}

int TrackContainer::groupDepth(const Track* track) const
{
	if (!track) { return 0; }
	int depth = 0;
	visitGroupAncestors(m_trackGroups, track->groupId(), [&](const TrackGroup&)
	{
		return ++depth >= 16;
	});
	return depth;
}

int TrackContainer::groupDepthById(const QString& groupId) const
{
	const TrackGroup* group = findTrackGroup(groupId);
	if (!group) { return 0; }
	int depth = 0;
	visitGroupAncestors(m_trackGroups, group->parentGroupId, [&](const TrackGroup&)
	{
		return ++depth >= 16;
	});
	return depth;
}

bool TrackContainer::isTrackEffectivelyMuted(const Track* track) const
{
	if (!track) { return true; }
	if (track->isMuted()) { return true; }

	// Any muted ancestor track group mutes the track.
	bool inSoloedGroup = false;
	if (visitGroupAncestors(m_trackGroups, track->groupId(), [&](const TrackGroup& group)
	{
		if (group.muted) { return true; }
		if (group.solo) { inSoloedGroup = true; }
		return false;
	}))
	{
		return true;
	}

	// If any organizational group is soloed, non-soloed tracks
	// (other than automation tracks) are effectively muted.
	const bool anyOrgSolo =
		std::any_of(m_trackGroups.begin(), m_trackGroups.end(), [](const TrackGroup& g) { return g.solo; });
	if (anyOrgSolo && !track->isAutomationTrack())
	{
		if (!inSoloedGroup && !track->isSolo())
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
