/*
 * NeoSlider.cpp - Neo-Machina horizontal/vertical slider for float models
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

#include "NeoSlider.h"

#include <algorithm>

#include <QFontMetrics>
#include <QKeyEvent>
#include <QPainter>
#include <QPainterPath>

#include "FontHelper.h"
#include "UiTheme.h"

namespace mxm::gui
{

NeoSlider::NeoSlider(const QString& label, Orientation orientation, QWidget* parent,
	const QString& name)
	: FloatModelEditorBase(
		orientation == Orientation::Horizontal
			? DirectionOfManipulation::Horizontal
			: DirectionOfManipulation::Vertical,
		parent, name)
	, m_label(label)
	, m_orientation(orientation)
{
	setFocusPolicy(Qt::StrongFocus);
	setSizePolicy(QSizePolicy::Preferred,
		orientation == Orientation::Horizontal ? QSizePolicy::Fixed : QSizePolicy::Preferred);
}

void NeoSlider::enterEvent(QEnterEvent* event)
{
	FloatModelEditorBase::enterEvent(event);
	update();
}

void NeoSlider::leaveEvent(QEvent* event)
{
	FloatModelEditorBase::leaveEvent(event);
	update();
}

void NeoSlider::keyPressEvent(QKeyEvent* event)
{
	FloatModel* m = model();
	if (!m)
	{
		FloatModelEditorBase::keyPressEvent(event);
		return;
	}
	const float range = m->maxValue() - m->minValue();
	const float delta = ((event->modifiers() & Qt::ShiftModifier) ? 0.005f : 0.02f) * range;
	float target = m->value();
	switch (event->key())
	{
	case Qt::Key_Left:
	case Qt::Key_Down:
		target = std::clamp(target - delta, m->minValue(), m->maxValue());
		break;
	case Qt::Key_Right:
	case Qt::Key_Up:
		target = std::clamp(target + delta, m->minValue(), m->maxValue());
		break;
	case Qt::Key_Home:
		target = m->minValue();
		break;
	case Qt::Key_End:
		target = m->maxValue();
		break;
	default:
		FloatModelEditorBase::keyPressEvent(event);
		return;
	}
	m->addJournalCheckPoint();
	m->setValue(target);
	emit sliderMoved(m->value());
	event->accept();
}

void NeoSlider::setLabel(const QString& label)
{
	if (m_label == label)
	{
		return;
	}
	m_label = label;
	updateGeometry();
	update();
}

QSize NeoSlider::sizeHint() const
{
	if (m_orientation == Orientation::Horizontal)
	{
		const QFontMetrics labelMetrics(adjustedToPixelSize(font(), SMALL_FONT_SIZE));
		const int preferredWidth = std::clamp(labelMetrics.horizontalAdvance(m_label) + 52, 128, 224);
		return QSize(preferredWidth, 42);
	}
	return QSize(56, 108);
}

QSize NeoSlider::minimumSizeHint() const
{
	return m_orientation == Orientation::Horizontal ? QSize(88, 38) : QSize(44, 88);
}

QString NeoSlider::formattedValue() const
{
	if (!model())
	{
		return {};
	}
	if (m_valueFormatter)
	{
		return m_valueFormatter(model()->value());
	}
	return QString::number(model()->getRoundedValue());
}

QString NeoSlider::currentValueToText()
{
	return formattedValue();
}

void NeoSlider::paintEvent(QPaintEvent*)
{
	if (!model()) { return; }

	QPainter p(this);
	p.setRenderHint(QPainter::Antialiasing, true);
	p.setRenderHint(QPainter::TextAntialiasing, true);

	const auto* mod = model();
	const double range = static_cast<double>(mod->maxValue()) - static_cast<double>(mod->minValue());
	const double value = static_cast<double>(mod->inverseScaledValue(mod->value()))
		- static_cast<double>(mod->minValue());
	const double normalized = range == 0.0 ? 0.0 : std::clamp(value / range, 0.0, 1.0);

	const bool enabled = isEnabled();
	const bool hovered = underMouse();
	const bool focused = hasFocus();
	const bool horizontal = m_orientation == Orientation::Horizontal;
	const QColor accent = enabled ? theme::neonCyan() : theme::textMuted();

	const QFont labelFont = adjustedToPixelSize(font(), SMALL_FONT_SIZE);
	const QFont valueFont = theme::tabularMonoFont(SMALL_FONT_SIZE, true);
	const QFontMetrics labelMetrics(labelFont);
	const QFontMetrics valueMetrics(valueFont);
	const QString valueText = formattedValue();

	QRectF trackRect;
	QRectF handleRect;
	if (horizontal)
	{
		const int margin = 4;
		const int rowH = std::max(labelMetrics.height(), valueMetrics.height());
		const int valueW = std::min(width() - margin * 2, valueMetrics.horizontalAdvance(valueText) + 2);
		const QRect labelRect(margin, 2, std::max(0, width() - margin * 2 - valueW - 6), rowH);
		const QRect valueRect(width() - margin - valueW, 2, valueW, rowH);
		trackRect = QRectF(margin, height() - 16, std::max(1, width() - margin * 2), 8.0);
		handleRect = QRectF(
			std::clamp(trackRect.left() + trackRect.width() * normalized - 5.0,
				trackRect.left() - 1.0, trackRect.right() - 9.0),
			trackRect.center().y() - 7.0, 10.0, 14.0);

		p.setFont(labelFont);
		p.setPen(enabled ? theme::textSecondary() : theme::textMuted());
		p.drawText(labelRect, Qt::AlignLeft | Qt::AlignVCenter,
			labelMetrics.elidedText(m_label, Qt::ElideRight, labelRect.width()));
		p.setFont(valueFont);
		p.setPen(enabled ? theme::textPrimary() : theme::textMuted());
		p.drawText(valueRect, Qt::AlignRight | Qt::AlignVCenter,
			valueMetrics.elidedText(valueText, Qt::ElideLeft, valueRect.width()));
	}
	else
	{
		const int margin = 2;
		const int valueH = valueMetrics.height();
		const int labelH = labelMetrics.height();
		const QRect valueRect(margin, 1, width() - margin * 2, valueH);
		const QRect labelRect(margin, height() - labelH - 1, width() - margin * 2, labelH);
		trackRect = QRectF(width() * 0.5 - 4.0, valueH + 5.0, 8.0,
			std::max(1.0, height() - valueH - labelH - 12.0));
		handleRect = QRectF(trackRect.center().x() - 10.0,
			std::clamp(trackRect.bottom() - trackRect.height() * normalized - 3.0,
				trackRect.top() - 3.0, trackRect.bottom() - 3.0),
			20.0, 6.0);

		p.setFont(valueFont);
		p.setPen(enabled ? theme::textPrimary() : theme::textMuted());
		p.drawText(valueRect, Qt::AlignHCenter | Qt::AlignVCenter,
			valueMetrics.elidedText(valueText, Qt::ElideRight, valueRect.width()));
		p.setFont(labelFont);
		p.setPen(enabled ? theme::textSecondary() : theme::textMuted());
		p.drawText(labelRect, Qt::AlignHCenter | Qt::AlignVCenter,
			labelMetrics.elidedText(m_label, Qt::ElideRight, labelRect.width()));
	}

	// Track well
	theme::drawRoundedRect(p, trackRect, 4.0, theme::recessedBg(),
		QPen(focused ? theme::semanticColor(theme::SemanticState::Focus)
			: (hovered ? theme::hairlineBright() : theme::hairline()), 1.0));

	// Value fill
	if (normalized > 0.0)
	{
		const QRectF fillRect = horizontal
			? QRectF(trackRect.left(), trackRect.top(),
				std::max(4.0, trackRect.width() * normalized), trackRect.height())
			: QRectF(trackRect.left(), trackRect.bottom() - std::max(4.0, trackRect.height() * normalized),
				trackRect.width(), std::max(4.0, trackRect.height() * normalized));
		QLinearGradient fill(fillRect.topLeft(), fillRect.bottomLeft());
		fill.setColorAt(0.0, horizontal ? accent.lighter(120) : theme::withAlpha(accent, 170));
		fill.setColorAt(1.0, horizontal ? theme::withAlpha(accent, 170) : accent.lighter(120));
		theme::fillRoundedRect(p, fillRect.adjusted(1.0, 1.0, -1.0, -1.0), 3.0, fill);
	}

	// Handle
	QLinearGradient handleGrad(handleRect.topLeft(), handleRect.bottomRight());
	handleGrad.setColorAt(0.0, enabled ? theme::elevatedBg() : theme::chassisBg());
	handleGrad.setColorAt(1.0, enabled ? theme::surfaceBg() : theme::recessedBg());
	theme::drawRoundedRect(p, handleRect, 2.5, handleGrad,
		QPen(enabled ? (hovered ? theme::neonCyan() : theme::textSecondary()) : theme::textMuted(), 1.0));
	p.setPen(QPen(enabled ? theme::textPrimary() : theme::textMuted(), 1.5));
	const QPointF center = handleRect.center();
	p.drawLine(horizontal
		? QLineF(center.x(), handleRect.top() + 3.0, center.x(), handleRect.bottom() - 3.0)
		: QLineF(handleRect.left() + 3.0, center.y(), handleRect.right() - 3.0, center.y()));
}

} // namespace mxm::gui
