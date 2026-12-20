/*
 * VstEffectControlDialog.cpp - dialog for displaying VST-effect GUI
 *
 * Copyright (c) 2006-2011 Tobias Doerffel <tobydox/at/users.sourceforge.net>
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

#include "VstEffectControlDialog.h"

#include <QPushButton>
#include <QVBoxLayout>

#include "MxmPluginBridge.h"
#include "PluginParameterPanel.h"
#include "Vst2ParameterView.h"
#include "VstEffect.h"
#include "VstEffectControls.h"
#include "VstPlugin.h"
#include "embed.h"

namespace mxm::gui
{


VstEffectControlDialog::VstEffectControlDialog( VstEffectControls * _ctl ) :
	EffectControlDialog( _ctl ),
	m_plugin( nullptr )
{
	auto* rootLayout = new QVBoxLayout( this );
	rootLayout->setContentsMargins( 0, 0, 0, 0 );
	rootLayout->setSpacing( 0 );

	MxmPluginBridge* bridge = nullptr;
	Vst2Plugin* vst2 = nullptr;
	if( _ctl != nullptr && _ctl->effect() != nullptr )
	{
		m_plugin = _ctl->effect()->vstPlugin();
		vst2 = _ctl->effect()->vst2Plugin();
		bridge = _ctl->effect()->bridge().get();
	}

	m_panel = new PluginParameterPanel( bridge, this );
	rootLayout->addWidget( m_panel, 1 );

	if( !m_plugin )
	{
		return;
	}

	setWindowTitle( m_plugin->name() );

	if( m_plugin->hasEditorFlag() )
	{
		m_togglePluginButton = PluginParameterPanel::createHeaderButton(
			tr( "Show GUI" ), this,
			tr( "Open or close the plugin's native editor window" ),
			tr( "Toggle native plugin GUI" ) );
		m_togglePluginButton->setIcon( embed::getIconPixmap( "zoom" ) );
		connect( m_togglePluginButton, &QPushButton::clicked, m_plugin, &VstPlugin::toggleUI );
		m_panel->headerLayout()->addWidget( m_togglePluginButton, 0 );
	}

	m_presetBar = new Vst2PresetBar(
		Vst2PresetBar::Options{ /*showOpenPlugin=*/false, /*showPanic=*/false, /*preferVendorPrefix=*/true },
		this );
	m_presetBar->setPlugin( vst2 );
	m_panel->addSubHeaderWidget( m_presetBar );
}


void VstEffectControlDialog::showEvent( QShowEvent * _se )
{
	EffectControlDialog::showEvent( _se );
	if( m_presetBar != nullptr ) { m_presetBar->refresh(); }
	// Workaround for a (unexplained) bug where on project-load the effect
	// control window has size 0 and would only restore to the proper size upon
	// moving the window or interacting with it.
	if( parentWidget() )
	{
		parentWidget()->adjustSize();
	}
}


VstEffectControlDialog::~VstEffectControlDialog() = default;


} // namespace mxm::gui
