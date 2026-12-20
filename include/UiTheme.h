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

// Standardized typography, spacing & control sizing tokens (#19)
inline constexpr int FontSizeMicro       = 9;
inline constexpr int FontSizeCaption     = 11;
inline constexpr int FontSizeBody        = 12;
inline constexpr int FontSizeTitle       = 14;
inline constexpr int SpaceXS             = 4;
inline constexpr int SpaceSM             = 6;
inline constexpr int SpaceMD             = 10;
inline constexpr int SpaceLG             = 16;
inline constexpr int ControlHeightCompact = 22;
inline constexpr int ControlHeightDefault = 26;

//! Distinct semantic application states without conflicting accent meanings (#19).
enum class SemanticState
{
	Selection,
	Focus,
	Active,
	Armed,
	Muted,
	Bypassed,
	Warning,
	Error
};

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

//! Authoritative semantic state color mapping (never overloaded across states).
inline QColor semanticColor(SemanticState state)
{
	switch (state)
	{
	case SemanticState::Selection: return neonCyan();
	case SemanticState::Focus:     return QColor::fromRgb(0x6CF5EA);
	case SemanticState::Active:    return phosphorGreen();
	case SemanticState::Armed:     return signalRed();
	case SemanticState::Muted:     return QColor::fromRgb(0x9AA6B8);
	case SemanticState::Bypassed:  return QColor::fromRgb(0x7D8A9E);
	case SemanticState::Warning:   return bebopAmber();
	case SemanticState::Error:     return QColor::fromRgb(0xFF5C77);
	}
	return textPrimary();
}

//! Non-color text/glyph badge paired with every semantic state so color is never the sole cue.
inline QString semanticStateCue(SemanticState state)
{
	switch (state)
	{
	case SemanticState::Selection: return QStringLiteral("▸");
	case SemanticState::Focus:     return QStringLiteral("◎");
	case SemanticState::Active:    return QStringLiteral("ON");
	case SemanticState::Armed:     return QStringLiteral("REC");
	case SemanticState::Muted:     return QStringLiteral("MUTE");
	case SemanticState::Bypassed:  return QStringLiteral("BYP");
	case SemanticState::Warning:   return QStringLiteral("WARN");
	case SemanticState::Error:     return QStringLiteral("ERR");
	}
	return {};
}

//! WCAG 2.1 relative luminance in [0, 1].
inline double relativeLuminance(const QColor& c)
{
	const auto linearize = [](double channel) -> double
	{
		return channel <= 0.03928 ? channel / 12.92 : std::pow((channel + 0.055) / 1.055, 2.4);
	};
	return 0.2126 * linearize(c.redF()) + 0.7152 * linearize(c.greenF()) + 0.0722 * linearize(c.blueF());
}

//! WCAG 2.1 contrast ratio in [1, 21].
inline double contrastRatio(const QColor& a, const QColor& b)
{
	const double l1 = relativeLuminance(a);
	const double l2 = relativeLuminance(b);
	return (std::max(l1, l2) + 0.05) / (std::min(l1, l2) + 0.05);
}

//! Approximate Vienot deuteranopia simulation for automated CVD contrast checks.
inline QColor simulateDeuteranopia(const QColor& c)
{
	const double r = c.redF();
	const double g = c.greenF();
	const double b = c.blueF();
	return QColor::fromRgbF(
		static_cast<float>(std::clamp(0.625 * r + 0.375 * g, 0.0, 1.0)),
		static_cast<float>(std::clamp(0.700 * r + 0.300 * g, 0.0, 1.0)),
		static_cast<float>(std::clamp(0.300 * g + 0.700 * b, 0.0, 1.0)));
}

//! Approximate Vienot protanopia simulation for automated CVD contrast checks.
inline QColor simulateProtanopia(const QColor& c)
{
	const double r = c.redF();
	const double g = c.greenF();
	const double b = c.blueF();
	return QColor::fromRgbF(
		static_cast<float>(std::clamp(0.567 * r + 0.433 * g, 0.0, 1.0)),
		static_cast<float>(std::clamp(0.558 * r + 0.442 * g, 0.0, 1.0)),
		static_cast<float>(std::clamp(0.242 * g + 0.758 * b, 0.0, 1.0)));
}

inline QColor withAlpha(const QColor& c, int alpha)
{
	QColor out(c);
	out.setAlpha(std::clamp(alpha, 0, 255));
	return out;
}

//! Linear RGB(A) interpolation between two colors.
inline QColor blendColor(const QColor& from, const QColor& to, qreal t)
{
	t = std::clamp(t, 0.0, 1.0);
	return QColor::fromRgbF(
		from.redF() + (to.redF() - from.redF()) * t,
		from.greenF() + (to.greenF() - from.greenF()) * t,
		from.blueF() + (to.blueF() - from.blueF()) * t,
		from.alphaF() + (to.alphaF() - from.alphaF()) * t);
}

//! Qt stylesheet color literal preserving alpha when translucent.
inline QString cssColor(const QColor& c)
{
	return c.alpha() == 255 ? c.name(QColor::HexRgb)
		: QStringLiteral("rgba(%1, %2, %3, %4)")
			.arg(c.red()).arg(c.green()).arg(c.blue()).arg(c.alpha());
}

//! Fill a rounded panel without a border.
inline void fillRoundedRect(QPainter& p, const QRectF& rect, qreal radius, const QBrush& brush)
{
	p.setPen(Qt::NoPen);
	p.setBrush(brush);
	p.drawRoundedRect(rect, radius, radius);
}

