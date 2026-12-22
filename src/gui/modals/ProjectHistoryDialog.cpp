/*
 * ProjectHistoryDialog.cpp - producer-friendly Project History and Variations dialog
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

#include "ProjectHistoryDialog.h"

#include <QAbstractItemView>
#include <QComboBox>
#include <QDateTime>
#include <QDialogButtonBox>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QTemporaryFile>
#include <QVBoxLayout>

#include "Engine.h"
#include "ProjectWorkingState.h"
#include "Song.h"
#include "UiTheme.h"

namespace mxm::gui
{

namespace
{

enum VersionCol
{
	ColLabel = 0,
	ColDescription,
	ColDateTime,
	ColVariation,
	ColAssets,
	ColVersionCount
};

enum DiffCol
{
	ColCategory = 0,
	ColSubject,
	ColChange,
	ColDiffCount
};

QByteArray readCurrentSongXmlBytes(QString* errorOut)
{
	Song* song = Engine::getSong();
	if (!song)
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("No active project is currently loaded.");
		}
		return {};
	}

	QTemporaryFile tmp(QDir::tempPath() + QStringLiteral("/mxm-history-XXXXXX.mmp"));
	tmp.setAutoRemove(true);
	if (!tmp.open())
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("Could not create a temporary project snapshot.");
		}
		return {};
	}
	const QString tmpPath = tmp.fileName();
	tmp.close();

	if (!song->saveProjectFile(tmpPath, false))
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("Could not capture the current project state.");
		}
		return {};
	}

	QFile file(tmpPath);
	if (!file.open(QIODevice::ReadOnly))
	{
		if (errorOut)
		{
			*errorOut = QStringLiteral("Could not read the temporary project snapshot.");
		}
		return {};
	}
	return file.readAll();
}

QString formatTimestamp(qint64 ms)
{
	if (ms <= 0)
	{
		return QStringLiteral("—");
	}
	return QDateTime::fromMSecsSinceEpoch(ms).toLocalTime().toString(QStringLiteral("yyyy-MM-dd HH:mm"));
}

} // namespace

ProjectHistoryDialog::ProjectHistoryDialog(ProjectWorkingState* workingState, QWidget* parent)
	: QDialog(parent)
	, m_workingState(workingState)
{
	setWindowTitle(tr("Project History & Variations"));
	setAccessibleName(tr("Project History and Variations Dialog"));
	setMinimumSize(820, 520);
	resize(960, 620);

	auto* rootLayout = new QVBoxLayout(this);
	rootLayout->setContentsMargins(theme::SpaceLG, theme::SpaceLG, theme::SpaceLG, theme::SpaceLG);
	rootLayout->setSpacing(theme::SpaceMD);

	// Status banner
	m_bannerWidget = new QWidget(this);
	m_bannerWidget->setObjectName(QStringLiteral("historyStatusBanner"));
	m_bannerWidget->setAccessibleName(tr("Project History status"));
	auto* bannerLayout = new QHBoxLayout(m_bannerWidget);
	bannerLayout->setContentsMargins(theme::SpaceMD, theme::SpaceSM, theme::SpaceMD, theme::SpaceSM);
	bannerLayout->setSpacing(theme::SpaceMD);

	m_statusBadgeLabel = new QLabel(this);
	m_statusBadgeLabel->setAccessibleName(tr("History status badge"));
	QFont badgeFont = font();
	badgeFont.setPixelSize(theme::FontSizeCaption);
	badgeFont.setBold(true);
	m_statusBadgeLabel->setFont(badgeFont);
	bannerLayout->addWidget(m_statusBadgeLabel);

	m_statusMessageLabel = new QLabel(this);
	m_statusMessageLabel->setAccessibleName(tr("History status message"));
	m_statusMessageLabel->setWordWrap(true);
	m_statusMessageLabel->setStyleSheet(QStringLiteral("color: %1;").arg(theme::cssColor(theme::textPrimary())));
	bannerLayout->addWidget(m_statusMessageLabel, 1);

	m_enableHistoryButton = new QPushButton(tr("Enable Project History"), this);
	m_enableHistoryButton->setToolTip(tr("Turn on local version history for this project so you can save named versions and variations."));
	m_enableHistoryButton->setAccessibleName(tr("Enable Project History"));
	connect(m_enableHistoryButton, &QPushButton::clicked, this, &ProjectHistoryDialog::onEnableHistoryClicked);
	bannerLayout->addWidget(m_enableHistoryButton);

	rootLayout->addWidget(m_bannerWidget);

	// Variations toolbar
	m_variationBar = new QWidget(this);
	m_variationBar->setAccessibleName(tr("Project variations controls"));
	auto* varLayout = new QHBoxLayout(m_variationBar);
	varLayout->setContentsMargins(0, 0, 0, 0);
	varLayout->setSpacing(theme::SpaceSM);

	auto* varLegend = new QLabel(tr("Variation"), this);
	varLegend->setFont(theme::microLegendFont(font(), theme::FontSizeMicro, true));
	varLegend->setStyleSheet(QStringLiteral("color: %1;").arg(theme::cssColor(theme::textSecondary())));
	varLayout->addWidget(varLegend);

	m_variationCombo = new QComboBox(this);
	m_variationCombo->setMinimumWidth(220);
	m_variationCombo->setToolTip(tr("Choose which variation of this project to view or switch to."));
	m_variationCombo->setAccessibleName(tr("Variation selector"));
	connect(m_variationCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this](int)
	{
		updateButtonStates();
	});
	varLayout->addWidget(m_variationCombo);

	m_switchVariationButton = new QPushButton(tr("Switch"), this);
	m_switchVariationButton->setToolTip(tr("Switch to the selected variation while preserving unsaved edits in your current variation."));
	m_switchVariationButton->setAccessibleName(tr("Switch variation"));
	connect(m_switchVariationButton, &QPushButton::clicked, this, &ProjectHistoryDialog::onSwitchVariationClicked);
	varLayout->addWidget(m_switchVariationButton);

	m_newVariationButton = new QPushButton(tr("New Variation..."), this);
	m_newVariationButton->setToolTip(tr("Create an independent variation from the current state (for example, Acoustic Mix or Club Edit)."));
	m_newVariationButton->setAccessibleName(tr("New variation"));
	connect(m_newVariationButton, &QPushButton::clicked, this, &ProjectHistoryDialog::onNewVariationClicked);
	varLayout->addWidget(m_newVariationButton);

	varLayout->addSpacing(theme::SpaceMD);
	m_variationStateLabel = new QLabel(this);
	m_variationStateLabel->setAccessibleName(tr("Variation change indicator"));
	m_variationStateLabel->setStyleSheet(QStringLiteral("color: %1;").arg(theme::cssColor(theme::textSecondary())));
	varLayout->addWidget(m_variationStateLabel, 1);

	rootLayout->addWidget(m_variationBar);

	// Chronological versions table
	auto* historyLabel = new QLabel(tr("Saved Versions"), this);
	historyLabel->setFont(theme::microLegendFont(font(), theme::FontSizeMicro, true));
	historyLabel->setStyleSheet(QStringLiteral("color: %1;").arg(theme::cssColor(theme::textSecondary())));
	rootLayout->addWidget(historyLabel);

	m_versionsTable = new QTableWidget(0, ColVersionCount, this);
	m_versionsTable->setHorizontalHeaderLabels({
		tr("Label"),
		tr("Description"),
		tr("Date / Time"),
		tr("Variation"),
		tr("Assets")
	});
	m_versionsTable->setAccessibleName(tr("Project History versions table"));
	m_versionsTable->setToolTip(tr("Select a saved version to compare with your current work or restore."));
	m_versionsTable->setSelectionBehavior(QAbstractItemView::SelectRows);
	m_versionsTable->setSelectionMode(QAbstractItemView::SingleSelection);
	m_versionsTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
	m_versionsTable->verticalHeader()->setVisible(false);
	m_versionsTable->setAlternatingRowColors(true);
	m_versionsTable->horizontalHeader()->setSectionResizeMode(ColLabel, QHeaderView::ResizeToContents);
	m_versionsTable->horizontalHeader()->setSectionResizeMode(ColDescription, QHeaderView::Stretch);
	m_versionsTable->horizontalHeader()->setSectionResizeMode(ColDateTime, QHeaderView::ResizeToContents);
	m_versionsTable->horizontalHeader()->setSectionResizeMode(ColVariation, QHeaderView::ResizeToContents);
	m_versionsTable->horizontalHeader()->setSectionResizeMode(ColAssets, QHeaderView::ResizeToContents);
	connect(m_versionsTable, &QTableWidget::itemSelectionChanged, this, [this]()
	{
		updateButtonStates();
	});
	rootLayout->addWidget(m_versionsTable, 2);

	// Comparison panel (hidden until a comparison is requested)
	m_comparePanel = new QWidget(this);
	m_comparePanel->setAccessibleName(tr("Version comparison panel"));
	auto* compareLayout = new QVBoxLayout(m_comparePanel);
	compareLayout->setContentsMargins(0, theme::SpaceXS, 0, 0);
	compareLayout->setSpacing(theme::SpaceXS);

	m_compareSummaryLabel = new QLabel(this);
	m_compareSummaryLabel->setAccessibleName(tr("Comparison summary"));
	m_compareSummaryLabel->setStyleSheet(QStringLiteral("color: %1; font-weight: bold;")
		.arg(theme::cssColor(theme::textPrimary())));
	compareLayout->addWidget(m_compareSummaryLabel);

	m_compareTable = new QTableWidget(0, ColDiffCount, this);
	m_compareTable->setHorizontalHeaderLabels({
		tr("Area"),
		tr("Item"),
		tr("Change")
	});
	m_compareTable->setAccessibleName(tr("Version comparison details table"));
	m_compareTable->setEditTriggers(QAbstractItemView::NoEditTriggers);
	m_compareTable->setSelectionBehavior(QAbstractItemView::SelectRows);
	m_compareTable->verticalHeader()->setVisible(false);
	m_compareTable->horizontalHeader()->setSectionResizeMode(ColCategory, QHeaderView::ResizeToContents);
	m_compareTable->horizontalHeader()->setSectionResizeMode(ColSubject, QHeaderView::ResizeToContents);
	m_compareTable->horizontalHeader()->setSectionResizeMode(ColChange, QHeaderView::Stretch);
	m_compareTable->setMaximumHeight(170);
	compareLayout->addWidget(m_compareTable);

	m_comparePanel->setVisible(false);
	rootLayout->addWidget(m_comparePanel, 1);

	// Action buttons
	auto* actionsLayout = new QHBoxLayout();
	actionsLayout->setSpacing(theme::SpaceSM);

	m_saveVersionButton = new QPushButton(tr("Save Version..."), this);
	m_saveVersionButton->setToolTip(tr("Save a named snapshot to Project History without overwriting your main project file."));
	m_saveVersionButton->setAccessibleName(tr("Save Version"));
	connect(m_saveVersionButton, &QPushButton::clicked, this, &ProjectHistoryDialog::onSaveVersionClicked);
	actionsLayout->addWidget(m_saveVersionButton);

	m_compareButton = new QPushButton(tr("Compare with Current"), this);
	m_compareButton->setToolTip(tr("Show musical and project differences between the selected version and your current work."));
	m_compareButton->setAccessibleName(tr("Compare with Current"));
	connect(m_compareButton, &QPushButton::clicked, this, &ProjectHistoryDialog::onCompareWithCurrentClicked);
	actionsLayout->addWidget(m_compareButton);

	m_restoreButton = new QPushButton(tr("Restore This Version"), this);
	m_restoreButton->setToolTip(tr("Restore the selected version into your workspace. A safety checkpoint is saved first."));
	m_restoreButton->setAccessibleName(tr("Restore This Version"));
	connect(m_restoreButton, &QPushButton::clicked, this, &ProjectHistoryDialog::onRestoreSelectedClicked);
	actionsLayout->addWidget(m_restoreButton);

	actionsLayout->addStretch(1);

	m_closeButton = new QPushButton(tr("Close"), this);
	m_closeButton->setToolTip(tr("Close Project History & Variations."));
	m_closeButton->setAccessibleName(tr("Close"));
	connect(m_closeButton, &QPushButton::clicked, this, &QDialog::accept);
	actionsLayout->addWidget(m_closeButton);

	rootLayout->addLayout(actionsLayout);

	initializeOrOpenHistory();
	refreshAll();
}

QString ProjectHistoryDialog::currentProjectPath() const
{
	Song* song = Engine::getSong();
	return song ? song->projectFileName() : QString();
}

void ProjectHistoryDialog::initializeOrOpenHistory()
{
	const QString projectPath = currentProjectPath();
	if (projectPath.isEmpty())
	{
		showStatusBanner(
			tr("Save this project to a file first to enable Project History and Variations."),
			false);
		return;
	}

	QString err;
	if (!m_historyService.openHistory(projectPath, &err))
	{
		showStatusBanner(err.isEmpty()
			? tr("Project History is not enabled for this project yet.")
			: err,
			false);
		return;
	}

	showStatusBanner(
		tr("History storage is active for \"%1\".").arg(QFileInfo(projectPath).fileName()),
		false);
}

void ProjectHistoryDialog::showStatusBanner(const QString& message, bool isError)
{
	const theme::SemanticState state = isError
		? theme::SemanticState::Error
		: (m_historyService.isInitialized() ? theme::SemanticState::Active : theme::SemanticState::Warning);
	const QColor accent = theme::semanticColor(state);
	const QString cue = theme::semanticStateCue(state);

	m_statusBadgeLabel->setText(m_historyService.isInitialized() && !isError
		? QStringLiteral("%1 ACTIVE").arg(cue)
		: (isError ? QStringLiteral("%1 ERR").arg(cue) : QStringLiteral("%1 OFF").arg(cue)));
	m_statusBadgeLabel->setStyleSheet(QStringLiteral("color: %1;").arg(theme::cssColor(accent)));
	m_bannerWidget->setStyleSheet(QStringLiteral(
		"QWidget#historyStatusBanner { background-color: %1; border: 1px solid %2; border-radius: 4px; }")
		.arg(theme::cssColor(theme::recessedBg()), theme::cssColor(accent)));
	m_statusMessageLabel->setText(message);
}

void ProjectHistoryDialog::refreshAll()
{
	const bool ready = m_historyService.isInitialized();
	m_enableHistoryButton->setVisible(!ready && !currentProjectPath().isEmpty());
	m_variationBar->setEnabled(ready);
	m_versionsTable->setEnabled(ready);

	populateVariations();
	populateVersionTable();
	updateButtonStates();
}

void ProjectHistoryDialog::populateVariations()
{
	m_variationCombo->blockSignals(true);
	m_variationCombo->clear();
	m_variations.clear();
	m_variationStateLabel->clear();

	if (!m_historyService.isInitialized())
	{
		m_variationCombo->blockSignals(false);
		return;
	}

	m_variations = m_historyService.listVariations(m_workingState);
	int currentIndex = 0;
	for (std::size_t i = 0; i < m_variations.size(); ++i)
	{
		const ProjectVariation& var = m_variations[i];
		QString display = var.name;
		if (var.isCurrent)
		{
			display += tr(" (Active)");
			currentIndex = static_cast<int>(i);
			m_variationStateLabel->setText(var.hasUnpublishedWorkingChanges
				? tr("● Unsaved changes in active variation")
				: tr("✓ Active variation matches last saved version"));
		}
		else if (var.hasUnpublishedWorkingChanges)
		{
			display += tr(" •");
		}
		m_variationCombo->addItem(display, var.name);
	}
	if (m_variationCombo->count() > 0)
	{
		m_variationCombo->setCurrentIndex(currentIndex);
	}
	m_variationCombo->blockSignals(false);
}

void ProjectHistoryDialog::populateVersionTable()
{
	m_versionsTable->setRowCount(0);
	m_versions.clear();
	if (!m_historyService.isInitialized())
	{
		return;
	}

	m_versions = m_historyService.listVersions();
	m_versionsTable->setRowCount(static_cast<int>(m_versions.size()));

	for (int row = 0; row < static_cast<int>(m_versions.size()); ++row)
	{
		const ProjectVersionEntry& entry = m_versions[static_cast<std::size_t>(row)];

		QString labelText = entry.label;
		if (entry.isCurrent)
		{
			labelText = QStringLiteral("▸ %1").arg(labelText);
		}
		if (entry.isAutomaticCheckpoint)
		{
			labelText += tr(" [Checkpoint]");
		}

		auto* labelItem = new QTableWidgetItem(labelText);
		labelItem->setData(Qt::UserRole, entry.internalId);
		if (entry.isCurrent)
		{
			QFont f = labelItem->font();
			f.setBold(true);
			labelItem->setFont(f);
			labelItem->setForeground(theme::semanticColor(theme::SemanticState::Selection));
		}

		auto* descItem = new QTableWidgetItem(entry.description);
		auto* dateItem = new QTableWidgetItem(formatTimestamp(entry.createdAtMs));
		dateItem->setFont(theme::tabularMonoFont(theme::FontSizeCaption));
		auto* varItem = new QTableWidgetItem(entry.variationName);

		QString assetText = QString::number(entry.assetCount);
		if (entry.missingAssetCount > 0)
		{
			assetText = tr("%1 (%2 missing)").arg(entry.assetCount).arg(entry.missingAssetCount);
		}
		auto* assetsItem = new QTableWidgetItem(assetText);
		assetsItem->setFont(theme::tabularMonoFont(theme::FontSizeCaption));
		if (entry.missingAssetCount > 0)
		{
			assetsItem->setForeground(theme::semanticColor(theme::SemanticState::Warning));
		}

		m_versionsTable->setItem(row, ColLabel, labelItem);
		m_versionsTable->setItem(row, ColDescription, descItem);
		m_versionsTable->setItem(row, ColDateTime, dateItem);
		m_versionsTable->setItem(row, ColVariation, varItem);
		m_versionsTable->setItem(row, ColAssets, assetsItem);
	}
}

void ProjectHistoryDialog::updateButtonStates()
{
	const bool ready = m_historyService.isInitialized();
	const bool hasSelection = !selectedVersionId().isEmpty();

	m_saveVersionButton->setEnabled(ready);
	m_newVariationButton->setEnabled(ready);
	m_compareButton->setEnabled(ready && hasSelection);
	m_restoreButton->setEnabled(ready && hasSelection);

	bool canSwitch = false;
	if (ready && m_variationCombo->currentIndex() >= 0)
	{
		const QString chosenName = m_variationCombo->currentData().toString();
		canSwitch = !chosenName.isEmpty()
			&& chosenName.compare(m_historyService.currentVariationName(), Qt::CaseInsensitive) != 0;
	}
	m_switchVariationButton->setEnabled(canSwitch);
}

QString ProjectHistoryDialog::selectedVersionId() const
{
	const int row = m_versionsTable->currentRow();
	if (row < 0)
	{
		return {};
	}
	const QTableWidgetItem* item = m_versionsTable->item(row, ColLabel);
	return item ? item->data(Qt::UserRole).toString() : QString();
}

void ProjectHistoryDialog::onEnableHistoryClicked()
{
	const QString projectPath = currentProjectPath();
	if (projectPath.isEmpty())
	{
		showStatusBanner(tr("Please save the project to a file before enabling Project History."), true);
		return;
	}

	QString snapErr;
	const QByteArray initialXml = readCurrentSongXmlBytes(&snapErr);
	if (initialXml.isEmpty())
	{
		showStatusBanner(snapErr, true);
		return;
	}

	QString initErr;
	if (!m_historyService.initializeHistory(projectPath, initialXml, m_workingState, &initErr))
	{
		showStatusBanner(initErr, true);
		return;
	}

	showStatusBanner(tr("Project History is now enabled for this project."), false);
	refreshAll();
}

void ProjectHistoryDialog::onSaveVersionClicked()
{
	if (!m_historyService.isInitialized() || !m_workingState)
	{
		return;
	}

	QDialog prompt(this);
	prompt.setWindowTitle(tr("Save Version"));
	prompt.setAccessibleName(tr("Save Version Dialog"));
	prompt.setMinimumWidth(420);

	auto* layout = new QVBoxLayout(&prompt);
	layout->setSpacing(theme::SpaceSM);

	auto* labelTitle = new QLabel(tr("Version label:"), &prompt);
	auto* labelEdit = new QLineEdit(&prompt);
	labelEdit->setPlaceholderText(tr("e.g. Chorus arrangement locked"));
	labelEdit->setAccessibleName(tr("Version label"));
	layout->addWidget(labelTitle);
	layout->addWidget(labelEdit);

	auto* descTitle = new QLabel(tr("Description (optional):"), &prompt);
	auto* descEdit = new QPlainTextEdit(&prompt);
	descEdit->setPlaceholderText(tr("Notes about what changed in this version..."));
	descEdit->setAccessibleName(tr("Version description"));
	descEdit->setMaximumHeight(96);
	layout->addWidget(descTitle);
	layout->addWidget(descEdit);

	auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &prompt);
	connect(buttons, &QDialogButtonBox::accepted, &prompt, &QDialog::accept);
	connect(buttons, &QDialogButtonBox::rejected, &prompt, &QDialog::reject);
	layout->addWidget(buttons);

	if (prompt.exec() != QDialog::Accepted)
	{
		return;
	}

	QString snapErr;
	const QByteArray currentXml = readCurrentSongXmlBytes(&snapErr);
	if (!currentXml.isEmpty() && m_workingState->isOpen())
	{
		const quint64 seq = m_workingState->enqueueStateUpdate(currentXml);
		m_workingState->waitForSequence(seq);
	}

	const QString projectDir = QFileInfo(currentProjectPath()).absolutePath();
	const HistoryOperationResult res = m_historyService.createVersion(
		labelEdit->text(),
		descEdit->toPlainText(),
		*m_workingState,
		projectDir,
		false);

	if (!res.success)
	{
		showStatusBanner(res.userErrorMessage, true);
		return;
	}

	showStatusBanner(res.userMessage, false);
	refreshAll();
}

void ProjectHistoryDialog::onNewVariationClicked()
{
	if (!m_historyService.isInitialized() || !m_workingState)
	{
		return;
	}

	bool ok = false;
	const QString name = QInputDialog::getText(
		this,
		tr("New Variation"),
		tr("Variation name (e.g. Acoustic Mix, Radio Edit):"),
		QLineEdit::Normal,
		QString(),
		&ok);
	if (!ok || name.trimmed().isEmpty())
	{
		return;
	}

	QString snapErr;
	const QByteArray currentXml = readCurrentSongXmlBytes(&snapErr);
	if (!currentXml.isEmpty() && m_workingState->isOpen())
	{
		const quint64 seq = m_workingState->enqueueStateUpdate(currentXml);
		m_workingState->waitForSequence(seq);
	}

	const HistoryOperationResult res = m_historyService.createVariation(
		name.trimmed(),
		*m_workingState,
		QFileInfo(currentProjectPath()).absolutePath());
	if (!res.success)
	{
		showStatusBanner(res.userErrorMessage, true);
		return;
	}

	showStatusBanner(res.userMessage, false);
	refreshAll();
}

void ProjectHistoryDialog::onSwitchVariationClicked()
{
	if (!m_historyService.isInitialized() || !m_workingState)
	{
		return;
	}
	const QString targetName = m_variationCombo->currentData().toString();
	if (targetName.isEmpty())
	{
		return;
	}

	const QString canonicalPath = currentProjectPath();
	QString snapErr;
	const QByteArray currentXml = readCurrentSongXmlBytes(&snapErr);
	if (!currentXml.isEmpty() && m_workingState->isOpen())
	{
		const quint64 seq = m_workingState->enqueueStateUpdate(currentXml);
		m_workingState->waitForSequence(seq);
	}

	const HistoryOperationResult res = m_historyService.switchVariation(
		targetName,
		*m_workingState,
		QFileInfo(canonicalPath).absolutePath());
	if (!res.success)
	{
		showStatusBanner(res.userErrorMessage, true);
		return;
	}

	if (!res.restoredProjectXml.isEmpty())
	{
		QString loadErr;
		if (!loadRestoredXmlIntoSong(res.restoredProjectXml, canonicalPath, &loadErr))
		{
			showStatusBanner(loadErr, true);
			return;
		}
	}

	showStatusBanner(res.userMessage, false);
	refreshAll();
}

void ProjectHistoryDialog::onCompareWithCurrentClicked()
{
	if (!m_historyService.isInitialized() || !m_workingState)
	{
		return;
	}
	const QString versionId = selectedVersionId();
	if (versionId.isEmpty())
	{
		return;
	}

	QString snapErr;
	const QByteArray currentXml = readCurrentSongXmlBytes(&snapErr);
	if (!currentXml.isEmpty() && m_workingState->isOpen())
	{
		const quint64 seq = m_workingState->enqueueStateUpdate(currentXml);
		m_workingState->waitForSequence(seq);
	}

	const SemanticComparisonResult cmp = m_historyService.compareWithCurrent(versionId, *m_workingState);
	if (!cmp.success)
	{
		showStatusBanner(cmp.userErrorMessage, true);
		return;
	}

	m_compareSummaryLabel->setText(cmp.summaryText);
	m_compareTable->setRowCount(static_cast<int>(cmp.items.size()));
	for (int row = 0; row < static_cast<int>(cmp.items.size()); ++row)
	{
		const SemanticDiffItem& item = cmp.items[static_cast<std::size_t>(row)];
		m_compareTable->setItem(row, ColCategory, new QTableWidgetItem(item.category));
		m_compareTable->setItem(row, ColSubject, new QTableWidgetItem(item.subject));
		m_compareTable->setItem(row, ColChange, new QTableWidgetItem(item.summary));
	}
	m_comparePanel->setVisible(true);
}

void ProjectHistoryDialog::onRestoreSelectedClicked()
{
	if (!m_historyService.isInitialized() || !m_workingState)
	{
		return;
	}
	const QString versionId = selectedVersionId();
	if (versionId.isEmpty())
	{
		return;
	}

	const auto answer = QMessageBox::question(
		this,
		tr("Restore Version?"),
		tr("A safety checkpoint of your current work will be saved first.\n\n"
		   "Your main project file will not be overwritten until you explicitly save.\n\n"
		   "Do you want to restore the selected version?"),
		QMessageBox::Yes | QMessageBox::Cancel,
		QMessageBox::Cancel);
	if (answer != QMessageBox::Yes)
	{
		return;
	}

	const QString canonicalPath = currentProjectPath();
	QString snapErr;
	const QByteArray currentXml = readCurrentSongXmlBytes(&snapErr);
	if (!currentXml.isEmpty() && m_workingState->isOpen())
	{
		const quint64 seq = m_workingState->enqueueStateUpdate(currentXml);
		m_workingState->waitForSequence(seq);
	}

	const HistoryOperationResult res = m_historyService.restoreVersion(
		versionId,
		*m_workingState,
		QFileInfo(canonicalPath).absolutePath(),
		true);
	if (!res.success)
	{
		showStatusBanner(res.userErrorMessage, true);
		return;
	}

	if (!res.restoredProjectXml.isEmpty())
	{
		QString loadErr;
		if (!loadRestoredXmlIntoSong(res.restoredProjectXml, canonicalPath, &loadErr))
		{
			showStatusBanner(loadErr, true);
			return;
		}
	}

	if (!res.missingAssets.isEmpty())
	{
		QMessageBox::warning(
			this,
			tr("Missing Files"),
			tr("This version references %1 file(s) that could not be found:\n\n%2")
				.arg(res.missingAssets.size())
				.arg(res.missingAssets.join(QLatin1Char('\n'))));
	}

	showStatusBanner(res.userMessage, false);
	refreshAll();
}

bool ProjectHistoryDialog::loadRestoredXmlIntoSong(const QByteArray& xmlBytes,
	const QString& canonicalProjectPath,
	QString* errorOut)
{
	Song* song = Engine::getSong();
	if (!song)
	{
		if (errorOut)
		{
			*errorOut = tr("No active project is currently loaded.");
		}
		return false;
	}

	QTemporaryFile tmp(QDir::tempPath() + QStringLiteral("/mxm-restore-XXXXXX.mmp"));
	tmp.setAutoRemove(true);
	if (!tmp.open())
	{
		if (errorOut)
		{
			*errorOut = tr("Could not prepare the restored version for loading.");
		}
		return false;
	}
	if (tmp.write(xmlBytes) != xmlBytes.size())
	{
		if (errorOut)
		{
			*errorOut = tr("Could not write the restored version to a temporary file.");
		}
		return false;
	}
	const QString tmpPath = tmp.fileName();
	tmp.close();

	song->loadProject(tmpPath);
	if (!canonicalProjectPath.isEmpty())
	{
		song->setProjectFileName(canonicalProjectPath);
	}
	return true;
}

} // namespace mxm::gui
