/*
 * Mixer.h - effect-mixer for MXM
 *
 * Copyright (c) 2008-2014 Tobias Doerffel <tobydox/at/users.sourceforge.net>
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

#ifndef MXM_MIXER_H
#define MXM_MIXER_H

#include "AudioBuffer.h"
#include "AudioChannelLayout.h"
#include "AudioChannelMapping.h"
#include "AudioDelayLine.h"
#include "ComboBoxModel.h"
#include "EffectChain.h"
#include "JournallingObject.h"
#include "Model.h"
#include "PlayHandle.h"
#include "PluginBusRouting.h"
#include "ThreadableJob.h"

#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <unordered_map>
#include <vector>
#include <QColor>
#include <QPointer>
#include <QString>

namespace mxm
{

class Effect;
class Plugin;
class AudioBusHandle;
class MixerChannel;
class MxmPluginBridge;
class MixerRoute;
using MixerRouteVector = std::vector<MixerRoute*>;

/**
 * @brief One prepared plugin bus routing edge owned by the mixer graph.
 *
 * The persistent user assignment lives on the plugin host. This runtime copy
 * is the single execution snapshot consumed by scheduling and audio processing.
 * It is rebuilt on the model thread whenever topology changes, so audio code
 * never resolves bus ids or validates mappings.
 */
struct MixerPluginRoute
{
	QPointer<Plugin> owner;
	QPointer<EffectChain> chain;
	Effect* effect = nullptr;
	MxmPluginBridge* bridge = nullptr;
	//! Hosting node: either a mixer channel (mixer effects) or a track audio bus.
	MixerChannel* hostChannel = nullptr;
	AudioBusHandle* hostBus = nullptr;
	PluginBusRoute assignment;
	AudioDelayCompensator compensation;
	quint64 lastMixedGeneration = 0;

	const void* hostNode() const
	{
		return hostChannel ? static_cast<const void*>(hostChannel)
		                   : static_cast<const void*>(hostBus);
	}
	bool valid() const { return assignment.active; }
};

class MixerChannel : public ThreadableJob
{
public:
	MixerChannel(int idx, Model* _parent);
	virtual ~MixerChannel();

	EffectChain m_fxChain;

	// set to true if any effect in the channel is enabled and running
	bool m_stillRunning;

	std::unique_ptr<AudioBuffer> m_buffer;
	AudioChannelLayout m_channelLayout;
	ComboBoxModel m_channelLayoutModel;
	//! Layouts offered by m_channelLayoutModel, including loaded custom layouts.
	std::vector<AudioChannelLayout> m_layoutChoices;
	//! Peak level for every logical channel, indexed by speaker channel.
	std::vector<float> m_peaks;
	std::atomic<bool> m_peaksUpdated{false};
	bool m_muteBeforeSolo;
	BoolModel m_muteModel;
	BoolModel m_soloModel;
	FloatModel m_volumeModel;
	QString m_name;
	QMutex m_lock;
	std::atomic<bool> m_queued{false}; // are we queued up for rendering yet?
	bool m_muted; // are we muted? updated per period so we don't have to call m_muteModel.value() twice

	// pointers to other channels that this one sends to
	MixerRouteVector m_sends;

	// pointers to other channels that send to this one
	MixerRouteVector m_receives;

	//! Additional graph dependencies beyond m_receives (buses, plugin routes).
	std::size_t m_graphDependencyCount = 0;

	int index() const { return m_channelIndex; }
	void setIndex(int index) { m_channelIndex = index; }

	bool isMaster() { return m_channelIndex == 0; }

	//! @returns the layout of this mixer channel's internal bus.
	auto channelLayout() const -> const AudioChannelLayout& { return m_channelLayout; }

	/**
	 * @brief Replaces the channel layout and reallocates the channel buffer.
	 *
	 * Sends and receives are converted by speaker role during mixing. Changing
	 * the master layout also reallocates the engine's master render buffers.
	 */
	void setChannelLayout(const AudioChannelLayout& layout);
	//! Records a lightweight undo checkpoint for this channel's layout without serializing FX plugins.
	void checkpointLayout();

