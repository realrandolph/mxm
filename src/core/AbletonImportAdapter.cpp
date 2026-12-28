/*
 * AbletonImportAdapter.cpp - Ableton Live (.als / .zip) project import adapter
 *
 * Copyright (c) 2026 MXM contributors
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
 */

#include "AbletonImportAdapter.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <functional>
#include <map>
#include <set>
#include <tuple>

#include <QDir>
#include <QDomDocument>
#include <QDomElement>
#include <QFile>
#include <QFileInfo>
#include <QMap>
#include <QSet>

#include "ArchiveUtil.h"
#include "NativeProjectBuilder.h"
#include "TimePos.h"

namespace mxm
{

namespace
{

constexpr int kTicksPerBeat = DefaultTicksPerBar / 4; // 48 ticks per quarter note
constexpr qint64 kMaxAlsXmlBytes = 128LL * 1024 * 1024;
constexpr int kMaxAlsCompressionRatio = 200;

struct AssetLookupContext
{
	QString sourcePath;
	QString sourceBaseDir;
	QString alsDirRelativeToZip;
	bool isZip = false;
	const std::map<QString, QByteArray>* zipEntries = nullptr;
	QHash<QString, QStringList> zipBasenameIndex;
	QHash<QString, QString> relinkedAssets;
	QString stagingDir;
	QMap<QString, QString> stagedBySourceKey;
	QSet<QString> failedBySourceKey;
	QSet<QString> usedStagedNames;
};

int detectWavChannelCount(const QString& absPath, int fallbackChannels)
{
	QFile f(absPath);
	if (!f.open(QIODevice::ReadOnly))
	{
		return fallbackChannels;
	}
	const QByteArray header = f.read(64);
	if (header.size() < 44
		|| header.mid(0, 4) != "RIFF"
		|| header.mid(8, 4) != "WAVE")
	{
		return fallbackChannels;
	}
	// Walk chunks starting at offset 12 to find "fmt ".
	qsizetype pos = 12;
	while (pos + 8 <= header.size())
	{
		const QByteArray chunkId = header.mid(pos, 4);
		const auto* p = reinterpret_cast<const unsigned char*>(header.constData() + pos + 4);
		const quint32 chunkSize = static_cast<quint32>(p[0])
			| (static_cast<quint32>(p[1]) << 8)
			| (static_cast<quint32>(p[2]) << 16)
			| (static_cast<quint32>(p[3]) << 24);
		if (chunkId == "fmt " && pos + 12 <= header.size())
		{
			const auto* fmt = reinterpret_cast<const unsigned char*>(header.constData() + pos + 8);
			const int channels = static_cast<int>(fmt[2]) | (static_cast<int>(fmt[3]) << 8);
			if (channels >= 1 && channels <= 8)
			{
				return channels;
			}
			break;
		}
		const qsizetype step = 8 + static_cast<qsizetype>(chunkSize) + (chunkSize & 1U);
		if (step <= 8)
		{
			break;
		}
		pos += step;
	}
	return fallbackChannels;
}

int beatsToTicks(double beats)
{
	if (!std::isfinite(beats))
	{
		return 0;
	}
	return std::max(0, static_cast<int>(std::llround(beats * static_cast<double>(kTicksPerBeat))));
}

QString abletonColorToHex(int colorIndex)
{
	// Compact representative palette matching Ableton Live's track/clip color indices.
	static constexpr std::array<const char*, 24> kPalette = {
		"#FF94A6", "#FFA529", "#CC9927", "#F7F47C",
		"#BFFB00", "#1AFF2F", "#25FFA8", "#5CFFE8",
		"#8BC5FF", "#5480E4", "#92A7FF", "#D86CE4",
		"#E553A0", "#FFFFFF", "#FF3636", "#F66C03",
		"#99724B", "#FFF034", "#87FF67", "#3DC300",
		"#00BFAF", "#19E9FF", "#10A4EE", "#007DC0"
	};
	if (colorIndex < 0)
	{
		return {};
	}
	return QString::fromLatin1(kPalette[static_cast<std::size_t>(colorIndex) % kPalette.size()]);
}

QString childValue(const QDomElement& parent, const QString& tagName, const QString& defaultValue = {})
{
	const QDomElement el = parent.firstChildElement(tagName);
	if (el.isNull())
	{
		return defaultValue;
	}
	return el.attribute(QStringLiteral("Value"), defaultValue);
}

double readManualDouble(const QDomElement& parent, const QString& tagName, double defaultValue)
{
	const QDomElement el = parent.firstChildElement(tagName);
	if (el.isNull())
	{
		return defaultValue;
	}
	const QDomElement manual = el.firstChildElement(QStringLiteral("Manual"));
	const QString raw = !manual.isNull()
		? manual.attribute(QStringLiteral("Value"))
		: el.attribute(QStringLiteral("Value"));
	bool ok = false;
	const double val = raw.toDouble(&ok);
	return (ok && std::isfinite(val)) ? val : defaultValue;
}

bool readManualBool(const QDomElement& parent, const QString& tagName, bool defaultValue)
{
	const QDomElement el = parent.firstChildElement(tagName);
	if (el.isNull())
	{
		return defaultValue;
	}
	const QDomElement manual = el.firstChildElement(QStringLiteral("Manual"));
	const QString raw = !manual.isNull()
		? manual.attribute(QStringLiteral("Value"))
		: el.attribute(QStringLiteral("Value"));
	if (raw.compare(QStringLiteral("true"), Qt::CaseInsensitive) == 0 || raw == QStringLiteral("1"))
	{
		return true;
	}
	if (raw.compare(QStringLiteral("false"), Qt::CaseInsensitive) == 0 || raw == QStringLiteral("0"))
	{
		return false;
	}
	return defaultValue;
}

QString readTrackName(const QDomElement& trackEl, const QString& fallback)
{
	const QDomElement nameEl = trackEl.firstChildElement(QStringLiteral("Name"));
	if (!nameEl.isNull())
	{
		const QString userName = childValue(nameEl, QStringLiteral("UserName")).trimmed();
		if (!userName.isEmpty())
		{
			return userName;
		}
		const QString effectiveName = childValue(nameEl, QStringLiteral("EffectiveName")).trimmed();
		if (!effectiveName.isEmpty())
		{
			return effectiveName;
		}
	}
	return fallback;
}

QString normalizeCrossPlatformPath(const QString& rawPath)
{
	QString out = rawPath.trimmed();
	out.replace(QLatin1Char('\\'), QLatin1Char('/'));
	while (out.contains(QStringLiteral("//")))
	{
		out.replace(QStringLiteral("//"), QStringLiteral("/"));
	}
	return out;
}

QString sanitizeFileName(const QString& rawName)
{
	QString out;
	out.reserve(rawName.size());
	for (const QChar ch : rawName.trimmed())
	{
		if (ch.isLetterOrNumber() || ch == QLatin1Char('.') || ch == QLatin1Char('_') || ch == QLatin1Char('-'))
		{
			out.append(ch);
		}
		else
		{
			out.append(QLatin1Char('_'));
		}
	}
	if (out.isEmpty() || out == QStringLiteral(".") || out == QStringLiteral(".."))
	{
		return QStringLiteral("sample.wav");
	}
	return out;
}

bool isDangerousBinaryExtension(const QString& path)
{
	const QString lower = path.toLower();
	return lower.endsWith(QStringLiteral(".dll"))
		|| lower.endsWith(QStringLiteral(".so"))
		|| lower.endsWith(QStringLiteral(".dylib"))
		|| lower.endsWith(QStringLiteral(".exe"))
		|| lower.endsWith(QStringLiteral(".vst3"))
		|| lower.endsWith(QStringLiteral(".vst"))
		|| lower.endsWith(QStringLiteral(".component"))
		|| lower.endsWith(QStringLiteral(".app"))
		|| lower.endsWith(QStringLiteral(".sh"))
		|| lower.endsWith(QStringLiteral(".bat"));
}

bool isKnownAbletonNativeDevice(const QString& tagName)
{
	static const QSet<QString> kNativeDevices = {
		QStringLiteral("AudioEffectGroupDevice"),
		QStringLiteral("InstrumentGroupDevice"),
		QStringLiteral("DrumGroupDevice"),
		QStringLiteral("MidiEffectGroupDevice"),
		QStringLiteral("OriginalSimpler"),
		QStringLiteral("Simpler"),
		QStringLiteral("MultiSampler"),
		QStringLiteral("Operator"),
		QStringLiteral("UltraAnalog"),
		QStringLiteral("LoungeLizard"),
		QStringLiteral("Collision"),
		QStringLiteral("StringStudio"),
		QStringLiteral("InstrumentVector"),
		QStringLiteral("Wavetable"),
		QStringLiteral("Drift"),
		QStringLiteral("Meld"),
		QStringLiteral("Roar"),
		QStringLiteral("Eq8"),
		QStringLiteral("FilterEQ3"),
		QStringLiteral("Compressor2"),
		QStringLiteral("GlueCompressor"),
		QStringLiteral("MultibandDynamics"),
		QStringLiteral("Limiter"),
		QStringLiteral("Reverb"),
		QStringLiteral("Hybrid"),
		QStringLiteral("HybridReverb"),
		QStringLiteral("Delay"),
		QStringLiteral("CrossDelay"),
		QStringLiteral("SimpleDelay"),
		QStringLiteral("PingPongDelay"),
		QStringLiteral("FilterDelay"),
		QStringLiteral("GrainDelay"),
		QStringLiteral("Chorus"),
		QStringLiteral("Chorus2"),
		QStringLiteral("Flanger"),
		QStringLiteral("Phaser"),
		QStringLiteral("PhaserNew"),
		QStringLiteral("StereoGain"),
		QStringLiteral("AutoFilter"),
		QStringLiteral("AutoPan"),
		QStringLiteral("Saturator"),
		QStringLiteral("Redux"),
		QStringLiteral("Redux2"),
		QStringLiteral("Overdrive"),
		QStringLiteral("FrequencyShifter"),
		QStringLiteral("Shifter"),
		QStringLiteral("Gate"),
		QStringLiteral("Pedal"),
		QStringLiteral("Amp"),
		QStringLiteral("Cabinet"),
		QStringLiteral("Vocoder"),
		QStringLiteral("Spectral"),
		QStringLiteral("Corpus"),
		QStringLiteral("Resonator"),
		QStringLiteral("BeatRepeat"),
		QStringLiteral("Looper"),
		QStringLiteral("Arpeggiator"),
		QStringLiteral("MidiChord"),
		QStringLiteral("MidiScale"),
		QStringLiteral("MidiVelocity"),
		QStringLiteral("MidiPitcher"),
		QStringLiteral("MxDeviceAudioEffect"),
		QStringLiteral("MxDeviceInstrument"),
		QStringLiteral("MxDeviceMidiEffect"),
	};
	return kNativeDevices.contains(tagName);
}

QString friendlyDeviceLabel(const QString& tagName)
{
	if (tagName == QStringLiteral("AudioEffectGroupDevice")) { return QStringLiteral("Audio Effect Rack"); }
	if (tagName == QStringLiteral("InstrumentGroupDevice")) { return QStringLiteral("Instrument Rack"); }
	if (tagName == QStringLiteral("DrumGroupDevice")) { return QStringLiteral("Drum Rack"); }
	if (tagName == QStringLiteral("MidiEffectGroupDevice")) { return QStringLiteral("MIDI Effect Rack"); }
	if (tagName == QStringLiteral("OriginalSimpler")) { return QStringLiteral("Simpler"); }
	if (tagName == QStringLiteral("Eq8")) { return QStringLiteral("EQ Eight"); }
	if (tagName == QStringLiteral("FilterEQ3")) { return QStringLiteral("EQ Three"); }
	if (tagName == QStringLiteral("Compressor2")) { return QStringLiteral("Compressor"); }
	if (tagName == QStringLiteral("GlueCompressor")) { return QStringLiteral("Glue Compressor"); }
	if (tagName == QStringLiteral("MultibandDynamics")) { return QStringLiteral("Multiband Dynamics"); }
	if (tagName == QStringLiteral("Hybrid")) { return QStringLiteral("Hybrid Reverb"); }
	if (tagName == QStringLiteral("StereoGain")) { return QStringLiteral("Utility"); }
	if (tagName == QStringLiteral("AutoFilter")) { return QStringLiteral("Auto Filter"); }
	if (tagName == QStringLiteral("FrequencyShifter")) { return QStringLiteral("Frequency Shifter"); }
	if (tagName == QStringLiteral("UltraAnalog")) { return QStringLiteral("Analog"); }
	if (tagName == QStringLiteral("InstrumentVector")) { return QStringLiteral("Wavetable"); }
	if (tagName == QStringLiteral("CrossDelay")) { return QStringLiteral("Simple/Cross Delay"); }
	if (tagName == QStringLiteral("Phaser") || tagName == QStringLiteral("PhaserNew")) { return QStringLiteral("Phaser"); }
	if (tagName == QStringLiteral("AuPluginDevice")) { return QStringLiteral("Audio Unit Plugin"); }
	return tagName;
}

bool shouldRouteToMaster(const QDomElement& deviceChainEl)
{
	const QDomElement routing = deviceChainEl.firstChildElement(QStringLiteral("AudioOutputRouting"));
	if (routing.isNull())
	{
		return true;
	}
	const QString target = childValue(routing, QStringLiteral("Target")).trimmed();
	if (target.isEmpty())
	{
		return true;
	}
	if (target.compare(QStringLiteral("AudioOut/None"), Qt::CaseInsensitive) == 0
		|| target.contains(QStringLiteral("SendsOnly"), Qt::CaseInsensitive))
	{
		return false;
	}
	return true;
}

float abletonBeatDelayToSeconds(int enumIdx, double bpm)
{
	const double safeBpm = (std::isfinite(bpm) && bpm > 0.0) ? bpm : 120.0;
	// Ableton Live Simple/Cross Delay BeatDelayEnum 0..7 = 1/16 .. 8/16 (1/2) note steps.
	const int sixteenths = std::clamp(enumIdx, 0, 7) + 1;
	const double beats = static_cast<double>(sixteenths) * 0.25;
	return static_cast<float>(beats * (60.0 / safeBpm));
}

float abletonMbRatioToLomm(double abletonRatio)
{
	// In Ableton MultibandDynamics, 0 means 1:1 (no compression) and values in (0, 1)
	// represent slope reduction where output ratio = 1 / (1 - r).
	if (!std::isfinite(abletonRatio) || abletonRatio <= 0.0)
	{
		return 1.0f;
	}
	if (abletonRatio >= 0.99)
	{
		return 99.99f;
	}
	return std::clamp(static_cast<float>(1.0 / (1.0 - abletonRatio)), 1.0f, 99.99f);
}

float midiPitchToHz(double midiNote)
{
	if (!std::isfinite(midiNote))
	{
		return 1000.0f;
	}
	return static_cast<float>(440.0 * std::pow(2.0, (midiNote - 69.0) / 12.0));
}

void emitUnavailablePluginDiag(
	ImportReport& report,
	const QString& trackName,
	const QString& pluginName,
	const QString& manufacturer = {},
	const QString& formatLabel = {})
{
	QString desc = formatLabel.isEmpty()
		? QStringLiteral("Plugin '%1'").arg(pluginName)
		: QStringLiteral("%1 plugin '%2'").arg(formatLabel, pluginName);
	if (!manufacturer.isEmpty())
	{
		desc += QStringLiteral(" by %1").arg(manufacturer);
	}
	ImportDiagnostic diag;
	diag.severity = ImportDiagnosticSeverity::Warning;
	diag.category = ImportDiagnosticCategory::UnavailablePlugin;
	diag.location = QStringLiteral("Track '%1'").arg(trackName);
	diag.capabilityOrDependency = pluginName;
	diag.detail = QStringLiteral("%1 is not installed or unavailable in MXM's plugin catalog. The track was preserved with a default fallback.")
		.arg(desc);
	report.diagnostics.push_back(diag);
}

float linearToDb(double linearGain)
{
	if (!std::isfinite(linearGain) || linearGain <= 1e-6)
	{
		return -60.0f;
	}
	return static_cast<float>(20.0 * std::log10(linearGain));
}

void emitPartialDeviceDiag(
	ImportReport& report,
	const QString& trackName,
	const QString& abletonLabel,
	const QString& mxmPluginName,
	const QString& paramsSummary)
{
	ImportDiagnostic diag;
	diag.severity = ImportDiagnosticSeverity::Info;
	diag.category = ImportDiagnosticCategory::PartialConversion;
	diag.location = QStringLiteral("Track '%1'").arg(trackName);
	diag.capabilityOrDependency = abletonLabel;
	diag.detail = QStringLiteral("Translated Ableton '%1' to native MXM '%2'%3. DSP character may differ slightly.")
		.arg(abletonLabel, mxmPluginName, paramsSummary.isEmpty() ? QString() : QStringLiteral(" (%1)").arg(paramsSummary));
	report.diagnostics.push_back(diag);
}

void emitUnsupportedDeviceDiag(
	ImportReport& report,
	const QString& trackName,
	const QString& label,
	const QString& detail)
{
	ImportDiagnostic diag;
	diag.severity = ImportDiagnosticSeverity::Warning;
	diag.category = ImportDiagnosticCategory::UnsupportedFeature;
	diag.location = QStringLiteral("Track '%1'").arg(trackName);
	diag.capabilityOrDependency = label;
	diag.detail = detail;
	report.diagnostics.push_back(diag);
}

QDomElement findFirstNestedElement(const QDomElement& root, const QString& tagName)
{
	if (root.isNull())
	{
		return {};
	}
	const QDomNodeList list = root.elementsByTagName(tagName);
	return list.isEmpty() ? QDomElement() : list.at(0).toElement();
}

NativeProjectBuilder::EffectSpec translateEq8(const QDomElement& dev, bool enabled, int* droppedBandsOut = nullptr)
{
	const float globalGainDb = static_cast<float>(readManualDouble(dev, QStringLiteral("GlobalGain"), 0.0));
	QVector<NativeProjectBuilder::EqBandSpec> bands;

	bool hpUsed = false;
	bool lpUsed = false;
	bool lowShelfUsed = false;
	bool highShelfUsed = false;
	int peakCount = 0;
	int droppedBands = 0;

	for (int i = 0; i < 8; ++i)
	{
		const QDomElement bandEl = dev.firstChildElement(QStringLiteral("Bands.%1").arg(i));
		if (bandEl.isNull())
		{
			continue;
		}
		const QDomElement paramA = bandEl.firstChildElement(QStringLiteral("ParameterA"));
		const QDomElement src = !paramA.isNull() ? paramA : bandEl;

		const bool isOn = readManualBool(src, QStringLiteral("IsOn"), false);
		if (!isOn)
		{
			continue;
		}

		const int mode = static_cast<int>(std::llround(readManualDouble(src, QStringLiteral("Mode"), 3.0)));
		const float freq = static_cast<float>(readManualDouble(src, QStringLiteral("Freq"), 1000.0));
		const float gain = static_cast<float>(readManualDouble(src, QStringLiteral("Gain"), 0.0));
		const float q = static_cast<float>(readManualDouble(src, QStringLiteral("Q"), 0.707));

		NativeProjectBuilder::EqBandSpec b;
		b.enabled = true;
		b.freqHz = freq;
		b.gainDb = gain;
		b.q = q;
		// Ableton EQ8 modes: 0=LowCut 12dB, 1=LowCut 48dB, 2=LowShelf, 3=Bell, 4=Notch, 5=HighShelf, 6=HighCut 12dB, 7=HighCut 48dB
		if (mode == 0 || mode == 1)
		{
			b.type = NativeProjectBuilder::EqBandSpec::Type::HighPass;
			b.slopeDbPerOct = (mode == 1) ? 48 : 12;
			if (hpUsed) { ++droppedBands; }
			hpUsed = true;
		}
		else if (mode == 2)
		{
			b.type = NativeProjectBuilder::EqBandSpec::Type::LowShelf;
			if (lowShelfUsed)
			{
				if (peakCount >= 4) { ++droppedBands; }
				else { ++peakCount; }
			}
			lowShelfUsed = true;
		}
		else if (mode == 5)
		{
			b.type = NativeProjectBuilder::EqBandSpec::Type::HighShelf;
			if (highShelfUsed)
			{
				if (peakCount >= 4) { ++droppedBands; }
				else { ++peakCount; }
			}
			highShelfUsed = true;
		}
		else if (mode == 6 || mode == 7)
		{
			b.type = NativeProjectBuilder::EqBandSpec::Type::LowPass;
			b.slopeDbPerOct = (mode == 7) ? 48 : 12;
			if (lpUsed) { ++droppedBands; }
			lpUsed = true;
		}
		else
		{
			b.type = NativeProjectBuilder::EqBandSpec::Type::Peak;
			if (peakCount >= 4) { ++droppedBands; }
			else { ++peakCount; }
		}
		bands.push_back(b);
	}

	if (droppedBandsOut)
	{
		*droppedBandsOut = droppedBands;
	}
	return NativeProjectBuilder::makeEqEffect(globalGainDb, bands, enabled);
}

NativeProjectBuilder::EffectSpec translateFilterEq3(const QDomElement& dev, bool enabled)
{
	const float gainLo = linearToDb(readManualDouble(dev, QStringLiteral("GainLo"), 1.0));
	const float gainMid = linearToDb(readManualDouble(dev, QStringLiteral("GainMid"), 1.0));
	const float gainHi = linearToDb(readManualDouble(dev, QStringLiteral("GainHi"), 1.0));
	const float freqLo = static_cast<float>(readManualDouble(dev, QStringLiteral("FreqLo"), 250.0));
	const float freqHi = static_cast<float>(readManualDouble(dev, QStringLiteral("FreqHi"), 2500.0));
	const float midFreq = std::sqrt(std::max(20.0f, freqLo) * std::max(20.0f, freqHi));

	QVector<NativeProjectBuilder::EqBandSpec> bands;
	bands.push_back({ NativeProjectBuilder::EqBandSpec::Type::LowShelf, freqLo, gainLo, 0.707f, true });
	bands.push_back({ NativeProjectBuilder::EqBandSpec::Type::Peak, midFreq, gainMid, 0.707f, true });
	bands.push_back({ NativeProjectBuilder::EqBandSpec::Type::HighShelf, freqHi, gainHi, 0.707f, true });
	return NativeProjectBuilder::makeEqEffect(0.0f, bands, enabled);
}

QString makeUniqueStagedPath(AssetLookupContext& ctx, const QString& desiredFileName)
{
	const QString clean = sanitizeFileName(desiredFileName);
	const QFileInfo fi(clean);
	const QString base = fi.completeBaseName();
	const QString ext = fi.suffix();

	QString candidate = clean;
	int suffix = 1;
	while (ctx.usedStagedNames.contains(candidate.toLower()))
	{
		candidate = ext.isEmpty()
			? QStringLiteral("%1_%2").arg(base).arg(suffix)
			: QStringLiteral("%1_%2.%3").arg(base).arg(suffix).arg(ext);
		++suffix;
	}
	ctx.usedStagedNames.insert(candidate.toLower());
	return QStringLiteral("resources/%1").arg(candidate);
}

QString resolveAndStageAsset(
	AssetLookupContext& ctx,
	const QString& relRefRaw,
	const QString& absRefRaw,
	const QString& locationLabel,
	ImportReport& report)
{
	const QString relRef = normalizeCrossPlatformPath(relRefRaw);
	const QString absRef = normalizeCrossPlatformPath(absRefRaw);
	const QString originalRef = !relRef.isEmpty() ? relRef : absRef;
	const QString assetKey = !relRef.isEmpty() ? relRef : absRef;

	if (originalRef.isEmpty())
	{
		return {};
	}

	const QString displayName = QFileInfo(originalRef).fileName().isEmpty()
		? originalRef
		: QFileInfo(originalRef).fileName();

	// Reuse already staged or already failed identical reference.
	if (ctx.stagedBySourceKey.contains(assetKey))
	{
		return ctx.stagedBySourceKey.value(assetKey);
	}
	if (ctx.failedBySourceKey.contains(assetKey))
	{
		return {};
	}

	auto stageBytes = [&](const QByteArray& bytes, const QString& resolvedFrom) -> QString {
		const QString stagedRel = makeUniqueStagedPath(ctx, displayName);
		const QString stagedAbs = QDir(ctx.stagingDir).filePath(stagedRel);
		QString writeErr;
		if (!ArchiveUtil::writeBytesAtomically(stagedAbs, bytes, &writeErr))
		{
			ctx.failedBySourceKey.insert(assetKey);
			ImportAssetRequirement req;
			req.key = assetKey;
			req.originalReference = originalRef;
			req.displayName = displayName;
			req.missing = true;
			report.assets.push_back(req);

			ImportDiagnostic diag;
			diag.severity = ImportDiagnosticSeverity::Warning;
			diag.category = ImportDiagnosticCategory::MissingAsset;
			diag.location = locationLabel;
			diag.capabilityOrDependency = displayName;
			diag.detail = QStringLiteral("Failed to stage audio asset '%1': %2").arg(displayName, writeErr);
			diag.assetKey = assetKey;
			report.diagnostics.push_back(diag);
			return {};
		}

		ctx.stagedBySourceKey.insert(assetKey, stagedRel);
		ImportAssetRequirement req;
		req.key = assetKey;
		req.originalReference = originalRef;
		req.displayName = displayName;
		req.resolvedSourcePath = resolvedFrom;
		req.stagedRelativePath = stagedRel;
		req.missing = false;
		report.assets.push_back(req);
		return stagedRel;
	};

	auto stageDiskFile = [&](const QString& diskPath) -> QString {
		QByteArray bytes;
		if (!ArchiveUtil::readAllBytes(diskPath, bytes))
		{
			return {};
		}
		return stageBytes(bytes, diskPath);
	};

	// 1. Explicit user relinked override always wins.
	if (ctx.relinkedAssets.contains(assetKey))
	{
		const QString relinkPath = ctx.relinkedAssets.value(assetKey);
		if (QFileInfo::exists(relinkPath) && QFileInfo(relinkPath).isFile() && !isDangerousBinaryExtension(relinkPath))
		{
			return stageDiskFile(relinkPath);
		}
	}

	// 2. If importing from ZIP, search inside bundled entries first.
	if (ctx.isZip && ctx.zipEntries != nullptr)
	{
		// 2a. Exact relative path relative to the .als directory inside the zip.
		if (!relRef.isEmpty())
		{
			QString candidate = ctx.alsDirRelativeToZip.isEmpty()
				? relRef
				: QDir::cleanPath(ctx.alsDirRelativeToZip + QLatin1Char('/') + relRef);
			candidate = normalizeCrossPlatformPath(candidate);
			if (ArchiveUtil::isSafeRelativeArchivePath(candidate))
			{
				auto it = ctx.zipEntries->find(candidate);
				if (it != ctx.zipEntries->end())
				{
					return stageBytes(it->second, QStringLiteral("zip://%1").arg(candidate));
				}
			}

			// 2b. Direct match against zip root.
			if (ArchiveUtil::isSafeRelativeArchivePath(relRef))
			{
				auto it = ctx.zipEntries->find(relRef);
				if (it != ctx.zipEntries->end())
				{
					return stageBytes(it->second, QStringLiteral("zip://%1").arg(relRef));
				}
			}
		}

		// 2c. Basename fallback inside the zip using prebuilt O(1) index: reject ambiguous multiple matches!
		const QString targetBase = displayName.toLower();
		const QStringList matches = ctx.zipBasenameIndex.value(targetBase);
		if (matches.size() == 1)
		{
			auto it = ctx.zipEntries->find(matches.first());
			if (it != ctx.zipEntries->end())
			{
				return stageBytes(it->second, QStringLiteral("zip://%1").arg(matches.first()));
			}
		}
		if (matches.size() > 1)
		{
			ctx.failedBySourceKey.insert(assetKey);
			ImportAssetRequirement req;
			req.key = assetKey;
			req.originalReference = originalRef;
			req.displayName = displayName;
			req.missing = true;
			req.ambiguous = true;
			req.candidatePaths = matches;
			report.assets.push_back(req);

			ImportDiagnostic diag;
			diag.severity = ImportDiagnosticSeverity::Warning;
			diag.category = ImportDiagnosticCategory::MissingAsset;
			diag.location = locationLabel;
			diag.capabilityOrDependency = displayName;
			diag.detail = QStringLiteral("Multiple files named '%1' were found in the project archive (%2 candidates). Please relink explicitly.")
				.arg(displayName)
				.arg(matches.size());
			diag.assetKey = assetKey;
			report.diagnostics.push_back(diag);
			return {};
		}
	}

	// 3. Relative path on disk relative to source .als / .zip directory.
	if (!relRef.isEmpty() && !ctx.sourceBaseDir.isEmpty())
	{
		const QString relOnDisk = QDir::cleanPath(QDir(ctx.sourceBaseDir).filePath(relRef));
		if (QFileInfo::exists(relOnDisk) && QFileInfo(relOnDisk).isFile() && !isDangerousBinaryExtension(relOnDisk))
		{
			return stageDiskFile(relOnDisk);
		}
	}

	// 4. Absolute path on disk (only if it exists and is not a binary/plugin).
	if (!absRef.isEmpty() && QFileInfo(absRef).isAbsolute())
	{
		if (QFileInfo::exists(absRef) && QFileInfo(absRef).isFile() && !isDangerousBinaryExtension(absRef))
		{
			return stageDiskFile(absRef);
		}
	}

	// 5. Missing asset diagnostic (nonfatal).
	ctx.failedBySourceKey.insert(assetKey);
	ImportAssetRequirement req;
	req.key = assetKey;
	req.originalReference = originalRef;
	req.displayName = displayName;
	req.missing = true;
	report.assets.push_back(req);

	ImportDiagnostic diag;
	diag.severity = ImportDiagnosticSeverity::Warning;
	diag.category = ImportDiagnosticCategory::MissingAsset;
	diag.location = locationLabel;
	diag.capabilityOrDependency = displayName;
	diag.detail = QStringLiteral("Audio sample '%1' could not be found at '%2'. Relink it or import without this sample.")
		.arg(displayName, originalRef);
	diag.assetKey = assetKey;
	report.diagnostics.push_back(diag);
	return {};
}

bool hasNonEmptySessionClips(const QDomElement& trackEl)
{
	const QDomElement deviceChain = trackEl.firstChildElement(QStringLiteral("DeviceChain"));
	const QDomElement mainSeq = deviceChain.firstChildElement(QStringLiteral("MainSequencer"));
	const QDomElement slotList = mainSeq.firstChildElement(QStringLiteral("ClipSlotList"));
	if (slotList.isNull())
	{
		return false;
	}
	for (QDomElement slot = slotList.firstChildElement(QStringLiteral("ClipSlot"));
		!slot.isNull();
		slot = slot.nextSiblingElement(QStringLiteral("ClipSlot")))
	{
		const QDomElement clipSlot = slot.firstChildElement(QStringLiteral("ClipSlot"));
		const QDomElement value = clipSlot.firstChildElement(QStringLiteral("Value"));
		if (!value.firstChildElement(QStringLiteral("MidiClip")).isNull()
			|| !value.firstChildElement(QStringLiteral("AudioClip")).isNull())
		{
			return true;
		}
	}
	return false;
}

void inspectDeviceList(
	const QDomElement& devicesEl,
	AssetLookupContext& assetCtx,
	const QString& trackName,
	bool isInstrumentTrack,
	double projectBpm,
	std::optional<NativeProjectBuilder::PluginMatch>& matchedInstrumentOut,
	QVector<NativeProjectBuilder::EffectSpec>& matchedEffectsOut,
	ImportReport& report,
	int depth)
{
	if (devicesEl.isNull() || depth > 8)
	{
		return;
	}

	for (QDomElement dev = devicesEl.firstChildElement(); !dev.isNull(); dev = dev.nextSiblingElement())
	{
		const QString tag = dev.tagName();
		const bool enabled = readManualBool(dev, QStringLiteral("On"), true);
		const QString label = friendlyDeviceLabel(tag);
		const QString userName = childValue(dev, QStringLiteral("UserName")).trimmed();

		// 1. Third-party plugins (VST3 / VST2 / AU metadata matched safely via PluginCatalog)
		if (tag == QStringLiteral("PluginDevice") || tag == QStringLiteral("AuPluginDevice"))
		{
			const QDomElement pluginDesc = dev.firstChildElement(QStringLiteral("PluginDesc"));
			QString pluginName;
			QString manufacturer;
			QString formatLabel;
			QString nativeUid;
			std::optional<PluginFormat> preferredFormat;

			const QDomElement vst3 = pluginDesc.firstChildElement(QStringLiteral("Vst3PluginInfo"));
			const QDomElement vst2 = pluginDesc.firstChildElement(QStringLiteral("VstPluginInfo"));
			const QDomElement au = pluginDesc.firstChildElement(QStringLiteral("AuPluginInfo"));

			if (!vst3.isNull())
			{
				pluginName = childValue(vst3, QStringLiteral("Name"));
				nativeUid = childValue(vst3, QStringLiteral("Uid"));
				preferredFormat = PluginFormat::Vst3;
				formatLabel = QStringLiteral("VST3");
			}
			else if (!vst2.isNull())
			{
				pluginName = childValue(vst2, QStringLiteral("PlugName"));
				if (pluginName.isEmpty())
				{
					pluginName = childValue(vst2, QStringLiteral("FileName"));
				}
				nativeUid = childValue(vst2, QStringLiteral("UniqueId"));
				preferredFormat = PluginFormat::Vst2;
				formatLabel = QStringLiteral("VST2");
			}
			else if (!au.isNull())
			{
				pluginName = childValue(au, QStringLiteral("Name"));
				manufacturer = childValue(au, QStringLiteral("Manufacturer"));
				nativeUid = childValue(au, QStringLiteral("ComponentSubType"));
				formatLabel = QStringLiteral("Audio Unit");
			}

			if (pluginName.isEmpty())
			{
				pluginName = !userName.isEmpty() ? userName : QStringLiteral("Unknown Plugin");
			}

			const Plugin::Type pType = (isInstrumentTrack && !matchedInstrumentOut.has_value())
				? Plugin::Type::Instrument
				: Plugin::Type::Effect;

			const auto match = NativeProjectBuilder::matchInstalledPlugin(
				pluginName, nativeUid, preferredFormat, pType);
			if (match.has_value())
			{
				NativeProjectBuilder::PluginMatch pm;
				pm.hostDescriptorName = match->hostDescriptorName;
				pm.pluginKeyId = match->id;
				pm.format = match->format;

				if (pType == Plugin::Type::Instrument)
				{
					matchedInstrumentOut = pm;
				}
				else
				{
					matchedEffectsOut.push_back(NativeProjectBuilder::EffectSpec{pm, enabled, 1.0f});
				}
			}
			else
			{
				emitUnavailablePluginDiag(report, trackName, pluginName, manufacturer, formatLabel);
			}
			continue;
		}

		// 2. Rack / Group Traversal (AudioEffectGroupDevice, InstrumentGroupDevice)
		if (tag == QStringLiteral("AudioEffectGroupDevice") || tag == QStringLiteral("InstrumentGroupDevice"))
		{
			const bool isInstrumentRack = (tag == QStringLiteral("InstrumentGroupDevice"));
			const QDomElement branchesEl = dev.firstChildElement(QStringLiteral("Branches"));
			int branchCount = 0;
			int translatedBranches = 0;
			if (!branchesEl.isNull())
			{
				const QString branchTag = (tag == QStringLiteral("AudioEffectGroupDevice"))
					? QStringLiteral("AudioEffectBranch")
					: QStringLiteral("InstrumentBranch");
				for (QDomElement branch = branchesEl.firstChildElement(branchTag);
					!branch.isNull();
					branch = branch.nextSiblingElement(branchTag))
				{
					++branchCount;
					const QDomElement bdc = branch.firstChildElement(QStringLiteral("DeviceChain"));
					QDomElement innerChain = bdc.firstChildElement(QStringLiteral("AudioToAudioDeviceChain"));
					if (innerChain.isNull())
					{
						innerChain = bdc.firstChildElement(QStringLiteral("MidiToAudioDeviceChain"));
					}
					const QDomElement innerDevices = !innerChain.isNull()
						? innerChain.firstChildElement(QStringLiteral("Devices"))
						: bdc.firstChildElement(QStringLiteral("Devices"));
					if (!innerDevices.isNull())
					{
						++translatedBranches;
						if (isInstrumentRack && isInstrumentTrack)
						{
							// Give each Instrument Rack branch its own instrument slot so
							// 2nd+ branch instruments are queried as Instrument, not Effect.
							std::optional<NativeProjectBuilder::PluginMatch> branchInst;
							inspectDeviceList(
								innerDevices, assetCtx, trackName, true, projectBpm,
								branchInst, matchedEffectsOut, report, depth + 1);
							if (branchInst.has_value() && !matchedInstrumentOut.has_value())
							{
								matchedInstrumentOut = std::move(branchInst);
							}
						}
						else
						{
							inspectDeviceList(
								innerDevices, assetCtx, trackName, isInstrumentTrack, projectBpm,
								matchedInstrumentOut, matchedEffectsOut, report, depth + 1);
						}
					}
				}
			}

			ImportDiagnostic diag;
			diag.severity = ImportDiagnosticSeverity::Info;
			diag.category = ImportDiagnosticCategory::PartialConversion;
			diag.location = QStringLiteral("Track '%1'").arg(trackName);
			diag.capabilityOrDependency = label;
			diag.detail = (branchCount > 0)
				? QStringLiteral("Flattened Ableton '%1' (%2 branch(es) traversed). Parallel branch mixing and macro bindings are not preserved.")
					.arg(label)
					.arg(translatedBranches)
				: QStringLiteral("Ableton '%1' had no nested device chains to import.")
					.arg(label);
			report.diagnostics.push_back(diag);
			continue;
		}

		// 3. Stock Ableton Effects -> Native MXM Effects
		if (tag == QStringLiteral("Reverb") || tag == QStringLiteral("Hybrid") || tag == QStringLiteral("HybridReverb"))
		{
			double decayMs = readManualDouble(dev, QStringLiteral("DecayTime"), 1500.0);
			if (decayMs <= 0.0) { decayMs = 1500.0; }
			const float decaySec = static_cast<float>(decayMs > 50.0 ? decayMs / 1000.0 : decayMs);
			// Live 10+ uses DryWet; Live 9 uses MixDirect / MixDiffuse / MixReflect.
			float wet = 0.5f;
			if (!dev.firstChildElement(QStringLiteral("DryWet")).isNull())
			{
				wet = static_cast<float>(readManualDouble(dev, QStringLiteral("DryWet"), 0.5));
			}
			else
			{
				const double direct = std::max(0.0, readManualDouble(dev, QStringLiteral("MixDirect"), 1.0));
				const double diffuse = std::max(0.0, readManualDouble(dev, QStringLiteral("MixDiffuse"), 0.5));
				const double reflect = std::max(0.0, readManualDouble(dev, QStringLiteral("MixReflect"), 0.0));
				const double total = direct + diffuse + reflect;
				if (total > 1e-6)
				{
					wet = static_cast<float>(std::clamp((diffuse + reflect) / total, 0.0, 1.0));
				}
			}
			float lowpassHz = 10000.0f;
			if (!dev.firstChildElement(QStringLiteral("HiFilterFreq")).isNull())
			{
				lowpassHz = static_cast<float>(readManualDouble(dev, QStringLiteral("HiFilterFreq"), 10000.0));
			}
			else if (readManualBool(dev, QStringLiteral("ShelfHighOn"), false))
			{
				lowpassHz = static_cast<float>(readManualDouble(dev, QStringLiteral("ShelfHiFreq"), 10000.0));
			}
			matchedEffectsOut.push_back(NativeProjectBuilder::makeReverbEffect(decaySec, wet, lowpassHz, 0.0f, enabled));
			emitPartialDeviceDiag(report, trackName, label, QStringLiteral("ReverbSC"),
				QStringLiteral("decay %1 s, color %2 Hz, wet %3%")
					.arg(decaySec, 0, 'f', 2)
					.arg(std::llround(lowpassHz))
					.arg(std::llround(wet * 100.0f)));
			continue;
		}

		if (tag == QStringLiteral("Compressor2") || tag == QStringLiteral("GlueCompressor") || tag == QStringLiteral("Limiter"))
		{
			const bool isLimiter = (tag == QStringLiteral("Limiter"));
			const bool isGlue = (tag == QStringLiteral("GlueCompressor"));
			float threshDb = -12.0f;
			if (isLimiter)
			{
				threshDb = static_cast<float>(readManualDouble(dev, QStringLiteral("Ceiling"), -0.3));
			}
			else if (isGlue)
			{
				// GlueCompressor stores Threshold directly in dB (-40..0).
				threshDb = static_cast<float>(readManualDouble(dev, QStringLiteral("Threshold"), -12.0));
			}
			else
			{
				// Compressor2 stores Threshold as linear amplitude (0.000316..1.0).
				threshDb = linearToDb(readManualDouble(dev, QStringLiteral("Threshold"), 0.25));
			}
			const float ratio = isLimiter ? 20.0f : static_cast<float>(readManualDouble(dev, QStringLiteral("Ratio"), 4.0));
			const float attackMs = static_cast<float>(readManualDouble(dev, QStringLiteral("Attack"), isLimiter ? 1.0 : 10.0));
			const float releaseMs = static_cast<float>(readManualDouble(dev, QStringLiteral("Release"), 100.0));
			const float kneeDb = static_cast<float>(readManualDouble(dev, QStringLiteral("Knee"), 6.0));
			const float makeupDb = isGlue
				? static_cast<float>(readManualDouble(dev, QStringLiteral("Makeup"), 0.0))
				: static_cast<float>(readManualDouble(dev, QStringLiteral("Gain"), 0.0));
			const float wet = static_cast<float>(readManualDouble(dev, QStringLiteral("DryWet"), 1.0));
			const bool autoMakeup = !isLimiter && readManualBool(dev, QStringLiteral("GainCompensation"), false);
			const float autoRelease = (!isLimiter && readManualBool(dev, QStringLiteral("AutoReleaseControlOnOff"), false)) ? 100.0f : 0.0f;
			const int peakMode = static_cast<int>(std::llround(readManualDouble(dev, QStringLiteral("Model"), 0.0)));
			const int lookAheadIdx = static_cast<int>(std::llround(readManualDouble(dev, QStringLiteral("LookAhead"), 0.0)));
			const float lookaheadMs = (lookAheadIdx == 2) ? 10.0f : ((lookAheadIdx == 1) ? 1.0f : 0.0f);
			matchedEffectsOut.push_back(NativeProjectBuilder::makeCompressorEffect(
				threshDb, ratio, attackMs, releaseMs, kneeDb, makeupDb, wet, enabled, isLimiter,
				autoMakeup, autoRelease, peakMode, lookaheadMs));
			emitPartialDeviceDiag(report, trackName, label, QStringLiteral("Compressor"),
				QStringLiteral("thresh %1 dB, ratio %2:1, mix %3%")
					.arg(threshDb, 0, 'f', 1)
					.arg(ratio, 0, 'f', 1)
					.arg(std::llround(wet * 100.0f)));
			continue;
		}

		if (tag == QStringLiteral("Eq8"))
		{
			int droppedBands = 0;
			matchedEffectsOut.push_back(translateEq8(dev, enabled, &droppedBands));
			if (droppedBands > 0)
			{
				ImportDiagnostic diag;
				diag.severity = ImportDiagnosticSeverity::Warning;
				diag.category = ImportDiagnosticCategory::PartialConversion;
				diag.location = QStringLiteral("Track '%1'").arg(trackName);
				diag.capabilityOrDependency = label;
				diag.detail = QStringLiteral("Translated Ableton 'EQ Eight' to native MXM 'Equalizer', dropping %1 extra band(s) beyond MXM's supported filter/peak slots.")
					.arg(droppedBands);
				report.diagnostics.push_back(diag);
			}
			else
			{
				emitPartialDeviceDiag(report, trackName, label, QStringLiteral("Equalizer"), QStringLiteral("EQ Eight bands mapped"));
			}
			continue;
		}

		if (tag == QStringLiteral("FilterEQ3"))
		{
			matchedEffectsOut.push_back(translateFilterEq3(dev, enabled));
			emitPartialDeviceDiag(report, trackName, label, QStringLiteral("Equalizer"), QStringLiteral("3-band shelf/peak mapped"));
			continue;
		}

		if (tag == QStringLiteral("Delay") || tag == QStringLiteral("CrossDelay")
			|| tag == QStringLiteral("SimpleDelay") || tag == QStringLiteral("PingPongDelay")
			|| tag == QStringLiteral("FilterDelay"))
		{
			auto readDelayMs = [&](const QString& syncTag, const QString& enumTag,
				const QString& msTag, const QStringList& altTags, float fallbackMs) -> float {
				if (!dev.firstChildElement(syncTag).isNull())
				{
					if (readManualBool(dev, syncTag, false))
					{
						const int beatEnum = static_cast<int>(std::llround(readManualDouble(dev, enumTag, 3.0)));
						return abletonBeatDelayToSeconds(beatEnum, projectBpm) * 1000.0f;
					}
					return static_cast<float>(readManualDouble(dev, msTag, fallbackMs));
				}
				for (const QString& alt : altTags)
				{
					if (!dev.firstChildElement(alt).isNull())
					{
						const double raw = readManualDouble(dev, alt, fallbackMs);
						// Only convert fractional sub-second values (< 1.0) to ms;
						// values >= 1.0 (including 1..10 ms) stay in milliseconds.
						return static_cast<float>((raw > 0.0 && raw < 1.0) ? (raw * 1000.0) : raw);
					}
				}
				return fallbackMs;
			};

			const float delayMsL = readDelayMs(
				QStringLiteral("SyncModeLeft"), QStringLiteral("BeatDelayEnumL"), QStringLiteral("MsDelayLeft"),
				{ QStringLiteral("DelayLine_TimeL"), QStringLiteral("DelayLineL"), QStringLiteral("TimeL") },
				250.0f);
			const bool linked = readManualBool(dev, QStringLiteral("Linked"), false);
			const float delayMsR = linked
				? delayMsL
				: readDelayMs(
					QStringLiteral("SyncModeRight"), QStringLiteral("BeatDelayEnumR"), QStringLiteral("MsDelayRight"),
					{ QStringLiteral("DelayLine_TimeR"), QStringLiteral("DelayLineR"), QStringLiteral("TimeR") },
					delayMsL);
			const float fbL = static_cast<float>(readManualDouble(dev, QStringLiteral("Feedback"), 0.35));
			const float fbR = static_cast<float>(readManualDouble(dev, QStringLiteral("FeedbackR"), fbL));
			const float wet = static_cast<float>(readManualDouble(dev, QStringLiteral("DryWet"), 0.35));
			const bool isCross = (tag == QStringLiteral("CrossDelay") || tag == QStringLiteral("PingPongDelay"));

			NativeProjectBuilder::StereoDelaySpec sd;
			sd.delayMsL = delayMsL;
			sd.delayMsR = delayMsR;
			sd.feedbackL = fbL;
			sd.feedbackR = fbR;
			sd.crossFeedback = isCross;
			sd.wetMix = wet;
			sd.enabled = enabled;

			bool usedLadspa = false;
			matchedEffectsOut.push_back(NativeProjectBuilder::makeStereoDelayEffect(sd, &usedLadspa));
			if (usedLadspa)
			{
				emitPartialDeviceDiag(report, trackName, label, QStringLiteral("TAP Stereo Echo (LADSPA)"),
					QStringLiteral("L %1 ms, R %2 ms, fb %3%, cross %4, wet %5%; note offsets/feedback filter not modeled")
						.arg(std::llround(delayMsL))
						.arg(std::llround(delayMsR))
						.arg(std::llround(fbL * 100.0f))
						.arg(isCross ? QStringLiteral("on") : QStringLiteral("off"))
						.arg(std::llround(wet * 100.0f)));
			}
			else
			{
				emitPartialDeviceDiag(report, trackName, label, QStringLiteral("Delay"),
					QStringLiteral("LADSPA tap_stereo_echo unavailable; fell back to mono Delay (L %1 s, fb %2%, wet %3%)")
						.arg(delayMsL / 1000.0f, 0, 'f', 3)
						.arg(std::llround(fbL * 100.0f))
						.arg(std::llround(wet * 100.0f)));
			}
			continue;
		}

		if (tag == QStringLiteral("AutoFilter"))
		{
			float cutoffHz = 1000.0f;
			if (!dev.firstChildElement(QStringLiteral("Frequency")).isNull())
			{
				// Live 10+ stores AutoFilter Frequency directly in Hz.
				cutoffHz = static_cast<float>(readManualDouble(dev, QStringLiteral("Frequency"), 1000.0));
			}
			else
			{
				// Live 9 stores AutoFilter Cutoff as MIDI pitch (20..135).
				cutoffHz = midiPitchToHz(readManualDouble(dev, QStringLiteral("Cutoff"), 83.0));
			}
			const float rawRes = static_cast<float>(readManualDouble(dev, QStringLiteral("Resonance"), 0.0));
			// Map Ableton Resonance [0..1.25] cleanly onto DualFilter Q [0.5..10.0].
			const float q = std::clamp(0.5f + rawRes * 4.5f, 0.5f, 10.0f);
			const int abletonType = static_cast<int>(std::llround(readManualDouble(dev, QStringLiteral("FilterType"), 0.0)));
			// DualFilterControls indices: 0=LP, 1=HP, 2=BP csg, 4=Notch.
			const int mxmFilterType = (abletonType == 3) ? 4 : std::clamp(abletonType, 0, 2);
			const float wet = static_cast<float>(readManualDouble(dev, QStringLiteral("DryWet"), 1.0));
			matchedEffectsOut.push_back(NativeProjectBuilder::makeDualFilterEffect(cutoffHz, q, mxmFilterType, wet, enabled));
			emitPartialDeviceDiag(report, trackName, label, QStringLiteral("Dual Filter"),
				QStringLiteral("cutoff %1 Hz, Q %2").arg(std::llround(cutoffHz)).arg(q, 0, 'f', 2));
			continue;
		}

		if (tag == QStringLiteral("Phaser") || tag == QStringLiteral("PhaserNew"))
		{
			NativeProjectBuilder::PhaserSpec ph;
			ph.centerFreqHz = static_cast<float>(readManualDouble(dev, QStringLiteral("CenterFrequency"), 1000.0));
			ph.modDepthNorm = static_cast<float>(readManualDouble(dev, QStringLiteral("LfoAmount"), 0.0));
			double rateHz = readManualDouble(dev, QStringLiteral("Lfo_Rate"), -1.0);
			if (rateHz < 0.0) { rateHz = readManualDouble(dev, QStringLiteral("LfoFrequency"), -1.0); }
			if (rateHz < 0.0) { rateHz = readManualDouble(dev, QStringLiteral("ModRate"), 0.5); }
			ph.modRateHz = static_cast<float>(rateHz);
			ph.feedback = static_cast<float>(readManualDouble(dev, QStringLiteral("Feedback"), 0.0));
			const int poles = !dev.firstChildElement(QStringLiteral("PoleCount")).isNull()
				? static_cast<int>(std::llround(readManualDouble(dev, QStringLiteral("PoleCount"), 4.0)))
				: static_cast<int>(std::llround(readManualDouble(dev, QStringLiteral("Poles"), 4.0)));
			ph.stages = std::clamp(poles, 1, 12);
			ph.stereoPhaseDeg = static_cast<float>(readManualDouble(dev, QStringLiteral("LfoPhaseOffset"), 180.0));
			ph.wetMix = static_cast<float>(readManualDouble(dev, QStringLiteral("DryWet"), 0.5));
			ph.enabled = enabled;

			bool usedLadspa = false;
			matchedEffectsOut.push_back(NativeProjectBuilder::makePhaserEffect(ph, &usedLadspa));
			if (usedLadspa)
			{
				emitPartialDeviceDiag(report, trackName, label, QStringLiteral("Calf Phaser (LADSPA)"),
					QStringLiteral("freq %1 Hz, stages %2, fb %3%, wet %4%; Q/SecondOrder/LFO shape may differ")
						.arg(std::llround(ph.centerFreqHz))
						.arg(ph.stages)
						.arg(std::llround(ph.feedback * 100.0f))
						.arg(std::llround(ph.wetMix * 100.0f)));
			}
			else
			{
				emitPartialDeviceDiag(report, trackName, label, QStringLiteral("Flanger"),
					QStringLiteral("LADSPA Calf Phaser unavailable; fell back to Flanger (fb %1%, wet %2%)")
						.arg(std::llround(ph.feedback * 100.0f))
						.arg(std::llround(ph.wetMix * 100.0f)));
			}
			continue;
		}

		if (tag == QStringLiteral("Chorus") || tag == QStringLiteral("Chorus2")
			|| tag == QStringLiteral("Flanger"))
		{
			const float delayMs = static_cast<float>(readManualDouble(dev, QStringLiteral("DelayTime"), 2.0));
			const float lfoRateHz = static_cast<float>(readManualDouble(dev, QStringLiteral("Lfo_Rate"), 0.5));
			const float lfoAmt = static_cast<float>(readManualDouble(dev, QStringLiteral("Lfo_Amount"), 0.001));
			const float fb = static_cast<float>(readManualDouble(dev, QStringLiteral("Feedback"), 0.2));
			const float wet = static_cast<float>(readManualDouble(dev, QStringLiteral("DryWet"), 0.5));
			matchedEffectsOut.push_back(NativeProjectBuilder::makeFlangerEffect(delayMs, lfoRateHz, lfoAmt, fb, wet, enabled));
			emitPartialDeviceDiag(report, trackName, label, QStringLiteral("Flanger"), QStringLiteral("modulation mapped"));
			continue;
		}

		if (tag == QStringLiteral("Redux") || tag == QStringLiteral("Redux2"))
		{
			const float rawBits = static_cast<float>(readManualDouble(dev, QStringLiteral("BitDepth"), 8.0));
			const float effectiveBits = std::clamp(std::isfinite(rawBits) ? rawBits : 8.0f, 1.0f, 8.0f);
			const float sr = static_cast<float>(readManualDouble(dev, QStringLiteral("SampleRate"), 22050.0));
			const float wet = static_cast<float>(readManualDouble(dev, QStringLiteral("DryWet"), 1.0));
			matchedEffectsOut.push_back(NativeProjectBuilder::makeBitcrushEffect(effectiveBits, sr, 0.0f, wet, enabled));
			emitPartialDeviceDiag(report, trackName, label, QStringLiteral("Bitcrush"),
				QStringLiteral("%1-bit, %2 Hz").arg(effectiveBits, 0, 'f', 1).arg(std::llround(sr)));
			continue;
		}

		if (tag == QStringLiteral("Saturator") || tag == QStringLiteral("Overdrive"))
		{
			float driveDb = 6.0f;
			if (tag == QStringLiteral("Overdrive"))
			{
				// Ableton Overdrive stores Drive as 0..100 (%). Map linearly onto 0..24 dB.
				const double rawDrive = std::clamp(readManualDouble(dev, QStringLiteral("Drive"), 50.0), 0.0, 100.0);
				driveDb = static_cast<float>((rawDrive / 100.0) * 24.0);
			}
			else
			{
				driveDb = static_cast<float>(readManualDouble(dev, QStringLiteral("PreDrive"),
					readManualDouble(dev, QStringLiteral("Drive"), 6.0)));
			}
			const float outDb = static_cast<float>(readManualDouble(dev, QStringLiteral("PostClip"), 0.0));
			const float wet = static_cast<float>(readManualDouble(dev, QStringLiteral("DryWet"), 1.0));
			matchedEffectsOut.push_back(NativeProjectBuilder::makeDistortionEffect(driveDb, outDb, wet, enabled));
			emitPartialDeviceDiag(report, trackName, label, QStringLiteral("Slew Distortion"),
				QStringLiteral("drive %1 dB").arg(driveDb, 0, 'f', 1));
			continue;
		}

		if (tag == QStringLiteral("StereoGain"))
		{
			const float gainDb = linearToDb(readManualDouble(dev, QStringLiteral("Gain"), 1.0));
			const float pan = static_cast<float>(readManualDouble(dev, QStringLiteral("Balance"), 0.0));
			const float width = static_cast<float>(readManualDouble(dev, QStringLiteral("StereoWidth"), 1.0));
			matchedEffectsOut.push_back(NativeProjectBuilder::makeAmplifierEffect(gainDb, pan, enabled));
			if (std::abs(width - 1.0f) > 0.02f)
			{
				matchedEffectsOut.push_back(NativeProjectBuilder::makeStereoEnhancerEffect(width, enabled));
				emitPartialDeviceDiag(report, trackName, label, QStringLiteral("Amplifier + StereoEnhancer"),
					QStringLiteral("gain %1 dB, width %2").arg(gainDb, 0, 'f', 1).arg(width, 0, 'f', 2));
			}
			else
			{
				emitPartialDeviceDiag(report, trackName, label, QStringLiteral("Amplifier"),
					QStringLiteral("gain %1 dB").arg(gainDb, 0, 'f', 1));
			}
			continue;
		}

		if (tag == QStringLiteral("FrequencyShifter") || tag == QStringLiteral("Shifter"))
		{
			const float shiftHz = static_cast<float>(readManualDouble(dev, QStringLiteral("Coarse"), 0.0))
				+ static_cast<float>(readManualDouble(dev, QStringLiteral("Fine"), 0.0));
			const float wet = static_cast<float>(readManualDouble(dev, QStringLiteral("DryWet"), 1.0));
			matchedEffectsOut.push_back(NativeProjectBuilder::makeFrequencyShifterEffect(shiftHz, wet, enabled));
			emitPartialDeviceDiag(report, trackName, label, QStringLiteral("FrequencyShifter"),
				QStringLiteral("shift %1 Hz").arg(shiftHz, 0, 'f', 1));
			continue;
		}

		if (tag == QStringLiteral("MultibandDynamics"))
		{
			NativeProjectBuilder::MultibandCompressorSpec mb;
			mb.depth = static_cast<float>(readManualDouble(dev, QStringLiteral("GlobalAmount"),
				readManualDouble(dev, QStringLiteral("Amount"), 1.0)));
			mb.time = static_cast<float>(readManualDouble(dev, QStringLiteral("GlobalTime"),
				readManualDouble(dev, QStringLiteral("Time"), 1.0)));
			mb.outVol = static_cast<float>(readManualDouble(dev, QStringLiteral("OutputGain"), 0.0));
			mb.split1 = static_cast<float>(readManualDouble(dev, QStringLiteral("SplitMidHigh"), 2500.0));
			mb.split2 = static_cast<float>(readManualDouble(dev, QStringLiteral("SplitLowMid"), 120.0));
			mb.split1Enabled = readManualBool(dev, QStringLiteral("SplitMidHighOn"), true);
			mb.split2Enabled = readManualBool(dev, QStringLiteral("SplitLowMidOn"), true);
			mb.band1Enabled = readManualBool(dev, QStringLiteral("ActiveHigh"), true);
			mb.band2Enabled = readManualBool(dev, QStringLiteral("ActiveMid"), true);
			mb.band3Enabled = readManualBool(dev, QStringLiteral("ActiveLow"), true);
			mb.inHigh = static_cast<float>(readManualDouble(dev, QStringLiteral("InputGainHigh"), 0.0));
			mb.inMid = static_cast<float>(readManualDouble(dev, QStringLiteral("InputGainMid"), 0.0));
			mb.inLow = static_cast<float>(readManualDouble(dev, QStringLiteral("InputGainLow"), 0.0));
			mb.outHigh = static_cast<float>(readManualDouble(dev, QStringLiteral("GainHigh"), 0.0));
			mb.outMid = static_cast<float>(readManualDouble(dev, QStringLiteral("GainMid"), 0.0));
			mb.outLow = static_cast<float>(readManualDouble(dev, QStringLiteral("GainLow"), 0.0));
			mb.aThreshH = static_cast<float>(readManualDouble(dev, QStringLiteral("AboveThresholdHigh"), -20.0));
			mb.aThreshM = static_cast<float>(readManualDouble(dev, QStringLiteral("AboveThresholdMid"), -20.0));
			mb.aThreshL = static_cast<float>(readManualDouble(dev, QStringLiteral("AboveThresholdLow"), -20.0));
			mb.bThreshH = static_cast<float>(readManualDouble(dev, QStringLiteral("BelowThresholdHigh"), -60.0));
			mb.bThreshM = static_cast<float>(readManualDouble(dev, QStringLiteral("BelowThresholdMid"), -60.0));
			mb.bThreshL = static_cast<float>(readManualDouble(dev, QStringLiteral("BelowThresholdLow"), -60.0));
			mb.aRatioH = abletonMbRatioToLomm(readManualDouble(dev, QStringLiteral("AboveRatioHigh"), 0.0));
			mb.aRatioM = abletonMbRatioToLomm(readManualDouble(dev, QStringLiteral("AboveRatioMid"), 0.0));
			mb.aRatioL = abletonMbRatioToLomm(readManualDouble(dev, QStringLiteral("AboveRatioLow"), 0.0));
			mb.bRatioH = abletonMbRatioToLomm(readManualDouble(dev, QStringLiteral("BelowRatioHigh"), 0.0));
			mb.bRatioM = abletonMbRatioToLomm(readManualDouble(dev, QStringLiteral("BelowRatioMid"), 0.0));
			mb.bRatioL = abletonMbRatioToLomm(readManualDouble(dev, QStringLiteral("BelowRatioLow"), 0.0));
			mb.atkH = static_cast<float>(readManualDouble(dev, QStringLiteral("AttackHigh"), 5.0));
			mb.atkM = static_cast<float>(readManualDouble(dev, QStringLiteral("AttackMid"), 10.0));
			mb.atkL = static_cast<float>(readManualDouble(dev, QStringLiteral("AttackLow"), 50.0));
			mb.relH = static_cast<float>(readManualDouble(dev, QStringLiteral("ReleaseHigh"), 100.0));
			mb.relM = static_cast<float>(readManualDouble(dev, QStringLiteral("ReleaseMid"), 200.0));
			mb.relL = static_cast<float>(readManualDouble(dev, QStringLiteral("ReleaseLow"), 300.0));
			mb.knee = readManualBool(dev, QStringLiteral("SoftKnee"), true) ? 6.0f : 0.0f;
			mb.enabled = enabled;
			matchedEffectsOut.push_back(NativeProjectBuilder::makeMultibandCompressorEffect(mb));
			emitPartialDeviceDiag(report, trackName, label, QStringLiteral("LOMM"),
				QStringLiteral("splits %1/%2 Hz, depth %3%")
					.arg(std::llround(mb.split2))
					.arg(std::llround(mb.split1))
					.arg(std::llround(mb.depth * 100.0f)));
			continue;
		}

		if (tag == QStringLiteral("Gate"))
		{
			const float threshDb = linearToDb(readManualDouble(dev, QStringLiteral("Threshold"), 0.1));
			const float attackMs = static_cast<float>(readManualDouble(dev, QStringLiteral("Attack"), 2.0));
			const float releaseMs = static_cast<float>(readManualDouble(dev, QStringLiteral("Release"), 80.0));
			matchedEffectsOut.push_back(NativeProjectBuilder::makeCompressorEffect(
				threshDb, 10.0f, attackMs, releaseMs, 3.0f, 0.0f, 1.0f, enabled, false));
			emitPartialDeviceDiag(report, trackName, label, QStringLiteral("Compressor"),
				QStringLiteral("gate approximation, thresh %1 dB").arg(threshDb, 0, 'f', 1));
			continue;
		}

		// 4. Stock Ableton Instruments -> Native MXM Instruments
		if (tag == QStringLiteral("OriginalSimpler") || tag == QStringLiteral("Simpler"))
		{
			const QDomElement sampleRef = findFirstNestedElement(dev, QStringLiteral("SampleRef"));
			const QDomElement fileRef = !sampleRef.isNull()
				? sampleRef.firstChildElement(QStringLiteral("FileRef"))
				: QDomElement();
			const QString relPath = childValue(fileRef, QStringLiteral("RelativePath"));
			const QString absPath = childValue(fileRef, QStringLiteral("Path"));
			const QString stagedSrc = resolveAndStageAsset(
				assetCtx,
				relPath,
				absPath,
				QStringLiteral("Track '%1' / Simpler").arg(trackName),
				report);

			if (!stagedSrc.isEmpty())
			{
				const bool looped = readManualBool(dev, QStringLiteral("LoopOn"), false);
				if (!matchedInstrumentOut.has_value())
				{
					matchedInstrumentOut = NativeProjectBuilder::makeSampleInstrument(stagedSrc, looped, 0.0f, 1.0f);
				}
				emitPartialDeviceDiag(report, trackName, label, QStringLiteral("AudioFileProcessor"),
					QStringLiteral("sample staged"));
			}
			else
			{
				emitUnsupportedDeviceDiag(report, trackName, label,
					QStringLiteral("Ableton '%1' sample reference could not be resolved; fallback instrument used.").arg(label));
			}
			continue;
		}

		if (tag == QStringLiteral("Operator"))
		{
			if (!matchedInstrumentOut.has_value())
			{
				matchedInstrumentOut = NativeProjectBuilder::makeFmSynthInstrument();
			}
			emitPartialDeviceDiag(report, trackName, label, QStringLiteral("OpulenZ"), QStringLiteral("FM synth approximation"));
			continue;
		}

		if (tag == QStringLiteral("UltraAnalog") || tag == QStringLiteral("InstrumentVector")
			|| tag == QStringLiteral("Wavetable") || tag == QStringLiteral("Drift"))
		{
			if (!matchedInstrumentOut.has_value())
			{
				matchedInstrumentOut = NativeProjectBuilder::makeAnalogSynthInstrument();
			}
			emitPartialDeviceDiag(report, trackName, label, QStringLiteral("TripleOscillator"), QStringLiteral("subtractive synth approximation"));
			continue;
		}

		// 5. Truly unsupported native Ableton devices & mandatory catch-all (zero silent omissions!)
		if (isKnownAbletonNativeDevice(tag))
		{
			emitUnsupportedDeviceDiag(report, trackName, label,
				QStringLiteral("Ableton Live device '%1' has no exact native MXM equivalent and was omitted.").arg(label));
		}
		else
		{
			const QString detailName = !userName.isEmpty()
				? QStringLiteral("%1 (%2)").arg(tag, userName)
				: tag;
			emitUnsupportedDeviceDiag(report, trackName, detailName,
				QStringLiteral("Unrecognized Ableton device '%1' has no native MXM mapping and was omitted.").arg(detailName));
		}
	}
}

void inspectDevices(
	const QDomElement& trackEl,
	AssetLookupContext& assetCtx,
	const QString& trackName,
	bool isInstrumentTrack,
	double projectBpm,
	std::optional<NativeProjectBuilder::PluginMatch>& matchedInstrumentOut,
	QVector<NativeProjectBuilder::EffectSpec>& matchedEffectsOut,
	ImportReport& report)
{
	const QDomElement deviceChain = trackEl.firstChildElement(QStringLiteral("DeviceChain"));
	const QDomElement innerChain = deviceChain.firstChildElement(QStringLiteral("DeviceChain"));
	const QDomElement devicesEl = innerChain.firstChildElement(QStringLiteral("Devices"));
	inspectDeviceList(
		devicesEl, assetCtx, trackName, isInstrumentTrack, projectBpm,
		matchedInstrumentOut, matchedEffectsOut, report, 0);
}

void parseMixerSends(
	const QDomElement& mixerEl,
	int fromChannel,
	bool isReturnChannel,
	const QString& trackName,
	const QVector<int>& returnOrderToMixerChannel,
	const QMap<int, int>& returnTrackIdToMixerChannel,
	NativeProjectBuilder& builder,
	ImportReport& report)
{
	const QDomElement sendsEl = mixerEl.firstChildElement(QStringLiteral("Sends"));
	if (sendsEl.isNull())
	{
		return;
	}
	int sendIdx = 0;
	for (QDomElement holder = sendsEl.firstChildElement(QStringLiteral("TrackSendHolder"));
		!holder.isNull();
		holder = holder.nextSiblingElement(QStringLiteral("TrackSendHolder")))
	{
		if (!readManualBool(holder, QStringLiteral("Active"), true))
		{
			++sendIdx;
			continue;
		}
		const float amount = static_cast<float>(readManualDouble(holder, QStringLiteral("Send"), 0.0));
		int targetCh = -1;
		if (holder.hasAttribute(QStringLiteral("Id")))
		{
			const int idAttr = holder.attribute(QStringLiteral("Id")).toInt();
			if (returnTrackIdToMixerChannel.contains(idAttr))
			{
				targetCh = returnTrackIdToMixerChannel.value(idAttr);
			}
		}
		if (targetCh < 0 && sendIdx >= 0 && sendIdx < returnOrderToMixerChannel.size())
		{
			targetCh = returnOrderToMixerChannel.at(sendIdx);
		}
		const bool validDirection = !isReturnChannel || (targetCh > fromChannel);
		if (targetCh >= 0 && targetCh != fromChannel && amount > 0.0f)
		{
			if (validDirection)
			{
				builder.addMixerSend(fromChannel, targetCh, amount);
			}
			else
			{
				ImportDiagnostic diag;
				diag.severity = ImportDiagnosticSeverity::Warning;
				diag.category = ImportDiagnosticCategory::UnsupportedFeature;
				diag.location = QStringLiteral("Return Track '%1'").arg(trackName);
				diag.capabilityOrDependency = QStringLiteral("Return-to-Return Send");
				diag.detail = QStringLiteral("Omitted backwards send from mixer channel %1 to channel %2 to prevent feedback routing cycles.")
					.arg(fromChannel)
					.arg(targetCh);
				report.diagnostics.push_back(diag);
			}
		}
		++sendIdx;
	}
}

void parseAutomationEnvelopes(
	const QDomElement& trackEl,
	const QString& trackName,
	const QString& groupId,
	NativeProjectBuilder& builder,
	ImportReport& report)
{
	const QDomElement autoEnvContainer = trackEl.firstChildElement(QStringLiteral("AutomationEnvelopes"));
	const QDomElement envelopesEl = autoEnvContainer.firstChildElement(QStringLiteral("Envelopes"));
	if (envelopesEl.isNull())
	{
		return;
	}

	QVector<NativeProjectBuilder::AutomationClipSpec> clips;
	int envIdx = 0;
	for (QDomElement env = envelopesEl.firstChildElement(QStringLiteral("AutomationEnvelope"));
		!env.isNull();
		env = env.nextSiblingElement(QStringLiteral("AutomationEnvelope")))
	{
		const QDomElement automation = env.firstChildElement(QStringLiteral("Automation"));
		const QDomElement events = automation.firstChildElement(QStringLiteral("Events"));
		if (events.isNull())
		{
			continue;
		}

		QVector<NativeProjectBuilder::AutomationNodeSpec> nodes;
		int maxTick = kTicksPerBeat * 4;
		for (QDomElement ev = events.firstChildElement(QStringLiteral("FloatEvent"));
			!ev.isNull();
			ev = ev.nextSiblingElement(QStringLiteral("FloatEvent")))
		{
			const double timeBeats = ev.attribute(QStringLiteral("Time"), QStringLiteral("0")).toDouble();
			const float val = ev.attribute(QStringLiteral("Value"), QStringLiteral("0")).toFloat();
			const int tick = beatsToTicks(timeBeats);
			if (tick > maxTick)
			{
				maxTick = tick;
			}
			nodes.push_back(NativeProjectBuilder::AutomationNodeSpec{tick, val});
		}

		if (nodes.isEmpty())
		{
			continue;
		}

		NativeProjectBuilder::AutomationClipSpec clip;
		clip.name = QStringLiteral("%1 Env %2").arg(trackName).arg(++envIdx);
		clip.posTicks = 0;
		clip.lenTicks = std::max(DefaultTicksPerBar, maxTick);
		clip.nodes = std::move(nodes);
		clips.push_back(std::move(clip));

		ImportDiagnostic diag;
		diag.severity = ImportDiagnosticSeverity::Warning;
		diag.category = ImportDiagnosticCategory::PartialConversion;
		diag.location = QStringLiteral("Track '%1'").arg(trackName);
		diag.capabilityOrDependency = QStringLiteral("Automation Envelope");
		diag.detail = QStringLiteral("Automation keyframes for '%1' were imported as an unlinked automation clip; target parameter binding must be reassigned in MXM.")
			.arg(clip.name);
		report.diagnostics.push_back(diag);
	}

	if (!clips.isEmpty())
	{
		NativeProjectBuilder::AutomationTrackSpec atSpec;
		atSpec.name = QStringLiteral("%1 Automation").arg(trackName);
		atSpec.groupId = groupId;
		atSpec.clips = std::move(clips);
		builder.addAutomationTrack(atSpec);
	}
}

bool convertLiveSetXml(
	const QByteArray& rawAlsBytes,
	AssetLookupContext& assetCtx,
	const ProjectLoadCallbacks& callbacks,
	ImportReport& report)
{
	if (callbacks.isCancelled && callbacks.isCancelled())
	{
		report.cancelled = true;
		return false;
	}

	if (callbacks.onPhase)
	{
		callbacks.onPhase(QStringLiteral("Decompressing Ableton Live Set..."));
	}

	QByteArray xmlBytes;
	QString decompressErr;
	if (!ArchiveUtil::gzipDecompressBounded(
		rawAlsBytes, kMaxAlsXmlBytes, xmlBytes, &decompressErr, kMaxAlsCompressionRatio))
	{
		report.fatalError = true;
		report.fatalErrorMessage = decompressErr.isEmpty()
			? QStringLiteral("Could not decompress Ableton Live Set (.als).")
			: decompressErr;
		return false;
	}

	if (callbacks.isCancelled && callbacks.isCancelled())
	{
		report.cancelled = true;
		return false;
	}

	if (callbacks.onPhase)
	{
		callbacks.onPhase(QStringLiteral("Parsing Ableton Live Set XML..."));
	}

	QDomDocument doc;
	QString xmlErrMsg;
	int xmlErrLine = 0;
	int xmlErrCol = 0;
	if (!static_cast<bool>(doc.setContent(xmlBytes, &xmlErrMsg, &xmlErrLine, &xmlErrCol)))
	{
		report.fatalError = true;
		report.fatalErrorMessage = QStringLiteral("The Ableton Live Set XML is malformed (line %1, column %2): %3")
			.arg(xmlErrLine)
			.arg(xmlErrCol)
			.arg(xmlErrMsg);
		return false;
	}

	const QDomElement root = doc.documentElement();
	if (root.isNull() || root.tagName() != QStringLiteral("Ableton"))
	{
		report.fatalError = true;
		report.fatalErrorMessage = QStringLiteral("This file is not a valid Ableton Live Set (missing <Ableton> root element).");
		return false;
	}

	report.sourceVersion = root.attribute(QStringLiteral("Creator"), QStringLiteral("Ableton Live"));
	const QDomElement liveSet = root.firstChildElement(QStringLiteral("LiveSet"));
	if (liveSet.isNull())
	{
		report.fatalError = true;
		report.fatalErrorMessage = QStringLiteral("This Ableton Live Set is missing its <LiveSet> data.");
		return false;
	}

	NativeProjectBuilder builder;
	double projectBpm = 120.0;

	// Live 9–11 use <MasterTrack>; Live 12 uses <MainTrack>.
	QDomElement masterTrack = liveSet.firstChildElement(QStringLiteral("MainTrack"));
	if (masterTrack.isNull())
	{
		masterTrack = liveSet.firstChildElement(QStringLiteral("MasterTrack"));
	}

	if (!masterTrack.isNull())
	{
		const QDomElement dc = masterTrack.firstChildElement(QStringLiteral("DeviceChain"));
		const QDomElement mixer = dc.firstChildElement(QStringLiteral("Mixer"));
		if (!mixer.isNull())
		{
			projectBpm = readManualDouble(mixer, QStringLiteral("Tempo"), 120.0);
			builder.setTempo(projectBpm);

			const double masterVol = readManualDouble(mixer, QStringLiteral("Volume"), 1.0);
			builder.setMasterVolume(static_cast<float>(masterVol * 100.0));
			builder.addMixerChannel(0, QStringLiteral("Master"), static_cast<float>(masterVol), false, false);

			const QDomElement timeSig = mixer.firstChildElement(QStringLiteral("TimeSignature"));
			const QDomElement tsEnv = timeSig.firstChildElement(QStringLiteral("TimeSignatures"));
			const QDomElement remote = tsEnv.firstChildElement(QStringLiteral("RemoteableTimeSignature"));
			if (!remote.isNull())
			{
				const int num = childValue(remote, QStringLiteral("Numerator"), QStringLiteral("4")).toInt();
				const int den = childValue(remote, QStringLiteral("Denominator"), QStringLiteral("4")).toInt();
				if (num > 0 && den > 0)
				{
					builder.setTimeSignature(num, den);
				}
			}
		}
	}

	const QDomElement tracksEl = liveSet.firstChildElement(QStringLiteral("Tracks"));
	if (!tracksEl.isNull())
	{
		// Pass 1: register GroupTrack -> TrackGroup and ReturnTrack -> auxiliary mixer channel.
		QMap<int, QString> groupTrackIdToGroupId;
		QVector<int> returnOrderToMixerChannel;
		QMap<int, int> returnTrackIdToMixerChannel;
		QVector<std::tuple<int, QString, QDomElement>> returnMixers;
		int nextMixerChannel = 1;

		for (QDomElement trackEl = tracksEl.firstChildElement(); !trackEl.isNull(); trackEl = trackEl.nextSiblingElement())
		{
			const QString tag = trackEl.tagName();
			const int trackId = trackEl.attribute(QStringLiteral("Id"), QStringLiteral("-1")).toInt();
			if (tag == QStringLiteral("GroupTrack"))
			{
				const QString groupName = readTrackName(trackEl, QStringLiteral("Group"));
				const QString colorHex = abletonColorToHex(childValue(trackEl, QStringLiteral("Color"), QStringLiteral("-1")).toInt());
				const int parentGroupId = childValue(trackEl, QStringLiteral("TrackGroupId"), QStringLiteral("-1")).toInt();
				const QString parentNativeGroupId = (parentGroupId >= 0) ? groupTrackIdToGroupId.value(parentGroupId) : QString();
				const QString nativeGroupId = builder.addTrackGroup(groupName, colorHex, parentNativeGroupId);
				if (trackId >= 0)
				{
					groupTrackIdToGroupId.insert(trackId, nativeGroupId);
				}
			}
			else if (tag == QStringLiteral("ReturnTrack"))
			{
				const QString retName = readTrackName(trackEl, QStringLiteral("Return %1").arg(nextMixerChannel));
				const QString colorHex = abletonColorToHex(childValue(trackEl, QStringLiteral("Color"), QStringLiteral("-1")).toInt());
				const QDomElement dc = trackEl.firstChildElement(QStringLiteral("DeviceChain"));
				const QDomElement mixer = dc.firstChildElement(QStringLiteral("Mixer"));
				const float vol = static_cast<float>(readManualDouble(mixer, QStringLiteral("Volume"), 1.0));
				const float retPan = static_cast<float>(readManualDouble(mixer, QStringLiteral("Pan"), 0.0));
				const bool speakerOn = readManualBool(mixer, QStringLiteral("Speaker"), true);
				const bool soloed = childValue(mixer, QStringLiteral("SoloSink"), QStringLiteral("false"))
					.compare(QStringLiteral("true"), Qt::CaseInsensitive) == 0;

				const int chNum = nextMixerChannel++;
				builder.addMixerChannel(chNum, retName, vol, !speakerOn, soloed, colorHex);
				if (shouldRouteToMaster(dc))
				{
					builder.addMixerSend(chNum, 0, 1.0f);
				}
				returnOrderToMixerChannel.push_back(chNum);
				if (trackId >= 0)
				{
					returnTrackIdToMixerChannel.insert(trackId, chNum);
				}
				returnMixers.push_back({chNum, retName, mixer});

				std::optional<NativeProjectBuilder::PluginMatch> unusedInst;
				QVector<NativeProjectBuilder::EffectSpec> retEffects;
				inspectDevices(trackEl, assetCtx, retName, false, projectBpm, unusedInst, retEffects, report);
				for (const auto& eff : retEffects)
				{
					builder.addMixerEffect(chNum, eff.plugin, eff.enabled, eff.wet);
				}
				if (std::abs(retPan) > 0.01f)
				{
					const auto panAmp = NativeProjectBuilder::makeAmplifierEffect(0.0f, retPan, true);
					builder.addMixerEffect(chNum, panAmp.plugin, panAmp.enabled, panAmp.wet);
				}
			}
		}

		// Parse return-to-return sends after all return channels are registered (forward-only to avoid cycles).
		for (const auto& [retCh, retName, retMixer] : returnMixers)
		{
			parseMixerSends(retMixer, retCh, true, retName, returnOrderToMixerChannel, returnTrackIdToMixerChannel, builder, report);
		}

		// Pass 2: convert MidiTrack and AudioTrack entries in arrangement order.
		int trackIndex = 0;
		for (QDomElement trackEl = tracksEl.firstChildElement(); !trackEl.isNull(); trackEl = trackEl.nextSiblingElement())
		{
			if (callbacks.isCancelled && callbacks.isCancelled())
			{
				report.cancelled = true;
				return false;
			}

			const QString tag = trackEl.tagName();
			if (tag != QStringLiteral("MidiTrack") && tag != QStringLiteral("AudioTrack"))
			{
				continue;
			}

			const bool isMidi = (tag == QStringLiteral("MidiTrack"));
			const QString trackName = readTrackName(
				trackEl, isMidi ? QStringLiteral("MIDI Track %1").arg(trackIndex + 1) : QStringLiteral("Audio Track %1").arg(trackIndex + 1));
			++trackIndex;

			const QString colorHex = abletonColorToHex(childValue(trackEl, QStringLiteral("Color"), QStringLiteral("-1")).toInt());
			const int groupId = childValue(trackEl, QStringLiteral("TrackGroupId"), QStringLiteral("-1")).toInt();
			const QString nativeGroupId = (groupId >= 0) ? groupTrackIdToGroupId.value(groupId) : QString();

			const QDomElement dc = trackEl.firstChildElement(QStringLiteral("DeviceChain"));
			const QDomElement mixer = dc.firstChildElement(QStringLiteral("Mixer"));
			const float linearVol = static_cast<float>(readManualDouble(mixer, QStringLiteral("Volume"), 1.0));
			const float panVal = static_cast<float>(readManualDouble(mixer, QStringLiteral("Pan"), 0.0));
			const bool speakerOn = readManualBool(mixer, QStringLiteral("Speaker"), true);
			const bool soloed = childValue(mixer, QStringLiteral("SoloSink"), QStringLiteral("false"))
				.compare(QStringLiteral("true"), Qt::CaseInsensitive) == 0;

			const int mixerCh = nextMixerChannel++;
			// Put Ableton's linear channel fader gain exclusively on the mixer channel
			// (leaving track vol at unity = 100) so gain is never applied twice.
			builder.addMixerChannel(mixerCh, trackName, linearVol, false, false, colorHex);
			if (shouldRouteToMaster(dc))
			{
				const QDomElement outRouting = dc.firstChildElement(QStringLiteral("AudioOutputRouting"));
				const QString outTarget = childValue(outRouting, QStringLiteral("Target")).trimmed();
				if (outTarget.startsWith(QStringLiteral("AudioOut/Group"), Qt::CaseInsensitive)
					|| outTarget.contains(QStringLiteral("GroupTrack"), Qt::CaseInsensitive))
				{
					ImportDiagnostic diag;
					diag.severity = ImportDiagnosticSeverity::Info;
					diag.category = ImportDiagnosticCategory::PartialConversion;
					diag.location = QStringLiteral("Track '%1'").arg(trackName);
					diag.capabilityOrDependency = QStringLiteral("Group Track Audio Routing");
					diag.detail = QStringLiteral("Track '%1' targeted a Group Track output ('%2') and was routed to Master because MXM track groups are organizational.")
						.arg(trackName, outTarget);
					report.diagnostics.push_back(diag);
				}
				builder.addMixerSend(mixerCh, 0, 1.0f);
			}
			parseMixerSends(mixer, mixerCh, false, trackName, returnOrderToMixerChannel, returnTrackIdToMixerChannel, builder, report);

			if (hasNonEmptySessionClips(trackEl))
			{
				ImportDiagnostic diag;
				diag.severity = ImportDiagnosticSeverity::Warning;
				diag.category = ImportDiagnosticCategory::UnsupportedFeature;
				diag.location = QStringLiteral("Track '%1'").arg(trackName);
				diag.capabilityOrDependency = QStringLiteral("Session View Clips");
				diag.detail = QStringLiteral("Session View clip slots on track '%1' were not imported because MXM currently imports Arrangement View clips.")
					.arg(trackName);
				report.diagnostics.push_back(diag);
			}

			std::optional<NativeProjectBuilder::PluginMatch> matchedInst;
			QVector<NativeProjectBuilder::EffectSpec> matchedEffects;
			inspectDevices(trackEl, assetCtx, trackName, isMidi, projectBpm, matchedInst, matchedEffects, report);

			const QDomElement mainSeq = dc.firstChildElement(QStringLiteral("MainSequencer"));
			const QDomElement sampleSeq = dc.firstChildElement(QStringLiteral("MainSequencer"));

			if (isMidi)
			{
				NativeProjectBuilder::MidiTrackSpec spec;
				spec.name = trackName;
				spec.colorHex = colorHex;
				spec.volume = 100.0f; // Unity; linear fader gain lives on mixerCh
				spec.pan = panVal * 100.0f;
				spec.muted = !speakerOn;
				spec.soloed = soloed;
				spec.mixerChannel = mixerCh;
				spec.groupId = nativeGroupId;
				spec.instrument = matchedInst;
				spec.effects = matchedEffects;

				const QDomElement clipTimeable = mainSeq.firstChildElement(QStringLiteral("ClipTimeable"));
				const QDomElement arrAutomation = clipTimeable.firstChildElement(QStringLiteral("ArrangerAutomation"));
				const QDomElement eventsEl = arrAutomation.firstChildElement(QStringLiteral("Events"));

				for (QDomElement clipEl = eventsEl.firstChildElement(QStringLiteral("MidiClip"));
					!clipEl.isNull();
					clipEl = clipEl.nextSiblingElement(QStringLiteral("MidiClip")))
				{
					NativeProjectBuilder::MidiClipSpec clipSpec;
					const double startBeats = clipEl.attribute(QStringLiteral("Time"), QStringLiteral("0")).toDouble();
					const double curStart = childValue(clipEl, QStringLiteral("CurrentStart"), QString::number(startBeats)).toDouble();
					const bool hasCurEnd = !clipEl.firstChildElement(QStringLiteral("CurrentEnd")).isNull();
					const double curEnd = childValue(clipEl, QStringLiteral("CurrentEnd"), QString::number(curStart + 4.0)).toDouble();
					clipSpec.posTicks = beatsToTicks(startBeats);
					clipSpec.lenTicks = std::max(kTicksPerBeat, beatsToTicks(std::max(0.25, curEnd - curStart)));

					const QDomElement loopEl = clipEl.firstChildElement(QStringLiteral("Loop"));
					double startRelBeats = childValue(clipEl, QStringLiteral("StartRelative"), QStringLiteral("0")).toDouble();
					if (clipEl.firstChildElement(QStringLiteral("StartRelative")).isNull() && !loopEl.isNull())
					{
						startRelBeats = childValue(loopEl, QStringLiteral("StartRelative"), QStringLiteral("0")).toDouble();
					}
					clipSpec.offTicks = beatsToTicks(std::max(0.0, startRelBeats));
					if (!loopEl.isNull())
					{
						const bool loopOn = childValue(loopEl, QStringLiteral("LoopOn"), QStringLiteral("false"))
							.compare(QStringLiteral("true"), Qt::CaseInsensitive) == 0;
						if (loopOn)
						{
							const double loopStart = childValue(loopEl, QStringLiteral("LoopStart"), QStringLiteral("0")).toDouble();
							const double loopEnd = childValue(loopEl, QStringLiteral("LoopEnd"), QStringLiteral("0")).toDouble();
							if (std::isfinite(loopStart) && loopStart >= 0.0 && startRelBeats == 0.0)
							{
								clipSpec.offTicks = beatsToTicks(loopStart);
							}
							if (std::isfinite(loopEnd) && loopEnd > loopStart && !hasCurEnd)
							{
								clipSpec.lenTicks = std::max(kTicksPerBeat, beatsToTicks(std::max(0.25, loopEnd - loopStart)));
							}
						}
					}
					clipSpec.name = childValue(clipEl, QStringLiteral("Name"));
					clipSpec.muted = childValue(clipEl, QStringLiteral("Disabled"), QStringLiteral("false"))
						.compare(QStringLiteral("true"), Qt::CaseInsensitive) == 0;
					clipSpec.colorHex = abletonColorToHex(childValue(clipEl, QStringLiteral("Color"), QStringLiteral("-1")).toInt());

					const QDomElement notesEl = clipEl.firstChildElement(QStringLiteral("Notes"));
					const QDomElement keyTracksEl = notesEl.firstChildElement(QStringLiteral("KeyTracks"));
					for (QDomElement kt = keyTracksEl.firstChildElement(QStringLiteral("KeyTrack"));
						!kt.isNull();
						kt = kt.nextSiblingElement(QStringLiteral("KeyTrack")))
					{
						const int midiKey = childValue(kt, QStringLiteral("MidiKey"), QStringLiteral("60")).toInt();
						const QDomElement noteList = kt.firstChildElement(QStringLiteral("Notes"));
						for (QDomElement noteEl = noteList.firstChildElement(QStringLiteral("MidiNoteEvent"));
							!noteEl.isNull();
							noteEl = noteEl.nextSiblingElement(QStringLiteral("MidiNoteEvent")))
						{
							const bool isMuted = noteEl.attribute(QStringLiteral("IsEnabled"), QStringLiteral("true"))
								.compare(QStringLiteral("false"), Qt::CaseInsensitive) == 0
								|| noteEl.attribute(QStringLiteral("Mute"), QStringLiteral("false"))
									.compare(QStringLiteral("true"), Qt::CaseInsensitive) == 0;
							if (isMuted)
							{
								continue;
							}

							NativeProjectBuilder::MidiNoteSpec n;
							n.key = std::clamp(midiKey, 0, 127);
							n.posTicks = beatsToTicks(noteEl.attribute(QStringLiteral("Time"), QStringLiteral("0")).toDouble());
							n.lenTicks = std::max(1, beatsToTicks(noteEl.attribute(QStringLiteral("Duration"), QStringLiteral("0.25")).toDouble()));
							const double vel = noteEl.attribute(QStringLiteral("Velocity"), QStringLiteral("100")).toDouble();
							n.volume = std::clamp(static_cast<int>(std::llround((vel / 127.0) * 100.0)), 1, 200);
							n.panning = 0;
							n.type = 0;
							clipSpec.notes.push_back(n);
						}
					}

					spec.clips.push_back(std::move(clipSpec));
				}

				builder.addMidiTrack(spec);
			}
			else
			{
				NativeProjectBuilder::AudioTrackSpec spec;
				spec.name = trackName;
				spec.colorHex = colorHex;
				spec.volume = 100.0f; // Unity; linear fader gain lives on mixerCh
				spec.pan = panVal * 100.0f;
				spec.muted = !speakerOn;
				spec.soloed = soloed;
				spec.mixerChannel = mixerCh;
				spec.groupId = nativeGroupId;
				spec.effects = matchedEffects;

				const QDomElement sampleEl = sampleSeq.firstChildElement(QStringLiteral("Sample"));
				const QDomElement arrAutomation = sampleEl.firstChildElement(QStringLiteral("ArrangerAutomation"));
				const QDomElement eventsEl = arrAutomation.firstChildElement(QStringLiteral("Events"));

				for (QDomElement clipEl = eventsEl.firstChildElement(QStringLiteral("AudioClip"));
					!clipEl.isNull();
					clipEl = clipEl.nextSiblingElement(QStringLiteral("AudioClip")))
				{
					const double startBeats = clipEl.attribute(QStringLiteral("Time"), QStringLiteral("0")).toDouble();
					const double curStart = childValue(clipEl, QStringLiteral("CurrentStart"), QString::number(startBeats)).toDouble();
					const double curEnd = childValue(clipEl, QStringLiteral("CurrentEnd"), QString::number(curStart + 4.0)).toDouble();
					const QString clipName = childValue(clipEl, QStringLiteral("Name"), QStringLiteral("Audio Clip"));
					const bool muted = childValue(clipEl, QStringLiteral("Disabled"), QStringLiteral("false"))
						.compare(QStringLiteral("true"), Qt::CaseInsensitive) == 0;
					const QString clipColor = abletonColorToHex(childValue(clipEl, QStringLiteral("Color"), QStringLiteral("-1")).toInt());

					const bool isWarped = childValue(clipEl, QStringLiteral("IsWarped"), QStringLiteral("false"))
						.compare(QStringLiteral("true"), Qt::CaseInsensitive) == 0;
					const QDomElement warpMarkers = clipEl.firstChildElement(QStringLiteral("WarpMarkers"));
					if (isWarped && warpMarkers.elementsByTagName(QStringLiteral("WarpMarker")).count() > 2)
					{
						ImportDiagnostic diag;
						diag.severity = ImportDiagnosticSeverity::Warning;
						diag.category = ImportDiagnosticCategory::PartialConversion;
						diag.location = QStringLiteral("Track '%1' / Clip '%2'").arg(trackName, clipName);
						diag.capabilityOrDependency = QStringLiteral("Audio Warping");
						diag.detail = QStringLiteral("Complex audio warp markers on '%1' are not yet replicated in MXM; the clip was imported unwarped.")
							.arg(clipName);
						report.diagnostics.push_back(diag);
					}

					const QDomElement sampleRef = clipEl.firstChildElement(QStringLiteral("SampleRef"));
					const QDomElement fileRef = sampleRef.firstChildElement(QStringLiteral("FileRef"));
					const QString relPath = childValue(fileRef, QStringLiteral("RelativePath"));
					const QString absPath = childValue(fileRef, QStringLiteral("Path"));
					const int sampleRate = std::max(8000, childValue(sampleRef, QStringLiteral("DefaultSampleRate"), QStringLiteral("44100")).toInt());

					const QString stagedSrc = resolveAndStageAsset(
						assetCtx,
						relPath,
						absPath,
						QStringLiteral("Track '%1' / Clip '%2'").arg(trackName, clipName),
						report);

					if (!stagedSrc.isEmpty())
					{
						double startRelBeats = childValue(clipEl, QStringLiteral("StartRelative"), QStringLiteral("0")).toDouble();
						if (clipEl.firstChildElement(QStringLiteral("StartRelative")).isNull())
						{
							const QDomElement loopEl = clipEl.firstChildElement(QStringLiteral("Loop"));
							if (!loopEl.isNull())
							{
								startRelBeats = childValue(loopEl, QStringLiteral("StartRelative"), QStringLiteral("0")).toDouble();
							}
						}
						const double clipVol = !clipEl.firstChildElement(QStringLiteral("SampleVolume")).isNull()
							? childValue(clipEl, QStringLiteral("SampleVolume"), QStringLiteral("1")).toDouble()
							: readManualDouble(clipEl, QStringLiteral("Gain"), 1.0);
						const int detectedChannels = detectWavChannelCount(
							QDir(assetCtx.stagingDir).filePath(stagedSrc), 2);

						NativeProjectBuilder::SampleClipSpec clipSpec;
						clipSpec.name = clipName;
						clipSpec.posTicks = beatsToTicks(startBeats);
						clipSpec.lenTicks = std::max(kTicksPerBeat, beatsToTicks(std::max(0.25, curEnd - curStart)));
						clipSpec.offTicks = beatsToTicks(std::max(0.0, startRelBeats));
						clipSpec.muted = muted;
						clipSpec.colorHex = clipColor;
						clipSpec.srcRelativePath = stagedSrc;
						clipSpec.sampleRate = sampleRate;
						clipSpec.channels = detectedChannels;
						clipSpec.gain = (std::isfinite(clipVol) && clipVol >= 0.0) ? static_cast<float>(clipVol) : 1.0f;
						spec.clips.push_back(std::move(clipSpec));
					}
				}

				builder.addAudioTrack(spec);
			}

			parseAutomationEnvelopes(trackEl, trackName, nativeGroupId, builder, report);
		}
	}

	if (callbacks.onPhase)
	{
		callbacks.onPhase(QStringLiteral("Building native MXM project..."));
	}

	QString buildErr;
	report.nativeProjectXml = builder.buildXml(&buildErr);
	if (report.nativeProjectXml.isEmpty())
	{
		report.fatalError = true;
		report.fatalErrorMessage = buildErr.isEmpty()
			? QStringLiteral("Failed to generate native MXM project XML.")
			: buildErr;
		return false;
	}

	report.ok = true;
	return true;
}

} // namespace

ImportAdapterInfo AbletonImportAdapter::info() const
{
	ImportAdapterInfo out;
	out.id = QString::fromLatin1(kAdapterId);
	out.displayName = QStringLiteral("Ableton Live");
	out.fileExtensions = { QStringLiteral("als"), QStringLiteral("zip") };
	out.fileDialogFilter = QStringLiteral("Ableton Live Projects (*.als *.zip)");
	return out;
}

bool AbletonImportAdapter::canHandle(const QString& sourcePath) const
{
	const QString lower = sourcePath.trimmed().toLower();
	return lower.endsWith(QStringLiteral(".als")) || lower.endsWith(QStringLiteral(".zip"));
}

bool AbletonImportAdapter::inspectCandidates(
	const QString& sourcePath,
	QVector<ImportCandidate>& candidatesOut,
	QString* errorOut) const
{
	candidatesOut.clear();
	const QFileInfo fi(sourcePath);
	if (!fi.exists() || !fi.isFile())
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("The selected Ableton project file does not exist.");
		}
		return false;
	}

	const QString lower = sourcePath.toLower();
	if (lower.endsWith(QStringLiteral(".als")))
	{
		ImportCandidate c;
		c.id = fi.fileName();
		c.displayName = fi.completeBaseName();
		c.archiveRelativePath = {};
		c.sizeBytes = fi.size();
		candidatesOut.push_back(c);
		return true;
	}

	if (lower.endsWith(QStringLiteral(".zip")))
	{
		QVector<ZipEntryInfo> entries;
		ArchiveLimits limits;
		if (!ArchiveUtil::listZipEntries(sourcePath, entries, limits, errorOut))
		{
			return false;
		}
		for (const auto& entry : entries)
		{
			if (entry.isDirectory || entry.archivePath.startsWith(QStringLiteral("__MACOSX/")))
			{
				continue;
			}
			if (entry.archivePath.toLower().endsWith(QStringLiteral(".als")))
			{
				ImportCandidate c;
				c.id = entry.archivePath;
				c.displayName = QFileInfo(entry.archivePath).completeBaseName();
				c.archiveRelativePath = entry.archivePath;
				c.sizeBytes = static_cast<qint64>(entry.uncompressedSize);
				candidatesOut.push_back(c);
			}
		}
		if (candidatesOut.isEmpty())
		{
			if (errorOut)
			{
				*errorOut = QStringLiteral("No Ableton Live Set (.als) files were found inside the archive.");
			}
			return false;
		}
		return true;
	}

	if (errorOut)
	{
		*errorOut = QStringLiteral("Unsupported file type. Choose an Ableton Live Set (.als) or project archive (.zip).");
	}
	return false;
}

