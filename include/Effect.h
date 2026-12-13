/*
 * Effect.h - base class for effects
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

#ifndef MXM_EFFECT_H
#define MXM_EFFECT_H

#include <span>
#include <vector>

#include "AudioChannelLayout.h"
#include "AudioDelayLine.h"
#include "AudioEngine.h"
#include "AutomatableModel.h"
#include "Engine.h"
#include "Plugin.h"
#include "TempoSyncKnobModel.h"

namespace mxm
{

class AudioBuffer;
class EffectChain;
class EffectControls;

namespace gui
{

class EffectView;

} // namespace gui


class MXM_EXPORT Effect : public Plugin
{
	Q_OBJECT
public:
	Effect( const Plugin::Descriptor * _desc,
			Model * _parent,
			const Descriptor::SubPluginFeatures::Key * _key );
	~Effect() override = default;

	void saveSettings( QDomDocument & _doc, QDomElement & _parent ) override;
	void loadSettings( const QDomElement & _this ) override;

	inline QString nodeName() const override
	{
		return "effect";
	}

	//! Channel-aware processing. Effects that only process stereo keep using the
	//! front pair; channel-aware implementations override processAudioBufferImpl.
	//! Mono layouts are presented as the host's duplicated stereo pair and are
	//! folded back to mono after the effect chain.
	bool processAudioBuffer(AudioBuffer& inOut, const AudioChannelLayout& layout);

	inline bool isOkay() const
	{
		return m_okay;
	}

	inline void setOkay( bool _state )
	{
		m_okay = _state;
	}

	//! @returns true if the processing outputted corrupted audio (infs/nans).
	bool isCorrupted() const { return m_corrupted.load(std::memory_order_relaxed); }

	//! "Awake" means the effect has not been put to sleep by auto-quit
	bool isAwake() const
	{
		return m_awake;
	}

	inline bool isEnabled() const
	{
		return m_enabledModel.value();
	}

	inline void setEnabled(bool enabled)
	{
		m_enabledModel.setValue(enabled);
	}

	inline f_cnt_t timeout() const
	{
		const float samples = Engine::audioEngine()->outputSampleRate() * m_autoQuitModel.value() / 1000.0f;
		return 1 + ( static_cast<int>( samples ) / Engine::audioEngine()->framesPerPeriod() );
	}

	inline float wetLevel() const
	{
		return m_wetDryModel.value();
	}

	inline void setWetLevel(float wet)
	{
		m_wetDryModel.setValue(wet);
	}

	inline float dryLevel() const
	{
		return 1.0f - m_wetDryModel.value();
	}

	inline bool dontRun() const
	{
		return m_noRun;
	}

	inline void setDontRun( bool _state )
	{
		m_noRun = _state;
	}

	bool isProcessingAudio() const
	{
		return isEnabled() && isAwake() && isOkay() && !dontRun();
	}

	//! Latency contributed to the host graph when enabled/usable.
	//! Preserves latency across auto-quit sleep so waking up never glitches PDC.
	auto effectiveLatencySamples() const -> f_cnt_t
	{
		return (isEnabled() && isOkay() && !dontRun()) ? latencySamples() : 0;
	}

	//! Prepares/clears internal dry & pass-through delay alignment (model thread).
	void prepareLatencyCompensation(const AudioChannelLayout& layout);
	void resetLatencyCompensation() { m_dryDelay.reset(); }

	inline TempoSyncKnobModel* autoQuitModel()
	{
		return &m_autoQuitModel;
	}

	bool autoQuitEnabled() const
	{
		return m_autoQuitEnabled;
	}

	EffectChain * effectChain() const
	{
		return m_parent;
	}

	virtual EffectControls * controls() = 0;

	static Effect * instantiate( const QString & _plugin_name,
				Model * _parent,
				Descriptor::SubPluginFeatures::Key * _key );


protected:
	enum class ProcessStatus
	{
		//! Unconditionally continue processing
		Continue,

		//! Calculate the RMS out sum and call `checkGate` to determine whether to stop processing
		ContinueIfNotQuiet,

		//! Do not continue processing
		Sleep
	};

	/**
	 * Channel-aware processing. Runs for the host's full channel layout and
	 * applies the effect's wet/dry mix. Defaults to @ref processPluginBridge
	 * for bridge-backed effects; returns false when no bridge is attached.
	 */
	virtual bool processAudioBufferImpl(AudioBuffer& inOut, const AudioChannelLayout& layout,
		ProcessStatus& status);

	/**
	 * Channels this effect writes for @a layout. The host limits sanitization
	 * and silence tracking to these channels, so any other channel passes
	 * through untouched.
	 */
	virtual auto processedChannels(const AudioChannelLayout& layout) const
		-> AudioBuffer::ChannelFlags;

	/**
	 * Shared processing helper for bridge-backed effects: copies the host's main
	 * channels and active auxiliary input routes into @ref pluginBridge, runs
	 * the plugin, and mixes its main output back with @p wet / @p dry levels.
	 */
	bool processPluginBridge(AudioBuffer& inOut, const AudioChannelLayout& layout,
		ProcessStatus& status, float wet, float dry);
	bool processPluginBridge(AudioBuffer& inOut, const AudioChannelLayout& layout,
		ProcessStatus& status)
	{
		return processPluginBridge(inOut, layout, status, wetLevel(), dryLevel());
	}

	/**
	 * Optional method that runs instead of processing when an effect is
	 * awake but not running.
	 */
	virtual void processBypassedImpl() {}


	gui::PluginView* instantiateView( QWidget * ) override;

	void goToSleep()
	{
		m_quietBufferCount = 0;
		m_awake = false;
	}

	void wakeUp()
	{
		m_quietBufferCount = 0;
		m_awake = true;
	}

	virtual void onEnabledChanged() {}

