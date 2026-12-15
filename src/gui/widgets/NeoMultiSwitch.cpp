/*
 * NeoMultiSwitch.cpp - Neo-Machina segmented selector for discrete models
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

#include "NeoMultiSwitch.h"

#include <algorithm>

#include <QContextMenuEvent>
#include <QFontMetrics>
#include <QKeyEvent>
#include <QMenu>
#include <QMouseEvent>
#include <QPainter>
#include <QWheelEvent>

#include "CaptionMenu.h"
#include "DeprecationHelper.h"
#include "FontHelper.h"
#include "KeyboardShortcuts.h"
#include "StringPairDrag.h"
#include "UiTheme.h"

namespace mxm::gui
{

NeoMultiSwitch::NeoMultiSwitch(const QStringList& choices, const QString& label,
	QWidget* parent, const QString& name)
	: QWidget(parent)
	, IntModelView(new IntModel(0, 0, std::max(0, static_cast<int>(choices.size()) - 1),
		nullptr, name, true), this)
	, m_choices(choices)
	, m_label(label)
{
	setWindowTitle(name);
	setFocusPolicy(Qt::StrongFocus);
	setMouseTracking(true);
	setAttribute(Qt::WA_Hover, true);
	setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
	doConnections();
}

QSize NeoMultiSwitch::sizeHint() const
{
	const QFont labelFont = adjustedToPixelSize(font(), SMALL_FONT_SIZE);
	const QFontMetrics metrics(labelFont);
	int totalWidth = 0;
	for (const QString& choice : m_choices)
	{
		totalWidth += std::max(30, metrics.horizontalAdvance(choice) + 14);
	}
	totalWidth = std::min(280, std::max(totalWidth, metrics.horizontalAdvance(m_label) + 8));
	return QSize(std::max(64, totalWidth), 38);
}

QSize NeoMultiSwitch::minimumSizeHint() const
{
	return QSize(48, 34);
}

QRectF NeoMultiSwitch::segmentsRect() const
{
	const QFont labelFont = adjustedToPixelSize(font(), SMALL_FONT_SIZE);
	const int labelH = QFontMetrics(labelFont).height();
	return QRectF(1.0, 1.0, std::max(1.0, width() - 2.0),
		std::max(10.0, height() - labelH - 4.0));
}

int NeoMultiSwitch::segmentAt(const QPointF& pos) const
{
	if (m_choices.isEmpty() || !segmentsRect().contains(pos))
	{
		return -1;
	}
	const QRectF rect = segmentsRect();
	const double segmentWidth = rect.width() / m_choices.size();
	const int index = static_cast<int>((pos.x() - rect.left()) / segmentWidth);
	return std::clamp(index, 0, static_cast<int>(m_choices.size()) - 1);
}

void NeoMultiSwitch::mousePressEvent(QMouseEvent* event)
{
	if ((event->button() == Qt::LeftButton && !(event->modifiers() & KBD_COPY_MODIFIER)))
	{
		const int index = segmentAt(position(event));
		if (index >= 0 && model())
		{
			AutomatableModel* m = modelUntyped();
			if (m)
			{
				m->addJournalCheckPoint();
			}
			model()->setValue(index);
		}
		event->accept();
		return;
	}
	AutomatableModelView::mousePressEvent(event);
	if (event->button() == Qt::LeftButton)
	{
		new StringPairDrag(QStringLiteral("automatable_model"),
			QString::number(modelUntyped() ? modelUntyped()->id() : 0), QPixmap(), this);
		event->accept();
	}
}

void NeoMultiSwitch::mouseMoveEvent(QMouseEvent* event)
{
	const int hovered = segmentAt(position(event));
	if (hovered != m_hoveredIndex)
	{
		m_hoveredIndex = hovered;
		update();
	}
	QWidget::mouseMoveEvent(event);
}

void NeoMultiSwitch::leaveEvent(QEvent* event)
{
	m_hoveredIndex = -1;
	update();
	QWidget::leaveEvent(event);
}

void NeoMultiSwitch::wheelEvent(QWheelEvent* event)
{
	if (!model())
	{
		return;
	}
	const int direction = (event->angleDelta().y() < 0 ? 1 : -1)
		* (event->inverted() ? -1 : 1);
	model()->setValue(std::clamp(model()->value() + direction,
		model()->minValue(), model()->maxValue()));
	event->accept();
}

void NeoMultiSwitch::keyPressEvent(QKeyEvent* event)
{
	if (!model())
	{
		QWidget::keyPressEvent(event);
		return;
	}
	switch (event->key())
	{
	case Qt::Key_Left:
	case Qt::Key_Down:
		model()->setValue(std::clamp(model()->value() - 1,
			model()->minValue(), model()->maxValue()));
		event->accept();
		return;
	case Qt::Key_Right:
	case Qt::Key_Up:
		model()->setValue(std::clamp(model()->value() + 1,
			model()->minValue(), model()->maxValue()));
		event->accept();
		return;
	case Qt::Key_Home:
		model()->setValue(model()->minValue());
		event->accept();
		return;
	case Qt::Key_End:
		model()->setValue(model()->maxValue());
		event->accept();
		return;
	default:
		break;
	}
	QWidget::keyPressEvent(event);
}

void NeoMultiSwitch::contextMenuEvent(QContextMenuEvent* event)
{
	mouseReleaseEvent(nullptr);
	CaptionMenu menu(model() ? model()->displayName() : windowTitle(), this);
	addDefaultActions(&menu);
	menu.exec(event->globalPos());
	event->accept();
}

void NeoMultiSwitch::paintEvent(QPaintEvent*)
{
	QPainter p(this);
	p.setRenderHint(QPainter::Antialiasing, true);
	p.setRenderHint(QPainter::TextAntialiasing, true);

	const QFont labelFont = adjustedToPixelSize(font(), SMALL_FONT_SIZE);
	const QFontMetrics labelMetrics(labelFont);
	const QRectF segments = segmentsRect();
	const int labelH = labelMetrics.height();
	const QRect labelRect(2, height() - labelH - 1, width() - 4, labelH);

	const bool enabled = isEnabled();
	const int selected = model() ? model()->value() : -1;

	p.setPen(QPen(enabled ? (hasFocus() ? theme::semanticColor(theme::SemanticState::Focus)
		: theme::hairline()) : theme::hairline(), 1.0));
	p.setBrush(enabled ? theme::recessedBg() : theme::chassisBg());
	p.drawRoundedRect(segments, 3.0, 3.0);

	if (m_choices.isEmpty())
	{
		return;
	}

	const double segmentWidth = segments.width() / m_choices.size();
	p.setFont(labelFont);
	for (int i = 0; i < m_choices.size(); ++i)
	{
		const QRectF seg(segments.left() + i * segmentWidth, segments.top(),
			segmentWidth, segments.height());
		const bool isSelected = i == selected;
		const bool isHovered = enabled && i == m_hoveredIndex;

		if (i > 0)
		{
			p.setPen(QPen(theme::hairline(), 1.0));
			p.drawLine(QPointF(seg.left(), seg.top() + 2.0), QPointF(seg.left(), seg.bottom() - 2.0));
		}

		if (isSelected)
		{
			p.setPen(Qt::NoPen);
			p.setBrush(theme::withAlpha(theme::neonCyan(), enabled ? 48 : 20));
			p.drawRoundedRect(seg.adjusted(1.0, 1.0, -1.0, -1.0), 2.0, 2.0);
			// Non-color selection cue: bold label plus 2 px left accent bar.
			p.setPen(Qt::NoPen);
			p.setBrush(enabled ? theme::neonCyan() : theme::textMuted());
			p.drawRoundedRect(QRectF(seg.left() + 1.5, seg.top() + 4.0, 2.0,
				std::max(2.0, seg.height() - 8.0)), 1.0, 1.0);
		}
		else if (isHovered)
		{
			p.setPen(Qt::NoPen);
			p.setBrush(theme::hoverBg());
			p.drawRoundedRect(seg.adjusted(1.0, 1.0, -1.0, -1.0), 2.0, 2.0);
		}

		QFont segmentFont = labelFont;
		segmentFont.setBold(isSelected);
		p.setFont(segmentFont);
		p.setPen(!enabled ? theme::textMuted()
			: (isSelected ? theme::textPrimary() : theme::textSecondary()));
		const QRectF textRect = seg.adjusted(isSelected ? 5.0 : 4.0, 0.0, -4.0, 0.0);
		const QString elided = QFontMetrics(segmentFont).elidedText(
			m_choices[i].trimmed(), Qt::ElideRight, std::max(0, static_cast<int>(textRect.width())));
		p.drawText(textRect, Qt::AlignCenter, elided);
	}

	p.setFont(labelFont);
	p.setPen(enabled ? theme::textSecondary() : theme::textMuted());
	p.drawText(labelRect, Qt::AlignCenter,
		labelMetrics.elidedText(m_label, Qt::ElideRight, labelRect.width()));
}

} // namespace mxm::gui
