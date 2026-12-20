/*
 * AutomationTrack.cpp - AutomationTrack handles automation of objects without
 *                       a track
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

#include "AutomationTrack.h"

#include "AutomationTrackView.h"
#include "AutomationClip.h"
#include "Engine.h"
#include "ProjectJournal.h"
#include "Song.h"

namespace mxm
{


AutomationTrack::AutomationTrack( TrackContainer* tc, bool _hidden ) :
	Track( _hidden ? Type::HiddenAutomation : Type::Automation, tc )
{
	setName( tr( "Automation track" ) );
}



AutomatableModel* AutomationTrack::automatableModel()
{
	if( m_automatableModel.isNull() && m_pendingAutomatableModelId.has_value() )
	{
		const jo_id_t id = *m_pendingAutomatableModelId;
		ProjectJournal* journal = Engine::projectJournal();
		auto lookup = [journal]( jo_id_t id ) -> AutomatableModel*
		{
			return journal == nullptr ? nullptr : dynamic_cast<AutomatableModel*>(
				journal->journallingObject( id ) );
		};

		// Same ID fallbacks as AutomationClip::resolveAllIDs().
		AutomatableModel* model = lookup( id );
		if( model == nullptr )
		{
			model = lookup( ProjectJournal::idFromSave( id ) );
		}
		if( model == nullptr )
		{
			model = lookup( ProjectJournal::idToSave( id ) );
		}
		if( model != nullptr )
		{
			assignAutomatableModel( model, false );
		}
	}
	return m_automatableModel;
}



void AutomationTrack::setAutomatableModel( AutomatableModel* model )
{
	assignAutomatableModel( model, true );
}



void AutomationTrack::assignAutomatableModel( AutomatableModel* model, bool journal )
{
	if( m_automatableModel == model )
	{
		m_pendingAutomatableModelId.reset();
		return;
	}

	const bool shouldJournal = journal && isJournalling()
		&& Engine::projectJournal() != nullptr
		&& Engine::projectJournal()->isJournalling();
	if( shouldJournal )
	{
		addJournalCheckPoint();
	}

	if( m_automatableModel != nullptr )
	{
		disconnect( m_automatableModel.data(), nullptr, this, nullptr );
	}

	m_automatableModel = model;
	m_pendingAutomatableModelId.reset();

	if( model != nullptr )
	{
		connect( model, &AutomatableModel::destroyed,
				this, &AutomationTrack::automatableModelDestroyed,
				Qt::DirectConnection );
	}

	if( shouldJournal )
	{
		if( auto* song = Engine::getSong() ) { song->setModified(); }
	}

	emit dataChanged();
}



void AutomationTrack::automatableModelDestroyed( jo_id_t id )
{
	m_automatableModel = nullptr;
	m_pendingAutomatableModelId = id;
	emit dataChanged();
}

bool AutomationTrack::play( const TimePos & time_start, const f_cnt_t _frames,
							const f_cnt_t _frame_base, int _clip_num )
{
	return false;
}




gui::TrackView* AutomationTrack::createView( gui::TrackContainerView* tcv )
{
	return new gui::AutomationTrackView( this, tcv );
}




Clip* AutomationTrack::createClip(const TimePos & pos)
{
	auto p = new AutomationClip(this);
	p->movePosition(pos);
	return p;
}




void AutomationTrack::saveTrackSpecificSettings(QDomDocument& doc, QDomElement& _this, bool presetMode)
{
	AutomatableModel* model = automatableModel();
	if( model != nullptr )
	{
		_this.setAttribute( "automatableModelId",
			QString::number( ProjectJournal::idToSave( model->id() ) ) );
	}
	else if( m_pendingAutomatableModelId.has_value() )
	{
		// Keep the reference alive across a save while the target is only
		// temporarily unavailable (e.g. a plugin being reloaded).
		_this.setAttribute( "automatableModelId", QString::number(
			ProjectJournal::idToSave( *m_pendingAutomatableModelId ) ) );
	}
}




void AutomationTrack::loadTrackSpecificSettings( const QDomElement & _this )
{
	// just in case something somehow wrent wrong...
	if( type() == Type::HiddenAutomation )
	{
		setMuted( false );
	}

	assignAutomatableModel( nullptr, false );

	if( _this.hasAttribute( "automatableModelId" ) )
	{
		m_pendingAutomatableModelId = static_cast<jo_id_t>(
			_this.attribute( "automatableModelId" ).toUInt() );
		// Try to resolve immediately; otherwise firstObject()/playback retries.
		automatableModel();
	}
}


} // namespace mxm
