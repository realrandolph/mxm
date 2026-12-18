/*
 * HrtfBinauralRenderer.cpp - real-time spherical-head HRTF binaural renderer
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

#include "HrtfBinauralRenderer.h"

#include <algorithm>
#include <cmath>
#include <numbers>

namespace mxm
{

namespace
{

constexpr float HeadRadiusMeters = 0.0875f;
constexpr float SpeedOfSoundMps = 343.0f;
constexpr float HeadCornerOmega = SpeedOfSoundMps / HeadRadiusMeters; // ~3920 rad/s
constexpr float DegToRad = std::numbers::pi_v<float> / 180.f;

struct SpeakerAngle
{
	float azimuthDeg = 0.f;   // -180..+180 (negative = left, positive = right)
	float elevationDeg = 0.f; // -90..+90
	float nominalGain = 1.f;
	bool isLfe = false;
};

auto speakerAngleForRole(SpeakerRole role, ch_cnt_t channelIndex) -> SpeakerAngle
{
	switch (role)
	{
	case SpeakerRole::FrontLeft:          return {-30.f, 0.f, 0.90f, false};
	case SpeakerRole::FrontRight:         return {+30.f, 0.f, 0.90f, false};
	case SpeakerRole::FrontCenter:        return {0.f, 0.f, 0.72f, false};
	case SpeakerRole::FrontLeftOfCenter:  return {-15.f, 0.f, 0.80f, false};
	case SpeakerRole::FrontRightOfCenter: return {+15.f, 0.f, 0.80f, false};
	case SpeakerRole::SideLeft:           return {-90.f, 0.f, 0.82f, false};
	case SpeakerRole::SideRight:          return {+90.f, 0.f, 0.82f, false};
	case SpeakerRole::BackLeft:           return {-120.f, 0.f, 0.82f, false};
	case SpeakerRole::BackRight:          return {+120.f, 0.f, 0.82f, false};
	case SpeakerRole::BackCenter:         return {180.f, 0.f, 0.72f, false};
	case SpeakerRole::TopFrontLeft:       return {-45.f, +35.f, 0.76f, false};
	case SpeakerRole::TopFrontRight:      return {+45.f, +35.f, 0.76f, false};
	case SpeakerRole::TopMiddleLeft:      return {-90.f, +55.f, 0.78f, false};
	case SpeakerRole::TopMiddleRight:     return {+90.f, +55.f, 0.78f, false};
	case SpeakerRole::TopBackLeft:        return {-135.f, +35.f, 0.76f, false};
	case SpeakerRole::TopBackRight:       return {+135.f, +35.f, 0.76f, false};
	case SpeakerRole::Lfe:                return {0.f, 0.f, 0.50f, true};
	case SpeakerRole::Unknown:
	default:
	{
		// Spread discrete channels symmetrically across the horizontal plane.
		static constexpr std::array<float, 8> discreteAngles{
			-30.f, 30.f, -90.f, 90.f, -120.f, 120.f, -60.f, 60.f
		};
		const float az = discreteAngles[channelIndex % discreteAngles.size()];
		return {az, 0.f, 0.80f, false};
	}
	}
}

void designLowPassBiquad(float sampleRate, float cutoffHz, float q,
	float& b0, float& b1, float& b2, float& a1, float& a2)
{
	const float clampedHz = std::clamp(cutoffHz, 20.f, sampleRate * 0.45f);
	const float w0 = 2.f * std::numbers::pi_v<float> * clampedHz / sampleRate;
	const float cosW0 = std::cos(w0);
	const float alpha = std::sin(w0) / (2.f * q);
	const float a0 = 1.f + alpha;
	b0 = ((1.f - cosW0) * 0.5f) / a0;
	b1 = (1.f - cosW0) / a0;
	b2 = b0;
	a1 = (-2.f * cosW0) / a0;
	a2 = (1.f - alpha) / a0;
}

void designPeakingBiquad(float sampleRate, float freqHz, float q, float gainDb,
	float& b0, float& b1, float& b2, float& a1, float& a2)
{
	const float clampedHz = std::clamp(freqHz, 40.f, sampleRate * 0.45f);
	const float a = std::pow(10.f, gainDb / 40.f);
	const float w0 = 2.f * std::numbers::pi_v<float> * clampedHz / sampleRate;
	const float cosW0 = std::cos(w0);
	const float alpha = std::sin(w0) / (2.f * q);
	const float a0 = 1.f + alpha / a;
	b0 = (1.f + alpha * a) / a0;
	b1 = (-2.f * cosW0) / a0;
	b2 = (1.f - alpha * a) / a0;
	a1 = (-2.f * cosW0) / a0;
	a2 = (1.f - alpha / a) / a0;
}

void designHighShelfBiquad(float sampleRate, float freqHz, float gainDb,
	float& b0, float& b1, float& b2, float& a1, float& a2)
{
	const float clampedHz = std::clamp(freqHz, 80.f, sampleRate * 0.45f);
	const float a = std::pow(10.f, gainDb / 40.f);
	const float w0 = 2.f * std::numbers::pi_v<float> * clampedHz / sampleRate;
	const float cosW0 = std::cos(w0);
	const float sinW0 = std::sin(w0);
	const float sqrtA = std::sqrt(a);
	const float alpha = sinW0 * 0.5f * std::numbers::sqrt2_v<float>;
	const float a0 = (a + 1.f) - (a - 1.f) * cosW0 + 2.f * sqrtA * alpha;
	b0 = (a * ((a + 1.f) + (a - 1.f) * cosW0 + 2.f * sqrtA * alpha)) / a0;
	b1 = (-2.f * a * ((a - 1.f) + (a + 1.f) * cosW0)) / a0;
	b2 = (a * ((a + 1.f) + (a - 1.f) * cosW0 - 2.f * sqrtA * alpha)) / a0;
	a1 = (2.f * ((a - 1.f) - (a + 1.f) * cosW0)) / a0;
	a2 = ((a + 1.f) - (a - 1.f) * cosW0 - 2.f * sqrtA * alpha) / a0;
}

} // namespace

auto HrtfBinauralRenderer::EarBranch::process(float x) -> float
{
	const float filtered = headShadow.process(x) * gain;
	delayLine[writePos] = filtered;

	const float readPos = static_cast<float>(writePos) - delaySamples;
	const auto idx0 = static_cast<std::size_t>(std::floor(readPos)) & DelayMask;
	const auto idx1 = (idx0 + 1) & DelayMask;
	const float frac = readPos - std::floor(readPos);
	const float delayed = delayLine[idx0] + frac * (delayLine[idx1] - delayLine[idx0]);

	writePos = (writePos + 1) & DelayMask;
	return delayed;
}

void HrtfBinauralRenderer::EarBranch::reset()
{
	headShadow.reset();
	delayLine.fill(0.f);
	writePos = 0;
}

void HrtfBinauralRenderer::ChannelProcessor::reset()
{
	spectralFilter.reset();
	left.reset();
	right.reset();
}

void HrtfBinauralRenderer::prepare(const AudioChannelLayout& layout, sample_rate_t sampleRate)
{
	m_layout = layout;
	m_sampleRate = sampleRate > 0 ? sampleRate : sample_rate_t{44100};

	for (auto& proc : m_channels)
	{
		proc = ChannelProcessor{};
	}

	const auto count = std::min<ch_cnt_t>(layout.channels(), MaxChannelsPerAudioBuffer);
	for (ch_cnt_t ch = 0; ch < count; ++ch)
	{
		configureChannel(ch, layout.role(ch));
	}
	reset();
}

void HrtfBinauralRenderer::reset()
{
	for (auto& proc : m_channels)
	{
		proc.reset();
	}
}

void HrtfBinauralRenderer::configureChannel(ch_cnt_t ch, SpeakerRole role)
{
	auto& proc = m_channels[ch];
	proc.active = true;

	const auto spec = speakerAngleForRole(role, ch);
	proc.isLfe = spec.isLfe;
	const float sr = static_cast<float>(m_sampleRate);

	if (spec.isLfe)
	{
		proc.lfeGain = spec.nominalGain;
		designLowPassBiquad(sr, 120.f, 0.70710678f,
			proc.spectralFilter.b0, proc.spectralFilter.b1, proc.spectralFilter.b2,
			proc.spectralFilter.a1, proc.spectralFilter.a2);
		return;
	}

	const float azRad = spec.azimuthDeg * DegToRad;
	const float elRad = spec.elevationDeg * DegToRad;

	// Unit vector toward source in head coordinates: +x = right ear, +y = front, +z = up.
	const float cosEl = std::cos(elRad);
	const float sx = std::sin(azRad) * cosEl;
	const float sy = std::cos(azRad) * cosEl;

	// Woodworth-Schlosberg horizontal ITD: theta in [-pi/2, +pi/2] (+ = right ear closer).
	const float theta = std::asin(std::clamp(sx, -1.f, 1.f));
	const float absTheta = std::abs(theta);
	const float itdSeconds = (HeadRadiusMeters / SpeedOfSoundMps) * (absTheta + std::sin(absTheta));
	const float itdSamples = std::clamp(itdSeconds * sr, 0.f, static_cast<float>(DelaySize - 4));

	proc.left.delaySamples = theta > 0.f ? itdSamples : 0.f;
	proc.right.delaySamples = theta < 0.f ? itdSamples : 0.f;

	// Brown-Duda spherical head-shadow filter:
	//   H(s) = (alpha * s / w0 + 1) / (s / w0 + 1)
	// Unity at DC; at high frequencies alpha > 1 on ipsilateral ear, alpha < 1 on contralateral ear.
	const float k = (2.f * sr) / HeadCornerOmega;
	const auto configureEar = [&](EarBranch& ear, float earDot) {
		// earDot = +1 when facing the ear directly, -1 on opposite side of the head.
		const float alpha = std::clamp(1.0f + 0.55f * earDot, 0.35f, 1.55f);
		const float denom = 1.f + k;
		ear.headShadow.b0 = (1.f + alpha * k) / denom;
		ear.headShadow.b1 = (1.f - alpha * k) / denom;
		ear.headShadow.a1 = (1.f - k) / denom;

		// Mild broadband ILD (~±1.8 dB) complements the HF head shadow.
		const float ildGain = std::pow(10.f, (1.8f * earDot) / 20.f);
		ear.gain = spec.nominalGain * ildGain;
	};

	configureEar(proc.left, -sx);
	configureEar(proc.right, +sx);

	// Pinna spectral cues: front presence, rear high-frequency rolloff, and elevation peak.
	if (spec.elevationDeg > 15.f)
	{
		designPeakingBiquad(sr, 8000.f, 1.4f, +3.5f,
			proc.spectralFilter.b0, proc.spectralFilter.b1, proc.spectralFilter.b2,
			proc.spectralFilter.a1, proc.spectralFilter.a2);
	}
	else if (sy < -0.2f)
	{
		designHighShelfBiquad(sr, 4200.f, -3.5f,
			proc.spectralFilter.b0, proc.spectralFilter.b1, proc.spectralFilter.b2,
			proc.spectralFilter.a1, proc.spectralFilter.a2);
	}
	else if (sy > 0.3f)
	{
		designPeakingBiquad(sr, 3200.f, 1.2f, +1.2f,
			proc.spectralFilter.b0, proc.spectralFilter.b1, proc.spectralFilter.b2,
			proc.spectralFilter.a1, proc.spectralFilter.a2);
	}
}

void HrtfBinauralRenderer::processFrame(
	const float* inFrame, ch_cnt_t channels, float& outLeft, float& outRight)
{
	float sumLeft = 0.f;
	float sumRight = 0.f;

	for (ch_cnt_t ch = 0; ch < channels; ++ch)
	{
		auto& proc = m_channels[ch];
		if (!proc.active) { continue; }
		const float shaped = proc.spectralFilter.process(inFrame[ch]);
		if (proc.isLfe)
		{
			const float sub = shaped * proc.lfeGain;
			sumLeft += sub;
			sumRight += sub;
		}
		else
		{
			sumLeft += proc.left.process(shaped);
			sumRight += proc.right.process(shaped);
		}
	}

	outLeft = sumLeft;
	outRight = sumRight;
}

void HrtfBinauralRenderer::process(
	PlanarBufferView<const float> src, InterleavedBufferView<float, 2> dst)
{
	const f_cnt_t frames = std::min(src.frames(), dst.frames());
	const ch_cnt_t channels = std::min<ch_cnt_t>(
		std::min(src.channels(), m_layout.channels()), MaxChannelsPerAudioBuffer);

	if (channels == 0 || frames == 0)
	{
		for (f_cnt_t f = 0; f < dst.frames(); ++f)
		{
			dst.frame(f)[0] = 0.f;
			dst.frame(f)[1] = 0.f;
		}
		return;
	}

	std::array<float, MaxChannelsPerAudioBuffer> frameSamples{};
	for (f_cnt_t f = 0; f < frames; ++f)
	{
		for (ch_cnt_t ch = 0; ch < channels; ++ch)
		{
			frameSamples[ch] = src.bufferPtr(ch)[f];
		}
		float left = 0.f;
		float right = 0.f;
		processFrame(frameSamples.data(), channels, left, right);
		dst.frame(f)[0] = left;
		dst.frame(f)[1] = right;
	}
}

void HrtfBinauralRenderer::process(
	PlanarBufferView<const float> src, PlanarBufferView<float> dst)
{
	const f_cnt_t frames = std::min(src.frames(), dst.frames());
	if (dst.channels() < 2) { return; }

	const ch_cnt_t channels = std::min<ch_cnt_t>(
		std::min(src.channels(), m_layout.channels()), MaxChannelsPerAudioBuffer);
	auto* leftDst = dst.bufferPtr(0);
	auto* rightDst = dst.bufferPtr(1);

	if (channels == 0 || frames == 0)
	{
		std::fill_n(leftDst, dst.frames(), 0.f);
		std::fill_n(rightDst, dst.frames(), 0.f);
		return;
	}

	std::array<float, MaxChannelsPerAudioBuffer> frameSamples{};
	for (f_cnt_t f = 0; f < frames; ++f)
	{
		for (ch_cnt_t ch = 0; ch < channels; ++ch)
		{
			frameSamples[ch] = src.bufferPtr(ch)[f];
		}
		processFrame(frameSamples.data(), channels, leftDst[f], rightDst[f]);
	}
}

} // namespace mxm
