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

#include <QPixmap>

#include "SideBarWidget.h"
#include "Plugin.h"

class QLabel;
class QLineEdit;
class QPushButton;
class QTreeWidget;

namespace mxm::gui
{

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
	void managePluginFolders();
	void rescanPlugins();
	void openDiagnostics();
	void refreshCatalogView();

private:
	void addPlugins();
	void updateRootVisibility( int index );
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
	QString name() const;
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
