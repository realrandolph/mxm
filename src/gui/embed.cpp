/*
 * embed.cpp - misc stuff for using embedded resources (linked into binary)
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

#include "embed.h"

#include <algorithm>
#include <cmath>

#include <QColor>
#include <QDir>
#include <QGuiApplication>
#include <QImageReader>
#include <QPainter>
#include <QPalette>
#include <QPixmapCache>
#include <QResource>
#include <QScreen>
#include <QSvgRenderer>
#include <QWidget>

namespace mxm::embed {

namespace {

auto maxScreenDevicePixelRatio() -> qreal
{
	qreal dpr = 1.0;
	if (qGuiApp)
	{
		for (const QScreen* screen : QGuiApplication::screens())
		{
			if (screen) { dpr = std::max(dpr, screen->devicePixelRatio()); }
		}
		dpr = std::max(dpr, qGuiApp->devicePixelRatio());
	}
	return dpr;
}

// QPixmapCache and HiDPI compatible SVG-->QPixmap wrapper
auto loadSvgPixmap(const QString& resourceName, int width, int height, qreal devicePixelRatio) -> QPixmap
{
	// QFile requires the file extension to be present, unlike QImageReader
	QString fileName = resourceName;
	if (!fileName.endsWith(".svg", Qt::CaseInsensitive)) { fileName += ".svg"; }

	QFile file(fileName);
	if (!file.open(QIODevice::ReadOnly))
	{
		qWarning() << "Failed to open resource for SVG: " << resourceName;
		return QPixmap{1, 1};
	}

	QSvgRenderer renderer(file.readAll());
	if (!renderer.isValid())
	{
		qWarning() << "Error loading SVG file: " << resourceName;
		return QPixmap{1, 1};
	}

	// Get the default size of the SVG (without scaling)
	QSize svgSize = renderer.defaultSize();

	// If width/height are provided, use them
	if (width > 0 && height > 0) { svgSize.scale(width, height, Qt::IgnoreAspectRatio); }

	const QSize pixelSize(
		std::max(1, static_cast<int>(std::lround(svgSize.width() * devicePixelRatio))),
		std::max(1, static_cast<int>(std::lround(svgSize.height() * devicePixelRatio))));

	QImage image(pixelSize, QImage::Format_ARGB32_Premultiplied);
	image.fill(Qt::transparent);
	QPainter painter(&image);
	painter.setRenderHint(QPainter::Antialiasing, true);
	painter.setRenderHint(QPainter::SmoothPixmapTransform, true);
	renderer.render(&painter);
	painter.end();

	auto pixmap = QPixmap::fromImage(image);
	pixmap.setDevicePixelRatio(devicePixelRatio);

	return pixmap;
}

auto loadPixmap(const QString& name, int width, int height, const char* const* xpm, qreal devicePixelRatio) -> QPixmap
{
	if (xpm) { return QPixmap{xpm}; }

	const auto resourceName = QDir::isAbsolutePath(name) ? name : "artwork:" + name;
	auto reader = QImageReader{resourceName};

	if (reader.format().toLower() == "svg")
	{
		return loadSvgPixmap(resourceName, width, height, devicePixelRatio);
	}

	if (width > 0 && height > 0) { reader.setScaledSize(QSize{width, height}); }

	const auto pixmap = QPixmap::fromImageReader(&reader);
	if (pixmap.isNull()) {
		qWarning().nospace() << "Error loading icon pixmap " << name << ": " << reader.errorString();
		return QPixmap{1, 1};
	}
	return pixmap;
}

} // namespace

auto getIconPixmap(std::string_view name, int width, int height, const char* const* xpm) -> QPixmap
{
	if (name.empty()) { return QPixmap{}; }

	const qreal dpr = maxScreenDevicePixelRatio();
	const int dprKey = static_cast<int>(std::lround(dpr * 100.0));
	const auto pixmapName = QString::fromUtf8(name.data(), name.size());
	const auto cacheName = (width > 0 && height > 0)
		? QStringLiteral("%1_%2_%3@%4").arg(pixmapName).arg(width).arg(height).arg(dprKey)
		: QStringLiteral("%1@%2").arg(pixmapName).arg(dprKey);

	// Return cached pixmap if it exists
	if (auto pixmap = QPixmap{}; QPixmapCache::find(cacheName, &pixmap)) { return pixmap; }

	// Load the pixmap and cache it before returning
	const auto pixmap = loadPixmap(pixmapName, width, height, xpm, dpr);
	QPixmapCache::insert(cacheName, pixmap);
	return pixmap;
}

auto getTintedIconPixmap(std::string_view name, const QColor& tint, int width, int height) -> QPixmap
{
	if (name.empty()) { return QPixmap{}; }

	const qreal dpr = maxScreenDevicePixelRatio();
	const int dprKey = static_cast<int>(std::lround(dpr * 100.0));
	const auto pixmapName = QString::fromUtf8(name.data(), name.size());
	const auto cacheName = QStringLiteral("%1_%2_%3@%4#%5")
		.arg(pixmapName).arg(width).arg(height).arg(dprKey).arg(tint.rgba(), 8, 16, QLatin1Char('0'));

	if (auto cached = QPixmap{}; QPixmapCache::find(cacheName, &cached)) { return cached; }

	const QPixmap src = getIconPixmap(name, width, height);
	if (src.isNull()) { return src; }

	QImage img(src.size(), QImage::Format_ARGB32_Premultiplied);
	img.setDevicePixelRatio(src.devicePixelRatio());
	img.fill(Qt::transparent);
	QPainter painter(&img);
	painter.drawPixmap(0, 0, src);
	painter.setCompositionMode(QPainter::CompositionMode_SourceIn);
	painter.fillRect(QRect(QPoint(0, 0), logicalSize(src)), tint);
	painter.end();

	QPixmap tinted = QPixmap::fromImage(img);
	tinted.setDevicePixelRatio(src.devicePixelRatio());
	QPixmapCache::insert(cacheName, tinted);
	return tinted;
}

auto getText(std::string_view name) -> QString
{
	const auto resource = QResource{":/" + QString::fromUtf8(name.data(), name.size())};
	if (!resource.isValid())
	{
		qWarning().nospace() << "Error loading text resource '"
			<< QString::fromUtf8(name.data(), name.size()) << "'";
		return {};
	}
	const auto data = resource.uncompressedData();
	if (data.isNull())
	{
		qWarning().nospace() << "Error reading text resource '"
			<< QString::fromUtf8(name.data(), name.size()) << "'";
		return {};
	}
	return QString::fromUtf8(data);
}

void setBackgroundPixmap(::QWidget* widget, const QPixmap& pixmap)
{
	widget->setAutoFillBackground(true);
	QPixmap effective = pixmap;
	const qreal dpr = maxScreenDevicePixelRatio();
	if (!effective.isNull() && dpr > 1.0 && effective.devicePixelRatio() <= 1.0)
	{
		const QSize targetSize(
			std::max(1, static_cast<int>(std::lround(effective.width() * dpr))),
			std::max(1, static_cast<int>(std::lround(effective.height() * dpr))));
		effective = effective.scaled(targetSize, Qt::IgnoreAspectRatio, Qt::SmoothTransformation);
		effective.setDevicePixelRatio(dpr);
	}
	QPalette palette;
	palette.setBrush(widget->backgroundRole(), effective);
	widget->setPalette(palette);
}

} // namespace mxm::embed
