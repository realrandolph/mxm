/*
 * NoteProcessor.h - Shared core note processing & transform service (#17 / #20)
 *
 * Copyright (c) 2026 MXM contributors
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
 */

#ifndef MXM_NOTE_PROCESSOR_H
#define MXM_NOTE_PROCESSOR_H

#include <cstdint>
#include <optional>
#include <vector>

#include "Note.h"
#include "mxm_export.h"

namespace mxm
{

//! Pure core note-processing operations shared by Piano Roll (#17), MIDI/groove
//! workflows (#20), and headless automation/tests. All operations mutate the
//! supplied NoteVector in-place without owning a separate note store.
class MXM_EXPORT NoteProcessor
{
public:
	struct QuantizeOptions
	{
		int gridTicks = 12;          //!< quantization grid spacing in ticks (> 0)
		float strength = 1.0f;       //!< 0.0 (no change) .. 1.0 (full snap)
		float swing = 0.0f;          //!< -0.5 .. +0.5 fraction of grid applied to odd subdivisions
		bool quantizeStart = true;
		bool quantizeLength = false;
	};

	struct HumanizeOptions
	{
		int maxTimingTicks = 8;      //!< +/- timing jitter in ticks
		int maxVelocityDelta = 12;   //!< +/- velocity delta
		std::uint32_t seed = 1;      //!< deterministic PRNG seed
	};

	enum class ArticulationMode
	{
		Legato,
		Staccato,
		TrimOverlaps,
		ScaleLength
	};

	struct VelocityTransformOptions
	{
		enum class Mode
		{
			Ramp,
			Scale,
			Compress,
			Fixed
		};

		Mode mode = Mode::Ramp;
		volume_t startVolume = 60;
		volume_t endVolume = 120;
		float factor = 1.0f;         //!< multiplier for Scale or ratio (0..1) for Compress
		volume_t minVolume = MinVolume;
		volume_t maxVolume = MaxVolume;
	};

	//! Quantizes note positions and/or lengths with configurable strength and swing.
	static void quantize(NoteVector& notes, const QuantizeOptions& opts);

	//! Applies deterministic seeded timing and velocity humanization.
	static void humanize(NoteVector& notes, const HumanizeOptions& opts);

	//! Applies legato, staccato, overlap trim, or length scaling articulation.
	static void applyArticulation(
		NoteVector& notes, ArticulationMode mode, float factor = 0.5f, int gapTicks = 0);

	//! Applies linear ramp, multiplicative scale, dynamic compression, or fixed velocity.
	static void transformVelocity(NoteVector& notes, const VelocityTransformOptions& opts);

	//! Snaps a single MIDI key (0..NumKeys-1) to the nearest scale degree.
	static int snapKeyToScale(
		int key, int rootKeyMod12, const std::vector<int>& scaleIntervals, int octaveSize = KeysPerOctave);

	//! Snaps every note in @p notes to the nearest pitch in the given scale.
	static void snapToScale(
		NoteVector& notes, int rootKeyMod12, const std::vector<int>& scaleIntervals, int octaveSize = KeysPerOctave);

	//! Mirrors pitches around @p pivotKey (or the mean pitch of @p notes if omitted).
	static void invertPitch(NoteVector& notes, std::optional<int> pivotKey = std::nullopt);
};

} // namespace mxm

#endif // MXM_NOTE_PROCESSOR_H
