/*
 * ParameterPanelScaffold.h - shared search/filter header and scroll scaffold
 *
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

#ifndef MXM_GUI_PARAMETER_PANEL_SCAFFOLD_H
#define MXM_GUI_PARAMETER_PANEL_SCAFFOLD_H

#include <functional>
#include <utility>

#include <QComboBox>
#include <QHBoxLayout>
#include <QLineEdit>
#include <QObject>
#include <QPushButton>
#include <QSignalBlocker>
#include <QString>
#include <QStringList>
#include <QVBoxLayout>
#include <QWidget>

#include "ControlLayout.h"
#include "FontHelper.h"
#include "embed.h"

namespace mxm::gui
{

/**
	Shared scaffold for embedded plugin control panels: root layout, bounded
	scroll area, and the styled search/group-filter header row.
*/
class ParameterPanelScaffold : public QObject
{
public:
	static constexpr int SearchThreshold = 6;

	ParameterPanelScaffold(QWidget* parent, const QString& searchTooltip,
		std::function<void()> onSearchChanged,
		std::function<void()> onGroupChanged = {},
		bool spacerBeforeGroup = false)
		: QObject(parent)
	{
		m_rootLayout = new QVBoxLayout(parent);
		m_rootLayout->setContentsMargins(6, 6, 6, 4);
		m_rootLayout->setSpacing(6);

		m_searchEdit = new QLineEdit(parent);
		m_searchEdit->setPlaceholderText(QObject::tr("Filter controls..."));
		m_searchEdit->setClearButtonEnabled(true);
		m_searchEdit->addAction(embed::getIconPixmap("zoom"), QLineEdit::LeadingPosition);
		m_searchEdit->setFont(adjustedToPixelSize(m_searchEdit->font(), SMALL_FONT_SIZE));
		m_searchEdit->setMinimumWidth(110);
		m_searchEdit->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
		m_searchEdit->setToolTip(searchTooltip);
		m_searchEdit->setAccessibleName(QObject::tr("Filter plugin controls"));
		connect(m_searchEdit, &QLineEdit::textChanged, this,
			[callback = std::move(onSearchChanged)] { if (callback) callback(); });

		m_spacer = new QWidget(parent);
		m_spacer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Ignored);
		m_spacer->setFixedHeight(0);

		m_groupCombo = new QComboBox(parent);
		m_groupCombo->setFont(adjustedToPixelSize(m_groupCombo->font(), SMALL_FONT_SIZE));
		m_groupCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
		m_groupCombo->setMinimumContentsLength(10);
		m_groupCombo->setMaximumWidth(200);
		m_groupCombo->setToolTip(QObject::tr("Jump to or filter by plugin parameter group"));
		m_groupCombo->setAccessibleName(QObject::tr("Parameter group filter"));
		m_groupCombo->hide();
		connect(m_groupCombo, qOverload<int>(&QComboBox::currentIndexChanged), this,
			[callback = std::move(onGroupChanged)] { if (callback) callback(); });

		m_headerWidget = new QWidget(parent);
		m_headerLayout = new QHBoxLayout(m_headerWidget);
		m_headerLayout->setContentsMargins(0, 0, 0, 0);
		m_headerLayout->setSpacing(6);
		m_headerLayout->addWidget(m_searchEdit, 1);
		if (spacerBeforeGroup) { m_headerLayout->addWidget(m_spacer, 1); }
		m_headerLayout->addWidget(m_groupCombo, 0);
		if (!spacerBeforeGroup) { m_headerLayout->addWidget(m_spacer, 1); }
		m_rootLayout->addWidget(m_headerWidget, 0);
		m_scrollArea = new ControlScrollArea(parent);
		m_rootLayout->addWidget(m_scrollArea, 1);
	}

	static QPushButton* createHeaderButton(const QString& text, QWidget* parent,
		const QString& tooltip = {}, const QString& accessibleName = {})
	{
		auto* button = new QPushButton(text, parent);
		button->setFont(adjustedToPixelSize(button->font(), SMALL_FONT_SIZE));
		if (!tooltip.isEmpty()) { button->setToolTip(tooltip); }
		button->setAccessibleName(accessibleName.isEmpty() ? text : accessibleName);
		return button;
	}

	QVBoxLayout* rootLayout() const { return m_rootLayout; }
	QHBoxLayout* headerLayout() const { return m_headerLayout; }
	QWidget* headerWidget() const { return m_headerWidget; }
	ControlScrollArea* scrollArea() const { return m_scrollArea; }
	QLineEdit* searchEdit() const { return m_searchEdit; }
	QComboBox* groupCombo() const { return m_groupCombo; }
	QString filterText() const { return m_searchEdit->text(); }
	QString groupFilter() const { return m_groupCombo->currentData().toString(); }
	void setFilterText(const QString& text) { m_searchEdit->setText(text); }

	void setSearchVisible(bool visible)
	{
		m_searchEdit->setVisible(visible);
		m_spacer->setVisible(!visible);
		updateHeaderVisibility();
	}

	void updateHeaderVisibility()
	{
		if (!m_headerWidget || !m_headerLayout) { return; }
		bool anyVisible = m_searchEdit->isVisibleTo(m_headerWidget)
			|| m_groupCombo->isVisibleTo(m_headerWidget);
		if (!anyVisible)
		{
			for (int i = 0; i < m_headerLayout->count(); ++i)
			{
				QWidget* w = m_headerLayout->itemAt(i)->widget();
				if (w && w != m_searchEdit && w != m_groupCombo && w != m_spacer
					&& !w->isHidden())
				{
					anyVisible = true;
					break;
				}
			}
		}
		m_headerWidget->setVisible(anyVisible);
	}

	void setGroups(const QStringList& groups, const QString& allLabel,
		const QStringList& displayLabels = {})
	{
		const QSignalBlocker blocker(m_groupCombo);
		m_groupCombo->clear();
		if (groups.size() < 2)
		{
			m_groupCombo->hide();
			updateHeaderVisibility();
			return;
		}
		m_groupCombo->addItem(allLabel, QString());
		for (int i = 0; i < groups.size(); ++i)
			m_groupCombo->addItem(displayLabels.value(i, groups[i]), groups[i]);
		m_groupCombo->setCurrentIndex(0);
		m_groupCombo->show();
		updateHeaderVisibility();
	}

private:
	QVBoxLayout* m_rootLayout = nullptr;
	QWidget* m_headerWidget = nullptr;
	QHBoxLayout* m_headerLayout = nullptr;
	ControlScrollArea* m_scrollArea = nullptr;
	QLineEdit* m_searchEdit = nullptr;
	QComboBox* m_groupCombo = nullptr;
	QWidget* m_spacer = nullptr;
};

} // namespace mxm::gui

#endif // MXM_GUI_PARAMETER_PANEL_SCAFFOLD_H
