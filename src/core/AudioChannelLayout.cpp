/*
 * AudioChannelLayout.cpp - channel counts, speaker roles and channel mapping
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
 * You should have received a copy of the GNU General Public
 * License along with this program (see COPYING); if not, write to the
 * Free Software Foundation, Inc., 51 Franklin Street, Fifth Floor,
 * Boston, MA 02110-1301 USA.
 *
 */

#include "AudioChannelLayout.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <numbers>

#include <QStringList>

namespace mxm
{

namespace
{

constexpr auto CenterGain = 0.70710678f; // -3 dB
constexpr auto LfeGain = 0.5f;           // -6 dB
constexpr auto SurroundGain = 0.70710678f;

struct StereoGains
{
	float left = 0.f;
	float right = 0.f;
};

struct RoleInfo
{
	const char* name;
	const char* shortLabel;
	float gainLeft;
	float gainRight;
	float posX;
	float posY;
	bool spatial;
	bool height;
};

//! Indexed by SpeakerRole enum value.
constexpr RoleInfo RoleInfos[] = {
	{"?", nullptr, 0.f, 0.f, 0.f, 0.f, false, false},
	{"FL", "L", 1.f, 0.f, -0.86f, 0.86f, true, false},
	{"FR", "R", 0.f, 1.f, 0.86f, 0.86f, true, false},
	{"FC", "C", CenterGain, CenterGain, 0.00f, 0.96f, true, false},
	{"LFE", "LFE", LfeGain, LfeGain, 0.f, 0.f, false, false},
	{"BL", "BL", SurroundGain, 0.f, -0.86f, -0.86f, true, false},
	{"BR", "BR", 0.f, SurroundGain, 0.86f, -0.86f, true, false},
	{"SL", "SL", SurroundGain, 0.f, -0.96f, 0.00f, true, false},
	{"SR", "SR", 0.f, SurroundGain, 0.96f, 0.00f, true, false},
	{"FLC", "LC", CenterGain, CenterGain, -0.45f, 0.92f, true, false},
	{"FRC", "RC", CenterGain, CenterGain, 0.45f, 0.92f, true, false},
	{"BC", "BC", SurroundGain, SurroundGain, 0.00f, -0.96f, true, false},
	{"TFL", "TFL", SurroundGain, 0.f, -0.52f, 0.52f, true, true},
	{"TFR", "TFR", 0.f, SurroundGain, 0.52f, 0.52f, true, true},
	{"TML", "TML", SurroundGain, 0.f, -0.52f, 0.00f, true, true},
	{"TMR", "TMR", 0.f, SurroundGain, 0.52f, 0.00f, true, true},
	{"TBL", "TBL", SurroundGain, 0.f, -0.52f, -0.52f, true, true},
	{"TBR", "TBR", 0.f, SurroundGain, 0.52f, -0.52f, true, true},
};

constexpr auto RoleCount = sizeof(RoleInfos) / sizeof(RoleInfos[0]);

constexpr auto roleInfo(SpeakerRole role) -> const RoleInfo&
{
	const auto index = static_cast<size_t>(role);
	return index < RoleCount ? RoleInfos[index] : RoleInfos[0];
}

auto gainsForRole(SpeakerRole role) -> StereoGains
{
	const auto& info = roleInfo(role);
	return {info.gainLeft, info.gainRight};
}

struct PresetInfo
{
	const char* name;
	const char* text;
	ch_cnt_t channels;
};

constexpr PresetInfo PresetInfos[] = {
	{"Mono", "mono", 1},
	{"Stereo", "stereo", 2},
	{"3.0", "3.0", 3},
	{"4.0 (Quad)", "4.0", 4},
	{"5.0", "5.0", 5},
	{"5.1", "5.1", 6},
	{"6.1", "6.1", 7},
	{"7.1", "7.1", 8},
	{"7.1.2", "7.1.2", 10},
};

//! Discrete layouts preserve channel order but have no speaker roles. The first
//! two channels are mapped left/right and the rest alternate at -3 dB so no
//! channel is silently dropped.
auto gainsForDiscreteChannel(ch_cnt_t channel) -> StereoGains
{
	switch (channel)
	{
	case 0:
		return {1.f, 0.f};
	case 1:
		return {0.f, 1.f};
	default:
		return (channel % 2 == 0) ? StereoGains{CenterGain, 0.f} : StereoGains{0.f, CenterGain};
	}
}

struct ChannelRoute
{
	ch_cnt_t src = 0;
	ch_cnt_t dst = 0;
	float weight = 0.f;
};

constexpr size_t MaxRoutes = 128;

struct ChannelRoutes
{
	std::array<ChannelRoute, MaxRoutes> routes{};
	size_t count = 0;