	//! @returns the peak of a logical channel during the last processed period.
	auto peak(ch_cnt_t channel) const -> float
	{
		return channel < m_peaks.size() ? m_peaks[channel] : 0.f;
	}
	//! @returns true once per rendered period when fresh peaks are available.
	auto takePeaksUpdated() -> bool
	{
		return m_peaksUpdated.exchange(false, std::memory_order_acq_rel);
	}

	bool requiresProcessing() const override { return true; }
	void unmuteForSolo();
	void unmuteSenderForSolo();
	void unmuteReceiverForSolo();

	auto color() const -> const std::optional<QColor>& { return m_color; }
	void setColor(const std::optional<QColor>& color) { m_color = color; }

	std::atomic_size_t m_dependenciesMet;
	void incrementDeps();
	void processed();

private:
	class LayoutJournal : public JournallingObject
	{
	public:
		explicit LayoutJournal(MixerChannel* channel) : m_channel(channel) {}
		void saveSettings(QDomDocument& doc, QDomElement& parent) override;
		void loadSettings(const QDomElement& elem) override;
		QString nodeName() const override { return QStringLiteral("channellayout"); }

	private:
		MixerChannel* m_channel;
	};

	void doProcessing() override;
	void onProcessingFinished() override;
	int m_channelIndex;
	std::optional<QColor> m_color;
	LayoutJournal m_layoutJournal;
};

class MixerRoute : public QObject
{
	Q_OBJECT
public:
	MixerRoute(MixerChannel* from, MixerChannel* to, float amount,
		AudioChannelMapping mapping = {});
	~MixerRoute() override = default;

	mix_ch_t senderIndex() const
	{
		return m_from->index();
	}

	mix_ch_t receiverIndex() const
	{
		return m_to->index();
	}

	FloatModel * amount()
	{
		return &m_amount;
	}

	MixerChannel * sender() const
	{
		return m_from;
	}

	MixerChannel * receiver() const
	{
		return m_to;
	}

	//! Explicit channel mapping, or automatic speaker-aware layout conversion.
	auto channelMapping() const -> const AudioChannelMapping& { return m_channelMapping; }

	//! True if the explicit mapping fits the current endpoint layouts.
	auto channelMappingValid() const -> bool { return m_channelMappingError.isEmpty(); }

	//! Empty when valid; otherwise a user-facing explanation. An invalid explicit
	//! mapping is never replaced by a different mapping or applied silently.
	auto channelMappingError() const -> const QString& { return m_channelMappingError; }

	/**
	 * @brief Replaces this route's channel mapping.
	 *
	 * Safe to call from the model thread; the audio engine is paused for the
	 * mapping swap. Invalid mappings are rejected without changing the route.
	 * An automatic mapping (the default) always validates.
	 */
	auto setChannelMapping(const AudioChannelMapping& mapping) -> bool;

	//! Compensation delay in samples applied to this send by PDC.
	auto compensationSamples() const -> f_cnt_t { return m_compensation.delaySamples(); }
	auto hasPendingDelay() const -> bool { return m_compensation.hasPendingAudio(); }

	void updateName();

signals:
	//! The mapping, or its validity against the endpoint layouts, changed.
	void channelMappingChanged();

private:
	friend class Mixer;
	friend class MixerChannel;

	void prepareCompensation(f_cnt_t delaySamples, f_cnt_t frames);
	void resetCompensation() { m_compensation.reset(); }

	//! Revalidates the stored mapping after an endpoint layout change.
	void prepareChannelMapping();

	//! Restores a persisted mapping, including one that no longer fits its
	//! endpoints. The stored mapping is kept so the error can be reported and
	//! repaired; the route contributes no audio until it is valid again.
	void restoreChannelMapping(const AudioChannelMapping& mapping);

