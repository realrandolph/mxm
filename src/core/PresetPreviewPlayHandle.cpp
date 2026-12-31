/*
 * PresetPreviewPlayHandle.cpp - implementation of class PresetPreviewPlayHandle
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

#include <QFileInfo>

#include "PresetPreviewPlayHandle.h"
#include "AudioEngine.h"
#include "Engine.h"
#include "Instrument.h"
#include "InstrumentTrack.h"
#include "MxmPluginBridge.h"
#include "PluginFactory.h"
#include "ProjectJournal.h"
#include "TrackContainer.h"

#include <algorithm>
#include <atomic>
#include <limits>

namespace mxm
{

namespace
{

constexpr double kPreviewHoldSeconds = 0.70;
constexpr double kSingleStreamTailSeconds = 0.45;
constexpr double kDirectWarmupAfterLoadSeconds = 0.08;
constexpr double kDirectWarmupSeconds = 0.02;
constexpr double kMinNativeTailSeconds = 0.15;
constexpr double kMaxNativeTailSeconds = 1.50;

bool isDummyInstrument(const Instrument* inst)
{
	return inst == nullptr
		|| inst->descriptor() == nullptr
		|| inst->descriptor()->name == nullptr
		|| QLatin1String(inst->descriptor()->name) == QLatin1String("dummy");
}

} // namespace

// invisible track-container which is needed as parent for preview-channels
class PreviewTrackContainer : public TrackContainer
{
public:
	PreviewTrackContainer() :
		m_previewInstrumentTrack( nullptr ),
		m_previewNote( nullptr ),
		m_activeDirectInstrument( nullptr ),
		m_activeGeneration( 0 ),
		m_dataMutex()
	{
		setJournalling( false );
		m_previewInstrumentTrack = dynamic_cast<InstrumentTrack *>( Track::create( Track::Type::Instrument, this ) );
		m_previewInstrumentTrack->setJournalling( false );
		m_previewInstrumentTrack->setPreviewMode( true );
	}

	~PreviewTrackContainer() override = default;

	QString nodeName() const override
	{
		return "previewtrackcontainer";
	}

	InstrumentTrack* previewInstrumentTrack()
	{
		return m_previewInstrumentTrack;
	}

	NotePlayHandle* previewNote()
	{
		return m_previewNote.load(std::memory_order_acquire);
	}

	void setPreviewNote( NotePlayHandle * _note )
	{
		m_previewNote.store(_note, std::memory_order_release);
	}

	bool testAndSetPreviewNote( NotePlayHandle * expectedVal, NotePlayHandle * newVal )
	{
		return m_previewNote.compare_exchange_strong(expectedVal, newVal);
	}

	Instrument* activeDirectInstrument() const
	{
		return m_activeDirectInstrument.load( std::memory_order_acquire );
	}

	void setActiveDirectInstrument( Instrument* inst )
	{
		m_activeDirectInstrument.store( inst, std::memory_order_release );
	}

	uint64_t activeGeneration() const
	{
		return m_activeGeneration.load( std::memory_order_acquire );
	}

	uint64_t nextGeneration()
	{
		return m_activeGeneration.fetch_add( 1, std::memory_order_acq_rel ) + 1;
	}

	void lockData()
	{
		m_dataMutex.lock();
	}

	void unlockData()
	{
		m_dataMutex.unlock();
	}

	bool isPreviewing()
	{
		bool ret = !m_dataMutex.tryLock();
		if( ret == false )
		{
			m_dataMutex.unlock();
		}
		return ret;
	}


private:
	InstrumentTrack* m_previewInstrumentTrack;
	std::atomic<NotePlayHandle*> m_previewNote;
	std::atomic<Instrument*> m_activeDirectInstrument;
	std::atomic<uint64_t> m_activeGeneration;
	QMutex m_dataMutex;

	friend class PresetPreviewPlayHandle;

} ;


PreviewTrackContainer * PresetPreviewPlayHandle::s_previewTC;



PresetPreviewPlayHandle::PresetPreviewPlayHandle( const QString & _preset_file, bool _load_by_plugin, DataFile *dataFile ) :
	PlayHandle( Type::PresetPreviewHandle ),
	m_previewNote(nullptr)
{
	startPreviewNote([&_preset_file, _load_by_plugin, dataFile](bool& didLoadPreset) -> bool {
		didLoadPreset = false;
		if( _load_by_plugin )
		{
			Instrument * i = s_previewTC->previewInstrumentTrack()->instrument();
			const QString ext = QFileInfo( _preset_file ).
								suffix().toLower();
			if( i == nullptr || !i->descriptor()->supportsFileType( ext ) )
			{
				const PluginFactory::PluginInfoAndKey& infoAndKey =
					getPluginFactory()->pluginSupportingExtension(ext);
				i = s_previewTC->previewInstrumentTrack()->
					loadInstrument(infoAndKey.info.name(), &infoAndKey.key);
			}
			if( i != nullptr )
			{
				Engine::audioEngine()->requestChangeInModel();
				i->loadFile( _preset_file );
				Engine::audioEngine()->doneChangeInModel();
				didLoadPreset = true;
			}
		}
		else
		{
			DataFile* df = dataFile;
			bool dataFileCreated = false;
			if( df == 0 )
			{
				df = new DataFile( _preset_file );
				dataFileCreated = true;
			}

			s_previewTC->previewInstrumentTrack()->loadTrackSpecificSettings(
						df->content().firstChild().toElement());
			didLoadPreset = true;

			if( dataFileCreated )
			{
				delete df;
			}
		}
		return true;
	});
}




PresetPreviewPlayHandle::PresetPreviewPlayHandle( const QString& instrumentName,
	const Plugin::Descriptor::SubPluginFeatures::Key& key,
	const QString& presetFile ) :
	PlayHandle( Type::PresetPreviewHandle ),
	m_previewNote( nullptr )
{
	startPreviewNote([&instrumentName, &key, &presetFile](bool& didLoadPreset) -> bool {
		didLoadPreset = false;
		InstrumentTrack* track = s_previewTC->previewInstrumentTrack();
		Instrument* current = track->instrument();
		bool reuseCurrent = false;
		if( !presetFile.isEmpty() && !isDummyInstrument( current )
			&& QLatin1String( current->descriptor()->name ) == instrumentName )
		{
			const auto& currentKey = current->key();
			reuseCurrent = ( key.attributes == currentKey.attributes )
				&& ( key.name.isEmpty() || key.name == currentKey.name );
			if( reuseCurrent )
			{
				if( const auto* bridge = current->pluginBridge(); bridge && !bridge->isValid() )
				{
					reuseCurrent = false;
				}
			}
		}

		Instrument* i = reuseCurrent
			? current
			: track->loadInstrument( instrumentName, &key );
		if( isDummyInstrument( i ) )
		{
			return false;
		}
		if( const auto* bridge = i->pluginBridge(); bridge && !bridge->isValid() )
		{
			return false;
		}
		if( !presetFile.isEmpty() )
		{
			Engine::audioEngine()->requestChangeInModel();
			i->loadFile( presetFile );
			Engine::audioEngine()->doneChangeInModel();
			didLoadPreset = true;
		}
		else if( !reuseCurrent )
		{
			didLoadPreset = true;
		}
		return true;
	});
}




void PresetPreviewPlayHandle::startPreviewNote( const std::function<bool(bool&)>& loadInstrumentFn )
{
	setUsesBuffer( false );

	if( s_previewTC == nullptr || s_previewTC->previewInstrumentTrack() == nullptr )
	{
		m_finished.store( true, std::memory_order_release );
		return;
	}

	s_previewTC->lockData();

	Engine::audioEngine()->requestChangeInModel();
	const uint64_t myGeneration = s_previewTC->nextGeneration();
	s_previewTC->setPreviewNote( nullptr );
	if( auto* prevInst = s_previewTC->activeDirectInstrument() )
	{
		prevInst->handleMidiEvent( MidiEvent( MidiNoteOff, 0, DefaultKey, 0 ), TimePos(), 0 );
	}
	s_previewTC->setActiveDirectInstrument( nullptr );
	s_previewTC->previewInstrumentTrack()->silenceAllNotes();
	Engine::audioEngine()->doneChangeInModel();

	const bool j = Engine::projectJournal()->isJournalling();
	Engine::projectJournal()->setJournalling( false );

	bool didLoadPreset = false;
	const bool ready = loadInstrumentFn( didLoadPreset );
	InstrumentTrack* track = s_previewTC->previewInstrumentTrack();
	Instrument* inst = track->instrument();

	if( ready && !isDummyInstrument( inst ) )
	{
		// make sure, our preset-preview-track does not appear in any MIDI-
		// devices list, so just disable receiving/sending MIDI-events at all
		track->midiPort()->setMode( MidiPort::Mode::Disabled );

		const double sampleRate = std::max(
			static_cast<double>( Engine::audioEngine()->outputSampleRate() ), 1.0 );
		const f_cnt_t fpp = std::max<f_cnt_t>( 1, Engine::audioEngine()->framesPerPeriod() );
		const f_cnt_t holdFrames = std::max<f_cnt_t>(
			1, static_cast<f_cnt_t>( sampleRate * kPreviewHoldSeconds ) );

		Engine::audioEngine()->requestChangeInModel();
		if( s_previewTC->activeGeneration() != myGeneration )
		{
			m_finished.store( true, std::memory_order_release );
			Engine::audioEngine()->doneChangeInModel();
			s_previewTC->unlockData();
			Engine::projectJournal()->setJournalling( j );
			return;
		}

		m_generation = myGeneration;
		if( inst->pluginBridge() != nullptr )
		{
			const double warmupSeconds = didLoadPreset
				? kDirectWarmupAfterLoadSeconds
				: kDirectWarmupSeconds;
			const f_cnt_t warmupFrames = std::max<f_cnt_t>(
				fpp * 3,
				static_cast<f_cnt_t>( sampleRate * warmupSeconds ) );
			const f_cnt_t tailFrames = std::max<f_cnt_t>(
				1, static_cast<f_cnt_t>( sampleRate * kSingleStreamTailSeconds ) );

			m_previewNote = nullptr;
			m_warmupFrames.store( warmupFrames, std::memory_order_relaxed );
			m_elapsedFrames.store( 0, std::memory_order_relaxed );
			m_holdFrames.store( holdFrames, std::memory_order_relaxed );
			m_tailFrames.store( tailFrames, std::memory_order_relaxed );
			m_noteOnSent.store( false, std::memory_order_relaxed );
			m_noteOffSent.store( false, std::memory_order_relaxed );
			m_finished.store( false, std::memory_order_relaxed );
			m_directMidi.store( true, std::memory_order_release );

			s_previewTC->setActiveDirectInstrument( inst );
			setAudioBusHandle( track->audioBusHandle() );
		}
		else
		{
			m_directMidi.store( false, std::memory_order_release );
			// Keep the NotePlayHandle open until play() sends noteOff() at holdFrames
			// so the audio engine cannot reap it out from under PresetPreviewPlayHandle.
			m_previewNote = NotePlayHandleManager::acquire(
					track, 0,
					std::numeric_limits<f_cnt_t>::max() / 2,
					Note( 0, 0, DefaultKey, 100 ) );

			f_cnt_t tailFrames = static_cast<f_cnt_t>( sampleRate * kSingleStreamTailSeconds );
			if( !inst->isSingleStreamed() )
			{
				tailFrames = std::clamp(
					m_previewNote->actualReleaseFramesToDo(),
					static_cast<f_cnt_t>( sampleRate * kMinNativeTailSeconds ),
					static_cast<f_cnt_t>( sampleRate * kMaxNativeTailSeconds ) );
			}

			m_warmupFrames.store( 0, std::memory_order_relaxed );
			m_elapsedFrames.store( 0, std::memory_order_relaxed );
			m_holdFrames.store( holdFrames, std::memory_order_relaxed );
			m_tailFrames.store( std::max<f_cnt_t>( 1, tailFrames ), std::memory_order_relaxed );
			m_noteOnSent.store( true, std::memory_order_relaxed );
			m_noteOffSent.store( false, std::memory_order_relaxed );
			m_finished.store( false, std::memory_order_relaxed );

			setAudioBusHandle( track->audioBusHandle() );

			if( Engine::audioEngine()->addPlayHandle( m_previewNote ) )
			{
				s_previewTC->setPreviewNote( m_previewNote );
			}
			else
			{
				// AudioEngine already released m_previewNote on failure.
				m_previewNote = nullptr;
				s_previewTC->setPreviewNote( nullptr );
				m_finished.store( true, std::memory_order_release );
			}
		}

		Engine::audioEngine()->doneChangeInModel();
	}
	else
	{
		m_finished.store( true, std::memory_order_release );
	}

	s_previewTC->unlockData();
	Engine::projectJournal()->setJournalling( j );
}




PresetPreviewPlayHandle::~PresetPreviewPlayHandle()
{
	if( s_previewTC == nullptr )
	{
		return;
	}

	if( m_directMidi.load( std::memory_order_acquire ) )
	{
		Engine::audioEngine()->requestChangeInModel();
		if( s_previewTC->activeGeneration() == m_generation )
		{
			if( m_noteOnSent.load( std::memory_order_acquire )
				&& !m_noteOffSent.exchange( true, std::memory_order_acq_rel ) )
			{
				if( auto* inst = s_previewTC->activeDirectInstrument() )
				{
					inst->handleMidiEvent( MidiEvent( MidiNoteOff, 0, DefaultKey, 0 ), TimePos(), 0 );
				}
			}
			s_previewTC->setActiveDirectInstrument( nullptr );
		}
		Engine::audioEngine()->doneChangeInModel();
		return;
	}

	if( m_previewNote == nullptr )
	{
		return;
	}
	Engine::audioEngine()->requestChangeInModel();
	if( s_previewTC->activeGeneration() == m_generation )
	{
		InstrumentTrack* track = s_previewTC->previewInstrumentTrack();
		if( !m_noteOffSent.exchange( true, std::memory_order_acq_rel ) )
		{
			// Stopped before the automatic hold duration elapsed; remove the preview
			// note immediately so ~NotePlayHandle() sends MIDI noteOff and cuts tails.
			if( s_previewTC->testAndSetPreviewNote( m_previewNote, nullptr ) && track != nullptr )
			{
				Engine::audioEngine()->removePlayHandlesOfTypes(
					track, PlayHandle::Type::NotePlayHandle );
			}
		}
		else if( !m_finished.load( std::memory_order_acquire )
			&& s_previewTC->previewNote() == nullptr
			&& track != nullptr )
		{
			// Stopped manually during the release tail; cut off ringing preview notes.
			Engine::audioEngine()->removePlayHandlesOfTypes(
				track, PlayHandle::Type::NotePlayHandle );
		}
	}
	Engine::audioEngine()->doneChangeInModel();
}




void PresetPreviewPlayHandle::play( SampleFrame* _working_buffer )
{
	Q_UNUSED( _working_buffer );

	if( m_finished.load( std::memory_order_acquire ) )
	{
		return;
	}

	if( m_directMidi.load( std::memory_order_acquire ) )
	{
		if( s_previewTC == nullptr || s_previewTC->activeGeneration() != m_generation )
		{
			m_finished.store( true, std::memory_order_release );
			return;
		}

		Instrument* inst = s_previewTC->activeDirectInstrument();
		if( inst == nullptr )
		{
			m_finished.store( true, std::memory_order_release );
			return;
		}

		const f_cnt_t fpp = Engine::audioEngine()->framesPerPeriod();
		const f_cnt_t elapsed = m_elapsedFrames.fetch_add( fpp, std::memory_order_relaxed ) + fpp;
		const f_cnt_t warmupFrames = m_warmupFrames.load( std::memory_order_relaxed );
		const f_cnt_t holdFrames = m_holdFrames.load( std::memory_order_relaxed );
		const f_cnt_t tailFrames = m_tailFrames.load( std::memory_order_relaxed );

		if( elapsed >= warmupFrames && !m_noteOnSent.exchange( true, std::memory_order_acq_rel ) )
		{
			inst->handleMidiEvent( MidiEvent( MidiNoteOn, 0, DefaultKey, 100 ), TimePos(), 0 );
		}

		if( elapsed >= warmupFrames + holdFrames && !m_noteOffSent.exchange( true, std::memory_order_acq_rel ) )
		{
			inst->handleMidiEvent( MidiEvent( MidiNoteOff, 0, DefaultKey, 0 ), TimePos(), 0 );
		}

		if( elapsed >= warmupFrames + holdFrames + tailFrames )
		{
			m_finished.store( true, std::memory_order_release );
		}
		return;
	}

	if( m_previewNote == nullptr )
	{
		return;
	}

	const f_cnt_t fpp = Engine::audioEngine()->framesPerPeriod();
	const f_cnt_t elapsed = m_elapsedFrames.fetch_add( fpp, std::memory_order_relaxed ) + fpp;
	const f_cnt_t holdFrames = m_holdFrames.load( std::memory_order_relaxed );

	if( elapsed >= holdFrames && !m_noteOffSent.exchange( true, std::memory_order_acq_rel ) )
	{
		if( s_previewTC != nullptr
			&& s_previewTC->activeGeneration() == m_generation
			&& s_previewTC->testAndSetPreviewNote( m_previewNote, nullptr ) )
		{
			m_previewNote->lock();
			m_previewNote->noteOff();
			m_previewNote->unlock();
		}
	}

	if( elapsed >= holdFrames + m_tailFrames.load( std::memory_order_relaxed ) )
	{
		m_finished.store( true, std::memory_order_release );
	}
}




bool PresetPreviewPlayHandle::isFinished() const
{
	if( m_finished.load( std::memory_order_acquire ) )
	{
		return true;
	}
	if( m_directMidi.load( std::memory_order_acquire ) )
	{
		return s_previewTC == nullptr
			|| s_previewTC->activeGeneration() != m_generation;
	}
	if( m_previewNote == nullptr )
	{
		return true;
	}
	if( !m_noteOffSent.load( std::memory_order_acquire ) )
	{
		return s_previewTC == nullptr
			|| s_previewTC->activeGeneration() != m_generation
			|| s_previewTC->previewNote() != m_previewNote
			|| m_previewNote->isMuted();
	}
	return false;
}




bool PresetPreviewPlayHandle::isFromTrack( const Track * _track ) const
{
	return s_previewTC && s_previewTC->previewInstrumentTrack() == _track;
}




void PresetPreviewPlayHandle::init()
{
	if( !s_previewTC )
	{
		s_previewTC = new PreviewTrackContainer;
	}
}




void PresetPreviewPlayHandle::cleanup()
{
	delete s_previewTC;
	s_previewTC = nullptr;
}




ConstNotePlayHandleList PresetPreviewPlayHandle::nphsOfInstrumentTrack(
						const InstrumentTrack * _it )
{
	ConstNotePlayHandleList cnphv;
	if( s_previewTC != nullptr && s_previewTC->previewNote() != nullptr &&
		s_previewTC->previewNote()->instrumentTrack() == _it )
	{
		cnphv.push_back( s_previewTC->previewNote() );
	}
	return cnphv;
}




bool PresetPreviewPlayHandle::isPreviewing()
{
	if (s_previewTC) {
		return s_previewTC->isPreviewing();
	}
	return false;
}




void PresetPreviewPlayHandle::setPreviewVolume( float volume01 )
{
	const float clamped = std::clamp( volume01, 0.0f, 1.0f );
	if( s_previewTC && s_previewTC->previewInstrumentTrack() )
	{
		s_previewTC->previewInstrumentTrack()->volumeModel()->setValue( clamped * 100.0f );
	}
}


} // namespace mxm
