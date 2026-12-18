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

#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QPushButton>
#include <QVBoxLayout>

#include "FontHelper.h"
#include "MxmPluginBridge.h"
#include "PluginParameterPanel.h"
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
	if( _ctl != nullptr && _ctl->effect() != nullptr )
	{
		m_plugin = _ctl->effect()->vstPlugin();
		bridge = _ctl->effect()->bridge().get();
	}

	m_panel = new PluginParameterPanel( bridge, this );
	rootLayout->addWidget( m_panel, 1 );

	if( !m_plugin )
	{
		return;
	}

	setWindowTitle( m_plugin->name() );

	m_togglePluginButton = PluginParameterPanel::createHeaderButton(
		tr( "Show GUI" ), this,
		tr( "Open or close the plugin's native editor window" ),
		tr( "Toggle native plugin GUI" ) );
	m_togglePluginButton->setIcon( embed::getIconPixmap( "zoom" ) );
	connect( m_togglePluginButton, SIGNAL( clicked() ), m_plugin, SLOT( toggleUI() ) );
	m_panel->headerLayout()->addWidget( m_togglePluginButton, 0 );

	auto* presetBar = new QWidget( this );
	auto* presetLayout = new QHBoxLayout( presetBar );
	presetLayout->setContentsMargins( 0, 0, 0, 0 );
	presetLayout->setSpacing( 4 );

	m_presetLabel = new QLabel( presetBar );
	m_presetLabel->setFont( adjustedToPixelSize( m_presetLabel->font(), SMALL_FONT_SIZE ) );
	m_presetLabel->setStyleSheet( QStringLiteral( "color: #9aa6b8;" ) );
	m_presetLabel->setSizePolicy( QSizePolicy::Expanding, QSizePolicy::Fixed );
	presetLayout->addWidget( m_presetLabel, 1 );

	m_rolLPresetButton = new QPushButton( presetBar );
	m_rolLPresetButton->setObjectName( "btn-stepper-left" );
	m_rolLPresetButton->setCursor( Qt::PointingHandCursor );
	m_rolLPresetButton->setToolTip( tr( "Previous preset (-)" ) );
	m_rolLPresetButton->setAccessibleName( tr( "Previous preset" ) );
	m_rolLPresetButton->setShortcut( Qt::Key_Minus );
	connect( m_rolLPresetButton, SIGNAL( clicked() ), _ctl, SLOT( rolrPreset() ) );
	connect( m_rolLPresetButton, &QPushButton::clicked, this, &VstEffectControlDialog::updatePresetLabel );
	presetLayout->addWidget( m_rolLPresetButton, 0 );

	m_rolRPresetButton = new QPushButton( presetBar );
	m_rolRPresetButton->setObjectName( "btn-stepper-right" );
	m_rolRPresetButton->setCursor( Qt::PointingHandCursor );
	m_rolRPresetButton->setToolTip( tr( "Next preset (+)" ) );
	m_rolRPresetButton->setAccessibleName( tr( "Next preset" ) );
	m_rolRPresetButton->setShortcut( Qt::Key_Plus );
	connect( m_rolRPresetButton, SIGNAL( clicked() ), _ctl, SLOT( rollPreset() ) );
	connect( m_rolRPresetButton, &QPushButton::clicked, this, &VstEffectControlDialog::updatePresetLabel );
	presetLayout->addWidget( m_rolRPresetButton, 0 );

	_ctl->m_selPresetButton = new QPushButton( presetBar );
	_ctl->m_selPresetButton->setObjectName( "btn-stepper-down" );
	_ctl->m_selPresetButton->setCursor( Qt::PointingHandCursor );
	_ctl->m_selPresetButton->setToolTip( tr( "Select preset" ) );
	_ctl->m_selPresetButton->setAccessibleName( tr( "Select preset" ) );
	auto* menu = new QMenu( _ctl->m_selPresetButton );
	connect( menu, SIGNAL( aboutToShow() ), _ctl, SLOT( updateMenu() ) );
	connect( menu, &QMenu::triggered, this, &VstEffectControlDialog::updatePresetLabel );
	_ctl->m_selPresetButton->setMenu( menu );
	presetLayout->addWidget( _ctl->m_selPresetButton, 0 );

	m_openPresetButton = PluginParameterPanel::createHeaderButton(
		QString(), presetBar,
		tr( "Open VST plugin preset" ),
		tr( "Load VST preset" ) );
	m_openPresetButton->setIcon( embed::getIconPixmap( "project_open", 14, 14 ) );
	m_openPresetButton->setFixedSize( 24, 22 );
	connect( m_openPresetButton, SIGNAL( clicked() ), _ctl, SLOT( openPreset() ) );
	connect( m_openPresetButton, &QPushButton::clicked, this, &VstEffectControlDialog::updatePresetLabel );
	presetLayout->addWidget( m_openPresetButton, 0 );

	m_savePresetButton = PluginParameterPanel::createHeaderButton(
		QString(), presetBar,
		tr( "Save preset" ),
		tr( "Save VST preset" ) );
	m_savePresetButton->setIcon( embed::getIconPixmap( "project_save", 14, 14 ) );
	m_savePresetButton->setFixedSize( 24, 22 );
	connect( m_savePresetButton, SIGNAL( clicked() ), _ctl, SLOT( savePreset() ) );
	presetLayout->addWidget( m_savePresetButton, 0 );

	m_panel->addSubHeaderWidget( presetBar );
	updatePresetLabel();
}


void VstEffectControlDialog::updatePresetLabel()
{
	if( !m_plugin || !m_presetLabel ) { return; }

	const QString vendor = m_plugin->vendorString().trimmed();
	const QString program = m_plugin->currentProgramName().trimmed();
	if( !vendor.isEmpty() && !program.isEmpty() )
	{
		m_presetLabel->setText( QStringLiteral( "%1 — %2" ).arg( vendor, program ) );
	}
	else if( !program.isEmpty() )
	{
		m_presetLabel->setText( program );
	}
	else if( !vendor.isEmpty() )
	{
		m_presetLabel->setText( tr( "by %1" ).arg( vendor ) );
	}
	else
	{
		m_presetLabel->setText( m_plugin->name() );
	}
}


void VstEffectControlDialog::showEvent( QShowEvent * _se )
{
	EffectControlDialog::showEvent( _se );
	updatePresetLabel();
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
