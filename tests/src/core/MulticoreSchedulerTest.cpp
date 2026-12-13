/*
 * MulticoreSchedulerTest.cpp - tests and benchmark for Issue #22 dependency-aware
 *                              multicore DAG scheduling and lock-free bridge events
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
 */

#include <QtTest>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <memory>
#include <thread>
#include <vector>

#include "AudioBuffer.h"
#include "AudioBusHandle.h"
#include "AudioChannelBuffer.h"
#include "AudioEngine.h"
#include "AudioEngineWorkerThread.h"
#include "Effect.h"
#include "EffectChain.h"
#include "EffectControls.h"
#include "Engine.h"
#include "MidiEvent.h"
#include "Mixer.h"
#include "MxmBridge.h"
#include "MxmPluginBridge.h"
#include "PlayHandle.h"
#include "ThreadableJob.h"

namespace
{

using namespace mxm;

void busySpinUs(int microseconds)
{
	const auto target = std::chrono::steady_clock::now() + std::chrono::microseconds(microseconds);
	volatile float acc = 1.0f;
	while (std::chrono::steady_clock::now() < target)
	{
		acc = acc * 1.00001f + 0.00001f;
	}
	(void)acc;
}

class TimedPlayHandle : public PlayHandle
{
public:
	TimedPlayHandle(AudioBusHandle* bus, float left, float right, int workUs = 0,
		std::atomic<bool>* waitFlag = nullptr)
		: PlayHandle(Type::SamplePlayHandle)
		, m_left(left)
		, m_right(right)
		, m_workUs(workUs)
		, m_waitFlag(waitFlag)
	{
		setAudioBusHandle(bus);
		setUsesBuffer(true);
	}

	void play(SampleFrame* buffer) override
	{
		if (m_waitFlag)
		{
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
			while (!m_waitFlag->load(std::memory_order_acquire)
				&& std::chrono::steady_clock::now() < deadline)
			{
				std::this_thread::yield();
			}
			m_unblockedInTime.store(m_waitFlag->load(std::memory_order_acquire), std::memory_order_release);
		}
		if (m_workUs > 0) { busySpinUs(m_workUs); }
		const auto fpp = Engine::audioEngine()->framesPerPeriod();
		for (f_cnt_t f = 0; f < fpp; ++f)
		{
			buffer[f] = SampleFrame{m_left, m_right};
		}
	}

	bool isFinished() const override { return false; }
	bool isFromTrack(const Track*) const override { return false; }
	bool unblockedInTime() const { return m_unblockedInTime.load(std::memory_order_acquire); }

private:
	float m_left;
	float m_right;
	int m_workUs;
	std::atomic<bool>* m_waitFlag;
	std::atomic<bool> m_unblockedInTime{false};
};

static const Plugin::Descriptor kWorkEffectDesc{
	"multicore_work_effect", "Multicore Work Effect", "Test effect",
	"MXM", 0x0100, Plugin::Type::Effect, nullptr, nullptr, nullptr
};

class WorkEffectControls : public EffectControls
{
public:
	explicit WorkEffectControls(Effect* parent) : EffectControls(parent) {}
	int controlCount() override { return 0; }
	void saveSettings(QDomDocument&, QDomElement&) override {}
	void loadSettings(const QDomElement&) override {}
	QString nodeName() const override { return QStringLiteral("workeffectcontrols"); }
	gui::EffectControlDialog* createView() override { return nullptr; }
};

class WorkEffect : public Effect
{
public:
	WorkEffect(Model* parent, float gain, int workUs, std::atomic<bool>* signalFlag = nullptr)
		: Effect(&kWorkEffectDesc, parent, nullptr)
		, m_controls(this)
		, m_gain(gain)
		, m_workUs(workUs)
		, m_signalFlag(signalFlag)
	{
	}

	EffectControls* controls() override { return &m_controls; }

	bool processAudioBufferImpl(AudioBuffer& inOut, const AudioChannelLayout& layout,
		Effect::ProcessStatus&) override
	{
		if (m_workUs > 0) { busySpinUs(m_workUs); }
		auto logical = logicalBuffers(inOut, layout);
		for (ch_cnt_t ch = 0; ch < logical.channels(); ++ch)
		{
			auto* samples = logical.bufferPtr(ch);
			for (f_cnt_t f = 0; f < logical.frames(); ++f)
			{
				samples[f] *= m_gain;
			}
		}
		if (m_signalFlag)
		{
			m_signalFlag->store(true, std::memory_order_release);
		}
		return false;
	}

private:
	WorkEffectControls m_controls;
	float m_gain;
	int m_workUs;
	std::atomic<bool>* m_signalFlag;
};

class AffinityJob : public ThreadableJob
{
public:
	explicit AffinityJob(bool renderThreadOnly)
		: m_renderThreadOnly(renderThreadOnly)
	{
	}

