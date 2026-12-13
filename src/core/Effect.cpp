/*
 * Effect.cpp - base-class for effects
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

#include "Effect.h"

#include <algorithm>
#include <array>

#include <QDomDocument>
#include <QDomElement>

#include "AudioBuffer.h"
#include "AudioChannelBuffer.h"
#include "ConfigManager.h"
#include "EffectChain.h"
#include "EffectControls.h"
#include "EffectView.h"
#include "MxmPluginBridge.h"
#include "SampleFrame.h"

namespace mxm
{

namespace
{

struct StereoPair
{
	ch_cnt_t left;
	ch_cnt_t right;
};

auto stereoPair(const AudioChannelLayout& layout) -> StereoPair
{
	StereoPair pair{0, 1};
	bool haveLeft = false;
	bool haveRight = false;
	for (ch_cnt_t channel = 0; channel < layout.channels(); ++channel)
	{
		switch (layout.role(channel))
		{
			case SpeakerRole::FrontLeft:
				pair.left = channel;
				haveLeft = true;
				break;
			case SpeakerRole::FrontRight:
				pair.right = channel;
				haveRight = true;
				break;
			default:
				break;
		}
	}
	// Mono and discrete layouts have no front roles; the host keeps the
	// duplicated physical pair in channels 0 and 1.
	if (haveLeft && !haveRight) { pair.right = pair.left == 0 ? 1 : 0; }
	else if (!haveLeft && haveRight) { pair.left = pair.right == 0 ? 1 : 0; }
	return pair;
}

//! Scratch for adapting the host's planar channels to a stereo effect. The
//! audio engine caps a period at MAXIMUM_BUFFER_SIZE frames.
thread_local std::array<SampleFrame, MAXIMUM_BUFFER_SIZE> stereoScratch;

} // namespace


Effect::Effect( const Plugin::Descriptor * _desc,
			Model * _parent,
			const Descriptor::SubPluginFeatures::Key * _key ) :
	Plugin( _desc, _parent, _key ),
	m_parent( nullptr ),
	m_okay( true ),
	m_noRun( false ),
	m_awake(false),
	m_enabledModel( true, this, tr( "Effect enabled" ) ),
	m_wetDryModel( 1.0f, -1.0f, 1.0f, 0.01f, this, tr( "Wet/Dry mix" ) ),
	m_autoQuitModel( 1.0f, 1.0f, 8000.0f, 100.0f, 1.0f, this, tr( "Decay" ) ),
	m_autoQuitEnabled(ConfigManager::inst()->value("ui", "disableautoquit", "1").toInt() == 0)
{
	m_wetDryModel.setCenterValue(0);

	// Call the virtual method onEnabledChanged so that effects can react to changes,
	// e.g. by resetting state, and update graph delay compensation if latent.
	connect(&m_enabledModel, &BoolModel::dataChanged, [this]
	{
		onEnabledChanged();
		if (latencySamples() > 0 || m_dryDelay.delaySamples() > 0)
		{
			notifyLatencyChanged();
		}
	});
}

void Effect::saveSettings( QDomDocument & _doc, QDomElement & _this )
{
	m_enabledModel.saveSettings( _doc, _this, "on" );
	m_wetDryModel.saveSettings( _doc, _this, "wet" );
	m_autoQuitModel.saveSettings( _doc, _this, "autoquit" );
	savePluginBusRoutes(_doc, _this);
	controls()->saveState( _doc, _this );
}




void Effect::loadSettings( const QDomElement & _this )
{
	m_enabledModel.loadSettings( _this, "on" );
	m_wetDryModel.loadSettings( _this, "wet" );
	m_autoQuitModel.loadSettings( _this, "autoquit" );
	loadPluginBusRoutes(_this);

	QDomNode node = _this.firstChild();
	while( !node.isNull() )
	{
		if( node.isElement() )
		{
			if( controls()->nodeName() == node.nodeName() )
			{
				controls()->restoreState( node.toElement() );
			}
		}
		node = node.nextSibling();
	}
}




bool Effect::processAudioBuffer(AudioBuffer& inOut, const AudioChannelLayout& layout)
{
	// Mono track and mixer buses keep a duplicated stereo pair for effects.
	// Process that pair so channel-aware effects, like stereo-only effects,
	// leave a correct result when the host folds it back to mono.
	const AudioChannelLayout effectLayout = layout.channels() == 1
		? AudioChannelLayout::stereo() : layout;

	if (!isAwake())
	{
		const auto channels = processedChannels(effectLayout);
		const bool hasDryActivity = m_dryDelay.delaySamples() > 0
			&& (inOut.hasAnySignal() || m_dryDelay.hasPendingAudio());
		if (!inOut.hasSignal(channels) && !hasDryActivity)
		{
			// Sleeping plugins zero the channels they write to, preventing a
			// sudden passthrough when auto-quit sleeps them. Channels the
			// effect does not write stay untouched.

			inOut.silenceChannels(channels);

			return false;
		}

		wakeUp();
	}

	if (!isProcessingAudio())
	{
		// Plugin is awake but not processing audio
		processBypassedImpl();
		return false;
	}

	ProcessStatus status = ProcessStatus::ContinueIfNotQuiet;
	if (!processAudioBufferImpl(inOut, effectLayout, status))
	{
		return false;
	}

	const auto channels = processedChannels(effectLayout);
	const auto sanitized = Engine::audioEngine()->sanitizationEnabled()
		? inOut.sanitize(channels) : false;
	m_corrupted.store(sanitized, std::memory_order_relaxed);
	const bool silentOutput = (m_dryDelay.delaySamples() > 0
		? inOut.updateAllSilenceFlags()
		: inOut.updateSilenceFlags(channels)) && !m_dryDelay.hasPendingAudio();

	switch (status)
	{
		case ProcessStatus::Continue:
			break;
		case ProcessStatus::ContinueIfNotQuiet:
			handleAutoQuit(silentOutput);
			break;
		case ProcessStatus::Sleep:
			goToSleep();
			return false;
		default:
			break;
	}

	return isAwake();
}

bool Effect::processAudioBufferImpl(AudioBuffer& inOut,
	const AudioChannelLayout& layout, ProcessStatus& status)
{
	return processPluginBridge(inOut, layout, status);
}

void Effect::prepareLatencyCompensation(const AudioChannelLayout& layout)
{
	const auto latency = effectiveLatencySamples();
	const auto channels = std::max<ch_cnt_t>(layout.channels(), DEFAULT_CHANNELS);
	m_dryDelay.prepare(channels, latency);
}

bool Effect::processPluginBridge(AudioBuffer& inOut, const AudioChannelLayout& layout,
	ProcessStatus& status, float wet, float dry)
{
	auto* bridge = pluginBridge();
	if (!bridge || !bridge->isValid() || bridge->audioOutputBus().empty())
	{
		return false;
	}

	const auto buffers = logicalBuffers(inOut, layout);
	if (buffers.empty()) { return false; }

	const f_cnt_t frames = inOut.frames();
	bridge->copyBuffersFromLmms(buffers, layout, frames);
	copyPluginBusInputs(frames);

	if (m_dryDelay.delaySamples() > 0)
	{
		// Keep dry mix and unprocessed surround channels aligned with plugin latency.
		m_dryDelay.processInPlace(buffers, inOut.hasAnySignal());
	}

	bridge->run(frames);
	bridge->mixBuffersToLmms(buffers, layout, frames, wet, dry);

	status = ProcessStatus::ContinueIfNotQuiet;
	return true;
}

auto Effect::processedChannels(const AudioChannelLayout& layout) const -> AudioBuffer::ChannelFlags
{
	bridge::AudioBusInfo output;
	if (const auto* bridge = pluginBridge();
		bridge && bridge->audioMainBusInfo(bridge::BusDirection::Output, output))
	{
		return convertedDestinationChannels(output.layout, layout);
	}

	AudioBuffer::ChannelFlags channels;
	for (ch_cnt_t channel = 0; channel < layout.channels(); ++channel)
	{
		channels.set(channel);
	}
	return channels;
}

bool StereoEffectAdapter::processAudioBufferImpl(AudioBuffer& inOut,
	const AudioChannelLayout& layout, ProcessStatus& status)
{
	const auto frames = inOut.frames();
	const auto totalChannels = inOut.totalChannels();
	if (layout.channels() == 0 || totalChannels == 0 || frames > MAXIMUM_BUFFER_SIZE)
	{
		return false;
	}

	auto pair = stereoPair(layout);
	const auto lastChannel = static_cast<ch_cnt_t>(totalChannels - 1);
	pair.left = std::min(pair.left, lastChannel);
	pair.right = std::min(pair.right, lastChannel);

	auto left = inOut.buffer(pair.left);
	auto right = inOut.buffer(pair.right);
	for (f_cnt_t frame = 0; frame < frames; ++frame)
	{
		stereoScratch[frame] = SampleFrame(left[frame], right[frame]);
	}

	if (m_dryDelay.delaySamples() > 0 && layout.channels() > DEFAULT_CHANNELS)
	{
		// Align pass-through surround channels with a latent stereo effect.
		m_dryDelay.processInPlace(logicalBuffers(inOut, layout), inOut.hasAnySignal());
	}

	status = processStereo(stereoScratch.data(), frames);

	if (pair.left == pair.right)
	{
		for (f_cnt_t frame = 0; frame < frames; ++frame)
		{
			left[frame] = 0.5f
				* (stereoScratch[frame].left() + stereoScratch[frame].right());
		}
	}
	else
	{
		for (f_cnt_t frame = 0; frame < frames; ++frame)
		{
			left[frame] = stereoScratch[frame].left();
			right[frame] = stereoScratch[frame].right();
		}
	}

	return true;
}

auto StereoEffectAdapter::processedChannels(const AudioChannelLayout& layout) const
	-> AudioBuffer::ChannelFlags
{
	AudioBuffer::ChannelFlags channels;
	if (layout.channels() == 0) { return channels; }

	const auto pair = stereoPair(layout);
	channels.set(pair.left);
	channels.set(pair.right);
	return channels;
}

Effect * Effect::instantiate( const QString& pluginName,
				Model * _parent,
				Descriptor::SubPluginFeatures::Key * _key )
{
	Plugin * p = Plugin::instantiateWithKey( pluginName, _parent, _key );
	// check whether instantiated plugin is an effect
	if( dynamic_cast<Effect *>( p ) != nullptr )
	{
		// everything ok, so return pointer
		auto effect = dynamic_cast<Effect*>(p);
		effect->m_parent = dynamic_cast<EffectChain *>(_parent);
		return effect;
	}

	// not quite... so delete plugin and leave it up to the caller to instantiate a DummyEffect
	delete p;

	return nullptr;
}




void Effect::handleAutoQuit(bool silentOutput)
{
	if (!m_autoQuitEnabled)
	{
		return;
	}

	// Check whether we need to continue processing input. Restart the
	// counter if the threshold has been exceeded.

	if (silentOutput)
	{
		// The output buffer is quiet, so check if auto-quit should be activated yet
		if (++m_quietBufferCount > timeout())
		{
			// Activate auto-quit
			goToSleep();
		}
	}
	else
	{
		// The output buffer is not quiet
		m_quietBufferCount = 0;
	}
}




gui::PluginView * Effect::instantiateView( QWidget * _parent )
{
	return new gui::EffectView( this, _parent );
}

} // namespace mxm
