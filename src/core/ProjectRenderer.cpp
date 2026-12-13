/*
 * ProjectRenderer.cpp - ProjectRenderer-class for easily rendering projects
 *
 * Copyright (c) 2009 Tobias Doerffel <tobydox/at/users.sourceforge.net>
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
#include <array>

#include <QFile>

#include "ProjectRenderer.h"
#include "AudioChannelBuffer.h"
#include "AudioEngine.h"
#include "Engine.h"
#include "Mixer.h"
#include "Song.h"
#include "PerfLog.h"

#include "AudioFileWave.h"
#include "AudioFileOgg.h"
#include "AudioFileMP3.h"
#include "AudioFileFlac.h"


namespace mxm
{


const std::array<ProjectRenderer::FileEncodeDevice, 5> ProjectRenderer::fileEncodeDevices
{

	FileEncodeDevice{ ProjectRenderer::ExportFileFormat::Wave,
		QT_TRANSLATE_NOOP( "ProjectRenderer", "WAV (*.wav)" ),
					".wav", &AudioFileWave::getInst },
	FileEncodeDevice{ ProjectRenderer::ExportFileFormat::Flac,
		QT_TRANSLATE_NOOP("ProjectRenderer", "FLAC (*.flac)"),
		".flac",
		&AudioFileFlac::getInst
	},
	FileEncodeDevice{ ProjectRenderer::ExportFileFormat::Ogg,
		QT_TRANSLATE_NOOP( "ProjectRenderer", "OGG (*.ogg)" ),
					".ogg",
#ifdef MXM_HAVE_OGGVORBIS
					&AudioFileOgg::getInst
#else
					nullptr
#endif
									},
	FileEncodeDevice{ ProjectRenderer::ExportFileFormat::MP3,
		QT_TRANSLATE_NOOP( "ProjectRenderer", "MP3 (*.mp3)" ),
					".mp3",
#ifdef MXM_HAVE_MP3LAME
					&AudioFileMP3::getInst
#else
					nullptr
#endif
									},
	// Insert your own file-encoder infos here.
	// Maybe one day the user can add own encoders inside the program.

	FileEncodeDevice{ ProjectRenderer::ExportFileFormat::Count, nullptr, nullptr, nullptr }

} ;

ProjectRenderer::ProjectRenderer(
	const OutputSettings& outputSettings, ExportFileFormat exportFileFormat, const QString& outputFilename)
	: QThread(Engine::audioEngine())
	, m_fileDev(nullptr)
	, m_progress(0)
	, m_abort(false)
{
	AudioFileDeviceInstantiaton audioEncoderFactory = fileEncodeDevices[static_cast<std::size_t>(exportFileFormat)].m_getDevInst;

	if (audioEncoderFactory)
	{
		bool successful = false;

		// WAV and FLAC store the native master layout unless mastered stereo
		// HRTF binaural export was requested. Stereo-only encoders and HRTF
		// binaural exports convert explicitly in AudioFileDevice.
		auto layout = !outputSettings.hrtfBinaural()
				&& (exportFileFormat == ExportFileFormat::Wave
					|| exportFileFormat == ExportFileFormat::Flac)
			? Engine::mixer()->masterLayout()
			: AudioChannelLayout::stereo();
		if (layout.channels() == 0) { layout = AudioChannelLayout::stereo(); }

		m_fileDev = audioEncoderFactory(
					outputFilename, outputSettings, layout,
					Engine::audioEngine(), successful );
		if( !successful )
		{
			delete m_fileDev;
			m_fileDev = nullptr;
		}
	}
}




// Little help function for getting file format from a file extension
// (only for registered file-encoders).
ProjectRenderer::ExportFileFormat ProjectRenderer::getFileFormatFromExtension(
							const QString & _ext )
{
	int idx = 0;
	while( fileEncodeDevices[idx].m_fileFormat != ExportFileFormat::Count )
	{
		if( QString( fileEncodeDevices[idx].m_extension ) == _ext )
		{
			return( fileEncodeDevices[idx].m_fileFormat );
		}
		++idx;
	}

	return( ExportFileFormat::Wave ); // Default.
}




QString ProjectRenderer::getFileExtensionFromFormat(
		ExportFileFormat fmt )
{
	return fileEncodeDevices[static_cast<std::size_t>(fmt)].m_extension;
}




void ProjectRenderer::startProcessing()
{

	if( isReady() )
	{
		// Have to do audio engine stuff with GUI-thread affinity in order to
		// make slots connected to sampleRateChanged()-signals being called immediately.
		Engine::audioEngine()->setAudioDevice(m_fileDev, false);

		start(
#ifndef MXM_BUILD_WIN32
			QThread::HighPriority
#endif
						);

	}
}


void ProjectRenderer::run()
{
	PerfLogTimer perfLog("Project Render");

	Engine::getSong()->startExport();
	if (auto* mixer = Engine::mixer())
	{
		mixer->recalculateLatency();
		mixer->resetDelayLines();
	}
	f_cnt_t currentLatency = Engine::mixer() ? Engine::mixer()->totalLatencySamples() : 0;

	// Skip first empty buffer (renders period 0 into m_masterBufferWrite).
	Engine::audioEngine()->renderNextPeriod();

	// If a plugin only reported its initial latency on its first real process()
	// call (e.g. adapters that ignore 0-frame runs), restart cleanly from frame 0
	// with the discovered PDC plan so period 0 is never written uncompensated.
	if (auto* mixer = Engine::mixer(); mixer && mixer->serviceLatencyChanges())
	{
		currentLatency = mixer->totalLatencySamples();
		Engine::getSong()->stopExport();
		Engine::getSong()->startExport();
		mixer->recalculateLatency();
		mixer->resetDelayLines();
		Engine::audioEngine()->renderNextPeriod();
	}

	m_progress = 0;

	// Now start processing
	Engine::audioEngine()->startProcessing();

	f_cnt_t skipRemaining = currentLatency;
	f_cnt_t renderedFrames = 0;
	f_cnt_t writtenFrames = 0;

	const auto syncDynamicLatency = [&]()
	{
		if (auto* mixer = Engine::mixer(); mixer && mixer->serviceLatencyChanges())
		{
			const f_cnt_t updatedLatency = mixer->totalLatencySamples();
			if (updatedLatency > currentLatency)
			{
				skipRemaining += (updatedLatency - currentLatency);
			}
			currentLatency = updatedLatency;
		}
	};

	const auto writeAligned = [&](PlanarBufferView<const float> buffer,
		const AudioChannelLayout& layout, f_cnt_t maxFramesToWrite)
	{
		if (buffer.empty() || maxFramesToWrite == 0) { return; }
		f_cnt_t offset = 0;
		f_cnt_t remaining = buffer.frames();
		if (skipRemaining > 0)
		{
			const f_cnt_t drop = std::min(skipRemaining, remaining);
			skipRemaining -= drop;
			offset += drop;
			remaining -= drop;
		}
		const f_cnt_t toWrite = std::min(remaining, maxFramesToWrite);
		if (toWrite == 0) { return; }
		if (offset == 0 && toWrite == buffer.frames())
		{
			m_fileDev->writeBuffer(buffer, layout);
		}
		else
		{
			std::array<const float*, MaxChannelsPerAudioBuffer> ptrs{};
			const auto channels = std::min<ch_cnt_t>(buffer.channels(), MaxChannelsPerAudioBuffer);
			for (ch_cnt_t ch = 0; ch < channels; ++ch)
			{
				ptrs[ch] = buffer.bufferPtr(ch) + offset;
			}
			m_fileDev->writeBuffer(
				PlanarBufferView<const float>{ptrs.data(), channels, toWrite}, layout);
		}
		writtenFrames += toWrite;
	};

	// Continually track and emit progress percentage to listeners.
	while (!Engine::getSong()->isExportDone() && !m_abort)
	{
		Engine::audioEngine()->renderNextPeriod();
		const auto masterBuffer = Engine::audioEngine()->renderedMasterBuffer();
		renderedFrames += masterBuffer.frames();
		writeAligned(masterBuffer, Engine::audioEngine()->masterLayout(), masterBuffer.frames());
		syncDynamicLatency();

		const int nprog = Engine::getSong()->getExportProgress();
		if (m_progress != nprog)
		{
			m_progress = nprog;
			emit progressChanged( m_progress );
		}
	}

	// Flush the compensated pipeline tail so offline output aligns with frame 0
	// and matches the exact length of an unshifted render.
	while (writtenFrames < renderedFrames && !m_abort)
	{
		Engine::audioEngine()->renderNextPeriod();
		const auto masterBuffer = Engine::audioEngine()->renderedMasterBuffer();
		writeAligned(masterBuffer, Engine::audioEngine()->masterLayout(),
			renderedFrames - writtenFrames);
		syncDynamicLatency();
	}

	// Notify the audio engine of the end of processing.
	Engine::audioEngine()->stopProcessing();

	Engine::getSong()->stopExport();

	perfLog.end();

	// If the user aborted export-process, the file has to be deleted.
	const QString f = m_fileDev->outputFile();
	if( m_abort )
	{
		QFile( f ).remove();
	}
}




void ProjectRenderer::abortProcessing()
{
	m_abort = true;
	wait();
}



void ProjectRenderer::updateConsoleProgress()
{
	constexpr int cols = 50;
	static int rot = 0;
	auto buf = std::array<char, 80>{};
	auto prog = std::array<char, cols + 1>{};

	for( int i = 0; i < cols; ++i )
	{
		prog[i] = ( i*100/cols <= m_progress ? '-' : ' ' );
	}
	prog[cols] = 0;

	const auto activity = "|/-\\";
	std::fill(buf.begin(), buf.end(), 0);
	std::snprintf(buf.data(), buf.size(), "\r|%s|    %3d%%   %c  ", prog.data(), m_progress,
							activity[rot] );
	rot = ( rot+1 ) % 4;

	fprintf( stderr, "%s", buf.data() );
	fflush( stderr );
}


} // namespace mxm
