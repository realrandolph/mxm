/*
 * Oscilloscope.h - procedural glowing phosphor master oscilloscope
 *
 * Copyright (c) 2005-2008 Tobias Doerffel <tobydox/at/users.sourceforge.net>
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

#ifndef MXM_GUI_OSCILLOSCOPE_H
#define MXM_GUI_OSCILLOSCOPE_H

#include <QColor>
#include <QPointF>
#include <QWidget>

#include "MxmTypes.h"

namespace mxm
{

class SampleFrame;

}

namespace mxm::gui
{

class Oscilloscope : public QWidget
{
	Q_OBJECT
public:
	Q_PROPERTY(QColor leftChannelColor READ leftChannelColor WRITE setLeftChannelColor)
	Q_PROPERTY(QColor rightChannelColor READ rightChannelColor WRITE setRightChannelColor)
	Q_PROPERTY(QColor otherChannelsColor READ otherChannelsColor WRITE setOtherChannelsColor)
	Q_PROPERTY(QColor clippingColor READ clippingColor WRITE setClippingColor)

	explicit Oscilloscope(QWidget* parent);
	~Oscilloscope() override;

	QSize sizeHint() const override { return {164, 46}; }
	QSize minimumSizeHint() const override { return {128, 38}; }

	void setActive(bool active);

	QColor const& leftChannelColor() const { return m_leftChannelColor; }
	void setLeftChannelColor(QColor const& leftChannelColor) { m_leftChannelColor = leftChannelColor; }

	QColor const& rightChannelColor() const { return m_rightChannelColor; }
	void setRightChannelColor(QColor const& rightChannelColor) { m_rightChannelColor = rightChannelColor; }

	QColor const& otherChannelsColor() const { return m_otherChannelsColor; }
	void setOtherChannelsColor(QColor const& otherChannelsColor) { m_otherChannelsColor = otherChannelsColor; }

	QColor const& clippingColor() const { return m_clippingColor; }
	void setClippingColor(QColor const& clippingColor) { m_clippingColor = clippingColor; }

protected:
	void paintEvent(QPaintEvent* pe) override;
	void mousePressEvent(QMouseEvent* me) override;

protected slots:
	void updateFromEngine();

private:
	bool clips(float level) const;

	QPointF* m_points;
	SampleFrame* m_buffer;
	bool m_active;

	QColor m_leftChannelColor;
	QColor m_rightChannelColor;
	QColor m_otherChannelsColor;
	QColor m_clippingColor;
};

} // namespace mxm::gui

#endif // MXM_GUI_OSCILLOSCOPE_H
