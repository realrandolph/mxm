/*
 * ProjectSemanticDiffTest.cpp - tests for ProjectSemanticDiff and Δ formatting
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

#include <QFile>
#include <QtTest>

#include "ProjectSemanticDiff.h"

using namespace mxm;

namespace
{

QByteArray wrapProject(const QByteArray& headAttrs,
	const QByteArray& tracksXml,
	const QByteArray& mixerXml = {},
	const QByteArray& extraSongXml = {},
	const QByteArray& rootAttrs = "creator=\"MXM\" creatorversion=\"1.3.0\" type=\"song\" version=\"30\"")
{
	QByteArray xml = "<?xml version=\"1.0\"?>\n<!DOCTYPE lmms-project>\n<lmms-project ";
	xml += rootAttrs;
	xml += ">\n  <head ";
	xml += headAttrs;
	xml += "/>\n  <song>\n    <trackcontainer type=\"song\">\n";
	xml += tracksXml;
	xml += "    </trackcontainer>\n";
	if (!mixerXml.isEmpty())
	{
		xml += mixerXml;
		xml += "\n";
	}
	if (!extraSongXml.isEmpty())
	{
		xml += extraSongXml;
		xml += "\n";
	}
	xml += "  </song>\n</lmms-project>\n";
	return xml;
}

} // namespace

class ProjectSemanticDiffTest : public QObject
{
	Q_OBJECT

private slots:
	void crunkDemoRawVsNormalizedIsZero();
	void legacyLmms120MatchesModernMxm();
	void workspaceLayoutAndWindowStateIgnored();
	void trackAddRemoveRenameAndDuplicateNames();
	void clipAddRemoveMoveResizeAndCrossTrackMove();
	void noteEditsDuplicatesAndSameCountReplacement();
	void mixerChannelsRoutesAndEffects();
	void opaquePluginStateCountsAsSingleMod();
	void automationNodesAndProjectSettings();
	void reEditBackToBaselineCancelsChanges();
	void deltaFormattingHelpers();
	void notesAndTimelineHighlightsUseDeltaOne();
	void patternTrackInsertionPreservesNestedScope();
	void groupFolderScaleKeymapDiffing();
	void compressedMmpzIdHintsMatchRenamedTrack();
};

void ProjectSemanticDiffTest::crunkDemoRawVsNormalizedIsZero()
{
#ifdef MXM_TEST_SOURCE_DIR
	const QString path = QString::fromUtf8(MXM_TEST_SOURCE_DIR)
		+ QStringLiteral("/data/projects/shorties/Crunk(Demo).mmp");
	QFile f(path);
	QVERIFY2(f.open(QIODevice::ReadOnly), qPrintable(QStringLiteral("Failed to open %1").arg(path)));
	const QByteArray rawXml = f.readAll();
	QVERIFY(!rawXml.isEmpty());

	bool normOk = false;
	const QByteArray normalized = ProjectSemanticDiff::normalizeToCurrentProjectXml(rawXml, &normOk);
	QVERIFY(normOk);
	QVERIFY(!normalized.isEmpty());

	// Normalized XML should have modern tags (<midiclip>, <mixer>, <patternclip>).
	QVERIFY(normalized.contains("<midiclip"));
	QVERIFY(normalized.contains("<mixer"));

	const NetChangeSummary summary = ProjectSemanticDiff::compare(rawXml, normalized);
	QVERIFY2(!summary.differsFromSaved, "Crunk(Demo) raw vs normalized must not differ");
	QCOMPARE(summary.additions, 0);
	QCOMPARE(summary.modifications, 0);
	QCOMPARE(summary.deletions, 0);
	QCOMPARE(summary.tracksAdded, 0);
	QCOMPARE(summary.tracksModified, 0);
	QCOMPARE(summary.tracksRemoved, 0);
	QCOMPARE(summary.clipsChanged, 0);
	QCOMPARE(summary.mixerChanges, 0);

	const QString fpRaw = ProjectSemanticDiff::computeSemanticFingerprint(rawXml);
	const QString fpNorm = ProjectSemanticDiff::computeSemanticFingerprint(normalized);
	QVERIFY(!fpRaw.isEmpty());
	QCOMPARE(fpRaw, fpNorm);
#else
	QSKIP("MXM_TEST_CRUNK_DEMO_PATH not defined");
#endif
}

void ProjectSemanticDiffTest::legacyLmms120MatchesModernMxm()
{
	const QByteArray legacy =
		"<?xml version=\"1.0\"?>\n"
		"<!DOCTYPE lmms-project>\n"
		"<lmms-project creator=\"LMMS\" version=\"1.0\" type=\"song\" creatorversion=\"1.2.0\">\n"
		"  <head bpm=\"128\" timesig_numerator=\"4\" timesig_denominator=\"4\" mastervol=\"100\" masterpitch=\"0\"/>\n"
		"  <song>\n"
		"    <trackcontainer x=\"10\" y=\"20\" width=\"640\" height=\"300\" visible=\"1\" maximized=\"0\" minimized=\"0\" type=\"song\">\n"
		"      <track type=\"0\" name=\"Lead\" muted=\"0\" solo=\"0\">\n"
		"        <instrumenttrack fxch=\"2\" vol=\"90\" pan=\"0\">\n"
		"          <instrument name=\"tripleoscillator\"><tripleoscillator/></instrument>\n"
		"        </instrumenttrack>\n"
		"        <pattern pos=\"0\" len=\"192\" name=\"Lead\" muted=\"0\">\n"
		"          <note pos=\"0\" len=\"48\" key=\"60\" vol=\"100\" pan=\"0\"/>\n"
		"        </pattern>\n"
		"      </track>\n"
		"    </trackcontainer>\n"
		"    <fxmixer x=\"5\" y=\"400\" width=\"500\" height=\"200\" visible=\"1\">\n"
		"      <fxchannel num=\"0\" volume=\"1\" muted=\"0\" name=\"Master\"/>\n"
		"      <fxchannel num=\"2\" volume=\"0.8\" muted=\"0\" name=\"Lead\"/>\n"
		"    </fxmixer>\n"
		"  </song>\n"
		"</lmms-project>\n";

	const QByteArray modern =
		"<?xml version=\"1.0\"?>\n"
		"<!DOCTYPE mxm-project>\n"
		"<mxm-project creator=\"MXM\" version=\"30\" type=\"song\" creatorversion=\"1.3.0\" creatorplatform=\"linux\">\n"
		"  <head bpm=\"128\" masterpitch=\"0\" mastervol=\"100\" timesig_denominator=\"4\" timesig_numerator=\"4\"/>\n"
		"  <song>\n"
		"    <trackcontainer x=\"99\" y=\"88\" width=\"1200\" height=\"700\" visible=\"1\" maximized=\"1\" minimized=\"0\" type=\"song\">\n"
		"      <track muted=\"0\" name=\"Lead\" solo=\"0\" type=\"0\" id=\"42\">\n"
		"        <instrumenttrack mixch=\"2\" pan=\"0\" vol=\"90\" jo_id=\"99\">\n"
		"          <instrument name=\"tripleoscillator\"><tripleoscillator useWaveTable1=\"0\" useWaveTable2=\"0\" useWaveTable3=\"0\"/></instrument>\n"
		"        </instrumenttrack>\n"
		"        <midiclip len=\"192\" muted=\"0\" name=\"\" pos=\"0\" id=\"123\">\n"
		"          <note key=\"72\" len=\"48\" pan=\"0\" pos=\"0\" type=\"0\" vol=\"100\"/>\n"
		"        </midiclip>\n"
		"      </track>\n"
		"    </trackcontainer>\n"
		"    <mixer x=\"50\" y=\"500\" width=\"800\" height=\"320\" visible=\"0\">\n"
		"      <mixerchannel muted=\"0\" name=\"Master\" num=\"0\" volume=\"1\"/>\n"
		"      <mixerchannel muted=\"0\" name=\"Lead\" num=\"2\" volume=\"0.8\"/>\n"
		"    </mixer>\n"
		"  </song>\n"
		"</mxm-project>\n";

	const NetChangeSummary summary = ProjectSemanticDiff::compare(legacy, modern);
	QVERIFY2(!summary.differsFromSaved, qPrintable(summary.highlights.join(QLatin1String("; "))));
	QCOMPARE(summary.additions, 0);
	QCOMPARE(summary.modifications, 0);
	QCOMPARE(summary.deletions, 0);
}

void ProjectSemanticDiffTest::workspaceLayoutAndWindowStateIgnored()
{
	const QByteArray base = wrapProject(
		"bpm=\"120\" timesig_numerator=\"4\" timesig_denominator=\"4\" mastervol=\"100\"",
		"      <track type=\"0\" name=\"Pad\" muted=\"0\" solo=\"0\" collapsed=\"0\" trackheight=\"32\">\n"
		"        <instrumenttrack mixch=\"0\" vol=\"100\" pan=\"0\"/>\n"
		"      </track>\n",
		"    <mixer x=\"0\" y=\"0\" width=\"600\" height=\"250\" visible=\"1\">\n"
		"      <mixerchannel num=\"0\" name=\"Master\" volume=\"1\" muted=\"0\"/>\n"
		"    </mixer>",
		"    <workspacelayoutcurrent name=\"Default\"/>\n"
		"    <workspacelayoutpreset name=\"Mixing\" geometry=\"0,0,1920,1080\"/>\n"
		"    <pianoroll x=\"10\" y=\"10\" width=\"800\" height=\"600\" visible=\"0\"/>");

	const QByteArray moved = wrapProject(
		"bpm=\"120\" timesig_numerator=\"4\" timesig_denominator=\"4\" mastervol=\"100\"",
		"      <track type=\"0\" name=\"Pad\" muted=\"0\" solo=\"0\" collapsed=\"1\" trackheight=\"64\" selected=\"1\">\n"
		"        <instrumenttrack mixch=\"0\" vol=\"100\" pan=\"0\"/>\n"
		"      </track>\n",
		"    <mixer x=\"300\" y=\"400\" width=\"1200\" height=\"500\" visible=\"0\" maximized=\"1\">\n"
		"      <mixerchannel num=\"0\" name=\"Master\" volume=\"1\" muted=\"0\" solomuted=\"1\"/>\n"
		"    </mixer>",
		"    <workspacelayoutcurrent name=\"Production\"/>\n"
		"    <workspacelayoutpreset name=\"Mastering\" geometry=\"100,100,2560,1440\"/>\n"
		"    <subwindow name=\"Mixer\" x=\"50\" y=\"50\" width=\"900\" height=\"400\"/>\n"
		"    <pianoroll x=\"200\" y=\"150\" width=\"1000\" height=\"700\" visible=\"1\"/>");

	const NetChangeSummary summary = ProjectSemanticDiff::compare(base, moved);
	QVERIFY(!summary.differsFromSaved);
	QCOMPARE(summary.additions, 0);
	QCOMPARE(summary.modifications, 0);
	QCOMPARE(summary.deletions, 0);
	QCOMPARE(ProjectSemanticDiff::computeSemanticFingerprint(base),
		ProjectSemanticDiff::computeSemanticFingerprint(moved));
}

void ProjectSemanticDiffTest::trackAddRemoveRenameAndDuplicateNames()
{
	const QByteArray base = wrapProject(
		"bpm=\"120\" timesig_numerator=\"4\" timesig_denominator=\"4\" mastervol=\"100\"",
		"      <track type=\"0\" name=\"Synth\" muted=\"0\" solo=\"0\">\n"
		"        <instrumenttrack mixch=\"1\" vol=\"80\" pan=\"0\">\n"
		"          <instrument name=\"tripleoscillator\"><tripleoscillator/></instrument>\n"
		"        </instrumenttrack>\n"
		"        <midiclip pos=\"0\" len=\"192\" name=\"A\">\n"
		"          <note pos=\"0\" len=\"48\" key=\"60\" vol=\"100\" pan=\"0\" type=\"0\"/>\n"
		"        </midiclip>\n"
		"      </track>\n"
		"      <track type=\"0\" name=\"Synth\" muted=\"0\" solo=\"0\">\n"
		"        <instrumenttrack mixch=\"2\" vol=\"90\" pan=\"0\"/>\n"
		"      </track>\n");

	// Rename first "Synth" -> "Lead" (counts as 1 modification, NOT delete + add).
	const QByteArray renamed = wrapProject(
		"bpm=\"120\" timesig_numerator=\"4\" timesig_denominator=\"4\" mastervol=\"100\"",
		"      <track type=\"0\" name=\"Lead\" muted=\"0\" solo=\"0\">\n"
		"        <instrumenttrack mixch=\"1\" vol=\"80\" pan=\"0\">\n"
		"          <instrument name=\"tripleoscillator\"><tripleoscillator/></instrument>\n"
		"        </instrumenttrack>\n"
		"        <midiclip pos=\"0\" len=\"192\" name=\"A\">\n"
		"          <note pos=\"0\" len=\"48\" key=\"60\" vol=\"100\" pan=\"0\" type=\"0\"/>\n"
		"        </midiclip>\n"
		"      </track>\n"
		"      <track type=\"0\" name=\"Synth\" muted=\"0\" solo=\"0\">\n"
		"        <instrumenttrack mixch=\"2\" vol=\"90\" pan=\"0\"/>\n"
		"      </track>\n");

	const NetChangeSummary renSummary = ProjectSemanticDiff::compare(base, renamed);
	QCOMPARE(renSummary.tracksAdded, 0);
	QCOMPARE(renSummary.tracksRemoved, 0);
	QCOMPARE(renSummary.tracksModified, 1);
	QCOMPARE(renSummary.additions, 0);
	QCOMPARE(renSummary.modifications, 1);
	QCOMPARE(renSummary.deletions, 0);

	// Track volume edit -> 1 track modification.
	const QByteArray volEdit = wrapProject(
		"bpm=\"120\" timesig_numerator=\"4\" timesig_denominator=\"4\" mastervol=\"100\"",
		"      <track type=\"0\" name=\"Synth\" muted=\"0\" solo=\"0\">\n"
		"        <instrumenttrack mixch=\"1\" vol=\"55\" pan=\"0\">\n"
		"          <instrument name=\"tripleoscillator\"><tripleoscillator/></instrument>\n"
		"        </instrumenttrack>\n"
		"        <midiclip pos=\"0\" len=\"192\" name=\"A\">\n"
		"          <note pos=\"0\" len=\"48\" key=\"60\" vol=\"100\" pan=\"0\" type=\"0\"/>\n"
		"        </midiclip>\n"
		"      </track>\n"
		"      <track type=\"0\" name=\"Synth\" muted=\"0\" solo=\"0\">\n"
		"        <instrumenttrack mixch=\"2\" vol=\"90\" pan=\"0\"/>\n"
		"      </track>\n");

	const NetChangeSummary volSummary = ProjectSemanticDiff::compare(base, volEdit);
	QCOMPARE(volSummary.tracksModified, 1);
	QCOMPARE(volSummary.additions, 0);
	QCOMPARE(volSummary.modifications, 1);
	QCOMPARE(volSummary.deletions, 0);

	// Add one track, remove one duplicate -> +1 -1.
	const QByteArray addAndRemove = wrapProject(
		"bpm=\"120\" timesig_numerator=\"4\" timesig_denominator=\"4\" mastervol=\"100\"",
		"      <track type=\"0\" name=\"Synth\" muted=\"0\" solo=\"0\">\n"
		"        <instrumenttrack mixch=\"1\" vol=\"80\" pan=\"0\">\n"
		"          <instrument name=\"tripleoscillator\"><tripleoscillator/></instrument>\n"
		"        </instrumenttrack>\n"
		"        <midiclip pos=\"0\" len=\"192\" name=\"A\">\n"
		"          <note pos=\"0\" len=\"48\" key=\"60\" vol=\"100\" pan=\"0\" type=\"0\"/>\n"
		"        </midiclip>\n"
		"      </track>\n"
		"      <track type=\"2\" name=\"Vocal\" muted=\"0\" solo=\"0\">\n"
		"        <sampletrack mixch=\"0\" vol=\"100\" pan=\"0\"/>\n"
		"      </track>\n");

	const NetChangeSummary arSummary = ProjectSemanticDiff::compare(base, addAndRemove);
	QCOMPARE(arSummary.tracksAdded, 1);
	QCOMPARE(arSummary.tracksRemoved, 1);
	QCOMPARE(arSummary.additions, 1);
	QCOMPARE(arSummary.deletions, 1);
}

void ProjectSemanticDiffTest::clipAddRemoveMoveResizeAndCrossTrackMove()
{
	const QByteArray base = wrapProject(
		"bpm=\"120\" timesig_numerator=\"4\" timesig_denominator=\"4\" mastervol=\"100\"",
		"      <track type=\"0\" name=\"T1\" muted=\"0\" solo=\"0\">\n"
		"        <midiclip pos=\"0\" len=\"192\" name=\"Verse\">\n"
		"          <note pos=\"0\" len=\"48\" key=\"60\" vol=\"100\" pan=\"0\" type=\"0\"/>\n"
		"        </midiclip>\n"
		"      </track>\n"
		"      <track type=\"0\" name=\"T2\" muted=\"0\" solo=\"0\"/>\n");

	// Move & resize clip on same track -> 1 clip modification, 0 track modifications!
	const QByteArray movedResized = wrapProject(
		"bpm=\"120\" timesig_numerator=\"4\" timesig_denominator=\"4\" mastervol=\"100\"",
		"      <track type=\"0\" name=\"T1\" muted=\"0\" solo=\"0\">\n"
		"        <midiclip pos=\"192\" len=\"384\" name=\"Verse\">\n"
		"          <note pos=\"0\" len=\"48\" key=\"60\" vol=\"100\" pan=\"0\" type=\"0\"/>\n"
		"        </midiclip>\n"
		"      </track>\n"
		"      <track type=\"0\" name=\"T2\" muted=\"0\" solo=\"0\"/>\n");

	const NetChangeSummary mrSummary = ProjectSemanticDiff::compare(base, movedResized);
	QCOMPARE(mrSummary.tracksModified, 0);
	QCOMPARE(mrSummary.clipsModified, 1);
	QCOMPARE(mrSummary.clipsAdded, 0);
	QCOMPARE(mrSummary.clipsRemoved, 0);
	QCOMPARE(mrSummary.notesModified, 0);
	QCOMPARE(mrSummary.modifications, 1);

	// Move clip from T1 to T2 -> -1 clip on T1, +1 clip on T2.
	const QByteArray crossTrack = wrapProject(
		"bpm=\"120\" timesig_numerator=\"4\" timesig_denominator=\"4\" mastervol=\"100\"",
		"      <track type=\"0\" name=\"T1\" muted=\"0\" solo=\"0\"/>\n"
		"      <track type=\"0\" name=\"T2\" muted=\"0\" solo=\"0\">\n"
		"        <midiclip pos=\"0\" len=\"192\" name=\"Verse\">\n"
		"          <note pos=\"0\" len=\"48\" key=\"60\" vol=\"100\" pan=\"0\" type=\"0\"/>\n"
		"        </midiclip>\n"
		"      </track>\n");

	const NetChangeSummary ctSummary = ProjectSemanticDiff::compare(base, crossTrack);
	QCOMPARE(ctSummary.tracksModified, 0);
	QCOMPARE(ctSummary.clipsAdded, 1);
	QCOMPARE(ctSummary.clipsRemoved, 1);
	QCOMPARE(ctSummary.additions, 1);
	QCOMPARE(ctSummary.deletions, 1);
}

void ProjectSemanticDiffTest::noteEditsDuplicatesAndSameCountReplacement()
{
	const QByteArray base = wrapProject(
		"bpm=\"120\" timesig_numerator=\"4\" timesig_denominator=\"4\" mastervol=\"100\"",
		"      <track type=\"0\" name=\"Piano\" muted=\"0\" solo=\"0\">\n"
		"        <midiclip pos=\"0\" len=\"1536\" name=\"Main\">\n"
		"          <note pos=\"0\" len=\"48\" key=\"60\" vol=\"100\" pan=\"0\" type=\"0\"/>\n"
		"          <note pos=\"0\" len=\"48\" key=\"60\" vol=\"100\" pan=\"0\" type=\"0\"/>\n"
		"          <note pos=\"96\" len=\"48\" key=\"64\" vol=\"90\" pan=\"0\" type=\"0\"/>\n"
		"        </midiclip>\n"
		"      </track>\n");

	// Edit velocity of one duplicate note -> 1 note modification, NO clip/track double-count!
	const QByteArray velEdit = wrapProject(
		"bpm=\"120\" timesig_numerator=\"4\" timesig_denominator=\"4\" mastervol=\"100\"",
		"      <track type=\"0\" name=\"Piano\" muted=\"0\" solo=\"0\">\n"
		"        <midiclip pos=\"0\" len=\"1536\" name=\"Main\">\n"
		"          <note pos=\"0\" len=\"48\" key=\"60\" vol=\"100\" pan=\"0\" type=\"0\"/>\n"
		"          <note pos=\"0\" len=\"48\" key=\"60\" vol=\"65\" pan=\"0\" type=\"0\"/>\n"
		"          <note pos=\"96\" len=\"48\" key=\"64\" vol=\"90\" pan=\"0\" type=\"0\"/>\n"
		"        </midiclip>\n"
		"      </track>\n");

	const NetChangeSummary velSummary = ProjectSemanticDiff::compare(base, velEdit);
	QCOMPARE(velSummary.tracksModified, 0);
	QCOMPARE(velSummary.clipsModified, 0);
	QCOMPARE(velSummary.notesModified, 1);
	QCOMPARE(velSummary.notesAdded, 0);
	QCOMPARE(velSummary.notesRemoved, 0);
	QCOMPARE(velSummary.modifications, 1);

	// Same-count replacement: delete note at bar 1 (pos 96, key 64) and add completely different note at bar 8 (pos 1440, key 79).
	const QByteArray replaced = wrapProject(
		"bpm=\"120\" timesig_numerator=\"4\" timesig_denominator=\"4\" mastervol=\"100\"",
		"      <track type=\"0\" name=\"Piano\" muted=\"0\" solo=\"0\">\n"
		"        <midiclip pos=\"0\" len=\"1536\" name=\"Main\">\n"
		"          <note pos=\"0\" len=\"48\" key=\"60\" vol=\"100\" pan=\"0\" type=\"0\"/>\n"
		"          <note pos=\"0\" len=\"48\" key=\"60\" vol=\"100\" pan=\"0\" type=\"0\"/>\n"
		"          <note pos=\"1440\" len=\"96\" key=\"79\" vol=\"110\" pan=\"0\" type=\"0\"/>\n"
		"        </midiclip>\n"
		"      </track>\n");

	const NetChangeSummary repSummary = ProjectSemanticDiff::compare(base, replaced);
	QVERIFY(repSummary.differsFromSaved);
	QCOMPARE(repSummary.notesAdded, 1);
	QCOMPARE(repSummary.notesRemoved, 1);
	QCOMPARE(repSummary.notesModified, 0);
	QCOMPARE(repSummary.additions, 1);
	QCOMPARE(repSummary.deletions, 1);
}

void ProjectSemanticDiffTest::mixerChannelsRoutesAndEffects()
{
	const QByteArray base = wrapProject(
		"bpm=\"120\" timesig_numerator=\"4\" timesig_denominator=\"4\" mastervol=\"100\"",
		"",
		"    <mixer>\n"
		"      <mixerchannel num=\"0\" name=\"Master\" volume=\"1\" muted=\"0\" channellayout=\"stereo\"/>\n"
		"      <mixerchannel num=\"1\" name=\"Drums\" volume=\"0.9\" muted=\"0\">\n"
		"        <send channel=\"0\" amount=\"1\"/>\n"
		"        <fxchain enabled=\"1\" numofeffects=\"1\">\n"
		"          <effect name=\"amplifier\" on=\"1\" wet=\"1\"/>\n"
		"        </fxchain>\n"
		"      </mixerchannel>\n"
		"    </mixer>");

	// Change channel layout to 5.1 + toggle effect bypass -> 1 mixer mod + 1 effect mod (no double count!).
	const QByteArray edited = wrapProject(
		"bpm=\"120\" timesig_numerator=\"4\" timesig_denominator=\"4\" mastervol=\"100\"",
		"",
		"    <mixer>\n"
		"      <mixerchannel num=\"0\" name=\"Master\" volume=\"1\" muted=\"0\" channellayout=\"5.1\"/>\n"
		"      <mixerchannel num=\"1\" name=\"Drums\" volume=\"0.9\" muted=\"0\">\n"
		"        <send channel=\"0\" amount=\"1\"/>\n"
		"        <fxchain enabled=\"1\" numofeffects=\"1\">\n"
		"          <effect name=\"amplifier\" on=\"0\" wet=\"1\"/>\n"
		"        </fxchain>\n"
		"      </mixerchannel>\n"
		"    </mixer>");

	const NetChangeSummary summary = ProjectSemanticDiff::compare(base, edited);
	QCOMPARE(summary.mixerModified, 1);
	QCOMPARE(summary.effectsModified, 1);
	QCOMPARE(summary.additions, 0);
	QCOMPARE(summary.modifications, 2);
	QCOMPARE(summary.deletions, 0);
}

void ProjectSemanticDiffTest::opaquePluginStateCountsAsSingleMod()
{
	const QByteArray base = wrapProject(
		"bpm=\"120\" timesig_numerator=\"4\" timesig_denominator=\"4\" mastervol=\"100\"",
		"",
		"    <mixer>\n"
		"      <mixerchannel num=\"0\" name=\"Master\" volume=\"1\" muted=\"0\">\n"
		"        <fxchain enabled=\"1\" numofeffects=\"1\">\n"
		"          <effect name=\"vst3effect\" on=\"1\" wet=\"1\">\n"
		"            <vst3controls><state>AAAA</state></vst3controls>\n"
		"          </effect>\n"
		"        </fxchain>\n"
		"      </mixerchannel>\n"
		"    </mixer>");

	const QByteArray changed = wrapProject(
		"bpm=\"120\" timesig_numerator=\"4\" timesig_denominator=\"4\" mastervol=\"100\"",
		"",
		"    <mixer>\n"
		"      <mixerchannel num=\"0\" name=\"Master\" volume=\"1\" muted=\"0\">\n"
		"        <fxchain enabled=\"1\" numofeffects=\"1\">\n"
		"          <effect name=\"vst3effect\" on=\"1\" wet=\"1\">\n"
		"            <vst3controls><state>BBBB</state></vst3controls>\n"
		"          </effect>\n"
		"        </fxchain>\n"
		"      </mixerchannel>\n"
		"    </mixer>");

	const NetChangeSummary summary = ProjectSemanticDiff::compare(base, changed);
	QCOMPARE(summary.mixerModified, 0);
	QCOMPARE(summary.effectsModified, 1);
	QCOMPARE(summary.additions, 0);
	QCOMPARE(summary.modifications, 1);
	QCOMPARE(summary.deletions, 0);
}

void ProjectSemanticDiffTest::automationNodesAndProjectSettings()
{
	const QByteArray base = wrapProject(
		"bpm=\"120\" timesig_numerator=\"4\" timesig_denominator=\"4\" mastervol=\"100\"",
		"      <track type=\"5\" name=\"Auto\" muted=\"0\" solo=\"0\">\n"
		"        <automationclip pos=\"0\" len=\"768\" name=\"Vol\">\n"
		"          <time pos=\"0\" value=\"0.5\" outValue=\"0.5\"/>\n"
		"          <time pos=\"192\" value=\"1.0\" outValue=\"1.0\"/>\n"
		"        </automationclip>\n"
		"      </track>\n",
		{},
		"    <projectnotes>Initial notes</projectnotes>");

	const QByteArray edited = wrapProject(
		"bpm=\"132\" timesig_numerator=\"4\" timesig_denominator=\"4\" mastervol=\"100\"",
		"      <track type=\"5\" name=\"Auto\" muted=\"0\" solo=\"0\">\n"
		"        <automationclip pos=\"0\" len=\"768\" name=\"Vol\">\n"
		"          <time pos=\"0\" value=\"0.8\" outValue=\"0.8\"/>\n"
		"          <time pos=\"192\" value=\"1.0\" outValue=\"1.0\"/>\n"
		"          <time pos=\"384\" value=\"0.2\" outValue=\"0.2\"/>\n"
		"        </automationclip>\n"
		"      </track>\n",
		{},
		"    <projectnotes>Updated notes</projectnotes>");

	const NetChangeSummary summary = ProjectSemanticDiff::compare(base, edited);
	QVERIFY(summary.tempoOrTimeSigChanged);
	QCOMPARE(summary.settingsModified, 2); // BPM + project notes
	QCOMPARE(summary.automationAdded, 1);
	QCOMPARE(summary.automationModified, 1);
	QCOMPARE(summary.automationRemoved, 0);
	QCOMPARE(summary.clipsModified, 0);
	QCOMPARE(summary.tracksModified, 0);
	QCOMPARE(summary.additions, 1);
	QCOMPARE(summary.modifications, 3);
	QCOMPARE(summary.deletions, 0);
}

void ProjectSemanticDiffTest::reEditBackToBaselineCancelsChanges()
{
	const QByteArray base = wrapProject(
		"bpm=\"120\" timesig_numerator=\"4\" timesig_denominator=\"4\" mastervol=\"100\"",
		"      <track type=\"0\" name=\"Bass\" muted=\"0\" solo=\"0\">\n"
		"        <midiclip pos=\"0\" len=\"192\" name=\"C1\">\n"
		"          <note pos=\"0\" len=\"48\" key=\"40\" vol=\"100\" pan=\"0\" type=\"0\"/>\n"
		"        </midiclip>\n"
		"      </track>\n");

	const QByteArray dirty = wrapProject(
		"bpm=\"140\" timesig_numerator=\"4\" timesig_denominator=\"4\" mastervol=\"100\"",
		"      <track type=\"0\" name=\"Bass\" muted=\"0\" solo=\"0\">\n"
		"        <midiclip pos=\"0\" len=\"192\" name=\"C1\">\n"
		"          <note pos=\"0\" len=\"48\" key=\"43\" vol=\"80\" pan=\"0\" type=\"0\"/>\n"
		"        </midiclip>\n"
		"      </track>\n");

	QVERIFY(ProjectSemanticDiff::compare(base, dirty).hasChanges());

	const NetChangeSummary reverted = ProjectSemanticDiff::compare(base, base);
	QVERIFY(!reverted.hasChanges());
	QCOMPARE(reverted.additions, 0);
	QCOMPARE(reverted.modifications, 0);
	QCOMPARE(reverted.deletions, 0);
}

void ProjectSemanticDiffTest::deltaFormattingHelpers()
{
	QCOMPARE(ProjectSemanticDiff::deltaSymbol(), QStringLiteral("\u0394"));

	NetChangeSummary clean;
	QCOMPARE(ProjectSemanticDiff::formatChangeCounts(clean), QString());
	QCOMPARE(ProjectSemanticDiff::formatVersionSummary(1, true, clean), QStringLiteral("v1"));
	QCOMPARE(ProjectSemanticDiff::formatVersionSummary(0, false, clean), QStringLiteral("New"));
	QCOMPARE(ProjectSemanticDiff::formatVersionSummary(2, true, clean, true), QStringLiteral("v2 \u2026"));
	QCOMPARE(ProjectSemanticDiff::formatAccessibleChangeSummary(clean), QStringLiteral("No unsaved changes"));
	QCOMPARE(ProjectSemanticDiff::formatAccessibleChangeSummary(clean, true),
		QStringLiteral("Calculating unsaved changes"));

	NetChangeSummary dirty;
	dirty.differsFromSaved = true;
	dirty.additions = 3;
	dirty.modifications = 2;
	dirty.deletions = 1;
	const QString counts = ProjectSemanticDiff::formatChangeCounts(dirty);
	QCOMPARE(counts, QStringLiteral("+3 \u03942 -1"));
	QVERIFY(!counts.contains(QLatin1Char('~')));
	QCOMPARE(ProjectSemanticDiff::formatVersionSummary(2, true, dirty),
		QStringLiteral("v2 +3 \u03942 -1"));
	QCOMPARE(ProjectSemanticDiff::formatCategoryDelta(2, 1, 0),
		QStringLiteral("+2, \u03941"));
	QCOMPARE(ProjectSemanticDiff::formatAccessibleChangeSummary(dirty),
		QStringLiteral("3 added, 2 modified, 1 removed"));
}

void ProjectSemanticDiffTest::notesAndTimelineHighlightsUseDeltaOne()
{
	const QByteArray base = wrapProject(
		"bpm=\"120\" timesig_numerator=\"4\" timesig_denominator=\"4\" mastervol=\"100\"",
		"",
		{},
		"    <projectnotes>Draft</projectnotes>\n"
		"    <timeline lpstate=\"0\" lp0pos=\"0\" lp1pos=\"768\"/>");

	const QByteArray edited = wrapProject(
		"bpm=\"120\" timesig_numerator=\"4\" timesig_denominator=\"4\" mastervol=\"100\"",
		"",
		{},
		"    <projectnotes>Final</projectnotes>\n"
		"    <timeline lpstate=\"1\" lp0pos=\"0\" lp1pos=\"1536\"/>");

	const NetChangeSummary summary = ProjectSemanticDiff::compare(base, edited);
	QCOMPARE(summary.settingsModified, 2);
	const QString joined = summary.highlights.join(QLatin1Char('\n'));
	QVERIFY2(!joined.contains(QStringLiteral("%11")), qPrintable(joined));
	QVERIFY2(joined.contains(QStringLiteral("Project notes changed (\u03941).")), qPrintable(joined));
	QVERIFY2(joined.contains(QStringLiteral("Timeline settings changed (\u03941).")), qPrintable(joined));
}

void ProjectSemanticDiffTest::patternTrackInsertionPreservesNestedScope()
{
	const QByteArray base = wrapProject(
		"bpm=\"120\" timesig_numerator=\"4\" timesig_denominator=\"4\" mastervol=\"100\"",
		"      <track type=\"1\" name=\"Drums\" muted=\"0\" solo=\"0\">\n"
		"        <patterntrack>\n"
		"          <trackcontainer type=\"patternstore\">\n"
		"            <track type=\"0\" name=\"Kick\" muted=\"0\" solo=\"0\">\n"
		"              <instrumenttrack mixch=\"1\" vol=\"100\" pan=\"0\"/>\n"
		"            </track>\n"
		"            <track type=\"0\" name=\"Snare\" muted=\"0\" solo=\"0\">\n"
		"              <instrumenttrack mixch=\"2\" vol=\"90\" pan=\"0\"/>\n"
		"            </track>\n"
		"          </trackcontainer>\n"
		"        </patterntrack>\n"
		"      </track>\n");

	// Insert a new track above the Pattern Track AND rename the Pattern Track.
	const QByteArray insertedAbove = wrapProject(
		"bpm=\"120\" timesig_numerator=\"4\" timesig_denominator=\"4\" mastervol=\"100\"",
		"      <track type=\"0\" name=\"Intro\" muted=\"0\" solo=\"0\">\n"
		"        <instrumenttrack mixch=\"0\" vol=\"100\" pan=\"0\"/>\n"
		"      </track>\n"
		"      <track type=\"1\" name=\"Beat\" muted=\"0\" solo=\"0\">\n"
		"        <patterntrack>\n"
		"          <trackcontainer type=\"patternstore\">\n"
		"            <track type=\"0\" name=\"Kick\" muted=\"0\" solo=\"0\">\n"
		"              <instrumenttrack mixch=\"1\" vol=\"100\" pan=\"0\"/>\n"
		"            </track>\n"
		"            <track type=\"0\" name=\"Snare\" muted=\"0\" solo=\"0\">\n"
		"              <instrumenttrack mixch=\"2\" vol=\"90\" pan=\"0\"/>\n"
		"            </track>\n"
		"          </trackcontainer>\n"
		"        </patterntrack>\n"
		"      </track>\n");

	const NetChangeSummary summary = ProjectSemanticDiff::compare(base, insertedAbove);
	QCOMPARE(summary.tracksAdded, 1);
	QCOMPARE(summary.tracksRemoved, 0);
	QCOMPARE(summary.tracksModified, 1); // Pattern Track renamed only.
}

void ProjectSemanticDiffTest::groupFolderScaleKeymapDiffing()
{
	const QByteArray base = wrapProject(
		"bpm=\"120\" timesig_numerator=\"4\" timesig_denominator=\"4\" mastervol=\"100\"",
		"      <groups>\n"
		"        <group id=\"g1\" name=\"Perc\" color=\"#223344\"/>\n"
		"      </groups>\n"
		"      <track type=\"0\" name=\"Lead\" muted=\"0\" solo=\"0\">\n"
		"        <midiclip pos=\"0\" len=\"192\" name=\"A\">\n"
		"          <note pos=\"0\" len=\"48\" key=\"60\" vol=\"100\" pan=\"0\" type=\"0\"/>\n"
		"        </midiclip>\n"
		"      </track>\n",
		{},
		"    <scales><scale description=\"Major\"/></scales>\n"
		"    <keymaps><keymap description=\"Default\"/></keymaps>");

	// Edit group name + scale + note simultaneously; group and scale edits must not be dropped.
	const QByteArray edited = wrapProject(
		"bpm=\"120\" timesig_numerator=\"4\" timesig_denominator=\"4\" mastervol=\"100\"",
		"      <groups>\n"
		"        <group id=\"g1\" name=\"Drums\" color=\"#223344\"/>\n"
		"      </groups>\n"
		"      <track type=\"0\" name=\"Lead\" muted=\"0\" solo=\"0\">\n"
		"        <midiclip pos=\"0\" len=\"192\" name=\"A\">\n"
		"          <note pos=\"0\" len=\"48\" key=\"60\" vol=\"75\" pan=\"0\" type=\"0\"/>\n"
		"        </midiclip>\n"
		"      </track>\n",
		{},
		"    <scales><scale description=\"Minor\"/></scales>\n"
		"    <keymaps><keymap description=\"Default\"/></keymaps>");

	const NetChangeSummary summary = ProjectSemanticDiff::compare(base, edited);
	QCOMPARE(summary.notesModified, 1);
	QCOMPARE(summary.settingsModified, 2); // groups + scales
	const QString joined = summary.highlights.join(QLatin1Char('\n'));
	QVERIFY2(joined.contains(QStringLiteral("Track groups changed (\u03941).")), qPrintable(joined));
	QVERIFY2(joined.contains(QStringLiteral("Scales changed (\u03941).")), qPrintable(joined));
}

void ProjectSemanticDiffTest::compressedMmpzIdHintsMatchRenamedTrack()
{
	const QByteArray baseXml = wrapProject(
		"bpm=\"120\" timesig_numerator=\"4\" timesig_denominator=\"4\" mastervol=\"100\"",
		"      <track type=\"0\" name=\"Alpha\" track_id=\"tid-100\" muted=\"0\" solo=\"0\">\n"
		"        <instrumenttrack mixch=\"1\" vol=\"80\" pan=\"0\"/>\n"
		"      </track>\n"
		"      <track type=\"0\" name=\"Beta\" track_id=\"tid-200\" muted=\"0\" solo=\"0\">\n"
		"        <instrumenttrack mixch=\"2\" vol=\"80\" pan=\"0\"/>\n"
		"      </track>\n");

	// Rename track AND change its volume so only track_id ties the identity together.
	const QByteArray workXml = wrapProject(
		"bpm=\"120\" timesig_numerator=\"4\" timesig_denominator=\"4\" mastervol=\"100\"",
		"      <track type=\"0\" name=\"Gamma\" track_id=\"tid-100\" muted=\"0\" solo=\"0\">\n"
		"        <instrumenttrack mixch=\"3\" vol=\"55\" pan=\"0\"/>\n"
		"      </track>\n"
		"      <track type=\"0\" name=\"Beta\" track_id=\"tid-200\" muted=\"0\" solo=\"0\">\n"
		"        <instrumenttrack mixch=\"2\" vol=\"80\" pan=\"0\"/>\n"
		"      </track>\n");

	const QByteArray baseMmpz = qCompress(baseXml);
	const QByteArray workMmpz = qCompress(workXml);
	const NetChangeSummary summary = ProjectSemanticDiff::compare(baseMmpz, workMmpz);
	QCOMPARE(summary.tracksAdded, 0);
	QCOMPARE(summary.tracksRemoved, 0);
	QCOMPARE(summary.tracksModified, 1);
}

QTEST_GUILESS_MAIN(ProjectSemanticDiffTest)
#include "ProjectSemanticDiffTest.moc"
