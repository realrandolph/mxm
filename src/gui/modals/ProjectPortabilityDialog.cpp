/*
 * ProjectPortabilityDialog.cpp - dialog for inspecting project assets and
 *                                exporting a single-file portable package (.mxmp)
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
#include <QCheckBox>
#include <QDir>
#include <QFile>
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
#include "ProjectPackageService.h"
#include "Song.h"
#include "UiTheme.h"

namespace mxm::gui
{

namespace
{

enum Column
{
	ColAsset = 0,
	ColType,
	ColStatus,
	ColSize,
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
	setWindowTitle(tr("Project Portability & Package"));
	setAccessibleName(tr("Project Portability and Package Dialog"));
	setMinimumSize(720, 440);
	resize(860, 520);

	auto* rootLayout = new QVBoxLayout(this);
	rootLayout->setContentsMargins(theme::SpaceLG, theme::SpaceLG, theme::SpaceLG, theme::SpaceLG);
	rootLayout->setSpacing(theme::SpaceMD);

	// Concise summary bar
	m_summaryBar = new QWidget(this);
	m_summaryBar->setObjectName(QStringLiteral("portabilitySummaryBar"));
	m_summaryBar->setAccessibleName(tr("Portability summary"));
	auto* summaryLayout = new QHBoxLayout(m_summaryBar);
	summaryLayout->setContentsMargins(theme::SpaceMD, theme::SpaceSM, theme::SpaceMD, theme::SpaceSM);
	summaryLayout->setSpacing(theme::SpaceMD);

	m_statusLabel = new QLabel(this);
	m_statusLabel->setAccessibleName(tr("Package readiness status"));
	QFont statusFont = font();
	statusFont.setPixelSize(theme::FontSizeBody);
	statusFont.setBold(true);
	m_statusLabel->setFont(statusFont);
	summaryLayout->addWidget(m_statusLabel);

	m_countsLabel = new QLabel(this);
	m_countsLabel->setAccessibleName(tr("Asset counts"));
	m_countsLabel->setFont(theme::tabularMonoFont(theme::FontSizeCaption));
	m_countsLabel->setStyleSheet(QStringLiteral("color: %1;").arg(theme::cssColor(theme::textSecondary())));
	summaryLayout->addWidget(m_countsLabel, 1);

	rootLayout->addWidget(m_summaryBar);

	// Single concise subtitle
	auto* subtitle = new QLabel(
		tr("Normal projects keep samples in their library folders. Export a Portable Package (.mxmp) to bundle everything—including project history—into one shareable file."),
		this);
	subtitle->setWordWrap(true);
	subtitle->setStyleSheet(QStringLiteral("color: %1; font-size: %2px;")
		.arg(theme::cssColor(theme::textSecondary()))
		.arg(theme::FontSizeCaption));
	rootLayout->addWidget(subtitle);

	// Asset table
	m_table = new QTableWidget(0, ColCount, this);
	m_table->setAccessibleName(tr("Project assets table"));
	m_table->setToolTip(tr("Lists audio files, instruments, embedded recordings, and plugin-managed state in this project."));
	m_table->setHorizontalHeaderLabels({
		tr("Asset"),
		tr("Type"),
		tr("Status"),
		tr("Size")
	});
	m_table->setEditTriggers(QAbstractItemView::NoEditTriggers);
	m_table->setSelectionBehavior(QAbstractItemView::SelectRows);
	m_table->setSelectionMode(QAbstractItemView::SingleSelection);
	m_table->verticalHeader()->setVisible(false);
	m_table->setSortingEnabled(false);

	auto* header = m_table->horizontalHeader();
	header->setSectionResizeMode(ColAsset, QHeaderView::Stretch);
	header->setSectionResizeMode(ColType, QHeaderView::ResizeToContents);
	header->setSectionResizeMode(ColStatus, QHeaderView::ResizeToContents);
	header->setSectionResizeMode(ColSize, QHeaderView::ResizeToContents);

	rootLayout->addWidget(m_table, 1);

	// Clean footer bar
	auto* footerLayout = new QHBoxLayout();
	footerLayout->setSpacing(theme::SpaceSM);

	m_includeHistoryCheck = new QCheckBox(tr("Include project history & variations"), this);
	m_includeHistoryCheck->setChecked(true);
	m_includeHistoryCheck->setToolTip(tr(
		"Bundle all saved versions and variations inside the .mxmp package so history transfers to another workstation."));
	m_includeHistoryCheck->setAccessibleName(tr("Include project history and variations"));
	footerLayout->addWidget(m_includeHistoryCheck);

	footerLayout->addStretch(1);

	m_refreshButton = new QPushButton(tr("Refresh"), this);
	m_refreshButton->setAccessibleName(tr("Refresh project assets list"));
	m_refreshButton->setToolTip(tr("Rescan the current project for external, embedded, and missing assets."));
	footerLayout->addWidget(m_refreshButton);

	m_exportButton = new QPushButton(tr("Export Portable Package..."), this);
	m_exportButton->setAccessibleName(tr("Export Portable Package"));
	m_exportButton->setToolTip(tr(
		"Create a single self-contained .mxmp file containing this project, all required assets, and optionally its history, without duplicating files in your working folder."));
	m_exportButton->setDefault(true);
	footerLayout->addWidget(m_exportButton);

	m_closeButton = new QPushButton(tr("Close"), this);
	m_closeButton->setAccessibleName(tr("Close dialog"));
	m_closeButton->setToolTip(tr("Close this dialog."));
	footerLayout->addWidget(m_closeButton);

	rootLayout->addLayout(footerLayout);

	connect(m_refreshButton, &QPushButton::clicked, this, &ProjectPortabilityDialog::refreshManifest);
	connect(m_exportButton, &QPushButton::clicked, this, &ProjectPortabilityDialog::exportPortablePackage);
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

void ProjectPortabilityDialog::exportPortablePackage()
{
	Song* song = Engine::getSong();
	if (!song)
	{
		QMessageBox::warning(this, tr("Export Failed"), tr("No active project is loaded."));
		return;
	}

	const QString currentProjectPath = song->projectFileName();
	const QString startDir = currentProjectPath.isEmpty()
		? QDir::homePath()
		: QFileInfo(currentProjectPath).absolutePath();

	QString baseName = currentProjectPath.isEmpty()
		? QStringLiteral("project")
		: QFileInfo(currentProjectPath).completeBaseName();
	if (baseName.isEmpty())
	{
		baseName = QStringLiteral("project");
	}
	const QString defaultPath = QDir(startDir).absoluteFilePath(baseName + QString::fromLatin1(kPackageExtension));

	QString outputPath = QFileDialog::getSaveFileName(
		this,
		tr("Export Portable Package"),
		defaultPath,
		tr("MXM Portable Package (*.mxmp)"));
	if (outputPath.isEmpty())
	{
		return;
	}
	if (!outputPath.endsWith(QString::fromLatin1(kPackageExtension), Qt::CaseInsensitive))
	{
		outputPath += QString::fromLatin1(kPackageExtension);
	}

	QTemporaryDir tempDir;
	if (!tempDir.isValid())
	{
		QMessageBox::warning(this, tr("Export Failed"),
			tr("Could not create a temporary folder to prepare the portable package."));
		return;
	}

	QString snapshotPath = QDir(tempDir.path()).absoluteFilePath(QStringLiteral("snapshot.mmp"));
	QString sourceDir;
	QString snapshotError;
	if (!snapshotCurrentSong(snapshotPath, sourceDir, snapshotError))
	{
		QMessageBox::warning(this, tr("Export Failed"), snapshotError);
		return;
	}

	QFile snapFile(snapshotPath);
	if (!snapFile.open(QIODevice::ReadOnly))
	{
		QMessageBox::warning(this, tr("Export Failed"),
			tr("Could not read the temporary project snapshot."));
		return;
	}
	const QByteArray xmlBytes = snapFile.readAll();
	snapFile.close();

	PackageExportOptions options;
	options.includeHistory = m_includeHistoryCheck->isChecked();
	options.includeNestedResources = true;

	const PackageExportResult result = ProjectPackageService::exportPackage(
		currentProjectPath, xmlBytes, outputPath, options);

	if (!result.success)
	{
		QMessageBox::critical(this, tr("Export Failed"), result.userErrorMessage);
		return;
	}

	QString summary = tr("Portable package saved to:\n%1\n\n"
		"Assets bundled: %2\n"
		"History included: %3")
		.arg(result.packagePath)
		.arg(result.assetCount)
		.arg(result.historyIncluded ? tr("Yes") : tr("No"));

	if (result.missingAssetCount > 0)
	{
		summary += tr("\nMissing assets: %1").arg(result.missingAssetCount);
	}
	if (result.opaquePluginCount > 0)
	{
		summary += tr("\nPlugin-managed items: %1").arg(result.opaquePluginCount);
	}
	if (!result.warnings.isEmpty())
	{
		summary += tr("\n\nWarnings:\n• ") + result.warnings.join(QStringLiteral("\n• "));
	}

	if (result.warnings.isEmpty())
	{
		QMessageBox::information(this, tr("Portable Package Exported"), summary);
	}
	else
	{
		QMessageBox::warning(this, tr("Portable Package Exported with Warnings"), summary);
	}

	refreshManifest();
}

void ProjectPortabilityDialog::populateSummary(const AssetManifest& manifest)
{
	int inProjectCount = 0;
	int embeddedCount = 0;
	for (const AssetEntry& entry : manifest.entries)
	{
		if (entry.status == AssetStatus::Resolved && !entry.portableRelativePath.isEmpty())
		{
			++inProjectCount;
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
	QString statusText;
	if (unsafeCount > 0)
	{
		state = theme::SemanticState::Error;
		statusText = (unsafeCount == 1)
			? tr("▲ 1 unsafe path")
			: tr("▲ %1 unsafe paths").arg(unsafeCount);
	}
	else if (missingCount > 0)
	{
		state = theme::SemanticState::Warning;
		statusText = (missingCount == 1)
			? tr("◆ 1 missing asset")
			: tr("◆ %1 missing assets").arg(missingCount);
	}
	else
	{
		state = theme::SemanticState::Active;
		statusText = tr("● Ready to package");
	}

	const QColor accent = theme::semanticColor(state);
	m_statusLabel->setText(statusText);
	m_statusLabel->setStyleSheet(QStringLiteral("color: %1;").arg(theme::cssColor(accent)));
	m_summaryBar->setStyleSheet(QStringLiteral(
		"QWidget#portabilitySummaryBar { background-color: %1; border: 1px solid %2; border-left: 3px solid %3; border-radius: 4px; }")
		.arg(theme::cssColor(theme::chassisBg()),
			theme::cssColor(theme::hairline()),
			theme::cssColor(accent)));

	QStringList parts;
	if (externalCount > 0)
	{
		parts.append(tr("%1 external").arg(externalCount));
	}
	if (embeddedCount > 0)
	{
		parts.append(tr("%1 embedded").arg(embeddedCount));
	}
	if (inProjectCount > 0)
	{
		parts.append(tr("%1 in project").arg(inProjectCount));
	}
	if (opaqueCount > 0)
	{
		parts.append(tr("%1 plugin-managed").arg(opaqueCount));
	}
	if (parts.isEmpty())
	{
		parts.append(tr("No external assets"));
	}
	m_countsLabel->setText(parts.join(QStringLiteral(" · ")));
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

		auto* typeItem = new QTableWidgetItem(kindDisplayLabel(entry.category));
		m_table->setItem(row, ColType, typeItem);

		auto* statusItem = new QTableWidgetItem(statusDisplayLabel(entry));
		QColor statusColor = theme::textPrimary();
		switch (entry.status)
		{
		case AssetStatus::Resolved:
			statusColor = entry.portableRelativePath.isEmpty()
				? theme::textSecondary()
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
		statusItem->setToolTip(entry.detail.isEmpty() ? entry.xmlPath : entry.detail);
		QFont boldFont = statusItem->font();
		boldFont.setBold(true);
		statusItem->setFont(boldFont);
		m_table->setItem(row, ColStatus, statusItem);

		auto* sizeItem = new QTableWidgetItem(formatBytes(entry.fileSizeBytes));
		sizeItem->setFont(monoFont);
		sizeItem->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
		m_table->setItem(row, ColSize, sizeItem);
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
		return entry.portableRelativePath.isEmpty() ? tr("Library") : tr("In Project");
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
