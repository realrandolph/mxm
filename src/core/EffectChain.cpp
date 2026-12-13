/*
 * EffectChain.cpp - class for processing and effects chain
 *
 * Copyright (c) 2006-2008 Danny McRae <khjklujn/at/users.sourceforge.net>
 * Copyright (c) 2008-2009 Tobias Doerffel <tobydox/at/users.sourceforge.net>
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

#include "EffectChain.h"

#include <algorithm>
#include <QDomElement>
#include <cassert>

#include "AudioBuffer.h"
#include "Effect.h"
#include "DummyEffect.h"
#include "Mixer.h"

namespace mxm
{

namespace
{
void refreshPluginBusRoutes()
{
	if (auto* mixer = Engine::mixer()) { mixer->refreshPluginBusRoutes(); }
}
} // namespace


EffectChain::EffectChain( Model * _parent ) :
	Model( _parent ),
	SerializingObject(),
	m_enabledModel( false, nullptr, tr( "Effects enabled" ) )
{
	connect(&m_enabledModel, &BoolModel::dataChanged, this, []
	{
		if (auto* mixer = Engine::mixer()) { mixer->requestLatencyRecalculation(); }
	});
}




EffectChain::~EffectChain()
{
	clear();
}




void EffectChain::saveSettings( QDomDocument & _doc, QDomElement & _this )
{
	m_enabledModel.saveSettings( _doc, _this, "enabled" );
	_this.setAttribute("numofeffects", static_cast<int>(m_effects.size()));

	for( Effect* effect : m_effects)
	{
		if (auto dummy = dynamic_cast<DummyEffect*>(effect)) { _this.appendChild(dummy->originalPluginData()); }
		else
		{
			QDomElement ef = effect->saveState( _doc, _this );
			ef.setAttribute( "name", QString::fromUtf8( effect->descriptor()->name ) );
			ef.appendChild( effect->key().saveXML( _doc ) );
		}
	}
}




void EffectChain::loadSettings( const QDomElement & _this )
{
	clear();

	// TODO This method should probably also lock the audio engine

	m_enabledModel.loadSettings( _this, "enabled" );

	const int plugin_cnt = _this.attribute( "numofeffects" ).toInt();

	QDomNode node = _this.firstChild();
	int fx_loaded = 0;
	while( !node.isNull() && fx_loaded < plugin_cnt )
	{
		if( node.isElement() && node.nodeName() == "effect" )
		{
			QDomElement effectData = node.toElement();

			const QString name = effectData.attribute( "name" );
			EffectKey key( effectData.elementsByTagName( "key" ).item( 0 ).toElement() );

			Effect* e = Effect::instantiate( name.toUtf8(), this, &key );

			if( e != nullptr && e->isOkay() && e->nodeName() == node.nodeName() )
			{
				e->restoreState( effectData );
			}
			else
			{
				delete e;
				e = new DummyEffect( parentModel(), effectData );
			}

			m_effects.push_back( e );
			++fx_loaded;
		}
		node = node.nextSibling();
	}

	refreshPluginBusRoutes();
	emit dataChanged();
}




void EffectChain::appendEffect( Effect * _effect )
{
	Engine::audioEngine()->requestChangeInModel();
	m_effects.push_back(_effect);
	Engine::audioEngine()->doneChangeInModel();

	m_enabledModel.setValue( true );

	emit dataChanged();
	refreshPluginBusRoutes();
}




void EffectChain::removeEffect( Effect * _effect )
{
	Engine::audioEngine()->requestChangeInModel();

	auto found = std::find(m_effects.begin(), m_effects.end(), _effect);
	if( found == m_effects.end() )
	{
		Engine::audioEngine()->doneChangeInModel();
		return;
	}
	m_effects.erase( found );

	Engine::audioEngine()->doneChangeInModel();

	if (m_effects.empty())
	{
		m_enabledModel.setValue( false );
	}

	emit dataChanged();
	refreshPluginBusRoutes();
}




void EffectChain::moveDown( Effect * _effect )
{
	if (_effect != m_effects.back())
	{
		auto it = std::find(m_effects.begin(), m_effects.end(), _effect);
		assert(it != m_effects.end());
		std::swap(*std::next(it), *it);
		refreshPluginBusRoutes();
	}
}




void EffectChain::moveUp( Effect * _effect )
{
	if (_effect != m_effects.front())
	{
		auto it = std::find(m_effects.begin(), m_effects.end(), _effect);
		assert(it != m_effects.end());
		std::swap(*std::prev(it), *it);
		refreshPluginBusRoutes();
	}
}




auto EffectChain::latencySamples() const -> f_cnt_t
{
	if (!isEnabled()) { return 0; }
	f_cnt_t total = 0;
	for (const Effect* effect : m_effects)
	{
		if (effect) { total += effect->effectiveLatencySamples(); }
	}
	return total;
}

auto EffectChain::effectLatencyPrefix(const Effect* target) const -> f_cnt_t
{
	if (!isEnabled() || !target) { return 0; }
	f_cnt_t total = 0;
	for (const Effect* effect : m_effects)
	{
		if (effect == target) { break; }
		if (effect) { total += effect->effectiveLatencySamples(); }
	}
	return total;
}

void EffectChain::prepareLatencyCompensation(const AudioChannelLayout& layout)
{
	const auto zeroLayout = AudioChannelLayout{};
	for (Effect* effect : m_effects)
	{
		if (!effect) { continue; }
		effect->prepareLatencyCompensation(isEnabled() ? layout : zeroLayout);
	}
}

void EffectChain::resetLatencyCompensation()
{
	for (Effect* effect : m_effects)
	{
		if (effect) { effect->resetLatencyCompensation(); }
	}
}

bool EffectChain::processAudioBuffer(AudioBuffer& buffer, const AudioChannelLayout& layout)
{
	if (!m_enabledModel.value() || m_effects.empty())
	{
		return false;
	}

	const bool foldMono = layout.channels() == 1 && buffer.totalChannels() >= DEFAULT_CHANNELS;
	if (foldMono)
	{
		// Duplicate mono into the stereo pair so stereo-only effects receive both sides.
		std::copy_n(buffer.buffer(0).data(), buffer.frames(), buffer.buffer(1).data());
		buffer.updateAllSilenceFlags();
	}

	bool moreEffects = false;
	for (Effect* effect : m_effects)
	{
		moreEffects |= effect->processAudioBuffer(buffer, layout);
	}

	if (foldMono)
	{
		auto* mono = buffer.buffer(0).data();
		const auto* side = buffer.buffer(1).data();
		for (f_cnt_t frame = 0; frame < buffer.frames(); ++frame)
		{
			mono[frame] = 0.5f * (mono[frame] + side[frame]);
		}
		buffer.silenceChannels(0b10, 2);
	}

	return moreEffects;
}




void EffectChain::clear()
{
	emit aboutToClear();

	Engine::audioEngine()->requestChangeInModel();

	while (m_effects.size())
	{
		auto e = m_effects[m_effects.size() - 1];
		m_effects.pop_back();
		delete e;
	}

	Engine::audioEngine()->doneChangeInModel();

	m_enabledModel.setValue( false );
	refreshPluginBusRoutes();
}

} // namespace mxm
