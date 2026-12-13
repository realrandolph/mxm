/*
 * LadspaEffect.h - class for handling LADSPA effect plugins
 *
 * Copyright (c) 2006-2008 Danny McRae <khjklujn/at/users.sourceforge.net>
 * Copyright (c) 2009 Tobias Doerffel <tobydox/at/users.sourceforge.net>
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

#ifndef _LADSPA_EFFECT_H
#define _LADSPA_EFFECT_H

#include <memory>

#include "Effect.h"
#include "LadspaBridge.h"
#include "LadspaControls.h"

namespace mxm
{

class MxmPluginBridge;

class LadspaEffect : public Effect
{
	Q_OBJECT
public:
	LadspaEffect(Model* parent, const Descriptor::SubPluginFeatures::Key* key);
	~LadspaEffect() override;

	void saveSettings(QDomDocument& doc, QDomElement& parent) override;
	void loadSettings(const QDomElement& element) override;

	ProcessStatus processImpl(SampleFrame* buf, const f_cnt_t frames) override;
	bool processAudioBufferImpl(AudioBuffer& inOut,
		const AudioChannelLayout& layout, ProcessStatus& status) override;

	auto pluginBridge() -> MxmPluginBridge* override { return m_bridge.get(); }
	auto pluginBridge() const -> const MxmPluginBridge* override { return m_bridge.get(); }

	void setControl(int control, LADSPA_Data data);
	const multi_proc_t& getPortControls() const { return m_ladspa->portControls(); }
	ch_cnt_t processorCount() const { return m_ladspa->processorCount(); }

	EffectControls* controls() override { return m_controls; }

protected:
	auto processedChannels(const AudioChannelLayout& layout) const
		-> AudioBuffer::ChannelFlags override;

private slots:
	void changeSampleRate();

private:
	LadspaControls* m_controls = nullptr;
	LadspaBridge* m_ladspa = nullptr;
	std::unique_ptr<MxmPluginBridge> m_bridge;
};

} // namespace mxm

#endif
