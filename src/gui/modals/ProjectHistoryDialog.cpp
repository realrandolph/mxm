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

#include <algorithm>
#include <functional>
#include <map>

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
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QVBoxLayout>

#include "Engine.h"
#include "ProjectWorkingState.h"
#include "Song.h"
#include "UiTheme.h"

namespace mxm::gui
{

namespace
{

enum TreeCol
{
	ColVersion = 0,
	ColNotes,
	ColDateTime,
	ColAssets,
	ColTreeCount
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

QString formatAssetCount(int assetCount, int missingCount)
{
	if (missingCount > 0)
	{
		return ProjectHistoryDialog::tr("%1 (%2 missing)").arg(assetCount).arg(missingCount);
	}
	return QString::number(assetCount);
}

bool isDefaultVersionTitle(int versionNumber, const QString& title)
{
	const QString trimmed = title.trimmed();
	if (trimmed.isEmpty())
	{
		return true;
	}
	const QString defaultTitle = QStringLiteral("Version %1").arg(versionNumber);
	return trimmed.compare(defaultTitle, Qt::CaseInsensitive) == 0;
}

} // namespace

ProjectHistoryDialog::ProjectHistoryDialog(ProjectWorkingState* workingState,
	ProjectHistoryService* historyService,
	QWidget* parent)
	: QDialog(parent)
	, m_workingState(workingState)
	, m_externalHistoryService(historyService)
{
	setWindowTitle(tr("Project History & Variations"));
	setAccessibleName(tr("Project History and Variations Dialog"));
	setMinimumSize(780, 480);
	resize(900, 580);

	auto* rootLayout = new QVBoxLayout(this);
	rootLayout->setContentsMargins(theme::SpaceLG, theme::SpaceLG, theme::SpaceLG, theme::SpaceLG);
	rootLayout->setSpacing(theme::SpaceMD);

	// Minimal header row: Variation dropdown + New Variation + v<N> badge
	m_headerBar = new QWidget(this);
	m_headerBar->setAccessibleName(tr("Project variation and version header"));
	auto* headerLayout = new QHBoxLayout(m_headerBar);
	headerLayout->setContentsMargins(0, 0, 0, 0);
	headerLayout->setSpacing(theme::SpaceSM);

	auto* varLegend = new QLabel(tr("Variation"), this);
	varLegend->setFont(theme::microLegendFont(font(), theme::FontSizeMicro, true));
	varLegend->setStyleSheet(QStringLiteral("color: %1;").arg(theme::cssColor(theme::textSecondary())));
	headerLayout->addWidget(varLegend);

	m_variationCombo = new QComboBox(this);
	m_variationCombo->setMinimumWidth(200);
	m_variationCombo->setToolTip(tr(
		"Switch between saved variations of this project without losing unsaved changes."));
	m_variationCombo->setAccessibleName(tr("Variation selector"));
	connect(m_variationCombo, QOverload<int>::of(&QComboBox::activated),
		this, &ProjectHistoryDialog::onVariationComboActivated);
	headerLayout->addWidget(m_variationCombo);

	m_newVariationButton = new QPushButton(tr("New Variation"), this);
	m_newVariationButton->setToolTip(tr(
		"Create an alternate creative direction from the current state without losing unsaved changes."));
	m_newVariationButton->setAccessibleName(tr("New Variation"));
	connect(m_newVariationButton, &QPushButton::clicked,
		this, &ProjectHistoryDialog::onNewVariationClicked);
	headerLayout->addWidget(m_newVariationButton);

	headerLayout->addStretch(1);

	m_versionBadgeLabel = new QLabel(this);
	m_versionBadgeLabel->setFont(theme::tabularMonoFont(theme::FontSizeCaption, true));
	m_versionBadgeLabel->setAccessibleName(tr("Current version number"));
	m_versionBadgeLabel->setStyleSheet(QStringLiteral(
		"color: %1; background: %2; border: 1px solid %3; border-radius: 3px; padding: 3px 9px;")
		.arg(theme::cssColor(theme::textPrimary()),
			theme::cssColor(theme::recessedBg()),
			theme::cssColor(theme::hairline())));
	headerLayout->addWidget(m_versionBadgeLabel);

	rootLayout->addWidget(m_headerBar);

	// Inline status/error line (hidden when empty)
	m_noticeLabel = new QLabel(this);
	m_noticeLabel->setWordWrap(true);
	m_noticeLabel->setAccessibleName(tr("Project history notice"));
	m_noticeLabel->setVisible(false);
	rootLayout->addWidget(m_noticeLabel);

	// Collapsible version-grouped history tree
	m_versionsTree = new QTreeWidget(this);
	m_versionsTree->setColumnCount(ColTreeCount);
	m_versionsTree->setHeaderLabels({
		tr("Version / Save"),
		tr("Notes"),
		tr("Date / Time"),
		tr("Assets")
	});
	m_versionsTree->setAccessibleName(tr("Project History versions tree"));
	m_versionsTree->setToolTip(tr(
		"Expand any version group to inspect individual saves. Select a version or save to compare or restore."));
	m_versionsTree->setSelectionBehavior(QAbstractItemView::SelectRows);
	m_versionsTree->setSelectionMode(QAbstractItemView::SingleSelection);
	m_versionsTree->setEditTriggers(QAbstractItemView::NoEditTriggers);
	m_versionsTree->setUniformRowHeights(true);
	m_versionsTree->setRootIsDecorated(true);
	m_versionsTree->setAnimated(true);

	auto* treeHeader = m_versionsTree->header();
	treeHeader->setStretchLastSection(false);
	treeHeader->setSectionResizeMode(ColVersion, QHeaderView::ResizeToContents);
	treeHeader->setSectionResizeMode(ColNotes, QHeaderView::Stretch);
	treeHeader->setSectionResizeMode(ColDateTime, QHeaderView::ResizeToContents);
	treeHeader->setSectionResizeMode(ColAssets, QHeaderView::ResizeToContents);

	connect(m_versionsTree, &QTreeWidget::itemSelectionChanged, this, [this]()
	{
		updateButtonStates();
	});
	rootLayout->addWidget(m_versionsTree, 2);

	// Concise musical comparison panel (shown only when comparing)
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
	m_compareTable->setMaximumHeight(165);
	compareLayout->addWidget(m_compareTable);

	m_comparePanel->setVisible(false);
	rootLayout->addWidget(m_comparePanel, 1);

	// Clean action bar
	auto* actionsLayout = new QHBoxLayout();
	actionsLayout->setSpacing(theme::SpaceSM);

	m_saveVersionButton = new QPushButton(tr("Save as New Version..."), this);
	m_saveVersionButton->setToolTip(tr("Save current state and bump to the next version number."));
	m_saveVersionButton->setAccessibleName(tr("Save as New Version"));
	connect(m_saveVersionButton, &QPushButton::clicked,
		this, &ProjectHistoryDialog::onSaveVersionClicked);
	actionsLayout->addWidget(m_saveVersionButton);

	m_compareButton = new QPushButton(tr("Compare with Current"), this);
	m_compareButton->setToolTip(tr("Show musical differences between the selected entry and your current project."));
	m_compareButton->setAccessibleName(tr("Compare with Current"));
	connect(m_compareButton, &QPushButton::clicked,
		this, &ProjectHistoryDialog::onCompareWithCurrentClicked);
	actionsLayout->addWidget(m_compareButton);

	m_restoreButton = new QPushButton(tr("Restore"), this);
	m_restoreButton->setToolTip(tr(
		"Restore the selected entry into your working project. A safety checkpoint is saved first and your project file is not overwritten until you Save."));
	m_restoreButton->setAccessibleName(tr("Restore selected entry"));
	connect(m_restoreButton, &QPushButton::clicked,
		this, &ProjectHistoryDialog::onRestoreSelectedClicked);
	actionsLayout->addWidget(m_restoreButton);

	actionsLayout->addStretch(1);

	m_closeButton = new QPushButton(tr("Close"), this);
	m_closeButton->setToolTip(tr("Close Project History & Variations."));
	m_closeButton->setAccessibleName(tr("Close"));
	connect(m_closeButton, &QPushButton::clicked, this, &QDialog::accept);
	actionsLayout->addWidget(m_closeButton);

	rootLayout->addLayout(actionsLayout);

	ensureHistoryReady();
	refreshAll();
}

ProjectHistoryService& ProjectHistoryDialog::historyService()
{
	return m_externalHistoryService ? *m_externalHistoryService : m_ownedHistoryService;
}

const ProjectHistoryService& ProjectHistoryDialog::historyService() const
{
	return m_externalHistoryService ? *m_externalHistoryService : m_ownedHistoryService;
}

QString ProjectHistoryDialog::currentProjectPath() const
{
	Song* song = Engine::getSong();
	return song ? song->projectFileName() : QString();
}

void ProjectHistoryDialog::ensureHistoryReady()
{
	const QString projectPath = currentProjectPath();
	if (projectPath.isEmpty())
	{
		showNotice(tr("Save this project to a file to begin tracking versions and variations."), false);
		return;
	}

	QString snapErr;
	const QByteArray currentXml = readCurrentSongXmlBytes(&snapErr);

	QString err;
	if (!historyService().ensureInitialized(projectPath, currentXml, m_workingState, &err))
	{
		showNotice(err.isEmpty()
			? tr("Could not open history for this project.")
			: err,
			true);
	}
}

void ProjectHistoryDialog::showNotice(const QString& message, bool isError)
{
	if (message.isEmpty())
	{
		m_noticeLabel->clear();
		m_noticeLabel->setVisible(false);
		return;
	}
	const QColor color = isError
		? theme::semanticColor(theme::SemanticState::Error)
		: theme::textSecondary();
	m_noticeLabel->setStyleSheet(QStringLiteral("color: %1; font-size: %2px;")
		.arg(theme::cssColor(color))
		.arg(theme::FontSizeCaption));
	m_noticeLabel->setText(message);
	m_noticeLabel->setVisible(true);
}

void ProjectHistoryDialog::markChanged()
{
	m_hasChanged = true;
	emit historyChanged();
}

void ProjectHistoryDialog::refreshAll()
{
	const bool ready = historyService().isInitialized();
	m_headerBar->setEnabled(ready);
	m_versionsTree->setEnabled(ready);

	if (ready)
	{
		const int versionNum = std::max(1, historyService().currentVersionNumber());
		m_versionBadgeLabel->setText(tr("v%1").arg(versionNum));
		m_versionBadgeLabel->setToolTip(tr("Current version number: %1").arg(versionNum));
	}
	else
	{
		m_versionBadgeLabel->setText(tr("Unsaved"));
		m_versionBadgeLabel->setToolTip(tr("Save this project to start version numbering."));
	}

	populateVariations();
	populateVersionTree();
	updateButtonStates();
}

void ProjectHistoryDialog::populateVariations()
{
	m_variationCombo->blockSignals(true);
	m_variationCombo->clear();
	m_variations.clear();

	if (!historyService().isInitialized())
	{
		m_variationCombo->addItem(tr("Main"));
		m_variationCombo->blockSignals(false);
		return;
	}

	m_variations = historyService().listVariations(m_workingState);
	int currentIndex = 0;
	for (std::size_t i = 0; i < m_variations.size(); ++i)
	{
		const ProjectVariation& var = m_variations[i];
		QString display = var.name;
		if (var.hasUnpublishedWorkingChanges && var.isCurrent)
		{
			display += QStringLiteral(" •");
		}
		if (var.isCurrent)
		{
			currentIndex = static_cast<int>(i);
		}
		m_variationCombo->addItem(display, var.name);
	}
	if (m_variationCombo->count() > 0)
	{
		m_variationCombo->setCurrentIndex(currentIndex);
	}
	m_variationCombo->blockSignals(false);
}

void ProjectHistoryDialog::populateVersionTree()
{
	m_versionsTree->clear();
	m_versions.clear();
	if (!historyService().isInitialized())
	{
		return;
	}

	m_versions = historyService().listVersions();
	if (m_versions.empty())
	{
		return;
	}

	// Group entries by versionNumber, newest version first.
	std::map<int, std::vector<ProjectVersionEntry>, std::greater<int>> groups;
	for (const ProjectVersionEntry& entry : m_versions)
	{
		const int versionNum = entry.versionNumber > 0 ? entry.versionNumber : 1;
		groups[versionNum].push_back(entry);
	}

	const QFont monoFont = theme::tabularMonoFont(theme::FontSizeCaption);
	const QColor selectionColor = theme::semanticColor(theme::SemanticState::Selection);
	const QColor warningColor = theme::semanticColor(theme::SemanticState::Warning);

	bool isFirstGroup = true;
	for (auto& [versionNum, entries] : groups)
	{
		std::sort(entries.begin(), entries.end(),
			[](const ProjectVersionEntry& a, const ProjectVersionEntry& b)
			{
				if (a.createdAtMs != b.createdAtMs)
				{
					return a.createdAtMs > b.createdAtMs;
				}
				return a.sequenceNumber > b.sequenceNumber;
			});

		QString groupTitle;
		bool groupContainsCurrent = false;
		for (const ProjectVersionEntry& entry : entries)
		{
			if (entry.isCurrent)
			{
				groupContainsCurrent = true;
			}
			if (entry.isVersionBump && !isDefaultVersionTitle(versionNum, entry.versionTitle))
			{
				groupTitle = entry.versionTitle.trimmed();
			}
		}
		if (groupTitle.isEmpty())
		{
			for (const ProjectVersionEntry& entry : entries)
			{
				if (!isDefaultVersionTitle(versionNum, entry.versionTitle))
				{
					groupTitle = entry.versionTitle.trimmed();
					break;
				}
			}
		}

		const ProjectVersionEntry& latest = entries.front();
		const QString groupLabel = groupTitle.isEmpty()
			? tr("Version %1").arg(versionNum)
			: tr("Version %1 — %2").arg(versionNum).arg(groupTitle);
		const int saveCount = static_cast<int>(entries.size());
		const QString countText = (saveCount == 1)
			? tr("1 save")
			: tr("%1 saves").arg(saveCount);

		auto* groupItem = new QTreeWidgetItem(m_versionsTree);
		groupItem->setText(ColVersion, groupLabel);
		groupItem->setText(ColNotes, countText);
		groupItem->setText(ColDateTime, formatTimestamp(latest.createdAtMs));
		groupItem->setText(ColAssets, formatAssetCount(latest.assetCount, latest.missingAssetCount));
		groupItem->setData(ColVersion, Qt::UserRole, latest.internalId);

		QFont groupFont = groupItem->font(ColVersion);
		groupFont.setBold(true);
		groupItem->setFont(ColVersion, groupFont);
		groupItem->setFont(ColDateTime, monoFont);
		groupItem->setFont(ColAssets, monoFont);
		groupItem->setForeground(ColNotes, theme::textSecondary());

		if (isFirstGroup || groupContainsCurrent)
		{
			groupItem->setForeground(ColVersion, selectionColor);
		}
		if (latest.missingAssetCount > 0)
		{
			groupItem->setForeground(ColAssets, warningColor);
		}

		for (const ProjectVersionEntry& entry : entries)
		{
			QString kindLabel;
			if (entry.isVersionBump)
			{
				kindLabel = tr("New Version");
			}
			else if (entry.isAutomaticCheckpoint)
			{
				kindLabel = tr("Auto-checkpoint");
			}
			else
			{
				kindLabel = tr("Save");
			}

			const QString trimmedLabel = entry.label.trimmed();
			const bool hasCustomLabel = !trimmedLabel.isEmpty()
				&& trimmedLabel.compare(QStringLiteral("Saved"), Qt::CaseInsensitive) != 0
				&& !(entry.isVersionBump && isDefaultVersionTitle(versionNum, trimmedLabel));

			QString childText = hasCustomLabel
				? tr("%1 — %2").arg(kindLabel, trimmedLabel)
				: kindLabel;
			if (entry.isCurrent)
			{
				childText = QStringLiteral("▸ %1").arg(childText);
			}

			auto* childItem = new QTreeWidgetItem(groupItem);
			childItem->setText(ColVersion, childText);
			childItem->setText(ColNotes, entry.description);
			childItem->setText(ColDateTime, formatTimestamp(entry.createdAtMs));
			childItem->setText(ColAssets, formatAssetCount(entry.assetCount, entry.missingAssetCount));
			childItem->setData(ColVersion, Qt::UserRole, entry.internalId);
			childItem->setFont(ColDateTime, monoFont);
			childItem->setFont(ColAssets, monoFont);

			if (entry.isCurrent)
			{
				QFont childFont = childItem->font(ColVersion);
				childFont.setBold(true);
				childItem->setFont(ColVersion, childFont);
				childItem->setForeground(ColVersion, selectionColor);
			}
			if (entry.missingAssetCount > 0)
			{
				childItem->setForeground(ColAssets, warningColor);
			}
		}

		// Expand only the topmost (current) version group by default.
		groupItem->setExpanded(isFirstGroup);
		isFirstGroup = false;
	}
}

void ProjectHistoryDialog::updateButtonStates()
{
	const bool ready = historyService().isInitialized();
	const bool hasSelection = !selectedVersionId().isEmpty();

	m_saveVersionButton->setEnabled(ready);
	m_newVariationButton->setEnabled(ready);
	m_compareButton->setEnabled(ready && hasSelection);
	m_restoreButton->setEnabled(ready && hasSelection);
}

QString ProjectHistoryDialog::selectedVersionId() const
{
	const QTreeWidgetItem* item = m_versionsTree->currentItem();
	return item ? item->data(ColVersion, Qt::UserRole).toString() : QString();
}

void ProjectHistoryDialog::onSaveVersionClicked()
{
	if (!historyService().isInitialized() || !m_workingState)
	{
		return;
	}

	const int nextVersion = std::max(1, historyService().currentVersionNumber()) + 1;

	QDialog prompt(this);
	prompt.setWindowTitle(tr("Save as New Version"));
	prompt.setAccessibleName(tr("Save as New Version Dialog"));
	prompt.setMinimumWidth(420);

	auto* layout = new QVBoxLayout(&prompt);
	layout->setSpacing(theme::SpaceSM);

	auto* labelTitle = new QLabel(tr("Version name (optional):"), &prompt);
	auto* labelEdit = new QLineEdit(&prompt);
	labelEdit->setText(tr("Version %1").arg(nextVersion));
	labelEdit->selectAll();
	labelEdit->setAccessibleName(tr("Version name"));
	layout->addWidget(labelTitle);
	layout->addWidget(labelEdit);

	auto* descTitle = new QLabel(tr("Notes (optional):"), &prompt);
	auto* descEdit = new QPlainTextEdit(&prompt);
	descEdit->setPlaceholderText(tr("What changed in this version?"));
	descEdit->setAccessibleName(tr("Version notes"));
	descEdit->setMaximumHeight(90);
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
	const HistoryOperationResult res = historyService().createVersion(
		labelEdit->text().trimmed(),
		descEdit->toPlainText().trimmed(),
		*m_workingState,
		projectDir,
		false);

	if (!res.success)
	{
		showNotice(res.userErrorMessage, true);
		return;
	}

	showNotice(res.userMessage, false);
	markChanged();
	refreshAll();
}

void ProjectHistoryDialog::onNewVariationClicked()
{
	if (!historyService().isInitialized() || !m_workingState)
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

	const HistoryOperationResult res = historyService().createVariation(
		name.trimmed(),
		*m_workingState,
		QFileInfo(currentProjectPath()).absolutePath());
	if (!res.success)
	{
		showNotice(res.userErrorMessage, true);
		return;
	}

	showNotice(res.userMessage, false);
	markChanged();
	refreshAll();
}

void ProjectHistoryDialog::onVariationComboActivated(int index)
{
	if (!historyService().isInitialized() || !m_workingState || index < 0)
	{
		return;
	}
	const QString targetName = m_variationCombo->itemData(index, Qt::UserRole).toString();
	if (targetName.isEmpty()
		|| targetName.compare(historyService().currentVariationName(), Qt::CaseInsensitive) == 0)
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

	const HistoryOperationResult res = historyService().switchVariation(
		targetName,
		*m_workingState,
		QFileInfo(canonicalPath).absolutePath());
	if (!res.success)
	{
		showNotice(res.userErrorMessage, true);
		populateVariations();
		return;
	}

	if (!res.restoredProjectXml.isEmpty())
	{
		QString loadErr;
		if (!loadRestoredXmlIntoSong(res.restoredProjectXml, canonicalPath, &loadErr))
		{
			showNotice(loadErr, true);
			populateVariations();
			return;
		}
	}

	showNotice(res.userMessage, false);
	markChanged();
	refreshAll();
}

void ProjectHistoryDialog::onCompareWithCurrentClicked()
{
	if (!historyService().isInitialized() || !m_workingState)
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

	const SemanticComparisonResult cmp = historyService().compareWithCurrent(versionId, *m_workingState);
	if (!cmp.success)
	{
		showNotice(cmp.userErrorMessage, true);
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
	if (!historyService().isInitialized() || !m_workingState)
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
		tr("Restore Entry?"),
		tr("A safety checkpoint of your current work will be saved first.\n\n"
		   "Your main project file will not be overwritten until you Save.\n\n"
		   "Restore the selected entry?"),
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

	const HistoryOperationResult res = historyService().restoreVersion(
		versionId,
		*m_workingState,
		QFileInfo(canonicalPath).absolutePath(),
		true);
	if (!res.success)
	{
		showNotice(res.userErrorMessage, true);
		return;
	}

	if (!res.restoredProjectXml.isEmpty())
	{
		QString loadErr;
		if (!loadRestoredXmlIntoSong(res.restoredProjectXml, canonicalPath, &loadErr))
		{
			showNotice(loadErr, true);
			return;
		}
	}

	if (!res.missingAssets.isEmpty())
	{
		QMessageBox::warning(
			this,
			tr("Missing Files"),
			tr("This entry references %1 file(s) that could not be found:\n\n%2")
				.arg(res.missingAssets.size())
				.arg(res.missingAssets.join(QLatin1Char('\n'))));
	}

	showNotice(res.userMessage, false);
	markChanged();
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
			*errorOut = tr("Could not prepare the restored project for loading.");
		}
		return false;
	}
	if (tmp.write(xmlBytes) != xmlBytes.size())
	{
		if (errorOut)
		{
			*errorOut = tr("Could not write the restored project to a temporary file.");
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
