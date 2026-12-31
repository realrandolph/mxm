/*
 * PatternEditor.cpp - basic main-window for editing patterns
 *
 * Copyright (c) 2004-2008 Tobias Doerffel <tobydox/at/users.sourceforge.net>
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

#include "PatternEditor.h"

#include <QAction>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QToolButton>
#include <QVBoxLayout>

#include "ClipView.h"
#include "ComboBox.h"
#include "DataFile.h"
#include "embed.h"
#include "GuiApplication.h"
#include "MainWindow.h"
#include "PatternStore.h"
#include "PatternTrack.h"
#include "SideBar.h"
#include "Song.h"
#include "StringPairDrag.h"
#include "TimeLineWidget.h"
#include "TrackView.h"
#include "UiTheme.h"

#include "MidiClip.h"


namespace mxm::gui
{

namespace
{

void openSideBarTab(MainWindow* mainWindow, const QString& tabLabel)
{
	if (!mainWindow) { return; }
	auto* sideBar = mainWindow->findChild<SideBar*>();
	if (!sideBar) { return; }
	const auto buttons = sideBar->findChildren<QToolButton*>(QString(), Qt::FindDirectChildrenOnly);
	for (QToolButton* btn : buttons)
	{
		if (btn && (btn->accessibleName() == tabLabel || btn->text() == tabLabel))
		{
			if (!btn->isChecked())
			{
				btn->click();
			}
			return;
		}
	}
}

QPushButton* makeInlineAddButton(const QString& text, const QString& tooltip, const QString& accessibleName, QWidget* parent)
{
	auto* btn = new QPushButton(text, parent);
	btn->setCursor(Qt::PointingHandCursor);
	btn->setFixedHeight(theme::ControlHeightCompact);
	btn->setToolTip(tooltip);
	btn->setAccessibleName(accessibleName);
	btn->setStyleSheet(QStringLiteral(
		"QPushButton { background: %1; color: %2; border: 1px solid %3; border-radius: 3px;"
		" padding: 0 8px; font-size: 11px; }"
		"QPushButton:hover { background: %4; border-color: %5; color: %6; }"
		"QPushButton:focus { border-color: %7; }")
		.arg(theme::surfaceBg().name(),
			theme::textSecondary().name(),
			theme::hairline().name(),
			theme::hoverBg().name(),
			theme::neonCyan().name(),
			theme::textPrimary().name(),
			theme::semanticColor(theme::SemanticState::Focus).name()));
	return btn;
}

QPushButton* makeEmptyStateButton(const QString& text, const QString& tooltip, bool primary, QWidget* parent)
{
	auto* btn = new QPushButton(text, parent);
	btn->setCursor(Qt::PointingHandCursor);
	btn->setFixedHeight(30);
	btn->setToolTip(tooltip);
	btn->setAccessibleName(text);
	const QColor border = primary ? theme::neonCyan() : theme::hairlineBright();
	const QColor bg = primary ? theme::withAlpha(theme::neonCyan(), 36) : theme::surfaceBg();
	btn->setStyleSheet(QStringLiteral(
		"QPushButton { background: %1; color: %2; border: 1px solid %3; border-radius: 4px;"
		" padding: 0 14px; font-size: 12px; font-weight: %4; }"
		"QPushButton:hover { background: %5; border-color: %6; }"
		"QPushButton:focus { border-color: %7; }")
		.arg(bg.name(QColor::HexArgb),
			theme::textPrimary().name(),
			border.name(),
			primary ? QStringLiteral("600") : QStringLiteral("500"),
			theme::hoverBg().name(),
			theme::neonCyan().name(),
			theme::semanticColor(theme::SemanticState::Focus).name()));
	return btn;
}

} // namespace


PatternEditor::PatternEditor(PatternStore* ps) :
	TrackContainerView(ps),
	m_ps(ps),
	m_trackHeadWidth(ConfigManager::inst()->value("ui", "compacttrackbuttons").toInt() == 1
		? DEFAULT_SETTINGS_WIDGET_WIDTH_COMPACT + TRACK_OP_WIDTH_COMPACT
		: DEFAULT_SETTINGS_WIDGET_WIDTH + TRACK_OP_WIDTH),
	m_maxClipLength(TimePos::ticksPerBar())
{
	setModel(ps);

	m_timeLine = new TimeLineWidget(m_trackHeadWidth, 32, pixelsPerBar(),
		Engine::getSong()->getTimeline(Song::PlayMode::Pattern),
		m_currentPosition, this
	);
	connect(m_timeLine->timeline(), &Timeline::positionChanged, this, &PatternEditor::updatePosition);
	static_cast<QVBoxLayout*>(layout())->insertWidget(0, m_timeLine);

	connect(m_ps, &PatternStore::trackUpdated,
		this, &PatternEditor::updateMaxSteps);

	// Actionable empty state and compact single-row inline add-track bar inside scroll content
	if (QWidget* scrollContent = contentWidget()->widget())
	{
		MainWindow* mainWindow = getGUI() ? getGUI()->mainWindow() : nullptr;

		auto* emptyState = new QWidget(scrollContent);
		emptyState->setObjectName(QStringLiteral("trackContainerEmptyState"));
		auto* emptyLayout = new QVBoxLayout(emptyState);
		emptyLayout->setContentsMargins(24, 30, 24, 30);
		emptyLayout->setSpacing(theme::SpaceMD);
		emptyLayout->setAlignment(Qt::AlignCenter);

		auto* title = new QLabel(tr("No tracks in this pattern yet"), emptyState);
		title->setAlignment(Qt::AlignCenter);
		QFont titleFont = title->font();
		titleFont.setPointSize(theme::FontSizeTitle);
		titleFont.setWeight(QFont::DemiBold);
		title->setFont(titleFont);
		title->setStyleSheet(QStringLiteral("color: %1;").arg(theme::textPrimary().name()));
		emptyLayout->addWidget(title);

		auto* subtitle = new QLabel(tr("Add an instrument, sample, or pattern track to start sequencing steps."), emptyState);
		subtitle->setAlignment(Qt::AlignCenter);
		subtitle->setWordWrap(true);
		subtitle->setStyleSheet(QStringLiteral("color: %1;").arg(theme::textSecondary().name()));
		emptyLayout->addWidget(subtitle);

		auto* btnRow = new QHBoxLayout();
		btnRow->setSpacing(theme::SpaceSM);
		btnRow->setAlignment(Qt::AlignCenter);

		auto* addInstrumentEmpty = makeEmptyStateButton(tr("Add Instrument"),
			tr("Open the Instrument Plugins browser tab to add a synth or drum instrument"), true, emptyState);
		connect(addInstrumentEmpty, &QPushButton::clicked, this, [mainWindow]() {
			openSideBarTab(mainWindow, tr("Instrument Plugins"));
		});
		btnRow->addWidget(addInstrumentEmpty);

		auto* addSampleEmpty = makeEmptyStateButton(tr("Add Sample"),
			tr("Open the Samples browser tab to add a sample track"), false, emptyState);
		connect(addSampleEmpty, &QPushButton::clicked, this, [mainWindow]() {
			openSideBarTab(mainWindow, tr("Samples"));
		});
		btnRow->addWidget(addSampleEmpty);

		auto* addPatternEmpty = makeEmptyStateButton(tr("Add Pattern"),
			tr("Create a new pattern track in the song"), false, emptyState);
		connect(addPatternEmpty, &QPushButton::clicked, Engine::getSong(), &Song::addPatternTrack);
		btnRow->addWidget(addPatternEmpty);

		emptyLayout->addLayout(btnRow);

		auto* inlineAddBar = new QWidget(scrollContent);
		inlineAddBar->setObjectName(QStringLiteral("trackContainerInlineAddBar"));
		inlineAddBar->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
		auto* inlineLayout = new QHBoxLayout(inlineAddBar);
		inlineLayout->setContentsMargins(8, 6, 8, 6);
		inlineLayout->setSpacing(theme::SpaceSM);

		auto* inlineInstrument = makeInlineAddButton(tr("+ Instrument"),
			tr("Open the Instrument Plugins browser tab"), tr("Add Instrument track"), inlineAddBar);
		connect(inlineInstrument, &QPushButton::clicked, this, [mainWindow]() {
			openSideBarTab(mainWindow, tr("Instrument Plugins"));
		});
		inlineLayout->addWidget(inlineInstrument);

		auto* inlineSample = makeInlineAddButton(tr("+ Sample"),
			tr("Open the Samples browser tab to add a sample track"), tr("Add Sample track"), inlineAddBar);
		connect(inlineSample, &QPushButton::clicked, this, [mainWindow]() {
			openSideBarTab(mainWindow, tr("Samples"));
		});
		inlineLayout->addWidget(inlineSample);

		auto* inlinePattern = makeInlineAddButton(tr("+ Pattern"),
			tr("Create a new pattern"), tr("Add Pattern"), inlineAddBar);
		connect(inlinePattern, &QPushButton::clicked, Engine::getSong(), &Song::addPatternTrack);
		inlineLayout->addWidget(inlinePattern);

		auto* inlineAutomation = makeInlineAddButton(tr("+ Automation"),
			tr("Add an automation track to all patterns"), tr("Add Automation track"), inlineAddBar);
		connect(inlineAutomation, &QPushButton::clicked, this, &PatternEditor::addAutomationTrack);
		inlineLayout->addWidget(inlineAutomation);

		inlineLayout->addStretch(1);

		realignTracks();
	}

	setFocusPolicy(Qt::StrongFocus);
	setFocus();
}




void PatternEditor::addSteps()
{
	makeSteps( false );
}

void PatternEditor::cloneSteps()
{
	makeSteps( true );
}




void PatternEditor::removeSteps()
{
	const TrackContainer::TrackList& tl = model()->tracks();

	for (const auto& track : tl)
	{
		if (track->type() == Track::Type::Instrument)
		{
			auto p = static_cast<MidiClip*>(track->getClip(m_ps->currentPattern()));
			p->removeSteps();
		}
	}
	updateMaxSteps();
}




void PatternEditor::addSampleTrack()
{
	(void) Track::create( Track::Type::Sample, model() );
}




void PatternEditor::addAutomationTrack()
{
	(void) Track::create( Track::Type::Automation, model() );
}




void PatternEditor::removeViewsForPattern(int pattern)
{
	for( TrackView* view : trackViews() )
	{
		view->getTrackContentWidget()->removeClipView(pattern);
	}
}



void PatternEditor::saveSettings(QDomDocument& doc, QDomElement& element)
{
	MainWindow::saveWidgetState( parentWidget(), element );
}

void PatternEditor::loadSettings(const QDomElement& element)
{
	MainWindow::restoreWidgetState(parentWidget(), element);
	updateMaxSteps();
}




void PatternEditor::dropEvent(QDropEvent* de)
{
	QString type = StringPairDrag::decodeKey( de );
	QString value = StringPairDrag::decodeValue( de );

	if( type.left( 6 ) == "track_" )
	{
		DataFile dataFile( value.toUtf8() );
		Track * t = Track::create( dataFile.content().firstChild().toElement(), model() );

		// Ensure pattern clips exist
		bool hasValidPatternClips = false;
		if (t->getClips().size() == static_cast<std::size_t>(m_ps->numOfPatterns()))
		{
			hasValidPatternClips = true;
			for (auto i = std::size_t{0}; i < t->getClips().size(); ++i)
			{
				if (t->getClips()[i]->startPosition() != TimePos(i, 0))
				{
					hasValidPatternClips = false;
					break;
				}
			}
		}
		if (!hasValidPatternClips)
		{
			t->deleteClips();
			t->createClipsForPattern(m_ps->numOfPatterns() - 1);
		}
		m_ps->updateAfterTrackAdd();

		de->accept();
	}
	else
	{
		TrackContainerView::dropEvent( de );
	}
	updateMaxSteps();
}


void PatternEditor::resizeEvent(QResizeEvent* re)
{
	updatePixelsPerBar();
}


void PatternEditor::updatePosition()
{
	//realignTracks();
	for (const auto& trackView : trackViews())
	{
		trackView->update();
	}
	emit positionChanged(m_currentPosition);
}

void PatternEditor::updatePixelsPerBar()
{
	setPixelsPerBar(m_maxClipLength != 0
		? (width() - m_trackHeadWidth) * TimePos::ticksPerBar() / m_maxClipLength
		: (width() - m_trackHeadWidth));
	m_timeLine->setPixelsPerBar(pixelsPerBar());
}

void PatternEditor::updateMaxSteps()
{
	const TrackContainer::TrackList& tl = model()->tracks();

	m_maxClipLength = 0;
	for (const auto& track : tl)
	{
		auto clip = track->getClip(m_ps->currentPattern());
		if (track->type() == Track::Type::Automation || track->type() == Track::Type::Sample)
		{
			// The length of automation and sample clips is updated to match the pattern length.
			clip->updateLength();
		}
		m_maxClipLength = std::max(m_maxClipLength, static_cast<tick_t>(clip->length()));
	}
	updatePixelsPerBar();
}


void PatternEditor::makeSteps( bool clone )
{
	const TrackContainer::TrackList& tl = model()->tracks();

	for (const auto& track : tl)
	{
		if (track->type() == Track::Type::Instrument)
		{
			auto p = static_cast<MidiClip*>(track->getClip(m_ps->currentPattern()));
			if( clone )
			{
				p->cloneSteps();
			} else
			{
				p->addSteps();
			}
		}
	}
	updateMaxSteps();
}

// Creates a clone of the current pattern track with the same content, but no clips in the song editor
// TODO: Avoid repeated code from cloneTrack and clearTrack in TrackOperationsWidget somehow
void PatternEditor::cloneClip()
{
	// Get the current PatternTrack id
	auto ps = static_cast<PatternStore*>(model());
	const int currentPattern = ps->currentPattern();

	PatternTrack* pt = PatternTrack::findPatternTrack(currentPattern);

	if (pt)
	{
		// Clone the track
		Track* newTrack = pt->clone();
		ps->setCurrentPattern(static_cast<PatternTrack*>(newTrack)->patternIndex());

		// Track still have the clips which is undesirable in this case, clear the track
		newTrack->lock();
		newTrack->deleteClips();
		newTrack->unlock();
	}
}




PatternEditorWindow::PatternEditorWindow(PatternStore* ps) :
	Editor(false),
	m_editor(new PatternEditor(ps))
{
	setWindowIcon(embed::getIconPixmap("pattern_track_btn"));
	setWindowTitle(tr("Pattern Editor"));
	setCentralWidget(m_editor);

	setAcceptDrops(true);
	m_toolBar->setAcceptDrops(true);
	connect(m_toolBar, SIGNAL(dragEntered(QDragEnterEvent*)), m_editor, SLOT(dragEnterEvent(QDragEnterEvent*)));
	connect(m_toolBar, SIGNAL(dropped(QDropEvent*)), m_editor, SLOT(dropEvent(QDropEvent*)));

	// TODO: Use style sheet
	if (ConfigManager::inst()->value("ui", "compacttrackbuttons").toInt())
	{
		setMinimumWidth(TRACK_OP_WIDTH_COMPACT + DEFAULT_SETTINGS_WIDGET_WIDTH_COMPACT + 2 * ClipView::BORDER_WIDTH + 384);
	}
	else
	{
		setMinimumWidth(TRACK_OP_WIDTH + DEFAULT_SETTINGS_WIDGET_WIDTH + 2 * ClipView::BORDER_WIDTH + 384);
	}

	m_playAction->setToolTip(tr("Play/pause current pattern (Space)"));
	m_stopAction->setToolTip(tr("Stop playback of current pattern (Space)"));


	// Pattern selector
	DropToolBar* patternSelectionToolBar = addDropToolBarToTop(tr("Pattern selector"));

	auto* patternSelectorWidget = new QWidget(m_toolBar);
	auto* patternSelectorLayout = new QVBoxLayout(patternSelectorWidget);
	patternSelectorLayout->setContentsMargins(2, 0, 2, 0);
	patternSelectorLayout->setSpacing(1);

	auto* patternMicroLabel = new QLabel(tr("PATTERN"), patternSelectorWidget);
	patternMicroLabel->setFont(theme::microLegendFont(patternMicroLabel->font(), theme::FontSizeMicro, true));
	patternMicroLabel->setStyleSheet(QStringLiteral("color: %1;").arg(theme::textSecondary().name()));
	patternSelectorLayout->addWidget(patternMicroLabel);

	m_patternComboBox = new ComboBox(patternSelectorWidget);
	m_patternComboBox->setFixedSize(200, ComboBox::DEFAULT_HEIGHT);
	m_patternComboBox->setModel(&ps->m_patternComboBoxModel);
	m_patternComboBox->setToolTip(tr("Select the active pattern to edit (+/- keys to cycle)"));
	m_patternComboBox->setAccessibleName(tr("Active pattern selector"));
	patternSelectorLayout->addWidget(m_patternComboBox);

	patternSelectionToolBar->addWidget(patternSelectorWidget);


	// Track actions
	DropToolBar *trackAndStepActionsToolBar = addDropToolBarToTop(tr("Track and step actions"));

	auto* addInstrumentAction = new QAction(embed::getIconPixmap("instrument_track"), tr("+ Instrument"), this);
	addInstrumentAction->setToolTip(tr("Open the Instrument Plugins browser tab to add an instrument track"));
	connect(addInstrumentAction, &QAction::triggered, this, []() {
		openSideBarTab(getGUI() ? getGUI()->mainWindow() : nullptr, tr("Instrument Plugins"));
	});
	trackAndStepActionsToolBar->addAction(addInstrumentAction);

	trackAndStepActionsToolBar->addAction(embed::getIconPixmap("add_pattern_track"), tr("New pattern"),
						Engine::getSong(), SLOT(addPatternTrack()));
	trackAndStepActionsToolBar->addAction(embed::getIconPixmap("clone_pattern_track_clip"), tr("Clone pattern"),
						m_editor, SLOT(cloneClip()));
	trackAndStepActionsToolBar->addAction(embed::getIconPixmap("add_sample_track"),	tr("Add sample track"),
						m_editor, SLOT(addSampleTrack()));
	trackAndStepActionsToolBar->addAction(embed::getIconPixmap("add_automation"), tr("Add automation track"),
						m_editor, SLOT(addAutomationTrack()));

	auto stretch = new QWidget(m_toolBar);
	stretch->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
	trackAndStepActionsToolBar->addWidget(stretch);


	// Step actions (apply to all instrument tracks in the active pattern)
	QAction* removeStepsAction = trackAndStepActionsToolBar->addAction(
		embed::getIconPixmap("step_btn_remove"), tr("Remove steps"),
		m_editor, SLOT(removeSteps()));
	removeStepsAction->setToolTip(tr("Remove steps from all tracks in the active pattern"));
	if (auto* btn = trackAndStepActionsToolBar->widgetForAction(removeStepsAction))
	{
		btn->setAccessibleName(tr("Remove steps from all tracks in pattern"));
	}

	QAction* addStepsAction = trackAndStepActionsToolBar->addAction(
		embed::getIconPixmap("step_btn_add"), tr("Add steps"),
		m_editor, SLOT(addSteps()));
	addStepsAction->setToolTip(tr("Add steps to all tracks in the active pattern"));
	if (auto* btn = trackAndStepActionsToolBar->widgetForAction(addStepsAction))
	{
		btn->setAccessibleName(tr("Add steps to all tracks in pattern"));
	}

	QAction* cloneStepsAction = trackAndStepActionsToolBar->addAction(
		embed::getIconPixmap("step_btn_duplicate"), tr("Clone steps"),
		m_editor, SLOT(cloneSteps()));
	cloneStepsAction->setToolTip(tr("Clone and double steps on all tracks in the active pattern"));
	if (auto* btn = trackAndStepActionsToolBar->widgetForAction(cloneStepsAction))
	{
		btn->setAccessibleName(tr("Clone steps on all tracks in pattern"));
	}

	connect(&ps->m_patternComboBoxModel, SIGNAL(dataChanged()),
			m_editor, SLOT(updatePosition()));
	connect(&ps->m_patternComboBoxModel, &ComboBoxModel::dataChanged, m_editor, &PatternEditor::updateMaxSteps);

	auto viewNext = new QAction(this);
	connect(viewNext, SIGNAL(triggered()), m_patternComboBox, SLOT(selectNext()));
	viewNext->setShortcut(Qt::Key_Plus);
	addAction(viewNext);

	auto viewPrevious = new QAction(this);
	connect(viewPrevious, SIGNAL(triggered()), m_patternComboBox, SLOT(selectPrevious()));
	viewPrevious->setShortcut(Qt::Key_Minus);
	addAction(viewPrevious);
}


QSize PatternEditorWindow::sizeHint() const
{
	return {minimumWidth() + 10, 300};
}


void PatternEditorWindow::play()
{
	if (Engine::getSong()->playMode() != Song::PlayMode::Pattern)
	{
		Engine::getSong()->playPattern();
	}
	else
	{
		Engine::getSong()->togglePause();
	}
}


void PatternEditorWindow::stop()
{
	Engine::getSong()->stop();
}


} // namespace mxm::gui
