/*
 * ComboBox.cpp - implementation of MXM combobox
 *
 * Copyright (c) 2006-2014 Tobias Doerffel <tobydox/at/users.sourceforge.net>
 * Copyright (c) 2008-2009 Paul Giblock <pgib/at/users.sourceforge.net>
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


#include "ComboBox.h"

#include <algorithm>
#include <cmath>

#include <QMouseEvent>
#include <QPainter>
#include <QScreen>

#include "CaptionMenu.h"
#include "FontHelper.h"
#include "DeprecationHelper.h"
#include "UiTheme.h"

namespace mxm::gui
{
const int CB_ARROW_BTN_WIDTH = 18;


ComboBox::ComboBox( QWidget * _parent, const QString & _name ) :
	QWidget( _parent ),
	IntModelView( new ComboBoxModel( nullptr, QString(), true ), this ),
	m_menu( this ),
	m_pressed( false )
{
	setFixedHeight( ComboBox::DEFAULT_HEIGHT );
	setAttribute( Qt::WA_Hover, true );
	setCursor( Qt::PointingHandCursor );

	setFont(adjustedToPixelSize(font(), DEFAULT_FONT_SIZE));

	connect( &m_menu, SIGNAL(triggered(QAction*)),
				this, SLOT(setItem(QAction*)));

	setWindowTitle( _name );
	doConnections();
}






void ComboBox::selectNext()
{
	model()->setValue(model()->value() + 1);
}




void ComboBox::selectPrevious()
{
	model()->setValue(model()->value() - 1);
}



void ComboBox::contextMenuEvent( QContextMenuEvent * event )
{
	if( model() == nullptr || event->x() <= width() - CB_ARROW_BTN_WIDTH )
	{
		QWidget::contextMenuEvent( event );
		return;
	}

	CaptionMenu contextMenu( model()->displayName() );
	addDefaultActions( &contextMenu );
	contextMenu.exec( QCursor::pos() );
}




void ComboBox::mousePressEvent( QMouseEvent* event )
{
	if( model() == nullptr )
	{
		return;
	}

	const auto pos = position(event);

	if( event->button() == Qt::LeftButton && ! ( event->modifiers() & Qt::ControlModifier ) )
	{
		if (pos.x() > width() - CB_ARROW_BTN_WIDTH)
		{
			m_pressed = true;
			update();

			m_menu.clear();
			for( int i = 0; i < model()->size(); ++i )
			{
				QAction * a = m_menu.addAction( model()->itemPixmap( i ) ? model()->itemPixmap( i )->pixmap() : QPixmap(),
													model()->itemText( i ) );
				a->setData( i );
			}

			QPoint gpos = mapToGlobal(QPoint(0, height()));

			bool const menuCanBeFullyShown = screen()->geometry().contains(QRect(gpos, m_menu.sizeHint()));
			if (menuCanBeFullyShown)
			{
				m_menu.exec(gpos);
			}
			else
			{
				m_menu.exec(mapToGlobal(QPoint(width(), 0)));
			}

			m_pressed = false;
			update();
		}
		else if( event->button() == Qt::LeftButton )
		{
			selectNext();
			update();
		}
	}
	else if( event->button() == Qt::RightButton )
	{
		selectPrevious();
		update();
	}
	else
	{
		IntModelView::mousePressEvent( event );
	}
}




void ComboBox::paintEvent( QPaintEvent * )
{
	QPainter p( this );
	p.setRenderHint( QPainter::Antialiasing, true );
	p.setRenderHint( QPainter::TextAntialiasing, true );

	const bool hovered = underMouse();
	const QRectF bounds = QRectF( rect() ).adjusted( 0.5, 0.5, -0.5, -0.5 );

	// Recessed Neo-Machina field with crisp border and active cyan accent
	if ( m_pressed )
	{
		p.setPen( QPen( theme::withAlpha( theme::neonCyan(), 55 ), 2.2 ) );
		p.setBrush( Qt::NoBrush );
		p.drawRoundedRect( bounds, 3.0, 3.0 );
	}
	p.setBrush( hovered ? theme::chassisBg() : theme::recessedBg() );
	p.setPen( QPen( m_pressed ? theme::neonCyan()
		: ( hovered ? theme::hairlineBright() : theme::hairline() ), 1.0 ) );
	p.drawRoundedRect( bounds, 3.0, 3.0 );

	// Divider separating text region from dropdown chevron zone
	const qreal sepX = width() - CB_ARROW_BTN_WIDTH - 0.5;
	p.setPen( QPen( theme::hairline(), 1.0 ) );
	p.drawLine( QLineF( sepX, 3.0, sepX, height() - 3.0 ) );

	// Centered vector downward chevron
	const qreal ax = width() - CB_ARROW_BTN_WIDTH * 0.5;
	const qreal ay = height() * 0.5;
	const QPointF chevron[3] = {
		QPointF( ax - 3.2, ay - 1.5 ),
		QPointF( ax, ay + 2.0 ),
		QPointF( ax + 3.2, ay - 1.5 )
	};
	const QColor arrowColor = m_pressed ? theme::neonCyan()
		: ( hovered ? theme::textPrimary() : theme::textSecondary() );
	p.setPen( QPen( arrowColor, 1.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin ) );
	p.drawPolyline( chevron, 3 );

	if ( model() && model()->size() > 0 )
	{
		p.setFont( font() );
		int tx = 6;
		const int maxRight = width() - CB_ARROW_BTN_WIDTH - 4;
		QPixmap pm = model()->currentData() ? model()->currentData()->pixmap() : QPixmap();
		if ( !pm.isNull() )
		{
			const QSize logSz = embed::logicalSize( pm );
			const int targetH = std::min( 16, std::max( 1, height() - 6 ) );
			if ( logSz.height() > targetH )
			{
				pm = pm.scaledToHeight(
					static_cast<int>( std::lround( targetH * pm.devicePixelRatio() ) ),
					Qt::SmoothTransformation );
			}
			const QSize drawSz = embed::logicalSize( pm );
			p.drawPixmap( tx, ( height() - drawSz.height() ) / 2, pm );
			tx += drawSz.width() + 4;
		}
		const QRect textRect( tx, 0, std::max( 0, maxRight - tx ), height() );
		const QString elided = p.fontMetrics().elidedText(
			model()->currentText(), Qt::ElideRight, textRect.width() );
		p.setPen( theme::textPrimary() );
		p.drawText( textRect, Qt::AlignLeft | Qt::AlignVCenter, elided );
	}
}




void ComboBox::wheelEvent( QWheelEvent* event )
{
	if( model() )
	{
		const int direction = (event->angleDelta().y() < 0 ? 1 : -1) * (event->inverted() ? -1 : 1);
		model()->setValue(model()->value() + direction);
		update();
		event->accept();
	}
}




void ComboBox::setItem( QAction* item )
{
	if( model() )
	{
		model()->setValue(item->data().toInt());
	}
}


} // namespace mxm::gui


