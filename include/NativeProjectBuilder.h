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
		QString controlElementName;
		PluginFormat format = PluginFormat::Native;
		QMap<QString, QString> params;
		QMap<QString, QString> keyAttributes; // Optional custom <key><attribute name="..." value="..."/></key>
		QMap<int, float> ladspaPortValues;    // Optional LADSPA port<proc><id> values for "ladspacontrols"
		bool ladspaStereoLinked = true;
		int ladspaProcessorCount = 1;
	};

	struct LadspaPluginInfo
	{
		QString extensionlessFile;
		QString pluginLabel;
		int inputChannels = 0;
		int outputChannels = 0;
	};

	struct PhaserSpec
	{
		float centerFreqHz = 1000.0f;
		float modDepthNorm = 0.0f; // [0..1]
		float modRateHz = 0.5f;
		float feedback = 0.0f;
		int stages = 4;
		float stereoPhaseDeg = 180.0f;
		float wetMix = 0.5f;
		bool enabled = true;
		bool allowLadspa = true;
	};

	struct StereoDelaySpec
	{
		float delayMsL = 250.0f;
		float delayMsR = 250.0f;
		float feedbackL = 0.35f; // [0..1]
		float feedbackR = 0.35f; // [0..1]
		bool crossFeedback = false;
		float wetMix = 0.35f; // [0..1]
		bool enabled = true;
		bool allowLadspa = true;
	};

	struct EqBandSpec
	{
		enum class Type
		{
			HighPass = 0,
			LowShelf,
			Peak,
			HighShelf,
			LowPass
		};

		Type type = Type::Peak;
		float freqHz = 1000.0f;
		float gainDb = 0.0f;
		float q = 0.707f;
		int slopeDbPerOct = 12; // 12, 24, or 48 for HighPass / LowPass
		bool enabled = true;
	};

	struct MultibandCompressorSpec
	{
		float depth = 1.0f;
		float time = 1.0f;
		float inVol = 0.0f;
		float outVol = 0.0f;
		float split1 = 2500.0f; // High/Mid split Hz
		float split2 = 120.0f;  // Mid/Low split Hz
		bool split1Enabled = true;
		bool split2Enabled = true;
		bool band1Enabled = true; // High
		bool band2Enabled = true; // Mid
		bool band3Enabled = true; // Low
		float inHigh = 0.0f;
		float inMid = 0.0f;
		float inLow = 0.0f;
		float outHigh = 0.0f;
		float outMid = 0.0f;
		float outLow = 0.0f;
		float aThreshH = -20.0f;
		float aThreshM = -20.0f;
		float aThreshL = -20.0f;
		float aRatioH = 1.0f;
		float aRatioM = 1.0f;
		float aRatioL = 1.0f;
		float bThreshH = -60.0f;
		float bThreshM = -60.0f;
		float bThreshL = -60.0f;
		float bRatioH = 1.0f;
		float bRatioM = 1.0f;
		float bRatioL = 1.0f;
		float atkH = 5.0f;
		float atkM = 10.0f;
		float atkL = 50.0f;
		float relH = 100.0f;
		float relM = 200.0f;
		float relL = 300.0f;
		float knee = 6.0f;
		float mix = 1.0f;
		bool enabled = true;
	};

	struct FmSynthSpec
	{
		int op1Attack = 14;
		int op1Decay = 14;
		int op1Sustain = 3;
		int op1Release = 10;
		int op1Level = 62;
		int op1Multiplier = 1;
		int op1Waveform = 0;
		int feedback = 0;

		int op2Attack = 1;
		int op2Decay = 3;
		int op2Sustain = 14;
		int op2Release = 12;
		int op2Level = 63;
		int op2Multiplier = 1;
		int op2Waveform = 0;
		bool fmMode = true;
	};

	struct AnalogSynthSpec
	{
		int osc1Wave = 2; // Saw
		float osc1Vol = 100.0f;
		int osc1Coarse = 0;
		int osc2Wave = 2; // Saw
		float osc2Vol = 50.0f;
		int osc2Coarse = 0;
		float osc2DetuneCents = 0.0f;
		int osc3Wave = 0; // Sine
		float osc3Vol = 0.0f;
		int osc3Coarse = -12;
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

	// ------------------------------------------------------------------
	// Reusable, DAW-agnostic native MXM device factory helpers
	// ------------------------------------------------------------------

	//! Queries Engine::getLADSPAManager() by stable plugin label (never hardcoding
	//! platform shared-library extensions). Returns std::nullopt if unavailable.
	static std::optional<LadspaPluginInfo> findLadspaPluginByLabel(const QString& pluginLabel);

	//! Emits a LadspaEffect spec using extension-free library name, stable label,
	//! and LadspaControls XML (<ladspacontrols><port<proc><id> data="..."/></ladspacontrols>).
	static EffectSpec makeLadspaEffect(
		const QString& extensionlessFile,
		const QString& pluginLabel,
		const QMap<int, float>& portValues,
		bool stereoLinked = true,
		int processorCount = 1,
		float wet = 1.0f,
		bool enabled = true);

	//! Prefers bundled stereo LADSPA Calf Phaser ("Phaser" in "veal") when available;
	//! falls back to native MXM Flanger if unavailable or allowLadspa is false.
	static EffectSpec makePhaserEffect(
		const PhaserSpec& spec,
		bool* usedLadspaOut = nullptr);

	//! Prefers bundled stereo LADSPA TAP Stereo Echo ("tap_stereo_echo" in "tap_echo")
	//! when available; falls back to native MXM Delay if unavailable or allowLadspa is false.
	static EffectSpec makeStereoDelayEffect(
		const StereoDelaySpec& spec,
		bool* usedLadspaOut = nullptr);

	static EffectSpec makeReverbEffect(
		float decaySeconds,
		float wetMix,
		float lowpassHz,
		float outputGainDb = 0.0f,
		bool enabled = true);

	static EffectSpec makeCompressorEffect(
		float thresholdDb,
		float ratio,
		float attackMs,
		float releaseMs,
		float kneeDb = 6.0f,
		float makeupGainDb = 0.0f,
		float wetMix = 1.0f,
		bool enabled = true,
		bool limiterMode = false,
		bool autoMakeup = false,
		float autoRelease = 0.0f,
		int peakMode = 0,
		float lookaheadMs = 0.0f);

	static EffectSpec makeEqEffect(
		float outputGainDb,
		const QVector<EqBandSpec>& bands,
		bool enabled = true);

	static EffectSpec makeDelayEffect(
		float delaySeconds,
		float feedback,
		float wetMix,
		float outGainDb = 0.0f,
		bool enabled = true);

	static EffectSpec makeDualFilterEffect(
		float cutoffHz,
		float resonance,
		int filterType,
		float wetMix = 1.0f,
		bool enabled = true);

	static EffectSpec makeFlangerEffect(
		float delayMs,
		float lfoFreqHz,
		float lfoAmountSeconds,
		float feedback,
		float wetMix = 1.0f,
		bool enabled = true);

	static EffectSpec makeBitcrushEffect(
		float bitDepth,
		float sampleRateHz,
		float outGainDb = 0.0f,
		float wetMix = 1.0f,
		bool enabled = true);

	static EffectSpec makeDistortionEffect(
		float driveDb,
		float outGainDb = 0.0f,
		float wetMix = 1.0f,
		bool enabled = true,
		int distType = 1);

	static EffectSpec makeAmplifierEffect(
		float gainDb,
		float panNormalized = 0.0f,
		bool enabled = true);

	static EffectSpec makeStereoEnhancerEffect(
		float widthNormalized,
		bool enabled = true);

	static EffectSpec makeFrequencyShifterEffect(
		float shiftHz,
		float wetMix = 1.0f,
		bool enabled = true);

	static EffectSpec makeMultibandCompressorEffect(const MultibandCompressorSpec& spec);

	static PluginMatch makeSampleInstrument(
		const QString& stagedSampleRelativePath,
		bool looped = false,
		float startNorm = 0.0f,
		float endNorm = 1.0f);

	static PluginMatch makeFmSynthInstrument(const FmSynthSpec& spec);
	static PluginMatch makeFmSynthInstrument() { return makeFmSynthInstrument(FmSynthSpec{}); }

	static PluginMatch makeAnalogSynthInstrument(const AnalogSynthSpec& spec);
	static PluginMatch makeAnalogSynthInstrument() { return makeAnalogSynthInstrument(AnalogSynthSpec{}); }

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
