/*
 * LadspaManager.h - declaration of class LadspaManager
 *                    a class to manage loading and instantiation
 *                    of ladspa plugins
 *
 * Copyright (c) 2005-2008 Danny McRae <khjklujn@netscape.net>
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

#ifndef MXM_LADSPA_MANAGER_H
#define MXM_LADSPA_MANAGER_H

#include <ladspa.h>

#include <QMap>
#include <QPair>
#include <QString>
#include <QStringList>


#include "mxm_export.h"
#include "MxmTypes.h"


namespace mxm
{

const float NOHINT = -99342.2243f;

using ladspa_key_t = QPair<QString, QString>;
using sortable_plugin_t = QPair<QString, ladspa_key_t>;
using l_sortable_plugin_t = QList<sortable_plugin_t>;
using l_ladspa_key_t = QList<ladspa_key_t>;

/* LadspaManager provides a database of LADSPA plug-ins.  Upon instantiation,
it loads all of the plug-ins found in the LADSPA_PATH environmental variable
and stores their access descriptors according in a dictionary keyed on
the filename the plug-in was loaded from and the label of the plug-in.

The can be retrieved by using ladspa_key_t.  For example, to get the
"Phase Modulated Voice" plug-in from the cmt library, you would perform the
calls using:

	ladspa_key_t key( "cmt.so", "phasemod" )

as the plug-in key. */

enum class LadspaPluginType
{
	Source,
	Transfer,
	Valid,
	Invalid,
	Sink,
	Other
};

struct LadspaManagerDescription
{
	LADSPA_Descriptor_Function descriptorFunction;
	uint32_t index;
	LadspaPluginType type;
	uint16_t inputChannels;
	uint16_t outputChannels;
};

class MXM_EXPORT LadspaManager
{
public:

	LadspaManager();
	virtual ~LadspaManager();

	l_sortable_plugin_t getSortedPlugins();
	LadspaManagerDescription * getDescription( const ladspa_key_t &
								_plugin );

	/* Indicates that the plugin has a real-time dependency
	(e.g. listens to a MIDI device) and so its output must not
	be cached or subject to significant latency. */
	bool  hasRealTimeDependency( const ladspa_key_t & _plugin );

	/* Indicates that the plugin may cease to work correctly if the
	host elects to use the same data location for both input and output
	(see connectPort). */
	bool  isInplaceBroken( const ladspa_key_t & _plugin );

	/* Indicates that the plugin is capable of running not only in a
	conventional host but also in a 'hard real-time' environment. */
	bool  isRealTimeCapable( const ladspa_key_t & _plugin );

	/* Returns the name of the plug-in */
	QString  getName( const ladspa_key_t & _plugin );

	/* Returns the the plug-in's author */
	QString  getMaker( const ladspa_key_t & _plugin );

	/* Returns the copyright for the plug-in */
	QString  getCopyright( const ladspa_key_t & _plugin );

  	/* This indicates the number of ports (input AND output) present on
	the plugin. */
	uint32_t  getPortCount( const ladspa_key_t & _plugin );


	/* Indicates that the port is an input. */
	bool  isPortInput( const ladspa_key_t & _plugin, uint32_t _port );

	/* Indicates that the port is an output. */
	bool  isPortOutput( const ladspa_key_t & _plugin, uint32_t _port );

	/* Indicates that the port is an audio. */
	bool  isPortAudio( const ladspa_key_t & _plugin, uint32_t _port );

	bool  areHintsSampleRateDependent( const ladspa_key_t & _plugin,
								uint32_t _port );
	float  getLowerBound( const ladspa_key_t & _plugin, uint32_t _port );
	float  getUpperBound( const ladspa_key_t & _plugin, uint32_t _port );
	bool  isPortToggled( const ladspa_key_t & _plugin, uint32_t _port );
	float  getDefaultSetting( const ladspa_key_t & _plugin, uint32_t _port );
	bool  isLogarithmic( const ladspa_key_t & _plugin, uint32_t _port );
	bool  isInteger( const ladspa_key_t & _plugin, uint32_t _port );

	/* Returns the name of the port. */
	QString  getPortName( const ladspa_key_t & _plugin, uint32_t _port );

	/* Returns a pointer to the plug-in's descriptor from which control
	of the plug-in is accessible */
	const LADSPA_Descriptor *  getDescriptor(
						const ladspa_key_t & _plugin );

	// Descriptor-level port helpers shared by the manager and bridge adapter.
	static int  audioPortCount( const LADSPA_Descriptor * descriptor, bool input );
	static bool  isPortSampleRateDependent( const LADSPA_Descriptor * descriptor, uint32_t port );
	static float  lowerBound( const LADSPA_Descriptor * descriptor, uint32_t port );
	static float  upperBound( const LADSPA_Descriptor * descriptor, uint32_t port );
	static bool  isPortToggled( const LADSPA_Descriptor * descriptor, uint32_t port );
	static float  defaultSetting( const LADSPA_Descriptor * descriptor, uint32_t port );
	static bool  isPortLogarithmic( const LADSPA_Descriptor * descriptor, uint32_t port );
	static bool  isPortInteger( const LADSPA_Descriptor * descriptor, uint32_t port );
	static bool  isPortEnum( const LADSPA_Descriptor * descriptor, uint32_t port );

private:
	void  addPlugins( LADSPA_Descriptor_Function _descriptor_func,
						const QString & _file );
	static uint16_t  getPluginInputs( const LADSPA_Descriptor * _descriptor );
	static uint16_t  getPluginOutputs( const LADSPA_Descriptor * _descriptor );

	const LADSPA_PortDescriptor* getPortDescriptor( const ladspa_key_t& _plugin,
													uint32_t _port );

	using LadspaManagerMapType = QMap<ladspa_key_t, LadspaManagerDescription*>;
	LadspaManagerMapType m_ladspaManagerMap;
	l_sortable_plugin_t m_sortedPlugins;

} ;


} // namespace mxm

#endif // MXM_LADSPA_MANAGER_H
