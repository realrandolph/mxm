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
#include <QFileInfo>
#include <QHideEvent>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QShowEvent>
#include <QSplitter>
#include <QStackedWidget>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QVBoxLayout>

#include "Engine.h"
#include "ProjectSessionController.h"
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

bool isHistoryTransitionSource(ProjectSourceKind sourceKind)
{
	return sourceKind == ProjectSourceKind::RemixSwitch
		|| sourceKind == ProjectSourceKind::VersionRestore
		|| sourceKind == ProjectSourceKind::CreateRemix
		|| sourceKind == ProjectSourceKind::CreateRemixFromVersion;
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
		"Saved versions for the selected remix (newest at top, oldest at bottom). Double-click to edit name and notes, or right-click for more actions."));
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

	auto* listStack = new QStackedWidget(this);
	listStack->setObjectName(QStringLiteral("historyListStack"));
	listStack->addWidget(m_savesList);

	auto* emptyState = new QWidget(this);
	emptyState->setObjectName(QStringLiteral("historyEmptyState"));
	emptyState->setStyleSheet(QStringLiteral(
		"QWidget#historyEmptyState { background-color: %1; border: 1px solid %2; border-radius: 3px; }")
		.arg(theme::cssColor(theme::recessedBg()), theme::cssColor(theme::hairline())));
	auto* emptyLayout = new QVBoxLayout(emptyState);
	emptyLayout->setContentsMargins(theme::SpaceLG, theme::SpaceLG, theme::SpaceLG, theme::SpaceLG);
	emptyLayout->setSpacing(theme::SpaceSM);
	emptyLayout->addStretch(1);

	auto* emptyTitle = new QLabel(tr("No saved history yet"), emptyState);
	emptyTitle->setAlignment(Qt::AlignCenter);
	QFont emptyTitleFont = font();
	emptyTitleFont.setPixelSize(theme::FontSizeTitle);
	emptyTitleFont.setBold(true);
	emptyTitle->setFont(emptyTitleFont);
	emptyTitle->setStyleSheet(QStringLiteral("color: %1;").arg(theme::cssColor(theme::textPrimary())));
	emptyLayout->addWidget(emptyTitle);

	auto* emptyBody = new QLabel(
		tr("Save this project to a file to start tracking versions, notes, and alternate remixes."),
		emptyState);
	emptyBody->setAlignment(Qt::AlignCenter);
	emptyBody->setWordWrap(true);
	emptyBody->setStyleSheet(QStringLiteral("color: %1; font-size: %2px;")
		.arg(theme::cssColor(theme::textSecondary()))
		.arg(theme::FontSizeCaption));
	emptyLayout->addWidget(emptyBody);
	emptyLayout->addStretch(1);

	listStack->addWidget(emptyState);

	// Concise musical comparison panel (shown only when comparing)
	m_comparePanel = new QWidget(this);
	m_comparePanel->setAccessibleName(tr("Version comparison panel"));
	auto* compareLayout = new QVBoxLayout(m_comparePanel);
	compareLayout->setContentsMargins(0, theme::SpaceXS, 0, 0);
	compareLayout->setSpacing(theme::SpaceXS);

	auto* compareHeaderLayout = new QHBoxLayout();
	compareHeaderLayout->setSpacing(theme::SpaceSM);

	m_compareSummaryLabel = new QLabel(this);
	m_compareSummaryLabel->setAccessibleName(tr("Comparison summary"));
	m_compareSummaryLabel->setStyleSheet(QStringLiteral("color: %1; font-weight: bold;")
		.arg(theme::cssColor(theme::textPrimary())));
	compareHeaderLayout->addWidget(m_compareSummaryLabel, 1);

	auto* hideCompareBtn = new QPushButton(tr("Hide ×"), this);
	hideCompareBtn->setProperty("role", QStringLiteral("quiet"));
	hideCompareBtn->setAccessibleName(tr("Hide comparison panel"));
	hideCompareBtn->setToolTip(tr("Close the comparison panel."));
	connect(hideCompareBtn, &QPushButton::clicked, m_comparePanel, &QWidget::hide);
	compareHeaderLayout->addWidget(hideCompareBtn);

	compareLayout->addLayout(compareHeaderLayout);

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
	compareLayout->addWidget(m_compareTable);

	m_comparePanel->setVisible(false);

	auto* contentSplitter = new QSplitter(Qt::Vertical, this);
	contentSplitter->setChildrenCollapsible(false);
	contentSplitter->addWidget(listStack);
	contentSplitter->addWidget(m_comparePanel);
	contentSplitter->setStretchFactor(0, 2);
	contentSplitter->setStretchFactor(1, 1);
	rootLayout->addWidget(contentSplitter, 1);

	// Clean bottom action bar
	auto* actionsLayout = new QHBoxLayout();
	actionsLayout->setSpacing(theme::SpaceSM);

	m_editMetadataButton = new QPushButton(tr("Edit Name && Notes..."), this);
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
	m_restoreButton->setProperty("role", QStringLiteral("primary"));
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
	connect(m_closeButton, &QPushButton::clicked, this, &QWidget::hide);
	actionsLayout->addWidget(m_closeButton);

	rootLayout->addLayout(actionsLayout);

	ensureHistoryReady();
	refreshAll();
}

