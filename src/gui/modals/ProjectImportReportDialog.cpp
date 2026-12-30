/*
 * ProjectImportReportDialog.cpp - Neo-Machina compatibility report dialog for DAW project import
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

#include "ProjectImportReportDialog.h"

#include <QAbstractItemView>
#include <QDirIterator>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QSet>
#include <QStyle>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QVBoxLayout>

#include "UiTheme.h"

namespace mxm::gui
{

namespace
{

enum Column
{
	ColItem = 0,
	ColLocation,
	ColDetail,
	ColAction,
	ColCount
};

QString categoryBadge(ImportDiagnosticCategory cat)
{
	switch (cat)
	{
	case ImportDiagnosticCategory::MissingAsset:       return QStringLiteral("[MISSING]");
	case ImportDiagnosticCategory::UnavailablePlugin:  return QStringLiteral("[UNAVAILABLE]");
	case ImportDiagnosticCategory::UnsupportedFeature: return QStringLiteral("[UNSUPPORTED]");
	case ImportDiagnosticCategory::PartialConversion:  return QStringLiteral("[PARTIAL]");
	case ImportDiagnosticCategory::FatalError:         return QStringLiteral("[ERR]");
	}
	return QStringLiteral("[WARN]");
}

QColor categoryAccent(ImportDiagnosticCategory cat)
{
	switch (cat)
	{
	case ImportDiagnosticCategory::FatalError:
		return theme::semanticColor(theme::SemanticState::Error);
	case ImportDiagnosticCategory::MissingAsset:
	case ImportDiagnosticCategory::UnavailablePlugin:
	case ImportDiagnosticCategory::UnsupportedFeature:
	case ImportDiagnosticCategory::PartialConversion:
		return theme::semanticColor(theme::SemanticState::Warning);
	}
	return theme::semanticColor(theme::SemanticState::Warning);
}

QString categoryTitle(ImportDiagnosticCategory cat)
{
	switch (cat)
	{
	case ImportDiagnosticCategory::MissingAsset:       return ProjectImportReportDialog::tr("Missing Assets");
	case ImportDiagnosticCategory::UnavailablePlugin:  return ProjectImportReportDialog::tr("Unavailable Plugins");
	case ImportDiagnosticCategory::UnsupportedFeature: return ProjectImportReportDialog::tr("Unsupported Features");
	case ImportDiagnosticCategory::PartialConversion:  return ProjectImportReportDialog::tr("Partial Conversions");
	case ImportDiagnosticCategory::FatalError:         return ProjectImportReportDialog::tr("Errors");
	}
	return ProjectImportReportDialog::tr("Warnings");
}

} // namespace

ProjectImportReportDialog::ProjectImportReportDialog(const ImportReport& report, QWidget* parent)
	: QDialog(parent)
	, m_report(report)
{
	setObjectName(QStringLiteral("importReportDialog"));
	setWindowTitle(tr("Import Compatibility Report"));
	setAccessibleName(tr("Import Compatibility Report Dialog"));
	setMinimumSize(560, 420);
	resize(780, 520);

	// Inherit global Neo-Machina QDialog/QHeaderView/QPushButton styles from style.css.
	// Only keep report-specific rules derived from semantic theme tokens.
	const QString selectionRgba = theme::cssColor(
		theme::withAlpha(theme::semanticColor(theme::SemanticState::Selection), 42));
	const QString focusHex = theme::cssColor(theme::semanticColor(theme::SemanticState::Focus));
	const QString warnHex = theme::cssColor(theme::semanticColor(theme::SemanticState::Warning));
	setStyleSheet(QStringLiteral(
		"QTreeWidget#importReportTree {"
		"  selection-background-color: %1;"
		"  selection-color: %2;"
		"}"
		"QTreeWidget#importReportTree:focus { border: 1px solid %3; }"
		"QPushButton#importAnywayButton[role=\"warning\"] {"
		"  border-color: %4;"
		"  font-weight: bold;"
		"}"
		"QPushButton#importAnywayButton[role=\"warning\"]:hover { border-color: %3; }"
		"QPushButton#relinkAssetButton {"
		"  padding: 2px 8px;"
		"  font-size: 11px;"
		"}"
	).arg(
		selectionRgba,
		theme::cssColor(theme::textPrimary()),
		focusHex,
		warnHex));

	auto* rootLayout = new QVBoxLayout(this);
	rootLayout->setContentsMargins(theme::SpaceLG, theme::SpaceLG, theme::SpaceLG, theme::SpaceLG);
	rootLayout->setSpacing(theme::SpaceMD);

	// Concise summary header bar
	m_summaryBar = new QWidget(this);
	m_summaryBar->setObjectName(QStringLiteral("importSummaryBar"));
	m_summaryBar->setAccessibleName(tr("Import compatibility summary"));
	auto* summaryLayout = new QHBoxLayout(m_summaryBar);
	summaryLayout->setContentsMargins(theme::SpaceMD, theme::SpaceSM, theme::SpaceMD, theme::SpaceSM);
	summaryLayout->setSpacing(theme::SpaceMD);

	auto* leftInfo = new QVBoxLayout();
	leftInfo->setSpacing(2);

	m_statusBadgeLabel = new QLabel(this);
	m_statusBadgeLabel->setObjectName(QStringLiteral("importStatusBadge"));
	m_statusBadgeLabel->setAccessibleName(tr("Compatibility status"));
	QFont badgeFont = font();
	badgeFont.setPixelSize(theme::FontSizeBody);
	badgeFont.setBold(true);
	m_statusBadgeLabel->setFont(badgeFont);
	leftInfo->addWidget(m_statusBadgeLabel);

	m_sourceInfoLabel = new QLabel(this);
	m_sourceInfoLabel->setObjectName(QStringLiteral("importSourceInfo"));
	m_sourceInfoLabel->setAccessibleName(tr("Source project information"));
	m_sourceInfoLabel->setStyleSheet(QStringLiteral("color: %1; font-size: %2px;")
		.arg(theme::cssColor(theme::textSecondary()))
		.arg(theme::FontSizeCaption));
	leftInfo->addWidget(m_sourceInfoLabel);

	summaryLayout->addLayout(leftInfo, 1);

	m_countsLabel = new QLabel(this);
	m_countsLabel->setObjectName(QStringLiteral("importCountsLabel"));
	m_countsLabel->setAccessibleName(tr("Compatibility issue counts"));
	m_countsLabel->setFont(theme::tabularMonoFont(theme::FontSizeCaption, true));
	m_countsLabel->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
	m_countsLabel->setStyleSheet(QStringLiteral("color: %1;")
		.arg(theme::cssColor(theme::textPrimary())));
	summaryLayout->addWidget(m_countsLabel);

	rootLayout->addWidget(m_summaryBar);

	// Actionable subtitle
	auto* subtitle = new QLabel(
		tr("Supported tracks, clips, and properties will be imported as an editable native MXM project. "
		   "Review the items below; relink missing files if available, or continue to omit unsupported portions."),
		this);
	subtitle->setWordWrap(true);
	subtitle->setStyleSheet(QStringLiteral("color: %1; font-size: %2px;")
		.arg(theme::cssColor(theme::textSecondary()))
		.arg(theme::FontSizeCaption));
	rootLayout->addWidget(subtitle);

	// Lightweight filter & expand/collapse toolbar
	auto* toolsLayout = new QHBoxLayout();
	toolsLayout->setSpacing(theme::SpaceSM);

	auto* filterEdit = new QLineEdit(this);
	filterEdit->setObjectName(QStringLiteral("importFilterEdit"));
	filterEdit->setPlaceholderText(tr("Filter items, locations, or details..."));
	filterEdit->setClearButtonEnabled(true);
	filterEdit->setAccessibleName(tr("Filter compatibility diagnostics"));
	filterEdit->setToolTip(tr("Type to filter compatibility issues by item name, location, or detail."));
	toolsLayout->addWidget(filterEdit, 1);

	auto* expandToggleBtn = new QPushButton(tr("Collapse All"), this);
	expandToggleBtn->setObjectName(QStringLiteral("importExpandToggleBtn"));
	expandToggleBtn->setProperty("role", QStringLiteral("quiet"));
	expandToggleBtn->setAccessibleName(tr("Collapse or expand all diagnostic groups"));
	expandToggleBtn->setToolTip(tr("Toggle expanding or collapsing all diagnostic groups."));
	toolsLayout->addWidget(expandToggleBtn);

	rootLayout->addLayout(toolsLayout);

	// Grouped expandable compatibility tree
	m_tree = new QTreeWidget(this);
	m_tree->setObjectName(QStringLiteral("importReportTree"));
	m_tree->setAccessibleName(tr("Compatibility diagnostics tree"));
	m_tree->setToolTip(tr("Grouped list of missing assets, unavailable plugins, unsupported features, and partial conversions."));
	m_tree->setColumnCount(ColCount);
	m_tree->setHeaderLabels({
		tr("Category / Item"),
		tr("Location"),
		tr("Consequence"),
		tr("Action")
	});
	m_tree->setAlternatingRowColors(true);
	m_tree->setRootIsDecorated(true);
	m_tree->setUniformRowHeights(false);
	m_tree->setWordWrap(true);
	m_tree->setSelectionMode(QAbstractItemView::SingleSelection);
	m_tree->setSelectionBehavior(QAbstractItemView::SelectRows);
	m_tree->setEditTriggers(QAbstractItemView::NoEditTriggers);

	auto* header = m_tree->header();
	header->setMinimumSectionSize(90);
	header->setSectionResizeMode(ColItem, QHeaderView::Interactive);
	header->setSectionResizeMode(ColLocation, QHeaderView::Interactive);
	header->setSectionResizeMode(ColDetail, QHeaderView::Stretch);
	header->setSectionResizeMode(ColAction, QHeaderView::ResizeToContents);
	header->resizeSection(ColItem, 180);
	header->resizeSection(ColLocation, 120);
	header->setStretchLastSection(false);

	rootLayout->addWidget(m_tree, 1);

	auto applyFilter = [this](const QString& query) {
		const QString needle = query.trimmed();
		for (int i = 0; i < m_tree->topLevelItemCount(); ++i)
		{
			auto* group = m_tree->topLevelItem(i);
			int visibleChildren = 0;
			for (int j = 0; j < group->childCount(); ++j)
			{
				auto* child = group->child(j);
				const bool match = needle.isEmpty()
					|| child->text(ColItem).contains(needle, Qt::CaseInsensitive)
					|| child->text(ColLocation).contains(needle, Qt::CaseInsensitive)
					|| child->text(ColDetail).contains(needle, Qt::CaseInsensitive);
				child->setHidden(!match);
				if (match)
				{
					++visibleChildren;
				}
			}
			group->setHidden(!needle.isEmpty() && visibleChildren == 0);
			if (!needle.isEmpty() && visibleChildren > 0)
			{
				group->setExpanded(true);
			}
		}
	};
	connect(filterEdit, &QLineEdit::textChanged, this, applyFilter);

	connect(expandToggleBtn, &QPushButton::clicked, this, [this, expandToggleBtn] {
		bool anyExpanded = false;
		for (int i = 0; i < m_tree->topLevelItemCount(); ++i)
		{
			if (m_tree->topLevelItem(i)->isExpanded())
			{
				anyExpanded = true;
				break;
			}
		}
		if (anyExpanded)
		{
			m_tree->collapseAll();
			expandToggleBtn->setText(tr("Expand All"));
		}
		else
		{
			m_tree->expandAll();
			expandToggleBtn->setText(tr("Collapse All"));
		}
	});

	// Footer actions
	auto* footerLayout = new QHBoxLayout();
	footerLayout->setSpacing(theme::SpaceSM);

	auto* locateFolderBtn = new QPushButton(tr("Locate Folder..."), this);
	locateFolderBtn->setObjectName(QStringLiteral("importLocateFolderButton"));
	locateFolderBtn->setAccessibleName(tr("Locate folder to batch relink missing assets"));
	locateFolderBtn->setToolTip(tr("Scan a folder to automatically match and relink missing assets by filename."));
	footerLayout->addWidget(locateFolderBtn);

	footerLayout->addStretch(1);

	m_cancelButton = new QPushButton(tr("Cancel"), this);
	m_cancelButton->setObjectName(QStringLiteral("importCancelButton"));
	m_cancelButton->setAccessibleName(tr("Cancel import"));
	m_cancelButton->setToolTip(tr("Cancel the import and leave the active project unchanged."));
	footerLayout->addWidget(m_cancelButton);

	m_importButton = new QPushButton(tr("Import Anyway"), this);
	m_importButton->setObjectName(QStringLiteral("importAnywayButton"));
	m_importButton->setAccessibleName(tr("Import Anyway"));
	m_importButton->setToolTip(tr("Proceed with the import. Unsupported portions will be omitted and a native MXM project will be created."));
	m_importButton->setDefault(true);
	footerLayout->addWidget(m_importButton);

	rootLayout->addLayout(footerLayout);

	connect(locateFolderBtn, &QPushButton::clicked, this, [this] {
		const QString startDir = m_report.sourcePath.isEmpty()
			? QString()
			: QFileInfo(m_report.sourcePath).absolutePath();
		const QString folder = QFileDialog::getExistingDirectory(
			this,
			tr("Locate Folder Containing Missing Assets"),
			startDir);
		if (folder.isEmpty())
		{
			return;
		}

		// Index all files under the chosen folder by lowercase basename.
		QHash<QString, QString> filesByName;
		QDirIterator it(folder, QDir::Files, QDirIterator::Subdirectories);
		while (it.hasNext())
		{
			const QString path = it.next();
			const QString base = QFileInfo(path).fileName().toLower();
			if (!filesByName.contains(base))
			{
				filesByName.insert(base, path);
			}
		}

		// Collect matching missing assets before mutating m_report via applyRelink.
		QList<QPair<QString, QString>> matches;
		for (const auto& asset : m_report.assets)
		{
			if (!asset.missing && !asset.ambiguous)
			{
				continue;
			}
			const QString base = QFileInfo(
				asset.originalReference.isEmpty() ? asset.displayName : asset.originalReference)
				.fileName().toLower();
			if (!base.isEmpty() && filesByName.contains(base))
			{
				matches.append({asset.key, filesByName.value(base)});
			}
		}

		int relinkedCount = 0;
		for (const auto& pair : matches)
		{
			if (applyRelink(pair.first, pair.second))
			{
				++relinkedCount;
			}
		}

		QMessageBox::information(
			this,
			tr("Folder Scan Complete"),
			relinkedCount > 0
				? tr("Relinked %1 missing asset(s) from the selected folder.").arg(relinkedCount)
				: tr("No missing assets matched filenames in the selected folder."));
	});

	connect(m_cancelButton, &QPushButton::clicked, this, &QDialog::reject);
	connect(m_importButton, &QPushButton::clicked, this, &QDialog::accept);

	rebuildView();
}

void ProjectImportReportDialog::setRelinkCallback(RelinkCallback callback)
{
	m_relinkCallback = std::move(callback);
}

bool ProjectImportReportDialog::applyRelink(const QString& assetKey, const QString& filePath)
{
	if (assetKey.isEmpty() || filePath.isEmpty())
	{
		return false;
	}

	if (m_relinkCallback)
	{
		QHash<QString, QString> pendingRelinks = m_relinkedAssets;
		pendingRelinks.insert(assetKey, filePath);
		ImportReport updated = m_relinkCallback(m_report, pendingRelinks);
		if (updated.cancelled || updated.fatalError || !updated.ok)
		{
			const QString err = updated.fatalErrorMessage.isEmpty()
				? tr("Could not rebuild the import report with the relinked file.")
				: updated.fatalErrorMessage;
			QMessageBox::warning(this, tr("Relink Failed"), err);
			return false;
		}
		m_relinkedAssets = std::move(pendingRelinks);
		m_report = std::move(updated);
	}
	else
	{
		m_relinkedAssets.insert(assetKey, filePath);
		for (auto& asset : m_report.assets)
		{
			if (asset.key == assetKey)
			{
				asset.missing = false;
				asset.ambiguous = false;
				asset.resolvedSourcePath = filePath;
			}
		}

		QVector<ImportDiagnostic> remaining;
		remaining.reserve(m_report.diagnostics.size());
		for (const auto& d : m_report.diagnostics)
		{
			if (d.category == ImportDiagnosticCategory::MissingAsset && d.assetKey == assetKey)
			{
				continue;
			}
			remaining.push_back(d);
		}
		m_report.diagnostics = std::move(remaining);
	}

	rebuildView();
	return true;
}

void ProjectImportReportDialog::promptRelinkForAsset(const QString& assetKey, const QString& displayName)
{
	const QString title = displayName.isEmpty()
		? tr("Locate Missing Asset")
		: tr("Locate Missing Asset: %1").arg(displayName);
	const QString startDir = m_report.sourcePath.isEmpty()
		? QString()
		: QFileInfo(m_report.sourcePath).absolutePath();
	const QString chosen = QFileDialog::getOpenFileName(
		this,
		title,
		startDir,
		tr("Audio Files (*.wav *.flac *.aif *.aiff *.ogg *.mp3 *.m4a);;All Files (*.*)"));
	if (!chosen.isEmpty())
	{
		applyRelink(assetKey, chosen);
	}
}

void ProjectImportReportDialog::rebuildView()
{
	populateSummary();
	populateTree();
}

void ProjectImportReportDialog::populateSummary()
{
	int missingCount = 0;
	QSet<QString> countedAssetKeys;
	for (const auto& d : m_report.diagnostics)
	{
		if (d.category == ImportDiagnosticCategory::MissingAsset)
		{
			++missingCount;
			if (!d.assetKey.isEmpty())
			{
				countedAssetKeys.insert(d.assetKey);
			}
		}
	}
	for (const auto& a : m_report.assets)
	{
		if ((a.missing || a.ambiguous) && !countedAssetKeys.contains(a.key))
		{
			++missingCount;
		}
	}

	const int pluginCount = m_report.unavailablePluginCount();
	const int unsupportedCount = m_report.unsupportedFeatureCount();
	const int partialCount = m_report.partialConversionCount();
	const int fatalCount = m_report.countByCategory(ImportDiagnosticCategory::FatalError);

	theme::SemanticState state = theme::SemanticState::Active;
	QString badgeText;
	if (fatalCount > 0 || m_report.fatalError)
	{
		state = theme::SemanticState::Error;
		badgeText = QStringLiteral("%1 · %2")
			.arg(theme::semanticStateCue(state), tr("Fatal compatibility error"));
	}
	else if (missingCount > 0 || pluginCount > 0 || unsupportedCount > 0 || partialCount > 0)
	{
		state = theme::SemanticState::Warning;
		badgeText = QStringLiteral("%1 · %2")
			.arg(theme::semanticStateCue(state), tr("Partial compatibility — review before importing"));
	}
	else
	{
		state = theme::SemanticState::Active;
		badgeText = QStringLiteral("%1 · %2")
			.arg(theme::semanticStateCue(state), tr("All reported issues resolved"));
	}

	const QColor accent = theme::semanticColor(state);
	m_statusBadgeLabel->setText(badgeText);
	m_statusBadgeLabel->setStyleSheet(QStringLiteral("color: %1;").arg(theme::cssColor(accent)));
	m_summaryBar->setStyleSheet(QStringLiteral(
		"QWidget#importSummaryBar { background-color: %1; border: 1px solid %2; border-left: 3px solid %3; border-radius: 4px; }")
		.arg(theme::cssColor(theme::surfaceBg()),
			theme::cssColor(theme::hairline()),
			theme::cssColor(accent)));

	QString sourceName = m_report.sourceDisplayName;
	if (sourceName.isEmpty() && !m_report.sourcePath.isEmpty())
	{
		sourceName = QFileInfo(m_report.sourcePath).fileName();
	}
	QString sourceText = sourceName.isEmpty() ? tr("Imported project") : sourceName;
	if (!m_report.sourceVersion.isEmpty())
	{
		sourceText += QStringLiteral("  ·  %1").arg(m_report.sourceVersion);
	}
	m_sourceInfoLabel->setText(sourceText);

	QStringList parts;
	if (missingCount > 0)
	{
		parts.append(tr("%1 Missing").arg(missingCount));
	}
	if (pluginCount > 0)
	{
		parts.append(tr("%1 Plugins").arg(pluginCount));
	}
	if (unsupportedCount > 0)
	{
		parts.append(tr("%1 Unsupported").arg(unsupportedCount));
	}
	if (partialCount > 0)
	{
		parts.append(tr("%1 Partial").arg(partialCount));
	}
	if (fatalCount > 0)
	{
		parts.append(tr("%1 Errors").arg(fatalCount));
	}
	const int totalIssues = missingCount + pluginCount + unsupportedCount + partialCount + fatalCount;
	m_countsLabel->setText(parts.isEmpty() ? tr("0 Issues") : parts.join(QStringLiteral("  ·  ")));

	if (m_importButton)
	{
		if (totalIssues == 0 && !m_report.fatalError)
		{
			m_importButton->setText(tr("Import Project"));
			m_importButton->setAccessibleName(tr("Import Project"));
			m_importButton->setProperty("role", QStringLiteral("primary"));
			m_importButton->setToolTip(tr("All reported issues are resolved. Import as a native MXM project."));
		}
		else
		{
			m_importButton->setText(tr("Import Anyway"));
			m_importButton->setAccessibleName(tr("Import Anyway"));
			m_importButton->setProperty("role", QStringLiteral("warning"));
			m_importButton->setToolTip(tr("Proceed with the import. Unsupported portions will be omitted and a native MXM project will be created."));
		}
		m_importButton->style()->unpolish(m_importButton);
		m_importButton->style()->polish(m_importButton);
	}

	if (auto* locateFolderBtn = findChild<QPushButton*>(QStringLiteral("importLocateFolderButton")))
	{
		locateFolderBtn->setVisible(missingCount > 0);
	}
}

void ProjectImportReportDialog::populateTree()
{
	m_tree->clear();

	const QList<ImportDiagnosticCategory> order = {
		ImportDiagnosticCategory::MissingAsset,
		ImportDiagnosticCategory::UnavailablePlugin,
		ImportDiagnosticCategory::UnsupportedFeature,
		ImportDiagnosticCategory::PartialConversion,
		ImportDiagnosticCategory::FatalError
	};

	const QFont groupFont = theme::microLegendFont(font(), theme::FontSizeCaption, true);
	QHash<QString, ImportAssetRequirement> assetByKey;
	for (const auto& a : m_report.assets)
	{
		assetByKey.insert(a.key, a);
	}

	QSet<QString> representedMissingAssetKeys;
	bool anyRelinkAction = false;

	for (const ImportDiagnosticCategory cat : order)
	{
		QVector<ImportDiagnostic> catDiagnostics;
		for (const auto& d : m_report.diagnostics)
		{
			if (d.category == cat)
			{
				catDiagnostics.push_back(d);
				if (cat == ImportDiagnosticCategory::MissingAsset && !d.assetKey.isEmpty())
				{
					representedMissingAssetKeys.insert(d.assetKey);
				}
			}
		}

		QVector<ImportAssetRequirement> extraAssets;
		if (cat == ImportDiagnosticCategory::MissingAsset)
		{
			for (const auto& a : m_report.assets)
			{
				if ((a.missing || a.ambiguous) && !representedMissingAssetKeys.contains(a.key))
				{
					extraAssets.push_back(a);
				}
			}
		}

		const int totalCount = catDiagnostics.size() + extraAssets.size();
		if (totalCount == 0)
		{
			continue;
		}

		const QColor accent = categoryAccent(cat);
		const QString badge = categoryBadge(cat);

		auto* groupItem = new QTreeWidgetItem(m_tree);
		groupItem->setText(ColItem, QStringLiteral("%1 %2 (%3)").arg(badge, categoryTitle(cat)).arg(totalCount));
		groupItem->setFont(ColItem, groupFont);
		groupItem->setForeground(ColItem, accent);
		groupItem->setFirstColumnSpanned(true);
		groupItem->setExpanded(true);

		auto addRelinkButton = [this, &anyRelinkAction](QTreeWidgetItem* item, const QString& assetKey, const QString& displayName)
		{
			anyRelinkAction = true;
			auto* relinkBtn = new QPushButton(tr("Locate / Relink..."), m_tree);
			relinkBtn->setObjectName(QStringLiteral("relinkAssetButton"));
			relinkBtn->setAccessibleName(displayName.isEmpty()
				? tr("Locate or relink missing asset")
				: tr("Locate or relink %1").arg(displayName));
			relinkBtn->setToolTip(tr("Choose a replacement file on disk for this missing or ambiguous asset."));
			connect(relinkBtn, &QPushButton::clicked, this, [this, assetKey, displayName] {
				promptRelinkForAsset(assetKey, displayName);
			});
			m_tree->setItemWidget(item, ColAction, relinkBtn);
		};

		for (const auto& d : catDiagnostics)
		{
			auto* child = new QTreeWidgetItem(groupItem);
			const QString itemLabel = d.capabilityOrDependency.isEmpty()
				? categoryTitle(cat)
				: d.capabilityOrDependency;
			child->setText(ColItem, itemLabel);
			child->setForeground(ColItem, theme::textPrimary());
			child->setText(ColLocation, d.location.isEmpty() ? tr("Project") : d.location);
			child->setText(ColDetail, d.detail);
			child->setToolTip(ColItem, itemLabel);
			child->setToolTip(ColLocation, d.location);
			child->setToolTip(ColDetail, d.detail);

			if (cat == ImportDiagnosticCategory::MissingAsset && !d.assetKey.isEmpty())
			{
				const auto it = assetByKey.constFind(d.assetKey);
				const QString displayName = (it != assetByKey.cend() && !it->displayName.isEmpty())
					? it->displayName
					: d.capabilityOrDependency;
				addRelinkButton(child, d.assetKey, displayName);
			}
		}

		for (const auto& a : extraAssets)
		{
			auto* child = new QTreeWidgetItem(groupItem);
			const QString label = !a.displayName.isEmpty()
				? a.displayName
				: QFileInfo(a.originalReference).fileName();
			child->setText(ColItem, label);
			child->setForeground(ColItem, theme::textPrimary());
			child->setText(ColLocation, a.originalReference);
			child->setText(ColDetail, a.ambiguous
				? tr("Multiple matching files were found. Relink to choose the intended file.")
				: tr("Referenced media file was not found. Relink to preserve audio."));
			child->setToolTip(ColItem, label);
			child->setToolTip(ColLocation, a.originalReference);
			addRelinkButton(child, a.key, label);
		}
	}

	m_tree->setColumnHidden(ColAction, !anyRelinkAction);
	m_tree->expandAll();
	if (auto* filterEdit = findChild<QLineEdit*>(QStringLiteral("importFilterEdit")))
	{
		if (!filterEdit->text().isEmpty())
		{
			emit filterEdit->textChanged(filterEdit->text());
		}
	}
	if (auto* expandToggleBtn = findChild<QPushButton*>(QStringLiteral("importExpandToggleBtn")))
	{
		expandToggleBtn->setText(tr("Collapse All"));
	}
}

} // namespace mxm::gui
