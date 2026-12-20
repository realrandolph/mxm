/*
 * AutomationTrack.h - declaration of class AutomationTrack, which handles
 *                     automation of objects without a track
 *
 * Copyright (c) 2008-2014 Tobias Doerffel <tobydox/at/users.sourceforge.net>
 * Copyright (c) 2006-2008 Javier Serrano Polo <jasp00/at/users.sourceforge.net>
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

#ifndef MXM_AUTOMATION_TRACK_H
#define MXM_AUTOMATION_TRACK_H

#include <QPointer>
#include <optional>

#include "Track.h"

namespace mxm
{

class MXM_EXPORT AutomationTrack : public Track
{
	Q_OBJECT
public:
	AutomationTrack( TrackContainer* tc, bool _hidden = false );
	~AutomationTrack() override = default;

	//! The model automated by this track, or nullptr if this track still uses
	//! legacy per-clip targets. Resolves a target loaded from a project file
	//! once the model becomes available in the project journal.
	AutomatableModel* automatableModel();
	void setAutomatableModel( AutomatableModel* model );

	bool play( const TimePos & _start, const f_cnt_t _frames,
						const f_cnt_t _frame_base, int _clip_num = -1 ) override;

	QString nodeName() const override
	{
		return "automationtrack";
	}

	gui::TrackView * createView( gui::TrackContainerView* ) override;
	Clip* createClip(const TimePos & pos) override;

	void saveTrackSpecificSettings(QDomDocument& doc, QDomElement& parent, bool presetMode) override;
	void loadTrackSpecificSettings( const QDomElement & _this ) override;

private:
	void assignAutomatableModel( AutomatableModel* model, bool journal );
	void automatableModelDestroyed( mxm::jo_id_t id );

	QPointer<AutomatableModel> m_automatableModel;
	std::optional<jo_id_t> m_pendingAutomatableModelId;

	friend class AutomationTrackView;

} ;


} // namespace mxm

#endif // MXM_AUTOMATION_TRACK_H
