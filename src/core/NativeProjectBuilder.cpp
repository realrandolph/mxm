/*
 * NativeProjectBuilder.cpp - shared builder emitting current-format MXM DataFile XML
 *
 * Copyright (c) 2026 MXM contributors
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
 */

#include "NativeProjectBuilder.h"

#include <algorithm>
#include <cmath>
#include <numbers>

#include <QDomDocument>
#include <QDomElement>
#include <QFileInfo>
#include <QIODevice>
#include <QTextStream>
#include <QtGlobal>

#include "DataFile.h"
#include "Engine.h"
#include "Ladspa2MXM.h"
#include "PathUtil.h"
#include "ProjectSchema.h"

namespace mxm
{

namespace
{

QString formatFloat(double value)
{
	if (!std::isfinite(value))
	{
		return QStringLiteral("0");
	}
	return QString::number(value, 'g', 6);
}

QString localAssetReference(const QString& relativePath)
{
	const QString path = QString(relativePath).replace(QLatin1Char('\\'), QLatin1Char('/'));
	if (path.isEmpty()
		|| QFileInfo(path).isAbsolute()
		|| PathUtil::baseLookup(path) != PathUtil::Base::Absolute)
	{
		return path;
	}
	return PathUtil::basePrefix(PathUtil::Base::LocalDir) + path;
}

bool isValidHexColor(const QString& color)
{
	if (color.size() != 7 || color[0] != QLatin1Char('#'))
	{
		return false;
	}
	for (qsizetype i = 1; i < color.size(); ++i)
	{
		const QChar ch = color[i];
		const bool isHex = (ch >= QLatin1Char('0') && ch <= QLatin1Char('9'))
			|| (ch >= QLatin1Char('a') && ch <= QLatin1Char('f'))
			|| (ch >= QLatin1Char('A') && ch <= QLatin1Char('F'));
		if (!isHex)
		{
			return false;
		}
	}
	return true;
}

void appendFxChain(
	QDomDocument& doc,
	QDomElement& parent,
	const QVector<NativeProjectBuilder::EffectSpec>& effects)
{
	QDomElement fxChainEl = doc.createElement(QStringLiteral("fxchain"));
	fxChainEl.setAttribute(QStringLiteral("enabled"), QStringLiteral("1"));
	fxChainEl.setAttribute(QStringLiteral("numofeffects"), QString::number(effects.size()));

	for (const auto& eff : effects)
	{
		if (eff.plugin.hostDescriptorName.isEmpty())
		{
			continue;
		}
		QDomElement effEl = doc.createElement(QStringLiteral("effect"));
		effEl.setAttribute(QStringLiteral("name"), eff.plugin.hostDescriptorName);
		effEl.setAttribute(QStringLiteral("on"), eff.enabled ? QStringLiteral("1") : QStringLiteral("0"));
		effEl.setAttribute(QStringLiteral("wet"), formatFloat(std::clamp(eff.wet, 0.0f, 1.0f)));
		effEl.setAttribute(QStringLiteral("autoquit"), QStringLiteral("1"));
		effEl.setAttribute(QStringLiteral("autoquit_numerator"), QStringLiteral("4"));
		effEl.setAttribute(QStringLiteral("autoquit_denominator"), QStringLiteral("4"));
		effEl.setAttribute(QStringLiteral("autoquit_syncmode"), QStringLiteral("0"));
		effEl.setAttribute(QStringLiteral("gate"), QStringLiteral("0"));

		QDomElement keyEl = doc.createElement(QStringLiteral("key"));
		if (!eff.plugin.keyAttributes.isEmpty())
		{
			for (auto it = eff.plugin.keyAttributes.constBegin(); it != eff.plugin.keyAttributes.constEnd(); ++it)
			{
				QDomElement attrEl = doc.createElement(QStringLiteral("attribute"));
				attrEl.setAttribute(QStringLiteral("name"), it.key());
				attrEl.setAttribute(QStringLiteral("value"), it.value());
				keyEl.appendChild(attrEl);
			}
		}
		else if (!eff.plugin.pluginKeyId.isEmpty())
		{
			QDomElement attrEl = doc.createElement(QStringLiteral("attribute"));
			attrEl.setAttribute(QStringLiteral("name"), QStringLiteral("id"));
			attrEl.setAttribute(QStringLiteral("value"), eff.plugin.pluginKeyId);
			keyEl.appendChild(attrEl);
		}
		effEl.appendChild(keyEl);

		if (!eff.plugin.ladspaPortValues.isEmpty())
		{
			QDomElement controlsEl = doc.createElement(QStringLiteral("ladspacontrols"));
			const int procCount = std::max(1, eff.plugin.ladspaProcessorCount);
			if (procCount > 1)
			{
				controlsEl.setAttribute(QStringLiteral("link"), eff.plugin.ladspaStereoLinked ? QStringLiteral("1") : QStringLiteral("0"));
			}
			controlsEl.setAttribute(QStringLiteral("ports"), QString::number(eff.plugin.ladspaPortValues.size() * procCount));
			for (int proc = 0; proc < procCount; ++proc)
			{
				for (auto it = eff.plugin.ladspaPortValues.constBegin(); it != eff.plugin.ladspaPortValues.constEnd(); ++it)
				{
					QDomElement portEl = doc.createElement(
						QStringLiteral("port%1%2").arg(proc).arg(it.key()));
					portEl.setAttribute(QStringLiteral("data"), formatFloat(it.value()));
					controlsEl.appendChild(portEl);
				}
			}
			effEl.appendChild(controlsEl);
		}
		else if (!eff.plugin.params.isEmpty())
		{
			const QString controlsTag = eff.plugin.controlElementName.isEmpty()
				? QStringLiteral("controls")
				: eff.plugin.controlElementName;
			QDomElement controlsEl = doc.createElement(controlsTag);
			for (auto it = eff.plugin.params.constBegin(); it != eff.plugin.params.constEnd(); ++it)
			{
				controlsEl.setAttribute(it.key(), it.value());
			}
			effEl.appendChild(controlsEl);
		}

		fxChainEl.appendChild(effEl);
	}

	parent.appendChild(fxChainEl);
}

QString normalizeForMatch(const QString& input)
{
	QString out;
	out.reserve(input.size());
	for (const QChar ch : input.toLower())
	{
		if (ch.isLetterOrNumber())
		{
			out.append(ch);
		}
	}
	return out;
}

} // namespace

void NativeProjectBuilder::setTempo(double bpm)
{
	if (std::isfinite(bpm) && bpm > 0.0)
	{
		m_tempo = std::clamp(bpm, 10.0, 999.0);
	}
}

void NativeProjectBuilder::setTimeSignature(int numerator, int denominator)
{
	m_timeSigNum = std::clamp(numerator, 1, 32);
	m_timeSigDen = std::clamp(denominator, 1, 32);
}

void NativeProjectBuilder::setMasterVolume(float volumePercent)
{
	if (std::isfinite(volumePercent))
	{
		m_masterVolume = std::clamp(volumePercent, 0.0f, 200.0f);
	}
}

void NativeProjectBuilder::setProjectNotes(const QString& notesHtmlOrText)
{
	m_projectNotes = notesHtmlOrText;
}

QString NativeProjectBuilder::addTrackGroup(
	const QString& name,
	const QString& colorHex,
	const QString& parentGroupId,
	bool collapsed)
{
	const QString groupId = QStringLiteral("group-%1").arg(m_groups.size() + 1);
	GroupEntry entry;
	entry.id = groupId;
	entry.name = name.trimmed().isEmpty() ? QStringLiteral("Group") : name.trimmed();
	entry.colorHex = isValidHexColor(colorHex) ? colorHex : QString();
	entry.parentGroupId = parentGroupId;
	entry.collapsed = collapsed;
	m_groups.push_back(std::move(entry));
	return groupId;
}

NativeProjectBuilder::MixerChannelEntry& NativeProjectBuilder::ensureMixerChannel(int num)
{
	const int clampedNum = std::max(0, num);
	auto it = m_mixerChannels.find(clampedNum);
	if (it == m_mixerChannels.end())
	{
		MixerChannelEntry entry;
		entry.num = clampedNum;
		entry.name = (clampedNum == 0)
			? QStringLiteral("Master")
			: QStringLiteral("Channel %1").arg(clampedNum);
		it = m_mixerChannels.insert(clampedNum, std::move(entry));
	}
	return it.value();
}

void NativeProjectBuilder::addMixerChannel(
	int channelNum,
	const QString& name,
	float linearVolume,
	bool muted,
	bool soloed,
	const QString& colorHex)
{
	MixerChannelEntry& entry = ensureMixerChannel(channelNum);
	if (!name.trimmed().isEmpty())
	{
		entry.name = name.trimmed();
	}
	if (std::isfinite(linearVolume))
	{
		entry.volume = std::clamp(linearVolume, 0.0f, 4.0f);
	}
	entry.muted = muted;
	entry.soloed = soloed;
	if (isValidHexColor(colorHex))
	{
		entry.colorHex = colorHex;
	}
}

void NativeProjectBuilder::addMixerSend(int fromChannel, int toChannel, float amount)
{
	if (fromChannel < 0 || toChannel < 0 || fromChannel == toChannel)
	{
		return;
	}
	MixerChannelEntry& src = ensureMixerChannel(fromChannel);
	ensureMixerChannel(toChannel);
	src.sends.push_back(SendEntry{toChannel, std::clamp(amount, 0.0f, 1.0f)});
}

void NativeProjectBuilder::addMixerEffect(
	int channelNum,
	const PluginMatch& effectPlugin,
	bool enabled,
	float wet)
{
	MixerChannelEntry& entry = ensureMixerChannel(channelNum);
	entry.effects.push_back(EffectSpec{effectPlugin, enabled, wet});
}

void NativeProjectBuilder::addMidiTrack(const MidiTrackSpec& spec)
{
	if (spec.mixerChannel > 0)
	{
		ensureMixerChannel(spec.mixerChannel);
	}
	const int idx = static_cast<int>(m_midiTracks.size());
	m_midiTracks.push_back(spec);
	m_trackOrder.push_back(TrackRecord{TrackKind::Midi, idx});
}

void NativeProjectBuilder::addAudioTrack(const AudioTrackSpec& spec)
{
	if (spec.mixerChannel > 0)
	{
		ensureMixerChannel(spec.mixerChannel);
	}
	const int idx = static_cast<int>(m_audioTracks.size());
	m_audioTracks.push_back(spec);
	m_trackOrder.push_back(TrackRecord{TrackKind::Audio, idx});
}

void NativeProjectBuilder::addAutomationTrack(const AutomationTrackSpec& spec)
{
	const int idx = static_cast<int>(m_automationTracks.size());
	m_automationTracks.push_back(spec);
	m_trackOrder.push_back(TrackRecord{TrackKind::Automation, idx});
}

std::optional<PluginCatalogEntry> NativeProjectBuilder::matchInstalledPlugin(
	const QString& pluginName,
	const QString& nativeUid,
	std::optional<PluginFormat> preferredFormat,
	Plugin::Type pluginType)
{
	const QVector<PluginCatalogEntry> candidates = PluginCatalog::instance().query(
		{}, pluginType, std::nullopt, PluginStatus::Available);

	const QString normUid = normalizeForMatch(nativeUid);
	const QString normName = normalizeForMatch(pluginName);

	// Pass 1: exact UID / id match (preferred format first).
	if (!normUid.isEmpty())
	{
		for (const auto& entry : candidates)
		{
			if (preferredFormat.has_value() && entry.format != *preferredFormat)
			{
				continue;
			}
			if (normalizeForMatch(entry.id) == normUid)
			{
				return entry;
			}
		}
		for (const auto& entry : candidates)
		{
			if (normalizeForMatch(entry.id) == normUid)
			{
				return entry;
			}
		}
	}

	// Pass 2: exact normalized display name match (preferred format first).
	if (!normName.isEmpty())
	{
		for (const auto& entry : candidates)
		{
			if (preferredFormat.has_value() && entry.format != *preferredFormat)
			{
				continue;
			}
			if (normalizeForMatch(entry.name) == normName)
			{
				return entry;
			}
		}
		for (const auto& entry : candidates)
		{
			if (normalizeForMatch(entry.name) == normName)
			{
				return entry;
			}
		}
	}

	return std::nullopt;
}

std::optional<NativeProjectBuilder::LadspaPluginInfo> NativeProjectBuilder::findLadspaPluginByLabel(
	const QString& pluginLabel)
{
	if (pluginLabel.isEmpty())
	{
		return std::nullopt;
	}
	Ladspa2MXM* manager = Engine::getLADSPAManager();
	if (!manager)
	{
		return std::nullopt;
	}
	const l_sortable_plugin_t effects = manager->getValidEffects();
	for (const auto& entry : effects)
	{
		const ladspa_key_t& key = entry.second;
		if (key.second != pluginLabel)
		{
			continue;
		}
		QString baseName = key.first;
		if (baseName.endsWith(QStringLiteral(".so"), Qt::CaseInsensitive))
		{
			baseName.chop(3);
		}
		else if (baseName.endsWith(QStringLiteral(".dll"), Qt::CaseInsensitive))
		{
			baseName.chop(4);
		}
		else if (baseName.endsWith(QStringLiteral(".dylib"), Qt::CaseInsensitive))
		{
			baseName.chop(6);
		}
		const LadspaManagerDescription* desc = manager->getDescription(key);
		LadspaPluginInfo info;
		info.extensionlessFile = baseName;
		info.pluginLabel = key.second;
		info.inputChannels = desc ? desc->inputChannels : 0;
		info.outputChannels = desc ? desc->outputChannels : 0;
		return info;
	}
	return std::nullopt;
}

NativeProjectBuilder::EffectSpec NativeProjectBuilder::makeLadspaEffect(
	const QString& extensionlessFile,
	const QString& pluginLabel,
	const QMap<int, float>& portValues,
	bool stereoLinked,
	int processorCount,
	float wet,
	bool enabled)
{
	EffectSpec spec;
	spec.plugin.hostDescriptorName = QStringLiteral("ladspaeffect");
	spec.plugin.controlElementName = QStringLiteral("ladspacontrols");
	spec.plugin.format = PluginFormat::Ladspa;
	spec.plugin.keyAttributes.insert(QStringLiteral("file"), extensionlessFile);
	spec.plugin.keyAttributes.insert(QStringLiteral("plugin"), pluginLabel);
	spec.plugin.ladspaPortValues = portValues;
	spec.plugin.ladspaStereoLinked = stereoLinked;
	spec.plugin.ladspaProcessorCount = std::max(1, processorCount);
	spec.enabled = enabled;
	spec.wet = std::clamp(std::isfinite(wet) ? wet : 1.0f, 0.0f, 1.0f);
	return spec;
}

NativeProjectBuilder::EffectSpec NativeProjectBuilder::makePhaserEffect(
	const PhaserSpec& ph,
	bool* usedLadspaOut)
{
	if (ph.allowLadspa)
	{
		if (const auto info = findLadspaPluginByLabel(QStringLiteral("Phaser"));
			info.has_value() && info->inputChannels == 2 && info->outputChannels == 2)
		{
			const float wet = std::clamp(std::isfinite(ph.wetMix) ? ph.wetMix : 0.5f, 0.0f, 1.0f);
			const float depthCents = std::clamp(
				(std::isfinite(ph.modDepthNorm) ? ph.modDepthNorm : 0.0f) * 10800.0f, 0.0f, 10800.0f);
			// Verified against bundled Calf Phaser (veal / "Phaser", ID 33924, 2in/2out):
			// 4=Center Freq, 5=Mod depth (cents), 6=Mod rate (Hz), 7=Feedback,
			// 8=# Stages, 9=Stereo phase (deg), 10=Reset, 11=Amount (wet),
			// 12=Dry Amount, 13=Active, 14=Input Gain, 15=Output Gain, 24=LFO.
			QMap<int, float> ports;
			ports.insert(4, std::clamp(std::isfinite(ph.centerFreqHz) ? ph.centerFreqHz : 1000.0f, 20.0f, 20000.0f));
			ports.insert(5, depthCents);
			ports.insert(6, std::clamp(std::isfinite(ph.modRateHz) ? ph.modRateHz : 0.5f, 0.01f, 20.0f));
			ports.insert(7, std::clamp(std::isfinite(ph.feedback) ? ph.feedback : 0.0f, -0.99f, 0.99f));
			ports.insert(8, static_cast<float>(std::clamp(ph.stages, 1, 12)));
			ports.insert(9, std::clamp(std::isfinite(ph.stereoPhaseDeg) ? ph.stereoPhaseDeg : 180.0f, 0.0f, 360.0f));
			ports.insert(10, 0.0f);
			ports.insert(11, wet);
			ports.insert(12, 1.0f - wet);
			ports.insert(13, 1.0f);
			ports.insert(14, 1.0f);
			ports.insert(15, 1.0f);
			ports.insert(24, 1.0f);

			if (usedLadspaOut) { *usedLadspaOut = true; }
			// Dry/wet mix is handled internally via Amount/Dry Amount ports.
			return makeLadspaEffect(info->extensionlessFile, info->pluginLabel, ports, true, 1, 1.0f, ph.enabled);
		}
	}

	if (usedLadspaOut) { *usedLadspaOut = false; }
	const float delayMs = std::clamp(1000.0f / std::max(100.0f, ph.centerFreqHz), 0.1f, 20.0f);
	const float lfoAmt = std::clamp(ph.modDepthNorm * 0.0025f, 0.0f, 0.0025f);
	return makeFlangerEffect(delayMs, ph.modRateHz, lfoAmt, ph.feedback, ph.wetMix, ph.enabled);
}

NativeProjectBuilder::EffectSpec NativeProjectBuilder::makeStereoDelayEffect(
	const StereoDelaySpec& sd,
	bool* usedLadspaOut)
{
	if (sd.allowLadspa)
	{
		if (const auto info = findLadspaPluginByLabel(QStringLiteral("tap_stereo_echo"));
			info.has_value() && info->inputChannels == 2 && info->outputChannels == 2)
		{
			auto linearToEchoDb = [](float linear) -> float {
				if (!std::isfinite(linear) || linear <= 1e-4f)
				{
					return -70.0f;
				}
				return std::clamp(20.0f * std::log10(linear), -70.0f, 0.0f);
			};
			const float wet = std::clamp(std::isfinite(sd.wetMix) ? sd.wetMix : 0.35f, 0.0f, 1.0f);
			const float echoDb = linearToEchoDb(wet);
			const float dryDb = linearToEchoDb(1.0f - wet);
			// Verified against bundled TAP Stereo Echo (tap_echo / "tap_stereo_echo", ID 2143, 2in/2out):
			// 0=L Delay [ms], 1=L Feedback [%], 2=R/Haas Delay [ms], 3=R/Haas Feedback [%],
			// 4=L Echo Level [dB], 5=R Echo Level [dB], 6=Dry Level [dB],
			// 7=Cross Mode, 8=Haas Effect, 9=Swap Outputs.
			QMap<int, float> ports;
			ports.insert(0, std::clamp(std::isfinite(sd.delayMsL) ? sd.delayMsL : 250.0f, 0.0f, 2000.0f));
			ports.insert(1, std::clamp((std::isfinite(sd.feedbackL) ? sd.feedbackL : 0.0f) * 100.0f, 0.0f, 100.0f));
			ports.insert(2, std::clamp(std::isfinite(sd.delayMsR) ? sd.delayMsR : 250.0f, 0.0f, 2000.0f));
			ports.insert(3, std::clamp((std::isfinite(sd.feedbackR) ? sd.feedbackR : 0.0f) * 100.0f, 0.0f, 100.0f));
			ports.insert(4, echoDb);
			ports.insert(5, echoDb);
			ports.insert(6, dryDb);
			ports.insert(7, sd.crossFeedback ? 1.0f : 0.0f);
			ports.insert(8, 0.0f);
			ports.insert(9, 0.0f);

			if (usedLadspaOut) { *usedLadspaOut = true; }
			// Dry/wet mix is handled internally in dB via Echo/Dry Level ports.
			return makeLadspaEffect(info->extensionlessFile, info->pluginLabel, ports, true, 1, 1.0f, sd.enabled);
		}
	}

	if (usedLadspaOut) { *usedLadspaOut = false; }
	const float delaySec = std::clamp(sd.delayMsL / 1000.0f, 0.01f, 5.0f);
	return makeDelayEffect(delaySec, sd.feedbackL, sd.wetMix, 0.0f, sd.enabled);
}

NativeProjectBuilder::EffectSpec NativeProjectBuilder::makeReverbEffect(
	float decaySeconds,
	float wetMix,
	float lowpassHz,
	float outputGainDb,
	bool enabled)
{
	// Map decaySeconds (~0.2..12s) smoothly onto ReverbSC size [0.25..0.99].
	const float clampedDecay = std::clamp(std::isfinite(decaySeconds) ? decaySeconds : 1.5f, 0.05f, 20.0f);
	const float size = std::clamp(0.25f + 0.74f * std::log10(1.0f + clampedDecay) / std::log10(13.0f), 0.0f, 1.0f);
	const float color = std::clamp(std::isfinite(lowpassHz) ? lowpassHz : 10000.0f, 100.0f, 15000.0f);
	const float outGain = std::clamp(std::isfinite(outputGainDb) ? outputGainDb : 0.0f, -60.0f, 15.0f);

	EffectSpec spec;
	spec.plugin.hostDescriptorName = QStringLiteral("reverbsc");
	spec.plugin.controlElementName = QStringLiteral("ReverbSCControls");
	spec.plugin.format = PluginFormat::Native;
	spec.plugin.params.insert(QStringLiteral("input_gain"), QStringLiteral("0"));
	spec.plugin.params.insert(QStringLiteral("size"), formatFloat(size));
	spec.plugin.params.insert(QStringLiteral("color"), formatFloat(color));
	spec.plugin.params.insert(QStringLiteral("output_gain"), formatFloat(outGain));
	spec.enabled = enabled;
	spec.wet = std::clamp(std::isfinite(wetMix) ? wetMix : 0.5f, 0.0f, 1.0f);
	return spec;
}

NativeProjectBuilder::EffectSpec NativeProjectBuilder::makeCompressorEffect(
	float thresholdDb,
	float ratio,
	float attackMs,
	float releaseMs,
	float kneeDb,
	float makeupGainDb,
	float wetMix,
	bool enabled,
	bool limiterMode,
	bool autoMakeup,
	float autoRelease,
	int peakMode,
	float lookaheadMs)
{
	EffectSpec spec;
	spec.plugin.hostDescriptorName = QStringLiteral("compressor");
	spec.plugin.controlElementName = QStringLiteral("CompressorControls");
	spec.plugin.format = PluginFormat::Native;
	spec.plugin.params.insert(QStringLiteral("threshold"), formatFloat(std::clamp(thresholdDb, -60.0f, 0.0f)));
	spec.plugin.params.insert(QStringLiteral("ratio"), formatFloat(std::clamp(ratio, 1.0f, 20.0f)));
	spec.plugin.params.insert(QStringLiteral("attack"), formatFloat(std::clamp(attackMs, 0.005f, 250.0f)));
	spec.plugin.params.insert(QStringLiteral("release"), formatFloat(std::clamp(releaseMs, 1.0f, 2500.0f)));
	spec.plugin.params.insert(QStringLiteral("knee"), formatFloat(std::clamp(kneeDb, 0.0f, 96.0f)));
	spec.plugin.params.insert(QStringLiteral("outGain"), formatFloat(std::clamp(makeupGainDb, -60.0f, 30.0f)));
	spec.plugin.params.insert(QStringLiteral("limiter"), limiterMode ? QStringLiteral("1") : QStringLiteral("0"));
	spec.plugin.params.insert(QStringLiteral("autoMakeup"), autoMakeup ? QStringLiteral("1") : QStringLiteral("0"));
	spec.plugin.params.insert(QStringLiteral("autoRelease"), formatFloat(std::clamp(autoRelease, 0.0f, 100.0f)));
	spec.plugin.params.insert(QStringLiteral("peakmode"), QString::number(std::clamp(peakMode, 0, 1)));
	const float clampedLookahead = std::clamp(lookaheadMs, 0.0f, 20.0f);
	spec.plugin.params.insert(QStringLiteral("lookahead"), clampedLookahead > 0.0f ? QStringLiteral("1") : QStringLiteral("0"));
	spec.plugin.params.insert(QStringLiteral("lookaheadLength"), formatFloat(clampedLookahead));
	spec.plugin.params.insert(QStringLiteral("mix"), formatFloat(std::clamp(wetMix * 100.0f, 0.0f, 100.0f)));
	spec.enabled = enabled;
	spec.wet = 1.0f; // Mix handled inside CompressorControls::mix
	return spec;
}

NativeProjectBuilder::EffectSpec NativeProjectBuilder::makeEqEffect(
	float outputGainDb,
	const QVector<EqBandSpec>& bands,
	bool enabled)
{
	EffectSpec spec;
	spec.plugin.hostDescriptorName = QStringLiteral("eq");
	spec.plugin.controlElementName = QStringLiteral("Eq");
	spec.plugin.format = PluginFormat::Native;
	spec.plugin.params.insert(QStringLiteral("Inputgain"), QStringLiteral("0"));
	spec.plugin.params.insert(QStringLiteral("Outputgain"), formatFloat(std::clamp(outputGainDb, -60.0f, 20.0f)));

	bool hpUsed = false;
	bool lowShelfUsed = false;
	bool highShelfUsed = false;
	bool lpUsed = false;
	int peakIndex = 0;

	for (const EqBandSpec& band : bands)
	{
		if (!band.enabled)
		{
			continue;
		}
		const float freq = std::clamp(std::isfinite(band.freqHz) ? band.freqHz : 1000.0f, 20.0f, 20000.0f);
		const float gain = std::clamp(std::isfinite(band.gainDb) ? band.gainDb : 0.0f, -18.0f, 18.0f);
		const float q = std::clamp(std::isfinite(band.q) ? band.q : 0.707f, 0.05f, 10.0f);
		// EqPeakFilter (plugins/Eq/EqFilter.h) uses RBJ bandwidth in octaves:
		// alpha = sin(w0) * sinh((ln(2)/2) * bw * w0 / sin(w0)), so bw = (2/ln(2)) * asinh(1/(2*Q)).
		const float bwOct = std::clamp(
			(2.0f / std::numbers::ln2_v<float>) * std::asinh(1.0f / (2.0f * q)),
			0.1f, 4.0f);

		auto assignPeak = [&]() {
			if (peakIndex >= 4)
			{
				qWarning("NativeProjectBuilder::makeEqEffect: dropping EQ band beyond the 4 available peak bands (freq=%.1f Hz).",
					static_cast<double>(freq));
				return;
			}
			const int num = peakIndex + 1;
			spec.plugin.params.insert(QStringLiteral("Peak%1active").arg(num), QStringLiteral("1"));
			spec.plugin.params.insert(QStringLiteral("Peak%1freq").arg(num), formatFloat(freq));
			spec.plugin.params.insert(QStringLiteral("Peak%1gain").arg(num), formatFloat(gain));
			spec.plugin.params.insert(QStringLiteral("Peak%1bw").arg(num), formatFloat(bwOct));
			++peakIndex;
		};

		switch (band.type)
		{
			case EqBandSpec::Type::HighPass:
				if (!hpUsed)
				{
					const int hpSlope = (band.slopeDbPerOct >= 48) ? 2 : ((band.slopeDbPerOct >= 24) ? 1 : 0);
					spec.plugin.params.insert(QStringLiteral("HPactive"), QStringLiteral("1"));
					spec.plugin.params.insert(QStringLiteral("HPfreq"), formatFloat(freq));
					spec.plugin.params.insert(QStringLiteral("HPres"), formatFloat(std::clamp(q, 0.003f, 10.0f)));
					spec.plugin.params.insert(QStringLiteral("HP12"), hpSlope == 0 ? QStringLiteral("1") : QStringLiteral("0"));
					spec.plugin.params.insert(QStringLiteral("HP24"), hpSlope == 1 ? QStringLiteral("1") : QStringLiteral("0"));
					spec.plugin.params.insert(QStringLiteral("HP48"), hpSlope == 2 ? QStringLiteral("1") : QStringLiteral("0"));
					spec.plugin.params.insert(QStringLiteral("HP"), QString::number(hpSlope));
					hpUsed = true;
				}
				else
				{
					qWarning("NativeProjectBuilder::makeEqEffect: dropping extra high-pass filter band (freq=%.1f Hz).",
						static_cast<double>(freq));
				}
				break;
			case EqBandSpec::Type::LowShelf:
				if (!lowShelfUsed)
				{
					spec.plugin.params.insert(QStringLiteral("Lowshelfactive"), QStringLiteral("1"));
					spec.plugin.params.insert(QStringLiteral("LowShelffreq"), formatFloat(freq));
					spec.plugin.params.insert(QStringLiteral("Lowshelfgain"), formatFloat(gain));
					spec.plugin.params.insert(QStringLiteral("LowShelfres"), formatFloat(std::clamp(q, 0.55f, 10.0f)));
					lowShelfUsed = true;
				}
				else
				{
					assignPeak();
				}
				break;
			case EqBandSpec::Type::Peak:
				assignPeak();
				break;
			case EqBandSpec::Type::HighShelf:
				if (!highShelfUsed)
				{
					spec.plugin.params.insert(QStringLiteral("Highshelfactive"), QStringLiteral("1"));
					spec.plugin.params.insert(QStringLiteral("Highshelffreq"), formatFloat(freq));
					spec.plugin.params.insert(QStringLiteral("HighShelfgain"), formatFloat(gain));
					spec.plugin.params.insert(QStringLiteral("HighShelfres"), formatFloat(std::clamp(q, 0.55f, 10.0f)));
					highShelfUsed = true;
				}
				else
				{
					assignPeak();
				}
				break;
			case EqBandSpec::Type::LowPass:
				if (!lpUsed)
				{
					const int lpSlope = (band.slopeDbPerOct >= 48) ? 2 : ((band.slopeDbPerOct >= 24) ? 1 : 0);
					spec.plugin.params.insert(QStringLiteral("LPactive"), QStringLiteral("1"));
					spec.plugin.params.insert(QStringLiteral("LPfreq"), formatFloat(freq));
					spec.plugin.params.insert(QStringLiteral("LPres"), formatFloat(std::clamp(q, 0.003f, 10.0f)));
					spec.plugin.params.insert(QStringLiteral("LP12"), lpSlope == 0 ? QStringLiteral("1") : QStringLiteral("0"));
					spec.plugin.params.insert(QStringLiteral("LP24"), lpSlope == 1 ? QStringLiteral("1") : QStringLiteral("0"));
					spec.plugin.params.insert(QStringLiteral("LP48"), lpSlope == 2 ? QStringLiteral("1") : QStringLiteral("0"));
					spec.plugin.params.insert(QStringLiteral("LP"), QString::number(lpSlope));
					lpUsed = true;
				}
				else
				{
					qWarning("NativeProjectBuilder::makeEqEffect: dropping extra low-pass filter band (freq=%.1f Hz).",
						static_cast<double>(freq));
				}
				break;
		}
	}

	spec.enabled = enabled;
	spec.wet = 1.0f;
	return spec;
}

NativeProjectBuilder::EffectSpec NativeProjectBuilder::makeDelayEffect(
	float delaySeconds,
	float feedback,
	float wetMix,
	float outGainDb,
	bool enabled)
{
	EffectSpec spec;
	spec.plugin.hostDescriptorName = QStringLiteral("delay");
	spec.plugin.controlElementName = QStringLiteral("Delay");
	spec.plugin.format = PluginFormat::Native;
	spec.plugin.params.insert(QStringLiteral("DelayTimeSamples"), formatFloat(std::clamp(delaySeconds, 0.01f, 5.0f)));
	// Note: MXM DelayControls intentionally uses the historical spelling "FeebackAmount".
	spec.plugin.params.insert(QStringLiteral("FeebackAmount"), formatFloat(std::clamp(feedback, 0.0f, 1.0f)));
	spec.plugin.params.insert(QStringLiteral("OutGain"), formatFloat(std::clamp(outGainDb, -60.0f, 20.0f)));
	spec.enabled = enabled;
	spec.wet = std::clamp(wetMix, 0.0f, 1.0f);
	return spec;
}

NativeProjectBuilder::EffectSpec NativeProjectBuilder::makeDualFilterEffect(
	float cutoffHz,
	float resonance,
	int filterType,
	float wetMix,
	bool enabled)
{
	EffectSpec spec;
	spec.plugin.hostDescriptorName = QStringLiteral("dualfilter");
	spec.plugin.controlElementName = QStringLiteral("DualFilterControls");
	spec.plugin.format = PluginFormat::Native;
	spec.plugin.params.insert(QStringLiteral("enabled1"), QStringLiteral("1"));
	spec.plugin.params.insert(QStringLiteral("filter1"), QString::number(std::clamp(filterType, 0, 21)));
	spec.plugin.params.insert(QStringLiteral("cut1"), formatFloat(std::clamp(cutoffHz, 1.0f, 20000.0f)));
	spec.plugin.params.insert(QStringLiteral("res1"), formatFloat(std::clamp(resonance, 0.01f, 10.0f)));
	spec.plugin.params.insert(QStringLiteral("gain1"), QStringLiteral("100"));
	spec.plugin.params.insert(QStringLiteral("mix"), QStringLiteral("-1")); // Filter 1 only
	spec.plugin.params.insert(QStringLiteral("enabled2"), QStringLiteral("0"));
	spec.enabled = enabled;
	spec.wet = std::clamp(wetMix, 0.0f, 1.0f);
	return spec;
}

NativeProjectBuilder::EffectSpec NativeProjectBuilder::makeFlangerEffect(
	float delayMs,
	float lfoFreqHz,
	float lfoAmountSeconds,
	float feedback,
	float wetMix,
	bool enabled)
{
	EffectSpec spec;
	spec.plugin.hostDescriptorName = QStringLiteral("flanger");
	spec.plugin.controlElementName = QStringLiteral("Flanger");
	spec.plugin.format = PluginFormat::Native;
	const float delaySec = std::clamp(delayMs / 1000.0f, 0.0001f, 0.05f);
	// Note: FlangerEffect.cpp computes LFO frequency as (1.0 / LfoFrequency), so
	// LfoFrequency stores the LFO period in seconds rather than Hz.
	const float lfoPeriodSec = std::clamp(1.0f / std::max(0.01f, lfoFreqHz), 0.01f, 60.0f);
	spec.plugin.params.insert(QStringLiteral("DelayTimeSamples"), formatFloat(delaySec));
	spec.plugin.params.insert(QStringLiteral("LfoFrequency"), formatFloat(lfoPeriodSec));
	spec.plugin.params.insert(QStringLiteral("LfoAmount"), formatFloat(std::clamp(lfoAmountSeconds, 0.0f, 0.0025f)));
	spec.plugin.params.insert(QStringLiteral("LfoPhase"), QStringLiteral("90"));
	spec.plugin.params.insert(QStringLiteral("Feedback"), formatFloat(std::clamp(feedback, -1.0f, 1.0f)));
	spec.enabled = enabled;
	spec.wet = std::clamp(wetMix, 0.0f, 1.0f);
	return spec;
}

NativeProjectBuilder::EffectSpec NativeProjectBuilder::makeBitcrushEffect(
	float bitDepth,
	float sampleRateHz,
	float outGainDb,
	float wetMix,
	bool enabled)
{
	// MXM's bitcrush plugin quantizes using levels in [1..256] (max 8-bit).
	const float effectiveBits = std::clamp(std::isfinite(bitDepth) ? bitDepth : 8.0f, 1.0f, 8.0f);
	const float levels = std::clamp(std::pow(2.0f, effectiveBits), 1.0f, 256.0f);

	EffectSpec spec;
	spec.plugin.hostDescriptorName = QStringLiteral("bitcrush");
	spec.plugin.controlElementName = QStringLiteral("bitcrushcontrols");
	spec.plugin.format = PluginFormat::Native;
	spec.plugin.params.insert(QStringLiteral("rate"), formatFloat(std::clamp(sampleRateHz, 20.0f, 44100.0f)));
	spec.plugin.params.insert(QStringLiteral("levels"), formatFloat(levels));
	spec.plugin.params.insert(QStringLiteral("outgain"), formatFloat(std::clamp(outGainDb, -20.0f, 20.0f)));
	spec.plugin.params.insert(QStringLiteral("rateon"), QStringLiteral("1"));
	spec.plugin.params.insert(QStringLiteral("depthon"), QStringLiteral("1"));
	spec.enabled = enabled;
	spec.wet = std::clamp(wetMix, 0.0f, 1.0f);
	return spec;
}

NativeProjectBuilder::EffectSpec NativeProjectBuilder::makeDistortionEffect(
	float driveDb,
	float outGainDb,
	float wetMix,
	bool enabled,
	int distType)
{
	EffectSpec spec;
	spec.plugin.hostDescriptorName = QStringLiteral("slewdistortion");
	spec.plugin.controlElementName = QStringLiteral("SlewDistortionControls");
	spec.plugin.format = PluginFormat::Native;
	spec.plugin.params.insert(QStringLiteral("distType1"), QString::number(std::clamp(distType, 0, 9)));
	spec.plugin.params.insert(QStringLiteral("drive1"), formatFloat(std::clamp(driveDb, -24.0f, 24.0f)));
	spec.plugin.params.insert(QStringLiteral("outVol1"), formatFloat(std::clamp(outGainDb, -24.0f, 24.0f)));
	spec.plugin.params.insert(QStringLiteral("mix1"), formatFloat(std::clamp(wetMix, 0.0f, 1.0f)));
	spec.enabled = enabled;
	spec.wet = 1.0f;
	return spec;
}

NativeProjectBuilder::EffectSpec NativeProjectBuilder::makeAmplifierEffect(
	float gainDb,
	float panNormalized,
	bool enabled)
{
	const float volPercent = std::clamp(std::pow(10.0f, gainDb / 20.0f) * 100.0f, 0.0f, 200.0f);
	const float panPercent = std::clamp(panNormalized * 100.0f, -100.0f, 100.0f);

	EffectSpec spec;
	spec.plugin.hostDescriptorName = QStringLiteral("amplifier");
	spec.plugin.controlElementName = QStringLiteral("AmplifierControls");
	spec.plugin.format = PluginFormat::Native;
	spec.plugin.params.insert(QStringLiteral("volume"), formatFloat(volPercent));
	spec.plugin.params.insert(QStringLiteral("pan"), formatFloat(panPercent));
	spec.plugin.params.insert(QStringLiteral("left"), QStringLiteral("100"));
	spec.plugin.params.insert(QStringLiteral("right"), QStringLiteral("100"));
	spec.enabled = enabled;
	spec.wet = 1.0f;
	return spec;
}

NativeProjectBuilder::EffectSpec NativeProjectBuilder::makeStereoEnhancerEffect(
	float widthNormalized,
	bool enabled)
{
	// Ableton Utility Width [0..2] (1.0 = normal). Map excess width onto [0..180].
	const float widthDeg = std::clamp((widthNormalized - 1.0f) * 90.0f, 0.0f, 180.0f);

	EffectSpec spec;
	spec.plugin.hostDescriptorName = QStringLiteral("stereoenhancer");
	spec.plugin.controlElementName = QStringLiteral("stereoenhancercontrols");
	spec.plugin.format = PluginFormat::Native;
	spec.plugin.params.insert(QStringLiteral("width"), formatFloat(widthDeg));
	spec.enabled = enabled;
	spec.wet = 1.0f;
	return spec;
}

NativeProjectBuilder::EffectSpec NativeProjectBuilder::makeFrequencyShifterEffect(
	float shiftHz,
	float wetMix,
	bool enabled)
{
	EffectSpec spec;
	spec.plugin.hostDescriptorName = QStringLiteral("frequencyshifter");
	spec.plugin.controlElementName = QStringLiteral("FrequencyShifterControls");
	spec.plugin.format = PluginFormat::Native;
	spec.plugin.params.insert(QStringLiteral("freqShift"), formatFloat(std::clamp(shiftHz, -20000.0f, 20000.0f)));
	spec.plugin.params.insert(QStringLiteral("mix"), formatFloat(std::clamp(wetMix, 0.0f, 1.0f)));
	spec.enabled = enabled;
	spec.wet = 1.0f;
	return spec;
}

NativeProjectBuilder::EffectSpec NativeProjectBuilder::makeMultibandCompressorEffect(
	const MultibandCompressorSpec& mb)
{
	EffectSpec spec;
	spec.plugin.hostDescriptorName = QStringLiteral("lomm");
	spec.plugin.controlElementName = QStringLiteral("LOMMControls");
	spec.plugin.format = PluginFormat::Native;
	spec.plugin.params.insert(QStringLiteral("depth"), formatFloat(std::clamp(mb.depth, 0.0f, 1.0f)));
	spec.plugin.params.insert(QStringLiteral("time"), formatFloat(std::clamp(mb.time, 0.0f, 10.0f)));
	spec.plugin.params.insert(QStringLiteral("inVol"), formatFloat(std::clamp(mb.inVol, -48.0f, 48.0f)));
	spec.plugin.params.insert(QStringLiteral("outVol"), formatFloat(std::clamp(mb.outVol, -48.0f, 48.0f)));
	spec.plugin.params.insert(QStringLiteral("split1"), formatFloat(std::clamp(mb.split1, 20.0f, 20000.0f)));
	spec.plugin.params.insert(QStringLiteral("split2"), formatFloat(std::clamp(mb.split2, 20.0f, 20000.0f)));
	spec.plugin.params.insert(QStringLiteral("split1Enabled"), mb.split1Enabled ? QStringLiteral("1") : QStringLiteral("0"));
	spec.plugin.params.insert(QStringLiteral("split2Enabled"), mb.split2Enabled ? QStringLiteral("1") : QStringLiteral("0"));
	spec.plugin.params.insert(QStringLiteral("band1Enabled"), mb.band1Enabled ? QStringLiteral("1") : QStringLiteral("0"));
	spec.plugin.params.insert(QStringLiteral("band2Enabled"), mb.band2Enabled ? QStringLiteral("1") : QStringLiteral("0"));
	spec.plugin.params.insert(QStringLiteral("band3Enabled"), mb.band3Enabled ? QStringLiteral("1") : QStringLiteral("0"));
	spec.plugin.params.insert(QStringLiteral("inHigh"), formatFloat(std::clamp(mb.inHigh, -48.0f, 48.0f)));
	spec.plugin.params.insert(QStringLiteral("inMid"), formatFloat(std::clamp(mb.inMid, -48.0f, 48.0f)));
	spec.plugin.params.insert(QStringLiteral("inLow"), formatFloat(std::clamp(mb.inLow, -48.0f, 48.0f)));
	spec.plugin.params.insert(QStringLiteral("outHigh"), formatFloat(std::clamp(mb.outHigh, -48.0f, 48.0f)));
	spec.plugin.params.insert(QStringLiteral("outMid"), formatFloat(std::clamp(mb.outMid, -48.0f, 48.0f)));
	spec.plugin.params.insert(QStringLiteral("outLow"), formatFloat(std::clamp(mb.outLow, -48.0f, 48.0f)));
	spec.plugin.params.insert(QStringLiteral("aThreshH"), formatFloat(std::clamp(mb.aThreshH, -96.0f, 0.0f)));
	spec.plugin.params.insert(QStringLiteral("aThreshM"), formatFloat(std::clamp(mb.aThreshM, -96.0f, 0.0f)));
	spec.plugin.params.insert(QStringLiteral("aThreshL"), formatFloat(std::clamp(mb.aThreshL, -96.0f, 0.0f)));
	spec.plugin.params.insert(QStringLiteral("aRatioH"), formatFloat(std::clamp(mb.aRatioH, 1.0f, 99.99f)));
	spec.plugin.params.insert(QStringLiteral("aRatioM"), formatFloat(std::clamp(mb.aRatioM, 1.0f, 99.99f)));
	spec.plugin.params.insert(QStringLiteral("aRatioL"), formatFloat(std::clamp(mb.aRatioL, 1.0f, 99.99f)));
	spec.plugin.params.insert(QStringLiteral("bThreshH"), formatFloat(std::clamp(mb.bThreshH, -96.0f, 0.0f)));
	spec.plugin.params.insert(QStringLiteral("bThreshM"), formatFloat(std::clamp(mb.bThreshM, -96.0f, 0.0f)));
	spec.plugin.params.insert(QStringLiteral("bThreshL"), formatFloat(std::clamp(mb.bThreshL, -96.0f, 0.0f)));
	spec.plugin.params.insert(QStringLiteral("bRatioH"), formatFloat(std::clamp(mb.bRatioH, 1.0f, 99.99f)));
	spec.plugin.params.insert(QStringLiteral("bRatioM"), formatFloat(std::clamp(mb.bRatioM, 1.0f, 99.99f)));
	spec.plugin.params.insert(QStringLiteral("bRatioL"), formatFloat(std::clamp(mb.bRatioL, 1.0f, 99.99f)));
	spec.plugin.params.insert(QStringLiteral("atkH"), formatFloat(std::clamp(mb.atkH, 0.0f, 1000.0f)));
	spec.plugin.params.insert(QStringLiteral("atkM"), formatFloat(std::clamp(mb.atkM, 0.0f, 1000.0f)));
	spec.plugin.params.insert(QStringLiteral("atkL"), formatFloat(std::clamp(mb.atkL, 0.0f, 1000.0f)));
	spec.plugin.params.insert(QStringLiteral("relH"), formatFloat(std::clamp(mb.relH, 0.0f, 1000.0f)));
	spec.plugin.params.insert(QStringLiteral("relM"), formatFloat(std::clamp(mb.relM, 0.0f, 1000.0f)));
	spec.plugin.params.insert(QStringLiteral("relL"), formatFloat(std::clamp(mb.relL, 0.0f, 1000.0f)));
	spec.plugin.params.insert(QStringLiteral("knee"), formatFloat(std::clamp(mb.knee, 0.0f, 36.0f)));
	spec.plugin.params.insert(QStringLiteral("mix"), formatFloat(std::clamp(mb.mix, 0.0f, 1.0f)));
	spec.enabled = mb.enabled;
	spec.wet = 1.0f;
	return spec;
}

NativeProjectBuilder::PluginMatch NativeProjectBuilder::makeSampleInstrument(
	const QString& stagedSampleRelativePath,
	bool looped,
	float startNorm,
	float endNorm)
{
	PluginMatch pm;
	pm.hostDescriptorName = QStringLiteral("audiofileprocessor");
	pm.controlElementName = QStringLiteral("audiofileprocessor");
	pm.format = PluginFormat::Native;
	pm.params.insert(QStringLiteral("src"), localAssetReference(stagedSampleRelativePath));
	pm.params.insert(QStringLiteral("looped"), looped ? QStringLiteral("1") : QStringLiteral("0"));
	pm.params.insert(QStringLiteral("sframe"), formatFloat(std::clamp(startNorm, 0.0f, 0.999f)));
	pm.params.insert(QStringLiteral("eframe"), formatFloat(std::clamp(endNorm, 0.001f, 1.0f)));
	pm.params.insert(QStringLiteral("lframe"), formatFloat(std::clamp(startNorm, 0.0f, 0.999f)));
	pm.params.insert(QStringLiteral("amp"), QStringLiteral("100"));
	return pm;
}

NativeProjectBuilder::PluginMatch NativeProjectBuilder::makeFmSynthInstrument(const FmSynthSpec& spec)
{
	PluginMatch pm;
	pm.hostDescriptorName = QStringLiteral("opulenz");
	pm.controlElementName = QStringLiteral("opulenz");
	pm.format = PluginFormat::Native;
	pm.params.insert(QStringLiteral("op1_a"), QString::number(std::clamp(spec.op1Attack, 0, 15)));
	pm.params.insert(QStringLiteral("op1_d"), QString::number(std::clamp(spec.op1Decay, 0, 15)));
	pm.params.insert(QStringLiteral("op1_s"), QString::number(std::clamp(spec.op1Sustain, 0, 15)));
	pm.params.insert(QStringLiteral("op1_r"), QString::number(std::clamp(spec.op1Release, 0, 15)));
	pm.params.insert(QStringLiteral("op1_lvl"), QString::number(std::clamp(spec.op1Level, 0, 63)));
	pm.params.insert(QStringLiteral("op1_mul"), QString::number(std::clamp(spec.op1Multiplier, 0, 15)));
	pm.params.insert(QStringLiteral("op1_waveform"), QString::number(std::clamp(spec.op1Waveform, 0, 3)));
	pm.params.insert(QStringLiteral("feedback"), QString::number(std::clamp(spec.feedback, 0, 7)));
	pm.params.insert(QStringLiteral("op2_a"), QString::number(std::clamp(spec.op2Attack, 0, 15)));
	pm.params.insert(QStringLiteral("op2_d"), QString::number(std::clamp(spec.op2Decay, 0, 15)));
	pm.params.insert(QStringLiteral("op2_s"), QString::number(std::clamp(spec.op2Sustain, 0, 15)));
	pm.params.insert(QStringLiteral("op2_r"), QString::number(std::clamp(spec.op2Release, 0, 15)));
	pm.params.insert(QStringLiteral("op2_lvl"), QString::number(std::clamp(spec.op2Level, 0, 63)));
	pm.params.insert(QStringLiteral("op2_mul"), QString::number(std::clamp(spec.op2Multiplier, 0, 15)));
	pm.params.insert(QStringLiteral("op2_waveform"), QString::number(std::clamp(spec.op2Waveform, 0, 3)));
	pm.params.insert(QStringLiteral("fm"), spec.fmMode ? QStringLiteral("1") : QStringLiteral("0"));
	return pm;
}

NativeProjectBuilder::PluginMatch NativeProjectBuilder::makeAnalogSynthInstrument(const AnalogSynthSpec& spec)
{
	PluginMatch pm;
	pm.hostDescriptorName = QStringLiteral("tripleoscillator");
	pm.controlElementName = QStringLiteral("tripleoscillator");
	pm.format = PluginFormat::Native;
	pm.params.insert(QStringLiteral("wavetype0"), QString::number(std::clamp(spec.osc1Wave, 0, 7)));
	pm.params.insert(QStringLiteral("vol0"), formatFloat(std::clamp(spec.osc1Vol, 0.0f, 200.0f)));
	pm.params.insert(QStringLiteral("coarse0"), QString::number(std::clamp(spec.osc1Coarse, -24, 24)));
	pm.params.insert(QStringLiteral("wavetype1"), QString::number(std::clamp(spec.osc2Wave, 0, 7)));
	pm.params.insert(QStringLiteral("vol1"), formatFloat(std::clamp(spec.osc2Vol, 0.0f, 200.0f)));
	pm.params.insert(QStringLiteral("coarse1"), QString::number(std::clamp(spec.osc2Coarse, -24, 24)));
	pm.params.insert(QStringLiteral("finel1"), formatFloat(std::clamp(-spec.osc2DetuneCents, -100.0f, 100.0f)));
	pm.params.insert(QStringLiteral("finer1"), formatFloat(std::clamp(spec.osc2DetuneCents, -100.0f, 100.0f)));
	pm.params.insert(QStringLiteral("wavetype2"), QString::number(std::clamp(spec.osc3Wave, 0, 7)));
	pm.params.insert(QStringLiteral("vol2"), formatFloat(std::clamp(spec.osc3Vol, 0.0f, 200.0f)));
	pm.params.insert(QStringLiteral("coarse2"), QString::number(std::clamp(spec.osc3Coarse, -24, 24)));
	return pm;
}

QByteArray NativeProjectBuilder::buildXml(QString* errorOut) const
{
	Q_UNUSED(errorOut);

	DataFile dataFile(DataFile::Type::SongProject);

	QDomElement& head = dataFile.head();
	head.setAttribute(QStringLiteral("bpm"), formatFloat(m_tempo));
	head.setAttribute(QStringLiteral("timesig_numerator"), QString::number(m_timeSigNum));
	head.setAttribute(QStringLiteral("timesig_denominator"), QString::number(m_timeSigDen));
	head.setAttribute(QStringLiteral("mastervol"), formatFloat(m_masterVolume));
	head.setAttribute(QStringLiteral("masterpitch"), QStringLiteral("0"));

	QDomElement& songEl = dataFile.content();

	QDomElement trackContainerEl = dataFile.createElement(QStringLiteral("trackcontainer"));
	trackContainerEl.setAttribute(QStringLiteral("type"), QStringLiteral("song"));
	trackContainerEl.setAttribute(QStringLiteral("visible"), QStringLiteral("1"));
	trackContainerEl.setAttribute(QStringLiteral("x"), QStringLiteral("0"));
	trackContainerEl.setAttribute(QStringLiteral("y"), QStringLiteral("0"));
	trackContainerEl.setAttribute(QStringLiteral("width"), QStringLiteral("600"));
	trackContainerEl.setAttribute(QStringLiteral("height"), QStringLiteral("300"));
	trackContainerEl.setAttribute(QStringLiteral("maximized"), QStringLiteral("0"));
	trackContainerEl.setAttribute(QStringLiteral("minimized"), QStringLiteral("0"));

	if (!m_groups.empty())
	{
		QDomElement groupsEl = dataFile.createElement(QStringLiteral("groups"));
		// Do NOT mark with metadata="1": DataFile::cleanMetaNodes() strips it.
		for (const GroupEntry& group : m_groups)
		{
			QDomElement groupEl = dataFile.createElement(QStringLiteral("group"));
			groupEl.setAttribute(QStringLiteral("id"), group.id);
			groupEl.setAttribute(QStringLiteral("name"), group.name);
			if (!group.parentGroupId.isEmpty())
			{
				groupEl.setAttribute(QStringLiteral("parent"), group.parentGroupId);
			}
			groupEl.setAttribute(QStringLiteral("collapsed"), group.collapsed ? QStringLiteral("1") : QStringLiteral("0"));
			if (isValidHexColor(group.colorHex))
			{
				groupEl.setAttribute(QStringLiteral("color"), group.colorHex);
			}
			groupsEl.appendChild(groupEl);
		}
		trackContainerEl.appendChild(groupsEl);
	}

	for (const TrackRecord& rec : m_trackOrder)
	{
		if (rec.kind == TrackKind::Midi)
		{
			const MidiTrackSpec& spec = m_midiTracks[static_cast<std::size_t>(rec.index)];
			QDomElement trackEl = dataFile.createElement(QStringLiteral("track"));
			trackEl.setAttribute(QStringLiteral("type"), QStringLiteral("0")); // InstrumentTrack
			trackEl.setAttribute(QStringLiteral("name"), spec.name);
			trackEl.setAttribute(QStringLiteral("muted"), spec.muted ? QStringLiteral("1") : QStringLiteral("0"));
			trackEl.setAttribute(QStringLiteral("solo"), spec.soloed ? QStringLiteral("1") : QStringLiteral("0"));
			trackEl.setAttribute(QStringLiteral("mutedBeforeSolo"), QStringLiteral("0"));
			trackEl.setAttribute(QStringLiteral("trackheight"), QStringLiteral("32"));
			if (isValidHexColor(spec.colorHex))
			{
				trackEl.setAttribute(QStringLiteral("color"), spec.colorHex);
			}
			if (!spec.groupId.isEmpty())
			{
				trackEl.setAttribute(QStringLiteral("groupId"), spec.groupId);
			}

			QDomElement itEl = dataFile.createElement(QStringLiteral("instrumenttrack"));
			itEl.setAttribute(QStringLiteral("vol"), formatFloat(std::clamp(spec.volume, 0.0f, 200.0f)));
			itEl.setAttribute(QStringLiteral("pan"), formatFloat(std::clamp(spec.pan, -100.0f, 100.0f)));
			itEl.setAttribute(QStringLiteral("mixch"), QString::number(std::max(0, spec.mixerChannel)));
			itEl.setAttribute(QStringLiteral("pitch"), QStringLiteral("0"));
			itEl.setAttribute(QStringLiteral("pitchrange"), QStringLiteral("1"));
			itEl.setAttribute(QStringLiteral("basenote"), QStringLiteral("57"));
			itEl.setAttribute(QStringLiteral("firstkey"), QStringLiteral("0"));
			itEl.setAttribute(QStringLiteral("lastkey"), QStringLiteral("127"));
			itEl.setAttribute(QStringLiteral("usemasterpitch"), QStringLiteral("1"));

			QDomElement instEl = dataFile.createElement(QStringLiteral("instrument"));
			const QString instName = (spec.instrument.has_value() && !spec.instrument->hostDescriptorName.isEmpty())
				? spec.instrument->hostDescriptorName
				: QStringLiteral("tripleoscillator");
			instEl.setAttribute(QStringLiteral("name"), instName);

			if (spec.instrument.has_value() && !spec.instrument->hostDescriptorName.isEmpty())
			{
				if (!spec.instrument->keyAttributes.isEmpty() || !spec.instrument->pluginKeyId.isEmpty())
				{
					QDomElement keyEl = dataFile.createElement(QStringLiteral("key"));
					if (!spec.instrument->keyAttributes.isEmpty())
					{
						for (auto it = spec.instrument->keyAttributes.constBegin();
							it != spec.instrument->keyAttributes.constEnd(); ++it)
						{
							QDomElement attrEl = dataFile.createElement(QStringLiteral("attribute"));
							attrEl.setAttribute(QStringLiteral("name"), it.key());
							attrEl.setAttribute(QStringLiteral("value"), it.value());
							keyEl.appendChild(attrEl);
						}
					}
					else
					{
						QDomElement attrEl = dataFile.createElement(QStringLiteral("attribute"));
						attrEl.setAttribute(QStringLiteral("name"), QStringLiteral("id"));
						attrEl.setAttribute(QStringLiteral("value"), spec.instrument->pluginKeyId);
						keyEl.appendChild(attrEl);
					}
					instEl.appendChild(keyEl);
				}

				if (!spec.instrument->params.isEmpty())
				{
					const QString controlTag = spec.instrument->controlElementName.isEmpty()
						? instName
						: spec.instrument->controlElementName;
					QDomElement pluginDataEl = dataFile.createElement(controlTag);
					for (auto it = spec.instrument->params.constBegin(); it != spec.instrument->params.constEnd(); ++it)
					{
						pluginDataEl.setAttribute(it.key(), it.value());
					}
					instEl.appendChild(pluginDataEl);
				}
			}
			else
			{
				QDomElement oscEl = dataFile.createElement(QStringLiteral("tripleoscillator"));
				instEl.appendChild(oscEl);
			}
			itEl.appendChild(instEl);
			appendFxChain(dataFile, itEl, spec.effects);
			trackEl.appendChild(itEl);

			for (const MidiClipSpec& clip : spec.clips)
			{
				QDomElement clipEl = dataFile.createElement(QStringLiteral("midiclip"));
				clipEl.setAttribute(QStringLiteral("type"), QStringLiteral("1"));
				clipEl.setAttribute(QStringLiteral("name"), clip.name);
				clipEl.setAttribute(QStringLiteral("pos"), QString::number(std::max(0, clip.posTicks)));
				clipEl.setAttribute(QStringLiteral("len"), QString::number(std::max(1, clip.lenTicks)));
				clipEl.setAttribute(QStringLiteral("off"), QString::number(std::max(0, clip.offTicks)));
				clipEl.setAttribute(QStringLiteral("steps"), QStringLiteral("16"));
				clipEl.setAttribute(QStringLiteral("muted"), clip.muted ? QStringLiteral("1") : QStringLiteral("0"));
				clipEl.setAttribute(QStringLiteral("autoresize"), QStringLiteral("0"));
				if (isValidHexColor(clip.colorHex))
				{
					clipEl.setAttribute(QStringLiteral("color"), clip.colorHex);
				}

				for (const MidiNoteSpec& note : clip.notes)
				{
					QDomElement noteEl = dataFile.createElement(QStringLiteral("note"));
					noteEl.setAttribute(QStringLiteral("pos"), QString::number(std::max(0, note.posTicks)));
					noteEl.setAttribute(QStringLiteral("len"), QString::number(std::max(1, note.lenTicks)));
					noteEl.setAttribute(QStringLiteral("key"), QString::number(std::clamp(note.key, 0, 127)));
					noteEl.setAttribute(QStringLiteral("vol"), QString::number(std::clamp(note.volume, 0, 200)));
					noteEl.setAttribute(QStringLiteral("pan"), QString::number(std::clamp(note.panning, -100, 100)));
					noteEl.setAttribute(QStringLiteral("type"), QString::number(note.type));
					clipEl.appendChild(noteEl);
				}

				trackEl.appendChild(clipEl);
			}

			trackContainerEl.appendChild(trackEl);
		}
		else if (rec.kind == TrackKind::Audio)
		{
			const AudioTrackSpec& spec = m_audioTracks[static_cast<std::size_t>(rec.index)];
			QDomElement trackEl = dataFile.createElement(QStringLiteral("track"));
			trackEl.setAttribute(QStringLiteral("type"), QStringLiteral("2")); // SampleTrack
			trackEl.setAttribute(QStringLiteral("name"), spec.name);
			trackEl.setAttribute(QStringLiteral("muted"), spec.muted ? QStringLiteral("1") : QStringLiteral("0"));
			trackEl.setAttribute(QStringLiteral("solo"), spec.soloed ? QStringLiteral("1") : QStringLiteral("0"));
			trackEl.setAttribute(QStringLiteral("mutedBeforeSolo"), QStringLiteral("0"));
			trackEl.setAttribute(QStringLiteral("trackheight"), QStringLiteral("32"));
			if (isValidHexColor(spec.colorHex))
			{
				trackEl.setAttribute(QStringLiteral("color"), spec.colorHex);
			}
			if (!spec.groupId.isEmpty())
			{
				trackEl.setAttribute(QStringLiteral("groupId"), spec.groupId);
			}

			QDomElement stEl = dataFile.createElement(QStringLiteral("sampletrack"));
			stEl.setAttribute(QStringLiteral("vol"), formatFloat(std::clamp(spec.volume, 0.0f, 200.0f)));
			stEl.setAttribute(QStringLiteral("pan"), formatFloat(std::clamp(spec.pan, -100.0f, 100.0f)));
			stEl.setAttribute(QStringLiteral("mixch"), QString::number(std::max(0, spec.mixerChannel)));
			appendFxChain(dataFile, stEl, spec.effects);
			trackEl.appendChild(stEl);

			for (const SampleClipSpec& clip : spec.clips)
			{
				QDomElement clipEl = dataFile.createElement(QStringLiteral("sampleclip"));
				clipEl.setAttribute(QStringLiteral("pos"), QString::number(std::max(0, clip.posTicks)));
				clipEl.setAttribute(QStringLiteral("len"), QString::number(std::max(1, clip.lenTicks)));
				clipEl.setAttribute(QStringLiteral("off"), QString::number(std::max(0, clip.offTicks)));
				clipEl.setAttribute(QStringLiteral("muted"), clip.muted ? QStringLiteral("1") : QStringLiteral("0"));
				clipEl.setAttribute(QStringLiteral("autoresize"), QStringLiteral("0"));
				clipEl.setAttribute(QStringLiteral("src"), localAssetReference(clip.srcRelativePath));
				clipEl.setAttribute(QStringLiteral("sample_rate"), QString::number(std::max(8000, clip.sampleRate)));
				clipEl.setAttribute(QStringLiteral("channels"), QString::number(std::max(1, clip.channels)));
				if (isValidHexColor(clip.colorHex))
				{
					clipEl.setAttribute(QStringLiteral("color"), clip.colorHex);
				}
				trackEl.appendChild(clipEl);
			}

			trackContainerEl.appendChild(trackEl);
		}
		else if (rec.kind == TrackKind::Automation)
		{
			const AutomationTrackSpec& spec = m_automationTracks[static_cast<std::size_t>(rec.index)];
			QDomElement trackEl = dataFile.createElement(QStringLiteral("track"));
			trackEl.setAttribute(QStringLiteral("type"), QStringLiteral("5")); // AutomationTrack
			trackEl.setAttribute(QStringLiteral("name"), spec.name);
			trackEl.setAttribute(QStringLiteral("muted"), QStringLiteral("0"));
			trackEl.setAttribute(QStringLiteral("solo"), QStringLiteral("0"));
			trackEl.setAttribute(QStringLiteral("mutedBeforeSolo"), QStringLiteral("0"));
			trackEl.setAttribute(QStringLiteral("trackheight"), QStringLiteral("32"));
			if (isValidHexColor(spec.colorHex))
			{
				trackEl.setAttribute(QStringLiteral("color"), spec.colorHex);
			}
			if (!spec.groupId.isEmpty())
			{
				trackEl.setAttribute(QStringLiteral("groupId"), spec.groupId);
			}

			QDomElement atEl = dataFile.createElement(QStringLiteral("automationtrack"));
			trackEl.appendChild(atEl);

			for (const AutomationClipSpec& clip : spec.clips)
			{
				QDomElement clipEl = dataFile.createElement(QStringLiteral("automationclip"));
				clipEl.setAttribute(QStringLiteral("pos"), QString::number(std::max(0, clip.posTicks)));
				clipEl.setAttribute(QStringLiteral("len"), QString::number(std::max(1, clip.lenTicks)));
				clipEl.setAttribute(QStringLiteral("off"), QStringLiteral("0"));
				clipEl.setAttribute(QStringLiteral("name"), clip.name);
				clipEl.setAttribute(QStringLiteral("prog"), QStringLiteral("1")); // Linear
				clipEl.setAttribute(QStringLiteral("tens"), QStringLiteral("1"));
				clipEl.setAttribute(QStringLiteral("mute"), clip.muted ? QStringLiteral("1") : QStringLiteral("0"));
				clipEl.setAttribute(QStringLiteral("autoresize"), QStringLiteral("0"));
				if (isValidHexColor(clip.colorHex))
				{
					clipEl.setAttribute(QStringLiteral("color"), clip.colorHex);
				}

				for (const AutomationNodeSpec& node : clip.nodes)
				{
					QDomElement timeEl = dataFile.createElement(QStringLiteral("time"));
					timeEl.setAttribute(QStringLiteral("pos"), QString::number(std::max(0, node.posTicks)));
					timeEl.setAttribute(QStringLiteral("value"), formatFloat(node.value));
					timeEl.setAttribute(QStringLiteral("outValue"), formatFloat(node.value));
					clipEl.appendChild(timeEl);
				}

				trackEl.appendChild(clipEl);
			}

			trackContainerEl.appendChild(trackEl);
		}
	}

	songEl.appendChild(trackContainerEl);

	// Mixer section (always ensure Master channel 0 exists).
	QMap<int, MixerChannelEntry> channels = m_mixerChannels;
	if (!channels.contains(0))
	{
		MixerChannelEntry master;
		master.num = 0;
		master.name = QStringLiteral("Master");
		master.volume = 1.0f;
		channels.insert(0, master);
	}

	QDomElement mixerEl = dataFile.createElement(QStringLiteral("mixer"));
	mixerEl.setAttribute(QStringLiteral("visible"), QStringLiteral("1"));
	mixerEl.setAttribute(QStringLiteral("x"), QStringLiteral("0"));
	mixerEl.setAttribute(QStringLiteral("y"), QStringLiteral("0"));
	mixerEl.setAttribute(QStringLiteral("width"), QStringLiteral("500"));
	mixerEl.setAttribute(QStringLiteral("height"), QStringLiteral("300"));

	for (auto it = channels.constBegin(); it != channels.constEnd(); ++it)
	{
		const MixerChannelEntry& ch = it.value();
		QDomElement chEl = dataFile.createElement(QStringLiteral("mixerchannel"));
		chEl.setAttribute(QStringLiteral("num"), QString::number(ch.num));
		chEl.setAttribute(QStringLiteral("name"), ch.name);
		chEl.setAttribute(QStringLiteral("volume"), formatFloat(ch.volume));
		chEl.setAttribute(QStringLiteral("muted"), ch.muted ? QStringLiteral("1") : QStringLiteral("0"));
		chEl.setAttribute(QStringLiteral("soloed"), ch.soloed ? QStringLiteral("1") : QStringLiteral("0"));
		if (isValidHexColor(ch.colorHex))
		{
			chEl.setAttribute(QStringLiteral("color"), ch.colorHex);
		}
		appendFxChain(dataFile, chEl, ch.effects);
		for (const SendEntry& send : ch.sends)
		{
			QDomElement sendEl = dataFile.createElement(QStringLiteral("send"));
			sendEl.setAttribute(QStringLiteral("channel"), QString::number(send.toChannel));
			sendEl.setAttribute(QStringLiteral("amount"), formatFloat(send.amount));
			chEl.appendChild(sendEl);
		}
		mixerEl.appendChild(chEl);
	}
	songEl.appendChild(mixerEl);

	if (!m_projectNotes.isEmpty())
	{
		QDomElement notesEl = dataFile.createElement(QStringLiteral("projectnotes"));
		notesEl.setAttribute(QStringLiteral("visible"), QStringLiteral("0"));
		notesEl.appendChild(dataFile.createCDATASection(m_projectNotes));
		songEl.appendChild(notesEl);
	}

	QByteArray xmlBytes;
	QTextStream stream(&xmlBytes, QIODevice::WriteOnly);
	dataFile.write(stream);
	stream.flush();
	return xmlBytes;
}

} // namespace mxm
