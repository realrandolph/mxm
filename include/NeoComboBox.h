/*
 * NeoComboBox.h - QComboBox styled with shared Neo-Machina vector chrome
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

#ifndef MXM_GUI_NEO_COMBO_BOX_H
#define MXM_GUI_NEO_COMBO_BOX_H

#include <algorithm>

#include <QAbstractItemView>
#include <QComboBox>
#include <QIcon>
#include <QPainter>
#include <QPixmap>

#include "FontHelper.h"
#include "UiTheme.h"

namespace mxm::gui
{

//! QComboBox rendered with the exact same Neo-Machina vector chrome as mxm::gui::ComboBox.
class NeoComboBox : public QComboBox
{
public:
	explicit NeoComboBox(QWidget* parent = nullptr, int height = 26)
		: QComboBox(parent)
	{
		setAttribute(Qt::WA_Hover, true);
		setCursor(Qt::PointingHandCursor);
		setFont(adjustedToPixelSize(font(), DEFAULT_FONT_SIZE));
		setFixedHeight(height);
		setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
	}

	void showPopup() override
	{
		if (auto* popupView = view())
		{
			popupView->setMinimumWidth(std::max(width(), popupView->sizeHintForColumn(0) + 24));
		}
		m_popupOpen = true;
		update();
		QComboBox::showPopup();
	}

	void hidePopup() override
	{
		m_popupOpen = false;
		QComboBox::hidePopup();
		update();
	}

protected:
	void paintEvent(QPaintEvent*) override
	{
		QPainter p(this);
		const QIcon icon = itemIcon(currentIndex());
		const QPixmap pm = icon.isNull() ? QPixmap() : icon.pixmap(16, 16);
		theme::paintNeoComboBox(p, rect(), currentText(), font(), underMouse(), m_popupOpen, isEnabled(), pm);
	}

private:
	bool m_popupOpen = false;
};

} // namespace mxm::gui

#endif // MXM_GUI_NEO_COMBO_BOX_H
