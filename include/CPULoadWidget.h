/*
 * CPULoadWidget.h - procedural segmented neon DSP load meter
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

#ifndef MXM_GUI_CPU_LOAD_WIDGET_H
#define MXM_GUI_CPU_LOAD_WIDGET_H

#include <algorithm>
#include <QTimer>
#include <QWidget>

#include "MxmTypes.h"

namespace mxm::gui
{

class CPULoadWidget : public QWidget
{
	Q_OBJECT
	Q_PROPERTY(int stepSize MEMBER m_stepSize)
public:
	explicit CPULoadWidget(QWidget* parent);
	~CPULoadWidget() override = default;

	QSize sizeHint() const override { return {116, 36}; }
	QSize minimumSizeHint() const override { return {96, 32}; }

protected:
	void paintEvent(QPaintEvent* ev) override;

protected slots:
	void updateCpuLoad();

private:
	int stepSize() const { return std::max(1, m_stepSize); }

	int m_currentLoad = 0;
	QTimer m_updateTimer;
	int m_stepSize = 1;
};

} // namespace mxm::gui

#endif // MXM_GUI_CPU_LOAD_WIDGET_H
