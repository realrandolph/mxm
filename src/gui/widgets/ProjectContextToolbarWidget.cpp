/*
 * ProjectContextToolbarWidget.cpp - compact top-toolbar widget showing active
 *                                   variation, version number, and unsaved drift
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

#include "ProjectContextToolbarWidget.h"

#include <QComboBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QVBoxLayout>

#include "UiTheme.h"

namespace mxm::gui
{

namespace
{

constexpr int kIsNewVariationRole = Qt::UserRole + 1;

int computeDivergenceCount(const NetChangeSummary& netChanges)
{
	return netChanges.tracksAdded
		+ netChanges.tracksRemoved
		+ netChanges.tracksModified
		+ netChanges.clipsChanged
		+ netChanges.mixerChanges
		+ (netChanges.tempoOrTimeSigChanged ? 1 : 0)
		+ (netChanges.opaquePluginChanges ? 1 : 0);
}

} // namespace

ProjectContextToolbarWidget::ProjectContextToolbarWidget(QWidget* parent)
	: QWidget(parent)
{
	setObjectName(QStringLiteral("projectContextToolbarWidget"));
	setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Preferred);

	auto* rootLayout = new QVBoxLayout(this);
	rootLayout->setContentsMargins(theme::SpaceSM, 2, theme::SpaceSM, 2);
	rootLayout->setSpacing(2);

	auto* legend = new QLabel(tr("Project"), this);
	legend->setFont(theme::microLegendFont(font(), theme::FontSizeMicro, true));
	legend->setStyleSheet(QStringLiteral("color: %1;").arg(theme::cssColor(theme::textSecondary())));
	rootLayout->addWidget(legend);

	auto* rowLayout = new QHBoxLayout();
	rowLayout->setContentsMargins(0, 0, 0, 0);
	rowLayout->setSpacing(theme::SpaceSM);

	m_variationCombo = new QComboBox(this);
	m_variationCombo->setObjectName(QStringLiteral("projectVariationCombo"));
	m_variationCombo->setMinimumWidth(118);
	m_variationCombo->setMaximumWidth(180);
	m_variationCombo->setFixedHeight(theme::ControlHeightCompact + 2);
	m_variationCombo->setToolTip(tr(
		"Active project variation. Switch variations without losing unsaved changes, or create a new variation."));
	m_variationCombo->setAccessibleName(tr("Active Project Variation"));
	connect(m_variationCombo, QOverload<int>::of(&QComboBox::activated),
		this, &ProjectContextToolbarWidget::onVariationComboActivated);
	rowLayout->addWidget(m_variationCombo);

	m_versionButton = new QPushButton(this);
	m_versionButton->setObjectName(QStringLiteral("projectVersionButton"));
	m_versionButton->setCursor(Qt::PointingHandCursor);
	m_versionButton->setFocusPolicy(Qt::TabFocus);
	m_versionButton->setFont(theme::tabularMonoFont(theme::FontSizeCaption, true));
	m_versionButton->setFixedHeight(theme::ControlHeightCompact + 2);
	m_versionButton->setMinimumWidth(78);
	m_versionButton->setAccessibleName(tr("Project Version and History"));
	connect(m_versionButton, &QPushButton::clicked,
		this, &ProjectContextToolbarWidget::historyRequested);
	rowLayout->addWidget(m_versionButton);

	rootLayout->addLayout(rowLayout);

	updateContext(false, {}, {}, 0, NetChangeSummary{});
}

void ProjectContextToolbarWidget::updateContext(bool hasProject,
	const QString& activeVariation,
	const QStringList& variations,
	int currentVersionNumber,
	const NetChangeSummary& netChanges)
{
	m_hasProject = hasProject;
	m_activeVariation = activeVariation.trimmed().isEmpty()
		? tr("Main")
		: activeVariation.trimmed();

	m_variationCombo->blockSignals(true);
	m_variationCombo->clear();

	if (!hasProject)
	{
		m_variationCombo->addItem(tr("Main"), QStringLiteral("Main"));
		m_variationCombo->setEnabled(false);
	}
	else
	{
		QStringList entries = variations;
		if (entries.isEmpty())
		{
			entries.append(m_activeVariation);
		}
		int activeIndex = 0;
		for (int i = 0; i < entries.size(); ++i)
		{
			const QString& name = entries[i];
			m_variationCombo->addItem(name, name);
			m_variationCombo->setItemData(i, false, kIsNewVariationRole);
			if (name.compare(m_activeVariation, Qt::CaseInsensitive) == 0)
			{
				activeIndex = i;
			}
		}
		m_variationCombo->insertSeparator(m_variationCombo->count());
		const int newIdx = m_variationCombo->count();
		m_variationCombo->addItem(tr("New Variation..."));
		m_variationCombo->setItemData(newIdx, true, kIsNewVariationRole);
		m_variationCombo->setCurrentIndex(activeIndex);
		m_variationCombo->setEnabled(true);
	}
	m_variationCombo->blockSignals(false);

	QColor accent = theme::textSecondary();
	QColor textColor = theme::textSecondary();
	QColor borderColor = theme::hairline();
	QString buttonText;
	QString tooltip;

	if (!hasProject)
	{
		buttonText = tr("Unsaved");
		tooltip = tr("Unsaved project. Save to track versions and variations.\nClick to open Project History & Variations.");
	}
	else
	{
		const int versionNum = currentVersionNumber > 0 ? currentVersionNumber : 1;
		const int diffCount = computeDivergenceCount(netChanges);
		const bool diverged = netChanges.differsFromSaved || diffCount > 0;

		if (diverged)
		{
			accent = theme::semanticColor(theme::SemanticState::Warning);
			textColor = theme::textPrimary();
			borderColor = theme::withAlpha(accent, 185);
			buttonText = diffCount > 0
				? tr("◆ v%1 · +%2").arg(versionNum).arg(diffCount)
				: tr("◆ v%1 · Modified").arg(versionNum);

			QStringList lines;
			if (diffCount > 0)
			{
				lines.append(diffCount == 1
					? tr("Version %1 · 1 unsaved change:").arg(versionNum)
					: tr("Version %1 · %2 unsaved changes:").arg(versionNum).arg(diffCount));
			}
			else
			{
				lines.append(tr("Version %1 · Unsaved changes:").arg(versionNum));
			}
			for (const QString& highlight : netChanges.highlights)
			{
				lines.append(QStringLiteral("• %1").arg(highlight));
			}
			lines.append(tr("Click to open Project History & Variations."));
			tooltip = lines.join(QLatin1Char('\n'));
		}
		else
		{
			accent = theme::semanticColor(theme::SemanticState::Active);
			textColor = theme::textPrimary();
			borderColor = theme::hairline();
			buttonText = tr("● v%1").arg(versionNum);
			tooltip = tr("Version %1 · Matches saved project.\nClick to open Project History & Variations.")
				.arg(versionNum);
		}
	}

	m_versionButton->setText(buttonText);
	m_versionButton->setToolTip(tooltip);
	m_versionButton->setAccessibleDescription(tooltip);
	m_versionButton->setStyleSheet(QStringLiteral(
		"QPushButton#projectVersionButton {"
		"  color: %1;"
		"  background: %2;"
		"  border: 1px solid %3;"
		"  border-radius: 3px;"
		"  padding: 1px 8px;"
		"}"
		"QPushButton#projectVersionButton:hover {"
		"  background: %4;"
		"  border-color: %5;"
		"}"
		"QPushButton#projectVersionButton:focus {"
		"  border-color: %6;"
		"}")
		.arg(theme::cssColor(textColor),
			theme::cssColor(theme::recessedBg()),
			theme::cssColor(borderColor),
			theme::cssColor(theme::surfaceBg()),
			theme::cssColor(accent),
			theme::cssColor(theme::semanticColor(theme::SemanticState::Focus))));
}

void ProjectContextToolbarWidget::onVariationComboActivated(int index)
{
	if (!m_hasProject || index < 0)
	{
		return;
	}

	if (m_variationCombo->itemData(index, kIsNewVariationRole).toBool())
	{
		restoreActiveVariationSelection();
		emit newVariationRequested();
		return;
	}

	const QString chosen = m_variationCombo->itemData(index, Qt::UserRole).toString();
	if (chosen.isEmpty() || chosen.compare(m_activeVariation, Qt::CaseInsensitive) == 0)
	{
		return;
	}

	emit variationSwitchRequested(chosen);
}

void ProjectContextToolbarWidget::restoreActiveVariationSelection()
{
	m_variationCombo->blockSignals(true);
	for (int i = 0; i < m_variationCombo->count(); ++i)
	{
		if (m_variationCombo->itemData(i, kIsNewVariationRole).toBool())
		{
			continue;
		}
		if (m_variationCombo->itemData(i, Qt::UserRole).toString()
			.compare(m_activeVariation, Qt::CaseInsensitive) == 0)
		{
			m_variationCombo->setCurrentIndex(i);
			break;
		}
	}
	m_variationCombo->blockSignals(false);
}

} // namespace mxm::gui
