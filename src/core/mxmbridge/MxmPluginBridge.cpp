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

#include <QDomDocument>
#include <QDomElement>
#include <QSet>

#include "AudioEngine.h"
#include "ComboBoxModel.h"
#include "Engine.h"
#include "Midi.h"
#include "MidiEvent.h"
#include "Mixer.h"
#include "Plugin.h"
#include "Song.h"
#include "ValueBuffer.h"

namespace mxm
{

namespace
{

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
	{
		++pos;
	}
	bool hasDigit = false;
	while (pos < len && trimmed.at(pos).isDigit())
	{
		hasDigit = true;
		++pos;
	}
	bool hasDecimal = false;
	if (pos < len && trimmed.at(pos) == QLatin1Char('.'))
	{
		hasDecimal = true;
		++pos;
		while (pos < len && trimmed.at(pos).isDigit())
		{
			hasDigit = true;
			++pos;
		}
	}
	if (!hasDigit)
	{
		return {};
	}
	bool ok = false;
	const double value = trimmed.mid(0, pos).toDouble(&ok);
	if (!ok)
	{
		return {};
	}

	DisplayNumber result;
	result.valid = true;
	result.integer = !hasDecimal;
	result.value = value;
	result.suffix = trimmed.mid(pos).trimmed();
	// A unit tail containing another number or comparison operator is an enum label,
	// not a numeric measurement (e.g. Surge's "2 > 1" FM routing mode).
	for (const QChar ch : result.suffix)
	{
		if (ch.isDigit() || ch == QLatin1Char('<') || ch == QLatin1Char('>')
			|| ch == QLatin1Char('=') || ch == QLatin1Char('|'))
		{
			return {};
		}
	}
	return result;
}

auto isBoolLikeLabels(const QStringList& labels) -> bool
{
	if (labels.size() != 2)
	{
		return false;
	}
	QString a = labels[0].trimmed().toLower();
	QString b = labels[1].trimmed().toLower();
	if (a > b)
	{
		std::swap(a, b);
	}
	static const QSet<QString> boolPairs = {
		QStringLiteral("off|on"),
		QStringLiteral("no|yes"),
		QStringLiteral("false|true"),
		QStringLiteral("disabled|enabled"),
		QStringLiteral("inactive|active"),
		QStringLiteral("bypass|active"),
		QStringLiteral("0|1")
	};
	return boolPairs.contains(a + QLatin1Char('|') + b);
}

auto isVerticalSliderParameter(const QString& name, const QString& group) -> bool
{
	const QString lowerName = name.toLower();
	const QString lowerGroup = group.toLower();
	const bool hasStageName = lowerName.contains(QStringLiteral("attack"))
		|| lowerName.contains(QStringLiteral("decay"))
		|| lowerName.contains(QStringLiteral("sustain"))
		|| lowerName.contains(QStringLiteral("release"))
		|| lowerName.contains(QStringLiteral("hold"))
		|| lowerName.contains(QStringLiteral("delay"));
	if (!hasStageName)
	{
		return false;
	}
	const bool hasModulationContext = lowerGroup.contains(QStringLiteral("envelope"))
		|| lowerGroup.contains(QStringLiteral("lfo"))
		|| lowerGroup.contains(QStringLiteral("modulator"))
		|| lowerName.contains(QStringLiteral("envelope"))
		|| lowerName.contains(QStringLiteral(" eg "))
		|| lowerName.startsWith(QStringLiteral("eg "))
		|| lowerName.contains(QStringLiteral("lfo"))
		|| lowerName.contains(QStringLiteral("modulator"));
	return hasModulationContext;
}

auto isSegmentedChoiceSet(const QStringList& choices) -> bool
{
	if (choices.size() < 2 || choices.size() > 5)
	{
		return false;
	}
	int totalChars = 0;
	for (const QString& choice : choices)
	{
		const QString trimmed = choice.trimmed();
		if (trimmed.size() > 14)
		{
			return false;
		}
		totalChars += trimmed.size();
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
	if (!plugin)
	{
		return result;
	}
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
			bool allNamed = true;
			bool anyNonNumeric = false;
			bool allUnique = true;
			for (int32_t step = 0; step <= info.stepCount; ++step)
			{
				const QString label = formatAt(static_cast<float>(step) / static_cast<float>(info.stepCount));
				if (label.isEmpty())
				{
					allNamed = false;
					break;
				}
				if (!parseDisplayNumber(label).valid)
				{
					anyNonNumeric = true;
				}
				if (labels.contains(label))
				{
					allUnique = false;
				}
				labels.append(label);
			}
			if (allNamed && allUnique && anyNonNumeric)
			{
				result.kind = InferredParameter::Kind::Enumeration;
				result.choices = labels;
				result.hasFormatting = true;
				return result;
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
	QStringList initialTexts;
	int numericCount = 0;
	bool anyFormatted = false;
	for (const float normalized : initialSamples)
	{
		const QString text = formatAt(normalized);
		initialTexts.append(text);
		if (!text.isEmpty())
		{
			anyFormatted = true;
			if (parseDisplayNumber(text).valid)
			{
				++numericCount;
			}
		}
	}
	if (!anyFormatted)
	{
		return result;
	}
	result.hasFormatting = true;

	if (numericCount >= 3)
	{
		double minValue = std::numeric_limits<double>::max();
		double maxValue = std::numeric_limits<double>::lowest();
		bool allNumericIntegers = true;
		constexpr int sampleCount = 17;
		for (int sample = 0; sample < sampleCount; ++sample)
		{
			const float normalized = static_cast<float>(sample) / static_cast<float>(sampleCount - 1);
			const DisplayNumber number = parseDisplayNumber(formatAt(normalized));
			if (!number.valid || !number.integer || !number.suffix.isEmpty())
			{
				allNumericIntegers = false;
				break;
			}
			minValue = std::min(minValue, number.value);
			maxValue = std::max(maxValue, number.value);
		}
		if (allNumericIntegers)
		{
			const double range = maxValue - minValue;
			if (range >= 1.0 && range <= 128.0)
			{
				result.kind = InferredParameter::Kind::Integer;
				result.stepCount = static_cast<int32_t>(std::lround(range));
				return result;
			}
		}
		result.kind = InferredParameter::Kind::Continuous;
		return result;
	}

	QStringList labels;
	constexpr int enumSampleCount = 129;
	for (int sample = 0; sample < enumSampleCount; ++sample)
	{
		const float normalized = static_cast<float>(sample) / static_cast<float>(enumSampleCount - 1);
		const QString label = formatAt(normalized);
		if (label.isEmpty())
		{
			continue;
		}
		if (!labels.contains(label))
		{
			labels.append(label);
			if (labels.size() > 64)
			{
				result.hasFormatting = false;
				return result;
			}
		}
	}

	if (labels.size() == 2 && isBoolLikeLabels(labels))
	{
		result.kind = InferredParameter::Kind::Boolean;
		result.stepCount = 1;
		return result;
	}
	if (labels.size() >= 2)
	{
		result.kind = InferredParameter::Kind::Enumeration;
		result.stepCount = static_cast<int32_t>(labels.size() - 1);
		result.choices = labels;
		return result;
	}

	// Constant non-numeric label: no reliable discrete semantics, keep the default knob.
	result.hasFormatting = false;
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
				{
					out[frame] = (leftBuf[frame] + rightBuf[frame]) * 0.5f * amount;
				}
				continue;
			}
			hostChannel = frontChannel(hostLayout, 0);
		}
		else if (hostChannel < 0)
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
		for (f_cnt_t frame = 0; frame < frames; ++frame)
		{
			out[frame] = in[frame] * amount;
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
		m_plugin.reset();
	}
	for (Parameter& parameter : m_parameters)
	{
		if (parameter.dataChangedConnection)
		{
			QObject::disconnect(parameter.dataChangedConnection);
		}
		delete parameter.model;
		parameter.model = nullptr;
	}
	m_parameters.clear();
}

void MxmPluginBridge::init()
{
	if (m_plugin && m_plugin->isValid())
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
	if (!m_plugin)
	{
		return;
	}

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
		if (!m_plugin->parameterInfo(i, info))
		{
			continue;
		}
		if (info.flags & (bridge::ParameterInfo::IsHidden | bridge::ParameterInfo::IsReadOnly
			| bridge::ParameterInfo::IsProgramChange))
		{
			continue;
		}

		const InferredParameter inferred = inferParameter(m_plugin.get(), info);
		const int32_t stepCount = inferred.stepCount;
		QStringList choices = inferred.choices;
		ParameterControlStyle controlStyle = ParameterControlStyle::Knob;

		AutomatableModel* model = nullptr;
		if (inferred.kind == InferredParameter::Kind::Boolean)
		{
			model = new BoolModel(info.defaultNormalizedValue >= 0.5f, m_meAsModel, info.name);
			controlStyle = ParameterControlStyle::Toggle;
		}
		else if (inferred.kind == InferredParameter::Kind::Enumeration && !choices.isEmpty())
		{
			auto* comboModel = new ComboBoxModel(m_meAsModel, info.name);
			for (const QString& choice : choices)
			{
				comboModel->addItem(choice);
			}
			const int maxIndex = std::max(0, static_cast<int>(choices.size()) - 1);
			const int def = std::clamp(
				static_cast<int>(std::lround(info.defaultNormalizedValue * maxIndex)), 0, maxIndex);
			comboModel->setValue(def);
			model = comboModel;
			controlStyle = isSegmentedChoiceSet(choices)
				? ParameterControlStyle::SegmentedSelector
				: ParameterControlStyle::ComboBox;
		}
		else if (inferred.kind == InferredParameter::Kind::Integer && stepCount > 0)
		{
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
			choices, controlStyle, model});
		m_pending.emplace_back(false);
		m_controllerDirty.emplace_back(false);

