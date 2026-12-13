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

#include "AudioChannelLayout.h"
#include "Instrument.h"
#include "InstrumentView.h"

class QPushButton;

namespace mxm
{

class AudioBuffer;
class MxmPluginBridge;
class Vst2Plugin;
class VstPlugin;

namespace gui
{
class PixmapButton;
class VestigeInstrumentView;
} // namespace gui


class VestigeInstrument : public Instrument
{
	Q_OBJECT
public:
	VestigeInstrument( InstrumentTrack * _instrument_track );
	~VestigeInstrument() override;

	void play( SampleFrame* _working_buffer ) override;

	void saveSettings( QDomDocument & _doc, QDomElement & _parent ) override;
	void loadSettings( const QDomElement & _this ) override;

	QString nodeName() const override;

	void loadFile( const QString & _file );

	bool handleMidiEvent( const MidiEvent& event, const TimePos& time, f_cnt_t offset = 0 ) override;

	gui::PluginView* instantiateView( QWidget * _parent ) override;

	auto multichannelBuffer() -> AudioBuffer* override { return m_outputBuffer.get(); }
	auto multichannelLayout() const -> AudioChannelLayout override { return m_outputLayout; }

	auto pluginBridge() -> MxmPluginBridge* override;
	auto pluginBridge() const -> const MxmPluginBridge* override;
	auto bridge() -> std::unique_ptr<MxmPluginBridge>& { return m_bridge; }
	auto bridge() const -> const std::unique_ptr<MxmPluginBridge>& { return m_bridge; }
	VstPlugin* vstPlugin() const;
	Vst2Plugin* vst2Plugin() const { return m_vst2; }

private:
	void updateOutputBus();
	void closePlugin();

	std::unique_ptr<MxmPluginBridge> m_bridge;
	Vst2Plugin* m_vst2 = nullptr;
	std::unique_ptr<AudioBuffer> m_outputBuffer;
	AudioChannelLayout m_outputLayout;
	QString m_pluginDLL;
	QMutex m_pluginMutex;

	friend class gui::VestigeInstrumentView;
};


namespace gui
{

class VestigeInstrumentView : public InstrumentViewFixedSize
{
	Q_OBJECT
public:
	VestigeInstrumentView( Instrument * _instrument, QWidget * _parent );
	~VestigeInstrumentView() override = default;

protected slots:
	void updateMenu();
	void openPlugin();
	void showRouting();
	void openPreset();
	void savePreset();
	void nextProgram();
	void previousProgram();
	void selPreset();
	void toggleGUI();
	void noteOffAll();

protected:
	void dragEnterEvent( QDragEnterEvent * _dee ) override;
	void dropEvent( QDropEvent * _de ) override;
	void paintEvent( QPaintEvent * _pe ) override;

private:
	void modelChanged() override;

	VestigeInstrument * m_vi;

	int lastPosInMenu;

	PixmapButton * m_openPluginButton;
	PixmapButton * m_openPresetButton;
	QPushButton* m_rolLPresetButton;
	QPushButton* m_rolRPresetButton;
	QPushButton * m_selPresetButton;
	QPushButton * m_toggleGUIButton;
	QPushButton * m_routingButton;
	PixmapButton * m_savePresetButton;
};


} // namespace gui

} // namespace mxm

#endif
