/*
 * SideBar.h - stable fixed-position Neo-Machina navigation rail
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

#ifndef MXM_GUI_SIDE_BAR_H
#define MXM_GUI_SIDE_BAR_H

#include <QButtonGroup>
#include <QList>
#include <QMap>
#include <QWidget>

#include "mxm_export.h"

class QAbstractButton;
class QToolButton;
class QVBoxLayout;

namespace mxm::gui
{

class SideBarWidget;

class MXM_EXPORT SideBar : public QWidget
{
	Q_OBJECT
public:
	SideBar(Qt::Orientation orientation, QWidget* parent, bool onRight = false);
	~SideBar() override = default;

	void appendTab(SideBarWidget* sbw);

	const QList<QToolButton*>& tabButtons() const { return m_buttons; }
	SideBarWidget* activeWidget() const { return m_activeWidget; }

signals:
	void panelVisibilityChanged(bool visible);

private slots:
	void toggleButton(QAbstractButton* btn);

private:
	void updateRailWidth();

	bool m_onRight;
	QVBoxLayout* m_layout;
	QButtonGroup m_btnGroup;
	QList<QToolButton*> m_buttons;
	QMap<QToolButton*, SideBarWidget*> m_widgets;
	SideBarWidget* m_activeWidget = nullptr;
};

} // namespace mxm::gui

#endif // MXM_GUI_SIDE_BAR_H
