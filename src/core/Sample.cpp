/*
 * Sample.cpp
 *
 * Copyright (c) 2025 saker <sakertooth@gmail.com>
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

#include "Sample.h"

#include "AudioChannelLayout.h"

namespace mxm {

Sample::Sample(const SampleFrame* data, size_t numFrames, int sampleRate)
	: m_buffer(std::make_shared<SampleBuffer>(data, numFrames, sampleRate))
	, m_startFrame(0)
	, m_endFrame(m_buffer->size())
	, m_loopStartFrame(0)
	, m_loopEndFrame(m_buffer->size())
{
}

Sample::Sample(std::shared_ptr<const SampleBuffer> buffer)
	: m_buffer(buffer)
	, m_startFrame(0)
	, m_endFrame(m_buffer->size())
	, m_loopStartFrame(0)
	, m_loopEndFrame(m_buffer->size())
{
}

Sample::Sample(const Sample& other)
	: m_buffer(other.m_buffer)
	, m_startFrame(other.startFrame())
	, m_endFrame(other.endFrame())
	, m_loopStartFrame(other.loopStartFrame())
	, m_loopEndFrame(other.loopEndFrame())
	, m_amplification(other.amplification())
	, m_frequency(other.frequency())
	, m_reversed(other.reversed())
{
}

Sample::Sample(Sample&& other) noexcept
	: m_buffer(std::move(other.m_buffer))
	, m_startFrame(other.startFrame())
	, m_endFrame(other.endFrame())
	, m_loopStartFrame(other.loopStartFrame())
	, m_loopEndFrame(other.loopEndFrame())
	, m_amplification(other.amplification())
	, m_frequency(other.frequency())
	, m_reversed(other.reversed())
{
}

auto Sample::operator=(const Sample& other) -> Sample&
{
	m_buffer = other.m_buffer;
	m_startFrame = other.startFrame();
	m_endFrame = other.endFrame();
	m_loopStartFrame = other.loopStartFrame();
	m_loopEndFrame = other.loopEndFrame();
	m_amplification = other.amplification();
	m_frequency = other.frequency();
	m_reversed = other.reversed();

	return *this;
}

auto Sample::operator=(Sample&& other) noexcept -> Sample&
{
	m_buffer = std::move(other.m_buffer);
	m_startFrame = other.startFrame();
	m_endFrame = other.endFrame();
	m_loopStartFrame = other.loopStartFrame();
	m_loopEndFrame = other.loopEndFrame();
	m_amplification = other.amplification();
	m_frequency = other.frequency();
	m_reversed = other.reversed();

	return *this;
}

bool Sample::play(SampleFrame* dst, PlaybackState* state, size_t numFrames, Loop loop, double ratio) const
{
	if (!m_buffer || m_buffer->empty() || !state) { return false; }

	state->m_frameIndex = std::max<int>(m_startFrame, state->m_frameIndex);

	const auto sampleRateRatio = static_cast<double>(Engine::audioEngine()->outputSampleRate()) / m_buffer->sampleRate();
	const auto freqRatio = frequency() / DefaultBaseFreq;
	state->m_resampler.setRatio(sampleRateRatio * freqRatio * ratio);

	while (numFrames > 0)
	{
		if (state->m_bufferView.empty())
		{
			const auto rendered = renderInterleaved(state->m_buffer.data(), DEFAULT_BUFFER_SIZE, true, state, loop);
			state->m_bufferView = {state->m_buffer.data(), static_cast<size_t>(rendered) * state->m_channels};
		}

		const auto [inputFramesUsed, outputFramesGenerated] = state->m_resampler.process(
			{state->m_bufferView.data(), state->m_channels, static_cast<f_cnt_t>(state->m_bufferView.size() / state->m_channels)},
			{&dst[0][0], DEFAULT_CHANNELS, static_cast<f_cnt_t>(numFrames)});

		if (inputFramesUsed == 0 && outputFramesGenerated == 0)
		{
			std::fill_n(dst, numFrames, SampleFrame{});
			break;
		}

		state->m_bufferView = state->m_bufferView.subspan(static_cast<size_t>(inputFramesUsed) * state->m_channels);
		dst += outputFramesGenerated;
		numFrames -= outputFramesGenerated;
	}

	return numFrames < Engine::audioEngine()->framesPerPeriod();
}

bool Sample::play(PlanarBufferView<float> dst, const AudioChannelLayout& dstLayout,
	PlaybackState* state, size_t numFrames, Loop loopMode, double ratio) const
{
	if (!m_buffer || m_buffer->empty() || !state) { return false; }

	const auto nativeChannels = m_buffer->channels();
	if (state->m_channels != nativeChannels)
	{
		state->setChannels(nativeChannels);
	}

	state->m_frameIndex = std::max<int>(m_startFrame, state->m_frameIndex);

	const auto sampleRateRatio = static_cast<double>(Engine::audioEngine()->outputSampleRate()) / m_buffer->sampleRate();
	const auto freqRatio = frequency() / DefaultBaseFreq;
	state->m_resampler.setRatio(sampleRateRatio * freqRatio * ratio);

	std::array<float, MaxChannelsPerAudioBuffer> destinationFrame{};
	const auto convertChunk = [&](const float* srcInterleaved, f_cnt_t count, size_t dstStart) {
		for (f_cnt_t f = 0; f < count; ++f)
		{
			const auto dstFrame = static_cast<f_cnt_t>(dstStart + f);
			if (dstFrame >= dst.frames()) { break; }
			std::fill_n(destinationFrame.begin(), dstLayout.channels(), 0.0f);
			addFrameConverted(srcInterleaved + static_cast<size_t>(f) * nativeChannels,
				m_buffer->layout(), destinationFrame.data(), dstLayout);
			for (ch_cnt_t ch = 0; ch < dstLayout.channels() && ch < dst.channels(); ++ch)
			{
				dst.sample(ch, dstFrame) += destinationFrame[ch];
			}
		}
	};

	size_t currentDstFrame = 0;
	size_t remainingFrames = numFrames;

	// libsamplerate introduces a frame of latency even at unity ratio. A
	// unity-ratio native read avoids that and keeps sample identity exact.
	if (state->m_resampler.ratio() == 1.0)
	{
		state->m_bufferView = {};
		while (remainingFrames > 0)
		{
			const auto chunkFrames = static_cast<f_cnt_t>(std::min<size_t>(remainingFrames, DEFAULT_BUFFER_SIZE));
			const auto rendered = renderInterleaved(state->m_buffer.data(), chunkFrames, false, state, loopMode);
			if (rendered == 0) { break; }
			convertChunk(state->m_buffer.data(), rendered, currentDstFrame);
			currentDstFrame += rendered;
			remainingFrames -= rendered;
		}
		return remainingFrames < Engine::audioEngine()->framesPerPeriod();
	}

	while (remainingFrames > 0)
	{
		if (state->m_bufferView.empty())
		{
			const auto rendered = renderInterleaved(state->m_buffer.data(), DEFAULT_BUFFER_SIZE, false, state, loopMode);
			state->m_bufferView = {state->m_buffer.data(), static_cast<size_t>(rendered) * nativeChannels};
		}

		const auto chunkFrames = static_cast<f_cnt_t>(std::min<size_t>(remainingFrames, DEFAULT_BUFFER_SIZE));
		const auto [inputFramesUsed, outputFramesGenerated] = state->m_resampler.process(
			{state->m_bufferView.data(), nativeChannels, static_cast<f_cnt_t>(state->m_bufferView.size() / nativeChannels)},
			{state->m_resampledBuffer.data(), nativeChannels, chunkFrames});

		if (inputFramesUsed == 0 && outputFramesGenerated == 0) { break; }

		state->m_bufferView = state->m_bufferView.subspan(static_cast<size_t>(inputFramesUsed) * nativeChannels);
		convertChunk(state->m_resampledBuffer.data(), outputFramesGenerated, currentDstFrame);
		currentDstFrame += outputFramesGenerated;
		remainingFrames -= outputFramesGenerated;
	}

	return remainingFrames < Engine::audioEngine()->framesPerPeriod();
}

auto Sample::advancePlaybackFrame(PlaybackState* state, Loop loop) const -> int
{
	switch (loop)
	{
	case Loop::Off:
		if (state->m_frameIndex < 0 || state->m_frameIndex >= m_endFrame) { return -1; }
		break;
	case Loop::On:
		if (state->m_frameIndex < m_loopStartFrame && state->m_backwards)
		{
			state->m_frameIndex = m_loopEndFrame - 1;
		}
		else if (state->m_frameIndex >= m_loopEndFrame) { state->m_frameIndex = m_loopStartFrame; }
		break;
	case Loop::PingPong:
		if (state->m_frameIndex < m_loopStartFrame && state->m_backwards)
		{
			state->m_frameIndex = m_loopStartFrame;
			state->m_backwards = false;
		}
		else if (state->m_frameIndex >= m_loopEndFrame)
		{
			state->m_frameIndex = m_loopEndFrame - 1;
			state->m_backwards = true;
		}
		break;
	default:
		break;
	}

	const int current = state->m_frameIndex;
	state->m_backwards ? --state->m_frameIndex : ++state->m_frameIndex;
	return m_reversed ? static_cast<int>(m_buffer->size()) - current - 1 : current;
}

auto Sample::renderInterleaved(float* dst, f_cnt_t size, bool downmixToStereo,
	PlaybackState* state, Loop loop) const -> f_cnt_t
{
	const auto nativeChannels = m_buffer->channels();
	const auto amp = m_amplification.load(std::memory_order_relaxed);
	const auto outChannels = downmixToStereo ? static_cast<ch_cnt_t>(DEFAULT_CHANNELS) : nativeChannels;

	for (f_cnt_t frame = 0; frame < size; ++frame)
	{
		const int sourceFrame = advancePlaybackFrame(state, loop);
		if (sourceFrame < 0) { return frame; }

		const auto* samples = m_buffer->interleavedData() + static_cast<size_t>(sourceFrame) * nativeChannels;
		float* out = dst + static_cast<size_t>(frame) * outChannels;
		if (downmixToStereo && nativeChannels != DEFAULT_CHANNELS)
		{
			float left = 0.f;
			float right = 0.f;
			downmixFrameToStereo(samples, m_buffer->layout(), left, right);
			out[0] = left * amp;
			out[1] = right * amp;
		}
		else
		{
			for (ch_cnt_t ch = 0; ch < outChannels; ++ch)
			{
				out[ch] = samples[ch] * amp;
			}
		}
	}

	return size;
}

auto Sample::sampleDuration() const -> std::chrono::milliseconds
{
	const auto numFrames = endFrame() - startFrame();
	const auto duration = numFrames / static_cast<float>(m_buffer->sampleRate()) * 1000;
	return std::chrono::milliseconds{static_cast<int>(duration)};
}

void Sample::setAllPointFrames(int startFrame, int endFrame, int loopStartFrame, int loopEndFrame)
{
	setStartFrame(startFrame);
	setEndFrame(endFrame);
	setLoopStartFrame(loopStartFrame);
	setLoopEndFrame(loopEndFrame);
}

} // namespace mxm
