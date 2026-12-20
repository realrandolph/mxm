/*
 * SideBarWidget.cpp - layout-driven Neo-Machina base widget for sidebar drawers
 *
 * Copyright (c) 2004-2009 Tobias Doerffel <tobydox/at/users.sourceforge.net>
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

#include "SideBarWidget.h"

#include <QLabel>
#include <QPushButton>

#include "embed.h"

namespace mxm::gui
{

SideBarWidget::SideBarWidget(const QString& title, const QPixmap& icon, QWidget* parent)
	: QWidget(parent)
	, m_title(title)
	, m_icon(icon)
{
	setAttribute(Qt::WA_StyledBackground, true);

	auto* rootLayout = new QVBoxLayout(this);
	rootLayout->setContentsMargins(0, 0, 0, 0);
	rootLayout->setSpacing(0);

	// Structured header bar with icon, title, extensible action slot (#31), and collapse button
	m_header = new QWidget(this);
	m_header->setObjectName(QStringLiteral("sideBarHeader"));
	m_header->setAttribute(Qt::WA_StyledBackground, true);

	auto* headerLayout = new QHBoxLayout(m_header);
	headerLayout->setContentsMargins(10, 6, 8, 6);
	headerLayout->setSpacing(6);

	auto* iconLabel = new QLabel(m_header);
	iconLabel->setPixmap(m_icon.scaled(16, 16, Qt::KeepAspectRatio, Qt::SmoothTransformation));
	iconLabel->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
	headerLayout->addWidget(iconLabel);

	m_titleLabel = new QLabel(m_title, m_header);
	m_titleLabel->setObjectName(QStringLiteral("sideBarTitle"));
	m_titleLabel->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
	m_titleLabel->setMinimumWidth(0);
	headerLayout->addWidget(m_titleLabel, 1);

	m_headerActionsLayout = new QHBoxLayout();
	m_headerActionsLayout->setContentsMargins(0, 0, 0, 0);
	m_headerActionsLayout->setSpacing(4);
	headerLayout->addLayout(m_headerActionsLayout);

	m_closeBtn = new QPushButton(embed::getIconPixmap("close"), QString(), m_header);
	m_closeBtn->setObjectName(QStringLiteral("sideBarHeaderBtn"));
	m_closeBtn->setIconSize(QSize(14, 14));
	m_closeBtn->setFixedSize(22, 22);
	m_closeBtn->setCursor(Qt::PointingHandCursor);
	m_closeBtn->setToolTip(tr("Close panel"));
	connect(m_closeBtn, &QPushButton::clicked, this, &SideBarWidget::closeButtonClicked);
	headerLayout->addWidget(m_closeBtn);

	rootLayout->addWidget(m_header);

	m_contents = new QWidget(this);
	m_layout = new QVBoxLayout(m_contents);
	m_layout->setSpacing(6);
	m_layout->setContentsMargins(8, 8, 8, 8);
	rootLayout->addWidget(m_contents, 1);
}

void SideBarWidget::addHeaderActionWidget(QWidget* widget)
{
	if (!widget) { return; }
	widget->setParent(m_header);
	m_headerActionsLayout->addWidget(widget);
}

QPushButton* SideBarWidget::addHeaderActionButton(const QPixmap& icon,
	const QString& toolTip, const QString& accessibleName)
{
	auto* button = new QPushButton(icon, QString(), this);
	button->setObjectName(QStringLiteral("sideBarHeaderBtn"));
	button->setIconSize(QSize(14, 14));
	button->setFixedSize(22, 22);
	button->setCursor(Qt::PointingHandCursor);
	button->setToolTip(toolTip);
	button->setAccessibleName(accessibleName);
	addHeaderActionWidget(button);
	return button;
}

} // namespace mxm::gui
