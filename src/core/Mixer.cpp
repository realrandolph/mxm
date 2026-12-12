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

#include "AudioChannelBuffer.h"
#include "AudioEngine.h"
#include "AudioEngineWorkerThread.h"
#include "ChannelLayoutModel.h"
#include "Song.h"

#include "InstrumentTrack.h"
#include "MixHelpers.h"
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

auto channelMappingFromDom(const QDomElement& send) -> AudioChannelMapping
{
	if (send.attribute("channel_mapping") != "explicit") { return {}; }

	std::vector<AudioChannelMapping::Connection> connections;
	for (auto connection = send.firstChildElement("channel_connection");
		!connection.isNull(); connection = connection.nextSiblingElement("channel_connection"))
	{
		bool sourceOk = false;
		bool destinationOk = false;
		bool gainOk = false;
		const auto source = connection.attribute("source").toUShort(&sourceOk);
		const auto destination = connection.attribute("destination").toUShort(&destinationOk);
		const auto gain = connection.attribute("gain", "1").toFloat(&gainOk);
		if (!sourceOk || !destinationOk || !gainOk)
		{
			qWarning("Ignoring invalid mixer send channel mapping");
			return {};
		}
		connections.push_back({source, destination, gain});
	}

	AudioChannelMapping mapping;
	if (!mapping.setConnections(std::move(connections)))
	{
		qWarning("Ignoring invalid mixer send channel mapping");
		return {};
	}
	return mapping;
}

void saveChannelMapping(QDomDocument& doc, QDomElement& send,
	const AudioChannelMapping& mapping)
{
	if (!mapping.isExplicit()) { return; }

	send.setAttribute("channel_mapping", "explicit");
	for (const auto& connection : mapping.connections())
	{
		auto element = doc.createElement("channel_connection");
		element.setAttribute("source", static_cast<int>(connection.source));
		element.setAttribute("destination", static_cast<int>(connection.destination));
		element.setAttribute("gain", static_cast<double>(connection.gain));
		send.appendChild(element);
	}
}

} // namespace


MixerRoute::MixerRoute( MixerChannel * from, MixerChannel * to, float amount ) :
	MixerRoute(from, to, amount, AudioChannelMapping{})
{
}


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
	const auto guard = Engine::audioEngine()->requestChangesGuard();
	if (!mapping.isValid(m_from->channelLayout().channels(), m_to->channelLayout().channels()))
	{
		return false;
	}
	m_channelMapping = mapping;
	m_channelMappingValid = true;
	return true;
}


void MixerRoute::prepareChannelMapping()
{
	m_channelMappingValid = m_channelMapping.isValid(
		m_from->channelLayout().channels(), m_to->channelLayout().channels());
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
	if (auto* mixer = Engine::mixer()) { mixer->prepareRouteMappings(); }
}




MixerChannel::~MixerChannel()
{
}


inline void MixerChannel::processed()
{
	for( const MixerRoute * receiverRoute : m_sends )
	{
		if( receiverRoute->receiver()->m_muted == false )
		{
			receiverRoute->receiver()->incrementDeps();
		}
	}
}

