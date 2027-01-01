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
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>

#include <QAbstractButton>
#include <QAction>
#include <QApplication>
#include <QColor>
#include <QDir>
#include <QGuiApplication>
#include <QImageReader>
#include <QLabel>
#include <QListWidget>
#include <QPainter>
#include <QPalette>
#include <QPixmapCache>
#include <QResource>
#include <QScreen>
#include <QSet>
#include <QSvgRenderer>
#include <QTabBar>
#include <QTableWidget>
#include <QTreeWidget>
#include <QWidget>

namespace mxm::embed {

namespace {

struct PixmapSource
{
	std::string name;
	int width = -1;
	int height = -1;
	const char* const* xpm = nullptr;
};

std::mutex g_pixmapSourcesMutex;
std::unordered_map<qint64, PixmapSource> g_pixmapSources;

auto lookupPixmapSource(const std::unordered_map<qint64, PixmapSource>& sources,
	const QPixmap& pixmap) -> std::optional<PixmapSource>
{
	if (pixmap.isNull())
	{
		return std::nullopt;
	}
	const auto it = sources.find(pixmap.cacheKey());
	if (it == sources.end())
	{
		return std::nullopt;
	}
	return it->second;
}

auto reloadPixmap(const std::unordered_map<qint64, PixmapSource>& sources,
	const QPixmap& oldPixmap) -> QPixmap
{
	const auto source = lookupPixmapSource(sources, oldPixmap);
	if (!source.has_value())
	{
		return {};
	}
	return mxm::embed::getIconPixmap(
		source->name, source->width, source->height, source->xpm);
}

auto reloadIcon(const std::unordered_map<qint64, PixmapSource>& sources,
	const QIcon& oldIcon) -> QIcon
{
	if (oldIcon.isNull())
	{
		return {};
	}
	const QList<QSize> sizes = oldIcon.availableSizes();
	if (sizes.isEmpty())
	{
		return {};
	}
	QIcon refreshed;
	bool changed = false;
	for (const QSize& size : sizes)
	{
		const QPixmap oldPixmap = oldIcon.pixmap(size);
		QPixmap newPixmap = reloadPixmap(sources, oldPixmap);
		if (!newPixmap.isNull())
		{
			refreshed.addPixmap(newPixmap);
			changed = true;
		}
		else
		{
			refreshed.addPixmap(oldPixmap);
		}
	}
	return changed ? refreshed : QIcon{};
}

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
	if (auto pixmap = QPixmap{}; QPixmapCache::find(cacheName, &pixmap))
	{
		if (!xpm)
		{
			std::lock_guard<std::mutex> lock(g_pixmapSourcesMutex);
			g_pixmapSources[pixmap.cacheKey()] = PixmapSource{std::string(name), width, height, xpm};
		}
		return pixmap;
	}

	// Load the pixmap and cache it before returning
	const auto pixmap = loadPixmap(pixmapName, width, height, xpm, dpr);
	QPixmapCache::insert(cacheName, pixmap);
	if (!xpm && !pixmap.isNull())
	{
		std::lock_guard<std::mutex> lock(g_pixmapSourcesMutex);
		g_pixmapSources[pixmap.cacheKey()] = PixmapSource{std::string(name), width, height, xpm};
	}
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

void refreshThemePixmaps()
{
	std::unordered_map<qint64, PixmapSource> oldSources;
	{
		std::lock_guard<std::mutex> lock(g_pixmapSourcesMutex);
		oldSources.swap(g_pixmapSources);
	}
	QPixmapCache::clear();

	const QWidgetList widgets = QApplication::allWidgets();
	QSet<QAction*> actions;

	auto refreshAction = [&](QAction* action) {
		if (!action || action->icon().isNull())
		{
			return;
		}
		const QIcon refreshed = reloadIcon(oldSources, action->icon());
		if (!refreshed.isNull())
		{
			action->setIcon(refreshed);
		}
	};

	auto refreshItemIcon = [&](const QIcon& icon) -> QIcon {
		const QIcon refreshed = reloadIcon(oldSources, icon);
		return refreshed.isNull() ? icon : refreshed;
	};

	for (QWidget* widget : widgets)
	{
		if (!widget)
		{
			continue;
		}
		if (auto* label = qobject_cast<QLabel*>(widget))
		{
			const QPixmap oldPixmap = label->pixmap();
			QPixmap newPixmap = reloadPixmap(oldSources, oldPixmap);
			if (!newPixmap.isNull())
			{
				label->setPixmap(newPixmap);
			}
		}
		if (auto* button = qobject_cast<QAbstractButton*>(widget))
		{
			if (!button->icon().isNull())
			{
				const QIcon refreshed = reloadIcon(oldSources, button->icon());
				if (!refreshed.isNull())
				{
					button->setIcon(refreshed);
				}
			}
		}
		if (widget->isWindow() && !widget->windowIcon().isNull())
		{
			const QIcon refreshed = reloadIcon(oldSources, widget->windowIcon());
			if (!refreshed.isNull())
			{
				widget->setWindowIcon(refreshed);
			}
		}
		if (auto* tabs = qobject_cast<QTabBar*>(widget))
		{
			for (int i = 0; i < tabs->count(); ++i)
			{
				const QIcon icon = tabs->tabIcon(i);
				if (!icon.isNull())
				{
					const QIcon refreshed = reloadIcon(oldSources, icon);
					if (!refreshed.isNull())
					{
						tabs->setTabIcon(i, refreshed);
					}
				}
			}
		}
		if (auto* tree = qobject_cast<QTreeWidget*>(widget))
		{
			for (int i = 0; i < tree->topLevelItemCount(); ++i)
			{
				QTreeWidgetItem* item = tree->topLevelItem(i);
				for (int col = 0; col < tree->columnCount(); ++col)
				{
					item->setIcon(col, refreshItemIcon(item->icon(col)));
				}
				for (int j = 0; j < item->childCount(); ++j)
				{
					QTreeWidgetItem* child = item->child(j);
					for (int col = 0; col < tree->columnCount(); ++col)
					{
						child->setIcon(col, refreshItemIcon(child->icon(col)));
					}
				}
			}
		}
		else if (auto* list = qobject_cast<QListWidget*>(widget))
		{
			for (int i = 0; i < list->count(); ++i)
			{
				QListWidgetItem* item = list->item(i);
				item->setIcon(refreshItemIcon(item->icon()));
			}
		}
		else if (auto* table = qobject_cast<QTableWidget*>(widget))
		{
			for (int row = 0; row < table->rowCount(); ++row)
			{
				for (int col = 0; col < table->columnCount(); ++col)
				{
					if (QTableWidgetItem* item = table->item(row, col))
					{
						item->setIcon(refreshItemIcon(item->icon()));
					}
				}
			}
		}
		for (QAction* action : widget->actions())
		{
			actions.insert(action);
		}
		for (QAction* action : widget->findChildren<QAction*>())
		{
			actions.insert(action);
		}
	}
	for (QAction* action : actions)
	{
		refreshAction(action);
	}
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
