/*
 * Vst3EffectControlDialog.cpp - control dialog for VST3 effect plugins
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

#include "Vst3EffectControlDialog.h"

#include <QHBoxLayout>
#include <QPushButton>
#include <QVBoxLayout>

#include "MxmPluginBridge.h"
#include "MxmPluginEditor.h"
#include "PluginParameterPanel.h"
#include "Vst3Effect.h"
#include "Vst3EffectControls.h"
#include "embed.h"

namespace mxm
{
namespace gui
{

Vst3EffectControlDialog::Vst3EffectControlDialog(Vst3EffectControls* controls)
	: EffectControlDialog(controls)
	, m_controls(controls)
{
	auto* layout = new QVBoxLayout(this);
	layout->setContentsMargins(0, 0, 0, 0);
	layout->setSpacing(0);

	MxmPluginBridge* bridge = m_controls->vst3Effect()->bridge().get();
	m_panel = new PluginParameterPanel(bridge, this);
	layout->addWidget(m_panel, 1);

	if (!bridge)
	{
		return;
	}

	if (bridge->hasGui())
	{
		m_toggleGuiButton = PluginParameterPanel::createHeaderButton(
			tr("Show GUI"), this,
			tr("Open or close the plugin's native editor window"),
			tr("Toggle native plugin GUI"));
		m_toggleGuiButton->setCheckable(true);
		m_toggleGuiButton->setChecked(false);
		m_toggleGuiButton->setIcon(embed::getIconPixmap("zoom"));
		connect(m_toggleGuiButton, &QPushButton::clicked, this, &Vst3EffectControlDialog::togglePluginUI);
		m_panel->headerLayout()->addWidget(m_toggleGuiButton, 0);
	}
}

Vst3EffectControlDialog::~Vst3EffectControlDialog()
{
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

void Vst3EffectControlDialog::togglePluginUI()
{
	MxmPluginBridge* bridge = m_controls->vst3Effect()->bridge().get();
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
