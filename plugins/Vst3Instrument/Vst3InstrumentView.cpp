/*
 * Vst3InstrumentView.cpp - view for VST3 instrument plugins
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

#include "Vst3InstrumentView.h"

#include <QHBoxLayout>
#include <QPushButton>
#include <QVBoxLayout>

#include "MxmPluginBridge.h"
#include "PluginBusRouting.h"
#include "PluginBusRoutingView.h"
#include "PluginParameterPanel.h"
#include "Vst3Instrument.h"

namespace mxm
{
namespace gui
{

Vst3InstrumentView::Vst3InstrumentView(Vst3Instrument* instrument, QWidget* parent)
	: InstrumentView(instrument, parent)
	, m_instrument(instrument)
{
	setAutoFillBackground(true);

	auto* layout = new QVBoxLayout(this);
	layout->setContentsMargins(0, 0, 0, 0);
	layout->setSpacing(0);

	MxmPluginBridge* bridge = m_instrument->bridge().get();
	auto* panel = new PluginParameterPanel(bridge, this);
	layout->addWidget(panel, 1);

	if (!bridge) { return; }

	panel->attachNativeEditorToggle(bridge);

	auto* routingButton = PluginParameterPanel::createHeaderButton(
		tr("Routing..."), this,
		tr("Configure plugin audio bus routing"),
		tr("Plugin bus routing"));
	connect(routingButton, &QPushButton::clicked, this, [this]
	{
		showPluginBusRoutingDialog(this, m_instrument);
	});
	panel->headerLayout()->addWidget(routingButton, 0);
	panel->scaffold()->updateHeaderVisibility();
}

} // namespace gui
} // namespace mxm
