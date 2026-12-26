/*
 * ProjectSemanticDiff.h - deterministic semantic comparison engine and Δ formatting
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
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU
 * General Public License for more details.
 *
 * You should have received a copy of the GNU General Public
 * License along with this program (see COPYING); if not, write to the
 * Free Software Foundation, Inc., 51 Franklin Street, Fifth Floor,
 * Boston, MA 02110-1301 USA.
 */

#ifndef MXM_PROJECT_SEMANTIC_DIFF_H
#define MXM_PROJECT_SEMANTIC_DIFF_H

#include <QByteArray>
#include <QDomDocument>
#include <QString>

#include "ProjectWorkingState.h"
#include "mxm_export.h"

namespace mxm
{

//! Headless, deterministic owner-scoped semantic diff engine for MXM/LMMS project XML.
class MXM_EXPORT ProjectSemanticDiff
{
public:
	static constexpr int kSemanticSchemaVersion = 2;
	static constexpr char16_t kDeltaChar = u'\u0394';

	//! Upgrades legacy LMMS / older MXM XML via DataFile without touching live Song or disk.
	//! Transparently decompresses MMPZ/XPTZ payloads when passed raw compressed bytes.
	static QByteArray normalizeToCurrentProjectXml(const QByteArray& rawXml, bool* okOut = nullptr);

	//! Upgrades rawXml via DataFile and projects it to a canonical semantic DOM tree with
	//! non-musical metadata, generated IDs, window/workspace layout, and view state stripped.
	static QDomDocument buildSemanticProjection(const QByteArray& rawXml, bool* okOut = nullptr);

	//! Deterministic SHA-256 hex digest of the canonical semantic projection.
	static QString computeSemanticFingerprint(const QByteArray& rawXml, bool* okOut = nullptr);

	//! Owner-scoped semantic comparison between baselineXml and workingXml.
	static NetChangeSummary compare(const QByteArray& baselineXml,
		const QByteArray& workingXml,
		const QString& opaqueSummary = {});

	//! Returns the uppercase Greek delta symbol (U+0394: "Δ").
	static QString deltaSymbol();

	//! Formats non-zero change counts as e.g. "+3 Δ2 -1". Returns empty string if zero changes.
	static QString formatChangeCounts(const NetChangeSummary& summary);

	//! Formats non-zero category counts as e.g. "+2, Δ1, -1" for tooltips/highlights.
	static QString formatCategoryDelta(int added, int modified, int removed);

	//! Formats toolbar version badge text, e.g. "v1", "v2 +3 Δ2 -1", "New", "v2 …".
	static QString formatVersionSummary(int versionNumber,
		bool hasHistory,
		const NetChangeSummary& summary,
		bool pending = false);

	//! Formats accessible screen-reader summary, e.g. "3 added, 2 modified, 1 removed".
	static QString formatAccessibleChangeSummary(const NetChangeSummary& summary,
		bool pending = false);
};

} // namespace mxm

#endif // MXM_PROJECT_SEMANTIC_DIFF_H
