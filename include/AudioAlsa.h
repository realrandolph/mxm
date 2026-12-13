/*
 * AudioAlsa.h - device-class that implements ALSA-PCM-output
 *
 * Copyright (c) 2004-2009 Tobias Doerffel <tobydox/at/users.sourceforge.net>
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

#ifndef MXM_AUDIO_ALSA_H
#define MXM_AUDIO_ALSA_H

#include "mxmconfig.h"

#ifdef MXM_HAVE_ALSA

// older ALSA-versions might require this
#define ALSA_PCM_NEW_HW_PARAMS_API

#include <alsa/asoundlib.h>
#include <QThread>

#include <atomic>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "AudioDevice.h"

namespace mxm
{

class AudioAlsa : public QThread, public AudioDevice
{
	Q_OBJECT
public:
	/**
	 * @brief Contains the relevant information about available ALSA devices
	 */
	class DeviceInfo
	{
	public:
		DeviceInfo(QString const & deviceName, QString const & deviceDescription) :
			m_deviceName(deviceName),
			m_deviceDescription(deviceDescription)
		{}
		~DeviceInfo() = default;

		QString const & getDeviceName() const { return m_deviceName; }
		QString const & getDeviceDescription() const { return m_deviceDescription; }

	private:
		QString m_deviceName;
		QString m_deviceDescription;

	};

	using DeviceInfoCollection = std::vector<DeviceInfo>;

public:
	AudioAlsa( bool & _success_ful, AudioEngine* audioEngine );
	~AudioAlsa() override;

	inline static QString name()
	{
		return QT_TRANSLATE_NOOP( "AudioDeviceSetupWidget",
			"ALSA (Advanced Linux Sound Architecture)" );
	}

	static QString probeDevice();

	//! @brief Creates a list of all available devices.
	//!
	//! Uses the hints API of ALSA to collect all devices. This also includes plug devices. The reason to collect these
	//! and not the raw hardware devices (e.g. hw:0,0) is that hardware devices often have a very limited number of
	//! supported formats, etc. Plugs on the other hand are software components that map all types of formats and inputs
	//! to the hardware and therefore they are much more flexible and more what we want.
	//!
	//! @see Further helpful info at [http://jan.newmarch.name/LinuxSound/Sampled/Alsa](https://web.archive.org/web/20211204221331/http://jan.newmarch.name/LinuxSound/Sampled/Alsa/).
	//! @return A collection of devices found on the system.
	static DeviceInfoCollection getAvailableDevices();

private:
	void startProcessingImpl() override;
	void stopProcessingImpl() override;
	void run() override;

	auto supportsTrackInputPorts() const -> bool override;
	auto hardwareLatencyFrames() const -> f_cnt_t override { return static_cast<f_cnt_t>(m_bufferSize); }
	auto registerTrackInputPort(quint64 id, const QString& name, ch_cnt_t channels) -> bool override;
	void unregisterTrackInputPort(quint64 id) override;
	auto inputSources() const -> std::vector<AudioInputSource> override;
	void setTrackInputSource(quint64 id, const QStringList& endpointPorts) override;

	struct TrackCapture;
	struct DeviceCapture;

	void detachTrackCapture(TrackCapture& capture);
	void startDeviceCapture(DeviceCapture& capture);
	void stopDeviceCapture(DeviceCapture& capture);
	void stopTrackCaptures();
	void captureThread(DeviceCapture& capture);

	int setHWParams( const ch_cnt_t _channels, snd_pcm_access_t _access );
	int setSWParams();
	int handleError( int _err );


	snd_pcm_t * m_handle;

	snd_pcm_uframes_t m_bufferSize;
	snd_pcm_uframes_t m_periodSize;

	snd_pcm_hw_params_t * m_hwParams;
	snd_pcm_sw_params_t * m_swParams;

	QString m_monitoredDevice;
	std::atomic_bool m_deviceDisconnected{false};
	std::atomic_bool m_disconnectionReported{false};

	std::unordered_map<quint64, std::unique_ptr<TrackCapture>> m_trackCaptures;
	std::unordered_map<QString, std::unique_ptr<DeviceCapture>> m_deviceCaptures;
} ;

} // namespace mxm

#endif // MXM_HAVE_ALSA

#endif // MXM_AUDIO_ALSA_H
