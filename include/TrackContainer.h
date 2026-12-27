/*
 * TrackContainer.h - base-class for all track-containers like Song-Editor,
 *                    Pattern Editor...
 *
 * Copyright (c) 2004-2009 Tobias Doerffel <tobydox/at/users.sourceforge.net>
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

#ifndef MXM_TRACK_CONTAINER_H
#define MXM_TRACK_CONTAINER_H

#include <array>
#include <atomic>
#include <cstdint>

#include <QReadWriteLock>

#include "ProjectSessionTypes.h"
#include "Track.h"
#include "JournallingObject.h"

namespace mxm
{

class AutomationClip;
class InstrumentTrack;

class MXM_EXPORT ScopedTrackLoadCallbacks
{
public:
	explicit ScopedTrackLoadCallbacks(const ProjectLoadCallbacks* callbacks);
	~ScopedTrackLoadCallbacks();

	ScopedTrackLoadCallbacks(const ScopedTrackLoadCallbacks&) = delete;
	ScopedTrackLoadCallbacks& operator=(const ScopedTrackLoadCallbacks&) = delete;

private:
	const ProjectLoadCallbacks* m_previous = nullptr;
};

namespace gui
{

class TrackContainerView;

}


class MXM_EXPORT TrackContainer : public Model, public JournallingObject
{
	Q_OBJECT
public:
	//! Shared metadata for organizational track groups.
	struct OrganizationEntry
	{
		QString id;
		QString name;
		bool muted = false;
		bool solo = false;
		std::optional<QColor> color;
	};

	//! Collapsible, nestable organizational track group with shared mute/solo
	//! controls (strictly independent of audio mixer buses).
	struct TrackGroup : OrganizationEntry
	{
		QString parentGroupId;
		bool collapsed = false;
	};

	using TrackList = std::vector<Track*>;
	enum class Type
	{
		Pattern,
		Song
	} ;

	TrackContainer();
	~TrackContainer() override;

	void saveSettings( QDomDocument & _doc, QDomElement & _parent ) override;

	void loadSettings( const QDomElement & _this ) override;

	int countTracks( Track::Type _tt = Track::Type::Count ) const;


	void addTrack( Track * _track );
	void removeTrack( Track * _track );
	void moveTrack(Track* track, int indexTo);

	virtual void updateAfterTrackAdd();

	void clearAllTracks();

	const TrackList & tracks() const
	{
		return m_tracks;
	}

	bool isEmpty() const;

	static const QString classNodeName()
	{
		return "trackcontainer";
	}

	inline void setType( Type newType )
	{
		m_TrackContainerType = newType;
	}

	inline Type type() const
	{
		return m_TrackContainerType;
	}

	virtual AutomatedValueMap automatedValuesAt(TimePos time, int clipNum = -1) const;

	// --- Organizational track groups & mute groups (#13) ---
	QString createTrackGroup(const QString& name, const QString& parentGroupId = {}, const QString& explicitId = {});
	bool removeTrackGroup(const QString& groupId);
	const std::vector<TrackGroup>& trackGroups() const { return m_trackGroups; }
	const TrackGroup* findTrackGroup(const QString& groupId) const;
	bool setTrackGroupName(const QString& groupId, const QString& name);
	bool setTrackGroupParent(const QString& groupId, const QString& parentGroupId);
	bool setTrackGroupCollapsed(const QString& groupId, bool collapsed);
	bool setTrackGroupMuted(const QString& groupId, bool muted);
	bool setTrackGroupSolo(const QString& groupId, bool solo);
	bool isTrackInGroup(const Track* track, const QString& groupId) const;
	bool isTrackHiddenByCollapsedGroup(const Track* track) const;
	int groupDepth(const Track* track) const;
	int groupDepthById(const QString& groupId) const;

	//! Authoritative effective mute calculation combining track mute and ancestor
	//! track group mute/solo.
	bool isTrackEffectivelyMuted(const Track* track) const;

	//! Chokes all other tracks in the same mute group when @p sourceTrack triggers.
	void triggerMuteGroup(Track* sourceTrack);
	//! Lock-free group trigger counter for the render-path choke check.
	const std::atomic<std::uint32_t>* muteGroupTriggerCounter(int muteGroup) const
	{
		return &m_muteGroupTriggers[muteGroup];
	}
	//! Mutes or unmutes every track assigned to @p muteGroup (1..16).
	void setMuteGroupMuted(int muteGroup, bool muted);
	//! Clears all organizational track groups.
	void clearOrganization();

signals:
	void trackAdded( mxm::Track * _track );
	void trackRemoved();
	void trackMoved();
	void organizationChanged();

protected:
	static AutomatedValueMap automatedValuesFromTracks(const TrackList &tracks, TimePos timeStart, int clipNum = -1);

	mutable QReadWriteLock m_tracksMutex;

private:
	template <typename Entry, typename Class>
	bool setOrganizationFlag(std::vector<Entry>& entries, const QString& id, bool Class::*member, bool value);
	template <typename Entry>
	bool setOrganizationName(std::vector<Entry>& entries, const QString& id, const QString& name);
	template <typename Entry, typename Init>
	QString createOrganizationEntry(std::vector<Entry>& entries, const QString& prefix,
		const QString& defaultName, const QString& name, const QString& explicitId, Init&& init);
	template <typename Entry, typename OnRemoved>
	bool removeOrganizationEntry(std::vector<Entry>& entries, const QString& id, OnRemoved&& onRemoved);
	template <typename Fn>
	void commitOrganizationChange(Fn&& mutate);

	TrackList m_tracks;
	std::vector<TrackGroup> m_trackGroups;
	std::array<std::atomic<std::uint32_t>, Track::MaxMuteGroups + 1> m_muteGroupTriggers{};

	Type m_TrackContainerType;


	friend class gui::TrackContainerView;
	friend class Track;

} ;

} // namespace mxm

#endif // MXM_TRACK_CONTAINER_H
