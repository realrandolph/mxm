/*
 * Vestige.h - instrument VeSTige for hosting VST-plugins
 *
 * Copyright (c) 2005-2014 Tobias Doerffel <tobydox/at/users.sourceforge.net>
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


#ifndef _VESTIGE_H
#define _VESTIGE_H


#include <memory>

#include <QMutex>

#include "Instrument.h"
#include "InstrumentView.h"
#include "Vst2Plugin.h"

class QLabel;
class QPushButton;

namespace mxm
{

namespace gui
{
class PluginParameterPanel;
class VestigeInstrumentView;
} // namespace gui


class VestigeInstrument : public Instrument
{
	Q_OBJECT
public:
	VestigeInstrument( InstrumentTrack * _instrument_track,
		const Plugin::Descriptor::SubPluginFeatures::Key * _key = nullptr );
	~VestigeInstrument() override;

	void play( SampleFrame* _working_buffer ) override;

	void saveSettings( QDomDocument & _doc, QDomElement & _parent ) override;
	void loadSettings( const QDomElement & _this ) override;

	QString nodeName() const override;

	void loadFile( const QString & _file );

	bool handleMidiEvent( const MidiEvent& event, const TimePos& time, f_cnt_t offset = 0 ) override;

	gui::PluginView* instantiateView( QWidget * _parent ) override;

	auto pluginBridge() -> MxmPluginBridge* override { return m_bridge.get(); }
	auto pluginBridge() const -> const MxmPluginBridge* override { return m_bridge.get(); }
	auto bridge() -> std::unique_ptr<MxmPluginBridge>& { return m_bridge; }
	auto bridge() const -> const std::unique_ptr<MxmPluginBridge>& { return m_bridge; }
	VstPlugin* vstPlugin() const { return m_vst2 != nullptr ? m_vst2->vstPlugin() : nullptr; }
	Vst2Plugin* vst2Plugin() const { return m_vst2; }

private:
	void closePlugin();

	std::unique_ptr<MxmPluginBridge> m_bridge;
	Vst2Plugin* m_vst2 = nullptr;
	QString m_pluginDLL;
	QMutex m_pluginMutex;

	friend class gui::VestigeInstrumentView;
};


namespace gui
{

class VestigeInstrumentView : public InstrumentView
{
	Q_OBJECT
public:
	VestigeInstrumentView( Instrument * _instrument, QWidget * _parent );
	~VestigeInstrumentView() override = default;

	bool isResizable() const override { return true; }
	bool preservesAspectRatio() const override { return false; }

protected slots:
	void updateMenu();
	void openPlugin();
	void showRouting();
	void openPreset();
	void savePreset();
	void nextProgram();
	void previousProgram();
	void toggleGUI();
	void noteOffAll();
	void syncPluginView();

protected:
	void dragEnterEvent( QDragEnterEvent * _dee ) override;
	void dropEvent( QDropEvent * _de ) override;

private:
	void modelChanged() override;
	void updatePluginMetadata();

	VestigeInstrument * m_vi;

	int lastPosInMenu;

	PluginParameterPanel* m_panel = nullptr;
	QLabel* m_pluginLabel = nullptr;
	QPushButton* m_openPluginButton = nullptr;
	QPushButton* m_openPresetButton = nullptr;
	QPushButton* m_rolLPresetButton = nullptr;
	QPushButton* m_rolRPresetButton = nullptr;
	QPushButton* m_selPresetButton = nullptr;
	QPushButton* m_toggleGUIButton = nullptr;
	QPushButton* m_routingButton = nullptr;
	QPushButton* m_savePresetButton = nullptr;
	QPushButton* m_panicButton = nullptr;
};


} // namespace gui

} // namespace mxm

#endif
