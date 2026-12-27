/*
 * Song.cpp - root of the model tree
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

#include "Song.h"
#include <QTextStream>
#include <QCoreApplication>
#include <QDebug>
#include <QDir>
#include <QDomDocument>
#include <QFile>
#include <QFileInfo>
#include <QThread>

#include <algorithm>
#include <cmath>
#include <map>

#include "AutomationClip.h"
#include "AutomationTrack.h"
#include "AutomationEditor.h"
#include "AudioEngine.h"
#include "ConfigManager.h"
#include "ControllerRackView.h"
#include "ControllerConnection.h"
#include "EnvelopeAndLfoParameters.h"
#include "Instrument.h"
#include "Mixer.h"
#include "MixerView.h"
#include "GuiApplication.h"
#include "ExportFilter.h"
#include "InstrumentTrack.h"
#include "Keymap.h"
#include "NotePlayHandle.h"
#include "MidiClip.h"
#include "PatternEditor.h"
#include "PatternStore.h"
#include "PatternTrack.h"
#include "PianoRoll.h"
#include "PluginBusRouting.h"
#include "ProjectJournal.h"
#include "ProjectNotes.h"
#include "Scale.h"
#include "SampleTrack.h"
#include "SongEditor.h"
#include "PeakController.h"


namespace mxm
{

void beginAutomatedModelCache();
void endAutomatedModelCache();

namespace
{
struct ScopedAutomatedModelCache
{
	ScopedAutomatedModelCache() { beginAutomatedModelCache(); }
	~ScopedAutomatedModelCache() { endAutomatedModelCache(); }
	ScopedAutomatedModelCache(const ScopedAutomatedModelCache&) = delete;
	ScopedAutomatedModelCache& operator=(const ScopedAutomatedModelCache&) = delete;
};

struct ScopedLoadingFlag
{
	bool& flag;
	explicit ScopedLoadingFlag(bool& f) : flag(f) { flag = true; }
	~ScopedLoadingFlag() { flag = false; }
	ScopedLoadingFlag(const ScopedLoadingFlag&) = delete;
	ScopedLoadingFlag& operator=(const ScopedLoadingFlag&) = delete;
};

struct ScopedJournallingState
{
	ProjectJournal* journal;
	bool previous;
	explicit ScopedJournallingState(ProjectJournal* j, bool enabled)
		: journal(j)
		, previous(j ? j->isJournalling() : false)
	{
		if (journal) { journal->setJournalling(enabled); }
	}
	~ScopedJournallingState()
	{
		if (journal) { journal->setJournalling(previous); }
	}
	ScopedJournallingState(const ScopedJournallingState&) = delete;
	ScopedJournallingState& operator=(const ScopedJournallingState&) = delete;
};

struct ScopedModelChange
{
	AudioEngine* engine;
	explicit ScopedModelChange(AudioEngine* e) : engine(e)
	{
		if (engine) { engine->requestChangeInModel(); }
	}
	~ScopedModelChange()
	{
		if (engine) { engine->doneChangeInModel(); }
	}
	ScopedModelChange(const ScopedModelChange&) = delete;
	ScopedModelChange& operator=(const ScopedModelChange&) = delete;
};

thread_local bool g_useCachedPluginState = false;
} // namespace

ScopedCachedPluginState::ScopedCachedPluginState(bool enabled)
	: m_previous(g_useCachedPluginState)
{
	g_useCachedPluginState = enabled;
}

ScopedCachedPluginState::~ScopedCachedPluginState()
{
	g_useCachedPluginState = m_previous;
}

bool useCachedPluginState()
{
	return g_useCachedPluginState;
}

tick_t TimePos::s_ticksPerBar = DefaultTicksPerBar;



Song::Song() :
	TrackContainer(),
	m_globalAutomationTrack( dynamic_cast<AutomationTrack *>(
				Track::create( Track::Type::HiddenAutomation,
								this ) ) ),
	m_tempoModel( DefaultTempo, MinTempo, MaxTempo, this, tr( "Tempo" ) ),
	m_timeSigModel( this ),
	m_oldTicksPerBar( DefaultTicksPerBar ),
	m_masterVolumeModel( 100, 0, 200, this, tr( "Master volume" ) ),
	m_masterPitchModel( 0, -12, 12, this, tr( "Master pitch" ) ),
	m_nLoadingTrack( 0 ),
	m_fileName(),
	m_oldFileName(),
	m_modified( false ),
	m_loadOnLaunch( true ),
	m_exporting( false ),
	m_exportLoop( false ),
	m_renderBetweenMarkers( false ),
	m_playing( false ),
	m_paused( false ),
	m_savingProject( false ),
	m_loadingProject( false ),
	m_isCancelled( false ),
	m_playMode( PlayMode::None ),
	m_length( 0 ),
	m_midiClipToPlay( nullptr ),
	m_loopMidiClip( false ),
	m_loopRenderCount(1),
	m_loopRenderRemaining(1),
	m_oldAutomatedValues()
{
	connect( &m_tempoModel, SIGNAL(dataChanged()),
			this, SLOT(setTempo()), Qt::DirectConnection );
	connect( &m_tempoModel, SIGNAL(dataUnchanged()),
			this, SLOT(setTempo()), Qt::DirectConnection );
	connect( &m_timeSigModel, SIGNAL(dataChanged()),
			this, SLOT(setTimeSignature()), Qt::DirectConnection );


	connect( Engine::audioEngine(), SIGNAL(sampleRateChanged()), this,
						SLOT(updateFramesPerTick()));

	connect( &m_masterVolumeModel, SIGNAL(dataChanged()),
			this, SLOT(masterVolumeChanged()), Qt::DirectConnection );
/*	connect( &m_masterPitchModel, SIGNAL(dataChanged()),
			this, SLOT(masterPitchChanged()));*/

	qRegisterMetaType<mxm::Note>( "mxm::Note" );
	setType( Type::Song );

	for (auto& scale : m_scales) {scale = std::make_shared<Scale>();}
	for (auto& keymap : m_keymaps) {keymap = std::make_shared<Keymap>();}

	// Aggregate the `positionJumped` signals from all the timelines into a single `playbackPositionJumped` signal for
	// other objects (sample tracks, LFOs, etc) to use.
	for (auto i = std::size_t{0}; i < static_cast<std::size_t>(PlayMode::Count); ++i)
	{
		const auto onPositionJumped = [this, playMode = static_cast<PlayMode>(i)] {
			// Only emit the signal when the song is actually playing and the active timeline jumps
			// This prevents LFOs from changing phase when the user drags the timeline while paused
			if (m_playing && m_playMode == playMode) { emit playbackPositionJumped(); }
		};

		connect(&m_timelines[i], &Timeline::positionJumped, this, onPositionJumped);
	}

	// Inform VST plugins if the user moved the play head
	connect(this, &Song::playbackPositionJumped, this, [this](){ m_vstSyncController.setPlaybackJumped(true); }, Qt::DirectConnection);
}




Song::~Song()
{
	m_playing = false;
	for (auto track : tracks())
	{
		if (auto sampleTrack = dynamic_cast<SampleTrack*>(track)) { sampleTrack->stopRecording(false); }
	}
	delete m_globalAutomationTrack;
}




void Song::masterVolumeChanged()
{
	Engine::audioEngine()->setMasterGain( m_masterVolumeModel.value() / 100.0f );
}




void Song::setTempo()
{
	Engine::audioEngine()->requestChangeInModel();
	const auto tempo = (bpm_t)m_tempoModel.value();
	PlayHandleList & playHandles = Engine::audioEngine()->playHandles();
	for (const auto& playHandle : playHandles)
	{
		auto nph = dynamic_cast<NotePlayHandle*>(playHandle);
		if( nph && !nph->isReleased() )
		{
			nph->lock();
			nph->resize( tempo );
			nph->unlock();
		}
	}
	Engine::audioEngine()->doneChangeInModel();

	Engine::updateFramesPerTick();

	m_vstSyncController.setTempo( tempo );

	emit tempoChanged( tempo );
}




void Song::setTimeSignature()
{
	TimePos::setTicksPerBar( ticksPerBar() );
	emit timeSignatureChanged( m_oldTicksPerBar, ticksPerBar() );
	emit dataChanged();
	m_oldTicksPerBar = ticksPerBar();

	m_vstSyncController.setTimeSignature(
		getTimeSigModel().getNumerator(), getTimeSigModel().getDenominator() );
}




void Song::savePlayStartPosition()
{
	getTimeline().setPlayStartPosition(getPlayPos());
}




