
/*
 * SamplePlayHandle.h - play-handle for playing a sample
 *
 * Copyright (c) 2005-2014 Tobias Doerffel <tobydox/at/users.sourceforge.net>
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

#ifndef MXM_SAMPLE_PLAY_HANDLE_H
#define MXM_SAMPLE_PLAY_HANDLE_H

#include <memory>

#include "AudioBuffer.h"
#include "AudioChannelLayout.h"
#include "PlayHandle.h"
#include "Sample.h"
#include "Track.h"

namespace mxm
{


class PatternTrack;
class SampleClip;
class Track;


class MXM_EXPORT SamplePlayHandle : public PlayHandle
{
public:
	SamplePlayHandle(Sample* sample, bool ownAudioBusHandle = true);
	SamplePlayHandle( const QString& sampleFile );
	SamplePlayHandle( SampleClip* clip );
	~SamplePlayHandle() override;

	inline bool affinityMatters() const override
	{
		return true;
	}


	void play( SampleFrame* buffer ) override;
	bool isFinished() const override;

	bool isFromTrack( const Track * _track ) const override;

	f_cnt_t totalFrames() const;
	inline f_cnt_t framesDone() const
	{
		return( m_frame );
	}
	void setDoneMayReturnTrue( bool _enable )
	{
		m_doneMayReturnTrue = _enable;
	}

	void setPatternTrack(PatternTrack* pt)
	{
		m_patternTrack = pt;
	}

	auto multichannelBuffer() -> AudioBuffer* override;
	auto multichannelLayout() const -> AudioChannelLayout override;
	void prepareForBusLayout(const AudioChannelLayout& layout, f_cnt_t frames) override;

private:
	Sample::PlaybackState m_state;
	std::unique_ptr<AudioBuffer> m_multichannelBuffer;
	AudioChannelLayout m_multichannelLayout;
	std::unique_ptr<Sample::PlaybackState> m_multichannelState;
	bool m_useMultichannel = false;
	f_cnt_t m_frame = 0;
	Sample* m_sample = nullptr;
	Track* m_track = nullptr;
	PatternTrack* m_patternTrack = nullptr;
	bool m_doneMayReturnTrue = true;
	bool m_ownAudioBusHandle = false;
	Track::MuteGroupChoke m_choke;
} ;


} // namespace mxm

#endif // MXM_SAMPLE_PLAY_HANDLE_H
