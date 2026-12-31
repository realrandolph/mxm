/*
 * FileBrowser.cpp - implementation of the project-, preset- and
 *                    sample-file-browser
 *
 * Copyright (c) 2004-2014 Tobias Doerffel <tobydox/at/users.sourceforge.net>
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
 *
 */

#include "FileBrowser.h"

#include <PathUtil.h>
#include <QApplication>
#include <QCheckBox>
#include <QFrame>
#include <QHBoxLayout>
#include <QVBoxLayout>
#include <QHeaderView>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QMdiArea>
#include <QMdiSubWindow>
#include <QMenu>
#include <QMessageBox>
#include <QProgressBar>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QSlider>
#include <QTimer>
#include <QToolButton>
#include <QWidgetAction>
#include <QPushButton>
#include <QShortcut>
#include <QStringList>
#include <algorithm>
#include <array>
#include <atomic>
#include <cassert>
#include <cstddef>
#include <initializer_list>

#include "AudioEngine.h"
#include "ConfigManager.h"
#include "DataFile.h"
#include "DeprecationHelper.h"
#include "Engine.h"
#include "FileRevealer.h"
#include "GuiApplication.h"
#include "ImportFilter.h"
#include "Instrument.h"
#include "InstrumentTrack.h"
#include "InstrumentTrackWindow.h"
#include "KeyboardShortcuts.h"
#include "MainWindow.h"
#include "MultiFolderDialog.h"
#include "PatternEditor.h"
#include "PatternStore.h"
#include "Plugin.h"
#include "ProjectSessionController.h"
#include "PluginFactory.h"
#include "PresetPreviewPlayHandle.h"
#include "Sample.h"
#include "SampleClip.h"
#include "SamplePlayHandle.h"
#include "SampleTrack.h"
#include "Song.h"
#include "SongEditor.h"
#include "StringPairDrag.h"
#include "TextFloat.h"
#include "Track.h"
#include "UiTheme.h"
#include "embed.h"

