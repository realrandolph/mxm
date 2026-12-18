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
#include <QStringList>
#include <QVector>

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

struct PluginPublisherCandidate
{
	//! Representative family display name, e.g. "Calf Analyzer".
	QString familyName;
	//! Raw publisher/vendor strings reported by all entries in this family.
	QStringList vendors;
};

struct PluginPublisherInfo
{
	QString label;
	QString key;
};

//! Assigns publisher groups across a set of plugin families. Uses metadata
//! vendors with generic cleanup, and recognizes brand-like leading name tokens
//! shared across families or matching a vendor so legacy format metadata stays
//! grouped together.
MXM_EXPORT QVector<PluginPublisherInfo> assignPluginPublishers(
	const QVector<PluginPublisherCandidate>& families);

//! Maps a sub-plugin key to the identity used by PluginCatalog entries so UI
//! code can look up metadata such as vendor without format-specific parsing.
MXM_EXPORT QString catalogLookupIdForSubPlugin(const Plugin::Descriptor* desc,
	const Plugin::Descriptor::SubPluginFeatures::Key& key);

//! One plugin candidate fed into the grouped tree builder.
struct PluginGroupEntry
{
	QString displayName;
	QString format;
	QString vendor;
};

struct PluginTreeNode
{
	enum class Kind
	{
		Item,
		Family,
		Publisher
	};

	Kind kind = Kind::Item;
	QString label;
	QString toolTip;
	int pluginCount = 1;
	//! Index into the builder's input entries for Kind::Item nodes.
	int entryIndex = -1;
	//! Unique format labels of the node's entries, sorted case-insensitively.
	QStringList formats;
	QVector<PluginTreeNode> children;
};

//! Builds the publisher -> family -> item hierarchy for plugin entries.
//! Single-entry families and single-family publishers are flattened. When
//! groupAcrossFormats is false, families are scoped by vendor (as in the
//! per-format instrument browser); when true, families are matched across
//! formats by normalized family name (as in the effect chooser).
MXM_EXPORT QVector<PluginTreeNode> buildPluginGroupTree(
	const QVector<PluginGroupEntry>& entries,
	bool groupAcrossFormats = false);

} // namespace mxm

#endif // MXM_PLUGIN_GROUPING_H