void Song::processNextBuffer()
{
	// If nothing is playing, there is nothing to do
	if (!m_playing) { return; }

	// At the beginning of the song, we have to reset the LFOs
	if (m_playMode == PlayMode::Song && getPlayPos() == 0)
	{
		EnvelopeAndLfoParameters::instances()->reset();
	}

	TrackList trackList;
	int clipNum = -1; // The number of the clip that will be played

	// Determine the list of tracks to play and the clip number
	switch (m_playMode)
	{
		case PlayMode::Song:
			if (!m_recordingOnly) { trackList = tracks(); }
			break;

		case PlayMode::Pattern:
			if (Engine::patternStore()->numOfPatterns() > 0)
			{
				clipNum = Engine::patternStore()->currentPattern();
				trackList.push_back(PatternTrack::findPatternTrack(clipNum));
			}
			break;

		case PlayMode::MidiClip:
			if (!m_midiClipToPlay) { return; }
			clipNum = m_midiClipToPlay->getTrack()->getClipNum(m_midiClipToPlay);
			trackList.push_back(m_midiClipToPlay->getTrack());
			break;

		default:
			return;
	}

	auto& timeline = getTimeline();

	// If the playback position is outside of the range [begin, end), move it to
	// begin and inform interested parties.
	// Returns true if the playback position was moved, else false.
	const auto enforceLoop = [this](const TimePos& begin, const TimePos& end)
	{
		if (getPlayPos() < begin || getPlayPos() >= end)
		{
			if (m_recording.isCapturing()) { m_recording.notifyLoopWrap(); }
			getTimeline().setTicks(begin.getTicks());
			return true;
		}
		return false;
	};

	const auto loopEnabled = !m_exporting && timeline.loopEnabled();

	if (m_recording.isCapturing())
	{
		tick_t loopStart = 0;
		tick_t loopEnd = 0;
		if (m_playMode == PlayMode::Pattern)
		{
			loopEnd = TimePos{Engine::patternStore()->lengthOfCurrentPattern(), 0}.getTicks();
		}
		else if (loopEnabled)
		{
			loopStart = timeline.loopBegin().getTicks();
			loopEnd = timeline.loopEnd().getTicks();
		}
		else if (m_playMode == PlayMode::MidiClip && m_loopMidiClip && m_midiClipToPlay)
		{
			const auto offset = m_midiClipToPlay->startTimeOffset().getTicks();
			loopStart = -offset;
			loopEnd = m_midiClipToPlay->length().getTicks() - offset;
		}
		m_recording.observeTransportLoop(loopStart, loopEnd);
	}

	// Ensure playback begins within the loop if it is enabled
	if (loopEnabled) { enforceLoop(timeline.loopBegin(), timeline.loopEnd()); }

	const auto framesPerTick = Engine::framesPerTick();
	const auto framesPerPeriod = Engine::audioEngine()->framesPerPeriod();

	f_cnt_t frameOffsetInPeriod = m_recordingSkipFrames;
	m_recordingSkipFrames = 0;

	while (frameOffsetInPeriod < framesPerPeriod)
	{
		auto frameOffsetInTick = timeline.frameOffset();

		// If a whole tick has elapsed, update the frame and tick count, and check any loops
		if (frameOffsetInTick >= framesPerTick)
		{
			// Transfer any whole ticks from the frame count to the tick count
			const auto elapsedTicks = static_cast<int>(frameOffsetInTick / framesPerTick);
			frameOffsetInTick -= elapsedTicks * framesPerTick;
			timeline.incrementTicks(elapsedTicks);
			timeline.setFrameOffset(frameOffsetInTick);

			// If we are playing a pattern track, or a MIDI clip with no loop enabled,
			// loop back to the beginning when we reach the end
			if (m_playMode == PlayMode::Pattern)
			{
				enforceLoop(TimePos{0}, TimePos{Engine::patternStore()->lengthOfCurrentPattern(), 0});
			}
			else if (m_playMode == PlayMode::MidiClip && m_loopMidiClip && !loopEnabled)
			{
				enforceLoop(-m_midiClipToPlay->startTimeOffset(), m_midiClipToPlay->length() - m_midiClipToPlay->startTimeOffset());
			}

			// Handle loop points, and inform VST plugins of the loop status
			if (loopEnabled || (m_loopRenderRemaining > 1 && getPlayPos() >= timeline.loopBegin()))
			{
				m_vstSyncController.startCycle(
					timeline.loopBegin().getTicks(), timeline.loopEnd().getTicks());

				// Loop if necessary, and decrement the remaining loops if we did
				if (enforceLoop(timeline.loopBegin(), timeline.loopEnd())
					&& m_loopRenderRemaining > 1)
				{
					m_loopRenderRemaining--;
				}
			}
			else
			{
				m_vstSyncController.stopCycle();
			}
		}

		const f_cnt_t framesUntilNextPeriod = framesPerPeriod - frameOffsetInPeriod;
		const auto framesUntilNextTick = static_cast<f_cnt_t>(std::ceil(framesPerTick - frameOffsetInTick));

		// We want to proceed to the next buffer or tick, whichever is closer
		const auto framesToPlay = std::min(framesUntilNextPeriod, framesUntilNextTick);

		if (frameOffsetInPeriod == 0)
		{
			// First frame of buffer: update VST sync position.
			// This must be done after we've corrected the frame/tick count,
			// but before actually playing any frames.
			m_vstSyncController.setAbsolutePosition(getPlayPos().getTicks()
				+ timeline.frameOffset() / static_cast<double>(framesPerTick));
			m_vstSyncController.update();
		}

		if (static_cast<f_cnt_t>(frameOffsetInTick) == 0)
		{
			// First frame of tick: process automation and play tracks
			processAutomations(trackList, getPlayPos(), framesToPlay);
			processMetronome(frameOffsetInPeriod);

			for (const auto track : trackList)
			{
				track->play(getPlayPos(), framesToPlay, frameOffsetInPeriod, clipNum);
			}
		}

		// Update frame counters
		frameOffsetInPeriod += framesToPlay;
		frameOffsetInTick += framesToPlay;
		timeline.setFrameOffset(frameOffsetInTick);
	}

	// Reset the jumped state after processing this buffer, since presumably it has now been handled.
	m_vstSyncController.setPlaybackJumped(false);
}


void Song::processAutomations(const TrackList &tracklist, TimePos timeStart, f_cnt_t)
{
	AutomatedValueMap values;

	QSet<const AutomatableModel*> recordedModels;

	TrackContainer* container = this;
	int clipNum = -1;

	switch (m_playMode)
	{
	case PlayMode::Song:
		break;
	case PlayMode::Pattern:
	{
		if (tracklist.empty()) { return; }
		Q_ASSERT(tracklist.at(0)->type() == Track::Type::Pattern);
		auto patternTrack = dynamic_cast<PatternTrack*>(tracklist.at(0));
		container = Engine::patternStore();
		clipNum = patternTrack->patternIndex();
	}
		break;
	default:
		return;
	}

	values = container->automatedValuesAt(timeStart, clipNum);
	const TrackList& tracks = container->tracks();

	Track::clipVector clips;
	for (Track* track : tracks)
	{
		if (track->type() == Track::Type::Automation) {
			track->getClipsInRange(clips, 0, timeStart);
		}
	}

	// Process recording
	for (Clip* clip : clips)
	{
		auto p = dynamic_cast<AutomationClip *>(clip);
		TimePos relTime = timeStart - p->startPosition();
		if (p->isRecording() && relTime >= 0 && relTime < p->length())
		{
			const AutomatableModel* recordedModel = p->firstObject();
			// The automation system really needs to be reworked.
			// For whatever reason, the values in an automation clip are stored in un-un-scaled format, so if you
			// are automating a log knob, when you draw an curve, the values being stored are not the actual values the
			// knob will take, but instead the unscaled version of the unscaled numbers. The tooltip shows the number you expect, but if you double-click,
			// you can see that the true values are stored by their inverse scaled value....which is wrong, since they weren't scaled in the first place...?
			// Anyhow, in the meantime before we redo the automation system, when recording automations, we have to get the inverseScaledValue
			// and store that so that when playing it back, it scales the value correctly.
			p->recordValue(relTime, recordedModel->inverseScaledValue(recordedModel->value<float>()));

			recordedModels << recordedModel;
		}
	}

	// Checks if an automated model stopped being automated by automation clip
	// so we can move the control back to any connected controller again
	for (auto it = m_oldAutomatedValues.begin(); it != m_oldAutomatedValues.end(); it++)
	{
		AutomatableModel * am = it.key();
		if (!values.contains(am))
		{
			am->setUseControllerValue(true);
		}
	}
	m_oldAutomatedValues = values;

	// Apply values
	for (auto it = values.begin(); it != values.end(); it++)
	{
		AutomatableModel* model = it.key();
		bool isRecording = recordedModels.contains(model);
		model->setUseControllerValue(isRecording);

		if (!isRecording)
		{
			/* TODO
			 * Remove scaleValue() from here when automation editor's
			 * Y axis can be set to logarithmic, and automation clips store
			 * the actual values, and not the invertedScaledValue.
			 */
			model->setValue(model->scaledValue(it.value()), true);
		}
	}
}

void Song::processMetronome(size_t bufferOffset)
{
	const auto currentPlayMode = playMode();
	const auto supported = currentPlayMode == PlayMode::MidiClip
		|| currentPlayMode == PlayMode::Song
		|| currentPlayMode == PlayMode::Pattern;

	if (!supported || m_exporting) { return; } 
	m_metronome.processTick(currentTick(), ticksPerBar(), m_timeSigModel.getNumerator(), bufferOffset);
}

void Song::setModified(bool value)
{
	if (!m_loadingProject)
	{
		if (m_modified != value)
		{
			m_modified = value;
			emit modified();
		}
		if (value)
		{
			emit projectChanged();
		}
	}
}

bool Song::isExportDone() const
{
	return !isExporting() || getPlayPos() >= m_exportSongEnd;
}

int Song::getExportProgress() const
{
	TimePos pos = getPlayPos();
    
	if (pos >= m_exportSongEnd)
	{
		return 100;
	}
	else if (pos <= m_exportSongBegin)
	{
		return 0;
	}
	else if (pos >= m_exportLoopEnd)
	{
		pos = (m_exportLoopBegin-m_exportSongBegin) + (m_exportLoopEnd - m_exportLoopBegin) *
			m_loopRenderCount + (pos - m_exportLoopEnd);
	}
	else if ( pos >= m_exportLoopBegin )
	{
		pos = (m_exportLoopBegin-m_exportSongBegin) + ((m_exportLoopEnd - m_exportLoopBegin) *
			(m_loopRenderCount - m_loopRenderRemaining)) + (pos - m_exportLoopBegin);
	}
	else
	{
		pos = (pos - m_exportSongBegin);
	}

	return (float)pos/(float)m_exportEffectiveLength*100.0f;
}

void Song::playSong()
{
	if( isStopped() == false )
	{
		stop();
	}

	m_playMode = PlayMode::Song;
	m_playing = true;
	m_paused = false;

	m_vstSyncController.setPlaybackState( true );

	savePlayStartPosition();

	emit playbackStateChanged();
}


void Song::startTrackRecordingTransport(const TimePos& position)
{
	if (m_playMode == PlayMode::Song)
	{
		if (m_paused)
		{
			m_playing = true;
			m_paused = false;
			m_vstSyncController.setPlaybackState(true);
			emit playbackStateChanged();
		}
		return;
	}
	if (m_playMode != PlayMode::None) { return; }
	getTimeline(PlayMode::Song).setTicks(position.getTicks());
	m_recordingOnly = true;
	m_playMode = PlayMode::Song;
	m_playing = true;
	m_paused = false;
	m_vstSyncController.setPlaybackState(false);
	savePlayStartPosition();
	emit playbackStateChanged();
}


void Song::trackRecordingStopped(bool stopTransport)
{
	if (m_recordingTracks.fetch_sub(1, std::memory_order_relaxed) == 1 &&
		stopTransport && m_playMode != PlayMode::None)
	{
		m_recordingOnly = true;
		stopImpl(true);
	}
}




void Song::playPattern()
{
	if( isStopped() == false )
	{
		stop();
	}

	m_playMode = PlayMode::Pattern;
	m_playing = true;
	m_paused = false;

	m_vstSyncController.setPlaybackState( true );

	savePlayStartPosition();

	emit playbackStateChanged();
}




void Song::playMidiClip( const MidiClip* midiClipToPlay, bool loop )
{
	if( isStopped() == false )
	{
		stop();
	}

	m_midiClipToPlay = midiClipToPlay;
	m_loopMidiClip = loop;

	if( m_midiClipToPlay != nullptr )
	{
		m_playMode = PlayMode::MidiClip;
		m_playing = true;
		m_paused = false;
	}

	savePlayStartPosition();

	emit playbackStateChanged();
}




