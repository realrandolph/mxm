/*
 * MxmBridge.h - format-neutral plugin bridge interface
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

#ifndef MXM_BRIDGE_H
#define MXM_BRIDGE_H

#include <QByteArray>
#include <QSize>
#include <QString>
#include <QStringList>

#include <algorithm>
#include <cstddef>
#include <functional>
#include <vector>

#include "AudioChannelLayout.h"

namespace mxm
{

/**
	Format-neutral plugin bridge.

	The MXM plugin bridge is the small translation boundary between MXM's own
	plugin environment and a modern plugin format. A format adapter (e.g. the
	VST3 adapter) implements `bridge::IPlugin` and translates its native model
	into the subset of concepts every modern plugin host has to move around:
	audio buses and their channels, note/events, parameters, state,
	transport/process information, GUI lifetime and capabilities.

	Nothing in this header refers to a concrete plugin format, so future
	adapters (CLAP, ...) reuse the exact same bridge and the LMMS-side mapping
	in MxmPluginBridge.
*/
namespace bridge
{

//! Maximum note events delivered by the bridge to a plugin in one block.
inline constexpr std::size_t MaxNoteEventsPerBlock = 1024;

//! Description of a single parameter.
struct ParameterInfo
{
	uint32_t id = 0;
	QString name;
	QString shortName;
	QString unit;
	float defaultNormalizedValue = 0.0f;
	int32_t stepCount = 0;   //!< 0 = continuous, 1 = toggle, >1 = discrete
	int32_t flags = 0;
	QString group; //!< Optional hierarchical group/module name (e.g. VST3 IUnitInfo, LV2 pg:group)

	static constexpr int32_t CanAutomate = 1 << 0;
	static constexpr int32_t IsReadOnly = 1 << 1;
	static constexpr int32_t IsList = 1 << 3;
	static constexpr int32_t IsHidden = 1 << 4;
	static constexpr int32_t IsProgramChange = 1 << 15;
	static constexpr int32_t IsBypass = 1 << 16;
};

//! A note/event to be delivered to the plugin.
struct NoteEvent
{
	enum class Type : uint8_t { NoteOn, NoteOff };

	Type type = Type::NoteOn;
	int32_t sampleOffset = 0;  //!< offset within the current processing block
	int16_t channel = 0;       //!< channel within the event bus
	int16_t pitch = 60;
	float velocity = 1.0f;     //!< normalized [0, 1]
	int32_t noteId = -1;
};

//! Direction of an audio bus.
enum class BusDirection : uint8_t { Input, Output };

//! Format-neutral identity of one audio bus reported by an adapter.
struct AudioBusInfo
{
	int32_t index = 0;
	QString name;
	int32_t channels = 0;
	bool isMain = false;
	QString id;                         //!< stable endpoint id within the instance
	AudioChannelLayout layout;          //!< empty layout = infer from channels
};

//! Groups a flat channel list (used by formats without native bus metadata such
//! as VST2 and LADSPA) into a mono/stereo main bus plus stereo/mono aux buses.
inline auto buildFlatAudioBuses(int channels, BusDirection direction,
	const QString& mainSuffix = QStringLiteral("main"),
	const QString& mainName = {}) -> std::vector<AudioBusInfo>
{
	std::vector<AudioBusInfo> buses;
	if (channels <= 0) { return buses; }

	const bool input = direction == BusDirection::Input;
	const QString prefix = input ? QStringLiteral("input") : QStringLiteral("output");
	const QString label = input ? QStringLiteral("Input") : QStringLiteral("Output");
	const auto makeLayout = [](int count)
	{
		return count == 1 ? AudioChannelLayout::mono() : AudioChannelLayout::stereo();
	};

	const int mainChannels = std::min(channels, 2);
	AudioBusInfo main;
	main.index = 0;
	main.id = prefix + QLatin1Char(':') + mainSuffix;
	main.name = mainName.isEmpty() ? QStringLiteral("Main %1").arg(label) : mainName;
	main.channels = mainChannels;
	main.isMain = true;
	main.layout = makeLayout(mainChannels);
	buses.push_back(main);

	int offset = mainChannels;
	int aux = 0;
	while (offset < channels)
	{
		const int auxChannels = std::min(channels - offset, 2);
		AudioBusInfo bus;
		bus.index = static_cast<int32_t>(buses.size());
		bus.id = prefix + QStringLiteral(":aux:") + QString::number(aux);
		bus.name = QStringLiteral("Aux %1 %2").arg(label).arg(++aux);
		bus.channels = auxChannels;
		bus.isMain = false;
		bus.layout = makeLayout(auxChannels);
		buses.push_back(bus);
		offset += auxChannels;
	}
	return buses;
}

//! Explains the bus grouping forced on flat-channel formats (e.g. VST2, LADSPA).
inline auto flatAudioBusLimitations(const QString& formatName,
	int inputChannels, int outputChannels) -> QStringList
{
	QStringList limitations;
	if (inputChannels > 2 || outputChannels > 2)
	{
		limitations << QStringLiteral(
			"%1 reports a flat audio channel list. Channels after the main "
			"stereo pair are exposed as stereo auxiliary buses.")
			.arg(formatName);
	}
	if (inputChannels % 2 != 0 && inputChannels > 1)
	{
		limitations << QStringLiteral("The last %1 input auxiliary bus is mono.")
			.arg(formatName);
	}
	if (outputChannels % 2 != 0 && outputChannels > 1)
	{
		limitations << QStringLiteral("The last %1 output auxiliary bus is mono.")
			.arg(formatName);
	}
	return limitations;
}

//! Transport/process information supplied with each processing call.
struct ProcessContext
{
	double sampleRate = 44100.0;
	int64_t projectTimeSamples = 0;    //!< always valid
	int64_t continousTimeSamples = 0;  //!< project time without loop (optional)
	double projectTimeMusic = 0.0;     //!< musical position in quarter notes
	double barPositionMusic = 0.0;     //!< last bar start position (quarter notes)
	double cycleStartMusic = 0.0;
	double cycleEndMusic = 0.0;
	double tempo = 120.0;
	int32_t timeSigNumerator = 4;
	int32_t timeSigDenominator = 4;
	bool playing = false;
	bool cycleActive = false;
	bool recording = false;
};

//! Host callbacks delivered to the LMMS side of the bridge (UI thread).
class IHost
{
public:
	virtual ~IHost() = default;