	void push_back(ChannelRoute r)
	{
		if (count < MaxRoutes)
		{
			routes[count++] = r;
		}
	}

	auto begin() const noexcept { return routes.data(); }
	auto end() const noexcept { return routes.data() + count; }
	auto size() const noexcept -> size_t { return count; }
};

auto gainsForChannel(const AudioChannelLayout& layout, ch_cnt_t channel) -> StereoGains
{
	const auto role = layout.role(channel);
	return role == SpeakerRole::Unknown ? gainsForDiscreteChannel(channel) : gainsForRole(role);
}

auto buildChannelRoutes(const AudioChannelLayout& srcLayout, const AudioChannelLayout& dstLayout)
	-> ChannelRoutes
{
	ChannelRoutes routes;
	const auto srcChannels = srcLayout.channels();
	const auto dstChannels = dstLayout.channels();

	if (srcChannels == 0 || dstChannels == 0)
	{
		return routes;
	}

	// 1. Same layout: direct 1:1 mapping by index
	if (srcLayout == dstLayout)
	{
		for (ch_cnt_t c = 0; c < srcChannels; ++c)
		{
			routes.push_back({c, c, 1.0f});
		}
		return routes;
	}

	auto findDstRole = [&](SpeakerRole role) -> int {
		for (ch_cnt_t d = 0; d < dstChannels; ++d)
		{
			if (dstLayout.role(d) == role)
			{
				return static_cast<int>(d);
			}
		}
		return -1;
	};
	auto addStereoGains = [&](ch_cnt_t src, const StereoGains& gains, ch_cnt_t leftDst,
		ch_cnt_t rightDst)
	{
		if (gains.left > 0.0f) { routes.push_back({src, leftDst, gains.left}); }
		if (gains.right > 0.0f) { routes.push_back({src, rightDst, gains.right}); }
	};

	const auto dstFl = findDstRole(SpeakerRole::FrontLeft);
	const auto dstFr = findDstRole(SpeakerRole::FrontRight);
	const auto dstFc = findDstRole(SpeakerRole::FrontCenter);

	// 2. Destination is mono (1 channel): sum source using downmixFrameToStereo then average L/R
	if (dstChannels == 1)
	{
		if (srcChannels == 1)
		{
			routes.push_back({0, 0, 1.0f});
			return routes;
		}

		for (ch_cnt_t s = 0; s < srcChannels; ++s)
		{
			const auto gains = gainsForChannel(srcLayout, s);
			const auto weight = 0.5f * (gains.left + gains.right);
			if (weight > 0.0f) { routes.push_back({s, 0, weight}); }
		}
		return routes;
	}

	// 3. Destination is stereo (2 known channels): use downmixFrameToStereo (documented gains)
	if (dstChannels == 2 && dstLayout.hasKnownRoles())
	{
		if (srcChannels == 1)
		{
			routes.push_back({0, 0, 1.0f});
			routes.push_back({0, 1, 1.0f});
			return routes;
		}

		for (ch_cnt_t s = 0; s < srcChannels; ++s)
		{
			addStereoGains(s, gainsForChannel(srcLayout, s), 0, 1);
		}
		return routes;
	}

	// 4. Source is mono to multi: put mono into dst FC if present, otherwise FL and FR (or channel 0 if only one)
	if (srcChannels == 1)
	{
		if (dstFc >= 0)
		{
			routes.push_back({0, static_cast<ch_cnt_t>(dstFc), 1.0f});
		}
		else if (dstFl >= 0 && dstFr >= 0)
		{
			routes.push_back({0, static_cast<ch_cnt_t>(dstFl), 1.0f});
			routes.push_back({0, static_cast<ch_cnt_t>(dstFr), 1.0f});
		}
		else if (dstChannels >= 2)
		{
			routes.push_back({0, 0, 1.0f});
			routes.push_back({0, 1, 1.0f});
		}
		else
		{
			routes.push_back({0, 0, 1.0f});
		}
		return routes;
	}

	// 5. Source is stereo to surround: FL/FR map to FL/FR; if dst lacks those roles, map index 0/1
	if (srcChannels == 2 && srcLayout.hasKnownRoles())
	{
		if (dstFl >= 0 && dstFr >= 0)
		{
			routes.push_back({0, static_cast<ch_cnt_t>(dstFl), 1.0f});
			routes.push_back({1, static_cast<ch_cnt_t>(dstFr), 1.0f});
		}
		else
		{
			routes.push_back({0, 0, 1.0f});
			if (dstChannels > 1) { routes.push_back({1, 1, 1.0f}); }
		}
		return routes;
	}

	// 6. Both layouts have known roles: match channels by SpeakerRole
	if (srcLayout.hasKnownRoles() && dstLayout.hasKnownRoles())
	{
		// Destination channels are at least 2 here; roles missing from dst fold by their stereo gains.
		const bool foldToFronts = dstFl >= 0 && dstFr >= 0;
		const auto foldLeft = static_cast<ch_cnt_t>(foldToFronts ? dstFl : 0);
		const auto foldRight = static_cast<ch_cnt_t>(foldToFronts ? dstFr : 1);
		for (ch_cnt_t s = 0; s < srcChannels; ++s)
		{
			const auto role = srcLayout.role(s);
			const auto dstCh = findDstRole(role);
			if (dstCh >= 0)
			{
				routes.push_back({s, static_cast<ch_cnt_t>(dstCh), 1.0f});
			}
			else
			{
				addStereoGains(s, gainsForRole(role), foldLeft, foldRight);
			}
		}
		return routes;
	}

	// 7. Discrete layouts or mixed known/unknown layouts:
	// Map by index for overlapping channels; if dst has fewer channels, fold the remaining
	// src channels into dst channels alternating so signal is not silently discarded.
	for (ch_cnt_t s = 0; s < srcChannels; ++s)
	{
		if (s < dstChannels)
		{
			routes.push_back({s, s, 1.0f});
		}
		else
		{
			const auto dstCh = static_cast<ch_cnt_t>(s % dstChannels);
			routes.push_back({s, dstCh, CenterGain});
		}
	}
	return routes;
}

} // namespace

AudioChannelLayout::AudioChannelLayout(ch_cnt_t channels)
	: m_channels{std::min(channels, MaxChannelsPerLayout)}
{
}

AudioChannelLayout::AudioChannelLayout(ch_cnt_t channels, Roles roles)
	: m_channels{std::min(channels, MaxChannelsPerLayout)}
	, m_roles{roles}
{
	for (ch_cnt_t channel = m_channels; channel < MaxChannelsPerLayout; ++channel)
	{
		m_roles[channel] = SpeakerRole::Unknown;
	}
}

auto AudioChannelLayout::rolesFor(ch_cnt_t channels) -> Roles
{
	// Indexed by channel count; 9 has no standard layout.
	static constexpr Roles kRoles[] = {
		{},
		{SpeakerRole::FrontCenter},
		{SpeakerRole::FrontLeft, SpeakerRole::FrontRight},
		{SpeakerRole::FrontLeft, SpeakerRole::FrontRight, SpeakerRole::FrontCenter},
		{SpeakerRole::FrontLeft, SpeakerRole::FrontRight, SpeakerRole::BackLeft, SpeakerRole::BackRight},
		{SpeakerRole::FrontLeft, SpeakerRole::FrontRight, SpeakerRole::FrontCenter, SpeakerRole::BackLeft,
			SpeakerRole::BackRight},
		{SpeakerRole::FrontLeft, SpeakerRole::FrontRight, SpeakerRole::FrontCenter, SpeakerRole::Lfe,
			SpeakerRole::BackLeft, SpeakerRole::BackRight},
		{SpeakerRole::FrontLeft, SpeakerRole::FrontRight, SpeakerRole::FrontCenter, SpeakerRole::Lfe,
			SpeakerRole::BackLeft, SpeakerRole::BackRight, SpeakerRole::BackCenter},
		{SpeakerRole::FrontLeft, SpeakerRole::FrontRight, SpeakerRole::FrontCenter, SpeakerRole::Lfe,
			SpeakerRole::BackLeft, SpeakerRole::BackRight, SpeakerRole::SideLeft, SpeakerRole::SideRight},
		{},
		// Standard 7.1.2 (Dolby Atmos / ITU-R BS.2051): .2 are overhead middle channels.
		{SpeakerRole::FrontLeft, SpeakerRole::FrontRight, SpeakerRole::FrontCenter, SpeakerRole::Lfe,
			SpeakerRole::BackLeft, SpeakerRole::BackRight, SpeakerRole::SideLeft, SpeakerRole::SideRight,
			SpeakerRole::TopMiddleLeft, SpeakerRole::TopMiddleRight},
	};
	return channels < std::size(kRoles) ? kRoles[channels] : Roles{};
}

auto AudioChannelLayout::presets() -> const std::vector<LayoutPreset>&
{
	static const auto s_presets = [] {
		std::vector<LayoutPreset> list;
		list.reserve(std::size(PresetInfos));
		for (const auto& info : PresetInfos)
		{
			list.push_back({QString::fromLatin1(info.name), standard(info.channels)});
		}
		return list;
	}();
	return s_presets;
}

auto AudioChannelLayout::fromPresetIndex(int index) -> AudioChannelLayout
{
	const auto& list = presets();
	if (index >= 0 && static_cast<size_t>(index) < list.size())
	{
		return list[static_cast<size_t>(index)].layout;
	}
	return AudioChannelLayout{};
}

auto AudioChannelLayout::presetIndex(const AudioChannelLayout& layout) -> int
{
	const auto& list = presets();
	for (size_t index = 0; index < list.size(); ++index)
	{
		if (list[index].layout == layout)
		{
			return static_cast<int>(index);
		}
	}
	return -1;
}

auto AudioChannelLayout::fromString(const QString& text, ch_cnt_t fallbackChannels) -> AudioChannelLayout
{
	const auto value = text.trimmed().toLower();
	if (value.isEmpty()) { return standard(fallbackChannels); }
	for (const auto& info : PresetInfos)
	{
		if (value == QLatin1String(info.text)) { return standard(info.channels); }
	}
	if (value == "quadraphonic" || value == "quad") { return standard(4); }

	if (value.startsWith("discrete:"))
	{
		bool ok = false;
		const auto channels = value.mid(9).toUInt(&ok);
		if (ok) { return discrete(static_cast<ch_cnt_t>(std::min<std::uint64_t>(channels, MaxChannelsPerLayout))); }
	}

	if (value.startsWith("roles:"))
	{
		const auto names = value.mid(6).split(',', Qt::SkipEmptyParts);
		if (!names.isEmpty())
		{
			Roles roles{};
			ch_cnt_t channel = 0;
			for (const auto& name : names)
			{
				if (channel >= MaxChannelsPerLayout) { break; }
				roles[channel++] = speakerRoleFromName(name);
			}
			return AudioChannelLayout{channel, roles};
		}
	}

	return discrete(fallbackChannels);
}

auto AudioChannelLayout::toString() const -> QString
{
	if (m_channels == 0) { return "discrete:0"; }
	for (const auto& info : PresetInfos)
	{
		if (*this == standard(info.channels)) { return QString::fromLatin1(info.text); }
	}

	if (!hasKnownRoles()) { return QStringLiteral("discrete:%1").arg(m_channels); }

	QStringList names;
	for (ch_cnt_t channel = 0; channel < m_channels; ++channel)
	{
		names.append(QString::fromLatin1(speakerRoleName(m_roles[channel])));
	}
	return QStringLiteral("roles:") + names.join(',');
}

auto AudioChannelLayout::displayName() const -> QString
{
	if (m_channels == 0) { return QStringLiteral("Empty"); }
	const auto index = presetIndex(*this);
	if (index >= 0)
	{
		return presets()[static_cast<size_t>(index)].name;
	}
	if (!hasKnownRoles()) { return QStringLiteral("%1-channel discrete").arg(m_channels); }
	return QStringLiteral("%1-channel (%2)").arg(m_channels).arg(toString());
}

auto AudioChannelLayout::role(ch_cnt_t channel) const -> SpeakerRole
{
	return channel < m_channels ? m_roles[channel] : SpeakerRole::Unknown;
}

auto AudioChannelLayout::hasKnownRoles() const -> bool
{
	for (ch_cnt_t channel = 0; channel < m_channels; ++channel)
	{
		if (m_roles[channel] == SpeakerRole::Unknown) { return false; }
	}
	return m_channels > 0;
}

auto AudioChannelLayout::operator==(const AudioChannelLayout& other) const -> bool
{
	return m_channels == other.m_channels && m_roles == other.m_roles;
}

auto speakerRoleName(SpeakerRole role) -> const char*
{
	return roleInfo(role).name;
}

auto speakerRoleFromName(const QString& name) -> SpeakerRole
{
	const auto value = name.trimmed().toUpper();
	for (size_t index = 1; index < RoleCount; ++index)
	{
		if (value == QLatin1String(RoleInfos[index].name))
		{
			return static_cast<SpeakerRole>(index);
		}
	}
	return SpeakerRole::Unknown;
}

void downmixFrameToStereo(
	const float* src, const AudioChannelLayout& layout, float& dstLeft, float& dstRight)
{
	dstLeft = 0.f;
	dstRight = 0.f;

	const auto channels = layout.channels();
	if (channels == 1)
	{
		// A single channel is a mono signal, not a centre-only surround channel.
		dstLeft = dstRight = src[0];
		return;
	}
	for (ch_cnt_t channel = 0; channel < channels; ++channel)
	{
		const auto gains = gainsForChannel(layout, channel);
		dstLeft += src[channel] * gains.left;
		dstRight += src[channel] * gains.right;
	}
}

void downmixToStereo(
	PlanarBufferView<const float> src, const AudioChannelLayout& layout, InterleavedBufferView<float, 2> dst)
{
	assert(src.channels() == layout.channels());
	const auto frames = std::min(src.frames(), dst.frames());
	for (f_cnt_t frame = 0; frame < frames; ++frame)
	{
		float left = 0.f;
		float right = 0.f;
		const auto channels = layout.channels();
		if (channels == 1)
		{
			left = right = src.bufferPtr(0)[frame];
			auto* out = dst.framePtr(frame);
			out[0] = left;
			out[1] = right;
			continue;
		}
		for (ch_cnt_t channel = 0; channel < channels; ++channel)
		{
			const auto gains = gainsForChannel(layout, channel);
			left += src.bufferPtr(channel)[frame] * gains.left;
			right += src.bufferPtr(channel)[frame] * gains.right;
		}
		auto* out = dst.framePtr(frame);
		out[0] = left;
		out[1] = right;
	}
}

void downmixToStereo(
	InterleavedBufferView<const float> src, const AudioChannelLayout& layout, PlanarBufferView<float, 2> dst)
{
	assert(src.channels() == layout.channels());
	const auto frames = std::min(src.frames(), dst.frames());
	for (f_cnt_t frame = 0; frame < frames; ++frame)
	{
		float left = 0.f;
		float right = 0.f;
		downmixFrameToStereo(src.framePtr(frame), layout, left, right);
		dst.bufferPtr(0)[frame] = left;
		dst.bufferPtr(1)[frame] = right;
	}
}

auto convertedDestinationChannels(
	const AudioChannelLayout& srcLayout, const AudioChannelLayout& dstLayout) -> ChannelMask
{
	ChannelMask mask;
	for (const auto& route : buildChannelRoutes(srcLayout, dstLayout))
	{
		mask.set(route.dst);
	}
	return mask;
}

void addFrameConverted(const float* src, const AudioChannelLayout& srcLayout,
	float* dst, const AudioChannelLayout& dstLayout, float gain)
{
	if (gain == 0.0f || srcLayout.channels() == 0 || dstLayout.channels() == 0)
	{
		return;
	}

	const auto routes = buildChannelRoutes(srcLayout, dstLayout);
	for (const auto& route : routes)
	{
		dst[route.dst] += src[route.src] * (route.weight * gain);
	}
}

void addPlanarConverted(PlanarBufferView<const float> src,
	const AudioChannelLayout& srcLayout, PlanarBufferView<float> dst,
	const AudioChannelLayout& dstLayout, float gain)
{
	assert(src.channels() == srcLayout.channels());
	assert(dst.channels() == dstLayout.channels());

	const auto frames = std::min(src.frames(), dst.frames());
	if (frames == 0 || gain == 0.0f || srcLayout.channels() == 0 || dstLayout.channels() == 0)
	{
		return;
	}

	// Fast path for same layout
	if (srcLayout == dstLayout)
	{
		const auto channels = srcLayout.channels();
		for (ch_cnt_t c = 0; c < channels; ++c)
		{
			const float* in = src.bufferPtr(c);
			float* out = dst.bufferPtr(c);
			for (f_cnt_t f = 0; f < frames; ++f)
			{
				out[f] += in[f] * gain;
			}
		}
		return;
	}

	const auto routes = buildChannelRoutes(srcLayout, dstLayout);
	for (const auto& route : routes)
	{
		const float w = route.weight * gain;
		const float* in = src.bufferPtr(route.src);
		float* out = dst.bufferPtr(route.dst);
		for (f_cnt_t f = 0; f < frames; ++f)
		{
			out[f] += in[f] * w;
		}
	}
}

auto speakerRoleShortLabel(SpeakerRole role, ch_cnt_t channelIndex) -> QString
{
	const auto& info = roleInfo(role);
	return info.shortLabel != nullptr
		? QString::fromLatin1(info.shortLabel)
		: QString::number(channelIndex + 1);
}

auto isHeightSpeakerRole(SpeakerRole role) -> bool
{
	return roleInfo(role).height;
}

auto speakerPosition2D(SpeakerRole role) -> SpeakerPosition2D
{
	const auto& info = roleInfo(role);
	return {info.posX, info.posY, info.spatial};
}

void computeSurroundPanGains(const AudioChannelLayout& layout,
	float panX, float panY, float lfeSend, std::span<float> outGains, float panZ)
{
	const auto channels = std::min<std::size_t>(layout.channels(), outGains.size());
	std::fill_n(outGains.begin(), channels, 0.f);
	if (channels == 0) { return; }

	const float x = std::clamp(panX, -1.f, 1.f);
	const float y = std::clamp(panY, -1.f, 1.f);
	const float z = std::clamp(panZ, 0.f, 1.f);
	const float lfe = std::clamp(lfeSend, 0.f, 1.f);

	const float left = x <= 0.f ? 1.f : 1.f - x;
	const float right = x >= 0.f ? 1.f : 1.f + x;
	const float centerX = 1.f - std::abs(x);

	if (channels == 1)
	{
		outGains[0] = 1.f;
		return;
	}
	if (channels == 2)
	{
		outGains[0] = left;
		outGains[1] = right;
		return;
	}

	bool hasFrontCenter = false;
	bool hasSides = false;
	bool hasBacks = false;
	bool hasBackCenter = false;
	bool hasTopFront = false;
	bool hasTopMiddle = false;
	bool hasTopBack = false;
	for (ch_cnt_t ch = 0; ch < channels; ++ch)
	{
		switch (layout.role(ch))
		{
		case SpeakerRole::FrontCenter:    hasFrontCenter = true; break;
		case SpeakerRole::SideLeft:
		case SpeakerRole::SideRight:      hasSides = true; break;
		case SpeakerRole::BackLeft:
		case SpeakerRole::BackRight:      hasBacks = true; break;
		case SpeakerRole::BackCenter:     hasBackCenter = true; break;
		case SpeakerRole::TopFrontLeft:
		case SpeakerRole::TopFrontRight:  hasTopFront = true; break;
		case SpeakerRole::TopMiddleLeft:
		case SpeakerRole::TopMiddleRight: hasTopMiddle = true; break;
		case SpeakerRole::TopBackLeft:
		case SpeakerRole::TopBackRight:   hasTopBack = true; break;
		default: break;
		}
	}

	const bool hasHeights = hasTopFront || hasTopMiddle || hasTopBack;
	constexpr float HalfPi = std::numbers::pi_v<float> * 0.5f;

	// Equal-power elevation crossfade between ear-level bed and overhead height layer.
	// LFE remains strictly independent of X/Y/Z spatial positioning.
	const float bedScale = hasHeights ? std::cos(z * HalfPi) : 1.f;
	const float heightScale = hasHeights ? std::sin(z * HalfPi) : 0.f;

	const float rearAmt = std::clamp(-y, 0.f, 1.f);
	const float frontFocus = std::clamp(y, 0.f, 1.f);

	float frontPlane = 1.f;
	float sidePlane = 0.f;
	float backPlane = 0.f;

	if (hasSides && hasBacks)
	{
		if (rearAmt <= 0.5f)
		{
			const float t = rearAmt * 2.f;
			frontPlane = std::cos(t * HalfPi);
			sidePlane = std::sin(t * HalfPi);
		}
		else
		{
			const float t = (rearAmt - 0.5f) * 2.f;
			frontPlane = 0.f;
			sidePlane = std::cos(t * HalfPi);
			backPlane = std::sin(t * HalfPi);
		}
	}
	else if (hasBacks)
	{
		frontPlane = std::cos(rearAmt * HalfPi);
		backPlane = std::sin(rearAmt * HalfPi);
	}
	else if (hasSides)
	{
		frontPlane = std::cos(rearAmt * HalfPi);
		sidePlane = std::sin(rearAmt * HalfPi);
	}

	float frontLrScale = frontPlane;
	float fcGain = 0.f;
	if (hasFrontCenter && frontFocus > 0.f)
	{
		const float fcBlend = frontFocus * centerX;
		fcGain = frontPlane * std::sin(fcBlend * HalfPi);
		frontLrScale = frontPlane * std::cos(fcBlend * HalfPi);
	}

	float backLrScale = backPlane;
	float bcGain = 0.f;
	if (hasBackCenter && backPlane > 0.f)
	{
		const float bcBlend = rearAmt * centerX;
		bcGain = backPlane * std::sin(bcBlend * HalfPi);
		backLrScale = backPlane * std::cos(bcBlend * HalfPi);
	}

	// Height layer front/middle/back distribution.
	float topFrontPlane = 0.f;
	float topMidPlane = 0.f;
	float topBackPlane = 0.f;
	if (hasHeights)
	{
		if (hasTopMiddle && !hasTopFront && !hasTopBack)
		{
			// Standard 7.1.2: overhead middle pair spans the height field left-to-right.
			topMidPlane = heightScale;
		}
		else if (hasTopFront && hasTopBack)
		{
			const float t = (1.f - y) * 0.5f; // 0 = front, 1 = back
			topFrontPlane = heightScale * std::cos(t * HalfPi);
			topBackPlane = heightScale * std::sin(t * HalfPi);
		}
		else if (hasTopFront)
		{
			topFrontPlane = heightScale;
		}
		else if (hasTopBack)
		{
			topBackPlane = heightScale;
		}
	}

	for (ch_cnt_t ch = 0; ch < channels; ++ch)
	{
		switch (layout.role(ch))
		{
		case SpeakerRole::FrontLeft:
		case SpeakerRole::FrontLeftOfCenter:
			outGains[ch] = bedScale * frontLrScale * left;
			break;
		case SpeakerRole::FrontRight:
		case SpeakerRole::FrontRightOfCenter:
			outGains[ch] = bedScale * frontLrScale * right;
			break;
		case SpeakerRole::FrontCenter:
			outGains[ch] = bedScale * fcGain;
			break;
		case SpeakerRole::SideLeft:
			outGains[ch] = bedScale * sidePlane * left;
			break;
		case SpeakerRole::SideRight:
			outGains[ch] = bedScale * sidePlane * right;
			break;
		case SpeakerRole::BackLeft:
			outGains[ch] = bedScale * backLrScale * left;
			break;
		case SpeakerRole::BackRight:
			outGains[ch] = bedScale * backLrScale * right;
			break;
		case SpeakerRole::BackCenter:
			outGains[ch] = bedScale * bcGain;
			break;
		case SpeakerRole::TopFrontLeft:
			outGains[ch] = topFrontPlane * left;
			break;
		case SpeakerRole::TopFrontRight:
			outGains[ch] = topFrontPlane * right;
			break;
		case SpeakerRole::TopMiddleLeft:
			outGains[ch] = topMidPlane * left;
			break;
		case SpeakerRole::TopMiddleRight:
			outGains[ch] = topMidPlane * right;
			break;
		case SpeakerRole::TopBackLeft:
			outGains[ch] = topBackPlane * left;
			break;
		case SpeakerRole::TopBackRight:
			outGains[ch] = topBackPlane * right;
			break;
		case SpeakerRole::Lfe:
			outGains[ch] = lfe;
			break;
		case SpeakerRole::Unknown:
			if (ch == 0) { outGains[ch] = bedScale * frontLrScale * left; }
			else if (ch == 1) { outGains[ch] = bedScale * frontLrScale * right; }
			break;
		default:
			break;
		}
	}
}

} // namespace mxm
