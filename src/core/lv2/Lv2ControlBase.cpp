/*
 * Lv2ControlBase.cpp - Lv2 control base class
 *
 * Copyright (c) 2018-2023 Johannes Lorenz <jlsf2013$users.sourceforge.net, $=@>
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

#include "Lv2ControlBase.h"

#ifdef MXM_HAVE_LV2

#include <algorithm>
#include <limits>
#include <map>
#include <set>
#include <utility>

#include <lv2/port-groups/port-groups.h>

#include <QDebug>
#include <QDomDocument>
#include <QtGlobal>

#include "AudioEngine.h"
#include "AutomatableModel.h"
#include "Engine.h"
#include "mxm_constants.h"
#include "Lv2Basics.h"
#include "Lv2Manager.h"
#include "Lv2Ports.h"
#include "Lv2Proc.h"
#include "MidiEvent.h"
#include "MxmPluginBridge.h"
#include "Song.h"


namespace mxm
{

namespace
{

//! Resolved predicate URIs used while building the bus topology.
struct BusUris
{
	explicit BusUris(LilvWorld* world)
		: rdfType(lilv_new_uri(world, LILV_NS_RDF "type"))
		, rdfsLabel(lilv_new_uri(world, LILV_NS_RDFS "label"))
		, lv2Symbol(lilv_new_uri(world, LILV_NS_LV2 "symbol"))
		, lv2Index(lilv_new_uri(world, LILV_NS_LV2 "index"))
		, lv2Designation(lilv_new_uri(world, LILV_NS_LV2 "designation"))
		, pgGroup(lilv_new_uri(world, LV2_PORT_GROUPS__group))
		, pgElement(lilv_new_uri(world, LV2_PORT_GROUPS__element))
		, pgSideChainOf(lilv_new_uri(world, LV2_PORT_GROUPS__sideChainOf))
		, pgMainInput(lilv_new_uri(world, LV2_PORT_GROUPS__mainInput))
		, pgMainOutput(lilv_new_uri(world, LV2_PORT_GROUPS__mainOutput))
	{
	}

	AutoLilvNode rdfType;
	AutoLilvNode rdfsLabel;
	AutoLilvNode lv2Symbol;
	AutoLilvNode lv2Index;
	AutoLilvNode lv2Designation;
	AutoLilvNode pgGroup;
	AutoLilvNode pgElement;
	AutoLilvNode pgSideChainOf;
	AutoLilvNode pgMainInput;
	AutoLilvNode pgMainOutput;
};

struct PortCandidate
{
	Lv2Ports::Audio* port = nullptr;
	int portIndex = 0;
	bridge::BusDirection direction = bridge::BusDirection::Input;
	bool sidechain = false;
	QString designation;
};

struct GroupCandidate
{
	QString uri;
	QString symbol;
	QString label;
	bool sidechain = false;
	bool forceDiscrete = false;
	bool elementsValid = false;
	std::map<QString, int> elementByDesignation;
	std::vector<PortCandidate> ports;
};

struct BusCandidate : GroupCandidate
{
	bridge::BusDirection direction = bridge::BusDirection::Input;
	bool directionSplit = false;
	bool sidechainSplit = false;
	int firstPortIndex = 0;
};

auto firstNode(const AutoLilvNodes& nodes) -> const LilvNode*
{
	return nodes && lilv_nodes_size(nodes.get()) > 0
		? lilv_nodes_get_first(nodes.get()) : nullptr;
}

auto firstUri(const AutoLilvNodes& nodes) -> QString
{
	const auto* node = firstNode(nodes);
	return node && lilv_node_is_uri(node)
		? QString::fromUtf8(lilv_node_as_uri(node)) : QString{};
}

auto firstString(const AutoLilvNodes& nodes) -> QString
{
	const auto* node = firstNode(nodes);
	return node && lilv_node_is_string(node)
		? QString::fromUtf8(lilv_node_as_string(node)) : QString{};
}

auto portValue(const LilvPlugin* plugin, const LilvPort* port,
	const AutoLilvNode& predicate) -> QString
{
	AutoLilvNodes values(lilv_port_get_value(plugin, port, predicate.get()));
	return firstUri(values);
}

auto portHasValue(const LilvPlugin* plugin, const LilvPort* port,
	const AutoLilvNode& predicate) -> bool
{
	AutoLilvNodes values(lilv_port_get_value(plugin, port, predicate.get()));
	return values && lilv_nodes_size(values.get()) > 0;
}

auto symbolFromUri(const QString& uri) -> QString
{
	const auto separator = std::max(uri.lastIndexOf('#'), uri.lastIndexOf('/'));
	return separator >= 0 ? uri.mid(separator + 1) : uri;
}

auto roleForDesignation(const QString& uri) -> SpeakerRole
{
	if (uri == QStringLiteral(LV2_PORT_GROUPS__left)) { return SpeakerRole::FrontLeft; }
	if (uri == QStringLiteral(LV2_PORT_GROUPS__right)) { return SpeakerRole::FrontRight; }
	if (uri == QStringLiteral(LV2_PORT_GROUPS__center)) { return SpeakerRole::FrontCenter; }
	if (uri == QStringLiteral(LV2_PORT_GROUPS__centerLeft)) { return SpeakerRole::FrontLeftOfCenter; }
	if (uri == QStringLiteral(LV2_PORT_GROUPS__centerRight)) { return SpeakerRole::FrontRightOfCenter; }
	if (uri == QStringLiteral(LV2_PORT_GROUPS__sideLeft)) { return SpeakerRole::SideLeft; }
	if (uri == QStringLiteral(LV2_PORT_GROUPS__sideRight)) { return SpeakerRole::SideRight; }
	if (uri == QStringLiteral(LV2_PORT_GROUPS__rearLeft)) { return SpeakerRole::BackLeft; }
	if (uri == QStringLiteral(LV2_PORT_GROUPS__rearRight)) { return SpeakerRole::BackRight; }
	if (uri == QStringLiteral(LV2_PORT_GROUPS__rearCenter)) { return SpeakerRole::BackCenter; }
	if (uri == QStringLiteral(LV2_PORT_GROUPS__lowFrequencyEffects)) { return SpeakerRole::Lfe; }
	return SpeakerRole::Unknown;
}

//! Conventional layout for a bus without explicit channel designations.
auto layoutForChannels(int channels) -> AudioChannelLayout
{
	if (channels == 1) { return AudioChannelLayout::mono(); }
	if (channels == 2) { return AudioChannelLayout::stereo(); }
	return AudioChannelLayout::discrete(static_cast<ch_cnt_t>(channels));
}

void collectElements(LilvWorld* world, const BusUris& uris, const LilvNode* subject,
	std::map<QString, int>& out, bool& valid)
{
	AutoLilvNodes elements(lilv_world_find_nodes(world, subject, uris.pgElement.get(), nullptr));
	if (!elements) { return; }

	LILV_FOREACH(nodes, it, elements.get())
	{
		const LilvNode* element = lilv_nodes_get(elements.get(), it);
		AutoLilvNode index(lilv_world_get(
			world, element, uris.lv2Index.get(), nullptr));
		AutoLilvNode designation(lilv_world_get(
			world, element, uris.lv2Designation.get(), nullptr));
		if (!index || !lilv_node_is_int(index.get()) || !designation
			|| !lilv_node_is_uri(designation.get()))
		{
			valid = false;
			continue;
		}

		const QString uri = QString::fromUtf8(lilv_node_as_uri(designation.get()));
		const auto channel = lilv_node_as_int(index.get());
		if (channel < 0) { valid = false; continue; }
		const auto found = out.find(uri);
		if (found != out.end())
		{
			if (found->second != channel) { valid = false; }
			continue;
		}
		out[uri] = channel;
	}
}

auto isDiscreteGroupUri(const LilvNode* node) -> bool
{
	if (!node || !lilv_node_is_uri(node)) { return false; }
	const auto uri = QString::fromUtf8(lilv_node_as_uri(node));
	return uri == QStringLiteral(LV2_PORT_GROUPS_PREFIX "AmbisonicGroup")
		|| uri == QStringLiteral(LV2_PORT_GROUPS_PREFIX "MidSideGroup");
}

void collectGroupElements(LilvWorld* world, const BusUris& uris,
	const LilvNode* group, std::map<QString, int>& elements, bool& valid,
	bool& discrete)
{
	valid = true;
	discrete = isDiscreteGroupUri(group);
	collectElements(world, uris, group, elements, valid);

	AutoLilvNodes types(lilv_world_find_nodes(world, group, uris.rdfType.get(), nullptr));
	if (types)
	{
		LILV_FOREACH(nodes, it, types.get())
		{
			const LilvNode* type = lilv_nodes_get(types.get(), it);
			discrete = discrete || isDiscreteGroupUri(type);
			collectElements(world, uris, type, elements, valid);
		}
	}

	if (elements.empty()) { valid = false; return; }

	std::set<int> used;
	for (const auto& [designation, channel] : elements)
	{
		(void)designation;
		if (channel < 0 || channel >= static_cast<int>(elements.size())
			|| !used.insert(channel).second)
		{
			valid = false;
		}
	}
}

auto pluginGroupUri(const LilvPlugin* plugin, const AutoLilvNode& predicate) -> QString
{
	AutoLilvNodes values(lilv_plugin_get_value(plugin, predicate.get()));
	return firstUri(values);
}

//! Minimal bridge adapter: LV2 keeps its own models/UI/MIDI, while this class
//! exposes its audio buses and processing through the shared host contract.
class Lv2BridgePlugin final : public bridge::IPlugin
{
public:
	explicit Lv2BridgePlugin(Lv2ControlBase& host) : m_host(host) {}

	bool isValid() const override { return m_host.isValid(); }
	QString name() const override { return m_host.pluginName(); }

	bool initialize(double, int32_t) override { return m_host.isValid(); }

	int32_t audioBusCount(bridge::BusDirection direction) const override
	{
		return m_host.audioBusCount(direction);
	}
	bool audioBusInfo(bridge::BusDirection direction, int32_t index,
		bridge::AudioBusInfo& out) const override
	{
		return m_host.audioBusInfo(direction, static_cast<int>(index), out);
	}
	int audioInputCount() const override { return m_host.audioInputCount(); }
	int audioOutputCount() const override { return m_host.audioOutputCount(); }
	QStringList audioBusLimitations() const override
	{
		return m_host.audioBusLimitations();
	}
	bool hasEventInput() const override { return m_host.hasNoteInput(); }
	uint32_t latencySamples() const override { return m_host.latencySamples(); }

	void process(float* const* inputs, float* const* outputs,
		int32_t numSamples, const bridge::ProcessContext&) override
	{
		m_host.processAudio(inputs, outputs, numSamples);
	}

	void noteOn(int32_t sampleOffset, int16_t channel, int16_t pitch,
		float velocity) override
	{
		MidiEvent event(MidiNoteOn, static_cast<int8_t>(channel), pitch,
			static_cast<int16_t>(velocity * 127.0f));
		m_host.handleMidiInputEvent(event, TimePos(), sampleOffset);
	}
	void noteOff(int32_t sampleOffset, int16_t channel, int16_t pitch,
		float velocity) override
	{
		MidiEvent event(MidiNoteOff, static_cast<int8_t>(channel), pitch,
			static_cast<int16_t>(velocity * 127.0f));
		m_host.handleMidiInputEvent(event, TimePos(), sampleOffset);
	}

private:
	Lv2ControlBase& m_host;
};

} // namespace


Plugin::Type Lv2ControlBase::check(const LilvPlugin *plugin,
	std::vector<PluginIssue> &issues)
{
	// for some reason, all checks can be done by one processor...
	return Lv2Proc::check(plugin, issues);
}




Lv2ControlBase::Lv2ControlBase(Model* that, const QString &uri) :
	m_plugin(nullptr)
{
	auto [plugin, world] = Engine::getLv2Manager()->getPluginForInstance(uri);
	m_world = std::move(world);
	m_plugin = plugin;
	if (m_plugin)
	{
		init(that);
	}
	else
	{
		qCritical() << "No Lv2 plugin found for URI" << uri;
		throw std::runtime_error("No Lv2 plugin found for given URI");
	}
}




Lv2ControlBase::~Lv2ControlBase()
{
	for (const auto& conn : m_modelDirtyConnections) { QObject::disconnect(conn); }
	m_modelDirtyConnections.clear();
	if (m_uiCloseCallback) { m_uiCloseCallback(); }
}




void Lv2ControlBase::init(Model* meAsModel)
{
	const auto addProc = [this, meAsModel]()
	{
		m_procs.push_back(std::make_unique<Lv2Proc>(m_plugin, m_world.get(), meAsModel));
		linkAllModels();
		buildAudioBuses();
	};
	addProc();

	// A mono effect on a stereo host keeps independent left/right processing by
	// running two instances, merged into one stereo bus endpoint below.
	const auto mainChannels = [](const std::vector<AudioBus>& buses)
	{
		for (const AudioBus& bus : buses)
		{
			if (bus.info.isMain) { return bus.info.channels; }
		}
		return 0;
	};
	if (mainChannels(m_inputBuses) == 1 && mainChannels(m_outputBuses) == 1)
	{
		addProc();
	}
	connectModelDirtySignals();
}




std::unique_ptr<MxmPluginBridge> Lv2ControlBase::createBridge(Model* owner)
{
	return std::make_unique<MxmPluginBridge>(
		owner, std::make_unique<Lv2BridgePlugin>(*this));
}




void Lv2ControlBase::reload()
{
	if (m_uiCloseCallback) { m_uiCloseCallback(); }
	const auto guard = Engine::audioEngine()->requestChangesGuard();
	for (const auto& proc : m_procs) { proc->reload(); }
	buildAudioBuses();
	connectModelDirtySignals();
	m_stateCacheDirty.store(true, std::memory_order_release);
	if (m_reloadCallback) { m_reloadCallback(); }
}

void Lv2ControlBase::connectModelDirtySignals()
{
	for (const auto& conn : m_modelDirtyConnections) { QObject::disconnect(conn); }
	m_modelDirtyConnections.clear();
	for (const auto& proc : m_procs)
	{
		if (!proc) { continue; }
		proc->foreach_model([this](const std::string&, LinkedModelGroup::ModelInfo& info)
		{
			if (!info.m_model) { return; }
			m_modelDirtyConnections.push_back(QObject::connect(
				info.m_model, &AutomatableModel::dataChanged,
				[this]() { m_stateCacheDirty.store(true, std::memory_order_release); }));
		});
	}
}




LinkedModelGroup *Lv2ControlBase::getGroup(std::size_t idx)
{
	return idx < m_procs.size() ? m_procs[idx].get() : nullptr;
}




const LinkedModelGroup *Lv2ControlBase::getGroup(std::size_t idx) const
{
	return idx < m_procs.size() ? m_procs[idx].get() : nullptr;
}




void Lv2ControlBase::copyModelsFromLmms()
{
	for (const auto& proc : m_procs) { proc->copyModelsFromCore(); }
}




void Lv2ControlBase::copyModelsToLmms() const
{
	for (const auto& proc : m_procs) { proc->copyModelsToCore(); }
}

bool Lv2ControlBase::setUiControlValueAll(uint32_t port, float value)
{
	bool anyUpdated = false;
	// Writing to m_procs[0] updates its authoritative AutomatableModel, which
	// LinkedModelGroups mirrors to all linked duplicated-mono processors.
	// Writing to remaining procs ensures even unlinked/port-only controls stay coherent.
	for (const auto& proc : m_procs)
	{
		if (proc && proc->setUiControlValue(port, value))
		{
			anyUpdated = true;
		}
	}
	if (anyUpdated)
	{
		m_stateCacheDirty.store(true, std::memory_order_release);
	}
	return anyUpdated;
}

bool Lv2ControlBase::enqueueUiEventAll(uint32_t port, uint32_t size, uint32_t protocol, const void* buffer)
{
	bool allEnqueued = !m_procs.empty();
	bool anyEnqueued = false;
	for (const auto& proc : m_procs)
	{
		if (proc && proc->enqueueUiEvent(port, size, protocol, buffer))
		{
			anyEnqueued = true;
		}
		else
		{
			allEnqueued = false;
		}
	}
	if (anyEnqueued)
	{
		m_stateCacheDirty.store(true, std::memory_order_release);
	}
	return allEnqueued;
}




bool Lv2ControlBase::isValid() const
{
	return !m_procs.empty() && m_procs.front()->instanceHandle() != nullptr;
}




QString Lv2ControlBase::pluginName() const
{
	return qStringFromPluginNode(m_plugin, lilv_plugin_get_name);
}

uint32_t Lv2ControlBase::latencySamples() const
{
	uint32_t latency = 0;
	for (const auto& proc : m_procs)
	{
		latency = std::max(latency, proc->latencySamples());
	}
	return latency;
}




int Lv2ControlBase::audioBusCount(bridge::BusDirection direction) const
{
	return static_cast<int>(direction == bridge::BusDirection::Input
		? m_inputBuses.size() : m_outputBuses.size());
}




bool Lv2ControlBase::audioBusInfo(bridge::BusDirection direction, int index,
	bridge::AudioBusInfo& out) const
{
	const auto& buses = direction == bridge::BusDirection::Input
		? m_inputBuses : m_outputBuses;
	if (index < 0 || index >= static_cast<int>(buses.size())) { return false; }
	out = buses[static_cast<std::size_t>(index)].info;
	return true;
}




void Lv2ControlBase::processAudio(float* const* inputs, float* const* outputs,
	f_cnt_t frames)
{
	if (m_procs.empty()) { return; }

	copyModelsFromLmms();

	unsigned channel = 0;
	for (const AudioBus& bus : m_inputBuses)
	{
		for (Lv2Ports::Audio* port : bus.ports)
		{
			port->copyBuffersFromCore(inputs ? inputs[channel] : nullptr, frames);
			++channel;
		}
	}

	// Output buffers are host-owned scratch space. Clear them so a plugin that
	// leaves an optional output unwritten cannot expose the previous block.
	for (const AudioBus& bus : m_outputBuses)
	{
		for (Lv2Ports::Audio* port : bus.ports) { port->silence(frames); }
	}

	run(frames);
	copyModelsToLmms();

	channel = 0;
	for (const AudioBus& bus : m_outputBuses)
	{
		for (Lv2Ports::Audio* port : bus.ports)
		{
			port->copyBuffersToCore(outputs ? outputs[channel] : nullptr, frames);
			++channel;
		}
	}
}




void Lv2ControlBase::buildAudioBusesForProc(Lv2Proc& proc,
	std::vector<AudioBus>& inputBuses, std::vector<AudioBus>& outputBuses,
	QStringList& limitations)
{
	LilvWorld* world = m_world.get();
	const BusUris uris(world);
	const QString mainInput = pluginGroupUri(m_plugin, uris.pgMainInput);
	const QString mainOutput = pluginGroupUri(m_plugin, uris.pgMainOutput);

	std::map<QString, GroupCandidate> groups;
	proc.foreach_port([&](Lv2Ports::PortBase* base)
	{
		auto* audio = Lv2Ports::dcast<Lv2Ports::Audio>(base);
		if (!audio) { return; }
		if (audio->m_flow == Lv2Ports::Flow::Unknown)
		{
			limitations << QStringLiteral(
				"Audio port \"%1\" has no input/output flow and is not connected.")
				.arg(qStringFromPortName(audio->m_plugin, audio->m_port));
			return;
		}

		const bool hasGroup = portHasValue(
			audio->m_plugin, audio->m_port, uris.pgGroup);
		const QString group = portValue(audio->m_plugin, audio->m_port, uris.pgGroup);
		const QString designation = portValue(
			audio->m_plugin, audio->m_port, uris.lv2Designation);
		if (hasGroup && group.isEmpty())
		{
			limitations << QStringLiteral(
				"Audio port \"%1\" uses a non-URI port group; treating it as ungrouped.")
				.arg(qStringFromPortName(audio->m_plugin, audio->m_port));
		}
		const auto direction = audio->m_flow == Lv2Ports::Flow::Input
			? bridge::BusDirection::Input : bridge::BusDirection::Output;
		const bool sidechain = audio->isSideChain()
			|| portHasValue(audio->m_plugin, audio->m_port, uris.pgSideChainOf);
		const QString key = group.isEmpty()
			? QStringLiteral("@%1:%2").arg(
				direction == bridge::BusDirection::Input
					? QStringLiteral("in") : QStringLiteral("out"),
				sidechain ? QStringLiteral("sidechain") : QStringLiteral("main"))
			: group;

		auto& candidate = groups[key];
		candidate.uri = group;
		candidate.ports.push_back({audio,
			static_cast<int>(lilv_port_get_index(audio->m_plugin, audio->m_port)),
			direction, sidechain, designation});
	});

	const auto addCandidate = [&](BusCandidate candidate)
	{
		auto& buses = candidate.direction == bridge::BusDirection::Input
			? inputBuses : outputBuses;
		const bool input = candidate.direction == bridge::BusDirection::Input;
		const QString busName = candidate.label.isEmpty()
			? candidate.symbol : candidate.label;

		auto& ports = candidate.ports;
		std::sort(ports.begin(), ports.end(),
			[](const PortCandidate& lhs, const PortCandidate& rhs)
			{
				return lhs.portIndex < rhs.portIndex;
			});

		bool useElements = candidate.elementsValid && !candidate.elementByDesignation.empty();
		if (useElements)
		{
			std::set<int> used;
			for (const PortCandidate& port : ports)
			{
				const auto found = candidate.elementByDesignation.find(port.designation);
				if (found == candidate.elementByDesignation.end()
					|| !used.insert(found->second).second)
				{
					useElements = false;
					break;
				}
			}
			if (useElements)
			{
				std::sort(ports.begin(), ports.end(),
					[&candidate](const PortCandidate& lhs, const PortCandidate& rhs)
					{
						return candidate.elementByDesignation.at(lhs.designation)
							< candidate.elementByDesignation.at(rhs.designation);
					});
			}
		}
		if (!useElements && !candidate.elementByDesignation.empty())
		{
			limitations << QStringLiteral(
				"The channel order of audio bus \"%1\" is not fully defined; using port order.")
				.arg(busName);
		}

		const auto maxChannels = static_cast<int>(MaxChannelsPerAudioBuffer);
		if (static_cast<int>(ports.size()) > maxChannels)
		{
			limitations << QStringLiteral(
				"Audio bus \"%1\" has more than %2 channels; only the first %2 are connected.")
				.arg(busName)
				.arg(maxChannels);
			ports.resize(static_cast<std::size_t>(maxChannels));
		}
		if (ports.empty()) { return; }

		AudioChannelLayout::Roles roles{};
		bool anyDesignation = false;
		bool unknownDesignation = false;
		for (std::size_t i = 0; i < ports.size(); ++i)
		{
			const auto role = roleForDesignation(ports[i].designation);
			roles[i] = role;
			anyDesignation = anyDesignation || !ports[i].designation.isEmpty();
			unknownDesignation = unknownDesignation
				|| (!ports[i].designation.isEmpty() && role == SpeakerRole::Unknown);
			if (i == 0) { candidate.firstPortIndex = ports[i].portIndex; }
		}

		const auto channels = static_cast<int>(ports.size());
		AudioChannelLayout layout;
		if (candidate.forceDiscrete)
		{
			layout = AudioChannelLayout::discrete(static_cast<ch_cnt_t>(channels));
			limitations << QStringLiteral(
				"Audio bus \"%1\" has no MXM speaker mapping and is exposed as discrete channels.")
				.arg(busName);
		}
		else if (anyDesignation)
		{
			layout = AudioChannelLayout(static_cast<ch_cnt_t>(channels), roles);
			if (unknownDesignation)
			{
				limitations << QStringLiteral(
					"Audio bus \"%1\" uses channel designations without an MXM speaker role.")
					.arg(busName);
			}
		}
		else
		{
			layout = layoutForChannels(channels);
		}

		QString id = candidate.symbol;
		if (id.isEmpty())
		{
			id = QStringLiteral("%1:%2")
				.arg(input ? QStringLiteral("input") : QStringLiteral("output"))
				.arg(candidate.firstPortIndex);
			if (!candidate.uri.isEmpty())
			{
				limitations << QStringLiteral(
					"Audio bus \"%1\" has no LV2 symbol; using \"%2\".")
					.arg(candidate.label.isEmpty()
						? QStringLiteral("unnamed") : candidate.label)
					.arg(id);
			}
		}
		if (candidate.directionSplit)
		{
			id += input ? ":input" : ":output";
		}
		if (candidate.sidechainSplit)
		{
			id += QStringLiteral(":sidechain");
		}

		AudioBus bus;
		bus.info.index = static_cast<int32_t>(buses.size());
		bus.info.id = id;
		bus.info.name = busName.isEmpty() ? id : busName;
		if (candidate.sidechainSplit)
		{
			bus.info.name += input
				? QStringLiteral(" sidechain") : QStringLiteral(" sidechain output");
		}
		bus.info.channels = channels;
		bus.info.isMain = !candidate.sidechain
			&& ((candidate.direction == bridge::BusDirection::Input
					&& candidate.uri == mainInput)
				|| (candidate.direction == bridge::BusDirection::Output
					&& candidate.uri == mainOutput));
		bus.info.layout = layout;
		bus.isSidechain = candidate.sidechain;
		bus.firstPortIndex = candidate.firstPortIndex;
		for (const PortCandidate& port : ports) { bus.ports.push_back(port.port); }
		buses.push_back(std::move(bus));
	};

	for (auto& [key, group] : groups)
	{
		(void)key;
		AutoLilvNode groupNode;
		if (!group.uri.isEmpty())
		{
			groupNode.reset(lilv_new_uri(world, group.uri.toUtf8().constData()));
			if (groupNode)
			{
				group.symbol = firstString(AutoLilvNodes(lilv_world_find_nodes(
					world, groupNode.get(), uris.lv2Symbol.get(), nullptr)));
				if (group.symbol.isEmpty()) { group.symbol = symbolFromUri(group.uri); }
				group.label = firstString(AutoLilvNodes(lilv_world_find_nodes(
					world, groupNode.get(), uris.rdfsLabel.get(), nullptr)));
				group.sidechain = lilv_world_ask(world, groupNode.get(),
					uris.pgSideChainOf.get(), nullptr);
				collectGroupElements(world, uris, groupNode.get(),
					group.elementByDesignation, group.elementsValid,
					group.forceDiscrete);
			}
		}

		const bool groupSidechain = group.sidechain;
		for (const auto direction : {bridge::BusDirection::Input, bridge::BusDirection::Output})
		{
			std::vector<PortCandidate> directionPorts;
			for (const PortCandidate& port : group.ports)
			{
				if (port.direction == direction) { directionPorts.push_back(port); }
			}
			if (directionPorts.empty()) { continue; }

			const bool hasSidechain = groupSidechain || std::any_of(
				directionPorts.begin(), directionPorts.end(),
				[](const PortCandidate& port) { return port.sidechain; });
			const bool hasMain = !groupSidechain && std::any_of(
				directionPorts.begin(), directionPorts.end(),
				[](const PortCandidate& port) { return !port.sidechain; });
			const bool directionSplit = std::any_of(group.ports.begin(), group.ports.end(),
				[direction](const PortCandidate& port) { return port.direction != direction; });

			if (directionSplit)
			{
				limitations << QStringLiteral(
					"Port group \"%1\" mixes audio inputs and outputs; split into separate buses.")
					.arg(group.label.isEmpty() ? group.uri : group.label);
			}
			if (hasSidechain && hasMain)
			{
				limitations << QStringLiteral(
					"Port group \"%1\" mixes sidechain and main audio ports; split into separate buses.")
					.arg(group.label.isEmpty() ? group.uri : group.label);
			}

			for (const bool sidechainPart : {false, true})
			{
				if (groupSidechain && !sidechainPart) { continue; }

				BusCandidate candidate{group};
				candidate.ports.clear();
				candidate.sidechain = groupSidechain || sidechainPart;
				candidate.direction = direction;
				candidate.directionSplit = directionSplit;
				candidate.sidechainSplit = !groupSidechain
					&& hasSidechain && hasMain && sidechainPart;
				candidate.firstPortIndex = std::numeric_limits<int>::max();

				for (const PortCandidate& port : directionPorts)
				{
					if (!groupSidechain && port.sidechain != sidechainPart) { continue; }
					candidate.ports.push_back(port);
				}
				if (candidate.ports.empty()) { continue; }
				addCandidate(std::move(candidate));
			}
		}
	}

	const auto finish = [&](std::vector<AudioBus>& buses)
	{
		const bool hasMain = std::any_of(buses.begin(), buses.end(),
			[](const AudioBus& bus) { return bus.info.isMain; });
		if (!hasMain)
		{
			auto mainBus = std::min_element(buses.begin(), buses.end(),
				[](const AudioBus& lhs, const AudioBus& rhs)
				{
					if (lhs.isSidechain != rhs.isSidechain) { return !lhs.isSidechain; }
					return lhs.firstPortIndex < rhs.firstPortIndex;
				});
			if (mainBus != buses.end() && !mainBus->isSidechain)
			{
				mainBus->info.isMain = true;
			}
		}

		std::stable_sort(buses.begin(), buses.end(),
			[](const AudioBus& lhs, const AudioBus& rhs)
			{
				if (lhs.info.isMain != rhs.info.isMain) { return lhs.info.isMain; }
				return lhs.firstPortIndex < rhs.firstPortIndex;
			});

		std::set<QString> ids;
		int channels = 0;
		for (std::size_t i = 0; i < buses.size(); ++i)
		{
			AudioBus& bus = buses[i];
			bus.info.index = static_cast<int32_t>(i);
			while (ids.count(bus.info.id))
			{
				bus.info.id += QStringLiteral(":")
					+ QString::number(static_cast<qulonglong>(i));
				limitations << QStringLiteral(
					"Duplicate LV2 bus id detected; using \"%1\".").arg(bus.info.id);
			}
			ids.insert(bus.info.id);
			channels += bus.info.channels;
		}
		return channels;
	};
	finish(inputBuses);
	finish(outputBuses);
}




void Lv2ControlBase::buildAudioBuses()
{
	m_inputBuses.clear();
	m_outputBuses.clear();
	m_busLimitations.clear();
	m_inputChannels = 0;
	m_outputChannels = 0;
	if (m_procs.empty()) { return; }

	std::vector<std::vector<AudioBus>> perProcInput;
	std::vector<std::vector<AudioBus>> perProcOutput;
	perProcInput.reserve(m_procs.size());
	perProcOutput.reserve(m_procs.size());

	for (std::size_t i = 0; i < m_procs.size(); ++i)
	{
		std::vector<AudioBus> inputBuses;
		std::vector<AudioBus> outputBuses;
		QStringList limitations;
		buildAudioBusesForProc(*m_procs[i], inputBuses, outputBuses, limitations);
		if (i == 0) { m_busLimitations = limitations; }
		perProcInput.push_back(std::move(inputBuses));
		perProcOutput.push_back(std::move(outputBuses));
	}

	const int instances = static_cast<int>(m_procs.size());
	const auto merge = [&](const std::vector<std::vector<AudioBus>>& perProc,
		std::vector<AudioBus>& merged, const QString& directionName) -> int
	{
		if (perProc.empty()) { return 0; }
		for (const AudioBus& firstBus : perProc.front())
		{
			AudioBus bus = firstBus;
			bus.ports.clear();
			const int width = firstBus.info.channels;
			bool consistent = true;
			for (const auto& procBuses : perProc)
			{
				const AudioBus* match = nullptr;
				for (const AudioBus& candidate : procBuses)
				{
					if (candidate.info.id == firstBus.info.id) { match = &candidate; break; }
				}
				if (!match || match->info.channels != width)
				{
					consistent = false;
					continue;
				}
				for (Lv2Ports::Audio* port : match->ports) { bus.ports.push_back(port); }
			}
			if (bus.ports.empty()) { continue; }

			bus.info.channels = static_cast<int>(bus.ports.size());
			if (instances > 1)
			{
				if (consistent && width == 1 && instances == 2)
				{
					bus.info.layout = AudioChannelLayout::stereo();
				}
				else
				{
					bus.info.layout = AudioChannelLayout::discrete(
						static_cast<ch_cnt_t>(bus.info.channels));
					m_busLimitations << QStringLiteral(
						"Multi-instance %1 bus \"%2\" is exposed as %3 discrete channels.")
						.arg(directionName).arg(bus.info.name).arg(bus.info.channels);
				}
			}
			if (!consistent)
			{
				m_busLimitations << QStringLiteral(
					"Multi-instance %1 bus \"%2\" is missing channels in one instance.")
					.arg(directionName).arg(bus.info.name);
			}
			bus.info.index = static_cast<int32_t>(merged.size());
			merged.push_back(std::move(bus));
		}

		int channels = 0;
		for (AudioBus& bus : merged) { channels += bus.info.channels; }
		return channels;
	};

	m_inputChannels = merge(perProcInput, m_inputBuses, QStringLiteral("input"));
	m_outputChannels = merge(perProcOutput, m_outputBuses, QStringLiteral("output"));
}

void Lv2ControlBase::run(f_cnt_t frames)
{
	for (const auto& proc : m_procs) { proc->run(frames); }
}




void Lv2ControlBase::saveSettings(QDomDocument &doc, QDomElement &that)
{
	if (useCachedPluginState()
		&& !m_stateCacheDirty.load(std::memory_order_acquire)
		&& m_cachedStatesBase64.size() == m_procs.size())
	{
		LinkedModelGroups::saveSettings(doc, that);
		for (std::size_t i = 0; i < m_cachedStatesBase64.size(); ++i)
		{
			if (!m_cachedStatesBase64[i].isEmpty())
			{
				QDomElement stateElement = doc.createElement("lv2state");
				stateElement.setAttribute("index", static_cast<qulonglong>(i));
				stateElement.setAttribute("encoding", "base64");
				stateElement.appendChild(doc.createTextNode(m_cachedStatesBase64[i]));
				that.appendChild(stateElement);
			}
		}
		return;
	}

	const auto guard = Engine::audioEngine()->requestChangesGuard();
	LinkedModelGroups::saveSettings(doc, that);

	m_cachedStatesBase64.assign(m_procs.size(), QString{});
	// Linked instances have independent LV2 states; preserve every index.
	for (std::size_t i = 0; i < m_procs.size(); ++i)
	{
		if (const auto state = m_procs[i]->saveState())
		{
			m_cachedStatesBase64[i] = QString::fromLatin1(state->toBase64());
			QDomElement stateElement = doc.createElement("lv2state");
			stateElement.setAttribute("index", static_cast<qulonglong>(i));
			stateElement.setAttribute("encoding", "base64");
			stateElement.appendChild(doc.createTextNode(m_cachedStatesBase64[i]));
			that.appendChild(stateElement);
		}
	}
	m_stateCacheDirty.store(false, std::memory_order_release);
}




void Lv2ControlBase::loadSettings(const QDomElement &that)
{
	const auto guard = Engine::audioEngine()->requestChangesGuard();
	// Older projects can contain one state per linked mono instance.
	std::vector<bool> restored(m_procs.size());
	for (QDomElement stateElement = that.firstChildElement("lv2state");
		!stateElement.isNull();
		stateElement = stateElement.nextSiblingElement("lv2state"))
	{
		bool validIndex = false;
		const auto index = stateElement.attribute("index").toULongLong(&validIndex);
		if (!validIndex || index >= m_procs.size() || restored[index]
			|| stateElement.attribute("encoding") != "base64")
		{
			qWarning() << "Ignoring invalid LV2 state element";
			continue;
		}

		const QByteArray state = QByteArray::fromBase64(stateElement.text().toLatin1());
		restored[index] = m_procs[index]->restoreState(state);
	}

	LinkedModelGroups::loadSettings(that);
	copyModelsFromLmms();
	m_stateCacheDirty.store(true, std::memory_order_release);
}




void Lv2ControlBase::loadFile(const QString &file)
{
	(void)file;
	m_stateCacheDirty.store(true, std::memory_order_release);
}




std::size_t Lv2ControlBase::controlCount() const
{
	std::size_t count = 0;
	for (const auto& proc : m_procs) { count += proc->controlCount(); }
	return count;
}




bool Lv2ControlBase::hasNoteInput() const
{
	return std::any_of(m_procs.begin(), m_procs.end(),
		[](const auto& proc) { return proc->hasNoteInput(); });
}




void Lv2ControlBase::handleMidiInputEvent(const MidiEvent &event,
	const TimePos &time, f_cnt_t offset)
{
	for (const auto& proc : m_procs)
	{
		proc->handleMidiInputEvent(event, time, offset);
	}
}


} // namespace mxm


#endif // MXM_HAVE_LV2
