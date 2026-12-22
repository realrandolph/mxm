/*
 * ProjectHistoryDialog.cpp - producer-friendly Project History and Remixes dialog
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

#include <QAbstractItemView>
#include <QAction>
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
#include <QMenu>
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

enum SaveCol
{
	ColVersion = 0,
	ColName,
	ColNotes,
	ColSaved,
	ColSaveCount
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

QString displayNameForEntry(const ProjectVersionEntry& entry)
{
	const QString trimmed = entry.label.trimmed();
	if (trimmed.isEmpty() || trimmed.compare(QStringLiteral("Saved"), Qt::CaseInsensitive) == 0)
	{
		return {};
	}
	const QString defaultTitle = QStringLiteral("Version %1").arg(std::max(1, entry.versionNumber));
	if (trimmed.compare(defaultTitle, Qt::CaseInsensitive) == 0)
	{
		return {};
	}
	return trimmed;
}

} // namespace

ProjectHistoryDialog::ProjectHistoryDialog(ProjectWorkingState* workingState,
	ProjectHistoryService* historyService,
	QWidget* parent)
	: QDialog(parent)
	, m_workingState(workingState)
	, m_externalHistoryService(historyService)
{
	setWindowTitle(tr("Project History & Remixes"));
	setAccessibleName(tr("Project History and Remixes Dialog"));
	setMinimumSize(760, 460);
	resize(880, 560);

	auto* rootLayout = new QVBoxLayout(this);
	rootLayout->setContentsMargins(theme::SpaceLG, theme::SpaceLG, theme::SpaceLG, theme::SpaceLG);
	rootLayout->setSpacing(theme::SpaceMD);

	// Header bar: Remix dropdown + New Remix... + v<N> readout
	m_headerBar = new QWidget(this);
	m_headerBar->setAccessibleName(tr("Project remix and version header"));
	auto* headerLayout = new QHBoxLayout(m_headerBar);
	headerLayout->setContentsMargins(0, 0, 0, 0);
	headerLayout->setSpacing(theme::SpaceSM);

	auto* remixLegend = new QLabel(tr("Remix:"), this);
	remixLegend->setFont(theme::microLegendFont(font(), theme::FontSizeMicro, true));
	remixLegend->setStyleSheet(QStringLiteral("color: %1;").arg(theme::cssColor(theme::textSecondary())));
	headerLayout->addWidget(remixLegend);

	m_remixCombo = new QComboBox(this);
	m_remixCombo->setMinimumWidth(200);
	m_remixCombo->setToolTip(tr(
		"Switch between saved remixes of this project without losing unsaved changes."));
	m_remixCombo->setAccessibleName(tr("Remix selector"));
	connect(m_remixCombo, QOverload<int>::of(&QComboBox::activated),
		this, &ProjectHistoryDialog::onRemixComboActivated);
	headerLayout->addWidget(m_remixCombo);

	m_newRemixButton = new QPushButton(tr("New Remix..."), this);
	m_newRemixButton->setToolTip(tr(
		"Create a new remix from the current state without losing unsaved changes."));
	m_newRemixButton->setAccessibleName(tr("New Remix"));
	connect(m_newRemixButton, &QPushButton::clicked,
		this, &ProjectHistoryDialog::onNewRemixClicked);
	headerLayout->addWidget(m_newRemixButton);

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

	// Clean flat save list for the selected Remix (newest first)
	m_savesList = new QTreeWidget(this);
	m_savesList->setColumnCount(ColSaveCount);
	m_savesList->setHeaderLabels({
		tr("Version"),
		tr("Name"),
		tr("Notes"),
		tr("Saved")
	});
	m_savesList->setAccessibleName(tr("Saved versions list"));
	m_savesList->setToolTip(tr(
		"Saved versions for the selected remix. Double-click to edit name and notes, or right-click for more actions."));
	m_savesList->setSelectionBehavior(QAbstractItemView::SelectRows);
	m_savesList->setSelectionMode(QAbstractItemView::SingleSelection);
	m_savesList->setEditTriggers(QAbstractItemView::NoEditTriggers);
	m_savesList->setUniformRowHeights(true);
	m_savesList->setRootIsDecorated(false);
	m_savesList->setItemsExpandable(false);
	m_savesList->setAlternatingRowColors(true);
	m_savesList->setContextMenuPolicy(Qt::CustomContextMenu);

	auto* listHeader = m_savesList->header();
	listHeader->setStretchLastSection(false);
	listHeader->setSectionResizeMode(ColVersion, QHeaderView::ResizeToContents);
	listHeader->setSectionResizeMode(ColName, QHeaderView::Interactive);
	listHeader->setSectionResizeMode(ColNotes, QHeaderView::Stretch);
	listHeader->setSectionResizeMode(ColSaved, QHeaderView::ResizeToContents);
	m_savesList->setColumnWidth(ColName, 180);

	connect(m_savesList, &QTreeWidget::itemSelectionChanged, this, [this]()
	{
		updateButtonStates();
	});
	connect(m_savesList, &QTreeWidget::itemDoubleClicked, this, [this]()
	{
		onEditMetadataClicked();
	});
	connect(m_savesList, &QTreeWidget::customContextMenuRequested,
		this, &ProjectHistoryDialog::onListContextMenuRequested);

	rootLayout->addWidget(m_savesList, 2);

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

	// Clean bottom action bar
	auto* actionsLayout = new QHBoxLayout();
	actionsLayout->setSpacing(theme::SpaceSM);

	m_editMetadataButton = new QPushButton(tr("Edit Name & Notes..."), this);
	m_editMetadataButton->setToolTip(tr("Add or update an optional name and notes for the selected save."));
	m_editMetadataButton->setAccessibleName(tr("Edit Name and Notes"));
	connect(m_editMetadataButton, &QPushButton::clicked,
		this, &ProjectHistoryDialog::onEditMetadataClicked);
	actionsLayout->addWidget(m_editMetadataButton);

	m_compareButton = new QPushButton(tr("Compare with Current"), this);
	m_compareButton->setToolTip(tr("Show musical differences between the selected save and your current project."));
	m_compareButton->setAccessibleName(tr("Compare with Current"));
	connect(m_compareButton, &QPushButton::clicked,
		this, &ProjectHistoryDialog::onCompareWithCurrentClicked);
	actionsLayout->addWidget(m_compareButton);

	m_restoreButton = new QPushButton(tr("Restore"), this);
	m_restoreButton->setToolTip(tr(
		"Restore the selected save into your working project. A safety checkpoint is saved first and your project file is not overwritten until you Save."));
	m_restoreButton->setAccessibleName(tr("Restore selected save"));
	connect(m_restoreButton, &QPushButton::clicked,
		this, &ProjectHistoryDialog::onRestoreSelectedClicked);
	actionsLayout->addWidget(m_restoreButton);

	actionsLayout->addStretch(1);

	m_closeButton = new QPushButton(tr("Close"), this);
	m_closeButton->setToolTip(tr("Close Project History & Remixes."));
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
		showNotice(tr("Save this project to a file to begin tracking versions and remixes."), false);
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
	m_savesList->setEnabled(ready);

	if (ready)
	{
		const int versionNum = std::max(1, historyService().currentVersionNumber());
		m_versionBadgeLabel->setText(tr("v%1").arg(versionNum));
		m_versionBadgeLabel->setToolTip(tr("Current version number: %1").arg(versionNum));
	}
	else
	{
		m_versionBadgeLabel->setText(tr("New"));
		m_versionBadgeLabel->setToolTip(tr("Save this project to start version numbering."));
	}

	populateRemixes();
	populateSaveList();
	updateButtonStates();
}

void ProjectHistoryDialog::populateRemixes()
{
	m_remixCombo->blockSignals(true);
	m_remixCombo->clear();
	m_remixes.clear();

	if (!historyService().isInitialized())
	{
		m_remixCombo->addItem(tr("Main"));
		m_remixCombo->blockSignals(false);
		return;
	}

	m_remixes = historyService().listVariations(m_workingState);
	int currentIndex = 0;
	for (std::size_t i = 0; i < m_remixes.size(); ++i)
	{
		const ProjectVariation& remix = m_remixes[i];
		if (remix.isCurrent)
		{
			currentIndex = static_cast<int>(i);
		}
		m_remixCombo->addItem(remix.name, remix.name);
	}
	if (m_remixCombo->count() > 0)
	{
		m_remixCombo->setCurrentIndex(currentIndex);
	}
	m_remixCombo->blockSignals(false);
}

void ProjectHistoryDialog::populateSaveList()
{
	m_savesList->clear();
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

	std::sort(m_versions.begin(), m_versions.end(),
		[](const ProjectVersionEntry& a, const ProjectVersionEntry& b)
		{
			if (a.versionNumber != b.versionNumber)
			{
				return a.versionNumber > b.versionNumber;
			}
			if (a.createdAtMs != b.createdAtMs)
			{
				return a.createdAtMs > b.createdAtMs;
			}
			return a.sequenceNumber > b.sequenceNumber;
		});

	const QFont monoFont = theme::tabularMonoFont(theme::FontSizeCaption);
	const QColor selectionColor = theme::semanticColor(theme::SemanticState::Selection);

	for (const ProjectVersionEntry& entry : m_versions)
	{
		const int versionNum = std::max(1, entry.versionNumber);
		QString versionText = tr("v%1").arg(versionNum);
		if (entry.isCurrent)
		{
			versionText = QStringLiteral("▸ %1").arg(versionText);
		}

		auto* item = new QTreeWidgetItem(m_savesList);
		item->setText(ColVersion, versionText);
		item->setText(ColName, displayNameForEntry(entry));
		item->setText(ColNotes, entry.description.trimmed());
		item->setText(ColSaved, formatTimestamp(entry.createdAtMs));
		item->setData(ColVersion, Qt::UserRole, entry.internalId);

		QFont verFont = monoFont;
		verFont.setBold(entry.isCurrent);
		item->setFont(ColVersion, verFont);
		item->setFont(ColSaved, monoFont);

		if (entry.isCurrent)
		{
			item->setForeground(ColVersion, selectionColor);
		}
	}
}

void ProjectHistoryDialog::updateButtonStates()
{
	const bool ready = historyService().isInitialized();
	const bool hasSelection = !selectedVersionId().isEmpty();

	m_newRemixButton->setEnabled(ready);
	m_editMetadataButton->setEnabled(ready && hasSelection);
	m_compareButton->setEnabled(ready && hasSelection);
	m_restoreButton->setEnabled(ready && hasSelection);
}

QString ProjectHistoryDialog::selectedVersionId() const
{
	const QTreeWidgetItem* item = m_savesList->currentItem();
	return item ? item->data(ColVersion, Qt::UserRole).toString() : QString();
}

const ProjectVersionEntry* ProjectHistoryDialog::findVersionEntry(const QString& versionId) const
{
	for (const ProjectVersionEntry& entry : m_versions)
	{
		if (entry.internalId == versionId)
		{
			return &entry;
		}
	}
	return nullptr;
}

void ProjectHistoryDialog::onNewRemixClicked()
{
	if (!historyService().isInitialized() || !m_workingState)
	{
		return;
	}

	bool ok = false;
	const QString name = QInputDialog::getText(
		this,
		tr("New Remix"),
		tr("Remix name (e.g. Acoustic Mix, Radio Edit):"),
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

void ProjectHistoryDialog::onRemixComboActivated(int index)
{
	if (!historyService().isInitialized() || !m_workingState || index < 0)
	{
		return;
	}
	const QString targetName = m_remixCombo->itemData(index, Qt::UserRole).toString();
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
		populateRemixes();
		return;
	}

	if (!res.restoredProjectXml.isEmpty())
	{
		QString loadErr;
		if (!loadRestoredXmlIntoSong(res.restoredProjectXml, canonicalPath, &loadErr))
		{
			showNotice(loadErr, true);
			populateRemixes();
			return;
		}
	}

	showNotice(res.userMessage, false);
	markChanged();
	refreshAll();
}

void ProjectHistoryDialog::onEditMetadataClicked()
{
	if (!historyService().isInitialized())
	{
		return;
	}
	const QString versionId = selectedVersionId();
	if (versionId.isEmpty())
	{
		return;
	}

	const ProjectVersionEntry* entry = findVersionEntry(versionId);
	const QString initialName = entry ? displayNameForEntry(*entry) : QString();
	const QString initialNotes = entry ? entry->description.trimmed() : QString();

	QDialog prompt(this);
	prompt.setWindowTitle(tr("Edit Name & Notes"));
	prompt.setAccessibleName(tr("Edit Save Name and Notes Dialog"));
	prompt.setMinimumWidth(420);

	auto* layout = new QVBoxLayout(&prompt);
	layout->setSpacing(theme::SpaceSM);

	auto* nameTitle = new QLabel(tr("Name (optional):"), &prompt);
	auto* nameEdit = new QLineEdit(&prompt);
	nameEdit->setText(initialName);
	nameEdit->setPlaceholderText(tr("e.g. Chorus Drums Locked"));
	nameEdit->setAccessibleName(tr("Save name"));
	layout->addWidget(nameTitle);
	layout->addWidget(nameEdit);

	auto* notesTitle = new QLabel(tr("Notes (optional):"), &prompt);
	auto* notesEdit = new QPlainTextEdit(&prompt);
	notesEdit->setPlainText(initialNotes);
	notesEdit->setPlaceholderText(tr("What changed in this save?"));
	notesEdit->setAccessibleName(tr("Save notes"));
	notesEdit->setMaximumHeight(96);
	layout->addWidget(notesTitle);
	layout->addWidget(notesEdit);

	auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, &prompt);
	connect(buttons, &QDialogButtonBox::accepted, &prompt, &QDialog::accept);
	connect(buttons, &QDialogButtonBox::rejected, &prompt, &QDialog::reject);
	layout->addWidget(buttons);

	if (prompt.exec() != QDialog::Accepted)
	{
		return;
	}

	QString err;
	if (!historyService().updateVersionMetadata(
		versionId,
		nameEdit->text().trimmed(),
		notesEdit->toPlainText().trimmed(),
		&err))
	{
		showNotice(err.isEmpty() ? tr("Could not update save name and notes.") : err, true);
		return;
	}

	showNotice(tr("Updated save details."), false);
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
		tr("Restore This Version?"),
		tr("A safety checkpoint of your current work will be saved first.\n\n"
		   "Your main project file will not be overwritten until you Save.\n\n"
		   "Restore the selected version?"),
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
			tr("This version references %1 file(s) that could not be found:\n\n%2")
				.arg(res.missingAssets.size())
				.arg(res.missingAssets.join(QLatin1Char('\n'))));
	}

	showNotice(res.userMessage, false);
	markChanged();
	refreshAll();
}

void ProjectHistoryDialog::onCreateRemixFromSelectedClicked()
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

	bool ok = false;
	const QString remixName = QInputDialog::getText(
		this,
		tr("Create New Remix from This Save"),
		tr("New remix name (e.g. Acoustic Mix, Radio Edit):"),
		QLineEdit::Normal,
		QString(),
		&ok);
	if (!ok || remixName.trimmed().isEmpty())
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

	const HistoryOperationResult res = historyService().createRemixFromVersion(
		versionId,
		remixName.trimmed(),
		*m_workingState,
		QFileInfo(canonicalPath).absolutePath());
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

	showNotice(res.userMessage, false);
	markChanged();
	refreshAll();
}

void ProjectHistoryDialog::onListContextMenuRequested(const QPoint& pos)
{
	if (!historyService().isInitialized())
	{
		return;
	}
	QTreeWidgetItem* item = m_savesList->itemAt(pos);
	if (!item)
	{
		return;
	}
	m_savesList->setCurrentItem(item);

	QMenu menu(this);
	QAction* restoreAction = menu.addAction(tr("Restore This Version"));
	QAction* compareAction = menu.addAction(tr("Compare with Current"));
	QAction* editAction = menu.addAction(tr("Edit Name & Notes..."));
	menu.addSeparator();
	QAction* newRemixAction = menu.addAction(tr("Create New Remix from This Save..."));

	QAction* chosen = menu.exec(m_savesList->viewport()->mapToGlobal(pos));
	if (chosen == restoreAction)
	{
		onRestoreSelectedClicked();
	}
	else if (chosen == compareAction)
	{
		onCompareWithCurrentClicked();
	}
	else if (chosen == editAction)
	{
		onEditMetadataClicked();
	}
	else if (chosen == newRemixAction)
	{
		onCreateRemixFromSelectedClicked();
	}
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
