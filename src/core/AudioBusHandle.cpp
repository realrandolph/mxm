/*
 * AudioBusHandle.cpp - ThreadableJob between PlayHandle and MixerChannel
 *
 * Copyright (c) 2004-2014 Tobias Doerffel <tobydox/at/users.sourceforge.net>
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

#include "AudioBusHandle.h"

#include <QCoreApplication>
#include <QDomDocument>
#include <QDomElement>
#include <QMutexLocker>

#include "AudioChannelBuffer.h"
#include "AudioDevice.h"
#include "AudioEngine.h"
#include "AudioEngineWorkerThread.h"
#include "ChannelLayoutModel.h"
#include "EffectChain.h"
#include "Mixer.h"
#include "Engine.h"
#include "Track.h"
#include "Song.h"
#include "MixHelpers.h"
#include "panning.h"

namespace mxm
{

AudioBusHandle::AudioBusHandle(const QString& name, bool hasEffectChain,
	FloatModel* volumeModel, FloatModel* panningModel,
	BoolModel* mutedModel,
	FloatModel* surroundFrontBackModel,
	FloatModel* lfeSendModel,
	FloatModel* surroundHeightModel,
	bool attach) :
	m_bufferUsage(false),
	m_channelLayout(AudioChannelLayout::stereo()),
	m_buffer(nullptr),
	m_extOutputEnabled(false),
	m_nextMixerChannel(0),
	m_name(name),
	m_effects(hasEffectChain ? new EffectChain(nullptr) : nullptr),
	m_volumeModel(volumeModel),
	m_panningModel(panningModel),
	m_mutedModel(mutedModel),
	m_surroundFrontBackModel(surroundFrontBackModel),
	m_lfeSendModel(lfeSendModel),
	m_surroundHeightModel(surroundHeightModel),
	m_track(nullptr)
{
	m_buffer = createChannelBuffer(Engine::audioEngine()->framesPerPeriod(), m_channelLayout);

	if (attach) { attachToEngine(); }
}


void AudioBusHandle::attachToEngine()
{
	if (m_engineAttached) { return; }
	m_engineAttached = true;
	Engine::audioEngine()->addAudioBusHandle(this);
	setExtOutputEnabled(true);
}




AudioBusHandle::~AudioBusHandle()
{
	setExtOutputEnabled(false);
	if (m_effects) { m_effects->clear(); }
	if (m_engineAttached) { Engine::audioEngine()->removeAudioBusHandle(this); }
	if (auto* mixer = Engine::mixer()) { mixer->refreshPluginBusRoutes(); }
}


// Keep both track contexts visible to Qt's translation extractor.
[[maybe_unused]] static constexpr const char* trackBusTranslations[] = {
	QT_TRANSLATE_NOOP("mxm::InstrumentTrack", "Volume"),
	QT_TRANSLATE_NOOP("mxm::InstrumentTrack", "Panning"),
	QT_TRANSLATE_NOOP("mxm::InstrumentTrack", "Front/Back"),
	QT_TRANSLATE_NOOP("mxm::InstrumentTrack", "LFE send"),
	QT_TRANSLATE_NOOP("mxm::InstrumentTrack", "Elevation"),
	QT_TRANSLATE_NOOP("mxm::InstrumentTrack", "Mixer channel"),
	QT_TRANSLATE_NOOP("mxm::SampleTrack", "Volume"),
	QT_TRANSLATE_NOOP("mxm::SampleTrack", "Panning"),
	QT_TRANSLATE_NOOP("mxm::SampleTrack", "Front/Back"),
	QT_TRANSLATE_NOOP("mxm::SampleTrack", "LFE send"),
	QT_TRANSLATE_NOOP("mxm::SampleTrack", "Elevation"),
	QT_TRANSLATE_NOOP("mxm::SampleTrack", "Mixer channel"),
};

TrackBusState::TrackBusState(Track* owner, BoolModel* mutedModel,
	const QString& busName, const char* translationContext) :
	m_volumeModel(DefaultVolume, MinVolume, MaxVolume, 0.1f, owner, QCoreApplication::translate(translationContext, "Volume")),
	m_panningModel(DefaultPanning, PanningLeft, PanningRight, 0.1f, owner, QCoreApplication::translate(translationContext, "Panning")),
	m_surroundFrontBackModel(0.0f, -100.0f, 100.0f, 0.1f, owner, QCoreApplication::translate(translationContext, "Front/Back")),
	m_lfeSendModel(0.0f, 0.0f, 100.0f, 0.1f, owner, QCoreApplication::translate(translationContext, "LFE send")),
	m_surroundHeightModel(0.0f, 0.0f, 100.0f, 0.1f, owner, QCoreApplication::translate(translationContext, "Elevation")),
	m_mixerChannelModel(0, 0, 0, owner, QCoreApplication::translate(translationContext, "Mixer channel")),
	m_channelLayoutModel(owner),
	m_layoutChoices(),
	m_audioBusHandle(busName, true, &m_volumeModel, &m_panningModel, mutedModel,
		&m_surroundFrontBackModel, &m_lfeSendModel, &m_surroundHeightModel, false)
{
	m_audioBusHandle.setTrack(owner);
	m_panningModel.setCenterValue(DefaultPanning);
	m_surroundFrontBackModel.setCenterValue(0.0f);
	m_mixerChannelModel.setRange(0, Engine::mixer()->numChannels() - 1, 1);
	populateChannelLayoutModel(m_channelLayoutModel, m_layoutChoices, m_audioBusHandle.channelLayout());
}


void TrackBusState::saveChannelSettings(QDomDocument& doc, QDomElement& element)
{
	m_volumeModel.saveSettings(doc, element, "vol");
	m_panningModel.saveSettings(doc, element, "pan");
	if (m_surroundFrontBackModel.value() != 0.f || m_surroundFrontBackModel.isAutomatedOrControlled())
	{
		m_surroundFrontBackModel.saveSettings(doc, element, "pan_y");
	}
	if (m_lfeSendModel.value() != 0.f || m_lfeSendModel.isAutomatedOrControlled())
	{
		m_lfeSendModel.saveSettings(doc, element, "lfe");
	}
	if (m_surroundHeightModel.value() != 0.f || m_surroundHeightModel.isAutomatedOrControlled())
	{
		m_surroundHeightModel.saveSettings(doc, element, "pan_z");
	}
	m_mixerChannelModel.saveSettings(doc, element, "mixch");
	element.setAttribute("channel_layout", m_audioBusHandle.channelLayout().toString());
}


void TrackBusState::loadChannelSettings(const QDomElement& element, bool loadMixerChannel)
{
	m_volumeModel.loadSettings(element, "vol");
	m_panningModel.loadSettings(element, "pan");
	m_surroundFrontBackModel.setInitValue(0.f); m_surroundFrontBackModel.loadSettings(element, "pan_y");
	m_lfeSendModel.setInitValue(0.f); m_lfeSendModel.loadSettings(element, "lfe");
	m_surroundHeightModel.setInitValue(0.f); m_surroundHeightModel.loadSettings(element, "pan_z");
	const auto layout = AudioChannelLayout::fromString(element.attribute("channel_layout"), DEFAULT_CHANNELS);
	populateChannelLayoutModel(m_channelLayoutModel, m_layoutChoices, layout);
	m_audioBusHandle.setChannelLayout(layout);
	m_mixerChannelModel.setRange(0, Engine::mixer()->numChannels() - 1);
	if (loadMixerChannel) { m_mixerChannelModel.loadSettings(element, "mixch"); }
}


void TrackBusState::applyMixerChannel()
{
	m_audioBusHandle.setNextMixerChannel(m_mixerChannelModel.value());
}


void TrackBusState::applyChannelLayout()
{
	m_audioBusHandle.setChannelLayout(
		channelLayoutAt(m_layoutChoices, m_channelLayoutModel.value()));
	Engine::getSong()->setModified();
}




void AudioBusHandle::setChannelLayout(const AudioChannelLayout& layout)
{
	if (layout.channels() == 0 || layout == m_channelLayout) { return; }

	const auto guard = Engine::audioEngine()->requestChangesGuard();
	const auto fpp = Engine::audioEngine()->framesPerPeriod();
	m_channelLayout = layout;
	m_buffer = createChannelBuffer(fpp, m_channelLayout);
	{
		QMutexLocker lockGuard(&m_playHandleLock);
		for (PlayHandle* handle = m_playHandlesHead; handle; handle = handle->m_busNext)
		{
			handle->prepareForBusLayout(m_channelLayout, fpp);
		}
	}

	// Recreate hardware ports so every logical channel gets its own port.
	if (m_extOutputEnabled && Engine::audioEngine()->audioDev())
	{
		Engine::audioEngine()->audioDev()->registerPort(this);
	}
	if (auto* mixer = Engine::mixer()) { mixer->recalculateLatency(); }
}




void AudioBusHandle::setExtOutputEnabled(bool enabled)
{
	if (enabled != m_extOutputEnabled)
	{
		m_extOutputEnabled = enabled;
		if (m_extOutputEnabled)
		{
			Engine::audioEngine()->audioDev()->registerPort(this);
		}
		else
		{
			Engine::audioEngine()->audioDev()->unregisterPort(this);
		}
	}
}




void AudioBusHandle::setName(const QString& newName)
{
	m_name = newName;
	Engine::audioEngine()->audioDev()->renamePort(this);
}




void AudioBusHandle::setNextMixerChannel(const mix_ch_t chnl)
{
	if (m_nextMixerChannel == chnl) { return; }
	m_nextMixerChannel = chnl;
	if (auto* mixer = Engine::mixer()) { mixer->refreshPluginBusRoutes(); }
}


bool AudioBusHandle::isMuted() const
{
	return (m_mutedModel && m_mutedModel->value())
		|| (m_track && m_track->isEffectivelyMuted());
}

void AudioBusHandle::prepareGraph()
{
	m_graphDependencyCount = 0;
	m_activeInGraph = true;
	m_graphDependenciesMet.store(0, std::memory_order_relaxed);
	m_graphQueued.store(false, std::memory_order_relaxed);
	reset();
}


void AudioBusHandle::incrementGraphDependencies()
{
	const auto met = m_graphDependenciesMet.fetch_add(1) + 1;
	if (met >= m_graphDependencyCount) { queueGraphJob(); }
}


void AudioBusHandle::queueGraphJob()
{
	if (m_graphQueued.exchange(true)) { return; }
	AudioEngineWorkerThread::addJob(this);
}

void AudioBusHandle::prepareLatencyCompensation(f_cnt_t inputDelaySamples, f_cnt_t outputDelaySamples)
{
	m_inputDelay.prepare(m_channelLayout.channels(), inputDelaySamples);
	m_outputDelay.prepare(m_channelLayout.channels(), outputDelaySamples);
}

void AudioBusHandle::resetLatencyCompensation()
{
	m_inputDelay.reset();
	m_outputDelay.reset();
}




bool AudioBusHandle::processEffects()
{
	if (m_effects)
	{
		bool more = m_effects->processAudioBuffer(*m_buffer, m_channelLayout);
		return more;
	}
	return false;
}




void AudioBusHandle::applyVolumeAndPan(bool hasNativeMultichannelInput)
{
	auto logical = logicalBuffers(*m_buffer, m_channelLayout);
	const auto channels = logical.channels();
	if (channels == 0) { return; }

	ValueBuffer* volBuf = m_volumeModel ? m_volumeModel->valueBuffer() : nullptr;
	ValueBuffer* panBuf = m_panningModel ? m_panningModel->valueBuffer() : nullptr;
	ValueBuffer* panYBuf = m_surroundFrontBackModel ? m_surroundFrontBackModel->valueBuffer() : nullptr;
	ValueBuffer* lfeBuf = m_lfeSendModel ? m_lfeSendModel->valueBuffer() : nullptr;
	ValueBuffer* panZBuf = m_surroundHeightModel ? m_surroundHeightModel->valueBuffer() : nullptr;

	const auto staticVolume = m_volumeModel ? m_volumeModel->value() * 0.01f : 1.0f;
	const auto staticPan = m_panningModel ? m_panningModel->value() * 0.01f : 0.0f;
	const auto staticPanY = m_surroundFrontBackModel ? m_surroundFrontBackModel->value() * 0.01f : 0.0f;
	const auto staticLfe = m_lfeSendModel ? m_lfeSendModel->value() * 0.01f : 0.0f;
	const auto staticPanZ = m_surroundHeightModel ? m_surroundHeightModel->value() * 0.01f : 0.0f;

	const bool surroundBus = channels > DEFAULT_CHANNELS;
	const bool surroundPanActive = surroundBus
		&& (panYBuf != nullptr || lfeBuf != nullptr || panZBuf != nullptr
			|| staticPanY != 0.f || staticLfe > 0.f || staticPanZ > 0.f);

	// Locate front L/R and LFE indices once for surround stereo-source panning and LFE sends.
	ch_cnt_t frontLeftCh = 0;
	ch_cnt_t frontRightCh = channels > 1 ? 1 : 0;
	ch_cnt_t lfeCh = MaxChannelsPerAudioBuffer;
	for (ch_cnt_t ch = 0; ch < channels; ++ch)
	{
		if (m_channelLayout.role(ch) == SpeakerRole::FrontLeft) { frontLeftCh = ch; }
		else if (m_channelLayout.role(ch) == SpeakerRole::FrontRight) { frontRightCh = ch; }
		else if (m_channelLayout.role(ch) == SpeakerRole::Lfe) { lfeCh = ch; }
	}

	std::array<float, MaxChannelsPerAudioBuffer> panGains{};
	const bool panGainsConstant = !panBuf && !panYBuf && !lfeBuf && !panZBuf;
	if (surroundPanActive && !hasNativeMultichannelInput && panGainsConstant)
	{
		computeSurroundPanGains(m_channelLayout, staticPan, staticPanY, staticLfe,
			std::span<float>{panGains.data(), channels}, staticPanZ);
	}

	for (f_cnt_t frame = 0; frame < m_buffer->frames(); ++frame)
	{
		const auto volume = staticVolume * (volBuf ? volBuf->values()[frame] * 0.01f : 1.0f);
		const auto pan = panBuf ? panBuf->values()[frame] * 0.01f : staticPan;
		const auto panY = panYBuf ? panYBuf->values()[frame] * 0.01f : staticPanY;
		const auto lfeSend = std::clamp(lfeBuf ? lfeBuf->values()[frame] * 0.01f : staticLfe, 0.f, 1.f);
		const auto panZ = std::clamp(panZBuf ? panZBuf->values()[frame] * 0.01f : staticPanZ, 0.f, 1.f);

		if (surroundPanActive && !hasNativeMultichannelInput)
		{
			// Stereo/mono source playing on a surround bus: pan (FL, FR) across the 3D speaker field.
			if (!panGainsConstant)
			{
				computeSurroundPanGains(m_channelLayout, pan, panY, lfeSend,
					std::span<float>{panGains.data(), channels}, panZ);
			}
			const float inL = logical.bufferPtr(frontLeftCh)[frame];
			const float inR = logical.bufferPtr(frontRightCh)[frame];
			const float inMono = 0.5f * (inL + inR);

			for (ch_cnt_t ch = 0; ch < channels; ++ch)
			{
				const float g = panGains[ch] * volume;
				const auto role = m_channelLayout.role(ch);
				const auto pos = speakerPosition2D(role);
				if (role == SpeakerRole::Lfe)
				{
					logical.bufferPtr(ch)[frame] = inMono * g;
				}
				else if (pos.spatial && pos.x < -0.1f)
				{
					logical.bufferPtr(ch)[frame] = inL * g;
				}
				else if (pos.spatial && pos.x > 0.1f)
				{
					logical.bufferPtr(ch)[frame] = inR * g;
				}
				else if (pos.spatial)
				{
					logical.bufferPtr(ch)[frame] = inMono * g;
				}
				else if (ch == frontLeftCh)
				{
					logical.bufferPtr(ch)[frame] = inL * g;
				}
				else if (ch == frontRightCh)
				{
					logical.bufferPtr(ch)[frame] = inR * g;
				}
				else
				{
					logical.bufferPtr(ch)[frame] *= volume;
				}
			}
			continue;
		}

		const auto left = pan <= 0.f ? 1.f : 1.f - pan;
		const auto right = pan >= 0.f ? 1.f : 1.f + pan;
		const auto front = panY >= 0.f ? 1.f : 1.f + panY;
		const auto back = panY <= 0.f ? 1.f : 1.f - panY;

		float lfeContribution = 0.f;
		if (surroundPanActive && lfeSend > 0.f && lfeCh < channels)
		{
			lfeContribution = 0.5f * (logical.bufferPtr(frontLeftCh)[frame]
				+ logical.bufferPtr(frontRightCh)[frame]) * lfeSend * volume;
		}

		for (ch_cnt_t channel = 0; channel < channels; ++channel)
		{
			auto gain = volume;
			const auto role = m_channelLayout.role(channel);
			if (m_channelLayout.channels() > 1)
			{
				const auto pos = speakerPosition2D(role);
				if (pos.spatial)
				{
					if (pos.x < -0.1f) { gain *= left; }
					else if (pos.x > 0.1f) { gain *= right; }
					if (surroundPanActive)
					{
						if (pos.y > 0.1f) { gain *= front; }
						else if (pos.y < -0.1f) { gain *= back; }
					}
				}
				else if (role == SpeakerRole::Unknown)
				{
					if (channel == 0) { gain *= left; }
					else if (channel == 1) { gain *= right; }
				}
			}
			logical.bufferPtr(channel)[frame] *= gain;
		}

		if (lfeContribution != 0.f && lfeCh < channels)
		{
			logical.bufferPtr(lfeCh)[frame] += lfeContribution;
		}
	}
}




void AudioBusHandle::doProcessing()
{
	// Instruments are part of this bus's graph job: all sidechain/main input
	// sources have rendered before the bus is queued. Run them even while
	// muted so queued MIDI events are consumed instead of bursting on unmute.
	for (PlayHandle* ph = m_playHandlesHead; ph; ph = ph->m_busNext)
	{
		if (ph->type() != PlayHandle::Type::InstrumentPlayHandle) { continue; }
		ph->reset();
		ph->queue();
		ph->process();
	}

	if ((m_mutedModel && m_mutedModel->value())
		|| (m_track && m_track->isEffectivelyMuted()))
	{
		if (m_inputDelay.hasPendingAudio() || m_outputDelay.hasPendingAudio())
		{
			resetLatencyCompensation();
		}
		return;
	}

	const f_cnt_t fpp = Engine::audioEngine()->framesPerPeriod();

	// clear the buffer
	m_buffer->silenceAllChannels();

	auto logical = logicalBuffers(*m_buffer, m_channelLayout);

	// Mix all play handles into this bus. Native multichannel play handles are
	// converted by speaker role here; stereo play handles feed the front pair.
	bool hasNativeMultichannelInput = false;
	for (PlayHandle* ph = m_playHandlesHead; ph; ph = ph->m_busNext)
	{
		if (auto* multichannel = ph->multichannelBuffer())
		{
			if (multichannel->hasAnySignal())
			{
				m_bufferUsage = true;
				hasNativeMultichannelInput = true;
				addPlanarConverted(
					logicalBuffers(*multichannel, ph->multichannelLayout()),
					ph->multichannelLayout(), logical, m_channelLayout);
			}
			ph->releaseBuffer();
			continue;
		}

		if (ph->buffer())
		{
			if (ph->usesBuffer()
				&& (ph->type() == PlayHandle::Type::NotePlayHandle
					|| !MixHelpers::isSilent(ph->buffer(), fpp)))
			{
				m_bufferUsage = true;

				const auto findRole = [this](SpeakerRole wanted, ch_cnt_t fallback) -> ch_cnt_t {
					for (ch_cnt_t channel = 0; channel < m_channelLayout.channels(); ++channel)
					{
						if (m_channelLayout.role(channel) == wanted) { return channel; }
					}
					return std::min(fallback, static_cast<ch_cnt_t>(m_channelLayout.channels() - 1));
				};

				const auto leftChannel = findRole(SpeakerRole::FrontLeft, 0);
				const auto rightChannel = m_channelLayout.channels() > 1
					? findRole(SpeakerRole::FrontRight, 1) : leftChannel;

				for (f_cnt_t frame = 0; frame < fpp; ++frame)
				{
					const auto& sample = ph->buffer()[frame];
					if (m_channelLayout.channels() == 1)
					{
						logical.bufferPtr(0)[frame] += sample.average();
					}
					else
					{
						logical.bufferPtr(leftChannel)[frame] += sample.left();
						if (rightChannel != leftChannel)
						{
							logical.bufferPtr(rightChannel)[frame] += sample.right();
						}
						else
						{
							logical.bufferPtr(leftChannel)[frame] += sample.right();
						}
					}
				}
			}
			ph->releaseBuffer(); 	// gets rid of playhandle's buffer and sets
									// pointer to null, so if it doesn't get re-acquired we know to skip it next time
		}
	}

	if (m_bufferUsage)
	{
		applyVolumeAndPan(hasNativeMultichannelInput);

		const auto sanitized = Engine::audioEngine()->sanitizationEnabled()
			? m_buffer->sanitizeAll() : false;
		m_corrupted.store(sanitized, std::memory_order_relaxed);

		// Update silence status of all channels for this bus output
		m_buffer->updateAllSilenceFlags();
	}

	if (m_inputDelay.delaySamples() > 0 && (m_bufferUsage || m_inputDelay.hasPendingAudio()))
	{
		if (!m_bufferUsage) { m_buffer->silenceAllChannels(); }
		m_inputDelay.processInPlace(logical, m_bufferUsage);
		m_buffer->updateAllSilenceFlags();
		m_bufferUsage = m_buffer->hasAnySignal();
	}

	// Effects process the host's planar channels directly; channels they do
	// not write stay untouched. Processing runs even for an all-silent period
	// so effect tails can finish correctly.
	const bool anyOutputAfterEffects = processEffects();

	if (m_bufferUsage || anyOutputAfterEffects)
	{
		m_buffer->updateAllSilenceFlags();
	}

	const bool hasOutputSignal = anyOutputAfterEffects || m_bufferUsage;
	if (hasOutputSignal || m_outputDelay.hasPendingAudio())
	{
		if (m_outputDelay.delaySamples() > 0)
		{
			if (!hasOutputSignal) { m_buffer->silenceAllChannels(); }
			m_outputDelay.processInPlace(logical, hasOutputSignal);
			m_buffer->updateAllSilenceFlags();
		}
		// TODO: improve the flow here - convert to pull model
		Engine::mixer()->mixToChannel(*m_buffer, m_channelLayout, m_nextMixerChannel);
		m_bufferUsage = false;
	}

	if (auto* mixer = Engine::mixer())
	{
		mixer->processPluginBusOutputs(*this);
	}
}


void AudioBusHandle::onProcessingFinished()
{
	if (auto* mixer = Engine::mixer())
	{
		mixer->processedBus(*this);
	}
}




void AudioBusHandle::appendPlayHandleUnlocked(PlayHandle* handle)
{
	if (!handle) { return; }
	handle->m_busNext = nullptr;
	if (m_playHandlesTail)
	{
		m_playHandlesTail->m_busNext = handle;
	}
	else
	{
		m_playHandlesHead = handle;
	}
	m_playHandlesTail = handle;
}


void AudioBusHandle::removePlayHandleUnlocked(PlayHandle* handle)
{
	if (!handle) { return; }
	PlayHandle* previous = nullptr;
	for (PlayHandle* current = m_playHandlesHead; current; previous = current, current = current->m_busNext)
	{
		if (current != handle) { continue; }
		if (previous)
		{
			previous->m_busNext = current->m_busNext;
		}
		else
		{
			m_playHandlesHead = current->m_busNext;
		}
		if (m_playHandlesTail == current) { m_playHandlesTail = previous; }
		current->m_busNext = nullptr;
		return;
	}
}


void AudioBusHandle::addPlayHandle(PlayHandle* handle)
{
	if (!handle) { return; }
	if (!AudioEngine::isRenderingThread())
	{
		handle->prepareForBusLayout(m_channelLayout, Engine::audioEngine()->framesPerPeriod());
	}
	QMutexLocker lockGuard(&m_playHandleLock);
	appendPlayHandleUnlocked(handle);
}


void AudioBusHandle::addPlayHandleFromRenderThread(PlayHandle* handle)
{
	// The render thread already holds the engine change lock, so no other thread
	// can mutate the bus while a period is being prepared.
	appendPlayHandleUnlocked(handle);
}


void AudioBusHandle::removePlayHandle(PlayHandle* handle)
{
	QMutexLocker lockGuard(&m_playHandleLock);
	removePlayHandleUnlocked(handle);
}


void AudioBusHandle::removePlayHandleFromRenderThread(PlayHandle* handle)
{
	removePlayHandleUnlocked(handle);
}

} // namespace mxm
