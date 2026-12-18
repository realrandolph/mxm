/*
 * Vst2Plugin.cpp - bridge adapter for hosted VST2 plugins
 *
 * Copyright (c) 2026 Randolph Nimmer <dolf/at/dolfsdomain.com>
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

#include "Vst2Plugin.h"

#include <algorithm>
#include <cmath>

#include <QDomDocument>
#include <QDomElement>
#include <QPixmap>
#include <QThread>

#include "Engine.h"
#include "GuiApplication.h"
#include "MxmPluginBridge.h"
#include "Plugin.h"
#include "Song.h"
#include "embed.h"
#include "TextFloat.h"
#include "VstPlugin.h"

namespace mxm
{

namespace
{

struct RemoteLock
{
	explicit RemoteLock(VstPlugin* plugin) : m_plugin(plugin)
	{
		if (m_plugin) { m_plugin->lock(); }
	}
	~RemoteLock()
	{
		if (m_plugin) { m_plugin->unlock(); }
	}
	RemoteLock(const RemoteLock&) = delete;
	RemoteLock& operator=(const RemoteLock&) = delete;

	VstPlugin* m_plugin;
};

auto legacyVst2ParameterModels(const QDomElement& source, QDomDocument& doc) -> QDomElement
{
	QDomElement models;
	for (auto element = source.firstChildElement();
		!element.isNull(); element = element.nextSiblingElement())
	{
		const QString tag = element.tagName();
		bool parameter = tag.startsWith(QStringLiteral("param"));
		if (parameter)
		{
			bool ok = false;
			tag.mid(5).toInt(&ok);
			parameter = ok;
		}
		if (!parameter && tag != QStringLiteral("connection")) { continue; }
		if (models.isNull()) { models = doc.createElement(QStringLiteral("models")); }
		models.appendChild(doc.importNode(element, true));
	}
	return models;
}

auto dumpName(const QString& entry) -> QString
{
	const auto first = entry.indexOf(QLatin1Char(':'));
	const auto last = entry.lastIndexOf(QLatin1Char(':'));
	return first < 0 || last <= first ? QString{} : entry.mid(first + 1, last - first - 1);
}

auto dumpValue(const QString& entry, float fallback) -> float
{
	const auto last = entry.lastIndexOf(QLatin1Char(':'));
	if (last < 0) { return fallback; }
	bool ok = false;
	const auto value = entry.mid(last + 1).toFloat(&ok);
	return ok ? std::clamp(value, 0.0f, 1.0f) : fallback;
}

void reportLoadError(const QString& file)
{
	Engine::getSong()->collectError(
		VstPlugin::tr("The VST plugin %1 could not be loaded.").arg(file));
}

} // namespace

auto loadVst2Bridge(Plugin* owner, const QString& file,
	std::unique_ptr<MxmPluginBridge>& bridge, Vst2Plugin*& vst2,
	const Vst2LoadOptions& options) -> Vst2LoadStatus
{
	std::unique_ptr<gui::TextFloat> loading;
	if (gui::getGUI() != nullptr
		&& (!options.guiThreadOnly || QThread::currentThread() == gui::getGUI()->thread()))
	{
		const auto* logo = owner->logo();
		loading.reset(gui::TextFloat::displayMessage(options.title, options.message,
			logo != nullptr ? logo->pixmap(24, 24) : QPixmap(), 0));
	}

	auto plugin = QSharedPointer<VstPlugin>(new VstPlugin(file));
	if (plugin->failed())
	{
		reportLoadError(file);
		return Vst2LoadStatus::PluginFailed;
	}

	bridge = std::make_unique<MxmPluginBridge>(owner, std::make_unique<Vst2Plugin>(plugin));
	vst2 = static_cast<Vst2Plugin*>(bridge->plugin());
	bridge->init();
	if (bridge->isValid()) { return Vst2LoadStatus::Loaded; }
	if (!options.keepInvalidBridge)
	{
		bridge.reset();
		vst2 = nullptr;
	}
	if (options.reportInvalidBridgeError) { reportLoadError(file); }
	return Vst2LoadStatus::BridgeInvalid;
}

void loadVst2BridgeSettings(MxmPluginBridge* bridge, Vst2Plugin* vst2,
	const QDomElement& element)
{
	if (bridge == nullptr) { return; }

	// Projects saved before the bridge stored the plugin state as direct
	// attributes and parameter automation as direct <paramN> children.
	// Restore both before the bridge syncs its models.
	const bool bridged = !element.firstChildElement(QStringLiteral("state")).isNull();
	QDomElement source = element;
	QDomDocument legacy;
	if (!bridged)
	{
		if (vst2 != nullptr) { vst2->loadLegacySettings(element); }
		QDomElement models = legacyVst2ParameterModels(element, legacy);
		if (!models.isNull())
		{
			auto root = legacy.createElement(QStringLiteral("legacy"));
			legacy.appendChild(root);
			root.appendChild(models);
			source = root;
		}
	}
	bridge->loadSettings(source);
}

Vst2Plugin::Vst2Plugin(QSharedPointer<VstPlugin> plugin)
	: m_vst(std::move(plugin))
{
	rebuildBuses();
	refreshParameters(false);
	if (m_vst)
	{
		m_latencyConnection = QObject::connect(m_vst.data(), &VstPlugin::latencyChanged,
			[this](int) { if (m_host) { m_host->latencyChanged(); } });
		m_geometryConnection = QObject::connect(m_vst.data(), &VstPlugin::editorGeometryChanged,
			[this](const QSize& size)
			{
				if (m_resizeCallback && size.isValid())
				{
					m_resizeCallback(size.width(), size.height());
				}
			});
	}
}

Vst2Plugin::~Vst2Plugin()
{
	QObject::disconnect(m_geometryConnection);
	QObject::disconnect(m_latencyConnection);
}

uint32_t Vst2Plugin::latencySamples() const
{
	return m_vst ? static_cast<uint32_t>(std::max(0, m_vst->latencySamples())) : 0;
}

bool Vst2Plugin::isValid() const { return m_vst && !m_vst->failed(); }
QString Vst2Plugin::name() const { return m_vst ? m_vst->name() : QString{}; }
QString Vst2Plugin::vendor() const { return m_vst ? m_vst->vendorString() : QString{}; }
QString Vst2Plugin::version() const { return m_vst ? QString::number(m_vst->version()) : QString{}; }
QString Vst2Plugin::subCategories() const { return QStringLiteral("VST2"); }
bool Vst2Plugin::hasEditor() const { return m_vst && m_vst->hasEditor(); }

bool Vst2Plugin::initialize(double sampleRate, int32_t /*blockSize*/)
{
	if (!isValid()) { return false; }
	RemoteLock lock(m_vst.data());
	if (sampleRate > 0.0 && sampleRate != m_sampleRate)
	{
		m_vst->updateSampleRate();
		m_sampleRate = sampleRate;
	}
	rebuildBuses();
	return true;
}