void Song::updateLength()
{
	if (m_loadingProject) { return; }

	m_length = 0;
	m_tracksMutex.lockForRead();
	for (auto track : tracks())
	{
		if (m_exporting && track->isEffectivelyMuted())
		{
			continue;
		}

		const bar_t cur = track->length();
		if( cur > m_length )
		{
			m_length = cur;
		}
	}
	m_tracksMutex.unlock();

	emit lengthChanged( m_length );
}




void Song::togglePause()
{
	// Pause/unpause only works when something is actually playing
	if (m_playMode == PlayMode::None)
	{
		return;
	}

	if( m_paused == true )
	{
		m_playing = true;
		m_paused = false;
	}
	else
	{
		m_playing = false;
		m_paused = true;
		Engine::audioEngine()->clear();
	}

	m_vstSyncController.setPlaybackState( m_playing );

	emit playbackStateChanged();
}




void Song::stop()
{
	stopImpl(false);
}


void Song::engageRecordingPlayback(f_cnt_t skipFrames)
{
	engageRecordingPlayback(PlayMode::Song, skipFrames);
}


void Song::engageRecordingPlayback(PlayMode mode, f_cnt_t skipFrames,
	const MidiClip* midiClip, bool loopMidiClip)
{
	const auto wasPlaying = m_playing.load(std::memory_order_relaxed);
	const auto previousMode = m_playMode.load(std::memory_order_relaxed);
	const auto period = Engine::audioEngine() ? Engine::audioEngine()->framesPerPeriod() : skipFrames;
	m_recordingSkipFrames = std::min(skipFrames, period);
	switch (mode)
	{
	case PlayMode::Pattern:
		m_playMode = PlayMode::Pattern;
		break;
	case PlayMode::MidiClip:
		m_midiClipToPlay = midiClip;
		m_loopMidiClip = loopMidiClip;
		m_playMode = PlayMode::MidiClip;
		break;
	case PlayMode::Song:
		m_playMode = PlayMode::Song;
		break;
	default:
		return;
	}
	m_recordingOnly = false;
	m_playing = true;
	m_paused = false;
	m_vstSyncController.setPlaybackState(true);
	if (!wasPlaying || previousMode != mode)
	{
		if (QThread::currentThread() == thread())
		{
			emit playbackStateChanged();
		}
		else
		{
			// Count-in/input-trigger start on the audio thread. The session's
			// service pass emits this from the model thread.
			m_playbackStateNotificationPending.store(true, std::memory_order_release);
		}
	}
}


void Song::flushPlaybackStateNotification()
{
	if (m_playbackStateNotificationPending.exchange(false, std::memory_order_acq_rel))
	{
		emit playbackStateChanged();
	}
}


void Song::notifyRecordingState()
{
	emit recordingStateChanged();
}


void Song::stopImpl(bool preserveRecordingPosition)
{
	if (m_recording.isCapturing()) { m_recording.stop(); }
	else if (m_recording.isActive()) { m_recording.cancel(); }
	m_playbackStateNotificationPending.store(false, std::memory_order_release);

	if (m_playMode == PlayMode::None)
	{
		const bool wasRecording = isRecording();
		if (wasRecording)
		{
			const auto guard = Engine::audioEngine()->requestChangesGuard();
			for (auto track : tracks())
			{
				if (auto sampleTrack = dynamic_cast<SampleTrack*>(track)) { sampleTrack->stopRecording(false); }
			}
			Engine::audioEngine()->clear();
		}
		m_recordingOnly = false;
		bool positionChanged = false;
		if (!preserveRecordingPosition)
		{
			auto& timeline = getTimeline(PlayMode::Song);
			const auto oldTicks = timeline.pos().getTicks();
			switch (timeline.stopBehaviour())
			{
				case Timeline::StopBehaviour::BackToZero:
					timeline.setTicks(0);
					break;
				case Timeline::StopBehaviour::BackToStart:
					if (timeline.playStartPosition() >= 0)
					{
						timeline.setTicks(timeline.playStartPosition().getTicks());
						timeline.setPlayStartPosition(-1);
					}
					break;
				case Timeline::StopBehaviour::KeepPosition:
					break;
			}
			getTimeline(PlayMode::None).setTicks(timeline.pos().getTicks());
			positionChanged = oldTicks != timeline.pos().getTicks();
		}
		if (wasRecording || positionChanged)
		{
			emit stopped();
			emit playbackStateChanged();
		}
		return;
	}

	using gui::TimeLineWidget;

	// To avoid race conditions with the processing threads
	Engine::audioEngine()->requestChangeInModel();
	m_recordingOnly = false;
	for (auto track : tracks())
	{
		if (auto sampleTrack = dynamic_cast<SampleTrack*>(track)) { sampleTrack->stopRecording(false); }
	}

	auto& timeline = getTimeline();
	m_paused = false;
	m_playing = false;

	if (!preserveRecordingPosition) switch (timeline.stopBehaviour())
	{
		case Timeline::StopBehaviour::BackToZero:
			if (m_playMode == PlayMode::MidiClip)
			{
				timeline.setTicks(m_midiClipToPlay ? std::max(0, -m_midiClipToPlay->startTimeOffset()) : 0);
			}
			else
			{
				timeline.setTicks(0);
			}
			break;

		case Timeline::StopBehaviour::BackToStart:
			if (timeline.playStartPosition() >= 0)
			{
				timeline.setTicks(timeline.playStartPosition().getTicks());

				timeline.setPlayStartPosition(-1);
			}
			break;

		case Timeline::StopBehaviour::KeepPosition:
			break;
	}

	getTimeline(PlayMode::None).setTicks(getPlayPos().getTicks());

	m_vstSyncController.setPlaybackState( m_exporting );
	m_vstSyncController.setAbsolutePosition(
		getPlayPos().getTicks()
		+ timeline.frameOffset()
		/ (double) Engine::framesPerTick() );

	// remove all note-play-handles that are active
	Engine::audioEngine()->clear();

	// Moves the control of the models that were processed on the last frame
	// back to their controllers.
	for (auto it = m_oldAutomatedValues.begin(); it != m_oldAutomatedValues.end(); it++)
	{
		AutomatableModel * am = it.key();
		am->setUseControllerValue(true);
	}
	m_oldAutomatedValues.clear();

	m_playMode = PlayMode::None;

	Engine::audioEngine()->doneChangeInModel();

	emit stopped();
	emit playbackStateChanged();
}




void Song::startExport()
{
	stop();

	m_exporting = true;
	updateLength();

	auto& timeline = getTimeline(PlayMode::Song);

	if (m_renderBetweenMarkers)
	{
		m_exportSongBegin = m_exportLoopBegin = timeline.loopBegin();
		m_exportSongEnd = m_exportLoopEnd = timeline.loopEnd();

		timeline.setTicks(timeline.loopBegin().getTicks());
	}
	else
	{
		m_exportSongEnd = TimePos(m_length, 0);
        
		// Handle potentially ridiculous loop points gracefully.
		if (m_loopRenderCount > 1 && timeline.loopEnd() > m_exportSongEnd) 
		{
			m_exportSongEnd = timeline.loopEnd();
		}

		if (!m_exportLoop) 
			m_exportSongEnd += TimePos(1,0);
        
		m_exportSongBegin = TimePos(0,0);
		m_exportLoopBegin = timeline.loopBegin() < m_exportSongEnd && timeline.loopEnd() <= m_exportSongEnd
			? timeline.loopBegin()
			: TimePos{0};
		m_exportLoopEnd = timeline.loopBegin() < m_exportSongEnd && timeline.loopEnd() <= m_exportSongEnd
			? timeline.loopEnd()
			: TimePos{0};

		getTimeline(PlayMode::Song).setTicks(0);
	}

	m_exportEffectiveLength = (m_exportLoopBegin - m_exportSongBegin) + (m_exportLoopEnd - m_exportLoopBegin) 
		* m_loopRenderCount + (m_exportSongEnd - m_exportLoopEnd);
	m_loopRenderRemaining = m_loopRenderCount;

	playSong();

	m_vstSyncController.setPlaybackState( true );
}




void Song::stopExport()
{
	stop();
	m_exporting = false;

	m_vstSyncController.setPlaybackState( m_playing );
}




void Song::insertBar()
{
	const TimePos pos = getPlayPos(PlayMode::Song);
	m_tracksMutex.lockForRead();
	QVector<JournallingObject*> tracksToCheckpoint;
	QVector<Track*> tracksToShift;
	for (Track* track: tracks())
	{
		const bool hasAffectedClip = std::any_of(track->getClips().begin(), track->getClips().end(),
			[&pos](const Clip* clip) { return clip->startPosition() >= pos; });
		if (hasAffectedClip)
		{
			tracksToCheckpoint.push_back(track);
			tracksToShift.push_back(track);
		}
	}
	Engine::projectJournal()->addJournalCheckPointBatch(tracksToCheckpoint);
	for (Track* track: tracksToShift)
	{
		track->insertBar(pos);
	}
	m_tracksMutex.unlock();
}




void Song::removeBar()
{
	const TimePos pos = getPlayPos(PlayMode::Song);
	m_tracksMutex.lockForRead();
	QVector<JournallingObject*> tracksToCheckpoint;
	QVector<Track*> tracksToShift;
	for (Track* track: tracks())
	{
		const bool hasAffectedClip = std::any_of(track->getClips().begin(), track->getClips().end(),
			[&pos](const Clip* clip) { return clip->startPosition() >= pos && clip->startPosition() > 0; });
		if (hasAffectedClip)
		{
			tracksToCheckpoint.push_back(track);
			tracksToShift.push_back(track);
		}
	}
	Engine::projectJournal()->addJournalCheckPointBatch(tracksToCheckpoint);
	for (Track* track: tracksToShift)
	{
		track->removeBar(pos);
	}
	m_tracksMutex.unlock();
}




void Song::addPatternTrack()
{
	Track * t = Track::create(Track::Type::Pattern, this);
	Engine::patternStore()->setCurrentPattern(dynamic_cast<PatternTrack*>(t)->patternIndex());
}




void Song::addSampleTrack()
{
	( void )Track::create( Track::Type::Sample, this );
}




void Song::addAutomationTrack()
{
	( void )Track::create( Track::Type::Automation, this );
}




bpm_t Song::getTempo()
{
	return ( bpm_t )m_tempoModel.value();
}


AutomatedValueMap Song::automatedValuesAt(TimePos time, int clipNum) const
{
	auto trackList = TrackList{m_globalAutomationTrack};
	trackList.insert(trackList.end(), tracks().begin(), tracks().end());
	return TrackContainer::automatedValuesFromTracks(trackList, time, clipNum);
}