void MixerChannel::incrementDeps()
{
	const auto i = m_dependenciesMet++ + 1;
	if( i >= m_receives.size() && ! m_queued )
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

			if (sender->m_buffer->hasAnySignal() || sender->m_stillRunning)
			{
				auto source = logicalBuffers(*sender->m_buffer, sender->m_channelLayout);
				const auto& mapping = senderRoute->channelMapping();
				const bool explicitMapping = mapping.isExplicit()
					&& senderRoute->channelMappingValid();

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
					std::array<float, MaxChannelsPerAudioBuffer> sourceFrame{};
					std::array<float, MaxChannelsPerAudioBuffer> destinationFrame{};
					const float staticGain = sender->m_volumeModel.value() * sendModel->value();

					for( f_cnt_t frame = 0; frame < fpp; ++frame )
					{
						const auto volume = volBuf ? volBuf->values()[frame] : 1.0f;
						const auto send = sendBuf ? sendBuf->values()[frame] : 1.0f;
						const auto gain = staticGain * volume * send;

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

		m_stillRunning = m_fxChain.processAudioBuffer(*m_buffer);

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

	// if m_lastSoloed was our index, reset it
	if (m_lastSoloed == index) { m_lastSoloed = -1; }
	// if m_lastSoloed is > delete index, it will move left
	else if (m_lastSoloed > index) { --m_lastSoloed; }

	// actually delete the channel
	m_mixerChannels.erase(m_mixerChannels.begin() + index);
	delete ch;

	for (auto i = static_cast<std::size_t>(index); i < m_mixerChannels.size(); ++i)
	{
		validateChannelName( i, i + 1 );

		// set correct channel index
		m_mixerChannels[i]->setIndex(i);

		// now check all routes and update names of the send models
		for( MixerRoute * r : m_mixerChannels[i]->m_sends )
		{
			r->updateName();
		}
		for( MixerRoute * r : m_mixerChannels[i]->m_receives )
		{
			r->updateName();
		}
	}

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
}



void Mixer::moveChannelRight( int index )
{
	moveChannelLeft( index + 1 );
}



MixerRoute * Mixer::createChannelSend( mix_ch_t fromChannel, mix_ch_t toChannel,
								float amount )
{
	if (fromChannel >= m_mixerChannels.size() || toChannel >= m_mixerChannels.size())
	{
		return nullptr;
	}

	MixerChannel* from = m_mixerChannels[fromChannel];
	MixerChannel* to = m_mixerChannels[toChannel];
	if (auto* send = findRoute(from, to))
	{
		send->amount()->setValue(amount);
		return send;
	}
	return createRoute(from, to, amount);
}


MixerRoute * Mixer::createChannelSend( mix_ch_t fromChannel, mix_ch_t toChannel,
	float amount, const AudioChannelMapping& mapping )
{
	if (fromChannel >= m_mixerChannels.size() || toChannel >= m_mixerChannels.size())
	{
		return nullptr;
	}

	MixerChannel* from = m_mixerChannels[fromChannel];
	MixerChannel* to = m_mixerChannels[toChannel];
	if (auto* send = findRoute(from, to))
	{
		if (!send->setChannelMapping(mapping)) { return nullptr; }
		send->amount()->setValue(amount);
		return send;
	}
	return createRoute(from, to, amount, mapping);
}


MixerRoute * Mixer::createRoute( MixerChannel * from, MixerChannel * to, float amount )
{
	return createRoute(from, to, amount, AudioChannelMapping{});
}


MixerRoute * Mixer::createRoute( MixerChannel * from, MixerChannel * to, float amount,
	const AudioChannelMapping& mapping )
{
	const auto guard = Engine::audioEngine()->requestChangesGuard();
	if (!from || !to || checkInfiniteLoop(from, to)
		|| !mapping.isValid(from->channelLayout().channels(), to->channelLayout().channels()))
	{
		return nullptr;
	}

	auto route = new MixerRoute(from, to, amount, mapping);
	from->m_sends.push_back(route);
	to->m_receives.push_back(route);
	m_mixerRoutes.push_back(route);
	return route;
}


bool Mixer::setChannelSendMapping(mix_ch_t fromChannel, mix_ch_t toChannel,
	const AudioChannelMapping& mapping)
{
	if (fromChannel >= m_mixerChannels.size() || toChannel >= m_mixerChannels.size())
	{
		return false;
	}
	auto* route = findRoute(m_mixerChannels[fromChannel], m_mixerChannels[toChannel]);
	return route && route->setChannelMapping(mapping);
}


void Mixer::prepareRouteMappings()
{
	for (MixerRoute* route : m_mixerRoutes)
	{
		route->prepareChannelMapping();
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
	Engine::audioEngine()->doneChangeInModel();
}


bool Mixer::isInfiniteLoop( mix_ch_t sendFrom, mix_ch_t sendTo )
{
	if (sendFrom >= m_mixerChannels.size() || sendTo >= m_mixerChannels.size())
	{
		return true;
	}
	return checkInfiniteLoop(m_mixerChannels[sendFrom], m_mixerChannels[sendTo]);
}


bool Mixer::checkInfiniteLoop( MixerChannel * from, MixerChannel * to )
{
	// Master has no output route, and a channel cannot send to itself.
	if (!from || !to || from == m_mixerChannels[0] || from == to)
	{
		return true;
	}

	// Follow the prospective receiver's downstream routes. A visited list keeps
	// already-corrupt projects from recursing forever.
	std::vector<MixerChannel*> pending{to};
	std::vector<MixerChannel*> visited;
	while (!pending.empty())
	{
		MixerChannel* current = pending.back();
		pending.pop_back();
		if (current == from) { return true; }
		if (std::find(visited.begin(), visited.end(), current) != visited.end())
		{
			continue;
		}
		visited.push_back(current);
		for (MixerRoute* send : current->m_sends)
		{
			pending.push_back(send->receiver());
		}
	}
	return false;
}


// how much does fromChannel send its output to the input of toChannel?
FloatModel * Mixer::channelSendModel( mix_ch_t fromChannel, mix_ch_t toChannel )
{
	if (fromChannel == toChannel || fromChannel >= m_mixerChannels.size()
		|| toChannel >= m_mixerChannels.size())
	{
		return nullptr;
	}
	const MixerChannel * from = m_mixerChannels[fromChannel];
	const MixerChannel * to = m_mixerChannels[toChannel];

	for( MixerRoute * route : from->m_sends )
	{
		if( route->receiver() == to )
		{
			return route->amount();
		}
	}

	return nullptr;
}



void Mixer::mixToChannel(const AudioBuffer& buffer, const AudioChannelLayout& layout, mix_ch_t dest)
{
	const auto channel = m_mixerChannels[dest];
	if (!channel->m_muteModel.value())
	{
		channel->m_lock.lock();
		addPlanarConverted(
			logicalBuffers(buffer, layout), layout,
			logicalBuffers(*channel->m_buffer, channel->m_channelLayout), channel->m_channelLayout);
		// Conversion can move signal between channels (for example centre into
		// the stereo front pair), so recompute the destination flags.
		channel->m_buffer->updateAllSilenceFlags();
		channel->m_lock.unlock();
	}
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

	// add the channels that have no dependencies (no incoming senders, ie.
	// no receives) to the jobqueue. The channels that have receives get
	// added when their senders get processed, which is detected by
	// dependency counting.
	// also instantly add all muted channels as they don't need to care
	// about their senders, and can just increment the deps of their
	// recipients right away.
	AudioEngineWorkerThread::resetJobQueue( AudioEngineWorkerThread::JobQueue::OperationMode::Dynamic );
	for( MixerChannel * ch : m_mixerChannels )
	{
		ch->m_muted = ch->m_muteModel.value();
		if( ch->m_muted ) // instantly "process" muted channels
		{
			ch->processed();
			ch->done();
		}
		else if( ch->m_receives.size() == 0 )
		{
			ch->m_queued = true;
			AudioEngineWorkerThread::addJob( ch );
		}
	}
	while (m_mixerChannels[0]->state() != ThreadableJob::ProcessingState::Done)
	{
		bool found = false;
		for( MixerChannel * ch : m_mixerChannels )
		{
			const auto s = ch->state();
			if (s == ThreadableJob::ProcessingState::Queued
				|| s == ThreadableJob::ProcessingState::InProgress)
			{
				found = true;
				break;
			}
		}
		if( !found )
		{
			break;
		}
		AudioEngineWorkerThread::startAndWaitForJobs();
	}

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

			auto mapping = channelMappingFromDom(send);
			if (mapping.isExplicit() && !mapping.isValid(
				m_mixerChannels[num]->channelLayout().channels(),
				m_mixerChannels[sendTo]->channelLayout().channels()))
			{
				// A saved mapping can outlive the endpoint layout. Fall back
				// to the speaker-aware layout conversion instead of dropping
				// the route or silently truncating its channels.
				qWarning("Mixer send mapping does not fit the loaded layouts; using layout conversion");
				mapping = AudioChannelMapping{};
			}

			MixerRoute* route = createChannelSend(num, sendTo, 1.0f, mapping);
			if (route) { route->amount()->loadSettings(send, "amount"); }
		}
	}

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
	if (!m_mixerChannels[index]->m_receives.empty())
	{
		return true;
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
