/*
 * MxmPluginBridge.cpp - format-neutral LMMS-side mapping of the plugin bridge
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

#include "MxmPluginBridge.h"

#include <algorithm>
#include <cmath>
#include <limits>

#include <QDomDocument>
#include <QDomElement>

#include "AudioEngine.h"
#include "Engine.h"
#include "Midi.h"
#include "MidiEvent.h"
#include "SampleFrame.h"
#include "Song.h"
#include "ValueBuffer.h"

namespace mxm
{

namespace
{

constexpr float kFoldGain = 0.70710678f;  // -3 dB
constexpr float kLfeFoldGain = 0.5f;      // -6 dB

auto findRoleChannel(const AudioChannelLayout& layout, SpeakerRole role) -> int
{
	if (role == SpeakerRole::Unknown) { return -1; }
	for (ch_cnt_t channel = 0; channel < layout.channels(); ++channel)
	{
		if (layout.role(channel) == role) { return channel; }
	}
	return -1;
}

auto frontChannel(const AudioChannelLayout& layout, int fallback) -> int
{
	if (const int frontLeft = findRoleChannel(layout, SpeakerRole::FrontLeft); frontLeft >= 0)
	{
		return frontLeft;
	}
	return layout.channels() == 0 ? -1 : std::min(fallback, static_cast<int>(layout.channels()) - 1);
}

//! Maps a host layout into the plugin's flat input channel list by speaker role.
template<class SampleAt>
void copyInputToPlugin(float* dst, int32_t stride, int pluginChannels,
	f_cnt_t frames, const AudioChannelLayout& hostLayout, SampleAt sampleAt)
{
	const auto pluginLayout = AudioChannelLayout::standard(static_cast<ch_cnt_t>(pluginChannels));
	for (int pluginChannel = 0; pluginChannel < pluginChannels; ++pluginChannel)
	{
		const auto role = pluginLayout.role(static_cast<ch_cnt_t>(pluginChannel));
		int hostChannel = findRoleChannel(hostLayout, role);
		if (hostChannel < 0)
		{
			if (pluginChannels == 1) { hostChannel = frontChannel(hostLayout, 0); }
			else if ((hostLayout.isDiscrete() || role == SpeakerRole::Unknown)
				&& pluginChannel < hostLayout.channels())
			{
				hostChannel = pluginChannel;
			}
			else if (hostLayout.channels() == 1
				&& (role == SpeakerRole::FrontLeft || role == SpeakerRole::FrontRight))
			{
				hostChannel = 0;
			}
		}

		float* out = dst + pluginChannel * stride;
		if (hostChannel < 0)
		{
			std::fill_n(out, frames, 0.0f);
			continue;
		}
		for (f_cnt_t frame = 0; frame < frames; ++frame)
		{
			out[frame] = sampleAt(static_cast<ch_cnt_t>(hostChannel), frame);
		}
	}
}

/**
 * Maps the plugin's flat output channel list into a host layout.
 *
 * store(channel, frame, value, add) either overwrites or adds one sample.
 */