void Song::clearProject()
{
	using gui::getGUI;
	if (m_recording.isActive()) { stop(); }

	Engine::projectJournal()->setJournalling( false );

	if( m_playing )
	{
		stop();
	}

	for (auto i = std::size_t{0}; i < PlayModeCount; i++)
	{
		setPlayPos( 0, ( PlayMode )i );
	}


	Engine::audioEngine()->requestChangeInModel();

	if( getGUI() != nullptr && getGUI()->patternEditor() )
	{
		getGUI()->patternEditor()->m_editor->clearAllTracks();
	}
	if( getGUI() != nullptr && getGUI()->songEditor() )
	{
		getGUI()->songEditor()->m_editor->clearAllTracks();
	}
	if( getGUI() != nullptr && getGUI()->mixerView() )
	{
		getGUI()->mixerView()->clear();
	}
	QCoreApplication::sendPostedEvents();
	Engine::patternStore()->clearAllTracks();
	clearAllTracks();

	Engine::mixer()->clear();

	if( getGUI() != nullptr && getGUI()->automationEditor() )
	{
		getGUI()->automationEditor()->setCurrentClip( nullptr );
	}

	if( getGUI() != nullptr && getGUI()->pianoRoll() )
	{
		getGUI()->pianoRoll()->reset();
	}

	m_tempoModel.reset();
	m_masterVolumeModel.reset();
	m_masterPitchModel.reset();
	m_timeSigModel.reset();

	// Clear the m_oldAutomatedValues AutomatedValueMap
	m_oldAutomatedValues.clear();

	AutomationClip::globalAutomationClip( &m_tempoModel )->clear();
	AutomationClip::globalAutomationClip( &m_masterVolumeModel )->
									clear();
	AutomationClip::globalAutomationClip( &m_masterPitchModel )->
									clear();

	Engine::audioEngine()->doneChangeInModel();

	if( getGUI() != nullptr && getGUI()->getProjectNotes() )
	{
		getGUI()->getProjectNotes()->clear();
	}

	removeAllControllers();

	emit dataChanged();

	Engine::projectJournal()->clearJournal();

	Engine::projectJournal()->setJournalling( true );
}




ProjectApplyResult Song::applyEmptyProject(const ProjectLoadCallbacks& callbacks)
{
	ProjectApplyResult result;
	m_isCancelled = false;

	if (callbacks.onPhase)
	{
		callbacks.onPhase(tr("Creating new project..."));
	}

	if (callbacks.isCancelled && callbacks.isCancelled())
	{
		result.cancelled = true;
		result.errorMessage = tr("Project creation was cancelled.");
		return result;
	}

	{
		const ScopedLoadingFlag loadingGuard(m_loadingProject);

		clearProject();
		m_projectLayoutPreset.reset();
		m_currentLayoutState.reset();
		emit projectLayoutPresetChanged();

		const ScopedJournallingState journalGuard(Engine::projectJournal(), false);

		m_oldFileName.clear();
		setProjectFileName(QString());

		auto tripleOscTrack = Track::create(Track::Type::Instrument, this);
		dynamic_cast<InstrumentTrack*>(tripleOscTrack)->loadInstrument("tripleoscillator");

		auto kickerTrack = Track::create(Track::Type::Instrument, Engine::patternStore());
		dynamic_cast<InstrumentTrack*>(kickerTrack)->loadInstrument("kicker");

		Track::create(Track::Type::Sample, this);
		Track::create(Track::Type::Pattern, this);
		Track::create(Track::Type::Automation, this);

		m_tempoModel.setInitValue(DefaultTempo);
		m_timeSigModel.reset();
		m_masterVolumeModel.setInitValue(100);
		m_masterPitchModel.setInitValue(0);

		updateLength();
		Engine::patternStore()->updateAfterTrackAdd();
	}

	setModified(false);
	m_loadOnLaunch = false;
	result.success = true;
	result.tracksApplied = countTracks()
		+ (Engine::patternStore() ? Engine::patternStore()->countTracks() : 0);
	return result;
}




ProjectApplyResult Song::applyProjectPayload(
	const QByteArray& xmlBytes,
	const QString& canonicalProjectPath,
	const QString& assetBaseDir,
	bool isDirty,
	const ProjectLoadCallbacks& callbacks)
{
	using gui::getGUI;

	ProjectApplyResult result;
	m_isCancelled = false;

	if (callbacks.onPhase)
	{
		callbacks.onPhase(tr("Validating project data..."));
	}

	if (xmlBytes.isEmpty())
	{
		result.fatalError = true;
		result.errorMessage = tr("Project data is empty.");
		return result;
	}

	DataFile dataFile(xmlBytes);
	if (dataFile.head().isNull())
	{
		result.fatalError = true;
		result.errorMessage = tr("Project file could not be parsed.");
		return result;
	}

	// Reject projects containing unsafe local plugin paths before mutating state.
	if (dataFile.hasLocalPlugins())
	{
		result.fatalError = true;
		result.errorMessage = tr("Project file contains local paths to plugins, which could be used to "
			"run malicious code.");
		return result;
	}

	if (callbacks.isCancelled && callbacks.isCancelled())
	{
		result.cancelled = true;
		result.errorMessage = tr("Project loading was cancelled.");
		return result;
	}

	const ScopedLoadingFlag loadingGuard(m_loadingProject);

	clearProject();
	clearErrors();
	m_projectLayoutPreset.reset();
	m_currentLayoutState.reset();

	const ScopedJournallingState journalGuard(Engine::projectJournal(), false);

	m_oldFileName = m_fileName;
	const QString restoreAnchor = assetBaseDir.isEmpty()
		? canonicalProjectPath
		: QDir(assetBaseDir).filePath(
			canonicalProjectPath.isEmpty()
				? QStringLiteral("project.mmp")
				: QFileInfo(canonicalProjectPath).fileName());
	setProjectFileName(restoreAnchor);

	if (callbacks.onPhase)
	{
		callbacks.onPhase(tr("Applying project model..."));
	}

	{
		const ScopedModelChange modelChangeGuard(Engine::audioEngine());
		const ScopedTrackLoadCallbacks callbackGuard(&callbacks);

		// get the header information from the DOM
		m_tempoModel.loadSettings(dataFile.head(), "bpm");
		m_timeSigModel.loadSettings(dataFile.head(), "timesig");
		m_masterVolumeModel.loadSettings(dataFile.head(), "mastervol");
		m_masterPitchModel.loadSettings(dataFile.head(), "masterpitch");

		getTimeline(PlayMode::Song).setLoopEnabled(false);

		// Backward compatibility for LMMS <= 0.4.15
		PeakController::initGetControllerBySetting();

		// Load mixer first to be able to set the correct range for mixer channels
		QDomNode node = dataFile.content().firstChildElement(Engine::mixer()->nodeName());
		if (!node.isNull())
		{
			Engine::mixer()->restoreState(node.toElement());
			if (getGUI() != nullptr)
			{
				getGUI()->mixerView()->refreshDisplay();
			}
		}

		const QDomNodeList tclist = dataFile.content().elementsByTagName("trackcontainer");
		m_nLoadingTrack = 0;
		for (int i = 0; i < tclist.count(); ++i)
		{
			for (QDomNode nd = tclist.at(i).firstChild(); !nd.isNull(); nd = nd.nextSibling())
			{
				if (nd.isElement() && nd.nodeName() == "track")
				{
					++m_nLoadingTrack;
				}
			}
		}

		node = dataFile.content().firstChild();
		while (!node.isNull() && !isCancelled())
		{
			if (callbacks.isCancelled && callbacks.isCancelled())
			{
				loadingCancelled();
				break;
			}

			if (node.isElement())
			{
				if (node.nodeName() == "trackcontainer")
				{
					static_cast<JournallingObject*>(this)->restoreState(node.toElement());
				}
				else if (node.nodeName() == "controllers")
				{
					restoreControllerStates(node.toElement());
				}
				else if (node.nodeName() == "scales")
				{
					restoreScaleStates(node.toElement());
				}
				else if (node.nodeName() == "keymaps")
				{
					restoreKeymapStates(node.toElement());
				}
				else if (node.nodeName() == QLatin1String(WorkspaceLayoutSnapshot::kProjectPresetTag))
				{
					const auto parsed = WorkspaceLayoutSnapshot::fromXml(node.toElement());
					if (parsed.isValid())
					{
						m_projectLayoutPreset = parsed;
					}
				}
				else if (node.nodeName() == QLatin1String(WorkspaceLayoutSnapshot::kCurrentStateTag))
				{
					const auto parsed = WorkspaceLayoutSnapshot::fromXml(node.toElement());
					if (parsed.isValid())
					{
						m_currentLayoutState = parsed;
					}
				}
				else if (getGUI() != nullptr)
				{
					if (node.nodeName() == getGUI()->getControllerRackView()->nodeName())
					{
						getGUI()->getControllerRackView()->restoreState(node.toElement());
					}
					else if (node.nodeName() == getGUI()->pianoRoll()->nodeName())
					{
						getGUI()->pianoRoll()->restoreState(node.toElement());
					}
					else if (node.nodeName() == getGUI()->automationEditor()->m_editor->nodeName())
					{
						getGUI()->automationEditor()->m_editor->restoreState(node.toElement());
					}
					else if (node.nodeName() == getGUI()->getProjectNotes()->nodeName())
					{
						getGUI()->getProjectNotes()->SerializingObject::restoreState(node.toElement());
					}
					else if (node.nodeName() == getTimeline(PlayMode::Song).nodeName())
					{
						getTimeline(PlayMode::Song).restoreState(node.toElement());
					}
				}
			}
			node = node.nextSibling();
		}

		// quirk for fixing projects with broken positions of Clips inside pattern tracks
		Engine::patternStore()->fixIncorrectPositions();

		// Connect controller links to their controllers now that everything is loaded
		ControllerConnection::finalizeConnections();

		// Remove dummy controllers that were added for correct connections
		m_controllers.erase(std::remove_if(m_controllers.begin(), m_controllers.end(),
			[](Controller* c) { return c->type() == Controller::ControllerType::Dummy; }),
			m_controllers.end());

		// resolve all IDs so that autoModels are automated
		AutomationClip::resolveAllIDs();

		// Legacy compatibility: if no explicit <workspacelayoutcurrent> exists,
		// extract meaningful legacy window state as the resumed arrangement
		// without inventing an explicit project preset.
		if (!m_currentLayoutState.has_value())
		{
			const auto legacyLayout = WorkspaceLayoutSnapshot::fromLegacyProjectDom(dataFile.content());
			if (legacyLayout.isValid())
			{
				m_currentLayoutState = legacyLayout;
			}
		}
	}

	emit projectLayoutPresetChanged();
	setProjectFileName(canonicalProjectPath);

	if (isCancelled())
	{
		m_isCancelled = false;
		result.cancelled = true;
		result.errorMessage = tr("Project loading was cancelled.");
		return result;
	}

	if (hasErrors())
	{
		result.warnings.append(errorSummary());
	}

	// Clear the loading flag before updateLength() so song length is computed
	// and lengthChanged() updates SongEditor's horizontal scrollbar immediately.
	m_loadingProject = false;
	updateLength();
	setModified(isDirty);
	m_loadOnLaunch = false;

	result.success = true;
	result.tracksApplied = countTracks()
		+ (Engine::patternStore() ? Engine::patternStore()->countTracks() : 0);
	return result;
}


