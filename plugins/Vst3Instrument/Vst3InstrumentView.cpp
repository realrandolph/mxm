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

#include <QPushButton>
#include <QVBoxLayout>

#include "MxmPluginBridge.h"
#include "MxmPluginEditor.h"
#include "PluginBusRouting.h"
#include "PluginBusRoutingView.h"
#include "PluginParameterDialog.h"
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
	layout->setContentsMargins(8, 8, 8, 8);

	MxmPluginBridge* bridge = m_instrument->bridge().get();
	if (!bridge)
	{
		return;
	}

	if (bridge->hasGui())
	{
		m_toggleGuiButton = new QPushButton(tr("Show GUI"), this);
		m_toggleGuiButton->setCheckable(true);
		connect(m_toggleGuiButton, &QPushButton::clicked, this, &Vst3InstrumentView::togglePluginUI);
		layout->addWidget(m_toggleGuiButton);
	}

	m_parametersButton = new QPushButton(
		tr("Parameters (%1)...").arg(bridge->parameterModelCount()), this);
	m_parametersButton->setToolTip(tr("Open generic parameter controls and automation bindings"));
	connect(m_parametersButton, &QPushButton::clicked, this, &Vst3InstrumentView::openParameters);
	layout->addWidget(m_parametersButton);

	m_routingButton = new QPushButton(tr("Plugin bus routing..."), this);
	connect(m_routingButton, &QPushButton::clicked, this, [this]
	{
		showPluginBusRoutingDialog(this, m_instrument);
	});
	layout->addWidget(m_routingButton);

	layout->addStretch();
}

Vst3InstrumentView::~Vst3InstrumentView()
{
	if (m_parameterDialog)
	{
		disconnect(m_parameterDialog, nullptr, this, nullptr);
		m_parameterDialog->close();
		m_parameterDialog->deleteLater();
	}
	if (m_editor)
	{
		// Remove the destroyed() connection before the child widgets are torn
		// down. Otherwise the connection's lambda runs while the editor child is
		// being destroyed and touches m_toggleGuiButton, which may already have
		// been deleted by that point.
		disconnect(m_editor, nullptr, this, nullptr);
		m_editor->setIdleSyncCallback(nullptr);
		m_editor->close();
		m_editor->deleteLater();
	}
}

void Vst3InstrumentView::openParameters()
{
	MxmPluginBridge* bridge = m_instrument->bridge().get();
	if (!bridge) { return; }

	if (!m_parameterDialog)
	{
		const QString title = bridge->plugin() ? bridge->plugin()->name() : m_instrument->displayName();
		m_parameterDialog = new PluginParameterDialog(bridge, title, this);
		connect(m_parameterDialog, &QObject::destroyed, this, [this]() { m_parameterDialog = nullptr; });
	}
	m_parameterDialog->show();
	m_parameterDialog->raise();
	m_parameterDialog->activateWindow();
}

void Vst3InstrumentView::togglePluginUI()
{
	MxmPluginBridge* bridge = m_instrument->bridge().get();
	if (!bridge)
	{
		return;
	}

	if (!m_editor)
	{
		m_editor = new MxmPluginEditor(bridge->plugin(), this);
		m_editor->setIdleSyncCallback([bridge]() { bridge->syncGuiThread(); });
		connect(m_editor, &QWidget::destroyed, this, [this]()
		{
			m_editor = nullptr;
			if (m_toggleGuiButton) { m_toggleGuiButton->setChecked(false); }
		});
		m_editor->open();
	}
	else if (m_editor->isVisible())
	{
		m_editor->close();
	}
	else
	{
		m_editor->open();
	}

	if (m_toggleGuiButton)
	{
		m_toggleGuiButton->setChecked(m_editor && m_editor->isVisible());
	}
}

} // namespace gui
} // namespace mxm
