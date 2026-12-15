/*
 * Vst2ParameterView.h - VST2 program menu helper
 *
 * Copyright (c) 2026 Randolph Nimmer <dolf/at/dolfsdomain.com>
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

#ifndef MXM_VST2_PARAMETER_VIEW_H
#define MXM_VST2_PARAMETER_VIEW_H

#include <functional>

#include "vstbase_export.h"

class QMenu;
class QObject;

namespace mxm
{

class VstPlugin;

//! Rebuilds a VST2 program selector menu and invokes @p onSelect with the chosen index.
VSTBASE_EXPORT void populateVst2ProgramMenu(QMenu* menu, VstPlugin* plugin,
	int currentIndex, QObject* parent, std::function<void(int)> onSelect);

} // namespace mxm

#endif // MXM_VST2_PARAMETER_VIEW_H
