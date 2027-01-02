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
#include <limits>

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

double finiteOrZero(double value)
{
	return std::isfinite(value) ? value : 0.0;
}

double clamp01(double value)
{
	return std::clamp(finiteOrZero(value), 0.0, 1.0);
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
	case WorkspaceWindowRole::PianoRoll:        return 1.25;
	case WorkspaceWindowRole::AutomationEditor: return 0.95;
	case WorkspaceWindowRole::PatternEditor:    return 0.90;
	case WorkspaceWindowRole::Mixer:            return 0.80;
	case WorkspaceWindowRole::ControllerRack:   return 0.65;
	case WorkspaceWindowRole::ProjectNotes:     return 0.55;
	case WorkspaceWindowRole::Microtuner:       return 0.55;
	case WorkspaceWindowRole::Auxiliary:        return 0.50;
	}
	return 0.50;
}

double preferredAspectRatio(WorkspaceWindowRole role)
{
	switch (role)
	{
	case WorkspaceWindowRole::SongEditor:       return 2.40;
	case WorkspaceWindowRole::PianoRoll:        return 2.10;
	case WorkspaceWindowRole::AutomationEditor: return 2.30;
	case WorkspaceWindowRole::Mixer:            return 3.20;
	case WorkspaceWindowRole::PatternEditor:    return 1.40;
	case WorkspaceWindowRole::ControllerRack:   return 1.10;
	case WorkspaceWindowRole::ProjectNotes:     return 1.20;
	case WorkspaceWindowRole::Microtuner:       return 1.20;
	case WorkspaceWindowRole::Auxiliary:        return 1.25;
	}
	return 1.25;
}

double aspectDistortion(const QRect& rect, double preferred)
{
	if (rect.width() <= 0 || rect.height() <= 0 || preferred <= 0.0)
	{
		return 1e6;
	}
	const double actual = static_cast<double>(rect.width()) / static_cast<double>(rect.height());
	const double diff = std::log(actual / preferred);
	return diff * diff;
}