	bool requiresProcessing() const override { return true; }
	bool requiresRenderThread() const override { return m_renderThreadOnly; }
	QThread* executedOn() const { return m_executedOn.load(std::memory_order_acquire); }

protected:
	void doProcessing() override
	{
		m_executedOn.store(QThread::currentThread(), std::memory_order_release);
		busySpinUs(50);
	}

private:
	bool m_renderThreadOnly;
	std::atomic<QThread*> m_executedOn{nullptr};
};

class RecordingMidiPlugin : public bridge::IPlugin
{
public:
	struct DeliveredEvent
	{
		bool on = true;
		int32_t offset = 0;
		int16_t channel = 0;
		int16_t pitch = 0;
		float velocity = 0.f;
	};

	bool isValid() const override { return true; }
	QString name() const override { return QStringLiteral("RecordingMidiPlugin"); }
	int32_t inputChannelCount() const override { return 0; }
	int32_t outputChannelCount() const override { return 2; }
	int32_t audioBusCount(bridge::BusDirection dir) const override
	{
		return dir == bridge::BusDirection::Output ? 1 : 0;
	}
	bool audioBusInfo(bridge::BusDirection dir, int32_t index, bridge::AudioBusInfo& out) const override
	{
		if (dir != bridge::BusDirection::Output || index != 0) { return false; }
		out.index = 0;
		out.id = QStringLiteral("main_out");
		out.name = QStringLiteral("Main Out");
		out.channels = 2;
		out.layout = AudioChannelLayout::stereo();
		out.isMain = true;
		return true;
	}
	bool initialize(double, int32_t) override { return true; }
	void setActive(bool) override {}
	void terminate() override {}
	int32_t parameterCount() const override { return 0; }
	bool parameterInfo(int32_t, bridge::ParameterInfo&) const override { return false; }
	float parameterValue(uint32_t) const override { return 0.f; }
	void setParameterValue(uint32_t, float) override {}
	void process(float* const*, float* const* outputs, int32_t numFrames,
		const bridge::ProcessContext&) override
	{
		if (outputs && outputs[0] && outputs[1])
		{
			std::fill_n(outputs[0], numFrames, 0.f);
			std::fill_n(outputs[1], numFrames, 0.f);
		}
	}
	void noteOn(int32_t sampleOffset, int16_t channel, int16_t pitch, float velocity) override
	{
		delivered.push_back({true, sampleOffset, channel, pitch, velocity});
	}
	void noteOff(int32_t sampleOffset, int16_t channel, int16_t pitch, float velocity) override
	{
		delivered.push_back({false, sampleOffset, channel, pitch, velocity});
	}
	bool saveState(QByteArray&) const override { return true; }
	bool loadState(const QByteArray&) override { return true; }
	bool hasEditor() const override { return false; }
	bool openEditor(void*) override { return false; }
	void closeEditor() override {}
	QSize editorSize() const override { return {}; }
	bool editorIsResizable() const override { return false; }
	void setEditorResizeCallback(std::function<void(int32_t, int32_t)>) override {}
	void setHost(bridge::IHost*) override {}

	std::vector<DeliveredEvent> delivered;
};

} // namespace

class MulticoreSchedulerTest : public QObject
{
	Q_OBJECT

private slots:
	void initTestCase()
	{
		Engine::init(true);
	}

	void cleanupTestCase()
	{
		Engine::destroy();
	}