bool AbletonImportAdapter::convert(
	const QString& sourcePath,
	const ImportOptions& options,
	const QString& stagingDir,
	const ProjectLoadCallbacks& callbacks,
	ImportReport& reportOut) const
{
	reportOut.adapterId = QString::fromLatin1(kAdapterId);
	reportOut.sourcePath = sourcePath;
	reportOut.stagingDir = stagingDir;
	reportOut.assetBaseDir = stagingDir;

	const QFileInfo fi(sourcePath);
	if (!fi.exists() || !fi.isFile())
	{
		reportOut.fatalError = true;
		reportOut.fatalErrorMessage = QStringLiteral("The selected Ableton project file does not exist.");
		return false;
	}

	reportOut.sourceDisplayName = fi.completeBaseName();

	AssetLookupContext assetCtx;
	assetCtx.sourcePath = sourcePath;
	assetCtx.sourceBaseDir = fi.absolutePath();
	assetCtx.relinkedAssets = options.relinkedAssets;
	assetCtx.stagingDir = stagingDir;

	const QString lower = sourcePath.toLower();
	if (lower.endsWith(QStringLiteral(".zip")))
	{
		if (callbacks.onPhase)
		{
			callbacks.onPhase(QStringLiteral("Inspecting project archive..."));
		}

		std::map<QString, QByteArray> allEntries;
		ArchiveLimits limits;
		QString zipErr;
		if (!ArchiveUtil::readZipAllEntries(sourcePath, allEntries, limits, &zipErr))
		{
			reportOut.fatalError = true;
			reportOut.fatalErrorMessage = zipErr.isEmpty()
				? QStringLiteral("Could not safely read the Ableton project archive.")
				: zipErr;
			return false;
		}

		QString selectedAlsPath = options.selectedCandidateId;
		if (selectedAlsPath.isEmpty())
		{
			for (const auto& [entryName, data] : allEntries)
			{
				Q_UNUSED(data);
				if (entryName.startsWith(QStringLiteral("__MACOSX/")))
				{
					continue;
				}
				if (entryName.toLower().endsWith(QStringLiteral(".als")))
				{
					selectedAlsPath = entryName;
					break;
				}
			}
		}

		auto it = allEntries.find(selectedAlsPath);
		if (it == allEntries.end())
		{
			reportOut.fatalError = true;
			reportOut.fatalErrorMessage = QStringLiteral("No Ableton Live Set (.als) matching the selection was found in the archive.");
			return false;
		}

		reportOut.sourceDisplayName = QFileInfo(selectedAlsPath).completeBaseName();
		assetCtx.isZip = true;
		assetCtx.zipEntries = &allEntries;
		for (const auto& [entryName, data] : allEntries)
		{
			Q_UNUSED(data);
			if (entryName.startsWith(QStringLiteral("__MACOSX/")))
			{
				continue;
			}
			const QString baseLower = QFileInfo(entryName).fileName().toLower();
			if (!baseLower.isEmpty())
			{
				assetCtx.zipBasenameIndex[baseLower].push_back(entryName);
			}
		}
		const QString alsDir = QFileInfo(selectedAlsPath).path();
		assetCtx.alsDirRelativeToZip = (alsDir == QStringLiteral(".")) ? QString() : normalizeCrossPlatformPath(alsDir);

		return convertLiveSetXml(it->second, assetCtx, callbacks, reportOut);
	}

	if (lower.endsWith(QStringLiteral(".als")))
	{
		QByteArray rawAls;
		QString readErr;
		if (!ArchiveUtil::readAllBytes(sourcePath, rawAls, &readErr))
		{
			reportOut.fatalError = true;
			reportOut.fatalErrorMessage = readErr;
			return false;
		}
		return convertLiveSetXml(rawAls, assetCtx, callbacks, reportOut);
	}

	reportOut.fatalError = true;
	reportOut.fatalErrorMessage = QStringLiteral("Unsupported file type for Ableton Live import.");
	return false;
}

} // namespace mxm