void Vst2Plugin::terminate() { closeEditor(); }

void Vst2Plugin::rebuildBuses()
{
	m_inputChannels = m_vst ? std::max(0, m_vst->inputCount()) : 0;
	m_outputChannels = m_vst ? std::max(0, m_vst->outputCount()) : 0;
	m_inputBuses = bridge::buildFlatAudioBuses(m_inputChannels, bridge::BusDirection::Input);
	m_outputBuses = bridge::buildFlatAudioBuses(m_outputChannels, bridge::BusDirection::Output);
	m_busLimitations = bridge::flatAudioBusLimitations(
		QStringLiteral("VST2"), m_inputChannels, m_outputChannels);
}

int32_t Vst2Plugin::audioBusCount(bridge::BusDirection direction) const
{
	const auto& buses = direction == bridge::BusDirection::Input ? m_inputBuses : m_outputBuses;
	return static_cast<int32_t>(buses.size());
}

bool Vst2Plugin::audioBusInfo(bridge::BusDirection direction, int32_t index,
	bridge::AudioBusInfo& out) const
{
	const auto& buses = direction == bridge::BusDirection::Input
		? m_inputBuses : m_outputBuses;
	if (index < 0 || index >= static_cast<int32_t>(buses.size())) { return false; }
	out = buses[static_cast<std::size_t>(index)];
	return true;
}

