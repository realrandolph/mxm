/*
 * Vst3InstrumentView.h - view for VST3 instrument plugins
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

#ifndef MXM_VST3_INSTRUMENT_VIEW_H
#define MXM_VST3_INSTRUMENT_VIEW_H

#include "InstrumentView.h"

class QPushButton;

namespace mxm
{

class Vst3Instrument;

namespace gui
{

class MxmPluginEditor;
class PluginParameterPanel;

class Vst3InstrumentView : public InstrumentView
{
	Q_OBJECT
public:
	Vst3InstrumentView(Vst3Instrument* instrument, QWidget* parent);
	~Vst3InstrumentView() override;

	bool isResizable() const override { return true; }
	bool preservesAspectRatio() const override { return false; }

private:
	void togglePluginUI();

	Vst3Instrument* m_instrument;
	PluginParameterPanel* m_panel = nullptr;
	QPushButton* m_toggleGuiButton = nullptr;
	QPushButton* m_routingButton = nullptr;
	MxmPluginEditor* m_editor = nullptr;
};

} // namespace gui
} // namespace mxm

#endif // MXM_VST3_INSTRUMENT_VIEW_H
