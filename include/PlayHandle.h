/*
 * PlayHandle.h - base class PlayHandle - core of rendering engine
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

#ifndef MXM_PLAY_HANDLE_H
#define MXM_PLAY_HANDLE_H

#include <QList>
#include <QMutex>

#include "mxm_export.h"

#include "AudioChannelLayout.h"
#include "Flags.h"
#include "ThreadableJob.h"
#include "MxmTypes.h"

class QThread;

namespace mxm
{

class Track;
class AudioBuffer;
class AudioBusHandle;
class SampleFrame;

class MXM_EXPORT PlayHandle : public ThreadableJob
{
public:
	enum class Type
	{
		NotePlayHandle = 0x01,
		InstrumentPlayHandle = 0x02,
		SamplePlayHandle = 0x04,
		PresetPreviewHandle = 0x08,
		SampleRecordPlayHandle = 0x10
	} ;
	using Types = Flags<Type>;

	constexpr static std::size_t MaxNumber = 1024;

	PlayHandle( const Type type, f_cnt_t offset = 0 );

	PlayHandle & operator = ( PlayHandle & p )
	{
		m_type = p.m_type;
		m_offset = p.m_offset;
		m_affinity = p.m_affinity;
		m_usesBuffer = p.m_usesBuffer;
		m_audioBusHandle = p.m_audioBusHandle;
		return *this;
	}

	virtual ~PlayHandle();

	virtual bool affinityMatters() const
	{
		return false;
	}

	const QThread* affinity() const
	{
		return m_affinity;
	}

	Type type() const
	{
		return m_type;
	}

	// required for ThreadableJob
	void doProcessing() override;
	void onProcessingFinished() override;

	void setGraphNotifyBus(bool notify) { m_notifyBusOnComplete = notify; }

	bool requiresProcessing() const override
	{
		return !isFinished();
	}

	void lock()
	{
		m_processingLock.lock();
	}
	void unlock()
	{
		m_processingLock.unlock();
	}
	bool tryLock()
	{
		return m_processingLock.tryLock();
	}
	virtual void play( SampleFrame* buffer ) = 0;
	virtual bool isFinished() const = 0;

	// returns the frameoffset at the start of the playhandle,
	// ie. how many empty frames should be inserted at the start of the first period
	f_cnt_t offset() const
	{
		return m_offset;
	}

	void setOffset( f_cnt_t _offset )
	{
		m_offset = _offset;
	}


	virtual bool isFromTrack( const Track * _track ) const = 0;

	bool usesBuffer() const
	{
		return m_usesBuffer;
	}
	
	void setUsesBuffer( const bool b )
	{
		m_usesBuffer = b;
	}
	
	AudioBusHandle* audioBusHandle()
	{
		return m_audioBusHandle;
	}
	
	void setAudioBusHandle(AudioBusHandle* busHandle)
	{
		m_audioBusHandle = busHandle;
	}

	/**
	 * @brief Optional native multichannel output.
	 *
	 * Play handles that can produce more than stereo return the buffer they
	 * rendered into here. The owning audio bus adds these channels with an
	 * explicit layout conversion instead of reading @ref buffer().
	 */
	virtual auto multichannelBuffer() -> AudioBuffer* { return nullptr; }

	//! @returns the layout of @ref multichannelBuffer(), if any.
	virtual auto multichannelLayout() const -> AudioChannelLayout
	{
		return AudioChannelLayout::stereo();
	}

	/**
	 * @brief Prepares any per-layout multichannel buffers off the audio thread.
	 *
	 * Called by @ref AudioBusHandle::setChannelLayout() while the audio engine
	 * is paused, and by handle constructors when attaching to a surround bus.
	 */
	virtual void prepareForBusLayout(const AudioChannelLayout& /*layout*/, f_cnt_t /*frames*/) {}

	void releaseBuffer();
	
	SampleFrame* buffer();

private:
	friend class AudioBusHandle;

	Type m_type;
	f_cnt_t m_offset;
	QThread* m_affinity;
	QMutex m_processingLock;
	SampleFrame* m_playHandleBuffer;
	bool m_bufferReleased;
	bool m_usesBuffer;
	bool m_notifyBusOnComplete = false;
	AudioBusHandle* m_audioBusHandle;
	PlayHandle* m_busNext = nullptr;
} ;

using PlayHandleList = QList<PlayHandle*>;
using ConstPlayHandleList = QList<const PlayHandle*>;

MXM_DECLARE_OPERATORS_FOR_FLAGS(PlayHandle::Type)

} // namespace mxm

#endif // MXM_PLAY_HANDLE_H
