/*
 * VstSubPluginFeatures.cpp - derivation from
 *                            Plugin::Descriptor::SubPluginFeatures for
 *                            hosting VST-plugins
 *
 * Copyright (c) 2006-2009 Tobias Doerffel <tobydox/at/users.sourceforge.net>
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

#include <QCoreApplication>
#include <QFileInfo>
#include <QLabel>

#include "VstSubPluginFeatures.h"
#include "Vst2Manager.h"

namespace mxm
{


VstSubPluginFeatures::VstSubPluginFeatures( Plugin::Type _type ) :
	SubPluginFeatures( _type )
{
	// Ensure the VST2 catalog provider is registered as soon as a VST host
	// descriptor is loaded.
	Vst2Manager::instance();
}




void VstSubPluginFeatures::fillDescriptionWidget( QWidget * _parent,
													const Key * _key  ) const
{
	if( _key == nullptr )
	{
		return;
	}

	const QString file = _key->attributes.value( QStringLiteral("file") );
	const auto entry = Vst2Manager::instance().entryForFile( file );

	new QLabel( QWidget::tr( "Name: " ) + displayName( * _key ), _parent );
	if( entry && !entry->vendor.isEmpty() )
	{
		new QLabel( QWidget::tr( "Vendor: " ) + entry->vendor, _parent );
	}
	new QLabel( QWidget::tr( "File: " ) + file, _parent );
	if( entry && entry->valid )
	{
		new QLabel( QWidget::tr( "Channels: %1 in / %2 out" )
			.arg( entry->inputCount ).arg( entry->outputCount ), _parent );
	}
}




void VstSubPluginFeatures::listSubPluginKeys( const Plugin::Descriptor * _desc,
														KeyList & _kl ) const
{
	Vst2Manager & manager = Vst2Manager::instance();
	manager.ensureStarted();

	for( const Vst2Manager::Entry & entry : manager.entries() )
	{
		if( !entry.valid || entry.file.isEmpty() )
		{
			continue;
		}
		if( m_type == Plugin::Type::Instrument && !entry.isSynth )
		{
			continue;
		}
		if( m_type == Plugin::Type::Effect && entry.isSynth )
		{
			continue;
		}

		Key::AttributeMap attributes;
		attributes[QStringLiteral("file")] = entry.file;
		const QString fallbackName = QFileInfo( entry.file ).baseName();
		const QString keyName = entry.name.isEmpty()
			? fallbackName
			: entry.name;
		_kl.push_back( Key( _desc, keyName, attributes ) );
	}
}




QString VstSubPluginFeatures::displayName( const Key & _k ) const
{
	const QString file = _k.attributes.value( QStringLiteral("file") );
	if( file.isEmpty() )
	{
		return _k.name;
	}

	if( const auto entry = Vst2Manager::instance().entryForFile( file );
		entry && !entry->name.isEmpty() )
	{
		return entry->name;
	}
	return QFileInfo( file ).baseName();
}




QString VstSubPluginFeatures::description( const Key & _k ) const
{
	const QString file = _k.attributes.value( QStringLiteral("file") );
	if( file.isEmpty() )
	{
		return _k.name;
	}

	const auto entry = Vst2Manager::instance().entryForFile( file );
	if( !entry )
	{
		return QFileInfo( file ).baseName() + QStringLiteral( " — " ) + file;
	}

	const QString name = entry->name.isEmpty()
		? QFileInfo( file ).baseName()
		: entry->name;
	const QString kind = entry->isSynth
		? QCoreApplication::translate( "VstSubPluginFeatures", "Instrument" )
		: QCoreApplication::translate( "VstSubPluginFeatures", "Effect" );

	QString text = name;
	if( !entry->vendor.isEmpty() )
	{
		text += QStringLiteral( " (" ) + entry->vendor + QLatin1Char( ')' );
	}
	text += QStringLiteral( " — " ) + kind;
	if( !entry->product.isEmpty() && entry->product != name )
	{
		text += QStringLiteral( ", " ) + entry->product;
	}
	text += QCoreApplication::translate( "VstSubPluginFeatures",
		", %1 in / %2 out" ).arg( entry->inputCount )
			.arg( entry->outputCount );
	text += QStringLiteral( " — " ) + file;
	if( !entry->valid && !entry->diagnostic.isEmpty() )
	{
		text += QStringLiteral( " — " ) + entry->diagnostic;
	}
	return text;
}


} // namespace mxm
