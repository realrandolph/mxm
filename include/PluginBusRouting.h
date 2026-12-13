/*
 * PluginBusRouting.h - persistent routing of native plugin audio buses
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

#ifndef MXM_PLUGIN_BUS_ROUTING_H
#define MXM_PLUGIN_BUS_ROUTING_H

#include <optional>
#include <vector>

#include <QString>

#include "AudioChannelLayout.h"
#include "AudioChannelMapping.h"
#include "MxmBridge.h"
#include "MxmTypes.h"
#include "mxm_export.h"

class QDomDocument;
class QDomElement;

namespace mxm
{

/**
 * @brief One user assignment between a mixer channel and a plugin audio bus.
 *
 * The plugin bus is referenced by its stable adapter id, never by its current
 * index. The transient fields below are prepared by the mixer routing graph on
 * the model thread; they are not serialized and are safe to read from audio.
 */
struct PluginBusRoute
{
	bridge::BusDirection direction = bridge::BusDirection::Input;
	QString busId;
	mix_ch_t channel = 0;
	AudioChannelMapping mapping;
	float amount = 1.0f;

	// Prepared routing state (not serialized).
	int busIndex = -1;
	AudioChannelLayout busLayout;
	bool active = true;
	QString error;
	QString loadError;
};

/**
 * @brief Persistent plugin bus assignments owned by one plugin host.
 */
class MXM_EXPORT PluginBusRouteList
{
public:
	auto routes() const -> const std::vector<PluginBusRoute>& { return m_routes; }
	auto routes() -> std::vector<PluginBusRoute>& { return m_routes; }
	auto find(bridge::BusDirection direction, const QString& busId) const -> const PluginBusRoute*;
	auto find(bridge::BusDirection direction, const QString& busId) -> PluginBusRoute*;

	//! Adds or replaces the assignment for the route's bus.
	auto set(const PluginBusRoute& route) -> bool;
	auto remove(bridge::BusDirection direction, const QString& busId) -> bool;
	void clear() { m_routes.clear(); }

	void save(QDomDocument& doc, QDomElement& parent) const;
	void load(const QDomElement& parent);

private:
	std::vector<PluginBusRoute> m_routes;
};

//! Serializes an explicit channel mapping onto @a element. Automatic mappings
//! write nothing, keeping old projects and unaffected routes compact.
MXM_EXPORT void saveChannelMapping(
	QDomDocument& doc, QDomElement& element, const AudioChannelMapping& mapping);

//! Loads the mapping written by saveChannelMapping(). Returns std::nullopt for
//! a malformed mapping so callers can keep and report the route itself.
MXM_EXPORT auto loadChannelMapping(const QDomElement& element)
	-> std::optional<AudioChannelMapping>;

} // namespace mxm

#endif // MXM_PLUGIN_BUS_ROUTING_H
