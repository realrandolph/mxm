/*
 * ProjectContextToolbarWidget.cpp - compact top-toolbar widget showing active
 *                                   project remix, version number, and +/- changes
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
#include <QSignalBlocker>
#include <QSizePolicy>
#include <QVBoxLayout>

#include "ProjectSemanticDiff.h"
#include "UiTheme.h"

namespace mxm::gui
{

namespace
{

constexpr int kIsNewRemixRole = Qt::UserRole + 1;

} // namespace

ProjectContextToolbarWidget::ProjectContextToolbarWidget(QWidget* parent)
	: QWidget(parent)
{
	setObjectName(QStringLiteral("projectContextToolbarWidget"));
	setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Preferred);

	auto* rootLayout = new QVBoxLayout(this);
	rootLayout->setContentsMargins(theme::SpaceSM, 2, theme::SpaceSM, 2);
	rootLayout->setSpacing(2);

	auto* legend = new QLabel(tr("Project Remixes"), this);
	legend->setFont(theme::microLegendFont(font(), theme::FontSizeMicro, true));
	legend->setStyleSheet(QStringLiteral("color: %1;").arg(theme::cssColor(theme::textSecondary())));
	rootLayout->addWidget(legend);

	auto* rowLayout = new QHBoxLayout();
	rowLayout->setContentsMargins(0, 0, 0, 0);
	rowLayout->setSpacing(theme::SpaceSM);

	m_remixCombo = new QComboBox(this);
	m_remixCombo->setObjectName(QStringLiteral("projectRemixCombo"));
	m_remixCombo->setMinimumWidth(118);
	m_remixCombo->setMaximumWidth(180);
	m_remixCombo->setFixedHeight(theme::ControlHeightCompact + 2);
	m_remixCombo->setEnabled(true);
	m_remixCombo->setToolTip(tr(
		"Select active project remix. Switching remixes preserves unsaved changes automatically."));
	m_remixCombo->setAccessibleName(tr("Project Remixes"));
	connect(m_remixCombo, QOverload<int>::of(&QComboBox::activated),
		this, &ProjectContextToolbarWidget::onRemixComboActivated);
	rowLayout->addWidget(m_remixCombo);

	m_versionButton = new QPushButton(this);
	m_versionButton->setObjectName(QStringLiteral("projectVersionButton"));
	m_versionButton->setCheckable(true);
	m_versionButton->setCursor(Qt::PointingHandCursor);
	m_versionButton->setFocusPolicy(Qt::TabFocus);
	m_versionButton->setFixedHeight(theme::ControlHeightCompact + 2);
	m_versionButton->setMinimumWidth(52);
	m_versionButton->setSizePolicy(QSizePolicy::Minimum, QSizePolicy::Fixed);
	m_versionButton->setAccessibleName(tr("Project Version and History"));
	m_versionButton->setStyleSheet(QStringLiteral(
		"QPushButton#projectVersionButton {"
		"  background: %1;"
		"  border: 1px solid %2;"
		"  border-radius: 3px;"
		"  padding: 0px;"
		"}"
		"QPushButton#projectVersionButton:hover {"
		"  background: %3;"
		"  border-color: %4;"
		"}"
		"QPushButton#projectVersionButton:focus {"
		"  border-color: %5;"
		"}"
		"QPushButton#projectVersionButton:checked {"
		"  border: 1px solid #4df7e8;"
		"  background: qradialgradient(cx:0.5, cy:0.5, radius:0.85, fx:0.5, fy:0.5, stop:0 rgba(46, 230, 214, 108), stop:0.65 rgba(46, 230, 214, 48), stop:1 rgba(18, 110, 115, 32));"
		"}"
		"QPushButton#projectVersionButton:hover:checked {"
		"  border: 1px solid #7ffdf4;"
		"  background: qradialgradient(cx:0.5, cy:0.5, radius:0.85, fx:0.5, fy:0.5, stop:0 rgba(78, 246, 232, 138), stop:0.65 rgba(46, 230, 214, 68), stop:1 rgba(24, 130, 135, 42));"
		"}")
		.arg(theme::cssColor(theme::recessedBg()),
			theme::cssColor(theme::hairline()),
			theme::cssColor(theme::surfaceBg()),
			theme::cssColor(theme::hairlineBright()),
			theme::cssColor(theme::semanticColor(theme::SemanticState::Focus))));

	auto* buttonLayout = new QHBoxLayout(m_versionButton);
	buttonLayout->setContentsMargins(8, 1, 8, 1);
	buttonLayout->setSpacing(5);
	buttonLayout->setSizeConstraint(QLayout::SetMinimumSize);

	const QFont monoFont = theme::tabularMonoFont(theme::FontSizeCaption, true);

	m_versionLabel = new QLabel(m_versionButton);
	m_versionLabel->setFont(monoFont);
	m_versionLabel->setAlignment(Qt::AlignVCenter | Qt::AlignLeft);
	m_versionLabel->setAttribute(Qt::WA_TransparentForMouseEvents, true);
	m_versionLabel->setStyleSheet(QStringLiteral(
		"color: %1; background: transparent; border: none; padding: 0px; margin: 0px;")
		.arg(theme::cssColor(theme::textPrimary())));
	buttonLayout->addWidget(m_versionLabel, 0, Qt::AlignVCenter);

	m_additionsLabel = new QLabel(m_versionButton);
	m_additionsLabel->setFont(monoFont);
	m_additionsLabel->setAlignment(Qt::AlignVCenter | Qt::AlignLeft);
	m_additionsLabel->setAttribute(Qt::WA_TransparentForMouseEvents, true);
	m_additionsLabel->setStyleSheet(QStringLiteral(
		"color: %1; background: transparent; border: none; padding: 0px; margin: 0px;")
		.arg(theme::cssColor(theme::semanticColor(theme::SemanticState::Active))));
	m_additionsLabel->setVisible(false);
	buttonLayout->addWidget(m_additionsLabel, 0, Qt::AlignVCenter);

	m_modificationsLabel = new QLabel(m_versionButton);
	m_modificationsLabel->setFont(monoFont);
	m_modificationsLabel->setAlignment(Qt::AlignVCenter | Qt::AlignLeft);
	m_modificationsLabel->setAttribute(Qt::WA_TransparentForMouseEvents, true);
	m_modificationsLabel->setStyleSheet(QStringLiteral(
		"color: %1; background: transparent; border: none; padding: 0px; margin: 0px;")
		.arg(theme::cssColor(theme::semanticColor(theme::SemanticState::Warning))));
	m_modificationsLabel->setVisible(false);
	buttonLayout->addWidget(m_modificationsLabel, 0, Qt::AlignVCenter);

	m_deletionsLabel = new QLabel(m_versionButton);
	m_deletionsLabel->setFont(monoFont);
	m_deletionsLabel->setAlignment(Qt::AlignVCenter | Qt::AlignLeft);
	m_deletionsLabel->setAttribute(Qt::WA_TransparentForMouseEvents, true);
	m_deletionsLabel->setStyleSheet(QStringLiteral(
		"color: %1; background: transparent; border: none; padding: 0px; margin: 0px;")
		.arg(theme::cssColor(theme::semanticColor(theme::SemanticState::Error))));
	m_deletionsLabel->setVisible(false);
	buttonLayout->addWidget(m_deletionsLabel, 0, Qt::AlignVCenter);

	connect(m_versionButton, &QPushButton::clicked,
		this, &ProjectContextToolbarWidget::historyRequested);
	rowLayout->addWidget(m_versionButton);

	rootLayout->addLayout(rowLayout);

	updateContext(false, {}, {}, 0, NetChangeSummary{});
}

void ProjectContextToolbarWidget::updateContext(bool hasProject,
	const QString& activeRemix,
	const QStringList& remixes,
	int currentVersionNumber,
	const NetChangeSummary& netChanges)
{
	m_hasProject = hasProject;
	m_activeRemix = activeRemix.trimmed().isEmpty()
		? tr("Main")
		: activeRemix.trimmed();

	m_remixCombo->blockSignals(true);
	m_remixCombo->clear();

	QStringList entries = remixes;
	if (entries.isEmpty())
	{
		entries.append(m_activeRemix);
	}
	int activeIndex = 0;
	for (int i = 0; i < entries.size(); ++i)
	{
		const QString& name = entries[i];
		m_remixCombo->addItem(name, name);
		m_remixCombo->setItemData(i, false, kIsNewRemixRole);
		if (name.compare(m_activeRemix, Qt::CaseInsensitive) == 0)
		{
			activeIndex = i;
		}
	}
	m_remixCombo->insertSeparator(m_remixCombo->count());
	const int newIdx = m_remixCombo->count();
	m_remixCombo->addItem(tr("New Remix..."));
	m_remixCombo->setItemData(newIdx, true, kIsNewRemixRole);
	m_remixCombo->setCurrentIndex(activeIndex);
	m_remixCombo->setEnabled(true);
	m_remixCombo->blockSignals(false);

	const int additions = netChanges.additions > 0 ? netChanges.additions : 0;
	const int modifications = netChanges.modifications > 0 ? netChanges.modifications : 0;
	const int deletions = netChanges.deletions > 0 ? netChanges.deletions : 0;
	const bool isPending = netChanges.pending;
	const bool hasCounters = !isPending && (additions > 0 || modifications > 0 || deletions > 0);
	const QString countsText = ProjectSemanticDiff::formatChangeCounts(netChanges);
	const QString accessibleSummary = ProjectSemanticDiff::formatAccessibleChangeSummary(netChanges, isPending);

	QString versionText;
	QString tooltip;

	if (!hasProject || currentVersionNumber <= 0)
	{
		versionText = ProjectSemanticDiff::formatVersionSummary(0, false, NetChangeSummary{}, isPending);
		m_versionLabel->setStyleSheet(QStringLiteral("color: %1; background: transparent; border: none;")
			.arg(theme::cssColor(theme::textSecondary())));

		QStringList lines;
		if (isPending)
		{
			lines.append(tr("New project (calculating unsaved changes...)"));
		}
		else if (hasCounters)
		{
			lines.append(tr("New project (%1 unsaved changes)").arg(countsText));
			for (const QString& highlight : netChanges.highlights)
			{
				lines.append(QStringLiteral("• %1").arg(highlight));
			}
		}
		else if (netChanges.differsFromSaved)
		{
			lines.append(tr("New project (unsaved changes)"));
			for (const QString& highlight : netChanges.highlights)
			{
				lines.append(QStringLiteral("• %1").arg(highlight));
			}
		}
		else
		{
			lines.append(tr("New project — save to start version history."));
		}
		lines.append(tr("Click to show or hide Project History & Remixes."));
		tooltip = lines.join(QLatin1Char('\n'));
	}
	else
	{
		const int versionNum = currentVersionNumber;
		versionText = ProjectSemanticDiff::formatVersionSummary(versionNum, true, NetChangeSummary{}, isPending);
		m_versionLabel->setStyleSheet(QStringLiteral("color: %1; background: transparent; border: none;")
			.arg(theme::cssColor(theme::textPrimary())));

		QStringList lines;
		if (isPending)
		{
			lines.append(tr("Version %1 (calculating unsaved changes...)").arg(versionNum));
		}
		else if (hasCounters)
		{
			lines.append(tr("Version %1 (%2 unsaved changes)").arg(versionNum).arg(countsText));
			for (const QString& highlight : netChanges.highlights)
			{
				lines.append(QStringLiteral("• %1").arg(highlight));
			}
		}
		else if (netChanges.differsFromSaved)
		{
			lines.append(tr("Version %1 (unsaved changes)").arg(versionNum));
			for (const QString& highlight : netChanges.highlights)
			{
				lines.append(QStringLiteral("• %1").arg(highlight));
			}
		}
		else
		{
			lines.append(tr("Version %1 — all changes saved.").arg(versionNum));
		}
		lines.append(tr("Click to show or hide Project History & Remixes."));
		tooltip = lines.join(QLatin1Char('\n'));
	}

	m_versionLabel->setText(versionText);

	if (!isPending && additions > 0)
	{
		m_additionsLabel->setText(QStringLiteral("+%1").arg(additions));
		m_additionsLabel->setVisible(true);
	}
	else
	{
		m_additionsLabel->clear();
		m_additionsLabel->setVisible(false);
	}

	if (!isPending && modifications > 0)
	{
		m_modificationsLabel->setText(QStringLiteral("%1%2")
			.arg(ProjectSemanticDiff::deltaSymbol())
			.arg(modifications));
		m_modificationsLabel->setVisible(true);
	}
	else
	{
		m_modificationsLabel->clear();
		m_modificationsLabel->setVisible(false);
	}

	if (!isPending && deletions > 0)
	{
		m_deletionsLabel->setText(QStringLiteral("-%1").arg(deletions));
		m_deletionsLabel->setVisible(true);
	}
	else
	{
		m_deletionsLabel->clear();
		m_deletionsLabel->setVisible(false);
	}

	m_versionButton->setToolTip(tooltip);
	m_versionButton->setAccessibleName(
		tr("Project Version and History: %1").arg(accessibleSummary));
	m_versionButton->setAccessibleDescription(tooltip);
	m_versionButton->updateGeometry();
	if (m_versionButton->layout())
	{
		m_versionButton->layout()->activate();
	}
	m_versionButton->adjustSize();
	updateGeometry();
}

void ProjectContextToolbarWidget::setHistoryOpen(bool open)
{
	if (!m_versionButton || m_versionButton->isChecked() == open)
	{
		return;
	}
	const QSignalBlocker blocker(m_versionButton);
	m_versionButton->setChecked(open);
}

void ProjectContextToolbarWidget::onRemixComboActivated(int index)
{
	if (index < 0)
	{
		return;
	}

	if (m_remixCombo->itemData(index, kIsNewRemixRole).toBool())
	{
		restoreActiveRemixSelection();
		emit newRemixRequested();
		return;
	}

	const QString chosen = m_remixCombo->itemData(index, Qt::UserRole).toString();
	if (chosen.isEmpty() || chosen.compare(m_activeRemix, Qt::CaseInsensitive) == 0)
	{
		return;
	}

	emit remixSwitchRequested(chosen);
}

void ProjectContextToolbarWidget::restoreActiveRemixSelection()
{
	m_remixCombo->blockSignals(true);
	for (int i = 0; i < m_remixCombo->count(); ++i)
	{
		if (m_remixCombo->itemData(i, kIsNewRemixRole).toBool())
		{
			continue;
		}
		if (m_remixCombo->itemData(i, Qt::UserRole).toString()
			.compare(m_activeRemix, Qt::CaseInsensitive) == 0)
		{
			m_remixCombo->setCurrentIndex(i);
			break;
		}
	}
	m_remixCombo->blockSignals(false);
}

} // namespace mxm::gui
