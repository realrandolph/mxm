/*
 * PluginBusRoutingView.h - editor for native plugin bus assignments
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

#ifndef MXM_GUI_PLUGIN_BUS_ROUTING_VIEW_H
#define MXM_GUI_PLUGIN_BUS_ROUTING_VIEW_H

#include <optional>

#include "AudioChannelMapping.h"
#include "mxm_export.h"

class QWidget;

namespace mxm
{

class Plugin;

namespace gui
{

/**
 * @brief Shows the shared explicit channel-mapping editor dialog.
 *
 * Returns the edited explicit mapping on accept, or std::nullopt on cancel.
 */
MXM_EXPORT auto editAudioChannelMapping(QWidget* parent, const QString& title,
	const QString& description, int sourceChannels, int destinationChannels,
	const AudioChannelMapping& current) -> std::optional<AudioChannelMapping>;

/**
 * @brief Shows the bus input/output routing editor for one native plugin.
 *
 * Instruments expose their main input bus as an assignable route because they
 * have no hosting audio signal; effects keep their main input implicit.
 */
MXM_EXPORT void showPluginBusRoutingDialog(QWidget* parent, Plugin* plugin);

} // namespace gui
} // namespace mxm

#endif // MXM_GUI_PLUGIN_BUS_ROUTING_VIEW_H