bool isWideEditor(WorkspaceWindowRole role)
{
	return role == WorkspaceWindowRole::SongEditor
		|| role == WorkspaceWindowRole::PianoRoll
		|| role == WorkspaceWindowRole::AutomationEditor;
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

double computeTotalDistortion(const QVector<TileGroupItem>& items,
	const QVector<WorkspaceTiler::TilePlacement>& placements)
{
	double total = 0.0;
	for (int i = 0; i < placements.size(); ++i)
	{
		double pref = 1.25;
		for (const auto& item : items)
		{
			if (item.spec->id == placements[i].id)
			{
				pref = preferredAspectRatio(item.spec->role);
				break;
			}
		}
		total += aspectDistortion(placements[i].geometry, pref);
	}
	return total;
}

//! Packs items into a column-balanced grid inside `region`, testing column counts
//! in [minCols, maxCols] and selecting the feasible layout with minimum total
//! aspect-ratio distortion (or minimum distortion overall if none is feasible).
bool packPanelsIntoGrid(const QRect& region,
	const QVector<TileGroupItem>& items,
	int minCols,
	int maxCols,
	QVector<WorkspaceTiler::TilePlacement>& outPlacements)
{
	if (items.isEmpty()) { return true; }
	const int itemCount = static_cast<int>(items.size());
	const int lo = std::clamp(minCols, 1, itemCount);
	const int hi = std::clamp(maxCols, lo, itemCount);

	bool haveBest = false;
	bool bestFeasible = false;
	double bestScore = std::numeric_limits<double>::max();
	QVector<WorkspaceTiler::TilePlacement> bestPlacements;

	for (int cols = lo; cols <= hi; ++cols)
	{
		QVector<QVector<TileGroupItem>> columns(cols);
		const int base = items.size() / cols;
		const int rem = items.size() % cols;
		int idx = 0;
		for (int c = 0; c < cols; ++c)
		{
			const int count = base + (c < rem ? 1 : 0);
			for (int r = 0; r < count; ++r)
			{
				columns[c].append(items[idx++]);
			}
		}

		QVector<int> minColWidths(cols, 0);
		QVector<double> colWeights(cols, 1.0);
		for (int c = 0; c < cols; ++c)
		{
			for (const auto& item : columns[c])
			{
				minColWidths[c] = std::max(minColWidths[c], item.effectiveMin.width());
			}
		}

		QVector<int> colWidths;
		bool colFeasible = distributeAxis(region.width(), minColWidths, colWeights, colWidths);

		QVector<WorkspaceTiler::TilePlacement> candidate;
		candidate.reserve(items.size());
		int x = region.x();
		for (int c = 0; c < cols; ++c)
		{
			const QRect colRect(x, region.y(), colWidths[c], region.height());
			if (!stackVertically(colRect, columns[c], candidate))
			{
				colFeasible = false;
			}
			x += colWidths[c];
		}

		const double score = computeTotalDistortion(items, candidate);
		const bool better = !haveBest
			|| (colFeasible && !bestFeasible)
			|| (colFeasible == bestFeasible && score < bestScore);
		if (better)
		{
			haveBest = true;
			bestFeasible = colFeasible;
			bestScore = score;
			bestPlacements = candidate;
		}
	}

	outPlacements.append(bestPlacements);
	return bestFeasible;
}

int snapEdgeToTargets(int currentEdge,
	int anchoredOpposite,
	bool isStartEdge,
	const QVector<int>& targets,
	int threshold,
	int minSpan,
	int maxSpan)
{
	int bestEdge = currentEdge;
	int bestDist = threshold + 1;

	for (int target : targets)
	{
		const int dist = std::abs(target - currentEdge);
		if (dist > threshold || dist >= bestDist)
		{
			continue;
		}
		const int newSpan = isStartEdge
			? (anchoredOpposite - target)
			: (target - anchoredOpposite);
		if (newSpan < minSpan || newSpan > maxSpan)
		{
			continue;
		}
		bestDist = dist;
		bestEdge = target;
	}

	return bestEdge;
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
		&& detachedX == other.detachedX
		&& detachedY == other.detachedY
		&& detachedWidth == other.detachedWidth
		&& detachedHeight == other.detachedHeight
		&& refWidth == other.refWidth
		&& refHeight == other.refHeight
		&& zOrder == other.zOrder;
}

// --- WorkspaceLayoutSnapshot ---

bool WorkspaceLayoutSnapshot::hasVisibleWindow() const
{
	for (const auto& entry : windows)
	{
		if (entry.visible) { return true; }
	}
	return false;
}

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
		if (win.detached)
		{
			el.setAttribute(QStringLiteral("rx"), QString::number(finiteOrZero(win.relX), 'f', 6));
			el.setAttribute(QStringLiteral("ry"), QString::number(finiteOrZero(win.relY), 'f', 6));
			el.setAttribute(QStringLiteral("rw"), QString::number(finiteOrZero(win.relWidth), 'f', 6));
			el.setAttribute(QStringLiteral("rh"), QString::number(finiteOrZero(win.relHeight), 'f', 6));
			if (win.hasDetachedGeometry())
			{
				el.setAttribute(QStringLiteral("dx"), win.detachedX);
				el.setAttribute(QStringLiteral("dy"), win.detachedY);
				el.setAttribute(QStringLiteral("dw"), win.detachedWidth);
				el.setAttribute(QStringLiteral("dh"), win.detachedHeight);
			}
		}
		else
		{
			el.setAttribute(QStringLiteral("rx"), QString::number(clamp01(win.relX), 'f', 6));
			el.setAttribute(QStringLiteral("ry"), QString::number(clamp01(win.relY), 'f', 6));
			el.setAttribute(QStringLiteral("rw"), QString::number(std::clamp(finiteOrZero(win.relWidth), 0.0, 1.0), 'f', 6));
			el.setAttribute(QStringLiteral("rh"), QString::number(std::clamp(finiteOrZero(win.relHeight), 0.0, 1.0), 'f', 6));
		}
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
		const double relX = el.attribute(QStringLiteral("rx"), QStringLiteral("0")).toDouble();
		const double relY = el.attribute(QStringLiteral("ry"), QStringLiteral("0")).toDouble();
		const double relWidth = el.attribute(QStringLiteral("rw"), QStringLiteral("0.5")).toDouble();
		const double relHeight = el.attribute(QStringLiteral("rh"), QStringLiteral("0.5")).toDouble();
		if (entry.detached)
		{
			entry.relX = finiteOrZero(relX);
			entry.relY = finiteOrZero(relY);
			entry.relWidth = finiteOrZero(relWidth);
			entry.relHeight = finiteOrZero(relHeight);
			entry.detachedX = el.attribute(QStringLiteral("dx"), QStringLiteral("0")).toInt();
			entry.detachedY = el.attribute(QStringLiteral("dy"), QStringLiteral("0")).toInt();
			entry.detachedWidth = el.attribute(QStringLiteral("dw"), QStringLiteral("0")).toInt();
			entry.detachedHeight = el.attribute(QStringLiteral("dh"), QStringLiteral("0")).toInt();
		}
		else
		{
			entry.relX = clamp01(relX);
			entry.relY = clamp01(relY);
			entry.relWidth = std::clamp(finiteOrZero(relWidth), 0.0, 1.0);
			entry.relHeight = std::clamp(finiteOrZero(relHeight), 0.0, 1.0);
		}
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
		if (win.detached)
		{
			obj.insert(QStringLiteral("relX"), finiteOrZero(win.relX));
			obj.insert(QStringLiteral("relY"), finiteOrZero(win.relY));
			obj.insert(QStringLiteral("relWidth"), finiteOrZero(win.relWidth));
			obj.insert(QStringLiteral("relHeight"), finiteOrZero(win.relHeight));
			if (win.hasDetachedGeometry())
			{
				obj.insert(QStringLiteral("detachedX"), win.detachedX);
				obj.insert(QStringLiteral("detachedY"), win.detachedY);
				obj.insert(QStringLiteral("detachedWidth"), win.detachedWidth);
				obj.insert(QStringLiteral("detachedHeight"), win.detachedHeight);
			}
		}
		else
		{
			obj.insert(QStringLiteral("relX"), clamp01(win.relX));
			obj.insert(QStringLiteral("relY"), clamp01(win.relY));
			obj.insert(QStringLiteral("relWidth"), std::clamp(finiteOrZero(win.relWidth), 0.0, 1.0));
			obj.insert(QStringLiteral("relHeight"), std::clamp(finiteOrZero(win.relHeight), 0.0, 1.0));
		}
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
		const double relX = w.value(QStringLiteral("relX")).toDouble(0.0);
		const double relY = w.value(QStringLiteral("relY")).toDouble(0.0);
		const double relWidth = w.value(QStringLiteral("relWidth")).toDouble(0.5);
		const double relHeight = w.value(QStringLiteral("relHeight")).toDouble(0.5);
		if (entry.detached)
		{
			entry.relX = finiteOrZero(relX);
			entry.relY = finiteOrZero(relY);
			entry.relWidth = finiteOrZero(relWidth);
			entry.relHeight = finiteOrZero(relHeight);
			entry.detachedX = w.value(QStringLiteral("detachedX")).toInt(0);
			entry.detachedY = w.value(QStringLiteral("detachedY")).toInt(0);
			entry.detachedWidth = w.value(QStringLiteral("detachedWidth")).toInt(0);
			entry.detachedHeight = w.value(QStringLiteral("detachedHeight")).toInt(0);
		}
		else
		{
			entry.relX = clamp01(relX);
			entry.relY = clamp01(relY);
			entry.relWidth = std::clamp(finiteOrZero(relWidth), 0.0, 1.0);
			entry.relHeight = std::clamp(finiteOrZero(relHeight), 0.0, 1.0);
		}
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
	const int detachedMinW = std::max(kMinReachableWidth, minSize.width());
	const int detachedMinH = std::max(kMinReachableHeight, minSize.height());

	if (entry.detached)
	{
		if (entry.hasDetachedGeometry())
		{
			return QRect(entry.detachedX, entry.detachedY,
				std::max(detachedMinW, entry.detachedWidth),
				std::max(detachedMinH, entry.detachedHeight));
		}

		// Legacy detached snapshots stored only normalized geometry. Interpret it
		// relative to the workspace origin without pulling it back inside the viewport.
		const double rw = entry.relWidth > 0.0 ? finiteOrZero(entry.relWidth) : 0.5;
		const double rh = entry.relHeight > 0.0 ? finiteOrZero(entry.relHeight) : 0.5;
		const int targetW = std::max(detachedMinW, static_cast<int>(std::round(rw * vpW)));
		const int targetH = std::max(detachedMinH, static_cast<int>(std::round(rh * vpH)));
		const int targetX = static_cast<int>(std::round(finiteOrZero(entry.relX) * vpW));
		const int targetY = static_cast<int>(std::round(finiteOrZero(entry.relY) * vpH));
		return QRect(targetX, targetY, targetW, targetH);
	}

	const int minW = std::min(vpW, detachedMinW);
	const int minH = std::min(vpH, detachedMinH);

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

	entry.refWidth = safeW;
	entry.refHeight = safeH;

	if (entry.detached)
	{
		entry.detachedX = geometry.x();
		entry.detachedY = geometry.y();
		entry.detachedWidth = safeW;
		entry.detachedHeight = safeH;
		// Normalized mirrors keep legacy readers working; detached consumers use
		// the unclamped pixel geometry above.
		entry.relX = finiteOrZero(static_cast<double>(geometry.x()) / static_cast<double>(vpW));
		entry.relY = finiteOrZero(static_cast<double>(geometry.y()) / static_cast<double>(vpH));
		entry.relWidth = finiteOrZero(static_cast<double>(safeW) / static_cast<double>(vpW));
		entry.relHeight = finiteOrZero(static_cast<double>(safeH) / static_cast<double>(vpH));
		return;
	}

	entry.detachedX = 0;
	entry.detachedY = 0;
	entry.detachedWidth = 0;
	entry.detachedHeight = 0;
	entry.relX = clamp01(static_cast<double>(geometry.x()) / static_cast<double>(vpW));
	entry.relY = clamp01(static_cast<double>(geometry.y()) / static_cast<double>(vpH));
	entry.relWidth = std::clamp(static_cast<double>(safeW) / static_cast<double>(vpW), 0.0, 1.0);
	entry.relHeight = std::clamp(static_cast<double>(safeH) / static_cast<double>(vpH), 0.0, 1.0);
}

