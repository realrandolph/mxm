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

#include <QDomDocument>
#include <QDomElement>
#include <QIODevice>
#include <QTextStream>

#include "DataFile.h"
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
		if (!eff.plugin.pluginKeyId.isEmpty())
		{
			QDomElement attrEl = doc.createElement(QStringLiteral("attribute"));
			attrEl.setAttribute(QStringLiteral("name"), QStringLiteral("id"));
			attrEl.setAttribute(QStringLiteral("value"), eff.plugin.pluginKeyId);
			keyEl.appendChild(attrEl);
		}
		effEl.appendChild(keyEl);

		if (!eff.plugin.params.isEmpty())
		{
			QDomElement controlsEl = doc.createElement(QStringLiteral("controls"));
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

QString NativeProjectBuilder::addTrackFolder(
	const QString& name,
	const QString& colorHex,
	const QString& parentFolderId,
	bool collapsed)
{
	const QString folderId = QStringLiteral("folder-%1").arg(m_folders.size() + 1);
	FolderEntry entry;
	entry.id = folderId;
	entry.name = name.trimmed().isEmpty() ? QStringLiteral("Group") : name.trimmed();
	entry.colorHex = isValidHexColor(colorHex) ? colorHex : QString();
	entry.parentFolderId = parentFolderId;
	entry.collapsed = collapsed;
	m_folders.push_back(std::move(entry));
	return folderId;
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

	if (!m_folders.empty())
	{
		QDomElement foldersEl = dataFile.createElement(QStringLiteral("folders"));
		foldersEl.setAttribute(QStringLiteral("metadata"), QStringLiteral("1"));
		for (const FolderEntry& folder : m_folders)
		{
			QDomElement folderEl = dataFile.createElement(QStringLiteral("folder"));
			folderEl.setAttribute(QStringLiteral("id"), folder.id);
			folderEl.setAttribute(QStringLiteral("name"), folder.name);
			if (!folder.parentFolderId.isEmpty())
			{
				folderEl.setAttribute(QStringLiteral("parent"), folder.parentFolderId);
			}
			folderEl.setAttribute(QStringLiteral("collapsed"), folder.collapsed ? QStringLiteral("1") : QStringLiteral("0"));
			if (isValidHexColor(folder.colorHex))
			{
				folderEl.setAttribute(QStringLiteral("color"), folder.colorHex);
			}
			foldersEl.appendChild(folderEl);
		}
		trackContainerEl.appendChild(foldersEl);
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
			if (!spec.folderId.isEmpty())
			{
				trackEl.setAttribute(QStringLiteral("folderId"), spec.folderId);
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
				QDomElement keyEl = dataFile.createElement(QStringLiteral("key"));
				if (!spec.instrument->pluginKeyId.isEmpty())
				{
					QDomElement attrEl = dataFile.createElement(QStringLiteral("attribute"));
					attrEl.setAttribute(QStringLiteral("name"), QStringLiteral("id"));
					attrEl.setAttribute(QStringLiteral("value"), spec.instrument->pluginKeyId);
					keyEl.appendChild(attrEl);
				}
				instEl.appendChild(keyEl);

				if (!spec.instrument->params.isEmpty())
				{
					QDomElement pluginDataEl = dataFile.createElement(instName);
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
			if (!spec.folderId.isEmpty())
			{
				trackEl.setAttribute(QStringLiteral("folderId"), spec.folderId);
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
				clipEl.setAttribute(QStringLiteral("src"), clip.srcRelativePath);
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
			if (!spec.folderId.isEmpty())
			{
				trackEl.setAttribute(QStringLiteral("folderId"), spec.folderId);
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
