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

#include <QAction>
#include <QComboBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QVBoxLayout>
#include <lilv/lilv.h>
#include <lv2/core/lv2.h>
#include <lv2/port-groups/port-groups.h>
#include <lv2/port-props/port-props.h>

#include "AudioEngine.h"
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
#ifdef MXM_HAVE_LV2_UI
#include "Lv2UiHost.h"
#endif
#include "MainWindow.h"
#include "SubWindow.h"


namespace mxm::gui
{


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

				AutoLilvNodes props(lilv_port_get_value(
					port.m_plugin, port.m_port, m_commentUri));
				LILV_FOREACH(nodes, itr, props.get())
				{
					const LilvNode* nod = lilv_nodes_get(props.get(), itr);
					m_control->topWidget()->setToolTip(lilv_node_as_string(nod));
					break;
				}
			}
		}
	};

	AutoLilvNode commentUri = uri(LILV_NS_RDFS "comment");
	AutoLilvNode pgGroupUri = uri(LV2_PORT_GROUPS__group);
	AutoLilvNode lv2NameUri = uri(LV2_CORE__name);
	AutoLilvNode rdfsLabelUri = uri(LILV_NS_RDFS "label");
	LilvWorld* const lookupWorld = m_world ? m_world : Engine::getLv2Manager()->world();

	proc->foreach_port(
		[this, &commentUri, &pgGroupUri, &lv2NameUri, &rdfsLabelUri, lookupWorld](const Lv2Ports::PortBase* port)
		{
			if(!lilv_port_has_property(port->m_plugin, port->m_port,
										uri(LV2_PORT_PROPS__notOnGUI).get()))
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




AutoLilvNode Lv2ViewProc::uri(const char *uriStr) const
{
	LilvWorld* world = m_world ? m_world : Engine::getLv2Manager()->world();
	return AutoLilvNode(lilv_new_uri(world, uriStr));
}




Lv2ViewBase::Lv2ViewBase(QWidget* meAsWidget, Lv2ControlBase *ctrlBase) :
	m_pluginWidget(meAsWidget),
	m_ctrlBase(ctrlBase),
	m_helpWindowEventFilter(this)
{
	auto rootLayout = new QVBoxLayout(meAsWidget);
	rootLayout->setContentsMargins(6, 6, 6, 4);
	rootLayout->setSpacing(6);

	auto btnBox = new QHBoxLayout();
	btnBox->setContentsMargins(0, 0, 0, 0);
	btnBox->setSpacing(6);

	m_procView = new Lv2ViewProc(meAsWidget, ctrlBase->control(0), ctrlBase->world(), m_colNum);
	m_scrollArea = new ControlScrollArea(meAsWidget);
	m_scrollArea->setWidget(m_procView);

	if (m_procView->controlCount() >= 6)
	{
		m_searchEdit = new QLineEdit(meAsWidget);
		m_searchEdit->setPlaceholderText(QObject::tr("Filter controls..."));
		m_searchEdit->setClearButtonEnabled(true);
		m_searchEdit->addAction(embed::getIconPixmap("zoom"), QLineEdit::LeadingPosition);
		m_searchEdit->setFont(adjustedToPixelSize(m_searchEdit->font(), SMALL_FONT_SIZE));
		m_searchEdit->setMinimumWidth(110);
		m_searchEdit->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
		m_searchEdit->setToolTip(QObject::tr("Filter visible plugin parameters by name"));
		m_searchEdit->setAccessibleName(QObject::tr("Filter plugin controls"));
		QObject::connect(m_searchEdit, &QLineEdit::textChanged, m_procView,
			[this](const QString& text)
			{
				m_procView->setFilterText(text);
				if (m_scrollArea)
				{
					m_scrollArea->updateGeometry();
				}
			});
		btnBox->addWidget(m_searchEdit, 1);
	}
	else
	{
		btnBox->addStretch(1);
	}

	const QStringList portGroups = m_procView->groups();
	if (portGroups.size() >= 2)
	{
		m_groupCombo = new QComboBox(meAsWidget);
		m_groupCombo->setFont(adjustedToPixelSize(m_groupCombo->font(), SMALL_FONT_SIZE));
		m_groupCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
		m_groupCombo->setMinimumContentsLength(10);
		m_groupCombo->setMaximumWidth(145);
		m_groupCombo->setToolTip(QObject::tr("Jump to or filter by plugin parameter group"));
		m_groupCombo->setAccessibleName(QObject::tr("Parameter group filter"));
		m_groupCombo->addItem(QObject::tr("All groups"), QString());
		for (const QString& grp : portGroups)
		{
			m_groupCombo->addItem(grp, grp);
		}
		QObject::connect(m_groupCombo, qOverload<int>(&QComboBox::currentIndexChanged), m_procView,
			[this](int idx)
			{
				const QString selected = (idx >= 0) ? m_groupCombo->itemData(idx).toString() : QString();
				m_procView->setGroupFilter(selected);
				if (m_scrollArea)
				{
					m_scrollArea->updateGeometry();
				}
			});
		btnBox->addWidget(m_groupCombo, 0);
	}

	if (/* DISABLES CODE */ (false))
	{
		m_reloadPluginButton = new QPushButton(QObject::tr("Reload Plugin"),
			meAsWidget);
		btnBox->addWidget(m_reloadPluginButton, 0);
	}

#ifdef MXM_HAVE_LV2_UI
	// Native LV2 UIs stay synchronized across all backing DSP instances,
	// including duplicated-mono pairs via Lv2ControlBase fan-out & LinkedModelGroups.
	if (ctrlBase->processorCount() >= 1
		&& Lv2UiHost::isAvailable(ctrlBase->getPlugin(), ctrlBase->world()))
	{
		m_toggleUIButton = new QPushButton(QObject::tr("Show GUI"),
											meAsWidget);
		m_toggleUIButton->setCheckable(true);
		m_toggleUIButton->setChecked(false);
		m_toggleUIButton->setIcon(embed::getIconPixmap("zoom"));
		m_toggleUIButton->setFont(adjustedToPixelSize(m_toggleUIButton->font(), SMALL_FONT_SIZE));
		m_toggleUIButton->setToolTip(QObject::tr("Open or close the plugin's native editor window"));
		m_toggleUIButton->setAccessibleName(QObject::tr("Toggle native plugin GUI"));
		btnBox->addWidget(m_toggleUIButton, 0);
	}
#endif

	meAsWidget->setAcceptDrops(true);

	// note: the lifetime of C++ objects ends after the top expression in the
	// expression syntax tree, so the AutoLilvNode gets freed after the function
	// has been called
	AutoLilvNodes props(lilv_plugin_get_value(ctrlBase->getPlugin(),
				uri(LILV_NS_RDFS "comment").get()));
	LILV_FOREACH(nodes, itr, props.get())
	{
		const LilvNode* node = lilv_nodes_get(props.get(), itr);
		auto infoLabel = new QLabel(QString(lilv_node_as_string(node)).trimmed() + "\n");
		infoLabel->setWordWrap(true);
		infoLabel->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Expanding);

		m_helpButton = new QPushButton(QObject::tr("Help"), meAsWidget);
		m_helpButton->setCheckable(true);
		m_helpButton->setFont(adjustedToPixelSize(m_helpButton->font(), SMALL_FONT_SIZE));
		m_helpButton->setToolTip(QObject::tr("Show plugin documentation"));
		m_helpButton->setAccessibleName(QObject::tr("Plugin help"));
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
	rootLayout->addLayout(btnBox, 0);
	rootLayout->addWidget(m_scrollArea, 1);

	ctrlBase->setUiCloseCallback([this]() { closeNativeUi(); });
}




Lv2ViewBase::~Lv2ViewBase() {
	if (m_ctrlBase) { m_ctrlBase->setUiCloseCallback({}); }
	closeNativeUi();
	closeHelpWindow();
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
		QSignalBlocker blocker(m_toggleUIButton);
		m_toggleUIButton->setChecked(false);
		return;
	}

	const char* pluginUri = lilv_node_as_uri(lilv_plugin_get_uri(m_ctrlBase->getPlugin()));
	auto uiHost = std::make_unique<Lv2UiHost>(m_pluginWidget, m_ctrlBase->getPlugin(),
		m_ctrlBase->world(), m_ctrlBase, [this]()
		{
			QSignalBlocker blocker(m_toggleUIButton);
			if (m_toggleUIButton) { m_toggleUIButton->setChecked(false); }
			m_uiHost.reset();
		});
	if (!uiHost->isValid())
	{
		qWarning() << "LV2 UI: failed to instantiate native UI for" << pluginUri;
		QSignalBlocker blocker(m_toggleUIButton);
		m_toggleUIButton->setChecked(false);
		return;
	}

	m_uiHost = std::move(uiHost);
	m_uiHost->show();
#endif // MXM_HAVE_LV2_UI
}




void Lv2ViewBase::closeNativeUi()
{
#ifdef MXM_HAVE_LV2_UI
	m_uiHost.reset();
#endif
	if (m_toggleUIButton)
	{
		QSignalBlocker blocker(m_toggleUIButton);
		m_toggleUIButton->setChecked(false);
	}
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




AutoLilvNode Lv2ViewBase::uri(const char *uriStr) const
{
	LilvWorld* world = (m_ctrlBase && m_ctrlBase->world())
		? m_ctrlBase->world() : Engine::getLv2Manager()->world();
	return AutoLilvNode(lilv_new_uri(world, uriStr));
}




void Lv2ViewBase::onHelpWindowClosed()
{
	m_helpButton->setChecked(true);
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