void Song::populateProjectDataFile(DataFile& dataFile)
{
	using gui::getGUI;

	ScopedAutomatedModelCache automatedCacheGuard;
	m_savingProject = true;

	m_tempoModel.saveSettings( dataFile, dataFile.head(), "bpm" );
	m_timeSigModel.saveSettings( dataFile, dataFile.head(), "timesig" );
	m_masterVolumeModel.saveSettings( dataFile, dataFile.head(), "mastervol" );
	m_masterPitchModel.saveSettings( dataFile, dataFile.head(), "masterpitch" );

	saveState( dataFile, dataFile.content() );

	Engine::mixer()->saveState( dataFile, dataFile.content() );
	if( getGUI() != nullptr )
	{
		getGUI()->getControllerRackView()->saveState( dataFile, dataFile.content() );
		getGUI()->pianoRoll()->saveState( dataFile, dataFile.content() );
		getGUI()->automationEditor()->m_editor->saveState( dataFile, dataFile.content() );
		getGUI()->getProjectNotes()->SerializingObject::saveState( dataFile, dataFile.content() );
		getTimeline(PlayMode::Song).saveState(dataFile, dataFile.content());
	}

	saveControllerStates( dataFile, dataFile.content() );

	saveScaleStates(dataFile, dataFile.content());
	saveKeymapStates(dataFile, dataFile.content());

	// Persist current live arrangement independently of the optional project preset.
	std::optional<WorkspaceLayoutSnapshot> currentToSave = m_currentLayoutState;
	if (m_liveLayoutCaptureProvider)
	{
		const auto live = m_liveLayoutCaptureProvider();
		if (live.isValid())
		{
			currentToSave = live;
		}
	}
	if (currentToSave.has_value() && currentToSave->isValid())
	{
		dataFile.content().appendChild(
			currentToSave->toXml(dataFile, QLatin1String(WorkspaceLayoutSnapshot::kCurrentStateTag)));
	}
	if (m_projectLayoutPreset.has_value() && m_projectLayoutPreset->isValid())
	{
		dataFile.content().appendChild(
			m_projectLayoutPreset->toXml(dataFile, QLatin1String(WorkspaceLayoutSnapshot::kProjectPresetTag)));
	}

	m_savingProject = false;
}

void Song::setProjectLayoutPreset(const WorkspaceLayoutSnapshot& snapshot)
{
	if (!snapshot.isValid()) { return; }
	m_projectLayoutPreset = snapshot;
	emit projectLayoutPresetChanged();
}

void Song::clearProjectLayoutPreset()
{
	if (!m_projectLayoutPreset.has_value()) { return; }
	m_projectLayoutPreset.reset();
	emit projectLayoutPresetChanged();
}

void Song::setCurrentLayoutState(const WorkspaceLayoutSnapshot& snapshot)
{
	if (!snapshot.isValid()) { return; }
	m_currentLayoutState = snapshot;
}

void Song::setLiveLayoutCaptureProvider(std::function<WorkspaceLayoutSnapshot()> provider)
{
	m_liveLayoutCaptureProvider = std::move(provider);
}


// only save current song as filename and do nothing else
bool Song::saveProjectFile(const QString & filename, bool withResources)
{
	// ensure property order in file is consistent across saves
#if QT_VERSION < QT_VERSION_CHECK(6, 6, 0)
	qSetGlobalQHashSeed(0);
#else
	QHashSeed::setDeterministicGlobalSeed();
#endif

	ScopedCachedPluginState cacheGuard(false);
	DataFile dataFile( DataFile::Type::SongProject );
	populateProjectDataFile( dataFile );

	bool writeStatus = dataFile.writeFile(filename, withResources);

	// revert to a randomized global seed for Qt
#if QT_VERSION < QT_VERSION_CHECK(6, 6, 0)
	qSetGlobalQHashSeed(-1);
#else
	QHashSeed::resetRandomGlobalSeed();
#endif

	return writeStatus;
}


// serialize current song directly to UTF-8 XML in memory without disk I/O
QByteArray Song::saveProjectToByteArray(bool allowCachedPluginState)
{
	// ensure property order in XML is consistent across snapshots
#if QT_VERSION < QT_VERSION_CHECK(6, 6, 0)
	qSetGlobalQHashSeed(0);
#else
	QHashSeed::setDeterministicGlobalSeed();
#endif

	ScopedCachedPluginState cacheGuard(allowCachedPluginState);
	DataFile dataFile( DataFile::Type::SongProject );
	populateProjectDataFile( dataFile );

	QByteArray xmlBytes;
	QTextStream stream( &xmlBytes, QIODevice::WriteOnly );
	dataFile.write( stream );
	stream.flush();

	// revert to a randomized global seed for Qt
#if QT_VERSION < QT_VERSION_CHECK(6, 6, 0)
	qSetGlobalQHashSeed(-1);
#else
	QHashSeed::resetRandomGlobalSeed();
#endif

	return xmlBytes;
}



// Save the current song
bool Song::guiSaveProject()
{
	return guiSaveProjectAs(m_fileName);
}




// Save the current song with the given filename
bool Song::guiSaveProjectAs(const QString & filename)
{
	DataFile dataFile(DataFile::Type::SongProject);
	QString fileNameWithExtension = dataFile.nameWithExtension(filename);

	bool withResources = m_saveOptions.saveAsProjectBundle.value();

	bool const saveResult = saveProjectFile(fileNameWithExtension, withResources);

	// After saving, restore default save options.
	m_saveOptions.setDefaultOptions();

	// If we saved a bundle, we keep the project on the original
	// file and still keep it as modified
	if (saveResult && !withResources)
	{
		setModified(false);
		setProjectFileName(fileNameWithExtension);
	}

	return saveResult;
}




void Song::saveControllerStates( QDomDocument & doc, QDomElement & element )
{
	// save settings of controllers
	QDomElement controllersNode = doc.createElement( "controllers" );
	element.appendChild( controllersNode );
	for (const auto& controller : m_controllers)
	{
		controller->saveState(doc, controllersNode);
	}
}




void Song::restoreControllerStates( const QDomElement & element )
{
	QDomNode node = element.firstChild();
	while( !node.isNull() && !isCancelled() )
	{
		Controller * c = Controller::create( node.toElement(), this );
		if (c) {addController(c);}
		else
		{
			// Fix indices to ensure correct connections
			m_controllers.push_back(Controller::create(Controller::ControllerType::Dummy, this));
		}

		node = node.nextSibling();
	}
}



void Song::removeAllControllers()
{
	while (m_controllers.size() != 0)
	{
		removeController(m_controllers.at(0));
	}

	m_controllers.clear();
}



void Song::saveScaleStates(QDomDocument &doc, QDomElement &element)
{
	QDomElement scalesNode = doc.createElement("scales");
	element.appendChild(scalesNode);

	for (const auto& scale : m_scales)
	{
		scale->saveState(doc, scalesNode);
	}
}


void Song::restoreScaleStates(const QDomElement &element)
{
	QDomNode node = element.firstChild();

	for (auto i = std::size_t{0}; i < MaxScaleCount && !node.isNull() && !isCancelled(); i++)
	{
		m_scales[i]->restoreState(node.toElement());
		node = node.nextSibling();
	}
	emit scaleListChanged(-1);
}


void Song::saveKeymapStates(QDomDocument &doc, QDomElement &element)
{
	QDomElement keymapsNode = doc.createElement("keymaps");
	element.appendChild(keymapsNode);

	for (const auto& keymap : m_keymaps)
	{
		keymap->saveState(doc, keymapsNode);
	}
}


void Song::restoreKeymapStates(const QDomElement &element)
{
	QDomNode node = element.firstChild();

	for (auto i = std::size_t{0}; i < MaxKeymapCount && !node.isNull() && !isCancelled(); i++)
	{
		m_keymaps[i]->restoreState(node.toElement());
		node = node.nextSibling();
	}
	emit keymapListChanged(-1);
}


void Song::exportProjectMidi(const std::filesystem::path& filePath) const
{
	// instantiate midi export plugin
	TrackContainer::TrackList const & tracks = this->tracks();
	TrackContainer::TrackList const & patternStoreTracks = Engine::patternStore()->tracks();

	ExportFilter *exf = dynamic_cast<ExportFilter *> (Plugin::instantiate("midiexport", nullptr, nullptr));
	if (exf)
	{
		exf->tryExport(tracks, patternStoreTracks, getTempo(), m_masterPitchModel.value(), filePath);
	}
	else
	{
		qDebug() << "failed to load midi export filter!";
	}

}



void Song::updateFramesPerTick()
{
	Engine::updateFramesPerTick();
}




void Song::setModified()
{
	setModified(true);
}

void Song::setProjectFileName(QString const & projectFileName)
{
	if (m_fileName != projectFileName)
	{
		m_fileName = projectFileName;
		emit projectFileNameChanged();
	}
}




void Song::addController( Controller * controller )
{
	bool containsController = std::find(m_controllers.begin(), m_controllers.end(), controller) != m_controllers.end();
	if (controller && !containsController)
	{
		m_controllers.push_back(controller);
		emit controllerAdded( controller );

		this->setModified();
	}
}




void Song::removeController( Controller * controller )
{
	auto it = std::find(m_controllers.begin(), m_controllers.end(), controller);
	if (it != m_controllers.end())
	{
		m_controllers.erase(it);

		emit controllerRemoved( controller );
		delete controller;

		this->setModified();
	}
}




void Song::clearErrors()
{
	m_errors.clear();
}



void Song::collectError( const QString error )
{
	if (!m_errors.contains(error)) { m_errors[error] = 1; }
	else { m_errors[ error ]++; }
}



bool Song::hasErrors()
{
	return !(m_errors.isEmpty());
}



