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
#include <limits>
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
	const QStringList segments = raw.split(QLatin1Char('/'), Qt::SkipEmptyParts);
	for (QString segment : segments)
	{
		segment = segment.trimmed();
		if (segment.isEmpty())
		{
			continue;
		}
		if (cleaned.isEmpty() && segment.compare(QStringLiteral("Root"), Qt::CaseInsensitive) == 0)
		{
			continue;
		}
		if (!cleaned.isEmpty() && cleaned.last().compare(segment, Qt::CaseInsensitive) == 0)
		{
			continue;
		}
		cleaned.append(segment);
	}
	return cleaned.join(QStringLiteral(" / "));
}

bool isGenericGroupName(const QString& group)
{
	if (group.isEmpty())
	{
		return true;
	}
	static const QStringList genericNames = {
		QStringLiteral("general"),
		QStringLiteral("parameters"),
		QStringLiteral("params"),
		QStringLiteral("controls"),
		QStringLiteral("control"),
		QStringLiteral("main"),
		QStringLiteral("misc"),
		QStringLiteral("root")
	};
	return genericNames.contains(group.trimmed().toLower());
}

QStringList lowercaseWords(const QString& text)
{
	QStringList words;
	QString current;
	for (const QChar ch : text)
	{
		if (ch.isLetterOrNumber())
		{
			current.append(ch.toLower());
		}
		else if (!current.isEmpty())
		{
			words.append(current);
			current.clear();
		}
	}
	if (!current.isEmpty())
	{
		words.append(current);
	}
	return words;
}

QStringList displayTokens(const QString& text)
{
	return text.simplified().split(QLatin1Char(' '), Qt::SkipEmptyParts);
}

bool stripLeadingTokens(QStringList& tokens, const QStringList& prefix)
{
	if (prefix.isEmpty() || prefix.size() >= tokens.size())
	{
		return false;
	}
	for (int i = 0; i < prefix.size(); ++i)
	{
		if (tokens[i].compare(prefix[i], Qt::CaseInsensitive) != 0)
		{
			return false;
		}
	}
	tokens = tokens.mid(prefix.size());
	return true;
}

QString shortDisplayLabel(const QString& name, const QString& familyPrefix,
	const QString& groupPath, const QStringList& commonPrefix, const QString& topGroup)
{
	QStringList tokens = displayTokens(name);
	if (tokens.isEmpty())
	{
		return name;
	}

	bool stripped = false;
	if (!familyPrefix.isEmpty())
	{
		stripped = stripLeadingTokens(tokens, displayTokens(familyPrefix));
	}
	if (!stripped)
	{
		QStringList groupSegments = groupPath.split(QStringLiteral(" / "), Qt::SkipEmptyParts);
		if (!groupSegments.isEmpty())
		{
			stripped = stripLeadingTokens(tokens, displayTokens(groupSegments.last()));
		}
	}
	if (!stripped && !commonPrefix.isEmpty())
	{
		stripped = stripLeadingTokens(tokens, commonPrefix);
	}
	if (!stripped)
	{
		const QString topSegment = topGroup.split(QStringLiteral(" / "), Qt::SkipEmptyParts).value(0);
		const QStringList topTokens = displayTokens(topSegment);
		if (!topTokens.isEmpty() && topTokens.front().size() <= 2)
		{
			stripped = stripLeadingTokens(tokens, {topTokens.front()});
		}
	}

	if (stripped && tokens.size() == 1)
	{
		bool isNumber = false;
		tokens.front().toInt(&isNumber);
		if (isNumber)
		{
			// Keep meaningful prefixes such as "Slot 1" instead of showing
			// a bare number when a plugin exposes numbered generic slots.
			return name;
		}
	}
	if (tokens.size() >= 2)
	{
		bool isNumber = false;
		tokens.front().toInt(&isNumber);
		if (isNumber)
		{
			tokens.append(tokens.takeFirst());
		}
	}
	const QString label = tokens.join(QLatin1Char(' '));
	return label.isEmpty() ? name : label;
}

using TokenTable = QHash<QString, QString>;