	//! Proves that Track B's downstream AudioBusHandle and MixerChannel execute
	//! concurrently while Track A's PlayHandle is still running (no global
	//! instrument-to-effect barrier).
	void DownstreamBusRunsBeforeSlowPlayHandleFinishes()
	{
		if (QThread::idealThreadCount() < 2)
		{
			QSKIP("Need at least 2 CPU threads to verify parallel downstream execution");
		}

		const auto guard = Engine::audioEngine()->requestChangesGuard();
		auto* mixer = Engine::mixer();
		mixer->clear();

		const int chA = mixer->createChannel();
		const int chB = mixer->createChannel();

		std::atomic<bool> trackBMixerCompleted{false};
		auto* fxB = new WorkEffect(&mixer->mixerChannel(chB)->m_fxChain, 1.0f, 0, &trackBMixerCompleted);
		mixer->mixerChannel(chB)->m_fxChain.appendEffect(fxB);

		AudioBusHandle busA(QStringLiteral("BusA"), false);
		AudioBusHandle busB(QStringLiteral("BusB"), false);
		busA.setNextMixerChannel(static_cast<mix_ch_t>(chA));
		busB.setNextMixerChannel(static_cast<mix_ch_t>(chB));

		// Track A blocks until Track B's downstream mixer channel finishes!
		// A global instrument->effect barrier would deadlock until the 2s timeout.
		TimedPlayHandle phA(&busA, 0.25f, 0.25f, 0, &trackBMixerCompleted);
		TimedPlayHandle phB(&busB, 0.50f, 0.50f, 0, nullptr);
		busA.addPlayHandle(&phA);
		busB.addPlayHandle(&phB);

		PlayHandleList handles{&phA, &phB};
		std::vector<AudioBusHandle*> buses{&busA, &busB};
		mixer->processGraph(buses, &handles);

		QVERIFY2(phA.unblockedInTime(),
			"Track B downstream mixer channel did not complete while Track A PlayHandle was active");
		QVERIFY(trackBMixerCompleted.load(std::memory_order_acquire));

		busA.removePlayHandle(&phA);
		busB.removePlayHandle(&phB);
		mixer->clear();
	}

	//! Verifies render-thread-affine jobs always execute on the render thread.
	void RenderThreadAffinityHonored()
	{
		const QThread* renderThread = QThread::currentThread();
		std::vector<std::unique_ptr<AffinityJob>> jobs;
		for (int i = 0; i < 32; ++i)
		{
			jobs.push_back(std::make_unique<AffinityJob>((i % 4) == 0));
		}

		AudioEngineWorkerThread::resetJobQueue();
		for (auto& j : jobs)
		{
			j->reset();
			AudioEngineWorkerThread::addJob(j.get());
		}
		AudioEngineWorkerThread::startAndWaitForJobs();

		for (int i = 0; i < 32; ++i)
		{
			QVERIFY(jobs[i]->executedOn() != nullptr);
			if ((i % 4) == 0)
			{
				QCOMPARE(jobs[i]->executedOn(), renderThread);
			}
		}
	}

	//! Verifies lock-free MxmPluginBridge MIDI ring preserves deterministic
	//! sample-offset order under concurrent multi-thread producers and handles
	//! bounded overflow gracefully.
	void BridgeMidiEventRingLockFreeAndSampleOffsetOrdered()
	{
		auto pluginPtr = std::make_unique<RecordingMidiPlugin>();
		auto* rawPlugin = pluginPtr.get();
		MxmPluginBridge bridge(nullptr, std::move(pluginPtr));
		bridge.init();

		// 1. Concurrent out-of-order producers across 4 threads.
		constexpr int threads = 4;
		constexpr int eventsPerThread = 64;
		std::vector<std::thread> producers;
		for (int t = 0; t < threads; ++t)
		{
			producers.emplace_back([&bridge, t]() {
				for (int i = eventsPerThread - 1; i >= 0; --i)
				{
					const f_cnt_t offset = static_cast<f_cnt_t>((i * 3 + t) % 256);
					const int key = 36 + ((t * 16 + i) % 48);
					bridge.handleMidiEvent(MidiEvent(MidiNoteOn, t, key, 100), offset);
				}
			});
		}
		for (auto& th : producers) { th.join(); }

		bridge.run(256);
		QCOMPARE(static_cast<int>(rawPlugin->delivered.size()), threads * eventsPerThread);
		for (std::size_t i = 1; i < rawPlugin->delivered.size(); ++i)
		{
			QVERIFY2(rawPlugin->delivered[i - 1].offset <= rawPlugin->delivered[i].offset,
				"Delivered MIDI events were not sorted by sampleOffset");
		}

		// 2. FIFO stability for identical sample offsets.
		rawPlugin->delivered.clear();
		bridge.handleMidiEvent(MidiEvent(MidiNoteOn, 0, 60, 100), 16);
		bridge.handleMidiEvent(MidiEvent(MidiNoteOn, 0, 64, 100), 16);
		bridge.handleMidiEvent(MidiEvent(MidiNoteOn, 0, 67, 100), 16);
		bridge.handleMidiEvent(MidiEvent(MidiNoteOn, 0, 55, 100), 8);
		bridge.run(256);
		QCOMPARE(rawPlugin->delivered.size(), std::size_t{4});
		QCOMPARE(rawPlugin->delivered[0].pitch, int16_t{55});
		QCOMPARE(rawPlugin->delivered[1].pitch, int16_t{60});
		QCOMPARE(rawPlugin->delivered[2].pitch, int16_t{64});
		QCOMPARE(rawPlugin->delivered[3].pitch, int16_t{67});

		// 3. Bounded overflow drops cleanly without crash/allocation.
		rawPlugin->delivered.clear();
		for (int i = 0; i < 1200; ++i)
		{
			bridge.handleMidiEvent(MidiEvent(MidiNoteOn, 0, 60, 100), i % 256);
		}
		QVERIFY(bridge.droppedMidiEvents() > 0);
		bridge.run(256);
		QCOMPARE(rawPlugin->delivered.size(), std::size_t{1024});
	}

