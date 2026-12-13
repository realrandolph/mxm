/*
 * AudioPulseAudio.cpp - device-class which implements PulseAudio-output
 *
 * Copyright (c) 2008-2014 Tobias Doerffel <tobydox/at/users.sourceforge.net>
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

#include <algorithm>
#include <cmath>

#include <QFormLayout>
#include <QLineEdit>
#include <QShowEvent>

#include "AudioPulseAudio.h"

#ifdef MXM_HAVE_PULSEAUDIO

#include "ConfigManager.h"
#include "LcdSpinBox.h"
#include "AudioBufferView.h"
#include "AudioEngine.h"
#include "Engine.h"

namespace mxm
{

namespace
{

constexpr auto CaptureChannels = ch_cnt_t{2};

struct SourceEnumeration
{
	pa_threaded_mainloop* loop = nullptr;
	std::vector<AudioInputSource> sources;
	QString defaultSourceName;
	ch_cnt_t defaultSourceChannels = 0;
};

auto sourceChannelCount(const pa_source_info* info) -> ch_cnt_t
{
	const auto channels = info->sample_spec.channels > 0
		? info->sample_spec.channels : info->channel_map.channels;
	if (channels == 0) { return CaptureChannels; }
	return std::clamp<ch_cnt_t>(channels, 1, CaptureChannels);
}

void serverInfoCallback(pa_context*, const pa_server_info* info, void* userdata)
{
	auto& enumeration = *static_cast<SourceEnumeration*>(userdata);
	if (info && info->default_source_name)
	{
		enumeration.defaultSourceName = QString::fromUtf8(info->default_source_name);
	}
	// Every callback that can complete the operation must wake the waiter,
	// otherwise the thread waiting on the operation state blocks forever.
	pa_threaded_mainloop_signal(enumeration.loop, 0);
}

void enumerationStateCallback(pa_context* context, void* userdata)
{
	const auto state = pa_context_get_state(context);
	if (state == PA_CONTEXT_READY || state == PA_CONTEXT_FAILED || state == PA_CONTEXT_TERMINATED)
	{
		pa_threaded_mainloop_signal(static_cast<pa_threaded_mainloop*>(userdata), 0);
	}
}

//! Waits for an operation while the caller holds the mainloop lock. Callbacks
//! run once the wait releases the lock and must signal on completion.
void waitForOperation(pa_threaded_mainloop* loop, pa_context* context, pa_operation* operation)
{
	while (pa_operation_get_state(operation) == PA_OPERATION_RUNNING
		&& PA_CONTEXT_IS_GOOD(pa_context_get_state(context)))
	{
		pa_threaded_mainloop_wait(loop);
	}
}

void sourceInfoCallback(pa_context*, const pa_source_info* info, int eol, void* userdata)
{
	auto& enumeration = *static_cast<SourceEnumeration*>(userdata);
	if (eol != 0)
	{
		// A negative end-of-list value reports an error; wake the waiter for
		// both successful and failed enumeration, or the wait never returns.
		pa_threaded_mainloop_signal(enumeration.loop, 0);
		return;
	}
	if (!info || !info->name) { return; }

	const auto name = QString::fromUtf8(info->name);
	if (name.isEmpty()) { return; }
	auto description = info->description ? QString::fromUtf8(info->description) : QString{};
	if (info->monitor_of_sink != PA_INVALID_INDEX)
	{
		const auto sink = info->monitor_of_sink_name
			? QString::fromUtf8(info->monitor_of_sink_name) : name;
		description += QObject::tr(" (monitor of %1)").arg(sink);
	}
	const auto channels = sourceChannelCount(info);
	if (name == enumeration.defaultSourceName) { enumeration.defaultSourceChannels = channels; }
	enumeration.sources.push_back(makeAudioInputSource(
		QStringLiteral("pulse-source:") + name,
		description.isEmpty() ? name : description,
		channels,
		{name}));
}

//! Enumerates capture sources with a temporary connection so that device
//! discovery never interferes with the playback or track-input mainloops.
auto enumeratePulseSources() -> SourceEnumeration
{
	auto result = SourceEnumeration{};
	auto* loop = pa_threaded_mainloop_new();
	if (!loop) { return result; }
	if (pa_threaded_mainloop_start(loop) < 0)
	{
		pa_threaded_mainloop_free(loop);
		return result;
	}

	pa_threaded_mainloop_lock(loop);
	auto* context = pa_context_new(pa_threaded_mainloop_get_api(loop), "mxm source enumeration");
	if (!context)
	{
		pa_threaded_mainloop_unlock(loop);
		pa_threaded_mainloop_stop(loop);
		pa_threaded_mainloop_free(loop);
		return result;
	}

	pa_context_set_state_callback(context, enumerationStateCallback, loop);
	auto connected = pa_context_connect(context, nullptr, PA_CONTEXT_NOFLAGS, nullptr) >= 0;
	while (connected)
	{
		const auto state = pa_context_get_state(context);
		if (state == PA_CONTEXT_READY) { break; }
		if (!PA_CONTEXT_IS_GOOD(state)) { connected = false; break; }
		pa_threaded_mainloop_wait(loop);
	}

	if (connected)
	{
		auto enumeration = SourceEnumeration{loop, {}, {}, 0};
		if (auto* operation = pa_context_get_server_info(context, serverInfoCallback, &enumeration))
		{
			waitForOperation(loop, context, operation);
			pa_operation_unref(operation);
		}
		if (auto* operation = pa_context_get_source_info_list(context, sourceInfoCallback, &enumeration))
		{
			waitForOperation(loop, context, operation);
			pa_operation_unref(operation);
		}
		result = std::move(enumeration);
	}

	pa_context_disconnect(context);
	pa_context_unref(context);
	pa_threaded_mainloop_unlock(loop);
	pa_threaded_mainloop_stop(loop);
	pa_threaded_mainloop_free(loop);
	return result;
}

} // namespace

static void stream_write_callback(pa_stream *s, size_t length, void *userdata)
{
	static_cast<AudioPulseAudio *>( userdata )->streamWriteCallback( s, length );
}

AudioPulseAudio::AudioPulseAudio(bool& _success_ful, AudioEngine* _audioEngine)
	: AudioDevice(std::clamp<ch_cnt_t>(
					  ConfigManager::inst()->value("audiopa", "channels").toInt(), DEFAULT_CHANNELS, DEFAULT_CHANNELS),
		  _audioEngine)
	, m_s(nullptr)
	, m_latency(static_cast<double>(_audioEngine->framesPerAudioBuffer()) / sampleRate())
{
	_success_ful = false;

	m_sampleSpec.format = PA_SAMPLE_FLOAT32;
	m_sampleSpec.rate = sampleRate();
	m_sampleSpec.channels = channels();

	m_monitoredDevice = probeDevice();
	m_supportsCapture = !inputSources().empty();
	_success_ful = true;
}

AudioPulseAudio::~AudioPulseAudio()
{
	for (auto& [id, input] : m_trackInputs)
	{
		Q_UNUSED(id);
		closeTrackInput(input);
	}
	m_trackInputs.clear();
	teardownCaptureContext();
}

QString AudioPulseAudio::probeDevice()
{
	QString dev = ConfigManager::inst()->value( "audiopa", "device" );
	if( dev.isEmpty() )
	{
		if( getenv( "AUDIODEV" ) != nullptr )
		{
			return getenv( "AUDIODEV" );
		}
		return "default";
	}
	return dev;
}

QString AudioPulseAudio::resolvedDefaultDevice()
{
	if (getenv("PULSE_SINK") != nullptr)
	{
		return QString::fromLatin1(getenv("PULSE_SINK"));
	}
	if (getenv("AUDIODEV") != nullptr)
	{
		return QString::fromLatin1(getenv("AUDIODEV"));
	}
	if (Engine::audioEngine() && Engine::audioEngine()->audioDev())
	{
		auto* activeDev = dynamic_cast<AudioPulseAudio*>(Engine::audioEngine()->audioDev());
		if (activeDev)
		{
			const auto device = activeDev->monitoredDevice();
			if (!device.isEmpty() && device != QStringLiteral("default")) { return device; }
		}
	}

	return QStringLiteral("default");
}

QString AudioPulseAudio::monitoredDevice() const
{
	const std::lock_guard<std::mutex> lock(m_monitoredDeviceMutex);
	return m_monitoredDevice;
}

void AudioPulseAudio::setMonitoredDevice(const QString& device)
{
	const std::lock_guard<std::mutex> lock(m_monitoredDeviceMutex);
	m_monitoredDevice = device;
}




void AudioPulseAudio::startProcessingImpl()
{
	start(QThread::HighPriority);
}




void AudioPulseAudio::stopProcessingImpl()
{
	stopProcessingThread( this );
}


static void stream_moved_callback(pa_stream* s, void* userdata)
{
	static_cast<AudioPulseAudio*>(userdata)->streamMovedCallback(s);
}

void AudioPulseAudio::streamMovedCallback(pa_stream* s)
{
	const char* sinkName = pa_stream_get_device_name(s);
	const QString newDevice = sinkName ? QString::fromUtf8(sinkName) : QString{};
	const auto previousDevice = monitoredDevice();
	if (!newDevice.isEmpty() && newDevice != previousDevice)
	{
		setMonitoredDevice(newDevice);
		reportDeviceChange(false, previousDevice, newDevice, true);
	}
}

static void stream_state_callback( pa_stream *s, void * userdata )
{
	static_cast<AudioPulseAudio*>(userdata)->streamStateCallback(s);
}

void AudioPulseAudio::streamStateCallback( pa_stream *s )
{
	switch( pa_stream_get_state( s ) )
	{
		case PA_STREAM_CREATING:
		case PA_STREAM_TERMINATED:
			break;

		case PA_STREAM_READY:
		{
			qDebug( "Stream successfully created\n" );
			const char* sinkName = pa_stream_get_device_name(s);
			if (sinkName)
			{
				setMonitoredDevice(QString::fromUtf8(sinkName));
			}
			break;
		}

		case PA_STREAM_FAILED:
		default:
		{
			qCritical( "Stream error: %s\n",
					pa_strerror(pa_context_errno(
						pa_stream_get_context( s ) ) ) );
			if (AudioDevice::isRunning() && !m_streamFailureReported.exchange(true, std::memory_order_acq_rel))
			{
				reportDeviceChange(false, monitoredDevice(), QString{}, false);
			}
			break;
		}
	}
}



static void context_state_callback(pa_context *c, void *userdata)
{
	static_cast<AudioPulseAudio*>(userdata)->contextStateCallback(c);
}

void AudioPulseAudio::contextStateCallback(pa_context *c)
{
	switch( pa_context_get_state( c ) )
	{
		case PA_CONTEXT_CONNECTING:
		case PA_CONTEXT_AUTHORIZING:
		case PA_CONTEXT_SETTING_NAME:
			break;

		case PA_CONTEXT_READY:
		{
			qDebug( "Connection established.\n" );
			m_s = pa_stream_new( c, "mxm", &m_sampleSpec,  nullptr);
			pa_stream_set_state_callback( m_s, stream_state_callback, this );
			pa_stream_set_write_callback( m_s, stream_write_callback, this );
			pa_stream_set_moved_callback( m_s, stream_moved_callback, this );

			pa_buffer_attr buffer_attr;

			buffer_attr.maxlength = (uint32_t)(-1);

			// play silence in case of buffer underrun instead of using default rewind
			buffer_attr.prebuf = 0;

			buffer_attr.minreq = (uint32_t)(-1);
			buffer_attr.fragsize = (uint32_t)(-1);

			// ask PulseAudio for the desired latency (which might not be approved)
			buffer_attr.tlength = pa_usec_to_bytes(m_latency * PA_USEC_PER_MSEC, &m_sampleSpec);

			pa_stream_connect_playback( m_s, nullptr, &buffer_attr,
										PA_STREAM_ADJUST_LATENCY,
										nullptr,	// volume
										nullptr );
			signalConnected( true );
			break;
		}

		case PA_CONTEXT_TERMINATED:
			break;

		case PA_CONTEXT_FAILED:
		default:
		{
			qCritical( "Connection failure: %s\n", pa_strerror( pa_context_errno( c ) ) );
			signalConnected( false );
			if (m_connected && AudioDevice::isRunning() && !m_streamFailureReported.exchange(true, std::memory_order_acq_rel))
			{
				reportDeviceChange(false, monitoredDevice(), QString{}, false);
			}
			break;
		}
	}
}




void AudioPulseAudio::run()
{
	pa_mainloop * mainLoop = pa_mainloop_new();
	if( !mainLoop )
	{
		qCritical( "pa_mainloop_new() failed.\n" );
		return;
	}
	pa_mainloop_api * mainloop_api = pa_mainloop_get_api( mainLoop );

	pa_context *context = pa_context_new( mainloop_api, "mxm" );
	if ( context == nullptr )
	{
		qCritical( "pa_context_new() failed." );
		return;
	}

	m_connected = false;

	pa_context_set_state_callback( context, context_state_callback, this  );
	// connect the context
	pa_context_connect( context, nullptr, (pa_context_flags) 0, nullptr );

	while (!m_connectedSemaphore.tryAcquire()) {
		pa_mainloop_iterate(mainLoop, 1, nullptr);
	}

	// run the main loop
	if( m_connected )
	{
		int ret = 0;
		while (AudioDevice::isRunning() && pa_mainloop_iterate(mainLoop, 1, &ret) >= 0) {}

		pa_stream_disconnect( m_s );
		pa_stream_unref( m_s );
	}
	else
	{
		while (AudioDevice::isRunning())
		{
			audioEngine()->renderNextPeriod();
		}
	}

	pa_context_disconnect( context );
	pa_context_unref( context );

	pa_mainloop_free( mainLoop );
}

auto AudioPulseAudio::hardwareLatencyFrames() const -> f_cnt_t
{
	const auto reported = m_reportedLatencyFrames.load(std::memory_order_relaxed);
	if (reported > 0) { return reported; }
	return static_cast<f_cnt_t>(std::llround(std::max(0.0, m_latency) * static_cast<double>(sampleRate())));
}

void AudioPulseAudio::streamWriteCallback(pa_stream*, size_t)
{
	if (m_s)
	{
		pa_usec_t usec = 0;
		int negative = 0;
		if (pa_stream_get_latency(m_s, &usec, &negative) == 0 && !negative)
		{
			const auto frames = static_cast<f_cnt_t>(
				(static_cast<double>(usec) / static_cast<double>(PA_USEC_PER_SEC))
				* static_cast<double>(sampleRate()));
			m_reportedLatencyFrames.store(frames, std::memory_order_relaxed);
		}
	}
	auto buf = static_cast<void*>(nullptr);
	auto maxBufSizeInBytes = audioEngine()->framesPerAudioBuffer() * channels() * sizeof(float);

	if (pa_stream_begin_write(m_s, &buf, &maxBufSizeInBytes) != 0 || !buf) { return; }

	const auto numSamples = maxBufSizeInBytes / sizeof(float);
	const auto numFrames = numSamples / channels();

	if (!AudioDevice::isRunning())
	{
		std::fill_n(static_cast<float*>(buf), numSamples, 0.f);
	}
	else
	{
		audioEngine()->renderNextBuffer({static_cast<float*>(buf), channels(), numFrames});
	}

	pa_stream_write(m_s, buf, maxBufSizeInBytes, nullptr, 0, PA_SEEK_RELATIVE);
}




void AudioPulseAudio::signalConnected( bool connected )
{
	if( !m_connected )
	{
		m_connected = connected;
		m_connectedSemaphore.release();
	}
}




auto AudioPulseAudio::inputSources() const -> std::vector<AudioInputSource>
{
	auto enumeration = enumeratePulseSources();
	if (!enumeration.sources.empty())
	{
		const auto channels = enumeration.defaultSourceChannels > 0
			? enumeration.defaultSourceChannels : CaptureChannels;
		enumeration.sources.insert(enumeration.sources.begin(), makeAudioInputSource(
			QString::fromLatin1(SystemDefaultInputSourceId), QObject::tr("System Default"),
			channels,
			{QString::fromLatin1(SystemDefaultInputSourceId)}));
	}
	return enumeration.sources;
}




auto AudioPulseAudio::registerTrackInputPort(quint64 id, const QString& name, ch_cnt_t channels) -> bool
{
	Q_UNUSED(name);
	if (id == 0 || channels == 0 || channels > CaptureChannels) { return false; }
	auto& input = m_trackInputs[id];
	closeTrackInput(input);
	input = TrackInput{this, audioEngine(), id, nullptr, channels};
	return true;
}




void AudioPulseAudio::unregisterTrackInputPort(quint64 id)
{
	const auto found = m_trackInputs.find(id);
	if (found == m_trackInputs.end()) { return; }
	closeTrackInput(found->second);
	m_trackInputs.erase(found);
}




void AudioPulseAudio::setTrackInputSource(quint64 id, const QStringList& endpointPorts)
{
	const auto found = m_trackInputs.find(id);
	if (found == m_trackInputs.end()) { return; }
	auto& input = found->second;
	closeTrackInput(input);
	if (endpointPorts.isEmpty())
	{
		audioEngine()->setTrackInputCaptureFailed(id, false);
		return;
	}

	if (!ensureCaptureContext())
	{
		qWarning("PulseAudio: no capture connection available for track input.");
		audioEngine()->setTrackInputCaptureFailed(id, true);
		return;
	}
	input.channels = input.engine->trackInputChannels(id);
	if (input.channels == 0 || input.channels > CaptureChannels)
	{
		input.engine->setTrackInputCaptureFailed(id, true);
		return;
	}

	pa_sample_spec spec{};
	spec.format = PA_SAMPLE_FLOAT32;
	spec.rate = sampleRate();
	spec.channels = input.channels;

	pa_buffer_attr attributes{};
	attributes.maxlength = static_cast<uint32_t>(-1);
	attributes.tlength = static_cast<uint32_t>(-1);
	attributes.prebuf = static_cast<uint32_t>(-1);
	attributes.minreq = static_cast<uint32_t>(-1);
	attributes.fragsize = static_cast<uint32_t>(
		std::max<f_cnt_t>(audioEngine()->framesPerAudioBuffer(), 1)
		* input.channels * sizeof(float));

	pa_threaded_mainloop_lock(m_captureMainLoop);
	auto* stream = pa_stream_new(m_captureContext, "mxm track input", &spec, nullptr);
	if (!stream)
	{
		pa_threaded_mainloop_unlock(m_captureMainLoop);
		qWarning("PulseAudio: pa_stream_new() failed for track input.");
		audioEngine()->setTrackInputCaptureFailed(id, true);
		return;
	}
	pa_stream_set_read_callback(stream, captureReadCallback, &input);
	pa_stream_set_state_callback(stream, captureStreamStateCallback, &input);

	const auto isDefault = endpointPorts.front() == QLatin1String(SystemDefaultInputSourceId);
	const auto source = endpointPorts.front().toUtf8();
	if (pa_stream_connect_record(stream, isDefault ? nullptr : source.constData(), &attributes,
		PA_STREAM_ADJUST_LATENCY) < 0)
	{
		qWarning("PulseAudio: cannot open capture source '%s': %s",
			isDefault ? "System Default" : source.constData(),
			pa_strerror(pa_context_errno(m_captureContext)));
		pa_stream_unref(stream);
		pa_threaded_mainloop_unlock(m_captureMainLoop);
		audioEngine()->setTrackInputCaptureFailed(id, true);
		return;
	}
	input.stream = stream;
	pa_threaded_mainloop_unlock(m_captureMainLoop);
	audioEngine()->setTrackInputCaptureFailed(id, false);
}




void AudioPulseAudio::captureReadCallback(pa_stream* stream, size_t, void* userdata)
{
	auto& input = *static_cast<TrackInput*>(userdata);
	const auto running = input.device->AudioDevice::isRunning();
	while (pa_stream_readable_size(stream) > 0)
	{
		const void* data = nullptr;
		size_t bytes = 0;
		if (pa_stream_peek(stream, &data, &bytes) < 0) { return; }
		if (running && data && bytes > 0)
		{
			const auto frames = static_cast<f_cnt_t>(bytes / (input.channels * sizeof(float)));
			if (frames > 0)
			{
				input.engine->pushTrackInputFrames(input.trackId,
					InterleavedBufferView<const float>{static_cast<const float*>(data),
						input.channels, frames});
			}
		}
		pa_stream_drop(stream);
	}
}




void AudioPulseAudio::captureStreamStateCallback(pa_stream* stream, void* userdata)
{
	auto& input = *static_cast<TrackInput*>(userdata);
	if (pa_stream_get_state(stream) == PA_STREAM_FAILED)
	{
		qWarning("PulseAudio: track input stream failed: %s",
			pa_strerror(pa_context_errno(pa_stream_get_context(stream))));
		if (input.engine) { input.engine->setTrackInputCaptureFailed(input.trackId, true); }
	}
}




auto AudioPulseAudio::ensureCaptureContext() -> bool
{
	if (m_captureContext)
	{
		pa_threaded_mainloop_lock(m_captureMainLoop);
		const auto ready = pa_context_get_state(m_captureContext) == PA_CONTEXT_READY;
		pa_threaded_mainloop_unlock(m_captureMainLoop);
		return ready;
	}

	m_captureMainLoop = pa_threaded_mainloop_new();
	if (!m_captureMainLoop)
	{
		qWarning("PulseAudio: pa_threaded_mainloop_new() failed for capture.");
		return false;
	}
	if (pa_threaded_mainloop_start(m_captureMainLoop) < 0)
	{
		qWarning("PulseAudio: capture mainloop failed to start.");
		pa_threaded_mainloop_free(m_captureMainLoop);
		m_captureMainLoop = nullptr;
		return false;
	}

	pa_threaded_mainloop_lock(m_captureMainLoop);
	m_captureContext = pa_context_new(pa_threaded_mainloop_get_api(m_captureMainLoop), "mxm capture");
	if (!m_captureContext)
	{
		pa_threaded_mainloop_unlock(m_captureMainLoop);
		teardownCaptureContext();
		return false;
	}
	pa_context_set_state_callback(m_captureContext, enumerationStateCallback, m_captureMainLoop);
	if (pa_context_connect(m_captureContext, nullptr, PA_CONTEXT_NOFLAGS, nullptr) < 0)
	{
		pa_threaded_mainloop_unlock(m_captureMainLoop);
		teardownCaptureContext();
		return false;
	}

	for (;;)
	{
		const auto state = pa_context_get_state(m_captureContext);
		if (state == PA_CONTEXT_READY) { break; }
		if (!PA_CONTEXT_IS_GOOD(state))
		{
			pa_threaded_mainloop_unlock(m_captureMainLoop);
			teardownCaptureContext();
			return false;
		}
		pa_threaded_mainloop_wait(m_captureMainLoop);
	}
	pa_threaded_mainloop_unlock(m_captureMainLoop);
	return true;
}




void AudioPulseAudio::teardownCaptureContext()
{
	if (!m_captureMainLoop) { return; }

	pa_threaded_mainloop_lock(m_captureMainLoop);
	if (m_captureContext)
	{
		pa_context_disconnect(m_captureContext);
		pa_context_unref(m_captureContext);
		m_captureContext = nullptr;
	}
	pa_threaded_mainloop_unlock(m_captureMainLoop);

	pa_threaded_mainloop_stop(m_captureMainLoop);
	pa_threaded_mainloop_free(m_captureMainLoop);
	m_captureMainLoop = nullptr;
}




void AudioPulseAudio::closeTrackInput(TrackInput& input)
{
	if (!input.stream) { return; }
	if (m_captureMainLoop)
	{
		pa_threaded_mainloop_lock(m_captureMainLoop);
		pa_stream_set_read_callback(input.stream, nullptr, nullptr);
		pa_stream_set_state_callback(input.stream, nullptr, nullptr);
		pa_stream_disconnect(input.stream);
		pa_stream_unref(input.stream);
		pa_threaded_mainloop_unlock(m_captureMainLoop);
	}
	else
	{
		pa_stream_disconnect(input.stream);
		pa_stream_unref(input.stream);
	}
	input.stream = nullptr;
}




AudioPulseAudio::setupWidget::setupWidget( QWidget * _parent ) :
	AudioDeviceSetupWidget( AudioPulseAudio::name(), _parent )
{
	QFormLayout * form = new QFormLayout(this);

	const auto dev = ConfigManager::inst()->value( "audiopa", "device" );

	m_device = new QLineEdit( dev == QStringLiteral("default") ? QString{} : dev, this );
	m_device->setPlaceholderText( tr("[System Default]") );
	form->addRow(tr("Device"), m_device);

	auto m = new gui::LcdSpinBoxModel();
	m->setRange(DEFAULT_CHANNELS, DEFAULT_CHANNELS);
	m->setStep( 2 );
	m->setValue( ConfigManager::inst()->value( "audiopa",
										 "channels" ).toInt() );

	m_channels = new gui::LcdSpinBox( 1, this );
	m_channels->setModel( m );

	form->addRow(tr("Channels"), m_channels);
}

void AudioPulseAudio::setupWidget::showEvent( QShowEvent * _event )
{
	AudioDeviceSetupWidget::showEvent(_event);

	const auto resolvedDefault = AudioPulseAudio::resolvedDefaultDevice();
	const auto placeholder = resolvedDefault.isEmpty() || resolvedDefault == QStringLiteral("default")
		? tr("[System Default]")
		: QStringLiteral("%1 [%2]").arg(tr("[System Default]"), resolvedDefault);
	m_device->setPlaceholderText(placeholder);
}




AudioPulseAudio::setupWidget::~setupWidget()
{
	delete m_channels->model();
}




void AudioPulseAudio::setupWidget::saveSettings()
{
	ConfigManager::inst()->setValue( "audiopa", "device",
							m_device->text() );
	ConfigManager::inst()->setValue( "audiopa", "channels",
				QString::number( m_channels->value<int>() ) );
}

} // namespace mxm

#endif // MXM_HAVE_PULSEAUDIO