void Vst2Plugin::process(float* const* inputs, float* const* outputs,
	int32_t /*numSamples*/, const bridge::ProcessContext& /*ctx*/)
{
	if (!isValid()
		|| m_vst->inputCount() != m_inputChannels
		|| m_vst->outputCount() != m_outputChannels)
	{
		// A plugin may request a new I/O layout from its processing thread.
		// Never index buffers prepared for the old layout; the host can reload
		// or refresh this instance once it is safe to rebuild the topology.
		return;
	}

	RemoteLock lock(m_vst.data());
	flushEvents();
	flushParameterChanges();
	m_vst->process(inputs, outputs);
}

void Vst2Plugin::flushEvents()
{
	m_eventScratch.clear();
	{
		std::lock_guard<std::mutex> lock(m_eventMutex);
		m_eventScratch.swap(m_events);
	}
	for (const QueuedEvent& event : m_eventScratch)
		m_vst->processMidiEvent(event.event, event.offset);
}

void Vst2Plugin::queueMidiEvent(const MidiEvent& event, f_cnt_t offset)
{
	std::lock_guard<std::mutex> lock(m_eventMutex);
	m_events.push_back({event, offset});
}

void Vst2Plugin::queueNoteEvent(MidiEventTypes type, int32_t sampleOffset,
	int16_t channel, int16_t pitch, float velocity)
{
	const auto midiVelocity = static_cast<int16_t>(
		std::lround(std::clamp(velocity, 0.0f, 1.0f) * 127.0f));
	queueMidiEvent(MidiEvent(type, static_cast<int8_t>(channel), pitch, midiVelocity),
		static_cast<f_cnt_t>(std::max(0, sampleOffset)));
}

void Vst2Plugin::noteOn(int32_t sampleOffset, int16_t channel, int16_t pitch, float velocity)
{
	queueNoteEvent(MidiNoteOn, sampleOffset, channel, pitch, velocity);
}

void Vst2Plugin::noteOff(int32_t sampleOffset, int16_t channel, int16_t pitch, float velocity)
{
	queueNoteEvent(MidiNoteOff, sampleOffset, channel, pitch, velocity);
}

void Vst2Plugin::queueParameterChange(uint32_t id, float valueNormalized,
	int32_t /*sampleOffset*/)
{
	if (id >= m_parameters.size()) { return; }
	const auto value = std::clamp(valueNormalized, 0.0f, 1.0f);
	for (auto& change : m_parameterChanges)
	{
		if (change.first == id)
		{
			change.second = value;
			return;
		}
	}
	m_parameterChanges.emplace_back(id, value);
}

void Vst2Plugin::flushParameterChanges()
{
	for (const auto& change : m_parameterChanges)
	{
		if (change.first >= m_parameters.size()) { continue; }
		m_vst->setParam(static_cast<int>(change.first), change.second);
		m_parameters[change.first].value = change.second;
	}
	m_parameterChanges.clear();
}

int32_t Vst2Plugin::parameterCount() const
{
	return static_cast<int32_t>(m_parameters.size());
}

bool Vst2Plugin::parameterInfo(int32_t index, bridge::ParameterInfo& out) const
{
	if (index < 0 || index >= static_cast<int32_t>(m_parameters.size())) { return false; }
	const auto& parameter = m_parameters[static_cast<std::size_t>(index)];
	out = {};
	out.id = static_cast<uint32_t>(index);
	out.name = parameter.name;
	out.shortName = parameter.name;
	out.unit = parameter.unit;
	out.defaultNormalizedValue = parameter.value;
	out.stepCount = 0;
	out.flags = bridge::ParameterInfo::CanAutomate;
	return true;
}

