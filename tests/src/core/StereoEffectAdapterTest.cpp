/*
 * StereoEffectAdapterTest.cpp - channel-aware host-side stereo effect adapter
 *
 * Copyright (c) 2026 MXM contributors
 *
 * This file is part of MXM (Musica ex Machina), a fork of LMMS - https://lmms.io
 *
 * This program is free software; you can redistribute it and/or
 * modify it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or (at your
 * option) any later version.
 *
 * This program is distributed in the hope that it will be useful, but
 * WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY
 * or FITNESS FOR A PARTICULAR PURPOSE.  See the GNU General Public License
 * for more details.
 *
 * You should have received a copy of the GNU General Public License along
 * with this program; if not, write to the Free Software Foundation, Inc.,
 * 51 Franklin Street, Fifth Floor, Boston, MA 02110-1301 USA.
 */

#include <QDomDocument>
#include <QtTest>

#include <array>
#include <cmath>
#include <cstddef>

#include "AudioChannelBuffer.h"
#include "Effect.h"
#include "EffectControls.h"
#include "Engine.h"

using namespace mxm;

namespace
{

const Plugin::Descriptor stereoAdapterTestDescriptor{
	"stereoadaptertest", "Stereo adapter test", "Stereo adapter test effect",
	"MXM", 0x0100, Plugin::Type::Effect, nullptr, ""};

class StereoAdapterTestControls : public EffectControls
{
public:
	explicit StereoAdapterTestControls(Effect* effect) : EffectControls(effect) {}
	int controlCount() override { return 0; }
	gui::EffectControlDialog* createView() override { return nullptr; }
	QString nodeName() const override { return QStringLiteral("stereo-adapter-test-controls"); }
	void saveSettings(QDomDocument&, QDomElement&) override {}
	void loadSettings(const QDomElement&) override {}
};

//! Doubles the left input and triples the right input, so channel mix-ups are visible.
class StereoAdapterTestEffect : public StereoEffectAdapter
{
public:
	StereoAdapterTestEffect()
		: StereoEffectAdapter(&stereoAdapterTestDescriptor, nullptr, nullptr)
	{}

	EffectControls* controls() override { return &m_controls; }

	auto writtenChannels(const AudioChannelLayout& layout) const -> AudioBuffer::ChannelFlags
	{
		return processedChannels(layout);
	}

protected:
	ProcessStatus processStereo(SampleFrame* buf, const f_cnt_t frames) override
	{
		for (f_cnt_t frame = 0; frame < frames; ++frame)
		{
			buf[frame].left() *= 2.0f;
			buf[frame].right() *= 3.0f;
		}
		return ProcessStatus::ContinueIfNotQuiet;
	}

private:
	StereoAdapterTestControls m_controls{this};
};

auto isClose(float actual, float expected) -> bool
{
	return std::abs(actual - expected) <= 1e-5f;
}

void seed(AudioBuffer& buffer, ch_cnt_t channels, f_cnt_t frames)
{
	for (ch_cnt_t channel = 0; channel < channels; ++channel)
	{
		for (f_cnt_t frame = 0; frame < frames; ++frame)
		{
			buffer.buffer(channel)[frame] =
				0.1f * static_cast<float>(channel + 1) + 0.01f * static_cast<float>(frame);
		}
	}
	buffer.updateAllSilenceFlags();
}

} // namespace

class StereoEffectAdapterTest : public QObject
{
	Q_OBJECT

private slots:
	void initTestCase()
	{
		Engine::init(true);
		QVERIFY(Engine::audioEngine() != nullptr);
	}

	void cleanupTestCase() { Engine::destroy(); }

