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
#include <utility>

#include <QCoreApplication>
#include <QDomDocument>
#include <QDomElement>
#include <QThread>

#include "AudioEngine.h"
#include "ComboBoxModel.h"
#include "Engine.h"
#include "Midi.h"
#include "MidiEvent.h"
#include "Mixer.h"
#include "Model.h"
#include "Plugin.h"
#include "ProjectWorkingState.h"
#include "Song.h"
#include "Track.h"
#include "ValueBuffer.h"

namespace mxm
{

namespace
{

auto findRoleChannel(const AudioChannelLayout& layout, SpeakerRole role) -> int
{
	if (role == SpeakerRole::Unknown) { return -1; }
	for (ch_cnt_t channel = 0; channel < layout.channels(); ++channel)
		if (layout.role(channel) == role) { return channel; }
	return -1;
}

auto frontChannel(const AudioChannelLayout& layout, int fallback) -> int
{
	if (const int frontLeft = findRoleChannel(layout, SpeakerRole::FrontLeft); frontLeft >= 0)
		return frontLeft;
	return layout.channels() == 0 ? -1 : std::min(fallback, static_cast<int>(layout.channels()) - 1);
}

auto directionName(bridge::BusDirection direction) -> QString
{
	return direction == bridge::BusDirection::Input ? QStringLiteral("input") : QStringLiteral("output");
}

//! Parsed leading numeric token from a plugin-formatted value string.
struct DisplayNumber
{
	bool valid = false;
	bool integer = false;
	double value = 0.0;
	QString suffix;
};

//! Parses strings such as "-36.00 dB", "25 %" or "-3". Labels such as "2 > 1" are not numbers.
auto parseDisplayNumber(const QString& text) -> DisplayNumber
{
	const QString trimmed = text.trimmed();
	int pos = 0;
	const int len = trimmed.size();
	if (pos < len && (trimmed.at(pos) == QLatin1Char('+') || trimmed.at(pos) == QLatin1Char('-')))
		++pos;
	bool hasDigit = false;
	const auto scanDigits = [&]
	{
		while (pos < len && trimmed.at(pos).isDigit()) { hasDigit = true; ++pos; }
	};
	scanDigits();
	bool hasDecimal = false;
	if (pos < len && trimmed.at(pos) == QLatin1Char('.'))
	{
		hasDecimal = true;
		++pos;
		scanDigits();
	}
	if (!hasDigit) { return {}; }
	bool ok = false;
	const double value = trimmed.mid(0, pos).toDouble(&ok);
	if (!ok) { return {}; }

	const QString suffix = trimmed.mid(pos).trimmed();
	// A unit tail containing another number or comparison operator is an enum label,
	// not a numeric measurement (e.g. Surge's "2 > 1" FM routing mode).
	for (const QChar ch : suffix)
	{
		if (ch.isDigit() || ch == QLatin1Char('<') || ch == QLatin1Char('>')
			|| ch == QLatin1Char('=') || ch == QLatin1Char('|'))
			return {};
	}
	return {true, !hasDecimal, value, suffix};
}

auto isBoolLikeLabels(const QStringList& labels) -> bool
{
	if (labels.size() != 2) { return false; }
	QString a = labels[0].trimmed().toLower();
	QString b = labels[1].trimmed().toLower();
	if (a > b) { std::swap(a, b); }
	static const QStringList boolPairs = {
		QStringLiteral("off|on"), QStringLiteral("no|yes"), QStringLiteral("false|true"),
		QStringLiteral("disabled|enabled"), QStringLiteral("inactive|active"),
		QStringLiteral("bypass|active"), QStringLiteral("0|1")};
	return boolPairs.contains(a + QLatin1Char('|') + b);
}

auto isVerticalSliderParameter(const QString& name, const QString& group) -> bool
{
	const auto containsAny = [](const QString& text, const QStringList& keys)
	{
		return std::any_of(keys.cbegin(), keys.cend(),
			[&text](const QString& key) { return text.contains(key); });
	};
	static const QStringList stages = {
		QStringLiteral("attack"), QStringLiteral("decay"), QStringLiteral("sustain"),
		QStringLiteral("release"), QStringLiteral("hold"), QStringLiteral("delay")};
	static const QStringList contexts = {
		QStringLiteral("envelope"), QStringLiteral("lfo"), QStringLiteral("modulator")};
	const QString lowerName = name.toLower();
	const QString lowerGroup = group.toLower();
	return containsAny(lowerName, stages)
		&& (containsAny(lowerGroup, contexts) || containsAny(lowerName, contexts)
			|| lowerName.contains(QStringLiteral(" eg "))
			|| lowerName.startsWith(QStringLiteral("eg ")));
}

auto isSegmentedChoiceSet(const QStringList& choices) -> bool
{
	if (choices.size() < 2 || choices.size() > 5) { return false; }
	int totalChars = 0;
	for (const QString& choice : choices)
	{
		const int chars = choice.trimmed().size();
		if (chars > 14) { return false; }
		totalChars += chars;
	}
	return totalChars <= 36;
}

struct InferredParameter
{
	enum class Kind
	{
		Continuous,
		Boolean,
		Integer,
		Enumeration
	};