// Rewrites space-separated display tokens through phrase and single-token
// lookup tables. Phrase keys are lowercase token runs ("amp eg"); a "%1" in a
// phrase value expands to the matched tokens' original text. Longer phrases
// win, contextual words override the shared table, and unmapped tokens are
// copied verbatim.
QStringList humanizeTokens(const QStringList& tokens, const TokenTable& phrases,
	const TokenTable& words, int maxPhraseTokens, const TokenTable* contextual = nullptr)
{
	const int tokenCount = static_cast<int>(tokens.size());
	QStringList lower;
	lower.reserve(tokens.size());
	for (const QString& token : tokens) { lower.append(token.toLower()); }

	QStringList humanized;
	humanized.reserve(tokens.size() + 2);
	for (int i = 0; i < tokenCount;)
	{
		int consumed = 0;
		for (int length = std::min(maxPhraseTokens, tokenCount - i); length >= 2 && consumed == 0; --length)
		{
			const auto it = phrases.constFind(lower.mid(i, length).join(QLatin1Char(' ')));
			if (it == phrases.cend()) { continue; }
			humanized.append(it->contains(QLatin1String("%1")) ? it->arg(tokens[i]) : *it);
			consumed = length;
		}
		if (consumed > 0)
		{
			i += consumed;
			continue;
		}
		QString replacement = contextual ? contextual->value(lower[i]) : QString();
		if (replacement.isEmpty()) { replacement = words.value(lower[i], tokens[i]); }
		humanized.append(replacement);
		++i;
	}
	return humanized;
}

QString humanizeSectionLabel(const QString& label)
{
	static const TokenTable phrases = {
		{QStringLiteral("amp eg"), QStringLiteral("Amplitude Envelope")},
		{QStringLiteral("filter eg"), QStringLiteral("Filter Envelope")}
	};
	static const TokenTable words = {
		{QStringLiteral("osc"), QStringLiteral("Oscillator")},
		{QStringLiteral("lfos"), QStringLiteral("Low-Frequency Oscillators")},
		{QStringLiteral("lfo"), QStringLiteral("Low-Frequency Oscillator")},
		{QStringLiteral("feg"), QStringLiteral("Filter Envelope")},
		{QStringLiteral("eg"), QStringLiteral("Envelope")},
		{QStringLiteral("amp"), QStringLiteral("Amplitude")},
		{QStringLiteral("fx"), QStringLiteral("Effects")},
		{QStringLiteral("param"), QStringLiteral("Parameter")},
		{QStringLiteral("mod"), QStringLiteral("Modulation")}
	};
	const QString result = humanizeTokens(displayTokens(label), phrases, words, 2).join(QLatin1Char(' '));
	return result.isEmpty() ? label : result;
}

QString humanizeGroupPath(const QString& path)
{
	QStringList segments;
	for (QString segment : path.split(QStringLiteral(" / "), Qt::SkipEmptyParts))
	{
		segment = segment.trimmed();
		if (!segment.isEmpty())
		{
			segments.append(humanizeSectionLabel(segment));
		}
	}
	return segments.join(QStringLiteral(" / "));
}

