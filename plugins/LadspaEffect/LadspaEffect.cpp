/*
 * LadspaEffect.cpp - class for processing LADSPA effects
 *
 * Copyright (c) 2006-2008 Danny McRae <khjklujn/at/users.sourceforge.net>
 * Copyright (c) 2009-2014 Tobias Doerffel <tobydox/at/users.sourceforge.net>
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

#include "LadspaEffect.h"

#include "AudioChannelBuffer.h"
#include "AudioEngine.h"
#include "AutomationClip.h"
#include "DataFile.h"
#include "Engine.h"
#include "Ladspa2MXM.h"
#include "LadspaSubPluginFeatures.h"
#include "Mixer.h"
#include "MxmPluginBridge.h"

#include "embed.h"
#include "plugin_export.h"

namespace mxm
{

extern "C"
{

Plugin::Descriptor PLUGIN_EXPORT ladspaeffect_plugin_descriptor =
{
	MXM_STRINGIFY(PLUGIN_NAME),
	"LADSPA",
	QT_TRANSLATE_NOOP("PluginBrowser",
		"plugin for using arbitrary LADSPA-effects inside MXM."),
	"Danny McRae <khjklujn/at/users.sourceforge.net>",
	0x0100,
	Plugin::Type::Effect,
	new PluginPixmapLoader("logo"),
	nullptr,
	new LadspaSubPluginFeatures(Plugin::Type::Effect)
};

}

LadspaEffect::LadspaEffect(Model* parent,
	const Descriptor::SubPluginFeatures::Key* key)
	: Effect(&ladspaeffect_plugin_descriptor, parent, key)
{
	const auto lkey = LadspaSubPluginFeatures::subPluginKeyToLadspaKey(key);
	auto* manager = Engine::getLADSPAManager();
	if (manager && manager->getDescriptor(lkey))
	{
		setDisplayName(manager->getShortName(lkey));
	}
	else
	{
		collectErrorForUI(tr("Unknown LADSPA plugin %1 requested.").arg(lkey.second));
	}

	auto ladspa = std::make_unique<LadspaBridge>(lkey);
	m_ladspa = ladspa.get();
	m_bridge = std::make_unique<MxmPluginBridge>(this, std::move(ladspa));
	m_bridge->init();

	const bool loaded = m_bridge->isValid();
	if (!loaded)
	{
		collectErrorForUI(tr("The LADSPA plugin could not be loaded: %1")
			.arg(m_ladspa->errorString()));
	}
	setOkay(loaded);
	setDontRun(!loaded);

	m_controls = new LadspaControls(this);
	connect(Engine::audioEngine(), SIGNAL(sampleRateChanged()),
		this, SLOT(changeSampleRate()));
}

LadspaEffect::~LadspaEffect()
{
	delete m_controls;
	m_controls = nullptr;
}

void LadspaEffect::saveSettings(QDomDocument& doc, QDomElement& parent)
{
	Effect::saveSettings(doc, parent);
	if (m_bridge) { m_bridge->saveSettings(doc, parent); }
}

void LadspaEffect::loadSettings(const QDomElement& element)
{
	Effect::loadSettings(element);
	if (m_bridge) { m_bridge->loadSettings(element); }
}

Effect::ProcessStatus LadspaEffect::processImpl(SampleFrame* /*buf*/,
	const f_cnt_t /*frames*/)
{
	// MXM always supplies a channel layout, so LADSPA effects run through
	// processAudioBufferImpl(). This override only satisfies the base class;
	// it deliberately does not implement a second stereo processing path.
	return ProcessStatus::ContinueIfNotQuiet;
}

bool LadspaEffect::processAudioBufferImpl(AudioBuffer& inOut,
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
			if (source.empty()) { continue; }
			m_bridge->copyBuffersFromLmms(source, sourceLayout, frames,
				route.busIndex, route.mapping, route.amount);
		}
	}

	m_bridge->run(frames);
	m_bridge->mixBuffersToLmms(buffers, layout, frames,
		wetLevel(), dryLevel());

	status = ProcessStatus::ContinueIfNotQuiet;
	return true;
}

void LadspaEffect::setControl(int control, LADSPA_Data data)
{
	m_ladspa->setControl(control, data);
}

auto LadspaEffect::processedChannels(const AudioChannelLayout& layout) const
	-> AudioBuffer::ChannelFlags
{
	bridge::AudioBusInfo output;
	if (!m_bridge || !m_bridge->isValid()
		|| !m_bridge->audioBusInfo(bridge::BusDirection::Output, 0, output))
	{
		return {};
	}
	return convertedDestinationChannels(output.layout, layout);
}

void LadspaEffect::changeSampleRate()
{
	if (!m_bridge || !m_ladspa) { return; }

	DataFile dataFile(DataFile::Type::EffectSettings);
	LadspaControls* oldControls = m_controls;
	if (oldControls)
	{
		oldControls->saveState(dataFile, dataFile.content());
	}
	m_controls = nullptr;

	// The bridge rebuilds the adapter's instances and buffers while the audio
	// engine is stopped, then MXM recreates the controls from the updated
	// sample-rate-dependent port metadata.
	m_bridge->refresh();

	LadspaControls* controls = new LadspaControls(this);
	if (!m_bridge->isValid())
	{
		collectErrorForUI(tr("The LADSPA plugin could not be reloaded: %1")
			.arg(m_ladspa->errorString()));
	}
	setOkay(m_bridge->isValid());
	setDontRun(!m_bridge->isValid());

	m_controls = controls;
	if (oldControls)
	{
		controls->restoreState(dataFile.content().firstChild().toElement());
		oldControls->effectModelChanged(m_controls);
		delete oldControls;
	}
	AutomationClip::resolveAllIDs();
	if (auto* mixer = Engine::mixer()) { mixer->refreshPluginBusRoutes(); }
}

extern "C"
{

// necessary for getting instance out of shared lib
PLUGIN_EXPORT Plugin* mxm_plugin_main(Model* parent, void* data)
{
	return new LadspaEffect(parent,
		static_cast<const Plugin::Descriptor::SubPluginFeatures::Key*>(data));
}

}

} // namespace mxm