namespace mxm::gui
{


constexpr int GroupKindRole = Qt::UserRole + 1;

enum TreeWidgetItemTypes
{
	TypeFileItem = QTreeWidgetItem::UserType,
	TypeDirectoryItem,
	TypeGroupItem
} ;

namespace
{

std::atomic<float> g_previewVolume{0.8f};

bool targetSongEditorByDefault()
{
	auto* gui = getGUI();
	if (!gui) { return true; }
	auto* mw = gui->mainWindow();
	auto* activeSub = (mw && mw->workspace()) ? mw->workspace()->activeSubWindow() : nullptr;
	auto* patternEditor = gui->patternEditor();
	auto* songEditor = gui->songEditor();
	const bool patternVisible = patternEditor && patternEditor->parentWidget()
		&& !patternEditor->parentWidget()->isHidden();
	const bool songVisible = songEditor && songEditor->parentWidget()
		&& !songEditor->parentWidget()->isHidden();

	if (activeSub && patternEditor && activeSub->widget() == patternEditor && patternVisible)
	{
		return false;
	}
	if (!songVisible && patternVisible)
	{
		return false;
	}
	return true;
}

auto compareItemNames(const QString& left, const QString& right) -> int
{
	const int localeCompare = QString::localeAwareCompare(
		left.toLower(), right.toLower());
	if (localeCompare != 0)
	{
		return localeCompare;
	}
	return QString::compare(left, right, Qt::CaseSensitive);
}

auto itemLessThan(const QTreeWidgetItem* left, const QTreeWidgetItem* right) -> bool
{
	const bool leftDirectory = left->type() == TypeDirectoryItem;
	const bool rightDirectory = right->type() == TypeDirectoryItem;
	if (leftDirectory != rightDirectory)
	{
		return leftDirectory;
	}
	return compareItemNames(left->text(0), right->text(0)) < 0;
}

auto sortItems(QList<QTreeWidgetItem*>& items) -> void
{
	std::stable_sort(items.begin(), items.end(), itemLessThan);
}

auto sortContainerChildren(QTreeWidgetItem* parent) -> void
{
	if (parent == nullptr)
	{
		return;
	}
	QList<QTreeWidgetItem*> children = parent->takeChildren();
	sortItems(children);
	parent->addChildren(children);
}

auto sortTopLevelItems(QTreeWidget* tree) -> void
{
	if (tree == nullptr)
	{
		return;
	}
	QList<QTreeWidgetItem*> items;
	const int count = tree->topLevelItemCount();
	for (int i = 0; i < count; ++i)
	{
		items.append(tree->takeTopLevelItem(0));
	}
	sortItems(items);
	for (QTreeWidgetItem* item : items)
	{
		tree->addTopLevelItem(item);
	}
}

TrackContainer* trackContainerFor(bool songEditor)
{
	if (!songEditor) { return Engine::patternStore(); }
	return Engine::getSong();
}

struct FileDragInfo
{
	const char* mimeType;
	const char* iconName;
};

constexpr FileDragInfo kFileDragInfo[] = {
	{"projectfile", "project_file"},
	{"presetfile", "preset_file"},
	{"samplefile", "sample_file"},
	{"soundfontfile", "soundfont_file"},
	{"patchfile", "sample_file"},
	{"importedproject", "midi_file"},
	{"vstpluginfile", "vst_plugin_file"},
	{nullptr, nullptr},
};

} // namespace

FileBrowser::FileBrowser(Type type, const QString& directories, const QString& filter, const QString& title, const QPixmap& pm,
	QWidget* parent, const QString& userDir, const QString& factoryDir,
	std::optional<LibraryCategory> libraryCategory)
	: SideBarWidget(title, pm, parent)
	, m_type(type)
	, m_directories(directories)
	, m_filter(filter)
	, m_libraryCategory(libraryCategory)
	, m_userDir(userDir)
	, m_factoryDir(factoryDir)
{
	setWindowTitle( tr( "Browser" ) );

	auto searchWidget = new QWidget(contentParent());
	searchWidget->setObjectName(QStringLiteral("browserSearchRow"));

	auto searchWidgetLayout = new QHBoxLayout(searchWidget);
	searchWidgetLayout->setContentsMargins(0, 0, 0, 0);
	searchWidgetLayout->setSpacing(4);

	m_filterEdit = new QLineEdit(searchWidget);
	m_filterEdit->setPlaceholderText(tr("Search"));
	m_filterEdit->setClearButtonEnabled(true);
	m_filterEdit->setToolTip(tr("Search files in %1").arg(title));
	m_filterEdit->setAccessibleName(tr("Search %1").arg(title));
	m_filterEdit->addAction(embed::getIconPixmap("zoom"), QLineEdit::LeadingPosition);

	connect(m_filterEdit, &QLineEdit::textEdited, this, &FileBrowser::onSearch);
	connect(&m_searchJob, &FileSearchJob::started, this, &FileBrowser::onSearchStarted, Qt::QueuedConnection);
	connect(&m_searchJob, &FileSearchJob::finished, this, &FileBrowser::onSearchFinished, Qt::QueuedConnection);
	connect(&m_searchJob, &FileSearchJob::foundMatch, this, &FileBrowser::onSearchMatch, Qt::QueuedConnection);

	if (m_libraryCategory.has_value())
	{
		auto* addFolderBtn = addHeaderActionButton(
			embed::getIconPixmap("add_folder"),
			tr("Add folders to %1 library").arg(title),
			tr("Add %1 folders").arg(title));
		connect(addFolderBtn, &QPushButton::clicked, this, &FileBrowser::addLibraryFolder);
	}

	auto* reload_btn = addHeaderActionButton(
		embed::getIconPixmap("reload"), tr("Refresh list"), tr("Refresh list"));
	connect(reload_btn, &QPushButton::clicked, this, &FileBrowser::reloadTree);

	searchWidgetLayout->addWidget(m_filterEdit, 1);

	addContentWidget(searchWidget);
	addContentCheckBox();

	m_fileBrowserTreeWidget = new FileBrowserTreeWidget( contentParent() );
	m_fileBrowserTreeWidget->setLibraryCategory(m_libraryCategory);
	addContentWidget( m_fileBrowserTreeWidget );

	m_searchTreeWidget = new FileBrowserTreeWidget(contentParent());
	m_searchTreeWidget->setLibraryCategory(m_libraryCategory);
	m_searchTreeWidget->hide();
	addContentWidget(m_searchTreeWidget);

	m_searchIndicator = new QProgressBar(this);
	m_searchIndicator->setRange(0, 1);
	m_searchIndicator->setAccessibleName(tr("Search progress"));
	m_searchIndicator->hide();
	addContentWidget(m_searchIndicator);

	if (m_libraryCategory != LibraryCategory::Projects)
	{
		// Compact bottom preview bar for discoverable auditioning
		auto* previewBar = new QFrame(contentParent());
		previewBar->setObjectName(QStringLiteral("browserPreviewBar"));
		previewBar->setStyleSheet(QStringLiteral(
			"QFrame#browserPreviewBar {"
			"  background: %1;"
			"  border: 1px solid %2;"
			"  border-radius: 3px;"
			"}")
			.arg(theme::cssColor(theme::recessedBg()),
				theme::cssColor(theme::hairline())));
		auto* previewLayout = new QHBoxLayout(previewBar);
		previewLayout->setContentsMargins(theme::SpaceXS, 3, theme::SpaceXS, 3);
		previewLayout->setSpacing(theme::SpaceXS);

		auto* previewToggleBtn = new QToolButton(previewBar);
		previewToggleBtn->setObjectName(QStringLiteral("browserPreviewToggleButton"));
		previewToggleBtn->setIcon(embed::getIconPixmap("play"));
		previewToggleBtn->setIconSize(QSize(14, 14));
		previewToggleBtn->setCheckable(true);
		previewToggleBtn->setFocusPolicy(Qt::NoFocus);
		previewToggleBtn->setFixedSize(22, 22);
		previewToggleBtn->setCursor(Qt::PointingHandCursor);
		previewToggleBtn->setToolTip(tr("Preview or stop the selected sound (Space)"));
		previewToggleBtn->setAccessibleName(tr("Preview selected sound"));
		previewLayout->addWidget(previewToggleBtn);

		auto* previewNameLabel = new QLabel(tr("Select a sound to preview"), previewBar);
		previewNameLabel->setFont(theme::tabularMonoFont(theme::FontSizeMicro, false));
		previewNameLabel->setStyleSheet(QStringLiteral(
			"color: %1; background: transparent; border: none;")
			.arg(theme::cssColor(theme::textSecondary())));
		previewNameLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
		previewLayout->addWidget(previewNameLabel, 1);

		auto* previewVolSlider = new QSlider(Qt::Horizontal, previewBar);
		previewVolSlider->setObjectName(QStringLiteral("browserPreviewVolumeSlider"));
		previewVolSlider->setRange(0, 100);
		previewVolSlider->setValue(static_cast<int>(g_previewVolume.load(std::memory_order_relaxed) * 100.0f));
		previewVolSlider->setFixedWidth(56);
		previewVolSlider->setToolTip(tr("Preview volume"));
		previewVolSlider->setAccessibleName(tr("Preview volume"));
		previewLayout->addWidget(previewVolSlider);

		connect(previewVolSlider, &QSlider::valueChanged, this, [previewVolSlider](int value) {
			g_previewVolume.store(static_cast<float>(value) / 100.0f, std::memory_order_relaxed);
			previewVolSlider->setToolTip(tr("Preview volume: %1%").arg(value));
		});

		auto activeTree = [this]() -> FileBrowserTreeWidget* {
			return m_searchTreeWidget->isVisible() ? m_searchTreeWidget : m_fileBrowserTreeWidget;
		};
		auto setPreviewButtonPlaying = [previewToggleBtn](bool playing) {
			const QSignalBlocker blocker(previewToggleBtn);
			previewToggleBtn->setChecked(playing);
			previewToggleBtn->setIcon(embed::getIconPixmap(playing ? "stop" : "play"));
		};
		auto updatePreviewLabel = [previewNameLabel, previewToggleBtn, activeTree, setPreviewButtonPlaying](
			QTreeWidgetItem* current) {
			auto* file = dynamic_cast<FileItem*>(current);
			if (file)
			{
				const QFontMetrics fm(previewNameLabel->font());
				previewNameLabel->setText(fm.elidedText(file->text(0), Qt::ElideMiddle,
					std::max(80, previewNameLabel->width())));
				previewNameLabel->setToolTip(file->fullName());
				previewToggleBtn->setEnabled(true);
				setPreviewButtonPlaying(activeTree()->isPreviewPlaying());
			}
			else
			{
				previewNameLabel->setText(tr("Select a sound to preview"));
				previewNameLabel->setToolTip(QString());
				setPreviewButtonPlaying(false);
				previewToggleBtn->setEnabled(false);
			}
		};
		previewToggleBtn->setEnabled(false);

		connect(m_fileBrowserTreeWidget, &QTreeWidget::currentItemChanged, this,
			[updatePreviewLabel](QTreeWidgetItem* current, QTreeWidgetItem*) {
				updatePreviewLabel(current);
			});
		connect(m_searchTreeWidget, &QTreeWidget::currentItemChanged, this,
			[updatePreviewLabel](QTreeWidgetItem* current, QTreeWidgetItem*) {
				updatePreviewLabel(current);
			});

		auto onPreviewStateChanged = [activeTree, setPreviewButtonPlaying](
			FileBrowserTreeWidget* source, bool playing) {
			if (source == activeTree())
			{
				setPreviewButtonPlaying(playing);
			}
		};
		connect(m_fileBrowserTreeWidget, &FileBrowserTreeWidget::previewStateChanged, this,
			[this, onPreviewStateChanged](bool playing) {
				onPreviewStateChanged(m_fileBrowserTreeWidget, playing);
			});
		connect(m_searchTreeWidget, &FileBrowserTreeWidget::previewStateChanged, this,
			[this, onPreviewStateChanged](bool playing) {
				onPreviewStateChanged(m_searchTreeWidget, playing);
			});

		connect(previewToggleBtn, &QToolButton::clicked, this,
			[activeTree, setPreviewButtonPlaying](bool checked) {
				FileBrowserTreeWidget* tree = activeTree();
				auto* file = tree ? dynamic_cast<FileItem*>(tree->currentItem()) : nullptr;
				if (!file)
				{
					setPreviewButtonPlaying(false);
					return;
				}
				if (checked)
				{
					tree->previewFileItem(file);
				}
				else
				{
					tree->stopPreview();
				}
				setPreviewButtonPlaying(tree->isPreviewPlaying());
			});

		addContentWidget(previewBar);
	}

	// Subtle discoverability hint
	auto* hintLabel = new QLabel(
		m_libraryCategory == LibraryCategory::Projects
			? tr("Double-click to open project")
			: tr("Click to preview · Drag to track · Double-click to add"),
		contentParent());
	hintLabel->setObjectName(QStringLiteral("browserFooterHint"));
	QFont hintFont = hintLabel->font();
	hintFont.setPixelSize(theme::FontSizeMicro + 1);
	hintLabel->setFont(hintFont);
	hintLabel->setStyleSheet(QStringLiteral("color: %1; padding: 2px 4px;")
		.arg(theme::cssColor(theme::textSecondary())));
	hintLabel->setWordWrap(true);
	hintLabel->setAlignment(Qt::AlignCenter);
	addContentWidget(hintLabel);

	// Whenever the FileBrowser has focus, Ctrl+F should direct focus to its filter box.
	auto filterFocusShortcut = new QShortcut(QKeySequence(QKeySequence::Find), this, SLOT(giveFocusToFilter()));
	filterFocusShortcut->setContext(Qt::WidgetWithChildrenShortcut);

	if (m_type == Type::Favorites)
	{
		connect(ConfigManager::inst(), &ConfigManager::favoritesChanged, this, [this] {
			m_directories = ConfigManager::inst()->favoriteItems().join("*");
			reloadTree();
		});
	}

	if (m_libraryCategory.has_value())
	{
		connect(&WorkstationPaths::instance(), &WorkstationPaths::pathsChanged, this,
			[this](LibraryCategory changed) {
				if (changed == *m_libraryCategory) { reloadTree(); }
			});
	}

	reloadTree();
	show();
}

void FileBrowser::addContentCheckBox()
{
	auto* searchRow = contentParent()->findChild<QWidget*>(QStringLiteral("browserSearchRow"));
	auto* searchLayout = searchRow ? qobject_cast<QHBoxLayout*>(searchRow->layout()) : nullptr;

	auto* filterBtn = new QToolButton(searchRow ? searchRow : contentParent());
	filterBtn->setObjectName(QStringLiteral("browserFilterButton"));
	filterBtn->setIcon(embed::getIconPixmap("configure"));
	filterBtn->setPopupMode(QToolButton::InstantPopup);
	filterBtn->setCursor(Qt::PointingHandCursor);
	filterBtn->setFixedSize(theme::ControlHeightCompact + 2, theme::ControlHeightCompact + 2);
	filterBtn->setToolTip(tr("Filter library sources (user, factory, hidden)"));
	filterBtn->setAccessibleName(tr("Filter library sources"));
	filterBtn->setStyleSheet(QStringLiteral(
		"QToolButton#browserFilterButton {"
		"  background: %1;"
		"  border: 1px solid %2;"
		"  border-radius: 3px;"
		"  padding: 2px;"
		"}"
		"QToolButton#browserFilterButton:hover {"
		"  background: %3;"
		"  border-color: %4;"
		"}"
		"QToolButton#browserFilterButton:focus {"
		"  border-color: %5;"
		"}"
		"QToolButton#browserFilterButton::menu-indicator { image: none; }")
		.arg(theme::cssColor(theme::recessedBg()),
			theme::cssColor(theme::hairline()),
			theme::cssColor(theme::surfaceBg()),
			theme::cssColor(theme::hairlineBright()),
			theme::cssColor(theme::semanticColor(theme::SemanticState::Focus))));

	auto* filterMenu = new QMenu(filterBtn);
	auto addCheckBox = [this, filterMenu](const QString& text, Qt::CheckState state,
		const QString& tooltip) {
		auto* box = new QCheckBox(text, filterMenu);
		box->setCheckState(state);
		box->setToolTip(tooltip);
		box->setAccessibleName(text);
		box->setStyleSheet(QStringLiteral("QCheckBox { padding: 4px 8px; }"));
#if (QT_VERSION >= QT_VERSION_CHECK(6, 7, 0))
		connect(box, &QCheckBox::checkStateChanged, this, &FileBrowser::reloadTree);
#else
		connect(box, &QCheckBox::stateChanged, this, &FileBrowser::reloadTree);
#endif
		auto* wa = new QWidgetAction(filterMenu);
		wa->setDefaultWidget(box);
		filterMenu->addAction(wa);
		return box;
	};

	if (!m_userDir.isEmpty())
	{
		m_showUserContent = addCheckBox(tr("User content"), Qt::Checked,
			tr("Show user library folders"));
	}
	if (!m_factoryDir.isEmpty())
	{
		m_showFactoryContent = addCheckBox(tr("Factory content"), Qt::Checked,
			tr("Show bundled factory content"));
	}
	m_showHiddenContent = addCheckBox(tr("Hidden content"), Qt::Unchecked,
		tr("Include hidden files and folders"));

	filterBtn->setMenu(filterMenu);
	if (searchLayout)
	{
		searchLayout->addWidget(filterBtn);
	}
	else
	{
		addContentWidget(filterBtn);
	}
}

QTreeWidgetItem* FileBrowser::createPathItem(const QFileInfo& info,
	const QString& directoryPath, bool populate)
{
	if (info.isDir())
	{
		auto* dir = new Directory(info.fileName(), directoryPath, m_filter);
		if (populate) { dir->update(); }
		return dir;
	}
	if (info.isFile()) { return new FileItem(info.fileName(), info.path()); }
	return nullptr;
}

void FileBrowser::saveDirectoriesStates()
{	
	m_savedExpandedDirs = m_fileBrowserTreeWidget->expandedDirs();
	for (int i = 0; i < m_fileBrowserTreeWidget->topLevelItemCount(); ++i)
	{
		const QTreeWidgetItem* item = m_fileBrowserTreeWidget->topLevelItem(i);
		if (item->type() != TypeGroupItem)
		{
			continue;
		}
		const QString kind = item->data(0, GroupKindRole).toString();
		if (kind == QStringLiteral("user"))
		{
			m_userGroupExpanded = item->isExpanded();
		}
		else if (kind == QStringLiteral("factory"))
		{
			m_factoryGroupExpanded = item->isExpanded();
		}
	}
}
	
QStringList FileBrowser::activeSearchRoots(bool includeAdditional) const
{
	QStringList roots = m_directories.isEmpty()
		? QStringList{} : m_directories.split('*');
	const bool showUser = !m_showUserContent || m_showUserContent->isChecked();
	const bool showFactory = !m_showFactoryContent || m_showFactoryContent->isChecked();
	if (!showUser) { roots.removeAll(m_userDir); }
	if (!showFactory) { roots.removeAll(m_factoryDir); }
	if (includeAdditional && showUser && m_libraryCategory.has_value())
	{
		roots << WorkstationPaths::instance().additionalPaths(*m_libraryCategory);
	}
	return roots;
}

void FileBrowser::onSearch(const QString& filter)
{
	if (filter.isEmpty())
	{
		m_searchTreeWidget->hide();
		m_fileBrowserTreeWidget->show();
		return;
	}

	const auto directories = WorkstationPaths::deduplicatePaths(activeSearchRoots(true));
	if (directories.isEmpty())
	{
		m_searchTreeWidget->clear();
		m_searchTreeWidget->show();
		m_fileBrowserTreeWidget->hide();
		return;
	}

	auto directoryFilters = QDir::AllEntries | QDir::NoDotAndDotDot;
	if (m_showHiddenContent && m_showHiddenContent->isChecked()) { directoryFilters |= QDir::Hidden; }

	const auto searchTask = FileSearchJob::Task{.filter = filter,
		.paths = directories,
		.extensions = FileItem::defaultFilters().split(" "),
		.dirFilters = directoryFilters};

	m_searchTreeWidget->clear();
	m_searchTreeWidget->show();
	m_fileBrowserTreeWidget->hide();
	m_searchJob.search(searchTask);
}

void FileBrowser::onSearchMatch(const QString& path)
{
	const auto fileInfo = QFileInfo{path};
	if (auto* item = createPathItem(fileInfo, fileInfo.dir().path(), false))
	{
		m_searchTreeWidget->addTopLevelItem(item);
	}
}

void FileBrowser::onSearchStarted()
{
	m_searchIndicator->setRange(0, 0);
	m_searchIndicator->show();
}

void FileBrowser::onSearchFinished()
{
	m_searchIndicator->setRange(0, 1);
	m_searchIndicator->hide();
}

void FileBrowser::reloadTree()
{
	if (m_filterEdit->text().isEmpty())
	{
		saveDirectoriesStates();	
	}

	m_fileBrowserTreeWidget->clear();

	auto paths = activeSearchRoots(false);

	switch (m_type)
	{
	case Type::Favorites:
		for (auto& path : paths)
		{
			while (path.endsWith('/') || path.endsWith('\\') || path.endsWith("."))
			{
				path.chop(1);
			}

			auto info = QFileInfo{PathUtil::toAbsolute(path)};
			if (auto* item = createPathItem(info, info.absolutePath(), true))
			{
				m_fileBrowserTreeWidget->addTopLevelItem(item);
			}
		}
		break;
	case Type::Normal:
	{
		const auto addExtraRoot = [&](QTreeWidgetItem* parent,
			const QString& extraPath)
		{
			const QFileInfo fi(extraPath);
			const QString label = fi.fileName().isEmpty()
				? extraPath : fi.fileName();
			const bool available = fi.exists() && fi.isDir();
			auto* rootDir = new Directory(label + (available ? QString() : tr(" (missing)")),
				fi.absolutePath(), m_filter);
			rootDir->setData(0, Qt::UserRole, extraPath);
			rootDir->setToolTip(0, available
				? tr("%1 (Custom library folder — right-click to remove)").arg(extraPath)
				: tr("%1 (Unavailable folder — right-click to remove)").arg(extraPath));
			if (available) { rootDir->update(); }
			if (parent != nullptr)
			{
				parent->addChild(rootDir);
			}
			else
			{
				m_fileBrowserTreeWidget->addTopLevelItem(rootDir);
			}
		};

		const bool showUser = !m_showUserContent || m_showUserContent->isChecked();
		const bool showFactory = !m_showFactoryContent || m_showFactoryContent->isChecked();
		const auto addExtraRoots = [&](QTreeWidgetItem* parent) {
			if (!m_libraryCategory.has_value()) { return; }
			for (const QString& extraPath :
				WorkstationPaths::instance().additionalPaths(*m_libraryCategory))
			{
				addExtraRoot(parent, extraPath);
			}
		};

		if (!m_userDir.isEmpty() && !m_factoryDir.isEmpty())
		{
			const auto makeGroup = [&](const QString& label, const QString& kind,
				const QPixmap& icon, bool expanded)
			{
				auto* group = new QTreeWidgetItem(m_fileBrowserTreeWidget,
					QStringList{label}, TypeGroupItem);
				group->setIcon(0, icon);
				group->setData(0, GroupKindRole, kind);
				group->setChildIndicatorPolicy(QTreeWidgetItem::ShowIndicator);
				group->setExpanded(expanded);
				return group;
			};

			QTreeWidgetItem* userGroup = showUser
				? makeGroup(tr("User %1").arg(title()),
					QStringLiteral("user"), embed::getIconPixmap("folder"),
					m_userGroupExpanded)
				: nullptr;
			QTreeWidgetItem* factoryGroup = showFactory
				? makeGroup(tr("Factory %1").arg(title()),
					QStringLiteral("factory"), embed::getIconPixmap("factory_files"),
					m_factoryGroupExpanded)
				: nullptr;

			const QString factoryPath = QDir::cleanPath(m_factoryDir);
			for (const auto& path : paths)
			{
				QTreeWidgetItem* target = (QDir::cleanPath(path) == factoryPath)
					? factoryGroup : userGroup;
				if (target == nullptr)
				{
					target = factoryGroup != nullptr ? factoryGroup : userGroup;
				}
				if (target != nullptr)
				{
					addItems(path, target);
				}
			}

			if (showUser) { addExtraRoots(userGroup); }
			if (userGroup != nullptr) { sortContainerChildren(userGroup); }
			if (factoryGroup != nullptr) { sortContainerChildren(factoryGroup); }
		}
		else
		{
			for (const auto& path : paths)
			{
				addItems(path);
			}
			if (showUser) { addExtraRoots(nullptr); }
			sortTopLevelItems(m_fileBrowserTreeWidget);
		}
		break;
	}
	}

	if (m_filterEdit->text().isEmpty())
	{
		expandItems(m_savedExpandedDirs);
	}
	else
	{
		onSearch(m_filterEdit->text());
	}
}



void FileBrowser::expandItems(const QList<QString>& expandedDirs, QTreeWidgetItem* item)
{
	if (expandedDirs.isEmpty()) { return; }

	int numChildren = item ? item->childCount() : m_fileBrowserTreeWidget->topLevelItemCount();
	for (int i = 0; i < numChildren; ++i)
	{
		auto it = item ? item->child(i) : m_fileBrowserTreeWidget->topLevelItem(i);
		if (auto d = dynamic_cast<Directory*>(it))
		{
			d->setExpanded(expandedDirs.contains(d->fullName()));
		}
		if (it->childCount() > 0)
		{
			expandItems(expandedDirs, it);
		}
		it->setHidden(false);		
	}
}



void FileBrowser::addLibraryFolder()
{
	if (!m_libraryCategory.has_value()) { return; }
	const QString startDir = !m_userDir.isEmpty() ? m_userDir : QDir::homePath();
	const QStringList chosen = MultiFolderDialog::getDirectories(
		this,
		tr("Add %1 Library Folders").arg(WorkstationPaths::categoryLabel(*m_libraryCategory)),
		startDir);
	if (!chosen.isEmpty())
	{
		WorkstationPaths::instance().addAdditionalPaths(*m_libraryCategory, chosen);
	}
}

void FileBrowser::giveFocusToFilter()
{
	if (!m_filterEdit->hasFocus())
	{
		// give focus to filter text box and highlight its text for quick editing if not previously focused
		m_filterEdit->setFocus();
		m_filterEdit->selectAll();
	}
}



void FileBrowser::addItems(const QString & path, QTreeWidgetItem* parent )
{
	const auto appendChild = [&](QTreeWidgetItem* item) {
		if (parent) { parent->addChild(item); }
		else { m_fileBrowserTreeWidget->addTopLevelItem(item); }
	};
	const auto insertChild = [&](int index, QTreeWidgetItem* item) {
		if (parent) { parent->insertChild(index, item); }
		else { m_fileBrowserTreeWidget->insertTopLevelItem(index, item); }
	};
	const auto childCount = [&]() {
		return parent ? parent->childCount() : m_fileBrowserTreeWidget->topLevelItemCount();
	};
	const auto childAt = [&](int index) {
		return parent ? parent->child(index) : m_fileBrowserTreeWidget->topLevelItem(index);
	};

	// try to add all directories from file system alphabetically into the tree
	QDir cdir(path);
	if (!cdir.isReadable()) { return; }
	QFileInfoList entries = cdir.entryInfoList(
		m_filter.split(' '), dirFilters(), sortFlags());
	for (const auto& entry : entries)
	{
		QString fileName = entry.fileName();
		if (entry.isHidden() && m_showHiddenContent && !m_showHiddenContent->isChecked()) continue;
		if (entry.isDir())
		{
			// Merge dir's together
			bool orphan = true;
			for (int i = 0; i < childCount(); ++i)
			{
				auto d = dynamic_cast<Directory*>(childAt(i));
				const QString existingName = childAt(i)->text(0);
				if (d == nullptr || compareItemNames(fileName, existingName) < 0)
				{
					// insert before item, we're done
					auto dd = new Directory(fileName, path, m_filter);
					insertChild(i, dd);
					dd->update(); // add files to the directory
					orphan = false;
					break;
				}
				else if (fileName == existingName)
				{
					// imagine we have subdirs named "TripleOscillator/xyz" in
					// two directories from m_directories
					// then only add one tree widget for both
					// so we don't add a new Directory - we just
					// add the path to the current directory
					d->addDirectory(path);
					d->update();
					orphan = false;
					break;
				}
			}
			if (orphan)
			{
				// it has not yet been added yet, so it's (lexically)
				// larger than all other dirs => append it at the bottom
				auto d = new Directory(fileName, path, m_filter);
				d->update();
				appendChild(d);
			}
		}
		else if (entry.isFile())
		{
			// Remove an existing file with the same name before adding the new one.
			for (int i = 0; i < childCount(); ++i)
			{
				QTreeWidgetItem* existing = childAt(i);
				if (existing->type() == TypeFileItem && existing->text(0) == fileName)
				{
					delete existing;
					break;
				}
			}
			appendChild(new FileItem(fileName, path));
		}
	}
}


void FileBrowser::keyPressEvent(QKeyEvent * ke )
{
	switch( ke->key() ){
		case Qt::Key_F5:
			reloadTree();
			break;
		default:
			ke->ignore();
	}
}








FileBrowserTreeWidget::FileBrowserTreeWidget(QWidget * parent ) :
	QTreeWidget( parent ),
	m_mousePressed( false ),
	m_pressPos(),
	m_previewPlayHandle( nullptr ),
	m_previewPollTimer( new QTimer(this) )
{
	setHorizontalScrollBarPolicy(Qt::ScrollBarAsNeeded);
	setHorizontalScrollMode(ScrollPerPixel);
	header()->setStretchLastSection(false);
	header()->setSectionResizeMode(QHeaderView::ResizeToContents);

	setColumnCount( 1 );
	headerItem()->setHidden( true );
	setSortingEnabled( false );

	m_previewPollTimer->setInterval(100);
	connect(m_previewPollTimer, &QTimer::timeout, this, [this]() {
		bool shouldStop = false;
		{
			QMutexLocker previewLocker(&m_pphMutex);
			if (m_previewPlayHandle == nullptr)
			{
				m_previewPollTimer->stop();
				return;
			}
			if (auto* sph = dynamic_cast<SamplePlayHandle*>(m_previewPlayHandle))
			{
				shouldStop = sph->framesDone() >= sph->totalFrames();
			}
			else
			{
				shouldStop = m_previewPlayHandle->isFinished();
			}
		}
		if (shouldStop)
		{
			stopPreview();
		}
	});

	connect( this, SIGNAL(itemDoubleClicked(QTreeWidgetItem*,int)),
			SLOT(activateListItem(QTreeWidgetItem*,int)));
	connect( this, SIGNAL(itemCollapsed(QTreeWidgetItem*)),
				SLOT(updateDirectory(QTreeWidgetItem*)));
	connect( this, SIGNAL(itemExpanded(QTreeWidgetItem*)),
				SLOT(updateDirectory(QTreeWidgetItem*)));
}




QList<QString> FileBrowserTreeWidget::expandedDirs( QTreeWidgetItem * item ) const
{
	int numChildren = item ? item->childCount() : topLevelItemCount();
	QList<QString> dirs;
	for (int i = 0; i < numChildren; ++i)
	{
		QTreeWidgetItem * it  = item ? item->child(i) : topLevelItem(i);

		// Add expanded top level directories.
		if (it->isExpanded() && (it->type() == TypeDirectoryItem))
		{
			auto d = static_cast<Directory*>(it);
			dirs.append( d->fullName() );
		}

		// Add expanded child directories (recurse).
		if (it->childCount())
		{
			dirs.append( expandedDirs( it ) );
		}
	}
	return dirs;
}

void FileBrowserTreeWidget::scrollTo(const QModelIndex &index, ScrollHint hint)
{
	// Overide scrollTo to ensure the horizontal scrollbar stay in place
	int barPos = horizontalScrollBar()->value();
	QTreeWidget::scrollTo(index, hint);
	horizontalScrollBar()->setValue(barPos);
}

void FileBrowserTreeWidget::wheelEvent(QWheelEvent * event)
{
	// When shift is pressed, scroll horizontally instead of vertically
	if (event->modifiers() & Qt::ShiftModifier)
	{
		horizontalScrollBar()->setValue(
			horizontalScrollBar()->value() - event->angleDelta().y());
		event->accept();
	}
	else
	{
		QTreeWidget::wheelEvent(event);
	}
}

void FileBrowserTreeWidget::keyPressEvent(QKeyEvent * ke )
{
	// Shorter names for some commonly used properties of the event
	const auto key = ke->key();
	const bool vertical   = (key == Qt::Key_Up    || key == Qt::Key_Down);
	const bool horizontal = (key == Qt::Key_Left  || key == Qt::Key_Right);
	const bool insert     = (key == Qt::Key_Enter || key == Qt::Key_Return);
	const bool preview    = (key == Qt::Key_Space);

	// First of all, forward all keypresses
	QTreeWidget::keyPressEvent(ke);
	// Then, ignore all autorepeats (they would spam new tracks or previews)
	if (ke->isAutoRepeat()) { return; }
	// We should stop any running previews before we do anything new
	else if (vertical || horizontal || preview || insert) { stopPreview(); }

	// Try to get the currently selected item as a FileItem
	auto file = dynamic_cast<FileItem*>(currentItem());
	// If it's null (folder, etc.), there's nothing left for us to do
	if (file == nullptr) { return; }

	// When moving to a new sound, preview it. Skip presets, they can play forever
	if (vertical && file->type() == FileItem::FileType::Sample)
	{
		previewFileItem(file);
	}

	// When enter is pressed, add the selected item...
	if (insert)
	{
		// Target the currently active/visible editor by default (Song Editor or Pattern Editor).
		// Holding Ctrl explicitly targets the Pattern Editor.
		bool songEditor = (ke->modifiers() & Qt::ControlModifier)
			? false
			: targetSongEditorByDefault();
		// If shift is held, we send the item to a new sample track...
		bool sampleTrack = ke->modifiers() & Qt::ShiftModifier;
		// ...but only in the song editor. So, ctrl+shift enter does nothing
		if (sampleTrack && songEditor){ openInNewSampleTrack(file); }
		// Otherwise we send the item as a new instrument track
		else if (!sampleTrack){ openInNewInstrumentTrack(file, songEditor); }
	}

	// When space is pressed, start a preview of the selected item
	if (preview) { previewFileItem(file); }
}




void FileBrowserTreeWidget::keyReleaseEvent(QKeyEvent* ke)
{
	// Cancel previews when the space key is released
	if (ke->key() == Qt::Key_Space && !ke->isAutoRepeat()) { stopPreview(); }
}




void FileBrowserTreeWidget::hideEvent(QHideEvent* he)
{
	// Cancel previews when the user switches tabs or hides the sidebar
	stopPreview();
	QTreeWidget::hideEvent(he);
}




void FileBrowserTreeWidget::focusOutEvent(QFocusEvent* fe)
{
	// Cancel previews when the user clicks outside the browser
	stopPreview();
	QTreeWidget::focusOutEvent(fe);
}

void FileBrowserTreeWidget::contextMenuEvent(QContextMenuEvent* e)
{
#ifdef MXM_BUILD_APPLE
	QString fileManager = tr("Finder");
#elif defined(MXM_BUILD_WIN32)
	QString fileManager = tr("Explorer");
#else
	QString fileManager = tr("file manager");
#endif

	auto item = dynamic_cast<FileBrowserWidgetItem*>(itemAt(e->pos()));
	if (item == nullptr) { return; }

	auto contextMenu = QMenu{this};

	const auto fontMetrics = QFontMetrics{qApp->font()};
	const auto maxHeaderWidth = 50 * fontMetrics.averageCharWidth();
	const QString headerPath = (item->type() == TypeDirectoryItem && !item->data(0, Qt::UserRole).toString().isEmpty())
		? item->data(0, Qt::UserRole).toString()
		: item->fullName();
	const auto elidedPath = fontMetrics.elidedText(PathUtil::toShortestRelative(headerPath), Qt::TextElideMode::ElideMiddle, maxHeaderWidth);

	auto header = new QAction{elidedPath, &contextMenu};
	header->setDisabled(true);

	contextMenu.addAction(header);
	contextMenu.addSeparator();

	const auto addActionsGroup = [&](QString name, QList<QAction*> actions) -> void {
		if (actions.isEmpty()) { return; }

		auto* action = new QAction(name, &contextMenu);
		action->setDisabled(true);
		contextMenu.addAction(action);
		contextMenu.addActions(actions);
	};
	const auto addFavoriteAction = [&](const QString& fullName, const QString& path, bool folder) {
		const bool favorite = ConfigManager::inst()->isFavoriteItem(fullName);
		const QString label = folder
			? (favorite ? tr("Remove favorite folder") : tr("Add favorite folder"))
			: (favorite ? tr("Remove favorite file") : tr("Add favorite file"));
		contextMenu.addAction(QIcon(embed::getIconPixmap("star")), label, [path, favorite] {
			if (favorite) { ConfigManager::inst()->removeFavoriteItem(path); }
			else { ConfigManager::inst()->addFavoriteItem(path); }
		});
	};

	switch (item->type())
	{
	case TypeFileItem: {
		auto file = dynamic_cast<FileItem*>(item);

		contextMenu.addAction(QIcon(embed::getIconPixmap("folder")), tr("Show in %1").arg(fileManager),
			[file] { FileRevealer::reveal(file->fullName()); });

		const auto path = QFileInfo{file->fullName()}.absoluteFilePath();
		addFavoriteAction(file->fullName(), path, false);

		if (file->isTrack())
		{
			contextMenu.addAction(tr("Load on active instrument track"), [&] { sendToActiveInstrumentTrack(file); });
		}

		addActionsGroup(tr("Song Editor"), getContextActions(file, true, &contextMenu));
		addActionsGroup(tr("Pattern Editor"), getContextActions(file, false, &contextMenu));

		break;
	}
	case TypeDirectoryItem: {
		auto dir = dynamic_cast<Directory*>(item);
		const QString customRootPath = dir->data(0, Qt::UserRole).toString();
		const QString dirFullName = customRootPath.isEmpty() ? dir->fullName() : customRootPath;
		const auto path = QFileInfo{dirFullName}.absoluteFilePath();

		contextMenu.addAction(QIcon(embed::getIconPixmap("folder")), tr("Open in %1").arg(fileManager), [=] {
			FileRevealer::openDir(dirFullName);
		});

		addFavoriteAction(dirFullName, path, true);

		if (m_libraryCategory.has_value() && !customRootPath.isEmpty())
		{
			contextMenu.addSeparator();
			const LibraryCategory category = *m_libraryCategory;
			contextMenu.addAction(QIcon(embed::getIconPixmap("cancel")), tr("Remove folder from library"),
				[category, customRootPath] {
					WorkstationPaths::instance().removeAdditionalPath(category, customRootPath);
				});
		}
		break;
	}
	}

	// Only show the menu if it contains items
	if (!contextMenu.isEmpty()) { contextMenu.exec(e->globalPos()); }
}

void FileBrowserTreeWidget::openInSlicerT(FileItem* item, bool songEditor)
{
	auto* track = dynamic_cast<InstrumentTrack*>(
		Track::create(Track::Type::Instrument, trackContainerFor(songEditor)));

	track->loadInstrument("slicert");
	track->instrument()->loadFile(item->fullName());
}

QList<QAction*> FileBrowserTreeWidget::getContextActions(FileItem* file, bool songEditor, QObject* actionParent)
{
	QList<QAction*> result = QList<QAction*>();
	const auto type = file->type();
	const bool fileIsSample = type == FileItem::FileType::Sample;
	const bool fileCanBeInstrument = type == FileItem::FileType::Preset
		|| type == FileItem::FileType::Sample
		|| type == FileItem::FileType::SoundFont
		|| type == FileItem::FileType::Patch
		|| type == FileItem::FileType::VstPlugin;

	if (fileCanBeInstrument)
	{
		const auto instrumentAction = fileIsSample
			? tr("Open in Sampler (new track)")
			: tr("Add as new instrument track");
		const auto shortcutMod = songEditor ? "" : UI_CTRL_KEY + QString(" + ");

		auto* toInstrument = new QAction(instrumentAction + tr(" (%1Enter)").arg(shortcutMod), actionParent);
		connect(toInstrument, &QAction::triggered, [=, this] { openInNewInstrumentTrack(file, songEditor); });
		result.append(toInstrument);
	}

	if (songEditor && fileIsSample)
	{
		auto toSampleTrack = new QAction(tr("Add to new sample track (Shift + Enter)"), actionParent);
		connect(toSampleTrack, &QAction::triggered,
			[=, this]{ openInNewSampleTrack(file); });
		result.append(toSampleTrack);
	}

	if (fileIsSample && !PluginFactory::instance()->pluginInfo("slicert").isNull())
	{
		auto openInSlicer = new QAction(tr("Open in SlicerT (new track)"), actionParent);
		connect(openInSlicer, &QAction::triggered,
			[=, this]{ openInSlicerT(file, songEditor); });
		result.append(openInSlicer);
	}

	return result;
}




void FileBrowserTreeWidget::mousePressEvent(QMouseEvent * me )
{
	const auto pos = position(me);

	// Forward the event
	QTreeWidgetItem* i = itemAt(pos);
	QTreeWidget::mousePressEvent(me);
	// QTreeWidget handles right clicks for us, so we only care about left clicks
	if(me->button() != Qt::LeftButton) { return; }

	if (i)
	{
		m_pressPos = pos;
		m_mousePressed = true;
	}

	auto f = dynamic_cast<FileItem*>(i);
	if(f != nullptr) { previewFileItem(f); }
}




void FileBrowserTreeWidget::previewFileItem(FileItem* file)
{	// TODO: We should do this work outside the event thread
	bool started = false;
	{
		// Lock the preview mutex
		QMutexLocker previewLocker(&m_pphMutex);
		// If something is already playing, stop it before we continue
		stopPreview();

		PlayHandle* newPPH = nullptr;
		const QString fileName = file->fullName();
		const QString ext = file->extension();

		// In special case of sample-files we do not care about
		// handling() rather than directly creating a SamplePlayHandle
		if (file->type() == FileItem::FileType::Sample)
		{
			TextFloat * tf = TextFloat::displayMessage(
				tr("Loading sample"),
				tr("Please wait, loading sample for preview..."),
				embed::getIconPixmap("sample_file", 24, 24), 0);
			// TODO: this can be removed once we do this outside the event thread
			qApp->processEvents(QEventLoop::ExcludeUserInputEvents);
			if (auto buffer = SampleBuffer::fromFile(fileName))
			{
				auto* sample = new mxm::Sample{std::move(buffer)};
				sample->setAmplification(g_previewVolume.load(std::memory_order_relaxed));
				auto s = new SamplePlayHandle(sample);
				s->setDoneMayReturnTrue(false);
				newPPH = s;
			}
			delete tf;
		}
		else if (
			(ext == "xiz" || ext == "sf2" || ext == "sf3" ||
			 ext == "gig" || ext == "pat")
			&& !getPluginFactory()->pluginSupportingExtension(ext).isNull())
		{
			const bool isPlugin = file->handling() == FileItem::FileHandling::LoadByPlugin;
			newPPH = new PresetPreviewPlayHandle(fileName, isPlugin);
		}
		else if (file->type() != FileItem::FileType::VstPlugin && file->isTrack())
		{
			DataFile dataFile(fileName);
			if (dataFile.validate(ext))
			{
				const bool isPlugin = file->handling() == FileItem::FileHandling::LoadByPlugin;
				newPPH = new PresetPreviewPlayHandle(fileName, isPlugin, &dataFile);
			}
			else
			{
				QMessageBox::warning(0, tr ("Error"),
					tr("%1 does not appear to be a valid %2 file")
					.arg(fileName, ext),
					QMessageBox::Ok, QMessageBox::NoButton);
			}
		}

		if (newPPH != nullptr)
		{
			if (Engine::audioEngine()->addPlayHandle(newPPH))
			{
				m_previewPlayHandle = newPPH;
				m_previewPollTimer->start();
				started = true;
			}
			else
			{
				m_previewPlayHandle = nullptr;
			}
		}
	}
	if (started)
	{
		emit previewStateChanged(true);
	}
}




void FileBrowserTreeWidget::stopPreview()
{
	bool stopped = false;
	{
		QMutexLocker previewLocker(&m_pphMutex);
		m_previewPollTimer->stop();
		if (m_previewPlayHandle != nullptr)
		{
			Engine::audioEngine()->removePlayHandle(m_previewPlayHandle);
			m_previewPlayHandle = nullptr;
			stopped = true;
		}
	}
	if (stopped)
	{
		emit previewStateChanged(false);
	}
}




bool FileBrowserTreeWidget::isPreviewPlaying() const
{
	QMutexLocker previewLocker(&m_pphMutex);
	return m_previewPlayHandle != nullptr;
}




void FileBrowserTreeWidget::mouseMoveEvent( QMouseEvent * me )
{
	if (m_mousePressed && (m_pressPos - position(me)).manhattanLength() > QApplication::startDragDistance())
	{
		// make sure any playback is stopped
		mouseReleaseEvent( nullptr );

		auto f = dynamic_cast<FileItem*>(itemAt(m_pressPos));
		if (f != nullptr && f->type() != FileItem::FileType::Unknown)
		{
			const auto& info = kFileDragInfo[static_cast<int>(f->type())];
			const bool pluginPreset = f->type() == FileItem::FileType::Preset
				&& f->handling() != FileItem::FileHandling::LoadAsPreset;
			new StringPairDrag(pluginPreset ? "pluginpresetfile" : info.mimeType,
				f->fullName(), embed::getIconPixmap(info.iconName), this);
		}
	}
}




void FileBrowserTreeWidget::mouseReleaseEvent(QMouseEvent * me )
{
	m_mousePressed = false;

	// If a preview is running, we may need to stop it. Otherwise, we're done
	QMutexLocker previewLocker(&m_pphMutex);
	if (m_previewPlayHandle == nullptr) { return; }

	// Only sample previews may continue after mouse up. Is this a sample preview?
	bool isSample = m_previewPlayHandle->type() == PlayHandle::Type::SamplePlayHandle;
	// Even sample previews should only continue if the user wants them to. Do they?
	bool shouldContinue = ConfigManager::inst()->value("ui", "letpreviewsfinish").toInt();
	// If both are true the preview may continue, otherwise we stop it
	if (!(isSample && shouldContinue)) { stopPreview(); }
}




void FileBrowserTreeWidget::handleFile(FileItem * f, InstrumentTrack * it)
{
	Engine::audioEngine()->requestChangeInModel();
	switch( f->handling() )
	{
		case FileItem::FileHandling::LoadAsProject:
			if( getGUI()->mainWindow()->mayChangeProject(true) )
			{
				if (auto* controller = getGUI()->mainWindow()->sessionController())
				{
					const QString path = f->fullName();
					if (path.endsWith(QStringLiteral(".mxmp"), Qt::CaseInsensitive))
					{
						controller->requestOpenPackage(path);
					}
					else
					{
						controller->requestOpenFile(path);
					}
				}
			}
			break;

		case FileItem::FileHandling::LoadByPlugin:
		{
			const QString e = f->extension();
			Instrument * i = it->instrument();
			if( i == nullptr ||
				!i->descriptor()->supportsFileType( e ) )
			{
				PluginFactory::PluginInfoAndKey piakn =
					getPluginFactory()->pluginSupportingExtension(e);
				i = it->loadInstrument(piakn.info.name(), &piakn.key);
			}
			i->loadFile( f->fullName() );
			break;
		}

		case FileItem::FileHandling::LoadAsPreset: {
			DataFile dataFile(f->fullName());
			it->replaceInstrument(dataFile);
			break;
		}
		case FileItem::FileHandling::ImportAsProject:
			ImportFilter::import( f->fullName(),
							Engine::getSong() );
			break;

		case FileItem::FileHandling::NotSupported:
		default:
			break;
	}
	Engine::audioEngine()->doneChangeInModel();
}




void FileBrowserTreeWidget::activateListItem(QTreeWidgetItem * item,
								int column )
{
	auto f = dynamic_cast<FileItem*>(item);
	if( f == nullptr )
	{
		return;
	}

	if( f->handling() == FileItem::FileHandling::LoadAsProject ||
		f->handling() == FileItem::FileHandling::ImportAsProject )
	{
		handleFile( f, nullptr );
	}
	else if( f->handling() != FileItem::FileHandling::NotSupported )
	{
		auto it = dynamic_cast<InstrumentTrack*>(
			Track::create(Track::Type::Instrument, trackContainerFor(targetSongEditorByDefault())));
		handleFile( f, it );
	}
}




void FileBrowserTreeWidget::openInNewInstrumentTrack(TrackContainer* tc, FileItem* item)
{
	if(item->isTrack())
	{
		auto it = dynamic_cast<InstrumentTrack*>(Track::create(Track::Type::Instrument, tc));
		handleFile(item, it);
	}
}




void FileBrowserTreeWidget::openInNewInstrumentTrack(FileItem* item, bool songEditor)
{
	openInNewInstrumentTrack(trackContainerFor(songEditor), item);
}




bool FileBrowserTreeWidget::openInNewSampleTrack(FileItem* item)
{
	// Can't add non-samples to a sample track
	if (item->type() != FileItem::FileType::Sample) { return false; }

	// Create a new sample track for this sample
	auto sampleTrack = static_cast<SampleTrack*>(Track::create(Track::Type::Sample, Engine::getSong()));

	// Add the sample clip to the track
	Engine::audioEngine()->requestChangeInModel();
	SampleClip* clip = static_cast<SampleClip*>(sampleTrack->createClip(0));
	clip->setSampleFile(item->fullName());
	Engine::audioEngine()->doneChangeInModel();
	return true;
}



void FileBrowserTreeWidget::sendToActiveInstrumentTrack( FileItem* item )
{
	// get all windows opened in the workspace
	QList<QMdiSubWindow*> pl =
			getGUI()->mainWindow()->workspace()->
				subWindowList( QMdiArea::StackingOrder );
	QListIterator<QMdiSubWindow *> w( pl );
	w.toBack();
	// now we travel through the window-list until we find an
	// instrument-track
	while( w.hasPrevious() )
	{
		auto itw = dynamic_cast<InstrumentTrackWindow*>(w.previous()->widget());
		if( itw != nullptr && itw->isHidden() == false )
		{
			handleFile( item, itw->model() );
			break;
		}
	}
}




void FileBrowserTreeWidget::updateDirectory(QTreeWidgetItem * item )
{
	auto dir = dynamic_cast<Directory*>(item);
	if( dir != nullptr )
	{
		dir->update();
	}
}

FileBrowserWidgetItem::FileBrowserWidgetItem(const QStringList& strings, int type, QTreeWidget* parent)
	: QTreeWidgetItem(parent, strings, type)
{
}

Directory::Directory(const QString& filename, const QString& path, const QString& filter)
	: FileBrowserWidgetItem(QStringList{filename}, TypeDirectoryItem)
	, m_directories(path)
	, m_filter(filter)
{
	setIcon(0, !QDir{fullName()}.isReadable() ? m_folderLockedPixmap : m_folderPixmap);
	setChildIndicatorPolicy( QTreeWidgetItem::ShowIndicator );
}

void Directory::update()
{
	if( !isExpanded() )
	{
		setIcon(0, m_folderPixmap);
		return;
	}

	setIcon(0, m_folderOpenedPixmap);
	if (!childCount())
	{
		// For all paths leading here, add their items.
		for (const auto& directory : m_directories)
		{
			addItems(fullName(directory));
		}
	}
}




bool Directory::addItems(const QString& path)
{
	QDir thisDir(path);
	if (!thisDir.isReadable()) { return false; }

	treeWidget()->setUpdatesEnabled(false);

	QFileInfoList entries
		= thisDir.entryInfoList(m_filter.split(' '), FileBrowser::dirFilters(), FileBrowser::sortFlags());
	for (const auto& entry : entries)
	{
		QString fileName = entry.fileName();
		if (entry.isDir())
		{
			auto dir = new Directory(fileName, path, m_filter);
			addChild(dir);
		}
		else if (entry.isFile())
		{
			auto fileItem = new FileItem(fileName, path);
			addChild(fileItem);
		}
	}
	
	treeWidget()->setUpdatesEnabled(true);
	
	// return true if we added any child items
	return childCount() > 0;
}

FileItem::FileItem(QTreeWidget* parent, const QString& name, const QString& path)
	: FileBrowserWidgetItem(QStringList{name}, TypeFileItem, parent)
	, m_path(path)
{
	determineFileType();
	initPixmaps();
}

FileItem::FileItem(const QString& name, const QString& path)
	: FileItem(nullptr, name, path)
{
}




void FileItem::initPixmaps()
{
	static const std::array<QPixmap, 8> kPixmaps = {
		embed::getIconPixmap("project_file", 16, 16),
		embed::getIconPixmap("preset_file", 16, 16),
		embed::getIconPixmap("sample_file", 16, 16),
		embed::getIconPixmap("soundfont_file", 16, 16),
		embed::getIconPixmap("sample_file", 16, 16),
		embed::getIconPixmap("midi_file", 16, 16),
		embed::getIconPixmap("vst_plugin_file", 16, 16),
		embed::getIconPixmap("unknown_file"),
	};
	setIcon(0, kPixmaps[static_cast<std::size_t>(m_type)]);
}




void FileItem::determineFileType()
{
	m_handling = FileHandling::NotSupported;

	const QString ext = extension();
	const auto isExt = [&ext](std::initializer_list<const char*> candidates) {
		return std::any_of(candidates.begin(), candidates.end(),
			[&ext](const char* candidate) { return ext == candidate; });
	};
	const auto classify = [this](FileType type, FileHandling handling) {
		m_type = type;
		m_handling = handling;
	};
	if (isExt({"mmp", "mpt", "mmpz"}))
	{
		classify(FileType::Project, FileHandling::LoadAsProject);
	}
	else if (isExt({"xpf", "xml"})) { classify(FileType::Preset, FileHandling::LoadAsPreset); }
	else if (ext == "xiz" && !getPluginFactory()->pluginSupportingExtension(ext).isNull())
	{
		classify(FileType::Preset, FileHandling::LoadByPlugin);
	}
	else if (isExt({"sf2", "sf3"})) { classify(FileType::SoundFont, FileHandling::NotSupported); }
	else if (ext == "pat") { classify(FileType::Patch, FileHandling::NotSupported); }
	else if (isExt({"mid", "midi", "rmi"})) { classify(FileType::Midi, FileHandling::ImportAsProject); }
#ifdef MXM_HAVE_VST
	else if (
#	if defined(MXM_BUILD_LINUX)
		ext == "so" ||
#	endif
#	if defined(MXM_HAVE_VST_32) || defined(MXM_HAVE_VST_64)
		ext == "dll" ||
#	endif
		false) { classify(FileType::VstPlugin, FileHandling::LoadByPlugin); }
#endif
	else if (ext == "lv2") { classify(FileType::Preset, FileHandling::LoadByPlugin); }
	else { classify(FileType::Unknown, FileHandling::NotSupported); }

	if (m_handling == FileHandling::NotSupported && !ext.isEmpty()
		&& !getPluginFactory()->pluginSupportingExtension(ext).isNull())
	{
		m_handling = FileHandling::LoadByPlugin;
		// classify as sample if not classified by anything yet but can
		// be handled by a certain plugin
		if (m_type == FileType::Unknown) { m_type = FileType::Sample; }
	}
}




QString FileItem::extension()
{
	return extension( fullName() );
}




QString FileItem::extension(const QString & file )
{
	return QFileInfo( file ).suffix().toLower();
}

QString FileItem::defaultFilters()
{
	const auto projectFilters = QStringList{"*.mmp", "*.mpt", "*.mmpz"};
	const auto presetFilters = QStringList{"*.xpf", "*.xml", "*.xiz", "*.lv2"};
	const auto soundFontFilters = QStringList{"*.sf2", "*.sf3"};
	const auto patchFilters = QStringList{"*.pat"};
	const auto midiFilters = QStringList{"*.mid", "*.midi", "*.rmi"};
	
	auto vstPluginFilters = QStringList{"*.dll"};
#ifdef MXM_BUILD_LINUX
	vstPluginFilters.append("*.so");
#endif

	auto audioFilters
		= QStringList{"*.wav", "*.ogg", "*.ds", "*.flac", "*.spx", "*.voc", "*.aif", "*.aiff", "*.au", "*.raw"};
#ifdef MXM_HAVE_SNDFILE_MP3
	audioFilters.append("*.mp3");
#endif

	const auto extensions = projectFilters + presetFilters + soundFontFilters + patchFilters + midiFilters
		+ vstPluginFilters + audioFilters;

	return extensions.join(" ");
}


} // namespace mxm::gui
