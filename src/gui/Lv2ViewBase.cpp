/*
 * Lv2ViewBase.cpp - base class for Lv2 plugin views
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

#include "Lv2ViewBase.h"

#ifdef MXM_HAVE_LV2

#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <lilv/lilv.h>
#include <lv2/core/lv2.h>
#include <lv2/port-groups/port-groups.h>
#include <lv2/port-props/port-props.h>

#include "AudioEngine.h"
#include "AutomatableModelView.h"
#include "ControlLayout.h"
#include "Controls.h"
#include "Engine.h"
#include "GuiApplication.h"
#include "embed.h"
#include "FontHelper.h"
#include "mxm_math.h"
#include "Lv2ControlBase.h"
#include "Lv2Manager.h"
#include "Lv2Proc.h"
#include "Lv2Ports.h"
#include "ParameterPanelScaffold.h"
#ifdef MXM_HAVE_LV2_UI
#include "Lv2UiHost.h"
#endif
#include "MainWindow.h"
#include "SubWindow.h"


namespace mxm::gui
{

namespace
{
AutoLilvNode makeUri(LilvWorld* world, const char* uriStr)
{
	LilvWorld* lookup = world ? world : Engine::getLv2Manager()->world();
	return AutoLilvNode(lilv_new_uri(lookup, uriStr));
}
}


Lv2ViewProc::Lv2ViewProc(QWidget* parent, Lv2Proc* proc, LilvWorld* world, int colNum) :
	LinkedModelGroupView (parent, proc, colNum)
	, m_world(world)
{
	class SetupTheWidget : public Lv2Ports::ConstVisitor
	{
	public:
		QWidget* m_parent; // input
		const LilvNode* m_commentUri; // input
		Control* m_control = nullptr; // output
		void visit(const Lv2Ports::Control& port) override
		{
			if (port.m_flow == Lv2Ports::Flow::Input)
			{
				using PortVis = Lv2Ports::Vis;

				switch (port.m_vis)
				{
					case PortVis::Generic:
						m_control = new KnobControl(port.name(), m_parent);
						break;
					case PortVis::Integer:
					{
						sample_rate_t sr = Engine::audioEngine()->outputSampleRate();
						auto pMin = port.min(sr);
						auto pMax = port.max(sr);
						int numDigits = std::max(numDigitsAsInt(pMin), numDigitsAsInt(pMax));
						m_control = new LcdControl(numDigits, m_parent);
						break;
					}
					case PortVis::Enumeration:
						m_control = new ComboControl(m_parent);
						break;
					case PortVis::Toggled:
						m_control = new CheckControl(m_parent);
						break;
				}
				m_control->setText(port.name());
				QWidget* interactive = dynamic_cast<QWidget*>(m_control->modelView());
				if (!interactive) { interactive = m_control->topWidget(); }
				if (interactive) { interactive->setAccessibleName(port.name()); }

				QString comment;
				AutoLilvNodes props(lilv_port_get_value(
					port.m_plugin, port.m_port, m_commentUri));
				LILV_FOREACH(nodes, itr, props.get())
				{
					const LilvNode* nod = lilv_nodes_get(props.get(), itr);
					comment = QString::fromUtf8(lilv_node_as_string(nod)).trimmed();
					break;
				}
				const QString tip = comment.isEmpty() ? port.name() : comment;
				if (port.m_vis != PortVis::Generic)
				{
					m_control->topWidget()->setToolTip(tip);
					if (interactive && interactive != m_control->topWidget()) { interactive->setToolTip(tip); }
				}
				else if (!comment.isEmpty())
				{
					m_control->topWidget()->setToolTip(comment);
				}
			}
		}
	};

	LilvWorld* const lookupWorld = m_world ? m_world : Engine::getLv2Manager()->world();
	AutoLilvNode commentUri = makeUri(lookupWorld, LILV_NS_RDFS "comment");
	AutoLilvNode pgGroupUri = makeUri(lookupWorld, LV2_PORT_GROUPS__group);
	AutoLilvNode lv2NameUri = makeUri(lookupWorld, LV2_CORE__name);
	AutoLilvNode rdfsLabelUri = makeUri(lookupWorld, LILV_NS_RDFS "label");
	AutoLilvNode notOnGuiUri = makeUri(lookupWorld, LV2_PORT_PROPS__notOnGUI);

	proc->foreach_port(
		[this, &commentUri, &pgGroupUri, &lv2NameUri, &rdfsLabelUri, &notOnGuiUri, lookupWorld](const Lv2Ports::PortBase* port)
		{
			if(!lilv_port_has_property(port->m_plugin, port->m_port,
										notOnGuiUri.get()))
			{
				SetupTheWidget setup;
				setup.m_parent = this;
				setup.m_commentUri = commentUri.get();
				port->accept(setup);

				if (setup.m_control)
				{
					QString groupName;
					AutoLilvNode groupNode(lilv_port_get(port->m_plugin, port->m_port, pgGroupUri.get()));
					if (groupNode && lookupWorld)
					{
						AutoLilvNode nameNode(lilv_world_get(lookupWorld, groupNode.get(), lv2NameUri.get(), nullptr));
						if (!nameNode)
						{
							nameNode.reset(lilv_world_get(lookupWorld, groupNode.get(), rdfsLabelUri.get(), nullptr));
						}
						if (nameNode)
						{
							groupName = QString::fromUtf8(lilv_node_as_string(nameNode.get())).trimmed();
						}
					}

					addControl(setup.m_control,
						lilv_node_as_string(lilv_port_get_symbol(
							port->m_plugin, port->m_port)),
						port->name().toUtf8().data(),
						false,
						groupName);
				}
			}
		});
}




Lv2ViewBase::Lv2ViewBase(QWidget* meAsWidget, Lv2ControlBase *ctrlBase) :
	m_pluginWidget(meAsWidget),
	m_ctrlBase(ctrlBase),
	m_helpWindowEventFilter(this)
{
	m_procView = new Lv2ViewProc(meAsWidget, ctrlBase->control(0), ctrlBase->world(), 6);
	auto refresh = [this]
	{
		m_procView->setFilterText(m_scaffold->filterText());
		m_procView->setGroupFilter(m_scaffold->groupFilter());
		m_scrollArea->updateGeometry();
	};
	m_scaffold = new ParameterPanelScaffold(meAsWidget,
		QObject::tr("Filter visible plugin parameters by name"), refresh, refresh, true);
	m_scrollArea = m_scaffold->scrollArea();
	m_scrollArea->setWidget(m_procView);
	m_scaffold->setSearchVisible(m_procView->controlCount() >= ParameterPanelScaffold::SearchThreshold);
	m_scaffold->setGroups(m_procView->groups(), QObject::tr("All groups"));
	auto btnBox = m_scaffold->headerLayout();

#ifdef MXM_HAVE_LV2_UI
	// Native LV2 UIs stay synchronized across all backing DSP instances,
	// including duplicated-mono pairs via Lv2ControlBase fan-out & LinkedModelGroups.
	if (ctrlBase->processorCount() >= 1
		&& Lv2UiHost::isAvailable(ctrlBase->getPlugin(), ctrlBase->world()))
	{
		m_toggleUIButton = ParameterPanelScaffold::createHeaderButton(
			QObject::tr("Show GUI"), meAsWidget,
			QObject::tr("Open or close the plugin's native editor window"),
			QObject::tr("Toggle native plugin GUI"));
		m_toggleUIButton->setCheckable(true);
		m_toggleUIButton->setChecked(false);
		m_toggleUIButton->setIcon(embed::getIconPixmap("zoom"));
		btnBox->addWidget(m_toggleUIButton, 0);
	}
#endif

	meAsWidget->setAcceptDrops(true);

	// note: the lifetime of C++ objects ends after the top expression in the
	// expression syntax tree, so the AutoLilvNode gets freed after the function
	// has been called
	AutoLilvNodes props(lilv_plugin_get_value(ctrlBase->getPlugin(),
				makeUri(ctrlBase->world(), LILV_NS_RDFS "comment").get()));
	LILV_FOREACH(nodes, itr, props.get())
	{
		const LilvNode* node = lilv_nodes_get(props.get(), itr);
		auto infoLabel = new QLabel(QString(lilv_node_as_string(node)).trimmed() + "\n");
		infoLabel->setWordWrap(true);
		infoLabel->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Expanding);

		m_helpButton = ParameterPanelScaffold::createHeaderButton(
			QObject::tr("Help"), meAsWidget,
			QObject::tr("Show plugin documentation"),
			QObject::tr("Plugin help"));
		m_helpButton->setCheckable(true);
		btnBox->addWidget(m_helpButton, 0);

		m_helpWindow = getGUI()->mainWindow()->addWindowedWidget(infoLabel);
		m_helpWindow->setSizePolicy(QSizePolicy::Expanding,
									QSizePolicy::Expanding);
		m_helpWindow->installEventFilter(&m_helpWindowEventFilter);
		m_helpWindow->setAttribute(Qt::WA_DeleteOnClose, false);
		m_helpWindow->hide();

		break;
	}

	m_buttonLayout = btnBox;
	m_scaffold->updateHeaderVisibility();

	ctrlBase->setUiCloseCallback([this]() { closeNativeUi(); });
}




Lv2ViewBase::~Lv2ViewBase() {
	if (m_ctrlBase) { m_ctrlBase->setUiCloseCallback({}); }
	closeNativeUi();
	if (m_helpWindow)
	{
		m_helpWindow->removeEventFilter(&m_helpWindowEventFilter);
		delete m_helpWindow;
	}
}

void Lv2ViewBase::updateHeaderVisibility()
{
	if (m_scaffold) { m_scaffold->updateHeaderVisibility(); }
}




void Lv2ViewBase::toggleUI()
{
#ifdef MXM_HAVE_LV2_UI
	if (!m_toggleUIButton)
	{
		qWarning() << "LV2 UI: Show GUI was requested without a toggle button";
		return;
	}
	if (!m_toggleUIButton->isChecked())
	{
		m_uiHost.reset();
		return;
	}
	if (!m_ctrlBase || !m_ctrlBase->getPlugin() || !m_ctrlBase->control(0))
	{
		qWarning() << "LV2 UI: Show GUI was requested without a plugin instance";
		closeNativeUi();
		return;
	}

	const char* pluginUri = lilv_node_as_uri(lilv_plugin_get_uri(m_ctrlBase->getPlugin()));
	auto uiHost = std::make_unique<Lv2UiHost>(m_pluginWidget, m_ctrlBase->getPlugin(),
		m_ctrlBase->world(), m_ctrlBase, [this]() { closeNativeUi(); });
	if (!uiHost->isValid())
	{
		qWarning() << "LV2 UI: failed to instantiate native UI for" << pluginUri;
		closeNativeUi();
		return;
	}

	m_uiHost = std::move(uiHost);
	m_uiHost->show();
#endif // MXM_HAVE_LV2_UI
}




void Lv2ViewBase::closeNativeUi()
{
	if (m_toggleUIButton)
	{
		QSignalBlocker blocker(m_toggleUIButton);
		m_toggleUIButton->setChecked(false);
	}
#ifdef MXM_HAVE_LV2_UI
	m_uiHost.reset();
#endif
}




void Lv2ViewBase::toggleHelp(bool visible)
{
	if (m_helpWindow)
	{
		if (visible) { m_helpWindow->show(); m_helpWindow->raise(); }
		else { m_helpWindow->hide(); }
	}
}




void Lv2ViewBase::closeHelpWindow()
{
	if (m_helpWindow) { m_helpWindow->close(); }
}




void Lv2ViewBase::modelChanged(Lv2ControlBase *ctrlBase)
{
	closeNativeUi();
	if (m_ctrlBase && m_ctrlBase != ctrlBase) { m_ctrlBase->setUiCloseCallback({}); }
	m_ctrlBase = ctrlBase;
	m_ctrlBase->setUiCloseCallback([this]() { closeNativeUi(); });

	LinkedModelGroupsView::modelChanged(ctrlBase);
}




HelpWindowEventFilter::HelpWindowEventFilter(Lv2ViewBase* viewBase) :
	m_viewBase(viewBase) {}




bool HelpWindowEventFilter::eventFilter(QObject* , QEvent* event)
{
	if (event->type() == QEvent::Close) {
		m_viewBase->m_helpButton->setChecked(false);
		return true;
	}
	return false;
}


} // namespace mxm::gui

#endif // MXM_HAVE_LV2