QString humanizeControlLabel(const QString& label, const QString& fullName,
	const QString& groupPath, const QString& topGroup)
{
	const QStringList tokens = displayTokens(label);
	if (tokens.isEmpty())
	{
		return label;
	}

	if (tokens.front().size() > 2
		&& tokens.front().front() == QLatin1Char('M') && tokens.front().back() == QLatin1Char(':'))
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
	const auto contextHas = [&contextWords](std::initializer_list<const char*> candidates)
	{
		for (const char* candidate : candidates)
		{
			if (contextWords.contains(QString::fromLatin1(candidate)))
			{
				return true;
			}
		}
		return false;
	};
	const bool filterContext = contextHas({"filter", "filters", "cutoff", "resonance"});
	const bool oscillatorContext = contextHas({"osc", "oscillator", "oscillators", "waveshape"});
	const bool lfoContext = contextHas({"lfo", "lfos", "modulator", "modulation"});
	const bool effectContext = contextHas({"fx", "effect", "effects"});
	const bool envelopeContext = contextHas({"eg", "envelope", "envelopes"});
	const bool globalContext = contextHas({"global", "master"});

	static const TokenTable phrases = {
		{QStringLiteral("feg mod amount"), QStringLiteral("Filter Envelope Amount")},
		{QStringLiteral("fx chain bypass"), QStringLiteral("Effects Chain Bypass")},
		{QStringLiteral("amp eg"), QStringLiteral("Amplitude Envelope")},
		{QStringLiteral("filter eg"), QStringLiteral("Filter Envelope")},
		{QStringLiteral("midi cc"), QStringLiteral("MIDI Control Change")},
		{QStringLiteral("attack shape"), QStringLiteral("%1 Curve")},
		{QStringLiteral("decay shape"), QStringLiteral("%1 Curve")},
		{QStringLiteral("release shape"), QStringLiteral("%1 Curve")},
		{QStringLiteral("unison detune"), QStringLiteral("Unison Detuning")},
		{QStringLiteral("sub mix"), QStringLiteral("Sub Oscillator Mix")},
		{QStringLiteral("fx type"), QStringLiteral("Effect Type")},
		{QStringLiteral("fx disable"), QStringLiteral("Disable Effects")},
		{QStringLiteral("global volume"), QStringLiteral("Master Volume")},
		{QStringLiteral("send fx"), QStringLiteral("Send Effects")},
		{QStringLiteral("fm routing"), QStringLiteral("Frequency Modulation Routing")},
		{QStringLiteral("fm depth"), QStringLiteral("Frequency Modulation Depth")}
	};
	static const TokenTable words = {
		{QStringLiteral("param"), QStringLiteral("Parameter")},
		{QStringLiteral("params"), QStringLiteral("Parameters")},
		{QStringLiteral("osc"), QStringLiteral("Oscillator")},
		{QStringLiteral("lfos"), QStringLiteral("Low Frequency Oscillators")},
		{QStringLiteral("lfo"), QStringLiteral("Low Frequency Oscillator")},
		{QStringLiteral("feg"), QStringLiteral("Filter Envelope")},
		{QStringLiteral("eg"), QStringLiteral("Envelope")},
		{QStringLiteral("env"), QStringLiteral("Envelope")},
		{QStringLiteral("mod"), QStringLiteral("Modulation")},
		{QStringLiteral("fx"), QStringLiteral("Effects")},
		{QStringLiteral("freq"), QStringLiteral("Frequency")},
		{QStringLiteral("vol"), QStringLiteral("Volume")},
		{QStringLiteral("eq"), QStringLiteral("Equalizer")},
		{QStringLiteral("sync"), QStringLiteral("Synchronization")},
		{QStringLiteral("keytrack"), QStringLiteral("Keyboard Tracking")},
		{QStringLiteral("unipolar"), QStringLiteral("Positive Only")},
		{QStringLiteral("deform"), QStringLiteral("Wave Shape")},
		{QStringLiteral("highpass"), QStringLiteral("High-Pass Filter")},
		{QStringLiteral("lowpass"), QStringLiteral("Low-Pass Filter")},
		{QStringLiteral("bandpass"), QStringLiteral("Band-Pass Filter")},
		{QStringLiteral("hpf"), QStringLiteral("High-Pass Filter")},
		{QStringLiteral("lpf"), QStringLiteral("Low-Pass Filter")},
		{QStringLiteral("bpf"), QStringLiteral("Band-Pass Filter")},
		{QStringLiteral("detune"), QStringLiteral("Detuning")},
		{QStringLiteral("cutoff"), QStringLiteral("Cutoff Frequency")},
		{QStringLiteral("amp"), QStringLiteral("Amplitude")},
		{QStringLiteral("fm"), QStringLiteral("Frequency Modulation")},
		{QStringLiteral("pan"), QStringLiteral("Stereo Panning")}
	};

	// "Route" and "voices" only gain meaning from their surrounding context.
	TokenTable contextual;
	if (contextHas({"mixer", "mix"}))
	{
		contextual.insert(QStringLiteral("route"), QStringLiteral("Output Routing"));
	}
	if (tokens.size() == 2 && tokens.front().compare(QStringLiteral("unison"), Qt::CaseInsensitive) == 0)
	{
		contextual.insert(QStringLiteral("voices"), QStringLiteral("Voice Count"));
	}

	QStringList humanized = humanizeTokens(tokens, phrases, words, 3,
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
		else if (token == QStringLiteral("subtype") && filterContext)
		{
			return QStringLiteral("Filter Subtype");
		}
		else if (token == QStringLiteral("shape") && oscillatorContext)
		{
			return QStringLiteral("Wave Shape");
		}
		else if (token == QStringLiteral("width"))
		{
			return QStringLiteral("Stereo Width");
		}
		else if (token == QStringLiteral("volume") && globalContext
			&& fullName.contains(QStringLiteral("global volume"), Qt::CaseInsensitive))
		{
			return QStringLiteral("Master Volume");
		}
	}
	else if (oscillatorContext && tokens.front().compare(QStringLiteral("width"), Qt::CaseInsensitive) == 0)
	{
		humanized = QStringList{QStringLiteral("Pulse"), QStringLiteral("Width")} + humanized.mid(1);
	}
	else if (contextHas({"send"}) && tokens.front().compare(QStringLiteral("return"), Qt::CaseInsensitive) == 0)
	{
		humanized = QStringList{QStringLiteral("Send")} + humanized;
	}

	const QString result = humanized.join(QLatin1Char(' '));
	return result.isEmpty() ? label : result;
}