QRect WorkspaceLayoutSnapshot::globalRectToViewport(const QRect& globalRect,
	const QPoint& viewportGlobalOrigin)
{
	return QRect(globalRect.topLeft() - viewportGlobalOrigin, globalRect.size());
}

QRect WorkspaceLayoutSnapshot::viewportRectToGlobal(const QRect& viewportRect,
	const QPoint& viewportGlobalOrigin)
{
	return QRect(viewportRect.topLeft() + viewportGlobalOrigin, viewportRect.size());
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

	QVector<TileGroupItem> wides;
	QVector<TileGroupItem> mixers;
	QVector<TileGroupItem> panels;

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
		else if (isWideEditor(spec.role))
		{
			wides.append(item);
		}
		else
		{
			panels.append(item);
		}
	}

	// Deterministic ordering within each tier by priority descending, then ID ascending.
	auto deterministicLess = [](const TileGroupItem& a, const TileGroupItem& b) {
		const int pa = rolePriority(a.spec->role);
		const int pb = rolePriority(b.spec->role);
		if (pa != pb) { return pa > pb; }
		return a.spec->id < b.spec->id;
	};
	std::sort(wides.begin(), wides.end(), deterministicLess);
	std::sort(mixers.begin(), mixers.end(), deterministicLess);
	std::sort(panels.begin(), panels.end(), deterministicLess);

	const int attachedCount = wides.size() + mixers.size() + panels.size();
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
		const TileGroupItem& only = !wides.isEmpty() ? wides.first()
			: (!mixers.isEmpty() ? mixers.first() : panels.first());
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
	const bool hasWides = !wides.isEmpty();
	const bool hasMixers = !mixers.isEmpty();
	const bool hasPanels = !panels.isEmpty();

	// 1. Reserve right-hand side column for compact/square panels when wide editors or Mixer are open.
	//    Width is bounded by both a sensible fraction (22-30%) and a 460 px cap so ultrawide
	//    monitors give extra horizontal room to timeline editors instead of over-stretching panels.
	QRect mainRegion(0, 0, vpW, vpH);
	QRect sideRegion;
	if (hasPanels && (hasWides || hasMixers))
	{
		int minMainW = 0;
		for (const auto& w : wides) { minMainW = std::max(minMainW, w.effectiveMin.width()); }
		for (const auto& m : mixers) { minMainW = std::max(minMainW, m.effectiveMin.width()); }

		int minSideW = 0;
		for (const auto& p : panels) { minSideW = std::max(minSideW, p.effectiveMin.width()); }

		const double sideFraction = std::clamp(0.24 + 0.02 * (panels.size() - 1), 0.22, 0.30);
		if (minMainW + minSideW > vpW)
		{
			QVector<int> widths;
			distributeAxis(vpW, {minMainW, minSideW}, {1.0 - sideFraction, sideFraction}, widths);
			mainRegion = QRect(0, 0, widths[0], vpH);
			sideRegion = QRect(widths[0], 0, widths[1], vpH);
			feasible = false;
		}
		else
		{
			const int targetSideW = std::max(minSideW, std::min(460, static_cast<int>(std::floor(vpW * sideFraction))));
			const int sideW = std::min(targetSideW, vpW - minMainW);
			const int mainW = vpW - sideW;
			mainRegion = QRect(0, 0, mainW, vpH);
			sideRegion = QRect(mainW, 0, sideW, vpH);
		}
	}
	else if (hasPanels)
	{
		// Only square/compact panels are open: pick the grid column count that minimizes distortion.
		if (!packPanelsIntoGrid(mainRegion, panels, 1, panels.size(), result.placements))
		{
			feasible = false;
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

	// 2. Partition mainRegion vertically into wide timeline editors (top) and compact Mixer strip (bottom).
	QRect wideRegion = mainRegion;
	QRect mixerRegion;
	if (hasWides && hasMixers)
	{
		int minWideH = 0;
		if (wides.size() == 1)
		{
			minWideH = wides[0].effectiveMin.height();
		}
		else if (wides.size() == 2)
		{
			constexpr double kUltrawideSplitRatio = 2.6;
			const int sumMinW = wides[0].effectiveMin.width() + wides[1].effectiveMin.width();
			const int sideBySideMinH = std::max(wides[0].effectiveMin.height(), wides[1].effectiveMin.height());
			const int stackedMinH = wides[0].effectiveMin.height() + wides[1].effectiveMin.height();
			int minMixerHForCheck = 0;
			for (const auto& m : mixers) { minMixerHForCheck = std::max(minMixerHForCheck, m.effectiveMin.height()); }
			const int preferredMixerH = std::max(minMixerHForCheck, std::clamp(static_cast<int>(vpH * 0.30), 240, 320));
			const int cappedMixerH = std::min(preferredMixerH, static_cast<int>(std::floor(vpH * 0.27)));
			const int targetMixerH = std::max(minMixerHForCheck, cappedMixerH);
			const int estWideH = (sideBySideMinH + minMixerHForCheck > mainRegion.height())
				? static_cast<int>(std::round(mainRegion.height() * 0.72))
				: (mainRegion.height() - std::min(targetMixerH, mainRegion.height() - sideBySideMinH));
			const bool canSideBySide = (mainRegion.width() >= sumMinW)
				&& (mainRegion.width() >= static_cast<int>(std::ceil(estWideH * kUltrawideSplitRatio)));
			minWideH = canSideBySide ? sideBySideMinH : stackedMinH;
		}
		else
		{
			int botMinH = 0;
			for (int i = 1; i < wides.size(); ++i)
			{
				botMinH = std::max(botMinH, wides[i].effectiveMin.height());
			}
			minWideH = wides[0].effectiveMin.height() + botMinH;
		}

		int minMixerH = 0;
		for (const auto& m : mixers) { minMixerH = std::max(minMixerH, m.effectiveMin.height()); }

		if (minWideH + minMixerH > mainRegion.height())
		{
			QVector<int> heights;
			distributeAxis(mainRegion.height(), {minWideH, minMixerH}, {0.72, 0.28}, heights);
			wideRegion = QRect(mainRegion.x(), mainRegion.y(), mainRegion.width(), heights[0]);
			mixerRegion = QRect(mainRegion.x(), mainRegion.y() + heights[0], mainRegion.width(), heights[1]);
			feasible = false;
		}
		else
		{
			// Cap Mixer height so wide timeline editors retain the majority of vertical space.
			const int preferredMixerH = std::max(minMixerH, std::clamp(static_cast<int>(vpH * 0.30), 240, 320));
			const double maxMixerFraction = (wides.size() == 1) ? 0.33 : 0.27;
			const int cappedMixerH = std::min(preferredMixerH, static_cast<int>(std::floor(vpH * maxMixerFraction)));
			const int targetMixerH = std::max(minMixerH, cappedMixerH);
			const int mixerH = std::min(targetMixerH, mainRegion.height() - minWideH);
			const int wideH = mainRegion.height() - mixerH;
			wideRegion = QRect(mainRegion.x(), mainRegion.y(), mainRegion.width(), wideH);
			mixerRegion = QRect(mainRegion.x(), mainRegion.y() + wideH, mainRegion.width(), mixerH);
		}
	}
	else if (hasMixers)
	{
		mixerRegion = mainRegion;
	}

	// 3. Place wide timeline editors inside wideRegion.
	if (hasWides)
	{
		if (wides.size() == 1)
		{
			const auto& w = wides.first();
			result.placements.append({w.spec->id, wideRegion});
			if (wideRegion.width() < w.effectiveMin.width() || wideRegion.height() < w.effectiveMin.height())
			{
				feasible = false;
			}
		}
		else if (wides.size() == 2)
		{
			// Stack vertically by default so both preserve full timeline width; only split
			// side-by-side when the available region is ultrawide (>= 2.6:1) and meets min widths.
			constexpr double kUltrawideSplitRatio = 2.6;
			const int sumMinW = wides[0].effectiveMin.width() + wides[1].effectiveMin.width();
			if (wideRegion.width() >= sumMinW
				&& wideRegion.width() >= static_cast<int>(std::ceil(wideRegion.height() * kUltrawideSplitRatio)))
			{
				if (!stackHorizontally(wideRegion, wides, result.placements)) { feasible = false; }
			}
			else
			{
				if (!stackVertically(wideRegion, wides, result.placements)) { feasible = false; }
			}
		}
		else
		{
			// Highest-priority editor gets a full-width top band; remaining share bottom band.
			const QVector<TileGroupItem> topRow = {wides[0]};
			const QVector<TileGroupItem> bottomRow = wides.mid(1);
			int botMinH = 0;
			for (const auto& w : bottomRow) { botMinH = std::max(botMinH, w.effectiveMin.height()); }
			QVector<int> rowHeights;
			if (!distributeAxis(wideRegion.height(),
					{wides[0].effectiveMin.height(), botMinH},
					{wides[0].weight, 1.0},
					rowHeights))
			{
				feasible = false;
			}
			const QRect topRect(wideRegion.x(), wideRegion.y(), wideRegion.width(), rowHeights[0]);
			const QRect botRect(wideRegion.x(), wideRegion.y() + rowHeights[0], wideRegion.width(), rowHeights[1]);
			if (!stackHorizontally(topRect, topRow, result.placements)) { feasible = false; }

			QVector<TilePlacement> horizCand;
			QVector<TilePlacement> vertCand;
			const bool horizOk = stackHorizontally(botRect, bottomRow, horizCand);
			const bool vertOk = stackVertically(botRect, bottomRow, vertCand);
			const double horizScore = computeTotalDistortion(bottomRow, horizCand);
			const double vertScore = computeTotalDistortion(bottomRow, vertCand);
			const bool pickHoriz = (horizOk && !vertOk) || (horizOk == vertOk && horizScore <= vertScore);
			result.placements.append(pickHoriz ? horizCand : vertCand);
			if (!(pickHoriz ? horizOk : vertOk)) { feasible = false; }
		}
	}

	// 4. Place mixer(s) across the bottom console strip.
	if (hasMixers)
	{
		if (!stackHorizontally(mixerRegion, mixers, result.placements))
		{
			feasible = false;
		}
	}

	// 5. Pack square/compact panels inside the right-hand column (1 or 2 columns minimizing distortion).
	if (hasPanels)
	{
		const int maxSideCols = (panels.size() >= 3) ? 2 : 1;
		if (!packPanelsIntoGrid(sideRegion, panels, 1, maxSideCols, result.placements))
		{
			feasible = false;
		}
	}

	// Verify final non-overlap across all placed rectangles.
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

QRect WorkspaceTiler::snapResizeRect(
	const QRect& proposedRect,
	const QSize& viewportSize,
	const QVector<QRect>& siblingRects,
	const QSize& minSize,
	const QSize& maxSize,
	const ResizeSnapOptions& options)
{
	const int threshold = std::max(0, options.snapThresholdPx);
	if (threshold == 0 || (!options.snapLeft && !options.snapRight && !options.snapTop && !options.snapBottom))
	{
		return proposedRect;
	}

	QVector<int> xTargets;
	QVector<int> yTargets;
	xTargets.reserve(2 + siblingRects.size() * 2);
	yTargets.reserve(2 + siblingRects.size() * 2);

	xTargets.append(0);
	xTargets.append(std::max(0, viewportSize.width()));
	yTargets.append(0);
	yTargets.append(std::max(0, viewportSize.height()));

	for (const QRect& sib : siblingRects)
	{
		xTargets.append(sib.x());
		xTargets.append(sib.x() + sib.width());
		yTargets.append(sib.y());
		yTargets.append(sib.y() + sib.height());
	}

	const int minW = std::max(1, minSize.width());
	const int minH = std::max(1, minSize.height());
	const int maxW = maxSize.width() > 0 ? std::max(minW, maxSize.width()) : std::numeric_limits<int>::max();
	const int maxH = maxSize.height() > 0 ? std::max(minH, maxSize.height()) : std::numeric_limits<int>::max();

	int left = proposedRect.x();
	int right = proposedRect.x() + proposedRect.width();
	int top = proposedRect.y();
	int bottom = proposedRect.y() + proposedRect.height();

	if (options.snapLeft)
	{
		left = snapEdgeToTargets(left, right, true, xTargets, threshold, minW, maxW);
	}
	if (options.snapRight)
	{
		right = snapEdgeToTargets(right, left, false, xTargets, threshold, minW, maxW);
	}
	if (options.snapTop)
	{
		top = snapEdgeToTargets(top, bottom, true, yTargets, threshold, minH, maxH);
	}
	if (options.snapBottom)
	{
		bottom = snapEdgeToTargets(bottom, top, false, yTargets, threshold, minH, maxH);
	}

	return QRect(left, top, right - left, bottom - top);
}

} // namespace mxm
