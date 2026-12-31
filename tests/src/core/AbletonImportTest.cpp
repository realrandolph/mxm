/*
 * AbletonImportTest.cpp - headless unit & integration tests for DAW project import
 *                         (ArchiveUtil, NativeProjectBuilder, ProjectImportService,
 *                          AbletonImportAdapter, and ProjectSessionController lifecycle)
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

#include <cstring>
#include <memory>
#include <vector>

#include <QDir>
#include <QDomDocument>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest/QtTest>

#include "AbletonImportAdapter.h"
#include "ArchiveUtil.h"
#include "DummyEffect.h"
#include "Effect.h"
#include "EffectChain.h"
#include "Engine.h"
#include "Instrument.h"
#include "InstrumentTrack.h"
#include "MidiClip.h"
#include "Mixer.h"
#include "NativeProjectBuilder.h"
#include "Note.h"
#include "PathUtil.h"
#include "ProjectImportService.h"
#include "ProjectPackageService.h"
#include "ProjectSessionController.h"
#include "ProjectStoragePaths.h"
#include "SampleClip.h"
#include "SampleTrack.h"
#include "Song.h"
#include "TimePos.h"
#include "Track.h"

using namespace mxm;

namespace
{

#ifdef MXM_BUILD_WIN32
void verifyProjectLoadsInHostExecutable(
	QTemporaryDir& tmp,
	const QByteArray& projectXml,
	const QString& baseName)
{
	const QString exePath = qEnvironmentVariable("MXM_TEST_MXM_EXECUTABLE");
	QVERIFY2(!exePath.isEmpty() && QFileInfo::exists(exePath),
		"MXM_TEST_MXM_EXECUTABLE must point to the built mxm.exe binary");

	// mxm.exe render aborts on 0-clip projects ("is empty, aborting!"). Ensure
	// the test project has at least one 1-bar MIDI clip so mxm.exe instantiates
	// all instruments/effects/LADSPA plugins and renders audio end-to-end.
	QByteArray renderXml = projectXml;
	QDomDocument doc;
	if (static_cast<bool>(doc.setContent(projectXml)))
	{
		const bool hasClips = !doc.elementsByTagName(QStringLiteral("midiclip")).isEmpty()
			|| !doc.elementsByTagName(QStringLiteral("sampleclip")).isEmpty()
			|| !doc.elementsByTagName(QStringLiteral("patternclip")).isEmpty();
		if (!hasClips)
		{
			QDomElement tc = doc.documentElement()
				.firstChildElement(QStringLiteral("song"))
				.firstChildElement(QStringLiteral("trackcontainer"));
			QDomElement midiTrack;
			for (QDomElement t = tc.firstChildElement(QStringLiteral("track"));
				!t.isNull();
				t = t.nextSiblingElement(QStringLiteral("track")))
			{
				if (t.attribute(QStringLiteral("type")) == QStringLiteral("0"))
				{
					midiTrack = t;
					break;
				}
			}
			if (midiTrack.isNull() && !tc.isNull())
			{
				midiTrack = doc.createElement(QStringLiteral("track"));
				midiTrack.setAttribute(QStringLiteral("type"), QStringLiteral("0"));
				midiTrack.setAttribute(QStringLiteral("name"), QStringLiteral("RenderAnchor"));
				midiTrack.setAttribute(QStringLiteral("muted"), QStringLiteral("0"));
				midiTrack.setAttribute(QStringLiteral("solo"), QStringLiteral("0"));
				QDomElement it = doc.createElement(QStringLiteral("instrumenttrack"));
				it.setAttribute(QStringLiteral("vol"), QStringLiteral("100"));
				it.setAttribute(QStringLiteral("pan"), QStringLiteral("0"));
				it.setAttribute(QStringLiteral("mixch"), QStringLiteral("0"));
				QDomElement inst = doc.createElement(QStringLiteral("instrument"));
				inst.setAttribute(QStringLiteral("name"), QStringLiteral("tripleoscillator"));
				it.appendChild(inst);
				midiTrack.appendChild(it);
				tc.appendChild(midiTrack);
			}
			if (!midiTrack.isNull())
			{
				QDomElement clip = doc.createElement(QStringLiteral("midiclip"));
				clip.setAttribute(QStringLiteral("pos"), QStringLiteral("0"));
				clip.setAttribute(QStringLiteral("len"), QStringLiteral("192"));
				clip.setAttribute(QStringLiteral("steps"), QStringLiteral("16"));
				clip.setAttribute(QStringLiteral("muted"), QStringLiteral("0"));
				clip.setAttribute(QStringLiteral("type"), QStringLiteral("0"));
				clip.setAttribute(QStringLiteral("name"), QStringLiteral("verify"));
				midiTrack.appendChild(clip);
				renderXml = doc.toByteArray();
			}
		}
	}

	const QString mmpPath = tmp.filePath(baseName + QStringLiteral(".mmp"));
	const QString wavPath = tmp.filePath(baseName + QStringLiteral(".wav"));
	QVERIFY(ArchiveUtil::writeBytesAtomically(mmpPath, renderXml));

	QProcess proc;
	proc.setProcessChannelMode(QProcess::MergedChannels);
	proc.start(exePath, { QStringLiteral("render"), mmpPath, QStringLiteral("--output"), wavPath });
	QVERIFY2(proc.waitForStarted(10000), qPrintable(proc.errorString()));
	QVERIFY2(proc.waitForFinished(60000), "mxm.exe render timed out");

	const QString output = QString::fromUtf8(proc.readAll());
	QVERIFY2(proc.exitStatus() == QProcess::NormalExit && proc.exitCode() == 0,
		qPrintable(QStringLiteral("mxm.exe render failed (%1):\n%2").arg(proc.exitCode()).arg(output)));
	QVERIFY2(!output.contains(QStringLiteral("wasn't found or could not be loaded")), qPrintable(output));
	QVERIFY2(!output.contains(QStringLiteral("Unknown LADSPA plugin")), qPrintable(output));
	QVERIFY2(!output.contains(QStringLiteral("could not be loaded")), qPrintable(output));
	QVERIFY2(QFileInfo(wavPath).size() > 44, "Rendered WAV output should be non-empty");
}
#endif

QByteArray makeMinimalWavBytes()
{
	// Minimal valid 44-byte header + 16 frames of 16-bit mono PCM silence @ 44100 Hz.
	constexpr quint32 sampleRate = 44100;
	constexpr quint16 numChannels = 1;
	constexpr quint16 bitsPerSample = 16;
	constexpr quint32 numSamples = 16;
	constexpr quint32 dataSize = numSamples * numChannels * (bitsPerSample / 8);
	constexpr quint32 riffSize = 36 + dataSize;
	constexpr quint32 byteRate = sampleRate * numChannels * (bitsPerSample / 8);
	constexpr quint16 blockAlign = numChannels * (bitsPerSample / 8);

	QByteArray out;
	out.reserve(static_cast<qsizetype>(44 + dataSize));
	auto putLe16 = [&](quint16 v) {
		out.append(static_cast<char>(v & 0xFF));
		out.append(static_cast<char>((v >> 8) & 0xFF));
	};
	auto putLe32 = [&](quint32 v) {
		out.append(static_cast<char>(v & 0xFF));
		out.append(static_cast<char>((v >> 8) & 0xFF));
		out.append(static_cast<char>((v >> 16) & 0xFF));
		out.append(static_cast<char>((v >> 24) & 0xFF));
	};

	out.append("RIFF", 4);
	putLe32(riffSize);
	out.append("WAVE", 4);
	out.append("fmt ", 4);
	putLe32(16);
	putLe16(1); // PCM
	putLe16(numChannels);
	putLe32(sampleRate);
	putLe32(byteRate);
	putLe16(blockAlign);
	putLe16(bitsPerSample);
	out.append("data", 4);
	putLe32(dataSize);
	out.append(QByteArray(static_cast<qsizetype>(dataSize), '\0'));
	return out;
}

QByteArray buildSyntheticAlsXml(bool live12MainTrack, bool includeDiagnostics, const QString& sampleRelPath)
{
	const QString masterTag = live12MainTrack ? QStringLiteral("MainTrack") : QStringLiteral("MasterTrack");
	const QString creator = live12MainTrack ? QStringLiteral("Ableton Live 12.0") : QStringLiteral("Ableton Live 11.3");

	QString xml;
	xml += QStringLiteral("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n");
	xml += QStringLiteral("<Ableton MajorVersion=\"5\" Creator=\"%1\">\n").arg(creator);
	xml += QStringLiteral("  <LiveSet>\n");
	xml += QStringLiteral("    <Tracks>\n");

	// Group track (Id=10)
	xml += QStringLiteral("      <GroupTrack Id=\"10\">\n");
	xml += QStringLiteral("        <Name><EffectiveName Value=\"Rhythm Group\"/></Name>\n");
	xml += QStringLiteral("        <Color Value=\"2\"/>\n");
	xml += QStringLiteral("        <TrackGroupId Value=\"-1\"/>\n");
	xml += QStringLiteral("      </GroupTrack>\n");

	// Return track (Id=20)
	xml += QStringLiteral("      <ReturnTrack Id=\"20\">\n");
	xml += QStringLiteral("        <Name><EffectiveName Value=\"Reverb Bus\"/></Name>\n");
	xml += QStringLiteral("        <Color Value=\"8\"/>\n");
	xml += QStringLiteral("        <DeviceChain>\n");
	xml += QStringLiteral("          <Mixer>\n");
	xml += QStringLiteral("            <Volume><Manual Value=\"0.75\"/></Volume>\n");
	xml += QStringLiteral("            <Speaker><Manual Value=\"true\"/></Speaker>\n");
	xml += QStringLiteral("            <SoloSink Value=\"false\"/>\n");
	xml += QStringLiteral("          </Mixer>\n");
	xml += QStringLiteral("          <DeviceChain><Devices/></DeviceChain>\n");
	xml += QStringLiteral("        </DeviceChain>\n");
	xml += QStringLiteral("      </ReturnTrack>\n");

	// MIDI track inside Rhythm Group
	xml += QStringLiteral("      <MidiTrack Id=\"1\">\n");
	xml += QStringLiteral("        <Name><UserName Value=\"Lead Synth\"/></Name>\n");
	xml += QStringLiteral("        <Color Value=\"5\"/>\n");
	xml += QStringLiteral("        <TrackGroupId Value=\"10\"/>\n");
	xml += QStringLiteral("        <DeviceChain>\n");
	xml += QStringLiteral("          <Mixer>\n");
	xml += QStringLiteral("            <Volume><Manual Value=\"0.8\"/></Volume>\n");
	xml += QStringLiteral("            <Pan><Manual Value=\"-0.25\"/></Pan>\n");
	xml += QStringLiteral("            <Speaker><Manual Value=\"true\"/></Speaker>\n");
	xml += QStringLiteral("            <SoloSink Value=\"false\"/>\n");
	xml += QStringLiteral("            <Sends>\n");
	xml += QStringLiteral("              <TrackSendHolder Id=\"20\"><Send><Manual Value=\"0.35\"/></Send></TrackSendHolder>\n");
	xml += QStringLiteral("            </Sends>\n");
	xml += QStringLiteral("          </Mixer>\n");
	xml += QStringLiteral("          <MainSequencer>\n");
	if (includeDiagnostics)
	{
		xml += QStringLiteral("            <ClipSlotList><ClipSlot><ClipSlot><Value><MidiClip Time=\"0\"/></Value></ClipSlot></ClipSlot></ClipSlotList>\n");
	}
	xml += QStringLiteral("            <ClipTimeable><ArrangerAutomation><Events>\n");
	xml += QStringLiteral("              <MidiClip Id=\"0\" Time=\"0\">\n");
	xml += QStringLiteral("                <Name Value=\"Intro Hook\"/>\n");
	xml += QStringLiteral("                <CurrentStart Value=\"0\"/>\n");
	xml += QStringLiteral("                <CurrentEnd Value=\"4\"/>\n");
	xml += QStringLiteral("                <Disabled Value=\"false\"/>\n");
	xml += QStringLiteral("                <Color Value=\"5\"/>\n");
	xml += QStringLiteral("                <Notes><KeyTracks>\n");
	xml += QStringLiteral("                  <KeyTrack>\n");
	xml += QStringLiteral("                    <MidiKey Value=\"60\"/>\n");
	xml += QStringLiteral("                    <Notes>\n");
	xml += QStringLiteral("                      <MidiNoteEvent Time=\"0\" Duration=\"1\" Velocity=\"100\" IsEnabled=\"true\"/>\n");
	xml += QStringLiteral("                      <MidiNoteEvent Time=\"2\" Duration=\"0.5\" Velocity=\"64\" IsEnabled=\"true\"/>\n");
	xml += QStringLiteral("                    </Notes>\n");
	xml += QStringLiteral("                  </KeyTrack>\n");
	xml += QStringLiteral("                </KeyTracks></Notes>\n");
	xml += QStringLiteral("              </MidiClip>\n");
	xml += QStringLiteral("            </Events></ArrangerAutomation></ClipTimeable>\n");
	xml += QStringLiteral("          </MainSequencer>\n");
	xml += QStringLiteral("          <DeviceChain><Devices>\n");
	if (includeDiagnostics)
	{
		xml += QStringLiteral("            <PluginDevice><PluginDesc><Vst3PluginInfo><Name Value=\"MissingUltraSynth\"/><Uid Value=\"DEAD-BEEF\"/></Vst3PluginInfo></PluginDesc></PluginDevice>\n");
		xml += QStringLiteral("            <AudioEffectGroupDevice/>\n");
		xml += QStringLiteral("            <Eq8/>\n");
	}
	xml += QStringLiteral("          </Devices></DeviceChain>\n");
	xml += QStringLiteral("        </DeviceChain>\n");
	if (includeDiagnostics)
	{
		xml += QStringLiteral("        <AutomationEnvelopes><Envelopes>\n");
		xml += QStringLiteral("          <AutomationEnvelope>\n");
		xml += QStringLiteral("            <Automation><Events>\n");
		xml += QStringLiteral("              <FloatEvent Time=\"0\" Value=\"0.2\"/>\n");
		xml += QStringLiteral("              <FloatEvent Time=\"4\" Value=\"0.9\"/>\n");
		xml += QStringLiteral("            </Events></Automation>\n");
		xml += QStringLiteral("          </AutomationEnvelope>\n");
		xml += QStringLiteral("        </Envelopes></AutomationEnvelopes>\n");
	}
	xml += QStringLiteral("      </MidiTrack>\n");

	// Audio track
	xml += QStringLiteral("      <AudioTrack Id=\"2\">\n");
	xml += QStringLiteral("        <Name><EffectiveName Value=\"Kick Loop\"/></Name>\n");
	xml += QStringLiteral("        <Color Value=\"1\"/>\n");
	xml += QStringLiteral("        <TrackGroupId Value=\"10\"/>\n");
	xml += QStringLiteral("        <DeviceChain>\n");
	xml += QStringLiteral("          <Mixer>\n");
	xml += QStringLiteral("            <Volume><Manual Value=\"1.0\"/></Volume>\n");
	xml += QStringLiteral("            <Pan><Manual Value=\"0.0\"/></Pan>\n");
	xml += QStringLiteral("            <Speaker><Manual Value=\"false\"/></Speaker>\n");
	xml += QStringLiteral("            <SoloSink Value=\"true\"/>\n");
	xml += QStringLiteral("          </Mixer>\n");
	xml += QStringLiteral("          <MainSequencer>\n");
	xml += QStringLiteral("            <Sample><ArrangerAutomation><Events>\n");
	xml += QStringLiteral("              <AudioClip Id=\"0\" Time=\"4\">\n");
	xml += QStringLiteral("                <Name Value=\"Kick\"/>\n");
	xml += QStringLiteral("                <CurrentStart Value=\"4\"/>\n");
	xml += QStringLiteral("                <CurrentEnd Value=\"8\"/>\n");
	xml += QStringLiteral("                <Disabled Value=\"false\"/>\n");
	xml += QStringLiteral("                <Color Value=\"1\"/>\n");
	if (includeDiagnostics)
	{
		xml += QStringLiteral("                <IsWarped Value=\"true\"/>\n");
		xml += QStringLiteral("                <WarpMarkers><WarpMarker/><WarpMarker/><WarpMarker/></WarpMarkers>\n");
	}
	xml += QStringLiteral("                <SampleRef>\n");
	xml += QStringLiteral("                  <DefaultSampleRate Value=\"44100\"/>\n");
	xml += QStringLiteral("                  <FileRef>\n");
	xml += QStringLiteral("                    <RelativePath Value=\"%1\"/>\n").arg(sampleRelPath);
	xml += QStringLiteral("                  </FileRef>\n");
	xml += QStringLiteral("                </SampleRef>\n");
	xml += QStringLiteral("              </AudioClip>\n");
	xml += QStringLiteral("            </Events></ArrangerAutomation></Sample>\n");
	xml += QStringLiteral("          </MainSequencer>\n");
	xml += QStringLiteral("          <DeviceChain><Devices/></DeviceChain>\n");
	xml += QStringLiteral("        </DeviceChain>\n");
	xml += QStringLiteral("      </AudioTrack>\n");

	xml += QStringLiteral("    </Tracks>\n");
	xml += QStringLiteral("    <%1>\n").arg(masterTag);
	xml += QStringLiteral("      <DeviceChain><Mixer>\n");
	xml += QStringLiteral("        <Tempo><Manual Value=\"128\"/></Tempo>\n");
	xml += QStringLiteral("        <Volume><Manual Value=\"0.9\"/></Volume>\n");
	xml += QStringLiteral("        <TimeSignature><TimeSignatures><RemoteableTimeSignature>\n");
	xml += QStringLiteral("          <Numerator Value=\"3\"/><Denominator Value=\"4\"/>\n");
	xml += QStringLiteral("        </RemoteableTimeSignature></TimeSignatures></TimeSignature>\n");
	xml += QStringLiteral("      </Mixer></DeviceChain>\n");
	xml += QStringLiteral("    </%1>\n").arg(masterTag);
	xml += QStringLiteral("  </LiveSet>\n");
	xml += QStringLiteral("</Ableton>\n");
	return xml.toUtf8();
}

bool writeMaliciousZipWithPath(const QString& zipPath, const QString& rawEntryName, quint32 externalAttr = 0)
{
	const QByteArray payload("evil");
	const QByteArray nameUtf8 = rawEntryName.toUtf8();
	const quint32 crc = ArchiveUtil::computeCrc32(payload);

	QByteArray out;
	auto le16 = [&](quint16 v) {
		out.append(static_cast<char>(v & 0xFF));
		out.append(static_cast<char>((v >> 8) & 0xFF));
	};
	auto le32 = [&](quint32 v) {
		out.append(static_cast<char>(v & 0xFF));
		out.append(static_cast<char>((v >> 8) & 0xFF));
		out.append(static_cast<char>((v >> 16) & 0xFF));
		out.append(static_cast<char>((v >> 24) & 0xFF));
	};

	// Local header
	le32(0x04034b50U);
	le16(20);
	le16(0x0800);
	le16(0); // stored
	le16(0);
	le16(0x0021);
	le32(crc);
	le32(static_cast<quint32>(payload.size()));
	le32(static_cast<quint32>(payload.size()));
	le16(static_cast<quint16>(nameUtf8.size()));
	le16(0);
	out.append(nameUtf8);
	out.append(payload);

	const quint32 cdOffset = static_cast<quint32>(out.size());
	// Central header
	le32(0x02014b50U);
	le16(0x0314); // unix
	le16(20);
	le16(0x0800);
	le16(0);
	le16(0);
	le16(0x0021);
	le32(crc);
	le32(static_cast<quint32>(payload.size()));
	le32(static_cast<quint32>(payload.size()));
	le16(static_cast<quint16>(nameUtf8.size()));
	le16(0);
	le16(0);
	le16(0);
	le16(0);
	le32(externalAttr);
	le32(0); // local offset
	out.append(nameUtf8);

	const quint32 cdSize = static_cast<quint32>(out.size()) - cdOffset;
	// EOCD
	le32(0x06054b50U);
	le16(0);
	le16(0);
	le16(1);
	le16(1);
	le32(cdSize);
	le32(cdOffset);
	le16(0);

	return ArchiveUtil::writeBytesAtomically(zipPath, out);
}

class MockDawAdapter : public IProjectImportAdapter
{
public:
	ImportAdapterInfo info() const override
	{
		return {
			QStringLiteral("mock-daw"),
			QStringLiteral("Mock DAW"),
			{ QStringLiteral("mdaw") },
			QStringLiteral("Mock DAW (*.mdaw)")
		};
	}

	bool canHandle(const QString& sourcePath) const override
	{
		return sourcePath.endsWith(QStringLiteral(".mdaw"), Qt::CaseInsensitive);
	}

	bool inspectCandidates(const QString& sourcePath, QVector<ImportCandidate>& out, QString*) const override
	{
		out.push_back({ QStringLiteral("main"), QFileInfo(sourcePath).completeBaseName(), {}, 10 });
		return true;
	}

	bool convert(const QString& sourcePath, const ImportOptions&, const QString& stagingDir,
		const ProjectLoadCallbacks&, ImportReport& reportOut) const override
	{
		NativeProjectBuilder builder;
		builder.setTempo(135.0);
		reportOut.adapterId = info().id;
		reportOut.sourcePath = sourcePath;
		reportOut.stagingDir = stagingDir;
		reportOut.assetBaseDir = stagingDir;
		reportOut.nativeProjectXml = builder.buildXml();
		reportOut.ok = !reportOut.nativeProjectXml.isEmpty();
		return reportOut.ok;
	}
};

} // namespace

class AbletonImportTest : public QObject
{
	Q_OBJECT

private slots:
	void initTestCase()
	{
		Engine::init(true);
	}

	void cleanupTestCase()
	{
		Engine::destroy();
	}

	void archiveUtilSafetyAndGzipCaps()
	{
		QVERIFY(ArchiveUtil::isSafeRelativeArchivePath(QStringLiteral("Samples/kick.wav")));
		QVERIFY(!ArchiveUtil::isSafeRelativeArchivePath(QStringLiteral("")));
		QVERIFY(!ArchiveUtil::isSafeRelativeArchivePath(QStringLiteral("/etc/passwd")));
		QVERIFY(!ArchiveUtil::isSafeRelativeArchivePath(QStringLiteral("../escape.wav")));
		QVERIFY(!ArchiveUtil::isSafeRelativeArchivePath(QStringLiteral("a/../../escape.wav")));
		QVERIFY(!ArchiveUtil::isSafeRelativeArchivePath(QStringLiteral("C:/windows/system32")));
		QVERIFY(!ArchiveUtil::isSafeRelativeArchivePath(QStringLiteral("Samples\\kick.wav")));

		QByteArray plain = "hello plain xml";
		QByteArray roundtrip;
		QVERIFY(ArchiveUtil::gzipDecompressBounded(plain, 1024, roundtrip));
		QCOMPARE(roundtrip, plain);

		// Gzip bomb cap check.
		QByteArray bigZeros(1024 * 1024, 'A');
		QByteArray gz;
		QVERIFY(ArchiveUtil::gzipCompress(bigZeros, gz));
		QByteArray bombOut;
		QString err;
		QVERIFY(!ArchiveUtil::gzipDecompressBounded(gz, 65536, bombOut, &err, 10));
		QVERIFY(!err.isEmpty());

		// Malicious ZIPs: traversal, absolute path, symlink.
		QTemporaryDir tmp;
		const QString travZip = tmp.filePath(QStringLiteral("trav.zip"));
		QVERIFY(writeMaliciousZipWithPath(travZip, QStringLiteral("../escape.wav")));
		QVector<ZipEntryInfo> entries;
		QVERIFY(!ArchiveUtil::listZipEntries(travZip, entries));

		const QString absZip = tmp.filePath(QStringLiteral("abs.zip"));
		QVERIFY(writeMaliciousZipWithPath(absZip, QStringLiteral("/etc/passwd")));
		QVERIFY(!ArchiveUtil::listZipEntries(absZip, entries));

		const QString symZip = tmp.filePath(QStringLiteral("sym.zip"));
		const quint32 symlinkAttr = (0120777U << 16);
		QVERIFY(writeMaliciousZipWithPath(symZip, QStringLiteral("link.wav"), symlinkAttr));
		QVERIFY(!ArchiveUtil::listZipEntries(symZip, entries));
	}

	void importLive11AndLive12Als()
	{
		QTemporaryDir tmp;
		ProjectStoragePaths::ScopedDataRootOverride dataRoot(tmp.filePath(QStringLiteral("appdata")));

		// Write Live 11 gzipped .als with adjacent sample file.
		const QString samplePath = tmp.filePath(QStringLiteral("Samples/kick.wav"));
		QVERIFY(ArchiveUtil::writeBytesAtomically(samplePath, makeMinimalWavBytes()));

		const QByteArray als11Xml = buildSyntheticAlsXml(false, false, QStringLiteral("Samples/kick.wav"));
		QByteArray als11Gz;
		QVERIFY(ArchiveUtil::gzipCompress(als11Xml, als11Gz));
		const QString als11Path = tmp.filePath(QStringLiteral("Live11Set.als"));
		QVERIFY(ArchiveUtil::writeBytesAtomically(als11Path, als11Gz));

		ImportReport rep11 = ProjectImportService::instance().prepareImport(
			QString::fromLatin1(AbletonImportAdapter::kAdapterId), als11Path);
		QVERIFY2(rep11.ok, qPrintable(rep11.fatalErrorMessage));
		QVERIFY(!rep11.hasCompatibilityIssues());
		QVERIFY(rep11.sourceVersion.contains(QStringLiteral("11.3")));
		QCOMPARE(rep11.assets.size(), 1);
		QVERIFY(!rep11.assets.first().missing);

		QDomDocument doc11;
		QVERIFY(static_cast<bool>(doc11.setContent(rep11.nativeProjectXml)));
		const QDomElement head11 = doc11.documentElement().firstChildElement(QStringLiteral("head"));
		QCOMPARE(head11.attribute(QStringLiteral("bpm")).toDouble(), 128.0);
		QCOMPARE(head11.attribute(QStringLiteral("timesig_numerator")).toInt(), 3);
		QCOMPARE(head11.attribute(QStringLiteral("timesig_denominator")).toInt(), 4);
		ProjectImportService::cleanupStaging(rep11.stagingDir);

		// Write Live 12 plain-XML .als (MainTrack).
		const QByteArray als12Xml = buildSyntheticAlsXml(true, false, QStringLiteral("Samples/kick.wav"));
		const QString als12Path = tmp.filePath(QStringLiteral("Live12Set.als"));
		QVERIFY(ArchiveUtil::writeBytesAtomically(als12Path, als12Xml));

		ImportReport rep12 = ProjectImportService::instance().prepareImport(
			QString::fromLatin1(AbletonImportAdapter::kAdapterId), als12Path);
		QVERIFY2(rep12.ok, qPrintable(rep12.fatalErrorMessage));
		QVERIFY(rep12.sourceVersion.contains(QStringLiteral("12.0")));
		QVERIFY(!rep12.hasCompatibilityIssues());
		ProjectImportService::cleanupStaging(rep12.stagingDir);
	}

	void multiAlsZipAndDiagnosticsAndRelink()
	{
		QTemporaryDir tmp;
		ProjectStoragePaths::ScopedDataRootOverride dataRoot(tmp.filePath(QStringLiteral("appdata")));

		const QByteArray alsWithDiags = buildSyntheticAlsXml(true, true, QStringLiteral("Samples/missing_kick.wav"));
		const QByteArray alsSecond = buildSyntheticAlsXml(false, false, QStringLiteral("Samples/kick.wav"));
		QByteArray alsGz1;
		QByteArray alsGz2;
		QVERIFY(ArchiveUtil::gzipCompress(alsWithDiags, alsGz1));
		QVERIFY(ArchiveUtil::gzipCompress(alsSecond, alsGz2));

		const QString zipPath = tmp.filePath(QStringLiteral("MyProject.zip"));
		std::vector<ZipWriteEntry> zipEntries = {
			{ QStringLiteral("MyProject/Main.als"), alsGz1 },
			{ QStringLiteral("MyProject/Backup/Old.als"), alsGz2 },
			{ QStringLiteral("__MACOSX/._Main.als"), QByteArray("junk") },
			{ QStringLiteral("MyProject/Samples/kick.wav"), makeMinimalWavBytes() },
		};
		QVERIFY(ArchiveUtil::writeZipAtomically(zipPath, zipEntries));

		QVector<ImportCandidate> candidates;
		QVERIFY(ProjectImportService::instance().inspectCandidates(
			QString::fromLatin1(AbletonImportAdapter::kAdapterId), zipPath, candidates));
		QCOMPARE(candidates.size(), 2);

		ImportOptions opts;
		opts.selectedCandidateId = QStringLiteral("MyProject/Main.als");
		ImportReport rep = ProjectImportService::instance().prepareImport(
			QString::fromLatin1(AbletonImportAdapter::kAdapterId), zipPath, opts);
		QVERIFY(rep.ok);
		QVERIFY(rep.hasCompatibilityIssues());
		QCOMPARE(rep.missingAssetCount(), 1);
		QCOMPARE(rep.unavailablePluginCount(), 1);
		QCOMPARE(rep.unsupportedFeatureCount(), 1); // Session clips only (Rack + Eq8 are now translated!)
		QVERIFY(rep.partialConversionCount() >= 4); // Rack, Eq8, Warping, Automation

		// Relink the missing sample and rebuild cleanly.
		const QString relinkWav = tmp.filePath(QStringLiteral("relinked_kick.wav"));
		QVERIFY(ArchiveUtil::writeBytesAtomically(relinkWav, makeMinimalWavBytes()));

		QHash<QString, QString> relinkMap;
		relinkMap.insert(QStringLiteral("Samples/missing_kick.wav"), relinkWav);
		ImportReport rebuilt = ProjectImportService::instance().relinkAndRebuild(rep, relinkMap);
		QVERIFY(rebuilt.ok);
		QCOMPARE(rebuilt.missingAssetCount(), 0);
		QVERIFY(!QDir(rep.stagingDir).exists()); // Prior staging cleaned up
		ProjectImportService::cleanupStaging(rebuilt.stagingDir);
	}

	void cancellationAndMalformedCleanup()
	{
		QTemporaryDir tmp;
		ProjectStoragePaths::ScopedDataRootOverride dataRoot(tmp.filePath(QStringLiteral("appdata")));

		const QString badPath = tmp.filePath(QStringLiteral("corrupt.als"));
		QVERIFY(ArchiveUtil::writeBytesAtomically(badPath, QByteArray("<Ableton><Unclosed")));

		ImportReport badRep = ProjectImportService::instance().prepareImport(
			QString::fromLatin1(AbletonImportAdapter::kAdapterId), badPath);
		QVERIFY(!badRep.ok);
		QVERIFY(badRep.fatalError);
		QVERIFY(badRep.stagingDir.isEmpty());

		ProjectLoadCallbacks cancelCb;
		cancelCb.isCancelled = []() { return true; };
		ImportReport cancelRep = ProjectImportService::instance().prepareImport(
			QString::fromLatin1(AbletonImportAdapter::kAdapterId), badPath, {}, cancelCb);
		QVERIFY(!cancelRep.ok);
		QVERIFY(cancelRep.cancelled);
		QVERIFY(cancelRep.stagingDir.isEmpty());
	}

	void sessionControllerApplyAndSaveReopen()
	{
		QTemporaryDir tmp;
		ProjectStoragePaths::ScopedDataRootOverride dataRoot(tmp.filePath(QStringLiteral("appdata")));

		const QByteArray alsXml = buildSyntheticAlsXml(true, false, QStringLiteral("Samples/kick.wav"));
		const QString zipPath = tmp.filePath(QStringLiteral("Collected.zip"));
		std::vector<ZipWriteEntry> zipEntries = {
			{ QStringLiteral("Collected/Set.als"), alsXml },
			{ QStringLiteral("Collected/Samples/kick.wav"), makeMinimalWavBytes() },
		};
		QVERIFY(ArchiveUtil::writeZipAtomically(zipPath, zipEntries));

		ImportReport rep = ProjectImportService::instance().prepareImport(
			QString::fromLatin1(AbletonImportAdapter::kAdapterId), zipPath);
		QVERIFY(rep.ok);

		QDomDocument importDoc;
		QVERIFY(importDoc.setContent(rep.nativeProjectXml));
		const QDomNodeList importedClips = importDoc.elementsByTagName(QStringLiteral("sampleclip"));
		QCOMPARE(importedClips.size(), 1);
		QCOMPARE(importedClips.at(0).toElement().attribute(QStringLiteral("src")),
			QStringLiteral("local:resources/kick.wav"));

		// Promote staged assets into persistent MXM-managed directory.
		QString managedAssetsDir;
		QVERIFY(ProjectImportService::promoteStagedAssetsToManagedDir(
			rep.stagingDir, QStringLiteral("Collected"), &managedAssetsDir));
		rep.assetBaseDir = managedAssetsDir;
		ProjectImportService::cleanupStaging(rep.stagingDir);

		ProjectSessionController controller;
		QSignalSpy readySpy(&controller, &ProjectSessionController::projectReady);
		QSignalSpy failSpy(&controller, &ProjectSessionController::projectFailed);

		controller.requestOpenForeignImport(rep);
		QTRY_COMPARE_WITH_TIMEOUT(readySpy.count() + failSpy.count(), 1, 10000);
		QCOMPARE(failSpy.count(), 0);
		QCOMPARE(readySpy.count(), 1);

		Song* song = Engine::getSong();
		QVERIFY(song != nullptr);
		QCOMPARE(song->getTempo(), 128);
		QCOMPARE(song->tracks().size(), std::size_t{2});
		QCOMPARE(song->tracks()[0]->name(), QStringLiteral("Lead Synth"));
		QCOMPARE(song->tracks()[1]->name(), QStringLiteral("Kick Loop"));
		QVERIFY(!song->tracks()[0]->groupId().isEmpty());
		QCOMPARE(song->tracks()[0]->getClips().size(), std::size_t{1});
		auto* midiClip = dynamic_cast<MidiClip*>(song->tracks()[0]->getClips()[0]);
		QVERIFY(midiClip != nullptr);
		QCOMPARE(midiClip->notes().size(), std::size_t{2});

		QVERIFY2(!song->errorSummary().contains(QStringLiteral("Sample not found")),
			qPrintable(song->errorSummary()));
		auto* audioTrack = dynamic_cast<SampleTrack*>(song->tracks()[1]);
		QVERIFY(audioTrack != nullptr);
		QCOMPARE(audioTrack->getClips().size(), std::size_t{1});
		auto* sampleClip = dynamic_cast<SampleClip*>(audioTrack->getClips()[0]);
		QVERIFY(sampleClip != nullptr);
		QVERIFY(sampleClip->sample().buffer() != nullptr);
		QVERIFY(!sampleClip->sample().buffer()->empty());
		QVERIFY(!sampleClip->sampleFile().isEmpty());
		QVERIFY(QFileInfo::exists(PathUtil::toAbsolute(sampleClip->sampleFile())));

		// Save to .mmp, .mmpz, and .mxmp.
		const QString mmpPath = tmp.filePath(QStringLiteral("saved.mmp"));
		QVERIFY(song->saveProjectFile(mmpPath, false));
		QVERIFY(QFileInfo::exists(mmpPath));

		const QString mmpzPath = tmp.filePath(QStringLiteral("saved.mmpz"));
		QVERIFY(song->saveProjectFile(mmpzPath, false));
		QVERIFY(QFileInfo::exists(mmpzPath));

		const QString mxmpPath = tmp.filePath(QStringLiteral("saved.mxmp"));
		const PackageExportResult pkgRes = ProjectPackageService::exportPackage(
			mmpPath, song->saveProjectToByteArray(false), mxmpPath, {});
		QVERIFY2(pkgRes.success, qPrintable(pkgRes.userErrorMessage));
		QVERIFY(QFileInfo::exists(mxmpPath));

		// Reopen saved .mmp and verify clean state.
		readySpy.clear();
		controller.requestOpenFile(mmpPath, false, false);
		QTRY_COMPARE_WITH_TIMEOUT(readySpy.count(), 1, 10000);
		QCOMPARE(song->getTempo(), 128);
		QCOMPARE(song->tracks().size(), std::size_t{2});
		QVERIFY2(!song->errorSummary().contains(QStringLiteral("Sample not found")),
			qPrintable(song->errorSummary()));
		auto* reopenedAudioTrack = dynamic_cast<SampleTrack*>(song->tracks()[1]);
		QVERIFY(reopenedAudioTrack != nullptr);
		QCOMPARE(reopenedAudioTrack->getClips().size(), std::size_t{1});
		auto* reopenedSampleClip = dynamic_cast<SampleClip*>(reopenedAudioTrack->getClips()[0]);
		QVERIFY(reopenedSampleClip != nullptr);
		QVERIFY(reopenedSampleClip->sample().buffer() != nullptr);
		QVERIFY(!reopenedSampleClip->sample().buffer()->empty());
		QVERIFY(!reopenedSampleClip->sampleFile().isEmpty());
		QVERIFY(QFileInfo::exists(PathUtil::toAbsolute(reopenedSampleClip->sampleFile())));
	}

	void nativeDeviceTranslationAndLoadThrough()
	{
		QTemporaryDir tmp;
		ProjectStoragePaths::ScopedDataRootOverride dataRoot(tmp.filePath(QStringLiteral("appdata")));

		const QString samplePath = tmp.filePath(QStringLiteral("Samples/snare.wav"));
		QVERIFY(ArchiveUtil::writeBytesAtomically(samplePath, makeMinimalWavBytes()));

		QString xml;
		xml += QStringLiteral("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n");
		xml += QStringLiteral("<Ableton MajorVersion=\"5\" Creator=\"Ableton Live 12.0\">\n");
		xml += QStringLiteral("  <LiveSet>\n");
		xml += QStringLiteral("    <Tracks>\n");

		// Track 1: OriginalSimpler + all translated stock effects + AudioEffectGroupDevice rack
		xml += QStringLiteral("      <MidiTrack Id=\"1\">\n");
		xml += QStringLiteral("        <Name><EffectiveName Value=\"FX Showcase\"/></Name>\n");
		xml += QStringLiteral("        <DeviceChain>\n");
		xml += QStringLiteral("          <Mixer><Volume><Manual Value=\"1.0\"/></Volume><Speaker><Manual Value=\"true\"/></Speaker></Mixer>\n");
		xml += QStringLiteral("          <MainSequencer><ClipTimeable><ArrangerAutomation><Events/></ArrangerAutomation></ClipTimeable></MainSequencer>\n");
		xml += QStringLiteral("          <DeviceChain><Devices>\n");
		xml += QStringLiteral("            <OriginalSimpler><LoopOn><Manual Value=\"true\"/></LoopOn>\n");
		xml += QStringLiteral("              <Player><MultiSampleMap><SampleParts><MultiSamplePart>\n");
		xml += QStringLiteral("                <SampleRef><FileRef><RelativePath Value=\"Samples/snare.wav\"/></FileRef></SampleRef>\n");
		xml += QStringLiteral("              </MultiSamplePart></SampleParts></MultiSampleMap></Player>\n");
		xml += QStringLiteral("            </OriginalSimpler>\n");
		xml += QStringLiteral("            <Reverb><On><Manual Value=\"true\"/></On><DecayTime><Manual Value=\"2500\"/></DecayTime><DryWet><Manual Value=\"0.4\"/></DryWet><HiFilterFreq><Manual Value=\"8500\"/></HiFilterFreq></Reverb>\n");
		xml += QStringLiteral("            <Compressor2><On><Manual Value=\"true\"/></On><Threshold><Manual Value=\"0.25\"/></Threshold><Ratio><Manual Value=\"4.0\"/></Ratio><Attack><Manual Value=\"12\"/></Attack><Release><Manual Value=\"120\"/></Release><Knee><Manual Value=\"6\"/></Knee><Gain><Manual Value=\"3.0\"/></Gain><DryWet><Manual Value=\"0.8\"/></DryWet></Compressor2>\n");
		xml += QStringLiteral("            <Eq8><On><Manual Value=\"true\"/></On><GlobalGain><Manual Value=\"1.5\"/></GlobalGain>\n");
		xml += QStringLiteral("              <Bands.0><ParameterA><IsOn><Manual Value=\"true\"/></IsOn><Mode><Manual Value=\"0\"/></Mode><Freq><Manual Value=\"80\"/></Freq><Gain><Manual Value=\"0\"/></Gain><Q><Manual Value=\"0.7\"/></Q></ParameterA></Bands.0>\n");
		xml += QStringLiteral("              <Bands.1><ParameterA><IsOn><Manual Value=\"true\"/></IsOn><Mode><Manual Value=\"3\"/></Mode><Freq><Manual Value=\"1200\"/></Freq><Gain><Manual Value=\"3.5\"/></Gain><Q><Manual Value=\"1.2\"/></Q></ParameterA></Bands.1>\n");
		xml += QStringLiteral("            </Eq8>\n");
		xml += QStringLiteral("            <Delay><On><Manual Value=\"true\"/></On><DelayLine_TimeL><Manual Value=\"300\"/></DelayLine_TimeL><Feedback><Manual Value=\"0.45\"/></Feedback><DryWet><Manual Value=\"0.3\"/></DryWet></Delay>\n");
		xml += QStringLiteral("            <AutoFilter><On><Manual Value=\"true\"/></On><Cutoff><Manual Value=\"1800\"/></Cutoff><Resonance><Manual Value=\"1.5\"/></Resonance><FilterType><Manual Value=\"0\"/></FilterType><DryWet><Manual Value=\"1.0\"/></DryWet></AutoFilter>\n");
		xml += QStringLiteral("            <Flanger><On><Manual Value=\"true\"/></On><DelayTime><Manual Value=\"3.0\"/></DelayTime><Lfo_Rate><Manual Value=\"0.8\"/></Lfo_Rate><Feedback><Manual Value=\"0.3\"/></Feedback><DryWet><Manual Value=\"0.5\"/></DryWet></Flanger>\n");
		xml += QStringLiteral("            <Redux2><On><Manual Value=\"true\"/></On><BitDepth><Manual Value=\"6\"/></BitDepth><SampleRate><Manual Value=\"11025\"/></SampleRate><DryWet><Manual Value=\"0.7\"/></DryWet></Redux2>\n");
		xml += QStringLiteral("            <StereoGain><On><Manual Value=\"true\"/></On><Gain><Manual Value=\"1.25\"/></Gain><Balance><Manual Value=\"0.2\"/></Balance><StereoWidth><Manual Value=\"1.5\"/></StereoWidth></StereoGain>\n");
		xml += QStringLiteral("            <FrequencyShifter><On><Manual Value=\"true\"/></On><Coarse><Manual Value=\"45\"/></Coarse><Fine><Manual Value=\"2.5\"/></Fine><DryWet><Manual Value=\"0.6\"/></DryWet></FrequencyShifter>\n");
		xml += QStringLiteral("            <MultibandDynamics><On><Manual Value=\"true\"/></On><Amount><Manual Value=\"0.65\"/></Amount><Time><Manual Value=\"1.2\"/></Time><OutputGain><Manual Value=\"2.0\"/></OutputGain></MultibandDynamics>\n");
		xml += QStringLiteral("            <Saturator><On><Manual Value=\"true\"/></On><PreDrive><Manual Value=\"9.0\"/></PreDrive><PostClip><Manual Value=\"-1.0\"/></PostClip><DryWet><Manual Value=\"0.9\"/></DryWet></Saturator>\n");
		xml += QStringLiteral("            <AudioEffectGroupDevice><Branches><AudioEffectBranch><DeviceChain><AudioToAudioDeviceChain><Devices>\n");
		xml += QStringLiteral("              <Reverb><On><Manual Value=\"true\"/></On><DecayTime><Manual Value=\"1200\"/></DecayTime><DryWet><Manual Value=\"0.25\"/></DryWet></Reverb>\n");
		xml += QStringLiteral("            </Devices></AudioToAudioDeviceChain></DeviceChain></AudioEffectBranch></Branches></AudioEffectGroupDevice>\n");
		xml += QStringLiteral("          </Devices></DeviceChain>\n");
		xml += QStringLiteral("        </DeviceChain>\n");
		xml += QStringLiteral("      </MidiTrack>\n");

		// Track 2: Operator -> OpulenZ
		xml += QStringLiteral("      <MidiTrack Id=\"2\">\n");
		xml += QStringLiteral("        <Name><EffectiveName Value=\"FM Lead\"/></Name>\n");
		xml += QStringLiteral("        <DeviceChain>\n");
		xml += QStringLiteral("          <Mixer><Volume><Manual Value=\"1.0\"/></Volume><Speaker><Manual Value=\"true\"/></Speaker></Mixer>\n");
		xml += QStringLiteral("          <MainSequencer><ClipTimeable><ArrangerAutomation><Events/></ArrangerAutomation></ClipTimeable></MainSequencer>\n");
		xml += QStringLiteral("          <DeviceChain><Devices><Operator/></Devices></DeviceChain>\n");
		xml += QStringLiteral("        </DeviceChain>\n");
		xml += QStringLiteral("      </MidiTrack>\n");

		xml += QStringLiteral("    </Tracks>\n");
		xml += QStringLiteral("    <MainTrack><DeviceChain><Mixer><Tempo><Manual Value=\"120\"/></Tempo><Volume><Manual Value=\"1.0\"/></Volume></Mixer></DeviceChain></MainTrack>\n");
		xml += QStringLiteral("  </LiveSet>\n");
		xml += QStringLiteral("</Ableton>\n");

		const QString alsPath = tmp.filePath(QStringLiteral("Devices.als"));
		QVERIFY(ArchiveUtil::writeBytesAtomically(alsPath, xml.toUtf8()));

		ImportReport rep = ProjectImportService::instance().prepareImport(
			QString::fromLatin1(AbletonImportAdapter::kAdapterId), alsPath);
		QVERIFY2(rep.ok, qPrintable(rep.fatalErrorMessage));
		QCOMPARE(rep.unsupportedFeatureCount(), 0);
		QVERIFY(rep.partialConversionCount() >= 14);
		QCOMPARE(rep.assets.size(), 1);
		QVERIFY(!rep.assets.first().missing);

		// Verify generated XML contains exact MXM plugin descriptor & control tag names.
		const QString xmlStr = QString::fromUtf8(rep.nativeProjectXml);
		QVERIFY(xmlStr.contains(QStringLiteral("<instrument name=\"audiofileprocessor\">")));
		QVERIFY(xmlStr.contains(QStringLiteral("<instrument name=\"opulenz\">")));
		QVERIFY(xmlStr.contains(QStringLiteral("<ReverbSCControls ")));
		QVERIFY(xmlStr.contains(QStringLiteral("<CompressorControls ")));
		QVERIFY(xmlStr.contains(QStringLiteral("<Eq ")));
		QVERIFY(xmlStr.contains(QStringLiteral("name=\"ladspaeffect\"")));
		QVERIFY(xmlStr.contains(QStringLiteral("value=\"tap_echo\"")));
		QVERIFY(xmlStr.contains(QStringLiteral("value=\"tap_stereo_echo\"")));
		QVERIFY(xmlStr.contains(QStringLiteral("<ladspacontrols ")));
		QVERIFY(xmlStr.contains(QStringLiteral("<DualFilterControls ")));
		QVERIFY(xmlStr.contains(QStringLiteral("<Flanger ")));
		QVERIFY(xmlStr.contains(QStringLiteral("<bitcrushcontrols ")));
		QVERIFY(xmlStr.contains(QStringLiteral("<AmplifierControls ")));
		QVERIFY(xmlStr.contains(QStringLiteral("<stereoenhancercontrols ")));
		QVERIFY(xmlStr.contains(QStringLiteral("<FrequencyShifterControls ")));
		QVERIFY(xmlStr.contains(QStringLiteral("<LOMMControls ")));
		QVERIFY(xmlStr.contains(QStringLiteral("<SlewDistortionControls ")));

		QDomDocument importDoc;
		QVERIFY(importDoc.setContent(rep.nativeProjectXml));
		const QDomNodeList afpNodes = importDoc.elementsByTagName(QStringLiteral("audiofileprocessor"));
		QCOMPARE(afpNodes.size(), 1);
		QCOMPARE(afpNodes.at(0).toElement().attribute(QStringLiteral("src")),
			QStringLiteral("local:resources/snare.wav"));

		// Promote staged sample & load through live Song via ProjectSessionController!
		QString managedAssetsDir;
		QVERIFY(ProjectImportService::promoteStagedAssetsToManagedDir(
			rep.stagingDir, QStringLiteral("Devices"), &managedAssetsDir));
		rep.assetBaseDir = managedAssetsDir;
		ProjectImportService::cleanupStaging(rep.stagingDir);

		ProjectSessionController controller;
		QSignalSpy readySpy(&controller, &ProjectSessionController::projectReady);
		QSignalSpy failSpy(&controller, &ProjectSessionController::projectFailed);

		controller.requestOpenForeignImport(rep);
		QTRY_COMPARE_WITH_TIMEOUT(readySpy.count() + failSpy.count(), 1, 10000);
		QCOMPARE(failSpy.count(), 0);
		QCOMPARE(readySpy.count(), 1);

		Song* song = Engine::getSong();
		QVERIFY(song != nullptr);
		QCOMPARE(song->tracks().size(), std::size_t{2});

#ifdef MXM_BUILD_WIN32
		// On Windows, plugin DLLs link against mxm.exe's PE import table and cannot
		// load directly inside a standalone unit test executable. Verify end-to-end
		// plugin loading through the real mxm.exe host binary instead.
		verifyProjectLoadsInHostExecutable(tmp, rep.nativeProjectXml, QStringLiteral("devices_host"));
#else
		auto* fxTrack = dynamic_cast<InstrumentTrack*>(song->tracks()[0]);
		QVERIFY(fxTrack != nullptr);
		QVERIFY(fxTrack->instrument() != nullptr);
		QCOMPARE(QString::fromUtf8(fxTrack->instrument()->descriptor()->name), QStringLiteral("audiofileprocessor"));

		auto* fmTrack = dynamic_cast<InstrumentTrack*>(song->tracks()[1]);
		QVERIFY(fmTrack != nullptr);
		QVERIFY(fmTrack->instrument() != nullptr);
		QCOMPARE(QString::fromUtf8(fmTrack->instrument()->descriptor()->name), QStringLiteral("opulenz"));

		auto audioFileProcessorSrc = [](Instrument* instrument) {
			QDomDocument settingsDoc;
			QDomElement root = settingsDoc.createElement(QStringLiteral("root"));
			settingsDoc.appendChild(root);
			const QDomElement settingsEl = instrument->saveState(settingsDoc, root);
			return settingsEl.attribute(QStringLiteral("src"));
		};
		const QString loadedAfpSrc = audioFileProcessorSrc(fxTrack->instrument());
		QVERIFY2(!loadedAfpSrc.isEmpty(), "AudioFileProcessor did not load the imported sample");
		QVERIFY(QFileInfo::exists(PathUtil::toAbsolute(loadedAfpSrc)));
		QVERIFY2(!song->errorSummary().contains(QStringLiteral("Sample not found")),
			qPrintable(song->errorSummary()));

		// Expect 13 real native effects (11 stock + StereoEnhancer from StereoGain width + 1 flattened rack Reverb).
		const auto& fxList = fxTrack->audioBusHandle()->effects()->effects();
		QCOMPARE(fxList.size(), std::size_t{13});
		for (Effect* eff : fxList)
		{
			QVERIFY2(dynamic_cast<DummyEffect*>(eff) == nullptr,
				qPrintable(QStringLiteral("Effect '%1' fell back to DummyEffect!").arg(QString::fromUtf8(eff->descriptor()->name))));
		}

		// Save and reopen to confirm native effects survive persistence round-trip.
		const QString mmpPath = tmp.filePath(QStringLiteral("devices_roundtrip.mmp"));
		QVERIFY(song->saveProjectFile(mmpPath, false));
		readySpy.clear();
		controller.requestOpenFile(mmpPath, false, false);
		QTRY_COMPARE_WITH_TIMEOUT(readySpy.count(), 1, 10000);

		auto* reopenedTrack = dynamic_cast<InstrumentTrack*>(song->tracks()[0]);
		QVERIFY(reopenedTrack != nullptr);
		QCOMPARE(reopenedTrack->audioBusHandle()->effects()->effects().size(), std::size_t{13});
		QVERIFY(reopenedTrack->instrument() != nullptr);
		QCOMPARE(QString::fromUtf8(reopenedTrack->instrument()->descriptor()->name), QStringLiteral("audiofileprocessor"));
		const QString reopenedAfpSrc = audioFileProcessorSrc(reopenedTrack->instrument());
		QVERIFY2(!reopenedAfpSrc.isEmpty(), "AudioFileProcessor sample did not survive save/reopen");
		QVERIFY(QFileInfo::exists(PathUtil::toAbsolute(reopenedAfpSrc)));
		QVERIFY2(!song->errorSummary().contains(QStringLiteral("Sample not found")),
			qPrintable(song->errorSummary()));
#endif
	}

	void live9RoutingAndParameterFidelity()
	{
		QTemporaryDir tmp;
		ProjectStoragePaths::ScopedDataRootOverride dataRoot(tmp.filePath(QStringLiteral("appdata")));

		const QString xml = QStringLiteral(R"(<?xml version="1.0" encoding="UTF-8"?>
<Ableton MajorVersion="4" MinorVersion="9.0_305" Creator="Ableton Live 9.0.4">
  <LiveSet>
    <Tracks>
      <ReturnTrack Id="2">
        <Name><EffectiveName Value="A-Reverb"/></Name>
        <DeviceChain>
          <AudioOutputRouting><Target Value="AudioOut/Master"/></AudioOutputRouting>
          <Mixer>
            <Volume><Manual Value="0.9"/></Volume>
            <Speaker><Manual Value="true"/></Speaker>
            <Sends>
              <TrackSendHolder><Send><Manual Value="0.5"/></Send><Active Value="false"/></TrackSendHolder>
              <TrackSendHolder><Send><Manual Value="0.5"/></Send><Active Value="false"/></TrackSendHolder>
            </Sends>
          </Mixer>
          <DeviceChain><Devices>
            <Reverb Id="1">
              <On><Manual Value="true"/></On>
              <DecayTime><Manual Value="3624.51904"/></DecayTime>
              <ShelfHighOn><Manual Value="true"/></ShelfHighOn>
              <ShelfHiFreq><Manual Value="1314.0647"/></ShelfHiFreq>
              <MixDirect><Manual Value="1"/></MixDirect>
              <MixDiffuse><Manual Value="0.965857"/></MixDiffuse>
              <MixReflect><Manual Value="1.9953"/></MixReflect>
            </Reverb>
          </Devices></DeviceChain>
        </DeviceChain>
      </ReturnTrack>
      <ReturnTrack Id="3">
        <Name><EffectiveName Value="B-Delay"/></Name>
        <DeviceChain>
          <AudioOutputRouting><Target Value="AudioOut/Master"/></AudioOutputRouting>
          <Mixer>
            <Volume><Manual Value="0.8"/></Volume>
            <Speaker><Manual Value="true"/></Speaker>
          </Mixer>
          <DeviceChain><Devices>
            <CrossDelay Id="7">
              <On><Manual Value="true"/></On>
              <Linked><Manual Value="false"/></Linked>
              <SyncModeLeft><Manual Value="true"/></SyncModeLeft>
              <BeatDelayEnumL><Manual Value="3"/></BeatDelayEnumL>
              <MsDelayLeft><Manual Value="22.1"/></MsDelayLeft>
              <SyncModeRight><Manual Value="true"/></SyncModeRight>
              <BeatDelayEnumR><Manual Value="5"/></BeatDelayEnumR>
              <MsDelayRight><Manual Value="22.9"/></MsDelayRight>
              <Feedback><Manual Value="0.21"/></Feedback>
              <DryWet><Manual Value="1"/></DryWet>
            </CrossDelay>
          </Devices></DeviceChain>
        </DeviceChain>
      </ReturnTrack>
      <AudioTrack Id="8">
        <Name><EffectiveName Value="Live9-FX"/></Name>
        <DeviceChain>
          <AudioOutputRouting><Target Value="AudioOut/Master"/></AudioOutputRouting>
          <Mixer>
            <Volume><Manual Value="0.5"/></Volume>
            <Pan><Manual Value="0.0"/></Pan>
            <Speaker><Manual Value="true"/></Speaker>
            <Sends>
              <TrackSendHolder><Send><Manual Value="0.0003162277571"/></Send><Active Value="true"/></TrackSendHolder>
              <TrackSendHolder><Send><Manual Value="0.25"/></Send><Active Value="true"/></TrackSendHolder>
            </Sends>
          </Mixer>
          <MainSequencer><Sample><ArrangerAutomation><Events/></ArrangerAutomation></Sample></MainSequencer>
          <DeviceChain><Devices>
            <AutoFilter Id="0">
              <On><Manual Value="true"/></On>
              <FilterType><Manual Value="0"/></FilterType>
              <Cutoff><Manual Value="127"/></Cutoff>
              <Resonance><Manual Value="0.82"/></Resonance>
            </AutoFilter>
            <Compressor2 Id="1">
              <On><Manual Value="true"/></On>
              <Threshold><Manual Value="0.25"/></Threshold>
              <Ratio><Manual Value="4"/></Ratio>
              <Attack><Manual Value="2"/></Attack>
              <Release><Manual Value="50"/></Release>
              <AutoReleaseControlOnOff><Manual Value="true"/></AutoReleaseControlOnOff>
              <GainCompensation><Manual Value="true"/></GainCompensation>
              <Model><Manual Value="1"/></Model>
              <LookAhead><Manual Value="2"/></LookAhead>
              <DryWet><Manual Value="0.6"/></DryWet>
              <Knee><Manual Value="6"/></Knee>
            </Compressor2>
            <Phaser Id="2">
              <On><Manual Value="true"/></On>
              <CenterFrequency><Manual Value="1000"/></CenterFrequency>
              <PoleCount><Manual Value="4"/></PoleCount>
              <Q><Manual Value="0.5"/></Q>
              <Feedback><Manual Value="0.3"/></Feedback>
              <LfoAmount><Manual Value="0.4"/></LfoAmount>
              <DryWet><Manual Value="0.8"/></DryWet>
            </Phaser>
            <CrossDelay Id="3">
              <On><Manual Value="true"/></On>
              <Linked><Manual Value="false"/></Linked>
              <SyncModeLeft><Manual Value="false"/></SyncModeLeft>
              <MsDelayLeft><Manual Value="250"/></MsDelayLeft>
              <SyncModeRight><Manual Value="false"/></SyncModeRight>
              <MsDelayRight><Manual Value="375"/></MsDelayRight>
              <Feedback><Manual Value="0.4"/></Feedback>
              <DryWet><Manual Value="0.5"/></DryWet>
            </CrossDelay>
            <MultibandDynamics Id="4">
              <On><Manual Value="true"/></On>
              <SplitLowMid><Manual Value="120"/></SplitLowMid>
              <SplitMidHigh><Manual Value="2500"/></SplitMidHigh>
              <SplitLowMidOn Value="true"/>
              <SplitMidHighOn Value="true"/>
              <SoftKnee><Manual Value="true"/></SoftKnee>
              <OutputGain><Manual Value="0"/></OutputGain>
              <GlobalAmount><Manual Value="1"/></GlobalAmount>
              <GlobalTime><Manual Value="1"/></GlobalTime>
              <GainLow><Manual Value="0"/></GainLow>
              <GainMid><Manual Value="0"/></GainMid>
              <GainHigh><Manual Value="0"/></GainHigh>
              <AboveThresholdLow><Manual Value="-20"/></AboveThresholdLow>
              <AboveThresholdMid><Manual Value="-20"/></AboveThresholdMid>
              <AboveThresholdHigh><Manual Value="-20"/></AboveThresholdHigh>
              <BelowThresholdLow><Manual Value="-60"/></BelowThresholdLow>
              <BelowThresholdMid><Manual Value="-60"/></BelowThresholdMid>
              <BelowThresholdHigh><Manual Value="-60"/></BelowThresholdHigh>
              <AboveRatioLow><Manual Value="0"/></AboveRatioLow>
              <AboveRatioMid><Manual Value="0"/></AboveRatioMid>
              <AboveRatioHigh><Manual Value="0"/></AboveRatioHigh>
              <BelowRatioLow><Manual Value="0"/></BelowRatioLow>
              <BelowRatioMid><Manual Value="0"/></BelowRatioMid>
              <BelowRatioHigh><Manual Value="0"/></BelowRatioHigh>
              <AttackLow><Manual Value="50"/></AttackLow>
              <AttackMid><Manual Value="10"/></AttackMid>
              <AttackHigh><Manual Value="5"/></AttackHigh>
              <ReleaseLow><Manual Value="300"/></ReleaseLow>
              <ReleaseMid><Manual Value="200"/></ReleaseMid>
              <ReleaseHigh><Manual Value="100"/></ReleaseHigh>
            </MultibandDynamics>
            <AuPluginDevice Id="5">
              <On><Manual Value="true"/></On>
              <PluginDesc><AuPluginInfo>
                <Name Value="SubBoomBass"/>
                <Manufacturer Value="Rob Papen"/>
                <ComponentSubType Value="1346532211"/>
              </AuPluginInfo></PluginDesc>
            </AuPluginDevice>
            <FutureAbletonDevice Id="6">
              <On><Manual Value="true"/></On>
              <UserName Value="QuantumVerb"/>
            </FutureAbletonDevice>
          </Devices></DeviceChain>
        </DeviceChain>
      </AudioTrack>
    </Tracks>
    <MasterTrack>
      <DeviceChain><Mixer>
        <Tempo><Manual Value="120"/></Tempo>
        <Volume><Manual Value="1"/></Volume>
      </Mixer></DeviceChain>
    </MasterTrack>
  </LiveSet>
</Ableton>)");

		const QString alsPath = tmp.filePath(QStringLiteral("live9_fidelity.als"));
		QVERIFY(ArchiveUtil::writeBytesAtomically(alsPath, xml.toUtf8()));

		ImportReport rep = ProjectImportService::instance().prepareImport(
			QString::fromLatin1(AbletonImportAdapter::kAdapterId), alsPath);
		QVERIFY2(rep.ok, qPrintable(rep.fatalErrorMessage));

		// Check explicit diagnostics: AuPluginDevice -> UnavailablePlugin, FutureAbletonDevice -> UnsupportedFeature.
		QCOMPARE(rep.unavailablePluginCount(), 1);
		bool sawAuDiag = false;
		bool sawUnknownDiag = false;
		for (const auto& d : rep.diagnostics)
		{
			if (d.category == ImportDiagnosticCategory::UnavailablePlugin
				&& d.capabilityOrDependency == QStringLiteral("SubBoomBass")
				&& d.detail.contains(QStringLiteral("Rob Papen"))
				&& d.detail.contains(QStringLiteral("Audio Unit")))
			{
				sawAuDiag = true;
			}
			if (d.category == ImportDiagnosticCategory::UnsupportedFeature
				&& d.capabilityOrDependency.contains(QStringLiteral("FutureAbletonDevice"))
				&& d.capabilityOrDependency.contains(QStringLiteral("QuantumVerb")))
			{
				sawUnknownDiag = true;
			}
		}
		QVERIFY(sawAuDiag);
		QVERIFY(sawUnknownDiag);

		// Parse generated MXM XML.
		QDomDocument doc;
		QVERIFY(static_cast<bool>(doc.setContent(rep.nativeProjectXml)));
		const QDomElement songEl = doc.documentElement().firstChildElement(QStringLiteral("song"));
		const QDomElement tcEl = songEl.firstChildElement(QStringLiteral("trackcontainer"));
		const QDomElement audioTrackEl = tcEl.firstChildElement(QStringLiteral("track"));
		const QDomElement stEl = audioTrackEl.firstChildElement(QStringLiteral("sampletrack"));
		// No double gain: track vol stays unity (100), mixer channel 3 carries 0.5!
		QCOMPARE(stEl.attribute(QStringLiteral("vol")).toDouble(), 100.0);

		const QDomElement mixerEl = songEl.firstChildElement(QStringLiteral("mixer"));
		QMap<int, QDomElement> channels;
		for (QDomElement ch = mixerEl.firstChildElement(QStringLiteral("mixerchannel"));
			!ch.isNull();
			ch = ch.nextSiblingElement(QStringLiteral("mixerchannel")))
		{
			channels.insert(ch.attribute(QStringLiteral("num")).toInt(), ch);
		}
		QVERIFY(channels.contains(0));
		QVERIFY(channels.contains(1)); // A-Reverb
		QVERIFY(channels.contains(2)); // B-Delay
		QVERIFY(channels.contains(3)); // Live9-FX
		QVERIFY(std::abs(channels[3].attribute(QStringLiteral("volume")).toDouble() - 0.5) < 1e-4);

		// Verify Master sends on channels 1, 2, 3 AND positional return sends 3->1 and 3->2!
		auto findSend = [](const QDomElement& chEl, int targetCh) -> std::optional<double> {
			for (QDomElement s = chEl.firstChildElement(QStringLiteral("send"));
				!s.isNull();
				s = s.nextSiblingElement(QStringLiteral("send")))
			{
				if (s.attribute(QStringLiteral("channel")).toInt() == targetCh)
				{
					return s.attribute(QStringLiteral("amount")).toDouble();
				}
			}
			return std::nullopt;
		};
		QCOMPARE(findSend(channels[1], 0).value_or(-1.0), 1.0);
		QVERIFY(!findSend(channels[1], 2).has_value()); // Active="false" return-to-return send must NOT be created!
		QCOMPARE(findSend(channels[2], 0).value_or(-1.0), 1.0);
		QCOMPARE(findSend(channels[3], 0).value_or(-1.0), 1.0);
		const auto sendToReverb = findSend(channels[3], 1);
		const auto sendToDelay = findSend(channels[3], 2);
		QVERIFY(sendToReverb.has_value());
		QVERIFY(sendToDelay.has_value());
		QVERIFY(std::abs(*sendToReverb - 0.0003162277571) < 1e-5);
		QVERIFY(std::abs(*sendToDelay - 0.25) < 1e-5);

		auto keyAttr = [](const QDomElement& effEl, const QString& attrName) -> QString {
			const QDomElement keyEl = effEl.firstChildElement(QStringLiteral("key"));
			for (QDomElement a = keyEl.firstChildElement(QStringLiteral("attribute"));
				!a.isNull();
				a = a.nextSiblingElement(QStringLiteral("attribute")))
			{
				if (a.attribute(QStringLiteral("name")) == attrName)
				{
					return a.attribute(QStringLiteral("value"));
				}
			}
			return {};
		};
		auto ladspaPort = [](const QDomElement& effEl, const QString& portTag) -> double {
			return effEl.firstChildElement(QStringLiteral("ladspacontrols"))
				.firstChildElement(portTag)
				.attribute(QStringLiteral("data"))
				.toDouble();
		};

		// Verify Reverb Live 9 parameters (color = 1314.0647 Hz, wet ~ 0.7475).
		const QDomElement revEff = channels[1].firstChildElement(QStringLiteral("fxchain")).firstChildElement(QStringLiteral("effect"));
		QCOMPARE(revEff.attribute(QStringLiteral("name")), QStringLiteral("reverbsc"));
		QVERIFY(std::abs(revEff.firstChildElement(QStringLiteral("ReverbSCControls")).attribute(QStringLiteral("color")).toDouble() - 1314.06) < 1.0);
		QVERIFY(revEff.attribute(QStringLiteral("wet")).toDouble() > 0.7);

		// Verify B-Delay CrossDelay synced asymmetric: BeatDelayEnumL=3 (500 ms), BeatDelayEnumR=5 (750 ms) at 120 BPM.
		const QDomElement retDelEff = channels[2].firstChildElement(QStringLiteral("fxchain")).firstChildElement(QStringLiteral("effect"));
		const bool expectTapEcho = NativeProjectBuilder::findLadspaPluginByLabel(QStringLiteral("tap_stereo_echo")).has_value();
		const bool expectCalfPhaser = NativeProjectBuilder::findLadspaPluginByLabel(QStringLiteral("Phaser")).has_value();
		QVERIFY2(expectTapEcho, "Bundled TAP Stereo Echo (tap_echo) must be discoverable via LADSPA_PATH!");
		QVERIFY2(expectCalfPhaser, "Bundled Calf Phaser (veal) must be discoverable via LADSPA_PATH!");

		QCOMPARE(retDelEff.attribute(QStringLiteral("name")), QStringLiteral("ladspaeffect"));
		QCOMPARE(keyAttr(retDelEff, QStringLiteral("file")), QStringLiteral("tap_echo"));
		QCOMPARE(keyAttr(retDelEff, QStringLiteral("plugin")), QStringLiteral("tap_stereo_echo"));
		QVERIFY(!keyAttr(retDelEff, QStringLiteral("file")).endsWith(QStringLiteral(".so")));
		QVERIFY(!keyAttr(retDelEff, QStringLiteral("file")).endsWith(QStringLiteral(".dll")));
		QVERIFY(std::abs(ladspaPort(retDelEff, QStringLiteral("port00")) - 500.0) < 0.5);
		QVERIFY(std::abs(ladspaPort(retDelEff, QStringLiteral("port02")) - 750.0) < 0.5);
		QVERIFY(std::abs(ladspaPort(retDelEff, QStringLiteral("port01")) - 21.0) < 0.5);
		QVERIFY(std::abs(ladspaPort(retDelEff, QStringLiteral("port03")) - 21.0) < 0.5);
		QCOMPARE(ladspaPort(retDelEff, QStringLiteral("port07")), 1.0); // Cross Mode enabled

		// Verify track FX parameters.
		QDomNodeList fxNodes = stEl.firstChildElement(QStringLiteral("fxchain")).elementsByTagName(QStringLiteral("effect"));
		QCOMPARE(fxNodes.size(), 5);

		// AutoFilter: Cutoff=127 (MIDI pitch) -> ~12544 Hz.
		const QDomElement afEff = fxNodes.at(0).toElement();
		QCOMPARE(afEff.attribute(QStringLiteral("name")), QStringLiteral("dualfilter"));
		const double cut1 = afEff.firstChildElement(QStringLiteral("DualFilterControls")).attribute(QStringLiteral("cut1")).toDouble();
		QVERIFY2(cut1 > 12500.0 && cut1 < 12600.0, qPrintable(QString::number(cut1)));

		// Compressor2: linear 0.25 -> -12.04 dB, autoMakeup=1, autoRelease=100, peakmode=1, lookahead=1/10, mix=60, wet=1.
		const QDomElement cmpEff = fxNodes.at(1).toElement();
		QCOMPARE(cmpEff.attribute(QStringLiteral("name")), QStringLiteral("compressor"));
		QCOMPARE(cmpEff.attribute(QStringLiteral("wet")).toDouble(), 1.0);
		const QDomElement cmpCtrl = cmpEff.firstChildElement(QStringLiteral("CompressorControls"));
		QVERIFY(std::abs(cmpCtrl.attribute(QStringLiteral("threshold")).toDouble() - (-12.0412)) < 0.05);
		QCOMPARE(cmpCtrl.attribute(QStringLiteral("autoMakeup")).toInt(), 1);
		QCOMPARE(cmpCtrl.attribute(QStringLiteral("autoRelease")).toDouble(), 100.0);
		QCOMPARE(cmpCtrl.attribute(QStringLiteral("peakmode")).toInt(), 1);
		QCOMPARE(cmpCtrl.attribute(QStringLiteral("lookahead")).toInt(), 1);
		QCOMPARE(cmpCtrl.attribute(QStringLiteral("lookaheadLength")).toDouble(), 10.0);
		QCOMPARE(cmpCtrl.attribute(QStringLiteral("mix")).toDouble(), 60.0);

		// Phaser -> Calf Phaser LADSPA (extension-free file="veal", plugin="Phaser").
		const QDomElement phEff = fxNodes.at(2).toElement();
		QCOMPARE(phEff.attribute(QStringLiteral("name")), QStringLiteral("ladspaeffect"));
		QCOMPARE(keyAttr(phEff, QStringLiteral("file")), QStringLiteral("veal"));
		QCOMPARE(keyAttr(phEff, QStringLiteral("plugin")), QStringLiteral("Phaser"));
		QCOMPARE(ladspaPort(phEff, QStringLiteral("port04")), 1000.0); // Center Freq
		QVERIFY(std::abs(ladspaPort(phEff, QStringLiteral("port05")) - 4320.0) < 1.0); // 0.4 * 10800 cents
		QVERIFY(std::abs(ladspaPort(phEff, QStringLiteral("port07")) - 0.3) < 0.01); // Feedback
		QCOMPARE(ladspaPort(phEff, QStringLiteral("port08")), 4.0); // # Stages
		QVERIFY(std::abs(ladspaPort(phEff, QStringLiteral("port011")) - 0.8) < 0.01); // Wet Amount
		QVERIFY(std::abs(ladspaPort(phEff, QStringLiteral("port012")) - 0.2) < 0.01); // Dry Amount

		// CrossDelay unsynced asymmetric: 250 ms L / 375 ms R, fb 40%, Cross Mode=1.
		const QDomElement delEff = fxNodes.at(3).toElement();
		QCOMPARE(delEff.attribute(QStringLiteral("name")), QStringLiteral("ladspaeffect"));
		QCOMPARE(keyAttr(delEff, QStringLiteral("file")), QStringLiteral("tap_echo"));
		QCOMPARE(keyAttr(delEff, QStringLiteral("plugin")), QStringLiteral("tap_stereo_echo"));
		QVERIFY(std::abs(ladspaPort(delEff, QStringLiteral("port00")) - 250.0) < 0.5);
		QVERIFY(std::abs(ladspaPort(delEff, QStringLiteral("port02")) - 375.0) < 0.5);
		QVERIFY(std::abs(ladspaPort(delEff, QStringLiteral("port01")) - 40.0) < 0.5);
		QVERIFY(std::abs(ladspaPort(delEff, QStringLiteral("port03")) - 40.0) < 0.5);
		QCOMPARE(ladspaPort(delEff, QStringLiteral("port07")), 1.0);

		// MultibandDynamics -> LOMM (NOT OTT defaults!).
		const QDomElement mbEff = fxNodes.at(4).toElement();
		QCOMPARE(mbEff.attribute(QStringLiteral("name")), QStringLiteral("lomm"));
		const QDomElement mbCtrl = mbEff.firstChildElement(QStringLiteral("LOMMControls"));
		QCOMPARE(mbCtrl.attribute(QStringLiteral("split1")).toDouble(), 2500.0);
		QCOMPARE(mbCtrl.attribute(QStringLiteral("split2")).toDouble(), 120.0);
		QCOMPARE(mbCtrl.attribute(QStringLiteral("atkH")).toDouble(), 5.0);
		QCOMPARE(mbCtrl.attribute(QStringLiteral("atkM")).toDouble(), 10.0);
		QCOMPARE(mbCtrl.attribute(QStringLiteral("atkL")).toDouble(), 50.0);
		QCOMPARE(mbCtrl.attribute(QStringLiteral("relH")).toDouble(), 100.0);
		QCOMPARE(mbCtrl.attribute(QStringLiteral("relM")).toDouble(), 200.0);
		QCOMPARE(mbCtrl.attribute(QStringLiteral("relL")).toDouble(), 300.0);
		QCOMPARE(mbCtrl.attribute(QStringLiteral("outHigh")).toDouble(), 0.0);
		QCOMPARE(mbCtrl.attribute(QStringLiteral("outMid")).toDouble(), 0.0);
		QCOMPARE(mbCtrl.attribute(QStringLiteral("outLow")).toDouble(), 0.0);
		QCOMPARE(mbCtrl.attribute(QStringLiteral("aRatioH")).toDouble(), 1.0);
		QCOMPARE(mbCtrl.attribute(QStringLiteral("aRatioM")).toDouble(), 1.0);
		QCOMPARE(mbCtrl.attribute(QStringLiteral("aRatioL")).toDouble(), 1.0);
		QCOMPARE(mbCtrl.attribute(QStringLiteral("bRatioH")).toDouble(), 1.0);
		QCOMPARE(mbCtrl.attribute(QStringLiteral("bRatioM")).toDouble(), 1.0);
		QCOMPARE(mbCtrl.attribute(QStringLiteral("bRatioL")).toDouble(), 1.0);
		QCOMPARE(mbCtrl.attribute(QStringLiteral("depth")).toDouble(), 1.0);

		// Verify live loading produces real LadspaEffect instances (zero DummyEffects!) on track and returns!
		ProjectSessionController controller;
		QSignalSpy readySpy(&controller, &ProjectSessionController::projectReady);
		QSignalSpy failSpy(&controller, &ProjectSessionController::projectFailed);
		controller.requestOpenForeignImport(rep);
		QTRY_COMPARE_WITH_TIMEOUT(readySpy.count() + failSpy.count(), 1, 10000);
		QCOMPARE(failSpy.count(), 0);
		QCOMPARE(readySpy.count(), 1);
		Song* song = Engine::getSong();
		QVERIFY(song != nullptr);
		QCOMPARE(song->tracks().size(), std::size_t{1});

#ifdef MXM_BUILD_WIN32
		// On Windows, verify real plugin & LADSPA instantiation inside mxm.exe.
		verifyProjectLoadsInHostExecutable(tmp, rep.nativeProjectXml, QStringLiteral("live9_host"));
#else
		auto* mixer = Engine::mixer();
		QVERIFY(mixer != nullptr);
		// Check return channel 2 (B-Delay) instantiated real ladspaeffect (not DummyEffect).
		const auto& ret2Fx = mixer->mixerChannel(2)->m_fxChain.effects();
		QCOMPARE(ret2Fx.size(), std::size_t{1});
		QVERIFY2(dynamic_cast<DummyEffect*>(ret2Fx[0]) == nullptr, "B-Delay TAP Stereo Echo fell back to DummyEffect!");
		QCOMPARE(QString::fromUtf8(ret2Fx[0]->descriptor()->name), QStringLiteral("ladspaeffect"));
		// Check track channel 3 (Live9-FX) has real ladspaeffect for Phaser & CrossDelay.
		const auto& trackFx = mixer->mixerChannel(3)->m_fxChain.effects();
		Q_UNUSED(trackFx);
		auto* live9Track = dynamic_cast<SampleTrack*>(song->tracks()[0]);
		QVERIFY(live9Track != nullptr);
		const auto& trackEffs = live9Track->audioBusHandle()->effects()->effects();
		QCOMPARE(trackEffs.size(), std::size_t{5});
		for (Effect* eff : trackEffs)
		{
			QVERIFY2(dynamic_cast<DummyEffect*>(eff) == nullptr,
				qPrintable(QStringLiteral("Track effect '%1' fell back to DummyEffect!").arg(QString::fromUtf8(eff->descriptor()->name))));
		}
		QCOMPARE(QString::fromUtf8(trackEffs[2]->descriptor()->name), QStringLiteral("ladspaeffect"));
		QCOMPARE(QString::fromUtf8(trackEffs[3]->descriptor()->name), QStringLiteral("ladspaeffect"));
#endif

		// Verify graceful fallback when LADSPA plugins are unavailable (allowLadspa=false).
		bool phaserUsedLadspa = true;
		NativeProjectBuilder::PhaserSpec phFallback;
		phFallback.allowLadspa = false;
		const auto phFallbackEff = NativeProjectBuilder::makePhaserEffect(phFallback, &phaserUsedLadspa);
		QVERIFY(!phaserUsedLadspa);
		QCOMPARE(phFallbackEff.plugin.hostDescriptorName, QStringLiteral("flanger"));

		bool delayUsedLadspa = true;
		NativeProjectBuilder::StereoDelaySpec sdFallback;
		sdFallback.allowLadspa = false;
		const auto sdFallbackEff = NativeProjectBuilder::makeStereoDelayEffect(sdFallback, &delayUsedLadspa);
		QVERIFY(!delayUsedLadspa);
		QCOMPARE(sdFallbackEff.plugin.hostDescriptorName, QStringLiteral("delay"));

		ProjectImportService::cleanupStaging(rep.stagingDir);
	}

	void extensibilityRegisterMockAdapter()
	{
		ProjectImportService localRegistry;
		localRegistry.registerAdapter(std::make_unique<MockDawAdapter>());
		QCOMPARE(localRegistry.adapters().size(), 1);
		QCOMPARE(localRegistry.adapters().first().id, QStringLiteral("mock-daw"));

		QTemporaryDir tmp;
		ProjectStoragePaths::ScopedDataRootOverride dataRoot(tmp.filePath(QStringLiteral("appdata")));
		const QString mockFile = tmp.filePath(QStringLiteral("demo.mdaw"));
		QVERIFY(ArchiveUtil::writeBytesAtomically(mockFile, QByteArray("mock")));

		ImportReport rep = localRegistry.prepareImport({}, mockFile);
		QVERIFY(rep.ok);
		QCOMPARE(rep.adapterId, QStringLiteral("mock-daw"));
		ProjectImportService::cleanupStaging(rep.stagingDir);
	}

	void relinkPreservesSelectedCandidateIdInMultiAlsZip()
	{
		QTemporaryDir tmp;
		ProjectStoragePaths::ScopedDataRootOverride dataRoot(tmp.filePath(QStringLiteral("appdata")));

		const QByteArray alsFirst = buildSyntheticAlsXml(false, false, QStringLiteral("Samples/kick.wav"));
		const QByteArray alsSecond = buildSyntheticAlsXml(true, false, QStringLiteral("Samples/missing_target.wav"));
		QByteArray gzFirst;
		QByteArray gzSecond;
		QVERIFY(ArchiveUtil::gzipCompress(alsFirst, gzFirst));
		QVERIFY(ArchiveUtil::gzipCompress(alsSecond, gzSecond));

		const QString zipPath = tmp.filePath(QStringLiteral("MultiSet.zip"));
		std::vector<ZipWriteEntry> zipEntries = {
			{ QStringLiteral("MultiSet/A_First.als"), gzFirst },
			{ QStringLiteral("MultiSet/Z_Target.als"), gzSecond },
		};
		QVERIFY(ArchiveUtil::writeZipAtomically(zipPath, zipEntries));

		ImportOptions opts;
		opts.selectedCandidateId = QStringLiteral("MultiSet/Z_Target.als");
		ImportReport rep = ProjectImportService::instance().prepareImport(
			QString::fromLatin1(AbletonImportAdapter::kAdapterId), zipPath, opts);
		QVERIFY2(rep.ok, qPrintable(rep.fatalErrorMessage));
		QCOMPARE(rep.sourceDisplayName, QStringLiteral("Z_Target"));
		QCOMPARE(rep.missingAssetCount(), 1);

		const QString relinkWav = tmp.filePath(QStringLiteral("replacement.wav"));
		QVERIFY(ArchiveUtil::writeBytesAtomically(relinkWav, makeMinimalWavBytes()));

		QHash<QString, QString> relinkMap;
		relinkMap.insert(QStringLiteral("Samples/missing_target.wav"), relinkWav);
		ImportReport rebuilt = ProjectImportService::instance().relinkAndRebuild(rep, relinkMap);
		QVERIFY2(rebuilt.ok, qPrintable(rebuilt.fatalErrorMessage));
		QCOMPARE(rebuilt.sourceDisplayName, QStringLiteral("Z_Target"));
		QCOMPARE(rebuilt.missingAssetCount(), 0);
		ProjectImportService::cleanupStaging(rebuilt.stagingDir);
	}

	void deduplicatesMissingAssetsAndFixesDeviceParamMapping()
	{
		QTemporaryDir tmp;
		ProjectStoragePaths::ScopedDataRootOverride dataRoot(tmp.filePath(QStringLiteral("appdata")));

		QString xml;
		xml += QStringLiteral("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n");
		xml += QStringLiteral("<Ableton MajorVersion=\"5\" Creator=\"Ableton Live 12.0\">\n");
		xml += QStringLiteral("  <LiveSet>\n");
		xml += QStringLiteral("    <Tracks>\n");
		xml += QStringLiteral("      <AudioTrack Id=\"1\">\n");
		xml += QStringLiteral("        <Name><EffectiveName Value=\"Shared Missing\"/></Name>\n");
		xml += QStringLiteral("        <DeviceChain>\n");
		xml += QStringLiteral("          <Mixer><Volume><Manual Value=\"1.0\"/></Volume><Speaker><Manual Value=\"true\"/></Speaker></Mixer>\n");
		xml += QStringLiteral("          <MainSequencer><Sample><ArrangerAutomation><Events>\n");
		xml += QStringLiteral("            <AudioClip Id=\"0\" Time=\"0\"><Name Value=\"C1\"/><CurrentStart Value=\"0\"/><CurrentEnd Value=\"4\"/><SampleRef><FileRef><RelativePath Value=\"Samples/ghost.wav\"/></FileRef></SampleRef></AudioClip>\n");
		xml += QStringLiteral("            <AudioClip Id=\"1\" Time=\"4\"><Name Value=\"C2\"/><CurrentStart Value=\"4\"/><CurrentEnd Value=\"8\"/><SampleRef><FileRef><RelativePath Value=\"Samples/ghost.wav\"/></FileRef></SampleRef></AudioClip>\n");
		xml += QStringLiteral("            <AudioClip Id=\"2\" Time=\"8\"><Name Value=\"C3\"/><CurrentStart Value=\"8\"/><CurrentEnd Value=\"12\"/><SampleRef><FileRef><RelativePath Value=\"Samples/ghost.wav\"/></FileRef></SampleRef></AudioClip>\n");
		xml += QStringLiteral("          </Events></ArrangerAutomation></Sample></MainSequencer>\n");
		xml += QStringLiteral("          <DeviceChain><Devices>\n");
		xml += QStringLiteral("            <Overdrive><On><Manual Value=\"true\"/></On><Drive><Manual Value=\"50\"/></Drive><DryWet><Manual Value=\"0.8\"/></DryWet></Overdrive>\n");
		xml += QStringLiteral("            <GlueCompressor><On><Manual Value=\"true\"/></On><Threshold><Manual Value=\"-18\"/></Threshold><Ratio><Manual Value=\"4\"/></Ratio><Makeup><Manual Value=\"4.5\"/></Makeup><Gain><Manual Value=\"99\"/></Gain><DryWet><Manual Value=\"1\"/></DryWet></GlueCompressor>\n");
		xml += QStringLiteral("            <Delay><On><Manual Value=\"true\"/></On><DelayLine_TimeL><Manual Value=\"5\"/></DelayLine_TimeL><Feedback><Manual Value=\"0.2\"/></Feedback><DryWet><Manual Value=\"0.4\"/></DryWet></Delay>\n");
		xml += QStringLiteral("          </Devices></DeviceChain>\n");
		xml += QStringLiteral("        </DeviceChain>\n");
		xml += QStringLiteral("      </AudioTrack>\n");
		xml += QStringLiteral("    </Tracks>\n");
		xml += QStringLiteral("    <MainTrack><DeviceChain><Mixer><Tempo><Manual Value=\"120\"/></Tempo><Volume><Manual Value=\"1\"/></Volume></Mixer></DeviceChain></MainTrack>\n");
		xml += QStringLiteral("  </LiveSet>\n");
		xml += QStringLiteral("</Ableton>\n");

		const QString alsPath = tmp.filePath(QStringLiteral("dedup_and_params.als"));
		QVERIFY(ArchiveUtil::writeBytesAtomically(alsPath, xml.toUtf8()));

		ImportReport rep = ProjectImportService::instance().prepareImport(
			QString::fromLatin1(AbletonImportAdapter::kAdapterId), alsPath);
		QVERIFY2(rep.ok, qPrintable(rep.fatalErrorMessage));

		// Three clips referencing the same missing WAV must emit only one requirement and one diagnostic.
		QCOMPARE(rep.assets.size(), 1);
		QCOMPARE(rep.missingAssetCount(), 1);

		QDomDocument doc;
		QVERIFY(static_cast<bool>(doc.setContent(rep.nativeProjectXml)));
		const QDomElement stEl = doc.documentElement()
			.firstChildElement(QStringLiteral("song"))
			.firstChildElement(QStringLiteral("trackcontainer"))
			.firstChildElement(QStringLiteral("track"))
			.firstChildElement(QStringLiteral("sampletrack"));
		const QDomNodeList fxNodes = stEl.firstChildElement(QStringLiteral("fxchain"))
			.elementsByTagName(QStringLiteral("effect"));
		QCOMPARE(fxNodes.size(), 3);

		// Overdrive Drive=50 (%) maps linearly to 12 dB (not raw 50 clamped to 24).
		const double drive1 = fxNodes.at(0).toElement()
			.firstChildElement(QStringLiteral("SlewDistortionControls"))
			.attribute(QStringLiteral("drive1")).toDouble();
		QVERIFY(std::abs(drive1 - 12.0) < 0.05);

		// GlueCompressor uses Makeup (4.5 dB), NOT Gain (99).
		const double outGain = fxNodes.at(1).toElement()
			.firstChildElement(QStringLiteral("CompressorControls"))
			.attribute(QStringLiteral("outGain")).toDouble();
		QVERIFY(std::abs(outGain - 4.5) < 0.05);

		// DelayLine_TimeL=5 must remain 5 ms (NOT 5000 ms).
		const QDomElement delEl = fxNodes.at(2).toElement();
		if (delEl.attribute(QStringLiteral("name")) == QStringLiteral("ladspaeffect"))
		{
			const double delayMs = delEl.firstChildElement(QStringLiteral("ladspacontrols"))
				.firstChildElement(QStringLiteral("port00"))
				.attribute(QStringLiteral("data")).toDouble();
			QVERIFY2(delayMs >= 4.9 && delayMs <= 5.1, qPrintable(QString::number(delayMs)));
		}
		else
		{
			const double delaySec = delEl.firstChildElement(QStringLiteral("Delay"))
				.attribute(QStringLiteral("DelayTimeSamples")).toDouble();
			QVERIFY2(delaySec < 0.1, qPrintable(QString::number(delaySec)));
		}

		ProjectImportService::cleanupStaging(rep.stagingDir);
	}
};

QTEST_MAIN(AbletonImportTest)
#include "AbletonImportTest.moc"
