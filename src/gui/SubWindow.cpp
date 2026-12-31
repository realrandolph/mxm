/*
 * SubWindow.cpp - Implementation of QMdiSubWindow that correctly tracks
 *   the geometry that windows should be restored to.
 *   Workaround for https://bugreports.qt.io/browse/QTBUG-256
 *   This implementation adds a custom themed title bar to
 *   the subwindow.
 *
 * Copyright (c) 2015 Colin Wallace <wallace.colin.a@gmail.com>
 * Copyright (c) 2016 Steffen Baranowsky <baramgb@freenet.de>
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

#include "SubWindow.h"

#include <algorithm>

#include <QEvent>
#include <QGuiApplication>
#include <QLabel>
#include <QLayout>
#include <QMdiArea>
#include <QMetaMethod>
#include <QMouseEvent>
#include <QMoveEvent>
#include <QPainter>
#include <QPushButton>
#include <QStyleOption>
#include <QStyleOptionTitleBar>
#include <QWindow>

#include "ConfigManager.h"
#include "UiTheme.h"
#include "WorkspaceLayout.h"
#include "embed.h"

namespace mxm::gui
{


SubWindow::SubWindow(QWidget* parent, Qt::WindowFlags windowFlags)
	: QMdiSubWindow{parent, windowFlags}
	, m_buttonSize{20, 20}
	, m_hasFocus{false}
	, m_isDetachable{true}
{
	m_trackedNormalGeom = normalGeometry();

	m_activeColor = theme::elevatedBg();
	m_textShadowColor = Qt::transparent;
	m_borderColor = theme::hairline();

	auto createButton = [this](std::string_view iconName, const QString& tooltip) -> QPushButton* {
		auto button = new QPushButton{embed::getIconPixmap(iconName), QString{}, this};
		button->setIconSize(QSize(12, 12));
		button->resize(m_buttonSize);
		button->setFocusPolicy(Qt::NoFocus);
		button->setCursor(Qt::PointingHandCursor);
		button->setAttribute(Qt::WA_NoMousePropagation);
		button->setToolTip(tooltip);
		button->setAccessibleName(tooltip);
		return button;
	};
	m_closeBtn = createButton("close", tr("Close"));
	connect(m_closeBtn, &QPushButton::clicked, this, &QWidget::close);

	m_maximizeBtn = createButton("maximize", tr("Maximize"));
	connect(m_maximizeBtn, &QPushButton::clicked, this, &QWidget::showMaximized);

	m_restoreBtn = createButton("restore", tr("Restore"));
	connect(m_restoreBtn, &QPushButton::clicked, this, &QWidget::showNormal);

	m_detachBtn = createButton("detach", tr("Detach"));
	connect(m_detachBtn, &QPushButton::clicked, this, &SubWindow::detach);

	m_windowTitle = new QLabel(this);
	m_windowTitle->setFocusPolicy(Qt::NoFocus);
	m_windowTitle->setAttribute(Qt::WA_TransparentForMouseEvents, true);

	layout()->setSizeConstraint(QLayout::SetMinAndMaxSize);

	setWindowFlags((this->windowFlags() & ~Qt::WindowMinimizeButtonHint) | Qt::CustomizeWindowHint);

	connect(mdiArea(), &QMdiArea::subWindowActivated, this, &SubWindow::focusChanged);
}

void SubWindow::paintEvent(QPaintEvent*)
{
	if (isMaximized()) { return; }

	QPainter p(this);
	p.setRenderHint(QPainter::Antialiasing, true);

	const int titleH = titleBarHeight();
	const QRect titleRect(0, 0, width(), titleH);
	const bool isActive = (windowState() & Qt::WindowActive) != 0;
	const QColor focusColor = theme::semanticColor(theme::SemanticState::Focus);

	// Matte obsidian titlebar header
	p.fillRect(titleRect, isActive ? activeColor() : QBrush(theme::chassisBg()));

	if (isActive)
	{
		// Crisp 2px Neo-Machina focus rule along top edge
		p.fillRect(QRectF(0, 0, width(), 2.0), focusColor);
	}

	// Bottom separator below titlebar
	p.setPen(isActive ? theme::withAlpha(focusColor, 110) : theme::hairline());
	p.drawLine(0, titleH - 1, width() - 1, titleH - 1);

	// Outer crisp hairline frame with focus edge when active
	p.setPen(isActive ? theme::withAlpha(focusColor, 175) : borderColor());
	p.drawLine(0, height() - 1, width() - 1, height() - 1);
	p.drawLine(0, isActive ? 2 : 0, 0, height() - 1);
	p.drawLine(width() - 1, isActive ? 2 : 0, width() - 1, height() - 1);
	if (!isActive)
	{
		p.drawLine(0, 0, width() - 1, 0);
	}

	// Upright HiDPI window icon centered vertically
	if (widget())
	{
		constexpr int iconDim = 16;
		const int iconY = (titleH - iconDim) / 2;
		const QPixmap winIcon = widget()->windowIcon().pixmap(QSize(iconDim, iconDim));
		p.drawPixmap(6, iconY, iconDim, iconDim, winIcon);
	}
}




void SubWindow::changeEvent( QEvent *event )
{
	QMdiSubWindow::changeEvent( event );

	if (event->type() == QEvent::WindowTitleChange
		|| event->type() == QEvent::StyleChange
#if QT_VERSION >= QT_VERSION_CHECK(6, 6, 0)
		|| event->type() == QEvent::DevicePixelRatioChange
#endif
		|| event->type() == QEvent::FontChange)
	{
		adjustTitleBar();
		if (event->type() != QEvent::WindowTitleChange)
		{
			update();
		}
	}
}




void SubWindow::setVisible(bool visible)
{
	if (isDetached() || visible)
	{
		// When detached, top-level window is the child widget itself. (This is janky and is best changed at some point.)
		// For that reason we forward show/hide to the child widget, and don't touch the hidden attached window frame.
		widget()->setVisible(visible);
	}
	if (!isDetached())
	{
		// When attached, visibility of the actual window is controlled by SubWindow.
		// Nevertheless, the subwindow contents still need to be visible, which is addressed above.
		QMdiSubWindow::setVisible(visible);
	}
}




void SubWindow::showEvent(QShowEvent* e)
{
	QMdiSubWindow::showEvent(e);
	if (ConfigManager::inst()->value("ui", "detachbehavior", "show") == "detached") { detach(); }
	if (isDetached() && widget())
	{
		widget()->setWindowState((widget()->windowState() & ~Qt::WindowMinimized) | Qt::WindowActive);
	}
}

void SubWindow::mousePressEvent(QMouseEvent* event)
{
	m_resizeSnapLeft = false;
	m_resizeSnapRight = false;
	m_resizeSnapTop = false;
	m_resizeSnapBottom = false;
	m_resizeSnapSiblings.clear();
	m_resizeSnapViewportSize = QSize();

	if (event->button() == Qt::LeftButton && !isDetached() && isNormalWindowState())
	{
		const int margin = std::max(8, frameWidth() + 4);
		const QPoint p = event->pos();
		m_resizeSnapLeft = (p.x() <= margin);
		m_resizeSnapRight = (p.x() >= width() - margin);
		m_resizeSnapTop = (p.y() <= margin);
		m_resizeSnapBottom = (p.y() >= height() - margin);

		const bool anyEdge = m_resizeSnapLeft || m_resizeSnapRight || m_resizeSnapTop || m_resizeSnapBottom;
		if (anyEdge && mdiArea() && mdiArea()->viewport())
		{
			m_resizeSnapViewportSize = mdiArea()->viewport()->size();
			for (QMdiSubWindow* other : mdiArea()->subWindowList())
			{
				if (other == this || !other->isVisible()) { continue; }
				if (auto* sub = qobject_cast<SubWindow*>(other); sub && sub->isDetached()) { continue; }
				m_resizeSnapSiblings.append(other->geometry());
			}
		}
	}

	QMdiSubWindow::mousePressEvent(event);
}

void SubWindow::mouseMoveEvent(QMouseEvent* event)
{
	QMdiSubWindow::mouseMoveEvent(event);

	const bool anyEdge = m_resizeSnapLeft || m_resizeSnapRight || m_resizeSnapTop || m_resizeSnapBottom;
	if (!m_applyingSnap && anyEdge && !isDetached() && !isMaximized()
		&& !(event->modifiers() & Qt::AltModifier)
		&& m_resizeSnapViewportSize.isValid())
	{
		WorkspaceTiler::ResizeSnapOptions opts;
		opts.snapThresholdPx = 12;
		opts.snapLeft = m_resizeSnapLeft;
		opts.snapRight = m_resizeSnapRight;
		opts.snapTop = m_resizeSnapTop;
		opts.snapBottom = m_resizeSnapBottom;

		const QRect proposed = geometry();
		const QRect snapped = WorkspaceTiler::snapResizeRect(
			proposed,
			m_resizeSnapViewportSize,
			m_resizeSnapSiblings,
			minimumSize(),
			maximumSize(),
			opts);

		if (snapped != proposed)
		{
			m_applyingSnap = true;
			setGeometry(snapped);
			m_applyingSnap = false;
		}
	}
}

void SubWindow::mouseReleaseEvent(QMouseEvent* event)
{
	m_resizeSnapLeft = false;
	m_resizeSnapRight = false;
	m_resizeSnapTop = false;
	m_resizeSnapBottom = false;
	m_resizeSnapSiblings.clear();
	m_resizeSnapViewportSize = QSize();
	QMdiSubWindow::mouseReleaseEvent(event);
}




void SubWindow::setDetached(bool on)
{
	if (on) { detach(); }
	else { attach(); }
}




void SubWindow::elideText( QLabel *label, QString text )
{
	QFontMetrics metrix( label->font() );
	int width = label->width() - 2;
	QString clippedText = metrix.elidedText( text, Qt::ElideRight, width );
	label->setText( clippedText );
}




void SubWindow::detach()
{
	if (!isDetachable() || isDetached()) { return; }

	const auto pos = mapToGlobal(widget()->pos());
	const bool shown = isVisible();

	auto flags = windowFlags();
	flags |= Qt::Window;
	flags &= ~Qt::SubWindow;
	flags |= Qt::WindowMinimizeButtonHint;

	hide();
	widget()->setWindowFlags(flags);

	if (shown) { widget()->show(); }

	widget()->move(pos);
}

void SubWindow::attach()
{
	if (!isDetached()) { return; }

	const bool shown = widget()->isVisible();

	auto frame = widget()->geometry();
	frame.moveTo(mdiArea()->mapFromGlobal(frame.topLeft()));
	frame += decorationMargins();

	// Make sure the window fully fits on screen
	frame.setSize({
		std::min(frame.width(), mdiArea()->width()),
		std::min(frame.height(), mdiArea()->height())
	});

	frame.moveTo(
		std::clamp(frame.left(), 0, mdiArea()->rect().width() - frame.width()),
		std::clamp(frame.top(), 0, mdiArea()->rect().height() - frame.height())
	);

	auto flags = windowFlags();
	flags &= ~Qt::Window;
	flags |= Qt::SubWindow;
	flags &= ~Qt::WindowMinimizeButtonHint;
	widget()->setWindowFlags(flags);

	if (shown)
	{
		widget()->show();
		show();
	}

	if (QGuiApplication::platformName() == "wayland")
	{
		// Workaround for wayland reporting position as 0-0
		// See https://doc.qt.io/qt-6.9/application-windows.html#wayland-peculiarities
		resize(frame.size());
	}
	else
	{
		setGeometry(frame);
	}
}



int SubWindow::titleBarHeight() const
{
	QStyleOptionTitleBar so;
	so.titleBarState = Qt::WindowActive; // kThemeStateActiv
	so.titleBarFlags = Qt::Window;
	return style()->pixelMetric(QStyle::PM_TitleBarHeight, &so, this);
}




int SubWindow::frameWidth() const
{
	QStyleOptionFrame so;
	return style()->pixelMetric(QStyle::PM_MdiSubWindowFrameWidth, &so, this);
}




QMargins SubWindow::decorationMargins() const
{
	return {
		frameWidth(),     // left
		titleBarHeight(), // top
		frameWidth(),     // right
		frameWidth()      // bottom
	};
}




void SubWindow::updateTitleBar()
{
	adjustTitleBar();
}

void SubWindow::setProgrammaticGeometry(const QRect& rect)
{
	setGeometry(rect);
	m_trackedNormalGeom = geometry();
}

void SubWindow::setProgrammaticWindowState(Qt::WindowStates state)
{
	setWindowState(state);
}

bool SubWindow::isNormalWindowState() const
{
	return !isMaximized() && !isMinimized() && !isFullScreen();
}

void SubWindow::moveEvent(QMoveEvent* event)
{
	QMdiSubWindow::moveEvent(event);
	if (isNormalWindowState())
	{
		m_trackedNormalGeom.moveTopLeft(event->pos());
	}
}




void SubWindow::adjustTitleBar()
{
	// Don't show the title or any button if the sub window is maximized. Otherwise they
	// might show up behind the actual maximized content of the child widget.
	if (isMaximized())
	{
		for (QPushButton* button : {m_closeBtn, m_maximizeBtn, m_restoreBtn, m_detachBtn}) { button->hide(); }
		m_windowTitle->hide();
		return;
	}

	// The sub window is not maximized, i.e. the title must be shown
	// as well as some buttons.
	for (QPushButton* button : {m_maximizeBtn, m_restoreBtn, m_detachBtn}) { button->hide(); }
	m_windowTitle->show();
	m_closeBtn->show();

	const int titleH = titleBarHeight();
	const int rightSpace = 4;
	const int buttonGap = 2;
	const int menuButtonSpace = 28;
	const int buttonY = std::max(2, (titleH - m_buttonSize.height()) / 2);

	auto buttonPos = QPoint{width() - rightSpace - m_buttonSize.width(), buttonY};
	const auto buttonStep = QPoint{m_buttonSize.width() + buttonGap, 0};

	// the buttonBarWidth depends on the number of buttons.
	// we need it to calculate the width of window title label
	int buttonBarWidth = rightSpace + m_buttonSize.width();

	// set the buttons on their positions.
	// the close button is always needed and on the rightButtonPos
	m_closeBtn->move(buttonPos);
	buttonPos -= buttonStep;

	// here we ask: is the Subwindow maximizable and
	// then we set the buttons and show them if needed
	if( windowFlags() & Qt::WindowMaximizeButtonHint )
	{
		buttonBarWidth = buttonBarWidth + m_buttonSize.width() + buttonGap;
		m_maximizeBtn->move(buttonPos);
		m_restoreBtn->move(buttonPos);
		if (!isMaximized())
		{
			m_maximizeBtn->show();
			buttonPos -= buttonStep;
		}
	}

	// we're keeping the restore button around if we open projects
	// from older versions that have saved minimized windows
	if (isMinimized())
	{
		m_restoreBtn->show();
		buttonPos -= buttonStep;
	}

	if (isDetachable())
	{
		m_detachBtn->move(buttonPos);
		m_detachBtn->show();
		buttonBarWidth = buttonBarWidth + m_buttonSize.width() + buttonGap;
	}

	if (widget())
	{
		const int availTitleW = std::max(24, width() - menuButtonSpace - buttonBarWidth - 8);
		m_windowTitle->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
		m_windowTitle->setFixedSize(isMinimized() ? 120 : availTitleW, titleH - 2);
		m_windowTitle->move(menuButtonSpace, 1);

		elideText(m_windowTitle, widget()->windowTitle());
		m_windowTitle->setTextInteractionFlags(Qt::NoTextInteraction);
	}
}



void SubWindow::focusChanged( QMdiSubWindow *subWindow )
{
	if( m_hasFocus && subWindow != this )
	{
		m_hasFocus = false;
		emit focusLost();
	}
	else if( subWindow == this )
	{
		m_hasFocus = true;
	}
}




void SubWindow::resizeEvent( QResizeEvent * event )
{
	// When the parent QMdiArea gets resized, maximized subwindows also gets resized, if any.
	// In that case, we should call QMdiSubWindow::resizeEvent first
	// to ensure we get the correct window state.
	QMdiSubWindow::resizeEvent( event );
	adjustTitleBar();

	// if the window was resized and ISN'T minimized/maximized/fullscreen,
	// then save the current size
	if (isNormalWindowState())
	{
		m_trackedNormalGeom.setSize(event->size());
	}
}




bool SubWindow::eventFilter(QObject* obj, QEvent* event)
{
	if (obj != static_cast<QObject*>(widget()))
	{
		return QMdiSubWindow::eventFilter(obj, event);
	}

	switch (event->type())
	{
		case QEvent::Close:
			if (isDetached())
			{
				const QString detachBehavior = ConfigManager::inst()->value("ui", "detachbehavior", "show");
				if (detachBehavior == "show")
				{
					attach();
					event->ignore();
					return true;
				}
				if (detachBehavior == "hide")
				{
					attach();
					hide();
					event->ignore();
				}
				else if (detachBehavior == "detached")
				{
					event->accept();
				}
			}
			else
			{
				hide();
			}
			return QMdiSubWindow::eventFilter(obj, event);
			
		case QEvent::Hide:
			layout()->setSizeConstraint(QLayout::SetNoConstraint);
			return QMdiSubWindow::eventFilter(obj, event);

		case QEvent::Show:
			layout()->setSizeConstraint(QLayout::SetMinAndMaxSize);
			return QMdiSubWindow::eventFilter(obj, event);

		default:
			return QMdiSubWindow::eventFilter(obj, event);
	}
}


} // namespace mxm::gui