	//! Benchmarks single-DAG dependency-aware execution vs legacy two-stage global
	//! barrier on a 16-track heterogeneous project and verifies bitwise-identical output.
	void HeterogeneousMulticoreBenchmarkAndBitwiseEquivalence()
	{
		const auto guard = Engine::audioEngine()->requestChangesGuard();
		auto* mixer = Engine::mixer();
		mixer->clear();

		constexpr int NumTracks = 16;
		constexpr int NumSubmixes = 4;
		constexpr int Periods = 40;

		std::vector<int> submixChannels;
		for (int s = 0; s < NumSubmixes; ++s)
		{
			const int ch = mixer->createChannel();
			auto* fx = new WorkEffect(&mixer->mixerChannel(ch)->m_fxChain, 0.9f, 120);
			mixer->mixerChannel(ch)->m_fxChain.appendEffect(fx);
			submixChannels.push_back(ch);
		}

		std::vector<std::unique_ptr<AudioBusHandle>> ownedBuses;
		std::vector<AudioBusHandle*> buses;
		std::vector<std::unique_ptr<TimedPlayHandle>> ownedHandles;
		PlayHandleList handles;

		for (int t = 0; t < NumTracks; ++t)
		{
			auto bus = std::make_unique<AudioBusHandle>(QStringLiteral("Track%1").arg(t), true);
			bus->setNextMixerChannel(static_cast<mix_ch_t>(submixChannels[t % NumSubmixes]));
			auto* busFx = new WorkEffect(bus->effects(), 0.5f, 150);
			bus->effects()->appendEffect(busFx);

			// Track 0 is a heavy straggler synth (600 us); tracks 1..15 are fast (60 us)
			// so a global stage barrier stalls tracks 1..15 behind track 0.
			const int synthUs = (t == 0) ? 600 : 60;
			const float level = 0.01f * static_cast<float>(t + 1);
			auto ph = std::make_unique<TimedPlayHandle>(bus.get(), level, level * 0.5f, synthUs);
			bus->addPlayHandle(ph.get());

			buses.push_back(bus.get());
			handles.append(ph.get());
			ownedBuses.push_back(std::move(bus));
			ownedHandles.push_back(std::move(ph));
		}

		const f_cnt_t fpp = Engine::audioEngine()->framesPerPeriod();
		auto stagedOut = createChannelBuffer(fpp, AudioChannelLayout::stereo());
		auto dagOut = createChannelBuffer(fpp, AudioChannelLayout::stereo());

		const auto runStagedPeriod = [&]() {
			mixer->prepareMasterMix();
			AudioEngineWorkerThread::resetJobQueue();
			for (PlayHandle* ph : handles)
			{
				ph->reset();
				ph->setGraphNotifyBus(false);
				AudioEngineWorkerThread::addJob(ph);
			}
			AudioEngineWorkerThread::startAndWaitForJobs(); // Legacy global Stage 1 barrier
			mixer->processGraph(buses, nullptr);            // Legacy global Stage 2 barrier
			mixer->masterMix(*stagedOut);
		};

		const auto runDagPeriod = [&]() {
			mixer->prepareMasterMix();
			mixer->processGraph(buses, &handles);           // Unified single-DAG wave
			mixer->masterMix(*dagOut);
		};

		// Warmup
		runStagedPeriod();
		runDagPeriod();

		// Bitwise-identical output verification
		const auto stagedView = logicalBuffers(*stagedOut, AudioChannelLayout::stereo());
		const auto dagView = logicalBuffers(*dagOut, AudioChannelLayout::stereo());
		for (ch_cnt_t ch = 0; ch < 2; ++ch)
		{
			for (f_cnt_t f = 0; f < fpp; ++f)
			{
				QCOMPARE(dagView.bufferPtr(ch)[f], stagedView.bufferPtr(ch)[f]);
			}
		}

		using Clock = std::chrono::steady_clock;
		std::vector<double> stagedUs;
		std::vector<double> dagUs;
		stagedUs.reserve(Periods);
		dagUs.reserve(Periods);

		AudioEngineWorkerThread::resetSchedulerStats();
		for (int p = 0; p < Periods; ++p)
		{
			const auto t0 = Clock::now();
			runStagedPeriod();
			stagedUs.push_back(std::chrono::duration<double, std::micro>(Clock::now() - t0).count());
		}
		const auto stagedStats = AudioEngineWorkerThread::schedulerStats();

		AudioEngineWorkerThread::resetSchedulerStats();
		for (int p = 0; p < Periods; ++p)
		{
			const auto t0 = Clock::now();
			runDagPeriod();
			dagUs.push_back(std::chrono::duration<double, std::micro>(Clock::now() - t0).count());
		}
		const auto dagStats = AudioEngineWorkerThread::schedulerStats();

		auto summarize = [](std::vector<double> v) {
			std::sort(v.begin(), v.end());
			double sum = 0.0;
			for (double x : v) { sum += x; }
			return std::array<double, 4>{
				sum / static_cast<double>(v.size()),
				v[v.size() / 2],
				v[(v.size() * 95) / 100],
				v.back()
			};
		};
		const auto sRes = summarize(stagedUs);
		const auto dRes = summarize(dagUs);
		const double workerPct = dagStats.jobsExecuted > 0
			? (100.0 * static_cast<double>(dagStats.workerJobsExecuted) / static_cast<double>(dagStats.jobsExecuted))
			: 0.0;

		qInfo().noquote() << QStringLiteral(
			"[Issue #22 Benchmark | %1 threads | 16 tracks + 4 submixes + straggler]\n"
			"  Staged 2-barrier: mean=%2 us, p50=%3 us, p95=%4 us, max=%5 us, wait=%6 us\n"
			"  Single-DAG MPMC : mean=%7 us, p50=%8 us, p95=%9 us, max=%10 us, wait=%11 us\n"
			"  DAG stats       : jobs=%12 (workers=%13, %14%%), inline=%15, longestJob=%16 us, speedup=%17x")
			.arg(QThread::idealThreadCount())
			.arg(sRes[0], 0, 'f', 1).arg(sRes[1], 0, 'f', 1).arg(sRes[2], 0, 'f', 1).arg(sRes[3], 0, 'f', 1)
			.arg(static_cast<double>(stagedStats.waitNs) / (1000.0 * Periods), 0, 'f', 1)
			.arg(dRes[0], 0, 'f', 1).arg(dRes[1], 0, 'f', 1).arg(dRes[2], 0, 'f', 1).arg(dRes[3], 0, 'f', 1)
			.arg(static_cast<double>(dagStats.waitNs) / (1000.0 * Periods), 0, 'f', 1)
			.arg(dagStats.jobsExecuted).arg(dagStats.workerJobsExecuted).arg(workerPct, 0, 'f', 1)
			.arg(dagStats.inlineJobsExecuted)
			.arg(static_cast<double>(dagStats.longestJobNs) / 1000.0, 0, 'f', 1)
			.arg(sRes[0] / std::max(1.0, dRes[0]), 0, 'f', 2);

		for (int t = 0; t < NumTracks; ++t)
		{
			ownedBuses[t]->removePlayHandle(ownedHandles[t].get());
		}
		ownedHandles.clear();
		ownedBuses.clear();
		mixer->clear();
	}
};

QTEST_GUILESS_MAIN(MulticoreSchedulerTest)
#include "MulticoreSchedulerTest.moc"
