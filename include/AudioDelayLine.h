/*
 * AudioDelayLine.h - channel-aware real-time delay line for PDC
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
 *
 */

#ifndef MXM_AUDIO_DELAY_LINE_H
#define MXM_AUDIO_DELAY_LINE_H

#include <algorithm>
#include <cstddef>
#include <memory>
#include <vector>

#include "AudioBufferView.h"
#include "AudioChannelBuffer.h"
#include "AudioChannelLayout.h"
#include "MxmTypes.h"

namespace mxm
{

/**
 * @brief Channel-count-independent planar delay line for plugin delay compensation.
 *
 * Prepared strictly on the model thread; audio-thread processing never allocates.
 * A zero-sample delay allocates no storage and is a no-op at render time.
 */
class AudioDelayLine
{
public:
	//! Allocates or resizes storage on the model thread. Unchanged parameters
	//! preserve existing ring-buffer contents to avoid glitches on unrelated edits.
	void prepare(ch_cnt_t channels, f_cnt_t delaySamples)
	{
		if (channels == 0 || delaySamples == 0)
		{
			m_channels = 0;
			m_delaySamples = 0;
			m_writePos = 0;
			m_pendingSamples = 0;
			m_storage.clear();
			return;
		}
		if (m_channels == channels && m_delaySamples == delaySamples)
		{
			return;
		}
		m_channels = channels;
		m_delaySamples = delaySamples;
		m_writePos = 0;
		m_pendingSamples = 0;
		m_storage.assign(static_cast<std::size_t>(channels) * delaySamples, 0.0f);
	}

	//! Clears delayed audio without reallocating.
	void reset()
	{
		std::fill(m_storage.begin(), m_storage.end(), 0.0f);
		m_writePos = 0;
		m_pendingSamples = 0;
	}

	auto channels() const -> ch_cnt_t { return m_channels; }
	auto delaySamples() const -> f_cnt_t { return m_delaySamples; }
	auto hasPendingAudio() const -> bool { return m_delaySamples > 0 && m_pendingSamples > 0; }

	//! Delays @a src into @a dst (in-place when src and dst alias).
	//! Audio-thread safe; never allocates.
	void process(PlanarBufferView<const float> src, PlanarBufferView<float> dst,
		bool inputHasSignal = true)
	{
		const auto frames = std::min(src.frames(), dst.frames());
		if (frames == 0) { return; }

		const auto count = std::min(src.channels(), dst.channels());
		if (m_delaySamples == 0)
		{
			for (ch_cnt_t c = 0; c < count; ++c)
			{
				const float* in = src.bufferPtr(c);
				float* out = dst.bufferPtr(c);
				if (in != out) { std::copy_n(in, frames, out); }
			}
			return;
		}

		const auto activeChannels = std::min(count, m_channels);
		const f_cnt_t delay = m_delaySamples;
		f_cnt_t nextWrite = m_writePos;

		for (ch_cnt_t c = 0; c < activeChannels; ++c)
		{
			float* ring = m_storage.data() + static_cast<std::size_t>(c) * delay;
			const float* in = src.bufferPtr(c);
			float* out = dst.bufferPtr(c);
			f_cnt_t w = m_writePos;
			for (f_cnt_t f = 0; f < frames; ++f)
			{
				const float delayed = ring[w];
				ring[w] = in[f];
				out[f] = delayed;
				if (++w == delay) { w = 0; }
			}
			nextWrite = w;
		}
		m_writePos = nextWrite;
		updatePending(frames, inputHasSignal);
	}

	//! In-place convenience overload.
	void processInPlace(PlanarBufferView<float> buf, bool inputHasSignal = true)
	{
		if (m_delaySamples == 0 || buf.empty()) { return; }
		const PlanarBufferView<const float> src{
			const_cast<const float* const*>(buf.data()), buf.channels(), buf.frames()};
		process(src, buf, inputHasSignal);
	}

