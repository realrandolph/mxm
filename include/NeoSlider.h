/*
 * NeoSlider.h - Neo-Machina horizontal/vertical slider for float models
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

#ifndef MXM_GUI_NEO_SLIDER_H
#define MXM_GUI_NEO_SLIDER_H

#include <functional>

#include <QString>

#include "FloatModelEditorBase.h"

namespace mxm::gui
{

class MXM_EXPORT NeoSlider : public FloatModelEditorBase
{
	Q_OBJECT
public:
	enum class Orientation
	{
		Horizontal,
		Vertical
	};

	NeoSlider(const QString& label, Orientation orientation, QWidget* parent = nullptr,
		const QString& name = QString());
	~NeoSlider() override = default;

	void setLabel(const QString& label);
	QString label() const { return m_label; }
	void setValueFormatter(std::function<QString(float)> formatter)
	{
		m_valueFormatter = std::move(formatter);
		update();
	}

	QSize sizeHint() const override;
	QSize minimumSizeHint() const override;

protected:
	void enterEvent(QEnterEvent* event) override;
	void leaveEvent(QEvent* event) override;
	void keyPressEvent(QKeyEvent* event) override;
	void paintEvent(QPaintEvent*) override;
	QString currentValueToText() override;

private:
	QString formattedValue() const;
	QString m_label;
	Orientation m_orientation = Orientation::Horizontal;
	std::function<QString(float)> m_valueFormatter;
};

} // namespace mxm::gui

#endif // MXM_GUI_NEO_SLIDER_H
