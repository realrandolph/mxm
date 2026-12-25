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
	QHash<QString, QString> relinkedAssets;
	QString stagingDir;
	QMap<QString, QString> stagedBySourceKey;
	QSet<QString> usedStagedNames;
};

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
		QStringLiteral("Delay"),
		QStringLiteral("FilterDelay"),
		QStringLiteral("GrainDelay"),
		QStringLiteral("Chorus2"),
		QStringLiteral("StereoGain"),
		QStringLiteral("AutoFilter"),
		QStringLiteral("AutoPan"),
		QStringLiteral("Saturator"),
		QStringLiteral("Redux2"),
		QStringLiteral("Overdrive"),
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
	if (tagName == QStringLiteral("Compressor2")) { return QStringLiteral("Compressor"); }
	if (tagName == QStringLiteral("StereoGain")) { return QStringLiteral("Utility"); }
	return tagName;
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

	// Reuse already staged identical reference.
	if (ctx.stagedBySourceKey.contains(assetKey))
	{
		return ctx.stagedBySourceKey.value(assetKey);
	}

	auto stageBytes = [&](const QByteArray& bytes, const QString& resolvedFrom) -> QString {
		const QString stagedRel = makeUniqueStagedPath(ctx, displayName);
		const QString stagedAbs = QDir(ctx.stagingDir).filePath(stagedRel);
		QString writeErr;
		if (!ArchiveUtil::writeBytesAtomically(stagedAbs, bytes, &writeErr))
		{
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

		// 2c. Basename fallback inside the zip: reject ambiguous multiple matches!
		const QString targetBase = displayName.toLower();
		QStringList matches;
		for (const auto& [entryName, data] : *ctx.zipEntries)
		{
			Q_UNUSED(data);
			if (entryName.startsWith(QStringLiteral("__MACOSX/")))
			{
				continue;
			}
			if (QFileInfo(entryName).fileName().toLower() == targetBase)
			{
				matches.push_back(entryName);
			}
		}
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

void inspectDevices(
	const QDomElement& trackEl,
	const QString& trackName,
	bool isInstrumentTrack,
	std::optional<NativeProjectBuilder::PluginMatch>& matchedInstrumentOut,
	QVector<NativeProjectBuilder::EffectSpec>& matchedEffectsOut,
	ImportReport& report)
{
	const QDomElement deviceChain = trackEl.firstChildElement(QStringLiteral("DeviceChain"));
	const QDomElement innerChain = deviceChain.firstChildElement(QStringLiteral("DeviceChain"));
	const QDomElement devicesEl = innerChain.firstChildElement(QStringLiteral("Devices"));
	if (devicesEl.isNull())
	{
		return;
	}

	for (QDomElement dev = devicesEl.firstChildElement(); !dev.isNull(); dev = dev.nextSiblingElement())
	{
		const QString tag = dev.tagName();
		if (tag == QStringLiteral("PluginDevice"))
		{
			const QDomElement pluginDesc = dev.firstChildElement(QStringLiteral("PluginDesc"));
			QString pluginName;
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
			}
			else if (!au.isNull())
			{
				pluginName = childValue(au, QStringLiteral("Name"));
				nativeUid = childValue(au, QStringLiteral("ComponentSubType"));
			}

			if (pluginName.isEmpty())
			{
				pluginName = QStringLiteral("Unknown Plugin");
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
					const bool enabled = readManualBool(dev, QStringLiteral("On"), true);
					matchedEffectsOut.push_back(NativeProjectBuilder::EffectSpec{pm, enabled, 1.0f});
				}
			}
			else
			{
				ImportDiagnostic diag;
				diag.severity = ImportDiagnosticSeverity::Warning;
				diag.category = ImportDiagnosticCategory::UnavailablePlugin;
				diag.location = QStringLiteral("Track '%1'").arg(trackName);
				diag.capabilityOrDependency = pluginName;
				diag.detail = QStringLiteral("Plugin '%1' is not installed or unavailable in MXM's plugin catalog. The track was preserved with a default fallback.")
					.arg(pluginName);
				report.diagnostics.push_back(diag);
			}
		}
		else if (isKnownAbletonNativeDevice(tag))
		{
			const QString label = friendlyDeviceLabel(tag);
			ImportDiagnostic diag;
			diag.severity = ImportDiagnosticSeverity::Warning;
			diag.category = ImportDiagnosticCategory::UnsupportedFeature;
			diag.location = QStringLiteral("Track '%1'").arg(trackName);
			diag.capabilityOrDependency = label;
			diag.detail = QStringLiteral("Ableton Live device '%1' has no exact native MXM equivalent and was omitted.")
				.arg(label);
			report.diagnostics.push_back(diag);
		}
	}
}

void parseMixerSends(
	const QDomElement& mixerEl,
	int fromChannel,
	const QMap<int, int>& returnTrackIdToMixerChannel,
	NativeProjectBuilder& builder)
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
		const float amount = static_cast<float>(readManualDouble(holder, QStringLiteral("Send"), 0.0));
		const int idAttr = holder.attribute(QStringLiteral("Id"), QString::number(sendIdx)).toInt();
		int targetCh = -1;
		if (returnTrackIdToMixerChannel.contains(idAttr))
		{
			targetCh = returnTrackIdToMixerChannel.value(idAttr);
		}
		else if (returnTrackIdToMixerChannel.contains(sendIdx))
		{
			targetCh = returnTrackIdToMixerChannel.value(sendIdx);
		}
		if (targetCh >= 0 && amount > 0.0001f)
		{
			builder.addMixerSend(fromChannel, targetCh, amount);
		}
		++sendIdx;
	}
}