	//! Feeds silence into the delay line and writes flushed samples into @a dst.
	void processSilence(PlanarBufferView<float> dst)
	{
		const auto frames = dst.frames();
		if (frames == 0) { return; }

		if (m_delaySamples == 0)
		{
			for (ch_cnt_t c = 0; c < dst.channels(); ++c)
			{
				std::fill_n(dst.bufferPtr(c), frames, 0.0f);
			}
			return;
		}

		const auto activeChannels = std::min(dst.channels(), m_channels);
		const f_cnt_t delay = m_delaySamples;
		f_cnt_t nextWrite = m_writePos;

		for (ch_cnt_t c = 0; c < activeChannels; ++c)
		{
			float* ring = m_storage.data() + static_cast<std::size_t>(c) * delay;
			float* out = dst.bufferPtr(c);
			f_cnt_t w = m_writePos;
			for (f_cnt_t f = 0; f < frames; ++f)
			{
				out[f] = ring[w];
				ring[w] = 0.0f;
				if (++w == delay) { w = 0; }
			}
			nextWrite = w;
		}
		for (ch_cnt_t c = activeChannels; c < dst.channels(); ++c)
		{
			std::fill_n(dst.bufferPtr(c), frames, 0.0f);
		}
		m_writePos = nextWrite;
		updatePending(frames, false);
	}

private:
	void updatePending(f_cnt_t frames, bool inputHasSignal)
	{
		if (inputHasSignal)
		{
			m_pendingSamples = m_delaySamples;
		}
		else if (m_pendingSamples > frames)
		{
			m_pendingSamples -= frames;
		}
		else
		{
			m_pendingSamples = 0;
		}
	}

	ch_cnt_t m_channels = 0;
	f_cnt_t m_delaySamples = 0;
	f_cnt_t m_writePos = 0;
	f_cnt_t m_pendingSamples = 0;
	std::vector<float> m_storage;
};

/**
 * @brief Delay line paired with a model-thread-prepared scratch buffer for
 *        per-edge compensation on sends and plugin bus routes.
 *
 * When delay is 0, no scratch buffer is allocated and apply() returns its
 * source view unchanged.
 */
class AudioDelayCompensator
{
public:
	void prepare(f_cnt_t delaySamples, const AudioChannelLayout& layout, f_cnt_t frames)
	{
		m_delay.prepare(layout.channels(), delaySamples);
		if (delaySamples == 0 || layout.channels() == 0 || frames == 0)
		{
			m_scratch.reset();
			m_layout = {};
			return;
		}
		if (!m_scratch || m_scratch->frames() != frames || m_layout != layout)
		{
			m_layout = layout;
			m_scratch = createChannelBuffer(frames, layout);
		}
	}

	void reset()
	{
		m_delay.reset();
		if (m_scratch) { m_scratch->silenceAllChannels(); }
	}

	auto delaySamples() const -> f_cnt_t { return m_delay.delaySamples(); }
	auto hasPendingAudio() const -> bool { return m_delay.hasPendingAudio(); }

	auto apply(PlanarBufferView<const float> source, bool inputHasSignal = true)
		-> PlanarBufferView<const float>
	{
		if (m_delay.delaySamples() == 0 || !m_scratch) { return source; }
		auto dst = logicalBuffers(*m_scratch, m_layout);
		m_delay.process(source, dst, inputHasSignal);
		return logicalBuffers(static_cast<const AudioBuffer&>(*m_scratch), m_layout);
	}

	auto flushSilence() -> PlanarBufferView<const float>
	{
		if (m_delay.delaySamples() == 0 || !m_scratch) { return {}; }
		auto dst = logicalBuffers(*m_scratch, m_layout);
		m_delay.processSilence(dst);
		return logicalBuffers(static_cast<const AudioBuffer&>(*m_scratch), m_layout);
	}

private:
	AudioDelayLine m_delay;
	AudioChannelLayout m_layout;
	std::unique_ptr<AudioBuffer> m_scratch;
};

} // namespace mxm

#endif // MXM_AUDIO_DELAY_LINE_H
