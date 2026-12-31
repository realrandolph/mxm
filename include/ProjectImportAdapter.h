/*
 * ProjectImportAdapter.h - abstract contract for DAW project import adapters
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

#ifndef MXM_PROJECT_IMPORT_ADAPTER_H
#define MXM_PROJECT_IMPORT_ADAPTER_H

#include <QString>
#include <QVector>

#include "ProjectImportTypes.h"
#include "ProjectSessionTypes.h"
#include "mxm_export.h"

namespace mxm
{

//! Headless contract implemented by each DAW-specific project import adapter.
//! Adapters parse their source format and emit native MXM DataFile XML via
//! NativeProjectBuilder without touching live Song state or GUI widgets.
class MXM_EXPORT IProjectImportAdapter
{
public:
	virtual ~IProjectImportAdapter() = default;

	//! Static metadata describing this adapter (id, display name, file filters).
	virtual ImportAdapterInfo info() const = 0;

	//! Returns true if this adapter can handle the given source file path.
	virtual bool canHandle(const QString& sourcePath) const = 0;

	//! Enumerates selectable project sets inside @p sourcePath (e.g. multiple
	//! .als files inside a project ZIP). Single-project inputs return 1 entry.
	virtual bool inspectCandidates(
		const QString& sourcePath,
		QVector<ImportCandidate>& candidatesOut,
		QString* errorOut = nullptr) const = 0;

	//! Converts @p sourcePath into native MXM XML and staged resources inside
	//! @p stagingDir, populating @p reportOut with structured diagnostics and
	//! asset requirements. Must respect @p callbacks.isCancelled.
	virtual bool convert(
		const QString& sourcePath,
		const ImportOptions& options,
		const QString& stagingDir,
		const ProjectLoadCallbacks& callbacks,
		ImportReport& reportOut) const = 0;
};

} // namespace mxm

#endif // MXM_PROJECT_IMPORT_ADAPTER_H
