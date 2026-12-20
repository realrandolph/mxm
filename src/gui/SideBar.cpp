/*
 * SideBar.cpp - stable fixed-position Neo-Machina navigation rail
 *
 * Copyright (c) 2004-2014 Tobias Doerffel <tobydox/at/users.sourceforge.net>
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

#include <algorithm>

#include <QFontMetrics>
#include <QLabel>
#include <QPainter>
#include <QStyleOption>
#include <QToolButton>
#include <QVBoxLayout>

#include "SideBar.h"
#include "SideBarWidget.h"
#include "UiTheme.h"
#include "embed.h"

namespace mxm::gui
{

namespace
{

class NavRailButton : public QToolButton
{
public:
	NavRailButton(const QString& label, const QPixmap& icon, bool accentOnRight, QWidget* parent)
		: QToolButton(parent)
		, m_accentOnRight(accentOnRight)
	{
		setText(label);
		setIcon(QIcon(icon));
		setIconSize(QSize(18, 18));
		QFont f = font();
		f.setPixelSize(13);
		setFont(f);
		setCheckable(true);
		setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
		setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
		setCursor(Qt::PointingHandCursor);
		setToolTip(label);
		setAccessibleName(label);
	}

	QSize sizeHint() const override
	{
		const QFontMetrics fm(font());
		const int h = std::max(36, fm.height() + 14);
		const int w = 14 + iconSize().width() + 9 + fm.horizontalAdvance(text()) + 16;
		return QSize(w, h);
	}

	QSize minimumSizeHint() const override
	{
		return sizeHint();
	}

protected:
	void paintEvent(QPaintEvent*) override
	{
		QPainter p(this);
		p.setRenderHint(QPainter::Antialiasing, true);
		p.setRenderHint(QPainter::TextAntialiasing, true);

		const bool checked = isChecked();
		const bool hovered = underMouse();
		const QRectF r = QRectF(rect()).adjusted(4.0, 2.0, -4.0, -2.0);

		if (checked)
		{
			// Luminous cyan ambient wash spilling from the active rail bar
			QLinearGradient activeBg(
				m_accentOnRight ? r.topRight() : r.topLeft(),
				m_accentOnRight ? r.topLeft() : r.topRight());
			activeBg.setColorAt(0.0, theme::withAlpha(theme::neonCyan(), 64));
			activeBg.setColorAt(0.4, theme::withAlpha(theme::neonCyan(), 20));
			activeBg.setColorAt(1.0, theme::elevatedBg());
			theme::fillRoundedRect(p, r, 4.0, activeBg);

			QPainterPath framePath;
			framePath.addRoundedRect(r, 4.0, 4.0);
			theme::drawNeonPath(p, framePath, theme::neonCyan(), 1.0, 0.85);

			// Glowing vertical neon indicator strip anchored to outer rail edge
			const qreal edgeX = m_accentOnRight ? (rect().right() - 2.0) : 2.0;
			theme::drawNeonLine(p,
				QLineF(edgeX, r.top() + 4.0, edgeX, r.bottom() - 4.0),
				theme::neonCyan(), 2.6, 1.35);
		}
		else if (hovered)
		{
			theme::drawRoundedRect(p, r, 4.0, theme::surfaceBg(),
				QPen(theme::hairlineBright(), 1.0));
		}

		if (hasFocus())
		{
			theme::drawRoundedRect(p, r.adjusted(-1.0, -1.0, 1.0, 1.0), 5.0, Qt::NoBrush,
				QPen(theme::semanticColor(theme::SemanticState::Focus), 1.0));
		}

		// Draw upright icon
		const QSize isz = iconSize();
		const int iconX = static_cast<int>(r.left()) + 9;
		const int iconY = (height() - isz.height()) / 2;
		icon().paint(&p, QRect(iconX, iconY, isz.width(), isz.height()), Qt::AlignCenter,
			checked ? QIcon::Active : QIcon::Normal,
			checked ? QIcon::On : QIcon::Off);

		// Draw persistently visible title
		QFont f = font();
		f.setWeight(checked ? QFont::DemiBold : QFont::Normal);
		p.setFont(f);
		p.setPen(checked ? theme::neonCyan().lighter(120)
			: (hovered ? theme::textPrimary() : theme::textSecondary()));

		const int textLeft = iconX + isz.width() + 8;
		const QRect textRect(textLeft, 0, static_cast<int>(r.right()) - textLeft - 6, height());
		const QString elided = p.fontMetrics().elidedText(text(), Qt::ElideRight, textRect.width());
		p.drawText(textRect, Qt::AlignLeft | Qt::AlignVCenter, elided);
	}

private:
	bool m_accentOnRight;
};

} // namespace

SideBar::SideBar(Qt::Orientation /*orientation*/, QWidget* parent, bool onRight)
	: QWidget(parent)
	, m_onRight(onRight)
	, m_layout(new QVBoxLayout(this))
	, m_btnGroup(this)
{
	setAttribute(Qt::WA_StyledBackground, true);
	setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Expanding);

	m_layout->setContentsMargins(0, 8, 0, 8);
	m_layout->setSpacing(2);

	auto* headerLabel = new QLabel(tr("LIBRARY"), this);
	headerLabel->setFont(theme::microLegendFont(font(), 11, true));
	headerLabel->setStyleSheet(QStringLiteral("color: %1; padding: 2px 12px 6px 12px;")
		.arg(theme::textSecondary().name()));
	m_layout->addWidget(headerLabel);

	m_layout->addStretch(1);

	m_btnGroup.setExclusive(false);
	connect(&m_btnGroup, &QButtonGroup::buttonClicked, this, &SideBar::toggleButton);
}

void SideBar::appendTab(SideBarWidget* widget)
{
	auto* button = new NavRailButton(widget->title(), widget->icon(), m_onRight, this);
	m_buttons.append(button);
	m_widgets[button] = widget;
	m_btnGroup.addButton(button);

	// Insert before the trailing stretch so every destination stays in a fixed vertical slot
	m_layout->insertWidget(m_layout->count() - 1, button);

	widget->hide();
	widget->setMinimumWidth(240);

	connect(widget, &SideBarWidget::closeButtonClicked, this, [button]() {
		if (button->isChecked()) { button->click(); }
	});

	updateRailWidth();
}

void SideBar::updateRailWidth()
{
	int maxW = 158;
	for (QToolButton* btn : m_buttons)
	{
		maxW = std::max(maxW, btn->sizeHint().width() + 8);
	}
	setFixedWidth(std::clamp(maxW, 158, 244));
}

void SideBar::toggleButton(QAbstractButton* button)
{
	const bool wasVisible = m_activeWidget != nullptr;
	SideBarWidget* nextActive = nullptr;
	for (QToolButton* curBtn : m_buttons)
	{
		SideBarWidget* curWidget = m_widgets.value(curBtn, nullptr);
		if (curBtn == button)
		{
			if (curBtn->isChecked()) { nextActive = curWidget; }
		}
		else
		{
			curBtn->setChecked(false);
		}
		if (curWidget && curWidget != nextActive) { curWidget->hide(); }
	}

	m_activeWidget = nextActive;
	if (m_activeWidget) { m_activeWidget->show(); }
	if (wasVisible != (m_activeWidget != nullptr))
	{
		emit panelVisibilityChanged(m_activeWidget != nullptr);
	}
}

} // namespace mxm::gui