	Kind kind = Kind::Continuous;
	int32_t stepCount = 0;
	QStringList choices;
	bool hasFormatting = false;
};

//! Derives control type and enum choices from standard metadata and a plugin's
//! own human-readable value formatting (without plugin-specific hard coding).
auto inferParameter(const bridge::IPlugin* plugin, const bridge::ParameterInfo& info) -> InferredParameter
{
	InferredParameter result;
	if (!plugin) { return result; }
	const auto formatAt = [plugin, id = info.id](float normalized)
	{
		return plugin->formatParameterValue(id, std::clamp(normalized, 0.0f, 1.0f)).trimmed();
	};

	if (info.stepCount == 1)
	{
		result.kind = InferredParameter::Kind::Boolean;
		result.stepCount = 1;
		return result;
	}
	if (info.stepCount > 1)
	{
		result.kind = InferredParameter::Kind::Integer;
		result.stepCount = info.stepCount;
		if (info.stepCount <= 64)
		{
			QStringList labels;
			bool anyNonNumeric = false;
			for (int32_t step = 0; step <= info.stepCount; ++step)
			{
				const QString label = formatAt(static_cast<float>(step) / static_cast<float>(info.stepCount));
				if (label.isEmpty() || labels.contains(label)) { break; }
				anyNonNumeric = anyNonNumeric || !parseDisplayNumber(label).valid;
				labels.append(label);
			}
			if (labels.size() == info.stepCount + 1 && anyNonNumeric)
			{
				result.kind = InferredParameter::Kind::Enumeration;
				result.choices = std::move(labels);
				result.hasFormatting = true;
			}
		}
		return result;
	}

	if (info.flags & bridge::ParameterInfo::IsBypass)
	{
		result.kind = InferredParameter::Kind::Boolean;
		result.stepCount = 1;
		return result;
	}

	static constexpr float initialSamples[] = {0.0f, 0.25f, 0.5f, 0.75f, 1.0f};
	int numericCount = 0;
	bool anyFormatted = false;
	for (const float normalized : initialSamples)
	{
		const QString text = formatAt(normalized);
		if (text.isEmpty()) { continue; }
		anyFormatted = true;
		numericCount += parseDisplayNumber(text).valid ? 1 : 0;
	}
	if (!anyFormatted) { return result; }
	result.hasFormatting = true;

	if (numericCount >= 3)
	{
		double minValue = std::numeric_limits<double>::max();
		double maxValue = std::numeric_limits<double>::lowest();
		bool allNumericIntegers = true;
		constexpr int sampleCount = 17;
		for (int sample = 0; sample < sampleCount; ++sample)
		{
			const DisplayNumber number = parseDisplayNumber(
				formatAt(static_cast<float>(sample) / static_cast<float>(sampleCount - 1)));
			if (!number.valid || !number.integer || !number.suffix.isEmpty())
			{
				allNumericIntegers = false;
				break;
			}
			minValue = std::min(minValue, number.value);
			maxValue = std::max(maxValue, number.value);
		}
		if (allNumericIntegers && maxValue - minValue >= 1.0 && maxValue - minValue <= 128.0)
		{
			result.kind = InferredParameter::Kind::Integer;
			result.stepCount = static_cast<int32_t>(std::lround(maxValue - minValue));
		}
		return result;
	}

	QStringList labels;
	constexpr int enumSampleCount = 129;
	for (int sample = 0; sample < enumSampleCount; ++sample)
	{
		const QString label = formatAt(
			static_cast<float>(sample) / static_cast<float>(enumSampleCount - 1));
		if (label.isEmpty() || labels.contains(label)) { continue; }
		labels.append(label);
		if (labels.size() > 64) { result.hasFormatting = false; return result; }
	}
	if (labels.size() == 2 && isBoolLikeLabels(labels))
	{
		result.kind = InferredParameter::Kind::Boolean;
		result.stepCount = 1;
	}
	else if (labels.size() >= 2)
	{
		result.kind = InferredParameter::Kind::Enumeration;
		result.stepCount = static_cast<int32_t>(labels.size() - 1);
		result.choices = std::move(labels);
	}
	else
	{
		// Constant non-numeric label: no reliable discrete semantics, keep the default knob.
		result.hasFormatting = false;
	}
	return result;
}

//! Maps a host layout into a plugin input bus by speaker role.
void copyInputToPlugin(float* dst, int32_t stride,
	const AudioChannelLayout& pluginLayout, f_cnt_t frames,
	const AudioChannelLayout& hostLayout, float amount,
	PlanarBufferView<const float> src)
{
	const auto pluginChannels = static_cast<int>(pluginLayout.channels());
	for (int pluginChannel = 0; pluginChannel < pluginChannels; ++pluginChannel)
	{
		const auto role = pluginLayout.role(static_cast<ch_cnt_t>(pluginChannel));
		int hostChannel = findRoleChannel(hostLayout, role);
		float* out = dst + pluginChannel * stride;

		if (hostChannel < 0 && pluginChannels == 1 && role == SpeakerRole::FrontCenter)
		{
			// A mono bus without a centre speaker consumes the host front pair
			// as a mono fold instead of silently dropping the right channel.
			const int left = findRoleChannel(hostLayout, SpeakerRole::FrontLeft);
			const int right = findRoleChannel(hostLayout, SpeakerRole::FrontRight);
			if (left >= 0 && right >= 0)
			{
				const auto* leftBuf = src.bufferPtr(static_cast<ch_cnt_t>(left));
				const auto* rightBuf = src.bufferPtr(static_cast<ch_cnt_t>(right));
				for (f_cnt_t frame = 0; frame < frames; ++frame)
					out[frame] = (leftBuf[frame] + rightBuf[frame]) * 0.5f * amount;
				continue;
			}
		}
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

		if (hostChannel < 0)
		{
			std::fill_n(out, frames, 0.0f);
			continue;
		}
		const auto* in = src.bufferPtr(static_cast<ch_cnt_t>(hostChannel));
		for (f_cnt_t frame = 0; frame < frames; ++frame) { out[frame] = in[frame] * amount; }
	}
}

auto effectiveLayout(const AudioChannelLayout& layout, ch_cnt_t channels) -> AudioChannelLayout
{
	return layout.channels() <= channels ? layout : AudioChannelLayout::discrete(channels);
}

void allocateChannelBuffers(int channels, int32_t blockSize,
	std::vector<float>& buffers, std::vector<float*>& pointers)
{
	const auto stride = static_cast<std::size_t>(blockSize);
	buffers.assign(static_cast<std::size_t>(channels) * stride, 0.0f);
	pointers.resize(static_cast<std::size_t>(channels));
	for (int i = 0; i < channels; ++i)
		pointers[static_cast<std::size_t>(i)] = buffers.data() + static_cast<std::size_t>(i) * stride;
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
		m_plugin.reset();
	}
	for (Parameter& parameter : m_parameters)
	{
		if (parameter.dataChangedConnection) { QObject::disconnect(parameter.dataChangedConnection); }
		delete parameter.model;
		parameter.model = nullptr;
	}
	m_parameters.clear();
}

void MxmPluginBridge::init()
{
	if (isValid())
	{
		createParameterModels();
		syncModelsFromPlugin();
	}
	prepare();
}

void MxmPluginBridge::prepare()
{
	ensureInitialized();
}

void MxmPluginBridge::refresh()
{
	if (!m_plugin) { return; }
	m_plugin->setActive(false);
	m_initialized = false;
	ensureInitialized();
}

void MxmPluginBridge::createParameterModels()
{
	const int count = m_plugin->parameterCount();
	m_parameters.reserve(static_cast<std::size_t>(count));
	for (int i = 0; i < count; ++i)
	{
		bridge::ParameterInfo info;
		if (!m_plugin->parameterInfo(i, info)
			|| (info.flags & (bridge::ParameterInfo::IsHidden | bridge::ParameterInfo::IsReadOnly
				| bridge::ParameterInfo::IsProgramChange)))
		{
			continue;
		}

		const InferredParameter inferred = inferParameter(m_plugin.get(), info);
		const int32_t stepCount = inferred.stepCount;
		QStringList choices = inferred.choices;
		ParameterControlStyle controlStyle = ParameterControlStyle::Knob;
		Parameter::ValueKind valueKind = Parameter::ValueKind::Float;

		AutomatableModel* model = nullptr;
		if (inferred.kind == InferredParameter::Kind::Boolean)
		{
			valueKind = Parameter::ValueKind::Bool;
			model = new BoolModel(info.defaultNormalizedValue >= 0.5f, m_meAsModel, info.name);
			controlStyle = ParameterControlStyle::Toggle;
		}
		else if (inferred.kind == InferredParameter::Kind::Enumeration && !choices.isEmpty())
		{
			valueKind = Parameter::ValueKind::Choice;
			auto* comboModel = new ComboBoxModel(m_meAsModel, info.name);
			for (const QString& choice : choices) { comboModel->addItem(choice); }
			const int maxIndex = std::max(0, static_cast<int>(choices.size()) - 1);
			comboModel->setValue(std::clamp(
				static_cast<int>(std::lround(info.defaultNormalizedValue * maxIndex)), 0, maxIndex));
			model = comboModel;
			controlStyle = isSegmentedChoiceSet(choices)
				? ParameterControlStyle::SegmentedSelector
				: ParameterControlStyle::ComboBox;
		}
		else if (inferred.kind == InferredParameter::Kind::Integer && stepCount > 0)
		{
			valueKind = Parameter::ValueKind::Int;
			const int def = std::clamp(
				static_cast<int>(std::lround(info.defaultNormalizedValue * stepCount)), 0, stepCount);
			model = new IntModel(def, 0, stepCount, m_meAsModel, info.name);
			controlStyle = ParameterControlStyle::NumberField;
		}
		else
		{
			model = new FloatModel(info.defaultNormalizedValue, 0.0f, 1.0f, 0.001f, m_meAsModel, info.name);
			if (inferred.hasFormatting)
			{
				controlStyle = isVerticalSliderParameter(info.name, info.group)
					? ParameterControlStyle::VerticalSlider
					: ParameterControlStyle::HorizontalSlider;
			}
		}

		const int index = static_cast<int>(m_parameters.size());
		m_parameters.push_back({info.id, stepCount, info.flags, info.unit, info.group,
			choices, controlStyle, valueKind, model});
		m_pending.emplace_back(false);
		m_controllerDirty.emplace_back(false);

		m_parameters.back().dataChangedConnection =
			QObject::connect(model, &AutomatableModel::dataChanged,
				[this, index]() { onParameterModelChanged(index); });
	}
}

QString MxmPluginBridge::parameterDisplayText(int index) const
{
	const auto& p = m_parameters[static_cast<std::size_t>(index)];
	const float norm = normalizedValue(index);
	if (m_plugin)
	{
		const QString formatted = m_plugin->formatParameterValue(p.id, norm);
		if (!formatted.isEmpty())
		{
			return p.unit.isEmpty() || formatted.contains(p.unit)
				? formatted : formatted + QLatin1Char(' ') + p.unit;
		}
	}
	if (!p.choices.isEmpty())
	{
		const int choiceIndex = std::clamp(
			static_cast<int>(std::lround(norm * p.stepCount)), 0, static_cast<int>(p.choices.size()) - 1);
		return p.choices[choiceIndex];
	}
	if (p.valueKind == Parameter::ValueKind::Bool)
	{
		return norm >= 0.5f ? QStringLiteral("On") : QStringLiteral("Off");
	}
	const QString base = p.stepCount > 1
		? QString::number(static_cast<int>(std::lround(norm * p.stepCount)))
		: QString::number(static_cast<double>(norm), 'f', 3);
	return p.unit.isEmpty() ? base : base + QLatin1Char(' ') + p.unit;
}

int MxmPluginBridge::parameterIndex(uint32_t id) const
{
	const auto it = std::find_if(m_parameters.begin(), m_parameters.end(),
		[id](const Parameter& parameter) { return parameter.id == id; });
	return it == m_parameters.end() ? -1 : static_cast<int>(it - m_parameters.begin());
}

void MxmPluginBridge::applyPluginValue(int index, float normalized)
{
	m_syncingFromPlugin.store(true, std::memory_order_relaxed);
	setModelFromNormalized(index, normalized);
	m_syncingFromPlugin.store(false, std::memory_order_relaxed);
	m_controllerDirty[static_cast<std::size_t>(index)].store(false, std::memory_order_relaxed);
}

float MxmPluginBridge::fromModelValue(int index, float modelValue) const
{
	const Parameter& p = m_parameters[static_cast<std::size_t>(index)];
	return p.stepCount > 1 ? modelValue / static_cast<float>(p.stepCount) : modelValue;
}

float MxmPluginBridge::normalizedValue(int index) const
{
	const Parameter& p = m_parameters[static_cast<std::size_t>(index)];
	return fromModelValue(index, p.model->value<float>());
}

void MxmPluginBridge::setModelFromNormalized(int index, float normalized)
{
	Parameter& p = m_parameters[static_cast<std::size_t>(index)];
	switch (p.valueKind)
	{
	case Parameter::ValueKind::Bool:
		static_cast<BoolModel*>(p.model)->setValue(normalized >= 0.5f);
		break;
	case Parameter::ValueKind::Int:
	case Parameter::ValueKind::Choice:
		static_cast<IntModel*>(p.model)->setValue(std::clamp(
			static_cast<int>(std::lround(normalized * static_cast<float>(p.stepCount))),
			0, std::max(0, p.stepCount)));
		break;
	case Parameter::ValueKind::Float:
		static_cast<FloatModel*>(p.model)->setValue(normalized);
		break;
	}
}

void MxmPluginBridge::markParameterPending(std::size_t index)
{
	m_pending[index].store(true, std::memory_order_release);
	m_hasPendingParameters.store(true, std::memory_order_release);
}

static void markBridgeOwnerDirty(Model* owner)
{
	const QCoreApplication* app = QCoreApplication::instance();
	if (app && QThread::currentThread() != app->thread())
	{
		return;
	}
	Song* song = Engine::getSong();
	if (!song || song->isLoadingProject())
	{
		return;
	}
	Model* cur = owner;
	while (cur)
	{
		if (const auto* track = dynamic_cast<const Track*>(cur))
		{
			const auto& tracks = song->tracks();
			for (std::size_t i = 0; i < tracks.size(); ++i)
			{
				if (tracks[i] == track)
				{
					markWorkingEntityDirty(QStringLiteral("track:0:%1").arg(i));
					return;
				}
			}
			break;
		}
		cur = cur->parentModel();
	}
	markWorkingStateFullDirty();
}

void MxmPluginBridge::onParameterModelChanged(int index)
{
	if (m_loading || m_syncingFromPlugin.load(std::memory_order_relaxed)) { return; }

	m_stateCacheDirty.store(true, std::memory_order_release);
	markBridgeOwnerDirty(m_meAsModel);
	const auto idx = static_cast<std::size_t>(index);
	markParameterPending(idx);

	// Deliver the change immediately while the transport is stopped so the
	// plugin controller/editor reflects it without a process() call. While
	// playing/automating, mark dirty so syncGuiThread() updates the native
	// plugin editor safely on the GUI thread without touching widgets from audio.
	Song* song = Engine::getSong();
	if (!song || song->isStopped())
	{
		m_controllerDirty[idx].store(false, std::memory_order_relaxed);
		if (m_plugin) { m_plugin->setParameterValue(m_parameters[idx].id, normalizedValue(index)); }
	}
	else
	{
		m_controllerDirty[idx].store(true, std::memory_order_release);
		m_hasControllerDirty.store(true, std::memory_order_release);
	}
}

void MxmPluginBridge::parameterEdited(uint32_t id, float valueNormalized)
{
	const int index = parameterIndex(id);
	if (index < 0) { return; }
	m_stateCacheDirty.store(true, std::memory_order_release);
	markBridgeOwnerDirty(m_meAsModel);
	applyPluginValue(index, valueNormalized);

	// Forward native UI edits to the audio processor queue so dual-component
	// plugins (separate IEditController / IAudioProcessor) always stay in sync.
	markParameterPending(static_cast<std::size_t>(index));
}

void MxmPluginBridge::queueOutputParameterChange(uint32_t id, float valueNormalized)
{
	(void)m_outputParamChanges.tryPush(OutputParamChange{id, valueNormalized});
}

void MxmPluginBridge::syncGuiThread()
{
	if (!isValid()) { return; }

	// 1) Drain audio-thread output parameter changes back to authoritative host models.
	OutputParamChange change;
	while (m_outputParamChanges.tryPop(change))
	{
		const int index = parameterIndex(change.id);
		if (index >= 0) { applyPluginValue(index, change.valueNormalized); }
	}

	// 2) Push host/automation parameter updates to the plugin edit controller / native UI.
	if (m_hasControllerDirty.exchange(false, std::memory_order_acq_rel))
	{
		for (std::size_t i = 0; i < m_parameters.size(); ++i)
		{
			if (m_controllerDirty[i].exchange(false, std::memory_order_relaxed))
				m_plugin->setParameterValue(m_parameters[i].id, normalizedValue(static_cast<int>(i)));
		}
	}
}

void MxmPluginBridge::latencyChanged()
{
	if (!isValid()) { return; }
	m_latencyRefreshNeeded.store(true, std::memory_order_release);
	if (auto* mixer = Engine::mixer()) { mixer->requestLatencyRecalculation(); }
}

void MxmPluginBridge::syncLatencyOnModelThread()
{
	if (!isValid()) { return; }
	if (m_latencyRefreshNeeded.exchange(false, std::memory_order_acq_rel))
		m_plugin->refreshLatency();
	m_latencySamples.store(m_plugin->latencySamples(), std::memory_order_release);
}

void MxmPluginBridge::queueAllPendingParameters()
{
	if (!m_hasPendingParameters.exchange(false, std::memory_order_acq_rel)) { return; }
	const int frames = Engine::audioEngine()
		? Engine::audioEngine()->framesPerPeriod() : m_initializedBlockSize;
	for (std::size_t i = 0; i < m_parameters.size(); ++i)
	{
		if (!m_pending[i].exchange(false, std::memory_order_relaxed)) { continue; }

		const int index = static_cast<int>(i);
		const Parameter& p = m_parameters[i];
		const ValueBuffer* vb = p.model->valueBuffer();
		if (!vb)
		{
			m_plugin->queueParameterChange(p.id, normalizedValue(index), 0);
			continue;
		}
		float prev = std::numeric_limits<float>::quiet_NaN();
		const int n = std::min(frames, vb->length());
		for (int f = 0; f < n; ++f)
		{
			const float v = fromModelValue(index, vb->value(f));
			if (v != prev) { m_plugin->queueParameterChange(p.id, v, f); prev = v; }
		}
		// ValueBuffer::interpolate stops at (n-1)/n; land on the exact model target
		// for manual/UI parameter changes so endpoints like 0.0 or 1.0 are reached cleanly.
		if (n > 0 && !p.model->controllerConnection())
		{
			const float target = normalizedValue(index);
			if (target != prev) { m_plugin->queueParameterChange(p.id, target, n - 1); }
		}
	}
}

void MxmPluginBridge::syncModelsFromPlugin()
{
	for (std::size_t i = 0; i < m_parameters.size(); ++i)
	{
		setModelFromNormalized(static_cast<int>(i),
			m_plugin->parameterValue(m_parameters[i].id));
	}
}

void MxmPluginBridge::rebuildBusTopology()
{
	m_inputBuses.clear();
	m_outputBuses.clear();
	m_busLimitations.clear();
	m_inputBufferChannels = 0;
	m_outputBufferChannels = 0;

	const auto build = [this](bridge::BusDirection direction, std::vector<Bus>& buses,
		int32_t& totalChannels)
	{
		const QString name = directionName(direction);
		const int busCount = audioBusCount(direction);
		for (int index = 0; index < busCount; ++index)
		{
			bridge::AudioBusInfo info;
			if (!audioBusInfo(direction, index, info) || info.channels <= 0) { continue; }

			if (info.channels > MaxChannelsPerAudioBuffer)
			{
				m_busLimitations << QStringLiteral(
					"Audio %1 bus %2 \"%3\" has %4 channels; only the first %5 are connected.")
					.arg(name).arg(index).arg(info.name)
					.arg(info.channels).arg(static_cast<int>(MaxChannelsPerAudioBuffer));
				info.channels = MaxChannelsPerAudioBuffer;
				info.layout = AudioChannelLayout::standard(
					static_cast<ch_cnt_t>(info.channels));
			}
			buses.push_back({info, totalChannels});
			totalChannels += info.channels;
		}

		const int declared = !m_plugin ? 0
			: (direction == bridge::BusDirection::Input
				? m_plugin->audioInputCount() : m_plugin->audioOutputCount());

		// The flat channel lists are defined as the concatenation of the
		// reported buses. Keep the adapter's declared count allocated even
		// when its metadata disagrees, but never invent a bus for it.
		if (declared > totalChannels)
		{
			m_busLimitations << QStringLiteral(
				"%1 channels are reported without a matching audio bus and are not connected.")
				.arg(name);
			totalChannels = declared;
		}
		else if (declared < totalChannels)
		{
			m_busLimitations << QStringLiteral(
				"Audio %1 buses report more channels than the adapter's flat channel list.")
				.arg(name);
		}
	};

	build(bridge::BusDirection::Input, m_inputBuses, m_inputBufferChannels);
	build(bridge::BusDirection::Output, m_outputBuses, m_outputBufferChannels);

	if (m_plugin) { m_busLimitations += m_plugin->audioBusLimitations(); }
}

void MxmPluginBridge::ensureInitialized()
{
	if (!isValid()) { return; }

	AudioEngine* audioEngine = Engine::audioEngine();
	const double sampleRate = audioEngine ? audioEngine->outputSampleRate() : 44100.0;
	const int32_t blockSize = audioEngine ? audioEngine->framesPerPeriod() : 256;

	if (m_initialized && sampleRate == m_initializedSampleRate && blockSize == m_initializedBlockSize)
		return;
	if (m_initialized) { m_plugin->setActive(false); }
	if (!m_plugin->initialize(sampleRate, blockSize)) { return; }

	m_initialized = true;
	m_initializedSampleRate = sampleRate;
	m_initializedBlockSize = blockSize;

	rebuildBusTopology();
	allocateChannelBuffers(m_inputBufferChannels, blockSize, m_inputBuffers, m_inputPtrs);
	allocateChannelBuffers(m_outputBufferChannels, blockSize, m_outputBuffers, m_outputPtrs);

	m_plugin->setActive(true);
	m_latencySamples.store(m_plugin->latencySamples(), std::memory_order_relaxed);
}

const MxmPluginBridge::Bus* MxmPluginBridge::findBus(
	const std::vector<Bus>& buses, int busIndex) const
{
	if (buses.empty()) { return nullptr; }
	const auto it = std::find_if(buses.begin(), buses.end(),
		[busIndex](const Bus& bus) { return busIndex < 0 ? bus.info.isMain : bus.info.index == busIndex; });
	if (it != buses.end()) { return &*it; }
	return busIndex < 0 ? &buses.front() : nullptr;
}

void MxmPluginBridge::copyInputBus(const Bus& bus, PlanarBufferView<const float> src,
	const AudioChannelLayout& srcLayout, f_cnt_t frames,
	const AudioChannelMapping& mapping, float amount)
{
	if (bus.info.channels <= 0) { return; }

	const auto block = static_cast<std::size_t>(m_initializedBlockSize);
	float* busStart = m_inputBuffers.data() + static_cast<std::size_t>(bus.offset) * block;
	std::fill_n(busStart, static_cast<std::size_t>(bus.info.channels) * block, 0.0f);
	if (src.empty()) { return; }

	const auto layout = effectiveLayout(srcLayout, src.channels());
	const auto count = std::min({frames, static_cast<f_cnt_t>(m_initializedBlockSize), src.frames()});
	if (mapping.isExplicit())
	{
		if (!mapping.isValid(layout.channels(), bus.info.layout.channels())) { return; }
		auto dst = PlanarBufferView<float>{m_inputPtrs.data() + bus.offset,
			static_cast<ch_cnt_t>(bus.info.channels),
			static_cast<f_cnt_t>(m_initializedBlockSize)};
		addPlanarMapped(mapping, src, dst, amount, count);
		return;
	}
	copyInputToPlugin(busStart, m_initializedBlockSize, bus.info.layout, count, layout,
		amount, src);
}

void MxmPluginBridge::copyOutputBus(const Bus& bus, PlanarBufferView<float> dst,
	const AudioChannelLayout& dstLayout, f_cnt_t frames,
	float wet, float dry, bool mix) const
{
	if (bus.info.channels <= 0 || dst.empty()) { return; }

	const auto layout = effectiveLayout(dstLayout, dst.channels());
	const auto count = std::min({frames, static_cast<f_cnt_t>(m_initializedBlockSize), dst.frames()});
	if (count == 0) { return; }

	const auto targets = convertedDestinationChannels(bus.info.layout, layout);
	for (ch_cnt_t channel = 0; channel < layout.channels(); ++channel)
	{
		if (!targets.test(channel)) { continue; }
		auto* samples = dst.bufferPtr(channel);
		if (!mix) { std::fill_n(samples, count, 0.0f); }
		else if (dry != 1.0f)
		{
			for (f_cnt_t frame = 0; frame < count; ++frame) { samples[frame] *= dry; }
		}
	}

	const auto src = PlanarBufferView<const float>{
		reinterpret_cast<const float* const*>(m_outputPtrs.data() + bus.offset),
		static_cast<ch_cnt_t>(bus.info.channels), count};
	auto dstView = PlanarBufferView<float>{dst.data(), layout.channels(), count};
	addPlanarConverted(src, bus.info.layout, dstView, layout, mix ? wet : 1.0f);
}

void MxmPluginBridge::copyBuffersFromLmms(PlanarBufferView<const float> src,
	const AudioChannelLayout& srcLayout, f_cnt_t frames, int busIndex,
	const AudioChannelMapping& mapping, float amount)
{
	if (!m_initialized || !m_plugin) { return; }
	const Bus* bus = findBus(m_inputBuses, busIndex);
	if (!bus) { return; }
	copyInputBus(*bus, src, srcLayout, frames, mapping, amount);
}

void MxmPluginBridge::copyBuffersToLmms(PlanarBufferView<float> dst,
	const AudioChannelLayout& dstLayout, f_cnt_t frames, int busIndex) const
{
	if (dst.empty()) { return; }
	const Bus* bus = m_initialized ? findBus(m_outputBuses, busIndex) : nullptr;
	if (!bus)
	{
		for (ch_cnt_t channel = 0; channel < dst.channels(); ++channel)
			std::fill_n(dst.bufferPtr(channel), dst.frames(), 0.0f);
		return;
	}
	copyOutputBus(*bus, dst, dstLayout, frames, 1.0f, 0.0f, false);
}

void MxmPluginBridge::mixBuffersToLmms(PlanarBufferView<float> dst,
	const AudioChannelLayout& dstLayout, f_cnt_t frames,
	float wet, float dry, int busIndex) const
{
	const Bus* bus = findBus(m_outputBuses, busIndex);
	if (!m_initialized || !bus) { return; }
	copyOutputBus(*bus, dst, dstLayout, frames, wet, dry, true);
}

bool MxmPluginBridge::audioBusInfo(bridge::BusDirection direction, int index,
	bridge::AudioBusInfo& out) const
{
	if (!m_plugin || index < 0) { return false; }
	out = {};
	out.index = index;
	if (!m_plugin->audioBusInfo(direction, index, out)) { return false; }
	if (out.layout.channels() != out.channels)
		out.layout = AudioChannelLayout::standard(static_cast<ch_cnt_t>(out.channels));
	if (out.id.isEmpty())
		out.id = QStringLiteral("%1:%2").arg(directionName(direction)).arg(out.index);
	return true;
}

bool MxmPluginBridge::audioMainBusInfo(bridge::BusDirection direction,
	bridge::AudioBusInfo& out) const
{
	if (!m_initialized) { return false; }
	const auto& buses = direction == bridge::BusDirection::Input
		? m_inputBuses : m_outputBuses;
	const Bus* bus = findBus(buses, -1);
	if (!bus) { return false; }
	out = bus->info;
	return true;
}

bool MxmPluginBridge::audioBusInfoById(bridge::BusDirection direction, const QString& id,
	bridge::AudioBusInfo& out) const
{
	for (int index = 0; index < audioBusCount(direction); ++index)
	{
		bridge::AudioBusInfo info;
		if (!audioBusInfo(direction, index, info)) { continue; }
		if (info.id == id)
		{
			out = info;
			return true;
		}
	}
	return false;
}

int MxmPluginBridge::audioBusIndexById(bridge::BusDirection direction, const QString& id) const
{
	bridge::AudioBusInfo info;
	return audioBusInfoById(direction, id, info) ? info.index : -1;
}

PlanarBufferView<float> MxmPluginBridge::audioInputBus(int busIndex)
{
	const Bus* bus = m_initialized ? findBus(m_inputBuses, busIndex) : nullptr;
	if (!bus) { return {}; }
	return {m_inputPtrs.data() + bus->offset, static_cast<ch_cnt_t>(bus->info.channels),
		static_cast<f_cnt_t>(m_initializedBlockSize)};
}

PlanarBufferView<const float> MxmPluginBridge::audioOutputBus(int busIndex) const
{
	const Bus* bus = m_initialized ? findBus(m_outputBuses, busIndex) : nullptr;
	if (!bus) { return {}; }
	return {reinterpret_cast<const float* const*>(m_outputPtrs.data() + bus->offset),
		static_cast<ch_cnt_t>(bus->info.channels), static_cast<f_cnt_t>(m_initializedBlockSize)};
}

void MxmPluginBridge::run(f_cnt_t frames)
{
	if (!m_initialized) { ensureInitialized(); }
	if (!m_initialized || !m_plugin->isValid()) { return; }

	// Drain pending note events lock-free and stably sort by sampleOffset so
	// concurrent multicore producers always deliver deterministic in-block order.
	std::size_t eventCount = 0;
	while (eventCount < EventQueueCapacity && m_pendingEvents.tryPop(m_eventScratch[eventCount]))
		++eventCount;
	for (std::size_t i = 1; i < eventCount; ++i)
	{
		const auto key = m_eventScratch.begin() + static_cast<std::ptrdiff_t>(i);
		const auto pos = std::upper_bound(m_eventScratch.begin(), key, key->sampleOffset,
			[](int32_t offset, const bridge::NoteEvent& event)
			{ return offset < event.sampleOffset; });
		std::rotate(pos, key, key + 1);
	}
	for (std::size_t i = 0; i < eventCount; ++i)
	{
		const bridge::NoteEvent& e = m_eventScratch[i];
		if (e.type == bridge::NoteEvent::Type::NoteOn)
			m_plugin->noteOn(e.sampleOffset, e.channel, e.pitch, e.velocity);
		else
			m_plugin->noteOff(e.sampleOffset, e.channel, e.pitch, e.velocity);
	}

	queueAllPendingParameters();
	const auto count = std::min<f_cnt_t>(frames, static_cast<f_cnt_t>(m_initializedBlockSize));

	bridge::ProcessContext ctx;
	AudioEngine* audioEngine = Engine::audioEngine();
	Song* song = Engine::getSong();
	ctx.sampleRate = audioEngine ? audioEngine->outputSampleRate() : 44100.0;
	if (song)
	{
		const auto& pos = song->getPlayPos();
		auto& timeSig = song->getTimeSigModel();
		const int32_t ticksPerBar = TimePos::ticksPerBar(timeSig);
		ctx.projectTimeSamples = ctx.continousTimeSamples = song->getFrames();
		ctx.projectTimeMusic = pos.getTicks() / 48.0;
		ctx.barPositionMusic = pos.getBar() * (ticksPerBar / 48.0);
		ctx.tempo = song->getTempo();
		ctx.timeSigNumerator = timeSig.getNumerator();
		ctx.timeSigDenominator = timeSig.getDenominator();
		ctx.playing = song->isPlaying() || song->isExporting();
		ctx.recording = song->recording().isCapturing();
	}

	// Clear outputs before processing so an adapter that leaves a bus
	// untouched cannot leak the previous period. Inputs are cleared afterwards
	// so an unconnected auxiliary/sidechain bus is silent on the next block.
	std::fill(m_outputBuffers.begin(), m_outputBuffers.end(), 0.0f);
	m_plugin->process(m_inputPtrs.empty() ? nullptr : m_inputPtrs.data(),
		m_outputPtrs.empty() ? nullptr : m_outputPtrs.data(), static_cast<int32_t>(count), ctx);
	std::fill(m_inputBuffers.begin(), m_inputBuffers.end(), 0.0f);
	m_processGeneration.fetch_add(1, std::memory_order_relaxed);

	// Detect audio-thread latency updates (e.g. LV2/LADSPA control-output ports)
	// with a lock-free atomic flag; never allocate or post Qt events here.
	const auto reportedLatency = m_plugin->latencySamples();
	if (reportedLatency != m_latencySamples.load(std::memory_order_relaxed))
	{
		m_latencySamples.store(reportedLatency, std::memory_order_release);
		if (auto* mixer = Engine::mixer()) { mixer->requestLatencyRecalculation(); }
	}
}

void MxmPluginBridge::handleMidiEvent(const MidiEvent& event, f_cnt_t offset)
{
	if (!m_plugin || !m_plugin->isValid()) { return; }
	const MidiEventTypes type = event.type();
	if (type != MidiNoteOn && type != MidiNoteOff) { return; }

	const bool noteOn = type == MidiNoteOn && event.velocity() > 0;
	const bridge::NoteEvent ne{
		noteOn ? bridge::NoteEvent::Type::NoteOn : bridge::NoteEvent::Type::NoteOff,
		static_cast<int32_t>(offset),
		static_cast<int16_t>(event.channel()),
		static_cast<int16_t>(event.key()),
		noteOn ? event.velocity() / 127.0f : 0.0f};
	if (!m_pendingEvents.tryPush(ne))
		m_droppedMidiEvents.fetch_add(1, std::memory_order_relaxed);
}

//------------------------------------------------------------------------

void MxmPluginBridge::saveSettings(QDomDocument& doc, QDomElement& that)
{
	// Persist the plugin's binary state, reusing the cached blob when clean.
	if (useCachedPluginState() && !m_stateCacheDirty.load(std::memory_order_acquire))
	{
		if (!m_cachedStateBase64.isEmpty())
		{
			QDomElement stateElement = doc.createElement("state");
			stateElement.setAttribute("encoding", "base64");
			stateElement.appendChild(doc.createTextNode(m_cachedStateBase64));
			that.appendChild(stateElement);
		}
	}
	else
	{
		QByteArray state;
		if (m_plugin->saveState(state) && !state.isEmpty())
		{
			m_cachedStateBase64 = QString::fromLatin1(state.toBase64());
			QDomElement stateElement = doc.createElement("state");
			stateElement.setAttribute("encoding", "base64");
			stateElement.appendChild(doc.createTextNode(m_cachedStateBase64));
			that.appendChild(stateElement);
		}
		else
		{
			m_cachedStateBase64.clear();
		}
		m_stateCacheDirty.store(false, std::memory_order_release);
	}

	// Persist the automatable parameter models (values, automation linkage).
	QDomElement models = doc.createElement("models");
	that.appendChild(models);
	for (std::size_t i = 0; i < m_parameters.size(); ++i)
		m_parameters[i].model->saveSettings(doc, models, QStringLiteral("param%1").arg(i));
}

void MxmPluginBridge::loadSettings(const QDomElement& that)
{
	m_loading = true;

	// Restore the plugin's binary state first.
	bool cachedRestoredState = false;
	const QDomElement stateElement = that.firstChildElement("state");
	if (!stateElement.isNull())
	{
		const QString stateB64 = stateElement.text();
		if (m_plugin->loadState(QByteArray::fromBase64(stateB64.toLatin1())))
		{
			m_cachedStateBase64 = stateB64;
			cachedRestoredState = true;
		}
	}

	// Restore the parameter models (values + automation).
	const QDomElement models = that.firstChildElement("models");
	if (!models.isNull())
	{
		for (std::size_t i = 0; i < m_parameters.size(); ++i)
			m_parameters[i].model->loadSettings(models, QStringLiteral("param%1").arg(i));
	}

	// Sync the models with the authoritative restored plugin state.
	syncModelsFromPlugin();

	m_stateCacheDirty.store(!cachedRestoredState, std::memory_order_release);
	m_loading = false;
}

//------------------------------------------------------------------------

} // namespace mxm
