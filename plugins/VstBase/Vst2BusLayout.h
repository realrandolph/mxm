/*
 * Vst2BusLayout.h - VST2 flat I/O channel grouping for the plugin bridge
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

#ifndef MXM_VST2_BUS_LAYOUT_H
#define MXM_VST2_BUS_LAYOUT_H

#include <algorithm>
#include <vector>

#include <QString>
#include <QStringList>

#include "AudioChannelLayout.h"
#include "MxmBridge.h"

namespace mxm::vst2
{

/**
 * One VST2 bus in the flat channel list.
 *
 * VST2 only describes a single flat input and output channel list, so the
 * adapter exposes the conventional first pair as the main bus and groups the
 * remaining channels into stereo auxiliary buses. This preserves multi-output
 * instruments and sidechain-capable effects without inventing bus metadata
 * that the VST2 ABI does not carry.
 */
struct BusLayout
{
	bridge::AudioBusInfo info;
	int offset = 0;
};

inline auto makeLayout(int channels) -> AudioChannelLayout
{
	return channels == 1 ? AudioChannelLayout::mono() : AudioChannelLayout::stereo();
}

inline auto buildBuses(int channels, bridge::BusDirection direction)
	-> std::vector<BusLayout>
{
	std::vector<BusLayout> buses;
	if (channels <= 0) { return buses; }

	const bool input = direction == bridge::BusDirection::Input;
	const QString prefix = input ? QStringLiteral("input") : QStringLiteral("output");
	const QString label = input ? QStringLiteral("Input") : QStringLiteral("Output");

	const int mainChannels = std::min(channels, 2);
	BusLayout main;
	main.info.index = 0;
	main.info.name = QStringLiteral("Main %1").arg(label);
	main.info.channels = mainChannels;
	main.info.isMain = true;
	main.info.id = prefix + QStringLiteral(":main");
	main.info.layout = makeLayout(mainChannels);
	main.offset = 0;
	buses.push_back(main);

	int offset = mainChannels;
	int aux = 0;
	while (offset < channels)
	{
		const int auxChannels = std::min(channels - offset, 2);
		BusLayout bus;
		bus.info.index = static_cast<int32_t>(buses.size());
		bus.info.name = QStringLiteral("Aux %1 %2").arg(label).arg(++aux);
		bus.info.channels = auxChannels;
		bus.info.isMain = false;
		bus.info.id = prefix + QStringLiteral(":aux:") + QString::number(aux - 1);
		bus.info.layout = makeLayout(auxChannels);
		bus.offset = offset;
		buses.push_back(bus);
		offset += auxChannels;
	}
	return buses;
}

//! Explains the bus grouping the flat VST2 ABI forces on multi-I/O plugins.
inline auto busLimitations(int inputChannels, int outputChannels) -> QStringList
{
	QStringList limitations;
	if (inputChannels > 2 || outputChannels > 2)
	{
		limitations << QStringLiteral(
			"VST2 reports a flat audio channel list. Channels after the main "
			"stereo pair are exposed as stereo auxiliary buses.");
	}
	if (inputChannels % 2 != 0 && inputChannels > 1)
	{
		limitations << QStringLiteral("The last VST2 input auxiliary bus is mono.");
	}
	if (outputChannels % 2 != 0 && outputChannels > 1)
	{
		limitations << QStringLiteral("The last VST2 output auxiliary bus is mono.");
	}
	return limitations;
}

} // namespace mxm::vst2

#endif // MXM_VST2_BUS_LAYOUT_H
