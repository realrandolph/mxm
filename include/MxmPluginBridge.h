/*
 * MxmPluginBridge.h - format-neutral LMMS-side mapping of the plugin bridge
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

#ifndef MXM_PLUGIN_BRIDGE_H
#define MXM_PLUGIN_BRIDGE_H

#include "MxmBridge.h"

#include <array>
#include <atomic>
#include <deque>
#include <functional>
#include <memory>
#include <utility>
#include <vector>

#include <QMetaObject>
#include <QSize>
#include <QString>
#include <QStringList>

#include "AudioBufferView.h"
#include "AudioChannelLayout.h"
#include "AudioChannelMapping.h"
#include "AutomatableModel.h"
#include "LockFreeRing.h"
#include "MxmTypes.h"
#include "mxm_export.h"

class QDomDocument;
class QDomElement;

namespace mxm
{

class MidiEvent;
class Model;

/**
	Format-neutral mapping of the plugin bridge into MXM's plugin environment.

	This class owns a single `bridge::IPlugin` (a format adapter) and exposes the
	subset of it that MXM understands: automatable parameters, bus-indexed audio
	processing, note/event input, state save/restore and editor lifetime. It
	contains no format-specific code, so CLAP and other adapters reuse it
	unchanged.

	Adapters must report their audio buses. The bridge never invents a main bus
	for an adapter that omits bus metadata; doing so would hide a broken adapter
	behind a second, stereo-only processing path.
*/
class MXM_EXPORT MxmPluginBridge : public bridge::IHost
{
public:
	//! Presentation control style inferred from parameter metadata and value formatting.
	enum class ParameterControlStyle
	{
		Knob,
		HorizontalSlider,
		VerticalSlider,
		Toggle,
		SegmentedSelector,
		ComboBox,
		NumberField
	};

	//! @param meAsModel the owning Effect/Instrument (used as model parent).
	MxmPluginBridge(Model* meAsModel, std::unique_ptr<bridge::IPlugin> plugin);
	~MxmPluginBridge();

	MxmPluginBridge(const MxmPluginBridge&) = delete;
	MxmPluginBridge& operator=(const MxmPluginBridge&) = delete;

	//! Create the parameter automatable models. Must be called once.
	void init();

	bridge::IPlugin* plugin() { return m_plugin.get(); }
	const bridge::IPlugin* plugin() const { return m_plugin.get(); }
	bool isValid() const { return m_plugin && m_plugin->isValid(); }
	bool hasGui() const { return m_plugin && m_plugin->hasEditor(); }

	//! Number of exposed (non-hidden, automatable) parameters.
	int parameterModelCount() const { return static_cast<int>(m_parameters.size()); }
	AutomatableModel* parameterModel(int index) const { return m_parameters[static_cast<std::size_t>(index)].model; }
	QString parameterName(int index) const { return m_parameters[static_cast<std::size_t>(index)].model->displayName(); }
	QString parameterUnit(int index) const { return m_parameters[static_cast<std::size_t>(index)].unit; }
	QString parameterGroup(int index) const { return m_parameters[static_cast<std::size_t>(index)].group; }
	int32_t parameterStepCount(int index) const { return m_parameters[static_cast<std::size_t>(index)].stepCount; }
	int32_t parameterFlags(int index) const { return m_parameters[static_cast<std::size_t>(index)].flags; }
	ParameterControlStyle parameterControlStyle(int index) const { return m_parameters[static_cast<std::size_t>(index)].controlStyle; }
	QStringList parameterChoices(int index) const { return m_parameters[static_cast<std::size_t>(index)].choices; }
	QString parameterDisplayText(int index) const;
	uint32_t parameterId(int index) const { return m_parameters[static_cast<std::size_t>(index)].id; }

	//! Synchronizes host/automation changes to the plugin controller and drains
	//! audio-thread output parameter changes back to host models. Call on the GUI thread.
	void syncGuiThread();

