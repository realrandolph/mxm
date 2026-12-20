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

QFont sizedFont(const QFont& base, int pixelSize)
{
	QFont f(base);
	f.setPixelSize(pixelSize);
	return f;
}

QFont boldSizedFont(const QFont& base, int pixelSize)
{
	QFont f = sizedFont(base, pixelSize);
	f.setBold(true);
	return f;
}

template <typename Predicate>
bool anyChannel(const AudioChannelLayout& layout, Predicate&& matches)
{
	for (ch_cnt_t ch = 0; ch < layout.channels(); ++ch)
	{
		if (matches(layout.role(ch))) { return true; }
	}
	return false;
}

auto normalizedModel(const QPointer<FloatModel>& model, float low, float high) -> float
{
	return model ? std::clamp(model->value() * 0.01f, low, high) : 0.f;
}

void setValueFromTrackPos(const QRectF& track, const QPointF& pos, const QPointer<FloatModel>& model)
{
	if (!model || track.height() <= 1.0) { return; }
	const float ratio = std::clamp(
		static_cast<float>((track.bottom() - pos.y()) / track.height()), 0.f, 1.f);
	model->setValue(ratio * 100.f);
}

bool containsNear(const QRectF& rect, const QPointF& pos)
{
	return rect.adjusted(-2.0, -4.0, 2.0, 4.0).contains(pos);
}

void resetModelJournalled(FloatModel* model)
{
	if (!model) { return; }
	model->addJournalCheckPoint();
	model->saveJournallingState(false);
	model->setValue(0.f);
	model->restoreJournallingState();
}

void resetPanAndHeight(FloatModel* panX, FloatModel* panY, FloatModel* height)
{
	resetModelJournalled(panX);
	resetModelJournalled(panY);
	resetModelJournalled(height);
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
	for (FloatModel* old : {m_panXModel.data(), m_panYModel.data(),
		m_lfeModel.data(), m_heightModel.data()})
	{
		if (old) { disconnect(old, nullptr, this, nullptr); }
	}
	m_panXModel = panXModel;
	m_panYModel = panYModel;
	m_lfeModel = lfeModel;
	m_heightModel = heightModel;
	for (FloatModel* model : {panXModel, panYModel, lfeModel, heightModel})
	{
		if (model) { connect(model, &FloatModel::dataChanged, this, qOverload<>(&QWidget::update)); }
	}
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
	return anyChannel(m_layout, [](SpeakerRole role) { return role == SpeakerRole::Lfe; });
}

