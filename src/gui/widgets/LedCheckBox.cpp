/*
 * LedCheckBox.cpp - procedural glowing neon LED toggle checkbox
 *
 * Copyright (c) 2005-2014 Tobias Doerffel <tobydox/at/users.sourceforge.net>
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

#include "LedCheckBox.h"

#include <algorithm>
#include <QFontMetrics>
#include <QPainter>

#include "FontHelper.h"
#include "UiTheme.h"

namespace mxm::gui
{

namespace
{

constexpr int LedSlotSize = 14;

QColor colorForLed(LedCheckBox::LedColor color)
{
	switch (color)
	{
		case LedCheckBox::LedColor::Green: return theme::phosphorGreen();
		case LedCheckBox::LedColor::Red: return theme::signalRed();
		case LedCheckBox::LedColor::Yellow:
		default: return theme::bebopAmber();
	}
}

} // namespace

LedCheckBox::LedCheckBox(const QString& txt, QWidget* parent,
	const QString& name, LedColor color, bool legacyMode)
	: AutomatableButton(parent, name)
	, m_ledColor(colorForLed(color))
	, m_text(txt)
	, m_legacyMode(legacyMode)
{
	if (!txt.isEmpty()) { setAccessibleName(txt); }
	else if (!name.isEmpty()) { setAccessibleName(name); }
	setLedColor(color);
}

LedCheckBox::LedCheckBox(QWidget* parent, const QString& name, LedColor color, bool legacyMode)
	: LedCheckBox(QString(), parent, name, color, legacyMode)
{
}

void LedCheckBox::setText(const QString& s)
{
	m_text = s;
	if (!s.isEmpty()) { setAccessibleName(s); }
	onTextUpdated();
}

void LedCheckBox::setLedColor(LedColor color)
{
	setCheckable(true);
	m_ledColor = colorForLed(color);
	if (m_legacyMode) { setFont(adjustedToPixelSize(font(), DEFAULT_FONT_SIZE)); }
	setText(m_text);
	update();
}

void LedCheckBox::onTextUpdated()
{
	const QFontMetrics fm = fontMetrics();
	const int textW = m_text.isEmpty() ? 0 : (5 + fm.horizontalAdvance(m_text));
	const int w = LedSlotSize + textW;
	const int h = std::max(LedSlotSize, fm.height());
	setFixedSize(w, h);
}

void LedCheckBox::paintEvent(QPaintEvent*)
{
	QPainter p(this);
	p.setRenderHint(QPainter::Antialiasing, true);

	const bool lit = model() && model()->value();
	const QPointF ledCenter(LedSlotSize * 0.5, height() * 0.5);
	// Keep the halo inside the compact LED slot instead of clipping its sides.
	theme::drawNeonDot(p, ledCenter, 3.6, m_ledColor, lit, 1.8);
	// Non-color luminance/shape cue: bright center specular pip when ON, subtle hollow center when OFF.
	if (lit)
	{
		p.setPen(Qt::NoPen);
		p.setBrush(QColor(255, 255, 255, 220));
		p.drawEllipse(ledCenter, 1.35, 1.35);
	}
	else
	{
		p.setPen(QPen(theme::textMuted(), 0.9));
		p.setBrush(Qt::NoBrush);
		p.drawLine(QLineF(ledCenter.x() - 1.6, ledCenter.y(), ledCenter.x() + 1.6, ledCenter.y()));
	}

	if (!m_text.isEmpty())
	{
		if (m_legacyMode)
		{
			p.setFont(adjustedToPixelSize(font(), DEFAULT_FONT_SIZE));
		}
		p.setPen(isEnabled() ? (lit ? theme::textPrimary() : theme::textSecondary()) : theme::textMuted());
		const QRect textRect(LedSlotSize + 4, 0, width() - LedSlotSize - 4, height());
		p.drawText(textRect, Qt::AlignLeft | Qt::AlignVCenter, m_text);
	}
}

} // namespace mxm::gui
