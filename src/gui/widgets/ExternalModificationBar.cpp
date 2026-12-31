/*
 * ExternalModificationBar.cpp - non-interrupting warning bar for external project edits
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
 * License along with MXM; if not, write to the Free Software
 * Foundation, Inc., 51 Franklin Street, Fifth Floor,
 * Boston, MA 02110-1301 USA.
 */

#include "ExternalModificationBar.h"

#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QSizePolicy>

#include "UiTheme.h"

namespace mxm::gui
{

ExternalModificationBar::ExternalModificationBar(QWidget* parent)
	: QWidget(parent)
{
	setObjectName(QStringLiteral("externalModificationBar"));
	setAccessibleName(tr("External project file modification warning"));
	setAttribute(Qt::WA_StyledBackground, true);
	setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);

	const QColor warning = theme::semanticColor(theme::SemanticState::Warning);
	const QColor focus = theme::semanticColor(theme::SemanticState::Focus);
	const QColor textPrimary = theme::textPrimary();

	auto* layout = new QHBoxLayout(this);
	layout->setContentsMargins(theme::SpaceMD, theme::SpaceXS, theme::SpaceSM, theme::SpaceXS);
	layout->setSpacing(theme::SpaceSM);

	m_cueLabel = new QLabel(
		QStringLiteral("%1 · %2").arg(
			theme::semanticStateCue(theme::SemanticState::Warning),
			tr("EXTERNAL CHANGE")),
		this);
	m_cueLabel->setObjectName(QStringLiteral("externalModificationCue"));
	m_cueLabel->setFont(theme::microLegendFont(font(), theme::FontSizeMicro, true));
	m_cueLabel->setStyleSheet(QStringLiteral(
		"QLabel#externalModificationCue { color: %1; background: transparent; border: none; }")
		.arg(theme::cssColor(warning)));
	m_cueLabel->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
	layout->addWidget(m_cueLabel);

	m_messageLabel = new QLabel(this);
	m_messageLabel->setObjectName(QStringLiteral("externalModificationMessage"));
	QFont messageFont = font();
	messageFont.setPixelSize(theme::FontSizeCaption);
	m_messageLabel->setFont(messageFont);
	m_messageLabel->setStyleSheet(QStringLiteral(
		"QLabel#externalModificationMessage { color: %1; background: transparent; border: none; }")
		.arg(theme::cssColor(textPrimary)));
	m_messageLabel->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
	m_messageLabel->setTextInteractionFlags(Qt::TextSelectableByMouse);
	layout->addWidget(m_messageLabel, 1);

	m_switchButton = new QPushButton(tr("Switch to Disk..."), this);
	m_switchButton->setObjectName(QStringLiteral("externalModificationSwitchButton"));
	m_switchButton->setCursor(Qt::PointingHandCursor);
	m_switchButton->setFocusPolicy(Qt::TabFocus);
	m_switchButton->setAccessibleName(tr("Switch to Disk Version"));
	m_switchButton->setToolTip(tr(
		"Load the version of the project file currently stored on disk."));
	m_switchButton->setStyleSheet(QStringLiteral(
		"QPushButton#externalModificationSwitchButton {"
		"  background-color: %1;"
		"  color: %2;"
		"  border: 1px solid %3;"
		"  border-radius: 3px;"
		"  padding: 3px 10px;"
		"  font-weight: bold;"
		"}"
		"QPushButton#externalModificationSwitchButton:hover {"
		"  border-color: %4;"
		"  background-color: %5;"
		"}"
		"QPushButton#externalModificationSwitchButton:focus {"
		"  border: 1px solid %4;"
		"}"
		"QPushButton#externalModificationSwitchButton:disabled {"
		"  color: %6;"
		"  border-color: %7;"
		"  background-color: transparent;"
		"}")
		.arg(theme::cssColor(theme::surfaceBg()),
			theme::cssColor(textPrimary),
			theme::cssColor(warning),
			theme::cssColor(focus),
			theme::cssColor(theme::elevatedBg()),
			theme::cssColor(theme::textMuted()),
			theme::cssColor(theme::hairline())));
	layout->addWidget(m_switchButton);

	m_dismissButton = new QPushButton(tr("Dismiss"), this);
	m_dismissButton->setObjectName(QStringLiteral("externalModificationDismissButton"));
	m_dismissButton->setProperty("role", QStringLiteral("quiet"));
	m_dismissButton->setCursor(Qt::PointingHandCursor);
	m_dismissButton->setFocusPolicy(Qt::TabFocus);
	m_dismissButton->setAccessibleName(tr("Dismiss external modification warning"));
	m_dismissButton->setToolTip(tr(
		"Hide this warning until the next save or external change."));
	layout->addWidget(m_dismissButton);

	setStyleSheet(QStringLiteral(
		"QWidget#externalModificationBar {"
		"  background-color: %1;"
		"  border-top: 1px solid %2;"
		"  border-bottom: 1px solid %2;"
		"}")
		.arg(theme::cssColor(theme::withAlpha(warning, 28)),
			theme::cssColor(theme::withAlpha(warning, 170))));

	connect(m_switchButton, &QPushButton::clicked,
		this, &ExternalModificationBar::switchToDiskRequested);
	connect(m_dismissButton, &QPushButton::clicked,
		this, &ExternalModificationBar::dismissRequested);

	m_warningShown = false;
	hideWarning();
}

void ExternalModificationBar::showWarning(const QString& message, bool diskVersionAvailable)
{
	m_diskVersionAvailable = diskVersionAvailable;
	m_messageLabel->setText(message);
	m_messageLabel->setToolTip(message);
	m_cueLabel->setAccessibleName(tr("Warning: external modification"));
	m_switchButton->setVisible(diskVersionAvailable);
	m_switchButton->setEnabled(diskVersionAvailable && !m_busy);
	m_dismissButton->setEnabled(!m_busy);
	m_warningShown = true;
	setVisible(true);
}

void ExternalModificationBar::hideWarning()
{
	m_warningShown = false;
	setVisible(false);
}

QString ExternalModificationBar::message() const
{
	return m_messageLabel ? m_messageLabel->text() : QString();
}

void ExternalModificationBar::setBusy(bool busy)
{
	m_busy = busy;
	m_switchButton->setEnabled(m_diskVersionAvailable && !m_busy);
	m_dismissButton->setEnabled(!m_busy);
}

} // namespace mxm::gui
