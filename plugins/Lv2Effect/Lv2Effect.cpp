/*
 * Lv2Effect.cpp - implementation of LV2 effect
 *
 * Copyright (c) 2018-2023 Johannes Lorenz <jlsf2013$users.sourceforge.net, $=@>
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

#include "Lv2Effect.h"

#include <QDebug>

#include "AudioChannelBuffer.h"
#include "Engine.h"
#include "Lv2SubPluginFeatures.h"
#include "Mixer.h"
#include "MxmPluginBridge.h"

#include "embed.h"
#include "plugin_export.h"


namespace mxm
{


extern "C"
{

Plugin::Descriptor PLUGIN_EXPORT lv2effect_plugin_descriptor =
{
	MXM_STRINGIFY(PLUGIN_NAME),
	"LV2",
	QT_TRANSLATE_NOOP("PluginBrowser",
		"plugin for using arbitrary LV2-effects inside MXM."),
	"Johannes Lorenz <jlsf2013$$$users.sourceforge.net, $$$=@>",
	0x0100,
	Plugin::Type::Effect,
	new PluginPixmapLoader("logo"),
	nullptr,
	new Lv2SubPluginFeatures(Plugin::Type::Effect)
};

}




Lv2Effect::Lv2Effect(Model* parent, const Descriptor::SubPluginFeatures::Key *key) :
	Effect(&lv2effect_plugin_descriptor, parent, key),
	m_controls(this, key->attributes["uri"])
{
	m_bridge = m_controls.createBridge(this);
	if (m_bridge)
	{
		m_bridge->init();
		setDontRun(!m_bridge->isValid());
	}
	else
	{
		setDontRun(true);
	}

	m_controls.setReloadCallback([this]()
	{
		if (m_bridge) { m_bridge->refresh(); }
	});
	connect(&m_controls, &Lv2FxControls::modelChanged, this, [this]()
	{
		if (auto* mixer = Engine::mixer()) { mixer->refreshPluginBusRoutes(); }
	});
}

Lv2Effect::~Lv2Effect() = default;




bool Lv2Effect::processAudioBufferImpl(AudioBuffer& inOut,
	const AudioChannelLayout& layout, ProcessStatus& status)
{
	// #3261 - if w < 0, bash w := 0, d := 1
	const bool corrupt = wetLevel() < 0;
	return processPluginBridge(inOut, layout, status,
		corrupt ? 0.0f : wetLevel(), corrupt ? 1.0f : dryLevel());
}




extern "C"
{

// necessary for getting instance out of shared lib
PLUGIN_EXPORT Plugin *mxm_plugin_main(Model *_parent, void *_data)
{
	using KeyType = Plugin::Descriptor::SubPluginFeatures::Key;
	try {
		return new Lv2Effect(_parent, static_cast<const KeyType*>(_data));
	} catch (const std::runtime_error& e) {
		qCritical() << e.what();
		return nullptr;
	}
}

}


} // namespace mxm