	// --- audio thread helpers ---
	//! Setup processing and bus buffers. Must be called from the UI thread.
	void prepare();
	//! Rebuild bus topology and buffers after the adapter changed its buses.
	//! Must be called from the UI thread while the engine is paused.
	void refresh();
	//! Copy a host bus view into a plugin input bus by speaker role.
	//! Plugin channels without a matching host role (or discrete channel
	//! index) are silenced; host channels the plugin cannot consume are left
	//! untouched for the caller to pass through.
	//! @p busIndex is the adapter bus index, or -1 for the main input bus.
	void copyBuffersFromLmms(PlanarBufferView<const float> src,
		const AudioChannelLayout& srcLayout, f_cnt_t frames, int busIndex = -1,
		const AudioChannelMapping& mapping = {}, float amount = 1.0f);
	//! Copy a plugin output bus into a host bus view by speaker role.
	//! Matching destination channels are overwritten. Unmatched plugin output
	//! channels are folded into the destination front pair (centre/surround
	//! -3 dB, LFE -6 dB) instead of being truncated; destination channels the
	//! plugin does not write are left untouched.
	//! @p busIndex is the adapter bus index, or -1 for the main output bus.
	void copyBuffersToLmms(PlanarBufferView<float> dst,
		const AudioChannelLayout& dstLayout, f_cnt_t frames, int busIndex = -1) const;
	//! Mix a plugin output bus into a host bus view for an effect.
	//! Plugin-written destination channels become @p wet * plugin + @p dry *
	//! host; channels the plugin does not write pass through unchanged.
	void mixBuffersToLmms(PlanarBufferView<float> dst,
		const AudioChannelLayout& dstLayout, f_cnt_t frames,
		float wet, float dry, int busIndex = -1) const;
	//! Queue pending parameter changes and run the plugin for @p frames frames.
	void run(f_cnt_t frames);
	//! Note/event input (lock-free, allocation-free, safe from any thread).
	void handleMidiEvent(const MidiEvent& event, f_cnt_t offset);
	//! Number of MIDI events dropped due to bounded ring overflow since construction.
	auto droppedMidiEvents() const -> std::uint64_t
	{
		return m_droppedMidiEvents.load(std::memory_order_relaxed);
	}

	// --- audio buses ---
	//! Number of audio buses reported by the adapter.
	int audioBusCount(bridge::BusDirection direction) const
	{
		return m_plugin ? m_plugin->audioBusCount(direction) : 0;
	}
	//! Identity of one audio bus. Returns false past the reported bus count.
	bool audioBusInfo(bridge::BusDirection direction, int index,
		bridge::AudioBusInfo& out) const;
	//! Cached identity of the main bus in @a direction, or of the first bus
	//! when the adapter marks none. Returns false before the first initialize.
	bool audioMainBusInfo(bridge::BusDirection direction,
		bridge::AudioBusInfo& out) const;
	//! Resolves a stable adapter bus id to its current info/index.
	bool audioBusInfoById(bridge::BusDirection direction, const QString& id,
		bridge::AudioBusInfo& out) const;
	int audioBusIndexById(bridge::BusDirection direction, const QString& id) const;
	//! Monotonic id of the last completed process() call. Used by hosts to avoid
	//! routing stale auxiliary bus output after a bypassed/muted block.
	quint64 processGeneration() const
	{
		return m_processGeneration.load(std::memory_order_relaxed);
	}
	//! Planar view of one plugin input bus (busIndex -1 = main bus).
	PlanarBufferView<float> audioInputBus(int busIndex = -1);
	//! Planar view of one plugin output bus (busIndex -1 = main bus).
	PlanarBufferView<const float> audioOutputBus(int busIndex = -1) const;
	//! Describes bus layouts or channel counts this bridge cannot represent.
	QStringList audioBusLimitations() const { return m_busLimitations; }
	//! Current processing latency reported by the underlying adapter, in samples.
	f_cnt_t latencySamples() const
	{
		return static_cast<f_cnt_t>(m_latencySamples.load(std::memory_order_relaxed));
	}

	// --- state ---
	void saveSettings(QDomDocument& doc, QDomElement& that);
	void loadSettings(const QDomElement& that);

	// --- editor (GUI thread) ---
	void openEditor(void* windowHandle) { if (m_plugin) { m_plugin->openEditor(windowHandle); } }
	void closeEditor() { if (m_plugin) { m_plugin->closeEditor(); } }
	QSize editorSize() const { return m_plugin ? m_plugin->editorSize() : QSize(0, 0); }
	bool editorIsResizable() const { return m_plugin && m_plugin->editorIsResizable(); }
	void setEditorResizeCallback(std::function<void(int32_t, int32_t)> cb)
	{
		if (m_plugin) { m_plugin->setEditorResizeCallback(std::move(cb)); }
	}