template<class Store>
void copyOutputFromPlugin(const float* src, int32_t stride, int pluginChannels,
	f_cnt_t frames, const AudioChannelLayout& hostLayout, Store store)
{
	const auto pluginLayout = AudioChannelLayout::standard(static_cast<ch_cnt_t>(pluginChannels));
	for (int pluginChannel = 0; pluginChannel < pluginChannels; ++pluginChannel)
	{
		const auto role = pluginLayout.role(static_cast<ch_cnt_t>(pluginChannel));
		int hostChannel = findRoleChannel(hostLayout, role);
		const float* in = src + pluginChannel * stride;

		// A mono plugin output keeps the historical stereo behaviour: the same
		// signal goes to both front channels when there is no centre channel.
		if (hostChannel < 0 && pluginChannels == 1)
		{
			const int left = frontChannel(hostLayout, 0);
			const int frontRight = findRoleChannel(hostLayout, SpeakerRole::FrontRight);
			const int right = frontRight >= 0 ? frontRight
				: (hostLayout.isDiscrete() && hostLayout.channels() > 1 ? 1 : -1);
			for (f_cnt_t frame = 0; frame < frames; ++frame)
			{
				if (left >= 0) { store(static_cast<ch_cnt_t>(left), frame, in[frame], false); }
				if (right >= 0 && right != left)
				{
					store(static_cast<ch_cnt_t>(right), frame, in[frame], false);
				}
			}
			continue;
		}

		if (hostChannel < 0 && (hostLayout.isDiscrete() || role == SpeakerRole::Unknown)
			&& pluginChannel < hostLayout.channels())
		{
			hostChannel = pluginChannel;
		}

		if (hostChannel >= 0)
		{
			for (f_cnt_t frame = 0; frame < frames; ++frame)
			{
				store(static_cast<ch_cnt_t>(hostChannel), frame, in[frame], false);
			}
			continue;
		}

		// Fold plugin channels the destination cannot represent into its front
		// pair instead of truncating them.
		const int left = frontChannel(hostLayout, 0);
		const int right = findRoleChannel(hostLayout, SpeakerRole::FrontRight);
		const float gain = role == SpeakerRole::Lfe ? kLfeFoldGain : kFoldGain;
		for (f_cnt_t frame = 0; frame < frames; ++frame)
		{
			if (left >= 0) { store(static_cast<ch_cnt_t>(left), frame, in[frame] * gain, true); }
			if (right >= 0 && right != left)
			{
				store(static_cast<ch_cnt_t>(right), frame, in[frame] * gain, true);
			}
		}
	}
}

} // namespace

MxmPluginBridge::MxmPluginBridge(Model* meAsModel, std::unique_ptr<bridge::IPlugin> plugin)
	: m_meAsModel(meAsModel)
	, m_plugin(std::move(plugin))
{
	if (m_plugin)
	{
		m_plugin->setHost(this);
	}
}

MxmPluginBridge::~MxmPluginBridge()
{
	if (m_plugin)
	{
		m_plugin->closeEditor();
		m_plugin->terminate();
	}
}

void MxmPluginBridge::init()
{
	if (m_plugin && m_plugin->isValid())
	{
		createParameterModels();
		syncModelsFromPlugin();
	}
}

void MxmPluginBridge::createParameterModels()
{
	const int count = m_plugin->parameterCount();
	m_parameters.reserve(static_cast<std::size_t>(count));
	for (int i = 0; i < count; ++i)
	{
		bridge::ParameterInfo info;
		if (!m_plugin->parameterInfo(i, info))
		{
			continue;
		}
		if (info.flags & (bridge::ParameterInfo::IsHidden | bridge::ParameterInfo::IsReadOnly
			| bridge::ParameterInfo::IsProgramChange))
		{
			continue;
		}

		AutomatableModel* model = nullptr;
		if (info.stepCount == 1)
		{
			model = new BoolModel(info.defaultNormalizedValue >= 0.5f, m_meAsModel, info.name);
		}
		else if (info.stepCount > 1)
		{
			const int def = static_cast<int>(std::lround(info.defaultNormalizedValue * info.stepCount));
			model = new IntModel(def, 0, info.stepCount, m_meAsModel, info.name);
		}
		else
		{
			model = new FloatModel(info.defaultNormalizedValue, 0.0f, 1.0f, 0.001f, m_meAsModel, info.name);
		}

		const int index = static_cast<int>(m_parameters.size());
		m_parameters.push_back({info.id, info.stepCount, model});
		m_pending.emplace_back(false);

		QObject::connect(model, &AutomatableModel::dataChanged,
			[this, index]() { onParameterModelChanged(index); });	}
}

AutomatableModel* MxmPluginBridge::parameterModel(int index) const
{
	return m_parameters[static_cast<std::size_t>(index)].model;
}

QString MxmPluginBridge::parameterName(int index) const
{
	return m_parameters[static_cast<std::size_t>(index)].model->displayName();
}

uint32_t MxmPluginBridge::parameterId(int index) const
{
	return m_parameters[static_cast<std::size_t>(index)].id;
}

float MxmPluginBridge::fromModelValue(int index, float modelValue) const
{
	const Parameter& p = m_parameters[static_cast<std::size_t>(index)];
	if (p.stepCount > 1)
	{
		return modelValue / static_cast<float>(p.stepCount);
	}
	return modelValue;
}