		m_parameters.back().dataChangedConnection =
			QObject::connect(model, &AutomatableModel::dataChanged,
				[this, index]() { onParameterModelChanged(index); });
	}
}

AutomatableModel* MxmPluginBridge::parameterModel(int index) const
{
	return m_parameters[static_cast<std::size_t>(index)].model;
}

QString MxmPluginBridge::parameterName(int index) const
{
	return m_parameters[static_cast<std::size_t>(index)].model->displayName();
}

QString MxmPluginBridge::parameterUnit(int index) const
{
	return m_parameters[static_cast<std::size_t>(index)].unit;
}

QString MxmPluginBridge::parameterGroup(int index) const
{
	return m_parameters[static_cast<std::size_t>(index)].group;
}

int32_t MxmPluginBridge::parameterStepCount(int index) const
{
	return m_parameters[static_cast<std::size_t>(index)].stepCount;
}

int32_t MxmPluginBridge::parameterFlags(int index) const
{
	return m_parameters[static_cast<std::size_t>(index)].flags;
}

MxmPluginBridge::ParameterControlStyle MxmPluginBridge::parameterControlStyle(int index) const
{
	return m_parameters[static_cast<std::size_t>(index)].controlStyle;
}

QStringList MxmPluginBridge::parameterChoices(int index) const
{
	return m_parameters[static_cast<std::size_t>(index)].choices;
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
				? formatted
				: formatted + QLatin1Char(' ') + p.unit;
		}
	}
	if (!p.choices.isEmpty())
	{
		const int choiceIndex = std::clamp(
			static_cast<int>(std::lround(norm * p.stepCount)), 0, static_cast<int>(p.choices.size()) - 1);
		return p.choices[choiceIndex];
	}
	if (dynamic_cast<const BoolModel*>(p.model))
	{
		return norm >= 0.5f ? QStringLiteral("On") : QStringLiteral("Off");
	}
	if (p.stepCount > 1)
	{
		const QString base = QString::number(static_cast<int>(std::lround(norm * p.stepCount)));
		return p.unit.isEmpty() ? base : base + QLatin1Char(' ') + p.unit;
	}
	const QString base = QString::number(static_cast<double>(norm), 'f', 3);
	return p.unit.isEmpty() ? base : base + QLatin1Char(' ') + p.unit;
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

