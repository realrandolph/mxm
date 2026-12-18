/*
 * AudioBusHandle.h - ThreadableJob between PlayHandle and MixerChannel
 *
 * Copyright (c) 2005-2014 Tobias Doerffel <tobydox/at/users.sourceforge.net>
 * Copyright (c) 2025 Johannes Lorenz <jlsf2013$users.sourceforge.net, $=@>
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

#ifndef MXM_AUDIO_BUS_HANDLE_H
#define MXM_AUDIO_BUS_HANDLE_H

#include <memory>
#include <atomic>
#include <cstddef>
#include <vector>
#include <QString>
#include <QMutex>

#include "AudioBuffer.h"
#include "AudioChannelLayout.h"
#include "AudioDelayLine.h"
#include "AutomatableModel.h"
#include "ComboBoxModel.h"
#include "PlayHandle.h"

class QDomDocument;
class QDomElement;

namespace mxm
{

class EffectChain;
class Track;

/**
	@brief Job between @ref PlayHandle and @ref MixerChannel

	A @ref ThreadableJob class located at the exit point of each @ref PlayHandle into a @ref MixerChannel
	(or into an audio device, in case of AudioJack, but this is not supported in AudioBusHandle yet).
	It contains an optional @ref EffectChain which is e.g. visualized in the
	@ref gui::InstrumentTrackWindow or @ref gui::SampleTrackWindow.
	For processing, it adds all input play handles into an internal buffer,
	processes the @ref EffectChain (if existing) on that buffer
	and finally merges the buffer into its @ref MixerChannel.
*/
class AudioBusHandle : public ThreadableJob
{
public:
	AudioBusHandle(const QString& name, bool hasEffectChain = true,
		FloatModel* volumeModel = nullptr, FloatModel* panningModel = nullptr,
		BoolModel* mutedModel = nullptr,
		FloatModel* surroundFrontBackModel = nullptr,
		FloatModel* lfeSendModel = nullptr,
		FloatModel* surroundHeightModel = nullptr,
		bool attachToEngine = true);
	virtual ~AudioBusHandle();
	void attachToEngine();

	// indicate whether JACK & Co should provide output-buffer at ext. port
	bool extOutputEnabled() const { return m_extOutputEnabled; }
	void setExtOutputEnabled(bool enabled);

	// next mixer-channel after this audio-bus-handle
	// (-1 = none  0 = master)
	mix_ch_t nextMixerChannel() const { return m_nextMixerChannel; }
	void setNextMixerChannel(const mix_ch_t chnl);

	//! @returns the channel layout of this bus, including speaker roles.
	auto channelLayout() const -> const AudioChannelLayout& { return m_channelLayout; }

	/**
	 * @brief Replaces the bus channel layout and reallocates its buffer.
	 *
	 * Must be called from the model thread. The audio engine is paused for the
	 * duration of the buffer swap so workers never observe a partial layout.
	 */
	void setChannelLayout(const AudioChannelLayout& layout);

	//! @returns the number of logical output channels.
	auto channels() const -> ch_cnt_t { return m_channelLayout.channels(); }

	//! @returns the planar output buffer for hardware port registration.
	auto audioBuffer() -> AudioBuffer& { return *m_buffer; }

	const QString& name() const { return m_name; }
	void setName(const QString& newName);

	EffectChain* effects() { return m_effects.get(); }
	const EffectChain* effects() const { return m_effects.get(); }
	bool processEffects();

	//! Binds this bus to its owning track for organizational effective mute.
	void setTrack(Track* track) { m_track = track; }

	// ThreadableJob stuff
	void doProcessing() override;
	void onProcessingFinished() override;
	bool requiresProcessing() const override { return true; }
	bool isMuted() const;

