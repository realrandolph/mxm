/*
 * LedCheckBox.h - procedural glowing neon LED toggle checkbox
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

#ifndef MXM_GUI_LED_CHECKBOX_H
#define MXM_GUI_LED_CHECKBOX_H

#include <QColor>
#include "AutomatableButton.h"

namespace mxm::gui
{

class MXM_EXPORT LedCheckBox : public AutomatableButton
{
	Q_OBJECT
public:
	enum class LedColor
	{
		Yellow,
		Green,
		Red
	};

	LedCheckBox(const QString& txt, QWidget* parent,
		const QString& name = QString(),
		LedColor color = LedColor::Yellow,
		bool legacyMode = true);
	LedCheckBox(QWidget* parent,
		const QString& name = QString(),
		LedColor color = LedColor::Yellow,
		bool legacyMode = true);

	inline const QString& text() const { return m_text; }

	void setText(const QString& s);
	void setLedColor(LedColor color);

	Q_PROPERTY(QString text READ text WRITE setText)

protected:
	void paintEvent(QPaintEvent* pe) override;

private:
	QColor m_ledColor;
	QString m_text;
	bool m_legacyMode;

	void onTextUpdated();
};

} // namespace mxm::gui

#endif // MXM_GUI_LED_CHECKBOX_H