void MxmPluginBridge::setModelFromNormalized(int index, float normalized)
{
	Parameter& p = m_parameters[static_cast<std::size_t>(index)];
	if (auto* boolModel = dynamic_cast<BoolModel*>(p.model))
	{
		boolModel->setValue(normalized >= 0.5f);
	}
	else if (auto* intModel = dynamic_cast<IntModel*>(p.model))
	{
		intModel->setValue(std::clamp(
			static_cast<int>(std::lround(normalized * static_cast<float>(p.stepCount))),
			0, std::max(0, p.stepCount)));
	}
	else if (auto* floatModel = dynamic_cast<FloatModel*>(p.model))
	{
		floatModel->setValue(normalized);
	}
}

void MxmPluginBridge::onParameterModelChanged(int index)
{
	if (m_loading || m_syncingFromPlugin.load(std::memory_order_relaxed))
	{
		return;
	}

	const auto idx = static_cast<std::size_t>(index);
	m_pending[idx].store(true, std::memory_order_release);
	m_hasPendingParameters.store(true, std::memory_order_release);

	// Deliver the change immediately while the transport is stopped so the
	// plugin controller/editor reflects it without a process() call. While
	// playing/automating, mark dirty so syncGuiThread() updates the native
	// plugin editor safely on the GUI thread without touching widgets from audio.
	Song* song = Engine::getSong();
	if (!song || song->isStopped())
	{
		m_controllerDirty[idx].store(false, std::memory_order_relaxed);
		if (m_plugin)
		{
			m_plugin->setParameterValue(m_parameters[idx].id, normalizedValue(index));
		}
	}
	else
	{
		m_controllerDirty[idx].store(true, std::memory_order_release);
		m_hasControllerDirty.store(true, std::memory_order_release);
	}
}

