/*
 * PluginParameterPanel.cpp - Unified embedded parameter grid for bridge plugins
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

#include "PluginParameterPanel.h"

#include <algorithm>
#include <cmath>
#include <utility>
#include <vector>

#include <QComboBox>
#include <QFontMetrics>
#include <QHash>
#include <QHBoxLayout>
#include <QLabel>
#include <QLayoutItem>
#include <QLineEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTimer>
#include <QVBoxLayout>

#include "AutomatableModel.h"
#include "ComboBox.h"
#include "ComboBoxModel.h"
#include "ControlLayout.h"
#include "FontHelper.h"
#include "Knob.h"
#include "LcdSpinBox.h"
#include "LedCheckBox.h"
#include "MxmPluginBridge.h"
#include "MxmPluginEditor.h"
#include "NeoMultiSwitch.h"
#include "NeoSlider.h"
#include "UiTheme.h"

namespace mxm::gui
{

namespace
{
constexpr int MaxLabelWidthPx = 140;

QString normalizeGroupPath(const QString& raw)
{
	QStringList cleaned;
	for (QString segment : raw.split(QLatin1Char('/'), Qt::SkipEmptyParts))
	{
		segment = segment.trimmed();
		const bool isRoot = cleaned.isEmpty()
			&& segment.compare(QStringLiteral("Root"), Qt::CaseInsensitive) == 0;
		const bool duplicate = !cleaned.isEmpty()
			&& cleaned.last().compare(segment, Qt::CaseInsensitive) == 0;
		if (!segment.isEmpty() && !isRoot && !duplicate) { cleaned.append(segment); }
	}
	return cleaned.join(QStringLiteral(" / "));
}

bool isGenericGroupName(const QString& group)
{
	if (group.isEmpty()) { return true; }
	static const QStringList generic = QStringLiteral(
		"general parameters params controls control main misc root")
		.split(QLatin1Char(' '));
	return generic.contains(group.trimmed().toLower());
}

QStringList lowercaseWords(const QString& text)
{
	QStringList words;
	QString current;
	for (const QChar ch : text)
	{
		if (ch.isLetterOrNumber()) { current += ch.toLower(); }
		else if (!current.isEmpty()) { words.append(current); current.clear(); }
	}
	if (!current.isEmpty()) { words.append(current); }
	return words;
}

QStringList displayTokens(const QString& text)
{
	return text.simplified().split(QLatin1Char(' '), Qt::SkipEmptyParts);
}

bool isIntegerToken(const QString& token)
{
	bool ok = false;
	token.toInt(&ok);
	return ok;
}

bool stripLeadingTokens(QStringList& tokens, const QStringList& prefix)
{
	if (prefix.isEmpty() || prefix.size() >= tokens.size()) { return false; }
	for (int i = 0; i < prefix.size(); ++i)
		if (tokens.at(i).compare(prefix.at(i), Qt::CaseInsensitive) != 0) { return false; }
	tokens = tokens.mid(prefix.size());
	return true;
}

QString shortDisplayLabel(const QString& name, const QString& familyPrefix,
	const QString& groupPath, const QStringList& commonPrefix, const QString& topGroup)
{
	QStringList tokens = displayTokens(name);
	if (tokens.isEmpty()) { return name; }
	const QStringList groupSegments =
		groupPath.split(QStringLiteral(" / "), Qt::SkipEmptyParts);
	const QStringList topTokens = displayTokens(
		topGroup.split(QStringLiteral(" / "), Qt::SkipEmptyParts).value(0));
	const bool stripped =
		(!familyPrefix.isEmpty()
			&& stripLeadingTokens(tokens, displayTokens(familyPrefix)))
		|| (!groupSegments.isEmpty()
			&& stripLeadingTokens(tokens, displayTokens(groupSegments.last())))
		|| (!commonPrefix.isEmpty() && stripLeadingTokens(tokens, commonPrefix))
		|| (!topTokens.isEmpty() && topTokens.front().size() <= 2
			&& stripLeadingTokens(tokens, {topTokens.front()}));
	// Keep meaningful prefixes such as "Slot 1" instead of showing
	// a bare number when a plugin exposes numbered generic slots.
	if (stripped && tokens.size() == 1 && isIntegerToken(tokens.front()))
	{
		return name;
	}
	if (tokens.size() >= 2 && isIntegerToken(tokens.front()))
	{
		tokens.append(tokens.takeFirst());
	}
	const QString label = tokens.join(QLatin1Char(' '));
	return label.isEmpty() ? name : label;
}

using TokenTable = QHash<QString, QString>;

TokenTable tokenTable(std::initializer_list<std::pair<const char*, const char*>> entries)
{
	TokenTable table;
	table.reserve(static_cast<int>(entries.size()));
	for (const auto& [key, value] : entries)
		table.insert(QString::fromLatin1(key), QString::fromLatin1(value));
	return table;
}

// Rewrites space-separated display tokens through a lookup table. Keys with
// spaces are lowercase phrase runs ("amp eg"); a "%1" in a phrase value expands
// to the matched token's original text. Longer phrases win, contextual words
// override the shared table, and unmapped tokens are copied verbatim.
QStringList humanizeTokens(const QStringList& tokens, const TokenTable& table,
	int maxPhraseTokens, const TokenTable* contextual = nullptr)
{
	const int tokenCount = static_cast<int>(tokens.size());
	QStringList lower;
	for (const QString& token : tokens) { lower.append(token.toLower()); }
	QStringList result;
	result.reserve(tokens.size() + 2);
	for (int i = 0; i < tokenCount;)
	{
		int consumed = 0;
		for (int length = std::min(maxPhraseTokens, tokenCount - i);
			length >= 2; --length)
		{
			const auto it = table.constFind(lower.mid(i, length).join(QLatin1Char(' ')));
			if (it == table.cend()) { continue; }
			result.append(it->contains(QLatin1String("%1")) ? it->arg(tokens.at(i)) : *it);
			consumed = length;
			break;
		}
		if (consumed > 0) { i += consumed; continue; }
		const QString& key = lower.at(i);
		QString replacement = contextual ? contextual->value(key) : QString();
		if (replacement.isEmpty()) { replacement = table.value(key, tokens.at(i)); }
		result.append(replacement);
		++i;
	}
	return result;
}

QString humanizeSectionLabel(const QString& label)
{
	static const TokenTable table = tokenTable({
		{"amp eg", "Amplitude Envelope"}, {"filter eg", "Filter Envelope"},
		{"osc", "Oscillator"}, {"lfos", "Low-Frequency Oscillators"},
		{"lfo", "Low-Frequency Oscillator"}, {"feg", "Filter Envelope"},
		{"eg", "Envelope"}, {"amp", "Amplitude"},
		{"fx", "Effects"}, {"param", "Parameter"}, {"mod", "Modulation"}
	});
	const QString result = humanizeTokens(displayTokens(label), table, 2)
		.join(QLatin1Char(' '));
	return result.isEmpty() ? label : result;
}

QString humanizeGroupPath(const QString& path)
{
	QStringList segments;
	for (QString segment : path.split(QStringLiteral(" / "), Qt::SkipEmptyParts))
	{
		segment = segment.trimmed();
		if (!segment.isEmpty()) { segments.append(humanizeSectionLabel(segment)); }
	}
	return segments.join(QStringLiteral(" / "));
}

bool containsAnyWord(const QStringList& words,
	std::initializer_list<const char*> candidates)
{
	return std::any_of(candidates.begin(), candidates.end(),
		[&](const char* word) { return words.contains(QString::fromLatin1(word)); });
}

QString humanizeControlLabel(const QString& label, const QString& fullName,
	const QString& groupPath, const QString& topGroup)
{
	const QStringList tokens = displayTokens(label);
	if (tokens.isEmpty()) { return label; }

	if (tokens.front().size() > 2
		&& tokens.front().front() == QLatin1Char('M')
		&& tokens.front().back() == QLatin1Char(':'))
	{
		bool ok = false;
		const int number = tokens.front().mid(1, tokens.front().size() - 2).toInt(&ok);
		if (ok)
		{
			const QString rest = tokens.mid(1).join(QLatin1Char(' '));
			if (rest.isEmpty() || rest == QStringLiteral("-"))
			{
				return QStringLiteral("Macro %1").arg(number);
			}
			return QStringLiteral("Macro %1: %2").arg(number).arg(rest);
		}
	}

	const QStringList contextWords = lowercaseWords(
		fullName + QLatin1Char(' ') + groupPath + QLatin1Char(' ') + topGroup);
	const bool filterContext = containsAnyWord(contextWords,
		{"filter", "filters", "cutoff", "resonance"});
	const bool oscillatorContext = containsAnyWord(contextWords,
		{"osc", "oscillator", "oscillators", "waveshape"});
	const bool lfoContext = containsAnyWord(contextWords,
		{"lfo", "lfos", "modulator", "modulation"});
	const bool effectContext = containsAnyWord(contextWords,
		{"fx", "effect", "effects"});
	const bool envelopeContext = containsAnyWord(contextWords,
		{"eg", "envelope", "envelopes"});
	const bool globalContext = containsAnyWord(contextWords, {"global", "master"});

	static const TokenTable table = tokenTable({
		{"feg mod amount", "Filter Envelope Amount"}, {"fx chain bypass", "Effects Chain Bypass"},
		{"amp eg", "Amplitude Envelope"}, {"filter eg", "Filter Envelope"},
		{"midi cc", "MIDI Control Change"}, {"attack shape", "%1 Curve"},
		{"decay shape", "%1 Curve"}, {"release shape", "%1 Curve"},
		{"unison detune", "Unison Detuning"}, {"sub mix", "Sub Oscillator Mix"},
		{"fx type", "Effect Type"}, {"fx disable", "Disable Effects"},
		{"global volume", "Master Volume"}, {"send fx", "Send Effects"},
		{"fm routing", "Frequency Modulation Routing"}, {"fm depth", "Frequency Modulation Depth"},
		{"param", "Parameter"}, {"params", "Parameters"},
		{"osc", "Oscillator"}, {"lfos", "Low Frequency Oscillators"},
		{"lfo", "Low Frequency Oscillator"}, {"feg", "Filter Envelope"},
		{"eg", "Envelope"}, {"env", "Envelope"}, {"mod", "Modulation"},
		{"fx", "Effects"}, {"freq", "Frequency"}, {"vol", "Volume"},
		{"eq", "Equalizer"}, {"sync", "Synchronization"},
		{"keytrack", "Keyboard Tracking"}, {"unipolar", "Positive Only"},
		{"deform", "Wave Shape"}, {"highpass", "High-Pass Filter"},
		{"lowpass", "Low-Pass Filter"}, {"bandpass", "Band-Pass Filter"},
		{"hpf", "High-Pass Filter"}, {"lpf", "Low-Pass Filter"},
		{"bpf", "Band-Pass Filter"}, {"detune", "Detuning"},
		{"cutoff", "Cutoff Frequency"}, {"amp", "Amplitude"},
		{"fm", "Frequency Modulation"}, {"pan", "Stereo Panning"}
	});

	// "Route" and "voices" only gain meaning from their surrounding context.
	TokenTable contextual;
	if (containsAnyWord(contextWords, {"mixer", "mix"}))
	{
		contextual.insert(QStringLiteral("route"), QStringLiteral("Output Routing"));
	}
	if (tokens.size() == 2
		&& tokens.front().compare(QStringLiteral("unison"), Qt::CaseInsensitive) == 0)
	{
		contextual.insert(QStringLiteral("voices"), QStringLiteral("Voice Count"));
	}
	QStringList humanized = humanizeTokens(tokens, table, 3,
		contextual.isEmpty() ? nullptr : &contextual);

	if (tokens.size() == 1)
	{
		const QString token = tokens.front().toLower();
		if (token == QStringLiteral("type"))
		{
			if (filterContext) { return QStringLiteral("Filter Type"); }
			if (oscillatorContext) { return QStringLiteral("Waveform Type"); }
			if (lfoContext) { return QStringLiteral("Waveform"); }
			if (effectContext) { return QStringLiteral("Effect Type"); }
			if (envelopeContext) { return QStringLiteral("Envelope Type"); }
		}
		if (token == QStringLiteral("subtype") && filterContext)
			return QStringLiteral("Filter Subtype");
		if (token == QStringLiteral("shape") && oscillatorContext)
			return QStringLiteral("Wave Shape");
		if (token == QStringLiteral("width")) { return QStringLiteral("Stereo Width"); }
		if (token == QStringLiteral("volume") && globalContext
			&& fullName.contains(QStringLiteral("global volume"), Qt::CaseInsensitive))
		{
			return QStringLiteral("Master Volume");
		}
	}
	else if (oscillatorContext
		&& tokens.front().compare(QStringLiteral("width"), Qt::CaseInsensitive) == 0)
	{
		humanized = QStringList{QStringLiteral("Pulse"), QStringLiteral("Width")}
			+ humanized.mid(1);
	}
	else if (containsAnyWord(contextWords, {"send"})
		&& tokens.front().compare(QStringLiteral("return"), Qt::CaseInsensitive) == 0)
	{
		humanized = QStringList{QStringLiteral("Send")} + humanized;
	}
	const QString result = humanized.join(QLatin1Char(' '));
	return result.isEmpty() ? label : result;
}

QString semanticCategoryFor(const QString& name, const QString& unit)
{
	struct Category { const char* label; const char* keywords; };
	// Category order is the priority used when a parameter name matches
	// keywords from several categories.
	static const Category categories[] = {
		{"MIDI & Mapping", "midi cc program bank"},
		{"Global & Controls", "bypass global master polyphony scene split character"},
		{"Envelope", "attack decay sustain release envelope adsr eg"},
		{"Filter", "filter cutoff resonance resonant lpf hpf bpf lowpass highpass bandpass notch"},
		{"Oscillator", "osc oscillator pitch octave tune detune wave waveform wavetable fm sync noise unison sub"},
		{"Mixer & Levels", "volume gain level pan balance width mix send return mute solo route routing"},
		{"Modulation & LFO", "lfo modulation modulator tremolo vibrato rate phase trigger unipolar"},
		{"Effects", "fx effect reverb delay chorus flanger phaser distortion drive compressor threshold ratio eq band wet dry"}
	};
	const QStringList words = lowercaseWords(name + QLatin1Char(' ') + unit);
	for (const Category& category : categories)
	{
		for (const QString& keyword : QString::fromLatin1(category.keywords)
			.split(QLatin1Char(' '), Qt::SkipEmptyParts))
		{
			if (words.contains(keyword)) { return QString::fromLatin1(category.label); }
		}
	}
	return QStringLiteral("General");
}

int semanticCategoryRank(const QString& category)
{
	static const QStringList order = QStringLiteral(
		"Global & Controls|Oscillator|Mixer & Levels|Filter|Envelope|"
		"Modulation & LFO|Effects|MIDI & Mapping|General")
		.split(QLatin1Char('|'));
	const int index = order.indexOf(category);
	return index >= 0 ? index : static_cast<int>(order.size());
}

}

PluginParameterPanel::PluginParameterPanel(QWidget* parent)
	: QWidget(parent)
{
	setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);

	m_scaffold = new ParameterPanelScaffold(this,
		tr("Filter visible plugin parameters by name or unit"),
		[this] { m_displayLimit = DefaultBatchSize; rebuildVisibleControls(); },
		[this]
		{
			m_activeGroupFilter = m_scaffold->groupFilter();
			m_displayLimit = DefaultBatchSize;
			rebuildVisibleControls();
		});
	auto* rootLayout = m_scaffold->rootLayout();

	m_subHeaderLayout = new QVBoxLayout();
	m_subHeaderLayout->setContentsMargins(0, 0, 0, 0);
	m_subHeaderLayout->setSpacing(4);
	rootLayout->insertLayout(1, m_subHeaderLayout, 0);

	m_gridContainer = new QWidget(this);
	m_gridContainer->setFocusPolicy(Qt::StrongFocus);
	m_gridLayout = new ControlLayout(m_gridContainer);

	m_scrollArea = m_scaffold->scrollArea();
	m_scrollArea->setWidget(m_gridContainer);

	m_emptyLabel = new QLabel(this);
	m_emptyLabel->setAlignment(Qt::AlignCenter);
	m_emptyLabel->setWordWrap(true);
	m_emptyLabel->setFont(adjustedToPixelSize(m_emptyLabel->font(), SMALL_FONT_SIZE));
	m_emptyLabel->setStyleSheet(QStringLiteral("color: %1; padding: 14px 8px;")
		.arg(theme::cssColor(theme::textSecondary())));
	m_emptyLabel->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
	m_emptyLabel->hide();
	rootLayout->addWidget(m_emptyLabel, 1);

	m_moreBar = new QWidget(this);
	auto* moreLayout = new QHBoxLayout(m_moreBar);
	moreLayout->setContentsMargins(2, 0, 2, 0);
	moreLayout->setSpacing(6);

	m_moreLabel = new QLabel(m_moreBar);
	m_moreLabel->setFont(adjustedToPixelSize(m_moreLabel->font(), SMALL_FONT_SIZE));
	m_moreLabel->setStyleSheet(QStringLiteral("color: %1;")
		.arg(theme::cssColor(theme::textSecondary())));

	m_moreButton = createHeaderButton(tr("Show more"), m_moreBar,
		tr("Display additional plugin parameters"), tr("Show more plugin controls"));
	connect(m_moreButton, &QPushButton::clicked, this, &PluginParameterPanel::showMore);

	moreLayout->addWidget(m_moreLabel, 1);
	moreLayout->addWidget(m_moreButton, 0);
	m_moreBar->hide();
	rootLayout->addWidget(m_moreBar, 0);

	m_syncTimer = new QTimer(this);
	m_syncTimer->setInterval(50);
	connect(m_syncTimer, &QTimer::timeout, this, &PluginParameterPanel::syncBridge);

	m_scaffold->setSearchVisible(false);
}

PluginParameterPanel::PluginParameterPanel(
	MxmPluginBridge* bridge, QWidget* parent, const QString& emptyText)
	: PluginParameterPanel(parent)
{
	setBridge(bridge, emptyText);
}

PluginParameterPanel::~PluginParameterPanel()
{
	if (m_nativeEditor)
	{
		disconnect(m_nativeEditor, nullptr, this, nullptr);
		m_nativeEditor->setIdleSyncCallback(nullptr);
		m_nativeEditor->close();
	}
}

QPushButton* PluginParameterPanel::attachNativeEditorToggle(MxmPluginBridge* bridge)
{
	if (!bridge || !bridge->hasGui()) { return nullptr; }
	m_nativeEditorButton = createHeaderButton(
		tr("Show GUI"), this,
		tr("Open or close the plugin's native editor window"),
		tr("Toggle native plugin GUI"));
	m_nativeEditorButton->setCheckable(true);
	m_nativeEditorButton->setChecked(false);
	m_nativeEditorButton->setIcon(embed::getIconPixmap("zoom"));
	connect(m_nativeEditorButton, &QPushButton::clicked, this, &PluginParameterPanel::toggleNativeEditor);
	headerLayout()->addWidget(m_nativeEditorButton, 0);
	m_scaffold->updateHeaderVisibility();
	return m_nativeEditorButton;
}

void PluginParameterPanel::toggleNativeEditor()
{
	if (!m_bridge) { return; }
	if (!m_nativeEditor)
	{
		m_nativeEditor = new MxmPluginEditor(m_bridge->plugin(), this);
		m_nativeEditor->setIdleSyncCallback([bridge = m_bridge]() { bridge->syncGuiThread(); });
		connect(m_nativeEditor, &MxmPluginEditor::closed, this, [this]()
		{
			if (m_nativeEditorButton) { m_nativeEditorButton->setChecked(false); }
		});
		connect(m_nativeEditor, &QObject::destroyed, this, [this]()
		{
			m_nativeEditor = nullptr;
			if (m_nativeEditorButton) { m_nativeEditorButton->setChecked(false); }
		});
		m_nativeEditor->open();
	}
	else if (m_nativeEditor->isVisible())
	{
		m_nativeEditor->close();
	}
	else
	{
		m_nativeEditor->open();
	}

	if (m_nativeEditorButton)
	{
		m_nativeEditorButton->setChecked(m_nativeEditor && m_nativeEditor->isVisible());
	}
}

void PluginParameterPanel::addSubHeaderWidget(QWidget* widget)
{
	if (widget && m_subHeaderLayout) { m_subHeaderLayout->addWidget(widget); }
}

void PluginParameterPanel::setGroupFilter(const QString& group)
{
	m_activeGroupFilter = group.trimmed();
	auto* combo = m_scaffold->groupCombo();
	const QSignalBlocker blocker(combo);
	const int idx = combo->findData(m_activeGroupFilter);
	combo->setCurrentIndex(idx >= 0 ? idx : 0);
	m_displayLimit = DefaultBatchSize;
	rebuildVisibleControls();
}

void PluginParameterPanel::showMore()
{
	m_displayLimit += DefaultBatchSize;
	rebuildVisibleControls();
}

void PluginParameterPanel::setBridge(MxmPluginBridge* bridge, const QString& emptyText)
{
	clearEntries();
	m_bridge = bridge;
	m_emptyText = emptyText;
	m_displayLimit = DefaultBatchSize;

	auto* searchEdit = m_scaffold->searchEdit();
	const QSignalBlocker blocker(searchEdit);
	searchEdit->clear();

	if (m_bridge)
	{
		QStringList explicitGroups;
		QStringList inferredGroups;
		QHash<QString, std::vector<Entry>> grouped;
		const int count = m_bridge->parameterModelCount();
		for (int i = 0; i < count; ++i)
		{
			if (!m_bridge->parameterModel(i)) { continue; }
			Entry entry;
			entry.paramIndex = i;
			entry.name = m_bridge->parameterName(i);
			entry.unit = m_bridge->parameterUnit(i);
			entry.verticalSlider = m_bridge->parameterControlStyle(i)
				== MxmPluginBridge::ParameterControlStyle::VerticalSlider;
			const QString normalized = normalizeGroupPath(m_bridge->parameterGroup(i));
			const bool inferred = isGenericGroupName(normalized);
			entry.topGroup = inferred ? semanticCategoryFor(entry.name, entry.unit) : normalized;
			QStringList& order = inferred ? inferredGroups : explicitGroups;
			if (!order.contains(entry.topGroup)) { order.append(entry.topGroup); }
			grouped[entry.topGroup].push_back(std::move(entry));
		}
		std::stable_sort(inferredGroups.begin(), inferredGroups.end(),
			[](const QString& a, const QString& b)
			{
				const int rankA = semanticCategoryRank(a);
				const int rankB = semanticCategoryRank(b);
				return rankA != rankB ? rankA < rankB : a < b;
			});
		for (const QString& group : inferredGroups)
			if (!explicitGroups.contains(group)) { explicitGroups.append(group); }

		const auto appendBucket = [this](std::vector<Entry> bucket,
			const QString& groupPath, const QString& topGroup, const QString& familyPrefix)
		{
			QStringList commonPrefix = displayTokens(bucket.front().name);
			int minTokens = static_cast<int>(commonPrefix.size());
			for (const Entry& entry : bucket)
			{
				const QStringList tokens = displayTokens(entry.name);
				minTokens = std::min(minTokens, static_cast<int>(tokens.size()));
				int matching = 0;
				while (matching < commonPrefix.size() && matching < tokens.size()
					&& commonPrefix.at(matching).compare(tokens.at(matching),
						Qt::CaseInsensitive) == 0) { ++matching; }
				if (matching < commonPrefix.size()) { commonPrefix = commonPrefix.mid(0, matching); }
			}
			if (bucket.size() < 2 || minTokens <= 1) { commonPrefix.clear(); }
			else if (commonPrefix.size() >= minTokens)
				commonPrefix = commonPrefix.mid(0, minTokens - 1);

			// Gather contiguous vertical sliders at the first vertical slot.
			const auto isVertical = [](const Entry& e) { return e.verticalSlider; };
			const auto firstVertical = std::find_if(bucket.begin(), bucket.end(), isVertical);
			if (firstVertical != bucket.end())
				std::stable_partition(firstVertical, bucket.end(), isVertical);

			for (Entry& entry : bucket)
			{
				entry.group = groupPath;
				entry.label = humanizeControlLabel(shortDisplayLabel(entry.name,
					familyPrefix, groupPath, commonPrefix, topGroup),
					entry.name, groupPath, topGroup);
				entry.searchKey = (entry.name + QLatin1Char(' ') + entry.label
					+ QLatin1Char(' ') + entry.unit + QLatin1Char(' ') + entry.group).toLower();
				m_entries.push_back(std::move(entry));
			}
		};
		const auto forEachPrefix = [](const QString& name, auto&& callback)
		{
			const QStringList words = lowercaseWords(name);
			const int maxTokens = std::min(5, static_cast<int>(words.size()) - 1);
			for (int len = 2; len <= maxTokens; ++len)
				callback(words.mid(0, len).join(QLatin1Char(' ')), len);
		};
		struct Bucket
		{
			QString label;
			std::vector<Entry> entries;
			int firstIndex = 0;
		};
		struct PrefixInfo
		{
			int count = 0;
			QString display;
		};

		for (const QString& topGroup : explicitGroups)
		{
			auto groupIt = grouped.find(topGroup);
			if (groupIt == grouped.end() || groupIt.value().empty()) { continue; }
			std::vector<Entry> groupEntries = std::move(groupIt.value());
			const int groupSize = static_cast<int>(groupEntries.size());
			const QString groupPath = humanizeGroupPath(topGroup);

			QHash<QString, PrefixInfo> prefixes;
			for (const Entry& entry : groupEntries)
			{
				forEachPrefix(entry.name, [&](const QString& key, int len)
				{
					PrefixInfo& info = prefixes[key];
					if (info.count++ == 0)
					{
						info.display = entry.name.split(QLatin1Char(' '), Qt::SkipEmptyParts)
							.mid(0, len).join(QLatin1Char(' '));
					}
				});
			}
			const int maxFamilySize =
				std::max(2, groupSize <= 32 ? groupSize / 2 : groupSize / 3);
			QHash<QString, std::vector<int>> familyPositions;
			std::vector<int> leftoverPositions;
			for (int pos = 0; pos < groupSize; ++pos)
			{
				const Entry& entry = groupEntries[static_cast<std::size_t>(pos)];
				QString bestPrefix;
				int bestScore = -1;
				forEachPrefix(entry.name, [&](const QString& key, int)
				{
					const int prefixCount = prefixes.value(key).count;
					if (prefixCount < 2 || prefixCount > maxFamilySize) { return; }
					const int score = prefixCount * 100
						+ static_cast<int>(key.count(QLatin1Char(' '))) + 1;
					if (score > bestScore) { bestScore = score; bestPrefix = key; }
				});
				if (bestPrefix.isEmpty()) { leftoverPositions.push_back(pos); }
				else { familyPositions[bestPrefix].push_back(pos); }
			}

			const double coverage = static_cast<double>(
				groupSize - static_cast<int>(leftoverPositions.size())) / groupSize;
			if (familyPositions.size() >= 2 && coverage >= 0.6)
			{
				std::vector<Bucket> buckets;
				buckets.reserve(familyPositions.size() + 1);
				for (auto it = familyPositions.cbegin(); it != familyPositions.cend(); ++it)
				{
					Bucket bucket;
					bucket.label = prefixes.value(it.key()).display;
					bucket.firstIndex = it.value().front();
					bucket.entries.reserve(it.value().size());
					for (const int pos : it.value())
						bucket.entries.push_back(std::move(groupEntries[static_cast<std::size_t>(pos)]));
					buckets.push_back(std::move(bucket));
				}
				if (!leftoverPositions.empty())
				{
					Bucket bucket;
					bucket.label = topGroup.contains(QStringLiteral("global"),
						Qt::CaseInsensitive) ? QStringLiteral("Global") : QStringLiteral("General");
					bucket.firstIndex = leftoverPositions.front();
					bucket.entries.reserve(leftoverPositions.size());
					for (const int pos : leftoverPositions)
						bucket.entries.push_back(std::move(groupEntries[static_cast<std::size_t>(pos)]));
					buckets.push_back(std::move(bucket));
				}
				std::stable_sort(buckets.begin(), buckets.end(),
					[](const Bucket& a, const Bucket& b) { return a.firstIndex < b.firstIndex; });
				for (Bucket& bucket : buckets)
				{
					appendBucket(std::move(bucket.entries), groupPath
						+ QStringLiteral(" / ") + humanizeSectionLabel(bucket.label),
						topGroup, bucket.label);
				}
			}
			else
			{
				appendBucket(std::move(groupEntries), groupPath, topGroup, QString());
			}
			m_groupOrder.append(topGroup);
		}

		int sortIndex = 0;
		for (auto& entry : m_entries)
			entry.sortKey = QStringLiteral("%1").arg(sortIndex++, 6, 10, QLatin1Char('0'));
	}

	rebuildGroupCombo();
	m_scaffold->setSearchVisible(static_cast<int>(m_entries.size()) >= SearchThreshold);
	rebuildVisibleControls();
	if (m_bridge && isVisible()) m_syncTimer->start();
	else m_syncTimer->stop();
	updateGeometry();
}

void PluginParameterPanel::clearEntries()
{
	if (m_gridLayout)
	{
		while (QLayoutItem* item = m_gridLayout->takeAt(0))
		{
			delete item;
		}
		m_gridLayout->clearGroupHeaders();
	}
	for (auto& entry : m_entries)
	{
		delete entry.cell;
		entry.cell = nullptr;
	}
	m_entries.clear();
	m_groupOrder.clear();
	m_activeGroupFilter.clear();
	m_matchedCount = 0;
	m_renderedCount = 0;
}

void PluginParameterPanel::rebuildGroupCombo()
{
	QHash<QString, int> counts;
	for (const auto& entry : m_entries) { ++counts[entry.topGroup]; }
	QStringList labels;
	for (const QString& group : m_groupOrder)
	{
		labels.append(QStringLiteral("%1 (%2)")
			.arg(humanizeGroupPath(group)).arg(counts.value(group)));
	}
	m_scaffold->setGroups(m_groupOrder,
		tr("All groups (%1)").arg(m_entries.size()), labels);
}

QWidget* PluginParameterPanel::createControlCell(Entry& entry)
{
	if (entry.cell) { return entry.cell; }
	if (!m_bridge) { return nullptr; }
	AutomatableModel* model = m_bridge->parameterModel(entry.paramIndex);
	if (!model) { return nullptr; }

	const QFont labelFont = adjustedToPixelSize(font(), SMALL_FONT_SIZE);
	const QFontMetrics fm(labelFont);
	const QString shortLabel = fm.elidedText(
		entry.label.isEmpty() ? entry.name : entry.label, Qt::ElideRight, MaxLabelWidthPx);
	const QString tooltip = entry.unit.isEmpty()
		? entry.name : QStringLiteral("%1 (%2)").arg(entry.name, entry.unit);
	const auto style = m_bridge->parameterControlStyle(entry.paramIndex);
	const auto finish = [&](QWidget* control)
	{ control->setToolTip(tooltip); control->setAccessibleName(entry.name); };

	auto* box = new QWidget(m_gridContainer);
	box->setObjectName(entry.sortKey);
	auto* boxLayout = new QHBoxLayout(box);
	boxLayout->setContentsMargins(2, 2, 2, 2);
	boxLayout->setSpacing(2);
	const auto addWrapped = [&](QWidget* control, bool withLabel)
	{
		auto* wrap = new QWidget(box);
		auto* vbox = new QVBoxLayout(wrap);
		vbox->setContentsMargins(0, 0, 0, 0);
		vbox->setSpacing(3);
		vbox->addWidget(control, 0, Qt::AlignHCenter);
		if (withLabel)
		{
			auto* label = new QLabel(shortLabel, wrap);
			label->setAlignment(Qt::AlignHCenter | Qt::AlignTop);
			label->setFont(labelFont);
			label->setToolTip(tooltip);
			vbox->addWidget(label, 0, Qt::AlignHCenter);
		}
		boxLayout->addWidget(wrap, 0, Qt::AlignCenter);
	};

	if (auto* boolModel = dynamic_cast<BoolModel*>(model))
	{
		auto* toggle = new LedCheckBox(QString(), box, entry.name,
			LedCheckBox::LedColor::Green, false);
		toggle->setModel(boolModel);
		finish(toggle);
		addWrapped(toggle, true);
	}
	else if (auto* intModel = dynamic_cast<IntModel*>(model))
	{
		if (style == MxmPluginBridge::ParameterControlStyle::SegmentedSelector
			|| style == MxmPluginBridge::ParameterControlStyle::ComboBox)
		{
			const QStringList choices = m_bridge->parameterChoices(entry.paramIndex);
			QWidget* control = nullptr;
			bool withLabel = false;
			if (style == MxmPluginBridge::ParameterControlStyle::SegmentedSelector
				&& !choices.isEmpty())
			{
				auto* selector = new NeoMultiSwitch(choices, shortLabel, box, entry.name);
				selector->setModel(intModel);
				finish(selector);
				control = selector;
			}
			else if (auto* comboModel = dynamic_cast<ComboBoxModel*>(model))
			{
				auto* combo = new ComboBox(box, entry.name);
				combo->setModel(comboModel);
				finish(combo);
				const QFontMetrics comboMetrics(labelFont);
				int maxChoiceWidth = 0;
				for (int i = 0; i < comboModel->size(); ++i)
					maxChoiceWidth = std::max(maxChoiceWidth,
						comboMetrics.horizontalAdvance(comboModel->itemText(i)));
				combo->setFixedWidth(std::clamp(maxChoiceWidth + 32, 76, 152));
				control = combo;
				withLabel = true;
			}
			if (control) { addWrapped(control, withLabel); }
		}
		else
		{
			const int32_t steps = m_bridge->parameterStepCount(entry.paramIndex);
			int displayOffset = 0;
			if (m_bridge->plugin())
			{
				const QString minText = m_bridge->plugin()->formatParameterValue(
					m_bridge->parameterId(entry.paramIndex), 0.0f).trimmed();
				bool ok = false;
				const int parsed = minText.toInt(&ok);
				if (ok && minText == QString::number(parsed)) { displayOffset = parsed; }
			}
			const int maxAbs = std::max({1, std::abs(displayOffset),
				std::abs(displayOffset + static_cast<int>(steps)), static_cast<int>(steps)});
			int digits = std::clamp(static_cast<int>(
				std::floor(std::log10(static_cast<double>(maxAbs)))) + 1, 1, 5);
			if (displayOffset < 0) { ++digits; }
			auto* spin = new LcdSpinBox(digits, box, entry.name);
			spin->setModel(intModel);
			spin->setDisplayOffset(displayOffset);
			spin->setLabel(shortLabel);
			finish(spin);
			spin->update();
			boxLayout->addWidget(spin, 0, Qt::AlignCenter);
		}
	}
	else if (auto* floatModel = dynamic_cast<FloatModel*>(model))
	{
		const QString hintLabel = entry.name + QLatin1Char(':');
		const QString hintUnit = entry.unit.isEmpty()
			? QString() : QLatin1Char(' ') + entry.unit;
		if (style == MxmPluginBridge::ParameterControlStyle::HorizontalSlider
			|| style == MxmPluginBridge::ParameterControlStyle::VerticalSlider)
		{
			const auto orientation =
				style == MxmPluginBridge::ParameterControlStyle::VerticalSlider
				? NeoSlider::Orientation::Vertical : NeoSlider::Orientation::Horizontal;
			auto* slider = new NeoSlider(shortLabel, orientation, box, entry.name);
			slider->setModel(floatModel);
			slider->setValueFormatter([bridge = m_bridge, paramIndex = entry.paramIndex](float)
			{
				return bridge->parameterDisplayText(paramIndex);
			});
			// parameterDisplayText() already appends entry.unit; pass empty hintUnit to avoid doubling it.
			slider->setHintText(hintLabel, QString());
			slider->setAccessibleName(entry.name);
			boxLayout->addWidget(slider, 0, Qt::AlignCenter);
		}
		else
		{
			auto* knob = new Knob(KnobType::Bright26, shortLabel, SMALL_FONT_SIZE,
				box, entry.name);
			knob->setModel(floatModel);
			knob->setHintText(hintLabel, hintUnit);
			knob->setAccessibleName(entry.name);
			boxLayout->addWidget(knob, 0, Qt::AlignCenter);
		}
	}
	else
	{
		delete box;
		return nullptr;
	}
	entry.cell = box;
	return box;
}

void PluginParameterPanel::rebuildVisibleControls()
{
	// Detach existing layout items without destroying cached control widgets.
	while (QLayoutItem* item = m_gridLayout->takeAt(0))
	{
		if (QWidget* w = item->widget()) { w->hide(); }
		delete item;
	}
	const QString needle = m_scaffold->filterText().trimmed().toLower();
	m_matchedCount = 0;
	m_renderedCount = 0;
	for (auto& entry : m_entries)
	{
		const bool groupMatch = m_activeGroupFilter.isEmpty()
			|| entry.topGroup == m_activeGroupFilter;
		if (!groupMatch || (!needle.isEmpty() && !entry.searchKey.contains(needle)))
			continue;
		++m_matchedCount;
		if (m_renderedCount < m_displayLimit)
		{
			if (QWidget* cell = createControlCell(entry))
			{
				cell->show();
				m_gridLayout->addControlWidget(cell, entry.group);
				++m_renderedCount;
			}
		}
	}
	const bool hasVisibleControls = m_renderedCount > 0;
	m_scrollArea->setVisible(hasVisibleControls);
	m_emptyLabel->setVisible(!hasVisibleControls);
	if (!hasVisibleControls)
	{
		m_emptyLabel->setText(m_entries.empty()
			? (m_emptyText.isEmpty()
				? tr("This plugin exposes no automatable parameters.") : m_emptyText)
			: tr("No controls match \"%1\".").arg(m_scaffold->filterText().trimmed()));
	}
	const bool hasMore = m_matchedCount > m_renderedCount;
	m_moreBar->setVisible(hasMore);
	if (hasMore)
		m_moreLabel->setText(tr("Showing %1 of %2 — filter to narrow")
			.arg(m_renderedCount).arg(m_matchedCount));
	m_gridLayout->invalidate();
	m_gridLayout->activate();
	m_gridContainer->updateGeometry();
	m_scrollArea->updateGeometry();
}

void PluginParameterPanel::syncBridge()
{
	if (m_bridge) { m_bridge->syncGuiThread(); }
}

void PluginParameterPanel::showEvent(QShowEvent* event)
{
	QWidget::showEvent(event);
	syncBridge();
	if (m_bridge) { m_syncTimer->start(); }
}

void PluginParameterPanel::hideEvent(QHideEvent* event)
{
	m_syncTimer->stop();
	QWidget::hideEvent(event);
}

} // namespace mxm::gui
