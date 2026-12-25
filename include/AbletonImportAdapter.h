/*
 * AbletonImportAdapter.h - Ableton Live (.als / .zip) project import adapter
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

#ifndef MXM_ABLETON_IMPORT_ADAPTER_H
#define MXM_ABLETON_IMPORT_ADAPTER_H

#include "ProjectImportAdapter.h"

namespace mxm
{

//! Imports Ableton Live Sets (.als, gzipped or plain XML) and zipped Ableton
//! project folders (.zip, including Collect All and Save) into native MXM
//! project XML via NativeProjectBuilder.
//! Both .als and .zip share one conversion core (convertLiveSetXml).
class MXM_EXPORT AbletonImportAdapter : public IProjectImportAdapter
{
public:
	static constexpr const char* kAdapterId = "ableton-live";

	AbletonImportAdapter() = default;
	~AbletonImportAdapter() override = default;

	ImportAdapterInfo info() const override;
	bool canHandle(const QString& sourcePath) const override;

	bool inspectCandidates(
		const QString& sourcePath,
		QVector<ImportCandidate>& candidatesOut,
		QString* errorOut = nullptr) const override;

	bool convert(
		const QString& sourcePath,
		const ImportOptions& options,
		const QString& stagingDir,
		const ProjectLoadCallbacks& callbacks,
		ImportReport& reportOut) const override;
};

} // namespace mxm

#endif // MXM_ABLETON_IMPORT_ADAPTER_H
