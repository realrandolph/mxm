/*
 * ProjectFormatVersion.h - authoritative MXM project file format version constants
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

#ifndef MXM_PROJECT_FORMAT_VERSION_H
#define MXM_PROJECT_FORMAT_VERSION_H

#include <string_view>

namespace mxm::ProjectFormat
{

inline constexpr unsigned int CURRENT_FILE_VERSION = 31;
inline constexpr std::string_view SCHEMA_VERSION = "1.0.0";
inline constexpr std::string_view SCHEMA_FILE_NAME = "mxm-project-schema.json";

} // namespace mxm::ProjectFormat

#endif // MXM_PROJECT_FORMAT_VERSION_H
