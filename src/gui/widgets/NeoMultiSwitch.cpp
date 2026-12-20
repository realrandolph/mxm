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
	QFont boldLabelFont = adjustedToPixelSize(font(), SMALL_FONT_SIZE);
	boldLabelFont.setBold(true);
	const QFontMetrics metrics(boldLabelFont);
	int maxChoiceW = 30;
	for (const QString& choice : m_choices)
	{
		maxChoiceW = std::max(maxChoiceW, metrics.horizontalAdvance(choice.trimmed()) + 14);
	}
	const int uniformTotal = maxChoiceW * static_cast<int>(m_choices.size());
	const int totalWidth = std::min(280, std::max(uniformTotal, metrics.horizontalAdvance(m_label) + 8));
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
	const QRectF rect = segmentsRect();
	if (m_choices.isEmpty() || !rect.contains(pos)) { return -1; }
	const double segmentWidth = rect.width() / m_choices.size();
	return std::clamp(static_cast<int>((pos.x() - rect.left()) / segmentWidth),
		0, static_cast<int>(m_choices.size()) - 1);
}

void NeoMultiSwitch::stepValue(int delta)
{
	if (IntModel* m = model())
	{
		const int next = std::clamp(m->value() + delta, m->minValue(), m->maxValue());
		if (next != m->value())
		{
			m->addJournalCheckPoint();
			m->setValue(next);
		}
	}
}

void NeoMultiSwitch::mousePressEvent(QMouseEvent* event)
{
	if ((event->button() == Qt::LeftButton && !(event->modifiers() & KBD_COPY_MODIFIER)))
	{
		const int index = segmentAt(position(event));
		if (index >= 0 && model())
		{
			const int target = model()->minValue() + index;
			if (target != model()->value())
			{
				if (AutomatableModel* m = modelUntyped()) { m->addJournalCheckPoint(); }
				model()->setValue(target);
			}
		}
		event->accept();
		return;
	}
	AutomatableModelView::mousePressEvent(event);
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
	if (m_hoveredIndex != -1) { m_hoveredIndex = -1; update(); }
	QWidget::leaveEvent(event);
}

void NeoMultiSwitch::wheelEvent(QWheelEvent* event)
{
	if (!model()) { return; }
	const int deltaY = event->angleDelta().y();
	if (deltaY == 0) { return; }
	const int direction = (deltaY < 0 ? 1 : -1) * (event->inverted() ? -1 : 1);
	stepValue(direction);
	event->accept();
}

void NeoMultiSwitch::keyPressEvent(QKeyEvent* event)
{
	IntModel* m = model();
	if (!m)
	{
		QWidget::keyPressEvent(event);
		return;
	}
	switch (event->key())
	{
	case Qt::Key_Left: case Qt::Key_Down: stepValue(-1); break;
	case Qt::Key_Right: case Qt::Key_Up: stepValue(1); break;
	case Qt::Key_Home:
		if (m->value() != m->minValue()) { m->addJournalCheckPoint(); m->setValue(m->minValue()); }
		break;
	case Qt::Key_End:
		if (m->value() != m->maxValue()) { m->addJournalCheckPoint(); m->setValue(m->maxValue()); }
		break;
	default:
		QWidget::keyPressEvent(event);
		return;
	}
	event->accept();
}

void NeoMultiSwitch::contextMenuEvent(QContextMenuEvent* event)
{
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
	const int selected = model() ? (model()->value() - model()->minValue()) : -1;

	theme::drawRoundedRect(p, segments, 3.0,
		enabled ? theme::recessedBg() : theme::chassisBg(),
		QPen(enabled ? (hasFocus() ? theme::semanticColor(theme::SemanticState::Focus)
			: theme::hairline()) : theme::hairline(), 1.0));

	if (m_choices.isEmpty()) { return; }

	const double segmentWidth = segments.width() / m_choices.size();
	QFont normalFont = labelFont;
	normalFont.setBold(false);
	QFont boldFont = labelFont;
	boldFont.setBold(true);
	const QFontMetrics normalMetrics(normalFont);
	const QFontMetrics boldMetrics(boldFont);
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
			theme::fillRoundedRect(p, seg.adjusted(1.0, 1.0, -1.0, -1.0), 2.0,
				theme::withAlpha(theme::neonCyan(), enabled ? 48 : 20));
			// Non-color selection cue: bold label plus 2 px left accent bar.
			theme::fillRoundedRect(p, QRectF(seg.left() + 1.5, seg.top() + 4.0, 2.0,
				std::max(2.0, seg.height() - 8.0)), 1.0,
				enabled ? theme::neonCyan() : theme::textMuted());
		}
		else if (isHovered)
		{
			theme::fillRoundedRect(p, seg.adjusted(1.0, 1.0, -1.0, -1.0), 2.0, theme::hoverBg());
		}

		p.setFont(isSelected ? boldFont : normalFont);
		p.setPen(!enabled ? theme::textMuted()
			: (isSelected ? theme::textPrimary() : theme::textSecondary()));
		const QRectF textRect = seg.adjusted(isSelected ? 5.0 : 4.0, 0.0, -4.0, 0.0);
		const QFontMetrics& metrics = isSelected ? boldMetrics : normalMetrics;
		p.drawText(textRect, Qt::AlignCenter, metrics.elidedText(
			m_choices[i].trimmed(), Qt::ElideRight, std::max(0, static_cast<int>(textRect.width()))));
	}

	p.setFont(labelFont);
	p.setPen(enabled ? theme::textSecondary() : theme::textMuted());
	p.drawText(labelRect, Qt::AlignCenter,
		labelMetrics.elidedText(m_label, Qt::ElideRight, labelRect.width()));
}

} // namespace mxm::gui