//! Draw a rounded panel with explicit border pen.
inline void drawRoundedRect(QPainter& p, const QRectF& rect, qreal radius,
	const QBrush& brush, const QPen& pen)
{
	p.setPen(pen);
	p.setBrush(brush);
	p.drawRoundedRect(rect, radius, radius);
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

namespace detail
{

template <typename Draw>
inline void drawNeonPasses(QPainter& p, const QColor& color, qreal coreWidth,
	qreal glowStrength, int coreLighter, int outerAlpha, int midAlpha, int innerAlpha,
	qreal outerScale, qreal midScale, qreal innerScale,
	Qt::PenCapStyle cap, Qt::PenJoinStyle join, Draw&& draw)
{
	if (glowStrength > 0.01)
	{
		const int alphas[] = { outerAlpha, midAlpha, innerAlpha };
		const qreal scales[] = { outerScale, midScale, innerScale };
		for (int i = 0; i < 3; ++i)
		{
			if (scales[i] <= 0.0) { continue; }
			p.setPen(QPen(withAlpha(color, std::clamp(static_cast<int>(alphas[i] * glowStrength), 0, 255)),
				coreWidth * scales[i], Qt::SolidLine, cap, join));
			draw();
		}
	}
	p.setPen(QPen(color.lighter(coreLighter), coreWidth, Qt::SolidLine, cap, join));
	draw();
}

} // namespace detail

//! 60fps-safe multi-pass neon glow line (wide atmospheric bloom + crisp hot core).
inline void drawNeonLine(QPainter& p, const QLineF& line, const QColor& color,
	qreal coreWidth = 1.5, qreal glowStrength = 1.0)
{
	detail::drawNeonPasses(p, color, coreWidth, glowStrength, 118, 46, 108, 175,
		5.2, 2.9, 1.65, Qt::RoundCap, Qt::BevelJoin, [&] { p.drawLine(line); });
}

//! 60fps-safe multi-pass neon glow arc (angles in 1/16th degree units, matching QPainter::drawArc).
inline void drawNeonArc(QPainter& p, const QRectF& rect, int startAngle16, int spanAngle16,
	const QColor& color, qreal coreWidth = 2.0, qreal glowStrength = 1.0)
{
	if (spanAngle16 == 0) { return; }
	detail::drawNeonPasses(p, color, coreWidth, glowStrength, 118, 44, 104, 170,
		4.6, 2.6, 1.55, Qt::RoundCap, Qt::BevelJoin,
		[&] { p.drawArc(rect, startAngle16, spanAngle16); });
}

//! 60fps-safe multi-pass neon glow polyline (no intermediate QPainterPath allocation).
inline void drawNeonPolyline(QPainter& p, const QPointF* points, int count,
	const QColor& color, qreal coreWidth = 1.25, qreal glowStrength = 0.85)
{
	if (!points || count < 2) { return; }
	detail::drawNeonPasses(p, color, coreWidth, glowStrength, 122, 42, 102, 168,
		5.6, 3.0, 1.7, Qt::RoundCap, Qt::RoundJoin,
		[&] { p.drawPolyline(points, count); });
}

//! 60fps-safe multi-pass neon outline bloom for active pills, badges, and frames.
inline void drawNeonPath(QPainter& p, const QPainterPath& path, const QColor& color,
	qreal coreWidth = 1.1, qreal glowStrength = 1.0)
{
	p.save();
	p.setBrush(Qt::NoBrush);
	detail::drawNeonPasses(p, color, coreWidth, glowStrength, 120, 44, 102, 0,
		4.4, 2.3, 0.0, Qt::RoundCap, Qt::RoundJoin, [&] { p.drawPath(path); });
	p.restore();
}

//! Glowing status LED / diode with lush radial bloom when lit.
inline void drawNeonDot(QPainter& p, const QPointF& center, qreal radius, const QColor& color, bool lit,
	qreal haloScale = 3.2)
{
	p.save();
	p.setRenderHint(QPainter::Antialiasing, true);
	if (lit)
	{
		QRadialGradient halo(center, radius * haloScale);
		halo.setColorAt(0.0, withAlpha(color.lighter(125), 205));
		halo.setColorAt(0.35, withAlpha(color, 115));
		halo.setColorAt(0.68, withAlpha(color, 42));
		halo.setColorAt(1.0, Qt::transparent);
		p.setPen(Qt::NoPen);
		p.setBrush(halo);
		p.drawEllipse(center, radius * haloScale, radius * haloScale);

		QRadialGradient core(center - QPointF(radius * 0.22, radius * 0.22), radius * 1.15);
		core.setColorAt(0.0, color.lighter(185));
		core.setColorAt(0.55, color.lighter(115));
		core.setColorAt(1.0, color.darker(120));
		p.setBrush(core);
		p.setPen(QPen(withAlpha(color.lighter(155), 235), 0.8));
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

//! 60fps-safe multi-pass neon glow text (subtle outer bloom + sharp hot core).
inline void drawNeonText(QPainter& p, const QRectF& rect, int flags, const QString& text,
	const QColor& color, bool lit = true, bool fourWayHalo = false)
{
	if (text.isEmpty()) { return; }
	if (lit)
	{
		p.setPen(withAlpha(color, fourWayHalo ? 46 : 55));
		p.drawText(rect.translated(-1.1, 0.0), flags, text);
		p.drawText(rect.translated(1.1, 0.0), flags, text);
		if (fourWayHalo)
		{
			p.drawText(rect.translated(0.0, -1.1), flags, text);
			p.drawText(rect.translated(0.0, 1.1), flags, text);
		}
		p.setPen(withAlpha(color, fourWayHalo ? 96 : 110));
		p.drawText(rect.translated(0.0, 0.6), flags, text);
		if (fourWayHalo)
		{
			p.drawText(rect.translated(0.0, -0.6), flags, text);
		}
	}
	p.setPen(lit ? color.lighter(128) : textMuted());
	p.drawText(rect, flags, text);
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
