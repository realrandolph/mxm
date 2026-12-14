/*
 * Fader.cpp - fader-widget used in mixer - partly taken from Hydrogen
 *
 * Copyright (c) 2008-2012 Tobias Doerffel <tobydox/at/users.sourceforge.net>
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

/*
 * Hydrogen
 * Copyright(c) 2002-2008 by Alex >Comix< Cominu [comix@users.sourceforge.net]
 *
 * http://www.hydrogen-music.org
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY, without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE. See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA
 *
 */

#include "Fader.h"

#include <QInputDialog>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>  // IWYU pragma: keep

#include "mxm_math.h"
#include "CaptionMenu.h"
#include "ConfigManager.h"
#include "DeprecationHelper.h"
#include "KeyboardShortcuts.h"
#include "SimpleTextFloat.h"
#include "UiTheme.h"

namespace
{
	constexpr auto c_dBScalingExponent = 3.f;
	//! The dbFS amount after which we drop down to -inf dbFS
	constexpr auto c_faderMinDb = -120.f;
}

namespace mxm::gui
{

SimpleTextFloat* Fader::s_textFloat = nullptr;

Fader::Fader(FloatModel* model, const QString& name, QWidget* parent, bool modelIsLinear) :
	QWidget(parent),
	FloatModelView(model, this),
	m_knobSize(embed::logicalSize(m_knob)),
	m_modelIsLinear(modelIsLinear)
{
	if (s_textFloat == nullptr)
	{
		s_textFloat = new SimpleTextFloat;
	}

	setWindowTitle(name);
	// For now resize the widget to the size of the previous background image "fader_background.png" as it was found in the classic and default theme
	constexpr QSize minimumSize(23, 116);
	setMinimumSize(minimumSize);
	resize(minimumSize);
	setSizePolicy(QSizePolicy::MinimumExpanding, QSizePolicy::MinimumExpanding);
	setModel(model);
	setHintText(tr("Volume:"), "%");

	m_conversionFactor = 100.0;

	if (model)
	{
		// We currently assume that the model is not changed later on and only connect here once

		// This is for example used to update the tool tip which shows the current value of the fader
		connect(model, &FloatModel::dataChanged, this, &Fader::modelValueChanged);

		// Trigger manually so that the tool tip is initialized correctly
		modelValueChanged();
	}
}


Fader::Fader(FloatModel* model, const QString& name, QWidget* parent, const QPixmap& knob, bool modelIsLinear) :
	Fader(model, name, parent, modelIsLinear)
{
	m_knob = knob;
}

void Fader::adjust(const Qt::KeyboardModifiers & modifiers, AdjustmentDirection direction)
{
	const auto adjustmentDb = determineAdjustmentDelta(modifiers) * (direction == AdjustmentDirection::Down ? -1. : 1.);
	adjustByDecibelDelta(adjustmentDb);
}

void Fader::adjustByDecibelDelta(float value)
{
	adjustModelByDBDelta(value);

	updateTextFloat();
	s_textFloat->showWithTimeout(1000);
}

void Fader::adjustByDialog()
{
	bool ok;

	if (modelIsLinear())
	{
		auto maxDB = ampToDbfs(model()->maxValue());
		const auto currentValue = model()->value() <= 0. ? c_faderMinDb : ampToDbfs(model()->value());

		float enteredValue = QInputDialog::getDouble(this, tr("Set value"),
							tr("Please enter a new value between %1 and %2:").arg(c_faderMinDb).arg(maxDB),
							currentValue, c_faderMinDb, maxDB, model()->getDigitCount(), &ok);

		if (ok)
		{
			model()->setValue(dbfsToAmp(enteredValue));
		}
		return;
	}
	else
	{
		// The model already is in dB
		auto minv = model()->minValue() * m_conversionFactor;
		auto maxv = model()->maxValue() * m_conversionFactor;
		float enteredValue = QInputDialog::getDouble(this, tr("Set value"),
							tr("Please enter a new value between %1 and %2:").arg(minv).arg(maxv),
							model()->getRoundedValue() * m_conversionFactor, minv, maxv, model()->getDigitCount(), &ok);

		if (ok)
		{
			model()->setValue(enteredValue / m_conversionFactor);
		}
	}
}

void Fader::contextMenuEvent(QContextMenuEvent* ev)
{
	CaptionMenu contextMenu(windowTitle());
	addDefaultActions(&contextMenu);
	contextMenu.exec(QCursor::pos());
	ev->accept();
}




void Fader::mouseMoveEvent(QMouseEvent* mouseEvent)
{
	const int localY = position(mouseEvent).y();

	setVolumeByLocalPixelValue(localY);

	updateTextFloat();
	s_textFloat->show();

	mouseEvent->accept();
}




void Fader::mousePressEvent(QMouseEvent* mouseEvent)
{
	const auto pos = position(mouseEvent);

	if (mouseEvent->button() == Qt::LeftButton &&
			!(mouseEvent->modifiers() & KBD_COPY_MODIFIER))
	{
		AutomatableModel* thisModel = model();
		if (thisModel)
		{
			thisModel->addJournalCheckPoint();
			thisModel->saveJournallingState(false);
		}

		const int localY = pos.y();
		const auto knobLowerPosY = calculateKnobPosYFromModel();
		const auto knobUpperPosY = knobLowerPosY - m_knobSize.height();

		const auto clickedOnKnob = localY >= knobUpperPosY && localY <= knobLowerPosY;

		if (clickedOnKnob)
		{
			// If the users clicked on the knob we want to compensate for the offset to the center line
			// of the knob when dealing with mouse move events.
			// This will make it feel like the users have grabbed the knob where they clicked.
			const auto knobCenterPos = knobLowerPosY - (m_knobSize.height() / 2);
			m_knobCenterOffset = localY - knobCenterPos;

			// In this case we also will not call setVolumeByLocalPixelValue, i.e. we do not make any immediate
			// changes. This should only happen if the users actually move the mouse while grabbing the knob.
			// This makes the knobs less "jumpy".
		}
		else
		{
			// If the users did not click on the knob then we assume that the fader knob's center should move to
			// the position of the click. We do not compensate for any offset.
			m_knobCenterOffset = 0;

			setVolumeByLocalPixelValue(localY);
		}

		updateTextFloat();
		s_textFloat->show();

		mouseEvent->accept();
	}
	else
	{
		AutomatableModelView::mousePressEvent(mouseEvent);
	}
}



void Fader::mouseDoubleClickEvent(QMouseEvent* mouseEvent)
{
	adjustByDialog();

	mouseEvent->accept();
}



void Fader::mouseReleaseEvent(QMouseEvent* mouseEvent)
{
	if (mouseEvent && mouseEvent->button() == Qt::LeftButton)
	{
		AutomatableModel* thisModel = model();
		if (thisModel)
		{
			thisModel->restoreJournallingState();
		}
	}

	// Always reset the offset to 0 regardless of which mouse button is pressed
	m_knobCenterOffset = 0;

	s_textFloat->hide();
}


void Fader::wheelEvent (QWheelEvent* ev)
{
	const int direction = (ev->angleDelta().y() > 0 ? 1 : -1) * (ev->inverted() ? -1 : 1);

	const float increment = determineAdjustmentDelta(ev->modifiers()) * direction;

	adjustByDecibelDelta(increment);

	ev->accept();
}

float Fader::determineAdjustmentDelta(const Qt::KeyboardModifiers & modifiers) const
{
	if (modifiers == Qt::ShiftModifier)
	{
		// The shift is intended to go through the values in very coarse steps as in:
		// "Shift into overdrive"
		return 3.f;
	}
	else if (modifiers == Qt::ControlModifier)
	{
		// The control key gives more control, i.e. it enables more fine-grained adjustments
		return 0.1f;
	}
	else if (modifiers & Qt::AltModifier)
	{
		// Work around a Qt bug in conjunction with the scroll wheel and the Alt key
		return 0.f;
	}

	return 1.f;
}

void Fader::adjustModelByDBDelta(float value)
{
	if (modelIsLinear())
	{
		const auto modelValue = model()->value();

		if (modelValue <= 0.)
		{
			// We are at -inf dB. Do nothing if we user wishes to decrease.
			if (value > 0)
			{
				// Otherwise set the model to the minimum value supported by the fader.
				model()->setValue(dbfsToAmp(c_faderMinDb));
			}
		}
		else
		{
			// We can safely compute the dB value as the value is greater than 0
			const auto valueInDB = ampToDbfs(modelValue);

			const auto adjustedValue = valueInDB + value;

			model()->setValue(adjustedValue < c_faderMinDb ? 0. : dbfsToAmp(adjustedValue));
		}
	}
	else
	{
		const auto adjustedValue = std::clamp(model()->value() + value, model()->minValue(), model()->maxValue());

		model()->setValue(adjustedValue);
	}
}

int Fader::calculateKnobPosYFromModel() const
{
	auto* m = model();

	auto const minV = m->minValue();
	auto const maxV = m->maxValue();
	auto const value = m->value();

	if (modelIsLinear())
	{
		// This method calculates the pixel position where the lower end of
		// the fader knob should be for the amplification value in the model.
		//
		// The following assumes that the model describes an amplification,
		// i.e. that values are in [0, max] and that 1 is unity, i.e. 0 dbFS.

		auto const distanceToMin = value - minV;

		// Prevent dbFS calculations with zero or negative values
		if (distanceToMin <= 0)
		{
			return height();
		}
		else
		{
			// Make sure that we do not get values less that the minimum fader dbFS
			// for the calculations that will follow.
			auto const actualDb = std::max(c_faderMinDb, ampToDbfs(value));

			const auto scaledRatio = computeScaledRatio(actualDb);

			// This returns results between:
			// * m_knobSize.height()  for a ratio of 1
			// * height()         for a ratio of 0
			return height() - (height() - m_knobSize.height()) * scaledRatio;
		}
	}
	else
	{
		// The model is in dB so we just show that in a linear fashion
		
		auto const clampedValue = std::clamp(value, minV, maxV);

		auto const ratio = (clampedValue - minV) / (maxV - minV);

		// This returns results between:
		// * m_knobSize.height()  for a ratio of 1
		// * height()         for a ratio of 0
		return height() - (height() - m_knobSize.height()) * ratio;
	}
}


void Fader::setVolumeByLocalPixelValue(int y)
{
	auto* m = model();

	// Compensate the offset where users have actually clicked
	y -= m_knobCenterOffset;

	// The y parameter gives us where the mouse click went.
	// Assume that the middle of the fader should go there.
	int const lowerFaderKnob = y + (m_knobSize.height() / 2);

	// In some cases we need the clamped lower position of the fader knob so we can ensure
	// that we only set allowed values in the model range.
	int const clampedLowerFaderKnob = std::clamp(lowerFaderKnob, m_knobSize.height(), height());

	if (modelIsLinear())
	{
		if (lowerFaderKnob >= height())
		{
			// Check the non-clamped value because otherwise we wouldn't be able to set -inf dB!
			model()->setValue(0);
		}
		else
		{
			// We are in the case where we set a value that's different from -inf dB so we use the clamped value
			// of the lower knob position so that we only set allowed values in the model range.

			// First map the lower knob position to [0, 1] so that we can apply some curve mapping, e.g.
			// square, cube, etc.
			LinearMap<float> knobMap(float(m_knobSize.height()), 1., float(height()), 0.);

			// Apply the inverse of what is done in calculateKnobPosYFromModel
			auto const knobPos = std::pow(knobMap.map(clampedLowerFaderKnob), 1./c_dBScalingExponent);

			float const maxDb = ampToDbfs(m->maxValue());

			LinearMap<float> dbMap(1., maxDb, 0., c_faderMinDb);

			float const dbValue = dbMap.map(knobPos);

			// Pull everything that's quieter than the minimum fader dbFS value down to 0 amplification.
			// This should not happen due to the steps above but let's be sure.
			// Otherwise compute the amplification value from the mapped dbFS value but make sure that we
			// do not exceed the maximum dbValue of the model
			float ampValue = dbValue < c_faderMinDb ? 0. : dbfsToAmp(std::min(maxDb, dbValue));

			model()->setValue(ampValue);
		}
	}
	else
	{
		LinearMap<float> valueMap(float(m_knobSize.height()), model()->maxValue(), float(height()), model()->minValue());

		model()->setValue(valueMap.map(clampedLowerFaderKnob));
	}
}

float Fader::computeScaledRatio(float dBValue) const
{
	const auto maxDb = ampToDbfs(model()->maxValue());

	const auto ratio = (dBValue - c_faderMinDb) / (maxDb - c_faderMinDb);

	return std::pow(ratio, c_dBScalingExponent);
}


///
/// Set peak value (0.0 .. 1.0)
///
bool Fader::updateChannelPeak(ChannelMeter& meter, float fPeak)
{
	bool dirty = false;
	if (meter.peak != fPeak)
	{
		meter.peak = fPeak;
		if (meter.peak >= meter.persistentPeak)
		{
			meter.persistentPeak = meter.peak;
			meter.lastPeakTimer.restart();
		}
		dirty = true;
	}

	if (meter.persistentPeak > 0.f && meter.lastPeakTimer.elapsed() > 1500)
	{
		meter.persistentPeak = qMax<float>(0.f, meter.persistentPeak - 0.05f);
		dirty = true;
	}
	return dirty;
}



void Fader::setPeak_L(float fPeak)
{
	if (updateChannelPeak(m_meters[0], fPeak))
	{
		emit peakChanged(std::max(m_meters[0].persistentPeak, m_meters[1].persistentPeak));
		update();
	}
}



void Fader::setPeak_R(float fPeak)
{
	if (updateChannelPeak(m_meters[1], fPeak))
	{
		emit peakChanged(std::max(m_meters[0].persistentPeak, m_meters[1].persistentPeak));
		update();
	}
}



int Fader::minimumWidthForLayout() const
{
	const auto count = std::max<ch_cnt_t>(1, m_channelLayout.channels());
	if (count <= DEFAULT_CHANNELS) { return 23; }
	// Compact per-channel bar spacing (4-6px per bar + 1px gap + bay border).
	const int barWidth = count <= 4 ? 6 : (count <= 6 ? 5 : 4);
	return std::clamp(static_cast<int>(count) * (barWidth + 1) + 5, 32, 68);
}



void Fader::setChannelLayout(const AudioChannelLayout& layout)
{
	const auto validLayout = layout.channels() > 0 ? layout : AudioChannelLayout::stereo();
	if (validLayout == m_channelLayout) { return; }
	m_channelLayout = validLayout;
	for (auto& meter : m_meters)
	{
		meter.peak = 0.f;
		meter.persistentPeak = 0.f;
	}
	const int minW = minimumWidthForLayout();
	setMinimumWidth(minW);
	if (width() != minW) { resize(minW, height()); }
	updateGeometry();
	updateToolTipText();
	update();
}



void Fader::setChannelPeaks(std::span<const float> peaks)
{
	const auto count = std::min<std::size_t>(
		std::max<std::size_t>(1, m_channelLayout.channels()),
		std::min<std::size_t>(peaks.size(), MaxChannelsPerAudioBuffer));
	bool dirty = false;
	float maxPersistent = 0.f;
	for (std::size_t ch = 0; ch < count; ++ch)
	{
		dirty |= updateChannelPeak(m_meters[ch], peaks[ch]);
		maxPersistent = std::max(maxPersistent, m_meters[ch].persistentPeak);
	}
	if (dirty)
	{
		emit peakChanged(maxPersistent);
		update();
	}
}



void Fader::updateToolTipText()
{
	QString tip = getModelValueAsDbString();
	if (m_channelLayout.channels() > DEFAULT_CHANNELS)
	{
		QStringList labels;
		for (ch_cnt_t ch = 0; ch < m_channelLayout.channels(); ++ch)
		{
			labels.push_back(speakerRoleShortLabel(m_channelLayout.role(ch), ch));
		}
		tip += QStringLiteral("\n%1 (%2)").arg(
			m_channelLayout.displayName(), labels.join(QStringLiteral(" · ")));
	}
	setToolTip(tip);
}



// update tooltip showing value and adjust position while changing fader value
void Fader::updateTextFloat()
{
	s_textFloat->setSource(this);
	if (m_conversionFactor == 100.0)
	{
		s_textFloat->setText(getModelValueAsDbString());
	}
	else
	{
		s_textFloat->setText(m_description + " " + QString("%1 ").arg(model()->value() * m_conversionFactor) + " " + m_unit);
	}

	s_textFloat->moveGlobal(this, QPoint(width() + 2, calculateKnobPosYFromModel() - s_textFloat->height() / 2));
}

void Fader::modelValueChanged()
{
	updateToolTipText();
}

QString Fader::getModelValueAsDbString() const
{
	QString label(tr("Volume: %1 dB"));
	// Check that the pointer isn't dangling, which can happen if the
	// model was dropped in order to load a new project from an existing one.
	auto* newModel = model();
	if (!newModel)
	{
		// model() was a dangling pointer, so return a sane default value.
		return label.arg(tr("-inf"));
	}
	const auto value = newModel->value();

	if (modelIsLinear())
	{
		if (value <= 0.)
		{
			return label.arg(tr("-inf"));
		}
		else
		{
			return label.arg(ampToDbfs(value), 3, 'f', 2);
		}
	}
	else
	{
		return label.arg(value, 3, 'f', 2);
	}
}

void Fader::paintEvent(QPaintEvent* ev)
{
	QPainter painter(this);

	// Draw the levels with peaks
	paintLevels(ev, painter, !m_levelsDisplayedInDBFS);

	if (ConfigManager::inst()->value( "ui", "showfaderticks" ).toInt() && modelIsLinear())
	{
		paintFaderTicks(painter);
	}

	// Draw the knob with a glowing neon cyan center cap bar
	const int knobX = (width() - m_knobSize.width()) / 2;
	const int knobY = calculateKnobPosYFromModel() - m_knobSize.height();
	painter.drawPixmap(knobX, knobY, m_knob);
	if (isEnabled())
	{
		painter.save();
		painter.setRenderHint(QPainter::Antialiasing, true);
		const qreal cy = knobY + m_knobSize.height() * 0.5;
		theme::drawNeonLine(painter,
			QLineF(knobX + 3.0, cy, knobX + m_knobSize.width() - 3.0, cy),
			theme::neonCyan(), 1.4, 1.15);
		painter.restore();
	}
}

void Fader::paintLevels(QPaintEvent* /*ev*/, QPainter& painter, bool linear)
{
	const auto mapper = linear
		? +[](float value) -> float { return value; }
		: +[](float value) -> float { return ampToDbfs(qMax(0.0001f, value)); };

	const float mappedMinPeak = mapper(m_fMinPeak);
	const float mappedMaxPeak = mapper(m_fMaxPeak);
	const float mappedUnity = mapper(1.f);

	painter.save();

	const QRect baseRect = rect();
	const int h = baseRect.height();
	const int channelCount = std::clamp<int>(m_channelLayout.channels(), 1, MaxChannelsPerAudioBuffer);
	const bool multichannel = channelCount > DEFAULT_CHANNELS;

	const int margin = 1;
	const int gap = multichannel ? 1 : 2;
	QRect bayRect = baseRect.adjusted(margin, margin, -margin, -margin);

	if (multichannel)
	{
		// Unified dark recessed meter bay for surround / discrete channel banks.
		painter.setRenderHint(QPainter::Antialiasing, true);
		painter.setPen(QPen(QColor(0x28, 0x2f, 0x38), 1.0));
		painter.setBrush(QColor(0x0a, 0x0c, 0x10));
		painter.drawRoundedRect(QRectF(bayRect).adjusted(0.5, 0.5, -0.5, -0.5), 3.0, 3.0);
		bayRect = bayRect.adjusted(2, 2, -2, -2);
	}

	const int totalGap = gap * (channelCount - 1);
	const int availWidth = std::max(channelCount, bayRect.width() - totalGap);
	const int meterTop = multichannel ? bayRect.y() : (margin + 1);
	const int meterHeight = multichannel ? bayRect.height() : (h - 2 * margin - 2);

	const LinearMap<float> valuesToWindowCoordinates(
		mappedMaxPeak, static_cast<float>(meterTop),
		mappedMinPeak, static_cast<float>(meterTop + meterHeight));

	const float mappedClipStarts = mapper(dbfsToAmp(0.f));
	const float mappedWarnEnd = mapper(dbfsToAmp(-0.01f));
	const float mappedWarnStart = mapper(dbfsToAmp(-6.f));
	const float mappedOkEnd = mapper(dbfsToAmp(-12.f));

	const float clipStartYCoord = valuesToWindowCoordinates.map(mappedClipStarts);
	const float okEndYCoord = valuesToWindowCoordinates.map(mappedOkEnd);
	const LinearMap<float> mapBetweenClipAndOk(mappedClipStarts, 0.f, mappedOkEnd, 1.f);

	QLinearGradient linearGrad(0, clipStartYCoord, 0, okEndYCoord);
	linearGrad.setColorAt(0, m_peakClip);
	linearGrad.setColorAt(mapBetweenClipAndOk.map(mappedWarnEnd), m_peakWarn);
	linearGrad.setColorAt(mapBetweenClipAndOk.map(mappedWarnStart), m_peakWarn);
	linearGrad.setColorAt(1, m_peakOk);

	// Warm amber-coral gradient makes the LFE channel immediately recognizable.
	QLinearGradient lfeGrad(0, clipStartYCoord, 0, okEndYCoord);
	lfeGrad.setColorAt(0, m_peakClip);
	lfeGrad.setColorAt(mapBetweenClipAndOk.map(mappedWarnStart), QColor(0xff, 0x7a, 0x3b));
	lfeGrad.setColorAt(1, QColor(0xf0, 0x9c, 0x1a));

	const auto channelSlotRect = [&](int ch) -> QRect {
		if (!multichannel && channelCount == 2)
		{
			const int w = (baseRect.width() - 2 * margin - gap) / 2;
			const int x = ch == 0 ? margin : (baseRect.width() - margin - w);
			return QRect(x, margin, w, h - 2 * margin);
		}
		if (!multichannel && channelCount == 1)
		{
			return QRect(margin + 3, margin, std::max(6, baseRect.width() - 2 * (margin + 3)), h - 2 * margin);
		}
		const int x0 = bayRect.x() + (ch * availWidth) / channelCount + ch * gap;
		const int x1 = bayRect.x() + ((ch + 1) * availWidth) / channelCount + ch * gap;
		return QRect(x0, bayRect.y(), std::max(2, x1 - x0), bayRect.height());
	};

	const qreal radius = multichannel ? 1.0 : 2.0;

	if (!multichannel)
	{
		QPainterPath bgPath;
		for (int ch = 0; ch < channelCount; ++ch)
		{
			bgPath.addRoundedRect(channelSlotRect(ch), radius, radius);
		}
		painter.fillPath(bgPath, Qt::black);
		painter.setClipPath(bgPath);
	}
	else
	{
		painter.setClipRect(bayRect);
	}

	const int unityY = static_cast<int>(valuesToWindowCoordinates.map(mappedUnity));
	if (getRenderUnityLine())
	{
		if (multichannel)
		{
			painter.fillRect(QRect(bayRect.x(), unityY, bayRect.width(), 1), QColor(0x46, 0x50, 0x5e, 180));
		}
		else
		{
			for (int ch = 0; ch < channelCount; ++ch)
			{
				const QRect inner = channelSlotRect(ch).marginsRemoved(QMargins(1, 1, 1, 1));
				painter.fillRect(QRect(inner.x(), unityY, inner.width(), 1), m_unityMarker);
			}
		}
	}

	for (int ch = 0; ch < channelCount; ++ch)
	{
		const QRect slot = channelSlotRect(ch);
		const QRect meterRect = multichannel ? slot : slot.marginsRemoved(QMargins(1, 1, 1, 1));

		if (multichannel)
		{
			// Subtle recessed channel well inside the unified meter bay.
			painter.fillRect(meterRect, QColor(0x13, 0x17, 0x1e));
		}

		const bool isLfe = m_channelLayout.role(static_cast<ch_cnt_t>(ch)) == SpeakerRole::Lfe;
		const QLinearGradient& grad = isLfe ? lfeGrad : linearGrad;

		const float mappedPeak = mapper(m_meters[ch].peak);
		const float mappedPersistent = mapper(m_meters[ch].persistentPeak);

		if (mappedPeak > mappedMinPeak)
		{
			QRect levelRect(meterRect);
			levelRect.setTop(static_cast<int>(valuesToWindowCoordinates.map(mappedPeak)));
			if (multichannel)
			{
				painter.fillRect(levelRect, grad);
			}
			else
			{
				QPainterPath meterPath;
				meterPath.addRoundedRect(levelRect, radius, radius);
				painter.fillPath(meterPath, grad);
			}
			// Luminous neon crest bloom at the active signal tip
			const QColor crestColor = mappedPeak >= mappedClipStarts
				? m_peakClip
				: (mappedPeak >= mappedWarnStart ? m_peakWarn : (isLfe ? theme::bebopAmber() : m_peakOk));
			painter.fillRect(QRect(levelRect.x(), levelRect.top() - 3, levelRect.width(), 7),
				theme::withAlpha(crestColor, 85));
			painter.fillRect(QRect(levelRect.x(), levelRect.top(), levelRect.width(), 2),
				theme::withAlpha(crestColor.lighter(165), 245));
		}

		if (mappedPersistent > mappedMinPeak)
		{
			const int peakY = static_cast<int>(valuesToWindowCoordinates.map(mappedPersistent));
			const QColor holdColor = mappedPersistent >= mappedClipStarts
				? m_peakClip
				: (mappedPersistent >= mappedWarnStart ? m_peakWarn : theme::neonCyan());
			painter.fillRect(QRect(meterRect.x(), peakY - 3, meterRect.width(), 8),
				theme::withAlpha(holdColor, 55));
			painter.fillRect(QRect(meterRect.x(), peakY - 1, meterRect.width(), 4),
				theme::withAlpha(holdColor, 125));
			painter.fillRect(QRect(meterRect.x(), peakY, meterRect.width(), multichannel ? 2 : 1),
				holdColor.lighter(155));
		}
	}

	painter.restore();
}

void Fader::paintFaderTicks(QPainter& painter)
{
	painter.save();

	const QPen zeroPen(QColor(255, 255, 255, 216), 2.5);
	const QPen nonZeroPen(QColor(255, 255, 255, 128), 1.);

	// We use the maximum dB value of the model to calculate the nearest multiple
	// of the step size that we use to paint the ticks so that we know the start point.
	// This code will paint ticks with steps that are defined by the step size around
	// the 0 dB marker.
	const auto maxDB = ampToDbfs(model()->maxValue());
	const auto stepSize = 6.f;
	const auto startValue = std::floor(maxDB / stepSize) * stepSize;

	for (float i = startValue; i >= c_faderMinDb; i-= stepSize)
	{
		const auto scaledRatio = computeScaledRatio(i);
		const auto maxHeight = height() - (height() - m_knobSize.height()) * scaledRatio - (m_knobSize.height() / 2);

		if (approximatelyEqual(i, 0.))
		{
			painter.setPen(zeroPen);
		}
		else
		{
			painter.setPen(nonZeroPen);
		}

		painter.drawLine(QPointF(0, maxHeight), QPointF(1, maxHeight));
		painter.drawLine(QPointF(width() - 1, maxHeight), QPointF(width(), maxHeight));
	}

	painter.restore();
}

} // namespace mxm::gui
