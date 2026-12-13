/*
 * VstEffect.h - class for handling VST effect plugins
 *
 * Copyright (c) 2006-2009 Tobias Doerffel <tobydox/at/users.sourceforge.net>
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

#ifndef _VST_EFFECT_H
#define _VST_EFFECT_H

#include <memory>

#include <QSharedPointer>

#include "Effect.h"
#include "VstEffectControls.h"

namespace mxm
{

class MxmPluginBridge;
class Vst2Plugin;
class VstPlugin;

class VstEffect : public Effect
{
public:
	VstEffect(Model* parent, const Descriptor::SubPluginFeatures::Key* key);
	~VstEffect() override;

	EffectControls* controls() override { return &m_vstControls; }

	auto pluginBridge() -> MxmPluginBridge* override;
	auto pluginBridge() const -> const MxmPluginBridge* override;

	VstPlugin* vstPlugin() const { return m_plugin.data(); }
	Vst2Plugin* vst2Plugin() const { return m_vst2; }
	auto bridge() -> std::unique_ptr<MxmPluginBridge>& { return m_bridge; }
	auto bridge() const -> const std::unique_ptr<MxmPluginBridge>& { return m_bridge; }

protected:
	ProcessStatus processImpl(SampleFrame* buf, const f_cnt_t frames) override;
	bool processAudioBufferImpl(AudioBuffer& inOut, const AudioChannelLayout& layout,
		ProcessStatus& status) override;

private:
	bool openPlugin(const QString& plugin);

	QSharedPointer<VstPlugin> m_plugin;
	Vst2Plugin* m_vst2 = nullptr;
	std::unique_ptr<MxmPluginBridge> m_bridge;
	VstEffectControls m_vstControls;

	friend class VstEffectControls;
	friend class gui::VstEffectControlDialog;
};

} // namespace mxm

#endif
