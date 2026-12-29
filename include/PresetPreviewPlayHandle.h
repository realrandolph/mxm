/*
 * PresetPreviewPlayHandle.h - a PlayHandle specialization for playback of a short
 *                             preview of a preset or a file processed by a plugin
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

#ifndef MXM_PRESET_PREVIEW_PLAY_HANDLE_H
#define MXM_PRESET_PREVIEW_PLAY_HANDLE_H

#include "NotePlayHandle.h"
#include "Plugin.h"

#include <atomic>
#include <cstdint>
#include <functional>

namespace mxm
{


class DataFile;
class InstrumentTrack;
class PreviewTrackContainer;

class MXM_EXPORT PresetPreviewPlayHandle : public PlayHandle
{
public:
	PresetPreviewPlayHandle( const QString& presetFile, bool loadByPlugin = false, DataFile *dataFile = 0 );
	PresetPreviewPlayHandle( const QString& instrumentName,
		const Plugin::Descriptor::SubPluginFeatures::Key& key,
		const QString& presetFile = QString() );
	~PresetPreviewPlayHandle() override;

	inline bool affinityMatters() const override
	{
		return true;
	}

	void play( SampleFrame* buffer ) override;
	bool isFinished() const override;

	bool isFromTrack( const Track * _track ) const override;

	static void init();
	static void cleanup();
	static ConstNotePlayHandleList nphsOfInstrumentTrack( const InstrumentTrack* instrumentTrack );

	static bool isPreviewing();
	static void setPreviewVolume( float volume01 );


private:
	void startPreviewNote( const std::function<bool(bool&)>& loadInstrumentFn );

	static PreviewTrackContainer* s_previewTC;

	NotePlayHandle* m_previewNote;
	uint64_t m_generation{0};
	std::atomic<bool> m_directMidi{false};
	std::atomic<f_cnt_t> m_warmupFrames{0};
	std::atomic<f_cnt_t> m_elapsedFrames{0};
	std::atomic<f_cnt_t> m_holdFrames{0};
	std::atomic<f_cnt_t> m_tailFrames{0};
	std::atomic<bool> m_noteOnSent{false};
	std::atomic<bool> m_noteOffSent{false};
	std::atomic<bool> m_finished{false};

} ;


} // namespace mxm

#endif // MXM_PRESET_PREVIEW_PLAY_HANDLE_H
