/*
 * NeoMultiSwitch.h - Neo-Machina segmented selector for discrete models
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

#ifndef MXM_GUI_NEO_MULTI_SWITCH_H
#define MXM_GUI_NEO_MULTI_SWITCH_H

#include <QStringList>
#include <QWidget>

#include "AutomatableModelView.h"

class QContextMenuEvent;
class QKeyEvent;
class QMouseEvent;
class QPaintEvent;
class QWheelEvent;

namespace mxm::gui
{

class MXM_EXPORT NeoMultiSwitch : public QWidget, public IntModelView
{
	Q_OBJECT
public:
	NeoMultiSwitch(const QStringList& choices, const QString& label,
		QWidget* parent = nullptr, const QString& name = QString());
	~NeoMultiSwitch() override = default;

	QSize sizeHint() const override;
	QSize minimumSizeHint() const override;

protected:
	void paintEvent(QPaintEvent*) override;
	void mousePressEvent(QMouseEvent* event) override;
	void mouseMoveEvent(QMouseEvent* event) override;
	void leaveEvent(QEvent* event) override;
	void wheelEvent(QWheelEvent* event) override;
	void keyPressEvent(QKeyEvent* event) override;
	void contextMenuEvent(QContextMenuEvent* event) override;

private:
	QRectF segmentsRect() const;
	int segmentAt(const QPointF& pos) const;
	void stepValue(int delta);

	QStringList m_choices;
	QString m_label;
	int m_hoveredIndex = -1;
};

} // namespace mxm::gui

#endif // MXM_GUI_NEO_MULTI_SWITCH_H