QString Song::errorSummary()
{
	QString errors;

	auto i = m_errors.constBegin();
	while (i != m_errors.constEnd())
	{
		errors.append( i.key() );
		if( i.value() > 1 )
		{
			errors.append( tr(" (repeated %1 times)").arg( i.value() ) );
		}
		errors.append("\n");
		++i;
	}

	errors.prepend( "\n\n" );
	errors.prepend( tr( "The following errors occurred while loading: " ) );

	return errors;
}

bool Song::isSavingProject() const {
	return m_savingProject;
}


std::shared_ptr<const Scale> Song::getScale(unsigned int index) const
{
	if (index >= MaxScaleCount) {index = 0;}

	return std::atomic_load(&m_scales[index]);
}


std::shared_ptr<const Keymap> Song::getKeymap(unsigned int index) const
{
	if (index >= MaxKeymapCount) {index = 0;}

	return std::atomic_load(&m_keymaps[index]);
}


void Song::setScale(unsigned int index, std::shared_ptr<Scale> newScale)
{
	if (index >= MaxScaleCount) {index = 0;}

	Engine::audioEngine()->requestChangeInModel();
	std::atomic_store(&m_scales[index], newScale);
	emit scaleListChanged(index);
	Engine::audioEngine()->doneChangeInModel();
}


void Song::setKeymap(unsigned int index, std::shared_ptr<Keymap> newMap)
{
	if (index >= MaxKeymapCount) {index = 0;}

	Engine::audioEngine()->requestChangeInModel();
	std::atomic_store(&m_keymaps[index], newMap);
	emit keymapListChanged(index);
	Engine::audioEngine()->doneChangeInModel();
}

namespace
{

// Standard ISO C++20 explicit-instantiation accessor to invoke private
// Song::setModified(bool) without modifying Song.h (zero ABI changes).
// Can be removed once revertProjectInPlace moves onto Song directly.
template <void (Song::*MemFn)(bool)>
struct SongSetModifiedTag
{
	friend void invokeSongSetModified(Song* song, bool value)
	{
		(song->*MemFn)(value);
	}
};

void invokeSongSetModified(Song* song, bool value);
template struct SongSetModifiedTag<&Song::setModified>;

class ScopedJournallingDisabled
{
public:
	explicit ScopedJournallingDisabled(ProjectJournal* journal)
		: m_journal(journal)
		, m_previous(journal ? journal->isJournalling() : false)
	{
		if (m_journal)
		{
			m_journal->setJournalling(false);
		}
	}

	~ScopedJournallingDisabled()
	{
		if (m_journal)
		{
			m_journal->setJournalling(m_previous);
		}
	}

	ScopedJournallingDisabled(const ScopedJournallingDisabled&) = delete;
	ScopedJournallingDisabled& operator=(const ScopedJournallingDisabled&) = delete;

private:
	ProjectJournal* m_journal;
	bool m_previous;
};

bool isTransientGuiNodeName(const QString& name)
{
	return name == QLatin1String("ControllerRackView")
		|| name == QLatin1String("pianoroll")
		|| name == QLatin1String("automationeditor");
}

bool isTransientGuiAttr(const QString& tagName, const QString& attrName, const QString& attrValue)
{
	if (attrName.startsWith(QLatin1String("creator")))
	{
		return true;
	}
	if (attrName == QLatin1String("metadata") && attrValue == QLatin1String("1"))
	{
		return true;
	}
	if (tagName == QLatin1String("group") && attrName == QLatin1String("collapsed"))
	{
		return true;
	}
	if (tagName == QLatin1String("mixer")
		|| tagName == QLatin1String("trackcontainer")
		|| tagName == QLatin1String("patternstore")
		|| tagName == QLatin1String("projectnotes")
		|| tagName == QLatin1String("timeline"))
	{
		if (attrName == QLatin1String("visible")
			|| attrName == QLatin1String("x")
			|| attrName == QLatin1String("y")
			|| attrName == QLatin1String("width")
			|| attrName == QLatin1String("height")
			|| attrName == QLatin1String("maximized")
			|| attrName == QLatin1String("minimized"))
		{
			return true;
		}
	}
	return false;
}

bool isClipNodeName(const QString& name)
{
	return name == QLatin1String("midiclip")
		|| name == QLatin1String("sampleclip")
		|| name == QLatin1String("patternclip")
		|| name == QLatin1String("automationclip");
}

bool isMetadataChild(const QDomElement& el)
{
	return el.attribute(QStringLiteral("metadata")).toInt() != 0;
}

void appendCanonicalElement(const QDomElement& el, QString& out, bool skipDirectClips = false)
{
	if (el.isNull())
	{
		return;
	}
	const QString tag = el.tagName();
	out.append(QLatin1Char('<'));
	out.append(tag);

	const QDomNamedNodeMap attrs = el.attributes();
	std::map<QString, QString> sortedAttrs;
	for (int i = 0; i < attrs.count(); ++i)
	{
		const QDomAttr attr = attrs.item(i).toAttr();
		if (attr.isNull())
		{
			continue;
		}
		if (isTransientGuiAttr(tag, attr.name(), attr.value()))
		{
			continue;
		}
		sortedAttrs.emplace(attr.name(), attr.value());
	}
	for (const auto& [k, v] : sortedAttrs)
	{
		out.append(QLatin1Char(' '));
		out.append(k);
		out.append(QLatin1String("=\""));
		out.append(v.toHtmlEscaped());
		out.append(QLatin1Char('"'));
	}
	out.append(QLatin1Char('>'));

	for (QDomNode child = el.firstChild(); !child.isNull(); child = child.nextSibling())
	{
		if (child.isElement())
		{
			const QDomElement childEl = child.toElement();
			const QString childTag = childEl.tagName();
			if (isTransientGuiNodeName(childTag) || isMetadataChild(childEl))
			{
				continue;
			}
			if (skipDirectClips && isClipNodeName(childTag))
			{
				continue;
			}
			appendCanonicalElement(childEl, out, false);
		}
		else if (child.isText() || child.isCDATASection())
		{
			const QString text = child.nodeValue().trimmed();
			if (!text.isEmpty())
			{
				out.append(text.toHtmlEscaped());
			}
		}
	}

	out.append(QLatin1String("</"));
	out.append(tag);
	out.append(QLatin1Char('>'));
}

QString canonicalXml(const QDomElement& el)
{
	if (el.isNull())
	{
		return {};
	}
	QString out;
	appendCanonicalElement(el, out, false);
	return out;
}

QString canonicalTrackWithoutClips(const QDomElement& trackEl)
{
	if (trackEl.isNull())
	{
		return {};
	}
	QString out;
	appendCanonicalElement(trackEl, out, true);
	return out;
}

QString canonicalDirectClips(const QDomElement& trackEl)
{
	QString out;
	for (QDomElement child = trackEl.firstChildElement(); !child.isNull();
		child = child.nextSiblingElement())
	{
		if (isClipNodeName(child.tagName()) && !isMetadataChild(child))
		{
			appendCanonicalElement(child, out, false);
		}
	}
	return out;
}

QString canonicalDirectSends(const QDomElement& channelEl)
{
	QString out;
	for (QDomElement send = channelEl.firstChildElement(QStringLiteral("send"));
		!send.isNull(); send = send.nextSiblingElement(QStringLiteral("send")))
	{
		appendCanonicalElement(send, out, false);
	}
	return out;
}

std::vector<QDomElement> directChildElements(const QDomElement& parent, const QString& tagName)
{
	std::vector<QDomElement> result;
	for (QDomElement el = parent.firstChildElement(tagName); !el.isNull();
		el = el.nextSiblingElement(tagName))
	{
		result.push_back(el);
	}
	return result;
}

QString readAttrOrChildValue(const QDomElement& parent, const QString& name)
{
	if (parent.hasAttribute(name))
	{
		return parent.attribute(name);
	}
	const QDomElement child = parent.firstChildElement(name);
	if (!child.isNull())
	{
		if (child.hasAttribute(QStringLiteral("value")))
		{
			return child.attribute(QStringLiteral("value"));
		}
		return canonicalXml(child);
	}
	return {};
}

int readIntModelValue(const QDomElement& parent, const QString& name, int fallback)
{
	bool ok = false;
	const QString raw = readAttrOrChildValue(parent, name);
	const int val = raw.toInt(&ok);
	return ok ? val : fallback;
}

bool readBoolModelValue(const QDomElement& parent, const QString& name, bool fallback)
{
	const QString raw = readAttrOrChildValue(parent, name);
	if (raw.isEmpty())
	{
		return fallback;
	}
	return raw.toInt() != 0;
}

void appendPluginIdentityAttrs(const QDomElement& pluginEl, QString& out)
{
	static const QStringList kIdentityAttrs = {
		QStringLiteral("plugin"),
		QStringLiteral("path"),
		QStringLiteral("uri"),
		QStringLiteral("id"),
		QStringLiteral("classid"),
		QStringLiteral("cid"),
		QStringLiteral("filename"),
		QStringLiteral("src"),
		QStringLiteral("name"),
	};

	out.append(pluginEl.tagName());
	out.append(QLatin1Char(':'));
	for (const QString& attr : kIdentityAttrs)
	{
		if (pluginEl.hasAttribute(attr))
		{
			out.append(attr);
			out.append(QLatin1Char('='));
			out.append(pluginEl.attribute(attr));
			out.append(QLatin1Char(';'));
		}
	}
	const QDomElement keyEl = pluginEl.firstChildElement(QStringLiteral("key"));
	if (!keyEl.isNull())
	{
		out.append(canonicalXml(keyEl));
	}
}

QString extractInstrumentIdentity(const QDomElement& trackEl)
{
	const QDomElement inner = trackEl.firstChildElement(QStringLiteral("instrumenttrack"));
	if (inner.isNull())
	{
		return {};
	}
	const QDomElement inst = inner.firstChildElement(QStringLiteral("instrument"));
	if (inst.isNull())
	{
		return {};
	}
	QString out;
	out.append(inst.attribute(QStringLiteral("name")));
	out.append(QLatin1Char('|'));
	const QDomElement pluginEl = inst.firstChildElement();
	if (!pluginEl.isNull())
	{
		appendPluginIdentityAttrs(pluginEl, out);
	}
	return out;
}

QString extractFxChainIdentity(const QDomElement& containerEl)
{
	const QDomElement fx = containerEl.firstChildElement(QStringLiteral("fxchain"));
	if (fx.isNull())
	{
		return {};
	}
	QString out;
	for (QDomElement effect = fx.firstChildElement(QStringLiteral("effect"));
		!effect.isNull(); effect = effect.nextSiblingElement(QStringLiteral("effect")))
	{
		out.append(QStringLiteral("[effect:"));
		out.append(effect.attribute(QStringLiteral("name")));
		out.append(QLatin1Char('|'));
		for (QDomElement child = effect.firstChildElement(); !child.isNull();
			child = child.nextSiblingElement())
		{
			appendPluginIdentityAttrs(child, out);
			out.append(QLatin1Char(','));
		}
		out.append(QLatin1Char(']'));
	}
	return out;
}

bool instrumentTrackNonPluginChildrenMatch(const QDomElement& baseInner, const QDomElement& workInner)
{
	static const QStringList kUnsupportedChildren = {
		QStringLiteral("eldata"),
		QStringLiteral("chordcreator"),
		QStringLiteral("arpeggiator"),
		QStringLiteral("midiport"),
		QStringLiteral("microtuner"),
		QStringLiteral("midicontrollers"),
	};
	for (const QString& tag : kUnsupportedChildren)
	{
		if (canonicalXml(baseInner.firstChildElement(tag))
			!= canonicalXml(workInner.firstChildElement(tag)))
		{
			return false;
		}
	}
	static const QStringList kUnsupportedAttrs = {
		QStringLiteral("vol"),
		QStringLiteral("pan"),
		QStringLiteral("fxch"),
		QStringLiteral("pitch"),
		QStringLiteral("pitchrange"),
		QStringLiteral("basenote"),
		QStringLiteral("firstkey"),
		QStringLiteral("lastkey"),
		QStringLiteral("usemasterpitch"),
		QStringLiteral("enablecc"),
		QStringLiteral("surr_fb"),
		QStringLiteral("surr_z"),
		QStringLiteral("lfe_send"),
		QStringLiteral("channel_layout"),
	};
	for (const QString& attr : kUnsupportedAttrs)
	{
		if (readAttrOrChildValue(baseInner, attr) != readAttrOrChildValue(workInner, attr))
		{
			return false;
		}
	}
	return true;
}

void clearActiveEditorsForTrack(Track* track)
{
	if (!track || gui::getGUI() == nullptr)
	{
		return;
	}
	if (auto* pr = gui::getGUI()->pianoRoll())
	{
		if (const auto* clip = pr->currentMidiClip(); clip && clip->getTrack() == track)
		{
			pr->setCurrentMidiClip(nullptr);
		}
	}
	if (auto* aew = gui::getGUI()->automationEditor(); aew && aew->m_editor)
	{
		if (const auto* clip = aew->m_editor->currentClip(); clip && clip->getTrack() == track)
		{
			aew->setCurrentClip(nullptr);
		}
	}
}

void restoreBasicTrackAttributes(Track* track, const QDomElement& baseTrack, const QDomElement& workTrack)
{
	if (baseTrack.hasAttribute(QStringLiteral("name")) != workTrack.hasAttribute(QStringLiteral("name"))
		|| baseTrack.attribute(QStringLiteral("name")) != workTrack.attribute(QStringLiteral("name")))
	{
		const QString newName = baseTrack.hasAttribute(QStringLiteral("name"))
			? baseTrack.attribute(QStringLiteral("name"))
			: baseTrack.firstChildElement().attribute(QStringLiteral("name"));
		track->setName(newName);
	}
	if (readAttrOrChildValue(baseTrack, QStringLiteral("muted"))
		!= readAttrOrChildValue(workTrack, QStringLiteral("muted")))
	{
		track->setMuted(readBoolModelValue(baseTrack, QStringLiteral("muted"), track->isMuted()));
	}
	if (readAttrOrChildValue(baseTrack, QStringLiteral("solo"))
		!= readAttrOrChildValue(workTrack, QStringLiteral("solo")))
	{
		track->setSolo(readBoolModelValue(baseTrack, QStringLiteral("solo"), track->isSolo()));
	}
	if (baseTrack.attribute(QStringLiteral("mutedBeforeSolo"), QStringLiteral("0"))
		!= workTrack.attribute(QStringLiteral("mutedBeforeSolo"), QStringLiteral("0")))
	{
		track->setMutedBeforeSolo(
			baseTrack.attribute(QStringLiteral("mutedBeforeSolo"), QStringLiteral("0")).toInt() != 0);
	}
	if (baseTrack.hasAttribute(QStringLiteral("color")) != workTrack.hasAttribute(QStringLiteral("color"))
		|| baseTrack.attribute(QStringLiteral("color")) != workTrack.attribute(QStringLiteral("color")))
	{
		if (baseTrack.hasAttribute(QStringLiteral("color")))
		{
			track->setColor(QColor{baseTrack.attribute(QStringLiteral("color"))});
		}
		else
		{
			track->setColor(std::nullopt);
		}
	}
	if (baseTrack.attribute(QStringLiteral("trackheight")) != workTrack.attribute(QStringLiteral("trackheight")))
	{
		const int storedHeight = baseTrack.attribute(QStringLiteral("trackheight")).toInt();
		if (storedHeight >= MINIMAL_TRACK_HEIGHT)
		{
			track->setHeight(storedHeight);
		}
	}
}

bool restoreChannelSendsFromDom(Mixer* mixer, int num, const QDomElement& baseCh)
{
	MixerChannel* ch = mixer->mixerChannel(num);
	if (!ch)
	{
		return false;
	}
	while (!ch->m_sends.empty())
	{
		mixer->deleteChannelSend(ch->m_sends.front());
	}
	for (QDomElement send = baseCh.firstChildElement(QStringLiteral("send"));
		!send.isNull(); send = send.nextSiblingElement(QStringLiteral("send")))
	{
		const int sendTo = send.attribute(QStringLiteral("channel")).toInt();
		if (sendTo < 0 || sendTo >= mixer->numChannels())
		{
			continue;
		}
		auto mapping = loadChannelMapping(send);
		if (!mapping)
		{
			mapping = AudioChannelMapping{};
		}
		const auto mappingError = mapping->validationError(
			ch->channelLayout().channels(),
			mixer->mixerChannel(sendTo)->channelLayout().channels());
		MixerRoute* route = mixer->createChannelSend(num, sendTo, 1.0f,
			mappingError.isEmpty() ? *mapping : AudioChannelMapping{});
		if (!route)
		{
			continue;
		}
		if (!mappingError.isEmpty())
		{
			return false;
		}
		route->amount()->loadSettings(send, QStringLiteral("amount"));
	}
	return true;
}

} // namespace

