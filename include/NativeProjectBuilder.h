/*
 * NativeProjectBuilder.h - shared builder emitting current-format MXM DataFile XML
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

#ifndef MXM_NATIVE_PROJECT_BUILDER_H
#define MXM_NATIVE_PROJECT_BUILDER_H

#include <optional>
#include <vector>

#include <QByteArray>
#include <QMap>
#include <QString>
#include <QVector>

#include "Plugin.h"
#include "PluginCatalog.h"
#include "WorkstationPaths.h"
#include "mxm_export.h"

namespace mxm
{

//! Directly builds valid current-format MXM DataFile XML for project import
//! adapters. There is no universal intermediate format or second persistence
//! schema — every adapter maps its source semantics directly into MXM's native
//! XML contract.
class MXM_EXPORT NativeProjectBuilder
{
public:
	struct PluginMatch
	{
		QString hostDescriptorName;
		QString pluginKeyId;
		PluginFormat format = PluginFormat::Native;
		QMap<QString, QString> params;
	};

	struct EffectSpec
	{
		PluginMatch plugin;
		bool enabled = true;
		float wet = 1.0f;
	};

	struct MidiNoteSpec
	{
		int posTicks = 0;
		int lenTicks = 48;
		int key = 60;
		int volume = 100;
		int panning = 0;
		int type = 0; // Regular note
	};

	struct MidiClipSpec
	{
		QString name;
		int posTicks = 0;
		int lenTicks = 192;
		int offTicks = 0;
		bool muted = false;
		QString colorHex;
		QVector<MidiNoteSpec> notes;
	};

	struct MidiTrackSpec
	{
		QString name;
		QString colorHex;
		float volume = 100.0f;
		float pan = 0.0f;
		bool muted = false;
		bool soloed = false;
		int mixerChannel = 0;
		QString folderId;
		std::optional<PluginMatch> instrument;
		QVector<EffectSpec> effects;
		QVector<MidiClipSpec> clips;
	};

	struct SampleClipSpec
	{
		QString name;
		int posTicks = 0;
		int lenTicks = 192;
		int offTicks = 0;
		bool muted = false;
		QString colorHex;
		QString srcRelativePath;
		int sampleRate = 44100;
		int channels = 2;
		float gain = 1.0f;
	};

	struct AudioTrackSpec
	{
		QString name;
		QString colorHex;
		float volume = 100.0f;
		float pan = 0.0f;
		bool muted = false;
		bool soloed = false;
		int mixerChannel = 0;
		QString folderId;
		QVector<EffectSpec> effects;
		QVector<SampleClipSpec> clips;
	};

	struct AutomationNodeSpec
	{
		int posTicks = 0;
		float value = 0.0f;
	};

	struct AutomationClipSpec
	{
		QString name;
		int posTicks = 0;
		int lenTicks = 192;
		bool muted = false;
		QString colorHex;
		QVector<AutomationNodeSpec> nodes;
	};

	struct AutomationTrackSpec
	{
		QString name;
		QString colorHex;
		QString folderId;
		QVector<AutomationClipSpec> clips;
	};

	NativeProjectBuilder() = default;

	void setTempo(double bpm);
	void setTimeSignature(int numerator, int denominator);
	void setMasterVolume(float volumePercent);
	void setProjectNotes(const QString& notesHtmlOrText);

	//! Adds an organizational track folder (strictly independent of mixer buses).
	//! Returns the generated stable folder ID.
	QString addTrackFolder(
		const QString& name,
		const QString& colorHex = {},
		const QString& parentFolderId = {},
		bool collapsed = false);

	//! Adds or updates a mixer channel (0 = Master).
	void addMixerChannel(
		int channelNum,
		const QString& name,
		float linearVolume = 1.0f,
		bool muted = false,
		bool soloed = false,
		const QString& colorHex = {});

	//! Adds an audio send from @p fromChannel to @p toChannel.
	void addMixerSend(int fromChannel, int toChannel, float amount);

	//! Appends an insert effect to a mixer channel's FX chain.
	void addMixerEffect(
		int channelNum,
		const PluginMatch& effectPlugin,
		bool enabled = true,
		float wet = 1.0f);

	void addMidiTrack(const MidiTrackSpec& spec);
	void addAudioTrack(const AudioTrackSpec& spec);
	void addAutomationTrack(const AutomationTrackSpec& spec);

	//! Queries PluginCatalog without loading or executing any plugin binaries.
	static std::optional<PluginCatalogEntry> matchInstalledPlugin(
		const QString& pluginName,
		const QString& nativeUid,
		std::optional<PluginFormat> preferredFormat,
		Plugin::Type pluginType);

	//! Serializes the assembled project to UTF-8 MXM DataFile XML.
	QByteArray buildXml(QString* errorOut = nullptr) const;

private:
	struct FolderEntry
	{
		QString id;
		QString name;
		QString colorHex;
		QString parentFolderId;
		bool collapsed = false;
	};

	struct SendEntry
	{
		int toChannel = 0;
		float amount = 0.0f;
	};

	struct MixerChannelEntry
	{
		int num = 0;
		QString name;
		float volume = 1.0f;
		bool muted = false;
		bool soloed = false;
		QString colorHex;
		QVector<SendEntry> sends;
		QVector<EffectSpec> effects;
	};

	enum class TrackKind { Midi, Audio, Automation };

	struct TrackRecord
	{
		TrackKind kind = TrackKind::Midi;
		int index = 0;
	};

	MixerChannelEntry& ensureMixerChannel(int num);

	double m_tempo = 120.0;
	int m_timeSigNum = 4;
	int m_timeSigDen = 4;
	float m_masterVolume = 100.0f;
	QString m_projectNotes;

	std::vector<FolderEntry> m_folders;
	QMap<int, MixerChannelEntry> m_mixerChannels;
	std::vector<MidiTrackSpec> m_midiTracks;
	std::vector<AudioTrackSpec> m_audioTracks;
	std::vector<AutomationTrackSpec> m_automationTracks;
	std::vector<TrackRecord> m_trackOrder;
};

} // namespace mxm

#endif // MXM_NATIVE_PROJECT_BUILDER_H
