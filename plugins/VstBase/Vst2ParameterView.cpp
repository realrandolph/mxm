/*
 * Vst2ParameterView.cpp - VST2 program menu helper
 *
 * Copyright (c) 2026 Randolph Nimmer <dolf/at/dolfsdomain.com>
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

#include "Vst2ParameterView.h"

#include <QAction>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QPushButton>
#include <QResizeEvent>
#include <QShortcut>
#include <QStringList>

#include "FontHelper.h"
#include "ParameterPanelScaffold.h"
#include "UiTheme.h"
#include "Vst2Plugin.h"
#include "VstPlugin.h"
#include "embed.h"

namespace mxm
{

void populateVst2ProgramMenu(QMenu* menu, VstPlugin* plugin, int currentIndex,
	QObject* parent, std::function<void(int)> onSelect)
{
	if (menu == nullptr || plugin == nullptr) { return; }

	plugin->loadProgramNames();
	const QStringList programs = plugin->allProgramNames().split(QLatin1Char('|'));
	menu->clear();

	QObject* context = parent != nullptr ? parent : menu;
	for (int i = 0; i < programs.size(); ++i)
	{
		auto* action = new QAction(menu);
		action->setText(QStringLiteral("%1. %2").arg(i + 1).arg(programs.at(i)));
		action->setIcon(embed::getIconPixmap(
			i == currentIndex ? "sample_file" : "edit_copy", 16, 16));
		QObject::connect(action, &QAction::triggered, context, [onSelect, i]
		{
			if (onSelect) { onSelect(i); }
		});
		menu->addAction(action);
	}
}

namespace gui
{

Vst2PresetBar::Vst2PresetBar(Options options, QWidget* parent)
	: QWidget(parent)
	, m_options(options)
{
	auto* layout = new QHBoxLayout(this);
	layout->setContentsMargins(0, 0, 0, 0);
	layout->setSpacing(theme::SpaceXS);

	if (m_options.showOpenPlugin)
	{
		auto* openPluginBtn = ParameterPanelScaffold::createHeaderButton(
			tr("Open..."), this,
			tr("Open VST2 plugin file"),
			tr("Open VST2 plugin"));
		openPluginBtn->setIcon(embed::getIconPixmap("project_open", 14, 14));
		connect(openPluginBtn, &QPushButton::clicked, this, &Vst2PresetBar::openPluginRequested);
		layout->addWidget(openPluginBtn, 0);
	}

	m_summaryLabel = new QLabel(this);
	m_summaryLabel->setFont(adjustedToPixelSize(m_summaryLabel->font(), theme::FontSizeCaption));
	m_summaryLabel->setStyleSheet(QStringLiteral("color: %1;").arg(theme::cssColor(theme::textSecondary())));
	m_summaryLabel->setMinimumWidth(0);
	m_summaryLabel->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
	layout->addWidget(m_summaryLabel, 1);

	auto makeStepper = [this](const char* objectName, const QString& tooltip, const QString& accessible)
	{
		auto* btn = new QPushButton(this);
		btn->setObjectName(QString::fromLatin1(objectName));
		btn->setCursor(Qt::PointingHandCursor);
		btn->setFixedHeight(theme::ControlHeightCompact);
		btn->setToolTip(tooltip);
		btn->setAccessibleName(accessible);
		return btn;
	};

	m_prevButton = makeStepper("btn-stepper-left", tr("Previous preset (-)"), tr("Previous preset"));
	connect(m_prevButton, &QPushButton::clicked, this, [this]
	{
		if (m_vst2 != nullptr)
		{
			m_vst2->rotateProgram(-1);
			refresh();
		}
	});
	layout->addWidget(m_prevButton, 0);

	m_nextButton = makeStepper("btn-stepper-right", tr("Next preset (+)"), tr("Next preset"));
	connect(m_nextButton, &QPushButton::clicked, this, [this]
	{
		if (m_vst2 != nullptr)
		{
			m_vst2->rotateProgram(1);
			refresh();
		}
	});
	layout->addWidget(m_nextButton, 0);

	auto* prevShortcut = new QShortcut(QKeySequence(Qt::Key_Minus), this, nullptr, nullptr,
		Qt::WidgetWithChildrenShortcut);
	connect(prevShortcut, &QShortcut::activated, m_prevButton, &QPushButton::click);
	auto* nextShortcut = new QShortcut(QKeySequence(Qt::Key_Plus), this, nullptr, nullptr,
		Qt::WidgetWithChildrenShortcut);
	connect(nextShortcut, &QShortcut::activated, m_nextButton, &QPushButton::click);

	m_selectButton = makeStepper("btn-stepper-down", tr("Select preset"), tr("Select preset"));
	auto* menu = new QMenu(m_selectButton);
	connect(menu, &QMenu::aboutToShow, this, &Vst2PresetBar::rebuildProgramMenu);
	m_selectButton->setMenu(menu);
	layout->addWidget(m_selectButton, 0);

	auto makeIconAction = [this](const char* iconName, const QString& tooltip, const QString& accessible)
	{
		auto* btn = ParameterPanelScaffold::createHeaderButton(QString(), this, tooltip, accessible);
		btn->setIcon(embed::getIconPixmap(iconName, 14, 14));
		btn->setFixedSize(24, theme::ControlHeightCompact);
		return btn;
	};

	m_loadButton = makeIconAction("project_open", tr("Load VST preset file"), tr("Load VST preset"));
	connect(m_loadButton, &QPushButton::clicked, this, [this]
	{
		if (m_vst2 != nullptr)
		{
			m_vst2->openPreset();
			refresh();
		}
	});
	layout->addWidget(m_loadButton, 0);

	m_saveButton = makeIconAction("project_save", tr("Save VST preset file"), tr("Save VST preset"));
	connect(m_saveButton, &QPushButton::clicked, this, [this]
	{
		if (m_vst2 != nullptr) { m_vst2->savePreset(); }
	});
	layout->addWidget(m_saveButton, 0);

	if (m_options.showPanic)
	{
		m_panicButton = makeIconAction("stop", tr("Turn off all notes"), tr("All notes off"));
		connect(m_panicButton, &QPushButton::clicked, this, &Vst2PresetBar::panicRequested);
		layout->addWidget(m_panicButton, 0);
	}

	refresh();
}

void Vst2PresetBar::setPlugin(Vst2Plugin* vst2)
{
	m_vst2 = vst2;
	m_lastMenuIndex = 0;
	refresh();
}

void Vst2PresetBar::refresh()
{
	VstPlugin* plugin = m_vst2 != nullptr ? m_vst2->vstPlugin() : nullptr;
	const bool loaded = plugin != nullptr;

	m_prevButton->setEnabled(loaded);
	m_nextButton->setEnabled(loaded);
	m_selectButton->setEnabled(loaded);
	m_loadButton->setEnabled(loaded);
	m_saveButton->setEnabled(loaded);
	if (m_panicButton != nullptr) { m_panicButton->setEnabled(loaded); }

	if (!loaded)
	{
		m_fullSummary = tr("No VST2 plugin loaded");
		m_summaryLabel->setToolTip(QString());
	}
	else
	{
		const QString vendor = plugin->vendorString().trimmed();
		const QString program = plugin->currentProgramName().trimmed();
		if (m_options.preferVendorPrefix)
		{
			if (!vendor.isEmpty() && !program.isEmpty())
			{
				m_fullSummary = QStringLiteral("%1 — %2").arg(vendor, program);
			}
			else if (!program.isEmpty())
			{
				m_fullSummary = program;
			}
			else if (!vendor.isEmpty())
			{
				m_fullSummary = tr("by %1").arg(vendor);
			}
			else
			{
				m_fullSummary = plugin->name();
			}
		}
		else
		{
			m_fullSummary = program.isEmpty()
				? plugin->name()
				: QStringLiteral("%1 — %2").arg(plugin->name(), program);
		}
		m_summaryLabel->setToolTip(vendor.isEmpty() || m_options.preferVendorPrefix
			? m_fullSummary
			: QStringLiteral("%1 (%2)").arg(m_fullSummary, vendor));
	}
	updateElidedSummary();
}

void Vst2PresetBar::resizeEvent(QResizeEvent* event)
{
	QWidget::resizeEvent(event);
	updateElidedSummary();
}

void Vst2PresetBar::rebuildProgramMenu()
{
	if (m_vst2 == nullptr) { return; }

	populateVst2ProgramMenu(m_selectButton->menu(), m_vst2->vstPlugin(),
		m_lastMenuIndex, this, [this](int index)
		{
			m_lastMenuIndex = index;
			if (m_vst2 != nullptr) { m_vst2->setProgram(index); }
			refresh();
		});
}

void Vst2PresetBar::updateElidedSummary()
{
	if (m_summaryLabel == nullptr) { return; }
	const int avail = m_summaryLabel->width();
	if (avail > 0)
	{
		const QFontMetrics fm(m_summaryLabel->font());
		m_summaryLabel->setText(fm.elidedText(m_fullSummary, Qt::ElideRight, avail));
	}
	else
	{
		m_summaryLabel->setText(m_fullSummary);
	}
}

} // namespace gui

} // namespace mxm