private:
	/**
	 * If auto-quit is enabled ("Keep effects running even without input" setting is disabled),
	 * after "decay" ms of the output buffer remaining below the silence threshold, the effect is
	 * turned off and won't be processed again until it receives new audio input.
	 */
	void handleAutoQuit(bool silentOutput);

	EffectChain * m_parent;

	bool m_okay;
	bool m_noRun;
	bool m_awake;
	std::atomic<bool> m_corrupted = false;

	//! The number of consecutive periods where output buffers remain below the silence threshold
	f_cnt_t m_quietBufferCount = 0;

	BoolModel m_enabledModel;
	FloatModel m_wetDryModel;
	TempoSyncKnobModel m_autoQuitModel;

	bool m_autoQuitEnabled = false;
	AudioDelayLine m_dryDelay;

	friend class gui::EffectView;
	friend class EffectChain;
	friend class StereoEffectAdapter;

} ;

/**
 * Shared adapter for effects that process a single stereo stream.
 *
 * The host places @ref processStereo on the front left/right pair of any
 * channel layout. Every other channel passes through untouched.
 */
class MXM_EXPORT StereoEffectAdapter : public Effect
{
	Q_OBJECT
public:
	using Effect::Effect;

protected:
	//! Processes one stereo block in place. Implementations apply their own
	//! wet/dry mix and return the processing status.
	virtual ProcessStatus processStereo(SampleFrame* buf, f_cnt_t frames) = 0;

	bool processAudioBufferImpl(AudioBuffer& inOut, const AudioChannelLayout& layout,
		ProcessStatus& status) final;
	auto processedChannels(const AudioChannelLayout& layout) const
		-> AudioBuffer::ChannelFlags final;
};

using EffectKey = Effect::Descriptor::SubPluginFeatures::Key;
using EffectKeyList = Effect::Descriptor::SubPluginFeatures::KeyList;

} // namespace mxm

#endif // MXM_EFFECT_H
