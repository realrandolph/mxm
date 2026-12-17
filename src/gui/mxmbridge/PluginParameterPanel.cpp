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

#include <QAction>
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
#include "embed.h"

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

QString humanizeSectionLabel(const QString& label)
{
	QStringList tokens = displayTokens(label);
	QStringList humanized;
	for (int i = 0; i < tokens.size();)
	{
		const QString a = tokens[i].toLower();
		const QString b = i + 1 < tokens.size() ? tokens[i + 1].toLower() : QString();
		if (i + 1 < tokens.size() && a == QStringLiteral("amp") && b == QStringLiteral("eg"))
		{
			humanized << QStringLiteral("Amplitude") << QStringLiteral("Envelope");
			i += 2;
			continue;
		}
		if (i + 1 < tokens.size() && a == QStringLiteral("filter") && b == QStringLiteral("eg"))
		{
			humanized << QStringLiteral("Filter") << QStringLiteral("Envelope");
			i += 2;
			continue;
		}
		if (a == QStringLiteral("osc"))
		{
			humanized << QStringLiteral("Oscillator");
		}
		else if (a == QStringLiteral("lfos"))
		{
			humanized << QStringLiteral("Low-Frequency") << QStringLiteral("Oscillators");
		}
		else if (a == QStringLiteral("lfo"))
		{
			humanized << QStringLiteral("Low-Frequency") << QStringLiteral("Oscillator");
		}
		else if (a == QStringLiteral("feg"))
		{
			humanized << QStringLiteral("Filter") << QStringLiteral("Envelope");
		}
		else if (a == QStringLiteral("eg"))
		{
			humanized << QStringLiteral("Envelope");
		}
		else if (a == QStringLiteral("amp"))
		{
			humanized << QStringLiteral("Amplitude");
		}
		else if (a == QStringLiteral("fx"))
		{
			humanized << QStringLiteral("Effects");
		}
		else if (a == QStringLiteral("param"))
		{
			humanized << QStringLiteral("Parameter");
		}
		else if (a == QStringLiteral("mod"))
		{
			humanized << QStringLiteral("Modulation");
		}
		else
		{
			humanized << tokens[i];
		}
		++i;
	}
	const QString result = humanized.join(QLatin1Char(' '));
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
	QStringList tokens = displayTokens(label);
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

	const auto lowerAt = [&tokens](int index)
	{
		return tokens[index].toLower();
	};

	QStringList humanized;
	for (int i = 0; i < tokens.size();)
	{
		const int remaining = tokens.size() - i;
		if (remaining >= 3 && lowerAt(i) == QStringLiteral("feg")
			&& lowerAt(i + 1) == QStringLiteral("mod")
			&& lowerAt(i + 2) == QStringLiteral("amount"))
		{
			humanized << QStringLiteral("Filter") << QStringLiteral("Envelope") << QStringLiteral("Amount");
			i += 3;
			continue;
		}
		if (remaining >= 3 && lowerAt(i) == QStringLiteral("fx")
			&& lowerAt(i + 1) == QStringLiteral("chain")
			&& lowerAt(i + 2) == QStringLiteral("bypass"))
		{
			humanized << QStringLiteral("Effects") << QStringLiteral("Chain") << QStringLiteral("Bypass");
			i += 3;
			continue;
		}
		if (remaining >= 2)
		{
			const QString a = lowerAt(i);
			const QString b = lowerAt(i + 1);
			if (a == QStringLiteral("amp") && b == QStringLiteral("eg"))
			{
				humanized << QStringLiteral("Amplitude") << QStringLiteral("Envelope");
				i += 2;
				continue;
			}
			if (a == QStringLiteral("filter") && b == QStringLiteral("eg"))
			{
				humanized << QStringLiteral("Filter") << QStringLiteral("Envelope");
				i += 2;
				continue;
			}
			if (a == QStringLiteral("midi") && b == QStringLiteral("cc"))
			{
				humanized << QStringLiteral("MIDI") << QStringLiteral("Control") << QStringLiteral("Change");
				i += 2;
				continue;
			}
			if ((a == QStringLiteral("attack") || a == QStringLiteral("decay")
					|| a == QStringLiteral("release")) && b == QStringLiteral("shape"))
			{
				humanized << tokens[i] << QStringLiteral("Curve");
				i += 2;
				continue;
			}
			if (a == QStringLiteral("unison") && b == QStringLiteral("detune"))
			{
				humanized << QStringLiteral("Unison") << QStringLiteral("Detuning");
				i += 2;
				continue;
			}
			if (a == QStringLiteral("sub") && b == QStringLiteral("mix"))
			{
				humanized << QStringLiteral("Sub") << QStringLiteral("Oscillator") << QStringLiteral("Mix");
				i += 2;
				continue;
			}
			if (a == QStringLiteral("fx") && b == QStringLiteral("type"))
			{
				humanized << QStringLiteral("Effect") << QStringLiteral("Type");
				i += 2;
				continue;
			}
			if (a == QStringLiteral("fx") && b == QStringLiteral("disable"))
			{
				humanized << QStringLiteral("Disable") << QStringLiteral("Effects");
				i += 2;
				continue;
			}
			if (a == QStringLiteral("global") && b == QStringLiteral("volume"))
			{
				humanized << QStringLiteral("Master") << QStringLiteral("Volume");
				i += 2;
				continue;
			}
			if (a == QStringLiteral("send") && b == QStringLiteral("fx"))
			{
				humanized << QStringLiteral("Send") << QStringLiteral("Effects");
				i += 2;
				continue;
			}
			if (a == QStringLiteral("fm") && b == QStringLiteral("routing"))
			{
				humanized << QStringLiteral("Frequency") << QStringLiteral("Modulation") << QStringLiteral("Routing");
				i += 2;
				continue;
			}
			if (a == QStringLiteral("fm") && b == QStringLiteral("depth"))
			{
				humanized << QStringLiteral("Frequency") << QStringLiteral("Modulation") << QStringLiteral("Depth");
				i += 2;
				continue;
			}
		}

		const QString token = lowerAt(i);
		if (token == QStringLiteral("param"))
		{
			humanized << QStringLiteral("Parameter");
		}
		else if (token == QStringLiteral("params"))
		{
			humanized << QStringLiteral("Parameters");
		}
		else if (token == QStringLiteral("osc"))
		{
			humanized << QStringLiteral("Oscillator");
		}
		else if (token == QStringLiteral("lfos"))
		{
			humanized << QStringLiteral("Low") << QStringLiteral("Frequency") << QStringLiteral("Oscillators");
		}
		else if (token == QStringLiteral("lfo"))
		{
			humanized << QStringLiteral("Low") << QStringLiteral("Frequency") << QStringLiteral("Oscillator");
		}
		else if (token == QStringLiteral("feg"))
		{
			humanized << QStringLiteral("Filter") << QStringLiteral("Envelope");
		}
		else if (token == QStringLiteral("eg"))
		{
			humanized << QStringLiteral("Envelope");
		}
		else if (token == QStringLiteral("env"))
		{
			humanized << QStringLiteral("Envelope");
		}
		else if (token == QStringLiteral("mod"))
		{
			humanized << QStringLiteral("Modulation");
		}
		else if (token == QStringLiteral("fx"))
		{
			humanized << QStringLiteral("Effects");
		}
		else if (token == QStringLiteral("freq"))
		{
			humanized << QStringLiteral("Frequency");
		}
		else if (token == QStringLiteral("vol"))
		{
			humanized << QStringLiteral("Volume");
		}
		else if (token == QStringLiteral("eq"))
		{
			humanized << QStringLiteral("Equalizer");
		}
		else if (token == QStringLiteral("sync"))
		{
			humanized << QStringLiteral("Synchronization");
		}
		else if (token == QStringLiteral("keytrack"))
		{
			humanized << QStringLiteral("Keyboard") << QStringLiteral("Tracking");
		}
		else if (token == QStringLiteral("unipolar"))
		{
			humanized << QStringLiteral("Positive") << QStringLiteral("Only");
		}
		else if (token == QStringLiteral("deform"))
		{
			humanized << QStringLiteral("Wave") << QStringLiteral("Shape");
		}
		else if (token == QStringLiteral("highpass"))
		{
			humanized << QStringLiteral("High-Pass") << QStringLiteral("Filter");
		}
		else if (token == QStringLiteral("lowpass"))
		{
			humanized << QStringLiteral("Low-Pass") << QStringLiteral("Filter");
		}
		else if (token == QStringLiteral("bandpass"))
		{
			humanized << QStringLiteral("Band-Pass") << QStringLiteral("Filter");
		}
		else if (token == QStringLiteral("hpf"))
		{
			humanized << QStringLiteral("High-Pass") << QStringLiteral("Filter");
		}
		else if (token == QStringLiteral("lpf"))
		{
			humanized << QStringLiteral("Low-Pass") << QStringLiteral("Filter");
		}
		else if (token == QStringLiteral("bpf"))
		{
			humanized << QStringLiteral("Band-Pass") << QStringLiteral("Filter");
		}
		else if (token == QStringLiteral("detune"))
		{
			humanized << QStringLiteral("Detuning");
		}
		else if (token == QStringLiteral("cutoff"))
		{
			humanized << QStringLiteral("Cutoff") << QStringLiteral("Frequency");
		}
		else if (token == QStringLiteral("amp"))
		{
			humanized << QStringLiteral("Amplitude");
		}
		else if (token == QStringLiteral("fm"))
		{
			humanized << QStringLiteral("Frequency") << QStringLiteral("Modulation");
		}
		else if (token == QStringLiteral("pan"))
		{
			humanized << QStringLiteral("Stereo") << QStringLiteral("Panning");
		}
		else if (token == QStringLiteral("route") && contextHas({"mixer", "mix"}))
		{
			humanized << QStringLiteral("Output") << QStringLiteral("Routing");
		}
		else if (token == QStringLiteral("voices") && tokens.size() == 2
			&& lowerAt(0) == QStringLiteral("unison"))
		{
			humanized << QStringLiteral("Voice") << QStringLiteral("Count");
		}
		else
		{
			humanized << tokens[i];
		}
		++i;
	}

	if (tokens.size() == 1 && tokens.front().compare(QStringLiteral("type"), Qt::CaseInsensitive) == 0)
	{
		if (filterContext)
		{
			return QStringLiteral("Filter Type");
		}
		if (oscillatorContext)
		{
			return QStringLiteral("Waveform Type");
		}
		if (lfoContext)
		{
			return QStringLiteral("Waveform");
		}
		if (effectContext)
		{
			return QStringLiteral("Effect Type");
		}
		if (envelopeContext)
		{
			return QStringLiteral("Envelope Type");
		}
	}
	if (tokens.size() == 1 && tokens.front().compare(QStringLiteral("subtype"), Qt::CaseInsensitive) == 0
		&& filterContext)
	{
		return QStringLiteral("Filter Subtype");
	}
	if (tokens.size() == 1 && tokens.front().compare(QStringLiteral("shape"), Qt::CaseInsensitive) == 0
		&& oscillatorContext)
	{
		return QStringLiteral("Wave Shape");
	}
	if (tokens.size() >= 2 && tokens.front().compare(QStringLiteral("width"), Qt::CaseInsensitive) == 0
		&& oscillatorContext)
	{
		humanized = QStringList{QStringLiteral("Pulse"), QStringLiteral("Width")}
			+ humanized.mid(1);
	}
	else if (tokens.size() == 1 && tokens.front().compare(QStringLiteral("width"), Qt::CaseInsensitive) == 0)
	{
		return QStringLiteral("Stereo Width");
	}
	if (tokens.size() == 1 && tokens.front().compare(QStringLiteral("volume"), Qt::CaseInsensitive) == 0
		&& globalContext && fullName.contains(QStringLiteral("global volume"), Qt::CaseInsensitive))
	{
		return QStringLiteral("Master Volume");
	}
	if (tokens.size() >= 2 && tokens.front().compare(QStringLiteral("return"), Qt::CaseInsensitive) == 0
		&& contextHas({"send"}))
	{
		humanized = QStringList{QStringLiteral("Send")} + humanized;
	}

	const QString result = humanized.join(QLatin1Char(' '));
	return result.isEmpty() ? label : result;
}

