/*
 * Mixer.cpp - effect mixer for MXM
 *
 * Copyright (c) 2008-2011 Tobias Doerffel <tobydox/at/users.sourceforge.net>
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

#include "Mixer.h"

#include <QDebug>
#include <QDomElement>
#include <array>
#include <algorithm>
#include <optional>
#include <functional>
#include <unordered_set>

#include "AudioChannelBuffer.h"
#include "AudioBusHandle.h"
#include "AudioEngine.h"
#include "AudioEngineWorkerThread.h"
#include "ChannelLayoutModel.h"
#include "Song.h"

#include "InstrumentTrack.h"
#include "Instrument.h"
#include "MixHelpers.h"
#include "MxmPluginBridge.h"
#include "PatternStore.h"
#include "SampleTrack.h"
#include "TrackContainer.h" // For TrackContainer::TrackList typedef
#include "ValueBuffer.h"

namespace mxm
{

namespace
{

auto findRoute(MixerChannel* from, MixerChannel* to) -> MixerRoute*
{
	for (MixerRoute* route : from->m_sends)
	{
		if (route->receiver() == to) { return route; }
	}
	return nullptr;
}

auto findRoute(const MixerChannel* from, const MixerChannel* to) -> const MixerRoute*
{
	for (const MixerRoute* route : from->m_sends)
	{
		if (route->receiver() == to) { return route; }
	}
	return nullptr;
}

void addExplicitMapping(const AudioChannelMapping& mapping,
	PlanarBufferView<const float> source, PlanarBufferView<float> destination,
	float gain)
{
	const auto frames = std::min(source.frames(), destination.frames());
	for (const auto& connection : mapping.connections())
	{
		const auto* in = source.bufferPtr(connection.source);
		auto* out = destination.bufferPtr(connection.destination);
		const auto connectionGain = connection.gain * gain;
		for (f_cnt_t frame = 0; frame < frames; ++frame)
		{
			out[frame] += in[frame] * connectionGain;
		}
	}
}

} // namespace


MixerRoute::MixerRoute( MixerChannel * from, MixerChannel * to, float amount,
	AudioChannelMapping mapping ) :
	m_from( from ),
	m_to( to ),
	m_amount(amount, 0, 1, 0.001f, nullptr,
			tr("Amount to send from channel %1 to channel %2").arg(m_from->index()).arg(m_to->index())),
	m_channelMapping(std::move(mapping))
{
	prepareChannelMapping();
}


auto MixerRoute::setChannelMapping(const AudioChannelMapping& mapping) -> bool
{
	const auto error = mapping.validationError(
		m_from->channelLayout().channels(), m_to->channelLayout().channels());
	if (!error.isEmpty()) { return false; }

	const auto guard = Engine::audioEngine()->requestChangesGuard();
	m_channelMapping = mapping;
	prepareChannelMapping();
	return true;
}


void MixerRoute::restoreChannelMapping(const AudioChannelMapping& mapping)
{
	const auto guard = Engine::audioEngine()->requestChangesGuard();
	m_channelMapping = mapping;
	prepareChannelMapping();
}


void MixerRoute::prepareChannelMapping()
{
	const auto error = m_channelMapping.validationError(
		m_from->channelLayout().channels(), m_to->channelLayout().channels());
	if (error == m_channelMappingError) { return; }
	m_channelMappingError = error;
	emit channelMappingChanged();
}


void MixerRoute::updateName()
{
	m_amount.setDisplayName(
			tr("Amount to send from channel %1 to channel %2").arg(m_from->index()).arg(m_to->index()));
}


MixerChannel::MixerChannel( int idx, Model * _parent ) :
	m_fxChain( nullptr ),
	m_stillRunning( false ),
	m_peakLeft( 0.0f ),
	m_peakRight( 0.0f ),
	m_buffer(nullptr),
	m_channelLayout(AudioChannelLayout::stereo()),
	m_channelLayoutModel(_parent),
	m_layoutChoices(),
	m_peaks(m_channelLayout.channels(), 0.f),
	m_muteModel( false, _parent ),
	m_soloModel( false, _parent ),
	m_volumeModel(1.f, 0.f, 2.f, 0.001f, _parent),
	m_name(),
	m_lock(),
	m_queued( false ),
	m_dependenciesMet(0),
	m_channelIndex(idx)
{
	populateChannelLayoutModel(m_channelLayoutModel, m_layoutChoices, m_channelLayout);

	QObject::connect(&m_channelLayoutModel, &ComboBoxModel::dataChanged, &m_channelLayoutModel, [this] {
		const auto index = m_channelLayoutModel.value();
		if (index >= 0 && static_cast<std::size_t>(index) < m_layoutChoices.size())
		{
			setChannelLayout(m_layoutChoices[index]);
		}
	});

	m_buffer = createChannelBuffer(Engine::audioEngine()->framesPerPeriod(), m_channelLayout);
	if (isMaster())
	{
		Engine::audioEngine()->setMasterLayout(m_channelLayout);
	}
}




void MixerChannel::setChannelLayout(const AudioChannelLayout& layout)
{
	if (layout.channels() == 0 || layout == m_channelLayout) { return; }

	const auto guard = Engine::audioEngine()->requestChangesGuard();
	m_channelLayout = layout;
	m_buffer = createChannelBuffer(Engine::audioEngine()->framesPerPeriod(), m_channelLayout);
	m_peaks.assign(m_channelLayout.channels(), 0.f);

	auto found = std::find(m_layoutChoices.begin(), m_layoutChoices.end(), layout);
	auto choice = static_cast<int>(found - m_layoutChoices.begin());
	if (found == m_layoutChoices.end())
	{
		// Persisted custom/discrete layouts stay selectable instead of being
		// silently replaced by the nearest preset.
		m_layoutChoices.push_back(layout);
		m_channelLayoutModel.addItem(layout.displayName());
	}
	m_channelLayoutModel.setValue(choice);

	if (isMaster()) { Engine::audioEngine()->setMasterLayout(layout); }
	if (auto* mixer = Engine::mixer())
	{
		mixer->prepareRouteMappings();
		mixer->refreshPluginBusRoutes();
	}
}




MixerChannel::~MixerChannel()
{
}


inline void MixerChannel::processed()
{
	if (auto* mixer = Engine::mixer()) { mixer->processedChannel(*this); }
}

void MixerChannel::incrementDeps()
{
	const auto i = m_dependenciesMet++ + 1;
	if( i >= m_receives.size() + m_graphDependencyCount && ! m_queued )
	{
		m_queued = true;
		AudioEngineWorkerThread::addJob( this );
	}
}

void MixerChannel::unmuteForSolo()
{
	m_muteModel.setValue(false);

	// if channel is not master, unmute also every channel it sends to/receives from
	if (!isMaster())
	{
		for (const MixerRoute* sendsRoute : m_sends)
		{
			sendsRoute->receiver()->unmuteSenderForSolo();
		}

		for (const MixerRoute* receiverRoute : m_receives)
		{
			receiverRoute->sender()->unmuteReceiverForSolo();
		}
	}
}

void MixerChannel::unmuteSenderForSolo()
{
	m_muteModel.setValue(false);

	// if channel is not master, unmute every channel it sends to
	if (!isMaster())
	{
		for (const MixerRoute* sendsRoute : m_sends)
		{
			sendsRoute->receiver()->unmuteSenderForSolo();
		}
	}
}


void MixerChannel::unmuteReceiverForSolo()
{
	m_muteModel.setValue(false);

	// if channel is not master, unmute every channel it receives from, and of those, unmute the channels they send to
	if (!isMaster())
	{
		for (const MixerRoute* receiverRoute : m_receives)
		{
			receiverRoute->sender()->unmuteReceiverForSolo();
		}

		for (const MixerRoute* sendsRoute : m_sends)
		{
			sendsRoute->receiver()->unmuteSenderForSolo();
		}
	}
}



void MixerChannel::doProcessing()
{
	const f_cnt_t fpp = Engine::audioEngine()->framesPerPeriod();

	if( m_muted == false )
	{
		auto destination = logicalBuffers(*m_buffer, m_channelLayout);

		for( MixerRoute * senderRoute : m_receives )
		{
			MixerChannel * sender = senderRoute->sender();
			FloatModel * sendModel = senderRoute->amount();
			if( ! sendModel ) qFatal( "Error: no send model found from %d to %d", senderRoute->senderIndex(), m_channelIndex );

			if ((sender->m_buffer->hasAnySignal() || sender->m_stillRunning)
				&& (!senderRoute->channelMapping().isExplicit()
					|| senderRoute->channelMappingValid()))
			{
				// An explicit mapping that no longer fits its endpoints is kept on
				// the route and reported through channelMappingError(). It is not
				// replaced by layout conversion here: silently changing what the
				// user asked for would hide the problem.
				auto source = logicalBuffers(*sender->m_buffer, sender->m_channelLayout);
				const auto& mapping = senderRoute->channelMapping();
				const bool explicitMapping = mapping.isExplicit();

				// figure out if we're getting sample-exact input
				ValueBuffer * sendBuf = sendModel->valueBuffer();
				ValueBuffer * volBuf = sender->m_volumeModel.valueBuffer();

				// use sample-exact mixing if sample-exact values are available
				if( ! volBuf && ! sendBuf ) // neither volume nor send has sample-exact data...
				{
					const float v = sender->m_volumeModel.value() * sendModel->value();
					if (explicitMapping)
					{
						addExplicitMapping(mapping, source, destination, v);
					}
					else
					{
						addPlanarConverted(
							source, sender->m_channelLayout, destination, m_channelLayout, v);
					}
				}
				else
				{
					// Per-frame automation does not need an allocation: gather one
					// frame into fixed channel arrays and convert it by role.
					// A model with a sample-exact buffer supplies that frame's value;
					// multiplying by its static value as well would apply the gain
					// twice and make ramps start from the wrong level.
					std::array<float, MaxChannelsPerAudioBuffer> sourceFrame{};
					std::array<float, MaxChannelsPerAudioBuffer> destinationFrame{};

					for( f_cnt_t frame = 0; frame < fpp; ++frame )
					{
						const auto volume = volBuf ? volBuf->values()[frame]
							: sender->m_volumeModel.value();
						const auto send = sendBuf ? sendBuf->values()[frame]
							: sendModel->value();
						const auto gain = volume * send;

						for( ch_cnt_t ch = 0; ch < source.channels(); ++ch )
						{
							sourceFrame[ch] = source.bufferPtr(ch)[frame];
						}
						std::fill_n(destinationFrame.begin(), m_channelLayout.channels(), 0.f);
						if (explicitMapping)
						{
							for (const auto& connection : mapping.connections())
							{
								destinationFrame[connection.destination] += sourceFrame[connection.source]
									* (connection.gain * gain);
							}
						}
						else
						{
							addFrameConverted(
								sourceFrame.data(), sender->m_channelLayout,
								destinationFrame.data(), m_channelLayout, gain);
						}

						for( ch_cnt_t ch = 0; ch < m_channelLayout.channels(); ++ch )
						{
							destination.bufferPtr(ch)[frame] += destinationFrame[ch];
						}
					}
				}

				m_buffer->updateAllSilenceFlags();
			}
		}

		// Keep the interleaved scratch in sync with the stereo pair used by
		// effects. Off-front channels pass through the chain untouched.
		if (m_channelLayout.channels() == 1)
		{
			std::copy_n(destination.bufferPtr(0), fpp, m_buffer->buffer(1).data());
		}
		toInterleaved(m_buffer->groupBuffers(0), m_buffer->interleavedBuffer());

		m_stillRunning = m_fxChain.processAudioBuffer(*m_buffer, m_channelLayout);

		if (m_channelLayout.channels() == 1)
		{
			auto* mono = m_buffer->buffer(0).data();
			const auto* side = m_buffer->buffer(1).data();
			for (f_cnt_t frame = 0; frame < fpp; ++frame)
			{
				mono[frame] = 0.5f * (mono[frame] + side[frame]);
			}
			m_buffer->silenceChannels(0b10, 2);
		}

		m_buffer->updateAllSilenceFlags();

		if (auto* mixer = Engine::mixer()) { mixer->processPluginBusOutputs(*this); }

		const float v = m_volumeModel.value();
		m_peaks.resize(m_channelLayout.channels());
		for (ch_cnt_t ch = 0; ch < m_channelLayout.channels(); ++ch)
		{
			// This is the peak for the last processed period. The Fader owns
			// peak hold/falloff; retaining a max here made old peaks persist after
			// the GUI consumed them (notably after count-in cues).
			m_peaks[ch] = m_buffer->absPeakValue(ch) * v;
		}
		m_peakLeft = m_peaks.size() > 0 ? m_peaks[0] : 0.f;
		m_peakRight = m_peaks.size() > 1 ? m_peaks[1] : m_peakLeft;
	}
	else
	{
		// Sidechains read this channel's processed buffer after it completes.
		// A muted channel must not expose its unprocessed input to them.
		m_buffer->silenceAllChannels();
		m_peakLeft = m_peakRight = 0.0f;
		std::fill(m_peaks.begin(), m_peaks.end(), 0.f);
	}

	// increment dependency counter of all receivers
	processed();
}



Mixer::Mixer() :
	Model( nullptr ),
	JournallingObject(),
	m_mixerChannels(),
	m_lastSoloed(-1)
{
	// create master channel
	createChannel();
}



Mixer::~Mixer()
{
	while (!m_mixerRoutes.empty())
	{
		deleteChannelSend(m_mixerRoutes.front());
	}
	while( m_mixerChannels.size() )
	{
		MixerChannel * f = m_mixerChannels[m_mixerChannels.size() - 1];
		m_mixerChannels.pop_back();
		delete f;
	}
}



int Mixer::createChannel()
{
	const int index = m_mixerChannels.size();
	// create new channel
	m_mixerChannels.push_back( new MixerChannel( index, this ) );

	// reset channel state
	clearChannel( index );

	// if there is a soloed channel, mute the new track
	if (m_lastSoloed != -1 && m_mixerChannels[m_lastSoloed]->m_soloModel.value())
	{
		m_mixerChannels[index]->m_muteBeforeSolo = m_mixerChannels[index]->m_muteModel.value();
		m_mixerChannels[index]->m_muteModel.setValue(true);
	}

	refreshPluginBusRoutes();
	return index;
}

void Mixer::activateSolo()
{
	for (auto i = std::size_t{1}; i < m_mixerChannels.size(); ++i)
	{
		m_mixerChannels[i]->m_muteBeforeSolo = m_mixerChannels[i]->m_muteModel.value();
		m_mixerChannels[i]->m_muteModel.setValue( true );
	}
}

void Mixer::deactivateSolo()
{
	for (auto i = std::size_t{1}; i < m_mixerChannels.size(); ++i)
	{
		m_mixerChannels[i]->m_muteModel.setValue( m_mixerChannels[i]->m_muteBeforeSolo );
	}
}

void Mixer::toggledSolo()
{
	int soloedChan = -1;
	bool resetSolo = m_lastSoloed != -1;
	//untoggle if lastsoloed is entered
	if (resetSolo)
	{
		m_mixerChannels[m_lastSoloed]->m_soloModel.setValue( false );
	}
	//determine the soloed channel
	for (auto i = std::size_t{0}; i < m_mixerChannels.size(); ++i)
	{
		if (m_mixerChannels[i]->m_soloModel.value() == true)
			soloedChan = i;
	}
	// if no channel is soloed, unmute everything, else mute everything
	if (soloedChan != -1)
	{
		if (resetSolo)
		{
			deactivateSolo();
			activateSolo();
		} else {
			activateSolo();
		}
		// unmute the soloed chan and every channel it sends to/receives from
		m_mixerChannels[soloedChan]->unmuteForSolo();
	} else {
		deactivateSolo();
	}
	m_lastSoloed = soloedChan;
}



void Mixer::deleteChannel( int index )
{
	// channel deletion is performed between mixer rounds
	Engine::audioEngine()->requestChangeInModel();

	// go through every instrument and adjust for the channel index change
	TrackContainer::TrackList tracks;

	auto& songTracks = Engine::getSong()->tracks();
	auto& patternStoreTracks = Engine::patternStore()->tracks();
	tracks.insert(tracks.end(), songTracks.begin(), songTracks.end());
	tracks.insert(tracks.end(), patternStoreTracks.begin(), patternStoreTracks.end());

	for( Track* t : tracks )
	{
		if( t->type() == Track::Type::Instrument )
		{
			auto inst = dynamic_cast<InstrumentTrack*>(t);
			int val = inst->mixerChannelModel()->value(0);
			if( val == index )
			{
				// we are deleting this track's channel send
				// send to master
				inst->mixerChannelModel()->setValue(0);
			}
			else if( val > index )
			{
				// subtract 1 to make up for the missing channel
				inst->mixerChannelModel()->setValue(val-1);
			}
		}
		else if( t->type() == Track::Type::Sample )
		{
			auto strk = dynamic_cast<SampleTrack*>(t);
			int val = strk->mixerChannelModel()->value(0);
			if( val == index )
			{
				// we are deleting this track's channel send
				// send to master
				strk->mixerChannelModel()->setValue(0);
			}
			else if( val > index )
			{
				// subtract 1 to make up for the missing channel
				strk->mixerChannelModel()->setValue(val-1);
			}
		}
	}

	MixerChannel * ch = m_mixerChannels[index];

	// delete all of this channel's sends and receives
	while (!ch->m_sends.empty())
	{
		deleteChannelSend(ch->m_sends.front());
	}
	while (!ch->m_receives.empty())
	{
		deleteChannelSend(ch->m_receives.front());
	}

	// clear plugin routes hosted by this channel before its effects die
	ch->m_fxChain.clear();

	// if m_lastSoloed was our index, reset it
	if (m_lastSoloed == index) { m_lastSoloed = -1; }
	// if m_lastSoloed is > delete index, it will move left
	else if (m_lastSoloed > index) { --m_lastSoloed; }

	remapPluginBusChannels([index](mix_ch_t channel) -> mix_ch_t
	{
		if (channel == static_cast<mix_ch_t>(index)) { return static_cast<mix_ch_t>(-1); }
		return channel > static_cast<mix_ch_t>(index)
			? static_cast<mix_ch_t>(channel - 1) : channel;
	});

	// actually delete the channel
	m_mixerChannels.erase(m_mixerChannels.begin() + index);
	delete ch;

	for (auto i = static_cast<std::size_t>(index); i < m_mixerChannels.size(); ++i)
	{
		validateChannelName( i, i + 1 );

		// set correct channel index
		m_mixerChannels[i]->setIndex(i);
	}
	refreshPluginBusRoutes();
	updateRouteNames();

	Engine::audioEngine()->doneChangeInModel();
}



void Mixer::moveChannelLeft( int index )
{
	// can't move master or first channel
	if (index <= 1 || static_cast<std::size_t>(index) >= m_mixerChannels.size())
	{
		return;
	}
	// channels to swap
	int a = index - 1, b = index;

	// check if m_lastSoloed is one of our swaps
	if (m_lastSoloed == a) { m_lastSoloed = b; }
	else if (m_lastSoloed == b) { m_lastSoloed = a; }

	// go through every instrument and adjust for the channel index change
	const TrackContainer::TrackList& songTrackList = Engine::getSong()->tracks();
	const TrackContainer::TrackList& patternTrackList = Engine::patternStore()->tracks();

	for (const auto& trackList : {songTrackList, patternTrackList})
	{
		for (const auto& track : trackList)
		{
			if (track->type() == Track::Type::Instrument)
			{
				auto inst = (InstrumentTrack*)track;
				int val = inst->mixerChannelModel()->value(0);
				if( val == a )
				{
					inst->mixerChannelModel()->setValue(b);
				}
				else if( val == b )
				{
					inst->mixerChannelModel()->setValue(a);
				}
			}
			else if (track->type() == Track::Type::Sample)
			{
				auto strk = (SampleTrack*)track;
				int val = strk->mixerChannelModel()->value(0);
				if( val == a )
				{
					strk->mixerChannelModel()->setValue(b);
				}
				else if( val == b )
				{
					strk->mixerChannelModel()->setValue(a);
				}
			}
		}
	}

	// Swap positions in array
	qSwap(m_mixerChannels[index], m_mixerChannels[index - 1]);

	// Update m_channelIndex of both channels
	m_mixerChannels[index]->setIndex(index);
	m_mixerChannels[index - 1]->setIndex(index - 1);
	remapPluginBusChannels([a, b](mix_ch_t channel) -> mix_ch_t
	{
		if (channel == static_cast<mix_ch_t>(a)) { return static_cast<mix_ch_t>(b); }
		if (channel == static_cast<mix_ch_t>(b)) { return static_cast<mix_ch_t>(a); }
		return channel;
	});
	refreshPluginBusRoutes();
	updateRouteNames();
}


void Mixer::updateRouteNames()
{
	for (MixerRoute* route : m_mixerRoutes)
	{
		route->updateName();
	}
}



void Mixer::moveChannelRight( int index )
{
	moveChannelLeft( index + 1 );
}



MixerRoute * Mixer::createChannelSend( mix_ch_t fromChannel, mix_ch_t toChannel,
								float amount )
{
	if (auto* route = channelSendRoute(fromChannel, toChannel))
	{
		route->amount()->setValue(amount);
		return route;
	}
	if (fromChannel >= m_mixerChannels.size() || toChannel >= m_mixerChannels.size())
	{
		return nullptr;
	}
	return createRoute(m_mixerChannels[fromChannel], m_mixerChannels[toChannel], amount, {});
}


MixerRoute * Mixer::createChannelSend( mix_ch_t fromChannel, mix_ch_t toChannel,
	float amount, const AudioChannelMapping& mapping )
{
	if (auto* route = channelSendRoute(fromChannel, toChannel))
	{
		if (!route->setChannelMapping(mapping)) { return nullptr; }
		route->amount()->setValue(amount);
		return route;
	}
	if (fromChannel >= m_mixerChannels.size() || toChannel >= m_mixerChannels.size())
	{
		return nullptr;
	}
	return createRoute(m_mixerChannels[fromChannel], m_mixerChannels[toChannel], amount, mapping);
}


MixerRoute * Mixer::channelSendRoute(mix_ch_t fromChannel, mix_ch_t toChannel)
{
	if (fromChannel >= m_mixerChannels.size() || toChannel >= m_mixerChannels.size())
	{
		return nullptr;
	}
	return findRoute(m_mixerChannels[fromChannel], m_mixerChannels[toChannel]);
}


const MixerRoute * Mixer::channelSendRoute(mix_ch_t fromChannel, mix_ch_t toChannel) const
{
	if (fromChannel >= m_mixerChannels.size() || toChannel >= m_mixerChannels.size())
	{
		return nullptr;
	}
	return findRoute(m_mixerChannels[fromChannel], m_mixerChannels[toChannel]);
}


MixerRoute * Mixer::createRoute( MixerChannel * from, MixerChannel * to, float amount,
	const AudioChannelMapping& mapping )
{
	const auto guard = Engine::audioEngine()->requestChangesGuard();
	if (!from || !to)
	{
		return nullptr;
	}
	const auto fromIndex = static_cast<mix_ch_t>(from->index());
	const auto toIndex = static_cast<mix_ch_t>(to->index());
	if (!channelSendError(fromIndex, toIndex, mapping).isEmpty())
	{
		return nullptr;
	}

	auto route = new MixerRoute(from, to, amount, mapping);
	from->m_sends.push_back(route);
	to->m_receives.push_back(route);
	m_mixerRoutes.push_back(route);
	refreshPluginBusRoutes();
	return route;
}


bool Mixer::setChannelSendMapping(mix_ch_t fromChannel, mix_ch_t toChannel,
	const AudioChannelMapping& mapping)
{
	auto* route = channelSendRoute(fromChannel, toChannel);
	return route && route->setChannelMapping(mapping);
}


void Mixer::prepareRouteMappings()
{
	for (MixerRoute* route : m_mixerRoutes)
	{
		route->prepareChannelMapping();
	}
}


auto Mixer::channelSendError(mix_ch_t fromChannel, mix_ch_t toChannel,
	const AudioChannelMapping& mapping) const -> QString
{
	if (fromChannel >= m_mixerChannels.size() || toChannel >= m_mixerChannels.size())
	{
		return tr("The mixer channel does not exist.");
	}
	auto* from = m_mixerChannels[fromChannel];
	auto* to = m_mixerChannels[toChannel];
	if (from == to) { return tr("A channel cannot send to itself."); }
	if (from == m_mixerChannels[0])
	{
		return tr("The master channel cannot send to another channel.");
	}
	if (checkInfiniteLoop(from, to)) { return tr("This send would create a routing loop."); }

	const auto mappingError = mapping.validationError(
		from->channelLayout().channels(), to->channelLayout().channels());
	if (!mappingError.isEmpty())
	{
		return tr("Channel mapping is invalid: %1").arg(mappingError);
	}
	return {};
}


auto Mixer::collectPluginHosts() const -> std::vector<PluginHostRef>
{
	std::vector<PluginHostRef> hosts;

	const auto addChain = [&hosts](EffectChain* chain, mix_ch_t hostChannel, void* hostNode)
	{
		if (!chain) { return; }
		for (Effect* effect : chain->effects())
		{
			if (!effect || !effect->pluginBridge()) { continue; }
			hosts.push_back({effect, effect->displayName(), hostNode, hostChannel, chain,
				effect->pluginBridge(), &effect->pluginBusRoutes()});
		}
	};

	for (int channel = 0; channel < numChannels(); ++channel)
	{
		auto* mixerChannel = m_mixerChannels[channel];
		addChain(&mixerChannel->m_fxChain,
			static_cast<mix_ch_t>(channel), mixerChannel);
	}

	const auto addTrack = [&addChain, &hosts](Track* track)
	{
		if (!track || track->isBeingDestroyed()) { return; }
		if (auto* instrumentTrack = dynamic_cast<InstrumentTrack*>(track))
		{
			auto* bus = instrumentTrack->audioBusHandle();
			addChain(bus->effects(), bus->nextMixerChannel(), bus);
			if (auto* instrument = instrumentTrack->instrument())
			{
				if (auto* bridge = instrument->pluginBridge())
				{
					hosts.push_back({instrument, instrument->displayName(),
						bus, bus->nextMixerChannel(), nullptr, bridge,
						&instrument->pluginBusRoutes()});
				}
			}
		}
		else if (auto* sampleTrack = dynamic_cast<SampleTrack*>(track))
		{
			auto* bus = sampleTrack->audioBusHandle();
			addChain(bus->effects(), bus->nextMixerChannel(), bus);
		}
	};

	if (Engine::getSong())
	{
		for (Track* track : Engine::getSong()->tracks()) { addTrack(track); }
	}
	if (Engine::patternStore())
	{
		for (Track* track : Engine::patternStore()->tracks()) { addTrack(track); }
	}
	return hosts;
}


void Mixer::remapPluginBusChannels(const std::function<mix_ch_t(mix_ch_t)>& remap)
{
	for (const auto& host : collectPluginHosts())
	{
		auto* routes = const_cast<PluginBusRouteList*>(host.routes);
		if (!routes) { continue; }
		auto& list = routes->routes();
		for (auto it = list.begin(); it != list.end(); )
		{
			const auto mapped = remap(it->channel);
			if (mapped == static_cast<mix_ch_t>(-1))
			{
				it = list.erase(it);
			}
			else
			{
				it->channel = mapped;
				++it;
			}
		}
	}
}


auto Mixer::buildRoutingGraph(const void* excludedOwner,
	bridge::BusDirection excludedDirection, const QString& excludedBus) const
	-> std::unordered_map<const void*, std::vector<const void*>>
{
	std::unordered_map<const void*, std::vector<const void*>> graph;
	for (const MixerRoute* route : m_mixerRoutes)
	{
		graph[route->sender()].push_back(route->receiver());
	}
	for (const auto& host : collectPluginHosts())
	{
		if (host.hostChannel < numChannels())
		{
			graph[host.owner].push_back(host.hostNode);
			if (host.hostNode != m_mixerChannels[host.hostChannel])
			{
				graph[host.hostNode].push_back(m_mixerChannels[host.hostChannel]);
			}
		}
	}
	for (const MixerPluginRoute& route : m_pluginRoutes)
	{
		if (!route.valid) { continue; }
		if (route.owner.data() == excludedOwner
			&& route.assignment.direction == excludedDirection
			&& route.assignment.busId == excludedBus)
		{
			continue;
		}
		if (route.assignment.channel >= numChannels()) { continue; }
		auto* channel = m_mixerChannels[route.assignment.channel];
		if (route.assignment.direction == bridge::BusDirection::Input)
		{
			graph[channel].push_back(route.owner.data());
			graph[channel].push_back(route.hostNode);
		}
		else
		{
			graph[route.owner.data()].push_back(channel);
			graph[route.hostNode].push_back(channel);
		}
	}
	return graph;
}


auto Mixer::hasPath(
	const std::unordered_map<const void*, std::vector<const void*>>& graph,
	const void* from, const void* to) -> bool
{
	if (!from || !to) { return false; }
	std::vector<const void*> pending{from};
	std::unordered_set<const void*> visited;
	while (!pending.empty())
	{
		const void* current = pending.back();
		pending.pop_back();
		if (current == to) { return true; }
		if (!visited.insert(current).second) { continue; }
		const auto found = graph.find(current);
		if (found == graph.end()) { continue; }
		for (const void* next : found->second) { pending.push_back(next); }
	}
	return false;
}


auto Mixer::pluginBusRouteError(const Effect* owner, const PluginBusRoute& route) const -> QString
{
	return pluginBusRouteErrorImpl(static_cast<const void*>(owner), route);
}


auto Mixer::pluginBusRouteError(const Instrument* owner, const PluginBusRoute& route) const -> QString
{
	return pluginBusRouteErrorImpl(static_cast<const void*>(owner), route);
}


auto Mixer::pluginBusRouteErrorImpl(const void* owner, const PluginBusRoute& route) const -> QString
{
	if (!owner) { return tr("The plugin host is not available."); }
	if (route.busId.isEmpty()) { return tr("No plugin bus is selected."); }
	if (!std::isfinite(route.amount)) { return tr("The route amount is not finite."); }
	if (route.channel >= numChannels()) { return tr("The mixer channel does not exist."); }

	const auto hosts = collectPluginHosts();
	const PluginHostRef* host = nullptr;
	for (const auto& candidate : hosts)
	{
		if (candidate.owner == owner) { host = &candidate; break; }
	}
	if (!host || !host->bridge) { return tr("The plugin audio buses are not available."); }

	bridge::AudioBusInfo info;
	if (!host->bridge->audioBusInfoById(route.direction, route.busId, info)
		|| info.channels <= 0)
	{
		return tr("The saved plugin bus is not available in this plugin instance.");
	}
	if (info.isMain)
	{
		// Effects receive their hosting signal on the main input automatically.
		// Instruments have no hosting audio signal, so their main input bus is
		// an ordinary assignable route. Main outputs are always implicit.
		const bool assignableMainInput = route.direction == bridge::BusDirection::Input
			&& dynamic_cast<const Instrument*>(host->owner) != nullptr;
		if (!assignableMainInput)
		{
			return route.direction == bridge::BusDirection::Input
				? tr("The main input is already fed by the hosting signal; choose an auxiliary input bus.")
				: tr("The main output is already routed to the hosting channel; choose an auxiliary output bus.");
		}
	}

	if (route.direction == bridge::BusDirection::Input && route.channel == 0)
	{
		return tr("The master channel is rendered after every plugin and cannot feed a plugin input.");
	}

	auto* channel = m_mixerChannels[route.channel];
	const auto mappingError = route.direction == bridge::BusDirection::Input
		? route.mapping.validationError(channel->channelLayout().channels(), info.layout.channels())
		: route.mapping.validationError(info.layout.channels(), channel->channelLayout().channels());
	if (!mappingError.isEmpty())
	{
		return tr("Channel mapping is invalid: %1").arg(mappingError);
	}

	else if (route.direction == bridge::BusDirection::Output
		&& host->hostChannel >= numChannels())
	{
		return tr("The hosting mixer channel is not available.");
	}
	else if (route.direction == bridge::BusDirection::Output
		&& host->hostNode == m_mixerChannels[host->hostChannel]
		&& route.channel == host->hostChannel)
	{
		return tr("An auxiliary output cannot be routed back to its hosting channel.");
	}

	const auto graph = buildRoutingGraph(owner, route.direction, route.busId);
	if (route.direction == bridge::BusDirection::Input)
	{
		if (hasPath(graph, host->hostNode, channel))
		{
			return tr("This sidechain route would create a feedback loop.");
		}
	}
	else
	{
		if (hasPath(graph, channel, host->hostNode))
		{
			return tr("This auxiliary output route would create a scheduling loop.");
		}
		if (hasPath(graph, channel, owner))
		{
			return tr("This auxiliary output route would create a feedback loop.");
		}
	}
	return {};
}


void Mixer::refreshPluginBusRoutes()
{
	std::optional<AudioEngine::RequestChangesGuard> guard;
	if (auto* audioEngine = Engine::audioEngine())
	{
		guard.emplace(audioEngine->requestChangesGuard());
	}
	std::vector<PluginHostRef> hosts = collectPluginHosts();


	// Base topology: mixer sends plus each plugin host's main output path.
	// Plugin bus edges are added incrementally so invalid/cyclic saved
	// assignments never enter the execution graph.
	std::unordered_map<const void*, std::vector<const void*>> graph;
	for (const MixerRoute* route : m_mixerRoutes)
	{
		graph[route->sender()].push_back(route->receiver());
	}
	for (const auto& host : hosts)
	{
		if (host.hostChannel < numChannels())
		{
			graph[host.owner].push_back(host.hostNode);
			if (host.hostNode != m_mixerChannels[host.hostChannel])
			{
				graph[host.hostNode].push_back(m_mixerChannels[host.hostChannel]);
			}
		}
	}

	m_pluginRoutes.clear();
	m_pluginRoutes.reserve(hosts.size() * 2);
	for (const auto& host : hosts)
	{
		auto* routes = const_cast<PluginBusRouteList*>(host.routes);
		if (!routes) { continue; }
		for (PluginBusRoute& assignment : routes->routes())
		{
			assignment.busIndex = -1;
			assignment.busLayout = {};
			assignment.active = false;
			assignment.error.clear();

			MixerPluginRoute prepared;
			prepared.owner = host.owner;
			prepared.chain = host.chain;
			prepared.effect = dynamic_cast<Effect*>(prepared.owner.data());
			prepared.instrument = dynamic_cast<Instrument*>(prepared.owner.data());
			prepared.bridge = host.bridge;
			prepared.hostNode = host.hostNode;
			prepared.assignment = assignment;

			bridge::AudioBusInfo info;
			QString error;
			if (!assignment.loadError.isEmpty())
			{
				error = assignment.loadError;
			}
			else if (!std::isfinite(assignment.amount))
			{
				error = tr("The route amount is not finite.");
			}
			else if (!host.bridge)
			{
				error = tr("The plugin audio buses are not available.");
			}
			else if (!host.bridge->audioBusInfoById(assignment.direction, assignment.busId, info)
				|| info.channels <= 0)
			{
				error = tr("The saved plugin bus is not available in this plugin instance.");
			}
			else if (info.isMain && !(prepared.instrument != nullptr
				&& assignment.direction == bridge::BusDirection::Input))
			{
				error = tr("Only auxiliary plugin buses can be assigned.");
			}
			else if (assignment.channel >= numChannels())
			{
				error = tr("The mixer channel does not exist.");
			}
			else if (assignment.direction == bridge::BusDirection::Input
				&& assignment.channel == 0)
			{
				error = tr("The master channel is rendered after every plugin and cannot feed a plugin input.");
			}
			else
			{
				auto* channel = m_mixerChannels[assignment.channel];
				const auto mappingError = assignment.direction == bridge::BusDirection::Input
					? assignment.mapping.validationError(
						channel->channelLayout().channels(), info.layout.channels())
					: assignment.mapping.validationError(
						info.layout.channels(), channel->channelLayout().channels());
				if (!mappingError.isEmpty())
				{
					error = tr("Channel mapping is invalid: %1").arg(mappingError);
				}
				else if (assignment.direction == bridge::BusDirection::Output
					&& host.hostChannel >= numChannels())
				{
					error = tr("The hosting mixer channel is not available.");
				}
				else if (assignment.direction == bridge::BusDirection::Output
					&& host.hostNode == m_mixerChannels[host.hostChannel]
					&& assignment.channel == host.hostChannel)
				{
					error = tr("An auxiliary output cannot be routed back to its hosting channel.");
				}
				else if (assignment.direction == bridge::BusDirection::Input
					&& hasPath(graph, host.hostNode, channel))
				{
					error = tr("This sidechain route would create a feedback loop.");
				}
				else if (assignment.direction == bridge::BusDirection::Output
					&& hasPath(graph, channel, host.hostNode))
				{
					error = tr("This auxiliary output route would create a scheduling loop.");
				}
				else if (assignment.direction == bridge::BusDirection::Output
					&& hasPath(graph, channel, host.owner))
				{
					error = tr("This auxiliary output route would create a feedback loop.");
				}
			}

			if (error.isEmpty())
			{
				assignment.active = true;
				assignment.busIndex = info.index;
				assignment.busLayout = info.layout;
				prepared.valid = true;
				prepared.lastMixedGeneration = host.bridge->processGeneration();
				if (assignment.direction == bridge::BusDirection::Input)
				{
					graph[m_mixerChannels[assignment.channel]].push_back(host.owner);
					graph[m_mixerChannels[assignment.channel]].push_back(host.hostNode);
				}
				else
				{
					graph[host.owner].push_back(m_mixerChannels[assignment.channel]);
					graph[host.hostNode].push_back(m_mixerChannels[assignment.channel]);
				}
			}
			else
			{
				assignment.error = error;
				prepared.error = error;
			}
			prepared.assignment = assignment;
			m_pluginRoutes.push_back(std::move(prepared));
		}
	}
}


void Mixer::processGraph(const std::vector<AudioBusHandle*>& buses)
{
	AudioEngineWorkerThread::resetJobQueue(
		AudioEngineWorkerThread::JobQueue::OperationMode::Dynamic);

	for (auto* channel : m_mixerChannels)
	{
		channel->m_dependenciesMet = 0;
		channel->m_queued = false;
		channel->reset();
		channel->m_muted = channel->m_muteModel.value();
		channel->m_graphDependencyCount = 0;
	}

	// Track bus main outputs and mixer sends are graph predecessors.
	for (auto* bus : buses)
	{
		bus->prepareGraph();
		if (bus->nextMixerChannel() < m_mixerChannels.size())
		{
			++m_mixerChannels[bus->nextMixerChannel()]->m_graphDependencyCount;
		}
	}

	// Plugin bus routes contribute scheduling edges. Instrument inputs delay
	// the hosting bus, which runs the instrument only after this point.
	for (const MixerPluginRoute& route : m_pluginRoutes)
	{
		if (!route.valid) { continue; }
		if (route.assignment.direction == bridge::BusDirection::Input)
		{
			bool channelNode = false;
			for (auto* channel : m_mixerChannels)
			{
				if (route.hostNode == channel)
				{
					++channel->m_graphDependencyCount;
					channelNode = true;
					break;
				}
			}
			if (!channelNode)
			{
				auto bus = std::find_if(buses.begin(), buses.end(), [&route](AudioBusHandle* candidate)
				{
					return static_cast<const void*>(candidate) == route.hostNode;
				});
				if (bus != buses.end()) { (*bus)->addGraphDependency(); }
			}
		}
		else
		{
			bool channelNode = false;
			for (auto* channel : m_mixerChannels)
			{
				if (route.hostNode == channel) { channelNode = true; break; }
			}
			if (channelNode || std::find_if(buses.begin(), buses.end(), [&route](AudioBusHandle* candidate)
				{
					return static_cast<const void*>(candidate) == route.hostNode;
				}) != buses.end())
			{
				++m_mixerChannels[route.assignment.channel]->m_graphDependencyCount;
			}
		}
	}

	for (auto* bus : buses)
	{
		if (bus->graphDependencyCount() == 0) { bus->queueGraphJob(); }
	}
	for (auto* channel : m_mixerChannels)
	{
		if (channel->m_receives.size() + channel->m_graphDependencyCount == 0)
		{
			channel->m_queued = true;
			AudioEngineWorkerThread::addJob(channel);
		}
	}

	AudioEngineWorkerThread::startAndWaitForJobs();
}


void Mixer::incrementGraphNode(void* node)
{
	for (auto* channel : m_mixerChannels)
	{
		if (node == channel)
		{
			channel->incrementDeps();
			return;
		}
	}
	static_cast<AudioBusHandle*>(node)->incrementGraphDependencies();
}


void Mixer::processPluginBusOutputs(AudioBusHandle& bus)
{
	for (MixerPluginRoute& route : m_pluginRoutes)
	{
		if (route.hostNode != &bus) { continue; }
		if (!route.valid || !route.owner || !route.bridge
			|| route.assignment.direction != bridge::BusDirection::Output)
		{
			continue;
		}
		if (route.chain && !route.chain->isEnabled()) { continue; }
		if (route.effect && !route.effect->isProcessingAudio()) { continue; }

		const auto generation = route.bridge->processGeneration();
		if (generation <= route.lastMixedGeneration) { continue; }
		route.lastMixedGeneration = generation;

		const auto output = route.bridge->audioOutputBus(route.assignment.busIndex);
		if (output.empty()) { continue; }
		mixToChannel(output, route.busLayout, route.assignment.channel,
			route.assignment.mapping, route.assignment.amount);
	}
}


void Mixer::processPluginBusOutputs(MixerChannel& channel)
{
	for (MixerPluginRoute& route : m_pluginRoutes)
	{
		if (route.hostNode != &channel) { continue; }
		if (!route.valid || !route.owner || !route.bridge
			|| route.assignment.direction != bridge::BusDirection::Output)
		{
			continue;
		}
		if (route.chain && !route.chain->isEnabled()) { continue; }
		if (route.effect && !route.effect->isProcessingAudio()) { continue; }

		const auto generation = route.bridge->processGeneration();
		if (generation <= route.lastMixedGeneration) { continue; }
		route.lastMixedGeneration = generation;

		const auto output = route.bridge->audioOutputBus(route.assignment.busIndex);
		if (output.empty()) { continue; }
		mixToChannel(output, route.busLayout, route.assignment.channel,
			route.assignment.mapping, route.assignment.amount);
	}
}


void Mixer::processedBus(AudioBusHandle& bus)
{
	if (bus.nextMixerChannel() < m_mixerChannels.size())
	{
		m_mixerChannels[bus.nextMixerChannel()]->incrementDeps();
	}
	for (const MixerPluginRoute& route : m_pluginRoutes)
	{
		if (route.valid && route.hostNode == &bus
			&& route.assignment.direction == bridge::BusDirection::Output
			&& route.assignment.channel < numChannels())
		{
			m_mixerChannels[route.assignment.channel]->incrementDeps();
		}
	}
}


void Mixer::processedChannel(MixerChannel& channel)
{
	for (const MixerRoute* send : channel.m_sends)
	{
		send->receiver()->incrementDeps();
	}
	for (const MixerPluginRoute& route : m_pluginRoutes)
	{
		if (!route.valid || !route.hostNode) { continue; }
		if (route.assignment.direction == bridge::BusDirection::Output
			&& route.hostNode == &channel
			&& route.assignment.channel < numChannels())
		{
			m_mixerChannels[route.assignment.channel]->incrementDeps();
		}
		else if (route.assignment.direction == bridge::BusDirection::Input
			&& route.assignment.channel == static_cast<mix_ch_t>(channel.index()))
		{
			incrementGraphNode(route.hostNode);
		}
	}
}


// delete the connection made by createChannelSend
void Mixer::deleteChannelSend( mix_ch_t fromChannel, mix_ch_t toChannel )
{
	if (fromChannel >= m_mixerChannels.size() || toChannel >= m_mixerChannels.size())
	{
		return;
	}
	if (auto* send = findRoute(m_mixerChannels[fromChannel], m_mixerChannels[toChannel]))
	{
		deleteChannelSend(send);
	}
}


void Mixer::deleteChannelSend( MixerRoute * route )
{
	Engine::audioEngine()->requestChangeInModel();

	auto removeFromMixerRoute = [route](MixerRouteVector& routeVec)
	{
		auto it = std::find(routeVec.begin(), routeVec.end(), route);
		if (it != routeVec.end()) { routeVec.erase(it); }
	};

	removeFromMixerRoute(route->sender()->m_sends);
	removeFromMixerRoute(route->receiver()->m_receives);
	removeFromMixerRoute(m_mixerRoutes);

	delete route;
	refreshPluginBusRoutes();
	Engine::audioEngine()->doneChangeInModel();
}


bool Mixer::isInfiniteLoop( mix_ch_t sendFrom, mix_ch_t sendTo ) const
{
	if (sendFrom >= m_mixerChannels.size() || sendTo >= m_mixerChannels.size())
	{
		return true;
	}
	return checkInfiniteLoop(m_mixerChannels[sendFrom], m_mixerChannels[sendTo]);
}


bool Mixer::checkInfiniteLoop( MixerChannel * from, MixerChannel * to ) const
{
	// Master has no output route, and a channel cannot send to itself.
	if (!from || !to || from == m_mixerChannels[0] || from == to)
	{
		return true;
	}

	return hasPath(buildRoutingGraph(), to, from);
}


// how much does fromChannel send its output to the input of toChannel?
FloatModel * Mixer::channelSendModel( mix_ch_t fromChannel, mix_ch_t toChannel )
{
	auto* route = channelSendRoute(fromChannel, toChannel);
	return route ? route->amount() : nullptr;
}



void Mixer::mixToChannel(const AudioBuffer& buffer, const AudioChannelLayout& layout, mix_ch_t dest)
{
	mixToChannel(logicalBuffers(buffer, layout), layout, dest);
}


void Mixer::mixToChannel(PlanarBufferView<const float> source,
	const AudioChannelLayout& sourceLayout, mix_ch_t dest,
	const AudioChannelMapping& mapping, float amount)
{
	if (dest >= m_mixerChannels.size() || source.empty()) { return; }
	const auto channel = m_mixerChannels[dest];
	if (channel->m_muteModel.value()) { return; }

	QMutexLocker lock(&channel->m_lock);
	auto destination = logicalBuffers(*channel->m_buffer, channel->m_channelLayout);
	if (mapping.isExplicit())
	{
		if (!mapping.isValid(source.channels(), destination.channels())) { return; }
		addExplicitMapping(mapping, source, destination, amount);
	}
	else
	{
		addPlanarConverted(
			source, sourceLayout, destination, channel->m_channelLayout, amount);
	}
	channel->m_buffer->updateAllSilenceFlags();
}


auto Mixer::channelBuffer(mix_ch_t channel,
	AudioChannelLayout& layout) const -> PlanarBufferView<const float>
{
	if (channel >= m_mixerChannels.size()) { return {}; }
	layout = m_mixerChannels[channel]->channelLayout();
	return logicalBuffers(*m_mixerChannels[channel]->m_buffer, layout);
}




void Mixer::prepareMasterMix()
{
	m_mixerChannels[0]->m_buffer->silenceAllChannels();
}




void Mixer::masterMix(AudioBuffer& buffer)
{
	const f_cnt_t fpp = Engine::audioEngine()->framesPerPeriod();
	MixerChannel* master = m_mixerChannels[0];
	const auto layout = master->m_channelLayout;

	// Master volume is applied while copying the channel buffer into the
	// engine-owned output buffer. The engine reallocates that buffer when the
	// master layout changes.
	auto source = logicalBuffers(*master->m_buffer, layout);
	auto destination = logicalBuffers(buffer, layout);
	if (destination.channels() < layout.channels() || destination.frames() < fpp)
	{
		// A layout change is committed under the model guard; this path only
		// guards against a stale engine buffer during device transitions.
		buffer.silenceAllChannels();
	}
	else
	{
		buffer.silenceAllChannels();
		ValueBuffer * volBuf = master->m_volumeModel.valueBuffer();
		const auto staticVolume = master->m_volumeModel.value();

		for (f_cnt_t frame = 0; frame < fpp; ++frame)
		{
			const auto volume = staticVolume * (volBuf ? volBuf->values()[frame] : 1.0f);
			for (ch_cnt_t channel = 0; channel < layout.channels(); ++channel)
			{
				destination.bufferPtr(channel)[frame] = source.bufferPtr(channel)[frame] * volume;
			}
		}
	}

	// clear all channel buffers and
	// reset channel process state
	for( int i = 0; i < numChannels(); ++i)
	{
		m_mixerChannels[i]->m_buffer->silenceAllChannels();
		m_mixerChannels[i]->reset();
		m_mixerChannels[i]->m_queued = false;
		m_mixerChannels[i]->m_dependenciesMet = 0;
	}
}




void Mixer::clear()
{
	while( m_mixerChannels.size() > 1 )
	{
		deleteChannel(1);
	}

	clearChannel(0);
}



void Mixer::clearChannel(mix_ch_t index)
{
	MixerChannel * ch = m_mixerChannels[index];
	ch->m_fxChain.clear();
	ch->m_volumeModel.setValue( 1.0f );
	ch->m_muteModel.setValue( false );
	ch->m_soloModel.setValue( false );
	ch->m_name = ( index == 0 ) ? tr( "Master" ) : tr( "Channel %1" ).arg( index );
	ch->m_volumeModel.setDisplayName( ch->m_name + ">" + tr( "Volume" ) );
	ch->m_muteModel.setDisplayName( ch->m_name + ">" + tr( "Mute" ) );
	ch->m_soloModel.setDisplayName( ch->m_name + ">" + tr( "Solo" ) );
	ch->setColor(std::nullopt);
	ch->setChannelLayout(AudioChannelLayout::stereo());

	// send only to master
	if( index > 0)
	{
		// delete existing sends
		while (!ch->m_sends.empty())
		{
			deleteChannelSend(ch->m_sends.front());
		}

		// add send to master
		createChannelSend( index, 0 );
	}

	// delete receives
	while (!ch->m_receives.empty())
	{
		deleteChannelSend(ch->m_receives.front());
	}
}

void Mixer::saveSettings( QDomDocument & _doc, QDomElement & _this )
{
	// save channels
	for (auto i = std::size_t{0}; i < m_mixerChannels.size(); ++i)
	{
		MixerChannel * ch = m_mixerChannels[i];

		QDomElement mixch = _doc.createElement( QString( "mixerchannel" ) );
		_this.appendChild( mixch );

		ch->m_fxChain.saveState( _doc, mixch );
		ch->m_volumeModel.saveSettings( _doc, mixch, "volume" );
		ch->m_muteModel.saveSettings( _doc, mixch, "muted" );
		ch->m_soloModel.saveSettings( _doc, mixch, "soloed" );
		mixch.setAttribute("num", static_cast<qulonglong>(i));
		mixch.setAttribute( "name", ch->m_name );
		mixch.setAttribute("channel_layout", ch->channelLayout().toString());
		if (const auto& color = ch->color()) { mixch.setAttribute("color", color->name()); }

		// add the channel sends
		for (const auto& send : ch->m_sends)
		{
			QDomElement sendsDom = _doc.createElement( QString( "send" ) );
			mixch.appendChild( sendsDom );

			sendsDom.setAttribute("channel", send->receiverIndex());
			send->amount()->saveSettings(_doc, sendsDom, "amount");
			saveChannelMapping(_doc, sendsDom, send->channelMapping());
		}
	}
}

// make sure we have at least num channels
void Mixer::allocateChannelsTo(int num)
{
	if (num <= 0) { return; }
	while (static_cast<std::size_t>(num) > m_mixerChannels.size() - 1)
	{
		createChannel();

		// delete the default send to master
		deleteChannelSend( m_mixerChannels.size()-1, 0 );
	}
}


void Mixer::loadSettings( const QDomElement & _this )
{
	clear();

	// Load every channel layout before creating any send so that saved channel
	// mappings are validated against their final endpoints regardless of the
	// order channels appear in the project file.
	for (auto mixch = _this.firstChildElement("mixerchannel"); !mixch.isNull();
		mixch = mixch.nextSiblingElement("mixerchannel"))
	{
		const int num = mixch.attribute("num").toInt();
		if (num < 0) { continue; }
		allocateChannelsTo(num);

		m_mixerChannels[num]->m_volumeModel.loadSettings(mixch, "volume");
		m_mixerChannels[num]->m_muteModel.loadSettings(mixch, "muted");
		m_mixerChannels[num]->m_soloModel.loadSettings(mixch, "soloed");
		m_mixerChannels[num]->m_name = mixch.attribute("name");
		m_mixerChannels[num]->setChannelLayout(AudioChannelLayout::fromString(
			mixch.attribute("channel_layout"), DEFAULT_CHANNELS));
		if (mixch.hasAttribute("color"))
		{
			m_mixerChannels[num]->setColor(QColor{mixch.attribute("color")});
		}
		m_mixerChannels[num]->m_fxChain.restoreState(mixch.firstChildElement(
			m_mixerChannels[num]->m_fxChain.nodeName()));
	}

	for (auto mixch = _this.firstChildElement("mixerchannel"); !mixch.isNull();
		mixch = mixch.nextSiblingElement("mixerchannel"))
	{
		const int num = mixch.attribute("num").toInt();
		if (num < 0 || static_cast<std::size_t>(num) >= m_mixerChannels.size()) { continue; }

		for (auto send = mixch.firstChildElement("send"); !send.isNull();
			send = send.nextSiblingElement("send"))
		{
			const int sendTo = send.attribute("channel").toInt();
			if (sendTo < 0) { continue; }
			allocateChannelsTo(sendTo);
			if (static_cast<std::size_t>(sendTo) >= m_mixerChannels.size()) { continue; }

			auto mapping = loadChannelMapping(send);
			if (!mapping)
			{
				// The mapping could not be parsed at all. Keep the route itself
				// and report the loss instead of dropping the send.
				qWarning("Mixer send %d -> %d has a malformed channel mapping", num, sendTo);
				mapping = AudioChannelMapping{};
			}

			const auto mappingError = mapping->validationError(
				m_mixerChannels[num]->channelLayout().channels(),
				m_mixerChannels[sendTo]->channelLayout().channels());
			MixerRoute* route = createChannelSend(num, sendTo, 1.0f,
				mappingError.isEmpty() ? *mapping : AudioChannelMapping{});
			if (!route)
			{
				qWarning("Ignoring invalid mixer send %d -> %d", num, sendTo);
				continue;
			}
			if (!mappingError.isEmpty())
			{
				// Preserve the saved mapping even though the current endpoint
				// layouts cannot use it. The route is muted and the error stays
				// visible in the mixer until the user edits or resets it.
				route->restoreChannelMapping(*mapping);
				qWarning("Mixer send %d -> %d channel mapping is invalid: %s",
					num, sendTo, qPrintable(mappingError));
			}
			route->amount()->loadSettings(send, "amount");
		}
	}

	refreshPluginBusRoutes();
	emit dataChanged();
}


void Mixer::validateChannelName( int index, int oldIndex )
{
	if( m_mixerChannels[index]->m_name == tr( "Channel %1" ).arg( oldIndex ) )
	{
		m_mixerChannels[index]->m_name = tr( "Channel %1" ).arg( index );
	}
}

bool Mixer::isChannelInUse(int index)
{
	// check if the index mixer channel receives audio from any other channel
	if (!m_mixerChannels[index]->m_receives.empty()) { return true; }
	for (const MixerPluginRoute& route : m_pluginRoutes)
	{
		if (!route.valid) { continue; }
		if (route.assignment.channel == index) { return true; }
	}

	// check if the destination mixer channel on any instrument or sample track is the index mixer channel
	TrackContainer::TrackList tracks;

	auto& songTracks = Engine::getSong()->tracks();
	auto& patternStoreTracks = Engine::patternStore()->tracks();
	tracks.insert(tracks.end(), songTracks.begin(), songTracks.end());
	tracks.insert(tracks.end(), patternStoreTracks.begin(), patternStoreTracks.end());

	for (const auto t : tracks)
	{
		if (t->type() == Track::Type::Instrument)
		{
			auto inst = dynamic_cast<InstrumentTrack*>(t);
			if (inst->mixerChannelModel()->value() == index)
			{
				return true;
			}
		}
		else if (t->type() == Track::Type::Sample)
		{
			auto strack = dynamic_cast<SampleTrack*>(t);
			if (strack->mixerChannelModel()->value() == index)
			{
				return true;
			}
		}
	}

	return false;
}


} // namespace mxm
