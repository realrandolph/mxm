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
#include <QDomDocument>
#include <QDomElement>
#include <QMetaObject>
#include <QTextStream>
#include <QThread>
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
#include "ProjectWorkingState.h"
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

auto findRoute(const MixerChannel* from, const MixerChannel* to) -> MixerRoute*
{
	for (MixerRoute* route : from->m_sends)
	{
		if (route->receiver() == to) { return route; }
	}
	return nullptr;
}

enum class GraphEdgeKind
{
	BusMain,
	ChannelSend,
	PluginInput,
	PluginOutput,
};

//! Single authoritative topology-edge enumerator shared by cycle checks,
//! plugin-route validation, PDC calculation, and RT topology compilation.
template<typename Visitor>
void forEachExecutionEdge(const std::vector<AudioBusHandle*>& buses,
	const std::vector<MixerChannel*>& channels,
	const MixerRouteVector& mixerRoutes,
	const std::vector<MixerPluginRoute>& pluginRoutes,
	const std::unordered_map<const void*, std::size_t>* busFilter,
	Visitor&& visit)
{
	for (AudioBusHandle* bus : buses)
	{
		if (bus && bus->nextMixerChannel() < channels.size())
		{
			visit(bus, channels[bus->nextMixerChannel()], GraphEdgeKind::BusMain, std::size_t{0});
		}
	}
	for (const MixerRoute* route : mixerRoutes)
	{
		visit(route->sender(), route->receiver(), GraphEdgeKind::ChannelSend, std::size_t{0});
	}
	for (std::size_t i = 0; i < pluginRoutes.size(); ++i)
	{
		const MixerPluginRoute& route = pluginRoutes[i];
		if (!route.valid() || route.assignment.channel >= channels.size()) { continue; }
		if (!route.hostChannel && (!route.hostBus
			|| (busFilter && busFilter->find(route.hostBus) == busFilter->end())))
		{
			continue;
		}
		auto* channel = channels[route.assignment.channel];
		if (route.assignment.direction == bridge::BusDirection::Input)
		{
			visit(channel, route.hostNode(), GraphEdgeKind::PluginInput, i);
		}
		else
		{
			visit(route.hostNode(), channel, GraphEdgeKind::PluginOutput, i);
		}
	}
}

auto effectRoutePrefix(const MixerPluginRoute& route, bool includeSelf) -> f_cnt_t
{
	if (!route.effect) { return 0; }
	const EffectChain* chain = route.hostChannel
		? &route.hostChannel->m_fxChain
		: (route.hostBus ? route.hostBus->effects() : nullptr);
	const f_cnt_t prefix = chain ? chain->effectLatencyPrefix(route.effect) : 0;
	return includeSelf ? prefix + route.effect->effectiveLatencySamples() : prefix;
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


void MixerRoute::prepareCompensation(f_cnt_t delaySamples, f_cnt_t frames)
{
	m_compensation.prepare(delaySamples, m_from->channelLayout(), frames);
}


void MixerRoute::updateName()
{
	m_amount.setDisplayName(
			tr("Amount to send from channel %1 to channel %2").arg(m_from->index()).arg(m_to->index()));
}


MixerChannel::MixerChannel( int idx, Model * _parent ) :
	m_fxChain( nullptr ),
	m_stillRunning( false ),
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
	m_channelIndex(idx),
	m_layoutJournal(this)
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
	markWorkingEntityDirty(QStringLiteral("mixerchannel:%1").arg(index()));
}




void MixerChannel::checkpointLayout()
{
	m_layoutJournal.addJournalCheckPoint();
	markWorkingEntityDirty(QStringLiteral("mixerchannel:%1").arg(index()));
}


void MixerChannel::LayoutJournal::saveSettings(QDomDocument& /*doc*/, QDomElement& parent)
{
	parent.setAttribute(QStringLiteral("num"), m_channel->index());
	parent.setAttribute(QStringLiteral("layout"), m_channel->channelLayout().toString());
}


void MixerChannel::LayoutJournal::loadSettings(const QDomElement& elem)
{
	if (elem.hasAttribute(QStringLiteral("layout")))
	{
		m_channel->setChannelLayout(AudioChannelLayout::fromString(
			elem.attribute(QStringLiteral("layout")), DEFAULT_CHANNELS));
	}
}


void Mixer::checkpointHrtf()
{
	m_hrtfJournal.addJournalCheckPoint();
	markWorkingEntityDirty(QStringLiteral("mixer:attrs"));
}


void Mixer::HrtfJournal::saveSettings(QDomDocument& /*doc*/, QDomElement& parent)
{
	if (auto* engine = Engine::audioEngine())
	{
		parent.setAttribute(QStringLiteral("enabled"), engine->hrtfEnabled() ? 1 : 0);
	}
}


