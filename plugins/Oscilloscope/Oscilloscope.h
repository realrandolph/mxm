/*
 * Oscilloscope.h - Oscilloscope effect to preview the incoming waveform
 *
 * Copyright (c) 2025 Keratin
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

#ifndef MXM_OSCILLOSCOPE_H
#define MXM_OSCILLOSCOPE_H

#include "Effect.h"
#include "OscilloscopeControls.h"
#include "LocklessRingBuffer.h"

namespace mxm
{

class Oscilloscope : public StereoEffectAdapter
{
public:
	Oscilloscope(Model* parent, const Descriptor::SubPluginFeatures::Key* key);

	ProcessStatus processStereo(SampleFrame* buf, const f_cnt_t frames) override;

	EffectControls* controls() override { return &m_controls; }

	//! Ring buffer size for the data being transfered from the audio thread to the gui thread
	//! This is not the history length! The actual size of the history buffer is defined in OscilloscopeGraph.h
	static constexpr int InputBufferSize = 4096 * 4;

	LocklessRingBuffer<SampleFrame>& inputBuffer() { return m_inputBuffer; }

private:
	OscilloscopeControls m_controls;

	LocklessRingBuffer<SampleFrame> m_inputBuffer;

	friend class OscilloscopeControls;
};

} // namespace mxm

#endif // MXM_OSCILLOSCOPE_H
