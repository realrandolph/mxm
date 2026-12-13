/*
 * EffectChain.h - class for processing and effects chain
 *
 * Copyright (c) 2006-2008 Danny McRae <khjklujn/at/users.sourceforge.net>
 * Copyright (c) 2008-2014 Tobias Doerffel <tobydox/at/users.sourceforge.net>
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

#ifndef MXM_EFFECT_CHAIN_H
#define MXM_EFFECT_CHAIN_H

#include "Model.h"
#include "SerializingObject.h"
#include "AutomatableModel.h"
#include "Effect.h"

namespace mxm
{

class AudioBuffer;

namespace gui
{

class EffectRackView;

} // namespace gui


class MXM_EXPORT EffectChain : public Model, public SerializingObject
{
	Q_OBJECT
public:
	EffectChain( Model * _parent );
	~EffectChain() override;

	void saveSettings( QDomDocument & _doc, QDomElement & _parent ) override;
	void loadSettings( const QDomElement & _this ) override;

	inline QString nodeName() const override
	{
		return "fxchain";
	}

	void appendEffect( Effect * _effect );
	void removeEffect( Effect * _effect );
	void moveDown( Effect * _effect );
	void moveUp( Effect * _effect );
	bool processAudioBuffer(AudioBuffer& buffer, const AudioChannelLayout& layout);

	//! All effects in processing order.
	auto effects() const -> const std::vector<Effect*>& { return m_effects; }
	auto isEnabled() const -> bool { return m_enabledModel.value(); }
	void setEnabled(bool enabled) { m_enabledModel.setValue(enabled); }

	//! Total processing latency of all enabled effects in this chain, in samples.
	auto latencySamples() const -> f_cnt_t;
	//! Cumulative latency of enabled effects strictly preceding @a target.
	auto effectLatencyPrefix(const Effect* target) const -> f_cnt_t;
	void prepareLatencyCompensation(const AudioChannelLayout& layout);
	void resetLatencyCompensation();

	void clear();


private:
	using EffectList = std::vector<Effect*>;
	EffectList m_effects;

	BoolModel m_enabledModel;


	friend class gui::EffectRackView;


signals:
	void aboutToClear();

} ;

} // namespace mxm

#endif // MXM_EFFECT_CHAIN_H