	//! Graph scheduling used by Mixer::processGraph().
	void prepareGraph();
	void setActiveInGraph(bool active) { m_activeInGraph = active; }
	auto isActiveInGraph() const -> bool { return m_activeInGraph; }
	void setGraphDependencyCount(std::size_t count) { m_graphDependencyCount = count; }
	void addGraphDependency() { ++m_graphDependencyCount; }
	auto graphDependencyCount() const -> std::size_t { return m_graphDependencyCount; }
	void incrementGraphDependencies();
	void queueGraphJob();
	void setTopologyIndex(std::size_t index) { m_topologyIndex = index; }
	auto topologyIndex() const -> std::size_t { return m_topologyIndex; }

	//! Delay compensation prepared on the model thread by Mixer::recalculateLatency().
	void prepareLatencyCompensation(f_cnt_t inputDelaySamples, f_cnt_t outputDelaySamples);
	void resetLatencyCompensation();
	auto inputCompensationSamples() const -> f_cnt_t { return m_inputDelay.delaySamples(); }
	auto outputCompensationSamples() const -> f_cnt_t { return m_outputDelay.delaySamples(); }

	void addPlayHandle(PlayHandle* handle);
	void removePlayHandle(PlayHandle* handle);

	//! @returns true if the processing outputted corrupted audio (infs/nans).
	bool isCorrupted() const { return m_corrupted.load(std::memory_order_relaxed); }

private:
	//! Render-thread variants rely on the engine change lock and never allocate or lock.
	void addPlayHandleFromRenderThread(PlayHandle* handle);
	void removePlayHandleFromRenderThread(PlayHandle* handle);
	void appendPlayHandleUnlocked(PlayHandle* handle);
	void removePlayHandleUnlocked(PlayHandle* handle);

	//! Applies this bus's volume and 2D surround pan / LFE models to its logical channels.
	void applyVolumeAndPan(bool hasNativeMultichannelInput);

	volatile bool m_bufferUsage;

	AudioChannelLayout m_channelLayout;
	std::unique_ptr<AudioBuffer> m_buffer;

	bool m_extOutputEnabled;
	bool m_engineAttached = false;
	mix_ch_t m_nextMixerChannel;

	QString m_name;

	std::unique_ptr<EffectChain> m_effects;

	//! Intrusive list avoids heap allocation when the render thread attaches a handle.
	PlayHandle* m_playHandlesHead = nullptr;
	PlayHandle* m_playHandlesTail = nullptr;
	QMutex m_playHandleLock;

	FloatModel* m_volumeModel;
	FloatModel* m_panningModel;
	BoolModel* m_mutedModel;
	FloatModel* m_surroundFrontBackModel;
	FloatModel* m_lfeSendModel;
	FloatModel* m_surroundHeightModel;
	Track* m_track = nullptr;
	
	std::atomic<bool> m_corrupted = false;

	std::size_t m_graphDependencyCount = 0;
	std::size_t m_topologyIndex = static_cast<std::size_t>(-1);
	bool m_activeInGraph = false;
	std::atomic<std::size_t> m_graphDependenciesMet{0};
	std::atomic<bool> m_graphQueued{false};

	AudioDelayLine m_inputDelay;
	AudioDelayLine m_outputDelay;

	friend class AudioEngine;
	friend class AudioEngineWorkerThread;
};

/**
 * @brief Shared volume, panning, surround, mixer-channel and layout state for tracks.
 */
class TrackBusState
{
public:
	TrackBusState(Track* owner, BoolModel* mutedModel, const QString& busName,
		const char* translationContext);

	void saveChannelSettings(QDomDocument& doc, QDomElement& element);
	void loadChannelSettings(const QDomElement& element, bool loadMixerChannel = true);
	void applyMixerChannel();
	void applyChannelLayout();

protected:
	void attachAudioBusToEngine() { m_audioBusHandle.attachToEngine(); }

	FloatModel m_volumeModel;
	FloatModel m_panningModel;
	FloatModel m_surroundFrontBackModel;
	FloatModel m_lfeSendModel;
	FloatModel m_surroundHeightModel;
	IntModel m_mixerChannelModel;
	ComboBoxModel m_channelLayoutModel;
	std::vector<AudioChannelLayout> m_layoutChoices;
	AudioBusHandle m_audioBusHandle;
};

} // namespace mxm

#endif // MXM_AUDIO_BUS_HANDLE_H
