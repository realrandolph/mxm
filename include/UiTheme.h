/*
 * UiTheme.h - Neo-Machina design tokens and procedural neon vector helpers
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

#ifndef MXM_GUI_UI_THEME_H
#define MXM_GUI_UI_THEME_H

#include <algorithm>
#include <cmath>

#include <QColor>
#include <QFont>
#include <QFontDatabase>
#include <QFontMetrics>
#include <QLineF>
#include <QPainter>
#include <QPainterPath>
#include <QPixmap>
#include <QPointF>
#include <QRadialGradient>
#include <QRectF>

namespace mxm::gui::theme
{

// 90% Matte obsidian & gunmetal surface elevation ramp
inline constexpr QRgb VoidBgRgb          = 0x0A0C11;
inline constexpr QRgb RecessedBgRgb      = 0x10141C;
inline constexpr QRgb ChassisBgRgb       = 0x161B24;
inline constexpr QRgb SurfaceBgRgb       = 0x1D2430;
inline constexpr QRgb ElevatedBgRgb      = 0x242D3C;
inline constexpr QRgb HoverBgRgb         = 0x2C374A;
inline constexpr QRgb HairlineRgb        = 0x283344;
inline constexpr QRgb HairlineBrightRgb  = 0x3B4B64;

// 8% High-legibility technical typography
inline constexpr QRgb TextPrimaryRgb     = 0xE2EAF5;
inline constexpr QRgb TextSecondaryRgb   = 0x8F9DB2;
inline constexpr QRgb TextMutedRgb       = 0x556275;

// 2% Semantic neon signal accents (2077 x Cowboy Bebop x MXM DNA)
inline constexpr QRgb NeonCyanRgb        = 0x2EE6D6;
inline constexpr QRgb NeonMagentaRgb     = 0xFF2D78;
inline constexpr QRgb BebopAmberRgb      = 0xF5A623;
inline constexpr QRgb SynthVioletRgb     = 0x9B5CFF;
inline constexpr QRgb PhosphorGreenRgb   = 0x1EE68C;
inline constexpr QRgb SignalRedRgb       = 0xFF3355;

inline QColor voidBg()         { return QColor::fromRgb(VoidBgRgb); }
inline QColor recessedBg()     { return QColor::fromRgb(RecessedBgRgb); }
inline QColor chassisBg()      { return QColor::fromRgb(ChassisBgRgb); }
inline QColor surfaceBg()      { return QColor::fromRgb(SurfaceBgRgb); }
inline QColor elevatedBg()     { return QColor::fromRgb(ElevatedBgRgb); }
inline QColor hoverBg()        { return QColor::fromRgb(HoverBgRgb); }
inline QColor hairline()       { return QColor::fromRgb(HairlineRgb); }
inline QColor hairlineBright() { return QColor::fromRgb(HairlineBrightRgb); }

inline QColor textPrimary()    { return QColor::fromRgb(TextPrimaryRgb); }
inline QColor textSecondary()  { return QColor::fromRgb(TextSecondaryRgb); }
inline QColor textMuted()      { return QColor::fromRgb(TextMutedRgb); }

inline QColor neonCyan()       { return QColor::fromRgb(NeonCyanRgb); }
inline QColor neonMagenta()    { return QColor::fromRgb(NeonMagentaRgb); }
inline QColor bebopAmber()     { return QColor::fromRgb(BebopAmberRgb); }
inline QColor synthViolet()    { return QColor::fromRgb(SynthVioletRgb); }
inline QColor phosphorGreen()  { return QColor::fromRgb(PhosphorGreenRgb); }
inline QColor signalRed()      { return QColor::fromRgb(SignalRedRgb); }

inline QColor withAlpha(const QColor& c, int alpha)
{
	QColor out(c);
	out.setAlpha(std::clamp(alpha, 0, 255));
	return out;
}

//! Subtle 45-degree chamfered rectangle path (top-left and bottom-right cuts by default).
inline QPainterPath chamferedRectPath(const QRectF& rect, qreal chamfer, bool allCorners = false)
{
	const qreal c = std::clamp(chamfer, 0.0, std::min(rect.width(), rect.height()) * 0.45);
	QPainterPath path;
	if (allCorners)
	{
		path.moveTo(rect.left() + c, rect.top());
		path.lineTo(rect.right() - c, rect.top());
		path.lineTo(rect.right(), rect.top() + c);
		path.lineTo(rect.right(), rect.bottom() - c);
		path.lineTo(rect.right() - c, rect.bottom());
		path.lineTo(rect.left() + c, rect.bottom());
		path.lineTo(rect.left(), rect.bottom() - c);
		path.lineTo(rect.left(), rect.top() + c);
	}
	else
	{
		path.moveTo(rect.left() + c, rect.top());
		path.lineTo(rect.right(), rect.top());
		path.lineTo(rect.right(), rect.bottom() - c);
		path.lineTo(rect.right() - c, rect.bottom());
		path.lineTo(rect.left(), rect.bottom());
		path.lineTo(rect.left(), rect.top() + c);
	}
	path.closeSubpath();
	return path;
}

//! 60fps-safe multi-pass neon glow line (soft outer bloom + crisp core).
inline void drawNeonLine(QPainter& p, const QLineF& line, const QColor& color,
	qreal coreWidth = 1.5, qreal glowStrength = 1.0)
{
	if (glowStrength > 0.01)
	{
		const int outerAlpha = std::clamp(static_cast<int>(38 * glowStrength), 0, 255);
		const int midAlpha = std::clamp(static_cast<int>(92 * glowStrength), 0, 255);
		p.setPen(QPen(withAlpha(color, outerAlpha), coreWidth * 3.8, Qt::SolidLine, Qt::RoundCap));
		p.drawLine(line);
		p.setPen(QPen(withAlpha(color, midAlpha), coreWidth * 2.1, Qt::SolidLine, Qt::RoundCap));
		p.drawLine(line);
	}
	p.setPen(QPen(color, coreWidth, Qt::SolidLine, Qt::RoundCap));
	p.drawLine(line);
}

//! 60fps-safe multi-pass neon glow arc (angles in 1/16th degree units, matching QPainter::drawArc).
inline void drawNeonArc(QPainter& p, const QRectF& rect, int startAngle16, int spanAngle16,
	const QColor& color, qreal coreWidth = 2.0, qreal glowStrength = 1.0)
{
	if (spanAngle16 == 0) { return; }
	if (glowStrength > 0.01)
	{
		const int outerAlpha = std::clamp(static_cast<int>(36 * glowStrength), 0, 255);
		const int midAlpha = std::clamp(static_cast<int>(86 * glowStrength), 0, 255);
		p.setPen(QPen(withAlpha(color, outerAlpha), coreWidth * 3.4, Qt::SolidLine, Qt::RoundCap));
		p.drawArc(rect, startAngle16, spanAngle16);
		p.setPen(QPen(withAlpha(color, midAlpha), coreWidth * 1.9, Qt::SolidLine, Qt::RoundCap));
		p.drawArc(rect, startAngle16, spanAngle16);
	}
	p.setPen(QPen(color, coreWidth, Qt::SolidLine, Qt::RoundCap));
	p.drawArc(rect, startAngle16, spanAngle16);
}

//! 60fps-safe multi-pass neon glow polyline (no intermediate QPainterPath allocation).
inline void drawNeonPolyline(QPainter& p, const QPointF* points, int count,
	const QColor& color, qreal coreWidth = 1.25, qreal glowStrength = 0.85)
{
	if (!points || count < 2) { return; }
	if (glowStrength > 0.01)
	{
		const int outerAlpha = std::clamp(static_cast<int>(34 * glowStrength), 0, 255);
		const int midAlpha = std::clamp(static_cast<int>(84 * glowStrength), 0, 255);
		p.setPen(QPen(withAlpha(color, outerAlpha), coreWidth * 4.0, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
		p.drawPolyline(points, count);
		p.setPen(QPen(withAlpha(color, midAlpha), coreWidth * 2.1, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
		p.drawPolyline(points, count);
	}
	p.setPen(QPen(color, coreWidth, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
	p.drawPolyline(points, count);
}

//! Glowing status LED / diode with radial bloom when lit.
inline void drawNeonDot(QPainter& p, const QPointF& center, qreal radius, const QColor& color, bool lit)
{
	p.save();
	p.setRenderHint(QPainter::Antialiasing, true);
	if (lit)
	{
		QRadialGradient halo(center, radius * 2.5);
		halo.setColorAt(0.0, withAlpha(color, 150));
		halo.setColorAt(0.45, withAlpha(color, 65));
		halo.setColorAt(1.0, Qt::transparent);
		p.setPen(Qt::NoPen);
		p.setBrush(halo);
		p.drawEllipse(center, radius * 2.5, radius * 2.5);

		QRadialGradient core(center - QPointF(radius * 0.25, radius * 0.25), radius * 1.15);
		core.setColorAt(0.0, color.lighter(165));
		core.setColorAt(0.65, color);
		core.setColorAt(1.0, color.darker(135));
		p.setBrush(core);
		p.setPen(QPen(withAlpha(color.lighter(140), 210), 0.75));
		p.drawEllipse(center, radius, radius);
	}
	else
	{
		p.setBrush(recessedBg());
		p.setPen(QPen(hairlineBright(), 1.0));
		p.drawEllipse(center, radius, radius);
	}
	p.restore();
}

//! Tabular monospace font for non-jittering numeric telemetry readouts.
inline QFont tabularMonoFont(int pixelSize, bool bold = false)
{
	QFont f = QFontDatabase::systemFont(QFontDatabase::FixedFont);
	f.setStyleHint(QFont::Monospace);
	f.setPixelSize(pixelSize);
	f.setBold(bold);
	return f;
}

//! Uppercase tracked cockpit micro-legend font.
inline QFont microLegendFont(const QFont& base, int pixelSize = 9, bool bold = true)
{
	QFont f(base);
	f.setPixelSize(pixelSize);
	f.setBold(bold);
	f.setCapitalization(QFont::AllUppercase);
	f.setLetterSpacing(QFont::PercentageSpacing, 112.0);
	return f;
}

//! Shared Neo-Machina dropdown renderer used by both mxm::gui::ComboBox and styled QComboBox controls.
inline void paintNeoComboBox(QPainter& p, const QRect& rect, const QString& text,
	const QFont& font, bool hovered, bool active, bool enabled = true,
	const QPixmap& icon = {}, int arrowZoneWidth = 18)
{
	p.save();
	p.setRenderHint(QPainter::Antialiasing, true);
	p.setRenderHint(QPainter::TextAntialiasing, true);

	const QRectF bounds = QRectF(rect).adjusted(0.5, 0.5, -0.5, -0.5);
	const bool isHot = enabled && active;
	const bool isHover = enabled && hovered;

	if (isHot)
	{
		p.setPen(QPen(withAlpha(neonCyan(), 55), 2.2));
		p.setBrush(Qt::NoBrush);
		p.drawRoundedRect(bounds, 3.0, 3.0);
	}

	p.setBrush(!enabled ? chassisBg() : (isHover ? chassisBg() : recessedBg()));
	p.setPen(QPen(isHot ? neonCyan()
		: (isHover ? hairlineBright() : hairline()), 1.0));
	p.drawRoundedRect(bounds, 3.0, 3.0);

	// Divider separating text region from dropdown chevron zone
	const qreal sepX = rect.right() + 1.0 - arrowZoneWidth - 0.5;
	p.setPen(QPen(hairline(), 1.0));
	p.drawLine(QLineF(sepX, rect.top() + 3.0, sepX, rect.bottom() - 2.0));

	// Centered vector downward chevron
	const qreal ax = rect.right() + 1.0 - arrowZoneWidth * 0.5;
	const qreal ay = rect.center().y() + 0.5;
	const QPointF chevron[3] = {
		QPointF(ax - 3.2, ay - 1.5),
		QPointF(ax, ay + 2.0),
		QPointF(ax + 3.2, ay - 1.5)
	};
	const QColor arrowColor = !enabled ? textMuted()
		: (isHot ? neonCyan() : (isHover ? textPrimary() : textSecondary()));
	p.setPen(QPen(arrowColor, 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
	p.drawPolyline(chevron, 3);

	p.setFont(font);
	int tx = rect.left() + 6;
	const int maxRight = rect.right() + 1 - arrowZoneWidth - 4;
	if (!icon.isNull())
	{
		QPixmap pm = icon;
		const qreal dpr = pm.devicePixelRatio() > 0.0 ? pm.devicePixelRatio() : 1.0;
		const int logicalH = static_cast<int>(std::lround(pm.height() / dpr));
		const int targetH = std::min(16, std::max(1, rect.height() - 6));
		if (logicalH > targetH)
		{
			pm = pm.scaledToHeight(
				static_cast<int>(std::lround(targetH * dpr)),
				Qt::SmoothTransformation);
		}
		const int drawW = static_cast<int>(std::lround(pm.width() / dpr));
		const int drawH = static_cast<int>(std::lround(pm.height() / dpr));
		p.drawPixmap(tx, rect.top() + (rect.height() - drawH) / 2, pm);
		tx += drawW + 4;
	}

	if (!text.isEmpty() && maxRight > tx)
	{
		const QRect textRect(tx, rect.top(), maxRight - tx, rect.height());
		const QString elided = p.fontMetrics().elidedText(text, Qt::ElideRight, textRect.width());
		p.setPen(enabled ? textPrimary() : textMuted());
		p.drawText(textRect, Qt::AlignLeft | Qt::AlignVCenter, elided);
	}
	p.restore();
}

} // namespace mxm::gui::theme

#endif // MXM_GUI_UI_THEME_H
