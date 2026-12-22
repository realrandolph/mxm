/*
 * ProjectPortabilityDialog.cpp - dialog for inspecting project assets and
 *                                collecting them into a portable folder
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

#include "ProjectPortabilityDialog.h"

#include <QAbstractItemView>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QMessageBox>
#include <QPushButton>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QTemporaryDir>
#include <QVBoxLayout>

#include "DataFile.h"
#include "Engine.h"
#include "Song.h"
#include "UiTheme.h"

namespace mxm::gui
{

namespace
{

enum Column
{
	ColAsset = 0,
	ColKind,
	ColStatus,
	ColSize,
	ColDetails,
	ColCount
};

bool snapshotCurrentSong(QString& outSnapshotPath, QString& outProjectDir, QString& outError)
{
	Song* song = Engine::getSong();
	if (!song)
	{
		outError = ProjectPortabilityDialog::tr("No active project is loaded.");
		return false;
	}

	const QString currentProjectPath = song->projectFileName();
	outProjectDir = currentProjectPath.isEmpty()
		? QString()
		: QFileInfo(currentProjectPath).absolutePath();

	if (!song->saveProjectFile(outSnapshotPath, false))
	{
		outError = ProjectPortabilityDialog::tr("Could not create a temporary project snapshot.");
		return false;
	}
	return true;
}

} // namespace

ProjectPortabilityDialog::ProjectPortabilityDialog(QWidget* parent)
	: QDialog(parent)
{
	setWindowTitle(tr("Project Portability & Assets"));
	setAccessibleName(tr("Project Portability and Assets Dialog"));
	setMinimumSize(760, 460);
	resize(900, 540);

	auto* rootLayout = new QVBoxLayout(this);
	rootLayout->setContentsMargins(theme::SpaceLG, theme::SpaceLG, theme::SpaceLG, theme::SpaceLG);
	rootLayout->setSpacing(theme::SpaceMD);

	// Summary banner
	m_summaryBanner = new QWidget(this);
	m_summaryBanner->setObjectName(QStringLiteral("portabilitySummaryBanner"));
	m_summaryBanner->setAccessibleName(tr("Portability summary"));
	auto* bannerLayout = new QVBoxLayout(m_summaryBanner);
	bannerLayout->setContentsMargins(theme::SpaceMD, theme::SpaceMD, theme::SpaceMD, theme::SpaceMD);
	bannerLayout->setSpacing(theme::SpaceXS);

	auto* topRow = new QHBoxLayout();
	topRow->setSpacing(theme::SpaceMD);

	m_statusBadgeLabel = new QLabel(this);
	m_statusBadgeLabel->setAccessibleName(tr("Portability status"));
	QFont badgeFont = font();
	badgeFont.setPixelSize(theme::FontSizeBody);
	badgeFont.setBold(true);
	m_statusBadgeLabel->setFont(badgeFont);
	topRow->addWidget(m_statusBadgeLabel);

	m_countsLabel = new QLabel(this);
	m_countsLabel->setAccessibleName(tr("Asset counts"));
	m_countsLabel->setFont(theme::tabularMonoFont(theme::FontSizeCaption));
	m_countsLabel->setStyleSheet(QStringLiteral("color: %1;").arg(theme::cssColor(theme::textPrimary())));
	topRow->addWidget(m_countsLabel, 1);

	bannerLayout->addLayout(topRow);

	m_pathLabel = new QLabel(this);
	m_pathLabel->setAccessibleName(tr("Current project path"));
	m_pathLabel->setWordWrap(true);
	m_pathLabel->setStyleSheet(QStringLiteral("color: %1; font-size: %2px;")
		.arg(theme::cssColor(theme::textSecondary()))
		.arg(theme::FontSizeCaption));
	bannerLayout->addWidget(m_pathLabel);

	rootLayout->addWidget(m_summaryBanner);

	// Asset inventory table
	m_table = new QTableWidget(0, ColCount, this);
	m_table->setAccessibleName(tr("Project assets table"));
	m_table->setToolTip(tr("Lists audio files, instruments, embedded recordings, and plugin-managed state in this project."));
	m_table->setHorizontalHeaderLabels({
		tr("Asset"),
		tr("Kind"),
		tr("Status"),
		tr("Size"),
		tr("Details")
	});
	m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
	m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
	m_table->setSelectionMode(QAbstractItemView::SingleSelection);
	m_table->verticalHeader()->setVisible(false);
	m_table->setAlternatingRowColors(false);
	m_table->setSortingEnabled(false);

	auto* header = m_table->horizontalHeader();
	header->setSectionResizeMode(ColAsset, QHeaderView::ResizeToContents);
	header->setSectionResizeMode(ColKind, QHeaderView::ResizeToContents);
	header->setSectionResizeMode(ColStatus, QHeaderView::ResizeToContents);
	header->setSectionResizeMode(ColSize, QHeaderView::ResizeToContents);
	header->setSectionResizeMode(ColDetails, QHeaderView::Stretch);

	rootLayout->addWidget(m_table, 1);

	// Action buttons
	auto* buttonRow = new QHBoxLayout();
	buttonRow->setSpacing(theme::SpaceSM);

	m_refreshButton = new QPushButton(tr("Refresh"), this);
	m_refreshButton->setAccessibleName(tr("Refresh project assets list"));
	m_refreshButton->setToolTip(tr("Rescan the current project and update the asset status report."));
	buttonRow->addWidget(m_refreshButton);

	buttonRow->addStretch(1);

	m_collectButton = new QPushButton(tr("Collect into Portable Folder..."), this);
	m_collectButton->setAccessibleName(tr("Collect assets into a portable folder"));
	m_collectButton->setToolTip(tr(
		"Copy all available project assets into a chosen folder and save a self-contained project package. Original files are kept unchanged."));
	m_collectButton->setDefault(true);
	buttonRow->addWidget(m_collectButton);

	m_closeButton = new QPushButton(tr("Close"), this);
	m_closeButton->setAccessibleName(tr("Close dialog"));
	m_closeButton->setToolTip(tr("Close this dialog."));
	buttonRow->addWidget(m_closeButton);

	rootLayout->addLayout(buttonRow);

	connect(m_refreshButton, &QPushButton::clicked, this, &ProjectPortabilityDialog::refreshManifest);
	connect(m_collectButton, &QPushButton::clicked, this, &ProjectPortabilityDialog::collectIntoPortableFolder);
	connect(m_closeButton, &QPushButton::clicked, this, &QDialog::accept);

	refreshManifest();
}

void ProjectPortabilityDialog::refreshManifest()
{
	QTemporaryDir tempDir;
	if (!tempDir.isValid())
	{
		QMessageBox::warning(this, tr("Scan Failed"),
			tr("Could not create a temporary folder to inspect the current project."));
		return;
	}

	QString snapshotPath = QDir(tempDir.path()).absoluteFilePath(QStringLiteral("snapshot.mmp"));
	QString projectDir;
	QString error;
	if (!snapshotCurrentSong(snapshotPath, projectDir, error))
	{
		QMessageBox::warning(this, tr("Scan Failed"), error);
		return;
	}

	DataFile dataFile(snapshotPath);
	AssetManifest manifest = ProjectAssetService::discoverAssets(dataFile, projectDir);
	if (Song* song = Engine::getSong())
	{
		manifest.projectFilePath = song->projectFileName();
	}

	m_currentManifest = std::move(manifest);
	populateSummary(m_currentManifest);
	populateTable(m_currentManifest);
}

void ProjectPortabilityDialog::collectIntoPortableFolder()
{
	Song* song = Engine::getSong();
	if (!song)
	{
		QMessageBox::warning(this, tr("Collect Failed"), tr("No active project is loaded."));
		return;
	}

	const QString currentProjectPath = song->projectFileName();
	const QString startDir = currentProjectPath.isEmpty()
		? QDir::homePath()
		: QFileInfo(currentProjectPath).absolutePath();

	const QString targetDir = QFileDialog::getExistingDirectory(
		this,
		tr("Select Folder for Portable Project Package"),
		startDir,
		QFileDialog::ShowDirsOnly | QFileDialog::DontResolveSymlinks);
	if (targetDir.isEmpty())
	{
		return;
	}

	QTemporaryDir tempDir;
	if (!tempDir.isValid())
	{
		QMessageBox::warning(this, tr("Collect Failed"),
			tr("Could not create a temporary folder to prepare the project package."));
		return;
	}

	QString snapshotPath = QDir(tempDir.path()).absoluteFilePath(QStringLiteral("snapshot.mmp"));
	QString sourceDir;
	QString snapshotError;
	if (!snapshotCurrentSong(snapshotPath, sourceDir, snapshotError))
	{
		QMessageBox::warning(this, tr("Collect Failed"), snapshotError);
		return;
	}

	QString baseName = currentProjectPath.isEmpty()
		? QStringLiteral("project")
		: QFileInfo(currentProjectPath).completeBaseName();
	if (baseName.isEmpty())
	{
		baseName = QStringLiteral("project");
	}
	const QString targetProjectPath = QDir(targetDir).absoluteFilePath(baseName + QStringLiteral(".mmp"));

	DataFile dataFile(snapshotPath);
	AssetCollectionOptions options;
	options.resourcesSubdir = QStringLiteral("resources");
	options.rewriteXmlReferences = true;
	options.overwriteExisting = false;
	options.includeNestedResources = true;
	options.writeManifestFile = true;

	const AssetCollectionResult result = ProjectAssetService::collectProjectAssets(
		dataFile, currentProjectPath, targetProjectPath, options);

	if (!result.success)
	{
		QMessageBox::critical(this, tr("Collect Failed"), result.errorMessage);
		return;
	}

	QString summary = tr("Portable project package saved to:\n%1\n\n"
		"Copied assets: %2\n"
		"Reused assets: %3\n"
		"Missing assets: %4\n"
		"Plugin-managed items skipped: %5")
		.arg(result.projectOutputPath)
		.arg(result.copiedCount)
		.arg(result.reusedCount)
		.arg(result.missingCount)
		.arg(result.opaqueSkippedCount);

	if (!result.manifestOutputPath.isEmpty())
	{
		summary += tr("\nManifest file: %1").arg(result.manifestOutputPath);
	}
	if (!result.warnings.isEmpty())
	{
		summary += tr("\n\nWarnings:\n- ") + result.warnings.join(QStringLiteral("\n- "));
	}

	if (result.warnings.isEmpty())
	{
		QMessageBox::information(this, tr("Portable Package Created"), summary);
	}
	else
	{
		QMessageBox::warning(this, tr("Portable Package Created with Warnings"), summary);
	}

	refreshManifest();
}

void ProjectPortabilityDialog::populateSummary(const AssetManifest& manifest)
{
	int portableCount = 0;
	int embeddedCount = 0;
	for (const AssetEntry& entry : manifest.entries)
	{
		if (entry.status == AssetStatus::Resolved && !entry.portableRelativePath.isEmpty())
		{
			++portableCount;
		}
		else if (entry.status == AssetStatus::Embedded)
		{
			++embeddedCount;
		}
	}

	const int externalCount = manifest.externalCount();
	const int missingCount = manifest.missingCount();
	const int unsafeCount = manifest.unsafeCount();
	const int opaqueCount = manifest.opaquePluginCount();

	theme::SemanticState state = theme::SemanticState::Active;
	QString badgeText;
	if (unsafeCount > 0)
	{
		state = theme::SemanticState::Error;
		badgeText = tr("%1  UNSAFE PATHS").arg(theme::semanticStateCue(state));
	}
	else if (missingCount > 0)
	{
		state = theme::SemanticState::Warning;
		badgeText = tr("%1  MISSING ASSETS").arg(theme::semanticStateCue(state));
	}
	else if (externalCount > 0)
	{
		state = theme::SemanticState::Warning;
		badgeText = tr("%1  NEEDS COLLECTION").arg(theme::semanticStateCue(state));
	}
	else
	{
		state = theme::SemanticState::Active;
		badgeText = tr("%1  PORTABLE").arg(theme::semanticStateCue(state));
	}

	const QColor accent = theme::semanticColor(state);
	m_statusBadgeLabel->setText(badgeText);
	m_statusBadgeLabel->setStyleSheet(QStringLiteral("color: %1;").arg(theme::cssColor(accent)));
	m_summaryBanner->setStyleSheet(QStringLiteral(
		"QWidget#portabilitySummaryBanner { background-color: %1; border: 1px solid %2; border-left: 3px solid %3; border-radius: 4px; }")
		.arg(theme::cssColor(theme::chassisBg()))
		.arg(theme::cssColor(theme::hairline()))
		.arg(theme::cssColor(accent)));

	m_countsLabel->setText(tr(
		"Portable: %1  |  External: %2  |  Missing: %3  |  Unsafe: %4  |  Embedded: %5  |  Plugin-Managed: %6")
		.arg(portableCount)
		.arg(externalCount)
		.arg(missingCount)
		.arg(unsafeCount)
		.arg(embeddedCount)
		.arg(opaqueCount));

	m_pathLabel->setText(manifest.projectFilePath.isEmpty()
		? tr("Project: Unsaved project (save or collect into a portable folder)")
		: tr("Project: %1").arg(manifest.projectFilePath));
}

void ProjectPortabilityDialog::populateTable(const AssetManifest& manifest)
{
	m_table->setRowCount(static_cast<int>(manifest.entries.size()));
	const QFont monoFont = theme::tabularMonoFont(theme::FontSizeCaption);

	for (std::size_t i = 0; i < manifest.entries.size(); ++i)
	{
		const AssetEntry& entry = manifest.entries[i];
		const int row = static_cast<int>(i);

		QString displayName = entry.rawReference;
		if (displayName.isEmpty())
		{
			displayName = entry.elementName;
		}
		else
		{
			const QFileInfo fi(displayName);
			if (!fi.fileName().isEmpty())
			{
				displayName = fi.fileName();
			}
		}

		auto* assetItem = new QTableWidgetItem(displayName);
		assetItem->setToolTip(entry.resolvedAbsolutePath.isEmpty() ? entry.rawReference : entry.resolvedAbsolutePath);
		m_table->setItem(row, ColAsset, assetItem);

		auto* kindItem = new QTableWidgetItem(kindDisplayLabel(entry.category));
		m_table->setItem(row, ColKind, kindItem);

		auto* statusItem = new QTableWidgetItem(statusDisplayLabel(entry));
		QColor statusColor = theme::textPrimary();
		switch (entry.status)
		{
		case AssetStatus::Resolved:
			statusColor = entry.portableRelativePath.isEmpty()
				? theme::semanticColor(theme::SemanticState::Warning)
				: theme::semanticColor(theme::SemanticState::Active);
			break;
		case AssetStatus::Embedded:
			statusColor = theme::semanticColor(theme::SemanticState::Active);
			break;
		case AssetStatus::Missing:
			statusColor = theme::semanticColor(theme::SemanticState::Warning);
			break;
		case AssetStatus::UnsafePath:
			statusColor = theme::semanticColor(theme::SemanticState::Error);
			break;
		case AssetStatus::ExternalPluginOpaque:
			statusColor = theme::semanticColor(theme::SemanticState::Muted);
			break;
		}
		statusItem->setForeground(statusColor);
		QFont boldFont = statusItem->font();
		boldFont.setBold(true);
		statusItem->setFont(boldFont);
		m_table->setItem(row, ColStatus, statusItem);

		auto* sizeItem = new QTableWidgetItem(formatBytes(entry.fileSizeBytes));
		sizeItem->setFont(monoFont);
		sizeItem->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
		m_table->setItem(row, ColSize, sizeItem);

		auto* detailItem = new QTableWidgetItem(entry.detail);
		detailItem->setToolTip(entry.xmlPath);
		m_table->setItem(row, ColDetails, detailItem);
	}
}

QString ProjectPortabilityDialog::formatBytes(qint64 bytes)
{
	if (bytes < 0)
	{
		return QStringLiteral("—");
	}
	if (bytes < 1024)
	{
		return QStringLiteral("%1 B").arg(bytes);
	}
	if (bytes < 1024 * 1024)
	{
		return QStringLiteral("%1 KB").arg(QString::number(static_cast<double>(bytes) / 1024.0, 'f', 1));
	}
	return QStringLiteral("%1 MB").arg(QString::number(static_cast<double>(bytes) / (1024.0 * 1024.0), 'f', 2));
}

QString ProjectPortabilityDialog::kindDisplayLabel(AssetCategory category)
{
	switch (category)
	{
	case AssetCategory::AudioSample: return tr("Audio Sample");
	case AssetCategory::Recording: return tr("Recording");
	case AssetCategory::SoundFont: return tr("SoundFont");
	case AssetCategory::InstrumentResource: return tr("Instrument Resource");
	case AssetCategory::NestedResource: return tr("Nested Resource");
	case AssetCategory::PluginOpaque: return tr("Plugin State");
	case AssetCategory::Other: return tr("Other");
	}
	return tr("Other");
}

QString ProjectPortabilityDialog::statusDisplayLabel(const AssetEntry& entry)
{
	switch (entry.status)
	{
	case AssetStatus::Resolved:
		return entry.portableRelativePath.isEmpty() ? tr("External") : tr("Portable");
	case AssetStatus::Missing:
		return tr("Missing");
	case AssetStatus::UnsafePath:
		return tr("Unsafe Path");
	case AssetStatus::ExternalPluginOpaque:
		return tr("Plugin-Managed");
	case AssetStatus::Embedded:
		return tr("Embedded");
	}
	return tr("Missing");
}

} // namespace mxm::gui