float MxmPluginBridge::normalizedValue(int index) const
{
	const Parameter& p = m_parameters[static_cast<std::size_t>(index)];
	return fromModelValue(index, p.model->value<float>());
}

void MxmPluginBridge::setModelFromNormalized(int index, float normalized, bool markPending)
{
	Parameter& p = m_parameters[static_cast<std::size_t>(index)];
	if (p.stepCount == 1)
	{
		static_cast<BoolModel*>(p.model)->setValue(normalized >= 0.5f);
	}
	else if (p.stepCount > 1)
	{
		static_cast<IntModel*>(p.model)->setValue(
			static_cast<int>(std::lround(normalized * static_cast<float>(p.stepCount))));
	}
	else
	{
		static_cast<FloatModel*>(p.model)->setValue(normalized);
	}
}

void MxmPluginBridge::onParameterModelChanged(int index)
{
	if (m_loading || m_syncingFromPlugin.load(std::memory_order_relaxed))
	{
		return;
	}

	m_pending[static_cast<std::size_t>(index)].store(true, std::memory_order_relaxed);

	// Deliver the change immediately while the transport is stopped so the
	// plugin reflects it without a process() call. Automation only runs while
	// playing or exporting, so this branch is only taken on the UI thread.
	Song* song = Engine::getSong();
	if (!song || song->isStopped())
	{
		m_plugin->setParameterValue(m_parameters[static_cast<std::size_t>(index)].id,
			normalizedValue(index));
	}
}

void MxmPluginBridge::parameterEdited(uint32_t id, float valueNormalized)
{
	for (std::size_t i = 0; i < m_parameters.size(); ++i)
	{
		if (m_parameters[i].id == id)
		{
			m_syncingFromPlugin.store(true, std::memory_order_relaxed);
			setModelFromNormalized(static_cast<int>(i), valueNormalized, false);
			m_syncingFromPlugin.store(false, std::memory_order_relaxed);
			return;
		}
	}
}

void MxmPluginBridge::restartRequested(int32_t /*flags*/)
{
}

void MxmPluginBridge::queueAllPendingParameters()
{
	const int frames = Engine::audioEngine()->framesPerPeriod();
	for (std::size_t i = 0; i < m_parameters.size(); ++i)
	{
		if (!m_pending[i].exchange(false, std::memory_order_relaxed))
		{
			continue;
		}

		const Parameter& p = m_parameters[i];
		if (const ValueBuffer* vb = p.model->valueBuffer())
		{
			float prev = std::numeric_limits<float>::quiet_NaN();
			const int n = std::min(frames, vb->length());
			for (int f = 0; f < n; ++f)
			{
				const float v = fromModelValue(static_cast<int>(i), vb->value(f));
				if (v != prev)
				{
					m_plugin->queueParameterChange(p.id, v, f);
					prev = v;
				}
			}
		}
		else
		{
			m_plugin->queueParameterChange(p.id, normalizedValue(static_cast<int>(i)), 0);
		}
	}
}

void MxmPluginBridge::syncModelsFromPlugin()
{
	for (std::size_t i = 0; i < m_parameters.size(); ++i)
	{
		setModelFromNormalized(static_cast<int>(i),
			m_plugin->parameterValue(m_parameters[i].id), false);
	}
}

void MxmPluginBridge::ensureInitialized()
{
	if (!m_plugin || !m_plugin->isValid())
	{
		return;
	}

	AudioEngine* audioEngine = Engine::audioEngine();
	const double sampleRate = audioEngine ? audioEngine->outputSampleRate() : 44100.0;
	const int32_t blockSize = audioEngine ? audioEngine->framesPerPeriod() : 256;

	if (m_initialized && sampleRate == m_initializedSampleRate && blockSize == m_initializedBlockSize)
	{
		return;
	}

	if (m_initialized)
	{
		m_plugin->setActive(false);
	}

	if (!m_plugin->initialize(sampleRate, blockSize))
	{
		return;
	}

	m_initialized = true;
	m_initializedSampleRate = sampleRate;
	m_initializedBlockSize = blockSize;

	const int in = m_plugin->audioInputCount();
	const int out = m_plugin->audioOutputCount();
	m_inputBuffers.assign(static_cast<std::size_t>(in * blockSize), 0.0f);
	m_outputBuffers.assign(static_cast<std::size_t>(out * blockSize), 0.0f);
	m_inputPtrs.resize(static_cast<std::size_t>(in));
	m_outputPtrs.resize(static_cast<std::size_t>(out));
	for (int i = 0; i < in; ++i)
	{
		m_inputPtrs[static_cast<std::size_t>(i)] = m_inputBuffers.data() + i * blockSize;
	}
	for (int i = 0; i < out; ++i)
	{
		m_outputPtrs[static_cast<std::size_t>(i)] = m_outputBuffers.data() + i * blockSize;
	}

	m_plugin->setActive(true);
}

