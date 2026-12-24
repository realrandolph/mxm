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
	//! Shared metadata for folders and organizational track groups.
	struct OrganizationEntry
	{
		QString id;
		QString name;
		bool muted = false;
		bool solo = false;
		std::optional<QColor> color;
	};

	//! Collapsible organizational track folder (strictly independent of audio buses).
	struct TrackFolder : OrganizationEntry
	{
		QString parentFolderId;
		bool collapsed = false;
	};

	//! Organizational track group with shared mute/solo controls (strictly independent of audio buses).
	struct TrackGroup : OrganizationEntry {};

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

	// --- Track folders, organizational groups & mute groups (#13) ---
	QString createFolder(const QString& name, const QString& parentFolderId = {}, const QString& explicitId = {});
	bool removeFolder(const QString& folderId);
	const std::vector<TrackFolder>& folders() const { return m_folders; }
	const TrackFolder* findFolder(const QString& folderId) const;
	bool setFolderName(const QString& folderId, const QString& name);
	bool setFolderParent(const QString& folderId, const QString& parentFolderId);
	bool setFolderCollapsed(const QString& folderId, bool collapsed);
	bool setFolderMuted(const QString& folderId, bool muted);
	bool setFolderSolo(const QString& folderId, bool solo);
	bool isTrackInFolder(const Track* track, const QString& folderId) const;
	bool isTrackHiddenByCollapsedFolder(const Track* track) const;
	int folderDepth(const Track* track) const;

	QString createTrackGroup(const QString& name, const QString& explicitId = {});
	bool removeTrackGroup(const QString& groupId);
	const std::vector<TrackGroup>& trackGroups() const { return m_trackGroups; }
	const TrackGroup* findTrackGroup(const QString& groupId) const;
	bool setTrackGroupName(const QString& groupId, const QString& name);
	bool setTrackGroupMuted(const QString& groupId, bool muted);
	bool setTrackGroupSolo(const QString& groupId, bool solo);

	//! Authoritative effective mute calculation combining track mute, ancestor
	//! folder mute/solo, and track group mute/solo.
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
	//! Clears all organizational folders and track groups.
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
	std::vector<TrackFolder> m_folders;
	std::vector<TrackGroup> m_trackGroups;
	std::array<std::atomic<std::uint32_t>, Track::MaxMuteGroups + 1> m_muteGroupTriggers{};

	Type m_TrackContainerType;


	friend class gui::TrackContainerView;
	friend class Track;

} ;

} // namespace mxm

#endif // MXM_TRACK_CONTAINER_H
