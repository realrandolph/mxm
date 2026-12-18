/*
 * Instrument.cpp - base-class for all instrument-plugins (synths, samplers etc)
 *
 * Copyright (c) 2005-2009 Tobias Doerffel <tobydox/at/users.sourceforge.net>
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

#include "Instrument.h"

#include <cmath>
#include <numbers>

#include "AudioChannelBuffer.h"
#include "AudioEngine.h"
#include "DummyInstrument.h"
#include "Engine.h"
#include "InstrumentTrack.h"
#include "MxmPluginBridge.h"
#include "MxmTypes.h"

namespace mxm
{


Instrument::Instrument(InstrumentTrack * _instrument_track,
			const Descriptor * _descriptor,
			const Descriptor::SubPluginFeatures::Key *key,
			Flags flags) :
	Plugin(_descriptor, nullptr/* _instrument_track*/, key),
	m_instrumentTrack( _instrument_track ),
	m_flags(flags),
	m_bridgeOutputLayout(AudioChannelLayout::stereo())
{
}

Instrument::~Instrument() = default;

void Instrument::play( SampleFrame* )
{
	if (pluginBridge()) { playPluginBridge(); }
}




void Instrument::deleteNotePluginData( NotePlayHandle * )
{
}




f_cnt_t Instrument::beatLen( NotePlayHandle * ) const
{
	return( 0 );
}




Instrument *Instrument::instantiate(const QString &_plugin_name,
	InstrumentTrack *_instrument_track, const Descriptor::SubPluginFeatures::Key *key, bool keyFromDnd)
{
	if(keyFromDnd)
		Q_ASSERT(!key);
	// copy from above // TODO! common cleaner func
	Plugin * p = Plugin::instantiateWithKey(_plugin_name, _instrument_track, key, keyFromDnd);
	if(dynamic_cast<Instrument *>(p))
		return dynamic_cast<Instrument *>(p);
	delete p;
	return( new DummyInstrument( _instrument_track ) );
}




bool Instrument::isFromTrack( const Track * _track ) const
{
	return( m_instrumentTrack == _track );
}

// helper function for Instrument::applyFadeIn
static int countZeroCrossings(SampleFrame* buf, f_cnt_t start, f_cnt_t frames)
{
	// zero point crossing counts of all channels
	auto zeroCrossings = std::array<int, DEFAULT_CHANNELS>{};
	// maximum zero point crossing of all channels
	int maxZeroCrossings = 0;

	// determine the zero point crossing counts
	for (f_cnt_t f = start; f < frames; ++f)
	{
		for (ch_cnt_t ch = 0; ch < DEFAULT_CHANNELS; ++ch)
		{
			// we don't want to count [-1, 0, 1] as two crossings
			if ((buf[f - 1][ch] <= 0.0 && buf[f][ch] > 0.0) ||
					(buf[f - 1][ch] >= 0.0 && buf[f][ch] < 0.0))
			{
				++zeroCrossings[ch];
				if (zeroCrossings[ch] > maxZeroCrossings)
				{
					maxZeroCrossings = zeroCrossings[ch];
				}
			}
		}
	}

	return maxZeroCrossings;
}

// helper function for Instrument::applyFadeIn
f_cnt_t getFadeInLength(float maxLength, f_cnt_t frames, int zeroCrossings)
{
	// calculate the length of the fade in
	// Length is inversely proportional to the max of zeroCrossings,
	// because for low frequencies, we need a longer fade in to
	// prevent clicking.
	return (f_cnt_t) (maxLength  / ((float) zeroCrossings / ((float) frames / 128.0f) + 1.0f));
}


