/*
 * VstPlugin.h - declaration of VstPlugin class
 *
 * Copyright (c) 2005-2014 Tobias Doerffel <tobydox/at/users.sourceforge.net>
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

#ifndef _VST_PLUGIN_H
#define _VST_PLUGIN_H

#include <QMap>
#include <QPointer>
#include <QSize>
#include <QString>
#include <QTimer>

#include "JournallingObject.h"
#include "RemotePlugin.h"
#include "aeffectx.h"

#include "vstbase_export.h"

namespace mxm
{


class VSTBASE_EXPORT VstPlugin : public RemotePlugin, public JournallingObject
{
	Q_OBJECT
public:
	VstPlugin( const QString & _plugin, bool forceHeadless = false,
		bool connectHostSignals = true );
	~VstPlugin() override;

	void tryLoad( const QString &remoteVstPluginExecutable );

	bool processMessage( const message & _m ) override;

	inline bool hasEditor() const
	{
		return m_pluginWindowID != 0;
	}

	inline int pluginFlags() const
	{
		return m_pluginFlags;
	}

	inline bool isSynth() const
	{
		return ( m_pluginFlags & effFlagsIsSynth ) != 0;
	}

	inline bool hasEditorFlag() const
	{
		return ( m_pluginFlags & effFlagsHasEditor ) != 0;
	}

	QSize editorSize() const
	{
		return m_pluginGeometry;
	}

	inline const QString & name() const
	{
		return m_name;
	}

	inline int version() const
	{
		return m_version;
	}

	inline int latencySamples() const
	{
		return m_latencySamples;
	}
	
	inline const QString & vendorString() const
	{
		return m_vendorString;
	}

	inline const QString & productString() const
	{
		return m_productString;
	}

	inline const QString& currentProgramName() const
	{
		return m_currentProgramName;
	}

	inline const QString& allProgramNames() const
	{
		return m_allProgramNames;
	}

	const std::vector<QString>& allParameterLabels() const
	{
		return m_allParameterLabels;
	}

	int currentProgram();

	const QMap<QString, QString> & parameterDump();
	void setParameterDump( const QMap<QString, QString> & _pdump );

	void loadSettings( const QDomElement & _this ) override;
	void saveSettings( QDomDocument & _doc, QDomElement & _this ) override;

	QString nodeName() const override
	{
		return "vstplugin";
	}

signals:
	void latencyChanged( int samples );
	void editorGeometryChanged( const QSize& size );

public slots:
	void setTempo( mxm::bpm_t _bpm );
	void updateSampleRate();
	void openPreset();
	void setProgram( int index );
	void rotateProgram( int offset );
	void loadProgramNames();
	void loadParameterLabels();
	void savePreset();
	void setParam( int i, float f );
	void idleUpdate();

	void showUI() override;
	void hideUI() override;
	void toggleUI() override;

private:
	void loadChunk( const QByteArray & _chunk );
	QByteArray saveChunk();

	QString m_plugin;
	int m_pluginWindowID;
	QSize m_pluginGeometry;
	const bool m_headless;
	int m_pluginFlags = 0;

	QString m_name;
	int m_version;
	QString m_vendorString;
	QString m_productString;
	QString m_currentProgramName;
	QString m_allProgramNames;
	std::vector<QString> m_allParameterLabels;

	QString p_name;

	QMap<QString, QString> m_parameterDump;

	int m_currentProgram;
	int m_latencySamples = 0;

	QString m_cachedChunkBase64;
	QMap<QString, QString> m_cachedParamDump;
	int m_cachedProgram = 0;
	bool m_stateCacheDirty = true;

	QTimer m_idleTimer;

} ;

} // namespace mxm

#endif
