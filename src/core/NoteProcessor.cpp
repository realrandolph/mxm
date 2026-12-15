/*
 * NoteProcessor.cpp - Shared core note processing & transform service (#17 / #20)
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

#include "NoteProcessor.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <random>

namespace mxm
{

void NoteProcessor::quantize(NoteVector& notes, const QuantizeOptions& opts)
{
	const int grid = std::max(1, opts.gridTicks);
	const float strength = std::clamp(opts.strength, 0.0f, 1.0f);
	const float swing = std::clamp(opts.swing, -0.5f, 0.5f);
	if (strength <= 0.0f) { return; }

	for (Note* note : notes)
	{
		if (!note) { continue; }

		if (opts.quantizeStart)
		{
			const double origPos = static_cast<double>(note->pos().getTicks());
			const long long gridIndex = std::llround(origPos / static_cast<double>(grid));
			double targetPos = static_cast<double>(gridIndex * grid);
			if ((std::llabs(gridIndex) % 2) == 1 && swing != 0.0f)
			{
				targetPos += static_cast<double>(swing) * static_cast<double>(grid);
			}
			const tick_t blended = std::max<tick_t>(
				0, static_cast<tick_t>(std::llround(origPos + (targetPos - origPos) * strength)));
			note->setPos(TimePos(blended));
		}

		if (opts.quantizeLength && note->length() > 0)
		{
			const double origLen = static_cast<double>(note->length().getTicks());
			const long long gridUnits = std::max<long long>(1, std::llround(origLen / static_cast<double>(grid)));
			const double targetLen = static_cast<double>(gridUnits * grid);
			const tick_t blendedLen = std::max<tick_t>(
				1, static_cast<tick_t>(std::llround(origLen + (targetLen - origLen) * strength)));
			note->setLength(TimePos(blendedLen));
		}
	}
}

void NoteProcessor::humanize(NoteVector& notes, const HumanizeOptions& opts)
{
	if (notes.empty()) { return; }

	std::mt19937 rng(opts.seed);
	std::uniform_int_distribution<int> timeDist(-std::abs(opts.maxTimingTicks), std::abs(opts.maxTimingTicks));
	std::uniform_int_distribution<int> velDist(-std::abs(opts.maxVelocityDelta), std::abs(opts.maxVelocityDelta));

	NoteVector ordered = notes;
	std::sort(ordered.begin(), ordered.end(), Note::lessThan);

	for (Note* note : ordered)
	{
		if (!note) { continue; }
		if (opts.maxTimingTicks != 0)
		{
			const tick_t shifted = std::max<tick_t>(0, note->pos().getTicks() + timeDist(rng));
			note->setPos(TimePos(shifted));
		}
		if (opts.maxVelocityDelta != 0)
		{
			const int v = std::clamp(
				static_cast<int>(note->getVolume()) + velDist(rng),
				static_cast<int>(MinVolume),
				static_cast<int>(MaxVolume));
			note->setVolume(static_cast<volume_t>(v));
		}
	}
}

void NoteProcessor::applyArticulation(
	NoteVector& notes, ArticulationMode mode, float factor, int gapTicks)
{
	if (notes.empty()) { return; }

	NoteVector ordered = notes;
	ordered.erase(std::remove(ordered.begin(), ordered.end(), nullptr), ordered.end());
	std::sort(ordered.begin(), ordered.end(), Note::lessThan);
	if (ordered.empty()) { return; }

	switch (mode)
	{
	case ArticulationMode::Staccato:
	case ArticulationMode::ScaleLength:
	{
		const float clampedFactor = std::clamp(factor, 0.05f, 4.0f);
		for (Note* note : ordered)
		{
			if (note->length() <= 0) { continue; }
			const tick_t newLen = std::max<tick_t>(
				1, static_cast<tick_t>(std::llround(static_cast<double>(note->length().getTicks()) * clampedFactor)));
			note->setLength(TimePos(newLen));
		}
		break;
	}
	case ArticulationMode::Legato:
	{
		const int gap = std::max(0, gapTicks);
		for (std::size_t i = 0; i < ordered.size(); ++i)
		{
			Note* cur = ordered[i];
			if (cur->length() <= 0) { continue; }
			// Find the next note starting strictly after cur->pos().
			for (std::size_t j = i + 1; j < ordered.size(); ++j)
			{
				const tick_t nextStart = ordered[j]->pos().getTicks();
				if (nextStart > cur->pos().getTicks())
				{
					const tick_t targetLen = std::max<tick_t>(1, nextStart - cur->pos().getTicks() - gap);
					cur->setLength(TimePos(targetLen));
					break;
				}
			}
		}
		break;
	}
	case ArticulationMode::TrimOverlaps:
	{
		const int gap = std::max(0, gapTicks);
		for (std::size_t i = 0; i < ordered.size(); ++i)
		{
			Note* cur = ordered[i];
			if (cur->length() <= 0) { continue; }
			const tick_t curEnd = cur->pos().getTicks() + cur->length().getTicks();
			for (std::size_t j = i + 1; j < ordered.size(); ++j)
			{
				const tick_t nextStart = ordered[j]->pos().getTicks();
				if (nextStart > cur->pos().getTicks() && nextStart - gap < curEnd)
				{
					const tick_t trimmed = std::max<tick_t>(1, nextStart - cur->pos().getTicks() - gap);
					cur->setLength(TimePos(trimmed));
					break;
				}
			}
		}
		break;
	}
	}
}

void NoteProcessor::transformVelocity(NoteVector& notes, const VelocityTransformOptions& opts)
{
	if (notes.empty()) { return; }

	NoteVector ordered = notes;
	ordered.erase(std::remove(ordered.begin(), ordered.end(), nullptr), ordered.end());
	std::sort(ordered.begin(), ordered.end(), Note::lessThan);
	if (ordered.empty()) { return; }

	const tick_t minTick = ordered.front()->pos().getTicks();
	const tick_t maxTick = ordered.back()->pos().getTicks();
	const double span = static_cast<double>(maxTick - minTick);

	double meanVol = 0.0;
	for (const Note* n : ordered) { meanVol += static_cast<double>(n->getVolume()); }
	meanVol /= static_cast<double>(ordered.size());

	for (std::size_t i = 0; i < ordered.size(); ++i)
	{
		Note* note = ordered[i];
		double target = static_cast<double>(note->getVolume());

		switch (opts.mode)
		{
		case VelocityTransformOptions::Mode::Ramp:
		{
			const double t = span > 0.0
				? static_cast<double>(note->pos().getTicks() - minTick) / span
				: (ordered.size() > 1 ? static_cast<double>(i) / static_cast<double>(ordered.size() - 1) : 0.0);
			target = static_cast<double>(opts.startVolume)
				+ (static_cast<double>(opts.endVolume) - static_cast<double>(opts.startVolume)) * t;
			break;
		}
		case VelocityTransformOptions::Mode::Scale:
			target = static_cast<double>(note->getVolume()) * static_cast<double>(opts.factor);
			break;
		case VelocityTransformOptions::Mode::Compress:
		{
			const double ratio = std::clamp(static_cast<double>(opts.factor), 0.0, 1.0);
			target = meanVol + (static_cast<double>(note->getVolume()) - meanVol) * ratio;
			target = std::clamp(target, static_cast<double>(opts.minVolume), static_cast<double>(opts.maxVolume));
			break;
		}
		case VelocityTransformOptions::Mode::Fixed:
			target = static_cast<double>(opts.startVolume);
			break;
		}

		const int clamped = std::clamp(
			static_cast<int>(std::llround(target)),
			static_cast<int>(MinVolume),
			static_cast<int>(MaxVolume));
		note->setVolume(static_cast<volume_t>(clamped));
	}
}

int NoteProcessor::snapKeyToScale(
	int key, int rootKeyMod12, const std::vector<int>& scaleIntervals, int octaveSize)
{
	if (scaleIntervals.empty() || octaveSize <= 0)
	{
		return std::clamp(key, 0, NumKeys - 1);
	}

	const int clampedKey = std::clamp(key, 0, NumKeys - 1);
	const int root = ((rootKeyMod12 % octaveSize) + octaveSize) % octaveSize;

	auto isInScale = [&](int candidate) -> bool
	{
		const int rel = (((candidate - root) % octaveSize) + octaveSize) % octaveSize;
		return std::find(scaleIntervals.begin(), scaleIntervals.end(), rel) != scaleIntervals.end();
	};

	if (isInScale(clampedKey)) { return clampedKey; }

	int bestKey = clampedKey;
	int bestDist = std::numeric_limits<int>::max();
	for (int delta = 1; delta <= octaveSize; ++delta)
	{
		const int down = clampedKey - delta;
		const int up = clampedKey + delta;
		if (down >= 0 && isInScale(down) && delta < bestDist)
		{
			bestKey = down;
			bestDist = delta;
		}
		if (up < NumKeys && isInScale(up) && delta < bestDist)
		{
			bestKey = up;
			bestDist = delta;
		}
		if (bestDist <= delta) { break; }
	}
	return bestKey;
}

void NoteProcessor::snapToScale(
	NoteVector& notes, int rootKeyMod12, const std::vector<int>& scaleIntervals, int octaveSize)
{
	if (scaleIntervals.empty()) { return; }
	for (Note* note : notes)
	{
		if (!note) { continue; }
		note->setKey(snapKeyToScale(note->key(), rootKeyMod12, scaleIntervals, octaveSize));
	}
}

void NoteProcessor::invertPitch(NoteVector& notes, std::optional<int> pivotKey)
{
	if (notes.empty()) { return; }

	double pivot = 0.0;
	if (pivotKey.has_value())
	{
		pivot = static_cast<double>(*pivotKey);
	}
	else
	{
		int minKey = NumKeys;
		int maxKey = -1;
		for (const Note* n : notes)
		{
			if (!n) { continue; }
			minKey = std::min(minKey, n->key());
			maxKey = std::max(maxKey, n->key());
		}
		if (maxKey < 0) { return; }
		pivot = 0.5 * static_cast<double>(minKey + maxKey);
	}

	for (Note* note : notes)
	{
		if (!note) { continue; }
		const int inverted = static_cast<int>(std::llround(2.0 * pivot - static_cast<double>(note->key())));
		note->setKey(std::clamp(inverted, 0, NumKeys - 1));
	}
}

} // namespace mxm
