/*
 * LcdWidget.h - a widget for displaying numbers in LCD style
 *
 * Copyright (c) 2014 Tobias Doerffel <tobydox/at/users.sourceforge.net>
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

#ifndef MXM_GUI_LCD_WIDGET_H
#define MXM_GUI_LCD_WIDGET_H

#include <QMap>
#include <QWidget>

#include "mxm_export.h"

namespace mxm::gui
{

class MXM_EXPORT LcdWidget : public QWidget
{
	Q_OBJECT
	
	// theming qproperties
	Q_PROPERTY( QColor textColor READ textColor WRITE setTextColor )
	Q_PROPERTY( QColor textShadowColor READ textShadowColor WRITE setTextShadowColor )
	
public:
	explicit LcdWidget(QWidget* parent, const QString& name = QString(), bool leadingZero = false);
	LcdWidget(int numDigits, QWidget* parent, const QString& name = QString(), bool leadingZero = false);
	LcdWidget(int numDigits, const QString& style, QWidget* parent, const QString& name = QString(),
		bool leadingZero = false);

	void setValue(int value);
	void setValue(float value);
	void setLabel(const QString& label);

	void addTextForValue( int value, const QString& text )
	{
		m_textForValue[value] = text;
		update();
	}

	Q_PROPERTY( int numDigits READ numDigits WRITE setNumDigits )

	inline int numDigits() const { return m_numDigits; }
	inline void setNumDigits( int n ) { m_numDigits = n; updateSize(); }
	
	QColor textColor() const;
	void setTextColor( const QColor & c );
	
	QColor textShadowColor() const;
	void setTextShadowColor( const QColor & c );

	int cellHeight() const { return m_cellHeight; }
	QColor phosphorColor() const { return m_phosphorColor; }

	void setSeamless(bool left, bool right)
	{
		m_seamlessLeft = left;
		m_seamlessRight = right;
		updateSize();
	}

public slots:
	virtual void setMarginWidth( int width );


protected:
	void paintEvent( QPaintEvent * pe ) override;

	virtual void updateSize();


private:
	QMap<int, QString> m_textForValue;

	QString m_display;
	QString m_label;

	QColor m_textColor;
	QColor m_textShadowColor;
	QColor m_phosphorColor;

	int m_cellWidth;
	int m_cellHeight;
	int m_numDigits;
	int m_marginWidth;
	bool m_seamlessLeft;
	bool m_seamlessRight;
	bool m_leadingZero;

	int marginX(bool seamless) const { return seamless ? 0 : 1 + m_marginWidth; }
	int bayWidth() const { return m_cellWidth * m_numDigits + marginX(m_seamlessLeft) + marginX(m_seamlessRight); }
	int bayHeight() const { return m_cellHeight + 2; }
	void initUi( const QString& name, const QString &style ); //!< to be called by ctors

};

} // namespace mxm::gui

#endif // MXM_GUI_LCD_WIDGET_H