void ProjectHistoryDialog::setWorkingState(ProjectWorkingState* workingState)
{
	if (m_sessionDetached)
	{
		return;
	}
	m_workingState = workingState;
}

void ProjectHistoryDialog::setHistoryService(ProjectHistoryService* historyService)
{
	if (m_sessionDetached)
	{
		return;
	}
	m_externalHistoryService = historyService;
}

void ProjectHistoryDialog::setSessionController(ProjectSessionController* sessionController)
{
	if (m_sessionDetached)
	{
		return;
	}
	if (m_connectedSessionController
		&& m_connectedSessionController != sessionController)
	{
		QObject::disconnect(m_connectedSessionController, nullptr, this, nullptr);
		m_connectedSessionController = nullptr;
	}
	m_sessionController = sessionController;
	if (m_sessionController && m_connectedSessionController != m_sessionController)
	{
		connect(m_sessionController, &ProjectSessionController::projectReady,
			this, &ProjectHistoryDialog::handleSessionProjectReady);
		connect(m_sessionController, &ProjectSessionController::projectFailed,
			this, &ProjectHistoryDialog::handleSessionProjectFailed);
		connect(m_sessionController, &ProjectSessionController::projectCancelled,
			this, &ProjectHistoryDialog::handleSessionProjectCancelled);
		connect(m_sessionController, &ProjectSessionController::stateChanged,
			this, [this](ProjectLifecycleState, quint64) {
				if (isSessionAttachmentCurrent())
				{
					updateButtonStates();
				}
			});
		m_connectedSessionController = m_sessionController;
	}
	updateButtonStates();
}

bool ProjectHistoryDialog::isAttachedToProject(ProjectWorkingState* workingState,
	ProjectHistoryService* historyService) const
{
	return !m_sessionDetached
		&& m_workingState == workingState
		&& m_externalHistoryService == historyService;
}

void ProjectHistoryDialog::detachProjectSession()
{
	if (m_sessionDetached)
	{
		return;
	}
	m_sessionDetached = true;
	if (isVisible())
	{
		hide();
	}
	if (m_connectedSessionController)
	{
		QObject::disconnect(m_connectedSessionController, nullptr, this, nullptr);
		m_connectedSessionController = nullptr;
	}
	m_sessionController = nullptr;
	m_workingState = nullptr;
	m_externalHistoryService = nullptr;
	setEnabled(false);
}

bool ProjectHistoryDialog::rejectIfSessionBusy()
{
	if (m_sessionController && m_sessionController->isBusy())
	{
		showNotice(tr("A project transition is already in progress. Please wait for it to finish."), false);
		updateButtonStates();
		return true;
	}
	return false;
}

void ProjectHistoryDialog::flushCurrentStateIntoWorkingState()
{
	if (m_sessionController)
	{
		m_sessionController->flushPendingEditsSync();
		return;
	}
	Song* song = Engine::getSong();
	const QByteArray currentXml = song ? song->saveProjectToByteArray(true) : QByteArray();
	if (!currentXml.isEmpty() && m_workingState && m_workingState->isOpen())
	{
		const quint64 seq = m_workingState->enqueueStateUpdate(currentXml);
		m_workingState->waitForSequence(seq);
	}
}

void ProjectHistoryDialog::refresh()
{
	if (m_sessionDetached)
	{
		return;
	}
	if (historyService().isInitialized())
	{
		showNotice(QString(), false);
	}
	ensureHistoryReady();
	refreshAll();
}

void ProjectHistoryDialog::showEvent(QShowEvent* event)
{
	QDialog::showEvent(event);
	emit visibilityChanged(true);
}