void MxmPluginBridge::parameterEdited(uint32_t id, float valueNormalized)
{
	for (std::size_t i = 0; i < m_parameters.size(); ++i)
	{
		if (m_parameters[i].id == id)
		{
			m_syncingFromPlugin.store(true, std::memory_order_relaxed);
			setModelFromNormalized(static_cast<int>(i), valueNormalized);
			m_syncingFromPlugin.store(false, std::memory_order_relaxed);

			// Forward native UI edits to the audio processor queue so dual-component
			// plugins (separate IEditController / IAudioProcessor) always stay in sync.
			m_pending[i].store(true, std::memory_order_release);
			m_hasPendingParameters.store(true, std::memory_order_release);
			m_controllerDirty[i].store(false, std::memory_order_relaxed);
			return;
		}
	}
}

void MxmPluginBridge::queueOutputParameterChange(uint32_t id, float valueNormalized)
{
	(void)m_outputParamChanges.tryPush(OutputParamChange{id, valueNormalized});
}

void MxmPluginBridge::syncGuiThread()
{
	if (!m_plugin || !m_plugin->isValid())
	{
		return;
	}

	// 1) Drain audio-thread output parameter changes back to authoritative host models.
	OutputParamChange change;
	while (m_outputParamChanges.tryPop(change))
	{
		for (std::size_t i = 0; i < m_parameters.size(); ++i)
		{
			if (m_parameters[i].id == change.id)
			{
				m_syncingFromPlugin.store(true, std::memory_order_relaxed);
				setModelFromNormalized(static_cast<int>(i), change.valueNormalized);
				m_syncingFromPlugin.store(false, std::memory_order_relaxed);
				m_controllerDirty[i].store(false, std::memory_order_relaxed);
				break;
			}
		}
	}

	// 2) Push host/automation parameter updates to the plugin edit controller / native UI.
	if (m_hasControllerDirty.exchange(false, std::memory_order_acq_rel))
	{
		for (std::size_t i = 0; i < m_parameters.size(); ++i)
		{
			if (m_controllerDirty[i].exchange(false, std::memory_order_relaxed))
			{
				m_plugin->setParameterValue(m_parameters[i].id, normalizedValue(static_cast<int>(i)));
			}
		}
	}
}

