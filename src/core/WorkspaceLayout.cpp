/*
 * WorkspaceLayout.cpp - headless workspace layout snapshot, storage, and intelligent tiler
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
 *
 */

#include "WorkspaceLayout.h"

#include <algorithm>
#include <cmath>

#include <QDir>
#include <QDomDocument>
#include <QDomElement>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSaveFile>
#include <QStandardPaths>

namespace mxm
{

namespace
{

QString s_configRootOverride;

constexpr double kDefaultMinRelSpan = 0.05;
constexpr int kMinReachableWidth = 120;
constexpr int kMinReachableHeight = 80;

double clamp01(double value)
{
	if (!std::isfinite(value)) { return 0.0; }
	return std::clamp(value, 0.0, 1.0);
}

bool approxEqual(double a, double b)
{
	return std::abs(a - b) <= 1e-6;
}

WorkspaceWindowEntry makeEntry(const QString& id,
	bool visible,
	double relX,
	double relY,
	double relW,
	double relH,
	int zOrder,
	int refW = 0,
	int refH = 0)
{
	WorkspaceWindowEntry entry;
	entry.id = id;
	entry.visible = visible;
	entry.relX = clamp01(relX);
	entry.relY = clamp01(relY);
	entry.relWidth = std::clamp(relW, 0.0, 1.0);
	entry.relHeight = std::clamp(relH, 0.0, 1.0);
	entry.zOrder = zOrder;
	entry.refWidth = refW;
	entry.refHeight = refH;
	return entry;
}

bool hasLegacyGeometry(const QDomElement& elem)
{
	return !elem.isNull()
		&& (elem.hasAttribute(QStringLiteral("x"))
			|| elem.hasAttribute(QStringLiteral("y"))
			|| elem.hasAttribute(QStringLiteral("width"))
			|| elem.hasAttribute(QStringLiteral("height"))
			|| elem.hasAttribute(QStringLiteral("visible"))
			|| elem.hasAttribute(QStringLiteral("maximized")));
}

QDomElement findLegacyPatternContainer(const QDomElement& songElement)
{
	const QDomNodeList containers = songElement.elementsByTagName(QStringLiteral("trackcontainer"));
	for (int i = 0; i < containers.count(); ++i)
	{
		const QDomElement el = containers.at(i).toElement();
		const QString type = el.attribute(QStringLiteral("type"));
		if (type == QStringLiteral("bbtrackcontainer")
			|| type == QStringLiteral("patternstore"))
		{
			return el;
		}
	}
	return {};
}

QDomElement findLegacySongContainer(const QDomElement& songElement)
{
	for (QDomElement el = songElement.firstChildElement(QStringLiteral("trackcontainer"));
		!el.isNull();
		el = el.nextSiblingElement(QStringLiteral("trackcontainer")))
	{
		const QString type = el.attribute(QStringLiteral("type"));
		if (type.isEmpty() || type == QStringLiteral("song"))
		{
			return el;
		}
	}
	return {};
}

struct TileGroupItem
{
	const WorkspaceTiler::TileWindowSpec* spec = nullptr;
	QSize effectiveMin{160, 100};
	double weight = 1.0;
};

int rolePriority(WorkspaceWindowRole role)
{
	switch (role)
	{
	case WorkspaceWindowRole::SongEditor:       return 100;
	case WorkspaceWindowRole::PianoRoll:        return 95;
	case WorkspaceWindowRole::AutomationEditor: return 80;
	case WorkspaceWindowRole::PatternEditor:    return 75;
	case WorkspaceWindowRole::Mixer:            return 85;
	case WorkspaceWindowRole::ControllerRack:   return 35;
	case WorkspaceWindowRole::ProjectNotes:     return 30;
	case WorkspaceWindowRole::Microtuner:       return 28;
	case WorkspaceWindowRole::Auxiliary:        return 25;
	}
	return 20;
}

double roleAreaWeight(WorkspaceWindowRole role)
{
	switch (role)
	{
	case WorkspaceWindowRole::SongEditor:       return 1.35;
	case WorkspaceWindowRole::PianoRoll:        return 1.30;
	case WorkspaceWindowRole::AutomationEditor: return 1.05;
	case WorkspaceWindowRole::PatternEditor:    return 1.00;
	case WorkspaceWindowRole::Mixer:            return 1.00;
	case WorkspaceWindowRole::ControllerRack:   return 0.65;
	case WorkspaceWindowRole::ProjectNotes:     return 0.55;
	case WorkspaceWindowRole::Microtuner:       return 0.55;
	case WorkspaceWindowRole::Auxiliary:        return 0.50;
	}
	return 0.50;
}

bool isPrimaryEditor(WorkspaceWindowRole role)
{
	return role == WorkspaceWindowRole::SongEditor
		|| role == WorkspaceWindowRole::PianoRoll
		|| role == WorkspaceWindowRole::AutomationEditor
		|| role == WorkspaceWindowRole::PatternEditor;
}

bool isSidePanel(WorkspaceWindowRole role)
{
	return role == WorkspaceWindowRole::ControllerRack
		|| role == WorkspaceWindowRole::ProjectNotes
		|| role == WorkspaceWindowRole::Microtuner
		|| role == WorkspaceWindowRole::Auxiliary;
}

//! Distributes `total` pixels among `items` according to their `weight` while
//! honoring `minValues` where feasible. Returns false if sum(minValues) > total.
bool distributeAxis(int total,
	const QVector<int>& minValues,
	const QVector<double>& weights,
	QVector<int>& outSizes)
{
	const int count = minValues.size();
	outSizes.resize(count);
	if (count == 0) { return true; }

	const int safeTotal = std::max(0, total);
	if (count == 1)
	{
		outSizes[0] = safeTotal;
		return safeTotal >= minValues[0];
	}

	int minSum = 0;
	double weightSum = 0.0;
	for (int i = 0; i < count; ++i)
	{
		minSum += std::max(0, minValues[i]);
		weightSum += std::max(0.1, weights[i]);
	}

	if (minSum > safeTotal)
	{
		// Best-effort proportional shrink keeping every window visible.
		int assigned = 0;
		for (int i = 0; i < count; ++i)
		{
			if (i == count - 1)
			{
				outSizes[i] = std::max(1, safeTotal - assigned);
			}
			else
			{
				const double share = static_cast<double>(std::max(1, minValues[i]))
					/ static_cast<double>(std::max(1, minSum));
				const int val = std::max(1, static_cast<int>(std::floor(safeTotal * share)));
				outSizes[i] = val;
				assigned += val;
			}
		}
		return false;
	}

	int extra = safeTotal - minSum;
	int assigned = 0;
	for (int i = 0; i < count; ++i)
	{
		const int base = std::max(0, minValues[i]);
		if (i == count - 1)
		{
			outSizes[i] = std::max(base, safeTotal - assigned);
		}
		else
		{
			const double share = std::max(0.1, weights[i]) / weightSum;
			const int bonus = static_cast<int>(std::floor(extra * share));
			outSizes[i] = base + bonus;
			assigned += outSizes[i];
		}
	}
	return true;
}

bool stackVertically(const QRect& region,
	const QVector<TileGroupItem>& items,
	QVector<WorkspaceTiler::TilePlacement>& outPlacements)
{
	if (items.isEmpty()) { return true; }
	QVector<int> minHeights;
	QVector<double> weights;
	minHeights.reserve(items.size());
	weights.reserve(items.size());
	bool feasible = true;
	for (const auto& item : items)
	{
		minHeights.append(item.effectiveMin.height());
		weights.append(item.weight);
		if (region.width() < item.effectiveMin.width())
		{
			feasible = false;
		}
	}

	QVector<int> heights;
	if (!distributeAxis(region.height(), minHeights, weights, heights))
	{
		feasible = false;
	}

	int y = region.y();
	for (int i = 0; i < items.size(); ++i)
	{
		outPlacements.append({items[i].spec->id, QRect(region.x(), y, region.width(), heights[i])});
		y += heights[i];
	}
	return feasible;
}

bool stackHorizontally(const QRect& region,
	const QVector<TileGroupItem>& items,
	QVector<WorkspaceTiler::TilePlacement>& outPlacements)
{
	if (items.isEmpty()) { return true; }
	QVector<int> minWidths;
	QVector<double> weights;
	minWidths.reserve(items.size());
	weights.reserve(items.size());
	bool feasible = true;
	for (const auto& item : items)
	{
		minWidths.append(item.effectiveMin.width());
		weights.append(item.weight);
		if (region.height() < item.effectiveMin.height())
		{
			feasible = false;
		}
	}

	QVector<int> widths;
	if (!distributeAxis(region.width(), minWidths, weights, widths))
	{
		feasible = false;
	}

	int x = region.x();
	for (int i = 0; i < items.size(); ++i)
	{
		outPlacements.append({items[i].spec->id, QRect(x, region.y(), widths[i], region.height())});
		x += widths[i];
	}
	return feasible;
}

} // namespace

// --- WorkspaceWindowEntry ---

bool WorkspaceWindowEntry::operator==(const WorkspaceWindowEntry& other) const
{
	return id == other.id
		&& visible == other.visible
		&& maximized == other.maximized
		&& minimized == other.minimized
		&& detached == other.detached
		&& approxEqual(relX, other.relX)
		&& approxEqual(relY, other.relY)
		&& approxEqual(relWidth, other.relWidth)
		&& approxEqual(relHeight, other.relHeight)
		&& refWidth == other.refWidth
		&& refHeight == other.refHeight
		&& zOrder == other.zOrder;
}

// --- WorkspaceLayoutSnapshot ---

const WorkspaceWindowEntry* WorkspaceLayoutSnapshot::findWindow(const QString& id) const
{
	for (const auto& entry : windows)
	{
		if (entry.id == id) { return &entry; }
	}
	return nullptr;
}

WorkspaceWindowEntry* WorkspaceLayoutSnapshot::findWindow(const QString& id)
{
	for (auto& entry : windows)
	{
		if (entry.id == id) { return &entry; }
	}
	return nullptr;
}

QDomElement WorkspaceLayoutSnapshot::toXml(QDomDocument& doc, const QString& tagName) const
{
	QDomElement root = doc.createElement(tagName);
	root.setAttribute(QStringLiteral("schema"), schemaVersion);
	if (!activeWindowId.isEmpty())
	{
		root.setAttribute(QStringLiteral("active"), activeWindowId);
	}

	for (const auto& win : windows)
	{
		if (win.id.isEmpty()) { continue; }
		QDomElement el = doc.createElement(QStringLiteral("window"));
		el.setAttribute(QStringLiteral("id"), win.id);
		el.setAttribute(QStringLiteral("visible"), win.visible ? 1 : 0);
		el.setAttribute(QStringLiteral("maximized"), win.maximized ? 1 : 0);
		el.setAttribute(QStringLiteral("minimized"), win.minimized ? 1 : 0);
		el.setAttribute(QStringLiteral("detached"), win.detached ? 1 : 0);
		el.setAttribute(QStringLiteral("rx"), QString::number(clamp01(win.relX), 'f', 6));
		el.setAttribute(QStringLiteral("ry"), QString::number(clamp01(win.relY), 'f', 6));
		el.setAttribute(QStringLiteral("rw"), QString::number(std::clamp(win.relWidth, 0.0, 1.0), 'f', 6));
		el.setAttribute(QStringLiteral("rh"), QString::number(std::clamp(win.relHeight, 0.0, 1.0), 'f', 6));
		if (win.refWidth > 0) { el.setAttribute(QStringLiteral("refw"), win.refWidth); }
		if (win.refHeight > 0) { el.setAttribute(QStringLiteral("refh"), win.refHeight); }
		el.setAttribute(QStringLiteral("z"), win.zOrder);
		root.appendChild(el);
	}

	return root;
}

WorkspaceLayoutSnapshot WorkspaceLayoutSnapshot::fromXml(const QDomElement& element)
{
	WorkspaceLayoutSnapshot snapshot;
	if (element.isNull()) { return snapshot; }

	snapshot.schemaVersion = element.attribute(QStringLiteral("schema"), QString::number(kCurrentSchemaVersion)).toInt();
	if (snapshot.schemaVersion < 1) { snapshot.schemaVersion = kCurrentSchemaVersion; }
	snapshot.activeWindowId = element.attribute(QStringLiteral("active"));

	for (QDomElement el = element.firstChildElement(QStringLiteral("window"));
		!el.isNull();
		el = el.nextSiblingElement(QStringLiteral("window")))
	{
		const QString id = el.attribute(QStringLiteral("id"));
		if (id.isEmpty()) { continue; }

		WorkspaceWindowEntry entry;
		entry.id = id;
		entry.visible = el.attribute(QStringLiteral("visible"), QStringLiteral("0")).toInt() != 0;
		entry.maximized = el.attribute(QStringLiteral("maximized"), QStringLiteral("0")).toInt() != 0;
		entry.minimized = el.attribute(QStringLiteral("minimized"), QStringLiteral("0")).toInt() != 0;
		entry.detached = el.attribute(QStringLiteral("detached"), QStringLiteral("0")).toInt() != 0;
		entry.relX = clamp01(el.attribute(QStringLiteral("rx"), QStringLiteral("0")).toDouble());
		entry.relY = clamp01(el.attribute(QStringLiteral("ry"), QStringLiteral("0")).toDouble());
		entry.relWidth = std::clamp(el.attribute(QStringLiteral("rw"), QStringLiteral("0.5")).toDouble(), 0.0, 1.0);
		entry.relHeight = std::clamp(el.attribute(QStringLiteral("rh"), QStringLiteral("0.5")).toDouble(), 0.0, 1.0);
		entry.refWidth = el.attribute(QStringLiteral("refw"), QStringLiteral("0")).toInt();
		entry.refHeight = el.attribute(QStringLiteral("refh"), QStringLiteral("0")).toInt();
		entry.zOrder = el.attribute(QStringLiteral("z"), QStringLiteral("0")).toInt();
		snapshot.windows.append(entry);
	}

	return snapshot;
}

QJsonObject WorkspaceLayoutSnapshot::toJson() const
{
	QJsonObject root;
	root.insert(QStringLiteral("schemaVersion"), schemaVersion);
	root.insert(QStringLiteral("activeWindowId"), activeWindowId);

	QJsonArray arr;
	for (const auto& win : windows)
	{
		if (win.id.isEmpty()) { continue; }
		QJsonObject obj;
		obj.insert(QStringLiteral("id"), win.id);
		obj.insert(QStringLiteral("visible"), win.visible);
		obj.insert(QStringLiteral("maximized"), win.maximized);
		obj.insert(QStringLiteral("minimized"), win.minimized);
		obj.insert(QStringLiteral("detached"), win.detached);
		obj.insert(QStringLiteral("relX"), clamp01(win.relX));
		obj.insert(QStringLiteral("relY"), clamp01(win.relY));
		obj.insert(QStringLiteral("relWidth"), std::clamp(win.relWidth, 0.0, 1.0));
		obj.insert(QStringLiteral("relHeight"), std::clamp(win.relHeight, 0.0, 1.0));
		obj.insert(QStringLiteral("refWidth"), win.refWidth);
		obj.insert(QStringLiteral("refHeight"), win.refHeight);
		obj.insert(QStringLiteral("zOrder"), win.zOrder);
		arr.append(obj);
	}
	root.insert(QStringLiteral("windows"), arr);
	return root;
}

WorkspaceLayoutSnapshot WorkspaceLayoutSnapshot::fromJson(const QJsonObject& obj)
{
	WorkspaceLayoutSnapshot snapshot;
	if (obj.isEmpty()) { return snapshot; }

	snapshot.schemaVersion = obj.value(QStringLiteral("schemaVersion")).toInt(kCurrentSchemaVersion);
	if (snapshot.schemaVersion < 1) { snapshot.schemaVersion = kCurrentSchemaVersion; }
	snapshot.activeWindowId = obj.value(QStringLiteral("activeWindowId")).toString();

	const QJsonArray arr = obj.value(QStringLiteral("windows")).toArray();
	for (const auto& val : arr)
	{
		if (!val.isObject()) { continue; }
		const QJsonObject w = val.toObject();
		const QString id = w.value(QStringLiteral("id")).toString();
		if (id.isEmpty()) { continue; }

		WorkspaceWindowEntry entry;
		entry.id = id;
		entry.visible = w.value(QStringLiteral("visible")).toBool(false);
		entry.maximized = w.value(QStringLiteral("maximized")).toBool(false);
		entry.minimized = w.value(QStringLiteral("minimized")).toBool(false);
		entry.detached = w.value(QStringLiteral("detached")).toBool(false);
		entry.relX = clamp01(w.value(QStringLiteral("relX")).toDouble(0.0));
		entry.relY = clamp01(w.value(QStringLiteral("relY")).toDouble(0.0));
		entry.relWidth = std::clamp(w.value(QStringLiteral("relWidth")).toDouble(0.5), 0.0, 1.0);
		entry.relHeight = std::clamp(w.value(QStringLiteral("relHeight")).toDouble(0.5), 0.0, 1.0);
		entry.refWidth = w.value(QStringLiteral("refWidth")).toInt(0);
		entry.refHeight = w.value(QStringLiteral("refHeight")).toInt(0);
		entry.zOrder = w.value(QStringLiteral("zOrder")).toInt(0);
		snapshot.windows.append(entry);
	}

	return snapshot;
}

WorkspaceLayoutSnapshot WorkspaceLayoutSnapshot::builtInDefault()
{
	WorkspaceLayoutSnapshot snapshot;
	snapshot.schemaVersion = kCurrentSchemaVersion;
	snapshot.activeWindowId = QStringLiteral("songeditor");
	snapshot.windows = {
		makeEntry(QStringLiteral("songeditor"),       true,  0.00, 0.00, 1.00, 0.58, 1, 1280, 440),
		makeEntry(QStringLiteral("mixer"),            true,  0.00, 0.58, 1.00, 0.42, 0, 1280, 320),
		makeEntry(QStringLiteral("pianoroll"),        false, 0.05, 0.05, 0.72, 0.62, 0, 920,  470),
		makeEntry(QStringLiteral("patterneditor"),    false, 0.08, 0.12, 0.64, 0.46, 0, 820,  350),
		makeEntry(QStringLiteral("automationeditor"), false, 0.10, 0.15, 0.66, 0.50, 0, 840,  380),
		makeEntry(QStringLiteral("controllerrack"),   false, 0.68, 0.08, 0.30, 0.46, 0, 380,  350),
		makeEntry(QStringLiteral("projectnotes"),     false, 0.62, 0.10, 0.36, 0.52, 0, 460,  400),
		makeEntry(QStringLiteral("microtuner"),       false, 0.64, 0.14, 0.34, 0.48, 0, 440,  360),
	};
	return snapshot;
}

WorkspaceLayoutSnapshot WorkspaceLayoutSnapshot::fromLegacyProjectDom(const QDomElement& songElement)
{
	WorkspaceLayoutSnapshot snapshot;
	if (songElement.isNull()) { return snapshot; }

	struct LegacyItem
	{
		QString id;
		QDomElement element;
	};

	QVector<LegacyItem> items;
	auto tryAdd = [&items](const QString& id, const QDomElement& el) {
		if (hasLegacyGeometry(el))
		{
			items.append({id, el});
		}
	};

	tryAdd(QStringLiteral("songeditor"), findLegacySongContainer(songElement));
	tryAdd(QStringLiteral("patterneditor"), findLegacyPatternContainer(songElement));

	QDomElement mixerEl = songElement.firstChildElement(QStringLiteral("mixer"));
	if (mixerEl.isNull()) { mixerEl = songElement.firstChildElement(QStringLiteral("fxmixer")); }
	tryAdd(QStringLiteral("mixer"), mixerEl);

	tryAdd(QStringLiteral("pianoroll"), songElement.firstChildElement(QStringLiteral("pianoroll")));
	tryAdd(QStringLiteral("automationeditor"), songElement.firstChildElement(QStringLiteral("automationeditor")));
	tryAdd(QStringLiteral("controllerrack"), songElement.firstChildElement(QStringLiteral("ControllerRackView")));
	tryAdd(QStringLiteral("projectnotes"), songElement.firstChildElement(QStringLiteral("projectnotes")));
	tryAdd(QStringLiteral("microtuner"), songElement.firstChildElement(QStringLiteral("microtuner")));

	if (items.isEmpty())
	{
		return snapshot;
	}

	// Infer a reference viewport from the legacy window bounding box so relative
	// geometry preserves proportions across modern monitors and DPIs.
	int maxRight = 800;
	int maxBottom = 600;
	for (const auto& item : items)
	{
		const int x = std::max(0, item.element.attribute(QStringLiteral("x")).toInt());
		const int y = std::max(0, item.element.attribute(QStringLiteral("y")).toInt());
		const int w = std::max(0, item.element.attribute(QStringLiteral("width")).toInt());
		const int h = std::max(0, item.element.attribute(QStringLiteral("height")).toInt());
		maxRight = std::max(maxRight, x + w);
		maxBottom = std::max(maxBottom, y + h);
	}
	const QSize refViewport(maxRight, maxBottom);

	int z = 0;
	for (const auto& item : items)
	{
		const QDomElement& el = item.element;
		WorkspaceWindowEntry entry;
		entry.id = item.id;
		entry.visible = el.hasAttribute(QStringLiteral("visible"))
			? (el.attribute(QStringLiteral("visible")).toInt() != 0)
			: false;
		entry.maximized = el.attribute(QStringLiteral("maximized")).toInt() != 0;
		entry.minimized = el.attribute(QStringLiteral("minimized")).toInt() != 0;
		entry.zOrder = z++;

		const int x = std::max(0, el.attribute(QStringLiteral("x")).toInt());
		const int y = std::max(0, el.attribute(QStringLiteral("y")).toInt());
		const int w = el.attribute(QStringLiteral("width")).toInt();
		const int h = el.attribute(QStringLiteral("height")).toInt();
		const QRect rect(x, y,
			w > 0 ? w : refViewport.width() / 2,
			h > 0 ? h : refViewport.height() / 2);
		setRelativeGeometry(entry, rect, refViewport);
		snapshot.windows.append(entry);

		if (entry.visible && snapshot.activeWindowId.isEmpty())
		{
			snapshot.activeWindowId = entry.id;
		}
	}

	return snapshot;
}

QRect WorkspaceLayoutSnapshot::resolveWindowRect(const WorkspaceWindowEntry& entry,
	const QSize& viewportSize,
	const QSize& minSize)
{
	const int vpW = std::max(1, viewportSize.width());
	const int vpH = std::max(1, viewportSize.height());

	const int minW = std::min(vpW, std::max(kMinReachableWidth, minSize.width()));
	const int minH = std::min(vpH, std::max(kMinReachableHeight, minSize.height()));

	const double rw = entry.relWidth > 0.0 ? std::clamp(entry.relWidth, kDefaultMinRelSpan, 1.0) : 0.5;
	const double rh = entry.relHeight > 0.0 ? std::clamp(entry.relHeight, kDefaultMinRelSpan, 1.0) : 0.5;

	int targetW = static_cast<int>(std::round(rw * vpW));
	int targetH = static_cast<int>(std::round(rh * vpH));
	targetW = std::clamp(targetW, minW, vpW);
	targetH = std::clamp(targetH, minH, vpH);

	int targetX = static_cast<int>(std::round(clamp01(entry.relX) * vpW));
	int targetY = static_cast<int>(std::round(clamp01(entry.relY) * vpH));

	const int maxX = std::max(0, vpW - targetW);
	const int maxY = std::max(0, vpH - targetH);
	targetX = std::clamp(targetX, 0, maxX);
	targetY = std::clamp(targetY, 0, maxY);

	return QRect(targetX, targetY, targetW, targetH);
}

void WorkspaceLayoutSnapshot::setRelativeGeometry(WorkspaceWindowEntry& entry,
	const QRect& geometry,
	const QSize& viewportSize)
{
	const int vpW = std::max(1, viewportSize.width());
	const int vpH = std::max(1, viewportSize.height());

	const int safeW = std::max(1, geometry.width());
	const int safeH = std::max(1, geometry.height());

	entry.relX = clamp01(static_cast<double>(geometry.x()) / static_cast<double>(vpW));
	entry.relY = clamp01(static_cast<double>(geometry.y()) / static_cast<double>(vpH));
	entry.relWidth = std::clamp(static_cast<double>(safeW) / static_cast<double>(vpW), 0.0, 1.0);
	entry.relHeight = std::clamp(static_cast<double>(safeH) / static_cast<double>(vpH), 0.0, 1.0);
	entry.refWidth = safeW;
	entry.refHeight = safeH;
}

WorkspaceWindowRole WorkspaceLayoutSnapshot::roleForWindowId(const QString& id)
{
	if (id == QStringLiteral("songeditor"))       { return WorkspaceWindowRole::SongEditor; }
	if (id == QStringLiteral("mixer"))            { return WorkspaceWindowRole::Mixer; }
	if (id == QStringLiteral("pianoroll"))        { return WorkspaceWindowRole::PianoRoll; }
	if (id == QStringLiteral("patterneditor"))    { return WorkspaceWindowRole::PatternEditor; }
	if (id == QStringLiteral("automationeditor")) { return WorkspaceWindowRole::AutomationEditor; }
	if (id == QStringLiteral("controllerrack"))   { return WorkspaceWindowRole::ControllerRack; }
	if (id == QStringLiteral("projectnotes"))     { return WorkspaceWindowRole::ProjectNotes; }
	if (id == QStringLiteral("microtuner"))       { return WorkspaceWindowRole::Microtuner; }
	return WorkspaceWindowRole::Auxiliary;
}

bool WorkspaceLayoutSnapshot::operator==(const WorkspaceLayoutSnapshot& other) const
{
	return schemaVersion == other.schemaVersion
		&& activeWindowId == other.activeWindowId
		&& windows == other.windows;
}

// --- WorkspaceLayoutStorage ---

QString WorkspaceLayoutStorage::configDirectory(const QString& overrideRoot)
{
	const QString root = !overrideRoot.isEmpty() ? overrideRoot : s_configRootOverride;
	if (!root.isEmpty())
	{
		return QDir(root).filePath(QStringLiteral("MXM"));
	}
	const QString base = QStandardPaths::writableLocation(QStandardPaths::GenericConfigLocation);
	if (base.isEmpty())
	{
		return QDir::home().filePath(QStringLiteral(".config/MXM"));
	}
	return QDir(base).filePath(QStringLiteral("MXM"));
}

QString WorkspaceLayoutStorage::globalLayoutFilePath(const QString& overrideRoot)
{
	return QDir(configDirectory(overrideRoot)).filePath(QStringLiteral("global-workspace-layout.json"));
}

WorkspaceLayoutSnapshot WorkspaceLayoutStorage::loadGlobalLayout(const QString& overrideRoot)
{
	const QString path = globalLayoutFilePath(overrideRoot);
	QFile file(path);
	if (!file.exists() || !file.open(QIODevice::ReadOnly))
	{
		return WorkspaceLayoutSnapshot::builtInDefault();
	}

	QJsonParseError err{};
	const QJsonDocument doc = QJsonDocument::fromJson(file.readAll(), &err);
	if (err.error != QJsonParseError::NoError || !doc.isObject())
	{
		return WorkspaceLayoutSnapshot::builtInDefault();
	}

	const WorkspaceLayoutSnapshot loaded = WorkspaceLayoutSnapshot::fromJson(doc.object());
	return loaded.isValid() ? loaded : WorkspaceLayoutSnapshot::builtInDefault();
}

bool WorkspaceLayoutStorage::saveGlobalLayout(const WorkspaceLayoutSnapshot& snapshot,
	QString* errorOut,
	const QString& overrideRoot)
{
	if (!snapshot.isValid())
	{
		if (errorOut) { *errorOut = QStringLiteral("Workspace layout snapshot is empty."); }
		return false;
	}

	const QString dirPath = configDirectory(overrideRoot);
	if (!QDir().mkpath(dirPath))
	{
		if (errorOut) { *errorOut = QStringLiteral("Could not create configuration directory: %1").arg(dirPath); }
		return false;
	}

	const QString filePath = globalLayoutFilePath(overrideRoot);
	QSaveFile file(filePath);
	if (!file.open(QIODevice::WriteOnly | QIODevice::Truncate))
	{
		if (errorOut) { *errorOut = file.errorString(); }
		return false;
	}

	const QJsonDocument doc(snapshot.toJson());
	const QByteArray bytes = doc.toJson(QJsonDocument::Indented);
	if (file.write(bytes) != bytes.size() || !file.commit())
	{
		if (errorOut) { *errorOut = file.errorString(); }
		return false;
	}

	return true;
}

void WorkspaceLayoutStorage::setConfigRootOverride(const QString& overrideRoot)
{
	s_configRootOverride = overrideRoot;
}

QString WorkspaceLayoutStorage::configRootOverride()
{
	return s_configRootOverride;
}

WorkspaceLayoutStorage::ScopedConfigRootOverride::ScopedConfigRootOverride(const QString& overrideRoot)
	: m_previous(s_configRootOverride)
{
	s_configRootOverride = overrideRoot;
}

WorkspaceLayoutStorage::ScopedConfigRootOverride::~ScopedConfigRootOverride()
{
	s_configRootOverride = m_previous;
}

// --- WorkspaceTiler ---

const WorkspaceTiler::TilePlacement* WorkspaceTiler::TileResult::findPlacement(const QString& id) const
{
	for (const auto& placement : placements)
	{
		if (placement.id == id) { return &placement; }
	}
	return nullptr;
}

WorkspaceTiler::TileResult WorkspaceTiler::computeLayout(const QSize& viewportSize,
	const QVector<TileWindowSpec>& openWindows)
{
	TileResult result;
	if (openWindows.isEmpty())
	{
		return result;
	}

	const int vpW = std::max(1, viewportSize.width());
	const int vpH = std::max(1, viewportSize.height());

	QVector<TileGroupItem> primaries;
	QVector<TileGroupItem> mixers;
	QVector<TileGroupItem> sides;

	int detachedCount = 0;
	for (const auto& spec : openWindows)
	{
		if (spec.detached)
		{
			++detachedCount;
			continue;
		}
		TileGroupItem item;
		item.spec = &spec;
		item.effectiveMin = QSize(
			std::max(120, spec.minSize.width() + spec.frameOverhead.width()),
			std::max(80, spec.minSize.height() + spec.frameOverhead.height()));
		item.weight = roleAreaWeight(spec.role);

		if (spec.role == WorkspaceWindowRole::Mixer)
		{
			mixers.append(item);
		}
		else if (isPrimaryEditor(spec.role))
		{
			primaries.append(item);
		}
		else if (isSidePanel(spec.role))
		{
			sides.append(item);
		}
		else
		{
			sides.append(item);
		}
	}

	// Deterministic ordering within each bucket by priority descending, then ID ascending.
	auto deterministicLess = [](const TileGroupItem& a, const TileGroupItem& b) {
		const int pa = rolePriority(a.spec->role);
		const int pb = rolePriority(b.spec->role);
		if (pa != pb) { return pa > pb; }
		return a.spec->id < b.spec->id;
	};
	std::sort(primaries.begin(), primaries.end(), deterministicLess);
	std::sort(mixers.begin(), mixers.end(), deterministicLess);
	std::sort(sides.begin(), sides.end(), deterministicLess);

	const int attachedCount = primaries.size() + mixers.size() + sides.size();
	if (attachedCount == 0)
	{
		if (detachedCount > 0)
		{
			result.feedbackMessage = QStringLiteral("All open windows are detached.");
		}
		return result;
	}

	if (attachedCount == 1)
	{
		const TileGroupItem& only = !primaries.isEmpty() ? primaries.first()
			: (!mixers.isEmpty() ? mixers.first() : sides.first());
		result.placements.append({only.spec->id, QRect(0, 0, vpW, vpH)});
		if (vpW < only.effectiveMin.width() || vpH < only.effectiveMin.height())
		{
			result.feasible = false;
			result.feedbackMessage = QStringLiteral(
				"Viewport (%1x%2) is smaller than the minimum size required for %3 (%4x%5).")
				.arg(vpW).arg(vpH)
				.arg(only.spec->id)
				.arg(only.effectiveMin.width()).arg(only.effectiveMin.height());
		}
		return result;
	}

	bool feasible = true;
	const bool hasPrimaries = !primaries.isEmpty();
	const bool hasMixers = !mixers.isEmpty();
	const bool hasSides = !sides.isEmpty();

	// 1. Reserve right-hand side column for compact utility panels when wide editors are present.
	QRect mainRegion(0, 0, vpW, vpH);
	QRect sideRegion;
	if (hasSides && (hasPrimaries || hasMixers))
	{
		int minMainW = 0;
		for (const auto& p : primaries) { minMainW = std::max(minMainW, p.effectiveMin.width()); }
		for (const auto& m : mixers) { minMainW = std::max(minMainW, m.effectiveMin.width()); }

		int minSideW = 0;
		for (const auto& s : sides) { minSideW = std::max(minSideW, s.effectiveMin.width()); }

		// Give primary/mixer area strong majority width (~72-78% depending on panel count).
		const double sideWeight = std::clamp(0.24 + 0.02 * (sides.size() - 1), 0.22, 0.30);
		QVector<int> widths;
		if (!distributeAxis(vpW, {minMainW, minSideW}, {1.0 - sideWeight, sideWeight}, widths))
		{
			feasible = false;
		}
		mainRegion = QRect(0, 0, widths[0], vpH);
		sideRegion = QRect(widths[0], 0, widths[1], vpH);
	}
	else if (hasSides)
	{
		// Only side panels are open: arrange them in a balanced grid/row.
		if (sides.size() <= 2)
		{
			if (!stackHorizontally(mainRegion, sides, result.placements)) { feasible = false; }
		}
		else
		{
			const int split = (sides.size() + 1) / 2;
			const QVector<TileGroupItem> left = sides.mid(0, split);
			const QVector<TileGroupItem> right = sides.mid(split);
			int minLeft = 0;
			int minRight = 0;
			for (const auto& i : left) { minLeft = std::max(minLeft, i.effectiveMin.width()); }
			for (const auto& i : right) { minRight = std::max(minRight, i.effectiveMin.width()); }
			QVector<int> widths;
			if (!distributeAxis(vpW, {minLeft, minRight}, {1.0, 1.0}, widths)) { feasible = false; }
			if (!stackVertically(QRect(0, 0, widths[0], vpH), left, result.placements)) { feasible = false; }
			if (!stackVertically(QRect(widths[0], 0, widths[1], vpH), right, result.placements)) { feasible = false; }
		}
		result.feasible = feasible;
		if (!feasible)
		{
			result.feedbackMessage = QStringLiteral(
				"Not all %1 open windows fit at their minimum dimensions inside %2x%3 without shrinking below minimum.")
				.arg(attachedCount).arg(vpW).arg(vpH);
		}
		return result;
	}

	// 2. Partition mainRegion vertically into primary editor area (top) and Mixer strip (bottom).
	QRect primaryRegion = mainRegion;
	QRect mixerRegion;
	if (hasPrimaries && hasMixers)
	{
		// Primary area height min depends on how primaries stack (1 row vs 2 rows).
		int minPrimaryH = 0;
		if (primaries.size() <= 2)
		{
			for (const auto& p : primaries) { minPrimaryH = std::max(minPrimaryH, p.effectiveMin.height()); }
		}
		else
		{
			const int topHalf = (primaries.size() + 1) / 2;
			int topMin = 0;
			int botMin = 0;
			for (int i = 0; i < primaries.size(); ++i)
			{
				if (i < topHalf) { topMin = std::max(topMin, primaries[i].effectiveMin.height()); }
				else { botMin = std::max(botMin, primaries[i].effectiveMin.height()); }
			}
			minPrimaryH = topMin + botMin;
		}

		int minMixerH = 0;
		for (const auto& m : mixers) { minMixerH += m.effectiveMin.height(); }

		// Favor primary editors over the bottom Mixer strip (~60-66% depending on primary count).
		const double primaryShare = (primaries.size() == 1) ? 0.58 : 0.66;
		QVector<int> heights;
		if (!distributeAxis(mainRegion.height(), {minPrimaryH, minMixerH}, {primaryShare, 1.0 - primaryShare}, heights))
		{
			feasible = false;
		}
		primaryRegion = QRect(mainRegion.x(), mainRegion.y(), mainRegion.width(), heights[0]);
		mixerRegion = QRect(mainRegion.x(), mainRegion.y() + heights[0], mainRegion.width(), heights[1]);
	}
	else if (hasMixers)
	{
		mixerRegion = mainRegion;
	}

	// 3. Place primary editors inside primaryRegion.
	if (hasPrimaries)
	{
		if (primaries.size() == 1)
		{
			const auto& p = primaries.first();
			result.placements.append({p.spec->id, primaryRegion});
			if (primaryRegion.width() < p.effectiveMin.width() || primaryRegion.height() < p.effectiveMin.height())
			{
				feasible = false;
			}
		}
		else if (primaries.size() == 2)
		{
			// Stack top-to-bottom on narrow viewports, or side-by-side when wide enough for wide editors.
			const int sumMinW = primaries[0].effectiveMin.width() + primaries[1].effectiveMin.width();
			if (primaryRegion.width() >= sumMinW && primaryRegion.width() >= primaryRegion.height() * 1.45)
			{
				if (!stackHorizontally(primaryRegion, primaries, result.placements)) { feasible = false; }
			}
			else
			{
				if (!stackVertically(primaryRegion, primaries, result.placements)) { feasible = false; }
			}
		}
		else
		{
			// Highest-priority editor gets a full-width top band; remaining editors share bottom band.
			const QVector<TileGroupItem> topRow = {primaries[0]};
			const QVector<TileGroupItem> bottomRow = primaries.mid(1);
			int botMinH = 0;
			for (const auto& p : bottomRow) { botMinH = std::max(botMinH, p.effectiveMin.height()); }
			QVector<int> rowHeights;
			if (!distributeAxis(primaryRegion.height(),
					{primaries[0].effectiveMin.height(), botMinH},
					{1.15, 0.95},
					rowHeights))
			{
				feasible = false;
			}
			const QRect topRect(primaryRegion.x(), primaryRegion.y(), primaryRegion.width(), rowHeights[0]);
			const QRect botRect(primaryRegion.x(), primaryRegion.y() + rowHeights[0], primaryRegion.width(), rowHeights[1]);
			if (!stackHorizontally(topRect, topRow, result.placements)) { feasible = false; }
			if (!stackHorizontally(botRect, bottomRow, result.placements)) { feasible = false; }
		}
	}

	// 4. Place mixer(s) across the wide bottom console strip.
	if (hasMixers)
	{
		if (!stackHorizontally(mixerRegion, mixers, result.placements))
		{
			feasible = false;
		}
	}

	// 5. Pack utility side panels cleanly inside the right column.
	if (hasSides)
	{
		if (!stackVertically(sideRegion, sides, result.placements))
		{
			feasible = false;
		}
	}

	// Verify final non-overlap and minimum-size compliance across all placed rectangles.
	for (int i = 0; i < result.placements.size(); ++i)
	{
		const auto& pa = result.placements[i];
		for (int j = i + 1; j < result.placements.size(); ++j)
		{
			if (pa.geometry.intersects(result.placements[j].geometry))
			{
				feasible = false;
			}
		}
	}

	result.feasible = feasible;
	if (!feasible)
	{
		result.feedbackMessage = QStringLiteral(
			"Not all %1 open windows fit at their minimum sizes inside %2x%3 without shrinking below minimum.")
			.arg(attachedCount).arg(vpW).arg(vpH);
	}
	else if (detachedCount > 0)
	{
		result.feedbackMessage = QStringLiteral(
			"Tiled %1 attached window(s); %2 detached window(s) left in place.")
			.arg(attachedCount).arg(detachedCount);
	}

	return result;
}

} // namespace mxm
