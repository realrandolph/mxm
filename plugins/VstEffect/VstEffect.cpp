/*
 * VstEffect.cpp - class for handling VST effect plugins
 *
 * Copyright (c) 2006-2014 Tobias Doerffel <tobydox/at/users.sourceforge.net>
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

#include "VstEffect.h"

#include <QFileInfo>

#include "MxmPluginBridge.h"
#include "Vst2Plugin.h"
#include "VstPlugin.h"
#include "VstSubPluginFeatures.h"
#include "embed.h"
#include "plugin_export.h"

namespace mxm
{

extern "C"
{

Plugin::Descriptor PLUGIN_EXPORT vsteffect_plugin_descriptor =
{
	MXM_STRINGIFY( PLUGIN_NAME ),
	"VST",
	QT_TRANSLATE_NOOP( "PluginBrowser",
				"plugin for using arbitrary VST effects inside MXM." ),
	"Tobias Doerffel <tobydox/at/users.sf.net>",
	0x0200,
	Plugin::Type::Effect,
	new PluginPixmapLoader("logo"),
	nullptr,
	new VstSubPluginFeatures( Plugin::Type::Effect )
} ;

}


VstEffect::VstEffect( Model * _parent,
			const Descriptor::SubPluginFeatures::Key * _key ) :
	Effect( &vsteffect_plugin_descriptor, _parent, _key ),
	m_vstControls( this )
{
	bool loaded = false;
	if( !_key->attributes["file"].isEmpty() )
	{
		loaded = openPlugin(_key->attributes["file"]);
	}
	QString displayName = _key->name.trimmed();
	if( displayName.isEmpty() )
	{
		displayName = QFileInfo( _key->attributes.value( QStringLiteral("file") ) )
			.completeBaseName();
	}
	if( displayName.isEmpty() )
	{
		displayName = QStringLiteral( "VST" );
	}
	setDisplayName( displayName );

	setDontRun(!loaded);
}




VstEffect::~VstEffect() = default;




bool VstEffect::openPlugin(const QString& plugin)
{
	Vst2LoadOptions options;
	options.title = VstPlugin::tr( "Loading plugin" );
	options.message = VstPlugin::tr( "Please wait while loading VST plugin..." );
	options.guiThreadOnly = false;
	options.keepInvalidBridge = true;
	options.reportInvalidBridgeError = false;
	return loadVst2Bridge( this, plugin, m_bridge, m_vst2, options )
		== Vst2LoadStatus::Loaded;
}




extern "C"
{

// necessary for getting instance out of shared lib
PLUGIN_EXPORT Plugin * mxm_plugin_main( Model * _parent, void * _data )
{
	return new VstEffect( _parent,
		static_cast<const Plugin::Descriptor::SubPluginFeatures::Key *>(
								_data ) );
}

}


} // namespace mxm
