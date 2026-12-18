/*
 * PluginBrowser.h - include file for PluginBrowser
 *
 * Copyright (c) 2005-2009 Tobias Doerffel <tobydox/at/users.sourceforge.net>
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

#ifndef MXM_GUI_PLUGIN_BROWSER_H
#define MXM_GUI_PLUGIN_BROWSER_H

#include <QHash>
#include <QPixmap>
#include <QVector>

#include "SideBarWidget.h"
#include "Plugin.h"
#include "PluginGrouping.h"

class QLabel;
class QLineEdit;
class QPushButton;
class QTreeWidget;

namespace mxm::gui
{

namespace plugin_tree
{

using Key = Plugin::Descriptor::SubPluginFeatures::Key;

//! Catalog vendor metadata indexed by catalog entry id.
QHash<QString, QString> catalogVendorLookup();

struct DescriptorPlugins
{
	Plugin::Descriptor::SubPluginFeatures::KeyList keys;
	QVector<PluginGroupEntry> entries;
};

//! Collects leaf keys and group entries for a plain or sub-plugin descriptor.
DescriptorPlugins collectDescriptorPlugins(const Plugin::Descriptor* desc,
	const QHash<QString, QString>& vendors, const QString& nativeLabel,
	bool sortKeys);

//! Recursively renders grouped plugin nodes into a Qt item tree.
template <typename Parent, typename AddItem, typename AddBranch>
void renderTree(const QVector<PluginTreeNode>& nodes, Parent parent,
	AddItem&& addItem, AddBranch&& addBranch)
{
	for (const PluginTreeNode& node : nodes)
	{
		if (node.kind == PluginTreeNode::Kind::Item) { addItem(parent, node); }
		else { renderTree(node.children, addBranch(parent, node), addItem, addBranch); }
	}
}

} // namespace plugin_tree


class PluginBrowser : public SideBarWidget
{
	Q_OBJECT
public:
	PluginBrowser( QWidget * _parent );
	~PluginBrowser() override = default;
	void populatePlugins();

	//! Opens the unified cross-format plugin diagnostics and rescan dialog.
	static void showDiagnosticsDialog(QWidget* parent);

private slots:
	void onFilterChanged( const QString & filter );
	void addPluginFolder();
	void rescanPlugins();
	void openDiagnostics();
	void refreshCatalogView();

private:
	void addPlugins();
	void updateRootVisibilities();
	void updateStatusSummary();

	QWidget * m_view;
	QTreeWidget * m_descTree;
	QLabel* m_statusLabel = nullptr;
	QLineEdit* m_searchBar = nullptr;
	QPushButton* m_diagButton = nullptr;
};


class PluginDescWidget : public QWidget
{
	Q_OBJECT
public:
	using PluginKey = Plugin::Descriptor::SubPluginFeatures::Key;
	PluginDescWidget( const PluginKey & _pk, QWidget * _parent );
	QString name() const { return m_pluginKey.displayName(); }
	void openInNewInstrumentTrack(QString value);

protected:
	void enterEvent(QEnterEvent* event) override;
	void leaveEvent( QEvent * _e ) override;
	void mousePressEvent( QMouseEvent * _me ) override;
	void paintEvent( QPaintEvent * _pe ) override;
	void contextMenuEvent(QContextMenuEvent* e) override;

private:
	PluginKey m_pluginKey;
	QPixmap m_logo;

	bool m_mouseOver;
};


} // namespace mxm::gui

#endif // MXM_GUI_PLUGIN_BROWSER_H
