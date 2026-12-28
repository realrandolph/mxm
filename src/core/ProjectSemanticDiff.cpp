/*
 * ProjectSemanticDiff.cpp - deterministic semantic comparison engine and Δ formatting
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

#include "ProjectSemanticDiff.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <map>
#include <set>
#include <vector>

#include <QCryptographicHash>
#include <QDomAttr>
#include <QDomElement>
#include <QDomNamedNodeMap>
#include <QDomNode>
#include <QDomNodeList>
#include <QHash>
#include <QObject>
#include <QSet>
#include <QStringList>

#include "DataFile.h"
#include "ProjectSchema.h"

namespace mxm
{

namespace
{

constexpr int kTicksPerBar = 192;
constexpr int kMaxNoteMoveDistanceTicks = kTicksPerBar * 4;

bool isClipTag(const QString& tag)
{
	return tag == QStringLiteral("midiclip")
		|| tag == QStringLiteral("sampleclip")
		|| tag == QStringLiteral("patternclip")
		|| tag == QStringLiteral("automationclip");
}

bool isUiContainerOrWorkspaceTag(const QString& tag)
{
	return tag == QStringLiteral("ControllerRackView")
		|| tag == QStringLiteral("pianoroll")
		|| tag == QStringLiteral("automationeditor")
		|| tag == QStringLiteral("workspacelayout")
		|| tag == QStringLiteral("workspacelayoutpreset")
		|| tag == QStringLiteral("workspacelayoutcurrent")
		|| tag == QStringLiteral("subwindow")
		|| tag == QStringLiteral("window");
}

bool isWindowGeometryElement(const QString& tag)
{
	return tag == QStringLiteral("mixer")
		|| tag == QStringLiteral("trackcontainer")
		|| tag == QStringLiteral("patternstore")
		|| tag == QStringLiteral("projectnotes")
		|| tag == QStringLiteral("timeline")
		|| tag == QStringLiteral("song")
		|| tag == QStringLiteral("head")
		|| tag == QStringLiteral("track")
		|| tag == QStringLiteral("instrumenttrack")
		|| tag == QStringLiteral("sampletrack")
		|| tag == QStringLiteral("automationtrack")
		|| tag == QStringLiteral("patterntrack")
		|| tag == QStringLiteral("fxchain")
		|| tag == QStringLiteral("effect")
		|| tag == QStringLiteral("mixerchannel")
		|| isClipTag(tag);
}

bool isRootMetadataAttr(const QString& attr)
{
	return attr == QStringLiteral("version")
		|| attr == QStringLiteral("creator")
		|| attr == QStringLiteral("creatorversion")
		|| attr == QStringLiteral("creatorplatform")
		|| attr == QStringLiteral("creatorplatformtype")
		|| attr == QStringLiteral("type")
		|| attr == QStringLiteral("projectformat");
}

bool isGeneratedIdAttr(const QString& attr)
{
	return attr == QStringLiteral("id")
		|| attr == QStringLiteral("jo_id")
		|| attr == QStringLiteral("src_id")
		|| attr == QStringLiteral("uid");
}

bool isViewStateAttr(const QString& tag, const QString& attr)
{
	if (attr == QStringLiteral("playpos")
		|| attr == QStringLiteral("scrollpos")
		|| attr == QStringLiteral("zoom")
		|| attr == QStringLiteral("current")
		|| attr == QStringLiteral("selected")
		|| attr == QStringLiteral("trackheight")
		|| attr == QStringLiteral("collapsed")
		|| attr == QStringLiteral("geometry")
		|| attr == QStringLiteral("windowstate")
		|| attr == QStringLiteral("maximizedstate"))
	{
		return true;
	}

	if (attr == QStringLiteral("solomuted")
		&& (tag == QStringLiteral("track") || tag == QStringLiteral("mixerchannel")))
	{
		return true;
	}

	if (isWindowGeometryElement(tag))
	{
		if (attr == QStringLiteral("x")
			|| attr == QStringLiteral("y")
			|| attr == QStringLiteral("width")
			|| attr == QStringLiteral("height")
			|| attr == QStringLiteral("visible")
			|| attr == QStringLiteral("minimized")
			|| attr == QStringLiteral("maximized")
			|| attr == QStringLiteral("open"))
		{
			return true;
		}
	}

	return false;
}

QString extractHintId(const QDomElement& el)
{
	static const QStringList kHintAttrs = {
		QStringLiteral("track_id"),
		QStringLiteral("jo_id"),
		QStringLiteral("id"),
		QStringLiteral("uid")
	};
	for (const QString& attr : kHintAttrs)
	{
		const QString val = el.attribute(attr);
		if (!val.isEmpty())
		{
			return val;
		}
	}
	return {};
}

QString elementCanonicalXml(const QDomElement& el)
{
	if (el.isNull())
	{
		return {};
	}
	if (el.firstChild().isNull())
	{
		QString out;
		out.reserve(64);
		out += QLatin1Char('<');
		out += el.tagName();
		const QDomNamedNodeMap attrs = el.attributes();
		std::vector<std::pair<QString, QString>> sorted;
		sorted.reserve(static_cast<std::size_t>(attrs.count()));
		for (int i = 0; i < attrs.count(); ++i)
		{
			const QDomAttr attr = attrs.item(i).toAttr();
			if (!attr.isNull())
			{
				sorted.emplace_back(attr.name(), attr.value());
			}
		}
		std::sort(sorted.begin(), sorted.end(),
			[](const auto& a, const auto& b) { return a.first < b.first; });
		for (const auto& [k, v] : sorted)
		{
			out += QLatin1Char(' ');
			out += k;
			out += QLatin1String("=\"");
			QString escaped = v;
			escaped.replace(QLatin1Char('&'), QStringLiteral("&amp;"));
			escaped.replace(QLatin1Char('"'), QStringLiteral("&quot;"));
			escaped.replace(QLatin1Char('<'), QStringLiteral("&lt;"));
			escaped.replace(QLatin1Char('>'), QStringLiteral("&gt;"));
			out += escaped;
			out += QLatin1Char('"');
		}
		out += QLatin1String("/>");
		return out;
	}
	QDomDocument wrapper;
	wrapper.appendChild(wrapper.importNode(el, true));
	return ProjectSchema::canonicalizeXml(wrapper);
}

QString attrsCanonical(const QDomElement& el, const QSet<QString>& excludeAttrs = {})
{
	if (el.isNull())
	{
		return {};
	}
	std::map<QString, QString> sorted;
	const QDomNamedNodeMap attrs = el.attributes();
	for (int i = 0; i < attrs.count(); ++i)
	{
		const QDomAttr attr = attrs.item(i).toAttr();
		if (attr.isNull() || excludeAttrs.contains(attr.name()))
		{
			continue;
		}
		sorted.emplace(attr.name(), attr.value());
	}
	QString out;
	for (const auto& [k, v] : sorted)
	{
		out += k;
		out += QLatin1Char('=');
		out += v;
		out += QLatin1Char(';');
	}
	return out;
}

QString canonicalSortedChildren(const QDomElement& el)
{
	if (el.isNull())
	{
		return {};
	}
	QStringList children;
	for (QDomElement child = el.firstChildElement(); !child.isNull(); child = child.nextSiblingElement())
	{
		children.push_back(elementCanonicalXml(child));
	}
	children.sort();
	return attrsCanonical(el) + QLatin1Char('\n') + children.join(QLatin1Char('\n'));
}

void projectElementRecursive(QDomElement& elem, bool isRoot)
{
	if (isRoot)
	{
		if (elem.tagName() == QStringLiteral("mxm-project"))
		{
			elem.setTagName(QStringLiteral("lmms-project"));
		}
		const QDomNamedNodeMap attrs = elem.attributes();
		QStringList toRemove;
		for (int i = 0; i < attrs.count(); ++i)
		{
			const QString name = attrs.item(i).toAttr().name();
			if (isRootMetadataAttr(name))
			{
				toRemove.push_back(name);
			}
		}
		for (const QString& name : toRemove)
		{
			elem.removeAttribute(name);
		}
	}

	const QString tag = elem.tagName();

	// Strip generated runtime IDs and UI/window/view state attributes.
	{
		const QDomNamedNodeMap attrs = elem.attributes();
		QStringList toRemove;
		for (int i = 0; i < attrs.count(); ++i)
		{
			const QString name = attrs.item(i).toAttr().name();
			if (isGeneratedIdAttr(name) || isViewStateAttr(tag, name))
			{
				toRemove.push_back(name);
			}
		}
		for (const QString& name : toRemove)
		{
			elem.removeAttribute(name);
		}
	}

	// Normalize note defaults so legacy notes without explicit type/vol/pan
	// match modern Note::saveSettings output.
	if (tag == QStringLiteral("note"))
	{
		if (!elem.hasAttribute(QStringLiteral("type")))
		{
			elem.setAttribute(QStringLiteral("type"), QStringLiteral("0"));
		}
		if (!elem.hasAttribute(QStringLiteral("vol")))
		{
			elem.setAttribute(QStringLiteral("vol"), QStringLiteral("100"));
		}
		if (!elem.hasAttribute(QStringLiteral("pan")))
		{
			elem.setAttribute(QStringLiteral("pan"), QStringLiteral("0"));
		}
	}

	QDomNode child = elem.firstChild();
	while (!child.isNull())
	{
		QDomNode next = child.nextSibling();
		if (child.isElement())
		{
			QDomElement childEl = child.toElement();
			const QString childTag = childEl.tagName();
			if (isUiContainerOrWorkspaceTag(childTag)
				|| childEl.attribute(QStringLiteral("metadata")) == QStringLiteral("1"))
			{
				elem.removeChild(child);
			}
			else
			{
				projectElementRecursive(childEl, false);
			}
		}
		else if (child.isComment())
		{
			elem.removeChild(child);
		}
		child = next;
	}
}

void collectIdHintsFromDoc(const QDomDocument& doc,
	std::vector<QString>* songTrackIds,
	std::map<QString, std::vector<QString>>* clipIdsByTrackIndex)
{
	const QDomElement root = doc.documentElement();
	const QDomElement song = root.firstChildElement(QStringLiteral("song"));
	if (song.isNull())
	{
		return;
	}
	const QDomElement tc = song.firstChildElement(QStringLiteral("trackcontainer"));
	if (tc.isNull())
	{
		return;
	}
	int trackIdx = 0;
	for (QDomElement el = tc.firstChildElement(QStringLiteral("track"));
		!el.isNull();
		el = el.nextSiblingElement(QStringLiteral("track")))
	{
		if (songTrackIds)
		{
			songTrackIds->push_back(extractHintId(el));
		}
		if (clipIdsByTrackIndex)
		{
			std::vector<QString> clipIds;
			for (QDomElement c = el.firstChildElement(); !c.isNull(); c = c.nextSiblingElement())
			{
				const QString t = c.tagName();
				if (isClipTag(t)
					|| t == QStringLiteral("pattern")
					|| t == QStringLiteral("bbtco")
					|| t == QStringLiteral("sampletco")
					|| t == QStringLiteral("automationpattern"))
				{
					clipIds.push_back(extractHintId(c));
				}
			}
			(*clipIdsByTrackIndex)[QString::number(trackIdx)] = std::move(clipIds);
		}
		++trackIdx;
	}
}

struct ProjectionResult
{
	QDomDocument doc;
	std::vector<QString> songTrackIds;
	std::map<QString, std::vector<QString>> clipIdsByTrackIndex;
	bool ok = false;
};

ProjectionResult buildProjectionInternal(const QByteArray& rawXml, bool collectHints)
{
	ProjectionResult result;
	if (rawXml.isEmpty())
	{
		return result;
	}

	DataFile df(rawXml);
	QDomElement root = df.documentElement();
	if (root.isNull())
	{
		return result;
	}

	if (collectHints)
	{
		collectIdHintsFromDoc(df, &result.songTrackIds, &result.clipIdsByTrackIndex);
	}

	projectElementRecursive(root, true);
	result.doc = std::move(df);
	result.ok = true;
	return result;
}

void collectOpaqueElements(const QDomElement& el, QStringList& out)
{
	if (ProjectSchema::isOpaqueExtensionElement(el.tagName()))
	{
		out.push_back(elementCanonicalXml(el));
		return;
	}
	for (QDomElement child = el.firstChildElement(); !child.isNull(); child = child.nextSiblingElement())
	{
		collectOpaqueElements(child, out);
	}
}

void stripOpaqueElements(QDomElement& el)
{
	QDomNode child = el.firstChild();
	while (!child.isNull())
	{
		QDomNode next = child.nextSibling();
		if (child.isElement())
		{
			QDomElement childEl = child.toElement();
			if (ProjectSchema::isOpaqueExtensionElement(childEl.tagName()))
			{
				el.removeChild(child);
			}
			else
			{
				stripOpaqueElements(childEl);
			}
		}
		child = next;
	}
}

QString extractOpaqueDigest(const QDomElement& root)
{
	QStringList opaque;
	collectOpaqueElements(root, opaque);
	if (opaque.isEmpty())
	{
		return {};
	}
	opaque.sort();
	return opaque.join(QLatin1Char('\n'));
}

// ---------------------------------------------------------------------------
// Domain entry structs
// ---------------------------------------------------------------------------

struct NoteEntry
{
	int pos = 0;
	int key = 0;
	int len = 0;
	int vol = 100;
	int pan = 0;
	int type = 0;
	QString canonical;
};

struct AutoNodeEntry
{
	QString pos;
	QString canonical;
};

struct ClipEntry
{
	QString tag;
	QString hintId;
	int pos = 0;
	int len = 0;
	QString name;
	QString ownSignature;
	QString contentSignature;
	std::vector<NoteEntry> notes;
	std::vector<AutoNodeEntry> autoNodes;
};

struct EffectEntry
{
	int slotIndex = 0;
	QString pluginIdentity;
	QString nonOpaqueCanonical;
	QString opaqueDigest;
};

struct SendEntry
{
	QString targetChannel;
	QString canonical;
};

struct MixerChannelEntry
{
	QString num;
	QString ownSignature;
	std::vector<SendEntry> sends;
	std::vector<EffectEntry> effects;
};

struct ControllerEntry
{
	QString tag;
	QString name;
	QString canonical;
};

struct TrackEntry
{
	QString scope;
	QString type;
	QString name;
	QString hintId;
	QString instrumentName;
	QString mixerChannel;
	QString ownSignature;
	QString ownSignatureWithoutName;
	QString instrumentOpaque;
	std::vector<ClipEntry> clips;
	std::vector<EffectEntry> effects;
};

// ---------------------------------------------------------------------------
// Extraction helpers
// ---------------------------------------------------------------------------

QString extractEffectIdentity(const QDomElement& effectEl)
{
	QString name = effectEl.attribute(QStringLiteral("name"));
	const QDomElement keyEl = effectEl.firstChildElement(QStringLiteral("key"));
	if (!keyEl.isNull())
	{
		QString fileVal;
		QString pluginVal;
		for (QDomElement attrEl = keyEl.firstChildElement(QStringLiteral("attribute"));
			!attrEl.isNull();
			attrEl = attrEl.nextSiblingElement(QStringLiteral("attribute")))
		{
			const QString aName = attrEl.attribute(QStringLiteral("name"));
			if (aName == QStringLiteral("file"))
			{
				fileVal = attrEl.attribute(QStringLiteral("value"));
			}
			else if (aName == QStringLiteral("plugin"))
			{
				pluginVal = attrEl.attribute(QStringLiteral("value"));
			}
		}
		if (!fileVal.isEmpty() || !pluginVal.isEmpty())
		{
			name += QLatin1Char(':') + fileVal + QLatin1Char(':') + pluginVal;
		}
	}
	return name;
}

std::vector<EffectEntry> extractEffects(const QDomElement& ownerEl)
{
	std::vector<EffectEntry> effects;
	const QDomElement fxChain = ownerEl.firstChildElement(QStringLiteral("fxchain"));
	if (fxChain.isNull())
	{
		return effects;
	}
	int slot = 0;
	for (QDomElement ef = fxChain.firstChildElement(QStringLiteral("effect"));
		!ef.isNull();
		ef = ef.nextSiblingElement(QStringLiteral("effect")))
	{
		EffectEntry entry;
		entry.slotIndex = slot++;
		entry.pluginIdentity = extractEffectIdentity(ef);
		entry.opaqueDigest = extractOpaqueDigest(ef);

		QDomDocument wrapper;
		QDomElement copy = wrapper.importNode(ef, true).toElement();
		stripOpaqueElements(copy);
		wrapper.appendChild(copy);
		entry.nonOpaqueCanonical = ProjectSchema::canonicalizeXml(wrapper);
		effects.push_back(std::move(entry));
	}
	return effects;
}

ClipEntry extractClip(const QDomElement& clipEl, const QString& hintId)
{
	ClipEntry entry;
	entry.tag = clipEl.tagName();
	entry.hintId = hintId;
	entry.pos = clipEl.attribute(QStringLiteral("pos")).toInt();
	entry.len = clipEl.attribute(QStringLiteral("len")).toInt();
	entry.name = clipEl.attribute(QStringLiteral("name"));

	QDomDocument ownWrapper;
	QDomElement ownCopy = ownWrapper.importNode(clipEl, true).toElement();
	QDomNode child = ownCopy.firstChild();
	while (!child.isNull())
	{
		QDomNode next = child.nextSibling();
		if (child.isElement())
		{
			const QDomElement cEl = child.toElement();
			const QString cTag = cEl.tagName();
			if (cTag == QStringLiteral("note"))
			{
				NoteEntry note;
				note.pos = cEl.attribute(QStringLiteral("pos")).toInt();
				note.key = cEl.attribute(QStringLiteral("key")).toInt();
				note.len = cEl.attribute(QStringLiteral("len")).toInt();
				note.vol = cEl.attribute(QStringLiteral("vol"), QStringLiteral("100")).toInt();
				note.pan = cEl.attribute(QStringLiteral("pan"), QStringLiteral("0")).toInt();
				note.type = cEl.attribute(QStringLiteral("type"), QStringLiteral("0")).toInt();
				note.canonical = elementCanonicalXml(cEl);
				entry.notes.push_back(std::move(note));
				ownCopy.removeChild(child);
			}
			else if (cTag == QStringLiteral("time") && entry.tag == QStringLiteral("automationclip"))
			{
				AutoNodeEntry node;
				node.pos = cEl.attribute(QStringLiteral("pos"));
				node.canonical = elementCanonicalXml(cEl);
				entry.autoNodes.push_back(std::move(node));
				ownCopy.removeChild(child);
			}
		}
		child = next;
	}
	ownWrapper.appendChild(ownCopy);
	entry.ownSignature = ProjectSchema::canonicalizeXml(ownWrapper);

	// Content signature for fuzzy matching moved/renamed clips.
	if (!entry.notes.empty())
	{
		QStringList noteSigs;
		noteSigs.reserve(static_cast<qsizetype>(entry.notes.size()));
		for (const auto& n : entry.notes)
		{
			noteSigs.push_back(n.canonical);
		}
		noteSigs.sort();
		entry.contentSignature = noteSigs.join(QLatin1Char('|'));
	}
	else if (!entry.autoNodes.empty())
	{
		QStringList nodeSigs;
		nodeSigs.reserve(static_cast<qsizetype>(entry.autoNodes.size()));
		for (const auto& a : entry.autoNodes)
		{
			nodeSigs.push_back(a.canonical);
		}
		nodeSigs.sort();
		entry.contentSignature = nodeSigs.join(QLatin1Char('|'));
	}
	else
	{
		entry.contentSignature = entry.ownSignature;
	}

	return entry;
}

void extractTrackOwnSignatures(const QDomElement& trackEl,
	QString* ownSigOut,
	QString* ownSigWithoutNameOut,
	QString* instrumentOpaqueOut)
{
	QDomDocument wrapper;
	QDomElement copy = wrapper.importNode(trackEl, true).toElement();

	QStringList opaqueParts;
	QDomNode child = copy.firstChild();
	while (!child.isNull())
	{
		QDomNode next = child.nextSibling();
		if (child.isElement())
		{
			QDomElement childEl = child.toElement();
			const QString tag = childEl.tagName();
			if (isClipTag(tag))
			{
				copy.removeChild(child);
			}
			else if (tag == QStringLiteral("instrumenttrack") || tag == QStringLiteral("sampletrack"))
			{
				// Remove fxchain (compared in effects domain).
				const QDomElement fxChain = childEl.firstChildElement(QStringLiteral("fxchain"));
				if (!fxChain.isNull())
				{
					childEl.removeChild(fxChain);
				}
				// Separate opaque plugin elements inside instrument.
				const QString oq = extractOpaqueDigest(childEl);
				if (!oq.isEmpty())
				{
					opaqueParts.push_back(oq);
				}
				stripOpaqueElements(childEl);
			}
			else if (tag == QStringLiteral("patterntrack") || tag == QStringLiteral("bbtrack"))
			{
				// Nested patternstore/trackcontainer tracks are compared in their own scope.
				QDomNode ptChild = childEl.firstChild();
				while (!ptChild.isNull())
				{
					QDomNode ptNext = ptChild.nextSibling();
					if (ptChild.isElement())
					{
						const QString ptTag = ptChild.toElement().tagName();
						if (ptTag == QStringLiteral("trackcontainer") || ptTag == QStringLiteral("patternstore"))
						{
							childEl.removeChild(ptChild);
						}
					}
					ptChild = ptNext;
				}
			}
		}
		child = next;
	}

	if (instrumentOpaqueOut)
	{
		opaqueParts.sort();
		*instrumentOpaqueOut = opaqueParts.join(QLatin1Char('\n'));
	}

	wrapper.appendChild(copy);
	const QString withName = ProjectSchema::canonicalizeXml(wrapper);
	if (ownSigOut)
	{
		*ownSigOut = withName;
	}
	if (ownSigWithoutNameOut)
	{
		if (copy.hasAttribute(QStringLiteral("name")))
		{
			copy.removeAttribute(QStringLiteral("name"));
			*ownSigWithoutNameOut = ProjectSchema::canonicalizeXml(wrapper);
		}
		else
		{
			*ownSigWithoutNameOut = withName;
		}
	}
}

void extractTracksFromContainer(const QDomElement& containerEl,
	const QString& scope,
	const std::vector<QString>& trackHints,
	const std::map<QString, std::vector<QString>>& clipHintsByTrackIdx,
	std::vector<TrackEntry>& outTracks)
{
	int trackIdx = 0;
	int patternTrackIdx = 0;
	for (QDomElement trackEl = containerEl.firstChildElement(QStringLiteral("track"));
		!trackEl.isNull();
		trackEl = trackEl.nextSiblingElement(QStringLiteral("track")))
	{
		TrackEntry entry;
		entry.scope = scope;
		entry.type = trackEl.attribute(QStringLiteral("type"));
		entry.name = trackEl.attribute(QStringLiteral("name"));
		if (scope == QStringLiteral("song") && trackIdx < static_cast<int>(trackHints.size()))
		{
			entry.hintId = trackHints[static_cast<std::size_t>(trackIdx)];
		}

		const QDomElement instTrack = trackEl.firstChildElement(QStringLiteral("instrumenttrack"));
		if (!instTrack.isNull())
		{
			entry.mixerChannel = instTrack.attribute(QStringLiteral("mixch"));
			const QDomElement inst = instTrack.firstChildElement(QStringLiteral("instrument"));
			if (!inst.isNull())
			{
				entry.instrumentName = inst.attribute(QStringLiteral("name"));
			}
			entry.effects = extractEffects(instTrack);
		}
		else
		{
			const QDomElement sampleTrack = trackEl.firstChildElement(QStringLiteral("sampletrack"));
			if (!sampleTrack.isNull())
			{
				entry.mixerChannel = sampleTrack.attribute(QStringLiteral("mixch"));
				entry.effects = extractEffects(sampleTrack);
			}
		}

		extractTrackOwnSignatures(trackEl,
			&entry.ownSignature,
			&entry.ownSignatureWithoutName,
			&entry.instrumentOpaque);

		const auto clipHintIt = (scope == QStringLiteral("song"))
			? clipHintsByTrackIdx.find(QString::number(trackIdx))
			: clipHintsByTrackIdx.end();
		int clipIdx = 0;
		for (QDomElement child = trackEl.firstChildElement(); !child.isNull(); child = child.nextSiblingElement())
		{
			if (isClipTag(child.tagName()))
			{
				QString cHint;
				if (clipHintIt != clipHintsByTrackIdx.end()
					&& clipIdx < static_cast<int>(clipHintIt->second.size()))
				{
					cHint = clipHintIt->second[static_cast<std::size_t>(clipIdx)];
				}
				entry.clips.push_back(extractClip(child, cHint));
				++clipIdx;
			}
			else if (child.tagName() == QStringLiteral("patterntrack")
				|| child.tagName() == QStringLiteral("bbtrack"))
			{
				// Recurse into nested pattern store tracks using a pattern-track-local
				// ordinal so inserting/renaming regular tracks above it stays stable.
				const QString nestedScope = (scope == QStringLiteral("song"))
					? QStringLiteral("patternstore:%1").arg(patternTrackIdx)
					: QStringLiteral("%1/patternstore:%2").arg(scope).arg(patternTrackIdx);
				++patternTrackIdx;
				for (QDomElement nestedTc = child.firstChildElement();
					!nestedTc.isNull();
					nestedTc = nestedTc.nextSiblingElement())
				{
					if (nestedTc.tagName() == QStringLiteral("trackcontainer")
						|| nestedTc.tagName() == QStringLiteral("patternstore"))
					{
						extractTracksFromContainer(nestedTc, nestedScope, {}, {}, outTracks);
					}
				}
			}
		}

		outTracks.push_back(std::move(entry));
		++trackIdx;
	}
}

std::vector<MixerChannelEntry> extractMixerChannels(const QDomElement& mixerEl)
{
	std::vector<MixerChannelEntry> channels;
	if (mixerEl.isNull())
	{
		return channels;
	}
	int idx = 0;
	for (QDomElement chEl = mixerEl.firstChildElement(QStringLiteral("mixerchannel"));
		!chEl.isNull();
		chEl = chEl.nextSiblingElement(QStringLiteral("mixerchannel")))
	{
		MixerChannelEntry entry;
		entry.num = chEl.attribute(QStringLiteral("num"), QString::number(idx));
		entry.effects = extractEffects(chEl);

		QDomDocument wrapper;
		QDomElement copy = wrapper.importNode(chEl, true).toElement();
		QDomNode child = copy.firstChild();
		while (!child.isNull())
		{
			QDomNode next = child.nextSibling();
			if (child.isElement())
			{
				const QDomElement cEl = child.toElement();
				if (cEl.tagName() == QStringLiteral("fxchain"))
				{
					copy.removeChild(child);
				}
				else if (cEl.tagName() == QStringLiteral("send"))
				{
					SendEntry s;
					s.targetChannel = cEl.attribute(QStringLiteral("channel"));
					s.canonical = elementCanonicalXml(cEl);
					entry.sends.push_back(std::move(s));
					copy.removeChild(child);
				}
			}
			child = next;
		}
		wrapper.appendChild(copy);
		entry.ownSignature = ProjectSchema::canonicalizeXml(wrapper);
		channels.push_back(std::move(entry));
		++idx;
	}
	return channels;
}

std::vector<ControllerEntry> extractControllers(const QDomElement& songEl)
{
	std::vector<ControllerEntry> out;
	const QDomElement ctrls = songEl.firstChildElement(QStringLiteral("controllers"));
	if (ctrls.isNull())
	{
		return out;
	}
	for (QDomElement c = ctrls.firstChildElement(); !c.isNull(); c = c.nextSiblingElement())
	{
		ControllerEntry entry;
		entry.tag = c.tagName();
		entry.name = c.attribute(QStringLiteral("name"));
		entry.canonical = elementCanonicalXml(c);
		out.push_back(std::move(entry));
	}
	return out;
}

// ---------------------------------------------------------------------------
// Owner-scoped comparison helpers
// ---------------------------------------------------------------------------

void compareNotes(const std::vector<NoteEntry>& baseNotes,
	const std::vector<NoteEntry>& workNotes,
	NetChangeSummary& summary)
{
	std::vector<bool> baseMatched(baseNotes.size(), false);
	std::vector<bool> workMatched(workNotes.size(), false);

	auto packPosKey = [](int pos, int key) -> quint64 {
		return (static_cast<quint64>(static_cast<quint32>(pos)) << 32)
			| static_cast<quint64>(static_cast<quint32>(key));
	};

	// Pass 1: exact canonical match (handles duplicates deterministically).
	QHash<QString, std::vector<std::size_t>> workByCanonical;
	workByCanonical.reserve(static_cast<qsizetype>(workNotes.size()));
	for (std::size_t w = 0; w < workNotes.size(); ++w)
	{
		workByCanonical[workNotes[w].canonical].push_back(w);
	}
	for (std::size_t b = 0; b < baseNotes.size(); ++b)
	{
		auto it = workByCanonical.find(baseNotes[b].canonical);
		if (it != workByCanonical.end() && !it.value().empty())
		{
			const std::size_t w = it.value().back();
			it.value().pop_back();
			baseMatched[b] = true;
			workMatched[w] = true;
		}
	}

	// Pass 2: same (pos, key) -> velocity/length/pan/type/detune modification.
	QHash<quint64, std::vector<std::size_t>> workByPosKey;
	for (std::size_t w = 0; w < workNotes.size(); ++w)
	{
		if (!workMatched[w])
		{
			workByPosKey[packPosKey(workNotes[w].pos, workNotes[w].key)].push_back(w);
		}
	}
	if (!workByPosKey.isEmpty())
	{
		for (std::size_t b = 0; b < baseNotes.size(); ++b)
		{
			if (baseMatched[b]) { continue; }
			const auto it = workByPosKey.constFind(packPosKey(baseNotes[b].pos, baseNotes[b].key));
			if (it == workByPosKey.cend()) { continue; }
			std::size_t bestW = workNotes.size();
			int bestScore = std::numeric_limits<int>::max();
			for (const std::size_t w : it.value())
			{
				if (workMatched[w]) { continue; }
				const int score = std::abs(baseNotes[b].len - workNotes[w].len)
					+ std::abs(baseNotes[b].vol - workNotes[w].vol);
				if (score < bestScore)
				{
					bestScore = score;
					bestW = w;
				}
			}
			if (bestW < workNotes.size())
			{
				baseMatched[b] = true;
				workMatched[bestW] = true;
				++summary.notesModified;
			}
		}
	}

	// Pass 3: same pos, shifted key -> pitch edit modification.
	QHash<int, std::vector<std::size_t>> workByPos;
	for (std::size_t w = 0; w < workNotes.size(); ++w)
	{
		if (!workMatched[w])
		{
			workByPos[workNotes[w].pos].push_back(w);
		}
	}
	if (!workByPos.isEmpty())
	{
		for (std::size_t b = 0; b < baseNotes.size(); ++b)
		{
			if (baseMatched[b]) { continue; }
			const auto it = workByPos.constFind(baseNotes[b].pos);
			if (it == workByPos.cend()) { continue; }
			std::size_t bestW = workNotes.size();
			int bestDist = std::numeric_limits<int>::max();
			for (const std::size_t w : it.value())
			{
				if (workMatched[w]) { continue; }
				const int dist = std::abs(baseNotes[b].key - workNotes[w].key);
				if (dist < bestDist)
				{
					bestDist = dist;
					bestW = w;
				}
			}
			if (bestW < workNotes.size())
			{
				baseMatched[b] = true;
				workMatched[bestW] = true;
				++summary.notesModified;
			}
		}
	}

	// Pass 4: same key, nearby pos (within 4 bars / 768 ticks) -> time shift modification.
	// Prevents far-away same-count replacements (e.g. bar 1 deleted, bar 8 added)
	// from being misclassified as a modification.
	QHash<int, std::vector<std::size_t>> workByKey;
	for (std::size_t w = 0; w < workNotes.size(); ++w)
	{
		if (!workMatched[w])
		{
			workByKey[workNotes[w].key].push_back(w);
		}
	}
	if (!workByKey.isEmpty())
	{
		for (std::size_t b = 0; b < baseNotes.size(); ++b)
		{
			if (baseMatched[b]) { continue; }
			const auto it = workByKey.constFind(baseNotes[b].key);
			if (it == workByKey.cend()) { continue; }
			std::size_t bestW = workNotes.size();
			int bestDist = kMaxNoteMoveDistanceTicks + 1;
			for (const std::size_t w : it.value())
			{
				if (workMatched[w]) { continue; }
				const int dist = std::abs(baseNotes[b].pos - workNotes[w].pos);
				if (dist <= kMaxNoteMoveDistanceTicks && dist < bestDist)
				{
					bestDist = dist;
					bestW = w;
				}
			}
			if (bestW < workNotes.size())
			{
				baseMatched[b] = true;
				workMatched[bestW] = true;
				++summary.notesModified;
			}
		}
	}

	for (bool m : baseMatched)
	{
		if (!m) { ++summary.notesRemoved; }
	}
	for (bool m : workMatched)
	{
		if (!m) { ++summary.notesAdded; }
	}
}

void compareAutoNodes(const std::vector<AutoNodeEntry>& baseNodes,
	const std::vector<AutoNodeEntry>& workNodes,
	NetChangeSummary& summary)
{
	std::vector<bool> baseMatched(baseNodes.size(), false);
	std::vector<bool> workMatched(workNodes.size(), false);

	// Exact canonical cancel first.
	std::map<QString, std::vector<std::size_t>> workByCanonical;
	for (std::size_t w = 0; w < workNodes.size(); ++w)
	{
		workByCanonical[workNodes[w].canonical].push_back(w);
	}
	for (std::size_t b = 0; b < baseNodes.size(); ++b)
	{
		auto it = workByCanonical.find(baseNodes[b].canonical);
		if (it != workByCanonical.end() && !it->second.empty())
		{
			workMatched[it->second.back()] = true;
			it->second.pop_back();
			baseMatched[b] = true;
		}
	}

	// Match remaining by pos -> value/curve edit.
	for (std::size_t b = 0; b < baseNodes.size(); ++b)
	{
		if (baseMatched[b]) { continue; }
		for (std::size_t w = 0; w < workNodes.size(); ++w)
		{
			if (!workMatched[w] && baseNodes[b].pos == workNodes[w].pos)
			{
				baseMatched[b] = true;
				workMatched[w] = true;
				++summary.automationModified;
				break;
			}
		}
	}

	for (bool m : baseMatched)
	{
		if (!m) { ++summary.automationRemoved; }
	}
	for (bool m : workMatched)
	{
		if (!m) { ++summary.automationAdded; }
	}
}

void compareEffects(const std::vector<EffectEntry>& baseEffects,
	const std::vector<EffectEntry>& workEffects,
	NetChangeSummary& summary)
{
	std::vector<bool> baseMatched(baseEffects.size(), false);
	std::vector<bool> workMatched(workEffects.size(), false);

	auto recordEffectDiff = [&](const EffectEntry& b, const EffectEntry& w) {
		const bool opaqueChanged = (b.opaqueDigest != w.opaqueDigest);
		const bool nonOpaqueChanged = (b.nonOpaqueCanonical != w.nonOpaqueCanonical);
		if (opaqueChanged)
		{
			summary.opaquePluginChanges = true;
		}
		if (opaqueChanged || nonOpaqueChanged)
		{
			++summary.effectsModified;
		}
	};

	// Pass 1: exact (slotIndex, pluginIdentity) match.
	for (std::size_t b = 0; b < baseEffects.size(); ++b)
	{
		for (std::size_t w = 0; w < workEffects.size(); ++w)
		{
			if (!workMatched[w]
				&& baseEffects[b].slotIndex == workEffects[w].slotIndex
				&& baseEffects[b].pluginIdentity == workEffects[w].pluginIdentity)
			{
				baseMatched[b] = true;
				workMatched[w] = true;
				recordEffectDiff(baseEffects[b], workEffects[w]);
				break;
			}
		}
	}

	// Pass 2: remaining same pluginIdentity (handles reorder / insertion).
	for (std::size_t b = 0; b < baseEffects.size(); ++b)
	{
		if (baseMatched[b]) { continue; }
		for (std::size_t w = 0; w < workEffects.size(); ++w)
		{
			if (!workMatched[w] && baseEffects[b].pluginIdentity == workEffects[w].pluginIdentity)
			{
				baseMatched[b] = true;
				workMatched[w] = true;
				recordEffectDiff(baseEffects[b], workEffects[w]);
				break;
			}
		}
	}

	for (bool m : baseMatched)
	{
		if (!m) { ++summary.effectsRemoved; }
	}
	for (bool m : workMatched)
	{
		if (!m) { ++summary.effectsAdded; }
	}
}

void compareClips(const std::vector<ClipEntry>& baseClips,
	const std::vector<ClipEntry>& workClips,
	NetChangeSummary& summary)
{
	std::vector<bool> baseMatched(baseClips.size(), false);
	std::vector<bool> workMatched(workClips.size(), false);

	auto processPair = [&](const ClipEntry& b, const ClipEntry& w) {
		if (b.ownSignature != w.ownSignature)
		{
			++summary.clipsModified;
		}
		compareNotes(b.notes, w.notes, summary);
		compareAutoNodes(b.autoNodes, w.autoNodes, summary);
	};

	// Pass 1: unique hintId within same tag.
	{
		std::map<QString, int> baseHintCount;
		std::map<QString, int> workHintCount;
		for (const auto& c : baseClips) { if (!c.hintId.isEmpty()) { baseHintCount[c.hintId]++; } }
		for (const auto& c : workClips) { if (!c.hintId.isEmpty()) { workHintCount[c.hintId]++; } }
		for (std::size_t b = 0; b < baseClips.size(); ++b)
		{
			if (baseClips[b].hintId.isEmpty() || baseHintCount[baseClips[b].hintId] != 1) { continue; }
			for (std::size_t w = 0; w < workClips.size(); ++w)
			{
				if (workMatched[w] || baseClips[b].tag != workClips[w].tag) { continue; }
				if (workClips[w].hintId == baseClips[b].hintId && workHintCount[workClips[w].hintId] == 1)
				{
					baseMatched[b] = true;
					workMatched[w] = true;
					processPair(baseClips[b], workClips[w]);
					break;
				}
			}
		}
	}

	// Pass 2: exact (tag, pos, len, name).
	for (std::size_t b = 0; b < baseClips.size(); ++b)
	{
		if (baseMatched[b]) { continue; }
		for (std::size_t w = 0; w < workClips.size(); ++w)
		{
			if (workMatched[w] || baseClips[b].tag != workClips[w].tag) { continue; }
			if (baseClips[b].pos == workClips[w].pos
				&& baseClips[b].len == workClips[w].len
				&& baseClips[b].name == workClips[w].name)
			{
				baseMatched[b] = true;
				workMatched[w] = true;
				processPair(baseClips[b], workClips[w]);
				break;
			}
		}
	}

	// Pass 3: (tag, pos, name) — handles resizing.
	for (std::size_t b = 0; b < baseClips.size(); ++b)
	{
		if (baseMatched[b]) { continue; }
		for (std::size_t w = 0; w < workClips.size(); ++w)
		{
			if (workMatched[w] || baseClips[b].tag != workClips[w].tag) { continue; }
			if (baseClips[b].pos == workClips[w].pos && baseClips[b].name == workClips[w].name)
			{
				baseMatched[b] = true;
				workMatched[w] = true;
				processPair(baseClips[b], workClips[w]);
				break;
			}
		}
	}

	// Pass 4: identical contentSignature within same tag — handles moving or renaming a clip!
	for (std::size_t b = 0; b < baseClips.size(); ++b)
	{
		if (baseMatched[b] || baseClips[b].contentSignature.isEmpty()) { continue; }
		for (std::size_t w = 0; w < workClips.size(); ++w)
		{
			if (workMatched[w] || baseClips[b].tag != workClips[w].tag) { continue; }
			if (baseClips[b].contentSignature == workClips[w].contentSignature)
			{
				baseMatched[b] = true;
				workMatched[w] = true;
				processPair(baseClips[b], workClips[w]);
				break;
			}
		}
	}

	// Pass 5: same (tag, pos) — handles renaming/editing at same slot.
	for (std::size_t b = 0; b < baseClips.size(); ++b)
	{
		if (baseMatched[b]) { continue; }
		for (std::size_t w = 0; w < workClips.size(); ++w)
		{
			if (workMatched[w] || baseClips[b].tag != workClips[w].tag) { continue; }
			if (baseClips[b].pos == workClips[w].pos)
			{
				baseMatched[b] = true;
				workMatched[w] = true;
				processPair(baseClips[b], workClips[w]);
				break;
			}
		}
	}

	// Pass 6: same (tag, name) when counts match nicely (same non-empty name moved).
	for (std::size_t b = 0; b < baseClips.size(); ++b)
	{
		if (baseMatched[b] || baseClips[b].name.isEmpty()) { continue; }
		for (std::size_t w = 0; w < workClips.size(); ++w)
		{
			if (workMatched[w] || baseClips[b].tag != workClips[w].tag) { continue; }
			if (baseClips[b].name == workClips[w].name)
			{
				baseMatched[b] = true;
				workMatched[w] = true;
				processPair(baseClips[b], workClips[w]);
				break;
			}
		}
	}

	for (bool m : baseMatched)
	{
		if (!m) { ++summary.clipsRemoved; }
	}
	for (bool m : workMatched)
	{
		if (!m) { ++summary.clipsAdded; }
	}
}

void compareTracks(const std::vector<TrackEntry>& baseTracks,
	const std::vector<TrackEntry>& workTracks,
	NetChangeSummary& summary)
{
	std::vector<bool> baseMatched(baseTracks.size(), false);
	std::vector<bool> workMatched(workTracks.size(), false);

	auto processPair = [&](const TrackEntry& b, const TrackEntry& w) {
		const bool ownChanged = (b.ownSignature != w.ownSignature);
		const bool opaqueChanged = (b.instrumentOpaque != w.instrumentOpaque);
		if (opaqueChanged)
		{
			summary.opaquePluginChanges = true;
		}
		if (ownChanged || opaqueChanged)
		{
			++summary.tracksModified;
		}
		compareClips(b.clips, w.clips, summary);
		compareEffects(b.effects, w.effects, summary);
	};

	// Pass 1: unique hintId within same (scope, type).
	{
		std::map<QString, int> baseHintCount;
		std::map<QString, int> workHintCount;
		for (const auto& t : baseTracks)
		{
			if (!t.hintId.isEmpty()) { baseHintCount[t.scope + QLatin1Char('|') + t.type + QLatin1Char('|') + t.hintId]++; }
		}
		for (const auto& t : workTracks)
		{
			if (!t.hintId.isEmpty()) { workHintCount[t.scope + QLatin1Char('|') + t.type + QLatin1Char('|') + t.hintId]++; }
		}
		for (std::size_t b = 0; b < baseTracks.size(); ++b)
		{
			if (baseTracks[b].hintId.isEmpty()) { continue; }
			const QString key = baseTracks[b].scope + QLatin1Char('|') + baseTracks[b].type + QLatin1Char('|') + baseTracks[b].hintId;
			if (baseHintCount[key] != 1) { continue; }
			for (std::size_t w = 0; w < workTracks.size(); ++w)
			{
				if (workMatched[w]) { continue; }
				const QString wKey = workTracks[w].scope + QLatin1Char('|') + workTracks[w].type + QLatin1Char('|') + workTracks[w].hintId;
				if (wKey == key && workHintCount[wKey] == 1)
				{
					baseMatched[b] = true;
					workMatched[w] = true;
					processPair(baseTracks[b], workTracks[w]);
					break;
				}
			}
		}
	}

	// Pass 2a: exact (scope, type, name, ownSignature) so duplicate track names
	// match their unchanged counterpart before any renamed/edited sibling.
	for (std::size_t b = 0; b < baseTracks.size(); ++b)
	{
		if (baseMatched[b]) { continue; }
		for (std::size_t w = 0; w < workTracks.size(); ++w)
		{
			if (workMatched[w]) { continue; }
			if (baseTracks[b].scope == workTracks[w].scope
				&& baseTracks[b].type == workTracks[w].type
				&& baseTracks[b].name == workTracks[w].name
				&& baseTracks[b].ownSignature == workTracks[w].ownSignature)
			{
				baseMatched[b] = true;
				workMatched[w] = true;
				processPair(baseTracks[b], workTracks[w]);
				break;
			}
		}
	}

	// Pass 2b: exact (scope, type, name) in occurrence order (handles edited duplicate names).
	for (std::size_t b = 0; b < baseTracks.size(); ++b)
	{
		if (baseMatched[b]) { continue; }
		for (std::size_t w = 0; w < workTracks.size(); ++w)
		{
			if (workMatched[w]) { continue; }
			if (baseTracks[b].scope == workTracks[w].scope
				&& baseTracks[b].type == workTracks[w].type
				&& baseTracks[b].name == workTracks[w].name)
			{
				baseMatched[b] = true;
				workMatched[w] = true;
				processPair(baseTracks[b], workTracks[w]);
				break;
			}
		}
	}

	// Pass 3: match renamed tracks within same (scope, type) by exact ownSignatureWithoutName.
	for (std::size_t b = 0; b < baseTracks.size(); ++b)
	{
		if (baseMatched[b]) { continue; }
		for (std::size_t w = 0; w < workTracks.size(); ++w)
		{
			if (workMatched[w]) { continue; }
			if (baseTracks[b].scope == workTracks[w].scope
				&& baseTracks[b].type == workTracks[w].type
				&& baseTracks[b].ownSignatureWithoutName == workTracks[w].ownSignatureWithoutName)
			{
				baseMatched[b] = true;
				workMatched[w] = true;
				processPair(baseTracks[b], workTracks[w]);
				break;
			}
		}
	}

	// Pass 4: match renamed tracks within same (scope, type) by shared clip content or instrument.
	for (std::size_t b = 0; b < baseTracks.size(); ++b)
	{
		if (baseMatched[b]) { continue; }
		std::size_t bestW = workTracks.size();
		int bestScore = 0;
		for (std::size_t w = 0; w < workTracks.size(); ++w)
		{
			if (workMatched[w] || baseTracks[b].scope != workTracks[w].scope || baseTracks[b].type != workTracks[w].type)
			{
				continue;
			}
			int score = 0;
			if (!baseTracks[b].instrumentName.isEmpty() && baseTracks[b].instrumentName == workTracks[w].instrumentName)
			{
				score += 2;
			}
			if (!baseTracks[b].mixerChannel.isEmpty() && baseTracks[b].mixerChannel == workTracks[w].mixerChannel)
			{
				score += 1;
			}
			for (const auto& bc : baseTracks[b].clips)
			{
				if (bc.contentSignature.isEmpty()) { continue; }
				for (const auto& wc : workTracks[w].clips)
				{
					if (bc.tag == wc.tag && bc.contentSignature == wc.contentSignature)
					{
						score += 4;
						break;
					}
				}
			}
			if (score > bestScore)
			{
				bestScore = score;
				bestW = w;
			}
		}
		if (bestW < workTracks.size() && bestScore >= 3)
		{
			baseMatched[b] = true;
			workMatched[bestW] = true;
			processPair(baseTracks[b], workTracks[bestW]);
		}
	}

	for (bool m : baseMatched)
	{
		if (!m) { ++summary.tracksRemoved; }
	}
	for (bool m : workMatched)
	{
		if (!m) { ++summary.tracksAdded; }
	}
}

void compareMixer(const QDomElement& baseMixer,
	const QDomElement& workMixer,
	NetChangeSummary& summary)
{
	if (attrsCanonical(baseMixer) != attrsCanonical(workMixer))
	{
		++summary.mixerModified;
	}

	const auto baseChannels = extractMixerChannels(baseMixer);
	const auto workChannels = extractMixerChannels(workMixer);
	std::map<QString, const MixerChannelEntry*> baseByNum;
	std::map<QString, const MixerChannelEntry*> workByNum;
	for (const auto& c : baseChannels) { baseByNum[c.num] = &c; }
	for (const auto& c : workChannels) { workByNum[c.num] = &c; }

	for (const auto& [num, w] : workByNum)
	{
		const auto it = baseByNum.find(num);
		if (it == baseByNum.end())
		{
			++summary.mixerAdded;
			continue;
		}
		const MixerChannelEntry* b = it->second;
		if (b->ownSignature != w->ownSignature)
		{
			++summary.mixerModified;
		}

		// Compare sends/routes within this channel.
		std::map<QString, QString> bSends;
		std::map<QString, QString> wSends;
		for (const auto& s : b->sends) { bSends[s.targetChannel] = s.canonical; }
		for (const auto& s : w->sends) { wSends[s.targetChannel] = s.canonical; }
		for (const auto& [target, wCanon] : wSends)
		{
			const auto sit = bSends.find(target);
			if (sit == bSends.end())
			{
				++summary.mixerAdded;
			}
			else if (sit->second != wCanon)
			{
				++summary.mixerModified;
			}
		}
		for (const auto& [target, bCanon] : bSends)
		{
			Q_UNUSED(bCanon);
			if (wSends.find(target) == wSends.end())
			{
				++summary.mixerRemoved;
			}
		}

		compareEffects(b->effects, w->effects, summary);
	}

	for (const auto& [num, b] : baseByNum)
	{
		Q_UNUSED(b);
		if (workByNum.find(num) == workByNum.end())
		{
			++summary.mixerRemoved;
		}
	}
}

void compareControllers(const QDomElement& baseSong,
	const QDomElement& workSong,
	NetChangeSummary& summary)
{
	const auto baseCtrls = extractControllers(baseSong);
	const auto workCtrls = extractControllers(workSong);
	std::vector<bool> baseMatched(baseCtrls.size(), false);
	std::vector<bool> workMatched(workCtrls.size(), false);

	// Exact match first.
	for (std::size_t b = 0; b < baseCtrls.size(); ++b)
	{
		for (std::size_t w = 0; w < workCtrls.size(); ++w)
		{
			if (!workMatched[w] && baseCtrls[b].canonical == workCtrls[w].canonical)
			{
				baseMatched[b] = true;
				workMatched[w] = true;
				break;
			}
		}
	}

	// Same (tag, name) -> modified.
	for (std::size_t b = 0; b < baseCtrls.size(); ++b)
	{
		if (baseMatched[b]) { continue; }
		for (std::size_t w = 0; w < workCtrls.size(); ++w)
		{
			if (!workMatched[w]
				&& baseCtrls[b].tag == workCtrls[w].tag
				&& baseCtrls[b].name == workCtrls[w].name)
			{
				baseMatched[b] = true;
				workMatched[w] = true;
				++summary.controllersModified;
				break;
			}
		}
	}

	for (bool m : baseMatched)
	{
		if (!m) { ++summary.controllersRemoved; }
	}
	for (bool m : workMatched)
	{
		if (!m) { ++summary.controllersAdded; }
	}
}

} // namespace

// ---------------------------------------------------------------------------
// Public API
// ---------------------------------------------------------------------------

QByteArray ProjectSemanticDiff::normalizeToCurrentProjectXml(const QByteArray& rawXml, bool* okOut)
{
	if (rawXml.isEmpty())
	{
		if (okOut) { *okOut = false; }
		return {};
	}

	DataFile df(rawXml);
	if (df.documentElement().isNull())
	{
		if (okOut) { *okOut = false; }
		return {};
	}

	if (okOut) { *okOut = true; }
	return df.toByteArray(2);
}

QDomDocument ProjectSemanticDiff::buildSemanticProjection(const QByteArray& rawXml, bool* okOut)
{
	ProjectionResult res = buildProjectionInternal(rawXml, false);
	if (okOut) { *okOut = res.ok; }
	return std::move(res.doc);
}

QString ProjectSemanticDiff::computeSemanticFingerprint(const QByteArray& rawXml, bool* okOut)
{
	bool ok = false;
	const QDomDocument proj = buildSemanticProjection(rawXml, &ok);
	if (!ok || proj.documentElement().isNull())
	{
		if (okOut) { *okOut = false; }
		return {};
	}

	const QString canonical = ProjectSchema::canonicalizeXml(proj);
	if (okOut) { *okOut = true; }
	return QString::fromLatin1(
		QCryptographicHash::hash(canonical.toUtf8(), QCryptographicHash::Sha256).toHex());
}

NetChangeSummary ProjectSemanticDiff::compare(const QByteArray& baselineXml,
	const QByteArray& workingXml,
	const QString& opaqueSummary)
{
	NetChangeSummary summary;

	if (workingXml.isEmpty() && baselineXml.isEmpty())
	{
		return summary;
	}
	if (baselineXml.isEmpty())
	{
		summary.differsFromSaved = true;
		summary.highlights.push_back(QObject::tr("Project has never been saved to a project file."));
		if (!opaqueSummary.isEmpty())
		{
			summary.opaquePluginChanges = true;
			summary.highlights.push_back(opaqueSummary);
		}
		return summary;
	}

	const ProjectionResult baseProj = buildProjectionInternal(baselineXml, true);
	const ProjectionResult workProj = buildProjectionInternal(workingXml, true);

	if (!baseProj.ok || !workProj.ok)
	{
		if (baselineXml != workingXml)
		{
			summary.differsFromSaved = true;
			summary.settingsModified = 1;
			summary.modifications = 1;
			summary.highlights.push_back(
				QObject::tr("Project content differs from the last saved file (%1).")
					.arg(deltaSymbol() + QLatin1Char('1')));
		}
		return summary;
	}

	const QString baseCanon = ProjectSchema::canonicalizeXml(baseProj.doc);
	const QString workCanon = ProjectSchema::canonicalizeXml(workProj.doc);
	if (baseCanon == workCanon && opaqueSummary.isEmpty())
	{
		return summary;
	}

	const QDomElement baseRoot = baseProj.doc.documentElement();
	const QDomElement workRoot = workProj.doc.documentElement();
	const QDomElement baseSong = baseRoot.firstChildElement(QStringLiteral("song"));
	const QDomElement workSong = workRoot.firstChildElement(QStringLiteral("song"));

	// 1. Project / Song musical settings.
	const QDomElement baseHead = baseRoot.firstChildElement(QStringLiteral("head"));
	const QDomElement workHead = workRoot.firstChildElement(QStringLiteral("head"));
	const QSet<QString> tempoAttrs = {
		QStringLiteral("bpm"),
		QStringLiteral("timesig_numerator"),
		QStringLiteral("timesig_denominator")
	};
	for (const QString& attr : tempoAttrs)
	{
		if (baseHead.attribute(attr) != workHead.attribute(attr))
		{
			summary.tempoOrTimeSigChanged = true;
			break;
		}
	}
	if (summary.tempoOrTimeSigChanged)
	{
		++summary.settingsModified;
		summary.highlights.push_back(
			QObject::tr("Tempo or time signature changed (%1).")
				.arg(deltaSymbol() + QLatin1Char('1')));
	}
	if (attrsCanonical(baseHead, tempoAttrs) != attrsCanonical(workHead, tempoAttrs))
	{
		++summary.settingsModified;
	}
	if (attrsCanonical(baseSong) != attrsCanonical(workSong))
	{
		++summary.settingsModified;
	}
	const QDomElement baseNotes = baseSong.firstChildElement(QStringLiteral("projectnotes"));
	const QDomElement workNotes = workSong.firstChildElement(QStringLiteral("projectnotes"));
	if (baseNotes.text() != workNotes.text())
	{
		++summary.settingsModified;
		summary.highlights.push_back(
			QObject::tr("Project notes changed (%1).")
				.arg(deltaSymbol() + QLatin1Char('1')));
	}
	const QDomElement baseTimeline = baseSong.firstChildElement(QStringLiteral("timeline"));
	const QDomElement workTimeline = workSong.firstChildElement(QStringLiteral("timeline"));
	if (elementCanonicalXml(baseTimeline) != elementCanonicalXml(workTimeline))
	{
		++summary.settingsModified;
		summary.highlights.push_back(
			QObject::tr("Timeline settings changed (%1).")
				.arg(deltaSymbol() + QLatin1Char('1')));
	}
	const QDomElement baseScales = baseSong.firstChildElement(QStringLiteral("scales"));
	const QDomElement workScales = workSong.firstChildElement(QStringLiteral("scales"));
	if (canonicalSortedChildren(baseScales) != canonicalSortedChildren(workScales))
	{
		++summary.settingsModified;
		summary.highlights.push_back(
			QObject::tr("Scales changed (%1).")
				.arg(deltaSymbol() + QLatin1Char('1')));
	}
	const QDomElement baseKeymaps = baseSong.firstChildElement(QStringLiteral("keymaps"));
	const QDomElement workKeymaps = workSong.firstChildElement(QStringLiteral("keymaps"));
	if (canonicalSortedChildren(baseKeymaps) != canonicalSortedChildren(workKeymaps))
	{
		++summary.settingsModified;
		summary.highlights.push_back(
			QObject::tr("Keymaps changed (%1).")
				.arg(deltaSymbol() + QLatin1Char('1')));
	}

	// 2. Tracks, 3. Clips, 4. Notes, 5. Automation nodes, 6a. Track effects.
	std::vector<TrackEntry> baseTracks;
	std::vector<TrackEntry> workTracks;
	const QDomElement baseTc = baseSong.firstChildElement(QStringLiteral("trackcontainer"));
	const QDomElement workTc = workSong.firstChildElement(QStringLiteral("trackcontainer"));
	if (canonicalSortedChildren(baseTc.firstChildElement(QStringLiteral("groups")))
		!= canonicalSortedChildren(workTc.firstChildElement(QStringLiteral("groups"))))
	{
		++summary.settingsModified;
		summary.highlights.push_back(
			QObject::tr("Track groups changed (%1).")
				.arg(deltaSymbol() + QLatin1Char('1')));
	}
	if (canonicalSortedChildren(baseTc.firstChildElement(QStringLiteral("folders")))
		!= canonicalSortedChildren(workTc.firstChildElement(QStringLiteral("folders"))))
	{
		++summary.settingsModified;
		summary.highlights.push_back(
			QObject::tr("Track folders changed (%1).")
				.arg(deltaSymbol() + QLatin1Char('1')));
	}
	if (!baseTc.isNull())
	{
		extractTracksFromContainer(baseTc, QStringLiteral("song"),
			baseProj.songTrackIds, baseProj.clipIdsByTrackIndex, baseTracks);
	}
	if (!workTc.isNull())
	{
		extractTracksFromContainer(workTc, QStringLiteral("song"),
			workProj.songTrackIds, workProj.clipIdsByTrackIndex, workTracks);
	}
	compareTracks(baseTracks, workTracks, summary);

	// 6b. Mixer channels, sends/routes, & mixer effects.
	const QDomElement baseMixer = baseSong.firstChildElement(QStringLiteral("mixer"));
	const QDomElement workMixer = workSong.firstChildElement(QStringLiteral("mixer"));
	compareMixer(baseMixer, workMixer, summary);

	// 7. Controllers.
	compareControllers(baseSong, workSong, summary);

	if (!opaqueSummary.isEmpty())
	{
		summary.opaquePluginChanges = true;
		if (summary.effectsModified == 0 && summary.tracksModified == 0)
		{
			++summary.effectsModified;
		}
		summary.highlights.push_back(
			QObject::tr("Internal plugin state changed (%1): %2")
				.arg(deltaSymbol() + QLatin1Char('1'), opaqueSummary));
	}

	summary.clipsChanged = summary.clipsAdded + summary.clipsModified + summary.clipsRemoved;
	summary.mixerChanges = summary.mixerAdded + summary.mixerModified + summary.mixerRemoved;

	summary.additions = summary.tracksAdded
		+ summary.clipsAdded
		+ summary.notesAdded
		+ summary.automationAdded
		+ summary.mixerAdded
		+ summary.effectsAdded
		+ summary.controllersAdded;

	summary.modifications = summary.settingsModified
		+ summary.tracksModified
		+ summary.clipsModified
		+ summary.notesModified
		+ summary.automationModified
		+ summary.mixerModified
		+ summary.effectsModified
		+ summary.controllersModified;

	summary.deletions = summary.tracksRemoved
		+ summary.clipsRemoved
		+ summary.notesRemoved
		+ summary.automationRemoved
		+ summary.mixerRemoved
		+ summary.effectsRemoved
		+ summary.controllersRemoved;

	// Consistency guarantee: if canonical semantic XML differs and no categorized
	// domain claimed it, record it as 1 modification so differsFromSaved and
	// numeric counts are always consistent.
	if (baseCanon != workCanon && summary.additions == 0 && summary.modifications == 0 && summary.deletions == 0)
	{
		summary.settingsModified = 1;
		summary.modifications = 1;
	}

	summary.differsFromSaved = (summary.additions + summary.modifications + summary.deletions) > 0;

	// Populate concise highlights using Δ (U+0394).
	if (summary.tracksAdded > 0 || summary.tracksModified > 0 || summary.tracksRemoved > 0)
	{
		summary.highlights.push_back(
			QObject::tr("Tracks %1.")
				.arg(formatCategoryDelta(summary.tracksAdded, summary.tracksModified, summary.tracksRemoved)));
	}
	if (summary.clipsAdded > 0 || summary.clipsModified > 0 || summary.clipsRemoved > 0)
	{
		summary.highlights.push_back(
			QObject::tr("Clips %1.")
				.arg(formatCategoryDelta(summary.clipsAdded, summary.clipsModified, summary.clipsRemoved)));
	}
	if (summary.notesAdded > 0 || summary.notesModified > 0 || summary.notesRemoved > 0)
	{
		summary.highlights.push_back(
			QObject::tr("Notes %1.")
				.arg(formatCategoryDelta(summary.notesAdded, summary.notesModified, summary.notesRemoved)));
	}
	if (summary.automationAdded > 0 || summary.automationModified > 0 || summary.automationRemoved > 0)
	{
		summary.highlights.push_back(
			QObject::tr("Automation %1.")
				.arg(formatCategoryDelta(summary.automationAdded, summary.automationModified, summary.automationRemoved)));
	}
	if (summary.mixerAdded > 0 || summary.mixerModified > 0 || summary.mixerRemoved > 0)
	{
		summary.highlights.push_back(
			QObject::tr("Mixer %1.")
				.arg(formatCategoryDelta(summary.mixerAdded, summary.mixerModified, summary.mixerRemoved)));
	}
	if (summary.effectsAdded > 0 || summary.effectsModified > 0 || summary.effectsRemoved > 0)
	{
		summary.highlights.push_back(
			QObject::tr("Effects %1.")
				.arg(formatCategoryDelta(summary.effectsAdded, summary.effectsModified, summary.effectsRemoved)));
	}
	if (summary.controllersAdded > 0 || summary.controllersModified > 0 || summary.controllersRemoved > 0)
	{
		summary.highlights.push_back(
			QObject::tr("Controllers %1.")
				.arg(formatCategoryDelta(summary.controllersAdded, summary.controllersModified, summary.controllersRemoved)));
	}
	if (summary.differsFromSaved && summary.highlights.isEmpty())
	{
		summary.highlights.push_back(
			QObject::tr("Project settings changed (%1).")
				.arg(formatChangeCounts(summary)));
	}

	return summary;
}

QString ProjectSemanticDiff::deltaSymbol()
{
	return QString(QChar(kDeltaChar));
}

QString ProjectSemanticDiff::formatChangeCounts(const NetChangeSummary& summary)
{
	QStringList parts;
	if (summary.additions > 0)
	{
		parts.append(QStringLiteral("+%1").arg(summary.additions));
	}
	if (summary.modifications > 0)
	{
		parts.append(QStringLiteral("%1%2").arg(deltaSymbol()).arg(summary.modifications));
	}
	if (summary.deletions > 0)
	{
		parts.append(QStringLiteral("-%1").arg(summary.deletions));
	}
	return parts.join(QLatin1Char(' '));
}

QString ProjectSemanticDiff::formatCategoryDelta(int added, int modified, int removed)
{
	QStringList parts;
	if (added > 0)
	{
		parts.append(QStringLiteral("+%1").arg(added));
	}
	if (modified > 0)
	{
		parts.append(QStringLiteral("%1%2").arg(deltaSymbol()).arg(modified));
	}
	if (removed > 0)
	{
		parts.append(QStringLiteral("-%1").arg(removed));
	}
	return parts.join(QStringLiteral(", "));
}

QString ProjectSemanticDiff::formatVersionSummary(int versionNumber,
	bool hasHistory,
	const NetChangeSummary& summary,
	bool pending)
{
	const QString base = (hasHistory && versionNumber > 0)
		? QStringLiteral("v%1").arg(versionNumber)
		: QObject::tr("New");

	if (pending)
	{
		return QStringLiteral("%1 \u2026").arg(base);
	}

	const QString counts = formatChangeCounts(summary);
	if (counts.isEmpty())
	{
		return base;
	}
	return QStringLiteral("%1 %2").arg(base, counts);
}

QString ProjectSemanticDiff::formatAccessibleChangeSummary(const NetChangeSummary& summary,
	bool pending)
{
	if (pending)
	{
		return QObject::tr("Calculating unsaved changes");
	}
	if (!summary.hasChanges())
	{
		return QObject::tr("No unsaved changes");
	}

	QStringList parts;
	if (summary.additions > 0)
	{
		parts.append(QObject::tr("%1 added").arg(summary.additions));
	}
	if (summary.modifications > 0)
	{
		parts.append(QObject::tr("%1 modified").arg(summary.modifications));
	}
	if (summary.deletions > 0)
	{
		parts.append(QObject::tr("%1 removed").arg(summary.deletions));
	}
	if (parts.isEmpty())
	{
		return QObject::tr("Unsaved changes");
	}
	return parts.join(QStringLiteral(", "));
}

} // namespace mxm
