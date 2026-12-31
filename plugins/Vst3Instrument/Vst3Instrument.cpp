/*
 * Vst3Instrument.cpp - class for handling native VST3 instrument plugins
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

#include "Vst3Instrument.h"

#include <cstring>

#include <QByteArray>
#include <QDebug>
#include <QFile>
#include <QFileInfo>
#include <QtEndian>

#include "AudioEngine.h"
#include "Engine.h"
#include "InstrumentPlayHandle.h"
#include "InstrumentTrack.h"
#include "Vst3InstrumentView.h"
#include "Vst3Manager.h"
#include "Vst3SubPluginFeatures.h"

#include "embed.h"
#include "plugin_export.h"

namespace mxm
{

namespace
{

bool readVstPresetCompChunk(const QString& filePath, QByteArray& outComp)
{
	constexpr qint64 kHeaderSize = 48;
	constexpr qint64 kChunkEntrySize = 20;
	constexpr qint32 kMaxChunkEntries = 256;
	constexpr qint64 kMaxCompChunkSize = 64 * 1024 * 1024;

	QFile file(filePath);
	if (!file.open(QIODevice::ReadOnly))
	{
		return false;
	}

	const qint64 fileSize = file.size();
	if (fileSize < kHeaderSize)
	{
		return false;
	}

	const QByteArray header = file.read(kHeaderSize);
	if (header.size() != kHeaderSize || std::memcmp(header.constData(), "VST3", 4) != 0)
	{
		return false;
	}

	const qint32 version = qFromLittleEndian<qint32>(
		reinterpret_cast<const uchar*>(header.constData() + 4));
	const qint64 chunkListOffset = qFromLittleEndian<qint64>(
		reinterpret_cast<const uchar*>(header.constData() + 40));

	if (version < 0 || chunkListOffset < kHeaderSize || chunkListOffset > fileSize - 8)
	{
		return false;
	}

	if (!file.seek(chunkListOffset))
	{
		return false;
	}

	const QByteArray listHeader = file.read(8);
	if (listHeader.size() != 8 || std::memcmp(listHeader.constData(), "List", 4) != 0)
	{
		return false;
	}

	const qint32 entryCount = qFromLittleEndian<qint32>(
		reinterpret_cast<const uchar*>(listHeader.constData() + 4));
	if (entryCount <= 0 || entryCount > kMaxChunkEntries)
	{
		return false;
	}

	const qint64 tableBytes = static_cast<qint64>(entryCount) * kChunkEntrySize;
	if (chunkListOffset + 8 > fileSize - tableBytes)
	{
		return false;
	}

	const QByteArray entries = file.read(tableBytes);
	if (entries.size() != tableBytes)
	{
		return false;
	}

	for (qint32 i = 0; i < entryCount; ++i)
	{
		const char* entry = entries.constData() + static_cast<qsizetype>(i) * kChunkEntrySize;
		if (std::memcmp(entry, "Comp", 4) != 0)
		{
			continue;
		}

		const qint64 offset = qFromLittleEndian<qint64>(
			reinterpret_cast<const uchar*>(entry + 4));
		const qint64 size = qFromLittleEndian<qint64>(
			reinterpret_cast<const uchar*>(entry + 12));

		if (offset < kHeaderSize || size <= 0 || size > kMaxCompChunkSize || offset > fileSize - size)
		{
			return false;
		}

		if (!file.seek(offset))
		{
			return false;
		}

		outComp = file.read(size);
		return outComp.size() == size;
	}

	return false;
}

//! Extracts the opaque plugin state chunk from a VST2 `.fxp` program chunk (`CcnK`/`FPCh`).
bool readFxpProgramChunk(const QString& filePath, QByteArray& outChunk)
{
	constexpr qint64 kFxpHeaderSize = 60;
	constexpr qint64 kMaxChunkSize = 64 * 1024 * 1024;

	QFile file(filePath);
	if (!file.open(QIODevice::ReadOnly))
	{
		return false;
	}

	const qint64 fileSize = file.size();
	if (fileSize <= kFxpHeaderSize)
	{
		return false;
	}

	const QByteArray header = file.read(kFxpHeaderSize);
	if (header.size() != kFxpHeaderSize
		|| std::memcmp(header.constData(), "CcnK", 4) != 0
		|| std::memcmp(header.constData() + 8, "FPCh", 4) != 0)
	{
		return false;
	}

	const quint32 version = qFromBigEndian<quint32>(
		reinterpret_cast<const uchar*>(header.constData() + 12));
	const quint32 chunkSize = qFromBigEndian<quint32>(
		reinterpret_cast<const uchar*>(header.constData() + 56));
	if (version < 1 || chunkSize == 0
		|| static_cast<qint64>(chunkSize) > kMaxChunkSize
		|| static_cast<qint64>(chunkSize) > fileSize - kFxpHeaderSize)
	{
		return false;
	}

	outChunk = file.read(static_cast<qint64>(chunkSize));
	return outChunk.size() == static_cast<qsizetype>(chunkSize);
}

} // namespace

extern "C"
{

Plugin::Descriptor PLUGIN_EXPORT vst3instrument_plugin_descriptor =
{
	MXM_STRINGIFY(PLUGIN_NAME),
	"VST3",
	QT_TRANSLATE_NOOP("PluginBrowser", "plugin for using native VST3 instruments inside MXM."),
	"Randolph Nimmer <dolf/at/dolfsdomain.com>",
	0x0100,
	Plugin::Type::Instrument,
	new PluginPixmapLoader("logo"),
	nullptr,
	new Vst3SubPluginFeatures(Plugin::Type::Instrument)
};

} // extern "C"


Vst3Instrument::Vst3Instrument(InstrumentTrack* instrumentTrack,
	const Descriptor::SubPluginFeatures::Key* key)
	: Instrument(instrumentTrack, &vst3instrument_plugin_descriptor, key,
		Flag::IsSingleStreamed | Flag::IsMidiBased)
{
	bool loaded = false;

	const auto* descriptor = Vst3SubPluginFeatures::getDescriptor(*key);
	if (descriptor)
	{
		auto plugin = Vst3Manager::instance().createPlugin(*descriptor);
		if (plugin)
		{
			m_bridge = std::make_unique<MxmPluginBridge>(this, std::move(plugin));
			m_bridge->init();
			loaded = m_bridge->isValid();
			setDisplayName(descriptor->name);
		}
	}

	if (!loaded)
	{
		collectErrorForUI(tr("The VST3 instrument could not be loaded."));
	}

	updateBridgeOutputBus();

	auto iph = new InstrumentPlayHandle(this, instrumentTrack);
	Engine::audioEngine()->addPlayHandle(iph);
}

Vst3Instrument::~Vst3Instrument()
{
	clearPluginBusRoutes();
	Engine::audioEngine()->removePlayHandlesOfTypes(instrumentTrack(),
		PlayHandle::Type::NotePlayHandle | PlayHandle::Type::InstrumentPlayHandle);
}

bool Vst3Instrument::handleMidiEvent(const MidiEvent& event, const TimePos& time, f_cnt_t offset)
{
	Q_UNUSED(time)
	if (m_bridge)
	{
		m_bridge->handleMidiEvent(event, offset);
	}
	return true;
}

void Vst3Instrument::saveSettings(QDomDocument& doc, QDomElement& that)
{
	if (m_bridge)
	{
		m_bridge->saveSettings(doc, that);
	}
	savePluginBusRoutes(doc, that);
}

void Vst3Instrument::loadSettings(const QDomElement& that)
{
	if (m_bridge)
	{
		m_bridge->loadSettings(that);
	}
	loadPluginBusRoutes(that);
}

void Vst3Instrument::loadFile(const QString& _file)
{
	const bool isVstPreset = _file.endsWith(QLatin1String(".vstpreset"), Qt::CaseInsensitive);
	const bool isFxp = _file.endsWith(QLatin1String(".fxp"), Qt::CaseInsensitive);
	const bool isH2p = _file.endsWith(QLatin1String(".h2p"), Qt::CaseInsensitive);
	if (!isVstPreset && !isFxp && !isH2p)
	{
		return;
	}

	if (!m_bridge || !m_bridge->plugin() || !m_bridge->isValid())
	{
		qWarning() << "Vst3Instrument::loadFile: plugin bridge not ready for" << _file;
		return;
	}

	QByteArray stateBytes;
	if (isVstPreset)
	{
		if (!readVstPresetCompChunk(_file, stateBytes))
		{
			qWarning() << "Vst3Instrument::loadFile: invalid or missing Comp chunk in" << _file;
			return;
		}
	}
	else if (isFxp)
	{
		if (!readFxpProgramChunk(_file, stateBytes))
		{
			qWarning() << "Vst3Instrument::loadFile: invalid or unsupported FXP chunk in" << _file;
			return;
		}
	}
	else
	{
		constexpr qint64 kMaxH2pSize = 16 * 1024 * 1024;
		QFile h2pFile(_file);
		if (!h2pFile.open(QIODevice::ReadOnly) || h2pFile.size() <= 0 || h2pFile.size() > kMaxH2pSize)
		{
			qWarning() << "Vst3Instrument::loadFile: invalid or unreadable h2p preset" << _file;
			return;
		}
		stateBytes = h2pFile.readAll();
		if (!stateBytes.startsWith("#pgm="))
		{
			const QByteArray header = QByteArrayLiteral("#pgm=")
				+ QFileInfo(_file).fileName().toUtf8() + '\n';
			stateBytes.prepend(header);
		}
	}

	if (!m_bridge->plugin()->loadState(stateBytes))
	{
		qWarning() << "Vst3Instrument::loadFile: plugin rejected preset state from" << _file;
		return;
	}

	m_bridge->syncGuiThread();
}

auto Vst3Instrument::pluginBridge() -> MxmPluginBridge*
{
	return m_bridge.get();
}

auto Vst3Instrument::pluginBridge() const -> const MxmPluginBridge*
{
	return m_bridge.get();
}

QString Vst3Instrument::nodeName() const
{
	return "vst3instrument";
}

gui::PluginView* Vst3Instrument::instantiateView(QWidget* parent)
{
	return new gui::Vst3InstrumentView(this, parent);
}

extern "C"
{

PLUGIN_EXPORT Plugin* mxm_plugin_main(Model* parent, void* data)
{
	return new Vst3Instrument(static_cast<InstrumentTrack*>(parent),
		static_cast<const Plugin::Descriptor::SubPluginFeatures::Key*>(data));
}

} // extern "C"

} // namespace mxm
