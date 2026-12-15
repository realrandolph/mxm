/*
 * PluginParameterDialog.cpp - Generic parameter control surface for bridge plugins (#46)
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

#include "PluginParameterDialog.h"

#include <algorithm>
#include <cmath>

#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QTimer>
#include <QVBoxLayout>

#include "AutomatableModel.h"
#include "Knob.h"
#include "LcdSpinBox.h"
#include "LedCheckBox.h"
#include "MxmPluginBridge.h"

namespace mxm::gui
{

namespace
{
constexpr int ColumnsPerRow = 4;
}

PluginParameterDialog::PluginParameterDialog(
	MxmPluginBridge* bridge, const QString& pluginTitle, QWidget* parent)
	: QDialog(parent)
	, m_bridge(bridge)
{
	setWindowTitle(tr("%1 — Parameters").arg(pluginTitle.isEmpty() ? tr("Plugin") : pluginTitle));
	resize(640, 480);
	setMinimumSize(420, 300);

	auto* rootLayout = new QVBoxLayout(this);
	rootLayout->setContentsMargins(10, 10, 10, 10);
	rootLayout->setSpacing(8);

	auto* topRow = new QHBoxLayout();
	m_searchEdit = new QLineEdit(this);
	m_searchEdit->setPlaceholderText(tr("Filter parameters by name or unit..."));
	m_searchEdit->setClearButtonEnabled(true);
	m_searchEdit->setAccessibleName(tr("Filter plugin parameters"));

	m_countLabel = new QLabel(this);
	topRow->addWidget(m_searchEdit, 1);
	topRow->addWidget(m_countLabel);
	rootLayout->addLayout(topRow);

	auto* hintLabel = new QLabel(
		tr("Right-click or Ctrl+drag any control to connect MIDI or song automation."), this);
	hintLabel->setWordWrap(true);
	rootLayout->addWidget(hintLabel);

	auto* scrollArea = new QScrollArea(this);
	scrollArea->setWidgetResizable(true);
	scrollArea->setFrameShape(QFrame::NoFrame);

	auto* gridHost = new QWidget(scrollArea);
	auto* grid = new QGridLayout(gridHost);
	grid->setContentsMargins(4, 4, 4, 4);
	grid->setSpacing(8);

	const int paramCount = m_bridge ? m_bridge->parameterModelCount() : 0;
	m_entries.reserve(static_cast<std::size_t>(paramCount));

	for (int i = 0; i < paramCount; ++i)
	{
		AutomatableModel* model = m_bridge->parameterModel(i);
		if (!model) { continue; }

		const QString name = m_bridge->parameterName(i);
		const QString unit = m_bridge->parameterUnit(i);
		const int32_t steps = m_bridge->parameterStepCount(i);

		auto* card = new QFrame(gridHost);
		card->setFrameShape(QFrame::StyledPanel);
		card->setMinimumWidth(130);
		auto* cardLayout = new QVBoxLayout(card);
		cardLayout->setContentsMargins(6, 6, 6, 6);
		cardLayout->setSpacing(4);
		cardLayout->setAlignment(Qt::AlignHCenter | Qt::AlignVCenter);

		auto* nameLabel = new QLabel(name, card);
		nameLabel->setAlignment(Qt::AlignCenter);
		nameLabel->setWordWrap(true);
		nameLabel->setToolTip(unit.isEmpty() ? name : QStringLiteral("%1 (%2)").arg(name, unit));
		cardLayout->addWidget(nameLabel);

		if (auto* boolModel = dynamic_cast<BoolModel*>(model))
		{
			auto* toggle = new LedCheckBox(QString(), card, name, LedCheckBox::LedColor::Green, false);
			toggle->setModel(boolModel);
			toggle->setAccessibleName(name);
			toggle->setToolTip(name);
			cardLayout->addWidget(toggle, 0, Qt::AlignCenter);
		}
		else if (auto* intModel = dynamic_cast<IntModel*>(model))
		{
			const int digits = std::clamp(
				static_cast<int>(std::floor(std::log10(std::max(1, steps)))) + 1, 2, 5);
			auto* spin = new LcdSpinBox(digits, card, name);
			spin->setModel(intModel);
			spin->setAccessibleName(name);
			spin->setToolTip(unit.isEmpty() ? name : QStringLiteral("%1 (%2)").arg(name, unit));
			cardLayout->addWidget(spin, 0, Qt::AlignCenter);
		}
		else if (auto* floatModel = dynamic_cast<FloatModel*>(model))
		{
			auto* knob = new Knob(KnobType::Bright26, card, name);
			knob->setModel(floatModel);
			knob->setHintText(name + QStringLiteral(": "), unit.isEmpty() ? QString() : QLatin1Char(' ') + unit);
			knob->setAccessibleName(name);
			cardLayout->addWidget(knob, 0, Qt::AlignCenter);
		}

		auto* valueLabel = new QLabel(m_bridge->parameterDisplayText(i), card);
		valueLabel->setAlignment(Qt::AlignCenter);
		valueLabel->setWordWrap(false);
		cardLayout->addWidget(valueLabel);

		connect(model, &AutomatableModel::dataChanged, valueLabel, [this, i, valueLabel]()
		{
			if (m_bridge)
			{
				valueLabel->setText(m_bridge->parameterDisplayText(i));
			}
		});

		const int gridIdx = static_cast<int>(m_entries.size());
		grid->addWidget(card, gridIdx / ColumnsPerRow, gridIdx % ColumnsPerRow);

		m_entries.push_back(Entry{
			i,
			(name + QLatin1Char(' ') + unit).toLower(),
			card,
			valueLabel
		});
	}

	if (m_entries.empty())
	{
		auto* emptyLabel = new QLabel(tr("This plugin exposes no automatable parameters."), gridHost);
		emptyLabel->setAlignment(Qt::AlignCenter);
		grid->addWidget(emptyLabel, 0, 0);
	}
	else
	{
		grid->setRowStretch(static_cast<int>(m_entries.size()) / ColumnsPerRow + 1, 1);
	}

	scrollArea->setWidget(gridHost);
	rootLayout->addWidget(scrollArea, 1);

	auto* bottomRow = new QHBoxLayout();
	bottomRow->addStretch(1);
	auto* closeBtn = new QPushButton(tr("Close"), this);
	connect(closeBtn, &QPushButton::clicked, this, &QDialog::accept);
	bottomRow->addWidget(closeBtn);
	rootLayout->addLayout(bottomRow);

	m_countLabel->setText(tr("%1 parameter(s)").arg(m_entries.size()));

	connect(m_searchEdit, &QLineEdit::textChanged, this, &PluginParameterDialog::applyFilter);

	m_syncTimer = new QTimer(this);
	m_syncTimer->setInterval(30);
	connect(m_syncTimer, &QTimer::timeout, this, &PluginParameterDialog::refreshValues);
}

void PluginParameterDialog::showEvent(QShowEvent* event)
{
	QDialog::showEvent(event);
	refreshValues();
	if (m_syncTimer) { m_syncTimer->start(); }
}

void PluginParameterDialog::hideEvent(QHideEvent* event)
{
	if (m_syncTimer) { m_syncTimer->stop(); }
	QDialog::hideEvent(event);
}

void PluginParameterDialog::applyFilter(const QString& filter)
{
	const QString needle = filter.trimmed().toLower();
	int visible = 0;
	for (const auto& entry : m_entries)
	{
		const bool match = needle.isEmpty() || entry.searchKey.contains(needle);
		entry.card->setVisible(match);
		if (match) { ++visible; }
	}
	if (m_countLabel)
	{
		m_countLabel->setText(needle.isEmpty()
			? tr("%1 parameter(s)").arg(m_entries.size())
			: tr("%1 / %2").arg(visible).arg(m_entries.size()));
	}
}

void PluginParameterDialog::refreshValues()
{
	if (!m_bridge) { return; }
	m_bridge->syncGuiThread();
	for (const auto& entry : m_entries)
	{
		if (entry.card->isVisible())
		{
			const QString txt = m_bridge->parameterDisplayText(entry.paramIndex);
			if (entry.valueLabel->text() != txt)
			{
				entry.valueLabel->setText(txt);
			}
		}
	}
}

} // namespace mxm::gui