QStringList splitWords(const char* text)
{
	return QString::fromLatin1(text).split(QLatin1Char(' '), Qt::SkipEmptyParts);
}

QString semanticCategoryFor(const QString& name, const QString& unit)
{
	struct Category
	{
		QString label;
		QStringList keywords;
	};
	// Category order is the priority used when a parameter name matches
	// keywords from several categories.
	static const std::vector<Category> categories = {
		{QStringLiteral("MIDI & Mapping"), splitWords("midi cc program bank")},
		{QStringLiteral("Global & Controls"),
			splitWords("bypass global master polyphony scene split character")},
		{QStringLiteral("Envelope"), splitWords("attack decay sustain release envelope adsr eg")},
		{QStringLiteral("Filter"),
			splitWords("filter cutoff resonance resonant lpf hpf bpf lowpass highpass bandpass notch")},
		{QStringLiteral("Oscillator"),
			splitWords("osc oscillator pitch octave tune detune wave waveform wavetable fm sync noise unison sub")},
		{QStringLiteral("Mixer & Levels"),
			splitWords("volume gain level pan balance width mix send return mute solo route routing")},
		{QStringLiteral("Modulation & LFO"),
			splitWords("lfo modulation modulator tremolo vibrato rate phase trigger unipolar")},
		{QStringLiteral("Effects"),
			splitWords("fx effect reverb delay chorus flanger phaser distortion drive "
				"compressor threshold ratio eq band wet dry")}
	};
	const QStringList words = lowercaseWords(name + QLatin1Char(' ') + unit);
	for (const Category& category : categories)
	{
		for (const QString& keyword : category.keywords)
		{
			if (words.contains(keyword)) { return category.label; }
		}
	}
	return QStringLiteral("General");
}

int semanticCategoryRank(const QString& category)
{
	static const QStringList order = {
		QStringLiteral("Global & Controls"),
		QStringLiteral("Oscillator"),
		QStringLiteral("Mixer & Levels"),
		QStringLiteral("Filter"),
		QStringLiteral("Envelope"),
		QStringLiteral("Modulation & LFO"),
		QStringLiteral("Effects"),
		QStringLiteral("MIDI & Mapping"),
		QStringLiteral("General")
	};
	const int index = order.indexOf(category);
	return index >= 0 ? index : order.size();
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
		.arg(theme::semanticColor(theme::SemanticState::Muted).name()));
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
		.arg(theme::semanticColor(theme::SemanticState::Muted).name()));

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

QPushButton* PluginParameterPanel::createHeaderButton(
	const QString& text, QWidget* parent,
	const QString& tooltip, const QString& accessibleName)
{
	auto* button = new QPushButton(text, parent);
	button->setFont(adjustedToPixelSize(button->font(), SMALL_FONT_SIZE));
	if (!tooltip.isEmpty()) { button->setToolTip(tooltip); }
	button->setAccessibleName(accessibleName.isEmpty() ? text : accessibleName);
	return button;
}