void MxmPluginBridge::copyBuffersFromLmms(const SampleFrame* buf, f_cnt_t frames)
{
	if (!m_initialized || !m_plugin) { return; }

	const int in = m_plugin->audioInputCount();
	if (in == 0) { return; }

	const auto count = std::min<f_cnt_t>(frames, static_cast<f_cnt_t>(m_initializedBlockSize));
	copyInputToPlugin(m_inputBuffers.data(), m_initializedBlockSize, in, count,
		AudioChannelLayout::stereo(),
		[buf](ch_cnt_t channel, f_cnt_t frame) {
			return channel == 0 ? buf[frame].left() : buf[frame].right();
		});
}

void MxmPluginBridge::copyBuffersFromLmms(PlanarBufferView<const float> src,
	const AudioChannelLayout& srcLayout, f_cnt_t frames)
{
	if (!m_initialized || !m_plugin || src.empty()) { return; }

	const int in = m_plugin->audioInputCount();
	if (in == 0) { return; }

	// The view is authoritative for the available channels; a mismatched layout
	// falls back to discrete index mapping instead of reading out of bounds.
	const auto layout = srcLayout.channels() <= src.channels()
		? srcLayout : AudioChannelLayout::discrete(src.channels());
	const auto count = std::min({frames, static_cast<f_cnt_t>(m_initializedBlockSize), src.frames()});
	copyInputToPlugin(m_inputBuffers.data(), m_initializedBlockSize, in, count, layout,
		[src](ch_cnt_t channel, f_cnt_t frame) { return src.sample(channel, frame); });
}

void MxmPluginBridge::copyBuffersToLmms(SampleFrame* buf, f_cnt_t frames) const
{
	const int out = m_plugin ? m_plugin->audioOutputCount() : 0;
	if (!m_initialized || out == 0)
	{
		zeroSampleFrames(buf, frames);
		return;
	}

	const auto count = std::min<f_cnt_t>(frames, static_cast<f_cnt_t>(m_initializedBlockSize));
	copyOutputFromPlugin(m_outputBuffers.data(), m_initializedBlockSize, out, count,
		AudioChannelLayout::stereo(),
		[buf](ch_cnt_t channel, f_cnt_t frame, float value, bool add) {
			if (channel == 0)
			{
				buf[frame].setLeft(add ? buf[frame].left() + value : value);
			}
			else
			{
				buf[frame].setRight(add ? buf[frame].right() + value : value);
			}
		});
}

void MxmPluginBridge::copyBuffersToLmms(PlanarBufferView<float> dst,
	const AudioChannelLayout& dstLayout, f_cnt_t frames) const
{
	if (dst.empty()) { return; }

	const int out = m_plugin ? m_plugin->audioOutputCount() : 0;
	if (!m_initialized || out == 0)
	{
		for (ch_cnt_t channel = 0; channel < dst.channels(); ++channel)
		{
			std::fill_n(dst.bufferPtr(channel), dst.frames(), 0.0f);
		}
		return;
	}

	const auto layout = dstLayout.channels() <= dst.channels()
		? dstLayout : AudioChannelLayout::discrete(dst.channels());
	const auto count = std::min({frames, static_cast<f_cnt_t>(m_initializedBlockSize), dst.frames()});
	copyOutputFromPlugin(m_outputBuffers.data(), m_initializedBlockSize, out, count, layout,
		[dst](ch_cnt_t channel, f_cnt_t frame, float value, bool add) {
			float& sample = dst.bufferPtr(channel)[frame];
			sample = add ? sample + value : value;
		});
}

