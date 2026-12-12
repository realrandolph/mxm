/*
 * PluginBusRouting.cpp - persistent routing of native plugin audio buses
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

#include "PluginBusRouting.h"

#include <cmath>
#include <utility>

#include <QDebug>
#include <QDomDocument>
#include <QDomElement>

namespace mxm
{

auto PluginBusRouteList::find(bridge::BusDirection direction, const QString& busId) const
	-> const PluginBusRoute*
{
	for (const PluginBusRoute& route : m_routes)
	{
		if (route.direction == direction && route.busId == busId) { return &route; }
	}
	return nullptr;
}

auto PluginBusRouteList::find(bridge::BusDirection direction, const QString& busId)
	-> PluginBusRoute*
{
	for (PluginBusRoute& route : m_routes)
	{
		if (route.direction == direction && route.busId == busId) { return &route; }
	}
	return nullptr;
}

auto PluginBusRouteList::set(const PluginBusRoute& route) -> bool
{
	if (route.busId.isEmpty() || !std::isfinite(route.amount)) { return false; }
	if (auto* existing = find(route.direction, route.busId))
	{
		*existing = route;
		return true;
	}
	m_routes.push_back(route);
	return true;
}

auto PluginBusRouteList::remove(bridge::BusDirection direction, const QString& busId) -> bool
{
	for (auto it = m_routes.begin(); it != m_routes.end(); ++it)
	{
		if (it->direction == direction && it->busId == busId)
		{
			m_routes.erase(it);
			return true;
		}
	}
	return false;
}

void PluginBusRouteList::save(QDomDocument& doc, QDomElement& parent) const
{
	if (m_routes.empty()) { return; }

	auto routesElement = doc.createElement(QStringLiteral("plugin_bus_routes"));
	parent.appendChild(routesElement);
	for (const PluginBusRoute& route : m_routes)
	{
		auto element = doc.createElement(QStringLiteral("route"));
		element.setAttribute(QStringLiteral("direction"),
			route.direction == bridge::BusDirection::Input
				? QStringLiteral("input") : QStringLiteral("output"));
		element.setAttribute(QStringLiteral("bus"), route.busId);
		element.setAttribute(QStringLiteral("channel"), static_cast<int>(route.channel));
		element.setAttribute(QStringLiteral("amount"), static_cast<double>(route.amount));
		saveChannelMapping(doc, element, route.mapping);
		routesElement.appendChild(element);
	}
}

void PluginBusRouteList::load(const QDomElement& parent)
{
	m_routes.clear();
	const auto routesElement = parent.firstChildElement(QStringLiteral("plugin_bus_routes"));
	if (routesElement.isNull()) { return; }

	for (auto element = routesElement.firstChildElement(QStringLiteral("route"));
		!element.isNull(); element = element.nextSiblingElement(QStringLiteral("route")))
	{
		PluginBusRoute route;
		const auto direction = element.attribute(QStringLiteral("direction"));
		if (direction != QStringLiteral("input") && direction != QStringLiteral("output"))
		{
			qWarning("Ignoring plugin bus route with unknown direction \"%s\"",
				qPrintable(direction));
			continue;
		}
		route.direction = direction == QStringLiteral("input")
			? bridge::BusDirection::Input : bridge::BusDirection::Output;
		route.busId = element.attribute(QStringLiteral("bus"));
		bool channelOk = false;
		route.channel = static_cast<mix_ch_t>(
			element.attribute(QStringLiteral("channel")).toUShort(&channelOk));
		bool amountOk = false;
		route.amount = element.attribute(QStringLiteral("amount"), QStringLiteral("1"))
			.toFloat(&amountOk);
		if (!channelOk || !amountOk || route.busId.isEmpty() || !std::isfinite(route.amount))
		{
			qWarning("Ignoring malformed plugin bus route");
			continue;
		}

		const auto mapping = loadChannelMapping(element);
		if (mapping)
		{
			route.mapping = *mapping;
			m_routes.push_back(route);
		}
		else
		{
			// Keep the route even if its mapping is malformed so the problem is
			// visible and repairable instead of silently losing the connection.
			qWarning("Plugin bus route \"%s\" has a malformed channel mapping",
				qPrintable(route.busId));
			route.mapping = AudioChannelMapping{};
			route.loadError = QStringLiteral("The saved channel mapping is malformed.");
			route.active = false;
			m_routes.push_back(route);
		}
	}
}

void saveChannelMapping(
	QDomDocument& doc, QDomElement& element, const AudioChannelMapping& mapping)
{
	if (!mapping.isExplicit()) { return; }

	element.setAttribute(QStringLiteral("channel_mapping"), QStringLiteral("explicit"));
	for (const auto& connection : mapping.connections())
	{
		auto connectionElement = doc.createElement(QStringLiteral("channel_connection"));
		connectionElement.setAttribute(QStringLiteral("source"),
			static_cast<int>(connection.source));
		connectionElement.setAttribute(QStringLiteral("destination"),
			static_cast<int>(connection.destination));
		connectionElement.setAttribute(QStringLiteral("gain"),
			static_cast<double>(connection.gain));
		element.appendChild(connectionElement);
	}
}

auto loadChannelMapping(const QDomElement& element) -> std::optional<AudioChannelMapping>
{
	const auto kind = element.attribute(QStringLiteral("channel_mapping"));
	if (kind.isEmpty()) { return AudioChannelMapping{}; }
	if (kind != QStringLiteral("explicit")) { return std::nullopt; }

	std::vector<AudioChannelMapping::Connection> connections;
	for (auto connection = element.firstChildElement(QStringLiteral("channel_connection"));
		!connection.isNull();
		connection = connection.nextSiblingElement(QStringLiteral("channel_connection")))
	{
		bool sourceOk = false;
		bool destinationOk = false;
		bool gainOk = false;
		const auto source = connection.attribute(QStringLiteral("source")).toUShort(&sourceOk);
		const auto destination = connection.attribute(QStringLiteral("destination"))
			.toUShort(&destinationOk);
		const auto gain = connection.attribute(QStringLiteral("gain"), QStringLiteral("1"))
			.toFloat(&gainOk);
		if (!sourceOk || !destinationOk || !gainOk) { return std::nullopt; }
		connections.push_back({source, destination, gain});
	}

	AudioChannelMapping mapping;
	if (!mapping.setConnections(std::move(connections))) { return std::nullopt; }
	return mapping;
}

} // namespace mxm
