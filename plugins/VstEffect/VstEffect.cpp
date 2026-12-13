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

#include "AudioChannelBuffer.h"
#include "Engine.h"
#include "GuiApplication.h"
#include "Mixer.h"
#include "MxmPluginBridge.h"
#include "TextFloat.h"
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
	setDisplayName( _key->attributes["file"].section( ".dll", 0, 0 ).isEmpty()
		? _key->name : _key->attributes["file"].section( ".dll", 0, 0 ) );

	setDontRun(!loaded);
}




VstEffect::~VstEffect() = default;




bool VstEffect::openPlugin(const QString& plugin)
{
	gui::TextFloat* tf = nullptr;
	if( gui::getGUI() != nullptr )
	{
		tf = gui::TextFloat::displayMessage(
			VstPlugin::tr( "Loading plugin" ),
			VstPlugin::tr( "Please wait while loading VST plugin..." ),
				PLUGIN_NAME::getIconPixmap( "logo", 24, 24 ), 0 );
	}

	m_plugin = QSharedPointer<VstPlugin>(new VstPlugin(plugin));
	if( m_plugin->failed() )
	{
		m_plugin.clear();
		delete tf;
		collectErrorForUI(VstPlugin::tr("The VST plugin %1 could not be loaded.").arg(plugin));
		return false;
	}

	m_bridge = std::make_unique<MxmPluginBridge>(this,
		std::make_unique<Vst2Plugin>(m_plugin));
	m_vst2 = static_cast<Vst2Plugin*>(m_bridge->plugin());
	m_bridge->init();

	delete tf;
	return m_bridge->isValid();
}




Effect::ProcessStatus VstEffect::processImpl(SampleFrame* /*buf*/, const f_cnt_t /*frames*/)
{
	// Bridge effects always run through processAudioBufferImpl with an explicit
	// channel layout. This override only satisfies the base class.
	return ProcessStatus::ContinueIfNotQuiet;
}




bool VstEffect::processAudioBufferImpl(AudioBuffer& inOut,
	const AudioChannelLayout& layout, ProcessStatus& status)
{
	if (!m_bridge || !m_bridge->isValid() || m_bridge->audioOutputBus().empty())
	{
		return false;
	}

	const auto buffers = logicalBuffers(inOut, layout);
	if (buffers.empty()) { return false; }

	const f_cnt_t frames = inOut.frames();
	m_bridge->copyBuffersFromLmms(buffers, layout, frames);

	if (auto* mixer = Engine::mixer())
	{
		for (const PluginBusRoute& route : pluginBusRoutes().routes())
		{
			if (route.direction != bridge::BusDirection::Input
				|| !route.active || route.busIndex < 0)
			{
				continue;
			}
			AudioChannelLayout sourceLayout;
			const auto source = mixer->channelBuffer(route.channel, sourceLayout);
			m_bridge->copyBuffersFromLmms(source, sourceLayout, frames,
				route.busIndex, route.mapping, route.amount);
		}
	}

	m_bridge->run(frames);
	m_bridge->mixBuffersToLmms(buffers, layout, frames, wetLevel(), dryLevel());

	status = ProcessStatus::ContinueIfNotQuiet;
	return true;
}




auto VstEffect::pluginBridge() -> MxmPluginBridge*
{
	return m_bridge.get();
}

auto VstEffect::pluginBridge() const -> const MxmPluginBridge*
{
	return m_bridge.get();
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
