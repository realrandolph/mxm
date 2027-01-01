/*
 * embed.h - misc. stuff for using embedded data (resources linked into binary)
 *
 * Copyright (c) 2004-2009 Tobias Doerffel <tobydox/at/users.sourceforge.net>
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

#ifndef MXM_EMBED_H
#define MXM_EMBED_H

#include <string>
#include <string_view>

#include <QPixmap>
#include <QString>

#include "mxm_export.h"
#ifdef PLUGIN_NAME
#include "MxmCommonMacros.h"
#endif

class QWidget;

namespace mxm {

namespace embed {

//! @brief Return an image for the icon pixmap cache.
//! @param name Identifier for the pixmap. If it is not in the icon pixmap cache, it will be loaded from the artwork
//! QDir search paths (exceptions are compiled-in XPMs, you need to provide @p xpm for loading them).
//! @param width A specific pixmap width. When this and @p height are provided, the pixmap is cached.
//! @param height A specific pixmap height. When this and @p width are provided, the pixmap is cached.
//! @param xpm Must be XPM data if the source should be raw XPM data instead of a file
auto MXM_EXPORT getIconPixmap(
	std::string_view name,
	int width = -1,
	int height = -1,
	const char* const* xpm = nullptr
) -> QPixmap;

//! Return a HiDPI-safe icon pixmap tinted with @p tint (preserving alpha).
auto MXM_EXPORT getTintedIconPixmap(
	std::string_view name,
	const QColor& tint,
	int width = -1,
	int height = -1
) -> QPixmap;

auto MXM_EXPORT getText(std::string_view name) -> QString;

//! Clear the pixmap cache and reload theme-dependent pixmaps/icons on live widgets.
void MXM_EXPORT refreshThemePixmaps();

//! Fill @a widget with @a pixmap. Replaces the repeated palette boilerplate in plugin views.
void MXM_EXPORT setBackgroundPixmap(::QWidget* widget, const QPixmap& pixmap);

//! @brief Temporary shim for QPixmap::deviceIndependentSize.
//! @param pixmap The pixmap to get the size of.
//! @return The device-independent size of the pixmap.
inline auto logicalSize(const QPixmap& pixmap) noexcept
{
	return pixmap.deviceIndependentSize().toSize();
}

} // namespace embed

class PixmapLoader
{
public:
	PixmapLoader() = default;

	explicit PixmapLoader(std::string name, const char* const* xpm = nullptr) :
		m_name{std::move(name)},
		m_xpm{xpm}
	{ }

	virtual ~PixmapLoader() = default;

	auto pixmap(int width = -1, int height = -1) const -> QPixmap
	{
		return embed::getIconPixmap(m_name, width, height, m_xpm);
	}

	auto pixmapName() const -> const std::string& { return m_name; }

private:
	std::string m_name;
	const char* const* m_xpm = nullptr;
};

#ifdef PLUGIN_NAME

class PluginPixmapLoader : public PixmapLoader
{
public:
	PluginPixmapLoader() = default;

	explicit PluginPixmapLoader(std::string name, const char* const* xpm = nullptr) :
		PixmapLoader{MXM_STRINGIFY(PLUGIN_NAME) "/" + name, xpm}
	{ }
};

namespace PLUGIN_NAME {

inline auto getIconPixmap(std::string_view name,
	int width = -1, int height = -1, const char* const* xpm = nullptr) -> QPixmap
{
	return PluginPixmapLoader{std::string{name}, xpm}.pixmap(width, height);
}

} // namespace PLUGIN_NAME

#endif // PLUGIN_NAME

} // namespace mxm

#endif // MXM_EMBED_H
