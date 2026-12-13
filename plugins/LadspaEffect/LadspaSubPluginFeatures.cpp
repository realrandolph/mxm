/*
 * LadspaSubPluginFeatures.cpp - derivation from
 *                               Plugin::Descriptor::SubPluginFeatures for
 *                               hosting LADSPA-plugins
 *
 * Copyright (c) 2006-2007 Danny McRae <khjklujn/at/users.sourceforge.net>
 * Copyright (c) 2006-2014 Tobias Doerffel <tobydox/at/users.sourceforge.net>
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

#include <QHBoxLayout>
#include <QLabel>

#include "LadspaSubPluginFeatures.h"

#include "Engine.h"
#include "Ladspa2MXM.h"
#include "LadspaBase.h"
#include "LadspaBridge.h"

namespace mxm
{


LadspaSubPluginFeatures::LadspaSubPluginFeatures( Plugin::Type _type ) :
	SubPluginFeatures( _type )
{
}




QString LadspaSubPluginFeatures::displayName(const Plugin::Descriptor::SubPluginFeatures::Key &k) const
{
	const ladspa_key_t & lkey = subPluginKeyToLadspaKey(&k);
	Ladspa2MXM * lm = Engine::getLADSPAManager();
	return lm->getName(lkey);
}




void LadspaSubPluginFeatures::fillDescriptionWidget( QWidget * _parent,
													const Key * _key  ) const
{
	const ladspa_key_t & lkey = subPluginKeyToLadspaKey( _key );
	Ladspa2MXM * lm = Engine::getLADSPAManager();
	const auto ldesc = lm->getDescription(lkey);
	const auto* descriptor = lm->getDescriptor(lkey);
	const int inputChannels = descriptor
		? LadspaBridge::audioPortCount(descriptor, true)
		: (ldesc ? ldesc->inputChannels : 0);
	const int outputChannels = descriptor
		? LadspaBridge::audioPortCount(descriptor, false)
		: (ldesc ? ldesc->outputChannels : 0);

	// HACK: Markup inside translation strings due to RTL not being handled correctly.
	// Move the markup out of the translation strings and into the QString template as soon as RTL layout works properly
	auto labelText = QString{
		"<p>%1%2</p>" // Name
		"<p>%3<code>%4</code></p>" // File
		"<p>%5%6</p>" // Author
		"<p>%7%8</p>" // Copyright
		"<p>%9%10</p>" // Channels
	}.arg(
		QWidget::tr("<b>Name: </b>"), lm->getName(lkey),
		QWidget::tr("<b>File: </b>"), lkey.first,
		QWidget::tr("<b>Author: </b>"), lm->getMaker(lkey).replace(" at ", "@").replace(" dot ", ".").toHtmlEscaped(),
		QWidget::tr("<b>Copyright: </b>"), lm->getCopyright(lkey),
		QWidget::tr("<b>Channels: </b>"), QWidget::tr("%1 in, %2 out").arg(inputChannels).arg(outputChannels)
	);

	if (lm->hasRealTimeDependency(lkey))
	{
		labelText += QString{"<p>%1%2</p>"}.arg(
			QWidget::tr("<b>Real-time Dependency: </b>"),
			QWidget::tr("This plugin has a real-time dependency (e.g. listens to a MIDI device) so its output must "
				"not be cached or subject to significant latency.")
		);
	}

	if (!lm->isRealTimeCapable(lkey))
	{
		labelText += QString{"<p>%1%2</p>"}.arg(
			QWidget::tr("<b>Not Real-time Capable: </b>"),
			QWidget::tr("This plugin is not suitable for use in a &lsquo;hard real-time&rsquo; environment.")
		);
	}

	auto label = new QLabel(labelText, _parent);
	label->setWordWrap(true);
}




void LadspaSubPluginFeatures::listSubPluginKeys(
						const Plugin::Descriptor * _desc, KeyList & _kl ) const
{
	Ladspa2MXM * lm = Engine::getLADSPAManager();

	// LADSPA has no plugin category metadata. Classify by the actual audio
	// ports, not by whether a port name happens to contain "IN"/"OUT": many
	// plugins use names such as "Left", "Right" or "Sidechain".
	const l_sortable_plugin_t plugins = lm->getSortedPlugins();
	for( l_sortable_plugin_t::const_iterator it = plugins.begin();
						it != plugins.end(); ++it )
	{
		const auto* descriptor = lm->getDescriptor((*it).second);
		if (!descriptor || !descriptor->run || !descriptor->instantiate)
		{
			continue;
		}

		const int inputs = LadspaBridge::audioPortCount(descriptor, true);
		const int outputs = LadspaBridge::audioPortCount(descriptor, false);

		const bool wanted = m_type == Plugin::Type::Instrument
			? inputs == 0 && outputs > 0
			: m_type == Plugin::Type::Effect
			? LadspaBridge::isEffect(descriptor)
			: m_type == Plugin::Type::Tool
			? inputs > 0 && outputs == 0
			: inputs == 0 && outputs == 0;
		if (wanted)
		{
			_kl.push_back( ladspaKeyToSubPluginKey( _desc, ( *it ).first,
				( *it ).second ) );
		}
	}
}




ladspa_key_t LadspaSubPluginFeatures::subPluginKeyToLadspaKey(
							const Key * _key )
{
	QString file = _key->attributes["file"];
	return(ladspa_key_t(file.remove(QRegularExpression("\\.so$")).remove(QRegularExpression("\\.dll$")) +
#if defined(MXM_BUILD_WIN32) || defined(MXM_BUILD_CYGWIN)
						".dll"
#else
						".so"
#endif
					, _key->attributes["plugin"] ) );
}


} // namespace mxm