	//! A stereo effect runs only on the front pair of a surround block.
	void ProcessesFrontPairAndLeavesSurroundUntouched()
	{
		const auto layout = AudioChannelLayout::surround51();
		const f_cnt_t frames = 4;
		auto buffer = createChannelBuffer(frames, layout);
		seed(*buffer, layout.channels(), frames);

		std::array<std::array<float, 4>, 6> before{};
		for (ch_cnt_t channel = 0; channel < layout.channels(); ++channel)
		{
			for (f_cnt_t frame = 0; frame < frames; ++frame)
			{
				before[channel][frame] = buffer->buffer(channel)[frame];
			}
		}

		StereoAdapterTestEffect effect;
		QVERIFY(effect.processAudioBuffer(*buffer, layout));

		for (f_cnt_t frame = 0; frame < frames; ++frame)
		{
			QVERIFY(isClose(buffer->buffer(0)[frame], 2.0f * before[0][frame]));
			QVERIFY(isClose(buffer->buffer(1)[frame], 3.0f * before[1][frame]));
		}
		for (ch_cnt_t channel = 2; channel < layout.channels(); ++channel)
		{
			for (f_cnt_t frame = 0; frame < frames; ++frame)
			{
				QCOMPARE(buffer->buffer(channel)[frame], before[channel][frame]);
			}
		}
	}

	//! The front pair follows the layout's speaker roles, not fixed indices.
	void UsesLayoutRolesForTheFrontPair()
	{
		auto roles = AudioChannelLayout::rolesFor(6);
		roles[2] = SpeakerRole::FrontLeft;
		roles[4] = SpeakerRole::FrontRight;
		roles[0] = SpeakerRole::Unknown;
		roles[1] = SpeakerRole::Unknown;
		roles[3] = SpeakerRole::Unknown;
		roles[5] = SpeakerRole::Unknown;
		const AudioChannelLayout layout{6, roles};

		const f_cnt_t frames = 2;
		auto buffer = createChannelBuffer(frames, layout);
		seed(*buffer, layout.channels(), frames);
		const auto original = buffer->buffer(0)[0];

		StereoAdapterTestEffect effect;
		const auto channels = effect.writtenChannels(layout);
		QVERIFY(channels.test(2));
		QVERIFY(channels.test(4));
		QCOMPARE(channels.count(), size_t{2});

		QVERIFY(effect.processAudioBuffer(*buffer, layout));
		QVERIFY(isClose(buffer->buffer(2)[0], 2.0f * (0.3f)));
		QVERIFY(isClose(buffer->buffer(4)[0], 3.0f * (0.5f)));
		QVERIFY(isClose(buffer->buffer(0)[0], original));
		QVERIFY(isClose(buffer->buffer(1)[0], 0.2f));
		QVERIFY(isClose(buffer->buffer(3)[0], 0.4f));
		QVERIFY(isClose(buffer->buffer(5)[0], 0.6f));
	}

	//! Mono keeps the duplicated physical pair, matching the existing host path.
	void MonoProcessesThePhysicalPair()
	{
		const auto layout = AudioChannelLayout::mono();
		const f_cnt_t frames = 2;
		auto buffer = createChannelBuffer(frames, layout);
		for (f_cnt_t frame = 0; frame < frames; ++frame)
		{
			buffer->buffer(0)[frame] = 1.0f;
			buffer->buffer(1)[frame] = 2.0f;
		}
		buffer->updateAllSilenceFlags();

		StereoAdapterTestEffect effect;
		const auto channels = effect.writtenChannels(layout);
		QVERIFY(channels.test(0));
		QVERIFY(channels.test(1));

		QVERIFY(effect.processAudioBuffer(*buffer, layout));
		for (f_cnt_t frame = 0; frame < frames; ++frame)
		{
			QVERIFY(isClose(buffer->buffer(0)[frame], 2.0f));
			QVERIFY(isClose(buffer->buffer(1)[frame], 6.0f));
		}
	}

	//! A single-channel buffer folds the processed pair back into that channel.
	void SingleChannelFoldsThePair()
	{
		const f_cnt_t frames = 2;
		AudioBuffer buffer{frames, 1};
		for (f_cnt_t frame = 0; frame < frames; ++frame)
		{
			buffer.buffer(0)[frame] = 1.0f;
		}
		buffer.updateAllSilenceFlags();

		StereoAdapterTestEffect effect;
		QVERIFY(effect.processAudioBuffer(buffer, AudioChannelLayout::mono()));
		for (f_cnt_t frame = 0; frame < frames; ++frame)
		{
			QVERIFY(isClose(buffer.buffer(0)[frame], 2.5f));
		}
	}
};

QTEST_GUILESS_MAIN(StereoEffectAdapterTest)
#include "StereoEffectAdapterTest.moc"