	// --- bridge::IHost (called from plugin UI, audio, or IPC thread) ---
	void parameterEdited(uint32_t id, float valueNormalized) override;
	void queueOutputParameterChange(uint32_t id, float valueNormalized) override;
	void restartRequested(int32_t /*flags*/) override {}
	void latencyChanged() override;

	//! Refreshes pending plugin latency on the model thread under requestChangesGuard().
	void syncLatencyOnModelThread();

private:
	void ensureInitialized();
	void rebuildBusTopology();
	void createParameterModels();
	void onParameterModelChanged(int index);
	void queueAllPendingParameters();
	void syncModelsFromPlugin();
	void markParameterPending(std::size_t index);
	int parameterIndex(uint32_t id) const;
	void applyPluginValue(int index, float normalized);
	float normalizedValue(int index) const;
	float fromModelValue(int index, float modelValue) const;
	void setModelFromNormalized(int index, float normalized);

	struct Bus
	{
		bridge::AudioBusInfo info;
		int32_t offset = 0;
	};

	const Bus* findBus(const std::vector<Bus>& buses, int busIndex) const;
	void copyInputBus(const Bus& bus, PlanarBufferView<const float> src,
		const AudioChannelLayout& srcLayout, f_cnt_t frames,
		const AudioChannelMapping& mapping, float amount);
	void copyOutputBus(const Bus& bus, PlanarBufferView<float> dst,
		const AudioChannelLayout& dstLayout, f_cnt_t frames,
		float wet, float dry, bool mix) const;

	struct Parameter
	{
		enum class ValueKind : uint8_t { Float, Bool, Int, Choice };

		uint32_t id = 0;
		int32_t stepCount = 0;
		int32_t flags = 0;
		QString unit;
		QString group;
		QStringList choices;
		ParameterControlStyle controlStyle = ParameterControlStyle::Knob;
		ValueKind valueKind = ValueKind::Float;
		AutomatableModel* model = nullptr;
		QMetaObject::Connection dataChangedConnection;
	};

	struct OutputParamChange
	{
		uint32_t id = 0;
		float valueNormalized = 0.0f;
	};

	Model* m_meAsModel;
	std::unique_ptr<bridge::IPlugin> m_plugin;
	std::vector<Parameter> m_parameters;

	std::deque<std::atomic<bool>> m_pending;
	std::atomic<bool> m_hasPendingParameters{false};
	std::deque<std::atomic<bool>> m_controllerDirty;
	std::atomic<bool> m_hasControllerDirty{false};
	LockFreeRing<OutputParamChange, 256> m_outputParamChanges;

	std::vector<float> m_inputBuffers;   //!< deinterleaved input (inputChannels * blockSize)
	std::vector<float> m_outputBuffers;  //!< deinterleaved output (outputChannels * blockSize)
	std::vector<float*> m_inputPtrs;
	std::vector<float*> m_outputPtrs;

	// Bus topology snapshot built with the buffers so the audio thread never
	// queries the adapter or reallocates while rendering.
	std::vector<Bus> m_inputBuses;
	std::vector<Bus> m_outputBuses;
	int32_t m_inputBufferChannels = 0;
	int32_t m_outputBufferChannels = 0;
	QStringList m_busLimitations;

	// Lock-free bounded note/event handoff (multi-producer safe from GUI/MIDI/worker
	// threads, drained and stably sample-offset ordered on the audio thread in run()).
	static constexpr std::size_t EventQueueCapacity = bridge::MaxNoteEventsPerBlock;
	LockFreeRing<bridge::NoteEvent, EventQueueCapacity> m_pendingEvents;
	std::array<bridge::NoteEvent, EventQueueCapacity> m_eventScratch{};
	std::atomic<std::uint64_t> m_droppedMidiEvents{0};

	bool m_initialized = false;
	double m_initializedSampleRate = 0.0;
	int32_t m_initializedBlockSize = 0;
	bool m_loading = false;
	std::atomic<bool> m_syncingFromPlugin{false};
	std::atomic<quint64> m_processGeneration{0};
	std::atomic<uint32_t> m_latencySamples{0};
	std::atomic<bool> m_latencyRefreshNeeded{false};
	QString m_cachedStateBase64;
	std::atomic<bool> m_stateCacheDirty{true};
};

} // namespace mxm

#endif // MXM_PLUGIN_BRIDGE_H
