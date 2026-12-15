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
#include <QMenu>
#include <QStringList>

#include "embed.h"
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

} // namespace mxm
