/*
 * Lv2PortBufferTest.cpp - planar host-buffer copies for LV2 audio ports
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
 * You should have received a copy of the GNU General Public License along
 * with this program (see COPYING); if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
 *
 */

#include <QtTest>

#include <array>

#include "mxmconfig.h"

#ifdef MXM_HAVE_LV2
#include "Lv2Ports.h"

using namespace mxm;

namespace
{

constexpr f_cnt_t kFrames = 8;

} // namespace

class Lv2PortBufferTest : public QObject
{
	Q_OBJECT

private slots:
	//! One host channel block is copied; unused tails are silenced.
	void CopyFromCoreCopiesAndZeroesTail()
	{
		std::array<float, kFrames> host{};
		host.fill(2.0f);

		Lv2Ports::Audio port(kFrames, false);
		port.copyBuffersFromCore(host.data(), 4);

		std::array<float, kFrames> out{};
		port.copyBuffersToCore(out.data(), kFrames);
		for (f_cnt_t frame = 0; frame < 4; ++frame)
		{
			QCOMPARE(out[frame], 2.0f);
		}
		for (f_cnt_t frame = 4; frame < kFrames; ++frame)
		{
			QCOMPARE(out[frame], 0.0f);
		}
	}

	//! A missing source channel silences the whole block.
	void NullSourceSilences()
	{
		std::array<float, kFrames> host{};
		host.fill(0.5f);

		Lv2Ports::Audio port(kFrames, false);
		port.copyBuffersFromCore(host.data(), kFrames);
		port.copyBuffersFromCore(nullptr, kFrames);

		std::array<float, kFrames> out{};
		port.copyBuffersToCore(out.data(), kFrames);
		for (float sample : out)
		{
			QCOMPARE(sample, 0.0f);
		}
	}

	//! Two mono instances keep their stereo bus channels independent.
	void TwoMonoInstancesKeepChannelsIndependent()
	{
		std::array<float, kFrames> left{};
		std::array<float, kFrames> right{};
		left.fill(0.25f);
		right.fill(0.75f);

		Lv2Ports::Audio leftInstance(kFrames, false);
		Lv2Ports::Audio rightInstance(kFrames, false);
		leftInstance.copyBuffersFromCore(left.data(), kFrames);
		rightInstance.copyBuffersFromCore(right.data(), kFrames);

		std::array<float, kFrames> outputLeft{};
		std::array<float, kFrames> outputRight{};
		leftInstance.copyBuffersToCore(outputLeft.data(), kFrames);
		rightInstance.copyBuffersToCore(outputRight.data(), kFrames);

		for (f_cnt_t frame = 0; frame < kFrames; ++frame)
		{
			QCOMPARE(outputLeft[frame], 0.25f);
			QCOMPARE(outputRight[frame], 0.75f);
		}
	}

	//! Silence clears only the current block.
	void SilenceClearsTheBlock()
	{
		std::array<float, kFrames> host{};
		host.fill(0.5f);

		Lv2Ports::Audio port(kFrames, false);
		port.copyBuffersFromCore(host.data(), kFrames);
		port.silence(3);

		std::array<float, kFrames> out{};
		port.copyBuffersToCore(out.data(), kFrames);
		for (f_cnt_t frame = 0; frame < 3; ++frame)
		{
			QCOMPARE(out[frame], 0.0f);
		}
		for (f_cnt_t frame = 3; frame < kFrames; ++frame)
		{
			QCOMPARE(out[frame], 0.5f);
		}
	}
};

QTEST_GUILESS_MAIN(Lv2PortBufferTest)
#include "Lv2PortBufferTest.moc"

#else

int main()
{
	return 0;
}

#endif // MXM_HAVE_LV2
