/*
 * HrtfBinauralRenderer.h - real-time spherical-head HRTF binaural renderer
 *
 * Copyright (c) 2026 MXM contributors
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
 * You should have received a copy of the GNU General Public License along
 * with this program (see COPYING); if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
 */

#ifndef MXM_HRTF_BINAURAL_RENDERER_H
#define MXM_HRTF_BINAURAL_RENDERER_H

#include <array>
#include <cstddef>

#include "AudioBufferView.h"
#include "AudioChannelLayout.h"
#include "MxmTypes.h"
#include "mxm_export.h"

namespace mxm
{

/**
 * @brief Real-time-safe binaural HRTF renderer for surround channel layouts.
 *
 * Spatializes each speaker channel of an @ref AudioChannelLayout to stereo
 * headphones using:
 *  - Woodworth-Schlosberg fractional-sample interaural time difference (ITD),
 *  - Brown-Duda spherical head-shadow interaural level/spectral filter (ILD),
 *  - Pinna front/rear and elevation spectral shaping, and
 *  - Low-passed symmetric mono fold for LFE.
 *
 * All filter and delay state is fixed-size and initialized in prepare();
 * process() performs zero allocations and zero locks.
 */
class MXM_EXPORT HrtfBinauralRenderer
{
public:
	HrtfBinauralRenderer() = default;

	//! Configures speaker filters and ITD delays for @a layout at @a sampleRate.
	//! Call off the real-time path whenever the layout or sample rate changes.
	void prepare(const AudioChannelLayout& layout, sample_rate_t sampleRate);

	//! Zeroes all delay lines and filter states without reallocating (RT-safe).
	void reset();

	auto layout() const -> const AudioChannelLayout& { return m_layout; }
	auto sampleRate() const -> sample_rate_t { return m_sampleRate; }
	auto isPrepared() const -> bool { return m_sampleRate > 0 && m_layout.channels() > 0; }

	//! Renders a planar surround block into an interleaved stereo destination.
	//! Overwrites @a dst. RT-safe.
	void process(PlanarBufferView<const float> src, InterleavedBufferView<float, 2> dst);

	//! Renders a planar surround block into a planar stereo destination.
	//! Overwrites @a dst. RT-safe.
	void process(PlanarBufferView<const float> src, PlanarBufferView<float> dst);

private:
	static constexpr std::size_t DelaySize = 128;
	static constexpr std::size_t DelayMask = DelaySize - 1;

	struct OnePoleShelf
	{
		float b0 = 1.f;
		float b1 = 0.f;
		float a1 = 0.f;
		float x1 = 0.f;
		float y1 = 0.f;

		auto process(float x) -> float
		{
			const float y = b0 * x + b1 * x1 - a1 * y1;
			x1 = x;
			y1 = y;
			return y;
		}
		void reset() { x1 = 0.f; y1 = 0.f; }
	};

	struct Biquad
	{
		float b0 = 1.f;
		float b1 = 0.f;
		float b2 = 0.f;
		float a1 = 0.f;
		float a2 = 0.f;
		float z1 = 0.f;
		float z2 = 0.f;

		auto process(float x) -> float
		{
			const float y = b0 * x + z1;
			z1 = b1 * x - a1 * y + z2;
			z2 = b2 * x - a2 * y;
			return y;
		}
		void reset() { z1 = 0.f; z2 = 0.f; }
	};

	struct EarBranch
	{
		float delaySamples = 0.f;
		float gain = 1.f;
		OnePoleShelf headShadow;
		std::array<float, DelaySize> delayLine{};
		std::size_t writePos = 0;

		auto process(float x) -> float;
		void reset();
	};

	struct ChannelProcessor
	{
		bool active = false;
		bool isLfe = false;
		float lfeGain = 0.5f;
		Biquad spectralFilter;
		EarBranch left;
		EarBranch right;

		void reset();
	};

	void configureChannel(ch_cnt_t ch, SpeakerRole role);
	void processFrame(const float* inFrame, ch_cnt_t channels, float& outLeft, float& outRight);

	AudioChannelLayout m_layout;
	sample_rate_t m_sampleRate = 0;
	std::array<ChannelProcessor, MaxChannelsPerAudioBuffer> m_channels{};
};

} // namespace mxm

#endif // MXM_HRTF_BINAURAL_RENDERER_H