void MxmPluginBridge::restartRequested(int32_t /*flags*/)
{
}

void MxmPluginBridge::latencyChanged()
{
	if (!m_plugin || !m_plugin->isValid()) { return; }
	m_latencyRefreshNeeded.store(true, std::memory_order_release);
	if (auto* mixer = Engine::mixer()) { mixer->requestLatencyRecalculation(); }
}

void MxmPluginBridge::syncLatencyOnModelThread()
{
	if (!m_plugin || !m_plugin->isValid()) { return; }
	if (m_latencyRefreshNeeded.exchange(false, std::memory_order_acq_rel))
	{
		m_plugin->refreshLatency();
	}
	m_latencySamples.store(m_plugin->latencySamples(), std::memory_order_release);
}

void MxmPluginBridge::queueAllPendingParameters()
{
	if (!m_hasPendingParameters.exchange(false, std::memory_order_acq_rel)) { return; }
	const int frames = Engine::audioEngine()
		? Engine::audioEngine()->framesPerPeriod()
		: m_initializedBlockSize;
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
			// ValueBuffer::interpolate stops at (n-1)/n; land on the exact model target
			// for manual/UI parameter changes so endpoints like 0.0 or 1.0 are reached cleanly.
			if (n > 0 && !p.model->controllerConnection())
			{
				const float target = normalizedValue(static_cast<int>(i));
				if (target != prev)
				{
					m_plugin->queueParameterChange(p.id, target, n - 1);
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
		int32_t& totalChannels, const QString& directionName)
	{
		const int busCount = audioBusCount(direction);
		for (int index = 0; index < busCount; ++index)
		{
			bridge::AudioBusInfo info;
			if (!audioBusInfo(direction, index, info) || info.channels <= 0) { continue; }

			if (info.channels > MaxChannelsPerAudioBuffer)
			{
				m_busLimitations << QStringLiteral(
					"Audio %1 bus %2 \"%3\" has %4 channels; only the first %5 are connected.")
					.arg(directionName).arg(index).arg(info.name)
					.arg(info.channels).arg(static_cast<int>(MaxChannelsPerAudioBuffer));
				info.channels = MaxChannelsPerAudioBuffer;
				info.layout = AudioChannelLayout::standard(
					static_cast<ch_cnt_t>(info.channels));
			}
			buses.push_back({info, totalChannels});
			totalChannels += info.channels;
		}

		const int declared = direction == bridge::BusDirection::Input
			? (m_plugin ? m_plugin->audioInputCount() : 0)
			: (m_plugin ? m_plugin->audioOutputCount() : 0);

		// The flat channel lists are defined as the concatenation of the
		// reported buses. Keep the adapter's declared count allocated even
		// when its metadata disagrees, but never invent a bus for it.
		if (declared > totalChannels)
		{
			m_busLimitations << QStringLiteral(
				"%1 channels are reported without a matching audio bus and are not connected.")
				.arg(directionName);
			totalChannels = declared;
		}
		else if (declared < totalChannels)
		{
			m_busLimitations << QStringLiteral(
				"Audio %1 buses report more channels than the adapter's flat channel list.")
				.arg(directionName);
		}
	};

	build(bridge::BusDirection::Input, m_inputBuses, m_inputBufferChannels, QStringLiteral("input"));
	build(bridge::BusDirection::Output, m_outputBuses, m_outputBufferChannels, QStringLiteral("output"));

	if (m_plugin) { m_busLimitations += m_plugin->audioBusLimitations(); }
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

	rebuildBusTopology();

	const int in = std::max(m_inputBufferChannels, m_plugin->audioInputCount());
	const int out = std::max(m_outputBufferChannels, m_plugin->audioOutputCount());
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
	m_latencySamples.store(m_plugin->latencySamples(), std::memory_order_relaxed);
}

const MxmPluginBridge::Bus* MxmPluginBridge::findBus(
	const std::vector<Bus>& buses, int busIndex) const
{
	if (buses.empty()) { return nullptr; }
	if (busIndex < 0)
	{
		for (const Bus& bus : buses)
		{
			if (bus.info.isMain) { return &bus; }
		}
		return &buses.front();
	}
	for (const Bus& bus : buses)
	{
		if (bus.info.index == busIndex) { return &bus; }
	}
	return nullptr;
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

	const auto layout = srcLayout.channels() <= src.channels()
		? srcLayout : AudioChannelLayout::discrete(src.channels());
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

	const auto layout = dstLayout.channels() <= dst.channels()
		? dstLayout : AudioChannelLayout::discrete(dst.channels());
	const auto count = std::min({frames, static_cast<f_cnt_t>(m_initializedBlockSize), dst.frames()});
	if (count == 0) { return; }

	const auto targets = convertedDestinationChannels(bus.info.layout, layout);
	for (ch_cnt_t channel = 0; channel < layout.channels(); ++channel)
	{
		if (!targets.test(channel)) { continue; }
		auto* samples = dst.bufferPtr(channel);
		if (mix)
		{
			if (dry != 1.0f)
			{
				for (f_cnt_t frame = 0; frame < count; ++frame) { samples[frame] *= dry; }
			}
		}
		else
		{
			std::fill_n(samples, count, 0.0f);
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

	const Bus* bus = findBus(m_outputBuses, busIndex);
	if (!m_initialized || !bus)
	{
		for (ch_cnt_t channel = 0; channel < dst.channels(); ++channel)
		{
			std::fill_n(dst.bufferPtr(channel), dst.frames(), 0.0f);
		}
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

int MxmPluginBridge::audioBusCount(bridge::BusDirection direction) const
{
	return m_plugin ? m_plugin->audioBusCount(direction) : 0;
}

bool MxmPluginBridge::audioBusInfo(bridge::BusDirection direction, int index,
	bridge::AudioBusInfo& out) const
{
	if (!m_plugin || index < 0) { return false; }

	out = {};
	out.index = index;
	if (!m_plugin->audioBusInfo(direction, index, out)) { return false; }

	if (out.layout.channels() != out.channels)
	{
		out.layout = AudioChannelLayout::standard(static_cast<ch_cnt_t>(out.channels));
	}
	if (out.id.isEmpty())
	{
		out.id = QStringLiteral("%1:%2")
			.arg(direction == bridge::BusDirection::Input
				? QStringLiteral("input") : QStringLiteral("output"))
			.arg(out.index);
	}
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

QStringList MxmPluginBridge::audioBusLimitations() const
{
	return m_busLimitations;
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

	// Drain pending note events lock-free and stably sort by sampleOffset so
	// concurrent multicore producers always deliver deterministic in-block order.
	std::size_t eventCount = 0;
	while (eventCount < EventQueueCapacity && m_pendingEvents.tryPop(m_eventScratch[eventCount]))
	{
		++eventCount;
	}
	for (std::size_t i = 1; i < eventCount; ++i)
	{
		const bridge::NoteEvent key = m_eventScratch[i];
		std::size_t j = i;
		while (j > 0 && m_eventScratch[j - 1].sampleOffset > key.sampleOffset)
		{
			m_eventScratch[j] = m_eventScratch[j - 1];
			--j;
		}
		m_eventScratch[j] = key;
	}
	for (std::size_t i = 0; i < eventCount; ++i)
	{
		const bridge::NoteEvent& e = m_eventScratch[i];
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

	const auto count = std::min<f_cnt_t>(frames, static_cast<f_cnt_t>(m_initializedBlockSize));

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

	if (!m_pendingEvents.tryPush(ne))
	{
		m_droppedMidiEvents.fetch_add(1, std::memory_order_relaxed);
	}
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