void PluginParameterPanel::addSubHeaderWidget(QWidget* widget)
{
	if (widget && m_subHeaderLayout)
	{
		m_subHeaderLayout->addWidget(widget);
	}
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
		const int count = m_bridge->parameterModelCount();
		std::vector<Entry> rawEntries;
		rawEntries.reserve(static_cast<std::size_t>(count));
		QStringList pluginGroupOrder;
		QStringList inferredGroupOrder;

		for (int i = 0; i < count; ++i)
		{
			if (!m_bridge->parameterModel(i)) { continue; }
			const QString name = m_bridge->parameterName(i);
			const QString unit = m_bridge->parameterUnit(i);
			const QString normalized = normalizeGroupPath(m_bridge->parameterGroup(i));
			const bool inferred = isGenericGroupName(normalized);
			const QString topGroup = inferred ? semanticCategoryFor(name, unit) : normalized;
			QStringList& groupOrder = inferred ? inferredGroupOrder : pluginGroupOrder;
			if (!groupOrder.contains(topGroup)) { groupOrder.append(topGroup); }
			Entry entry;
			entry.paramIndex = i;
			entry.name = name;
			entry.unit = unit;
			entry.topGroup = topGroup;
			entry.verticalSlider = m_bridge->parameterControlStyle(i)
				== MxmPluginBridge::ParameterControlStyle::VerticalSlider;
			rawEntries.push_back(std::move(entry));
		}

		std::stable_sort(inferredGroupOrder.begin(), inferredGroupOrder.end(),
			[](const QString& a, const QString& b)
			{
				const int rankA = semanticCategoryRank(a);
				const int rankB = semanticCategoryRank(b);
				return rankA != rankB ? rankA < rankB : a < b;
			});
		QStringList topGroupOrder = pluginGroupOrder;
		for (const QString& group : inferredGroupOrder)
		{
			if (!topGroupOrder.contains(group)) { topGroupOrder.append(group); }
		}

		QHash<QString, std::vector<int>> entriesByTopGroup;
		for (int i = 0; i < static_cast<int>(rawEntries.size()); ++i)
		{
			entriesByTopGroup[rawEntries[static_cast<std::size_t>(i)].topGroup].push_back(i);
		}

		const auto isVerticalSlider = [&rawEntries](int index)
		{
			return rawEntries[static_cast<std::size_t>(index)].verticalSlider;
		};

		const auto appendBucket = [&](const std::vector<int>& bucket,
			const QString& groupPath, const QString& topGroup, const QString& familyPrefix)
		{
			QStringList commonPrefix;
			int minTokenCount = std::numeric_limits<int>::max();
			for (std::size_t i = 0; i < bucket.size(); ++i)
			{
				const QStringList tokens = displayTokens(rawEntries[static_cast<std::size_t>(bucket[i])].name);
				minTokenCount = std::min(minTokenCount, static_cast<int>(tokens.size()));
				if (i == 0) { commonPrefix = tokens; }
				int matching = 0;
				while (matching < commonPrefix.size() && matching < tokens.size()
					&& commonPrefix[matching].compare(tokens[matching], Qt::CaseInsensitive) == 0)
				{
					++matching;
				}
				if (matching < commonPrefix.size()) { commonPrefix = commonPrefix.mid(0, matching); }
			}
			if (bucket.size() < 2 || minTokenCount <= 1) { commonPrefix.clear(); }
			else if (commonPrefix.size() >= minTokenCount) { commonPrefix = commonPrefix.mid(0, minTokenCount - 1); }

			// Gather contiguous vertical sliders at the first vertical slot.
			std::vector<int> ordered = bucket;
			const auto firstVertical = std::find_if(ordered.begin(), ordered.end(), isVerticalSlider);
			if (firstVertical != ordered.end())
			{
				std::stable_partition(firstVertical, ordered.end(), isVerticalSlider);
			}

			for (const int index : ordered)
			{
				Entry entry = rawEntries[static_cast<std::size_t>(index)];
				entry.group = groupPath;
				entry.label = humanizeControlLabel(
					shortDisplayLabel(entry.name, familyPrefix, groupPath, commonPrefix, topGroup),
					entry.name, groupPath, topGroup);
				entry.searchKey = (entry.name + QLatin1Char(' ') + entry.unit
					+ QLatin1Char(' ') + entry.group).toLower();
				m_entries.push_back(std::move(entry));
			}
		};

		for (const QString& topGroup : topGroupOrder)
		{
			const auto groupIt = entriesByTopGroup.constFind(topGroup);
			if (groupIt == entriesByTopGroup.cend() || groupIt.value().empty()) { continue; }
			const std::vector<int>& groupEntries = groupIt.value();
			const int groupSize = static_cast<int>(groupEntries.size());
			const QString groupPath = humanizeGroupPath(topGroup);

			QHash<QString, int> prefixCounts;
			QHash<QString, QString> prefixDisplay;
			std::vector<QStringList> entryPrefixes(static_cast<std::size_t>(groupSize));
			for (int position = 0; position < groupSize; ++position)
			{
				const int index = groupEntries[static_cast<std::size_t>(position)];
				const QString& name = rawEntries[static_cast<std::size_t>(index)].name;
				const QStringList words = lowercaseWords(name);
				const int maxPrefixTokens = std::min(5, static_cast<int>(words.size()) - 1);
				const QStringList display = name.split(QLatin1Char(' '), Qt::SkipEmptyParts);
				for (int length = 2; length <= maxPrefixTokens; ++length)
				{
					const QString key = words.mid(0, length).join(QLatin1Char(' '));
					++prefixCounts[key];
					if (!prefixDisplay.contains(key))
					{
						prefixDisplay.insert(key, display.mid(0, length).join(QLatin1Char(' ')));
					}
					entryPrefixes[static_cast<std::size_t>(position)].append(key);
				}
			}

			const int maxFamilySize = std::max(2, groupSize <= 32 ? groupSize / 2 : groupSize / 3);
			QHash<QString, std::vector<int>> families;
			QHash<QString, int> familyFirstIndex;
			std::vector<int> leftovers;
			int firstLeftoverPosition = groupSize;
			for (int position = 0; position < groupSize; ++position)
			{
				const int index = groupEntries[static_cast<std::size_t>(position)];
				QString bestPrefix;
				int bestScore = -1;
				for (const QString& prefix : entryPrefixes[static_cast<std::size_t>(position)])
				{
					const int count = prefixCounts.value(prefix);
					if (count < 2 || count > maxFamilySize) { continue; }
					const int score = count * 100
						+ static_cast<int>(prefix.count(QLatin1Char(' '))) + 1;
					if (score > bestScore)
					{
						bestScore = score;
						bestPrefix = prefix;
					}
				}
				if (bestPrefix.isEmpty())
				{
					if (leftovers.empty()) { firstLeftoverPosition = position; }
					leftovers.push_back(index);
					continue;
				}
				if (!families.contains(bestPrefix)) { familyFirstIndex.insert(bestPrefix, position); }
				families[bestPrefix].push_back(index);
			}

			const double coverage = groupSize > 0
				? static_cast<double>(groupSize - static_cast<int>(leftovers.size())) / groupSize
				: 0.0;
			if (families.size() >= 2 && coverage >= 0.6)
			{
				struct Bucket
				{
					QString label;
					std::vector<int> indices;
					int firstIndex = 0;
				};
				std::vector<Bucket> buckets;
				buckets.reserve(families.size() + 1);
				for (auto familyIt = families.cbegin(); familyIt != families.cend(); ++familyIt)
				{
					buckets.push_back({prefixDisplay.value(familyIt.key(), familyIt.key()),
						familyIt.value(), familyFirstIndex.value(familyIt.key(), groupSize)});
				}
				if (!leftovers.empty())
				{
					const QString label = topGroup.contains(QStringLiteral("global"), Qt::CaseInsensitive)
						? QStringLiteral("Global")
						: QStringLiteral("General");
					buckets.push_back({label, leftovers, firstLeftoverPosition});
				}
				std::stable_sort(buckets.begin(), buckets.end(),
					[](const Bucket& a, const Bucket& b) { return a.firstIndex < b.firstIndex; });
				for (const Bucket& bucket : buckets)
				{
					appendBucket(bucket.indices,
						groupPath + QStringLiteral(" / ") + humanizeSectionLabel(bucket.label),
						topGroup, bucket.label);
				}
			}
			else
			{
				appendBucket(groupEntries, groupPath, topGroup, QString());
			}
			m_groupOrder.append(topGroup);
		}

		int sortIndex = 0;
		for (auto& entry : m_entries)
		{
			entry.sortKey = QStringLiteral("%1").arg(sortIndex++, 6, 10, QLatin1Char('0'));
		}
	}

	rebuildGroupCombo();
	m_scaffold->setSearchVisible(static_cast<int>(m_entries.size()) >= SearchThreshold);
	rebuildVisibleControls();
	if (m_bridge && isVisible()) { m_syncTimer->start(); }
	else { m_syncTimer->stop(); }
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
	auto* combo = m_scaffold->groupCombo();
	const QSignalBlocker blocker(combo);
	combo->clear();

	if (m_groupOrder.size() < 2)
	{
		combo->hide();
		return;
	}

	QHash<QString, int> counts;
	for (const auto& entry : m_entries) { ++counts[entry.topGroup]; }

	combo->addItem(tr("All groups (%1)").arg(m_entries.size()), QString());
	for (const QString& group : m_groupOrder)
	{
		combo->addItem(
			QStringLiteral("%1 (%2)").arg(humanizeGroupPath(group)).arg(counts.value(group)),
			group);
	}
	combo->setCurrentIndex(0);
	combo->show();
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
		? entry.name
		: QStringLiteral("%1 (%2)").arg(entry.name, entry.unit);

	auto* box = new QWidget(m_gridContainer);
	box->setObjectName(entry.sortKey);
	box->setToolTip(tooltip);
	auto* boxLayout = new QHBoxLayout(box);
	boxLayout->setContentsMargins(2, 2, 2, 2);
	boxLayout->setSpacing(2);

	const auto style = m_bridge->parameterControlStyle(entry.paramIndex);

	if (auto* boolModel = dynamic_cast<BoolModel*>(model))
	{
		auto* wrap = new QWidget(box);
		auto* vbox = new QVBoxLayout(wrap);
		vbox->setContentsMargins(0, 0, 0, 0);
		vbox->setSpacing(3);

		auto* toggle = new LedCheckBox(QString(), wrap, entry.name, LedCheckBox::LedColor::Green, false);
		toggle->setModel(boolModel);
		toggle->setToolTip(tooltip);
		toggle->setAccessibleName(entry.name);

		auto* lbl = new QLabel(shortLabel, wrap);
		lbl->setAlignment(Qt::AlignHCenter | Qt::AlignTop);
		lbl->setFont(labelFont);
		lbl->setToolTip(tooltip);

		vbox->addWidget(toggle, 0, Qt::AlignHCenter);
		vbox->addWidget(lbl, 0, Qt::AlignHCenter);
		boxLayout->addWidget(wrap, 0, Qt::AlignCenter);
	}
	else if (auto* intModel = dynamic_cast<IntModel*>(model))
	{
		if (style == MxmPluginBridge::ParameterControlStyle::SegmentedSelector
			|| style == MxmPluginBridge::ParameterControlStyle::ComboBox)
		{
			const QStringList choices = m_bridge->parameterChoices(entry.paramIndex);
			auto* wrap = new QWidget(box);
			auto* vbox = new QVBoxLayout(wrap);
			vbox->setContentsMargins(0, 0, 0, 0);
			vbox->setSpacing(3);
			bool created = false;

			if (style == MxmPluginBridge::ParameterControlStyle::SegmentedSelector && !choices.isEmpty())
			{
				auto* selector = new NeoMultiSwitch(choices, shortLabel, wrap, entry.name);
				selector->setModel(intModel);
				selector->setToolTip(tooltip);
				selector->setAccessibleName(entry.name);
				vbox->addWidget(selector, 0, Qt::AlignHCenter);
				created = true;
			}
			else if (auto* comboModel = dynamic_cast<ComboBoxModel*>(model))
			{
				auto* combo = new ComboBox(wrap, entry.name);
				combo->setModel(comboModel);
				combo->setToolTip(tooltip);
				combo->setAccessibleName(entry.name);
				const QFontMetrics comboMetrics(labelFont);
				int maxChoiceWidth = 0;
				for (int i = 0; i < comboModel->size(); ++i)
				{
					maxChoiceWidth = std::max(maxChoiceWidth,
						comboMetrics.horizontalAdvance(comboModel->itemText(i)));
				}
				combo->setFixedWidth(std::clamp(maxChoiceWidth + 32, 76, 152));

				auto* lbl = new QLabel(shortLabel, wrap);
				lbl->setAlignment(Qt::AlignHCenter | Qt::AlignTop);
				lbl->setFont(labelFont);
				lbl->setToolTip(tooltip);

				vbox->addWidget(combo, 0, Qt::AlignHCenter);
				vbox->addWidget(lbl, 0, Qt::AlignHCenter);
				created = true;
			}
			if (created)
			{
				boxLayout->addWidget(wrap, 0, Qt::AlignCenter);
			}
			else
			{
				delete wrap;
			}
		}
		else
		{
			const int32_t steps = m_bridge->parameterStepCount(entry.paramIndex);
			int displayOffset = 0;
			if (m_bridge->plugin())
			{
				const QString minText = m_bridge->plugin()
					->formatParameterValue(m_bridge->parameterId(entry.paramIndex), 0.0f)
					.trimmed();
				bool ok = false;
				const int parsed = minText.toInt(&ok);
				if (ok && minText == QString::number(parsed))
				{
					displayOffset = parsed;
				}
			}
			const int maxValue = static_cast<int>(steps);
			const int maxAbs = std::max({1, std::abs(displayOffset),
				std::abs(displayOffset + maxValue), maxValue});
			int digits = std::clamp(
				static_cast<int>(std::floor(std::log10(static_cast<double>(maxAbs)))) + 1, 1, 5);
			if (displayOffset < 0)
			{
				++digits;
			}

			auto* spin = new LcdSpinBox(digits, box, entry.name);
			spin->setModel(intModel);
			spin->setDisplayOffset(displayOffset);
			spin->setLabel(shortLabel);
			spin->setToolTip(tooltip);
			spin->setAccessibleName(entry.name);
			spin->update();
			boxLayout->addWidget(spin, 0, Qt::AlignCenter);
		}
	}
	else if (auto* floatModel = dynamic_cast<FloatModel*>(model))
	{
		if (style == MxmPluginBridge::ParameterControlStyle::HorizontalSlider
			|| style == MxmPluginBridge::ParameterControlStyle::VerticalSlider)
		{
			const auto orientation = style == MxmPluginBridge::ParameterControlStyle::VerticalSlider
				? NeoSlider::Orientation::Vertical
				: NeoSlider::Orientation::Horizontal;
			auto* slider = new NeoSlider(shortLabel, orientation, box, entry.name);
			slider->setModel(floatModel);
			slider->setValueFormatter([bridge = m_bridge, paramIndex = entry.paramIndex](float)
			{
				return bridge->parameterDisplayText(paramIndex);
			});
			slider->setHintText(entry.name + QStringLiteral(": "),
				entry.unit.isEmpty() ? QString() : QLatin1Char(' ') + entry.unit);
			slider->setToolTip(tooltip);
			slider->setAccessibleName(entry.name);
			boxLayout->addWidget(slider, 0, Qt::AlignCenter);
		}
		else
		{
			auto* knob = new Knob(KnobType::Bright26, shortLabel, SMALL_FONT_SIZE, box, entry.name);
			knob->setModel(floatModel);
			knob->setHintText(entry.name + QStringLiteral(": "),
				entry.unit.isEmpty() ? QString() : QLatin1Char(' ') + entry.unit);
			knob->setToolTip(tooltip);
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
		if (QWidget* w = item->widget())
		{
			w->hide();
		}
		delete item;
	}

	const QString needle = m_scaffold->filterText().trimmed().toLower();
	m_matchedCount = 0;
	m_renderedCount = 0;

	for (auto& entry : m_entries)
	{
		const bool groupMatch = m_activeGroupFilter.isEmpty()
			|| entry.topGroup == m_activeGroupFilter;
		const bool textMatch = needle.isEmpty() || entry.searchKey.contains(needle);
		if (!groupMatch || !textMatch) { continue; }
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
		if (m_entries.empty())
		{
			m_emptyLabel->setText(m_emptyText.isEmpty()
				? tr("This plugin exposes no automatable parameters.")
				: m_emptyText);
		}
		else
		{
			m_emptyLabel->setText(tr("No controls match \"%1\".").arg(m_scaffold->filterText().trimmed()));
		}
	}

	const bool hasMore = m_matchedCount > m_renderedCount;
	m_moreBar->setVisible(hasMore);
	if (hasMore)
	{
		m_moreLabel->setText(tr("Showing %1 of %2 — filter to narrow")
			.arg(m_renderedCount)
			.arg(m_matchedCount));
	}

	m_gridLayout->invalidate();
	m_gridLayout->activate();
	m_gridContainer->updateGeometry();
	m_scrollArea->updateGeometry();
}

void PluginParameterPanel::syncBridge()
{
	if (m_bridge)
	{
		m_bridge->syncGuiThread();
	}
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