auto SurroundPannerWidget::hasHeightChannels() const -> bool
{
	return anyChannel(m_layout, [](SpeakerRole role) { return isHeightSpeakerRole(role); });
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

auto SurroundPannerWidget::stageFieldRect() const -> QRectF
{
	return stageRect().adjusted(15.0, 15.0, -15.0, -15.0);
}

auto SurroundPannerWidget::sliderTrackRect(qreal rightOffset) const -> QRectF
{
	constexpr qreal trackWidth = 13.0;
	const qreal panelLeft = width() - CardPadding - SidePanelWidth;
	const qreal top = CardPadding + 32.0;
	const qreal bottom = height() - CardPadding - 28.0;
	return {panelLeft + SidePanelWidth - rightOffset - trackWidth, top, trackWidth,
		std::max<qreal>(36.0, bottom - top)};
}

auto SurroundPannerWidget::lfeTrackRect() const -> QRectF
{
	return sliderTrackRect(2.0);
}

auto SurroundPannerWidget::heightTrackRect() const -> QRectF
{
	return sliderTrackRect(hasLfeChannel() ? 20.0 : 2.0);
}

auto SurroundPannerWidget::centerButtonRect() const -> QRectF
{
	const qreal panelLeft = width() - CardPadding - SidePanelWidth;
	return {panelLeft, height() - CardPadding - 20.0, SidePanelWidth, 20.0};
}

auto SurroundPannerWidget::normalizedPanX() const -> float { return normalizedModel(m_panXModel, -1.f, 1.f); }
auto SurroundPannerWidget::normalizedPanY() const -> float { return normalizedModel(m_panYModel, -1.f, 1.f); }
auto SurroundPannerWidget::normalizedPanZ() const -> float { return normalizedModel(m_heightModel, 0.f, 1.f); }
auto SurroundPannerWidget::normalizedLfe() const -> float { return normalizedModel(m_lfeModel, 0.f, 1.f); }

auto SurroundPannerWidget::stagePointFor(float x, float y) const -> QPointF
{
	const QRectF r = stageFieldRect();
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
	const QRectF r = stageFieldRect();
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
	setValueFromTrackPos(lfeTrackRect(), pos, m_lfeModel);
}

void SurroundPannerWidget::updateHeightFromPos(const QPointF& pos)
{
	setValueFromTrackPos(heightTrackRect(), pos, m_heightModel);
}

auto SurroundPannerWidget::sliderAt(const QPointF& pos) const -> DragTarget
{
	if (hasHeightChannels() && containsNear(heightTrackRect(), pos)) { return DragTarget::HeightSlider; }
	if (hasLfeChannel() && containsNear(lfeTrackRect(), pos)) { return DragTarget::LfeSlider; }
	return DragTarget::None;
}

void SurroundPannerWidget::setHoverState(bool stage, bool lfe, bool height, bool center)
{
	if (stage == m_hoverStage && lfe == m_hoverLfe
		&& height == m_hoverHeight && center == m_hoverCenterBtn)
	{
		return;
	}
	m_hoverStage = stage;
	m_hoverLfe = lfe;
	m_hoverHeight = height;
	m_hoverCenterBtn = center;
	setCursor((stage || lfe || height || center) ? Qt::PointingHandCursor : Qt::ArrowCursor);
	update();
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
	theme::drawRoundedRect(p, outer, 7.0, cardGrad, QPen(theme::hairline(), 1.0));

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
	theme::drawRoundedRect(p, stage, 6.0, stageGrad,
		QPen(m_hoverStage ? theme::hairlineBright() : theme::hairline(), 1.0));

	// Concentric range rings & axis hairlines
	p.save();
	QPainterPath stageClip;
	stageClip.addRoundedRect(stage.adjusted(1.0, 1.0, -1.0, -1.0), 5.0, 5.0);
	p.setClipPath(stageClip);

	p.setBrush(Qt::NoBrush);
	p.setPen(QPen(theme::hairline(), 1.0, Qt::DashLine));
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

	struct SpeakerNode
	{
		ch_cnt_t channel;
		QPointF pos;
		float gain;
		bool overhead;
		QColor accent;
	};
	std::array<SpeakerNode, MaxChannelsPerAudioBuffer> nodes{};
	int nodeCount = 0;
	for (ch_cnt_t ch = 0; ch < m_layout.channels(); ++ch)
	{
		const auto pos = speakerPosition2D(m_layout.role(ch));
		if (!pos.spatial) { continue; }
		const bool overhead = isHeightSpeakerRole(m_layout.role(ch));
		nodes[nodeCount++] = {ch, stagePointFor(pos.x, pos.y),
			std::clamp(gains[ch], 0.f, 1.f), overhead,
			overhead ? theme::synthViolet() : panGreen};
	}

	// Soft glowing energy rays from puck to illuminated speakers
	for (int i = 0; i < nodeCount; ++i)
	{
		const SpeakerNode& node = nodes[i];
		if (node.gain < 0.04f) { continue; }
		QColor rayCol = node.accent;
		rayCol.setAlpha(static_cast<int>(node.gain * 90.f));
		p.setPen(QPen(rayCol, 1.2 + node.gain * 1.4));
		p.drawLine(puckPos, node.pos);
	}

	// Draw speaker nodes with dynamic luminosity
	p.setFont(boldSizedFont(font(), 8));
	for (int i = 0; i < nodeCount; ++i)
	{
		const SpeakerNode& node = nodes[i];
		const float g = node.gain;
		if (g > 0.05f)
		{
			QRadialGradient halo(node.pos, 14.0);
			halo.setColorAt(0.0, theme::withAlpha(node.accent, static_cast<int>(g * 120.f)));
			halo.setColorAt(1.0, Qt::transparent);
			p.setPen(Qt::NoPen);
			p.setBrush(halo);
			p.drawEllipse(node.pos, 14.0, 14.0);
		}
		const QColor fillCol = theme::blendColor(theme::recessedBg(), node.accent.darker(220), g);
		const QColor borderCol = theme::blendColor(theme::hairlineBright(), node.accent, g);
		const QColor textCol = theme::blendColor(theme::textSecondary(), theme::textPrimary(), g);
		const QString badgeLabel = speakerRoleShortLabel(m_layout.role(node.channel), node.channel);
		const qreal badgeW = std::max<qreal>(22.0, p.fontMetrics().horizontalAdvance(badgeLabel) + 6.0);
		const QRectF badgeRect(node.pos.x() - badgeW * 0.5, node.pos.y() - 6.5, badgeW, 13.0);
		const qreal corner = node.overhead ? 2.5 : 4.0;
		theme::drawRoundedRect(p, badgeRect, corner, fillCol, QPen(borderCol, 1.1));
		p.setPen(textCol);
		p.drawText(badgeRect, Qt::AlignCenter, badgeLabel);
	}

	// Dashed tether from center listener to sound source puck
	p.setPen(QPen(theme::withAlpha(panGreen, 135), 1.1, Qt::DotLine));
	p.drawLine(center, puckPos);

	// Luminous draggable puck
	const bool stageActive = m_dragTarget == DragTarget::Stage;
	const qreal glowRadius = (stageActive || m_hoverStage) ? 16.0 : 13.0;
	QRadialGradient puckGlow(puckPos, glowRadius);
	puckGlow.setColorAt(0.0, theme::withAlpha(panGreen, 150));
	puckGlow.setColorAt(0.5, theme::withAlpha(panGreen, 55));
	puckGlow.setColorAt(1.0, Qt::transparent);
	p.setPen(Qt::NoPen);
	p.setBrush(puckGlow);
	p.drawEllipse(puckPos, glowRadius, glowRadius);

	const qreal puckR = stageActive ? 6.5 : 5.8;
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
	theme::drawRoundedRect(p, pillRect, 4.0, theme::surfaceBg(), QPen(theme::hairlineBright(), 1.0));
	p.setPen(Qt::NoPen);
	p.setBrush(showHeight ? theme::synthViolet() : theme::phosphorGreen());
	p.drawEllipse(QPointF(pillRect.left() + 8.0, pillRect.center().y()), 2.6, 2.6);

	p.setFont(boldSizedFont(font(), 9));
	p.setPen(theme::textPrimary());
	const QRectF pillTextRect = pillRect.adjusted(14.0, 0.0, -4.0, 0.0);
	p.drawText(pillTextRect, Qt::AlignVCenter | Qt::AlignLeft,
		p.fontMetrics().elidedText(m_layout.displayName(), Qt::ElideRight,
			static_cast<int>(pillTextRect.width())));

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
		theme::drawRoundedRect(p, track, 3.5, theme::voidBg(),
			QPen(hovered ? accentHigh : theme::hairline(), 1.0));

		const QRectF inner = track.adjusted(2.0, 2.0, -2.0, -2.0);
		if (val > 0.005f)
		{
			const qreal fillH = inner.height() * static_cast<qreal>(val);
			const QRectF fillRect(inner.left(), inner.bottom() - fillH, inner.width(), fillH);
			QLinearGradient grad(inner.bottomLeft(), inner.topLeft());
			grad.setColorAt(0.0, accentLow);
			grad.setColorAt(1.0, accentHigh);
			theme::fillRoundedRect(p, fillRect, 2.0, grad);
		}
		const qreal handleY = inner.bottom() - inner.height() * static_cast<qreal>(val);
		theme::fillRoundedRect(p,
			QRectF(track.left() + 1.5, handleY - 1.8, track.width() - 3.0, 3.6), 1.5,
			theme::textPrimary());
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
	theme::drawRoundedRect(p, btn, 4.0,
		m_hoverCenterBtn ? theme::surfaceBg() : theme::recessedBg(),
		QPen(m_hoverCenterBtn ? panGreen : theme::hairline(), 1.0));
	p.setFont(sizedFont(font(), 9));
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
		resetPanAndHeight(m_panXModel, m_panYModel, m_heightModel);
		event->accept();
		return;
	}

	const DragTarget slider = sliderAt(pos);
	if (slider != DragTarget::None)
	{
		m_dragTarget = slider;
		if (slider == DragTarget::HeightSlider)
		{
			beginJournalling(m_heightModel);
			updateHeightFromPos(pos);
		}
		else
		{
			beginJournalling(m_lfeModel);
			updateLfeFromPos(pos);
		}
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

	switch (m_dragTarget)
	{
	case DragTarget::Stage: updateStageFromPos(pos, event->modifiers()); break;
	case DragTarget::LfeSlider: updateLfeFromPos(pos); break;
	case DragTarget::HeightSlider: updateHeightFromPos(pos); break;
	case DragTarget::None: break;
	}
	if (m_dragTarget != DragTarget::None)
	{
		event->accept();
		return;
	}

	setHoverState(stageRect().contains(pos),
		hasLfeChannel() && containsNear(lfeTrackRect(), pos),
		hasHeightChannels() && containsNear(heightTrackRect(), pos),
		centerButtonRect().contains(pos));
}

void SurroundPannerWidget::mouseReleaseEvent(QMouseEvent* event)
{
	if (event->button() != Qt::LeftButton || m_dragTarget == DragTarget::None)
	{
		QWidget::mouseReleaseEvent(event);
		return;
	}
	switch (m_dragTarget)
	{
	case DragTarget::Stage:
		endJournalling(m_panXModel);
		endJournalling(m_panYModel);
		break;
	case DragTarget::LfeSlider: endJournalling(m_lfeModel); break;
	case DragTarget::HeightSlider: endJournalling(m_heightModel); break;
	case DragTarget::None: break;
	}
	m_dragTarget = DragTarget::None;
	event->accept();
}

void SurroundPannerWidget::mouseDoubleClickEvent(QMouseEvent* event)
{
	if (event->button() != Qt::LeftButton)
	{
		QWidget::mouseDoubleClickEvent(event);
		return;
	}
	const QPointF pos = positionF(event);
	const DragTarget slider = sliderAt(pos);
	if (slider != DragTarget::None)
	{
		FloatModel* model = slider == DragTarget::HeightSlider ? m_heightModel : m_lfeModel;
		resetModelJournalled(model);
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
	const DragTarget slider = sliderAt(pos);
	const auto nudge = [&](const QPointer<FloatModel>& model, float low, float high) {
		if (model) { model->setValue(std::clamp(model->value() + step, low, high)); }
	};
	if (hasHeightChannels() && (slider == DragTarget::HeightSlider
		|| ((event->modifiers() & Qt::AltModifier) && stageRect().contains(pos))))
	{
		nudge(m_heightModel, 0.f, 100.f);
		event->accept();
		return;
	}
	if (slider == DragTarget::LfeSlider)
	{
		nudge(m_lfeModel, 0.f, 100.f);
		event->accept();
		return;
	}
	if (stageRect().contains(pos) && m_panYModel)
	{
		nudge(m_panYModel, -100.f, 100.f);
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
		menu.addAction(tr("Reset elevation height (0%)"), this, [this] { resetModelJournalled(m_heightModel); });
	}
	if (hasLfeChannel() && m_lfeModel)
	{
		menu.addAction(tr("Reset LFE send (0%)"), this, [this] { resetModelJournalled(m_lfeModel); });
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
			if (d.exec() != 1) { return; }
			if (auto* chosen = d.chosenController())
			{
				if (auto* connection = m->controllerConnection())
				{
					connection->setController(chosen);
				}
				else
				{
					m->setControllerConnection(new ControllerConnection(chosen));
				}
			}
			else if (auto* connection = m->controllerConnection())
			{
				delete connection;
				m->setControllerConnection(nullptr);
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
	setHoverState(false, false, false, false);
	QWidget::leaveEvent(event);
}

} // namespace mxm::gui