int MxmPluginBridge::audioBusCount(bridge::BusDirection direction) const
{
	if (!m_plugin) { return 0; }
	if (auto* provider = dynamic_cast<bridge::IAudioBusInfoProvider*>(m_plugin.get()))
	{
		return provider->audioBusCount(direction);
	}
	const int channels = direction == bridge::BusDirection::Input
		? m_plugin->audioInputCount() : m_plugin->audioOutputCount();
	return channels > 0 ? 1 : 0;
}

bool MxmPluginBridge::audioBusInfo(bridge::BusDirection direction, int index,
	bridge::AudioBusInfo& out) const
{
	if (!m_plugin) { return false; }
	if (auto* provider = dynamic_cast<bridge::IAudioBusInfoProvider*>(m_plugin.get()))
	{
		return provider->audioBusInfo(direction, index, out);
	}
	if (index != 0) { return false; }

	const int channels = direction == bridge::BusDirection::Input
		? m_plugin->audioInputCount() : m_plugin->audioOutputCount();
	if (channels <= 0) { return false; }

	out = {};
	out.index = 0;
	out.name = QStringLiteral("Main");
	out.channels = channels;
	out.isMain = true;
	return true;
}

QStringList MxmPluginBridge::audioBusLimitations() const
{
	QStringList limitations;
	if (!m_plugin) { return limitations; }

	const bool hasBuses = audioBusCount(bridge::BusDirection::Input) > 0
		|| audioBusCount(bridge::BusDirection::Output) > 0;
	if (!hasBuses) { return limitations; }

	if (dynamic_cast<bridge::IAudioBusInfoProvider*>(m_plugin.get()) == nullptr)
	{
		limitations << QStringLiteral(
			"The plugin adapter does not expose audio bus identities; only its main audio bus is connected.");
		return limitations;
	}

	const auto describeUnconnected = [this, &limitations](
		bridge::BusDirection direction, const QString& kind, const QString& note)
	{
		const int count = audioBusCount(direction);
		for (int index = 1; index < count; ++index)
		{
			bridge::AudioBusInfo info;
			if (!audioBusInfo(direction, index, info)) { continue; }
			limitations << QStringLiteral("Audio %1 bus %2 \"%3\" (%4 ch) is not connected; %5")
				.arg(kind).arg(index).arg(info.name).arg(info.channels).arg(note);
		}
	};

	describeUnconnected(bridge::BusDirection::Input, QStringLiteral("input"),
		QStringLiteral("auxiliary and sidechain input buses are not supported."));
	describeUnconnected(bridge::BusDirection::Output, QStringLiteral("output"),
		QStringLiteral("auxiliary output buses are ignored."));
	limitations << QStringLiteral(
		"Plugin bus speaker roles are inferred from the standard layout for their channel count; adapter-specific arrangements are not reported.");
	return limitations;
}

void MxmPluginBridge::run(f_cnt_t frames)
{
	if (!m_initialized)
	{
		ensureInitialized();
	}
	if (!m_initialized || !m_plugin->isValid())
	{
		return;
	}

	// Drain pending note events into the plugin.
	std::vector<bridge::NoteEvent> events;
	{
		std::lock_guard<std::mutex> lock(m_eventMutex);
		events.swap(m_pendingEvents);
	}
	for (const bridge::NoteEvent& e : events)
	{
		if (e.type == bridge::NoteEvent::Type::NoteOn)
		{
			m_plugin->noteOn(e.sampleOffset, e.channel, e.pitch, e.velocity);
		}
		else
		{
			m_plugin->noteOff(e.sampleOffset, e.channel, e.pitch, e.velocity);
		}
	}

	queueAllPendingParameters();

	bridge::ProcessContext ctx;
	Song* song = Engine::getSong();
	AudioEngine* audioEngine = Engine::audioEngine();
	ctx.sampleRate = audioEngine ? audioEngine->outputSampleRate() : 44100.0;
	if (song)
	{
		ctx.projectTimeSamples = song->getFrames();
		ctx.continousTimeSamples = song->getFrames();
		ctx.projectTimeMusic = song->getPlayPos().getTicks() / 48.0;
		ctx.barPositionMusic = song->getPlayPos().getBar()
			* (TimePos::ticksPerBar(song->getTimeSigModel()) / 48.0);
		ctx.tempo = song->getTempo();
		ctx.timeSigNumerator = song->getTimeSigModel().getNumerator();
		ctx.timeSigDenominator = song->getTimeSigModel().getDenominator();
		ctx.playing = song->isPlaying() || song->isExporting();
		ctx.recording = song->recording().isCapturing();
	}

	m_plugin->process(m_inputPtrs.empty() ? nullptr : m_inputPtrs.data(),
		m_outputPtrs.empty() ? nullptr : m_outputPtrs.data(), static_cast<int32_t>(frames), ctx);
}