void Instrument::applyFadeIn(SampleFrame* buf, NotePlayHandle * n)
{
	const sample_rate_t sr = getSampleRate();
	const float maxFadeInLength = std::max(85.0f, static_cast<float>(sr) * 0.002f);
	const f_cnt_t minFadeInLength = std::max<f_cnt_t>(16, static_cast<f_cnt_t>(sr / 1000));
	const f_cnt_t total = n->totalFramesPlayed();
	if (total == 0)
	{
		const f_cnt_t frames = n->framesLeftForCurrentPeriod();
		if (frames <= 0) { return; }
		const f_cnt_t offset = n->noteOffset();

		// We need to skip the first sample because it almost always
		// produces a zero crossing; it's not helpful while
		// determining the fade in length. Hence 1
		int maxZeroCrossings = frames > 1
			? countZeroCrossings(buf, offset + 1, offset + frames)
			: 0;

		f_cnt_t length = std::max(minFadeInLength, getFadeInLength(maxFadeInLength, frames, maxZeroCrossings));
		n->m_fadeInLength = length;

		// apply raised-cosine fade in
		const f_cnt_t applyLen = std::min(length, frames);
		const float invFadeLen = std::numbers::pi_v<float> / static_cast<float>(n->m_fadeInLength);
		for (f_cnt_t f = 0; f < applyLen; ++f)
		{
			const float fac = 0.5f - 0.5f * std::cos(invFadeLen * static_cast<float>(f));
			for (ch_cnt_t ch = 0; ch < DEFAULT_CHANNELS; ++ch)
			{
				buf[offset + f][ch] *= fac;
			}
		}
	}
	else if (total < n->m_fadeInLength)
	{
		const f_cnt_t frames = n->framesLeftForCurrentPeriod();
		if (frames <= 0) { return; }

		int new_zc = frames > 1 ? countZeroCrossings(buf, 1, frames) : 0;
		const f_cnt_t new_length = std::max(minFadeInLength, getFadeInLength(maxFadeInLength, frames, new_zc));

		for (f_cnt_t f = 0; f < frames; ++f)
		{
			const float currentLength = n->m_fadeInLength * (1.0f - static_cast<float>(f) / frames)
				+ new_length * (static_cast<float>(f) / frames);
			if (total + f >= currentLength || currentLength <= 0.0f)
			{
				n->m_fadeInLength = static_cast<f_cnt_t>(currentLength);
				return;
			}
			const float fac = 0.5f - 0.5f * std::cos(
				std::numbers::pi_v<float> * static_cast<float>(total + f) / currentLength);
			for (ch_cnt_t ch = 0; ch < DEFAULT_CHANNELS; ++ch)
			{
				buf[f][ch] *= fac;
			}
		}
		n->m_fadeInLength = new_length;
	}
}

void Instrument::applyRelease( SampleFrame* buf, const NotePlayHandle * _n )
{
	const auto releaseFrames = desiredReleaseFrames();
	if (releaseFrames <= 0) { return; }

	const auto actualRelease = _n->actualReleaseFramesToDo();
	const auto effectiveRelease = actualRelease > 0
		? std::min(releaseFrames, actualRelease)
		: releaseFrames;
	if (effectiveRelease <= 0) { return; }

	const auto offset = _n->noteOffset();
	const auto framesForPeriod = _n->framesLeftForCurrentPeriod();
	const auto endFrame = _n->framesLeft();
	const auto startFrame = endFrame - std::min(endFrame, effectiveRelease);
	const auto limit = std::min(endFrame, framesForPeriod);

	const float invRelease = std::numbers::pi_v<float> / static_cast<float>(effectiveRelease);
	for (auto f = startFrame; f < limit; ++f)
	{
		const float fac = 0.5f - 0.5f * std::cos(invRelease * static_cast<float>(endFrame - f));
		for (ch_cnt_t ch = 0; ch < DEFAULT_CHANNELS; ++ch)
		{
			buf[offset + f][ch] *= fac;
		}
	}
}

float Instrument::computeReleaseTimeMsByFrameCount(f_cnt_t frames) const
{
	return frames / getSampleRate() * 1000.;
}


void Instrument::updateBridgeOutputBus()
{
	m_bridgeOutputBuffer.reset();
	m_bridgeOutputLayout = AudioChannelLayout::stereo();
	auto* bridge = pluginBridge();
	if (!bridge || !bridge->isValid()) { return; }

	bridge::AudioBusInfo info;
	if (!bridge->audioMainBusInfo(bridge::BusDirection::Output, info)
		|| info.channels <= 0)
	{
		return;
	}

	m_bridgeOutputLayout = info.layout;
	const auto frames = Engine::audioEngine() ? Engine::audioEngine()->framesPerPeriod() : 256;
	m_bridgeOutputBuffer = createChannelBuffer(frames, m_bridgeOutputLayout);
}


void Instrument::playPluginBridge()
{
	auto* bridge = pluginBridge();
	if (!bridge || !bridge->isValid()) { return; }

	const f_cnt_t frames = Engine::audioEngine()->framesPerPeriod();
	bridge->run(frames);
	if (!m_bridgeOutputBuffer || m_bridgeOutputBuffer->frames() < frames) { return; }

	bridge->copyBuffersToLmms(
		logicalBuffers(*m_bridgeOutputBuffer, m_bridgeOutputLayout),
		m_bridgeOutputLayout, frames);
	m_bridgeOutputBuffer->updateAllSilenceFlags();
}


sample_rate_t Instrument::getSampleRate() const
{
	return Engine::audioEngine()->outputSampleRate();
}


QString Instrument::fullDisplayName() const
{
	return instrumentTrack()->displayName();
}


} // namespace mxm