void ProjectHistoryDialog::hideEvent(QHideEvent* event)
{
	QDialog::hideEvent(event);
	emit visibilityChanged(false);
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
	if (historyService().isInitialized())
	{
		return;
	}

	const QString projectPath = currentProjectPath();
	if (projectPath.isEmpty())
	{
		showNotice(tr("Save this project to a file to begin tracking versions and remixes."), false);
		return;
	}

	Song* song = Engine::getSong();
	const QByteArray currentXml = song ? song->saveProjectToByteArray(true) : QByteArray();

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

	if (auto* stack = findChild<QStackedWidget*>(QStringLiteral("historyListStack")))
	{
		stack->setCurrentIndex(ready ? 0 : 1);
	}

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

	// Display this remix's saves newest at top -> oldest at bottom,
	// anchored at the very bottom by the single save it branched from (if any).
	m_versions = historyService().listVersionsForRemixView();
	if (m_versions.empty())
	{
		return;
	}

	const QFont monoFont = theme::tabularMonoFont(theme::FontSizeCaption);
	const QColor selectionColor = theme::semanticColor(theme::SemanticState::Selection);

	for (const ProjectVersionEntry& entry : m_versions)
	{
		const int rawVersionNum = (entry.isBranchOrigin && entry.originVersionNumber > 0)
			? entry.originVersionNumber
			: entry.versionNumber;
		const int versionNum = std::max(1, rawVersionNum);
		QString versionText = tr("v%1").arg(versionNum);
		if (entry.isCurrent)
		{
			versionText = QStringLiteral("▸ %1").arg(versionText);
		}

		QString nameText = displayNameForEntry(entry);
		if (entry.isBranchOrigin)
		{
			const QString originRemix = entry.originRemixName.trimmed().isEmpty()
				? entry.variationName.trimmed()
				: entry.originRemixName.trimmed();
			const QString branchLabel = originRemix.isEmpty()
				? tr("↳ Branched from previous remix")
				: tr("↳ Branched from %1").arg(originRemix);
			nameText = nameText.isEmpty()
				? branchLabel
				: tr("%1 — %2").arg(branchLabel, nameText);
		}

		auto* item = new QTreeWidgetItem(m_savesList);
		item->setText(ColVersion, versionText);
		item->setText(ColName, nameText);
		item->setText(ColNotes, entry.description.trimmed());
		item->setText(ColSaved, formatTimestamp(entry.createdAtMs));
		item->setData(ColVersion, Qt::UserRole, entry.internalId);

		QFont verFont = monoFont;
		verFont.setBold(entry.isCurrent && !entry.isBranchOrigin);
		verFont.setItalic(entry.isBranchOrigin);
		item->setFont(ColVersion, verFont);
		item->setFont(ColSaved, monoFont);

		if (entry.isBranchOrigin)
		{
			const QColor originTextColor = theme::blendColor(theme::textSecondary(), theme::textPrimary(), 0.25);
			QFont nameFont = item->font(ColName);
			nameFont.setItalic(true);
			item->setFont(ColName, nameFont);
			for (int col = 0; col < ColSaveCount; ++col)
			{
				item->setForeground(col, originTextColor);
			}
			const QString originRemix = entry.originRemixName.trimmed().isEmpty()
				? tr("previous remix")
				: entry.originRemixName.trimmed();
			const QString originTip = tr(
				"Origin version (%1 v%2) that this remix branched from. "
				"Editing its name or notes updates that original save in %1.")
				.arg(originRemix)
				.arg(versionNum);
			item->setToolTip(ColVersion, originTip);
			item->setToolTip(ColName, originTip);
			item->setToolTip(ColNotes, originTip);
		}
		else if (entry.isCurrent)
		{
			item->setForeground(ColVersion, selectionColor);
		}
	}
}

void ProjectHistoryDialog::updateButtonStates()
{
	const bool ready = historyService().isInitialized();
	const bool hasSelection = !selectedVersionId().isEmpty();
	const bool busy = m_sessionController && m_sessionController->isBusy();

	m_remixCombo->setEnabled(ready && !busy);
	m_newRemixButton->setEnabled(ready && !busy);
	m_editMetadataButton->setEnabled(ready && hasSelection && !busy);
	m_compareButton->setEnabled(ready && hasSelection && !busy);
	m_restoreButton->setEnabled(ready && hasSelection && !busy);
}

bool ProjectHistoryDialog::isSessionAttachmentCurrent() const
{
	if (m_sessionDetached || !m_sessionController)
	{
		return false;
	}
	return m_workingState == m_sessionController->workingState()
		&& m_externalHistoryService == m_sessionController->historyService();
}

bool ProjectHistoryDialog::canHandleSessionResult(const ProjectTransitionResult& result) const
{
	if (!isSessionAttachmentCurrent())
	{
		return false;
	}
	if (result.generationId != m_sessionController->currentGeneration())
	{
		return false;
	}
	return true;
}

