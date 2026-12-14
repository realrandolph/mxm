/*
 * LcdWidget.cpp - procedural glowing VFD/CRT numeric telemetry widget
 *
 * Copyright (c) 2005-2014 Tobias Doerffel <tobydox/at/users.sourceforge.net>
 * Copyright (c) 2008 Paul Giblock <pgllama/at/gmail.com>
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

#include <algorithm>
#include <QPainter>
#include <QFontMetrics>

#include "LcdWidget.h"
#include "FontHelper.h"
#include "UiTheme.h"

namespace mxm::gui
{

namespace
{

QColor phosphorColorForStyle(const QString& style)
{
	if (style.contains("pink", Qt::CaseInsensitive)) { return theme::neonMagenta(); }
	if (style.contains("purple", Qt::CaseInsensitive)) { return theme::synthViolet(); }
	if (style.contains("red", Qt::CaseInsensitive)) { return theme::signalRed(); }
	if (style.contains("amber", Qt::CaseInsensitive)) { return theme::bebopAmber(); }
	return theme::neonCyan();
}

} // namespace

LcdWidget::LcdWidget(QWidget* parent, const QString& name, bool leadingZero)
	: LcdWidget(1, parent, name, leadingZero)
{
}

LcdWidget::LcdWidget(int numDigits, QWidget* parent, const QString& name, bool leadingZero)
	: LcdWidget(numDigits, QStringLiteral("19green"), parent, name, leadingZero)
{
}

LcdWidget::LcdWidget(int numDigits, const QString& style, QWidget* parent, const QString& name, bool leadingZero)
	: QWidget(parent)
	, m_label()
	, m_textColor(theme::textSecondary())
	, m_textShadowColor(Qt::transparent)
	, m_phosphorColor(phosphorColorForStyle(style))
	, m_cellWidth(11)
	, m_cellHeight(20)
	, m_numDigits(numDigits)
	, m_marginWidth(5)
	, m_seamlessLeft(false)
	, m_seamlessRight(false)
	, m_leadingZero(leadingZero)
{
	initUi(name, style);
}

void LcdWidget::setValue(int value)
{
	QString s = m_textForValue[value];
	if (s.isEmpty())
	{
		s = QString::number(value);
		if (m_leadingZero)
		{
			s = s.rightJustified(m_numDigits, '0');
		}
	}

	if (m_display != s)
	{
		m_display = s;
		update();
	}
}

void LcdWidget::setValue(float value)
{
	if (-1 < value && value < 0)
	{
		QString s = QString::number(static_cast<int>(value));
		s.prepend('-');
		if (m_display != s)
		{
			m_display = s;
			update();
		}
	}
	else
	{
		setValue(static_cast<int>(value));
	}
}

QColor LcdWidget::textColor() const { return m_textColor; }
void LcdWidget::setTextColor(const QColor& c) { m_textColor = c; }
QColor LcdWidget::textShadowColor() const { return m_textShadowColor; }
void LcdWidget::setTextShadowColor(const QColor& c) { m_textShadowColor = c; }

void LcdWidget::paintEvent(QPaintEvent*)
{
	QPainter p(this);
	p.setRenderHint(QPainter::Antialiasing, true);
	p.setRenderHint(QPainter::TextAntialiasing, true);

	const int marginX1 = m_seamlessLeft ? 0 : 1 + m_marginWidth;
	const int marginX2 = m_seamlessRight ? 0 : 1 + m_marginWidth;
	const int bayWidth = m_cellWidth * m_numDigits + marginX1 + marginX2;
	const int bayHeight = m_cellHeight + 2;
	const int bayX = (width() - bayWidth) / 2;
	const QRectF bayRect(bayX + 0.5, 0.5, bayWidth - 1.0, bayHeight - 1.0);

	// Recessed obsidian VFD bay
	p.setPen(Qt::NoPen);
	p.setBrush(theme::voidBg());
	if (!m_seamlessLeft && !m_seamlessRight)
	{
		p.drawRoundedRect(bayRect, 3.0, 3.0);
	}
	else
	{
		p.drawRect(bayRect);
	}

	// Luminous phosphor inner ambient wash when powered on
	const QColor glowColor = isEnabled() ? m_phosphorColor : theme::textMuted();
	QLinearGradient wash(bayRect.topLeft(), bayRect.bottomLeft());
	wash.setColorAt(0.0, theme::withAlpha(glowColor, isEnabled() ? 38 : 6));
	wash.setColorAt(0.55, theme::withAlpha(glowColor, isEnabled() ? 14 : 0));
	wash.setColorAt(1.0, Qt::transparent);
	p.fillRect(bayRect.adjusted(1, 1, -1, -1), wash);

	// Recessed hairline border with subtle illuminated phosphor tint when active
	if (!m_seamlessLeft && !m_seamlessRight)
	{
		p.setBrush(Qt::NoBrush);
		p.setPen(QPen(isEnabled() ? theme::withAlpha(glowColor, 95) : theme::withAlpha(theme::hairline(), 110), 1.0));
		p.drawRoundedRect(bayRect, 3.0, 3.0);
	}

	// Tabular monospace digit rendering
	const int digitPixelSize = std::max(10, m_cellHeight - 4);
	p.setFont(theme::tabularMonoFont(digitPixelSize, true));

	const QRectF textRect(bayX + marginX1, 1.0, m_cellWidth * m_numDigits, m_cellHeight);

	// Very subtle unlit ghost segments ("888...") so active digits stay unmistakably crisp
	const QString ghost(m_numDigits, QLatin1Char('8'));
	p.setPen(theme::withAlpha(glowColor, isEnabled() ? 10 : 6));
	p.drawText(textRect, Qt::AlignRight | Qt::AlignVCenter, ghost);

	// Lush CRT/VFD neon phosphor bloom + sharp hot core numerals
	if (!m_display.isEmpty())
	{
		if (isEnabled())
		{
			p.setPen(theme::withAlpha(glowColor, 46));
			p.drawText(textRect.translated(-1.2, 0.0), Qt::AlignRight | Qt::AlignVCenter, m_display);
			p.drawText(textRect.translated(1.2, 0.0), Qt::AlignRight | Qt::AlignVCenter, m_display);
			p.drawText(textRect.translated(0.0, -1.2), Qt::AlignRight | Qt::AlignVCenter, m_display);
			p.drawText(textRect.translated(0.0, 1.2), Qt::AlignRight | Qt::AlignVCenter, m_display);

			p.setPen(theme::withAlpha(glowColor, 96));
			p.drawText(textRect.translated(0.0, 0.6), Qt::AlignRight | Qt::AlignVCenter, m_display);
			p.drawText(textRect.translated(0.0, -0.6), Qt::AlignRight | Qt::AlignVCenter, m_display);
		}
		p.setPen(isEnabled() ? glowColor.lighter(128) : theme::textMuted());
		p.drawText(textRect, Qt::AlignRight | Qt::AlignVCenter, m_display);
	}

	// Cockpit micro-legend below the bay
	if (!m_label.isEmpty())
	{
		p.setFont(theme::microLegendFont(font(), 9, true));
		p.setPen(m_textColor);
		const QRectF labelRect(0, bayHeight + 1, width(), height() - bayHeight - 1);
		p.drawText(labelRect, Qt::AlignHCenter | Qt::AlignVCenter, m_label);
	}
}

void LcdWidget::setLabel(const QString& label)
{
	m_label = label;
	updateSize();
}

void LcdWidget::setMarginWidth(int width)
{
	m_marginWidth = width;
	updateSize();
}

void LcdWidget::updateSize()
{
	const int marginX1 = m_seamlessLeft ? 0 : 1 + m_marginWidth;
	const int marginX2 = m_seamlessRight ? 0 : 1 + m_marginWidth;
	const int bayWidth = m_cellWidth * m_numDigits + marginX1 + marginX2;
	const int bayHeight = m_cellHeight + 2;

	if (m_label.isEmpty())
	{
		setFixedSize(bayWidth, bayHeight);
	}
	else
	{
		const QFontMetrics fm(theme::microLegendFont(font(), 9, true));
		const int labelWidth = fm.horizontalAdvance(m_label) + 4;
		setFixedSize(std::max(bayWidth, labelWidth), bayHeight + fm.height() + 1);
	}

	update();
}

void LcdWidget::initUi(const QString& name, const QString& style)
{
	setEnabled(true);
	setWindowTitle(name);

	m_phosphorColor = phosphorColorForStyle(style);
	const bool compact = style.startsWith(QStringLiteral("11"));
	m_cellHeight = compact ? 15 : 21;
	m_cellWidth = compact ? 9 : 11;
	m_marginWidth = compact ? 3 : 5;

	updateSize();
}

} // namespace mxm::gui
