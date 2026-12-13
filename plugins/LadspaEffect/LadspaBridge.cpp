/*
 * LadspaBridge.cpp - LADSPA adapter for the MXM plugin bridge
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

#include "LadspaBridge.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <new>

#include <QDataStream>
#include <QIODevice>

#include "AudioChannelLayout.h"
#include "Engine.h"
#include "Ladspa2MXM.h"
#include "LadspaControl.h"

namespace mxm
{

namespace
{

constexpr quint32 StateMagic = 0x4d584c44; // "MXLD"
constexpr quint16 StateVersion = 1;
constexpr int MaxStateControls = 1 << 16;

auto busLayoutForChannels(int channels) -> AudioChannelLayout
{
	return channels == 1 ? AudioChannelLayout::mono() : AudioChannelLayout::stereo();
}

auto buildBuses(int channels, bridge::BusDirection direction)
	-> std::vector<bridge::AudioBusInfo>
{
	std::vector<bridge::AudioBusInfo> buses;
	if (channels <= 0) { return buses; }

	const bool input = direction == bridge::BusDirection::Input;
	const QString prefix = input ? QStringLiteral("input") : QStringLiteral("output");
	const QString auxLabel = input ? QStringLiteral("Input") : QStringLiteral("Output");

	const int mainChannels = std::min(channels, 2);
	bridge::AudioBusInfo main;
	main.index = 0;
	main.id = prefix + QStringLiteral(":0");
	main.name = input ? QStringLiteral("Audio In") : QStringLiteral("Audio Out");
	main.channels = mainChannels;
	main.isMain = true;
	main.layout = busLayoutForChannels(mainChannels);
	buses.push_back(main);

	int offset = mainChannels;
	int aux = 0;
	while (offset < channels)
	{
		const int auxChannels = std::min(channels - offset, 2);
		bridge::AudioBusInfo bus;
		bus.index = static_cast<int32_t>(buses.size());
		bus.id = prefix + QStringLiteral(":aux:") + QString::number(aux);
		bus.name = QStringLiteral("Aux %1 %2").arg(auxLabel).arg(++aux);
		bus.channels = auxChannels;
		bus.isMain = false;
		bus.layout = busLayoutForChannels(auxChannels);
		buses.push_back(bus);
		offset += auxChannels;
	}
	return buses;
}

auto descriptorError(const LADSPA_Descriptor* descriptor) -> QString
{
	if (!descriptor) { return QStringLiteral("No LADSPA descriptor."); }
	if (!descriptor->run)
	{
		return QStringLiteral("LADSPA plugin %1 has no processor.")
			.arg(QString::fromUtf8(descriptor->Label ? descriptor->Label : ""));
	}
	if (!descriptor->instantiate)
	{
		return QStringLiteral("LADSPA plugin %1 cannot be instantiated.")
			.arg(QString::fromUtf8(descriptor->Label ? descriptor->Label : ""));
	}
	if (descriptor->PortCount > std::numeric_limits<uint16_t>::max())
	{
		return QStringLiteral("LADSPA plugin has too many ports.");
	}
	if (descriptor->PortCount > 0
		&& (!descriptor->PortDescriptors || !descriptor->PortRangeHints))
	{
		return QStringLiteral("LADSPA plugin has incomplete port metadata.");
	}
	for (unsigned long port = 0; port < descriptor->PortCount; ++port)
	{
		const auto portDescriptor = descriptor->PortDescriptors[port];
		const bool input = LADSPA_IS_PORT_INPUT(portDescriptor);
		const bool output = LADSPA_IS_PORT_OUTPUT(portDescriptor);
		if (!input && !output)
		{
			return QStringLiteral("LADSPA plugin has a port without a direction.");
		}
		if (!LADSPA_IS_PORT_AUDIO(portDescriptor)
			&& !LADSPA_IS_PORT_CONTROL(portDescriptor))
		{
			return QStringLiteral("LADSPA plugin has a port without a data type.");
		}
	}
	return {};
}

} // namespace

LadspaBridge::LadspaBridge(const ladspa_key_t& key)
{
	auto* manager = Engine::getLADSPAManager();
	m_descriptor = manager ? manager->getDescriptor(key) : nullptr;
	if (!m_descriptor)
	{
		fail(QStringLiteral("Unknown LADSPA plugin %1.").arg(key.second));
		return;
	}
	const auto error = descriptorError(m_descriptor);
	if (!error.isEmpty())
	{
		fail(error);
		return;
	}
	m_valid = true;
}

LadspaBridge::LadspaBridge(const LADSPA_Descriptor* descriptor)
	: m_descriptor(descriptor)
{
	const auto error = descriptorError(m_descriptor);
	if (!error.isEmpty())
	{
		fail(error);
		return;
	}
	m_valid = true;
}

LadspaBridge::~LadspaBridge()
{
	terminate();
	for (auto& ports : m_ports)
	{
		for (auto* port : ports) { delete port; }
	}
	m_ports.clear();
	m_portControls.clear();
}

int LadspaBridge::audioPortCount(const LADSPA_Descriptor* descriptor, bool input)
{
	if (!descriptor || !descriptor->PortDescriptors) { return 0; }

	int count = 0;
	for (unsigned long port = 0; port < descriptor->PortCount; ++port)
	{
		const auto portDescriptor = descriptor->PortDescriptors[port];
		if (LADSPA_IS_PORT_AUDIO(portDescriptor)
			&& (input ? LADSPA_IS_PORT_INPUT(portDescriptor)
				: LADSPA_IS_PORT_OUTPUT(portDescriptor)))
		{
			++count;
		}
	}
	return count;
}

bool LadspaBridge::isEffect(const LADSPA_Descriptor* descriptor)
{
	return audioPortCount(descriptor, true) > 0
		&& audioPortCount(descriptor, false) > 0;
}

QString LadspaBridge::name() const
{
	return m_descriptor && m_descriptor->Name
		? QString::fromUtf8(m_descriptor->Name) : QString();
}

QString LadspaBridge::vendor() const
{
	return m_descriptor && m_descriptor->Maker
		? QString::fromUtf8(m_descriptor->Maker) : QString();
}

void LadspaBridge::fail(const QString& error)
{
	m_error = error;
	m_valid = false;
}

void LadspaBridge::buildPorts()
{
	m_limitations.clear();
	m_portControls.clear();
	m_audioInputs = audioPortCount(m_descriptor, true);
	m_audioOutputs = audioPortCount(m_descriptor, false);

	// A mono effect keeps the historical MXM behaviour of processing the left
	// and right sides independently instead of collapsing the stereo track to
	// mono. Every other port count maps one instance through the bus.
	m_processors = (m_audioInputs == 1 && m_audioOutputs == 1) ? 2 : 1;

	const auto maxChannels = static_cast<int>(MaxChannelsPerAudioBuffer);
	m_busInputChannels = m_processors == 2
		? 2 : std::min(m_audioInputs, maxChannels);
	m_busOutputChannels = m_processors == 2
		? 2 : std::min(m_audioOutputs, maxChannels);

	if (m_audioInputs > maxChannels)
	{
		m_limitations << QStringLiteral(
			"LADSPA has %1 audio inputs; only the first %2 are connected.")
			.arg(m_audioInputs).arg(maxChannels);
	}
	if (m_audioOutputs > maxChannels)
	{
		m_limitations << QStringLiteral(
			"LADSPA has %1 audio outputs; only the first %2 are connected.")
			.arg(m_audioOutputs).arg(maxChannels);
	}
	if (m_busInputChannels > 2 || m_busOutputChannels > 2)
	{
		m_limitations << QStringLiteral(
			"LADSPA reports a flat audio port list. Channels after the main "
			"stereo pair are exposed as stereo auxiliary buses.");
	}
	if (m_busInputChannels % 2 != 0 && m_busInputChannels > 1)
	{
		m_limitations << QStringLiteral("The last LADSPA input auxiliary bus is mono.");
	}
	if (m_busOutputChannels % 2 != 0 && m_busOutputChannels > 1)
	{
		m_limitations << QStringLiteral("The last LADSPA output auxiliary bus is mono.");
	}

	m_inputBuses = buildBuses(m_busInputChannels, bridge::BusDirection::Input);
	m_outputBuses = buildBuses(m_busOutputChannels, bridge::BusDirection::Output);

	if (m_audioOutputs == 0)
	{
		fail(QStringLiteral("LADSPA plugin has no audio outputs."));
		return;
	}

	for (ch_cnt_t proc = 0; proc < m_processors; ++proc)
	{
		multi_proc_t ports;
		int controlId = 0;
		for (unsigned long port = 0; port < m_descriptor->PortCount; ++port)
		{
			auto* info = new port_desc_t;
			info->name = m_descriptor->PortNames && m_descriptor->PortNames[port]
				? QString::fromUtf8(m_descriptor->PortNames[port]) : QString();
			info->proc = proc;
			info->port_id = static_cast<uint16_t>(port);
			info->control_id = 0;
			info->rate = BufferRate::ControlRateOutput;
			info->data_type = BufferDataType::None;
			info->scale = 1.0f;
			info->max = 1.0f;
			info->min = 0.0f;
			info->def = 0.0f;
			info->value = 0.0f;
			info->suggests_logscale = false;
			info->buffer = nullptr;
			info->control = nullptr;

			const auto portDescriptor = m_descriptor->PortDescriptors[port];
			if (LADSPA_IS_PORT_AUDIO(portDescriptor))
			{
				info->rate = LADSPA_IS_PORT_INPUT(portDescriptor)
					? BufferRate::ChannelIn : BufferRate::ChannelOut;
			}
			else if (LADSPA_IS_PORT_INPUT(portDescriptor))
			{
				info->rate = BufferRate::ControlRateInput;
			}

			ports.append(info);
			if (info->rate == BufferRate::ControlRateInput)
			{
				info->control_id = static_cast<uint16_t>(controlId++);
				m_portControls.append(info);
			}
		}
		m_ports.append(ports);
	}
	m_layoutBuilt = true;
}

BufferDataType LadspaBridge::dataType(uint32_t port, float& scale, QString& name) const
{
	if (LadspaManager::isPortEnum(m_descriptor, port)) { return BufferDataType::Enum; }
	if (LadspaManager::isPortToggled(m_descriptor, port)) { return BufferDataType::Toggled; }
	if (LadspaManager::isPortInteger(m_descriptor, port)) { return BufferDataType::Integer; }

	const auto upperName = name.toUpper();
	for (const auto& unit : {QStringLiteral("(SECONDS)"), QStringLiteral("(S)")})
	{
		const auto location = upperName.indexOf(unit);
		if (location >= 0)
		{
			scale = 1000.0f;
			name.replace(location, unit.size(), QStringLiteral("(ms)"));
			return BufferDataType::Time;
		}
	}
	const auto milliseconds = upperName.indexOf(QStringLiteral("(MS)"));
	if (milliseconds >= 0)
	{
		name.replace(milliseconds, 4, QStringLiteral("(ms)"));
		return BufferDataType::Time;
	}
	return BufferDataType::Floating;
}

void LadspaBridge::updatePortMetadata()
{
	for (auto& ports : m_ports)
	{
		for (auto* info : ports)
		{
			if (info->rate != BufferRate::ControlRateInput)
			{
				info->data_type = BufferDataType::None;
				info->scale = 1.0f;
				info->max = 1.0f;
				info->min = 0.0f;
				info->def = 0.0f;
				info->value = 0.0f;
				continue;
			}

			float scale = 1.0f;
			QString name = m_descriptor->PortNames
				&& m_descriptor->PortNames[info->port_id]
				? QString::fromUtf8(m_descriptor->PortNames[info->port_id]) : QString();
			info->data_type = dataType(info->port_id, scale, name);
			info->name = name;
			info->scale = scale;
			info->suggests_logscale = LadspaManager::isPortLogarithmic(m_descriptor, info->port_id);

			const auto sampleRateDependent = LadspaManager::isPortSampleRateDependent(
				m_descriptor, info->port_id);
			const auto sampleRate = static_cast<float>(m_sampleRate);

			info->max = LadspaManager::upperBound(m_descriptor, info->port_id);
			if (info->max == NOHINT)
			{
				info->max = info->name.compare(QStringLiteral("GAIN"),
					Qt::CaseInsensitive) == 0 ? 10.0f : 1.0f;
			}
			if (sampleRateDependent) { info->max *= sampleRate; }

			info->min = LadspaManager::lowerBound(m_descriptor, info->port_id);
			if (info->min == NOHINT) { info->min = 0.0f; }
			if (sampleRateDependent) { info->min *= sampleRate; }

			info->def = LadspaManager::defaultSetting(m_descriptor, info->port_id);
			if (info->def == NOHINT)
			{
				info->def = info->data_type == BufferDataType::Toggled
					? 1.0f : (info->min + info->max) * 0.5f;
			}
			else if (sampleRateDependent)
			{
				info->def *= sampleRate;
			}

			info->max *= info->scale;
			info->min *= info->scale;
			info->def *= info->scale;
			info->value = info->def;
		}
	}
}

bool LadspaBridge::createInstances()
{
	if (!m_descriptor || !m_descriptor->instantiate
		|| !m_descriptor->connect_port || !m_descriptor->run)
	{
		fail(QStringLiteral("LADSPA plugin cannot be processed."));
		return false;
	}
	if (m_audioOutputs == 0)
	{
		fail(QStringLiteral("LADSPA plugin has no audio outputs."));
		return false;
	}

	const auto bufferSize = static_cast<size_t>(std::max<int32_t>(m_blockSize, 1));
	try
	{
		for (auto& ports : m_ports)
		{
			for (auto* info : ports)
			{
				const auto samples = info->rate == BufferRate::ChannelIn
					|| info->rate == BufferRate::ChannelOut ? bufferSize : 1;
				info->buffer = new LADSPA_Data[samples]();
			}
		}

		for (ch_cnt_t proc = 0; proc < m_processors; ++proc)
		{
			auto* handle = m_descriptor->instantiate(
				m_descriptor, static_cast<unsigned long>(m_sampleRate));
			if (!handle)
			{
				fail(QStringLiteral("Could not instantiate LADSPA plugin."));
				destroyInstances();
				return false;
			}
			m_handles.append(handle);
		}
	}
	catch (const std::bad_alloc&)
	{
		fail(QStringLiteral("Not enough memory for LADSPA buffers."));
		destroyInstances();
		return false;
	}

	for (ch_cnt_t proc = 0; proc < m_processors; ++proc)
	{
		for (auto* info : m_ports[proc])
		{
			m_descriptor->connect_port(m_handles[proc], info->port_id,
				info->buffer);
		}
	}
	m_valid = true;
	return true;
}

void LadspaBridge::destroyInstances()
{
	if (m_active) { setActive(false); }
	for (auto* handle : m_handles)
	{
		if (handle && m_descriptor && m_descriptor->cleanup)
		{
			m_descriptor->cleanup(handle);
		}
	}
	m_handles.clear();
	releaseBuffers();
}

void LadspaBridge::releaseBuffers()
{
	for (auto& ports : m_ports)
	{
		for (auto* info : ports)
		{
			delete[] info->buffer;
			info->buffer = nullptr;
		}
	}
}

bool LadspaBridge::initialize(double sampleRate, int32_t blockSize)
{
	const auto error = descriptorError(m_descriptor);
	if (!error.isEmpty())
	{
		fail(error);
		return false;
	}
	m_sampleRate = sampleRate > 0.0 ? sampleRate : 44100.0;
	m_blockSize = std::max<int32_t>(blockSize, 1);
	m_error.clear();
	m_valid = true;

	if (!m_layoutBuilt) { buildPorts(); }
	if (!m_valid) { return false; }

	destroyInstances();
	updatePortMetadata();
	if (m_audioOutputs == 0)
	{
		fail(QStringLiteral("LADSPA plugin has no audio outputs."));
		return false;
	}
	return createInstances();
}

void LadspaBridge::setActive(bool active)
{
	if (active == m_active) { return; }
	if (!active)
	{
		if (m_descriptor && m_descriptor->deactivate)
		{
			for (auto* handle : m_handles)
			{
				if (handle) { m_descriptor->deactivate(handle); }
			}
		}
		m_active = false;
		return;
	}

	if (!m_valid) { return; }
	if (m_descriptor && m_descriptor->activate)
	{
		for (auto* handle : m_handles)
		{
			if (handle) { m_descriptor->activate(handle); }
		}
	}
	m_active = true;
}

void LadspaBridge::terminate()
{
	destroyInstances();
	m_valid = false;
}

int32_t LadspaBridge::audioBusCount(bridge::BusDirection direction) const
{
	const auto& buses = direction == bridge::BusDirection::Input
		? m_inputBuses : m_outputBuses;
	return static_cast<int32_t>(buses.size());
}

bool LadspaBridge::audioBusInfo(bridge::BusDirection direction, int32_t index,
	bridge::AudioBusInfo& out) const
{
	const auto& buses = direction == bridge::BusDirection::Input
		? m_inputBuses : m_outputBuses;
	if (index < 0 || index >= static_cast<int32_t>(buses.size())) { return false; }
	out = buses[static_cast<std::size_t>(index)];
	return true;
}

void LadspaBridge::process(float* const* inputs, float* const* outputs,
	int32_t numSamples, const bridge::ProcessContext&)
{
	if (!m_valid || !m_active) { return; }
	if (m_handles.size() < static_cast<int>(m_processors)) { return; }

	const auto frames = std::min<int32_t>(numSamples, m_blockSize);
	if (frames <= 0) { return; }

	int inputChannel = 0;
	int outputChannel = 0;
	for (ch_cnt_t proc = 0; proc < m_processors; ++proc)
	{
		for (auto* info : m_ports[proc])
		{
			switch (info->rate)
			{
			case BufferRate::ChannelIn:
				if (inputs && inputChannel < m_busInputChannels
					&& inputs[inputChannel])
				{
					std::copy_n(inputs[inputChannel], frames, info->buffer);
				}
				else
				{
					std::fill_n(info->buffer, frames, 0.0f);
				}
				++inputChannel;
				break;
			case BufferRate::ChannelOut:
				std::fill_n(info->buffer, frames, 0.0f);
				break;
			case BufferRate::ControlRateInput:
				info->buffer[0] = static_cast<LADSPA_Data>(
					uiControlValue(*info) / (info->scale != 0.0f ? info->scale : 1.0f));
				break;
			default:
				break;
			}
		}
	}

	for (ch_cnt_t proc = 0; proc < m_processors; ++proc)
	{
		if (m_handles[proc]) { m_descriptor->run(m_handles[proc], frames); }
	}

	for (ch_cnt_t proc = 0; proc < m_processors; ++proc)
	{
		for (auto* info : m_ports[proc])
		{
			if (info->rate != BufferRate::ChannelOut) { continue; }
			if (outputs && outputChannel < m_busOutputChannels
				&& outputs[outputChannel])
			{
				std::copy_n(info->buffer, frames, outputs[outputChannel]);
			}
			++outputChannel;
		}
	}
}

LADSPA_Data LadspaBridge::uiControlValue(const port_desc_t& port) const
{
	return port.control ? port.control->value() : port.value;
}

void LadspaBridge::setControl(int control, LADSPA_Data value)
{
	if (control < 0 || control >= static_cast<int>(m_portControls.size())) { return; }
	auto* port = m_portControls[control];
	if (port->control) { port->control->setValue(value); }
	else { port->value = value; }
}

LADSPA_Data LadspaBridge::controlValue(int control) const
{
	if (control < 0 || control >= static_cast<int>(m_portControls.size())) { return 0.0f; }
	return uiControlValue(*m_portControls[control]);
}

bool LadspaBridge::saveState(QByteArray& out)
{
	QByteArray data;
	QDataStream stream(&data, QIODevice::WriteOnly);
	stream.setFloatingPointPrecision(QDataStream::SinglePrecision);
	stream << StateMagic << StateVersion
		<< static_cast<quint32>(m_portControls.size());
	for (const auto* port : m_portControls)
	{
		stream << static_cast<quint32>(port->port_id)
			<< static_cast<quint32>(port->proc)
			<< static_cast<float>(uiControlValue(*port));
	}
	out = data;
	return stream.status() == QDataStream::Ok;
}

bool LadspaBridge::loadState(const QByteArray& in)
{
	if (in.isEmpty()) { return false; }

	QDataStream stream(in);
	stream.setFloatingPointPrecision(QDataStream::SinglePrecision);
	quint32 magic = 0;
	quint16 version = 0;
	quint32 count = 0;
	stream >> magic >> version >> count;
	if (stream.status() != QDataStream::Ok || magic != StateMagic
		|| version != StateVersion || count > MaxStateControls)
	{
		return false;
	}

	for (quint32 index = 0; index < count; ++index)
	{
		quint32 portId = 0;
		quint32 proc = 0;
		float value = 0.0f;
		stream >> portId >> proc >> value;
		if (stream.status() != QDataStream::Ok) { return false; }
		if (!std::isfinite(value)) { continue; }

		for (auto* port : m_portControls)
		{
			if (port->port_id != portId || port->proc != proc) { continue; }
			if (port->control) { port->control->setValue(value); }
			else { port->value = value; }
			break;
		}
	}
	return true;
}

} // namespace mxm
