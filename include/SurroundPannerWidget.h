/*
 * SurroundPannerWidget.h - 2D surround soundstage panner and LFE send control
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

#ifndef MXM_GUI_SURROUND_PANNER_WIDGET_H
#define MXM_GUI_SURROUND_PANNER_WIDGET_H

#include <QPointer>
#include <QRectF>
#include <QWidget>

#include "AudioChannelLayout.h"
#include "AutomatableModel.h"

namespace mxm::gui
{

/**
 * @brief Interactive 2D surround panner with dynamic speaker field and LFE send.
 *
 * Binds to a track's left/right panning model (X), front/back surround model (Y),
 * and LFE send model. Renders an antialiased soundstage whose speaker badges
 * illuminate according to @ref computeSurroundPanGains().
 */
class SurroundPannerWidget : public QWidget
{
	Q_OBJECT
public:
	explicit SurroundPannerWidget(QWidget* parent = nullptr);

	void setModels(FloatModel* panXModel, FloatModel* panYModel, FloatModel* lfeModel,
		FloatModel* heightModel = nullptr);
	void setChannelLayout(const AudioChannelLayout& layout);

	auto sizeHint() const -> QSize override;
	auto minimumSizeHint() const -> QSize override;

protected:
	void paintEvent(QPaintEvent* event) override;
	void mousePressEvent(QMouseEvent* event) override;
	void mouseMoveEvent(QMouseEvent* event) override;
	void mouseReleaseEvent(QMouseEvent* event) override;
	void mouseDoubleClickEvent(QMouseEvent* event) override;
	void wheelEvent(QWheelEvent* event) override;
	void contextMenuEvent(QContextMenuEvent* event) override;
	void leaveEvent(QEvent* event) override;

private:
	enum class DragTarget
	{
		None,
		Stage,
		LfeSlider,
		HeightSlider,
	};

	auto stageRect() const -> QRectF;
	auto stageFieldRect() const -> QRectF;
	auto sliderTrackRect(qreal rightOffset) const -> QRectF;
	auto lfeTrackRect() const -> QRectF;
	auto heightTrackRect() const -> QRectF;
	auto centerButtonRect() const -> QRectF;
	auto hasLfeChannel() const -> bool;
	auto hasHeightChannels() const -> bool;
	auto sliderAt(const QPointF& pos) const -> DragTarget;
	void setHoverState(bool stage, bool lfe, bool height, bool center);

	auto normalizedPanX() const -> float;
	auto normalizedPanY() const -> float;
	auto normalizedPanZ() const -> float;
	auto normalizedLfe() const -> float;

	auto stagePointFor(float x, float y) const -> QPointF;
	void updateStageFromPos(const QPointF& pos, Qt::KeyboardModifiers mods);
	void updateLfeFromPos(const QPointF& pos);
	void updateHeightFromPos(const QPointF& pos);
	void beginJournalling(FloatModel* model);
	void endJournalling(FloatModel* model);

	AudioChannelLayout m_layout = AudioChannelLayout::stereo();
	QPointer<FloatModel> m_panXModel;
	QPointer<FloatModel> m_panYModel;
	QPointer<FloatModel> m_lfeModel;
	QPointer<FloatModel> m_heightModel;

	DragTarget m_dragTarget = DragTarget::None;
	QPointF m_lastDragPos;
	bool m_hoverStage = false;
	bool m_hoverLfe = false;
	bool m_hoverHeight = false;
	bool m_hoverCenterBtn = false;
};

} // namespace mxm::gui

#endif // MXM_GUI_SURROUND_PANNER_WIDGET_H
