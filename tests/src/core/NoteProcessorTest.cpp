/*
 * NoteProcessorTest.cpp - Unit tests for shared NoteProcessor (#17 / #20)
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

#include <memory>
#include <vector>

#include <QtTest>

#include "NoteProcessor.h"

using namespace mxm;

class NoteProcessorTest : public QObject
{
	Q_OBJECT

private slots:
	void quantizeWithStrengthAndSwing()
	{
		Note n1(TimePos(20), TimePos(4), 60, 100);
		Note n2(TimePos(20), TimePos(14), 62, 100);
		NoteVector notes = { &n1, &n2 };

		NoteProcessor::QuantizeOptions opts;
		opts.gridTicks = 12;
		opts.strength = 0.5f;
		opts.swing = 0.25f;
		opts.quantizeStart = true;
		opts.quantizeLength = true;

		NoteProcessor::quantize(notes, opts);

		// n1: pos 4 -> grid 0, 50% strength -> 2; len 20 -> grid 24, 50% -> 22
		QCOMPARE(n1.pos().getTicks(), 2);
		QCOMPARE(n1.length().getTicks(), 22);

		// n2: pos 14 -> grid index 1 (odd) -> 12 + 0.25*12 = 15, 50% between 14 and 15 -> 15
		QCOMPARE(n2.pos().getTicks(), 15);
	}

	void humanizeIsDeterministicAndBounded()
	{
		Note a1(TimePos(24), TimePos(48), 60, 100);
		Note a2(TimePos(24), TimePos(96), 64, 100);
		Note b1(TimePos(24), TimePos(48), 60, 100);
		Note b2(TimePos(24), TimePos(96), 64, 100);

		NoteVector va = { &a1, &a2 };
		NoteVector vb = { &b1, &b2 };

		NoteProcessor::HumanizeOptions opts{6, 15, 42};
		NoteProcessor::humanize(va, opts);
		NoteProcessor::humanize(vb, opts);

		QCOMPARE(a1.pos().getTicks(), b1.pos().getTicks());
		QCOMPARE(a2.pos().getTicks(), b2.pos().getTicks());
		QCOMPARE(a1.getVolume(), b1.getVolume());
		QVERIFY(std::abs(a1.pos().getTicks() - 48) <= 6);
		QVERIFY(std::abs(a1.getVolume() - 100) <= 15);
	}

	void articulationLegatoStaccatoAndTrimOverlaps()
	{
		Note n1(TimePos(12), TimePos(0), 60, 100);
		Note n2(TimePos(48), TimePos(48), 64, 100);
		Note n3(TimePos(24), TimePos(72), 67, 100);
		NoteVector notes = { &n1, &n2, &n3 };

		NoteProcessor::applyArticulation(notes, NoteProcessor::ArticulationMode::Legato, 1.0f, 0);
		QCOMPARE(n1.length().getTicks(), 48);
		QCOMPARE(n2.length().getTicks(), 24);

		NoteProcessor::applyArticulation(notes, NoteProcessor::ArticulationMode::Staccato, 0.5f, 0);
		QCOMPARE(n1.length().getTicks(), 24);
		QCOMPARE(n2.length().getTicks(), 12);

		n1.setLength(TimePos(60)); // overlaps n2 at 48
		NoteProcessor::applyArticulation(notes, NoteProcessor::ArticulationMode::TrimOverlaps, 1.0f, 2);
		QCOMPARE(n1.length().getTicks(), 46);
	}

	void articulationUsesNextDistinctOnsetAndGap()
	{
		Note a(TimePos(12), TimePos(0), 60, 100);
		Note b(TimePos(12), TimePos(0), 64, 100);
		Note c(TimePos(24), TimePos(48), 67, 100);
		NoteVector notes = { &c, &a, &b };

		NoteProcessor::applyArticulation(notes, NoteProcessor::ArticulationMode::Legato, 1.0f, 4);
		QCOMPARE(a.length().getTicks(), 44);
		QCOMPARE(b.length().getTicks(), 44);
		QCOMPARE(c.length().getTicks(), 24);

		b.setLength(TimePos(4));
		a.setLength(TimePos(60));
		NoteProcessor::applyArticulation(notes, NoteProcessor::ArticulationMode::TrimOverlaps, 1.0f, 0);
		QCOMPARE(a.length().getTicks(), 48);
		QCOMPARE(b.length().getTicks(), 4);
	}

	void velocityRampScaleCompressAndScaleSnapInvert()
	{
		Note n1(TimePos(24), TimePos(0), 61, 80);   // C#4 (out of C major)
		Note n2(TimePos(24), TimePos(48), 63, 100); // D#4 (out of C major)
		Note n3(TimePos(24), TimePos(96), 67, 120); // G4 (in C major)
		NoteVector notes = { &n1, &n2, &n3 };

		// Velocity ramp 50 -> 150
		NoteProcessor::VelocityTransformOptions ramp;
		ramp.mode = NoteProcessor::VelocityTransformOptions::Mode::Ramp;
		ramp.startVolume = 50;
		ramp.endVolume = 150;
		NoteProcessor::transformVelocity(notes, ramp);
		QCOMPARE(n1.getVolume(), 50);
		QCOMPARE(n2.getVolume(), 100);
		QCOMPARE(n3.getVolume(), 150);

		// Snap to C major (0, 2, 4, 5, 7, 9, 11)
		const std::vector<int> cMajor = {0, 2, 4, 5, 7, 9, 11};
		NoteProcessor::snapToScale(notes, 0, cMajor);
		QCOMPARE(n1.key(), 60); // snapped C#4 -> C4
		QCOMPARE(n2.key(), 62); // snapped D#4 -> D4
		QCOMPARE(n3.key(), 67); // G4 unchanged

		// Invert pitches around mean (60..67 -> pivot 63.5)
		NoteProcessor::invertPitch(notes);
		QCOMPARE(n1.key(), 67);
		QCOMPARE(n2.key(), 65);
		QCOMPARE(n3.key(), 60);
	}
};

QTEST_GUILESS_MAIN(NoteProcessorTest)
#include "NoteProcessorTest.moc"
