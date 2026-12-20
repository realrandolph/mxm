/*
 * SideBarWidget.h - layout-driven Neo-Machina base widget for sidebar drawers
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

#ifndef MXM_GUI_SIDE_BAR_WIDGET_H
#define MXM_GUI_SIDE_BAR_WIDGET_H

#include <QHBoxLayout>
#include <QPixmap>
#include <QVBoxLayout>
#include <QWidget>

#include "mxm_export.h"

class QLabel;
class QPushButton;

namespace mxm::gui
{

class MXM_EXPORT SideBarWidget : public QWidget
{
	Q_OBJECT
public:
	SideBarWidget(const QString& title, const QPixmap& icon, QWidget* parent);
	~SideBarWidget() override = default;

	inline const QPixmap& icon() const { return m_icon; }
	inline const QString& title() const { return m_title; }

	//! Dedicated header action slot (e.g., Refresh, #31 Add Folder, filter actions).
	void addHeaderActionWidget(QWidget* widget);
	//! Adds a standard compact icon-only header action button.
	QPushButton* addHeaderActionButton(const QPixmap& icon, const QString& toolTip,
		const QString& accessibleName);

signals:
	void closeButtonClicked();

protected:
	void contextMenuEvent(QContextMenuEvent*) override {}

	QWidget* contentParent() { return m_contents; }

	void addContentWidget(QWidget* w) { m_layout->addWidget(w); }
	void addContentLayout(QLayout* l) { m_layout->addLayout(l); }

private:
	QWidget* m_header;
	QHBoxLayout* m_headerActionsLayout;
	QWidget* m_contents;
	QVBoxLayout* m_layout;
	QString m_title;
	QPixmap m_icon;
	QLabel* m_titleLabel;
	QPushButton* m_closeBtn;
};

} // namespace mxm::gui

#endif // MXM_GUI_SIDE_BAR_WIDGET_H