void ProjectHistoryDialog::handleSessionProjectReady(const ProjectTransitionResult& result)
{
	if (!canHandleSessionResult(result))
	{
		return;
	}
	if (!isHistoryTransitionSource(result.sourceKind))
	{
		updateButtonStates();
		return;
	}

	if (result.sourceKind == ProjectSourceKind::VersionRestore
		&& !result.missingAssets.isEmpty())
	{
		QMessageBox::warning(
			this,
			tr("Missing Files"),
			tr("This version references %1 file(s) that could not be found:\n\n%2")
				.arg(result.missingAssets.size())
				.arg(result.missingAssets.join(QLatin1Char('\n'))));
	}
	if (!result.userMessage.isEmpty())
	{
		showNotice(result.userMessage, false);
	}
	markChanged();
	refreshAll();
}

void ProjectHistoryDialog::handleSessionProjectFailed(const ProjectTransitionResult& result)
{
	if (!canHandleSessionResult(result))
	{
		return;
	}
	if (!isHistoryTransitionSource(result.sourceKind))
	{
		updateButtonStates();
		return;
	}
	showNotice(result.errorMessage.isEmpty()
		? tr("The project operation could not be completed.")
		: result.errorMessage,
		true);
	refreshAll();
}

void ProjectHistoryDialog::handleSessionProjectCancelled(const ProjectTransitionResult& result)
{
	if (!canHandleSessionResult(result))
	{
		return;
	}
	if (!isHistoryTransitionSource(result.sourceKind))
	{
		updateButtonStates();
		return;
	}
	showNotice(tr("Operation cancelled."), false);
	refreshAll();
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
	if (!historyService().isInitialized()
		|| (!m_workingState && !m_sessionController))
	{
		return;
	}
	if (rejectIfSessionBusy())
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

	flushCurrentStateIntoWorkingState();
	if (m_sessionController)
	{
		m_sessionController->requestCreateRemix(name.trimmed());
		updateButtonStates();
		return;
	}
	if (!m_workingState)
	{
		showNotice(tr("Project session controller is not available."), true);
		return;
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
	if (rejectIfSessionBusy())
	{
		populateRemixes();
		return;
	}
	const QString targetName = m_remixCombo->itemData(index, Qt::UserRole).toString();
	if (targetName.isEmpty()
		|| targetName.compare(historyService().currentVariationName(), Qt::CaseInsensitive) == 0)
	{
		return;
	}
	if (!m_sessionController)
	{
		showNotice(tr("Project session controller is not available."), true);
		populateRemixes();
		return;
	}

	flushCurrentStateIntoWorkingState();
	m_sessionController->requestSwitchRemix(targetName);
	updateButtonStates();
}

void ProjectHistoryDialog::onEditMetadataClicked()
{
	if (!historyService().isInitialized())
	{
		return;
	}
	if (rejectIfSessionBusy())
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
	if (rejectIfSessionBusy())
	{
		return;
	}
	const QString versionId = selectedVersionId();
	if (versionId.isEmpty())
	{
		return;
	}

	flushCurrentStateIntoWorkingState();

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
	if (!historyService().isInitialized())
	{
		return;
	}
	if (rejectIfSessionBusy())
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

	if (!m_sessionController)
	{
		showNotice(tr("Project session controller is not available."), true);
		return;
	}

	const QString canonicalPath = currentProjectPath();
	const QString assetBaseDir = canonicalPath.isEmpty()
		? QString()
		: QFileInfo(canonicalPath).absolutePath();
	flushCurrentStateIntoWorkingState();

	// The controller applies the restored Song and only then creates the
	// safety checkpoint + updates working state atomically in its commit phase.
	m_sessionController->requestRestoreVersionFromHistory(
		versionId,
		canonicalPath,
		assetBaseDir,
		true);
	updateButtonStates();
}

void ProjectHistoryDialog::onCreateRemixFromSelectedClicked()
{
	if (!historyService().isInitialized())
	{
		return;
	}
	if (rejectIfSessionBusy())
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

	if (!m_sessionController)
	{
		showNotice(tr("Project session controller is not available."), true);
		return;
	}

	const QString canonicalPath = currentProjectPath();
	flushCurrentStateIntoWorkingState();

	// Creating the remix branch/working-state switch is committed by the
	// controller only after the restored Song model applies successfully.
	m_sessionController->requestCreateRemixFromVersion(
		versionId,
		remixName.trimmed(),
		canonicalPath);
	updateButtonStates();
}

void ProjectHistoryDialog::onListContextMenuRequested(const QPoint& pos)
{
	if (!historyService().isInitialized())
	{
		return;
	}
	if (rejectIfSessionBusy())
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
	QAction* editAction = menu.addAction(tr("Edit Name && Notes..."));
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

} // namespace mxm::gui
