/*
 * AudioEngine.h - device-independent audio engine for MXM
 *
 * Copyright (c) 2004-2014 Tobias Doerffel <tobydox/at/users.sourceforge.net>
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

#ifndef MXM_AUDIO_ENGINE_H
#define MXM_AUDIO_ENGINE_H

#include <atomic>
#include <mutex>

#include <QThread>
#include <samplerate.h>

#include <array>
#include <chrono>
#include <cmath>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

#include "AudioBuffer.h"
#include "AudioBufferView.h"
#include "AudioChannelBuffer.h"
#include "AudioChannelLayout.h"
#include "AudioInputSource.h"
#include "AudioDevice.h"
#include "HrtfBinauralRenderer.h"
#include "MxmTypes.h"
#include "SampleFrame.h"
#include "LocklessList.h"
#include "AudioEngineProfiler.h"
#include "PlayHandle.h"


namespace mxm
{

class MidiClient;
class AudioBusHandle;  // IWYU pragma: keep
class AudioEngineWorkerThread;

constexpr f_cnt_t MINIMUM_BUFFER_SIZE = 32;
constexpr f_cnt_t DEFAULT_BUFFER_SIZE = 256;
constexpr f_cnt_t MAXIMUM_BUFFER_SIZE = 4096;

constexpr int BYTES_PER_SAMPLE = sizeof(sample_t);
constexpr int BYTES_PER_INT_SAMPLE = sizeof(int_sample_t);
constexpr int BYTES_PER_FRAME = sizeof(SampleFrame);

constexpr float OUTPUT_SAMPLE_MULTIPLIER = 32767.0f;

constexpr auto SUPPORTED_SAMPLERATES = std::array{44100, 48000, 88200, 96000, 192000};
constexpr auto SUPPORTED_BITRATES = std::array{64, 128, 160, 192, 256, 320};

class MXM_EXPORT AudioEngine : public QObject
{
	Q_OBJECT
public:
	/**
	 * @brief RAII helper for requestChangesInModel.
	 * Used by AudioEngine::requestChangesGuard.
	 */
	class RequestChangesGuard {
		friend class AudioEngine;

	private:
		RequestChangesGuard(AudioEngine* audioEngine, bool tryOnly = false)
		{
			if (!tryOnly)
			{
				m_audioEngine = audioEngine;
				m_audioEngine->requestChangeInModel();
			}
			else if (audioEngine->tryRequestChangeInModel())
			{
				m_audioEngine = audioEngine;
			}
		}
	public:

		RequestChangesGuard()
			: m_audioEngine{nullptr}
		{
		}

		RequestChangesGuard(RequestChangesGuard&& other)
			: RequestChangesGuard()
		{
			std::swap(other.m_audioEngine, m_audioEngine);
		}

		// Disallow copy.
		RequestChangesGuard(const RequestChangesGuard&) = delete;
		RequestChangesGuard& operator=(const RequestChangesGuard&) = delete;

		~RequestChangesGuard() {
			if (m_audioEngine) {
				m_audioEngine->doneChangeInModel();
			}
		}

		explicit operator bool() const { return m_audioEngine != nullptr; }

	private:
		AudioEngine* m_audioEngine;
	};

	void initDevices();
	void clear();
	void clearNewPlayHandles();


	// audio-device-stuff

	bool renderOnly() const { return m_renderOnly; }
	// Returns the current audio device's name. This is not necessarily
	// the user's preferred audio device, in case you were thinking that.
	inline const QString & audioDevName() const
	{
		return m_audioDevName;
	}
	inline bool audioDevStartFailed() const
	{
		return m_audioDevStartFailed;
	}

	//! Set new audio device. Old device will be deleted,
	//! unless it's stored using storeAudioDevice
	void setAudioDevice(AudioDevice* _dev, bool startNow);
	//! Notify the GUI that a backend detected an input/output device route change.
	void notifyAudioDeviceChanged(
		bool input, const QString& previousDevice, const QString& currentDevice, bool available);
	void storeAudioDevice();
	void restoreAudioDevice();
	inline AudioDevice * audioDev()
	{
		return m_audioDev;
	}


	// audio-bus-handle-stuff
	void addAudioBusHandle(AudioBusHandle* busHandle);

	void removeAudioBusHandle(AudioBusHandle* busHandle);
	auto audioBusHandles() const -> const std::vector<AudioBusHandle*>&
	{
		return m_audioBusHandles;
	}


	// MIDI-client-stuff
	inline const QString & midiClientName() const
	{
		return m_midiClientName;
	}

	inline MidiClient * midiClient()
	{
		return m_midiClient;
	}


	// play-handle stuff
	bool addPlayHandle( PlayHandle* handle );

	void removePlayHandle( PlayHandle* handle );

	inline PlayHandleList& playHandles()
	{
		return m_playHandles;
	}

	void removePlayHandlesOfTypes(Track * track, PlayHandle::Types types);

	AudioEngineProfiler& profiler()
	{
		return m_profiler;
	}

	int cpuLoad() const
	{
		return m_profiler.cpuLoad();
	}

	int detailLoad(const AudioEngineProfiler::DetailType type) const
	{
		return m_profiler.detailLoad(type);
	}

	sample_rate_t baseSampleRate() const { return m_baseSampleRate; }
	void setBaseSampleRate(sample_rate_t sampleRate) { m_baseSampleRate = sampleRate; }


	sample_rate_t outputSampleRate() const
	{
		return m_audioDev != nullptr ? m_audioDev->sampleRate() : m_baseSampleRate;
	}
	


	inline float masterGain() const
	{
		return m_masterGain;
	}

	inline void setMasterGain(const float mo)
	{
		m_masterGain = mo;
	}


	static inline sample_t clip(const sample_t s)
	{
		if (s > 1.0f)
		{
			return 1.0f;
		}
		else if (s < -1.0f)
		{
			return -1.0f;
		}
		return s;
	}

	//! Transparent C1-smooth soft-knee ceiling for live hardware DAC output.
	//! Bit-exact 1:1 for |s| <= 0.95; smoothly compresses > 0.95 into (0.95, 1.0)
	//! so overlapping rapid-glissando voices never brickwall-clip into pops.
	static inline sample_t softLimitHardwareSample(const sample_t s)
	{
		constexpr float threshold = 0.95f;
		constexpr float headroom = 1.0f - threshold;
		const float absS = std::abs(s);
		if (absS <= threshold) { return s; }
		if (!std::isfinite(s)) { return 0.0f; }
		const float limited = threshold + headroom * std::tanh((absS - threshold) / headroom);
		return s < 0.0f ? -limited : limited;
	}


	bool criticalXRuns() const;

	/**
	 * @brief Selectable capture sources for recordable tracks.
	 *
	 * Sources are backend-specific per-track endpoints such as devices or named
	 * JACK ports.
	 */
	auto inputSources() const -> std::vector<AudioInputSource>;
	void notifyInputSourcesChanged() { emit inputSourcesChanged(); }

	//! @returns the source with @a id, or std::nullopt when it is unavailable.
	auto inputSource(const QString& id) const -> std::optional<AudioInputSource>;
	void setTrackInputSource(quint64 id, const QString& sourceId);

	/**
	 * @brief Registers a backend-exposed input for one recordable track.
	 *
	 * Allocation happens on the model thread. The backend receives a request
	 * to create routable capture ports with the same id.
	 */
	void registerTrackInput(quint64 id, const QString& name, ch_cnt_t channels);
	void unregisterTrackInput(quint64 id);
	void renameTrackInput(quint64 id, const QString& name);
	auto hasTrackInput(quint64 id) const -> bool;
	auto trackInputSource(quint64 id, const QString& displayName) const
		-> std::optional<AudioInputSource>;

	//! Publishes backend track-port audio. Real-time safe in normal use.
	void pushTrackInputFrames(quint64 id, PlanarBufferView<const float> frames);
	void pushTrackInputFrames(quint64 id, PlanarBufferView<const float> frames, std::uint64_t startSample);
	void pushTrackInputFrames(quint64 id, InterleavedBufferView<const float> frames);
	void pushTrackInputFrames(quint64 id, InterleavedBufferView<const float> frames, std::uint64_t startSample);
	//! Changes the active source channel count at a backend-controlled safe boundary.
	void setTrackInputChannels(quint64 id, ch_cnt_t channels);
	auto trackInputChannels(quint64 id) const -> ch_cnt_t;

	//! @returns the last drained block for a track input port.
	auto trackInputBuffer(quint64 id) const -> PlanarBufferView<const float>;
	auto trackInputStartSample(quint64 id) const -> std::uint64_t;
	auto trackInputDroppedFrames(quint64 id) const -> std::uint64_t;
	auto trackInputClockGap(quint64 id) const -> bool;
	void resetTrackInputClockGap(quint64 id);
	void setInputBlockStamp(std::uint64_t sample) { m_inputBlockStamp.store(sample, std::memory_order_relaxed); }
	auto inputBlockStamp() const -> std::uint64_t { return m_inputBlockStamp.load(std::memory_order_relaxed); }

	//! Monotonic arrival time of an input event (steady clock domain).
	using InputClockTime = std::chrono::steady_clock::time_point;

	//! Publishes the session sample at the first frame of an audio block, and
	//! the monotonic time at which that frame is rendered. The engine publishes
	//! this at every rendered period; a capture start inside the block is
	//! derived from the same mapping, so count-in and trigger transitions do not
	//! shift it by an intra-block offset.
	void setInputClockAnchor(std::uint64_t sample, InputClockTime time);
	//! Invalidates the arrival-time mapping. Called when a recording session
	//! restarts its sample clock at zero.
	void resetInputClockAnchor();
	//! @returns the session sample for an input arrival time, or std::nullopt
	//! before the first anchor is published. Does not allocate or block, so
	//! input callbacks can call it.
	auto inputSampleForTime(InputClockTime time) const -> std::optional<std::uint64_t>;
	//! Drains queued capture blocks into the snapshot the record handle reads.
	void drainTrackInputFrames();
	//! Records that an assigned capture failed to open or its reader exited.
	void setTrackInputCaptureFailed(quint64 id, bool failed);
	auto trackInputCaptureFailed(quint64 id) const -> bool;

	/**
	 * @returns The internal buffer size used by audio plugins and other processing done within the audio engine.
	 * Its value is @ref DEFAULT_BUFFER_SIZE or @ref framesPerAudioBuffer(), whichever is lower.
	 * @see renderNextPeriod()
	 */
	f_cnt_t framesPerPeriod() const { return m_framesPerPeriod; }

	/**
	 * @returns The buffer size used by the configured @ref AudioDevice "output audio device". It is in the range
	 * of @ref MINIMUM_BUFFER_SIZE and @ref MAXIMUM_BUFFER_SIZE.
	 * @note This should not be needed for a majority of cases. Currently, it's only being used to set up the
	 * audio devices. This member function may be removed in a later refactor.
	 */
	f_cnt_t framesPerAudioBuffer() const { return m_framesPerAudioBuffer; }

	/**
	 * @brief Renders the next audio period into the master layout buffer.
	 *
	 * An audio period is a fixed-size chunk of audio the engine generates, and represents a single cycle of the
	 * engine's output. The rendering is chunked into smaller periods to timely handle per-buffer updates like
	 * non-sample-accurate automation, as well as to improve memory cache performance.
	 */
	void renderNextPeriod();

	/**
	 * @brief Renders an audio buffer into @a dst.
	 *
	 * Renders @ref renderNextPeriod() "audio periods" into @a dst. If @a dst is not a multiple of the period
	 * size, the remaining frames are partially rendered (an extra period may be rendered in such cases, which can
	 * degrade performance).
	 *
	 * If @a dst has 1 channel, the channels are averaged to mono.
	 * If @a dst has 2 channels, the channels are directly copied.
	 * If @a dst has more than 2 channels, the stereo channels are copied and the rest are zero-filled.
	 *
	 * @param dst An audio buffer view to write into. Both interleaved and planar overloads are provided.
	 */
	void renderNextBuffer(InterleavedBufferView<float> dst) { renderNextBuffer<InterleavedBufferView<float>>(dst); }

	//! @copydoc renderNextBuffer(InterleavedBufferView<float>)
	void renderNextBuffer(PlanarBufferView<float> dst) { renderNextBuffer<PlanarBufferView<float>>(dst); }

	/**
	 * @brief Changes the master bus layout used for rendering and export.
	 *
	 * Reallocates the engine-owned master buffers while the audio thread is
	 * paused. The mixer calls this when the master channel layout changes.
	 */
	void setMasterLayout(const AudioChannelLayout& layout);
	auto masterLayout() const -> const AudioChannelLayout& { return m_masterLayout; }

	//! @returns the last rendered master period in the master channel layout.
	auto renderedMasterBuffer() const -> PlanarBufferView<const float>
	{
		if (!m_masterBufferRead) { return {}; }
		return logicalBuffers(*m_masterBufferRead, m_masterLayout);
	}

	//! Copies a stereo downmix of the last rendered master period into @a dst
	//! for UI visualization without blocking the audio callback.
	auto copyRenderedMasterStereo(SampleFrame* dst, f_cnt_t maxFrames) const -> bool;

	//! Block until a change in model can be done (i.e. wait for audio thread)
	void requestChangeInModel();
	void doneChangeInModel();
	auto tryRequestChangeInModel() -> bool;
	static auto isRenderingThread() -> bool;
	static void setRenderingThread(bool rendering);

	RequestChangesGuard requestChangesGuard()
	{
		return RequestChangesGuard{this};
	}
	RequestChangesGuard tryRequestChangesGuard() { return RequestChangesGuard{this, true}; }
	//! Like requestChangesGuard(), but returns an inert guard while no engine exists.
	static RequestChangesGuard modelChangesGuard();

	static bool isAudioDevNameValid(QString name);
	static bool isMidiDevNameValid(QString name);

	//! @returns true if sanitization of inf/nan values is enabled
	bool sanitizationEnabled() { return m_sanitizationEnabled.load(std::memory_order_relaxed); }

	//! Enable/disable sanitization of inf/nan values
	void setSanitizationEnabled(bool enabled) { m_sanitizationEnabled.store(enabled, std::memory_order_relaxed); }

	//! Optional live HRTF binaural monitoring when listening to surround projects on stereo headphones.
	auto hrtfEnabled() const -> bool { return m_hrtfEnabled.load(std::memory_order_acquire); }
	void setHrtfEnabled(bool enabled);

