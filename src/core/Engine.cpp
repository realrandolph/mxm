/*
 * Engine.cpp - implementation of MXM's engine-system
 *
 * Copyright (c) 2006-2014 Tobias Doerffel <tobydox/at/users.sourceforge.net>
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


#include <optional>
#include "Engine.h"
#include "AudioEngine.h"
#include "ConfigManager.h"
#include "Mixer.h"
#include "Ladspa2MXM.h"
#include "Lv2Manager.h"
#include "PatternStore.h"
#include "Plugin.h"
#include "PluginCatalog.h"
#include "PresetPreviewPlayHandle.h"
#include "ProjectJournal.h"
#include "Song.h"
#include "BandLimitedWave.h"
#include "Oscillator.h"

namespace mxm
{

float Engine::s_framesPerTick;
AudioEngine* Engine::s_audioEngine = nullptr;
Mixer * Engine::s_mixer = nullptr;
PatternStore * Engine::s_patternStore = nullptr;
Song * Engine::s_song = nullptr;
ProjectJournal * Engine::s_projectJournal = nullptr;
#ifdef MXM_HAVE_LV2
Lv2Manager * Engine::s_lv2Manager = nullptr;
#endif
Ladspa2MXM * Engine::s_ladspaManager = nullptr;
void* Engine::s_dndPluginKey = nullptr;
namespace
{
std::optional<Plugin::Descriptor::SubPluginFeatures::Key> s_dndPluginKeyStorage;
}




void Engine::init( bool renderOnly )
{
	Engine *engine = inst();

	emit engine->initProgress(tr("Generating wavetables"));
	// generate (load from file) bandlimited wavetables
	BandLimitedWave::generateWaves();
	//initialize oscillators
	Oscillator::waveTableInit();

	emit engine->initProgress(tr("Initializing data structures"));
	s_projectJournal = new ProjectJournal;
	s_audioEngine = new AudioEngine( renderOnly );
	s_song = new Song;
	s_mixer = new Mixer;
	s_patternStore = new PatternStore;

#ifdef MXM_HAVE_LV2
	s_lv2Manager = new Lv2Manager;
	if (renderOnly) { s_lv2Manager->initPlugins(); }
#endif
	s_ladspaManager = new Ladspa2MXM;

	s_projectJournal->setJournalling( true );

	emit engine->initProgress(tr("Opening audio and midi devices"));
	s_audioEngine->initDevices();

	PresetPreviewPlayHandle::init();

	emit engine->initProgress(tr("Launching audio engine threads"));
	s_audioEngine->startProcessing();
}


void Engine::startPluginCatalogInitialization()
{
#ifdef MXM_HAVE_LV2
	if (s_lv2Manager) { s_lv2Manager->startPluginIndexing(); }
#endif
}


bool Engine::processPluginCatalogInitialization()
{
#ifdef MXM_HAVE_LV2
	return !s_lv2Manager || s_lv2Manager->indexPluginBatch(8);
#else
	return true;
#endif
}


bool Engine::isPluginCatalogReady()
{
#ifdef MXM_HAVE_LV2
	return !s_lv2Manager || s_lv2Manager->isPluginIndexReady();
#else
	return true;
#endif
}


void Engine::destroy()
{
	// Stop plugin catalog background workers (e.g. VST2 probing) before any
	// Engine or ConfigManager state they depend on is torn down.
	PluginCatalog::instance().shutdown();

	s_projectJournal->stopAllJournalling();
	s_audioEngine->stopProcessing();

	PresetPreviewPlayHandle::cleanup();

	s_song->clearProject();

	deleteHelper( &s_patternStore );

	deleteHelper( &s_mixer );
	deleteHelper( &s_audioEngine );

#ifdef MXM_HAVE_LV2
	deleteHelper( &s_lv2Manager );
#endif
	deleteHelper( &s_ladspaManager );

	//delete ConfigManager::inst();
	deleteHelper( &s_projectJournal );

	deleteHelper( &s_song );

	delete ConfigManager::inst();

	// The oscillator FFT plans remain throughout the application lifecycle
	// due to being expensive to create, and being used whenever a userwave form is changed
	Oscillator::destroyFFTPlans();
}




float Engine::framesPerTick(sample_rate_t sampleRate)
{
	return sampleRate * 60.0f * 4 /
			DefaultTicksPerBar / s_song->getTempo();
}




void Engine::updateFramesPerTick()
{
	s_framesPerTick = s_audioEngine->outputSampleRate() * 60.0f * 4 / DefaultTicksPerBar / s_song->getTempo();
}




void Engine::setDndPluginKey(void *newKey)
{
	auto* key = static_cast<Plugin::Descriptor::SubPluginFeatures::Key*>(newKey);
	Q_ASSERT(key);
	if (key)
	{
		s_dndPluginKeyStorage = *key;
		s_dndPluginKey = &(*s_dndPluginKeyStorage);
	}
	else
	{
		s_dndPluginKeyStorage.reset();
		s_dndPluginKey = nullptr;
	}
}




void *Engine::pickDndPluginKey()
{
	return s_dndPluginKey;
}




Engine * Engine::s_instanceOfMe = nullptr;

} // namespace mxm