	MixerChannel * m_from;
	MixerChannel * m_to;
	FloatModel m_amount;
	AudioChannelMapping m_channelMapping;
	QString m_channelMappingError;
	AudioDelayCompensator m_compensation;
};


class MXM_EXPORT Mixer : public Model, public JournallingObject
{
	Q_OBJECT
public:
	Mixer();
	~Mixer() override;

	void mixToChannel(const AudioBuffer& buffer, const AudioChannelLayout& layout, mix_ch_t dest);
	//! Mixes a planar source into a channel with explicit mapping and gain.
	void mixToChannel(PlanarBufferView<const float> source,
		const AudioChannelLayout& sourceLayout, mix_ch_t dest,
		const AudioChannelMapping& mapping = {}, float amount = 1.0f);
	//! @returns the current processed block of a channel.
	auto channelBuffer(mix_ch_t channel,
		AudioChannelLayout& layout) const -> PlanarBufferView<const float>;
	//! @returns the compensated buffer for a plugin input route (audio thread).
	auto channelBufferForPluginInput(const Plugin* owner, const PluginBusRoute& route,
		AudioChannelLayout& layout) -> PlanarBufferView<const float>;

	void prepareMasterMix();

	//! Renders the master bus into @a buffer using the master channel layout.
	void masterMix(AudioBuffer& buffer);

	//! @returns the channel layout of the master bus.
	auto masterLayout() const -> const AudioChannelLayout&
	{
		return m_mixerChannels[0]->channelLayout();
	}

	void saveSettings( QDomDocument & _doc, QDomElement & _parent ) override;
	void loadSettings( const QDomElement & _this ) override;
	//! Records a lightweight undo checkpoint for HRTF monitoring without serializing FX plugins.
	void checkpointHrtf();

	QString nodeName() const override
	{
		return "mixer";
	}

	MixerChannel * mixerChannel( int _ch )
	{
		return m_mixerChannels[_ch];
	}

	// make the output of channel fromChannel go to the input of channel toChannel
	// it is safe to call even if the send already exists. The amount-only
	// overload never changes an existing route's channel mapping.
	MixerRoute * createChannelSend(mix_ch_t fromChannel, mix_ch_t toChannel,
						   float amount = 1.0f);
	MixerRoute * createChannelSend(mix_ch_t fromChannel, mix_ch_t toChannel,
						   float amount, const AudioChannelMapping& mapping);

	//! @returns the send from fromChannel to toChannel, or nullptr.
	auto channelSendRoute(mix_ch_t fromChannel, mix_ch_t toChannel) -> MixerRoute*;
	auto channelSendRoute(mix_ch_t fromChannel, mix_ch_t toChannel) const -> const MixerRoute*;

	//! Sets the mapping of an existing send. @returns false if it does not exist
	//! or the mapping does not fit the endpoint layouts.
	bool setChannelSendMapping(mix_ch_t fromChannel, mix_ch_t toChannel,
		const AudioChannelMapping& mapping);

	//! Revalidates route mappings after a channel layout change.
	void prepareRouteMappings();

	//! Explains why fromChannel cannot send to toChannel with @a mapping.
	//! Empty when the route is valid. This is the single topology/mapping
	//! validation used by both the audio model and the GUI.
	auto channelSendError(mix_ch_t fromChannel, mix_ch_t toChannel,
		const AudioChannelMapping& mapping = {}) const -> QString;

	//! The canonical route topology. Scheduling and latency analysis consume
	//! this list (or an immutable snapshot derived from it) instead of keeping
	//! a second mutable routing graph.
	auto routes() const -> const MixerRouteVector& { return m_mixerRoutes; }