signals:
	void qualitySettingsChanged();
	void sampleRateChanged();
	void inputSourcesChanged();
	void hrtfChanged(bool enabled);
	void audioDeviceChanged(
		bool input, const QString& previousDevice, const QString& currentDevice, bool available);


private:
	template<typename Buffer>
	void pushTrackInputFramesImpl(quint64 id, Buffer frames, std::uint64_t startSample);

	void renderNextBuffer(AudioBufferView<float> auto dst)
	{
		const auto guard = requestChangesGuard();
		if (!m_masterBufferRead || dst.channels() == 0) { return; }
		beginRenderCallback();

		auto source = logicalBuffers(*m_masterBufferRead, m_masterLayout);
		auto sourceChannels = source.channels();
		std::array<float, MaxChannelsPerAudioBuffer> sourceFrame{};

		for (auto frame = f_cnt_t{0}; frame < dst.frames(); ++frame)
		{
			if (m_outputBufferReadIndex >= m_framesPerPeriod) { m_outputBufferReadIndex = 0; }
			if (m_outputBufferReadIndex == 0)
			{
				// A period starts at this offset in the device callback. Keep
				// that offset so its sample/time correlation is not compressed
				// when several periods are rendered in one callback.
				m_renderCallbackFrame = frame;
				renderNextPeriod();
				source = logicalBuffers(*m_masterBufferRead, m_masterLayout);
				sourceChannels = source.channels();
			}

			const bool useHrtf = dst.channels() == DEFAULT_CHANNELS
				&& m_hrtfEnabled.load(std::memory_order_acquire)
				&& m_masterLayout.channels() > DEFAULT_CHANNELS
				&& m_hrtfOutputRead.size() >= static_cast<std::size_t>(m_framesPerPeriod);

			if (useHrtf)
			{
				const auto& binaural = m_hrtfOutputRead[static_cast<std::size_t>(m_outputBufferReadIndex)];
				dst.sample(0, frame) = softLimitHardwareSample(binaural[0]);
				dst.sample(1, frame) = softLimitHardwareSample(binaural[1]);
				++m_outputBufferReadIndex;
				continue;
			}

			for (ch_cnt_t channel = 0; channel < sourceChannels; ++channel)
			{
				sourceFrame[channel] = source.bufferPtr(channel)[m_outputBufferReadIndex];
			}

			if (dst.channels() == 1 || dst.channels() == 2)
			{
				float left = 0.f;
				float right = 0.f;
				downmixFrameToStereo(sourceFrame.data(), m_masterLayout, left, right);
				if (dst.channels() == 1)
				{
					dst.sample(0, frame) = softLimitHardwareSample(0.5f * (left + right));
				}
				else
				{
					dst.sample(0, frame) = softLimitHardwareSample(left);
					dst.sample(1, frame) = softLimitHardwareSample(right);
				}
			}
			else
			{
				// Hardware layouts do not carry roles, so bind the count to the
				// standard speaker order. Conversion never discards a source
				// channel: unmatched roles fold into the front pair.
				const auto dstLayout = AudioChannelLayout::standard(dst.channels());
				std::array<float, MaxChannelsPerAudioBuffer> destinationFrame{};
				addFrameConverted(sourceFrame.data(), m_masterLayout,
					destinationFrame.data(), dstLayout);
				for (ch_cnt_t channel = 0; channel < dst.channels(); ++channel)
				{
					dst.sample(channel, frame) = softLimitHardwareSample(destinationFrame[channel]);
				}
			}

			++m_outputBufferReadIndex;
		}
		endRenderCallback();
	}

	AudioEngine( bool renderOnly );
	~AudioEngine() override;

	void startProcessing() { m_audioDev->startProcessing(); }
	void stopProcessing() { m_audioDev->stopProcessing(); }


	AudioDevice * tryAudioDevices();
	MidiClient * tryMidiClients();

	void beginRenderCallback();
	void endRenderCallback();
	//! Monotonic time of the first frame of the block being rendered.
	auto audioBlockStartTime() const -> InputClockTime;

	void renderStageNoteSetup(InputClockTime blockStartTime);
	void renderStageGraph();
	void renderStageMix();


	void swapBuffers();
	void prepareHrtfRendererLocked();

	void clearInternal();

	bool m_renderOnly;

	std::vector<AudioBusHandle*> m_audioBusHandles;

	f_cnt_t m_framesPerAudioBuffer;
	f_cnt_t m_framesPerPeriod;
	sample_rate_t m_baseSampleRate;

	static constexpr auto InputCaptureBlocks = 64;

	static constexpr auto MaxTrackInputs = std::size_t{64};

	struct TrackInputSlot
	{
		std::atomic<quint64> id{0};
		ch_cnt_t channels = 0;
		std::unique_ptr<AudioBuffer> queue;
		std::unique_ptr<AudioBuffer> snapshot;
		std::vector<f_cnt_t> blockFrames;
		std::array<std::uint64_t, InputCaptureBlocks> blockStartSample{};
		f_cnt_t queueBlockFrames = 0;
		f_cnt_t snapshotFrames = 0;
		std::uint64_t snapshotStartSample = 0;
		std::atomic_bool clockGap{false};
		std::atomic<std::uint32_t> readIndex{0};
		std::atomic<std::uint32_t> writeIndex{0};
		std::atomic<std::uint64_t> droppedFrames{0};
		std::atomic_bool captureFailed{false};
	};

	std::array<TrackInputSlot, MaxTrackInputs> m_trackInputs;
	std::atomic<std::uint64_t> m_inputBlockStamp{0};
	//! Seqlock-protected anchor from a steady-clock arrival time to the session
	//! sample clock. Published at audio block boundaries, so sample, time and
	//! rate agree for the block being rendered.
	std::atomic<std::uint32_t> m_inputClockGeneration{0};
	std::atomic<std::uint64_t> m_inputClockSample{0};
	std::atomic<std::int64_t> m_inputClockTime{0};
	std::atomic<sample_rate_t> m_inputClockRate{0};
	//! Audio-thread-only state for the current device callback. A callback can
	//! render several engine periods; their block times advance by elapsed
	//! frames rather than by however long each period took to render.
	bool m_renderCallbackActive = false;
	InputClockTime m_renderCallbackStart{};
	sample_rate_t m_renderCallbackRate = 0;
	f_cnt_t m_renderCallbackFrame = 0;
	mutable std::mutex m_trackInputMutex;

	f_cnt_t m_outputBufferReadIndex;

	//! Master-layout render buffers. Hardware devices and UI visualization
	//! read/downmix from these directly.
	AudioChannelLayout m_masterLayout;
	std::unique_ptr<AudioBuffer> m_masterBufferRead;
	std::unique_ptr<AudioBuffer> m_masterBufferWrite;
	HrtfBinauralRenderer m_hrtfRenderer;
	std::vector<SampleFrame> m_hrtfOutputRead;

	// worker thread stuff
	std::vector<AudioEngineWorkerThread *> m_workers;
	int m_numWorkers;

	// playhandle stuff
	PlayHandleList m_playHandles;
	// place where new playhandles are added temporarily
	LocklessList<PlayHandle *> m_newPlayHandles;
	ConstPlayHandleList m_playHandlesToRemove;

	float m_masterGain;

	// audio device stuff
	void doSetAudioDevice( AudioDevice *_dev );
	AudioDevice * m_audioDev;
	AudioDevice * m_oldAudioDev;
	QString m_audioDevName;
	bool m_audioDevStartFailed;

	// MIDI device stuff
	MidiClient * m_midiClient;
	QString m_midiClientName;

	AudioEngineProfiler m_profiler;

	bool m_clearSignal;
	std::atomic<bool> m_sanitizationEnabled = false;
	std::atomic<bool> m_hrtfEnabled{false};

	mutable std::recursive_mutex m_changeMutex;

	friend class Engine;
	friend class AudioEngineWorkerThread;
	friend class ProjectRenderer;
} ;

} // namespace mxm

#endif // MXM_AUDIO_ENGINE_H