bool revertProjectInPlace(const QByteArray& baselineXml,
	const QByteArray& workingXml,
	bool* didApplyChangesOut)
{
	if (didApplyChangesOut)
	{
		*didApplyChangesOut = false;
	}
	if (baselineXml.isEmpty() || workingXml.isEmpty())
	{
		return false;
	}

	Song* song = Engine::getSong();
	Mixer* mixer = Engine::mixer();
	if (!song || !mixer)
	{
		return false;
	}

	QDomDocument baseDoc;
	QDomDocument workDoc;
	if (!static_cast<bool>(baseDoc.setContent(baselineXml))
		|| !static_cast<bool>(workDoc.setContent(workingXml)))
	{
		return false;
	}

	const QDomElement baseRoot = baseDoc.documentElement();
	const QDomElement workRoot = workDoc.documentElement();
	const QDomElement baseHead = baseRoot.firstChildElement(QStringLiteral("head"));
	const QDomElement workHead = workRoot.firstChildElement(QStringLiteral("head"));
	const QDomElement baseSong = baseRoot.firstChildElement(QStringLiteral("song"));
	const QDomElement workSong = workRoot.firstChildElement(QStringLiteral("song"));
	if (baseHead.isNull() || workHead.isNull() || baseSong.isNull() || workSong.isNull())
	{
		return false;
	}

	// Must have exactly one <trackcontainer> under <song> in both documents.
	const auto baseContainers = directChildElements(baseSong, QStringLiteral("trackcontainer"));
	const auto workContainers = directChildElements(workSong, QStringLiteral("trackcontainer"));
	if (baseContainers.size() != 1 || workContainers.size() != 1)
	{
		return false;
	}

	// Fall back to full load if any non-track song-level section changed.
	static const QStringList kStrictSongSections = {
		QStringLiteral("controllers"),
		QStringLiteral("scales"),
		QStringLiteral("keymaps"),
		QStringLiteral("projectnotes"),
		QStringLiteral("timeline"),
	};
	for (const QString& section : kStrictSongSections)
	{
		if (canonicalXml(baseSong.firstChildElement(section))
			!= canonicalXml(workSong.firstChildElement(section)))
		{
			return false;
		}
	}

	// Validate <mixer> structure.
	const QDomElement baseMixer = baseSong.firstChildElement(QStringLiteral("mixer"));
	const QDomElement workMixer = workSong.firstChildElement(QStringLiteral("mixer"));
	if (baseMixer.isNull() != workMixer.isNull())
	{
		return false;
	}

	std::vector<QDomElement> baseChannels;
	std::vector<QDomElement> workChannels;
	if (!baseMixer.isNull())
	{
		baseChannels = directChildElements(baseMixer, QStringLiteral("mixerchannel"));
		workChannels = directChildElements(workMixer, QStringLiteral("mixerchannel"));
		if (baseChannels.size() != workChannels.size())
		{
			return false;
		}
		for (std::size_t i = 0; i < baseChannels.size(); ++i)
		{
			const int baseNum = baseChannels[i].attribute(QStringLiteral("num")).toInt();
			const int workNum = workChannels[i].attribute(QStringLiteral("num")).toInt();
			if (baseNum != workNum || baseNum < 0 || baseNum >= mixer->numChannels())
			{
				return false;
			}
			if (extractFxChainIdentity(baseChannels[i]) != extractFxChainIdentity(workChannels[i]))
			{
				return false;
			}
		}
	}

	// Validate <track> structure and plugin identities.
	const auto baseTracks = directChildElements(baseContainers[0], QStringLiteral("track"));
	const auto workTracks = directChildElements(workContainers[0], QStringLiteral("track"));
	const auto& liveTracks = song->tracks();
	if (baseTracks.size() != workTracks.size()
		|| baseTracks.size() != static_cast<std::size_t>(liveTracks.size()))
	{
		return false;
	}

	for (std::size_t i = 0; i < baseTracks.size(); ++i)
	{
		const QDomElement& bt = baseTracks[i];
		const QDomElement& wt = workTracks[i];
		if (bt.attribute(QStringLiteral("type")) != wt.attribute(QStringLiteral("type")))
		{
			return false;
		}
		const auto type = static_cast<Track::Type>(bt.attribute(QStringLiteral("type")).toInt());
		if (liveTracks[i]->type() != type)
		{
			return false;
		}
		if (type == Track::Type::Instrument)
		{
			if (extractInstrumentIdentity(bt) != extractInstrumentIdentity(wt))
			{
				return false;
			}
			const QDomElement bInner = bt.firstChildElement(QStringLiteral("instrumenttrack"));
			const QDomElement wInner = wt.firstChildElement(QStringLiteral("instrumenttrack"));
			if (extractFxChainIdentity(bInner) != extractFxChainIdentity(wInner))
			{
				return false;
			}
			if (canonicalXml(bInner) != canonicalXml(wInner)
				&& !instrumentTrackNonPluginChildrenMatch(bInner, wInner))
			{
				return false;
			}
		}
		else if (type == Track::Type::Sample)
		{
			const QDomElement bInner = bt.firstChildElement(QStringLiteral("sampletrack"));
			const QDomElement wInner = wt.firstChildElement(QStringLiteral("sampletrack"));
			if (extractFxChainIdentity(bInner) != extractFxChainIdentity(wInner))
			{
				return false;
			}
			if (canonicalXml(bInner) != canonicalXml(wInner))
			{
				// Only allow clip/basic-attr changes on sample tracks for now;
				// fall back cleanly if inner sampletrack settings differ.
				return false;
			}
		}
		else if (type == Track::Type::Pattern)
		{
			const QDomElement bInner = bt.firstChildElement(QStringLiteral("patterntrack"));
			const QDomElement wInner = wt.firstChildElement(QStringLiteral("patterntrack"));
			if (canonicalXml(bInner) != canonicalXml(wInner))
			{
				return false;
			}
		}
	}

	// All safety checks passed — apply only the changed entities in-place.
	ScopedJournallingDisabled journalGuard(Engine::projectJournal());
	bool didApply = false;
	bool anyMixerChanged = false;
	bool anyMixerGraphChanged = false;
	bool anyAutomationClipTouched = false;

	// 1. <head>
	if (readAttrOrChildValue(baseHead, QStringLiteral("bpm"))
		!= readAttrOrChildValue(workHead, QStringLiteral("bpm")))
	{
		song->tempoModel().loadSettings(baseHead, QStringLiteral("bpm"));
		didApply = true;
	}
	if (baseHead.attribute(QStringLiteral("timesig_numerator"))
			!= workHead.attribute(QStringLiteral("timesig_numerator"))
		|| baseHead.attribute(QStringLiteral("timesig_denominator"))
			!= workHead.attribute(QStringLiteral("timesig_denominator"))
		|| canonicalXml(baseHead.firstChildElement(QStringLiteral("timesig")))
			!= canonicalXml(workHead.firstChildElement(QStringLiteral("timesig"))))
	{
		song->getTimeSigModel().loadSettings(baseHead, QStringLiteral("timesig"));
		didApply = true;
	}
	if (readAttrOrChildValue(baseHead, QStringLiteral("mastervol"))
		!= readAttrOrChildValue(workHead, QStringLiteral("mastervol")))
	{
		song->setMasterVolume(readIntModelValue(baseHead, QStringLiteral("mastervol"), song->masterVolume()));
		didApply = true;
	}
	if (readAttrOrChildValue(baseHead, QStringLiteral("masterpitch"))
		!= readAttrOrChildValue(workHead, QStringLiteral("masterpitch")))
	{
		song->setMasterPitch(readIntModelValue(baseHead, QStringLiteral("masterpitch"), song->masterPitch()));
		didApply = true;
	}

	// 2. <mixer> hrtf attribute (outside requestChangesGuard).
	if (!baseMixer.isNull()
		&& baseMixer.attribute(QStringLiteral("hrtf")) != workMixer.attribute(QStringLiteral("hrtf")))
	{
		if (Engine::audioEngine())
		{
			Engine::audioEngine()->setHrtfEnabled(baseMixer.attribute(QStringLiteral("hrtf")).toInt() != 0);
		}
		didApply = true;
		anyMixerChanged = true;
	}

	// 3. <mixerchannel> — layouts first, then scalars/FX/sends.
	if (!baseMixer.isNull())
	{
		std::vector<std::size_t> changedChannels;
		for (std::size_t i = 0; i < baseChannels.size(); ++i)
		{
			if (canonicalXml(baseChannels[i]) != canonicalXml(workChannels[i]))
			{
				changedChannels.push_back(i);
			}
		}

		for (std::size_t i : changedChannels)
		{
			const QDomElement& bc = baseChannels[i];
			const QDomElement& wc = workChannels[i];
			if (bc.attribute(QStringLiteral("channel_layout"))
				!= wc.attribute(QStringLiteral("channel_layout")))
			{
				const int num = bc.attribute(QStringLiteral("num")).toInt();
				MixerChannel* ch = mixer->mixerChannel(num);
				const auto guard = Engine::audioEngine()->requestChangesGuard();
				ch->setChannelLayout(AudioChannelLayout::fromString(
					bc.attribute(QStringLiteral("channel_layout")), DEFAULT_CHANNELS));
				anyMixerChanged = true;
				anyMixerGraphChanged = true;
				didApply = true;
			}
		}

		for (std::size_t i : changedChannels)
		{
			const QDomElement& bc = baseChannels[i];
			const QDomElement& wc = workChannels[i];
			const int num = bc.attribute(QStringLiteral("num")).toInt();
			MixerChannel* ch = mixer->mixerChannel(num);

			if (readAttrOrChildValue(bc, QStringLiteral("volume"))
				!= readAttrOrChildValue(wc, QStringLiteral("volume")))
			{
				ch->m_volumeModel.loadSettings(bc, QStringLiteral("volume"));
			}
			if (readAttrOrChildValue(bc, QStringLiteral("muted"))
				!= readAttrOrChildValue(wc, QStringLiteral("muted")))
			{
				ch->m_muteModel.loadSettings(bc, QStringLiteral("muted"));
			}
			if (readAttrOrChildValue(bc, QStringLiteral("soloed"))
				!= readAttrOrChildValue(wc, QStringLiteral("soloed")))
			{
				ch->m_soloModel.loadSettings(bc, QStringLiteral("soloed"));
			}
			if (bc.attribute(QStringLiteral("name")) != wc.attribute(QStringLiteral("name")))
			{
				ch->m_name = bc.attribute(QStringLiteral("name"));
			}
			if (bc.hasAttribute(QStringLiteral("color")) != wc.hasAttribute(QStringLiteral("color"))
				|| bc.attribute(QStringLiteral("color")) != wc.attribute(QStringLiteral("color")))
			{
				ch->setColor(bc.hasAttribute(QStringLiteral("color"))
					? std::optional<QColor>(QColor{bc.attribute(QStringLiteral("color"))})
					: std::nullopt);
			}

			const QDomElement baseFx = bc.firstChildElement(ch->m_fxChain.nodeName());
			const QDomElement workFx = wc.firstChildElement(ch->m_fxChain.nodeName());
			if (canonicalXml(baseFx) != canonicalXml(workFx))
			{
				const auto guard = Engine::audioEngine()->requestChangesGuard();
				ch->m_fxChain.restoreState(baseFx);
				anyMixerGraphChanged = true;
			}

			if (canonicalDirectSends(bc) != canonicalDirectSends(wc))
			{
				const auto guard = Engine::audioEngine()->requestChangesGuard();
				restoreChannelSendsFromDom(mixer, num, bc);
				anyMixerGraphChanged = true;
			}

			anyMixerChanged = true;
			didApply = true;
		}

		if (anyMixerGraphChanged)
		{
			mixer->refreshPluginBusRoutes();
		}
		if (anyMixerChanged)
		{
			emit mixer->dataChanged();
			if (gui::getGUI() != nullptr && gui::getGUI()->mixerView() != nullptr)
			{
				gui::getGUI()->mixerView()->refreshDisplay();
			}
		}
	}

	// 4. <track> — revert only changed tracks without reloading unchanged plugins.
	for (std::size_t i = 0; i < baseTracks.size(); ++i)
	{
		const QDomElement& bt = baseTracks[i];
		const QDomElement& wt = workTracks[i];
		if (canonicalXml(bt) == canonicalXml(wt))
		{
			continue;
		}

		Track* track = liveTracks[i];
		const bool clipsDiffer = canonicalDirectClips(bt) != canonicalDirectClips(wt);
		const bool nonClipDiffers = canonicalTrackWithoutClips(bt) != canonicalTrackWithoutClips(wt);

		if (clipsDiffer)
		{
			clearActiveEditorsForTrack(track);
			{
				const auto guard = Engine::audioEngine()->requestChangesGuard();
				track->deleteClips();
			}
			for (QDomElement clipEl = bt.firstChildElement(); !clipEl.isNull();
				clipEl = clipEl.nextSiblingElement())
			{
				if (!isClipNodeName(clipEl.tagName()) || isMetadataChild(clipEl))
				{
					continue;
				}
				Clip* clip = track->createClip(TimePos(0));
				clip->restoreState(clipEl);
				if (clipEl.tagName() == QLatin1String("automationclip"))
				{
					anyAutomationClipTouched = true;
				}
			}
			if (track->isAutomationTrack())
			{
				anyAutomationClipTouched = true;
			}
			didApply = true;
		}

		if (nonClipDiffers)
		{
			restoreBasicTrackAttributes(track, bt, wt);
			if (track->type() == Track::Type::Instrument)
			{
				auto* instTrack = static_cast<InstrumentTrack*>(track);
				const QDomElement bInner = bt.firstChildElement(QStringLiteral("instrumenttrack"));
				const QDomElement wInner = wt.firstChildElement(QStringLiteral("instrumenttrack"));
				const QDomElement bInst = bInner.firstChildElement(QStringLiteral("instrument"));
				const QDomElement wInst = wInner.firstChildElement(QStringLiteral("instrument"));
				if (canonicalXml(bInst) != canonicalXml(wInst)
					&& instTrack->instrument() != nullptr
					&& !bInst.firstChildElement().isNull())
				{
					instTrack->instrument()->restoreState(bInst.firstChildElement());
				}

				const QDomElement bFx = bInner.firstChildElement(
					instTrack->audioBusHandle()->effects()->nodeName());
				const QDomElement wFx = wInner.firstChildElement(
					instTrack->audioBusHandle()->effects()->nodeName());
				if (canonicalXml(bFx) != canonicalXml(wFx))
				{
					const auto guard = Engine::audioEngine()->requestChangesGuard();
					instTrack->audioBusHandle()->effects()->restoreState(bFx);
				}
			}
			didApply = true;
		}
	}

	if (anyAutomationClipTouched)
	{
		AutomationClip::resolveAllIDs();
	}

	Engine::projectJournal()->clearJournal();
	song->updateLength();
	invokeSongSetModified(song, false);

	if (didApplyChangesOut)
	{
		*didApplyChangesOut = didApply;
	}
	return true;
}

} // namespace mxm
