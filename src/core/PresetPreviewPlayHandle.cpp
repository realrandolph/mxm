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
#include "PluginFactory.h"
#include "ProjectJournal.h"
#include "TrackContainer.h"

#include <algorithm>
#include <atomic>
#include <limits>

namespace mxm
{

// invisible track-container which is needed as parent for preview-channels
class PreviewTrackContainer : public TrackContainer
{
public:
	PreviewTrackContainer() :
		m_previewInstrumentTrack( nullptr ),
		m_previewNote( nullptr ),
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
	QMutex m_dataMutex;

	friend class PresetPreviewPlayHandle;

} ;


PreviewTrackContainer * PresetPreviewPlayHandle::s_previewTC;



PresetPreviewPlayHandle::PresetPreviewPlayHandle( const QString & _preset_file, bool _load_by_plugin, DataFile *dataFile ) :
	PlayHandle( Type::PresetPreviewHandle ),
	m_previewNote(nullptr)
{
	startPreviewNote([&_preset_file, _load_by_plugin, dataFile]() -> bool {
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
				i->loadFile( _preset_file );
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
	startPreviewNote([&instrumentName, &key, &presetFile]() -> bool {
		Instrument* i = s_previewTC->previewInstrumentTrack()->loadInstrument( instrumentName, &key );
		if( i == nullptr )
		{
			return false;
		}
		if( !presetFile.isEmpty() )
		{
			i->loadFile( presetFile );
		}
		return true;
	});
}




void PresetPreviewPlayHandle::startPreviewNote( const std::function<bool()>& loadInstrumentFn )
{
	setUsesBuffer( false );

	s_previewTC->lockData();

	Engine::audioEngine()->requestChangeInModel();
	s_previewTC->setPreviewNote( nullptr );
	s_previewTC->previewInstrumentTrack()->silenceAllNotes();
	Engine::audioEngine()->doneChangeInModel();

	const bool j = Engine::projectJournal()->isJournalling();
	Engine::projectJournal()->setJournalling( false );

	const bool ready = loadInstrumentFn();

	if( ready )
	{
		// make sure, our preset-preview-track does not appear in any MIDI-
		// devices list, so just disable receiving/sending MIDI-events at all
		s_previewTC->previewInstrumentTrack()->
					midiPort()->setMode( MidiPort::Mode::Disabled );

		Engine::audioEngine()->requestChangeInModel();
		// create note-play-handle for it
		m_previewNote = NotePlayHandleManager::acquire(
				s_previewTC->previewInstrumentTrack(), 0,
				std::numeric_limits<f_cnt_t>::max() / 2,
					Note( 0, 0, DefaultKey, 100 ) );

		setAudioBusHandle(s_previewTC->previewInstrumentTrack()->audioBusHandle());

		s_previewTC->setPreviewNote( m_previewNote );

		Engine::audioEngine()->addPlayHandle( m_previewNote );

		Engine::audioEngine()->doneChangeInModel();
	}

	s_previewTC->unlockData();
	Engine::projectJournal()->setJournalling( j );
}




PresetPreviewPlayHandle::~PresetPreviewPlayHandle()
{
	if( m_previewNote == nullptr )
	{
		return;
	}
	Engine::audioEngine()->requestChangeInModel();
	// not muted by other preset-preview-handle?
	if (s_previewTC->testAndSetPreviewNote(m_previewNote, nullptr))
	{
		m_previewNote->noteOff();
	}
	Engine::audioEngine()->doneChangeInModel();
}




void PresetPreviewPlayHandle::play( SampleFrame* _working_buffer )
{
	// Do nothing; the preview instrument is played by m_previewNote, which
	// has been added to the audio engine
}




bool PresetPreviewPlayHandle::isFinished() const
{
	return m_previewNote == nullptr || m_previewNote->isMuted();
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
	if( s_previewTC->previewNote() != nullptr &&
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
