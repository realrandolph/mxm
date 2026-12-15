/*
 * InstrumentRoutingTest.cpp - instrument plugin bus input routing tests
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

#include <algorithm>
#include <cmath>
#include <memory>
#include <numbers>
#include <optional>
#include <thread>
#include <utility>
#include <vector>

#include <QDomDocument>
#include <QDomElement>
#include <QtTest>

#include "AudioBusHandle.h"
#include "AudioChannelBuffer.h"
#include "AudioChannelLayout.h"
#include "AudioEngine.h"
#include "BufferManager.h"
#include "Engine.h"
#include "Instrument.h"
#include "InstrumentPlayHandle.h"
#include "InstrumentTrack.h"
#include "LocklessList.h"
#include "Mixer.h"
#include "MidiClip.h"
#include "NotePlayHandle.h"
#include "MxmBridge.h"
#include "MxmPluginBridge.h"
#include "PluginBusRouting.h"
#include "SampleFrame.h"
#include "Song.h"

using namespace mxm;

namespace
{

//! Passthrough instrument with a main/aux input and a main/aux output bus.
class RoutingInstrumentPlugin : public bridge::IPlugin
{
public:
	bool isValid() const override { return true; }
	QString name() const override { return QStringLiteral("RoutingInstrument"); }
	bool initialize(double, int32_t) override { return true; }
	int audioInputCount() const override { return 3; }
	int audioOutputCount() const override { return 4; }
	bool hasEventInput() const override { return true; }

	void process(float* const* inputs, float* const* outputs,
		int32_t frames, const bridge::ProcessContext&) override
	{
		const auto inputChannels = audioInputCount();
		for (int channel = 0; channel < audioOutputCount(); ++channel)
		{
			if (channel < inputChannels)
			{
				std::copy_n(inputs[channel], frames, outputs[channel]);
			}
			else
			{
				std::fill_n(outputs[channel], frames, 0.0f);
			}
		}
	}

	int32_t audioBusCount(bridge::BusDirection direction) const override
	{
		Q_UNUSED(direction)
		return 2;
	}

	bool audioBusInfo(bridge::BusDirection direction, int32_t index,
		bridge::AudioBusInfo& out) const override
	{
		out = {};
		out.index = index;
		if (index == 0)
		{
			out.name = QStringLiteral("Main");
			out.channels = 2;
			out.isMain = true;
			return true;
		}
		if (index == 1)
		{
			out.name = QStringLiteral("Aux");
			out.channels = direction == bridge::BusDirection::Input ? 1 : 2;
			out.isMain = false;
			return true;
		}
		return false;
	}
};

const Plugin::Descriptor routingInstrumentDescriptor{
	"routinginstrument", "Routing instrument", "Instrument routing test", "MXM", 0x0100,
	Plugin::Type::Instrument, nullptr, ""};

class RoutingTestInstrument : public Instrument
{
public:
	explicit RoutingTestInstrument(InstrumentTrack* track)
		: Instrument(track, &routingInstrumentDescriptor, nullptr,
			Flag::IsSingleStreamed | Flag::IsMidiBased)
		, m_bridge(std::make_unique<MxmPluginBridge>(
			this, std::make_unique<RoutingInstrumentPlugin>()))
	{
		m_bridge->init();
	}

	void play(SampleFrame*) override
	{
		const auto frames = Engine::audioEngine()->framesPerPeriod();
		if (!m_output || m_output->frames() != frames)
		{
			m_output = createChannelBuffer(frames, AudioChannelLayout::stereo());
		}
		m_bridge->run(frames);
		m_bridge->copyBuffersToLmms(logicalBuffers(*m_output, AudioChannelLayout::stereo()),
			AudioChannelLayout::stereo(), frames);
		m_output->updateAllSilenceFlags();
	}

	auto multichannelBuffer() -> AudioBuffer* override { return m_output.get(); }
	auto multichannelLayout() const -> AudioChannelLayout override
	{
		return AudioChannelLayout::stereo();
	}

	auto pluginBridge() -> MxmPluginBridge* override { return m_bridge.get(); }
	auto pluginBridge() const -> const MxmPluginBridge* override { return m_bridge.get(); }

	void saveSettings(QDomDocument&, QDomElement&) override {}
	void loadSettings(const QDomElement&) override {}
	QString nodeName() const override { return QStringLiteral("routinginstrument"); }
	gui::PluginView* instantiateView(QWidget*) override { return nullptr; }

private:
	std::unique_ptr<MxmPluginBridge> m_bridge;
	std::unique_ptr<AudioBuffer> m_output;
};

auto addRoute(RoutingTestInstrument& instrument, bridge::BusDirection direction,
	const QString& busId, mix_ch_t channel, int busIndex,
	AudioChannelLayout layout, float amount = 1.0f) -> bool
{
	PluginBusRoute route;
	route.direction = direction;
	route.busId = busId;
	route.channel = channel;
	route.busIndex = busIndex;
	route.busLayout = std::move(layout);
	route.active = true;
	route.amount = amount;
	// The test host is not part of the song's track list, so install the
	// already-prepared assignment directly on the instrument.
	auto& routes = const_cast<PluginBusRouteList&>(instrument.pluginBusRoutes());
	return routes.set(route);
}

const Plugin::Descriptor sineTestInstrumentDescriptor{
	"sinetestinstrument", "Sine test instrument", "Deterministic sine instrument for fade/smoothing tests", "MXM", 0x0100,
	Plugin::Type::Instrument, nullptr, ""};

class SineTestInstrument : public Instrument
{
public:
	explicit SineTestInstrument(InstrumentTrack* track)
		: Instrument(track, &sineTestInstrumentDescriptor, nullptr)
	{
	}

	float desiredReleaseTimeMs() const override { return 8.f; }

	void playNote(NotePlayHandle* n, SampleFrame* buf) override
	{
		const f_cnt_t frames = n->framesLeftForCurrentPeriod();
		const f_cnt_t offset = n->noteOffset();
		const float sr = static_cast<float>(getSampleRate());
		const float phaseStep = 2.0f * std::numbers::pi_v<float> * n->frequency() / sr;
		for (f_cnt_t f = 0; f < frames; ++f)
		{
			// Start at cos(phase) = 1.0 (worst-case non-zero attack/release amplitude)
			const float sample = 0.8f * std::cos(m_phase);
			buf[offset + f][0] = sample;
			buf[offset + f][1] = sample;
			m_phase += phaseStep;
		}
		applyFadeIn(buf, n);
		applyRelease(buf, n);
	}

	void resetPhase() { m_phase = 0.0f; }

	void saveSettings(QDomDocument&, QDomElement&) override {}
	void loadSettings(const QDomElement&) override {}
	QString nodeName() const override { return QStringLiteral("sinetestinstrument"); }
	gui::PluginView* instantiateView(QWidget*) override { return nullptr; }

private:
	float m_phase = 0.0f;
};

void seedChannel(Mixer& mixer, mix_ch_t index, float left, float right)
{
	auto* channel = mixer.mixerChannel(index);
	channel->m_buffer->silenceAllChannels();
	channel->m_buffer->buffer(0)[0] = left;
	channel->m_buffer->buffer(1)[0] = right;
	channel->m_buffer->updateAllSilenceFlags();
}

} // namespace

class InstrumentRoutingTest : public QObject
{
	Q_OBJECT

private slots:
	void initTestCase()
	{
		NotePlayHandleManager::init();
		Engine::init(true);
		QVERIFY(Engine::mixer() != nullptr);
		QVERIFY(Engine::audioEngine() != nullptr);
	}

	void cleanupTestCase() { Engine::destroy(); NotePlayHandleManager::free(); }
	void init() { m_guard.emplace(Engine::audioEngine()->requestChangesGuard()); }
	void cleanup() { m_guard.reset(); }

	//! Main and auxiliary input routes fill the plugin's input buses from the
	//! current mixer-channel buffers, with the prepared amount applied.
	void RoutedInputsReachPlugin()
	{
		auto& mixer = *Engine::mixer();
		const auto sourceIndex = mixer.createChannel();
		seedChannel(mixer, sourceIndex, 0.75f, 0.25f);

		InstrumentTrack track{Engine::getSong()};
		RoutingTestInstrument instrument(&track);
		QVERIFY(addRoute(instrument, bridge::BusDirection::Input,
			QStringLiteral("input:0"), sourceIndex, 0, AudioChannelLayout::stereo()));
		QVERIFY(addRoute(instrument, bridge::BusDirection::Input,
			QStringLiteral("input:1"), sourceIndex, 1, AudioChannelLayout::mono(), 0.5f));

		const auto frames = Engine::audioEngine()->framesPerPeriod();
		instrument.copyPluginBusInputs(frames);
		auto* bridge = instrument.pluginBridge();
		bridge->run(frames);

		const auto main = bridge->audioOutputBus(0);
		const auto aux = bridge->audioOutputBus(1);
		QCOMPARE(main.bufferPtr(0)[0], 0.75f);
		QCOMPARE(main.bufferPtr(1)[0], 0.25f);
		QCOMPARE(aux.bufferPtr(0)[0], 0.25f); // stereo average, then 0.5 route gain
		QCOMPARE(aux.bufferPtr(1)[0], 0.0f);
	}

	//! Muting the source channel silences routed plugin input in that block.
	void MutedSourceFeedsSilence()
	{
		auto& mixer = *Engine::mixer();
		const auto sourceIndex = mixer.createChannel();
		seedChannel(mixer, sourceIndex, 0.75f, 0.25f);

		InstrumentTrack track{Engine::getSong()};
		RoutingTestInstrument instrument(&track);
		QVERIFY(addRoute(instrument, bridge::BusDirection::Input,
			QStringLiteral("input:0"), sourceIndex, 0, AudioChannelLayout::stereo()));

		mixer.mixerChannel(sourceIndex)->m_muteModel.setValue(true);
		mixer.processGraph(std::vector<AudioBusHandle*>{});

		const auto frames = Engine::audioEngine()->framesPerPeriod();
		instrument.copyPluginBusInputs(frames);
		auto* bridge = instrument.pluginBridge();
		bridge->run(frames);

		const auto main = bridge->audioOutputBus(0);
		QCOMPARE(main.bufferPtr(0)[0], 0.0f);
		QCOMPARE(main.bufferPtr(1)[0], 0.0f);
	}

	//! The track bus, not the instrument stage, runs the instrument so routed
	//! input is available before the plugin processes the block.
	void BusRunsInstrumentWithRoutedInput()
	{
		auto& mixer = *Engine::mixer();
		const auto sourceIndex = mixer.createChannel();
		seedChannel(mixer, sourceIndex, 0.5f, -0.25f);

		InstrumentTrack track{Engine::getSong()};
		RoutingTestInstrument instrument(&track);
		QVERIFY(addRoute(instrument, bridge::BusDirection::Input,
			QStringLiteral("input:0"), sourceIndex, 0, AudioChannelLayout::stereo()));

		auto* handle = new InstrumentPlayHandle(&instrument, &track);
		QVERIFY(!handle->requiresProcessing());
		auto* bus = track.audioBusHandle();
		bus->setNextMixerChannel(0);
		bus->addPlayHandle(handle);

		mixer.processGraph(std::vector<AudioBusHandle*>{bus});

		QCOMPARE(bus->audioBuffer().buffer(0)[0], 0.5f);
		QCOMPARE(bus->audioBuffer().buffer(1)[0], -0.25f);

		bus->removePlayHandle(handle);
		delete handle;
	}

	void MutedTrackDoesNotScheduleNotes()
	{
		InstrumentTrack track{Engine::getSong()};
		track.loadInstrument(QStringLiteral("tripleoscillator"));
		QVERIFY(track.instrument() != nullptr);
		auto* clip = static_cast<MidiClip*>(track.createClip(TimePos(0)));
		clip->addNote(Note(TimePos(192), TimePos(0), 60, 100), false);
		track.setMuted(true);
		QVERIFY(!track.play(TimePos(0), 256, 0, -1));
		track.setMuted(false);
		QVERIFY(track.play(TimePos(0), 256, 0, -1));
		// Move the newly queued note into the engine's active list before the
		// stack-allocated track is destroyed, then release it while still valid.
		Engine::audioEngine()->renderNextPeriod();
		Engine::audioEngine()->removePlayHandlesOfTypes(&track, PlayHandle::Type::NotePlayHandle);
	}

	void ConcurrentMidiInputAndRendering()
	{
		auto* track = new InstrumentTrack{Engine::getSong()};
		track->loadInstrument(QStringLiteral("tripleoscillator"));
		QVERIFY(track->instrument() != nullptr);
		m_guard.reset();
		std::thread render([]
		{
			for (int i = 0; i < 1000; ++i) { Engine::audioEngine()->renderNextPeriod(); }
		});
		for (int i = 0; i < 800; ++i)
		{
			const auto key = 48 + i % 24;
			track->processInEvent(MidiEvent(MidiNoteOn, 0, key, 100));
			track->processInEvent(MidiEvent(MidiNoteOff, 0, key, 0));
		}
		render.join();
		m_guard.emplace(Engine::audioEngine()->requestChangesGuard());
		Engine::audioEngine()->renderNextPeriod();
		delete track;
	}

	void FullPlayHandleQueueRejectsNewEntries()
	{
		LocklessList<int> queue(1);
		int inserted = 0;
		while (queue.push(inserted)) { ++inserted; }
		QVERIFY(inserted > 0);
		auto* entry = queue.popList();
		while (entry)
		{
			auto* next = entry->next;
			queue.free(entry);
			entry = next;
		}
		QVERIFY(queue.push(42));
		queue.free(queue.popList());
	}

	void OffsetNoteReleaseFadesCleanlyToZero()
	{
		InstrumentTrack track{Engine::getSong()};
		track.loadInstrument(QStringLiteral("tripleoscillator"));
		SineTestInstrument sineInst{&track};

		const auto fpp = Engine::audioEngine()->framesPerPeriod();
		const auto offset = fpp / 2;
		// Short offset note (like an arpeggio sub-note) starting mid-period and
		// ending within the same period so applyRelease must honor noteOffset().
		const auto noteLen = std::min<f_cnt_t>(fpp - offset, std::max<f_cnt_t>(80, fpp / 2));
		NotePlayHandle nph(&track, offset, noteLen, Note(TimePos(0), TimePos(0), 57, DefaultVolume),
			nullptr, -1, NotePlayHandle::Origin::Arpeggio);

		std::vector<SampleFrame> buf(static_cast<std::size_t>(fpp));
		zeroSampleFrames(buf.data(), fpp);
		sineInst.playNote(&nph, buf.data());

		// Frames before noteOffset() must remain untouched silence.
		for (f_cnt_t f = 0; f < offset; ++f)
		{
			QCOMPARE(buf[static_cast<std::size_t>(f)][0], 0.0f);
		}

		// Attack starts smoothly at 0, reaches audible peak, and release fades cleanly to near-zero.
		QCOMPARE(buf[static_cast<std::size_t>(offset)][0], 0.0f);
		float peak = 0.0f;
		float prev = 0.0f;
		float maxStep = 0.0f;
		for (f_cnt_t f = offset; f < offset + noteLen; ++f)
		{
			const float s = buf[static_cast<std::size_t>(f)][0];
			peak = std::max(peak, std::abs(s));
			maxStep = std::max(maxStep, std::abs(s - prev));
			prev = s;
		}
		// Include the transition to silence after the final sample of the note.
		maxStep = std::max(maxStep, std::abs(prev));

		QVERIFY2(peak > 0.05f, qPrintable(QStringLiteral("Expected audible offset note, peak=%1").arg(peak)));
		QVERIFY2(std::abs(prev) < 0.02f, qPrintable(QStringLiteral("Expected offset release tail near zero, tail=%1").arg(prev)));
		QVERIFY2(maxStep < 0.08f, qPrintable(QStringLiteral("Unexpected pop/click on offset release, maxStep=%1").arg(maxStep)));
	}

	void GlissandoAndKeyPressureStaySmooth()
	{
		InstrumentTrack track{Engine::getSong()};
		track.loadInstrument(QStringLiteral("tripleoscillator"));

		const auto fpp = Engine::audioEngine()->framesPerPeriod();
		NotePlayHandle nph(&track, 0, fpp * 8, Note(TimePos(0), TimePos(0), 57, 100),
			nullptr, -1, NotePlayHandle::Origin::MidiInput);

		std::vector<SampleFrame> buf(static_cast<std::size_t>(fpp));
		float prev = 0.0f;
		float peak = 0.0f;
		float maxStep = 0.0f;

		const std::array<volume_t, 5> velocities = {100, 30, 180, 40, 150};
		const float sr = static_cast<float>(Engine::audioEngine()->outputSampleRate());
		const float phaseStep = 2.0f * std::numbers::pi_v<float> * nph.frequency() / sr;
		float phase = 0.0f;
		for (std::size_t p = 0; p < velocities.size(); ++p)
		{
			nph.setVolume(velocities[p]);
			for (f_cnt_t f = 0; f < fpp; ++f)
			{
				const float sample = 0.8f * std::sin(phase);
				buf[static_cast<std::size_t>(f)][0] = sample;
				buf[static_cast<std::size_t>(f)][1] = sample;
				phase += phaseStep;
			}
			track.processAudioBuffer(buf.data(), fpp, &nph);
			for (f_cnt_t f = 0; f < fpp; ++f)
			{
				const float s = buf[static_cast<std::size_t>(f)][0];
				peak = std::max(peak, std::abs(s));
				maxStep = std::max(maxStep, std::abs(s - prev));
				prev = s;
			}
		}

		QVERIFY2(peak > 0.2f, qPrintable(QStringLiteral("Expected audible tone, peak=%1").arg(peak)));
		QVERIFY2(maxStep < 0.12f, qPrintable(QStringLiteral("Unexpected click on key-pressure volume jump, maxStep=%1").arg(maxStep)));
	}

	void HardwareSoftLimiterAndBufferPoolBehaveCleanly()
	{
		// Bit-exact linear below 0.95 threshold
		QCOMPARE(AudioEngine::softLimitHardwareSample(0.0f), 0.0f);
		QCOMPARE(AudioEngine::softLimitHardwareSample(0.5f), 0.5f);
		QCOMPARE(AudioEngine::softLimitHardwareSample(-0.95f), -0.95f);
		QCOMPARE(AudioEngine::softLimitHardwareSample(0.95f), 0.95f);

		// Smoothly bounded for overlapping glissando peaks > 1.0 (no brickwall overflow)
		const float peakPos = AudioEngine::softLimitHardwareSample(2.2f);
		const float peakNeg = AudioEngine::softLimitHardwareSample(-2.2f);
		QVERIFY(peakPos > 0.95f && peakPos <= 1.0f);
		QCOMPARE(peakNeg, -peakPos);
		QCOMPARE(AudioEngine::softLimitHardwareSample(std::numeric_limits<float>::quiet_NaN()), 0.0f);
		QCOMPARE(AudioEngine::softLimitHardwareSample(std::numeric_limits<float>::infinity()), 0.0f);

		// BufferManager recycles buffers instead of reallocating on every note
		SampleFrame* first = BufferManager::acquire();
		QVERIFY(first != nullptr);
		BufferManager::release(first);
		SampleFrame* second = BufferManager::acquire();
		QCOMPARE(second, first);
		BufferManager::release(second);
	}

private:
	std::optional<AudioEngine::RequestChangesGuard> m_guard;
};

QTEST_GUILESS_MAIN(InstrumentRoutingTest)
#include "InstrumentRoutingTest.moc"
