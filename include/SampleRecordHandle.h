/*
 * SampleRecordHandle.h - play-handle for recording a sample
 *
 * Copyright (c) 2008 Csaba Hruska <csaba.hruska/at/gmail.com>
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

#ifndef MXM_SAMPLE_RECORD_HANDLE_H
#define MXM_SAMPLE_RECORD_HANDLE_H

#include <atomic>
#include <cstdint>
#include <memory>

#include <QPointer>
#include <vector>

#include "AudioBuffer.h"
#include "AudioBufferView.h"
#include "AudioChannelLayout.h"
#include "AudioInputSource.h"
#include "PlayHandle.h"

namespace mxm
{


class SampleBuffer;
class SampleCapture;
class SampleClip;
class SampleTrack;

struct SampleRecordSession
{
	std::atomic_bool active{true};
	std::atomic_uint64_t recordedFrames{0};
	std::uint64_t engineDroppedAtStart = 0;
	std::shared_ptr<SampleCapture> capture;
	AudioInputSource source;
	std::vector<ch_cnt_t> destinationChannels;
	quint64 trackInputId = 0;
	ch_cnt_t firstInputChannel = 0;
	std::atomic_bool inputUnavailable{false};
};


class SampleRecordHandle : public PlayHandle
{
public:
	SampleRecordHandle(SampleClip* clip, std::shared_ptr<SampleRecordSession> session);
	~SampleRecordHandle() override;

	void play( SampleFrame* _working_buffer ) override;
	bool isFinished() const override;

	bool isFromTrack( const Track * _track ) const override;

	auto multichannelBuffer() -> AudioBuffer* override
	{
		return m_useMultichannel ? m_multichannelBuffer.get() : nullptr;
	}

	auto multichannelLayout() const -> AudioChannelLayout override { return m_multichannelLayout; }
	void prepareForBusLayout(const AudioChannelLayout& layout, f_cnt_t frames) override;

private:
	void writeBuffer(PlanarBufferView<const float> frames, std::uint64_t blockStart);
	void monitor(PlanarBufferView<const float> frames, SampleFrame* workingBuffer,
		f_cnt_t outputFrames);

	SampleTrack * m_track;
	QPointer<SampleClip> m_clip;
	std::shared_ptr<SampleRecordSession> m_session;
	int m_recordChannel;
	bool m_inputMonitoring;
	bool m_useMultichannel = false;
	AudioChannelLayout m_multichannelLayout;
	std::unique_ptr<AudioBuffer> m_multichannelBuffer;
	std::vector<const float*> m_sourcePointers;

} ;


} // namespace mxm

#endif // MXM_SAMPLE_RECORD_HANDLE_H