float Vst2Plugin::parameterValue(uint32_t id) const
{
	return id < m_parameters.size() ? m_parameters[id].value : 0.0f;
}

void Vst2Plugin::setParameterValue(uint32_t id, float valueNormalized)
{
	if (id >= m_parameters.size()) { return; }
	const auto value = std::clamp(valueNormalized, 0.0f, 1.0f);
	RemoteLock lock(m_vst.data());
	m_vst->setParam(static_cast<int>(id), value);
	m_parameters[id].value = value;
}

void Vst2Plugin::refreshParameters(bool notifyHost)
{
	if (!m_vst) { return; }

	const auto dump = m_vst->parameterDump();
	m_vst->loadParameterLabels();
	const auto& units = m_vst->allParameterLabels();
	m_parameters.resize(static_cast<std::size_t>(dump.size()));

	for (std::size_t index = 0; index < m_parameters.size(); ++index)
	{
		const auto key = QStringLiteral("param%1").arg(static_cast<int>(index));
		const auto entry = dump.value(key);
		Parameter& parameter = m_parameters[index];
		parameter.name = dumpName(entry);
		if (parameter.name.isEmpty())
		{
			parameter.name = QStringLiteral("Param %1").arg(static_cast<int>(index));
		}
		parameter.unit = index < units.size() ? units[index] : QString{};
		parameter.value = dumpValue(entry, parameter.value);
	}

	if (notifyHost && m_host)
	{
		for (std::size_t index = 0; index < m_parameters.size(); ++index)
			m_host->parameterEdited(static_cast<uint32_t>(index), m_parameters[index].value);
	}
}

void Vst2Plugin::syncParameters()
{
	RemoteLock lock(m_vst.data());
	refreshParameters(true);
}

void Vst2Plugin::openPreset()
{
	if (!isValid()) { return; }
	m_vst->openPreset();
	syncParameters();
}

void Vst2Plugin::savePreset()
{
	if (isValid()) { m_vst->savePreset(); }
}

void Vst2Plugin::setProgram(int index)
{
	if (!isValid()) { return; }
	m_vst->setProgram(index);
	syncParameters();
}

void Vst2Plugin::rotateProgram(int offset)
{
	if (!isValid()) { return; }
	m_vst->rotateProgram(offset);
	syncParameters();
}

bool Vst2Plugin::saveState(QByteArray& out)
{
	if (!isValid()) { return false; }
	RemoteLock lock(m_vst.data());
	QDomDocument doc;
	auto root = doc.createElement(QStringLiteral("vst2state"));
	doc.appendChild(root);
	m_vst->saveSettings(doc, root);
	out = doc.toByteArray();
	return true;
}

bool Vst2Plugin::loadState(const QByteArray& in)
{
	if (!isValid()) { return false; }
	QDomDocument doc;
	if (!doc.setContent(in)) { return false; }
	loadLegacySettings(doc.documentElement());
	return true;
}

void Vst2Plugin::loadLegacySettings(const QDomElement& element)
{
	if (!isValid()) { return; }
	m_savedEditorVisible.reset();
	if (element.hasAttribute(QStringLiteral("guivisible")))
		m_savedEditorVisible = element.attribute(QStringLiteral("guivisible")).toInt() != 0;
	RemoteLock lock(m_vst.data());
	m_vst->loadSettings(element);
	refreshParameters(false);
}

bool Vst2Plugin::openEditor(void* /*parentWindowHandle*/)
{
	if (!hasEditor()) { return false; }
	m_vst->showUI();
	return true;
}

void Vst2Plugin::closeEditor() { if (m_vst) { m_vst->hideUI(); } }
QSize Vst2Plugin::editorSize() const { return m_vst ? m_vst->editorSize() : QSize{}; }

void Vst2Plugin::setEditorResizeCallback(std::function<void(int32_t, int32_t)> callback)
{
	m_resizeCallback = std::move(callback);
}

} // namespace mxm
