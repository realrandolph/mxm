/*
 * Lv2ViewBase.h - base class for Lv2 plugin views
 *
 * Copyright (c) 2018-2023 Johannes Lorenz <jlsf2013$users.sourceforge.net, $=@>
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

#ifndef MXM_GUI_LV2_VIEW_BASE_H
#define MXM_GUI_LV2_VIEW_BASE_H

#include "mxmconfig.h"

#ifdef MXM_HAVE_LV2


#include "LinkedModelGroupViews.h"
#include "mxm_export.h"
#include "Lv2Basics.h"
#include <memory>


class QComboBox;
class QHBoxLayout;
class QLineEdit;
class QPushButton;
class QScrollArea;
class QMdiSubWindow;
namespace mxm
{


class Lv2Proc;
class Lv2ControlBase;


namespace gui
{

#ifdef MXM_HAVE_LV2_UI
class Lv2UiHost;
#endif


//! View for the Lv2 processor
class Lv2ViewProc : public LinkedModelGroupView
{
public:
	//! @param colNum numbers of columns for the controls
	Lv2ViewProc(QWidget *parent, Lv2Proc *proc, LilvWorld *world, int colNum);
	~Lv2ViewProc() override = default;

private:
	AutoLilvNode uri(const char *uriStr) const;
	LilvWorld* m_world = nullptr;
};




class HelpWindowEventFilter : public QObject
{
	Q_OBJECT
	class Lv2ViewBase* const m_viewBase;
protected:
	bool eventFilter(QObject* obj, QEvent* event) override;
public:
	HelpWindowEventFilter(class Lv2ViewBase* viewBase);
};




//! Base class for view for one Lv2 plugin
class MXM_EXPORT Lv2ViewBase : public LinkedModelGroupsView
{
	friend class HelpWindowEventFilter;
protected:
	//! @param pluginWidget A child class which inherits QWidget
	Lv2ViewBase(class QWidget *pluginWidget, Lv2ControlBase *ctrlBase);
	~Lv2ViewBase();

	// these widgets must be connected by child widgets
	QPushButton* m_reloadPluginButton = nullptr;
	QPushButton* m_toggleUIButton = nullptr;
	QPushButton* m_helpButton = nullptr;
	QHBoxLayout* m_buttonLayout = nullptr;

	void toggleUI();
	void toggleHelp(bool visible);
	void closeHelpWindow();

	// to be called by child virtuals
	//! Reconnect models if model changed
	void modelChanged(Lv2ControlBase* ctrlBase);

private:
	AutoLilvNode uri(const char *uriStr) const;
	LinkedModelGroupView* getGroupView() override { return m_procView; }
	void onHelpWindowClosed();
	void closeNativeUi();

	Lv2ViewProc* m_procView = nullptr;
	QScrollArea* m_scrollArea = nullptr;
	QLineEdit* m_searchEdit = nullptr;
	QComboBox* m_groupCombo = nullptr;
	QWidget* m_pluginWidget = nullptr;
	Lv2ControlBase* m_ctrlBase = nullptr;
#ifdef MXM_HAVE_LV2_UI
	std::unique_ptr<Lv2UiHost> m_uiHost;
#endif

	//! Numbers of controls per row
	const int m_colNum = 6;
	QMdiSubWindow* m_helpWindow = nullptr;
	HelpWindowEventFilter m_helpWindowEventFilter;
};


} // namespace gui

} // namespace mxm

#endif // MXM_HAVE_LV2

#endif // MXM_GUI_LV2_VIEW_BASE_H
