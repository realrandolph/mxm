/*
 * PluginGrouping.h - Generic metadata-based grouping of related plugin variants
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
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public
 * License along with this program (see COPYING); if not, write to the
 * Free Software Foundation, Inc., 51 Franklin Street, Fifth Floor,
 * Boston, MA 02110-1301 USA.
 */

#ifndef MXM_PLUGIN_GROUPING_H
#define MXM_PLUGIN_GROUPING_H

#include <QString>

#include "Plugin.h"
#include "mxm_export.h"

namespace mxm
{

struct PluginGroupInfo
{
	//! Human-readable family name with conventional variant suffixes removed,
	//! e.g. "LSP Compressor" for "LSP Compressor Stereo".
	QString familyName;
	//! Variant suffix removed from the original display name, if any.
	QString variantName;
	//! Stable normalized key for matching variants within a vendor/format.
	QString familyKey;
	//! Normalized family name without vendor, useful for cross-format matching.
	QString familyNameKey;
	//! True when the display name included a recognized variant suffix.
	bool hasVariant = false;
};

//! Derives a family/variant classification from a plugin display name using
//! generic channel-layout, multiplicity, and scale suffix conventions. No
//! plugin-specific names are hard-coded.
MXM_EXPORT PluginGroupInfo classifyPluginFamily(const QString& displayName,
	const QString& vendor = {}, const QString& formatName = {});

//! Maps a sub-plugin key to the identity used by PluginCatalog entries so UI
//! code can look up metadata such as vendor without format-specific parsing.
MXM_EXPORT QString catalogLookupIdForSubPlugin(const Plugin::Descriptor* desc,
	const Plugin::Descriptor::SubPluginFeatures::Key& key);

} // namespace mxm

#endif // MXM_PLUGIN_GROUPING_H