	// --- plugin bus routing (one prepared graph with channel routes) ---
	auto pluginBusRoutes() const -> const std::vector<MixerPluginRoute>&
	{
		return m_pluginRoutes;
	}
	//! Rebuilds prepared plugin-bus routes from all plugin hosts. Model thread.
	void refreshPluginBusRoutes();
	//! Recomputes graph delay compensation from the authoritative topology. Model thread.
	void recalculateLatency();
	//! Marks latency dirty from any thread (lock-free & allocation-free on the RT thread).
	void requestLatencyRecalculation();
	//! Drains pending latency recalculations off the audio callback. Returns true if updated.
	bool serviceLatencyChanges();
	//! True when an audio/worker thread has requested a deferred latency recalculation.
	auto hasPendingLatencyChange() const -> bool
	{
		return m_latencyDirty.load(std::memory_order_acquire);
	}
	//! Zeroes all compensation delay lines without reallocating (RT-safe).
	void resetDelayLines();

	// --- Single sample-based latency view (for recording, monitoring, export, #9) ---
	auto totalLatencySamples() const -> f_cnt_t
	{
		return m_totalLatencySamples.load(std::memory_order_acquire);
	}
	auto channelLatencySamples(mix_ch_t channel) const -> f_cnt_t;
	auto channelCompensationSamples(mix_ch_t channel) const -> f_cnt_t;
	auto busLatencySamples(const AudioBusHandle* bus) const -> f_cnt_t;
	auto busCompensationSamples(const AudioBusHandle* bus) const -> f_cnt_t;
	auto pathLatencyToMaster(const AudioBusHandle* bus) const -> f_cnt_t;
	auto sendCompensationSamples(mix_ch_t fromChannel, mix_ch_t toChannel) const -> f_cnt_t;

signals:
	void latencyChanged(mxm::f_cnt_t totalLatencySamples);

public:
	//! Renders play handles, track buses, and mixer channels as one unified dependency DAG.
	void processGraph(const std::vector<AudioBusHandle*>& buses,
		const PlayHandleList* playHandles = nullptr);
	//! Explains why a plugin-bus assignment cannot be used right now.
	auto pluginBusRouteError(const Plugin* owner, const PluginBusRoute& route) const -> QString;
	//! Mixes prepared auxiliary outputs hosted by a bus or mixer channel.
	void processPluginBusOutputs(AudioBusHandle& bus);
	void processPluginBusOutputs(MixerChannel& channel);
	//! Propagates graph completion to dependent buses/channels. Audio thread.
	void processedBus(AudioBusHandle& bus);
	void processedChannel(MixerChannel& channel);

	// delete the connection made by createChannelSend
	void deleteChannelSend(mix_ch_t fromChannel, mix_ch_t toChannel);
	void deleteChannelSend( MixerRoute * route );

	// determine if adding a send from sendFrom to
	// sendTo would result in an infinite mixer loop.
	bool isInfiniteLoop(mix_ch_t fromChannel, mix_ch_t toChannel) const;
	bool checkInfiniteLoop( MixerChannel * from, MixerChannel * to ) const;

	// return the FloatModel of fromChannel sending its output to the input of
	// toChannel. NULL if there is no send.
	FloatModel * channelSendModel(mix_ch_t fromChannel, mix_ch_t toChannel);

	// add a new channel to the mixer.
	// returns the index of the channel that was just added
	int createChannel();

	// delete a channel from the mixer.
	void deleteChannel(int index);

	// delete all the mixer channels except master and remove all effects
	void clear();

	// re-arrange channels
	void moveChannelLeft(int index);
	void moveChannelRight(int index);

	// reset a channel's name, fx, sends, etc
	void clearChannel(mix_ch_t channelIndex);

	// rename channels when moving etc. if they still have their original name
	void validateChannelName( int index, int oldIndex );

	// check if the index channel receives audio from any other channel
	// or from any instrument or sample track
	bool isChannelInUse(int index);

	void toggledSolo();
	void activateSolo();
	void deactivateSolo();

	inline mix_ch_t numChannels() const
	{
		return m_mixerChannels.size();
	}

private:
	MixerRoute * createRoute(MixerChannel* from, MixerChannel* to, float amount,
		const AudioChannelMapping& mapping);

