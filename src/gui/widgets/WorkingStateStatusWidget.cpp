/*
 * WorkingStateStatusWidget.cpp - compact status-bar badge for project working state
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

#include "WorkingStateStatusWidget.h"

#include <QDialog>
#include <QDialogButtonBox>
#include <QLabel>
#include <QListWidget>
#include <QVBoxLayout>

#include "UiTheme.h"

namespace mxm::gui
{

namespace
{

struct BadgeDescriptor
{
	QString symbol;
	QString label;
	QColor color;
};

BadgeDescriptor describeDurability(DurabilityState state)
{
	switch (state)
	{
	case DurabilityState::Committed:
		return { QStringLiteral("●"), WorkingStateStatusWidget::tr("Protected"),
			theme::semanticColor(theme::SemanticState::Active) };
	case DurabilityState::Pending:
	case DurabilityState::Lagging:
		return { QStringLiteral("◐"), WorkingStateStatusWidget::tr("Syncing"),
			theme::semanticColor(theme::SemanticState::Warning) };
	case DurabilityState::Error:
	case DurabilityState::Conflict:
		return { QStringLiteral("▲"), WorkingStateStatusWidget::tr("Issue"),
			theme::semanticColor(theme::SemanticState::Error) };
	case DurabilityState::Idle:
	case DurabilityState::Closed:
		break;
	}
	return { QStringLiteral("○"), WorkingStateStatusWidget::tr("Protected"),
		theme::textSecondary() };
}

} // namespace

WorkingStateStatusWidget::WorkingStateStatusWidget(ProjectWorkingState* workingState, QWidget* parent)
	: QPushButton(parent)
{
	setObjectName(QStringLiteral("workingStateStatusWidget"));
	setFlat(true);
	setCursor(Qt::PointingHandCursor);
	setFocusPolicy(Qt::TabFocus);
	setFont(theme::tabularMonoFont(theme::FontSizeCaption));
	setMinimumHeight(theme::ControlHeightCompact);
	setAccessibleName(tr("Project working-state status"));

	connect(this, &QPushButton::clicked, this, &WorkingStateStatusWidget::showNetChangesDialog);
	setWorkingState(workingState);
}

void WorkingStateStatusWidget::setWorkingState(ProjectWorkingState* workingState)
{
	if (m_workingState)
	{
		disconnect(m_workingState, nullptr, this, nullptr);
	}
	m_workingState = workingState;
	if (m_workingState)
	{
		connect(m_workingState, &ProjectWorkingState::statusChanged,
			this, &WorkingStateStatusWidget::updateFromStatus,
			Qt::QueuedConnection);
		applyPresentation(m_workingState->status());
	}
	else
	{
		applyPresentation(WorkingStateStatus{});
	}
}

void WorkingStateStatusWidget::updateFromStatus(const WorkingStateStatus& status)
{
	applyPresentation(status);
}

void WorkingStateStatusWidget::applyPresentation(const WorkingStateStatus& status)
{
	m_lastStatus = status;
	const BadgeDescriptor badge = describeDurability(status.durability);
	const QString pubLabel = status.differsFromSaved
		? tr("Unpublished Changes")
		: tr("Saved");

	const QString displayText = QStringLiteral("%1 %2 · %3")
		.arg(badge.symbol, badge.label, pubLabel);
	setText(displayText);

	const QString tip = status.lastError.isEmpty()
		? tr("Working state: %1 · Project file: %2. Click to inspect changes since the last save.")
			.arg(badge.label, pubLabel)
		: tr("Working state: %1 · %2. Click to inspect details.")
			.arg(badge.label, status.lastError);
	setToolTip(tip);
	setAccessibleDescription(tip);

	const QColor borderColor = (status.durability == DurabilityState::Error
		|| status.durability == DurabilityState::Conflict)
		? theme::semanticColor(theme::SemanticState::Error)
		: (status.durability == DurabilityState::Pending
			|| status.durability == DurabilityState::Lagging)
			? theme::semanticColor(theme::SemanticState::Warning)
			: theme::hairline();

	setStyleSheet(QStringLiteral(
		"QPushButton#workingStateStatusWidget {"
		"  color: %1;"
		"  background: %2;"
		"  border: 1px solid %3;"
		"  border-radius: 3px;"
		"  padding: 2px 8px;"
		"}"
		"QPushButton#workingStateStatusWidget:hover {"
		"  background: %4;"
		"  border-color: %5;"
		"}"
		"QPushButton#workingStateStatusWidget:focus {"
		"  border-color: %6;"
		"}")
		.arg(theme::cssColor(theme::textPrimary()),
			theme::cssColor(theme::recessedBg()),
			theme::cssColor(borderColor),
			theme::cssColor(theme::surfaceBg()),
			theme::cssColor(badge.color),
			theme::cssColor(theme::semanticColor(theme::SemanticState::Focus))));
}

void WorkingStateStatusWidget::showNetChangesDialog()
{
	QDialog dialog(window());
	dialog.setWindowTitle(tr("Working State & Changes Since Last Save"));
	dialog.setMinimumSize(420, 280);

	auto* layout = new QVBoxLayout(&dialog);
	layout->setContentsMargins(theme::SpaceLG, theme::SpaceLG, theme::SpaceLG, theme::SpaceLG);
	layout->setSpacing(theme::SpaceMD);

	const BadgeDescriptor badge = describeDurability(m_lastStatus.durability);
	auto* statusLabel = new QLabel(
		tr("Durability: %1 %2  |  Project file: %3")
			.arg(badge.symbol, badge.label,
				m_lastStatus.differsFromSaved ? tr("Unpublished Changes") : tr("Saved")),
		&dialog);
	statusLabel->setWordWrap(true);
	statusLabel->setFont(theme::tabularMonoFont(theme::FontSizeBody, true));
	layout->addWidget(statusLabel);

	if (!m_lastStatus.lastError.isEmpty())
	{
		auto* errorLabel = new QLabel(tr("Notice: %1").arg(m_lastStatus.lastError), &dialog);
		errorLabel->setWordWrap(true);
		errorLabel->setStyleSheet(QStringLiteral("color: %1;")
			.arg(theme::cssColor(theme::semanticColor(theme::SemanticState::Error))));
		layout->addWidget(errorLabel);
	}

	auto* list = new QListWidget(&dialog);
	list->setAccessibleName(tr("Summary of changes since the last save"));

	if (m_workingState && m_workingState->isOpen())
	{
		const NetChangeSummary summary = m_workingState->computeNetChanges();
		if (!summary.differsFromSaved)
		{
			list->addItem(tr("No unpublished changes. Your working state matches the last saved project."));
		}
		else
		{
			for (const QString& item : summary.highlights)
			{
				list->addItem(item);
			}
			if (summary.opaquePluginChanges)
			{
				auto* noteLabel = new QLabel(
					tr("Note: One or more plugin states changed. Internal plugin settings cannot always be listed individually."),
					&dialog);
				noteLabel->setWordWrap(true);
				noteLabel->setStyleSheet(QStringLiteral("color: %1;")
					.arg(theme::cssColor(theme::semanticColor(theme::SemanticState::Warning))));
				layout->addWidget(noteLabel);
			}
		}
	}
	else
	{
		list->addItem(tr("Continuous working-state protection is not active for this session."));
	}

	layout->addWidget(list, 1);

	auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close, &dialog);
	connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
	connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
	layout->addWidget(buttons);

	dialog.exec();
}

} // namespace mxm::gui
