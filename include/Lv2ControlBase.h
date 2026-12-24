/*
 * Lv2ControlBase.h - Lv2 control base class
 *
 * Copyright (c) 2018-2023 Johannes Lorenz <jlsf2013$users.sourceforge.net, $=@>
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

#ifndef MXM_LV2_CONTROL_BASE_H
#define MXM_LV2_CONTROL_BASE_H

#include "mxmconfig.h"

#ifdef MXM_HAVE_LV2

#include <lilv/lilv.h>
#include <atomic>
#include <functional>
#include <memory>
#include <vector>

#include <QMetaObject>
#include <QStringList>

#include "LinkedModelGroups.h"
#include "MxmBridge.h"
#include "mxm_export.h"
#include "Plugin.h"

namespace mxm
{


class Lv2Proc;
class MxmPluginBridge;
class PluginIssue;

namespace Lv2Ports
{
struct Audio;
}

/**
	Common base class for Lv2 plugins

	This class owns one Lv2Proc, or two linked instances for mono effects that
	need independent stereo channels. The plugin's audio ports are exposed as
	explicit main/auxiliary input and output buses (built from LV2 port groups
	and channel designations), so mono, stereo and multi-channel plugins share
	the same channel-aware host contract.

	This class provides everything Lv2 plugins have in common. It's not
	named Lv2Plugin, because
	* it does not inherit Instrument
	* the Plugin subclass Effect does not inherit this class

	This class would usually be a Model subclass. However, Qt doesn't allow
	this:
	* inheriting only from Model will cause diamond inheritance for QObject,
	  which will cause errors with Q_OBJECT
	* making this a direct subclass of Instrument resp. EffectControls would
	  require CRTP, which would make this class a template class, which would
	  conflict with Q_OBJECT

	The consequence is that this class can neither inherit QObject or Model, nor
	Instrument or EffectControls, which means in fact:
	* this class contains no signals or slots, but it offers stubs for slots
	  that shall be called by child classes
	* this class can not override virtuals of Instrument or EffectControls, so
	  it will offer functions that must be called by virtuals in its child class
*/
class MXM_EXPORT Lv2ControlBase : public LinkedModelGroups
{
public:
	static Plugin::Type check(const LilvPlugin* m_plugin,
		std::vector<PluginIssue> &issues);

	void init(Model* meAsModel);

	const LilvPlugin* getPlugin() const { return m_plugin; }
	LilvWorld* world() const { return m_world.get(); }

	Lv2Proc *control(std::size_t idx)
	{
		return idx < m_procs.size() ? m_procs[idx].get() : nullptr;
	}
	const Lv2Proc *control(std::size_t idx) const
	{
		return idx < m_procs.size() ? m_procs[idx].get() : nullptr;
	}
	std::size_t processorCount() const { return m_procs.size(); }

	//! Wraps this host in the format-neutral bridge used by MXM routing.
	std::unique_ptr<MxmPluginBridge> createBridge(Model* owner);

	// --- plugin bus metadata (also served through the bridge adapter) ---
	int audioBusCount(bridge::BusDirection direction) const;
	bool audioBusInfo(bridge::BusDirection direction, int index,
		bridge::AudioBusInfo& out) const;
	int audioInputCount() const { return m_inputChannels; }
	int audioOutputCount() const { return m_outputChannels; }
	QStringList audioBusLimitations() const { return m_busLimitations; }
	uint32_t latencySamples() const;
	bool isValid() const;
	QString pluginName() const;
	bool hasNoteInput() const;
	void handleMidiInputEvent(const class MidiEvent &event,
		const class TimePos &time, f_cnt_t offset);

	//! Called after a reload rebuilt the ports and buses.
	void setReloadCallback(std::function<void()> callback)
	{
		m_reloadCallback = std::move(callback);
	}

	//! Copy flat bridge buses into LV2 ports, run the instance and copy back.
	void processAudio(float* const* inputs, float* const* outputs, f_cnt_t frames);

	bool hasGui() const { return m_hasGUI; }
	void setHasGui(bool val) { m_hasGUI = val; }
	void setUiCloseCallback(std::function<void()> callback)
	{
		m_uiCloseCallback = std::move(callback);
	}

	//! Fan out a native-UI control write across every backing LV2 processor
	//! instance (including duplicated-mono pairs) via the authoritative host models.
	bool setUiControlValueAll(uint32_t port, float value);
	//! Fan out a native-UI atom/patch event across every backing LV2 processor instance.
	bool enqueueUiEventAll(uint32_t port, uint32_t size, uint32_t protocol, const void* buffer);

protected:
	/*
		ctor/dtor
	 */
	//! @param that the class inheriting this class and inheriting Model;
	//!   this is the same pointer as this, but a different type
	//! @param uri the Lv2 URI telling this class what plugin to construct
	Lv2ControlBase(class Model *that, const QString& uri);
	Lv2ControlBase(const Lv2ControlBase&) = delete;
	~Lv2ControlBase() override;
	void reload();

	Lv2ControlBase& operator=(const Lv2ControlBase&) = delete;

	/*
		overrides
	*/
	LinkedModelGroup* getGroup(std::size_t idx) override;
	const LinkedModelGroup* getGroup(std::size_t idx) const override;

	/*
		load/save, must be called from virtuals
	*/
	void saveSettings(QDomDocument &doc, QDomElement &that);
	void loadSettings(const QDomElement &that);
	void loadFile(const QString &file);

	/*
		more functions that must be called from virtuals
	*/
	std::size_t controlCount() const;
	QString nodeName() const { return "lv2controls"; }

private:
	struct AudioBus
	{
		bridge::AudioBusInfo info;
		std::vector<Lv2Ports::Audio*> ports;
		bool isSidechain = false;
		int firstPortIndex = 0;
	};

	void buildAudioBuses();
	void buildAudioBusesForProc(Lv2Proc& proc, std::vector<AudioBus>& inputBuses,
		std::vector<AudioBus>& outputBuses, QStringList& limitations);
	void connectModelDirtySignals();
	void copyModelsFromLmms();
	void copyModelsToLmms() const;
	void run(f_cnt_t frames);

	//! Keeps the LilvWorld owning m_plugin alive across manager rescans.
	std::shared_ptr<LilvWorld> m_world;
	std::vector<std::unique_ptr<Lv2Proc>> m_procs;
	std::vector<AudioBus> m_inputBuses;
	std::vector<AudioBus> m_outputBuses;
	int m_inputChannels = 0;
	int m_outputChannels = 0;
	QStringList m_busLimitations;

	bool m_hasGUI = false;
	std::function<void()> m_uiCloseCallback;
	std::function<void()> m_reloadCallback;

	std::vector<QString> m_cachedStatesBase64;
	std::atomic<bool> m_stateCacheDirty{true};
	std::vector<QMetaObject::Connection> m_modelDirtyConnections;

	const LilvPlugin* m_plugin;
};


} // namespace mxm

#endif // MXM_HAVE_LV2

#endif // MXM_LV2_CONTROL_BASE_H
