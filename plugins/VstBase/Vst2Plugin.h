/*
 * Vst2Plugin.h - bridge adapter for hosted VST2 plugins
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

#ifndef MXM_VST2_PLUGIN_H
#define MXM_VST2_PLUGIN_H

#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>
#include <vector>

#include <QMetaObject>
#include <QSharedPointer>
#include <QStringList>

#include "MidiEvent.h"
#include "MxmBridge.h"
#include "vstbase_export.h"

class QDomDocument;
class QDomElement;

namespace mxm
{

class MxmPluginBridge;
class Plugin;
class Vst2Plugin;
class VstPlugin;

enum class Vst2LoadStatus
{
	Loaded,
	PluginFailed,
	BridgeInvalid
};

struct Vst2LoadOptions
{
	QString title;
	QString message;
	bool guiThreadOnly = true;
	bool keepInvalidBridge = false;
	bool reportInvalidBridgeError = true;
};

//! Loads @a file into a new VstPlugin and initializes the VST2 bridge.
//! Shows the loading overlay when the GUI is available and reports load
//! failures through the standard error handler.
VSTBASE_EXPORT auto loadVst2Bridge(Plugin* owner, const QString& file,
	std::unique_ptr<MxmPluginBridge>& bridge, Vst2Plugin*& vst2,
	const Vst2LoadOptions& options) -> Vst2LoadStatus;

//! Restores bridged VST2 settings, migrating pre-bridge XML attributes and
//! `<paramN>` children when no `<state>` element is present.
VSTBASE_EXPORT void loadVst2BridgeSettings(MxmPluginBridge* bridge,
	Vst2Plugin* vst2, const QDomElement& element);

/**
 * Format adapter turning the legacy VST2/VeSTige host into the MXM bridge.
 *
 * It keeps the established RemoteVstPlugin process, including Wine isolation
 * for Windows plugins, and translates its flat channel list into main/aux buses
 * plus bridge events, parameters and state. All remote calls are serialized so
 * the audio thread and editor/state code cannot interleave messages.
 */
class VSTBASE_EXPORT Vst2Plugin : public bridge::IPlugin
{
public:
	explicit Vst2Plugin(QSharedPointer<VstPlugin> plugin);
	~Vst2Plugin() override;

	Vst2Plugin(const Vst2Plugin&) = delete;
	Vst2Plugin& operator=(const Vst2Plugin&) = delete;

	VstPlugin* vstPlugin() const { return m_vst.data(); }

	//! Restores the direct attributes used by projects saved before the bridge.
	void loadLegacySettings(const QDomElement& element);
	//! Editor visibility restored from the most recent loadState/loadLegacySettings.
	auto savedEditorVisible() const -> std::optional<bool> { return m_savedEditorVisible; }
	//! Re-reads parameter values and updates the host's automatable models.
	void syncParameters();

	//! Preset/program operations that keep bridge parameter models synchronized.
	void openPreset();
	void savePreset();
	void setProgram(int index);
	void rotateProgram(int offset);

	// --- bridge::IPlugin ---
	void setHost(bridge::IHost* host) override { m_host = host; }

	bool isValid() const override;
	QString name() const override;
	QString vendor() const override;
	QString version() const override;
	QString subCategories() const override;
	bool hasEditor() const override;

	bool initialize(double sampleRate, int32_t blockSize) override;
	void terminate() override;

	int audioInputCount() const override { return m_inputChannels; }
	int audioOutputCount() const override { return m_outputChannels; }
	bool hasEventInput() const override { return true; }
	uint32_t latencySamples() const override;

	int32_t audioBusCount(bridge::BusDirection direction) const override;
	bool audioBusInfo(bridge::BusDirection direction, int32_t index,
		bridge::AudioBusInfo& out) const override;
	QStringList audioBusLimitations() const override { return m_busLimitations; }

	void process(float* const* inputs, float* const* outputs,
		int32_t numSamples, const bridge::ProcessContext& ctx) override;

	void noteOn(int32_t sampleOffset, int16_t channel, int16_t pitch, float velocity) override;
	void noteOff(int32_t sampleOffset, int16_t channel, int16_t pitch, float velocity) override;
	//! Queues any MIDI event (notes, CC, pitch bend) for the next block.
	void queueMidiEvent(const MidiEvent& event, f_cnt_t offset);
	void queueParameterChange(uint32_t id, float valueNormalized, int32_t sampleOffset) override;

	int32_t parameterCount() const override;
	bool parameterInfo(int32_t index, bridge::ParameterInfo& out) const override;
	float parameterValue(uint32_t id) const override;
	void setParameterValue(uint32_t id, float valueNormalized) override;

	bool saveState(QByteArray& out) override;
	bool loadState(const QByteArray& in) override;

	bool openEditor(void* parentWindowHandle) override;
	void closeEditor() override;
	QSize editorSize() const override;
	void setEditorResizeCallback(std::function<void(int32_t, int32_t)> callback) override;

private:
	struct Parameter
	{
		QString name;
		QString unit;
		float value = 0.0f;
	};

	struct QueuedEvent
	{
		MidiEvent event;
		f_cnt_t offset = 0;
	};

	void rebuildBuses();
	void refreshParameters(bool notifyHost);
	void queueNoteEvent(MidiEventTypes type, int32_t sampleOffset,
		int16_t channel, int16_t pitch, float velocity);
	void flushEvents();
	void flushParameterChanges();

	QSharedPointer<VstPlugin> m_vst;

	std::vector<bridge::AudioBusInfo> m_inputBuses;
	std::vector<bridge::AudioBusInfo> m_outputBuses;
	QStringList m_busLimitations;
	int m_inputChannels = 0;
	int m_outputChannels = 0;

	std::vector<Parameter> m_parameters;
	std::vector<std::pair<uint32_t, float>> m_parameterChanges;

	std::mutex m_eventMutex;
	std::vector<QueuedEvent> m_events;
	std::vector<QueuedEvent> m_eventScratch;

	bridge::IHost* m_host = nullptr;
	double m_sampleRate = 0.0;
	std::optional<bool> m_savedEditorVisible;
	QMetaObject::Connection m_latencyConnection;
	QMetaObject::Connection m_geometryConnection;
	std::function<void(int32_t, int32_t)> m_resizeCallback;
};

} // namespace mxm

#endif // MXM_VST2_PLUGIN_H
