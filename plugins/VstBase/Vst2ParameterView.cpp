/*
 * Vst2ParameterView.cpp - generic host controls for VST2 parameters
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
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QPushButton>
#include <QScrollArea>
#include <QStringList>
#include <QVBoxLayout>

#include "embed.h"
#include "Knob.h"
#include "MxmPluginBridge.h"
#include "Vst2Plugin.h"
#include "VstPlugin.h"

namespace mxm
{

void populateVst2ProgramMenu(QMenu* menu, VstPlugin* plugin, int currentIndex,
	QObject* parent, std::function<void(int)> onSelect)
{
	if (menu == nullptr || plugin == nullptr) { return; }

	plugin->loadProgramNames();
	const QStringList programs = plugin->allProgramNames().split(QLatin1Char('|'));
	menu->clear();

	for (int i = 0; i < programs.size(); ++i)
	{
		auto* action = new QAction(parent);
		action->setText(QStringLiteral("%1. %2").arg(i + 1).arg(programs.at(i)));
		action->setIcon(embed::getIconPixmap(
			i == currentIndex ? "sample_file" : "edit_copy", 16, 16));
		QObject::connect(action, &QAction::triggered, parent, [onSelect, i]
		{
			if (onSelect) { onSelect(i); }
		});
		menu->addAction(action);
	}
}

Vst2ParameterView::Vst2ParameterView(MxmPluginBridge* bridge, QWidget* parent)
	: QDialog(parent)
{
	setWindowTitle(bridge && bridge->plugin()
		? bridge->plugin()->name() : tr("Plugin parameters"));
	resize(900, 400);
	setAttribute(Qt::WA_DeleteOnClose, true);

	auto* layout = new QVBoxLayout(this);
	auto* scroll = new QScrollArea(this);
	scroll->setWidgetResizable(true);
	auto* content = new QWidget(scroll);
	auto* grid = new QGridLayout(content);

	const int count = bridge ? bridge->parameterModelCount() : 0;
	if (count == 0)
	{
		grid->addWidget(new QLabel(tr("This plugin exposes no automatable parameters."), content),
			0, 0);
	}
	constexpr int columns = 10;
	for (int index = 0; index < count; ++index)
	{
		const QString name = bridge->parameterName(index);
		auto* knob = new gui::Knob(gui::KnobType::Bright26, name, content);
		knob->setModel(bridge->parameterModel(index));
		knob->setHintText(name, QString{});
		grid->addWidget(knob, index / columns, index % columns, Qt::AlignCenter);
	}

	scroll->setWidget(content);
	layout->addWidget(scroll);

	auto* buttons = new QHBoxLayout;
	auto* sync = new QPushButton(tr("Sync from plugin"), this);
	QObject::connect(sync, &QPushButton::clicked, this, [bridge]
	{
		if (bridge == nullptr) { return; }
		if (auto* plugin = dynamic_cast<Vst2Plugin*>(bridge->plugin()))
		{
			plugin->syncParameters();
		}
	});
	buttons->addWidget(sync);
	buttons->addStretch();
	auto* close = new QPushButton(tr("Close"), this);
	QObject::connect(close, &QPushButton::clicked, this, &QDialog::close);
	buttons->addWidget(close);
	layout->addLayout(buttons);
}

} // namespace mxm
