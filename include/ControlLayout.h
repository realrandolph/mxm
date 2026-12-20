/*
 * ControlLayout.h - layout for controls
 *
 * Copyright (c) 2019-2019 Johannes Lorenz <j.git$$$lorenz-ho.me, $$$=@>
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

/****************************************************************************
**
** Copyright (C) 2016 The Qt Company Ltd.
** Contact: https://www.qt.io/licensing/
**
** $QT_BEGIN_LICENSE:BSD$
** Commercial License Usage
** Licensees holding valid commercial Qt licenses may use this file in
** accordance with the commercial license agreement provided with the
** Software or, alternatively, in accordance with the terms contained in
** a written agreement between you and The Qt Company. For licensing terms
** and conditions see https://www.qt.io/terms-conditions. For further
** information use the contact form at https://www.qt.io/contact-us.
**
** BSD License Usage
** Alternatively, you may use this file under the terms of the BSD license
** as follows:
**
** "Redistribution and use in source and binary forms, with or without
** modification, are permitted provided that the following conditions are
** met:
**   * Redistributions of source code must retain the above copyright
**     notice, this list of conditions and the following disclaimer.
**   * Redistributions in binary form must reproduce the above copyright
**     notice, this list of conditions and the following disclaimer in
**     the documentation and/or other materials provided with the
**     distribution.
**   * Neither the name of The Qt Company Ltd nor the names of its
**     contributors may be used to endorse or promote products derived
**     from this software without specific prior written permission.
**
**
** THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
** "AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
** LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
** A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
** OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
** SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
** LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
** DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
** THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
** (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
** OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE."
**
** $QT_END_LICENSE$
**
****************************************************************************/

#ifndef MXM_GUI_CONTROL_LAYOUT_H
#define MXM_GUI_CONTROL_LAYOUT_H

#include <vector>

#include <QHash>
#include <QLayout>
#include <QPointer>
#include <QScrollArea>
#include <QString>
#include <QStringList>
#include <QStyle>

#include "mxm_export.h"

class QLabel;
class QLayoutItem;


namespace mxm::gui
{

/**
	Layout for controls (models).

	Arranges labeled plugin controls in an aligned, responsive multi-column grid
	with optional case-insensitive name filtering and string-keyed lookup.
*/
class MXM_EXPORT ControlLayout : public QLayout
{
	Q_OBJECT

public:
	static constexpr int MinWidth = 320;

	explicit ControlLayout(QWidget *parent,
		int margin = 6, int hSpacing = 4, int vSpacing = 6);
	~ControlLayout() override;

	void addItem(QLayoutItem *item) override;
	//! Adds a control widget assigned to an optional plugin-declared group section
	//! and optional explicit filter string (defaults to widget->objectName()).
	void addControlWidget(QWidget* widget, const QString& group = {},
		const QString& filterText = {});
	//! Deletes cached group section headers (call when replacing all controls).
	void clearGroupHeaders();
	int horizontalSpacing() const;
	int verticalSpacing() const;
	Qt::Orientations expandingDirections() const override;
	bool hasHeightForWidth() const override;
	int heightForWidth(int) const override;
	int count() const override;
	QLayoutItem *itemAt(int index) const override;
	QLayoutItem *itemByString(const QString& key) const;
	QSize minimumSize() const override;
	void setGeometry(const QRect &rect) override;
	QSize sizeHint() const override;
	QLayoutItem *takeAt(int index) override;

	void setFilterText(const QString& text);
	const QString& filterText() const { return m_filterText; }
	void setGroupFilter(const QString& group);
	const QString& groupFilter() const { return m_groupFilter; }
	QStringList groups() const;

private:
	struct ItemEntry
	{
		QString sortKey;
		QString filterKey;
		QLayoutItem* item = nullptr;
	};

	int doLayout(const QRect &rect, bool testOnly) const;
	int smartSpacing(QStyle::PixelMetric pm) const;
	QLabel* ensureGroupHeader(const QString& key, const QString& title, int depth) const;
	void refreshFilter();

	std::vector<ItemEntry> m_items;
	QHash<QWidget*, QString> m_itemGroups;
	QHash<QWidget*, QString> m_itemFilterKeys;
	QStringList m_groupOrder;
	mutable QHash<QString, QPointer<QLabel>> m_groupHeaders;
	QString m_filterText;
	QString m_groupFilter;
	int m_hSpace;
	int m_vSpace;
};

/**
	Frameless scroll container sized naturally to its control grid while
	bounding default height so large plugin parameter banks scroll cleanly
	instead of stretching their host window off-screen.
*/
class MXM_EXPORT ControlScrollArea : public QScrollArea
{
	Q_OBJECT

public:
	static constexpr int DefaultPreferredWidth = 380;
	static constexpr int DefaultMaxHeight = 280;
	static constexpr int MinViewportHeight = 180;

	explicit ControlScrollArea(QWidget* parent = nullptr);

	QSize sizeHint() const override;
	QSize minimumSizeHint() const override;

private:
	int contentHeightForWidth(int width) const;
};

} // namespace mxm::gui

#endif // MXM_GUI_CONTROL_LAYOUT_H
