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
 */

#ifndef MXM_AUDIO_CHANNEL_MAPPING_H
#define MXM_AUDIO_CHANNEL_MAPPING_H

#include <cmath>
#include <utility>
#include <vector>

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
 * into the same destination channel.
 *
 * The same model is used for mixer sends and can be used for plugin bus I/O.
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

	//! True if the mapping can be applied to endpoints with these channel counts.
	auto isValid(ch_cnt_t sourceChannels, ch_cnt_t destinationChannels) const -> bool
	{
		if (!m_explicit) { return true; }
		for (const auto& connection : m_connections)
		{
			if (connection.source >= sourceChannels
				|| connection.destination >= destinationChannels
				|| !std::isfinite(connection.gain))
			{
				return false;
			}
		}
		return true;
	}

private:
	bool m_explicit = false;
	std::vector<Connection> m_connections;
};

} // namespace mxm

#endif // MXM_AUDIO_CHANNEL_MAPPING_H
