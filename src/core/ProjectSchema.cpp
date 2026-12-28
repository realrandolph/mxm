/*
 * ProjectSchema.cpp - authoritative .mmp project schema registry, validator and exporter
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

#include "ProjectSchema.h"

#include <QCoreApplication>
#include <QDir>
#include <QDomAttr>
#include <QDomElement>
#include <QDomNamedNodeMap>
#include <QDomNode>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QTextStream>
#include <algorithm>
#include <map>

#include "ProjectFormatVersion.h"

namespace mxm
{

namespace
{

QString attrTypeToString(SchemaAttrType type)
{
	switch (type)
	{
		case SchemaAttrType::String: return QStringLiteral("string");
		case SchemaAttrType::Integer: return QStringLiteral("integer");
		case SchemaAttrType::Float: return QStringLiteral("float");
		case SchemaAttrType::Bool: return QStringLiteral("bool");
		case SchemaAttrType::Enum: return QStringLiteral("enum");
		case SchemaAttrType::Path: return QStringLiteral("path");
		case SchemaAttrType::Base64: return QStringLiteral("base64");
		case SchemaAttrType::Color: return QStringLiteral("color");
	}
	return QStringLiteral("string");
}

bool isValidBool(const QString& value)
{
	return value == QStringLiteral("0") || value == QStringLiteral("1")
		|| value.compare(QStringLiteral("true"), Qt::CaseInsensitive) == 0
		|| value.compare(QStringLiteral("false"), Qt::CaseInsensitive) == 0;
}

bool isValidColor(const QString& value)
{
	static const QRegularExpression hexPattern(
		QStringLiteral("^#([0-9A-Fa-f]{3}|[0-9A-Fa-f]{6}|[0-9A-Fa-f]{8})$"));
	return hexPattern.match(value).hasMatch();
}

SchemaAttributeSpec attr(
	const char* name,
	SchemaAttrType type,
	bool required = false,
	const char* defaultValue = "",
	QStringList enumValues = {},
	const char* description = "",
	bool isAssetRef = false,
	bool isPluginBinaryRef = false)
{
	return SchemaAttributeSpec{
		QString::fromLatin1(name),
		type,
		required,
		QString::fromLatin1(defaultValue),
		std::move(enumValues),
		isAssetRef,
		isPluginBinaryRef,
		QString::fromLatin1(description)
	};
}

SchemaChildSpec child(const char* elementName, int minOccurs = 0, int maxOccurs = -1)
{
	return SchemaChildSpec{ QString::fromLatin1(elementName), minOccurs, maxOccurs };
}

QStringList dataFileTypeList()
{
	QStringList out;
	const auto& types = ProjectSchema::supportedDataFileTypes();
	out.reserve(static_cast<qsizetype>(types.size()));
	for (const auto& t : types)
	{
		out.push_back(t);
	}
	return out;
}

std::vector<SchemaElementSpec> buildElements()
{
	const QStringList dataTypes = dataFileTypeList();
	const QStringList trackTypes = {
		QStringLiteral("0"), // InstrumentTrack
		QStringLiteral("1"), // PatternTrack
		QStringLiteral("2"), // SampleTrack
		QStringLiteral("3"), // EventTrack
		QStringLiteral("4"), // VideoTrack
		QStringLiteral("5"), // AutomationTrack
		QStringLiteral("6"), // HiddenAutomationTrack
	};
	const QStringList trackContainerTypes = {
		QStringLiteral("song"),
		QStringLiteral("patternstore"),
		QStringLiteral("bbtrackcontainer"),
	};
	const QStringList automationProgTypes = {
		QStringLiteral("0"), // Discrete
		QStringLiteral("1"), // Linear
		QStringLiteral("2"), // CubicHermite
	};
	const QStringList noteTypes = {
		QStringLiteral("0"), // Regular
		QStringLiteral("1"), // Step
	};
	const QStringList controllerTypes = {
		QStringLiteral("0"), // Dummy
		QStringLiteral("1"), // Lfo
		QStringLiteral("2"), // Midi
		QStringLiteral("3"), // Peak
	};

	auto envelopeAttrs = std::vector<SchemaAttributeSpec>{
		attr("pdel", SchemaAttrType::Float, false, "0", {}, "Predelay time"),
		attr("att", SchemaAttrType::Float, false, "0", {}, "Attack time"),
		attr("hold", SchemaAttrType::Float, false, "0.5", {}, "Hold time"),
		attr("dec", SchemaAttrType::Float, false, "0.5", {}, "Decay time"),
		attr("sustain", SchemaAttrType::Float, false, "0.5", {}, "Sustain level"),
		attr("rel", SchemaAttrType::Float, false, "0.1", {}, "Release time"),
		attr("amt", SchemaAttrType::Float, false, "0", {}, "Envelope modulation amount"),
		attr("lshp", SchemaAttrType::Integer, false, "0", {}, "LFO waveform shape"),
		attr("lpdel", SchemaAttrType::Float, false, "0", {}, "LFO predelay"),
		attr("latt", SchemaAttrType::Float, false, "0", {}, "LFO attack"),
		attr("lspd", SchemaAttrType::Float, false, "0.1", {}, "LFO speed"),
		attr("lamt", SchemaAttrType::Float, false, "0", {}, "LFO amount"),
		attr("x100", SchemaAttrType::Bool, false, "0", {}, "LFO speed x100 multiplier"),
		attr("ctlenvamt", SchemaAttrType::Float, false, "0", {}, "Controller envelope amount"),
		attr("userwavefile", SchemaAttrType::Path, false, "", {}, "User LFO waveform audio file", true, false),
	};

	auto opaquePlugin = [](const char* name, const char* description)
	{
		return SchemaElementSpec{
			QString::fromLatin1(name),
			QStringLiteral("plugin_opaque"),
			QString::fromLatin1(description),
			{},
			{},
			{},
			true,
			true,
			true
		};
	};

	return {
		{
			QStringLiteral("lmms-project"),
			QStringLiteral("document"),
			QStringLiteral("Root element for MXM project and data XML documents."),
			{
				attr("version", SchemaAttrType::Integer, true, "", {}, "Numeric project format version"),
				attr("type", SchemaAttrType::Enum, true, "song", dataTypes, "DataFile document type"),
				attr("creator", SchemaAttrType::String, false, "MXM", {}, "Creating application name"),
				attr("creatorversion", SchemaAttrType::String, false, "", {}, "Creating application version"),
				attr("creatorplatform", SchemaAttrType::String, false, "", {}, "OS kernel type"),
				attr("creatorplatformtype", SchemaAttrType::String, false, "", {}, "OS product type"),
			},
			{
				child("head", 1, 1),
				child("song", 0, 1),
			},
			{ QStringLiteral("type") },
			true,
			true,
			false
		},
		{
			QStringLiteral("head"),
			QStringLiteral("metadata"),
			QStringLiteral("Global song header metadata and transport defaults."),
			{
				attr("bpm", SchemaAttrType::Float, false, "140", {}, "Project tempo in beats per minute"),
				attr("timesig_numerator", SchemaAttrType::Integer, false, "4", {}, "Time signature numerator"),
				attr("timesig_denominator", SchemaAttrType::Integer, false, "4", {}, "Time signature denominator"),
				attr("mastervol", SchemaAttrType::Float, false, "100", {}, "Master volume percentage"),
				attr("masterpitch", SchemaAttrType::Integer, false, "0", {}, "Master pitch offset in semitones"),
			},
			{},
			{},
			true,
			true,
			false
		},
		{
			QStringLiteral("song"),
			QStringLiteral("structure"),
			QStringLiteral("Top-level song content container."),
			{},
			{
				child("trackcontainer", 0, 1),
				child("mixer", 0, 1),
				child("controllers", 0, 1),
				child("scales", 0, 1),
				child("keymaps", 0, 1),
				child("timeline", 0, 1),
				child("projectnotes", 0, 1),
				child("ControllerRackView", 0, 1),
				child("pianoroll", 0, 1),
				child("automationeditor", 0, 1),
				child("workspacelayoutpreset", 0, 1),
				child("workspacelayoutcurrent", 0, 1),
			},
			{},
			true,
			true,
			false
		},
		{
			QStringLiteral("trackcontainer"),
			QStringLiteral("structure"),
			QStringLiteral("Container for tracks and optional organizational folders/groups."),
			{
				attr("type", SchemaAttrType::Enum, false, "song", trackContainerTypes, "Container role"),
				attr("visible", SchemaAttrType::Bool, false, "1", {}, "Window visibility state"),
				attr("x", SchemaAttrType::Integer, false, "0", {}, "Window X coordinate"),
				attr("y", SchemaAttrType::Integer, false, "0", {}, "Window Y coordinate"),
				attr("width", SchemaAttrType::Integer, false, "600", {}, "Window width"),
				attr("height", SchemaAttrType::Integer, false, "300", {}, "Window height"),
				attr("maximized", SchemaAttrType::Bool, false, "0", {}, "Window maximized state"),
				attr("minimized", SchemaAttrType::Bool, false, "0", {}, "Window minimized state"),
			},
			{
				child("folders", 0, 1),
				child("groups", 0, 1),
				child("track", 0, -1),
			},
			{ QStringLiteral("type") },
			true,
			true,
			false
		},
		{
			QStringLiteral("folders"),
			QStringLiteral("organization"),
			QStringLiteral("Legacy organizational track folders (read-compat; imported as track groups)."),
			{},
			{ child("folder", 0, -1) },
			{},
			true,
			false,
			false
		},
		{
			QStringLiteral("folder"),
			QStringLiteral("organization"),
			QStringLiteral("Legacy collapsible track folder definition (read-compat)."),
			{
				attr("id", SchemaAttrType::String, true, "", {}, "Unique folder identifier"),
				attr("name", SchemaAttrType::String, false, "Folder", {}, "Display name"),
				attr("parent", SchemaAttrType::String, false, "", {}, "Optional parent folder identifier"),
				attr("collapsed", SchemaAttrType::Bool, false, "0", {}, "Whether the folder is collapsed"),
				attr("muted", SchemaAttrType::Bool, false, "0", {}, "Folder mute flag"),
				attr("solo", SchemaAttrType::Bool, false, "0", {}, "Folder solo flag"),
				attr("color", SchemaAttrType::Color, false, "", {}, "Optional folder color (#RRGGBB)"),
			},
			{},
			{ QStringLiteral("id") },
			true,
			false,
			false
		},
		{
			QStringLiteral("groups"),
			QStringLiteral("organization"),
			QStringLiteral("Organizational track groups (independent of audio mixer buses)."),
			{},
			{ child("group", 0, -1) },
			{},
			true,
			false,
			false
		},
		{
			QStringLiteral("group"),
			QStringLiteral("organization"),
			QStringLiteral("Single collapsible, nestable track group definition."),
			{
				attr("id", SchemaAttrType::String, true, "", {}, "Unique group identifier"),
				attr("name", SchemaAttrType::String, false, "Group", {}, "Display name"),
				attr("parent", SchemaAttrType::String, false, "", {}, "Optional parent group identifier"),
				attr("collapsed", SchemaAttrType::Bool, false, "0", {}, "Whether the group is collapsed"),
				attr("muted", SchemaAttrType::Bool, false, "0", {}, "Group mute flag"),
				attr("solo", SchemaAttrType::Bool, false, "0", {}, "Group solo flag"),
				attr("color", SchemaAttrType::Color, false, "", {}, "Optional group color (#RRGGBB)"),
			},
			{},
			{ QStringLiteral("id") },
			true,
			false,
			false
		},
		{
			QStringLiteral("track"),
			QStringLiteral("track"),
			QStringLiteral("Base track wrapper containing track-specific settings and clips."),
			{
				attr("type", SchemaAttrType::Enum, true, "0", trackTypes, "Track type discriminator"),
				attr("name", SchemaAttrType::String, false, "", {}, "Track display name"),
				attr("muted", SchemaAttrType::Bool, false, "0", {}, "Track mute flag"),
				attr("solo", SchemaAttrType::Bool, false, "0", {}, "Track solo flag"),
				attr("mutedBeforeSolo", SchemaAttrType::Bool, false, "0", {}, "Saved mute state prior to solo"),
				attr("trackheight", SchemaAttrType::Integer, false, "32", {}, "Track row height in pixels"),
				attr("color", SchemaAttrType::Color, false, "", {}, "Optional track color (#RRGGBB)"),
				attr("folderId", SchemaAttrType::String, false, "", {}, "Deprecated legacy folder id (read-compat; mapped to groupId)"),
				attr("groupId", SchemaAttrType::String, false, "", {}, "Optional enclosing organizational track group id"),
				attr("muteGroup", SchemaAttrType::Integer, false, "0", {}, "Exclusive choke mute group (1-16, 0=none)"),
			},
			{
				child("instrumenttrack", 0, 1),
				child("sampletrack", 0, 1),
				child("patterntrack", 0, 1),
				child("automationtrack", 0, 1),
				child("midiclip", 0, -1),
				child("sampleclip", 0, -1),
				child("patternclip", 0, -1),
				child("automationclip", 0, -1),
			},
			{ QStringLiteral("type"), QStringLiteral("name") },
			true,
			true,
			false
		},
		{
			QStringLiteral("instrumenttrack"),
			QStringLiteral("track"),
			QStringLiteral("Instrument track audio bus, pitch, MIDI, and instrument plugin settings."),
			{
				attr("vol", SchemaAttrType::Float, false, "100", {}, "Track volume percentage"),
				attr("pan", SchemaAttrType::Float, false, "0", {}, "Horizontal stereo pan [-100, 100]"),
				attr("pan_y", SchemaAttrType::Float, false, "0", {}, "Surround front/back pan [-100, 100]"),
				attr("pan_z", SchemaAttrType::Float, false, "0", {}, "Surround elevation height pan [0, 100]"),
				attr("lfe", SchemaAttrType::Float, false, "0", {}, "Independent LFE send [0, 100]"),
				attr("mixch", SchemaAttrType::Integer, false, "0", {}, "Target mixer channel index"),
				attr("channel_layout", SchemaAttrType::String, false, "stereo", {}, "Audio channel layout identifier"),
				attr("pitch", SchemaAttrType::Integer, false, "0", {}, "Pitch offset in cents"),
				attr("pitchrange", SchemaAttrType::Integer, false, "1", {}, "Pitch bend range in semitones"),
				attr("basenote", SchemaAttrType::Integer, false, "57", {}, "Base MIDI note key"),
				attr("firstkey", SchemaAttrType::Integer, false, "0", {}, "Lowest playable MIDI key"),
				attr("lastkey", SchemaAttrType::Integer, false, "127", {}, "Highest playable MIDI key"),
				attr("usemasterpitch", SchemaAttrType::Bool, false, "1", {}, "Apply song master pitch offset"),
				attr("enablecc", SchemaAttrType::Bool, false, "0", {}, "Enable MIDI CC automation"),
			},
			{
				child("instrument", 0, 1),
				child("eldata", 0, 1),
				child("midiport", 0, 1),
				child("fxchain", 0, 1),
			},
			{},
			true,
			true,
			false
		},
		{
			QStringLiteral("sampletrack"),
			QStringLiteral("track"),
			QStringLiteral("Audio sample track bus and recording configuration."),
			{
				attr("vol", SchemaAttrType::Float, false, "100", {}, "Track volume percentage"),
				attr("pan", SchemaAttrType::Float, false, "0", {}, "Horizontal stereo pan [-100, 100]"),
				attr("pan_y", SchemaAttrType::Float, false, "0", {}, "Surround front/back pan [-100, 100]"),
				attr("pan_z", SchemaAttrType::Float, false, "0", {}, "Surround elevation height pan [0, 100]"),
				attr("lfe", SchemaAttrType::Float, false, "0", {}, "Independent LFE send [0, 100]"),
				attr("mixch", SchemaAttrType::Integer, false, "0", {}, "Target mixer channel index"),
				attr("channel_layout", SchemaAttrType::String, false, "stereo", {}, "Audio channel layout identifier"),
				attr("input_source", SchemaAttrType::String, false, "", {}, "Audio input source identifier"),
				attr("recordchannel", SchemaAttrType::Integer, false, "0", {}, "Recording input channel"),
				attr("inputmonitor", SchemaAttrType::Bool, false, "0", {}, "Live input monitoring enabled"),
			},
			{
				child("fxchain", 0, 1),
			},
			{},
			true,
			true,
			false
		},
		{
			QStringLiteral("patterntrack"),
			QStringLiteral("track"),
			QStringLiteral("Pattern track referencing the pattern store."),
			{
				attr("sourcepattern", SchemaAttrType::Integer, false, "", {}, "Source pattern index during cloning"),
			},
			{
				child("trackcontainer", 0, 1),
			},
			{},
			true,
			true,
			false
		},
		{
			QStringLiteral("automationtrack"),
			QStringLiteral("track"),
			QStringLiteral("Automation lane track container."),
			{},
			{},
			{},
			true,
			true,
			false
		},
		{
			QStringLiteral("midiclip"),
			QStringLiteral("clip"),
			QStringLiteral("MIDI/piano-roll clip containing notes."),
			{
				attr("type", SchemaAttrType::Integer, false, "1", {}, "Clip type"),
				attr("name", SchemaAttrType::String, false, "", {}, "Clip name"),
				attr("pos", SchemaAttrType::Integer, false, "0", {}, "Start position in ticks"),
				attr("len", SchemaAttrType::Integer, false, "192", {}, "Clip length in ticks"),
				attr("off", SchemaAttrType::Integer, false, "0", {}, "Start time offset in ticks"),
				attr("steps", SchemaAttrType::Integer, false, "16", {}, "Step count for step sequencer"),
				attr("muted", SchemaAttrType::Bool, false, "0", {}, "Clip mute flag"),
				attr("autoresize", SchemaAttrType::Bool, false, "1", {}, "Auto-resize clip to fit notes"),
				attr("color", SchemaAttrType::Color, false, "", {}, "Optional clip color"),
			},
			{ child("note", 0, -1) },
			{ QStringLiteral("pos"), QStringLiteral("name") },
			true,
			true,
			false
		},
		{
			QStringLiteral("sampleclip"),
			QStringLiteral("clip"),
			QStringLiteral("Audio sample clip on a sample track."),
			{
				attr("pos", SchemaAttrType::Integer, false, "0", {}, "Start position in ticks"),
				attr("len", SchemaAttrType::Integer, false, "0", {}, "Clip length in ticks"),
				attr("off", SchemaAttrType::Integer, false, "0", {}, "Start time offset in ticks"),
				attr("muted", SchemaAttrType::Bool, false, "0", {}, "Clip mute flag"),
				attr("autoresize", SchemaAttrType::Bool, false, "1", {}, "Auto-resize clip flag"),
				attr("src", SchemaAttrType::Path, false, "", {}, "Audio file path reference", true, false),
				attr("data", SchemaAttrType::Base64, false, "", {}, "Inline base64-encoded sample audio"),
				attr("sample_rate", SchemaAttrType::Integer, false, "44100", {}, "Sample rate in Hz"),
				attr("channels", SchemaAttrType::Integer, false, "2", {}, "Number of audio channels"),
				attr("channel_layout", SchemaAttrType::String, false, "stereo", {}, "Audio channel layout identifier"),
				attr("color", SchemaAttrType::Color, false, "", {}, "Optional clip color"),
				attr("reversed", SchemaAttrType::Bool, false, "0", {}, "Reverse playback flag"),
			},
			{},
			{ QStringLiteral("pos"), QStringLiteral("src") },
			true,
			false,
			false
		},
		{
			QStringLiteral("patternclip"),
			QStringLiteral("clip"),
			QStringLiteral("Pattern clip placement referencing a pattern track."),
			{
				attr("name", SchemaAttrType::String, false, "", {}, "Clip name"),
				attr("pos", SchemaAttrType::Integer, false, "0", {}, "Start position in ticks"),
				attr("len", SchemaAttrType::Integer, false, "192", {}, "Clip length in ticks"),
				attr("off", SchemaAttrType::Integer, false, "0", {}, "Start time offset in ticks"),
				attr("muted", SchemaAttrType::Bool, false, "0", {}, "Clip mute flag"),
				attr("autoresize", SchemaAttrType::Bool, false, "1", {}, "Auto-resize clip flag"),
				attr("color", SchemaAttrType::Color, false, "", {}, "Optional clip color"),
			},
			{},
			{ QStringLiteral("pos"), QStringLiteral("name") },
			true,
			false,
			false
		},
		{
			QStringLiteral("automationclip"),
			QStringLiteral("clip"),
			QStringLiteral("Automation curve clip with timed nodes and target object references."),
			{
				attr("pos", SchemaAttrType::Integer, false, "0", {}, "Start position in ticks"),
				attr("len", SchemaAttrType::Integer, false, "192", {}, "Clip length in ticks"),
				attr("off", SchemaAttrType::Integer, false, "0", {}, "Start time offset in ticks"),
				attr("name", SchemaAttrType::String, false, "", {}, "Clip name"),
				attr("prog", SchemaAttrType::Enum, false, "1", automationProgTypes, "Progression interpolation mode"),
				attr("tens", SchemaAttrType::Float, false, "1", {}, "Curve tension"),
				attr("mute", SchemaAttrType::Bool, false, "0", {}, "Clip mute flag"),
				attr("autoresize", SchemaAttrType::Bool, false, "1", {}, "Auto-resize clip flag"),
				attr("color", SchemaAttrType::Color, false, "", {}, "Optional clip color"),
			},
			{
				child("time", 0, -1),
			},
			{ QStringLiteral("pos"), QStringLiteral("name") },
			true,
			true,
			false
		},
		{
			QStringLiteral("note"),
			QStringLiteral("musical"),
			QStringLiteral("Single MIDI note event inside a midiclip."),
			{
				attr("key", SchemaAttrType::Integer, true, "57", {}, "MIDI note number"),
				attr("vol", SchemaAttrType::Integer, false, "100", {}, "Note velocity/volume"),
				attr("pan", SchemaAttrType::Integer, false, "0", {}, "Note panning"),
				attr("len", SchemaAttrType::Integer, false, "48", {}, "Note length in ticks"),
				attr("pos", SchemaAttrType::Integer, false, "0", {}, "Note position in ticks"),
				attr("type", SchemaAttrType::Enum, false, "0", noteTypes, "Note type (regular or step)"),
				attr("midichan", SchemaAttrType::Integer, false, "", {}, "Optional MIDI channel override"),
			},
			{},
			{ QStringLiteral("pos"), QStringLiteral("key") },
			true,
			true,
			false
		},
		{
			QStringLiteral("time"),
			QStringLiteral("automation"),
			QStringLiteral("Single automation keyframe node inside an automationclip."),
			{
				attr("pos", SchemaAttrType::Integer, true, "0", {}, "Node position in ticks"),
				attr("value", SchemaAttrType::Float, true, "0", {}, "Incoming value"),
				attr("outValue", SchemaAttrType::Float, false, "0", {}, "Outgoing value"),
				attr("inTan", SchemaAttrType::Float, false, "0", {}, "Incoming tangent"),
				attr("outTan", SchemaAttrType::Float, false, "0", {}, "Outgoing tangent"),
				attr("lockedTan", SchemaAttrType::Bool, false, "0", {}, "Locked tangent flag"),
			},
			{},
			{ QStringLiteral("pos") },
			true,
			false,
			false
		},
		{
			QStringLiteral("mixer"),
			QStringLiteral("mixer"),
			QStringLiteral("Audio mixer containing channels, routing sends, and effect chains."),
			{
				attr("visible", SchemaAttrType::Bool, false, "1", {}, "Window visibility"),
				attr("x", SchemaAttrType::Integer, false, "0", {}, "Window X coordinate"),
				attr("y", SchemaAttrType::Integer, false, "0", {}, "Window Y coordinate"),
				attr("width", SchemaAttrType::Integer, false, "500", {}, "Window width"),
				attr("height", SchemaAttrType::Integer, false, "300", {}, "Window height"),
			},
			{ child("mixerchannel", 0, -1) },
			{},
			true,
			true,
			false
		},
		{
			QStringLiteral("mixerchannel"),
			QStringLiteral("mixer"),
			QStringLiteral("Single mixer bus channel with level, mute/solo, layout, FX chain, and sends."),
			{
				attr("num", SchemaAttrType::Integer, true, "0", {}, "Channel index (0 = Master)"),
				attr("name", SchemaAttrType::String, false, "", {}, "Channel display name"),
				attr("volume", SchemaAttrType::Float, false, "1", {}, "Linear gain multiplier"),
				attr("muted", SchemaAttrType::Bool, false, "0", {}, "Channel mute flag"),
				attr("soloed", SchemaAttrType::Bool, false, "0", {}, "Channel solo flag"),
				attr("channel_layout", SchemaAttrType::String, false, "stereo", {}, "Audio channel layout identifier"),
				attr("color", SchemaAttrType::Color, false, "", {}, "Optional channel color"),
			},
			{
				child("fxchain", 0, 1),
				child("send", 0, -1),
			},
			{ QStringLiteral("num") },
			true,
			true,
			false
		},
		{
			QStringLiteral("send"),
			QStringLiteral("mixer"),
			QStringLiteral("Audio send routing from one mixer channel to another."),
			{
				attr("channel", SchemaAttrType::Integer, true, "0", {}, "Destination mixer channel index"),
				attr("amount", SchemaAttrType::Float, false, "1", {}, "Send gain amount"),
			},
			{},
			{ QStringLiteral("channel") },
			true,
			true,
			false
		},
		{
			QStringLiteral("fxchain"),
			QStringLiteral("effects"),
			QStringLiteral("Ordered chain of insert effects."),
			{
				attr("enabled", SchemaAttrType::Bool, false, "1", {}, "Effect chain enabled flag"),
				attr("numofeffects", SchemaAttrType::Integer, false, "0", {}, "Number of effects in chain"),
			},
			{ child("effect", 0, -1) },
			{},
			true,
			true,
			false
		},
		{
			QStringLiteral("effect"),
			QStringLiteral("effects"),
			QStringLiteral("Single audio effect instance within an fxchain."),
			{
				attr("name", SchemaAttrType::String, true, "", {}, "Effect plugin identifier"),
				attr("on", SchemaAttrType::Bool, false, "1", {}, "Effect enabled flag"),
				attr("wet", SchemaAttrType::Float, false, "1", {}, "Wet/dry mix"),
				attr("autoquit", SchemaAttrType::Float, false, "1", {}, "Auto-quit decay threshold"),
				attr("autoquit_numerator", SchemaAttrType::Integer, false, "4", {}, "Auto-quit sync numerator"),
				attr("autoquit_denominator", SchemaAttrType::Integer, false, "4", {}, "Auto-quit sync denominator"),
				attr("autoquit_syncmode", SchemaAttrType::Integer, false, "0", {}, "Auto-quit tempo sync mode"),
				attr("gate", SchemaAttrType::Float, false, "0", {}, "Auto-quit gate threshold"),
			},
			{},
			{ QStringLiteral("name") },
			true,
			true,
			false
		},
		{
			QStringLiteral("controllers"),
			QStringLiteral("modulation"),
			QStringLiteral("Global modulation controller rack."),
			{},
			{
				child("lfocontroller", 0, -1),
				child("peakcontroller", 0, -1),
			},
			{},
			true,
			true,
			false
		},
		{
			QStringLiteral("lfocontroller"),
			QStringLiteral("modulation"),
			QStringLiteral("Global LFO modulation controller."),
			{
				attr("type", SchemaAttrType::Enum, false, "1", controllerTypes, "Controller type"),
				attr("name", SchemaAttrType::String, false, "", {}, "Controller name"),
				attr("base", SchemaAttrType::Float, false, "0.5", {}, "Base offset"),
				attr("speed", SchemaAttrType::Float, false, "2", {}, "LFO speed"),
				attr("amount", SchemaAttrType::Float, false, "1", {}, "Modulation amount"),
				attr("phase", SchemaAttrType::Float, false, "0", {}, "Initial phase"),
				attr("wave", SchemaAttrType::Integer, false, "0", {}, "Waveform index"),
				attr("multiplier", SchemaAttrType::Integer, false, "0", {}, "Speed multiplier index"),
				attr("userwavefile", SchemaAttrType::Path, false, "", {}, "User waveform audio file", true, false),
			},
			{},
			{ QStringLiteral("name") },
			true,
			true,
			false
		},
		{
			QStringLiteral("peakcontroller"),
			QStringLiteral("modulation"),
			QStringLiteral("Peak-following modulation controller linked to an effect."),
			{
				attr("type", SchemaAttrType::Enum, false, "3", controllerTypes, "Controller type"),
				attr("name", SchemaAttrType::String, false, "", {}, "Controller name"),
				attr("effectId", SchemaAttrType::Integer, false, "0", {}, "Linked PeakController effect id"),
			},
			{},
			{ QStringLiteral("name") },
			true,
			true,
			false
		},
		{
			QStringLiteral("scales"),
			QStringLiteral("microtuning"),
			QStringLiteral("Project microtuning scale definitions."),
			{},
			{ child("scale", 0, -1) },
			{},
			true,
			true,
			false
		},
		{
			QStringLiteral("scale"),
			QStringLiteral("microtuning"),
			QStringLiteral("Single Scala-compatible tuning scale."),
			{
				attr("description", SchemaAttrType::String, false, "", {}, "Scale description"),
			},
			{},
			{ QStringLiteral("description") },
			true,
			true,
			false
		},
		{
			QStringLiteral("keymaps"),
			QStringLiteral("microtuning"),
			QStringLiteral("Project microtuning keyboard mappings."),
			{},
			{ child("keymap", 0, -1) },
			{},
			true,
			true,
			false
		},
		{
			QStringLiteral("keymap"),
			QStringLiteral("microtuning"),
			QStringLiteral("Single Scala-compatible keyboard mapping."),
			{
				attr("description", SchemaAttrType::String, false, "", {}, "Keymap description"),
				attr("first_key", SchemaAttrType::Integer, false, "0", {}, "First mapped MIDI key"),
				attr("last_key", SchemaAttrType::Integer, false, "127", {}, "Last mapped MIDI key"),
				attr("middle_key", SchemaAttrType::Integer, false, "60", {}, "Middle reference key"),
				attr("base_key", SchemaAttrType::Integer, false, "69", {}, "Base frequency MIDI key"),
				attr("base_freq", SchemaAttrType::Float, false, "440", {}, "Base reference frequency in Hz"),
			},
			{},
			{ QStringLiteral("description") },
			true,
			true,
			false
		},
		{
			QStringLiteral("timeline"),
			QStringLiteral("transport"),
			QStringLiteral("Loop points and transport stop behavior."),
			{
				attr("lp0pos", SchemaAttrType::Integer, false, "0", {}, "Loop start position in ticks"),
				attr("lp1pos", SchemaAttrType::Integer, false, "192", {}, "Loop end position in ticks"),
				attr("lpstate", SchemaAttrType::Bool, false, "0", {}, "Loop enabled flag"),
				attr("stopbehaviour", SchemaAttrType::Integer, false, "0", {}, "Playback stop behavior enum"),
			},
			{},
			{},
			true,
			false,
			false
		},
		{
			QStringLiteral("projectnotes"),
			QStringLiteral("metadata"),
			QStringLiteral("Rich-text project notes stored inside the song."),
			{
				attr("visible", SchemaAttrType::Bool, false, "0", {}, "Window visibility"),
				attr("x", SchemaAttrType::Integer, false, "0", {}, "Window X coordinate"),
				attr("y", SchemaAttrType::Integer, false, "0", {}, "Window Y coordinate"),
				attr("width", SchemaAttrType::Integer, false, "400", {}, "Window width"),
				attr("height", SchemaAttrType::Integer, false, "300", {}, "Window height"),
			},
			{},
			{},
			true,
			true,
			false
		},
		{
			QStringLiteral("eldata"),
			QStringLiteral("soundshaping"),
			QStringLiteral("Instrument filter and envelope/LFO container."),
			{
				attr("ftype", SchemaAttrType::Integer, false, "0", {}, "Filter type"),
				attr("fcut", SchemaAttrType::Float, false, "14000", {}, "Filter cutoff frequency"),
				attr("fres", SchemaAttrType::Float, false, "0.5", {}, "Filter resonance"),
				attr("fwet", SchemaAttrType::Float, false, "0", {}, "Filter enabled/wet amount"),
			},
			{
				child("elvol", 0, 1),
				child("elcut", 0, 1),
				child("elres", 0, 1),
			},
			{},
			true,
			true,
			false
		},
		{
			QStringLiteral("elvol"),
			QStringLiteral("soundshaping"),
			QStringLiteral("Volume envelope and LFO parameters."),
			envelopeAttrs,
			{},
			{},
			true,
			false,
			false
		},
		{
			QStringLiteral("elcut"),
			QStringLiteral("soundshaping"),
			QStringLiteral("Filter cutoff envelope and LFO parameters."),
			envelopeAttrs,
			{},
			{},
			true,
			false,
			false
		},
		{
			QStringLiteral("elres"),
			QStringLiteral("soundshaping"),
			QStringLiteral("Filter resonance envelope and LFO parameters."),
			envelopeAttrs,
			{},
			{},
			true,
			false,
			false
		},
		{
			QStringLiteral("midiport"),
			QStringLiteral("midi"),
			QStringLiteral("MIDI input/output routing configuration for an instrument track."),
			{
				attr("inputchannel", SchemaAttrType::Integer, false, "0", {}, "MIDI input channel"),
				attr("outputchannel", SchemaAttrType::Integer, false, "1", {}, "MIDI output channel"),
				attr("inputcontroller", SchemaAttrType::Integer, false, "0", {}, "MIDI input controller"),
				attr("outputcontroller", SchemaAttrType::Integer, false, "0", {}, "MIDI output controller"),
				attr("fixedinputvelocity", SchemaAttrType::Integer, false, "-1", {}, "Fixed input velocity (-1=off)"),
				attr("fixedoutputvelocity", SchemaAttrType::Integer, false, "-1", {}, "Fixed output velocity (-1=off)"),
				attr("fixedoutputnote", SchemaAttrType::Integer, false, "-1", {}, "Fixed output note (-1=off)"),
				attr("outputprogram", SchemaAttrType::Integer, false, "1", {}, "MIDI output program"),
				attr("basevelocity", SchemaAttrType::Integer, false, "63", {}, "Base velocity"),
				attr("readable", SchemaAttrType::Bool, false, "0", {}, "MIDI input enabled"),
				attr("writable", SchemaAttrType::Bool, false, "0", {}, "MIDI output enabled"),
				attr("inports", SchemaAttrType::String, false, "", {}, "Connected MIDI input port names"),
				attr("outports", SchemaAttrType::String, false, "", {}, "Connected MIDI output port names"),
			},
			{},
			{},
			true,
			false,
			false
		},
		{
			QStringLiteral("instrument"),
			QStringLiteral("plugin"),
			QStringLiteral("Wrapper element for an instrument plugin and its private state."),
			{
				attr("name", SchemaAttrType::String, true, "", {}, "Instrument plugin name"),
			},
			{},
			{ QStringLiteral("name") },
			true,
			true,
			false
		},
		{
			QStringLiteral("audiofileprocessor"),
			QStringLiteral("instrument"),
			QStringLiteral("Built-in AudioFileProcessor sample instrument."),
			{
				attr("src", SchemaAttrType::Path, false, "", {}, "Sample audio file path", true, false),
			},
			{},
			{},
			true,
			true,
			false
		},
		{
			QStringLiteral("slicert"),
			QStringLiteral("instrument"),
			QStringLiteral("Built-in SlicerT sample slicer instrument."),
			{
				attr("src", SchemaAttrType::Path, false, "", {}, "Source sample audio file path", true, false),
			},
			{},
			{},
			true,
			true,
			false
		},
		{
			QStringLiteral("sf2player"),
			QStringLiteral("instrument"),
			QStringLiteral("Built-in SoundFont2 player instrument."),
			{
				attr("src", SchemaAttrType::Path, false, "", {}, "SoundFont (.sf2/.sf3) file path", true, false),
			},
			{},
			{},
			true,
			true,
			false
		},
		{
			QStringLiteral("gigplayer"),
			QStringLiteral("instrument"),
			QStringLiteral("Built-in GigaSampler player instrument."),
			{
				attr("src", SchemaAttrType::Path, false, "", {}, "GigaSampler (.gig) file path", true, false),
			},
			{},
			{},
			true,
			true,
			false
		},
		{
			QStringLiteral("patman"),
			QStringLiteral("instrument"),
			QStringLiteral("Built-in Patman GUS patch player instrument."),
			{
				attr("src", SchemaAttrType::Path, false, "", {}, "GUS patch (.pat) file path", true, false),
			},
			{},
			{},
			true,
			true,
			false
		},
		{
			QStringLiteral("tripleoscillator"),
			QStringLiteral("instrument"),
			QStringLiteral("Built-in TripleOscillator synthesizer."),
			{
				attr("userwavefile0", SchemaAttrType::Path, false, "", {}, "Oscillator 1 user waveform file", true, false),
				attr("userwavefile1", SchemaAttrType::Path, false, "", {}, "Oscillator 2 user waveform file", true, false),
				attr("userwavefile2", SchemaAttrType::Path, false, "", {}, "Oscillator 3 user waveform file", true, false),
			},
			{},
			{},
			true,
			true,
			false
		},
		// Opaque plugin containers
		opaquePlugin("vst3instrument", "Opaque VST3 instrument plugin state container."),
		opaquePlugin("vst3effectcontrols", "Opaque VST3 effect plugin state container."),
		{
			QStringLiteral("vestige"),
			QStringLiteral("plugin_opaque"),
			QStringLiteral("Opaque VST2 instrument plugin state container."),
			{
				attr("plugin", SchemaAttrType::Path, false, "", {}, "External VST2 plugin binary path", false, true),
			},
			{},
			{},
			true,
			true,
			true
		},
		{
			QStringLiteral("vsteffectcontrols"),
			QStringLiteral("plugin_opaque"),
			QStringLiteral("Opaque VST2 effect plugin state container."),
			{
				attr("plugin", SchemaAttrType::Path, false, "", {}, "External VST2 effect binary path", false, true),
			},
			{},
			{},
			true,
			true,
			true
		},
		opaquePlugin("lv2controls", "Opaque LV2 plugin control and port container."),
		opaquePlugin("lv2state", "Opaque LV2 plugin state payload."),
		opaquePlugin("state", "Opaque serialized plugin state blob (e.g. base64)."),
		opaquePlugin("ladspacontrols", "Opaque LADSPA plugin control values."),
		opaquePlugin("carlarack", "Opaque Carla rack plugin state container."),
		opaquePlugin("carlapatchbay", "Opaque Carla patchbay plugin state container."),
		opaquePlugin("zynaddsubfx", "Opaque ZynAddSubFX synthesizer state container."),
		{
			QStringLiteral("workspacelayoutpreset"),
			QStringLiteral("gui"),
			QStringLiteral("Optional explicit project workspace layout preset."),
			{},
			{},
			{},
			true,
			true,
			false
		},
		{
			QStringLiteral("workspacelayoutcurrent"),
			QStringLiteral("gui"),
			QStringLiteral("Last saved working workspace layout state."),
			{},
			{},
			{},
			true,
			true,
			false
		},
		// GUI companion elements
		{
			QStringLiteral("ControllerRackView"),
			QStringLiteral("gui"),
			QStringLiteral("GUI geometry state for the Controller Rack window."),
			{},
			{},
			{},
			true,
			true,
			false
		},
		{
			QStringLiteral("pianoroll"),
			QStringLiteral("gui"),
			QStringLiteral("GUI geometry and view state for the Piano Roll editor."),
			{},
			{},
			{},
			true,
			true,
			false
		},
		{
			QStringLiteral("automationeditor"),
			QStringLiteral("gui"),
			QStringLiteral("GUI geometry and view state for the Automation Editor."),
			{},
			{},
			{},
			true,
			true,
			false
		},
	};
}

std::vector<SchemaAssetRefSpec> buildAssetReferences()
{
	return {
		{ QStringLiteral("sampleclip"), QStringLiteral("src"), QStringLiteral("audio_sample"), true, false },
		{ QStringLiteral("audiofileprocessor"), QStringLiteral("src"), QStringLiteral("audio_sample"), true, false },
		{ QStringLiteral("slicert"), QStringLiteral("src"), QStringLiteral("audio_sample"), true, false },
		{ QStringLiteral("sf2player"), QStringLiteral("src"), QStringLiteral("soundfont"), true, false },
		{ QStringLiteral("gigplayer"), QStringLiteral("src"), QStringLiteral("gigasampler"), true, false },
		{ QStringLiteral("patman"), QStringLiteral("src"), QStringLiteral("gus_patch"), true, false },
		{ QStringLiteral("tripleoscillator"), QStringLiteral("userwavefile0"), QStringLiteral("wavetable"), true, false },
		{ QStringLiteral("tripleoscillator"), QStringLiteral("userwavefile1"), QStringLiteral("wavetable"), true, false },
		{ QStringLiteral("tripleoscillator"), QStringLiteral("userwavefile2"), QStringLiteral("wavetable"), true, false },
		{ QStringLiteral("elvol"), QStringLiteral("userwavefile"), QStringLiteral("wavetable"), true, false },
		{ QStringLiteral("elcut"), QStringLiteral("userwavefile"), QStringLiteral("wavetable"), true, false },
		{ QStringLiteral("elres"), QStringLiteral("userwavefile"), QStringLiteral("wavetable"), true, false },
		{ QStringLiteral("lfocontroller"), QStringLiteral("userwavefile"), QStringLiteral("wavetable"), true, false },
		// Non-bundleable external plugin binary references
		{ QStringLiteral("vestige"), QStringLiteral("plugin"), QStringLiteral("vst2_binary"), false, false },
		{ QStringLiteral("vsteffectcontrols"), QStringLiteral("plugin"), QStringLiteral("vst2_binary"), false, false },
	};
}

void addIssue(
	SchemaValidationResult& result,
	SchemaValidationIssue::Severity severity,
	const QString& path,
	const char* code,
	const QString& message)
{
	result.issues.push_back(SchemaValidationIssue{
		severity,
		path,
		QString::fromLatin1(code),
		message
	});
}

void validateAttributeValue(
	const SchemaAttributeSpec& spec,
	const QString& value,
	const QString& elemPath,
	SchemaValidationResult& result)
{
	const QString attrPath = elemPath + QStringLiteral("/@") + spec.name;
	if (value.isEmpty())
	{
		return;
	}

	switch (spec.type)
	{
		case SchemaAttrType::Integer:
		{
			bool ok = false;
			(void)value.toLongLong(&ok);
			if (!ok)
			{
				addIssue(result, SchemaValidationIssue::Severity::Error, attrPath,
					"invalid_integer",
					QStringLiteral("Expected integer value, got '%1'").arg(value));
			}
			break;
		}
		case SchemaAttrType::Float:
		{
			bool ok = false;
			(void)value.toDouble(&ok);
			if (!ok)
			{
				addIssue(result, SchemaValidationIssue::Severity::Error, attrPath,
					"invalid_float",
					QStringLiteral("Expected numeric value, got '%1'").arg(value));
			}
			break;
		}
		case SchemaAttrType::Bool:
		{
			if (!isValidBool(value))
			{
				addIssue(result, SchemaValidationIssue::Severity::Error, attrPath,
					"invalid_bool",
					QStringLiteral("Expected boolean value (0/1/true/false), got '%1'").arg(value));
			}
			break;
		}
		case SchemaAttrType::Enum:
		{
			if (!spec.enumValues.isEmpty() && !spec.enumValues.contains(value))
			{
				addIssue(result, SchemaValidationIssue::Severity::Error, attrPath,
					"invalid_enum",
					QStringLiteral("Value '%1' is not in allowed set [%2]")
						.arg(value, spec.enumValues.join(QStringLiteral(", "))));
			}
			break;
		}
		case SchemaAttrType::Color:
		{
			if (!isValidColor(value))
			{
				addIssue(result, SchemaValidationIssue::Severity::Warning, attrPath,
					"invalid_color",
					QStringLiteral("Expected hex color (#RGB/#RRGGBB/#RRGGBBAA), got '%1'").arg(value));
			}
			break;
		}
		case SchemaAttrType::String:
		case SchemaAttrType::Path:
		case SchemaAttrType::Base64:
			break;
	}
}

void validateElementRecursive(
	const QDomElement& el,
	const QString& path,
	SchemaValidationResult& result)
{
	const QString tag = el.tagName();
	const SchemaElementSpec* spec = ProjectSchema::findElement(tag);
	if (spec == nullptr)
	{
		return;
	}

	if (spec->isOpaqueExtension)
	{
		return;
	}

	// Required attributes and value validation
	for (const auto& attrSpec : spec->attributes)
	{
		if (el.hasAttribute(attrSpec.name))
		{
			validateAttributeValue(attrSpec, el.attribute(attrSpec.name), path, result);
		}
		else if (attrSpec.required)
		{
			addIssue(result, SchemaValidationIssue::Severity::Error,
				path + QStringLiteral("/@") + attrSpec.name,
				"missing_required_attribute",
				QStringLiteral("Element <%1> is missing required attribute '%2'").arg(tag, attrSpec.name));
		}
	}

	// Warn on unknown attributes only when spec disallows them
	if (!spec->allowUnknownAttributes)
	{
		const QDomNamedNodeMap attrs = el.attributes();
		for (int i = 0; i < attrs.count(); ++i)
		{
			const QString attrName = attrs.item(i).toAttr().name();
			const bool known = std::any_of(spec->attributes.begin(), spec->attributes.end(),
				[&attrName](const SchemaAttributeSpec& a) { return a.name == attrName; });
			if (!known)
			{
				addIssue(result, SchemaValidationIssue::Severity::Warning,
					path + QStringLiteral("/@") + attrName,
					"unknown_attribute",
					QStringLiteral("Unknown attribute '%1' on <%2>").arg(attrName, tag));
			}
		}
	}

	// Count child occurrences and recurse
	std::map<QString, int> childCounts;
	for (QDomNode node = el.firstChild(); !node.isNull(); node = node.nextSibling())
	{
		if (!node.isElement())
		{
			continue;
		}
		const QDomElement childEl = node.toElement();
		const QString childTag = childEl.tagName();
		const int idx = ++childCounts[childTag];
		const QString childPath = QStringLiteral("%1/%2[%3]").arg(path, childTag).arg(idx);
		validateElementRecursive(childEl, childPath, result);
	}

	for (const auto& childSpec : spec->children)
	{
		const int count = childCounts[childSpec.elementName];
		if (count < childSpec.minOccurs)
		{
			addIssue(result, SchemaValidationIssue::Severity::Error,
				path + QStringLiteral("/") + childSpec.elementName,
				"missing_required_child",
				QStringLiteral("Element <%1> requires at least %2 <%3> child element(s), found %4")
					.arg(tag)
					.arg(childSpec.minOccurs)
					.arg(childSpec.elementName)
					.arg(count));
		}
		else if (childSpec.maxOccurs >= 0 && count > childSpec.maxOccurs)
		{
			addIssue(result, SchemaValidationIssue::Severity::Error,
				path + QStringLiteral("/") + childSpec.elementName,
				"too_many_children",
				QStringLiteral("Element <%1> allows at most %2 <%3> child element(s), found %4")
					.arg(tag)
					.arg(childSpec.maxOccurs)
					.arg(childSpec.elementName)
					.arg(count));
		}
	}
}

void writeCanonicalElement(const QDomElement& el, QTextStream& out, int indent)
{
	if (el.attribute(QStringLiteral("metadata")).toInt() != 0)
	{
		return;
	}

	const QString pad(indent * 2, QLatin1Char(' '));
	out << pad << '<' << el.tagName();

	// Sort attributes deterministically by name
	std::map<QString, QString> sortedAttrs;
	const QDomNamedNodeMap attrs = el.attributes();
	for (int i = 0; i < attrs.count(); ++i)
	{
		const QDomAttr a = attrs.item(i).toAttr();
		sortedAttrs[a.name()] = a.value();
	}

	for (const auto& [name, val] : sortedAttrs)
	{
		QString escaped = val;
		escaped.replace(QLatin1Char('&'), QStringLiteral("&amp;"));
		escaped.replace(QLatin1Char('"'), QStringLiteral("&quot;"));
		escaped.replace(QLatin1Char('<'), QStringLiteral("&lt;"));
		escaped.replace(QLatin1Char('>'), QStringLiteral("&gt;"));
		out << ' ' << name << "=\"" << escaped << '"';
	}

	std::vector<QDomNode> significantChildren;
	for (QDomNode node = el.firstChild(); !node.isNull(); node = node.nextSibling())
	{
		if (node.isElement())
		{
			if (node.toElement().attribute(QStringLiteral("metadata")).toInt() == 0)
			{
				significantChildren.push_back(node);
			}
		}
		else if (node.isText())
		{
			const QString trimmed = node.toText().data().trimmed();
			if (!trimmed.isEmpty())
			{
				significantChildren.push_back(node);
			}
		}
		else if (node.isCDATASection())
		{
			significantChildren.push_back(node);
		}
	}

	if (significantChildren.empty())
	{
		out << "/>\n";
		return;
	}

	out << ">\n";
	for (const auto& node : significantChildren)
	{
		if (node.isElement())
		{
			writeCanonicalElement(node.toElement(), out, indent + 1);
		}
		else if (node.isText())
		{
			QString escaped = node.toText().data().trimmed();
			escaped.replace(QLatin1Char('&'), QStringLiteral("&amp;"));
			escaped.replace(QLatin1Char('<'), QStringLiteral("&lt;"));
			escaped.replace(QLatin1Char('>'), QStringLiteral("&gt;"));
			out << QString((indent + 1) * 2, QLatin1Char(' ')) << escaped << '\n';
		}
		else if (node.isCDATASection())
		{
			out << QString((indent + 1) * 2, QLatin1Char(' '))
				<< "<![CDATA[" << node.toCDATASection().data() << "]]>\n";
		}
	}
	out << pad << "</" << el.tagName() << ">\n";
}

} // namespace

unsigned int ProjectSchema::formatVersion()
{
	return ProjectFormat::CURRENT_FILE_VERSION;
}

QString ProjectSchema::schemaVersion()
{
	return QString::fromLatin1(ProjectFormat::SCHEMA_VERSION.data(),
		static_cast<qsizetype>(ProjectFormat::SCHEMA_VERSION.size()));
}

const std::vector<SchemaElementSpec>& ProjectSchema::elements()
{
	static const std::vector<SchemaElementSpec> s_elements = buildElements();
	return s_elements;
}

const SchemaElementSpec* ProjectSchema::findElement(const QString& name)
{
	static const QHash<QString, const SchemaElementSpec*> s_index = []() {
		QHash<QString, const SchemaElementSpec*> map;
		const auto& elems = elements();
		map.reserve(static_cast<qsizetype>(elems.size()));
		for (const auto& spec : elems)
		{
			map.insert(spec.name, &spec);
		}
		return map;
	}();
	return s_index.value(name, nullptr);
}

const std::vector<SchemaAssetRefSpec>& ProjectSchema::assetReferences()
{
	static const std::vector<SchemaAssetRefSpec> s_refs = buildAssetReferences();
	return s_refs;
}

const std::vector<QString>& ProjectSchema::supportedDataFileTypes()
{
	static const std::vector<QString> s_supportedTypes = {
		QStringLiteral("unknown"),
		QStringLiteral("song"),
		QStringLiteral("songtemplate"),
		QStringLiteral("instrumenttracksettings"),
		QStringLiteral("dnddata"),
		QStringLiteral("clipboard-data"),
		QStringLiteral("journaldata"),
		QStringLiteral("effectsettings"),
		QStringLiteral("midiclip"),
	};
	return s_supportedTypes;
}

bool ProjectSchema::isOpaqueExtensionElement(const QString& name)
{
	const SchemaElementSpec* spec = findElement(name);
	return spec != nullptr && spec->isOpaqueExtension;
}

SchemaValidationResult ProjectSchema::validate(const QDomDocument& doc)
{
	SchemaValidationResult result;

	const QDomElement root = doc.documentElement();
	if (root.isNull())
	{
		addIssue(result, SchemaValidationIssue::Severity::Error,
			QStringLiteral("/"),
			"missing_root",
			QStringLiteral("Document has no root element"));
		return result;
	}

	if (root.tagName() != QStringLiteral("lmms-project"))
	{
		addIssue(result, SchemaValidationIssue::Severity::Error,
			QStringLiteral("/") + root.tagName(),
			"invalid_root",
			QStringLiteral("Expected root element <lmms-project>, found <%1>").arg(root.tagName()));
		return result;
	}

	validateElementRecursive(root, QStringLiteral("/lmms-project"), result);
	return result;
}

QByteArray ProjectSchema::toJson()
{
	QJsonObject root;
	root.insert(QStringLiteral("formatVersion"), static_cast<int>(formatVersion()));
	root.insert(QStringLiteral("schemaVersion"), schemaVersion());
	root.insert(QStringLiteral("rootElement"), QStringLiteral("lmms-project"));

	QJsonArray supportedTypesJson;
	for (const auto& t : supportedDataFileTypes())
	{
		supportedTypesJson.append(t);
	}
	root.insert(QStringLiteral("supportedTypes"), supportedTypesJson);

	QJsonArray opaqueJson;
	QJsonArray elementsJson;
	for (const auto& elem : elements())
	{
		if (elem.isOpaqueExtension)
		{
			opaqueJson.append(elem.name);
		}

		QJsonObject elemObj;
		elemObj.insert(QStringLiteral("name"), elem.name);
		elemObj.insert(QStringLiteral("semanticCategory"), elem.semanticCategory);
		elemObj.insert(QStringLiteral("description"), elem.description);
		elemObj.insert(QStringLiteral("allowUnknownAttributes"), elem.allowUnknownAttributes);
		elemObj.insert(QStringLiteral("allowUnknownChildren"), elem.allowUnknownChildren);
		elemObj.insert(QStringLiteral("isOpaqueExtension"), elem.isOpaqueExtension);

		QJsonArray idAttrsJson;
		for (const auto& id : elem.identityAttributes)
		{
			idAttrsJson.append(id);
		}
		elemObj.insert(QStringLiteral("identityAttributes"), idAttrsJson);

		QJsonArray attrsJson;
		for (const auto& a : elem.attributes)
		{
			QJsonObject attrObj;
			attrObj.insert(QStringLiteral("name"), a.name);
			attrObj.insert(QStringLiteral("type"), attrTypeToString(a.type));
			attrObj.insert(QStringLiteral("required"), a.required);
			if (!a.defaultValue.isEmpty())
			{
				attrObj.insert(QStringLiteral("defaultValue"), a.defaultValue);
			}
			if (!a.enumValues.isEmpty())
			{
				QJsonArray enumJson;
				for (const auto& v : a.enumValues)
				{
					enumJson.append(v);
				}
				attrObj.insert(QStringLiteral("enumValues"), enumJson);
			}
			attrObj.insert(QStringLiteral("isAssetReference"), a.isAssetReference);
			attrObj.insert(QStringLiteral("isPluginBinaryReference"), a.isPluginBinaryReference);
			attrObj.insert(QStringLiteral("description"), a.description);
			attrsJson.append(attrObj);
		}
		elemObj.insert(QStringLiteral("attributes"), attrsJson);

		QJsonArray childrenJson;
		for (const auto& c : elem.children)
		{
			QJsonObject childObj;
			childObj.insert(QStringLiteral("elementName"), c.elementName);
			childObj.insert(QStringLiteral("minOccurs"), c.minOccurs);
			childObj.insert(QStringLiteral("maxOccurs"), c.maxOccurs);
			childrenJson.append(childObj);
		}
		elemObj.insert(QStringLiteral("children"), childrenJson);

		elementsJson.append(elemObj);
	}
	root.insert(QStringLiteral("elements"), elementsJson);
	root.insert(QStringLiteral("opaqueExtensionElements"), opaqueJson);

	QJsonArray assetRefsJson;
	for (const auto& ref : assetReferences())
	{
		QJsonObject refObj;
		refObj.insert(QStringLiteral("elementName"), ref.elementName);
		refObj.insert(QStringLiteral("attributeName"), ref.attributeName);
		refObj.insert(QStringLiteral("assetKind"), ref.assetKind);
		refObj.insert(QStringLiteral("bundleable"), ref.bundleable);
		refObj.insert(QStringLiteral("supportsNestedResources"), ref.supportsNestedResources);
		assetRefsJson.append(refObj);
	}
	root.insert(QStringLiteral("assetReferences"), assetRefsJson);

	QByteArray bytes = QJsonDocument(root).toJson(QJsonDocument::Indented);
	if (!bytes.endsWith('\n'))
	{
		bytes.append('\n');
	}
	return bytes;
}

QString ProjectSchema::canonicalizeXml(const QDomDocument& doc)
{
	const QDomElement root = doc.documentElement();
	if (root.isNull())
	{
		return {};
	}

	QString output;
	QTextStream stream(&output);
	stream << "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n";
	writeCanonicalElement(root, stream, 0);
	stream.flush();
	return output;
}

QString ProjectSchema::installedSchemaPath(const QString& dataDir)
{
	const QString fileName = QString::fromLatin1(ProjectFormat::SCHEMA_FILE_NAME.data(),
		static_cast<qsizetype>(ProjectFormat::SCHEMA_FILE_NAME.size()));
	if (!dataDir.isEmpty())
	{
		return QDir(dataDir).filePath(QStringLiteral("schema/") + fileName);
	}
	const QString appDir = QCoreApplication::applicationDirPath();
	return QDir(appDir).filePath(QStringLiteral("../share/mxm/schema/") + fileName);
}

} // namespace mxm
