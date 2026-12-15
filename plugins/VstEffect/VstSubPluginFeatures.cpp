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

#include <QDir>
#include <QDirIterator>
#include <QFileInfo>
#include <QLabel>
#include <QSet>

#include "VstSubPluginFeatures.h"
#include "ConfigManager.h"
#include "Effect.h"
#include "WorkstationPaths.h"

namespace mxm
{


VstSubPluginFeatures::VstSubPluginFeatures( Plugin::Type _type ) :
	SubPluginFeatures( _type )
{
}




void VstSubPluginFeatures::fillDescriptionWidget( QWidget * _parent,
													const Key * _key  ) const
{
	new QLabel( QWidget::tr( "Name: " ) + _key->name, _parent );
	new QLabel( QWidget::tr( "File: " ) + _key->attributes["file"], _parent );
}




void VstSubPluginFeatures::listSubPluginKeys( const Plugin::Descriptor * _desc,
														KeyList & _kl ) const
{
	QStringList dlls;
	addPluginsFromDir(&dlls, QString());
	// TODO: eval m_type
	for (const QString& file : dlls)
	{
		EffectKey::AttributeMap am;
		am["file"] = file;
		_kl.push_back( Key( _desc, QFileInfo( file ).baseName(), am ) );
	}
}

void VstSubPluginFeatures::addPluginsFromDir( QStringList* filenames, QString path ) const
{
	Q_UNUSED(path)
	const QStringList filters = {
		QStringLiteral("*.dll")
#ifdef MXM_BUILD_LINUX
		, QStringLiteral("*.so")
#endif
	};

	const QString primaryRoot = WorkstationPaths::normalizePath(ConfigManager::inst()->vstDir());
	const QStringList roots = WorkstationPaths::instance().resolvedPaths(LibraryCategory::Vst2, true);
	QSet<QString> seenFiles;

	for (const QString& root : roots)
	{
		QDir rootDir(root);
		QDirIterator it(root, filters, QDir::Files, QDirIterator::Subdirectories);
		while (it.hasNext())
		{
			const QString absPath = it.next();
			const QString dedupeKey = WorkstationPaths::canonicalDedupeKey(absPath);
			if (seenFiles.contains(dedupeKey)) { continue; }
			seenFiles.insert(dedupeKey);

			// Preserve relative paths for the default VST directory (project compatibility);
			// store absolute paths for additional/standard roots outside vstDir.
			if (!primaryRoot.isEmpty() && WorkstationPaths::canonicalDedupeKey(root) == WorkstationPaths::canonicalDedupeKey(primaryRoot))
			{
				filenames->append(rootDir.relativeFilePath(absPath));
			}
			else
			{
				filenames->append(absPath);
			}
		}
	}
	filenames->sort(Qt::CaseInsensitive);
}


} // namespace mxm
