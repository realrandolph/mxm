/*
 * AudioChannelMapping.h - explicit channel routing between audio endpoints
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

#ifndef MXM_AUDIO_CHANNEL_MAPPING_H
#define MXM_AUDIO_CHANNEL_MAPPING_H

#include <algorithm>
#include <cmath>
#include <limits>
#include <utility>
#include <vector>

#include <QString>

#include "AudioBufferView.h"
#include "MxmTypes.h"

namespace mxm
{

/**
 * @brief A channel-count-independent mapping between two audio endpoints.
 *
 * An automatic mapping uses the source and destination channel layouts, so
 * speaker roles are preserved by the normal layout conversion. An explicit
 * mapping replaces that conversion with a list of source-to-destination
 * connections, each with an independent gain. Connections may fan out or sum
 * into the same destination channel. An explicit mapping with no connections
 * intentionally silences the route.
 *
 * The same model is used for mixer sends and can be used for plugin bus I/O.
 * Mapping validation is deliberately separate from the mapping itself: an
 * explicit mapping remains intact when an endpoint layout changes, so callers
 * can report and repair it instead of silently replacing it.
 */
class AudioChannelMapping
{
public:
	struct Connection
	{
		ch_cnt_t source = 0;
		ch_cnt_t destination = 0;
		float gain = 1.0f;
	};

	auto isExplicit() const -> bool { return m_explicit; }
	auto connections() const -> const std::vector<Connection>& { return m_connections; }

	/**
	 * @brief Replaces the mapping with explicit connections.
	 *
	 * An empty list is valid and silences the route intentionally.
	 * @returns false for a non-finite gain; the previous mapping is kept.
	 */
	auto setConnections(std::vector<Connection> connections) -> bool
	{
		for (const auto& connection : connections)
		{
			if (!std::isfinite(connection.gain)) { return false; }
		}
		m_connections = std::move(connections);
		m_explicit = true;
		return true;
	}

	auto addConnection(ch_cnt_t source, ch_cnt_t destination, float gain = 1.0f) -> bool
	{
		if (!std::isfinite(gain)) { return false; }
		m_connections.push_back({source, destination, gain});
		m_explicit = true;
		return true;
	}

	/**
	 * @brief Describes why this mapping cannot be used with the given endpoints.
	 *
	 * Automatic mappings are always valid. Explicit mappings are checked for
	 * source/destination range and finite gain. An empty string means valid.
	 */
	auto validationError(ch_cnt_t sourceChannels, ch_cnt_t destinationChannels) const -> QString
	{
		if (!m_explicit) { return {}; }
		for (const auto& connection : m_connections)
		{
			if (!std::isfinite(connection.gain))
			{
				return QStringLiteral("Connection gain is not finite.");
			}
			if (connection.source >= sourceChannels)
			{
				return QStringLiteral("Source channel %1 is outside the source layout (%2 channels).")
					.arg(connection.source + 1).arg(sourceChannels);
			}
			if (connection.destination >= destinationChannels)
			{
				return QStringLiteral("Destination channel %1 is outside the destination layout (%2 channels).")
					.arg(connection.destination + 1).arg(destinationChannels);
			}
		}
		return {};
	}

	//! True if the mapping can be applied to endpoints with these channel counts.
	auto isValid(ch_cnt_t sourceChannels, ch_cnt_t destinationChannels) const -> bool
	{
		return validationError(sourceChannels, destinationChannels).isEmpty();
	}

private:
	bool m_explicit = false;
	std::vector<Connection> m_connections;
};

//! Adds an explicit channel mapping from @a source into @a destination.
inline void addPlanarMapped(const AudioChannelMapping& mapping,
	PlanarBufferView<const float> source, PlanarBufferView<float> destination,
	float gain = 1.0f, f_cnt_t maxFrames = std::numeric_limits<f_cnt_t>::max())
{
	const auto frames = std::min({source.frames(), destination.frames(), maxFrames});
	if (frames == 0 || gain == 0.0f) { return; }
	for (const auto& connection : mapping.connections())
	{
		const auto* in = source.bufferPtr(connection.source);
		auto* out = destination.bufferPtr(connection.destination);
		const auto connectionGain = connection.gain * gain;
		for (f_cnt_t frame = 0; frame < frames; ++frame)
		{
			out[frame] += in[frame] * connectionGain;
		}
	}
}

} // namespace mxm

#endif // MXM_AUDIO_CHANNEL_MAPPING_H