	//! Called when the plugin's own editor edits a parameter (UI thread).
	virtual void parameterEdited(uint32_t id, float valueNormalized) = 0;
	//! Called from the audio thread when the DSP outputs a parameter change.
	//! Must be lock-free and allocation-free; drained on the GUI thread.
	virtual void queueOutputParameterChange(uint32_t /*id*/, float /*valueNormalized*/) {}
	//! Called when the plugin requests a component restart.
	virtual void restartRequested(int32_t flags) = 0;
	//! Called when the plugin's reported processing latency changes.
	virtual void latencyChanged() {}
};

//! The format-neutral plugin interface, implemented by format adapters.
class IPlugin
{
public:
	virtual ~IPlugin() = default;

	virtual void setHost(IHost*) {}

	virtual bool isValid() const = 0;
	virtual QString name() const = 0;
	virtual QString vendor() const { return {}; }
	virtual QString version() const { return {}; }
	virtual QString subCategories() const { return {}; }
	virtual bool hasEditor() const { return false; }

	// --- lifecycle (UI thread) ---
	//! Setup processing for the given sample rate and block size and activate.
	virtual bool initialize(double sampleRate, int32_t blockSize) = 0;
	//! Suspend/resume processing.
	virtual void setActive(bool) {}
	//! Tear down the plugin and release all resources.
	virtual void terminate() {}

	// --- audio ports (valid after initialize()) ---
	//! Number of physical audio buses in @a direction.
	virtual int32_t audioBusCount(BusDirection direction) const = 0;
	//! Identity and channel layout of one bus. Buses are indexed in channel
	//! order, so the flat input/output channel lists below cover the buses in
	//! ascending index order without gaps.
	virtual bool audioBusInfo(BusDirection direction, int32_t index,
		AudioBusInfo& out) const = 0;
	//! Total channels over all input buses, in bus order (0 for instruments).
	virtual int audioInputCount() const = 0;
	//! Total channels over all output buses, in bus order.
	virtual int audioOutputCount() const = 0;
	//! Adapter-specific bus limitations that the host must surface.
	virtual QStringList audioBusLimitations() const { return {}; }
	virtual bool hasEventInput() const { return false; }
	//! Current processing latency reported by the plugin, in samples.
	virtual uint32_t latencySamples() const { return 0; }
	//! Re-queries latency on the model thread (e.g. deactivate/reactivate for VST3).
	virtual void refreshLatency() {}

	// --- audio processing (audio thread) ---
	virtual void process(float* const* inputs, float* const* outputs,
		int32_t numSamples, const ProcessContext& ctx) = 0;

	// --- events / parameter queues (audio thread) ---
	virtual void noteOn(int32_t, int16_t, int16_t, float) {}
	virtual void noteOff(int32_t, int16_t, int16_t, float) {}
	virtual void queueParameterChange(uint32_t, float, int32_t) {}

	// --- parameters (UI thread) ---
	virtual int32_t parameterCount() const { return 0; }
	virtual bool parameterInfo(int32_t, ParameterInfo&) const { return false; }
	virtual float parameterValue(uint32_t) const { return 0.0f; }
	//! Deliver a parameter change immediately (used while transport is stopped or on GUI thread sync).
	virtual void setParameterValue(uint32_t, float) {}
	//! Optional human-readable formatting for a normalized parameter value (e.g. "-6.0 dB", "440 Hz").
	virtual QString formatParameterValue(uint32_t, float) const { return {}; }

	// --- state (UI thread) ---
	virtual bool saveState(QByteArray&) { return false; }
	virtual bool loadState(const QByteArray&) { return false; }

	// --- editor (UI thread) ---
	//! @param parentWindowHandle native window handle (HWND / X11 Window id).
	virtual bool openEditor(void*) { return false; }
	virtual void closeEditor() {}
	virtual QSize editorSize() const { return {}; }
	virtual bool editorIsResizable() const { return false; }
	virtual QSize resizeEditor(const QSize&) { return editorSize(); }
	//! Install a callback invoked when the plugin editor requests a resize.
	virtual void setEditorResizeCallback(std::function<void(int32_t, int32_t)>) {}
};

} // namespace bridge
} // namespace mxm

#endif // MXM_BRIDGE_H