QString semanticCategoryFor(const QString& name, const QString& unit)
{
	const QStringList words = lowercaseWords(name + QLatin1Char(' ') + unit);
	const auto hasAny = [&words](std::initializer_list<const char*> candidates)
	{
		for (const char* candidate : candidates)
		{
			if (words.contains(QString::fromLatin1(candidate)))
			{
				return true;
			}
		}
		return false;
	};

	if (hasAny({"midi", "cc", "program", "bank"}))
	{
		return QStringLiteral("MIDI & Mapping");
	}
	if (hasAny({"bypass", "global", "master", "polyphony", "scene", "split", "character"}))
	{
		return QStringLiteral("Global & Controls");
	}
	if (hasAny({"attack", "decay", "sustain", "release", "envelope", "adsr", "eg"}))
	{
		return QStringLiteral("Envelope");
	}
	if (hasAny({"filter", "cutoff", "resonance", "resonant", "lpf", "hpf", "bpf",
		"lowpass", "highpass", "bandpass", "notch"}))
	{
		return QStringLiteral("Filter");
	}
	if (hasAny({"osc", "oscillator", "pitch", "octave", "tune", "detune", "wave",
		"waveform", "wavetable", "fm", "sync", "noise", "unison", "sub"}))
	{
		return QStringLiteral("Oscillator");
	}
	if (hasAny({"volume", "gain", "level", "pan", "balance", "width", "mix", "send",
		"return", "mute", "solo", "route", "routing"}))
	{
		return QStringLiteral("Mixer & Levels");
	}
	if (hasAny({"lfo", "modulation", "modulator", "tremolo", "vibrato", "rate",
		"phase", "trigger", "unipolar"}))
	{
		return QStringLiteral("Modulation & LFO");
	}
	if (hasAny({"fx", "effect", "reverb", "delay", "chorus", "flanger", "phaser",
		"distortion", "drive", "compressor", "threshold", "ratio", "eq", "band",
		"wet", "dry"}))
	{
		return QStringLiteral("Effects");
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

	auto* rootLayout = new QVBoxLayout(this);
	rootLayout->setContentsMargins(6, 6, 6, 4);
	rootLayout->setSpacing(6);

	m_headerLayout = new QHBoxLayout();
	m_headerLayout->setContentsMargins(0, 0, 0, 0);
	m_headerLayout->setSpacing(6);

	m_searchEdit = new QLineEdit(this);
	m_searchEdit->setPlaceholderText(tr("Filter controls..."));
	m_searchEdit->setClearButtonEnabled(true);
	m_searchEdit->addAction(embed::getIconPixmap("zoom"), QLineEdit::LeadingPosition);
	m_searchEdit->setFont(adjustedToPixelSize(m_searchEdit->font(), SMALL_FONT_SIZE));
	m_searchEdit->setMinimumWidth(110);
	m_searchEdit->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
	m_searchEdit->setToolTip(tr("Filter visible plugin parameters by name or unit"));
	m_searchEdit->setAccessibleName(tr("Filter plugin controls"));
	connect(m_searchEdit, &QLineEdit::textChanged, this, [this](const QString&)
	{
		m_displayLimit = DefaultBatchSize;
		rebuildVisibleControls();
	});

	m_headerSpacer = new QWidget(this);
	m_headerSpacer->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Ignored);
	m_headerSpacer->setFixedHeight(0);

	m_groupCombo = new QComboBox(this);
	m_groupCombo->setFont(adjustedToPixelSize(m_groupCombo->font(), SMALL_FONT_SIZE));
	m_groupCombo->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
	m_groupCombo->setMinimumContentsLength(10);
	m_groupCombo->setMaximumWidth(145);
	m_groupCombo->setToolTip(tr("Jump to or filter by plugin parameter group"));
	m_groupCombo->setAccessibleName(tr("Parameter group filter"));
	m_groupCombo->hide();
	connect(m_groupCombo, qOverload<int>(&QComboBox::currentIndexChanged), this,
		[this](int idx)
		{
			m_activeGroupFilter = (idx >= 0) ? m_groupCombo->itemData(idx).toString() : QString();
			m_displayLimit = DefaultBatchSize;
			rebuildVisibleControls();
		});

	m_headerLayout->addWidget(m_searchEdit, 1);
	m_headerLayout->addWidget(m_groupCombo, 0);
	m_headerLayout->addWidget(m_headerSpacer, 1);
	rootLayout->addLayout(m_headerLayout, 0);

	m_subHeaderLayout = new QVBoxLayout();
	m_subHeaderLayout->setContentsMargins(0, 0, 0, 0);
	m_subHeaderLayout->setSpacing(4);
	rootLayout->addLayout(m_subHeaderLayout, 0);

	m_gridContainer = new QWidget(this);
	m_gridContainer->setFocusPolicy(Qt::StrongFocus);
	m_gridLayout = new ControlLayout(m_gridContainer);

	m_scrollArea = new ControlScrollArea(this);
	m_scrollArea->setWidget(m_gridContainer);
	rootLayout->addWidget(m_scrollArea, 1);

	m_emptyLabel = new QLabel(this);
	m_emptyLabel->setAlignment(Qt::AlignCenter);
	m_emptyLabel->setWordWrap(true);
	m_emptyLabel->setFont(adjustedToPixelSize(m_emptyLabel->font(), SMALL_FONT_SIZE));
	m_emptyLabel->setStyleSheet(QStringLiteral("color: #9aa6b8; padding: 14px 8px;"));
	m_emptyLabel->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
	m_emptyLabel->hide();
	rootLayout->addWidget(m_emptyLabel, 1);

	m_moreBar = new QWidget(this);
	auto* moreLayout = new QHBoxLayout(m_moreBar);
	moreLayout->setContentsMargins(2, 0, 2, 0);
	moreLayout->setSpacing(6);

	m_moreLabel = new QLabel(m_moreBar);
	m_moreLabel->setFont(adjustedToPixelSize(m_moreLabel->font(), SMALL_FONT_SIZE));
	m_moreLabel->setStyleSheet(QStringLiteral("color: #9aa6b8;"));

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

	updateHeaderSearchVisibility();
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

void PluginParameterPanel::setFilterText(const QString& text)
{
	if (m_searchEdit)
	{
		m_searchEdit->setText(text);
	}
}

QString PluginParameterPanel::filterText() const
{
	return m_searchEdit ? m_searchEdit->text() : QString();
}

void PluginParameterPanel::setGroupFilter(const QString& group)
{
	m_activeGroupFilter = group.trimmed();
	if (m_groupCombo)
	{
		const QSignalBlocker blocker(m_groupCombo);
		const int idx = m_groupCombo->findData(m_activeGroupFilter);
		m_groupCombo->setCurrentIndex(idx >= 0 ? idx : 0);
	}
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

	if (m_searchEdit)
	{
		const QSignalBlocker blocker(m_searchEdit);
		m_searchEdit->clear();
	}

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
			const QString topGroup = inferred
				? semanticCategoryFor(name, unit)
				: normalized;
			if (inferred)
			{
				if (!inferredGroupOrder.contains(topGroup))
				{
					inferredGroupOrder.append(topGroup);
				}
			}
			else if (!pluginGroupOrder.contains(topGroup))
			{
				pluginGroupOrder.append(topGroup);
			}
			Entry entry;
			entry.paramIndex = i;
			entry.name = name;
			entry.label = name;
			entry.unit = unit;
			entry.topGroup = topGroup;
			entry.group = topGroup;
			entry.searchKey = (name + QLatin1Char(' ') + unit + QLatin1Char(' ') + topGroup).toLower();
			entry.verticalSlider = m_bridge->parameterControlStyle(i)
				== MxmPluginBridge::ParameterControlStyle::VerticalSlider;
			rawEntries.push_back(std::move(entry));
		}

		std::stable_sort(inferredGroupOrder.begin(), inferredGroupOrder.end(),
			[](const QString& a, const QString& b)
			{
				const int rankA = semanticCategoryRank(a);
				const int rankB = semanticCategoryRank(b);
				if (rankA != rankB) { return rankA < rankB; }
				return a < b;
			});
		QStringList topGroupOrder = pluginGroupOrder;
		for (const QString& group : inferredGroupOrder)
		{
			if (!topGroupOrder.contains(group))
			{
				topGroupOrder.append(group);
			}
		}

		QHash<QString, std::vector<int>> entriesByTopGroup;
		for (int i = 0; i < static_cast<int>(rawEntries.size()); ++i)
		{
			entriesByTopGroup[rawEntries[static_cast<std::size_t>(i)].topGroup].push_back(i);
		}

		const auto appendBucket = [&](const std::vector<int>& bucket,
			const QString& groupPath, const QString& topGroup, const QString& familyPrefix)
		{
			QStringList commonPrefix;
			int minTokenCount = std::numeric_limits<int>::max();
			for (std::size_t i = 0; i < bucket.size(); ++i)
			{
				const QStringList tokens = displayTokens(
					rawEntries[static_cast<std::size_t>(bucket[i])].name);
				if (i == 0)
				{
					commonPrefix = tokens;
				}
				minTokenCount = std::min(minTokenCount, static_cast<int>(tokens.size()));
				int matching = 0;
				while (matching < commonPrefix.size() && matching < tokens.size()
					&& commonPrefix[matching].compare(tokens[matching], Qt::CaseInsensitive) == 0)
				{
					++matching;
				}
				if (matching < commonPrefix.size())
				{
					commonPrefix = commonPrefix.mid(0, matching);
				}
			}
			if (bucket.size() < 2 || minTokenCount <= 1)
			{
				commonPrefix.clear();
			}
			else if (commonPrefix.size() >= minTokenCount)
			{
				commonPrefix = commonPrefix.mid(0, minTokenCount - 1);
			}

			std::vector<int> ordered = bucket;
			bool hasVertical = false;
			for (const int index : ordered)
			{
				if (rawEntries[static_cast<std::size_t>(index)].verticalSlider)
				{
					hasVertical = true;
					break;
				}
			}
			if (hasVertical)
			{
				std::vector<int> reordered;
				reordered.reserve(ordered.size());
				bool inserted = false;
				for (const int index : ordered)
				{
					if (rawEntries[static_cast<std::size_t>(index)].verticalSlider)
					{
						if (!inserted)
						{
							for (const int verticalIndex : ordered)
							{
								if (rawEntries[static_cast<std::size_t>(verticalIndex)].verticalSlider)
								{
									reordered.push_back(verticalIndex);
								}
							}
							inserted = true;
						}
						continue;
					}
					reordered.push_back(index);
				}
				ordered = std::move(reordered);
			}
			for (const int index : ordered)
			{
				Entry entry = rawEntries[static_cast<std::size_t>(index)];
				entry.group = groupPath;
				entry.label = humanizeControlLabel(
					shortDisplayLabel(entry.name, familyPrefix, groupPath,
						commonPrefix, topGroup),
					entry.name, groupPath, topGroup);
				entry.searchKey = (entry.name + QLatin1Char(' ') + entry.unit
					+ QLatin1Char(' ') + entry.group).toLower();
				m_entries.push_back(std::move(entry));
			}
		};

		for (const QString& topGroup : topGroupOrder)
		{
			const auto groupIt = entriesByTopGroup.constFind(topGroup);
			if (groupIt == entriesByTopGroup.cend() || groupIt.value().empty())
			{
				continue;
			}
			const std::vector<int>& groupEntries = groupIt.value();
			const int groupSize = static_cast<int>(groupEntries.size());

			QHash<QString, QString> prefixDisplay;
			QHash<QString, int> prefixCounts;
			QHash<int, QStringList> entryPrefixes;
			for (const int index : groupEntries)
			{
				const QStringList tokens = lowercaseWords(rawEntries[static_cast<std::size_t>(index)].name);
				const int maxPrefixTokens = std::min(5, static_cast<int>(tokens.size()) - 1);
				for (int length = 2; length <= maxPrefixTokens; ++length)
				{
					const QString key = tokens.mid(0, length).join(QLatin1Char(' '));
					++prefixCounts[key];
					if (!prefixDisplay.contains(key))
					{
						prefixDisplay.insert(key,
							rawEntries[static_cast<std::size_t>(index)].name
								.split(QLatin1Char(' '), Qt::SkipEmptyParts)
								.mid(0, length).join(QLatin1Char(' ')));
					}
					entryPrefixes[index].append(key);
				}
			}

			const int maxFamilySize = std::max(2, groupSize <= 32 ? groupSize / 2 : groupSize / 3);
			QHash<QString, std::vector<int>> families;
			QHash<QString, int> familyFirstIndex;
			std::vector<int> leftovers;
			int familyEntryCount = 0;
			for (int position = 0; position < groupSize; ++position)
			{
				const int index = groupEntries[static_cast<std::size_t>(position)];
				QString bestPrefix;
				int bestScore = -1;
				for (const QString& prefix : entryPrefixes.value(index))
				{
					const int count = prefixCounts.value(prefix);
					if (count < 2 || count > maxFamilySize)
					{
						continue;
					}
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
					leftovers.push_back(index);
				}
				else
				{
					if (!families.contains(bestPrefix))
					{
						familyFirstIndex.insert(bestPrefix, position);
					}
					families[bestPrefix].push_back(index);
					++familyEntryCount;
				}
			}

			const double coverage = groupSize > 0
				? static_cast<double>(familyEntryCount) / groupSize
				: 0.0;
			const bool split = families.size() >= 2 && coverage >= 0.6;

			if (split)
			{
				struct Bucket
				{
					QString label;
					QString prefix;
					std::vector<int> indices;
					int firstIndex = 0;
				};
				std::vector<Bucket> buckets;
				for (auto familyIt = families.begin(); familyIt != families.end(); ++familyIt)
				{
					Bucket bucket;
					bucket.label = prefixDisplay.value(familyIt.key(), familyIt.key());
					bucket.prefix = bucket.label;
					bucket.indices = familyIt.value();
					bucket.firstIndex = familyFirstIndex.value(familyIt.key(), groupSize);
					buckets.push_back(std::move(bucket));
				}
				if (!leftovers.empty())
				{
					Bucket bucket;
					bucket.label = topGroup.contains(QStringLiteral("global"), Qt::CaseInsensitive)
						? QStringLiteral("Global")
						: QStringLiteral("General");
					bucket.indices = leftovers;
					bucket.firstIndex = groupSize;
					for (int position = 0; position < groupSize; ++position)
					{
						const int index = groupEntries[static_cast<std::size_t>(position)];
						if (std::find(leftovers.begin(), leftovers.end(), index) != leftovers.end())
						{
							bucket.firstIndex = position;
							break;
						}
					}
					buckets.push_back(std::move(bucket));
				}
				std::stable_sort(buckets.begin(), buckets.end(),
					[](const Bucket& a, const Bucket& b)
					{
						return a.firstIndex < b.firstIndex;
					});
				for (const Bucket& bucket : buckets)
				{
					appendBucket(bucket.indices,
						humanizeGroupPath(topGroup) + QStringLiteral(" / ")
							+ humanizeSectionLabel(bucket.label),
						topGroup, bucket.prefix);
				}
			}
			else
			{
				appendBucket(groupEntries, humanizeGroupPath(topGroup), topGroup, QString());
			}
			m_groupOrder.append(topGroup);
		}

		for (int i = 0; i < static_cast<int>(m_entries.size()); ++i)
		{
			m_entries[static_cast<std::size_t>(i)].sortKey =
				QStringLiteral("%1").arg(i, 6, 10, QLatin1Char('0'));
		}
	}

	rebuildGroupCombo();
	updateHeaderSearchVisibility();
	rebuildVisibleControls();
	if (m_syncTimer)
	{
		if (m_bridge && isVisible()) { m_syncTimer->start(); }
		else { m_syncTimer->stop(); }
	}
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
	if (!m_groupCombo) { return; }
	const QSignalBlocker blocker(m_groupCombo);
	m_groupCombo->clear();

	if (m_groupOrder.size() < 2)
	{
		m_groupCombo->hide();
		return;
	}

	QHash<QString, int> counts;
	int ungroupedCount = 0;
	for (const auto& entry : m_entries)
	{
		if (entry.topGroup.isEmpty()) { ++ungroupedCount; }
		else { ++counts[entry.topGroup]; }
	}

	m_groupCombo->addItem(tr("All groups (%1)").arg(m_entries.size()), QString());
	if (ungroupedCount > 0)
	{
		m_groupCombo->addItem(tr("General (%1)").arg(ungroupedCount), QStringLiteral("__general__"));
	}
	for (const QString& group : m_groupOrder)
	{
		m_groupCombo->addItem(
			QStringLiteral("%1 (%2)").arg(humanizeGroupPath(group)).arg(counts.value(group)),
			group);
	}
	m_groupCombo->setCurrentIndex(0);
	m_groupCombo->show();
}

void PluginParameterPanel::updateHeaderSearchVisibility()
{
	const bool showSearch = static_cast<int>(m_entries.size()) >= SearchThreshold;
	if (m_searchEdit) { m_searchEdit->setVisible(showSearch); }
	if (m_headerSpacer) { m_headerSpacer->setVisible(!showSearch); }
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

	const QString needle = m_searchEdit ? m_searchEdit->text().trimmed().toLower() : QString();
	m_matchedCount = 0;
	m_renderedCount = 0;

	for (auto& entry : m_entries)
	{
		const bool groupMatch = m_activeGroupFilter.isEmpty()
			|| (m_activeGroupFilter == QLatin1String("__general__")
				? entry.topGroup.isEmpty()
				: entry.topGroup == m_activeGroupFilter);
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
			m_emptyLabel->setText(tr("No controls match \"%1\".").arg(m_searchEdit->text().trimmed()));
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
	if (m_syncTimer && m_bridge)
	{
		m_syncTimer->start();
	}
}

void PluginParameterPanel::hideEvent(QHideEvent* event)
{
	if (m_syncTimer)
	{
		m_syncTimer->stop();
	}
	QWidget::hideEvent(event);
}

} // namespace mxm::gui
