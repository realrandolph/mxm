/*
 * Knob.cpp - powerful knob-widget
 *
 * Copyright (c) 2004-2014 Tobias Doerffel <tobydox/at/users.sourceforge.net>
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

#include "Knob.h"

#include <QInputDialog>
#include <QPainter>

#include "DeprecationHelper.h"
#include "FontHelper.h"
#include "UiTheme.h"
#include "mxm_math.h"

#include <algorithm>


namespace mxm::gui
{

Knob::Knob( KnobType _knob_num, QWidget * _parent, const QString & _name ) :
	FloatModelEditorBase(DirectionOfManipulation::Vertical, _parent, _name),
	m_label( "" ),
	m_angle( -10 ),
	m_lineWidth( 0 ),
	m_textColor( 255, 255, 255 ),
	m_knobNum( _knob_num )
{
	initUi( _name );
}

Knob::Knob(KnobType knobNum, const QString& labelText, QWidget* parent, LabelRendering labelRendering, const QString& name) :
	Knob(knobNum, parent, name)
{
	setLabel(labelText);

	if (labelRendering == LabelRendering::LegacyFixedFontSize)
	{
		setFixedFontSizeLabelRendering();
	}
}

Knob::Knob(KnobType knobNum, const QString& labelText, int labelPixelSize, QWidget* parent, const QString& name) :
	Knob(knobNum, parent, name)
{
	setFont(adjustedToPixelSize(font(), labelPixelSize));
	setLabel(labelText);
}

Knob::Knob( QWidget * _parent, const QString & _name ) :
	Knob( KnobType::Bright26, _parent, _name )
{
}



void Knob::initUi( const QString & _name )
{
	onKnobNumUpdated();
	setTotalAngle( 270.0f );
	setInnerRadius( 1.0f );
	setOuterRadius( 10.0f );

	// This is a workaround to enable style sheets for knobs which are not styled knobs.
	//
	// It works as follows: the palette colors that are assigned as the line color previously
	// had been hard coded in the drawKnob method for the different knob types. Now the
	// drawKnob method uses the line color to draw the lines. By assigning the palette colors
	// as the line colors here the knob lines will be drawn in this color unless the stylesheet
	// overrides that color.
	switch (knobNum())
	{
	case KnobType::Small17:
	case KnobType::Bright26:
	case KnobType::Dark28:
		m_lineActiveColor = theme::neonCyan();
		m_arcActiveColor = theme::neonCyan();
		break;
	case KnobType::Vintage32:
		m_lineActiveColor = theme::bebopAmber();
		m_arcActiveColor = theme::bebopAmber();
		break;
	default:
		break;
	}
	m_lineInactiveColor = theme::textMuted();
	m_arcInactiveColor = theme::withAlpha(theme::textMuted(), 90);
	m_textColor = theme::textSecondary();
}

int Knob::knobDiameter() const
{
	switch (m_knobNum)
	{
		case KnobType::Small17:   return 18;
		case KnobType::Bright26:  return 26;
		case KnobType::Dark28:    return 28;
		case KnobType::Vintage32: return 32;
		case KnobType::Styled:
		default:                  return 0;
	}
}

void Knob::onKnobNumUpdated()
{
	if (m_knobNum != KnobType::Styled)
	{
		updateFixedSize();
	}
}


const QString& Knob::getLabel() const
{
	return m_label;
}


void Knob::setLabel(const QString& txt)
{
	m_label = txt;

	updateFixedSize();

	update();
}


void Knob::setFixedFontSizeLabelRendering()
{
	m_fixedFontSizeLabelRendering = true;

	updateFixedSize();

	update();
}

void Knob::updateFixedSize()
{
	if (knobNum() == KnobType::Styled) { return; }

	const int diameter = knobDiameter();
	if (m_label.isEmpty())
	{
		setFixedSize(diameter, diameter);
		return;
	}

	if (fixedFontSizeLabelRendering())
	{
		const int labelWidth = QFontMetrics(adjustedToPixelSize(font(), SMALL_FONT_SIZE)).horizontalAdvance(m_label);
		setFixedSize(std::max(diameter, labelWidth + 2), diameter + 11);
	}
	else
	{
		const QFontMetrics fm(font());
		setFixedSize(std::max(diameter, fm.horizontalAdvance(m_label) + 2), diameter + fm.height() + 1);
	}
}

void Knob::setTotalAngle( float angle )
{
	if( angle < 10.0 )
	{
		m_totalAngle = 10.0;
	}
	else
	{
		m_totalAngle = angle;
	}

	update();
}




float Knob::innerRadius() const
{
	return m_innerRadius;
}



void Knob::setInnerRadius( float r )
{
	m_innerRadius = r;
}



float Knob::outerRadius() const
{
	return m_outerRadius;
}



void Knob::setOuterRadius( float r )
{
	m_outerRadius = r;
}




KnobType Knob::knobNum() const
{
	return m_knobNum;
}




void Knob::setknobNum( KnobType k )
{
	if( m_knobNum != k )
	{
		m_knobNum = k;
		onKnobNumUpdated();
	}
}




QPointF Knob::centerPoint() const
{
	return m_centerPoint;
}



float Knob::centerPointX() const
{
	return m_centerPoint.x();
}



void Knob::setCenterPointX( float c )
{
	m_centerPoint.setX( c );
}



float Knob::centerPointY() const
{
	return m_centerPoint.y();
}



void Knob::setCenterPointY( float c )
{
	m_centerPoint.setY( c );
}



float Knob::lineWidth() const
{
	return m_lineWidth;
}



void Knob::setLineWidth( float w )
{
	m_lineWidth = w;
}



QColor Knob::outerColor() const
{
	return m_outerColor;
}



void Knob::setOuterColor( const QColor & c )
{
	m_outerColor = c;
}



QColor Knob::textColor() const
{
	return m_textColor;
}



void Knob::setTextColor( const QColor & c )
{
	m_textColor = c;
}



QLineF Knob::calculateLine( const QPointF & _mid, float _radius, float _innerRadius ) const
{
	const float rarc = m_angle * std::numbers::pi_v<float> / 180.0;
	const float ca = std::cos(rarc);
	const float sa = -std::sin(rarc);

	return QLineF( _mid.x() - sa*_innerRadius, _mid.y() - ca*_innerRadius,
					_mid.x() - sa*_radius, _mid.y() - ca*_radius );
}



bool Knob::updateAngle()
{
	int angle = 0;
	if( model() && model()->maxValue() != model()->minValue() )
	{
		angle = angleFromValue( model()->inverseScaledValue( model()->value() ), model()->minValue(), model()->maxValue(), m_totalAngle );
	}
	if( qAbs( angle - m_angle ) > 0 )
	{
		m_angle = angle;
		return true;
	}
	return false;
}




void Knob::drawKnob(QPainter* p)
{
	updateAngle();

	p->save();
	p->setRenderHint(QPainter::Antialiasing, true);

	if (m_knobNum == KnobType::Styled)
	{
		if (m_outerColor.isValid())
		{
			QRadialGradient gradient(centerPoint(), outerRadius());
			gradient.setColorAt(0.4, p->pen().brush().color());
			gradient.setColorAt(1.0, m_outerColor);
			p->setPen(QPen(gradient, lineWidth(), Qt::SolidLine, Qt::RoundCap));
		}
		else
		{
			QPen pen = p->pen();
			pen.setWidthF(lineWidth());
			pen.setCapStyle(Qt::RoundCap);
			p->setPen(pen);
		}
		p->drawLine(calculateLine(centerPoint(), outerRadius(), innerRadius()));
		p->restore();
		return;
	}

	const bool enabled = isEnabled();

	// Progressive glow intensity: 0.0 (unlit / no glow) at leftmost -> 1.0 (full neon) at rightmost
	const qreal normPos = (m_totalAngle > 0.0f)
		? std::clamp(static_cast<qreal>((m_angle + m_totalAngle * 0.5f) / m_totalAngle), 0.0, 1.0)
		: 0.0;
	const qreal glowIntensity = enabled ? std::pow(normPos, 1.15) : 0.0;

	auto blendColor = [](const QColor& from, const QColor& to, qreal t) {
		return QColor::fromRgbF(
			from.redF() + (to.redF() - from.redF()) * t,
			from.greenF() + (to.greenF() - from.greenF()) * t,
			from.blueF() + (to.blueF() - from.blueF()) * t,
			from.alphaF() + (to.alphaF() - from.alphaF()) * t);
	};
	const QColor arcColor = enabled
		? blendColor(theme::hairlineBright(), m_arcActiveColor, std::min(1.0, 0.25 + 0.75 * normPos))
		: m_arcInactiveColor;
	const QColor lineColor = enabled
		? blendColor(theme::textSecondary(), m_lineActiveColor, std::min(1.0, 0.25 + 0.75 * normPos))
		: m_lineInactiveColor;

	// Reserve outer margin >= 2.35 * arcWidth so multi-pass neon bloom fades smoothly without edge clipping
	const qreal diameter = static_cast<qreal>(knobDiameter());
	const QPointF mid(width() * 0.5, diameter * 0.5);
	const qreal arcWidth = m_knobNum == KnobType::Small17 ? 1.45 : 1.85;
	const qreal arcRadius = std::max(4.5, diameter * 0.5 - arcWidth * 2.35);
	const QRectF arcRect(mid.x() - arcRadius, mid.y() - arcRadius, arcRadius * 2.0, arcRadius * 2.0);

	// Recessed outer dial track
	p->setPen(QPen(theme::withAlpha(theme::hairlineBright(), enabled ? 140 : 70), arcWidth, Qt::SolidLine, Qt::RoundCap));
	p->drawArc(arcRect, static_cast<int>((90.0f - m_totalAngle * 0.5f) * 16.0f),
		static_cast<int>(m_totalAngle * 16.0f));

	// Machined dark obsidian knob cap
	const qreal capRadius = std::max(3.2, arcRadius - arcWidth - 1.1);
	QRadialGradient capGrad(mid - QPointF(capRadius * 0.25, capRadius * 0.3), capRadius * 1.4);
	if (m_knobNum == KnobType::Bright26 || m_knobNum == KnobType::Vintage32)
	{
		capGrad.setColorAt(0.0, theme::hoverBg());
		capGrad.setColorAt(0.65, theme::surfaceBg());
		capGrad.setColorAt(1.0, theme::recessedBg());
	}
	else
	{
		capGrad.setColorAt(0.0, theme::elevatedBg());
		capGrad.setColorAt(0.7, theme::chassisBg());
		capGrad.setColorAt(1.0, theme::voidBg());
	}
	p->setBrush(capGrad);
	p->setPen(QPen(enabled ? theme::hairlineBright() : theme::hairline(), 1.0));
	p->drawEllipse(mid, capRadius, capRadius);

	// Glowing neon value arc from center value to current angle (scales smoothly from 0 at leftmost to peak at rightmost)
	if (model() && model()->maxValue() != model()->minValue())
	{
		const int centerAngle = angleFromValue(
			model()->inverseScaledValue(model()->centerValue()),
			model()->minValue(), model()->maxValue(), m_totalAngle);
		const int span16 = -16 * (m_angle - centerAngle);
		theme::drawNeonArc(*p, arcRect, (90 - centerAngle) * 16, span16, arcColor,
			arcWidth, 1.45 * glowIntensity);
	}

	// Glowing indicator needle on cap
	const qreal needleInner = m_knobNum == KnobType::Small17 ? 1.2 : capRadius * 0.25;
	const qreal needleOuter = std::max(needleInner + 1.8, capRadius - 1.2);
	const QLineF needle = calculateLine(mid, static_cast<float>(needleOuter), static_cast<float>(needleInner));
	theme::drawNeonLine(*p, needle, lineColor, m_knobNum == KnobType::Small17 ? 1.35 : 1.65, 1.3 * glowIntensity);

	p->restore();
}

void Knob::drawLabel(QPainter& p)
{
	if( !m_label.isEmpty() )
	{
		if (fixedFontSizeLabelRendering())
		{
			p.setFont(adjustedToPixelSize(p.font(), SMALL_FONT_SIZE));
		}
		auto fm = p.fontMetrics();
		const auto x = (width() - fm.horizontalAdvance(m_label)) / 2;
		const auto descent = fixedFontSizeLabelRendering() ? 2 : fm.descent();
		const auto y = height() - descent; 

		p.setPen(textColor());
		p.drawText(x, y, m_label);
	}
}

void Knob::paintEvent(QPaintEvent*)
{
	QPainter p(this);

	drawKnob(&p);
	drawLabel(p);
}

void Knob::changeEvent(QEvent * ev)
{
	if (ev->type() == QEvent::EnabledChange)
	{
		update();
	}
	else if (ev->type() == QEvent::FontChange)
	{
		updateFixedSize();
		update();
	}
}

QString VolumeKnob::currentValueToText()
{
	const auto* m = model();

	// Using std::abs to support volume models that allow negative values.
	// value == 0 is always assumed to be -inf.
	const auto roundedValue = m->getRoundedValue();
	const auto valueToVolumeRatio = std::abs(roundedValue) / m_zeroDbfsPoint;

	// NOTE: The " dBFS" units are hardcoded here instead of being set by setUnit(),
	//       allowing the model's context menu entries to display the correct units (usually "%").
	//       This workaround should be revisited after the parameter text refactor (#8379).
	if (valueToVolumeRatio == 0.) { return QStringLiteral("-∞ dBFS"); }

	if (roundedValue > 0)
	{
		return QStringLiteral("%1 dBFS").arg(ampToDbfs(valueToVolumeRatio), 3, 'f', 2);
	}
	else
	{
		return QStringLiteral("%1 dBFS (inverted)").arg(ampToDbfs(valueToVolumeRatio), 3, 'f', 2);
	}
}

QString VolumeKnob::getDynamicFloatingText(const QString& currentValue) const
{
	// Don't include the unit - the " dBFS" unit is included in currentValue
	return m_description + ' ' + currentValue;
}

void VolumeKnob::enterValue()
{
	assert(m_zeroDbfsPoint > 0);

	// Calculate the current value in dBFS
	const auto roundedValue = model()->getRoundedValue();
	const auto initalValue = std::abs(roundedValue) / m_zeroDbfsPoint;
	const auto initialDbValue = initalValue > 0. ? ampToDbfs(initalValue) : -96;

	// Calculate the upper bound in dBFS
	const auto magnitude = roundedValue >= 0 ? model()->maxValue() : std::abs(model()->minValue());
	const auto upperBound = ampToDbfs(magnitude / m_zeroDbfsPoint);

	constexpr auto lowerBound = -96.0;

	bool ok = false;
	float newVal = QInputDialog::getDouble(
		this,
		tr("Set value"),
		tr("Please enter a new value between %1 dBFS and %2 dBFS:")
			.arg(lowerBound).arg(upperBound),
		initialDbValue,
		lowerBound,
		upperBound,
		model()->getDigitCount(),
		&ok
	);

	if (!ok) { return; }

	// Convert from dBFS back to amplitude
	newVal = newVal <= lowerBound
		? 0.0f
		: dbfsToAmp(newVal) * m_zeroDbfsPoint;

	// Support both positive and negative amplitudes
	newVal = std::copysign(newVal, roundedValue);

	model()->setValue(newVal);
}

} // namespace mxm::gui