void MxmPluginBridge::handleMidiEvent(const MidiEvent& event, f_cnt_t offset)
{
	if (!m_plugin || !m_plugin->isValid())
	{
		return;
	}

	bridge::NoteEvent ne;
	ne.sampleOffset = static_cast<int32_t>(offset);
	ne.channel = static_cast<int16_t>(event.channel());

	switch (event.type())
	{
	case MidiNoteOn:
		if (event.velocity() > 0)
		{
			ne.type = bridge::NoteEvent::Type::NoteOn;
			ne.pitch = static_cast<int16_t>(event.key());
			ne.velocity = event.velocity() / 127.0f;
		}
		else
		{
			ne.type = bridge::NoteEvent::Type::NoteOff;
			ne.pitch = static_cast<int16_t>(event.key());
			ne.velocity = 0.0f;
		}
		break;
	case MidiNoteOff:
		ne.type = bridge::NoteEvent::Type::NoteOff;
		ne.pitch = static_cast<int16_t>(event.key());
		ne.velocity = 0.0f;
		break;
	default:
		return;
	}

	std::lock_guard<std::mutex> lock(m_eventMutex);
	m_pendingEvents.push_back(ne);
}

//------------------------------------------------------------------------

void MxmPluginBridge::saveSettings(QDomDocument& doc, QDomElement& that)
{
	// Persist the plugin's binary state.
	QByteArray state;
	if (m_plugin->saveState(state) && !state.isEmpty())
	{
		QDomElement stateElement = doc.createElement("state");
		stateElement.setAttribute("encoding", "base64");
		stateElement.appendChild(doc.createTextNode(QString::fromLatin1(state.toBase64())));
		that.appendChild(stateElement);
	}

	// Persist the automatable parameter models (values, automation linkage).
	QDomElement models = doc.createElement("models");
	that.appendChild(models);
	for (std::size_t i = 0; i < m_parameters.size(); ++i)
	{
		m_parameters[i].model->saveSettings(doc, models,
			QStringLiteral("param%1").arg(i));
	}
}

void MxmPluginBridge::loadSettings(const QDomElement& that)
{
	m_loading = true;

	// Restore the plugin's binary state first.
	const QDomElement stateElement = that.firstChildElement("state");
	if (!stateElement.isNull())
	{
		const QByteArray state = QByteArray::fromBase64(stateElement.text().toLatin1());
		m_plugin->loadState(state);
	}

	// Restore the parameter models (values + automation).
	const QDomElement models = that.firstChildElement("models");
	if (!models.isNull())
	{
		for (std::size_t i = 0; i < m_parameters.size(); ++i)
		{
			m_parameters[i].model->loadSettings(models,
				QStringLiteral("param%1").arg(i));
		}
	}

	// Sync the models with the authoritative restored plugin state.
	syncModelsFromPlugin();

	m_loading = false;
}

//------------------------------------------------------------------------

void MxmPluginBridge::openEditor(void* windowHandle)
{
	if (m_plugin)
	{
		m_plugin->openEditor(windowHandle);
	}
}

void MxmPluginBridge::closeEditor()
{
	if (m_plugin)
	{
		m_plugin->closeEditor();
	}
}

QSize MxmPluginBridge::editorSize() const
{
	return m_plugin ? m_plugin->editorSize() : QSize(0, 0);
}

bool MxmPluginBridge::editorIsResizable() const
{
	return m_plugin && m_plugin->editorIsResizable();
}

void MxmPluginBridge::setEditorResizeCallback(std::function<void(int32_t, int32_t)> cb)
{
	if (m_plugin)
	{
		m_plugin->setEditorResizeCallback(std::move(cb));
	}
}

} // namespace mxm
