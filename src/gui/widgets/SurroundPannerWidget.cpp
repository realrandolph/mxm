/*
 * SurroundPannerWidget.cpp - 2D surround soundstage panner and LFE send control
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
 * You should have received a copy of the GNU General Public License along
 * with this program (see COPYING); if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
 */

#include "SurroundPannerWidget.h"

#include <algorithm>
#include <array>
#include <cmath>

#include <QContextMenuEvent>
#include <QLinearGradient>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QRadialGradient>
#include <QWheelEvent>

#include "AutomationClip.h"
#include "AutomationEditor.h"
#include "CaptionMenu.h"
#include "ControllerConnection.h"
#include "ControllerConnectionDialog.h"
#include "DeprecationHelper.h"
#include "Engine.h"
#include "GuiApplication.h"
#include "MainWindow.h"
#include "Song.h"
#include "UiTheme.h"

namespace mxm::gui
{

namespace
{

constexpr int CardPadding = 8;
constexpr int SidePanelWidth = 104;
constexpr int StageGap = 8;

auto blendColor(const QColor& a, const QColor& b, float t) -> QColor
{
	const float c = std::clamp(t, 0.f, 1.f);
	return QColor(
		static_cast<int>(a.red() + (b.red() - a.red()) * c),
		static_cast<int>(a.green() + (b.green() - a.green()) * c),
		static_cast<int>(a.blue() + (b.blue() - a.blue()) * c),
		static_cast<int>(a.alpha() + (b.alpha() - a.alpha()) * c));
}

bool containsNear(const QRectF& rect, const QPointF& pos)
{
	return rect.adjusted(-4.0, -4.0, 4.0, 4.0).contains(pos);
}

void resetPanAndHeight(FloatModel* panX, FloatModel* panY, FloatModel* height)
{
	if (panX) { panX->setValue(0.f); }
	if (panY) { panY->setValue(0.f); }
	if (height) { height->setValue(0.f); }
}

} // namespace

SurroundPannerWidget::SurroundPannerWidget(QWidget* parent)
	: QWidget(parent)
{
	setMouseTracking(true);
	setFixedHeight(160);
	setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
	setAccessibleName(tr("Surround Soundstage Panner"));
	setToolTip(tr("Surround Panner — Drag puck to position in the speaker field.\n"
		"Shift: fine adjust • Ctrl: snap axis • Alt+Wheel / Z slider: elevation height • "
		"LFE slider: independent subwoofer send • Double-click: reset • Right-click: automation"));
}

void SurroundPannerWidget::setModels(FloatModel* panXModel, FloatModel* panYModel,
	FloatModel* lfeModel, FloatModel* heightModel)
{
	if (m_panXModel) { disconnect(m_panXModel, nullptr, this, nullptr); }
	if (m_panYModel) { disconnect(m_panYModel, nullptr, this, nullptr); }
	if (m_lfeModel) { disconnect(m_lfeModel, nullptr, this, nullptr); }
	if (m_heightModel) { disconnect(m_heightModel, nullptr, this, nullptr); }

	m_panXModel = panXModel;
	m_panYModel = panYModel;
	m_lfeModel = lfeModel;
	m_heightModel = heightModel;

	const auto connectModel = [this](FloatModel* m) {
		if (m)
		{
			connect(m, &FloatModel::dataChanged, this, qOverload<>(&QWidget::update));
		}
	};
	connectModel(m_panXModel);
	connectModel(m_panYModel);
	connectModel(m_lfeModel);
	connectModel(m_heightModel);
	update();
}

void SurroundPannerWidget::setChannelLayout(const AudioChannelLayout& layout)
{
	if (m_layout == layout) { return; }
	m_layout = layout;
	update();
}

auto SurroundPannerWidget::sizeHint() const -> QSize
{
	return {264, 160};
}

auto SurroundPannerWidget::minimumSizeHint() const -> QSize
{
	return {224, 152};
}

auto SurroundPannerWidget::hasLfeChannel() const -> bool
{
	for (ch_cnt_t ch = 0; ch < m_layout.channels(); ++ch)
	{
		if (m_layout.role(ch) == SpeakerRole::Lfe) { return true; }
	}
	return false;
}

auto SurroundPannerWidget::hasHeightChannels() const -> bool
{
	for (ch_cnt_t ch = 0; ch < m_layout.channels(); ++ch)
	{
		if (isHeightSpeakerRole(m_layout.role(ch))) { return true; }
	}
	return false;
}

auto SurroundPannerWidget::stageRect() const -> QRectF
{
	const qreal availW = std::max<qreal>(80.0, width() - CardPadding * 2 - SidePanelWidth - StageGap);
	const qreal availH = std::max<qreal>(80.0, height() - CardPadding * 2);
	const qreal side = std::min(availW, availH);
	const qreal x = CardPadding + (availW - side) * 0.5;
	const qreal y = CardPadding + (availH - side) * 0.5;
	return {x, y, side, side};
}

auto SurroundPannerWidget::lfeTrackRect() const -> QRectF
{
	const qreal panelLeft = width() - CardPadding - SidePanelWidth;
	const qreal trackWidth = 13.0;
	const qreal x = panelLeft + SidePanelWidth - trackWidth - 2.0;
	const qreal top = CardPadding + 32.0;
	const qreal bottom = height() - CardPadding - 28.0;
	return {x, top, trackWidth, std::max<qreal>(36.0, bottom - top)};
}

auto SurroundPannerWidget::heightTrackRect() const -> QRectF
{
	const qreal panelLeft = width() - CardPadding - SidePanelWidth;
	const qreal trackWidth = 13.0;
	const qreal rightOffset = hasLfeChannel() ? (trackWidth + 7.0) : 2.0;
	const qreal x = panelLeft + SidePanelWidth - rightOffset - trackWidth;
	const qreal top = CardPadding + 32.0;
	const qreal bottom = height() - CardPadding - 28.0;
	return {x, top, trackWidth, std::max<qreal>(36.0, bottom - top)};
}

auto SurroundPannerWidget::centerButtonRect() const -> QRectF
{
	const qreal panelLeft = width() - CardPadding - SidePanelWidth;
	return {panelLeft, height() - CardPadding - 20.0, SidePanelWidth, 20.0};
}

auto SurroundPannerWidget::normalizedPanX() const -> float
{
	return m_panXModel ? std::clamp(m_panXModel->value() * 0.01f, -1.f, 1.f) : 0.f;
}

auto SurroundPannerWidget::normalizedPanY() const -> float
{
	return m_panYModel ? std::clamp(m_panYModel->value() * 0.01f, -1.f, 1.f) : 0.f;
}

auto SurroundPannerWidget::normalizedPanZ() const -> float
{
	return m_heightModel ? std::clamp(m_heightModel->value() * 0.01f, 0.f, 1.f) : 0.f;
}

auto SurroundPannerWidget::normalizedLfe() const -> float
{
	return m_lfeModel ? std::clamp(m_lfeModel->value() * 0.01f, 0.f, 1.f) : 0.f;
}

auto SurroundPannerWidget::stagePointFor(float x, float y) const -> QPointF
{
	const QRectF r = stageRect().adjusted(15.0, 15.0, -15.0, -15.0);
	const qreal px = r.center().x() + static_cast<qreal>(x) * (r.width() * 0.5);
	const qreal py = r.center().y() - static_cast<qreal>(y) * (r.height() * 0.5);
	return {px, py};
}

void SurroundPannerWidget::beginJournalling(FloatModel* model)
{
	if (model)
	{
		model->addJournalCheckPoint();
		model->saveJournallingState(false);
	}
}

void SurroundPannerWidget::endJournalling(FloatModel* model)
{
	if (model) { model->restoreJournallingState(); }
}

void SurroundPannerWidget::updateStageFromPos(const QPointF& pos, Qt::KeyboardModifiers mods)
{
	const QRectF r = stageRect().adjusted(15.0, 15.0, -15.0, -15.0);
	if (r.width() <= 1.0 || r.height() <= 1.0) { return; }

	float nx = 0.f;
	float ny = 0.f;
	if (mods & Qt::ShiftModifier)
	{
		const QPointF delta = pos - m_lastDragPos;
		constexpr float FineScale = 0.25f;
		nx = std::clamp(normalizedPanX() + static_cast<float>(delta.x() / (r.width() * 0.5)) * FineScale, -1.f, 1.f);
		ny = std::clamp(normalizedPanY() - static_cast<float>(delta.y() / (r.height() * 0.5)) * FineScale, -1.f, 1.f);
	}
	else
	{
		nx = std::clamp(static_cast<float>((pos.x() - r.center().x()) / (r.width() * 0.5)), -1.f, 1.f);
		ny = std::clamp(static_cast<float>((r.center().y() - pos.y()) / (r.height() * 0.5)), -1.f, 1.f);
	}

	if (mods & Qt::ControlModifier)
	{
		if (std::abs(nx) < 0.12f) { nx = 0.f; }
		if (std::abs(ny) < 0.12f) { ny = 0.f; }
	}

	if (m_panXModel) { m_panXModel->setValue(nx * 100.f); }
	if (m_panYModel) { m_panYModel->setValue(ny * 100.f); }
	m_lastDragPos = pos;
}

void SurroundPannerWidget::updateLfeFromPos(const QPointF& pos)
{
	if (!m_lfeModel) { return; }
	const QRectF tr = lfeTrackRect();
	if (tr.height() <= 1.0) { return; }
	const float ratio = std::clamp(static_cast<float>((tr.bottom() - pos.y()) / tr.height()), 0.f, 1.f);
	m_lfeModel->setValue(ratio * 100.f);
}

void SurroundPannerWidget::updateHeightFromPos(const QPointF& pos)
{
	if (!m_heightModel) { return; }
	const QRectF tr = heightTrackRect();
	if (tr.height() <= 1.0) { return; }
	const float ratio = std::clamp(static_cast<float>((tr.bottom() - pos.y()) / tr.height()), 0.f, 1.f);
	m_heightModel->setValue(ratio * 100.f);
}

void SurroundPannerWidget::paintEvent(QPaintEvent*)
{
	QPainter p(this);
	p.setRenderHint(QPainter::Antialiasing, true);
	p.setRenderHint(QPainter::TextAntialiasing, true);

	const QRectF outer = QRectF(rect()).adjusted(1.5, 1.5, -1.5, -1.5);
	const QColor panGreen = theme::phosphorGreen();

	// 1. Recessed studio card background with subtle vertical sheen
	QLinearGradient cardGrad(outer.topLeft(), outer.bottomLeft());
	cardGrad.setColorAt(0.0, theme::chassisBg());
	cardGrad.setColorAt(1.0, theme::recessedBg());
	p.setPen(QPen(theme::hairline(), 1.0));
	p.setBrush(cardGrad);
	p.drawRoundedRect(outer, 7.0, 7.0);

	// Subtle top inner specular hairline
	p.setPen(QPen(theme::withAlpha(Qt::white, 18), 1.0));
	p.drawLine(QPointF(outer.left() + 7.0, outer.top() + 1.0),
		QPointF(outer.right() - 7.0, outer.top() + 1.0));

	// 2. 2D Acoustic Soundstage
	const QRectF stage = stageRect();
	const QPointF center = stage.center();
	const qreal radius = stage.width() * 0.5 - 15.0;

	QRadialGradient stageGrad(center, stage.width() * 0.65);
	stageGrad.setColorAt(0.0, theme::chassisBg());
	stageGrad.setColorAt(0.7, theme::recessedBg());
	stageGrad.setColorAt(1.0, theme::voidBg());

	p.setPen(QPen(m_hoverStage ? theme::hairlineBright() : theme::hairline(), 1.0));
	p.setBrush(stageGrad);
	p.drawRoundedRect(stage, 6.0, 6.0);

	// Concentric range rings & axis hairlines
	p.save();
	QPainterPath stageClip;
	stageClip.addRoundedRect(stage.adjusted(1.0, 1.0, -1.0, -1.0), 5.0, 5.0);
	p.setClipPath(stageClip);

	p.setBrush(Qt::NoBrush);
	QPen ringPen(theme::hairline(), 1.0, Qt::DashLine);
	p.setPen(ringPen);
	p.drawEllipse(center, radius * 0.5, radius * 0.5);
	p.setPen(QPen(theme::hairline(), 1.0));
	p.drawEllipse(center, radius, radius);

	p.setPen(QPen(theme::withAlpha(theme::hairline(), 180), 1.0));
	p.drawLine(QPointF(stage.left() + 6.0, center.y()), QPointF(stage.right() - 6.0, center.y()));
	p.drawLine(QPointF(center.x(), stage.top() + 6.0), QPointF(center.x(), stage.bottom() - 6.0));

	// Minimalist top-down listener head silhouette at center
	p.setPen(QPen(theme::textMuted(), 1.2));
	p.setBrush(theme::surfaceBg());
	p.drawEllipse(center, 6.5, 7.5);
	// Ears
	p.setBrush(theme::elevatedBg());
	p.drawRoundedRect(QRectF(center.x() - 8.5, center.y() - 2.2, 2.4, 4.4), 1.0, 1.0);
	p.drawRoundedRect(QRectF(center.x() + 6.1, center.y() - 2.2, 2.4, 4.4), 1.0, 1.0);
	// Forward nose indicator
	QPainterPath nose;
	nose.moveTo(center.x() - 2.2, center.y() - 7.0);
	nose.lineTo(center.x(), center.y() - 10.2);
	nose.lineTo(center.x() + 2.2, center.y() - 7.0);
	nose.closeSubpath();
	p.setBrush(theme::hairlineBright());
	p.drawPath(nose);

	// Compute live per-speaker gains using the shared core DSP formula
	const float panX = normalizedPanX();
	const float panY = normalizedPanY();
	const float panZ = normalizedPanZ();
	const float lfeVal = normalizedLfe();
	std::array<float, MaxChannelsPerAudioBuffer> gains{};
	computeSurroundPanGains(m_layout, panX, panY, lfeVal,
		std::span<float>{gains.data(), m_layout.channels()}, panZ);

	const QPointF puckPos = stagePointFor(panX, panY);

	// Soft glowing energy rays from puck to illuminated speakers
	for (ch_cnt_t ch = 0; ch < m_layout.channels(); ++ch)
	{
		const auto role = m_layout.role(ch);
		const auto pos = speakerPosition2D(role);
		if (!pos.spatial) { continue; }
		const float g = std::clamp(gains[ch], 0.f, 1.f);
		if (g < 0.04f) { continue; }
		const QPointF sp = stagePointFor(pos.x, pos.y);
		QColor rayCol = isHeightSpeakerRole(role) ? theme::synthViolet() : panGreen;
		rayCol.setAlpha(static_cast<int>(g * 90.f));
		p.setPen(QPen(rayCol, 1.2 + g * 1.4));
		p.drawLine(puckPos, sp);
	}

	// Draw speaker nodes with dynamic luminosity
	QFont spFont = font();
	spFont.setPixelSize(8);
	spFont.setBold(true);
	p.setFont(spFont);

	for (ch_cnt_t ch = 0; ch < m_layout.channels(); ++ch)
	{
		const auto role = m_layout.role(ch);
		const auto pos = speakerPosition2D(role);
		if (!pos.spatial) { continue; }
		const float g = std::clamp(gains[ch], 0.f, 1.f);
		const QPointF sp = stagePointFor(pos.x, pos.y);
		const bool overhead = isHeightSpeakerRole(role);

		const QColor activeAccent = overhead ? theme::synthViolet() : panGreen;
		const QColor idleBorder = theme::hairlineBright();
		const QColor idleFill = theme::recessedBg();

		if (g > 0.05f)
		{
			QRadialGradient halo(sp, 14.0);
			QColor h = activeAccent;
			h.setAlpha(static_cast<int>(g * 120.f));
			halo.setColorAt(0.0, h);
			halo.setColorAt(1.0, Qt::transparent);
			p.setPen(Qt::NoPen);
			p.setBrush(halo);
			p.drawEllipse(sp, 14.0, 14.0);
		}

		const QColor fillCol = blendColor(idleFill, activeAccent.darker(220), g);
		const QColor borderCol = blendColor(idleBorder, activeAccent, g);
		const QColor textCol = blendColor(theme::textSecondary(), theme::textPrimary(), g);

		const QRectF badgeRect(sp.x() - 10.5, sp.y() - 6.5, 21.0, 13.0);
		p.setPen(QPen(borderCol, 1.1));
		p.setBrush(fillCol);
		p.drawRoundedRect(badgeRect, overhead ? 2.5 : 4.0, overhead ? 2.5 : 4.0);

		p.setPen(textCol);
		p.drawText(badgeRect, Qt::AlignCenter, speakerRoleShortLabel(role, ch));
	}

	// Dashed tether from center listener to sound source puck
	QPen tetherPen(theme::withAlpha(panGreen, 135), 1.1, Qt::DotLine);
	p.setPen(tetherPen);
	p.drawLine(center, puckPos);

	// Luminous draggable puck
	const qreal glowRadius = (m_dragTarget == DragTarget::Stage || m_hoverStage) ? 16.0 : 13.0;
	QRadialGradient puckGlow(puckPos, glowRadius);
	puckGlow.setColorAt(0.0, theme::withAlpha(panGreen, 150));
	puckGlow.setColorAt(0.5, theme::withAlpha(panGreen, 55));
	puckGlow.setColorAt(1.0, Qt::transparent);
	p.setPen(Qt::NoPen);
	p.setBrush(puckGlow);
	p.drawEllipse(puckPos, glowRadius, glowRadius);

	const qreal puckR = (m_dragTarget == DragTarget::Stage) ? 6.5 : 5.8;
	p.setPen(QPen(theme::textPrimary(), 1.5));
	p.setBrush(panGreen);
	p.drawEllipse(puckPos, puckR, puckR);
	p.setPen(Qt::NoPen);
	p.setBrush(theme::withAlpha(Qt::white, 210));
	p.drawEllipse(puckPos - QPointF(1.3, 1.3), 1.6, 1.6);

	p.restore();

	// 3. Right Side Panel — Layout Badge, Telemetry, Elevation Z & Independent LFE Sliders
	const qreal panelLeft = width() - CardPadding - SidePanelWidth;
	const bool showLfe = hasLfeChannel();
	const bool showHeight = hasHeightChannels();
	const int sliderCount = (showLfe ? 1 : 0) + (showHeight ? 1 : 0);
	const qreal infoWidth = std::max<qreal>(44.0, SidePanelWidth - sliderCount * 20.0);

	// Layout pill header
	const QRectF pillRect(panelLeft, CardPadding, SidePanelWidth, 18.0);
	p.setPen(QPen(theme::hairlineBright(), 1.0));
	p.setBrush(theme::surfaceBg());
	p.drawRoundedRect(pillRect, 4.0, 4.0);

	p.setPen(Qt::NoPen);
	p.setBrush(showHeight ? theme::synthViolet() : theme::phosphorGreen());
	p.drawEllipse(QPointF(pillRect.left() + 8.0, pillRect.center().y()), 2.6, 2.6);

	QFont pillFont = font();
	pillFont.setPixelSize(9);
	pillFont.setBold(true);
	p.setFont(pillFont);
	p.setPen(theme::textPrimary());
	p.drawText(pillRect.adjusted(14.0, 0.0, -4.0, 0.0), Qt::AlignVCenter | Qt::AlignLeft,
		m_layout.displayName());

	// Live X / Y / Z / LFE numeric telemetry (tabular monospace for zero jitter)
	const QFont labelFont = theme::microLegendFont(font(), 8, true);
	const QFont valueFont = theme::tabularMonoFont(9, true);

	const int pctX = static_cast<int>(std::round(panX * 100.f));
	const int pctY = static_cast<int>(std::round(panY * 100.f));
	const int pctZ = static_cast<int>(std::round(panZ * 100.f));
	const int pctLfe = static_cast<int>(std::round(lfeVal * 100.f));

	const QString xText = pctX == 0 ? tr("C")
		: (pctX < 0 ? tr("L%1").arg(-pctX) : tr("R%1").arg(pctX));
	const QString yText = pctY == 0 ? tr("MID")
		: (pctY > 0 ? tr("F%1").arg(pctY) : tr("B%1").arg(-pctY));

	const auto drawMetric = [&](qreal top, const QString& label, const QString& val, const QColor& accent) {
		p.setFont(labelFont);
		p.setPen(theme::textSecondary());
		p.drawText(QRectF(panelLeft, top, infoWidth, 10.0), Qt::AlignLeft | Qt::AlignVCenter, label);
		p.setFont(valueFont);
		p.setPen(accent);
		p.drawText(QRectF(panelLeft, top + 10.0, infoWidth, 12.0), Qt::AlignLeft | Qt::AlignVCenter, val);
	};

	const qreal rowStep = (showHeight && showLfe) ? 24.0 : 28.0;
	qreal metricY = CardPadding + 24.0;
	drawMetric(metricY, tr("PAN X"), xText, theme::textPrimary());
	metricY += rowStep;
	drawMetric(metricY, tr("Y DEP"), yText, theme::textPrimary());
	metricY += rowStep;
	if (showHeight)
	{
		drawMetric(metricY, tr("ELEV Z"), QStringLiteral("%1%").arg(pctZ),
			pctZ > 0 ? theme::synthViolet() : theme::textSecondary());
		metricY += rowStep;
	}
	if (showLfe)
	{
		drawMetric(metricY, tr("LFE"), QStringLiteral("%1%").arg(pctLfe),
			pctLfe > 0 ? theme::bebopAmber() : theme::textSecondary());
	}

	const auto drawVerticalSlider = [&](const QRectF& track, float val, bool hovered,
		const QString& tag, const QColor& accentLow, const QColor& accentHigh)
	{
		p.setFont(labelFont);
		p.setPen(hovered ? theme::textPrimary() : theme::textSecondary());
		p.drawText(QRectF(track.left() - 3.0, track.top() - 11.0, track.width() + 6.0, 10.0),
			Qt::AlignCenter, tag);

		p.setPen(QPen(hovered ? accentHigh : theme::hairline(), 1.0));
		p.setBrush(theme::voidBg());
		p.drawRoundedRect(track, 3.5, 3.5);

		const QRectF inner = track.adjusted(2.0, 2.0, -2.0, -2.0);
		if (val > 0.005f)
		{
			const qreal fillH = inner.height() * static_cast<qreal>(val);
			const QRectF fillRect(inner.left(), inner.bottom() - fillH, inner.width(), fillH);
			QLinearGradient grad(inner.bottomLeft(), inner.topLeft());
			grad.setColorAt(0.0, accentLow);
			grad.setColorAt(1.0, accentHigh);
			p.setPen(Qt::NoPen);
			p.setBrush(grad);
			p.drawRoundedRect(fillRect, 2.0, 2.0);
		}

		const qreal handleY = inner.bottom() - inner.height() * static_cast<qreal>(val);
		p.setPen(Qt::NoPen);
		p.setBrush(theme::textPrimary());
		p.drawRoundedRect(QRectF(track.left() + 1.5, handleY - 1.8, track.width() - 3.0, 3.6), 1.5, 1.5);
	};

	if (showHeight)
	{
		drawVerticalSlider(heightTrackRect(), panZ, m_hoverHeight, QStringLiteral("Z"),
			theme::synthViolet().darker(145), theme::synthViolet());
	}
	if (showLfe)
	{
		drawVerticalSlider(lfeTrackRect(), lfeVal, m_hoverLfe, QStringLiteral("LFE"),
			theme::bebopAmber().darker(130), theme::bebopAmber());
	}

	// Center reset pill button
	const QRectF btn = centerButtonRect();
	p.setPen(QPen(m_hoverCenterBtn ? panGreen : theme::hairline(), 1.0));
	p.setBrush(m_hoverCenterBtn ? theme::surfaceBg() : theme::recessedBg());
	p.drawRoundedRect(btn, 4.0, 4.0);

	QFont btnFont = font();
	btnFont.setPixelSize(9);
	p.setFont(btnFont);
	p.setPen(m_hoverCenterBtn ? theme::textPrimary() : theme::textSecondary());
	p.drawText(btn, Qt::AlignCenter, tr("Center"));
}

void SurroundPannerWidget::mousePressEvent(QMouseEvent* event)
{
	if (event->button() != Qt::LeftButton)
	{
		QWidget::mousePressEvent(event);
		return;
	}

	const QPointF pos = positionF(event);
	if (centerButtonRect().contains(pos))
	{
		beginJournalling(m_panXModel);
		beginJournalling(m_panYModel);
		beginJournalling(m_heightModel);
		resetPanAndHeight(m_panXModel, m_panYModel, m_heightModel);
		endJournalling(m_panXModel);
		endJournalling(m_panYModel);
		endJournalling(m_heightModel);
		event->accept();
		return;
	}

	if (hasHeightChannels() && containsNear(heightTrackRect(), pos))
	{
		m_dragTarget = DragTarget::HeightSlider;
		beginJournalling(m_heightModel);
		updateHeightFromPos(pos);
		event->accept();
		return;
	}

	if (hasLfeChannel() && containsNear(lfeTrackRect(), pos))
	{
		m_dragTarget = DragTarget::LfeSlider;
		beginJournalling(m_lfeModel);
		updateLfeFromPos(pos);
		event->accept();
		return;
	}

	if (stageRect().contains(pos))
	{
		m_dragTarget = DragTarget::Stage;
		m_lastDragPos = pos;
		beginJournalling(m_panXModel);
		beginJournalling(m_panYModel);
		if (!(event->modifiers() & Qt::ShiftModifier))
		{
			updateStageFromPos(pos, event->modifiers());
		}
		event->accept();
		return;
	}

	QWidget::mousePressEvent(event);
}

void SurroundPannerWidget::mouseMoveEvent(QMouseEvent* event)
{
	const QPointF pos = positionF(event);

	if (m_dragTarget == DragTarget::Stage)
	{
		updateStageFromPos(pos, event->modifiers());
		event->accept();
		return;
	}
	if (m_dragTarget == DragTarget::LfeSlider)
	{
		updateLfeFromPos(pos);
		event->accept();
		return;
	}
	if (m_dragTarget == DragTarget::HeightSlider)
	{
		updateHeightFromPos(pos);
		event->accept();
		return;
	}

	const bool nextHoverStage = stageRect().contains(pos);
	const bool nextHoverLfe = hasLfeChannel() && containsNear(lfeTrackRect(), pos);
	const bool nextHoverHeight = hasHeightChannels() && containsNear(heightTrackRect(), pos);
	const bool nextHoverBtn = centerButtonRect().contains(pos);
	if (nextHoverStage != m_hoverStage || nextHoverLfe != m_hoverLfe
		|| nextHoverHeight != m_hoverHeight || nextHoverBtn != m_hoverCenterBtn)
	{
		m_hoverStage = nextHoverStage;
		m_hoverLfe = nextHoverLfe;
		m_hoverHeight = nextHoverHeight;
		m_hoverCenterBtn = nextHoverBtn;
		setCursor((m_hoverStage || m_hoverLfe || m_hoverHeight || m_hoverCenterBtn)
			? Qt::PointingHandCursor : Qt::ArrowCursor);
		update();
	}
}

void SurroundPannerWidget::mouseReleaseEvent(QMouseEvent* event)
{
	if (event->button() == Qt::LeftButton && m_dragTarget != DragTarget::None)
	{
		if (m_dragTarget == DragTarget::Stage)
		{
			endJournalling(m_panXModel);
			endJournalling(m_panYModel);
		}
		else if (m_dragTarget == DragTarget::LfeSlider)
		{
			endJournalling(m_lfeModel);
		}
		else if (m_dragTarget == DragTarget::HeightSlider)
		{
			endJournalling(m_heightModel);
		}
		m_dragTarget = DragTarget::None;
		event->accept();
		return;
	}
	QWidget::mouseReleaseEvent(event);
}

void SurroundPannerWidget::mouseDoubleClickEvent(QMouseEvent* event)
{
	if (event->button() != Qt::LeftButton)
	{
		QWidget::mouseDoubleClickEvent(event);
		return;
	}
	const QPointF pos = positionF(event);
	if (hasHeightChannels() && containsNear(heightTrackRect(), pos))
	{
		if (m_heightModel) { m_heightModel->setValue(0.f); }
		event->accept();
		return;
	}
	if (hasLfeChannel() && containsNear(lfeTrackRect(), pos))
	{
		if (m_lfeModel) { m_lfeModel->setValue(0.f); }
		event->accept();
		return;
	}
	if (stageRect().contains(pos))
	{
		resetPanAndHeight(m_panXModel, m_panYModel, m_heightModel);
		event->accept();
		return;
	}
	QWidget::mouseDoubleClickEvent(event);
}

void SurroundPannerWidget::wheelEvent(QWheelEvent* event)
{
	const float step = (event->angleDelta().y() > 0 ? 1.f : -1.f)
		* ((event->modifiers() & Qt::ShiftModifier) ? 1.f : 5.f);
	const QPointF pos = event->position();
	if (hasHeightChannels() && (containsNear(heightTrackRect(), pos)
		|| ((event->modifiers() & Qt::AltModifier) && stageRect().contains(pos))))
	{
		if (m_heightModel)
		{
			m_heightModel->setValue(std::clamp(m_heightModel->value() + step, 0.f, 100.f));
		}
		event->accept();
		return;
	}
	if (hasLfeChannel() && containsNear(lfeTrackRect(), pos))
	{
		if (m_lfeModel)
		{
			m_lfeModel->setValue(std::clamp(m_lfeModel->value() + step, 0.f, 100.f));
		}
		event->accept();
		return;
	}
	if (stageRect().contains(pos) && m_panYModel)
	{
		m_panYModel->setValue(std::clamp(m_panYModel->value() + step, -100.f, 100.f));
		event->accept();
		return;
	}
	QWidget::wheelEvent(event);
}

void SurroundPannerWidget::contextMenuEvent(QContextMenuEvent* event)
{
	CaptionMenu menu(tr("Surround Panner"), this);
	menu.addAction(tr("Reset position (Center)"), this, [this] {
		resetPanAndHeight(m_panXModel, m_panYModel, m_heightModel);
	});
	if (hasHeightChannels() && m_heightModel)
	{
		menu.addAction(tr("Reset elevation height (0%)"), this, [this] { m_heightModel->setValue(0.f); });
	}
	if (hasLfeChannel() && m_lfeModel)
	{
		menu.addAction(tr("Reset LFE send (0%)"), this, [this] { m_lfeModel->setValue(0.f); });
	}
	menu.addSeparator();

	const auto addAutomationEntries = [&](const QString& label, FloatModel* m) {
		if (!m) { return; }
		auto* sub = menu.addMenu(label);
		sub->addAction(tr("Edit song-global automation"), this, [m] {
			getGUI()->automationEditor()->open(AutomationClip::globalAutomationClip(m));
		});
		sub->addAction(tr("Connect to controller..."), this, [m] {
			ControllerConnectionDialog d(getGUI()->mainWindow(), m);
			if (d.exec() == 1)
			{
				if (d.chosenController())
				{
					if (m->controllerConnection())
					{
						m->controllerConnection()->setController(d.chosenController());
					}
					else
					{
						m->setControllerConnection(new ControllerConnection(d.chosenController()));
					}
				}
				else if (m->controllerConnection())
				{
					delete m->controllerConnection();
					m->setControllerConnection(nullptr);
				}
			}
		});
	};
	addAutomationEntries(tr("Pan X (Left / Right)"), m_panXModel);
	addAutomationEntries(tr("Depth Y (Front / Back)"), m_panYModel);
	if (hasHeightChannels()) { addAutomationEntries(tr("Elevation Z (Height)"), m_heightModel); }
	if (hasLfeChannel()) { addAutomationEntries(tr("LFE Send"), m_lfeModel); }

	menu.exec(event->globalPos());
	event->accept();
}

void SurroundPannerWidget::leaveEvent(QEvent* event)
{
	if (m_hoverStage || m_hoverLfe || m_hoverHeight || m_hoverCenterBtn)
	{
		m_hoverStage = false;
		m_hoverLfe = false;
		m_hoverHeight = false;
		m_hoverCenterBtn = false;
		setCursor(Qt::ArrowCursor);
		update();
	}
	QWidget::leaveEvent(event);
}

} // namespace mxm::gui