void parseAutomationEnvelopes(
	const QDomElement& trackEl,
	const QString& trackName,
	const QString& folderId,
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
		atSpec.folderId = folderId;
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
			const double bpm = readManualDouble(mixer, QStringLiteral("Tempo"), 120.0);
			builder.setTempo(bpm);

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
		// Pass 1: register GroupTrack -> TrackFolder and ReturnTrack -> auxiliary mixer channel.
		QMap<int, QString> groupTrackIdToFolderId;
		QMap<int, int> returnTrackIdToMixerChannel;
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
				const QString parentFolderId = (parentGroupId >= 0) ? groupTrackIdToFolderId.value(parentGroupId) : QString();
				const QString folderId = builder.addTrackFolder(groupName, colorHex, parentFolderId);
				if (trackId >= 0)
				{
					groupTrackIdToFolderId.insert(trackId, folderId);
				}
			}
			else if (tag == QStringLiteral("ReturnTrack"))
			{
				const QString retName = readTrackName(trackEl, QStringLiteral("Return %1").arg(nextMixerChannel));
				const QString colorHex = abletonColorToHex(childValue(trackEl, QStringLiteral("Color"), QStringLiteral("-1")).toInt());
				const QDomElement dc = trackEl.firstChildElement(QStringLiteral("DeviceChain"));
				const QDomElement mixer = dc.firstChildElement(QStringLiteral("Mixer"));
				const float vol = static_cast<float>(readManualDouble(mixer, QStringLiteral("Volume"), 1.0));
				const bool speakerOn = readManualBool(mixer, QStringLiteral("Speaker"), true);
				const bool soloed = childValue(mixer, QStringLiteral("SoloSink"), QStringLiteral("false"))
					.compare(QStringLiteral("true"), Qt::CaseInsensitive) == 0;

				const int chNum = nextMixerChannel++;
				builder.addMixerChannel(chNum, retName, vol, !speakerOn, soloed, colorHex);
				if (trackId >= 0)
				{
					returnTrackIdToMixerChannel.insert(trackId, chNum);
				}
				returnTrackIdToMixerChannel.insert(returnTrackIdToMixerChannel.size(), chNum);

				std::optional<NativeProjectBuilder::PluginMatch> unusedInst;
				QVector<NativeProjectBuilder::EffectSpec> retEffects;
				inspectDevices(trackEl, retName, false, unusedInst, retEffects, report);
				for (const auto& eff : retEffects)
				{
					builder.addMixerEffect(chNum, eff.plugin, eff.enabled, eff.wet);
				}
			}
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
			const QString folderId = (groupId >= 0) ? groupTrackIdToFolderId.value(groupId) : QString();

			const QDomElement dc = trackEl.firstChildElement(QStringLiteral("DeviceChain"));
			const QDomElement mixer = dc.firstChildElement(QStringLiteral("Mixer"));
			const float linearVol = static_cast<float>(readManualDouble(mixer, QStringLiteral("Volume"), 1.0));
			const float panVal = static_cast<float>(readManualDouble(mixer, QStringLiteral("Pan"), 0.0));
			const bool speakerOn = readManualBool(mixer, QStringLiteral("Speaker"), true);
			const bool soloed = childValue(mixer, QStringLiteral("SoloSink"), QStringLiteral("false"))
				.compare(QStringLiteral("true"), Qt::CaseInsensitive) == 0;

			const int mixerCh = nextMixerChannel++;
			builder.addMixerChannel(mixerCh, trackName, 1.0f, false, false, colorHex);
			parseMixerSends(mixer, mixerCh, returnTrackIdToMixerChannel, builder);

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
			inspectDevices(trackEl, trackName, isMidi, matchedInst, matchedEffects, report);

			const QDomElement mainSeq = dc.firstChildElement(QStringLiteral("MainSequencer"));
			const QDomElement sampleSeq = dc.firstChildElement(QStringLiteral("MainSequencer"));

			if (isMidi)
			{
				NativeProjectBuilder::MidiTrackSpec spec;
				spec.name = trackName;
				spec.colorHex = colorHex;
				spec.volume = linearVol * 100.0f;
				spec.pan = panVal * 100.0f;
				spec.muted = !speakerOn;
				spec.soloed = soloed;
				spec.mixerChannel = mixerCh;
				spec.folderId = folderId;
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
					const double curEnd = childValue(clipEl, QStringLiteral("CurrentEnd"), QString::number(curStart + 4.0)).toDouble();
					clipSpec.posTicks = beatsToTicks(startBeats);
					clipSpec.lenTicks = std::max(kTicksPerBeat, beatsToTicks(std::max(0.25, curEnd - curStart)));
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
				spec.volume = linearVol * 100.0f;
				spec.pan = panVal * 100.0f;
				spec.muted = !speakerOn;
				spec.soloed = soloed;
				spec.mixerChannel = mixerCh;
				spec.folderId = folderId;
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
						NativeProjectBuilder::SampleClipSpec clipSpec;
						clipSpec.name = clipName;
						clipSpec.posTicks = beatsToTicks(startBeats);
						clipSpec.lenTicks = std::max(kTicksPerBeat, beatsToTicks(std::max(0.25, curEnd - curStart)));
						clipSpec.offTicks = 0;
						clipSpec.muted = muted;
						clipSpec.colorHex = clipColor;
						clipSpec.srcRelativePath = stagedSrc;
						clipSpec.sampleRate = sampleRate;
						clipSpec.channels = 2;
						spec.clips.push_back(std::move(clipSpec));
					}
				}

				builder.addAudioTrack(spec);
			}

			parseAutomationEnvelopes(trackEl, trackName, folderId, builder, report);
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
