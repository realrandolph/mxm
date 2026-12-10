/*
 * Metronome.cpp
 *
 * Copyright (c) 2024 saker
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

#include "Metronome.h"

#include <algorithm>

#include "Engine.h"
#include "SamplePlayHandle.h"

namespace mxm {
void Metronome::processTick(int currentTick, int ticksPerBar, int beatsPerBar, size_t bufferOffset, bool force)
{
	const auto ticksPerBeat = std::max(1, ticksPerBar / std::max(1, beatsPerBar));
	if (currentTick % ticksPerBeat != 0 || (!m_active && !force)) { return; }

	const auto handle = currentTick % ticksPerBar == 0 ? new SamplePlayHandle("misc/metronome02.ogg")
													   : new SamplePlayHandle("misc/metronome01.ogg");
	handle->setOffset(bufferOffset);
	Engine::audioEngine()->addPlayHandle(handle);
}


void Metronome::processCountInCue(bool recordingStart, size_t bufferOffset)
{
	auto* handle = new SamplePlayHandle(recordingStart ? "misc/electric_ping01.ogg" : "misc/dong02.ogg");
	handle->setOffset(bufferOffset);
	Engine::audioEngine()->addPlayHandle(handle);
}
} // namespace mxm
