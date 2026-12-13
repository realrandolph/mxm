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

#include <QAction>
#include <QDomDocument>
#include <QDomElement>
#include <QMenu>
#include <QPushButton>
#include <QStringList>

#include "MxmPluginBridge.h"
#include "Vst2Plugin.h"
#include "VstEffect.h"
#include "embed.h"
#include "VstEffectControlDialog.h"
#include "VstPlugin.h"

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

	m_vstGuiVisible = _this.attribute( "guivisible", "1" ).toInt() != 0;

	// Projects saved before the bridge stored the plugin state as direct
	// attributes and parameter automation as direct <paramN> children.
	// Restore both before the bridge syncs its models.
	const bool bridged = !_this.firstChildElement( "state" ).isNull();
	QDomElement source = _this;
	QDomDocument legacy;
	if( !bridged )
	{
		if( auto* plugin = m_effect->vst2Plugin() )
		{
			plugin->loadLegacySettings( _this );
		}
		QDomElement models = legacyVst2ParameterModels( _this, legacy );
		if( !models.isNull() )
		{
			auto root = legacy.createElement( "legacy" );
			legacy.appendChild( root );
			root.appendChild( models );
			source = root;
		}
	}
	m_effect->bridge()->loadSettings( source );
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
	auto dialog = new gui::VstEffectControlDialog( this );
	dialog->togglePluginUI( m_vstGuiVisible );
	return dialog;
}




void VstEffectControls::updateMenu()
{
	VstPlugin* plugin = m_effect->vstPlugin();
	if( plugin == nullptr || m_selPresetButton == nullptr )
	{
		return;
	}

	plugin->loadProgramNames();
	const QStringList programs = plugin->allProgramNames().split( "|" );
	QMenu* menu = m_selPresetButton->menu();
	menu->clear();

	for( int i = 0; i < programs.size(); ++i )
	{
		auto* action = new QAction( this );
		connect( action, SIGNAL( triggered() ), this, SLOT( selPreset() ) );
		action->setText( QString( "%1. %2" )
			.arg( QString::number( i + 1 ), programs.at( i ) ) );
		action->setData( i );
		action->setIcon( embed::getIconPixmap(
			i == m_lastPosInMenu ? "sample_file" : "edit_copy", 16, 16 ) );
		menu->addAction( action );
	}
}




void VstEffectControls::openPreset()
{
	if( VstPlugin* plugin = m_effect->vstPlugin() )
	{
		plugin->openPreset();
	}
}




void VstEffectControls::savePreset()
{
	if( VstPlugin* plugin = m_effect->vstPlugin() )
	{
		plugin->savePreset();
	}
}




void VstEffectControls::rollPreset()
{
	if( VstPlugin* plugin = m_effect->vstPlugin() )
	{
		plugin->rotateProgram( 1 );
	}
}




void VstEffectControls::rolrPreset()
{
	if( VstPlugin* plugin = m_effect->vstPlugin() )
	{
		plugin->rotateProgram( -1 );
	}
}




void VstEffectControls::selPreset()
{
	auto* action = qobject_cast<QAction*>( sender() );
	if( action == nullptr )
	{
		return;
	}
	if( VstPlugin* plugin = m_effect->vstPlugin() )
	{
		m_lastPosInMenu = action->data().toInt();
		plugin->setProgram( m_lastPosInMenu );
	}
}

} // namespace mxm
