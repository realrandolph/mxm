/*
 * VstEffectControls.cpp - controls for VST effect plugins
 *
 * Copyright (c) 2008-2014 Tobias Doerffel <tobydox/at/users.sourceforge.net>
 * Copyright (c) 2026 Randolph Nimmer <dolf/at/dolfsdomain.com>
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

#include "VstEffectControls.h"

#include <QDomElement>

#include "MxmPluginBridge.h"
#include "Vst2Plugin.h"
#include "VstEffect.h"
#include "VstEffectControlDialog.h"

namespace mxm
{

VstEffectControls::VstEffectControls( VstEffect * _eff ) :
	EffectControls( _eff ),
	m_effect( _eff )
{
}


void VstEffectControls::loadSettings( const QDomElement & _this )
{
	if( m_effect->bridge() == nullptr )
	{
		return;
	}

	loadVst2BridgeSettings( m_effect->bridge().get(), m_effect->vst2Plugin(), _this );
}


void VstEffectControls::saveSettings( QDomDocument & _doc, QDomElement & _this )
{
	_this.setAttribute( "plugin", m_effect->key().attributes["file"] );
	if( m_effect->bridge() != nullptr )
	{
		m_effect->bridge()->saveSettings( _doc, _this );
	}
}


int VstEffectControls::controlCount()
{
	return m_effect->bridge() != nullptr ? 1 : 0;
}


gui::EffectControlDialog* VstEffectControls::createView()
{
	return new gui::VstEffectControlDialog( this );
}

} // namespace mxm
