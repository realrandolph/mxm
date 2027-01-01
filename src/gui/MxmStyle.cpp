/*
 * MxmStyle.cpp - Neo-Machina Qt 6 style for MXM
 *
 * Copyright (c) 2007-2014 Tobias Doerffel <tobydox/at/users.sourceforge.net>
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

#include <QApplication>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QIcon>
#include <QImage>
#include <QPainter>
#include <QPixmap>
#include <QStyleFactory>
#include <QStyleOption>

#include "embed.h"
#include "MxmStyle.h"
#include "TextFloat.h"
#include "UiTheme.h"

namespace mxm::gui
{

QPalette* MxmStyle::s_palette = nullptr;
MxmStyle* MxmStyle::s_activeStyle = nullptr;

MxmStyle::MxmStyle()
	: QProxyStyle()
{
	s_activeStyle = this;
	applyStyleSheet();
	connect(&m_styleReloader, &QFileSystemWatcher::fileChanged, this,
		[this](const QString& path)
		{
			if (auto reloadFile = QFile{path}; reloadFile.exists() && reloadFile.open(QIODevice::ReadOnly))
			{
				qApp->setStyleSheet(QString::fromUtf8(reloadFile.readAll()));
				TextFloat::displayMessage(
					tr("Theme updated"),
					tr("MXM theme file %1 has been reloaded.").arg(reloadFile.fileName()),
					embed::getIconPixmap("colorize"),
					3000
				);
				if (!m_styleReloader.files().contains(path))
				{
					m_styleReloader.addPath(path);
				}
			}
		});

	if (s_palette != nullptr) { qApp->setPalette(*s_palette); }

	setBaseStyle(QStyleFactory::create("Fusion"));
}

void MxmStyle::reloadActiveTheme()
{
	if (s_activeStyle)
	{
		s_activeStyle->applyStyleSheet();
	}
}

void MxmStyle::applyStyleSheet()
{
	QFile file(QStringLiteral("resources:style.css"));
	if (file.open(QIODevice::ReadOnly))
	{
		qApp->setStyleSheet(QString::fromUtf8(file.readAll()));
	}
	updateWatchedStyleFile();
}

void MxmStyle::updateWatchedStyleFile()
{
	const QStringList watched = m_styleReloader.files();
	if (!watched.isEmpty())
	{
		m_styleReloader.removePaths(watched);
	}
	for (const QString& searchPath : QDir::searchPaths(QStringLiteral("resources")))
	{
		const QString candidate = QDir(searchPath).filePath(QStringLiteral("style.css"));
		if (QFileInfo::exists(candidate))
		{
			m_styleReloader.addPath(QFileInfo(candidate).absoluteFilePath());
			break;
		}
	}
}

QPalette MxmStyle::standardPalette() const
{
	if (s_palette != nullptr) { return *s_palette; }
	return QProxyStyle::standardPalette();
}

void MxmStyle::drawComplexControl(ComplexControl control,
	const QStyleOptionComplex* option,
	QPainter* painter,
	const QWidget* widget) const
{
	if (control == CC_TitleBar)
	{
		if (const auto* titleBar = qstyleoption_cast<const QStyleOptionTitleBar*>(option))
		{
			QStyleOptionTitleBar so(*titleBar);
			so.palette = standardPalette();
			so.palette.setColor(QPalette::HighlightedText,
				(titleBar->titleBarState & State_Active)
					? theme::textPrimary()
					: theme::textSecondary());
			so.palette.setColor(QPalette::Text, theme::textMuted());
			QProxyStyle::drawComplexControl(control, &so, painter, widget);
			return;
		}
	}
	else if (control == CC_MdiControls)
	{
		QStyleOptionComplex so(*option);
		so.palette.setColor(QPalette::Button, theme::textPrimary());
		QProxyStyle::drawComplexControl(control, &so, painter, widget);
		return;
	}
	QProxyStyle::drawComplexControl(control, option, painter, widget);
}

void MxmStyle::drawPrimitive(PrimitiveElement element,
	const QStyleOption* option,
	QPainter* painter,
	const QWidget* widget) const
{
	if (element == QStyle::PE_Frame ||
		element == QStyle::PE_FrameLineEdit ||
		element == QStyle::PE_PanelLineEdit)
	{
		const QRectF r = QRectF(option->rect).adjusted(0.5, 0.5, -0.5, -0.5);
		const bool focused = (option->state & QStyle::State_HasFocus) != 0;
		const bool enabled = (option->state & QStyle::State_Enabled) != 0;

		painter->save();
		painter->setRenderHint(QPainter::Antialiasing, true);

		if (element == QStyle::PE_PanelLineEdit)
		{
			theme::fillRoundedRect(*painter, r, 3.0,
				enabled ? theme::recessedBg() : theme::chassisBg());
		}

		if (focused && enabled)
		{
			theme::drawRoundedRect(*painter, r, 3.0, Qt::NoBrush,
				QPen(theme::withAlpha(theme::neonMagenta(), 65), 2.5));
			theme::drawRoundedRect(*painter, r, 3.0, Qt::NoBrush,
				QPen(theme::neonMagenta(), 1.0));
		}
		else
		{
			theme::drawRoundedRect(*painter, r, 3.0, Qt::NoBrush,
				QPen(enabled ? theme::hairline() : theme::withAlpha(theme::hairline(), 120), 1.0));
		}

		painter->restore();
		return;
	}

	QProxyStyle::drawPrimitive(element, option, painter, widget);
}

int MxmStyle::pixelMetric(PixelMetric metric, const QStyleOption* option, const QWidget* widget) const
{
	switch (metric)
	{
		case QStyle::PM_ButtonMargin:
			return 4;
		case QStyle::PM_ButtonIconSize:
			return 18;
		case QStyle::PM_ToolBarItemMargin:
			return 2;
		case QStyle::PM_ToolBarItemSpacing:
			return 3;
		case QStyle::PM_TitleBarHeight:
			return 26;
		case QStyle::PM_ScrollBarExtent:
			return 10;
		default:
			return QProxyStyle::pixelMetric(metric, option, widget);
	}
}

QIcon MxmStyle::standardIcon(StandardPixmap standardIcon,
	const QStyleOption* option,
	const QWidget* widget) const
{
	if (standardIcon == QStyle::SP_ToolBarHorizontalExtensionButton ||
		standardIcon == QStyle::SP_ToolBarVerticalExtensionButton)
	{
		const bool horizontal = (standardIcon == QStyle::SP_ToolBarHorizontalExtensionButton);
		auto renderChevron = [horizontal](const QColor& color) {
			constexpr int logical = 14;
			constexpr qreal dpr = 2.0;
			QImage img(logical * 2, logical * 2, QImage::Format_ARGB32_Premultiplied);
			img.setDevicePixelRatio(dpr);
			img.fill(Qt::transparent);

			QPainter p(&img);
			p.setRenderHint(QPainter::Antialiasing, true);
			p.setPen(QPen(color, 1.6, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));

			const auto point = [horizontal](qreal x, qreal y) {
				return horizontal ? QPointF(x, y) : QPointF(y, x);
			};
			for (const qreal off : {3.2, 7.2})
			{
				const QPointF pts[3] = {
					point(off, 3.4),
					point(off + 3.2, 7.0),
					point(off, 10.6)
				};
				p.drawPolyline(pts, 3);
			}
			p.end();
			QPixmap pm = QPixmap::fromImage(img);
			pm.setDevicePixelRatio(dpr);
			return pm;
		};

		QIcon icon;
		icon.addPixmap(renderChevron(theme::textPrimary()), QIcon::Normal, QIcon::Off);
		icon.addPixmap(renderChevron(theme::neonCyan()), QIcon::Active, QIcon::Off);
		icon.addPixmap(renderChevron(theme::neonCyan()), QIcon::Selected, QIcon::Off);
		icon.addPixmap(renderChevron(theme::textMuted()), QIcon::Disabled, QIcon::Off);
		return icon;
	}
	return QProxyStyle::standardIcon(standardIcon, option, widget);
}

} // namespace mxm::gui
