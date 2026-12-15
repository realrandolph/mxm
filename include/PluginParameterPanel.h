/*
 * PluginParameterPanel.h - Unified embedded parameter grid for bridge plugins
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

#ifndef MXM_GUI_PLUGIN_PARAMETER_PANEL_H
#define MXM_GUI_PLUGIN_PARAMETER_PANEL_H

#include <vector>

#include <QString>
#include <QStringList>
#include <QWidget>

#include "mxm_export.h"

class QComboBox;
class QHBoxLayout;
class QLabel;
class QLineEdit;
class QPushButton;
class QTimer;
class QVBoxLayout;

namespace mxm
{

class MxmPluginBridge;

namespace gui
{

class ControlLayout;
class ControlScrollArea;

/**
	Unified embedded parameter control surface for any MxmPluginBridge plugin
	(VST3, VST2, future CLAP, etc.), matching the LV2 control grid layout:
	- Pinned top header bar with live search filter and host action buttons
	- Optional secondary header slot (e.g., VST2 plugin/preset strip)
	- Aligned multi-column ControlLayout inside a bounded ControlScrollArea
	- Lazy batched widget materialization so plugins with thousands of
	  parameters open instantaneously and filter smoothly
	- Live bidirectional sync with native plugin GUIs while visible
*/
class MXM_EXPORT PluginParameterPanel : public QWidget
{
	Q_OBJECT
public:
	static constexpr int SearchThreshold = 6;
	static constexpr int DefaultBatchSize = 120;

	explicit PluginParameterPanel(QWidget* parent = nullptr);
	PluginParameterPanel(MxmPluginBridge* bridge, QWidget* parent = nullptr,
		const QString& emptyText = {});
	~PluginParameterPanel() override = default;

	//! Rebind the panel to a bridge (or nullptr when no plugin is loaded).
	void setBridge(MxmPluginBridge* bridge, const QString& emptyText = {});

	//! Pinned top bar where host views append compact buttons (Show GUI, Routing..., etc.).
	QHBoxLayout* headerLayout() const { return m_headerLayout; }

	//! Insert an optional compact bar directly beneath the pinned header row.
	void addSubHeaderWidget(QWidget* widget);

	void setFilterText(const QString& text);
	QString filterText() const;
	void setGroupFilter(const QString& group);
	QStringList groups() const { return m_groupOrder; }

	void showMore();

	int totalParameterCount() const { return static_cast<int>(m_entries.size()); }
	int matchedParameterCount() const { return m_matchedCount; }
	int renderedParameterCount() const { return m_renderedCount; }

	ControlScrollArea* scrollArea() const { return m_scrollArea; }
	QLineEdit* searchEdit() const { return m_searchEdit; }
	QComboBox* groupCombo() const { return m_groupCombo; }

	//! Creates a standard compact header button matching the unified plugin chrome.
	static QPushButton* createHeaderButton(const QString& text, QWidget* parent,
		const QString& tooltip = {}, const QString& accessibleName = {});

protected:
	void showEvent(QShowEvent* event) override;
	void hideEvent(QHideEvent* event) override;

private:
	struct Entry
	{
		int paramIndex = -1;
		QString name;
		QString label;
		QString unit;
		QString topGroup;
		QString group;
		QString searchKey;
		QString sortKey;
		bool verticalSlider = false;
		QWidget* cell = nullptr;
	};

	void clearEntries();
	void rebuildVisibleControls();
	QWidget* createControlCell(Entry& entry);
	void updateHeaderSearchVisibility();
	void rebuildGroupCombo();
	void syncBridge();

	MxmPluginBridge* m_bridge = nullptr;
	QString m_emptyText;
	QString m_activeGroupFilter;
	QStringList m_groupOrder;
	int m_displayLimit = DefaultBatchSize;
	int m_matchedCount = 0;
	int m_renderedCount = 0;

	QHBoxLayout* m_headerLayout = nullptr;
	QVBoxLayout* m_subHeaderLayout = nullptr;
	QLineEdit* m_searchEdit = nullptr;
	QComboBox* m_groupCombo = nullptr;
	QWidget* m_headerSpacer = nullptr;
	ControlScrollArea* m_scrollArea = nullptr;
	QWidget* m_gridContainer = nullptr;
	ControlLayout* m_gridLayout = nullptr;
	QLabel* m_emptyLabel = nullptr;
	QWidget* m_moreBar = nullptr;
	QLabel* m_moreLabel = nullptr;
	QPushButton* m_moreButton = nullptr;
	QTimer* m_syncTimer = nullptr;

	std::vector<Entry> m_entries;
};

} // namespace gui
} // namespace mxm

#endif // MXM_GUI_PLUGIN_PARAMETER_PANEL_H
