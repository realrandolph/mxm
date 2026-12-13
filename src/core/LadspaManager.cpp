/*
 * LadspaManager.cpp - a class to manage loading and instantiation
 *                      of ladspa plugins
 *
 * Copyright (c) 2005-2008 Danny McRae <khjklujn@netscape.net>
 * Copyright (c) 2011-2014 Tobias Doerffel <tobydox/at/users.sourceforge.net>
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
#include <QDebug>
#include <QDir>
#include <QLibrary>
#include <QList>
#include <QRegularExpression>

#include <cmath>

#include "ConfigManager.h"
#include "LadspaManager.h"
#include "PluginFactory.h"
#include "mxm_constants.h"


namespace mxm
{


LadspaManager::LadspaManager()
{
	// Make sure plugin search paths are set up
	PluginFactory::setupSearchPaths();

	QList<QRegularExpression> excludePatterns = PluginFactory::getExcludePatterns("MXM_EXCLUDE_LADSPA");

	QStringList ladspaDirectories = QString( getenv( "LADSPA_PATH" ) ).
								split( LADSPA_PATH_SEPERATOR );
	ladspaDirectories += ConfigManager::inst()->ladspaDir().split( ',' );

	ladspaDirectories.push_back( "plugins:ladspa" );
#ifndef MXM_BUILD_WIN32
	ladspaDirectories.push_back( qApp->applicationDirPath() + '/' + LIB_DIR + "ladspa" );
	ladspaDirectories.push_back( "/usr/lib/ladspa" );
	ladspaDirectories.push_back( "/usr/lib64/ladspa" );
	ladspaDirectories.push_back( "/usr/local/lib/ladspa" );
	ladspaDirectories.push_back( "/usr/local/lib64/ladspa" );
	ladspaDirectories.push_back( "/Library/Audio/Plug-Ins/LADSPA" );
#endif

	for (const auto& ladspaDirectory : ladspaDirectories)
	{
		// Skip empty entries as QDir will interpret it as the working directory
		if (ladspaDirectory.isEmpty()) { continue; }
		QDir directory(ladspaDirectory);
		QFileInfoList list = directory.entryInfoList();
		for (const auto& f : list)
		{
			bool exclude = false;
			for (const auto& pattern : excludePatterns) {
				if (pattern.match(f.filePath()).hasMatch()) {
					exclude = true;
					break;
				}
			}

			if (exclude || !f.isFile() || f.fileName().right(3).toLower() !=
#if defined(MXM_BUILD_WIN32) || defined(MXM_BUILD_CYGWIN)
													"dll"
#else
				 									".so"
#endif
								)
			{
				continue;
			}

			QLibrary plugin_lib( f.absoluteFilePath() );

			if( plugin_lib.load() == true )
			{
				auto descriptorFunction = (LADSPA_Descriptor_Function)plugin_lib.resolve("ladspa_descriptor");
				if( descriptorFunction != nullptr )
				{
					addPlugins( descriptorFunction,
							f.fileName() );
				}
			}
			else
			{
				qWarning() << plugin_lib.errorString();
			}
		}
	}
	
	l_ladspa_key_t keys = m_ladspaManagerMap.keys();
	for (const auto& key : keys)
	{
		m_sortedPlugins.append(qMakePair(getName(key), key));
	}
	std::sort( m_sortedPlugins.begin(), m_sortedPlugins.end() );
}




LadspaManager::~LadspaManager()
{
	for( LadspaManagerMapType::iterator it = m_ladspaManagerMap.begin();
					it != m_ladspaManagerMap.end(); ++it )
	{
		delete it.value();
	}
}




LadspaManagerDescription * LadspaManager::getDescription(
						const ladspa_key_t & _plugin )
{
	auto const it = m_ladspaManagerMap.find(_plugin);
	return it != m_ladspaManagerMap.end() ? *it : nullptr;
}




void LadspaManager::addPlugins(
		LADSPA_Descriptor_Function _descriptor_func,
						const QString & _file )
{
	for (long pluginIndex = 0; const auto descriptor = _descriptor_func(pluginIndex); ++pluginIndex)
	{
		ladspa_key_t key( _file, QString( descriptor->Label ) );
		if( m_ladspaManagerMap.contains( key ) )
		{
			continue;
		}

		auto plugIn = new LadspaManagerDescription;
		plugIn->descriptorFunction = _descriptor_func;
		plugIn->index = pluginIndex;
		plugIn->inputChannels = getPluginInputs( descriptor );
		plugIn->outputChannels = getPluginOutputs( descriptor );

		if( plugIn->inputChannels == 0 && plugIn->outputChannels > 0 )
		{
			plugIn->type = LadspaPluginType::Source;
		}
		else if( plugIn->inputChannels > 0 &&
				       plugIn->outputChannels > 0 )
		{
			plugIn->type = LadspaPluginType::Transfer;
		}
		else if( plugIn->inputChannels > 0 &&
				       plugIn->outputChannels == 0 )
		{
			plugIn->type = LadspaPluginType::Sink;
		}
		else
		{
			plugIn->type = LadspaPluginType::Other;
		}

		m_ladspaManagerMap[key] = plugIn;
	}
}




uint16_t LadspaManager::getPluginInputs(
		const LADSPA_Descriptor * _descriptor )
{
	if( !_descriptor || !_descriptor->PortDescriptors ) { return 0; }

	uint16_t inputs = 0;
	for( unsigned long port = 0; port < _descriptor->PortCount; ++port )
	{
		if( LADSPA_IS_PORT_INPUT( _descriptor->PortDescriptors[port] ) &&
			LADSPA_IS_PORT_AUDIO( _descriptor->PortDescriptors[port] ) )
		{
			++inputs;
		}
	}
	return inputs;
}




uint16_t LadspaManager::getPluginOutputs(
		const LADSPA_Descriptor * _descriptor )
{
	if( !_descriptor || !_descriptor->PortDescriptors ) { return 0; }

	uint16_t outputs = 0;
	for( unsigned long port = 0; port < _descriptor->PortCount; ++port )
	{
		if( LADSPA_IS_PORT_OUTPUT( _descriptor->PortDescriptors[port] ) &&
			LADSPA_IS_PORT_AUDIO( _descriptor->PortDescriptors[port] ) )
		{
			++outputs;
		}
	}
	return outputs;
}

const LADSPA_PortDescriptor* LadspaManager::getPortDescriptor(const ladspa_key_t &_plugin, uint32_t _port)
{
	const LADSPA_Descriptor * descriptor = getDescriptor( _plugin );
	if( descriptor && _port < descriptor->PortCount && descriptor->PortDescriptors )
	{
		return( & descriptor->PortDescriptors[_port] );
	}
	return( nullptr );
}




l_sortable_plugin_t LadspaManager::getSortedPlugins()
{
	return( m_sortedPlugins );
}




bool LadspaManager::hasRealTimeDependency(
					const ladspa_key_t &  _plugin )
{
	const LADSPA_Descriptor * descriptor = getDescriptor( _plugin );
	return( descriptor ? LADSPA_IS_REALTIME( descriptor->Properties )
					   : false );
}




bool LadspaManager::isInplaceBroken( const ladspa_key_t &  _plugin )
{
	const LADSPA_Descriptor * descriptor = getDescriptor( _plugin );
	return( descriptor ? LADSPA_IS_INPLACE_BROKEN( descriptor->Properties )
					   : false );
}




bool LadspaManager::isRealTimeCapable(
					const ladspa_key_t &  _plugin )
{
	const LADSPA_Descriptor * descriptor = getDescriptor( _plugin );
	return( descriptor ? LADSPA_IS_HARD_RT_CAPABLE( descriptor->Properties )
					   : false );
}




QString LadspaManager::getName( const ladspa_key_t & _plugin )
{
	const LADSPA_Descriptor * descriptor = getDescriptor( _plugin );
	return( descriptor ? descriptor->Name : "" );
}




QString LadspaManager::getMaker( const ladspa_key_t & _plugin )
{
	const LADSPA_Descriptor * descriptor = getDescriptor( _plugin );
	return( descriptor ? descriptor->Maker : "" );
}




QString LadspaManager::getCopyright( const ladspa_key_t & _plugin )
{
	const LADSPA_Descriptor * descriptor = getDescriptor( _plugin );
	return( descriptor ? descriptor->Copyright : "" );
}




uint32_t LadspaManager::getPortCount( const ladspa_key_t & _plugin )
{
	const LADSPA_Descriptor * descriptor = getDescriptor( _plugin );
	return( descriptor ? descriptor->PortCount : 0 );
}




bool LadspaManager::isPortInput( const ladspa_key_t & _plugin,
								uint32_t _port )
{
	const auto * descriptor = getPortDescriptor( _plugin, _port );
	return( descriptor && LADSPA_IS_PORT_INPUT( * descriptor ) );
}




bool LadspaManager::isPortOutput( const ladspa_key_t & _plugin,
								uint32_t _port )
{
	const auto * descriptor = getPortDescriptor( _plugin, _port );
	return( descriptor && LADSPA_IS_PORT_OUTPUT( * descriptor ) );
}




bool LadspaManager::isPortAudio( const ladspa_key_t & _plugin,
								uint32_t _port )
{
	const auto * descriptor = getPortDescriptor( _plugin, _port );
	return( descriptor && LADSPA_IS_PORT_AUDIO( * descriptor ) );
}




bool LadspaManager::isPortSampleRateDependent(
	const LADSPA_Descriptor * descriptor, uint32_t port )
{
	if( !descriptor || !descriptor->PortRangeHints || port >= descriptor->PortCount )
	{
		return false;
	}
	return LADSPA_IS_HINT_SAMPLE_RATE( descriptor->PortRangeHints[port].HintDescriptor );
}




float LadspaManager::lowerBound( const LADSPA_Descriptor * descriptor, uint32_t port )
{
	if( !descriptor || !descriptor->PortRangeHints || port >= descriptor->PortCount )
	{
		return NOHINT;
	}
	const auto& hint = descriptor->PortRangeHints[port];
	return LADSPA_IS_HINT_BOUNDED_BELOW( hint.HintDescriptor ) ? hint.LowerBound : NOHINT;
}




float LadspaManager::upperBound( const LADSPA_Descriptor * descriptor, uint32_t port )
{
	if( !descriptor || !descriptor->PortRangeHints || port >= descriptor->PortCount )
	{
		return NOHINT;
	}
	const auto& hint = descriptor->PortRangeHints[port];
	return LADSPA_IS_HINT_BOUNDED_ABOVE( hint.HintDescriptor ) ? hint.UpperBound : NOHINT;
}




bool LadspaManager::isPortToggled( const LADSPA_Descriptor * descriptor, uint32_t port )
{
	if( !descriptor || !descriptor->PortRangeHints || port >= descriptor->PortCount )
	{
		return false;
	}
	return LADSPA_IS_HINT_TOGGLED( descriptor->PortRangeHints[port].HintDescriptor );
}




float LadspaManager::defaultSetting( const LADSPA_Descriptor * descriptor, uint32_t port )
{
	if( !descriptor || !descriptor->PortRangeHints || port >= descriptor->PortCount )
	{
		return NOHINT;
	}
	const auto& hint = descriptor->PortRangeHints[port];
	const auto descriptorBits = hint.HintDescriptor;
	switch( descriptorBits & LADSPA_HINT_DEFAULT_MASK )
	{
	case LADSPA_HINT_DEFAULT_NONE:
		return NOHINT;
	case LADSPA_HINT_DEFAULT_MINIMUM:
		return hint.LowerBound;
	case LADSPA_HINT_DEFAULT_LOW:
		return LADSPA_IS_HINT_LOGARITHMIC( descriptorBits )
			? std::exp( std::log( hint.LowerBound ) * 0.75f
				+ std::log( hint.UpperBound ) * 0.25f )
			: hint.LowerBound * 0.75f + hint.UpperBound * 0.25f;
	case LADSPA_HINT_DEFAULT_MIDDLE:
		return LADSPA_IS_HINT_LOGARITHMIC( descriptorBits )
			? std::sqrt( hint.LowerBound * hint.UpperBound )
			: 0.5f * ( hint.LowerBound + hint.UpperBound );
	case LADSPA_HINT_DEFAULT_HIGH:
		return LADSPA_IS_HINT_LOGARITHMIC( descriptorBits )
			? std::exp( std::log( hint.LowerBound ) * 0.25f
				+ std::log( hint.UpperBound ) * 0.75f )
			: hint.LowerBound * 0.25f + hint.UpperBound * 0.75f;
	case LADSPA_HINT_DEFAULT_MAXIMUM:
		return hint.UpperBound;
	case LADSPA_HINT_DEFAULT_0:
		return 0.0f;
	case LADSPA_HINT_DEFAULT_1:
		return 1.0f;
	case LADSPA_HINT_DEFAULT_100:
		return 100.0f;
	case LADSPA_HINT_DEFAULT_440:
		return 440.0f;
	default:
		return NOHINT;
	}
}




bool LadspaManager::isPortLogarithmic( const LADSPA_Descriptor * descriptor, uint32_t port )
{
	if( !descriptor || !descriptor->PortRangeHints || port >= descriptor->PortCount )
	{
		return false;
	}
	return LADSPA_IS_HINT_LOGARITHMIC( descriptor->PortRangeHints[port].HintDescriptor );
}




bool LadspaManager::isPortInteger( const LADSPA_Descriptor * descriptor, uint32_t port )
{
	if( !descriptor || !descriptor->PortRangeHints || port >= descriptor->PortCount )
	{
		return false;
	}
	return LADSPA_IS_HINT_INTEGER( descriptor->PortRangeHints[port].HintDescriptor );
}




bool LadspaManager::isPortEnum( const LADSPA_Descriptor * descriptor, uint32_t port )
{
	return isPortInteger( descriptor, port ) && isPortToggled( descriptor, port );
}




bool LadspaManager::areHintsSampleRateDependent(
						const ladspa_key_t & _plugin, 
								uint32_t _port )
{
	return isPortSampleRateDependent( getDescriptor( _plugin ), _port );
}




float LadspaManager::getLowerBound( const ladspa_key_t & _plugin,
								uint32_t _port )
{
	return lowerBound( getDescriptor( _plugin ), _port );
}




float LadspaManager::getUpperBound( const ladspa_key_t & _plugin,
									uint32_t _port )
{
	return upperBound( getDescriptor( _plugin ), _port );
}




bool LadspaManager::isPortToggled( const ladspa_key_t & _plugin,
								uint32_t _port )
{
	return isPortToggled( getDescriptor( _plugin ), _port );
}




float LadspaManager::getDefaultSetting( const ladspa_key_t & _plugin,
							uint32_t _port )
{
	return defaultSetting( getDescriptor( _plugin ), _port );
}




bool LadspaManager::isLogarithmic( const ladspa_key_t & _plugin,
								uint32_t _port )
{
	return isPortLogarithmic( getDescriptor( _plugin ), _port );
}




bool LadspaManager::isInteger( const ladspa_key_t & _plugin,
								uint32_t _port )
{
	return isPortInteger( getDescriptor( _plugin ), _port );
}




QString LadspaManager::getPortName( const ladspa_key_t & _plugin,
								uint32_t _port )
{
	const LADSPA_Descriptor * descriptor = getDescriptor( _plugin );
	return( descriptor ? descriptor->PortNames[_port] : QString( "" ) );
}




const LADSPA_Descriptor * LadspaManager::getDescriptor(const ladspa_key_t & _plugin)
{
	auto const it = m_ladspaManagerMap.find(_plugin);
	if (it != m_ladspaManagerMap.end())
	{
		auto const plugin = *it;

		LADSPA_Descriptor_Function descriptorFunction = plugin->descriptorFunction;
		const LADSPA_Descriptor* descriptor = descriptorFunction(plugin->index);

		return descriptor;
	}

	return nullptr;
}


} // namespace mxm
