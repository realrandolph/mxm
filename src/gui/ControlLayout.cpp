/*
 * ControlLayout.cpp - implementation for ControlLayout.h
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

#include "ControlLayout.h"

#include <algorithm>
#include <utility>
#include <vector>

#include <QFontMetrics>
#include <QLabel>
#include <QLayoutItem>
#include <QRect>
#include <QScrollBar>
#include <QSet>
#include <QString>
#include <QWidget>

#include "UiTheme.h"

namespace mxm::gui
{

ControlLayout::ControlLayout(QWidget *parent, int margin, int hSpacing, int vSpacing)
	: QLayout(parent), m_hSpace(hSpacing), m_vSpace(vSpacing)
{
	setContentsMargins(margin, margin, margin, margin);
}

ControlLayout::~ControlLayout()
{
	while (auto item = takeAt(0)) { delete item; }
	for (auto& hdr : m_groupHeaders)
	{
		if (hdr) { delete hdr; }
	}
	m_groupHeaders.clear();
}

void ControlLayout::setFilterText(const QString& text)
{
	if (m_filterText == text) { return; }
	m_filterText = text;
	invalidate();
	update();
	if (auto* pw = parentWidget())
	{
		pw->updateGeometry();
	}
}

void ControlLayout::setGroupFilter(const QString& group)
{
	if (m_groupFilter == group) { return; }
	m_groupFilter = group;
	invalidate();
	update();
	if (auto* pw = parentWidget())
	{
		pw->updateGeometry();
	}
}

QStringList ControlLayout::groups() const
{
	return m_groupOrder;
}

void ControlLayout::addControlWidget(QWidget* widget, const QString& group)
{
	if (!widget) { return; }
	const QString trimmedGroup = group.trimmed();
	if (!trimmedGroup.isEmpty())
	{
		m_itemGroups.insert(widget, trimmedGroup);
		if (!m_groupOrder.contains(trimmedGroup))
		{
			m_groupOrder.append(trimmedGroup);
		}
	}
	addWidget(widget);
}

void ControlLayout::addItem(QLayoutItem *item)
{
	QWidget* widget = item->widget();
	const QString str = widget ? widget->objectName() : QStringLiteral("unnamed");
	m_itemMap.insert(str, item);
	invalidate();
}

int ControlLayout::horizontalSpacing() const
{
	if (m_hSpace >= 0) { return m_hSpace; }
	return smartSpacing(QStyle::PM_LayoutHorizontalSpacing);
}

int ControlLayout::verticalSpacing() const
{
	if (m_vSpace >= 0) { return m_vSpace; }
	return smartSpacing(QStyle::PM_LayoutVerticalSpacing);
}

int ControlLayout::count() const
{
	return m_itemMap.size();
}

ControlLayout::ControlLayoutMap::const_iterator
ControlLayout::pairAt(int index) const
{
	if (index < 0 || index >= m_itemMap.size()) { return m_itemMap.cend(); }

	auto itr = m_itemMap.cbegin();
	std::advance(itr, index);
	return itr;
}

QLayoutItem *ControlLayout::itemAt(int index) const
{
	auto itr = pairAt(index);
	return (itr == m_itemMap.end()) ? nullptr : itr.value();
}

QLayoutItem *ControlLayout::itemByString(const QString &key) const
{
	auto itr = m_itemMap.find(key);
	return (itr == m_itemMap.end()) ? nullptr : *itr;
}

QLayoutItem *ControlLayout::takeAt(int index)
{
	auto itr = pairAt(index);
	if (itr == m_itemMap.end()) { return nullptr; }
	QLayoutItem* item = m_itemMap.take(itr.key());
	if (item && item->widget())
	{
		m_itemGroups.remove(item->widget());
	}
	if (m_itemMap.isEmpty())
	{
		m_groupOrder.clear();
		for (auto& hdr : m_groupHeaders)
		{
			if (hdr) { hdr->hide(); }
		}
	}
	return item;
}

Qt::Orientations ControlLayout::expandingDirections() const
{
	return Qt::Horizontal;
}

bool ControlLayout::hasHeightForWidth() const
{
	return true;
}

int ControlLayout::heightForWidth(int width) const
{
	return doLayout(QRect(0, 0, std::max(width, MinWidth), 0), true);
}

void ControlLayout::setGeometry(const QRect &rect)
{
	QLayout::setGeometry(rect);
	doLayout(rect, false);
}

QSize ControlLayout::sizeHint() const
{
	const int preferredW = std::max(MinWidth, ControlScrollArea::DefaultPreferredWidth);
	return QSize(preferredW, heightForWidth(preferredW));
}

QSize ControlLayout::minimumSize() const
{
	QSize size;
	for (const QLayoutItem *item : std::as_const(m_itemMap))
	{
		size = size.expandedTo(item->minimumSize());
	}
	const QMargins margins = contentsMargins();
	size += QSize(margins.left() + margins.right(), margins.top() + margins.bottom());
	size.setWidth(std::max(size.width(), MinWidth));
	return size;
}

QLabel* ControlLayout::ensureGroupHeader(const QString& key, const QString& title, int depth) const
{
	QPointer<QLabel>& slot = m_groupHeaders[key];
	QWidget* pw = parentWidget();
	if (!pw) { return nullptr; }
	const bool created = !slot;
	if (!slot)
	{
		auto* label = new QLabel(pw);
		label->setObjectName(QStringLiteral("controlGroupHeader:%1").arg(key));
		slot = label;
	}
	QLabel* label = slot.data();
	if (label->text() != title)
	{
		label->setText(title);
	}
	if (created || !label->property("groupDepth").isValid()
		|| label->property("groupDepth").toInt() != depth)
	{
		label->setProperty("groupDepth", depth);
		label->setAlignment(Qt::AlignLeft | Qt::AlignVCenter);
		if (depth == 0)
		{
			label->setFont(theme::microLegendFont(pw->font(), 9, true));
			label->setStyleSheet(QStringLiteral(
				"color: %1; background: transparent; "
				"border: none; border-bottom: 1px solid %2; "
				"padding: 2px 2px 2px 2px;")
				.arg(theme::neonCyan().name(), theme::hairline().name()));
		}
		else
		{
			label->setFont(theme::microLegendFont(pw->font(), 9, false));
			label->setStyleSheet(QStringLiteral(
				"color: %1; background: transparent; "
				"border: none; padding: 1px 2px 1px 2px;").arg(theme::textSecondary().name()));
		}
	}
	return label;
}

int ControlLayout::doLayout(const QRect &rect, bool testOnly) const
{
	int left = 0;
	int top = 0;
	int right = 0;
	int bottom = 0;
	getContentsMargins(&left, &top, &right, &bottom);
	const QRect effectiveRect = rect.adjusted(+left, +top, -right, -bottom);
	const int availW = std::max(1, effectiveRect.width());

	const int spaceX = std::max(0, horizontalSpacing());
	const int spaceY = std::max(0, verticalSpacing());

	// Uniform column grid sized for ~4 controls at standard instrument-window width,
	// adapting smoothly from 2 columns (compact) up to 6 columns (wide).
	constexpr int TargetCellWidth = 84;
	const int cols = std::clamp((availW + spaceX) / (TargetCellWidth + spaceX), 2, 6);
	const int cellW = std::max(64, (availW - (cols - 1) * spaceX) / cols);

	struct RowEntry
	{
		QLayoutItem* item = nullptr;
		int colStart = 0;
		int colSpan = 1;
		QSize hint;
	};

	const QString needle = m_filterText.trimmed();
	const QString groupFilter = m_groupFilter.trimmed();
	std::vector<RowEntry> currentRow;
	int y = effectiveRect.y();
	int col = 0;
	int rowHeight = 0;
	bool rowIsTall = false;

	auto flushRow = [&]()
	{
		if (currentRow.empty()) { return; }
		if (!testOnly)
		{
			for (const auto& entry : currentRow)
			{
				const int spanW = entry.colSpan * cellW + (entry.colSpan - 1) * spaceX;
				const int cellX = effectiveRect.x() + entry.colStart * (cellW + spaceX);
				const int drawW = std::min(entry.hint.width(), spanW);
				const int drawH = entry.hint.height();
				const int itemX = cellX + std::max(0, (spanW - drawW) / 2);
				// Bottom-align controls in each row so knob/LCD/checkbox labels share a crisp baseline.
				const int itemY = y + std::max(0, rowHeight - drawH);
				entry.item->setGeometry(QRect(itemX, itemY, drawW, drawH));
			}
		}
		y += rowHeight + spaceY;
		currentRow.clear();
		col = 0;
		rowHeight = 0;
		rowIsTall = false;
	};

	auto layoutItems = [&](const std::vector<QLayoutItem*>& items)
	{
		constexpr int TallControlThreshold = 80;
		for (QLayoutItem* item : items)
		{
			const QSize hint = item->sizeHint();
			const bool isTall = hint.height() >= TallControlThreshold;
			if (!currentRow.empty() && isTall != rowIsTall)
			{
				flushRow();
			}
			int span = 1;
			if (hint.width() > cellW && cols > 1)
			{
				span = std::min(cols, (hint.width() + cellW + spaceX - 1) / (cellW + spaceX));
			}

			if (col + span > cols && !currentRow.empty())
			{
				flushRow();
			}

			currentRow.push_back(RowEntry{item, col, span, hint});
			col += span;
			rowHeight = std::max(rowHeight, hint.height());
			rowIsTall = isTall;
			if (col >= cols)
			{
				flushRow();
			}
		}
		if (!currentRow.empty())
		{
			flushRow();
		}
	};

	const bool hasGroups = !m_groupOrder.isEmpty();
	if (!hasGroups)
	{
		if (!testOnly)
		{
			for (auto& hdr : m_groupHeaders)
			{
				if (hdr) { hdr->hide(); }
			}
		}

		std::vector<QLayoutItem*> visibleItems;
		visibleItems.reserve(static_cast<std::size_t>(m_itemMap.size()));
		for (auto itr = m_itemMap.cbegin(); itr != m_itemMap.cend(); ++itr)
		{
			QLayoutItem* item = itr.value();
			QWidget* wid = item ? item->widget() : nullptr;
			if (!wid) { continue; }

			const bool matches = needle.isEmpty() || itr.key().contains(needle, Qt::CaseInsensitive);
			if (!matches)
			{
				if (!testOnly) { wid->hide(); }
				continue;
			}
			if (!testOnly) { wid->show(); }
			visibleItems.push_back(item);
		}
		layoutItems(visibleItems);
	}
	else
	{
		QHash<QString, std::vector<QLayoutItem*>> buckets;
		for (auto itr = m_itemMap.cbegin(); itr != m_itemMap.cend(); ++itr)
		{
			QLayoutItem* item = itr.value();
			QWidget* wid = item ? item->widget() : nullptr;
			if (!wid) { continue; }

			const QString itemGroup = m_itemGroups.value(wid);
			const bool groupMatches = groupFilter.isEmpty()
				|| (groupFilter == QLatin1String("__general__")
					? itemGroup.isEmpty()
					: (itemGroup == groupFilter
						|| itemGroup.startsWith(groupFilter + QStringLiteral(" / "))));
			const bool textMatches = needle.isEmpty()
				|| itr.key().contains(needle, Qt::CaseInsensitive)
				|| itemGroup.contains(needle, Qt::CaseInsensitive);

			if (!groupMatches || !textMatches)
			{
				if (!testOnly) { wid->hide(); }
				continue;
			}
			if (!testOnly) { wid->show(); }
			buckets[itemGroup].push_back(item);
		}

		QStringList orderedKeys = m_groupOrder;
		if (buckets.contains(QString()) && !buckets[QString()].empty())
		{
			orderedKeys.prepend(QString());
		}

		const auto headerHeightFor = [&](int depth)
		{
			const QFont headerFont = parentWidget()
				? theme::microLegendFont(parentWidget()->font(), 9, depth == 0)
				: QFont();
			return std::max(depth == 0 ? 18 : 16, QFontMetrics(headerFont).height() + (depth == 0 ? 6 : 4));
		};

		QSet<QString> shownHeaderKeys;
		bool renderedAny = false;
		for (const QString& key : orderedKeys)
		{
			const auto it = buckets.constFind(key);
			if (it == buckets.cend() || it.value().empty()) { continue; }

			QStringList segments;
			if (key.isEmpty())
			{
				segments.append(QString());
			}
			else
			{
				for (QString segment : key.split(QStringLiteral(" / "), Qt::SkipEmptyParts))
				{
					segment = segment.trimmed();
					if (!segment.isEmpty())
					{
						segments.append(segment);
					}
				}
				if (segments.isEmpty())
				{
					segments.append(QString());
				}
			}

			for (int depth = 0; depth < segments.size(); ++depth)
			{
				QString headerPath;
				if (segments[depth].isEmpty())
				{
					headerPath = QString();
				}
				else
				{
					headerPath = segments.mid(0, depth + 1).join(QStringLiteral(" / "));
				}
				if (shownHeaderKeys.contains(headerPath))
				{
					continue;
				}
				shownHeaderKeys.insert(headerPath);
				const QString displayTitle = segments[depth].isEmpty()
					? tr("General")
					: segments[depth];
				const int headerH = headerHeightFor(depth);
				if (renderedAny)
				{
					y += depth == 0 ? 8 : 2;
				}
				const int indent = depth * 8;
				if (!testOnly)
				{
					if (QLabel* hdr = ensureGroupHeader(headerPath, displayTitle, depth))
					{
						hdr->setGeometry(QRect(effectiveRect.x() + indent, y,
							std::max(1, availW - indent), headerH));
						hdr->show();
					}
				}
				y += headerH + 4;
				renderedAny = true;
			}
			layoutItems(it.value());
		}

		if (!testOnly)
		{
			for (auto it = m_groupHeaders.begin(); it != m_groupHeaders.end(); ++it)
			{
				if (it.value() && !shownHeaderKeys.contains(it.key()))
				{
					it.value()->hide();
				}
			}
		}
	}

	const int totalHeight = (y > effectiveRect.y()) ? (y - spaceY - rect.y() + bottom) : (top + bottom);
	return std::max(totalHeight, top + bottom);
}

int ControlLayout::smartSpacing(QStyle::PixelMetric pm) const
{
	QObject *parent = this->parent();
	if (!parent) { return -1; }
	if (parent->isWidgetType())
	{
		auto pw = static_cast<QWidget*>(parent);
		return pw->style()->pixelMetric(pm, nullptr, pw);
	}
	return static_cast<QLayout *>(parent)->spacing();
}

ControlScrollArea::ControlScrollArea(QWidget* parent) :
	QScrollArea(parent)
{
	setWidgetResizable(true);
	setFrameShape(QFrame::NoFrame);
	setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
	setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
	setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
	viewport()->setAutoFillBackground(false);
}

int ControlScrollArea::contentHeightForWidth(int width) const
{
	QWidget* content = widget();
	if (!content) { return 0; }
	const int effectiveW = std::max(width, ControlLayout::MinWidth);
	if (content->hasHeightForWidth())
	{
		return content->heightForWidth(effectiveW);
	}
	return content->sizeHint().height();
}

QSize ControlScrollArea::sizeHint() const
{
	const int probeW = (isVisible() && viewport()->width() >= ControlLayout::MinWidth)
		? viewport()->width()
		: DefaultPreferredWidth;
	const int contentH = contentHeightForWidth(probeW) + frameWidth() * 2 + 2;
	return QSize(DefaultPreferredWidth, std::min(contentH, DefaultMaxHeight));
}

QSize ControlScrollArea::minimumSizeHint() const
{
	const int contentH = contentHeightForWidth(DefaultPreferredWidth) + frameWidth() * 2 + 2;
	return QSize(ControlLayout::MinWidth, std::min(contentH, MinViewportHeight));
}

} // namespace mxm::gui