	// the mixer channels in the mixer. index 0 is always master.
	std::vector<MixerChannel*> m_mixerChannels;

	//! The single authoritative routing topology. Routes are never duplicated
	//! in a second graph; views and future scheduling derive from this list.
	MixerRouteVector m_mixerRoutes;

	//! Prepared plugin-bus routing edges. Persistent assignments live on hosts.
	std::vector<MixerPluginRoute> m_pluginRoutes;

	//! Precompiled RT-safe execution adjacency rebuilt under requestChangesGuard().
	struct CompiledTopology
	{
		struct ChannelNode
		{
			std::size_t pluginDeps = 0;
			std::vector<MixerChannel*> pluginOutChannels;
			std::vector<AudioBusHandle*> pluginOutBuses;
			std::vector<std::size_t> auxOutputRoutes;
		};

		struct BusNode
		{
			const AudioBusHandle* bus = nullptr;
			std::size_t pluginDeps = 0;
			std::vector<MixerChannel*> auxOutChannels;
			std::vector<std::size_t> auxOutputRoutes;
		};

		std::vector<ChannelNode> channels;
		std::vector<BusNode> buses;
	};
	CompiledTopology m_topology;

	auto compiledBus(const AudioBusHandle* bus) const -> const CompiledTopology::BusNode*;

	using RoutingGraph = std::unordered_map<const void*, std::vector<const void*>>;

	struct PluginHostRef
	{
		Plugin* owner = nullptr;
		QString name;
		MixerChannel* hostChannelNode = nullptr;
		AudioBusHandle* hostBusNode = nullptr;
		mix_ch_t hostChannel = 0;
		EffectChain* chain = nullptr;
		MxmPluginBridge* bridge = nullptr;
		const PluginBusRouteList* routes = nullptr;

		const void* hostNode() const
		{
			return hostChannelNode ? static_cast<const void*>(hostChannelNode)
			                       : static_cast<const void*>(hostBusNode);
		}
	};
	auto collectPluginHosts() const -> std::vector<PluginHostRef>;

	void remapPluginBusChannels(const std::function<mix_ch_t(mix_ch_t)>& remap);
	void recalculateLatencyLocked();
	void processPluginBusOutputRoutes(const std::vector<std::size_t>& routeIndices);
	auto validatePluginBusRoute(const PluginHostRef& host, const PluginBusRoute& route,
		const RoutingGraph& graph, bridge::AudioBusInfo& info) const -> QString;
	auto buildRoutingGraph(bool includePluginRoutes = true,
		const void* excludedOwner = nullptr,
		bridge::BusDirection excludedDirection = bridge::BusDirection::Input,
		const QString& excludedBus = {}) const -> RoutingGraph;
	static auto hasPath(const RoutingGraph& graph, const void* from, const void* to) -> bool;

	// make sure we have at least num channels
	void allocateChannelsTo(int num);

	void updateRouteNames();

	class HrtfJournal : public JournallingObject
	{
	public:
		void saveSettings(QDomDocument& doc, QDomElement& parent) override;
		void loadSettings(const QDomElement& elem) override;
		QString nodeName() const override { return QStringLiteral("mixerhrtf"); }
	};

	int m_lastSoloed;
	HrtfJournal m_hrtfJournal;

	// Published latency snapshot (updated under AudioEngine::requestChangesGuard).
	std::atomic<bool> m_latencyDirty{false};
	std::atomic<bool> m_latencyServiceQueued{false};
	std::atomic<f_cnt_t> m_totalLatencySamples{0};
	std::vector<f_cnt_t> m_channelArrivalLatency;
	std::vector<f_cnt_t> m_channelOutputLatency;
	std::unordered_map<const AudioBusHandle*, f_cnt_t> m_busOutputLatency;
	std::unordered_map<const AudioBusHandle*, f_cnt_t> m_busPathLatency;
} ;


} // namespace mxm

#endif // MXM_MIXER_H