void Mixer::HrtfJournal::loadSettings(const QDomElement& elem)
{
	if (elem.hasAttribute(QStringLiteral("enabled")) && Engine::audioEngine())
	{
		Engine::audioEngine()->setHrtfEnabled(elem.attribute(QStringLiteral("enabled")).toInt() != 0);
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
	const auto i = m_dependenciesMet.fetch_add(1, std::memory_order_acq_rel) + 1;
	if (i >= m_receives.size() + m_graphDependencyCount
		&& !m_queued.exchange(true, std::memory_order_acq_rel))
	{
		AudioEngineWorkerThread::addJob(this);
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

			const bool mappingOk = !senderRoute->channelMapping().isExplicit()
				|| senderRoute->channelMappingValid();
			const bool senderActive = sender->m_buffer->hasAnySignal() || sender->m_stillRunning;
			if (mappingOk && (senderActive || senderRoute->hasPendingDelay()))
			{
				// An explicit mapping that no longer fits its endpoints is kept on
				// the route and reported through channelMappingError(). It is not
				// replaced by layout conversion here: silently changing what the
				// user asked for would hide the problem.
				auto rawSource = logicalBuffers(*sender->m_buffer, sender->m_channelLayout);
				auto source = senderActive
					? senderRoute->m_compensation.apply(rawSource, true)
					: senderRoute->m_compensation.flushSilence();
				if (source.empty()) { continue; }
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
						addPlanarMapped(mapping, source, destination, v);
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

		m_stillRunning = m_fxChain.processAudioBuffer(*m_buffer, m_channelLayout);
		m_buffer->updateAllSilenceFlags();

		if (auto* mixer = Engine::mixer()) { mixer->processPluginBusOutputs(*this); }

		const float v = m_volumeModel.value();
		for (ch_cnt_t ch = 0; ch < m_channelLayout.channels() && ch < m_peaks.size(); ++ch)
		{
			// This is the peak for the last processed period. The Fader owns
			// peak hold/falloff; retaining a max here made old peaks persist after
			// the GUI consumed them (notably after count-in cues).
			m_peaks[ch] = m_buffer->absPeakValue(ch) * v;
		}
		m_peaksUpdated.store(true, std::memory_order_release);
	}
	else
	{
		// Flush pending receive delay lines while muted so unmuting does not burst stale audio.
		for (MixerRoute* senderRoute : m_receives)
		{
			if (senderRoute->hasPendingDelay()) { senderRoute->m_compensation.flushSilence(); }
		}
		// Sidechains read this channel's processed buffer after it completes.
		// A muted channel must not expose its unprocessed input to them.
		m_buffer->silenceAllChannels();
		std::fill(m_peaks.begin(), m_peaks.end(), 0.f);
		m_peaksUpdated.store(true, std::memory_order_release);
	}

	// Note: downstream dependency notification runs in onProcessingFinished()
	// after ThreadableJob::ProcessingState::Done is published.
}

void MixerChannel::onProcessingFinished()
{
	processed();
}



Mixer::Mixer() :
	Model( nullptr ),
	JournallingObject(),
	m_mixerChannels(),
	m_lastSoloed(-1)
{
	qRegisterMetaType<mxm::f_cnt_t>("mxm::f_cnt_t");
	// create master channel
	createChannel();
	if (auto* audioEngine = Engine::audioEngine())
	{
		connect(audioEngine, &AudioEngine::sampleRateChanged, this, &Mixer::recalculateLatency);
	}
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

	// Remove and renumber first: destroying the effect chain refreshes routing
	// and latency, which require channel indices to match the vector.
	m_mixerChannels.erase(m_mixerChannels.begin() + index);

	for (auto i = static_cast<std::size_t>(index); i < m_mixerChannels.size(); ++i)
	{
		validateChannelName( i, i + 1 );

		// set correct channel index
		m_mixerChannels[i]->setIndex(i);
	}
	delete ch;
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

	const auto addChain = [&hosts](EffectChain* chain, mix_ch_t hostChannel,
		MixerChannel* hostChannelNode, AudioBusHandle* hostBusNode)
	{
		if (!chain) { return; }
		for (Effect* effect : chain->effects())
		{
			if (!effect || !effect->pluginBridge()) { continue; }
			hosts.push_back({effect, effect->displayName(), hostChannelNode, hostBusNode,
				hostChannel, chain, effect->pluginBridge(), &effect->pluginBusRoutes()});
		}
	};

	for (int channel = 0; channel < numChannels(); ++channel)
	{
		auto* mixerChannel = m_mixerChannels[channel];
		addChain(&mixerChannel->m_fxChain,
			static_cast<mix_ch_t>(channel), mixerChannel, nullptr);
	}

	const auto addTrack = [&addChain, &hosts](Track* track)
	{
		if (!track || track->isBeingDestroyed()) { return; }
		if (auto* instrumentTrack = dynamic_cast<InstrumentTrack*>(track))
		{
			auto* bus = instrumentTrack->audioBusHandle();
			addChain(bus->effects(), bus->nextMixerChannel(), nullptr, bus);
			if (auto* instrument = instrumentTrack->instrument())
			{
				if (auto* bridge = instrument->pluginBridge())
				{
					hosts.push_back({instrument, instrument->displayName(),
						nullptr, bus, bus->nextMixerChannel(), nullptr, bridge,
						&instrument->pluginBusRoutes()});
				}
			}
		}
		else if (auto* sampleTrack = dynamic_cast<SampleTrack*>(track))
		{
			auto* bus = sampleTrack->audioBusHandle();
			addChain(bus->effects(), bus->nextMixerChannel(), nullptr, bus);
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


auto Mixer::buildRoutingGraph(bool includePluginRoutes, const void* excludedOwner,
	bridge::BusDirection excludedDirection, const QString& excludedBus) const -> RoutingGraph
{
	RoutingGraph graph;
	const auto* engine = Engine::audioEngine();
	const auto buses = engine ? engine->audioBusHandles() : std::vector<AudioBusHandle*>{};
	static const std::vector<MixerPluginRoute> emptyPluginRoutes{};
	const auto& pluginRoutes = includePluginRoutes ? m_pluginRoutes : emptyPluginRoutes;

	forEachExecutionEdge(buses, m_mixerChannels, m_mixerRoutes, pluginRoutes, nullptr,
		[&](const void* from, const void* to, GraphEdgeKind kind, std::size_t routeIdx)
	{
		if (kind == GraphEdgeKind::PluginInput || kind == GraphEdgeKind::PluginOutput)
		{
			const auto& route = pluginRoutes[routeIdx];
			if (route.owner.data() == excludedOwner
				&& route.assignment.direction == excludedDirection
				&& route.assignment.busId == excludedBus)
			{
				return;
			}
		}
		graph[from].push_back(to);
	});
	return graph;
}


auto Mixer::hasPath(const RoutingGraph& graph, const void* from, const void* to) -> bool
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


auto Mixer::validatePluginBusRoute(const PluginHostRef& host, const PluginBusRoute& route,
	const RoutingGraph& graph, bridge::AudioBusInfo& info) const -> QString
{
	if (!route.loadError.isEmpty()) { return route.loadError; }
	if (route.busId.isEmpty()) { return tr("No plugin bus is selected."); }
	if (!std::isfinite(route.amount)) { return tr("The route amount is not finite."); }
	if (!host.bridge) { return tr("The plugin audio buses are not available."); }
	if (!host.bridge->audioBusInfoById(route.direction, route.busId, info)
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
			&& host.owner && host.owner->allowsMainInputRoute();
		if (!assignableMainInput)
		{
			return route.direction == bridge::BusDirection::Input
				? tr("The main input is already fed by the hosting signal; choose an auxiliary input bus.")
				: tr("The main output is already routed to the hosting channel; choose an auxiliary output bus.");
		}
	}
	if (route.channel >= numChannels()) { return tr("The mixer channel does not exist."); }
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
	if (route.direction == bridge::BusDirection::Output)
	{
		if (host.hostChannel >= numChannels())
		{
			return tr("The hosting mixer channel is not available.");
		}
		if (host.hostChannelNode != nullptr && route.channel == host.hostChannel)
		{
			return tr("An auxiliary output cannot be routed back to its hosting channel.");
		}
		if (hasPath(graph, channel, host.hostNode()))
		{
			return tr("This auxiliary output route would create a feedback loop.");
		}
		return {};
	}

	if (hasPath(graph, host.hostNode(), channel))
	{
		return tr("This sidechain route would create a feedback loop.");
	}
	return {};
}


auto Mixer::pluginBusRouteError(const Plugin* owner, const PluginBusRoute& route) const -> QString
{
	if (!owner) { return tr("The plugin host is not available."); }

	const auto hosts = collectPluginHosts();
	const PluginHostRef* host = nullptr;
	for (const auto& candidate : hosts)
	{
		if (candidate.owner == owner) { host = &candidate; break; }
	}
	if (!host) { return tr("The plugin audio buses are not available."); }

	bridge::AudioBusInfo info;
	const auto graph = buildRoutingGraph(true, owner, route.direction, route.busId);
	return validatePluginBusRoute(*host, route, graph, info);
}


void Mixer::requestLatencyRecalculation()
{
	m_latencyDirty.store(true, std::memory_order_release);
	// Never allocate, lock, or post Qt events from the audio render callback.
	if (AudioEngine::isRenderingThread()) { return; }
	if (QThread::currentThread() == thread())
	{
		serviceLatencyChanges();
		return;
	}
	if (!m_latencyServiceQueued.exchange(true, std::memory_order_acq_rel))
	{
		QPointer<Mixer> self(this);
		QMetaObject::invokeMethod(this, [self]()
		{
			if (self)
			{
				self->m_latencyServiceQueued.store(false, std::memory_order_release);
				self->serviceLatencyChanges();
			}
		}, Qt::QueuedConnection);
	}
}


bool Mixer::serviceLatencyChanges()
{
	if (AudioEngine::isRenderingThread()) { return false; }
	if (!m_latencyDirty.exchange(false, std::memory_order_acq_rel)) { return false; }
	recalculateLatency();
	return true;
}


void Mixer::recalculateLatency()
{
	if (AudioEngine::isRenderingThread())
	{
		m_latencyDirty.store(true, std::memory_order_release);
		return;
	}
	std::optional<AudioEngine::RequestChangesGuard> guard;
	if (auto* audioEngine = Engine::audioEngine())
	{
		guard.emplace(audioEngine->requestChangesGuard());
	}
	m_latencyDirty.store(false, std::memory_order_release);
	recalculateLatencyLocked();
}


void Mixer::recalculateLatencyLocked()
{
	// Sync pending latency refreshes on live bridges under requestChangesGuard().
	for (const auto& host : collectPluginHosts())
	{
		if (host.bridge) { host.bridge->syncLatencyOnModelThread(); }
	}

	auto* audioEngine = Engine::audioEngine();
	const f_cnt_t fpp = audioEngine ? audioEngine->framesPerPeriod() : DEFAULT_BUFFER_SIZE;
	const auto buses = audioEngine ? audioEngine->audioBusHandles() : std::vector<AudioBusHandle*>{};
	const std::size_t busCount = buses.size();
	const std::size_t channelCount = m_mixerChannels.size();
	const std::size_t nodeCount = busCount + channelCount;

	// Compact node index: [0, busCount) = buses, [busCount, nodeCount) = mixer channels.
	std::unordered_map<const void*, std::size_t> nodeIndex;
	nodeIndex.reserve(nodeCount);
	std::vector<f_cnt_t> busInstLat(busCount, 0);
	std::vector<f_cnt_t> busFxLat(busCount, 0);
	std::vector<f_cnt_t> busInstArr(busCount, 0);
	std::vector<f_cnt_t> busFxArr(busCount, 0);
	std::vector<f_cnt_t> chFxLat(channelCount, 0);
	std::vector<f_cnt_t> chArr(channelCount, 0);

	for (std::size_t b = 0; b < busCount; ++b)
	{
		if (!buses[b]) { continue; }
		nodeIndex[buses[b]] = b;
		if (auto* fx = buses[b]->effects())
		{
			fx->prepareLatencyCompensation(buses[b]->channelLayout());
			busFxLat[b] = fx->latencySamples();
		}
	}
	for (std::size_t c = 0; c < channelCount; ++c)
	{
		nodeIndex[m_mixerChannels[c]] = busCount + c;
		m_mixerChannels[c]->m_fxChain.prepareLatencyCompensation(m_mixerChannels[c]->channelLayout());
		chFxLat[c] = m_mixerChannels[c]->m_fxChain.latencySamples();
	}

	const auto collectTrackInstLatency = [&](Track* track)
	{
		if (!track || track->isBeingDestroyed() || track->type() != Track::Type::Instrument) { return; }
		auto* instTrack = static_cast<InstrumentTrack*>(track);
		if (auto* inst = instTrack->instrument())
		{
			if (const auto it = nodeIndex.find(instTrack->audioBusHandle());
				it != nodeIndex.end() && it->second < busCount)
			{
				busInstLat[it->second] = inst->latencySamples();
			}
		}
	};
	if (Engine::getSong())
	{
		for (Track* track : Engine::getSong()->tracks()) { collectTrackInstLatency(track); }
	}
	if (Engine::patternStore())
	{
		for (Track* track : Engine::patternStore()->tracks()) { collectTrackInstLatency(track); }
	}

	// Build indexed adjacency, reverse adjacency, outgoing plugin-route index,
	// and the precompiled RT execution snapshot in one pass over the topology.
	std::vector<std::vector<std::size_t>> adj(nodeCount);
	std::vector<std::vector<std::size_t>> revAdj(nodeCount);
	std::vector<std::vector<std::size_t>> outPluginRoutes(nodeCount);
	std::vector<std::size_t> inDegree(nodeCount, 0);

	CompiledTopology compiled;
	compiled.channels.resize(channelCount);
	compiled.buses.resize(busCount);
	for (std::size_t b = 0; b < busCount; ++b)
	{
		compiled.buses[b].bus = buses[b];
		if (buses[b]) { buses[b]->setTopologyIndex(b); }
	}

	forEachExecutionEdge(buses, m_mixerChannels, m_mixerRoutes, m_pluginRoutes, &nodeIndex,
		[&](const void* from, const void* to, GraphEdgeKind kind, std::size_t routeIdx)
	{
		const auto fromIt = nodeIndex.find(from);
		const auto toIt = nodeIndex.find(to);
		if (fromIt == nodeIndex.end() || toIt == nodeIndex.end() || fromIt->second == toIt->second)
		{
			return;
		}
		const std::size_t u = fromIt->second;
		const std::size_t v = toIt->second;
		adj[u].push_back(v);
		revAdj[v].push_back(u);
		++inDegree[v];

		if (kind == GraphEdgeKind::PluginInput)
		{
			outPluginRoutes[u].push_back(routeIdx);
			const std::size_t srcCh = u - busCount;
			if (v < busCount)
			{
				compiled.channels[srcCh].pluginOutBuses.push_back(buses[v]);
				++compiled.buses[v].pluginDeps;
			}
			else
			{
				compiled.channels[srcCh].pluginOutChannels.push_back(m_mixerChannels[v - busCount]);
				++compiled.channels[v - busCount].pluginDeps;
			}
		}
		else if (kind == GraphEdgeKind::PluginOutput)
		{
			outPluginRoutes[u].push_back(routeIdx);
			const std::size_t dstCh = v - busCount;
			++compiled.channels[dstCh].pluginDeps;
			if (u < busCount)
			{
				compiled.buses[u].auxOutChannels.push_back(m_mixerChannels[dstCh]);
				compiled.buses[u].auxOutputRoutes.push_back(routeIdx);
			}
			else
			{
				compiled.channels[u - busCount].pluginOutChannels.push_back(m_mixerChannels[dstCh]);
				compiled.channels[u - busCount].auxOutputRoutes.push_back(routeIdx);
			}
		}
	});
	m_topology = std::move(compiled);

	// Kahn's topological sort in O(V + E).
	std::vector<std::size_t> topoOrder;
	topoOrder.reserve(nodeCount);
	for (std::size_t i = 0; i < nodeCount; ++i)
	{
		if (inDegree[i] == 0) { topoOrder.push_back(i); }
	}
	for (std::size_t head = 0; head < topoOrder.size(); ++head)
	{
		for (const std::size_t v : adj[topoOrder[head]])
		{
			if (--inDegree[v] == 0) { topoOrder.push_back(v); }
		}
	}

	const auto pluginOutputTime = [&](const MixerPluginRoute& route) -> f_cnt_t
	{
		if (route.hostChannel)
		{
			return chArr[static_cast<std::size_t>(route.hostChannel->index())]
				+ effectRoutePrefix(route, true);
		}
		if (const auto it = nodeIndex.find(route.hostBus); it != nodeIndex.end() && it->second < busCount)
		{
			return route.effect
				? (busFxArr[it->second] + effectRoutePrefix(route, true))
				: (busInstArr[it->second] + busInstLat[it->second]);
		}
		return 0;
	};

	// Push arrival times forward along outgoing edges in topological order (O(V + E)).
	for (const std::size_t u : topoOrder)
	{
		if (u < busCount)
		{
			AudioBusHandle* bus = buses[u];
			if (!bus) { continue; }
			busFxArr[u] = std::max(busFxArr[u], busInstArr[u] + busInstLat[u]);
			if (bus->nextMixerChannel() < channelCount)
			{
				auto& dst = chArr[bus->nextMixerChannel()];
				dst = std::max(dst, busFxArr[u] + busFxLat[u]);
			}
			for (const std::size_t routeIdx : outPluginRoutes[u])
			{
				const MixerPluginRoute& route = m_pluginRoutes[routeIdx];
				auto& dst = chArr[route.assignment.channel];
				dst = std::max(dst, pluginOutputTime(route));
			}
		}
		else
		{
			const std::size_t c = u - busCount;
			const f_cnt_t chOut = chArr[c] + chFxLat[c];
			for (const MixerRoute* send : m_mixerChannels[c]->m_sends)
			{
				auto& dst = chArr[static_cast<std::size_t>(send->receiver()->index())];
				dst = std::max(dst, chOut);
			}
			for (const std::size_t routeIdx : outPluginRoutes[u])
			{
				const MixerPluginRoute& route = m_pluginRoutes[routeIdx];
				if (route.assignment.direction == bridge::BusDirection::Input)
				{
					const f_cnt_t prefix = effectRoutePrefix(route, false);
					const f_cnt_t needed = chOut > prefix ? chOut - prefix : 0;
					if (route.hostChannel)
					{
						auto& dst = chArr[static_cast<std::size_t>(route.hostChannel->index())];
						dst = std::max(dst, needed);
					}
					else if (const auto it = nodeIndex.find(route.hostBus);
						it != nodeIndex.end() && it->second < busCount)
					{
						auto& dst = route.effect ? busFxArr[it->second] : busInstArr[it->second];
						dst = std::max(dst, route.effect ? needed : chOut);
					}
				}
				else
				{
					auto& dst = chArr[route.assignment.channel];
					dst = std::max(dst, pluginOutputTime(route));
				}
			}
		}
	}

	// Prepare delay compensators for buses, mixer sends, and plugin bus routes.
	for (std::size_t b = 0; b < busCount; ++b)
	{
		AudioBusHandle* bus = buses[b];
		if (!bus) { continue; }
		const f_cnt_t instOut = busInstArr[b] + busInstLat[b];
		const f_cnt_t inDelay = busFxArr[b] > instOut ? busFxArr[b] - instOut : 0;
		const f_cnt_t outTime = busFxArr[b] + busFxLat[b];
		f_cnt_t outDelay = 0;
		if (bus->nextMixerChannel() < channelCount)
		{
			const f_cnt_t dstArr = chArr[bus->nextMixerChannel()];
			outDelay = dstArr > outTime ? dstArr - outTime : 0;
		}
		bus->prepareLatencyCompensation(inDelay, outDelay);
	}

	for (MixerRoute* route : m_mixerRoutes)
	{
		const auto srcIdx = static_cast<std::size_t>(route->sender()->index());
		const auto dstIdx = static_cast<std::size_t>(route->receiver()->index());
		const f_cnt_t srcTime = chArr[srcIdx] + chFxLat[srcIdx];
		const f_cnt_t dstTime = chArr[dstIdx];
		route->prepareCompensation(dstTime > srcTime ? dstTime - srcTime : 0, fpp);
	}

	for (MixerPluginRoute& route : m_pluginRoutes)
	{
		if (!route.valid() || route.assignment.channel >= channelCount)
		{
			route.compensation.prepare(0, {}, 0);
			continue;
		}
		if (route.assignment.direction == bridge::BusDirection::Input)
		{
			const auto srcIdx = static_cast<std::size_t>(route.assignment.channel);
			const f_cnt_t srcTime = chArr[srcIdx] + chFxLat[srcIdx];
			f_cnt_t targetTime = srcTime;
			if (route.hostChannel)
			{
				targetTime = chArr[static_cast<std::size_t>(route.hostChannel->index())]
					+ effectRoutePrefix(route, false);
			}
			else if (const auto it = nodeIndex.find(route.hostBus);
				it != nodeIndex.end() && it->second < busCount)
			{
				targetTime = route.effect
					? (busFxArr[it->second] + effectRoutePrefix(route, false))
					: busInstArr[it->second];
			}
			route.compensation.prepare(targetTime > srcTime ? targetTime - srcTime : 0,
				m_mixerChannels[srcIdx]->channelLayout(), fpp);
		}
		else
		{
			const f_cnt_t srcTime = pluginOutputTime(route);
			const f_cnt_t dstTime = chArr[route.assignment.channel];
			route.compensation.prepare(dstTime > srcTime ? dstTime - srcTime : 0,
				route.assignment.busLayout, fpp);
		}
	}

	// Backward reachability from Master for pathLatencyToMaster().
	std::vector<bool> reachesMaster(nodeCount, false);
	if (channelCount > 0)
	{
		const std::size_t masterNode = busCount;
		std::vector<std::size_t> pending{masterNode};
		reachesMaster[masterNode] = true;
		while (!pending.empty())
		{
			const std::size_t current = pending.back();
			pending.pop_back();
			for (const std::size_t prev : revAdj[current])
			{
				if (!reachesMaster[prev])
				{
					reachesMaster[prev] = true;
					pending.push_back(prev);
				}
			}
		}
	}

	// Publish single sample-based latency view.
	const f_cnt_t masterTotal = channelCount > 0 ? (chArr[0] + chFxLat[0]) : 0;
	m_channelArrivalLatency = std::move(chArr);
	m_channelOutputLatency.resize(channelCount);
	for (std::size_t c = 0; c < channelCount; ++c)
	{
		m_channelOutputLatency[c] = m_channelArrivalLatency[c] + chFxLat[c];
	}
	m_busOutputLatency.clear();
	m_busPathLatency.clear();
	for (std::size_t b = 0; b < busCount; ++b)
	{
		if (!buses[b]) { continue; }
		const f_cnt_t outTime = busFxArr[b] + busFxLat[b];
		m_busOutputLatency[buses[b]] = outTime;
		const f_cnt_t base = busInstArr[b];
		m_busPathLatency[buses[b]] = reachesMaster[b]
			? (masterTotal > base ? masterTotal - base : 0)
			: (outTime > base ? outTime - base : 0);
	}

	const f_cnt_t previousTotal = m_totalLatencySamples.exchange(masterTotal, std::memory_order_release);
	if (previousTotal != masterTotal)
	{
		emit latencyChanged(masterTotal);
	}
}


void Mixer::resetDelayLines()
{
	if (auto* audioEngine = Engine::audioEngine())
	{
		for (AudioBusHandle* bus : audioEngine->audioBusHandles())
		{
			if (!bus) { continue; }
			bus->resetLatencyCompensation();
			if (auto* fx = bus->effects()) { fx->resetLatencyCompensation(); }
		}
	}
	for (MixerChannel* channel : m_mixerChannels)
	{
		channel->m_fxChain.resetLatencyCompensation();
	}
	for (MixerRoute* route : m_mixerRoutes)
	{
		route->resetCompensation();
	}
	for (MixerPluginRoute& route : m_pluginRoutes)
	{
		route.compensation.reset();
	}
}


auto Mixer::channelLatencySamples(mix_ch_t channel) const -> f_cnt_t
{
	return channel < m_channelOutputLatency.size() ? m_channelOutputLatency[channel] : 0;
}


auto Mixer::channelCompensationSamples(mix_ch_t channel) const -> f_cnt_t
{
	return channel < m_channelArrivalLatency.size() ? m_channelArrivalLatency[channel] : 0;
}


auto Mixer::busLatencySamples(const AudioBusHandle* bus) const -> f_cnt_t
{
	const auto it = m_busOutputLatency.find(bus);
	return it != m_busOutputLatency.end() ? it->second : 0;
}


auto Mixer::busCompensationSamples(const AudioBusHandle* bus) const -> f_cnt_t
{
	return bus ? (bus->inputCompensationSamples() + bus->outputCompensationSamples()) : 0;
}


auto Mixer::pathLatencyToMaster(const AudioBusHandle* bus) const -> f_cnt_t
{
	const auto it = m_busPathLatency.find(bus);
	return it != m_busPathLatency.end() ? it->second : totalLatencySamples();
}


auto Mixer::sendCompensationSamples(mix_ch_t fromChannel, mix_ch_t toChannel) const -> f_cnt_t
{
	const auto* route = channelSendRoute(fromChannel, toChannel);
	return route ? route->compensationSamples() : 0;
}


void Mixer::refreshPluginBusRoutes()
{
	std::optional<AudioEngine::RequestChangesGuard> guard;
	if (auto* audioEngine = Engine::audioEngine())
	{
		guard.emplace(audioEngine->requestChangesGuard());
	}
	const auto hosts = collectPluginHosts();

	// Base topology: track buses + mixer sends via the shared edge enumerator.
	// Plugin bus edges are added incrementally so invalid/cyclic saved
	// assignments never enter the execution graph.
	auto graph = buildRoutingGraph(false);

	auto previousRoutes = std::move(m_pluginRoutes);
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
			prepared.effect = dynamic_cast<Effect*>(host.owner);
			prepared.bridge = host.bridge;
			prepared.hostChannel = host.hostChannelNode;
			prepared.hostBus = host.hostBusNode;

			bridge::AudioBusInfo info;
			const QString error = validatePluginBusRoute(host, assignment, graph, info);

			if (error.isEmpty())
			{
				assignment.active = true;
				assignment.busIndex = info.index;
				assignment.busLayout = info.layout;
				prepared.lastMixedGeneration = host.bridge->processGeneration();
				for (auto& prev : previousRoutes)
				{
					if (prev.owner.data() == host.owner
						&& prev.assignment.direction == assignment.direction
						&& prev.assignment.busId == assignment.busId)
					{
						prepared.compensation = std::move(prev.compensation);
						break;
					}
				}
				auto* targetChannel = m_mixerChannels[assignment.channel];
				if (assignment.direction == bridge::BusDirection::Input)
				{
					graph[targetChannel].push_back(host.hostNode());
				}
				else
				{
					graph[host.hostNode()].push_back(targetChannel);
				}
			}
			else
			{
				assignment.error = error;
			}
			prepared.assignment = assignment;
			m_pluginRoutes.push_back(std::move(prepared));
		}
	}

	recalculateLatencyLocked();
}


auto Mixer::compiledBus(const AudioBusHandle* bus) const -> const CompiledTopology::BusNode*
{
	if (!bus) { return nullptr; }
	const auto idx = bus->topologyIndex();
	if (idx < m_topology.buses.size() && m_topology.buses[idx].bus == bus)
	{
		return &m_topology.buses[idx];
	}
	return nullptr;
}


void Mixer::processGraph(const std::vector<AudioBusHandle*>& buses,
	const PlayHandleList* playHandles)
{
	AudioEngineWorkerThread::resetJobQueue(
		AudioEngineWorkerThread::JobQueue::OperationMode::Dynamic);

	const std::size_t channelCount = m_mixerChannels.size();
	for (std::size_t c = 0; c < channelCount; ++c)
	{
		auto* channel = m_mixerChannels[c];
		channel->m_dependenciesMet = 0;
		channel->m_queued = false;
		channel->reset();
		channel->m_muted = channel->m_muteModel.value();
		channel->m_graphDependencyCount = c < m_topology.channels.size()
			? m_topology.channels[c].pluginDeps : 0;
	}

	// Track bus main outputs and precompiled plugin-route dependencies are
	// combined here; mixer sends are already counted by channel->m_receives.
	for (auto* bus : buses)
	{
		bus->prepareGraph();
		if (const auto* bNode = compiledBus(bus))
		{
			bus->setGraphDependencyCount(bNode->pluginDeps);
		}
		if (bus->nextMixerChannel() < channelCount)
		{
			++m_mixerChannels[bus->nextMixerChannel()]->m_graphDependencyCount;
		}
	}

	// Phase 1: register play-handle -> owning-bus dependencies before queuing
	// any job so every graphDependencyCount is finalized prior to worker wakeup.
	if (playHandles)
	{
		for (PlayHandle* ph : *playHandles)
		{
			if (!ph || !ph->requiresProcessing()) { continue; }
			ph->reset();
			AudioBusHandle* bus = ph->audioBusHandle();
			if (bus && bus->isActiveInGraph())
			{
				bus->addGraphDependency();
				ph->setGraphNotifyBus(true);
			}
			else
			{
				ph->setGraphNotifyBus(false);
			}
		}
	}

	// Phase 2: enqueue all immediately runnable DAG roots (play handles,
	// dependency-free buses, and dependency-free mixer channels).
	if (playHandles)
	{
		for (PlayHandle* ph : *playHandles)
		{
			if (ph && ph->requiresProcessing())
			{
				AudioEngineWorkerThread::addJob(ph);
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

	for (auto* bus : buses)
	{
		bus->setActiveInGraph(false);
	}
}


void Mixer::processPluginBusOutputRoutes(const std::vector<std::size_t>& routeIndices)
{
	for (const std::size_t idx : routeIndices)
	{
		if (idx >= m_pluginRoutes.size()) { continue; }
		MixerPluginRoute& route = m_pluginRoutes[idx];
		if (!route.valid() || !route.owner || !route.bridge
			|| route.assignment.direction != bridge::BusDirection::Output)
		{
			continue;
		}

		const bool active = (!route.chain || route.chain->isEnabled())
			&& (!route.effect || route.effect->isProcessingAudio());
		const auto generation = route.bridge->processGeneration();
		if (active && generation > route.lastMixedGeneration)
		{
			route.lastMixedGeneration = generation;
			const auto output = route.bridge->audioOutputBus(route.assignment.busIndex);
			if (!output.empty())
			{
				const auto compensated = route.compensation.apply(output, true);
				mixToChannel(compensated, route.assignment.busLayout, route.assignment.channel,
					route.assignment.mapping, route.assignment.amount);
				continue;
			}
		}

		if (route.compensation.hasPendingAudio())
		{
			const auto flushed = route.compensation.flushSilence();
			if (!flushed.empty())
			{
				mixToChannel(flushed, route.assignment.busLayout, route.assignment.channel,
					route.assignment.mapping, route.assignment.amount);
			}
		}
	}
}


void Mixer::processPluginBusOutputs(AudioBusHandle& bus)
{
	if (const auto* bNode = compiledBus(&bus))
	{
		if (!bNode->auxOutputRoutes.empty())
		{
			processPluginBusOutputRoutes(bNode->auxOutputRoutes);
		}
	}
}


void Mixer::processPluginBusOutputs(MixerChannel& channel)
{
	const auto idx = static_cast<std::size_t>(channel.index());
	if (idx < m_topology.channels.size() && !m_topology.channels[idx].auxOutputRoutes.empty())
	{
		processPluginBusOutputRoutes(m_topology.channels[idx].auxOutputRoutes);
	}
}


void Mixer::processedBus(AudioBusHandle& bus)
{
	if (bus.nextMixerChannel() < m_mixerChannels.size())
	{
		m_mixerChannels[bus.nextMixerChannel()]->incrementDeps();
	}
	if (const auto* bNode = compiledBus(&bus))
	{
		for (MixerChannel* dependent : bNode->auxOutChannels)
		{
			dependent->incrementDeps();
		}
	}
}


void Mixer::processedChannel(MixerChannel& channel)
{
	for (const MixerRoute* send : channel.m_sends)
	{
		send->receiver()->incrementDeps();
	}
	const auto idx = static_cast<std::size_t>(channel.index());
	if (idx < m_topology.channels.size())
	{
		const auto& cNode = m_topology.channels[idx];
		for (MixerChannel* dependent : cNode.pluginOutChannels)
		{
			dependent->incrementDeps();
		}
		for (AudioBusHandle* dependentBus : cNode.pluginOutBuses)
		{
			dependentBus->incrementGraphDependencies();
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
		addPlanarMapped(mapping, source, destination, amount);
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


auto Mixer::channelBufferForPluginInput(const Plugin* owner, const PluginBusRoute& route,
	AudioChannelLayout& layout) -> PlanarBufferView<const float>
{
	const auto raw = channelBuffer(route.channel, layout);
	if (raw.empty() || !owner) { return raw; }

	for (MixerPluginRoute& prepared : m_pluginRoutes)
	{
		if (!prepared.valid() || prepared.owner.data() != owner) { continue; }
		if (prepared.assignment.direction != bridge::BusDirection::Input
			|| prepared.assignment.busId != route.busId
			|| prepared.assignment.channel != route.channel)
		{
			continue;
		}
		if (prepared.compensation.delaySamples() == 0) { return raw; }
		auto* srcCh = m_mixerChannels[route.channel];
		const bool hasSignal = srcCh->m_buffer->hasAnySignal() || srcCh->m_stillRunning;
		return hasSignal
			? prepared.compensation.apply(raw, true)
			: prepared.compensation.flushSilence();
	}
	return raw;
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
	resetDelayLines();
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

static QDomElement saveMixerChannelElement(QDomDocument& doc, MixerChannel* ch, int channelIndex)
{
	QDomElement mixch = doc.createElement(QStringLiteral("mixerchannel"));

	ch->m_fxChain.saveState(doc, mixch);
	ch->m_volumeModel.saveSettings(doc, mixch, "volume");
	ch->m_muteModel.saveSettings(doc, mixch, "muted");
	ch->m_soloModel.saveSettings(doc, mixch, "soloed");
	mixch.setAttribute("num", channelIndex);
	mixch.setAttribute("name", ch->m_name);
	mixch.setAttribute("channel_layout", ch->channelLayout().toString());
	if (const auto& color = ch->color()) { mixch.setAttribute("color", color->name()); }

	// add the channel sends
	for (const auto& send : ch->m_sends)
	{
		QDomElement sendsDom = doc.createElement(QStringLiteral("send"));
		mixch.appendChild(sendsDom);

		sendsDom.setAttribute("channel", send->receiverIndex());
		send->amount()->saveSettings(doc, sendsDom, "amount");
		saveChannelMapping(doc, sendsDom, send->channelMapping());
	}

	return mixch;
}

bool serializeMixerChannelEntity(int channelIndex, QByteArray* out)
{
	Mixer* mixer = Engine::mixer();
	if (!mixer || !out || channelIndex < 0 || channelIndex > mixer->numChannels())
	{
		return false;
	}
	MixerChannel* ch = mixer->mixerChannel(channelIndex);
	if (!ch)
	{
		return false;
	}
	QDomDocument doc;
	const QDomElement el = saveMixerChannelElement(doc, ch, channelIndex);
	doc.appendChild(el);
	QString xml;
	QTextStream stream(&xml);
	el.save(stream, 0);
	*out = xml.toUtf8();
	return !out->isEmpty();
}

void Mixer::saveSettings( QDomDocument & _doc, QDomElement & _this )
{
	if (auto* engine = Engine::audioEngine())
	{
		_this.setAttribute(QStringLiteral("hrtf"), engine->hrtfEnabled() ? 1 : 0);
	}
	// save channels
	for (auto i = std::size_t{0}; i < m_mixerChannels.size(); ++i)
	{
		QDomElement mixch = saveMixerChannelElement(_doc, m_mixerChannels[i], static_cast<int>(i));
		_this.appendChild(mixch);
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

	if (_this.hasAttribute(QStringLiteral("hrtf")) && Engine::audioEngine())
	{
		Engine::audioEngine()->setHrtfEnabled(_this.attribute(QStringLiteral("hrtf")).toInt() != 0);
	}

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
		if (!route.valid()) { continue; }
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
