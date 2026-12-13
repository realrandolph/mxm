/*
 * LadspaBridge.h - LADSPA adapter for the MXM plugin bridge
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

#ifndef MXM_LADSPA_BRIDGE_H
#define MXM_LADSPA_BRIDGE_H

#include <vector>

#include <QByteArray>
#include <QStringList>
#include <QVector>

#include "LadspaBase.h"
#include "MxmBridge.h"

namespace mxm
{

using multi_proc_t = QVector<port_desc_t *>;

/**
 * LADSPA adapter for the format-neutral plugin bridge.
 *
 * LADSPA has no bus, MIDI or GUI model. Every audio port is a channel, so the
 * adapter exposes the first pair (or mono port) as the main bus and groups any
 * remaining ports into stereo/mono auxiliary buses so multi-I/O and sidechain
 * LADSPA effects can be routed through the mixer graph. A one-in/one-out effect
 * is run as two independent instances (one per stereo side), preserving MXM's
 * historical mono-to-stereo effect behaviour.
 *
 * Control ports stay owned by MXM's LADSPA controls: the adapter writes their
 * current values into the LADSPA control buffers and supports bridge state
 * serialization for direct/headless bridge consumers.
 */
class LadspaBridge final : public bridge::IPlugin
{
public:
	explicit LadspaBridge(const ladspa_key_t& key);
	//! Non-owning descriptor constructor, mainly useful for tests and adapters
	//! that already resolved a descriptor.
	explicit LadspaBridge(const LADSPA_Descriptor* descriptor);
	~LadspaBridge() override;

	LadspaBridge(const LadspaBridge&) = delete;
	LadspaBridge& operator=(const LadspaBridge&) = delete;

	// --- bridge::IPlugin ---
	void setHost(bridge::IHost*) override {}
	bool isValid() const override { return m_valid; }
	QString name() const override;
	QString vendor() const override;
	QString version() const override { return {}; }
	QString subCategories() const override { return {}; }
	bool hasEditor() const override { return false; }

	bool initialize(double sampleRate, int32_t blockSize) override;
	void setActive(bool active) override;
	void terminate() override;

	int32_t audioBusCount(bridge::BusDirection direction) const override;
	bool audioBusInfo(bridge::BusDirection direction, int32_t index,
		bridge::AudioBusInfo& out) const override;
	int audioInputCount() const override { return m_busInputChannels; }
	int audioOutputCount() const override { return m_busOutputChannels; }
	QStringList audioBusLimitations() const override { return m_limitations; }
	bool hasEventInput() const override { return false; }

	void process(float* const* inputs, float* const* outputs,
		int32_t numSamples, const bridge::ProcessContext& ctx) override;

	void noteOn(int32_t, int16_t, int16_t, float) override {}
	void noteOff(int32_t, int16_t, int16_t, float) override {}
	void queueParameterChange(uint32_t, float, int32_t) override {}
	int32_t parameterCount() const override { return 0; }
	bool parameterInfo(int32_t, bridge::ParameterInfo&) const override { return false; }
	float parameterValue(uint32_t) const override { return 0.0f; }
	void setParameterValue(uint32_t, float) override {}

	bool saveState(QByteArray& out) override;
	bool loadState(const QByteArray& in) override;

	bool openEditor(void*) override { return false; }
	void closeEditor() override {}
	QSize editorSize() const override { return {}; }
	bool editorIsResizable() const override { return false; }
	QSize resizeEditor(const QSize&) override { return {}; }
	void setEditorResizeCallback(std::function<void(int32_t, int32_t)>) override {}

	// --- LADSPA host helpers ---
	ch_cnt_t processorCount() const { return m_processors; }
	const multi_proc_t& portControls() const { return m_portControls; }
	int controlCount() const { return static_cast<int>(m_portControls.size()); }
	void setControl(int control, LADSPA_Data value);
	LADSPA_Data controlValue(int control) const;
	QString errorString() const { return m_error; }

	//! Number of audio ports in @a direction, independent of port names.
	static int audioPortCount(const LADSPA_Descriptor* descriptor, bool input);
	//! True for a plugin that consumes and produces audio.
	static bool isEffect(const LADSPA_Descriptor* descriptor);

private:
	void buildPorts();
	void updatePortMetadata();
	bool createInstances();
	void destroyInstances();
	void releaseBuffers();
	void fail(const QString& error);
	BufferDataType dataType(uint32_t port, float& scale, QString& name) const;
	LADSPA_Data uiControlValue(const port_desc_t& port) const;

	const LADSPA_Descriptor* m_descriptor = nullptr;

	QVector<LADSPA_Handle> m_handles;
	QVector<multi_proc_t> m_ports;
	multi_proc_t m_portControls;
	std::vector<bridge::AudioBusInfo> m_inputBuses;
	std::vector<bridge::AudioBusInfo> m_outputBuses;
	QStringList m_limitations;
	QString m_error;

	double m_sampleRate = 44100.0;
	int32_t m_blockSize = 0;
	int m_audioInputs = 0;
	int m_audioOutputs = 0;
	int m_busInputChannels = 0;
	int m_busOutputChannels = 0;
	ch_cnt_t m_processors = 1;
	bool m_valid = false;
	bool m_active = false;
	bool m_layoutBuilt = false;
};

} // namespace mxm

#endif // MXM_LADSPA_BRIDGE_H
