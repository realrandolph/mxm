/*
 * Vst2ParameterView.h - generic host controls for VST2 parameters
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

#include <QDialog>

#include "vstbase_export.h"

class QMenu;
class QObject;

namespace mxm
{

class MxmPluginBridge;
class VstPlugin;

//! Rebuilds a VST2 program selector menu and invokes @p onSelect with the chosen index.
VSTBASE_EXPORT void populateVst2ProgramMenu(QMenu* menu, VstPlugin* plugin,
	int currentIndex, QObject* parent, std::function<void(int)> onSelect);

/**
 * A compact host-side control surface for the bridge's VST2 parameters.
 *
 * The knobs edit the authoritative automatable models, so they participate in
 * MXM automation exactly like the pre-bridge VeSTige controls did.
 */
class VSTBASE_EXPORT Vst2ParameterView : public QDialog
{
public:
	explicit Vst2ParameterView(MxmPluginBridge* bridge, QWidget* parent = nullptr);
};

} // namespace mxm

#endif // MXM_VST2_PARAMETER_VIEW_H
