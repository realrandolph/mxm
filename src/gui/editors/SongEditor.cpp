/*
 * SongEditor.cpp - basic window for song-editing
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

#include "SongEditor.h"

#include <algorithm>
#include <cmath>
#include <functional>

#include <QAbstractButton>
#include <QAction>
#include <QKeyEvent>
#include <QLabel>
#include <QMdiArea>
#include <QMdiSubWindow>
#include <QMetaObject>
#include <QPainter>
#include <QPushButton>
#include <QScrollBar>
#include <QSlider>
#include <QStyle>
#include <QToolButton>
#include <QTimeLine>
#include <QMenu>

#include "ActionGroup.h"
#include "AudioDevice.h"
#include "AutomatableSlider.h"
#include "ClipView.h"
#include "ComboBox.h"
#include "ConfigManager.h"
#include "CPULoadWidget.h"
#include "DeprecationHelper.h"
#include "embed.h"
#include "GuiApplication.h"
#include "LcdSpinBox.h"
#include "MainWindow.h"
#include "MeterDialog.h"
#include "mxm_math.h"
#include "Oscilloscope.h"
#include "PianoRoll.h"
#include "PositionLine.h"
#include "ProjectSessionController.h"
#include "SideBar.h"
#include "TemplatesMenu.h"
#include "TextFloat.h"
#include "TimeDisplayWidget.h"
#include "TimeLineWidget.h"
#include "ToolButton.h"
#include "TrackView.h"
#include "UiTheme.h"
#include "WorkspaceLayoutController.h"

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

QString formatMasterVolumeDb(int percentVal)
{
	if (percentVal <= 0)
	{
		return QStringLiteral("-∞ dB");
	}
	const float db = safeAmpToDbfs(static_cast<float>(percentVal) / 100.0f);
	if (std::abs(db) < 0.05f)
	{
		return QStringLiteral("0.0 dB");
	}
	return QStringLiteral("%1%2 dB").arg(db > 0.0f ? QStringLiteral("+") : QString()).arg(db, 0, 'f', 1);
}

QString formatMasterPitchSt(int semitones)
{
	if (semitones > 0)
	{
		return QStringLiteral("+%1 st").arg(semitones);
	}
	return QStringLiteral("%1 st").arg(semitones);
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

//! Crisp procedural Neo-Machina console button for workspace layout actions.
class WorkspaceLayoutButton final : public QAbstractButton
{
public:
	enum class Mode
	{
		RestorePreset,
		TileOpen
	};

	explicit WorkspaceLayoutButton(Mode mode, QWidget* parent = nullptr)
		: QAbstractButton(parent)
		, m_mode(mode)
	{
		if (m_mode == Mode::RestorePreset)
		{
			setObjectName(QStringLiteral("restoreWorkspaceLayoutButton"));
			setText(tr("RESTORE"));
			setAccessibleName(tr("Restore Layout"));
			setToolTip(tr("Restore Layout\n"
				"Applies the saved project layout preset if one exists, otherwise the global layout preset."));
		}
		else
		{
			setObjectName(QStringLiteral("tileWorkspaceWindowsButton"));
			setText(tr("TILE"));
			setAccessibleName(tr("Tile Open Windows"));
			setToolTip(tr("Tile Open Windows\n"
				"Intelligently arranges all currently open subwindows without overwriting saved presets."));
		}
		setCursor(Qt::PointingHandCursor);
		setAttribute(Qt::WA_Hover, true);
		setFocusPolicy(Qt::StrongFocus);
		setFixedSize(64, 48);
	}

protected:
	void paintEvent(QPaintEvent*) override
	{
		QPainter p(this);
		p.setRenderHint(QPainter::Antialiasing, true);
		p.setRenderHint(QPainter::TextAntialiasing, true);

		const bool hovered = underMouse();
		const bool pressed = isDown();
		const bool focused = hasFocus();
		const QRectF r = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);

		// Console bay background matching adjacent telemetry bay
		p.setPen(Qt::NoPen);
		p.setBrush(pressed ? theme::recessedBg() : (hovered ? theme::surfaceBg() : theme::chassisBg()));
		p.drawRoundedRect(r, 4.0, 4.0);

		if (hovered || pressed)
		{
			QRadialGradient glow(r.center(), r.width() * 0.7);
			glow.setColorAt(0.0, theme::withAlpha(theme::neonCyan(), pressed ? 72 : 42));
			glow.setColorAt(1.0, Qt::transparent);
			p.setBrush(glow);
			p.drawRoundedRect(r, 4.0, 4.0);
		}

		// Crisp border (focus/hover/press semantic ring)
		p.setBrush(Qt::NoBrush);
		const QColor borderColor = focused
			? theme::semanticColor(theme::SemanticState::Focus)
			: ((hovered || pressed) ? theme::neonCyan() : theme::hairline());
		p.setPen(QPen(borderColor, focused ? 1.5 : 1.0));
		p.drawRoundedRect(r, 4.0, 4.0);

		const qreal iw = 28.0;
		const qreal ix = (width() - iw) * 0.5;
		const qreal iy = 7.0;
		const QColor frameCol = (hovered || pressed) ? theme::textPrimary() : theme::textSecondary();
		const QColor accentCol = theme::neonCyan();

		if (m_mode == Mode::RestorePreset)
		{
			// 2-pane saved studio layout icon (top editor + bottom mixer)
			const QRectF topPane(ix, iy, iw, 10.0);
			p.setPen(QPen(frameCol, 1.15));
			p.setBrush(theme::withAlpha(accentCol, hovered ? 52 : 30));
			p.drawRoundedRect(topPane, 1.8, 1.8);
			p.setPen(QPen(accentCol.lighter(120), 1.4));
			p.drawLine(QLineF(topPane.left() + 1.2, topPane.top() + 0.6, topPane.right() - 1.2, topPane.top() + 0.6));
			p.setPen(QPen(theme::withAlpha(frameCol, 150), 1.0));
			p.drawLine(QLineF(topPane.left() + 4.0, topPane.top() + 4.5, topPane.right() - 6.0, topPane.top() + 4.5));
			p.drawLine(QLineF(topPane.left() + 4.0, topPane.top() + 7.2, topPane.right() - 10.0, topPane.top() + 7.2));

			const QRectF botPane(ix, iy + 12.0, iw, 7.0);
			p.setPen(QPen(frameCol, 1.15));
			p.setBrush(theme::withAlpha(frameCol, hovered ? 36 : 20));
			p.drawRoundedRect(botPane, 1.6, 1.6);
			p.setPen(QPen(theme::withAlpha(accentCol, hovered ? 210 : 145), 1.1));
			for (int i = 0; i < 4; ++i)
			{
				const qreal fx = botPane.left() + 5.0 + i * 6.0;
				p.drawLine(QLineF(fx, botPane.top() + 2.0, fx, botPane.bottom() - 1.8));
			}
		}
		else
		{
			// Multi-pane intelligent tiling wireframe icon (main editor + side column + bottom strip)
			const QRectF mainPane(ix, iy, 19.0, 11.0);
			const QRectF sidePane(ix + 21.0, iy, 7.0, 19.0);
			const QRectF botPane(ix, iy + 13.0, 19.0, 6.0);

			p.setPen(QPen(frameCol, 1.1));
			p.setBrush(theme::withAlpha(accentCol, hovered ? 52 : 30));
			p.drawRoundedRect(mainPane, 1.6, 1.6);

			p.setBrush(theme::withAlpha(frameCol, hovered ? 36 : 20));
			p.drawRoundedRect(botPane, 1.5, 1.5);
			p.drawRoundedRect(sidePane, 1.5, 1.5);

			p.setPen(QPen(accentCol.lighter(120), 1.3));
			p.drawLine(QLineF(mainPane.left() + 1.2, mainPane.top() + 0.6, mainPane.right() - 1.2, mainPane.top() + 0.6));
			p.drawLine(QLineF(sidePane.left() + 1.2, sidePane.top() + 0.6, sidePane.right() - 1.2, sidePane.top() + 0.6));
		}

		// Tracked cockpit micro-legend matching TIME SIG / DSP
		p.setFont(theme::microLegendFont(font(), 9, true));
		p.setPen(pressed ? theme::neonCyan() : (hovered ? theme::textPrimary() : theme::textSecondary()));
		p.drawText(QRectF(2.0, 29.0, width() - 4.0, 15.0), Qt::AlignCenter, text());
	}

private:
	Mode m_mode;
};

} // namespace

namespace
{

constexpr int MIN_PIXELS_PER_BAR = 4;
constexpr int MAX_PIXELS_PER_BAR = 400;
constexpr int ZOOM_STEPS = 200;

constexpr std::array SNAP_SIZES{8.f, 4.f, 2.f, 1.f, 1/2.f, 1/4.f, 1/8.f, 1/16.f};
constexpr std::array PROPORTIONAL_SNAP_SIZES{64.f, 32.f, 16.f, 8.f, 4.f, 2.f, 1.f, 1/2.f, 1/4.f, 1/8.f, 1/16.f, 1/32.f, 1/64.f};

int trackHeaderWidth()
{
	const bool compact = ConfigManager::inst()->value("ui", "compacttrackbuttons").toInt() == 1;
	return compact ? DEFAULT_SETTINGS_WIDGET_WIDTH_COMPACT + TRACK_OP_WIDTH_COMPACT
		: DEFAULT_SETTINGS_WIDGET_WIDTH + TRACK_OP_WIDTH;
}

const double MIN_ZOOM_EXP = std::log2(MIN_PIXELS_PER_BAR);
const double MAX_ZOOM_EXP = std::log2(MAX_PIXELS_PER_BAR);

}



SongEditor::SongEditor( Song * song ) :
	TrackContainerView( song ),
	m_song( song ),
	m_zoomingModel(new IntModel(calculateZoomSliderValue(DEFAULT_PIXELS_PER_BAR), 0, ZOOM_STEPS, nullptr, tr("Zoom"))),
	m_snappingModel(new ComboBoxModel()),
	m_proportionalSnap( false ),
	m_scrollBack( false ),
	m_smoothScroll( ConfigManager::inst()->value( "ui", "smoothscroll" ).toInt() ),
	m_mode(EditMode::Draw),
	m_origin(),
	m_scrollPos(),
	m_mousePos(),
	m_rubberBandStartTrackview(0),
	m_rubberbandStartTimePos(0),
	m_rubberbandPixelsPerBar(DEFAULT_PIXELS_PER_BAR),
	m_trackHeadWidth(trackHeaderWidth()),
	m_selectRegion(false)
{
	// Set up timeline
	m_timeLine = new TimeLineWidget(m_trackHeadWidth, 32, pixelsPerBar(),
		m_song->getTimeline(Song::PlayMode::Song),
		m_currentPosition, this
	);
	connect(this, &TrackContainerView::positionChanged, m_timeLine, qOverload<>(&QWidget::update));
	connect(m_timeLine->timeline(), &Timeline::positionChanged, this, &SongEditor::updatePosition);
	connect( m_timeLine, SIGNAL(regionSelectedFromPixels(int,int)),
			this, SLOT(selectRegionFromPixels(int,int)));
	connect( m_timeLine, SIGNAL(selectionFinished()),
			 this, SLOT(stopRubberBand()));

	// when tracks realign, adjust height of position line
	connect(this, &TrackContainerView::tracksRealigned, this, &SongEditor::updatePositionLine);

	m_positionLine = new PositionLine(this, Song::PlayMode::Song);

	connect( m_song, SIGNAL(playbackStateChanged()),
			 m_positionLine, SLOT(update()));

	// When zoom changes, update position line
	// But we must convert pixels per bar to a zoom factor where 1.0 is 100%
	connect(this, &SongEditor::pixelsPerBarChanged, m_positionLine,
		[this]() {
			m_positionLine->zoomChange(pixelsPerBar() / float(DEFAULT_PIXELS_PER_BAR));
			updatePositionLine();
		});

	// Ensure loop markers snap to same increments as clips. Zoom & proportional
	// snap changes are handled in zoomingChanged() and toggleProportionalSnap()
	connect(m_snappingModel, &ComboBoxModel::dataChanged,
		[this]() { m_timeLine->setSnapSize(getSnapSize()); });


	// Unified Neo-Machina Transport Clock & Meter Bay (TEMPO | TIME | TIME SIG side-by-side)
	MainWindow* mainWindow = getGUI()->mainWindow();
	QWidget* tb = mainWindow->toolBar();
	mainWindow->addSpacingToToolBar(12);

	auto* clockBay = new QFrame(tb);
	clockBay->setObjectName(QStringLiteral("consoleBay"));
	auto* clockLayout = new QHBoxLayout(clockBay);
	clockLayout->setContentsMargins(8, 4, 8, 4);
	clockLayout->setSpacing(10);

	auto makeDivider = [clockBay]() {
		auto* sep = new QFrame(clockBay);
		sep->setFrameShape(QFrame::VLine);
		sep->setStyleSheet(QStringLiteral("color: #263144;"));
		return sep;
	};

	m_tempoSpinBox = new LcdSpinBox(3, clockBay, tr("Tempo"));
	m_tempoSpinBox->setModel(&m_song->m_tempoModel);
	m_tempoSpinBox->setLabel(tr("TEMPO"));
	m_tempoSpinBox->setToolTip(tr("Tempo in BPM"));
	clockLayout->addWidget(m_tempoSpinBox, 0, Qt::AlignVCenter);

	clockLayout->addWidget(makeDivider());

	auto* timeDisplay = new TimeDisplayWidget();
	timeDisplay->setParent(clockBay);
	clockLayout->addWidget(timeDisplay, 0, Qt::AlignVCenter);

	clockLayout->addWidget(makeDivider());

	m_timeSigDisplay = new MeterDialog(clockBay, true);
	m_timeSigDisplay->setModel(&m_song->m_timeSigModel);
	clockLayout->addWidget(m_timeSigDisplay, 0, Qt::AlignVCenter);

	if (auto* metronomeBtn = mainWindow->metronomeButton())
	{
		clockLayout->addWidget(makeDivider());
		metronomeBtn->setParent(clockBay);
		clockLayout->addWidget(metronomeBtn, 0, Qt::AlignVCenter);
		metronomeBtn->show();
	}

	mainWindow->addWidgetToToolBar(clockBay);
	mainWindow->addSpacingToToolBar(10);

	// Subtle beat-synced visual metronome pulse on the transport clock bay when playing with metronome active
	connect(mainWindow, &MainWindow::periodicUpdate, clockBay, [this, clockBay]()
	{
		if (!m_song) { return; }
		const bool active = m_song->isPlaying() && m_song->metronome().active();
		int pulseState = 0; // 0 = off, 1 = upbeat, 2 = downbeat
		if (active)
		{
			const int ticksPerBar = std::max(1, TimePos::ticksPerBar());
			const int beatsPerBar = std::max(1, m_song->getTimeSigModel().getNumerator());
			const int ticksPerBeat = std::max(1, ticksPerBar / beatsPerBar);
			const int pos = std::max(0, static_cast<int>(m_song->getPlayPos(Song::PlayMode::Song).getTicks()));
			const int barTick = pos % ticksPerBar;
			const int beatIndex = barTick / ticksPerBeat;
			const int beatTick = barTick % ticksPerBeat;
			if (beatTick < std::max(1, ticksPerBeat / 5))
			{
				pulseState = (beatIndex == 0) ? 2 : 1;
			}
		}
		if (clockBay->property("metronomePulse").toInt() != pulseState)
		{
			clockBay->setProperty("metronomePulse", pulseState);
			if (pulseState == 2)
			{
				clockBay->setStyleSheet(QStringLiteral(
					"QFrame#consoleBay { border: 1px solid %1; }")
					.arg(theme::withAlpha(theme::neonCyan(), 190).name(QColor::HexArgb)));
			}
			else if (pulseState == 1)
			{
				clockBay->setStyleSheet(QStringLiteral(
					"QFrame#consoleBay { border: 1px solid %1; }")
					.arg(theme::withAlpha(theme::neonCyan(), 105).name(QColor::HexArgb)));
			}
			else
			{
				clockBay->setStyleSheet(QString());
			}
		}
	});

	auto addMasterControl = [&](const char* icon, const QString& microText, const QString& title, IntModel* model, int tickInterval,
		void (SongEditor::* valueSlot)(int), void (SongEditor::* pressSlot)(),
		void (SongEditor::* moveSlot)(int), void (SongEditor::* releaseSlot)(),
		AutomatableSlider*& slider, TextFloat*& status,
		const std::function<QString(int)>& formatValue) {
		auto* container = new QWidget(tb);
		auto* col = new QVBoxLayout(container);
		col->setContentsMargins(0, 0, 0, 0);
		col->setSpacing(1);

		auto* microLabel = new QLabel(microText, container);
		microLabel->setFont(theme::microLegendFont(microLabel->font(), theme::FontSizeMicro, true));
		microLabel->setAlignment(Qt::AlignCenter);
		microLabel->setStyleSheet(QStringLiteral("color: %1;").arg(theme::textSecondary().name()));
		col->addWidget(microLabel);

		auto* row = new QHBoxLayout();
		row->setContentsMargins(0, 0, 0, 0);
		row->setSpacing(2);

		auto* iconLabel = new QLabel(container);
		iconLabel->setPixmap(embed::getIconPixmap(icon));
		iconLabel->setAlignment(Qt::AlignCenter);

		slider = new AutomatableSlider(container, title);
		slider->setModel(model);
		slider->setOrientation(Qt::Vertical);
		slider->setPageStep(1);
		slider->setTickPosition(QSlider::TicksLeft);
		slider->setFixedWidth(26);
		slider->setMinimumHeight(40);
		slider->setTickInterval(tickInterval);
		slider->setAccessibleName(title);
		slider->setToolTip(QStringLiteral("%1 (%2)").arg(title, formatValue(model->value())));
		connect(slider, &AutomatableSlider::logicValueChanged, this, valueSlot);
		connect(slider, &AutomatableSlider::logicValueChanged, slider, [slider, title, formatValue](int val) {
			slider->setToolTip(QStringLiteral("%1 (%2)").arg(title, formatValue(val)));
		});
		connect(slider, &QAbstractSlider::sliderPressed, this, pressSlot);
		connect(slider, &AutomatableSlider::logicSliderMoved, this, moveSlot);
		connect(slider, &QAbstractSlider::sliderReleased, this, releaseSlot);

		row->addWidget(iconLabel, 0, Qt::AlignVCenter);
		row->addWidget(slider, 0, Qt::AlignVCenter);
		col->addLayout(row);

		mainWindow->addWidgetToToolBar(container);
		status = new TextFloat;
		status->setTitle(title);
		status->setPixmap(embed::getIconPixmap(icon));
	};

	addMasterControl("master_volume", tr("MASTER"), tr("Master volume"), &m_song->m_masterVolumeModel, 50,
		&SongEditor::setMasterVolume, &SongEditor::showMasterVolumeFloat,
		&SongEditor::updateMasterVolumeFloat, &SongEditor::hideMasterVolumeFloat,
		m_masterVolumeSlider, m_mvsStatus, formatMasterVolumeDb);

	mainWindow->addSpacingToToolBar(10);

	addMasterControl("master_pitch", tr("PITCH"), tr("Global transposition"), &m_song->m_masterPitchModel, 12,
		&SongEditor::setMasterPitch, &SongEditor::showMasterPitchFloat,
		&SongEditor::updateMasterPitchFloat, &SongEditor::hideMasterPitchFloat,
		m_masterPitchSlider, m_mpsStatus, formatMasterPitchSt);

	mainWindow->addSpacingToToolBar(10);

	// Side-by-side Neo-Machina telemetry bay for live Oscilloscope & DSP Load
	auto telemetryBay = new QFrame(tb);
	telemetryBay->setObjectName(QStringLiteral("consoleBay"));
	auto telemetryLayout = new QHBoxLayout(telemetryBay);
	telemetryLayout->setContentsMargins(6, 4, 6, 4);
	telemetryLayout->setSpacing(6);
	telemetryLayout->addWidget(new Oscilloscope(telemetryBay));
	telemetryLayout->addWidget(new CPULoadWidget(telemetryBay));

	mainWindow->addWidgetToToolBar(telemetryBay);
	mainWindow->addSpacingToToolBar(8);

	auto* layoutButtonsBay = new QWidget(tb);
	auto* layoutButtonsLayout = new QHBoxLayout(layoutButtonsBay);
	layoutButtonsLayout->setContentsMargins(0, 0, 0, 0);
	layoutButtonsLayout->setSpacing(4);

	auto* restoreLayoutBtn = new WorkspaceLayoutButton(WorkspaceLayoutButton::Mode::RestorePreset, layoutButtonsBay);
	auto updateRestoreTooltip = [restoreLayoutBtn, mainWindow]()
	{
		const bool hasProject = mainWindow->layoutController()
			&& mainWindow->layoutController()->hasProjectLayoutPreset();
		if (hasProject)
		{
			restoreLayoutBtn->setToolTip(tr("Restore Layout (Project Preset)\n"
				"Applies this project's saved layout preset."));
			restoreLayoutBtn->setAccessibleName(tr("Restore Project Layout Preset"));
		}
		else
		{
			restoreLayoutBtn->setToolTip(tr("Restore Layout (Global Preset)\n"
				"No project preset is saved; applies the global workstation layout preset."));
			restoreLayoutBtn->setAccessibleName(tr("Restore Global Layout Preset"));
		}
	};
	updateRestoreTooltip();
	if (auto* ctrl = mainWindow->layoutController())
	{
		connect(ctrl, &WorkspaceLayoutController::layoutStateChanged, restoreLayoutBtn, updateRestoreTooltip);
	}
	if (auto* sessionCtrl = mainWindow->sessionController())
	{
		connect(sessionCtrl, &ProjectSessionController::projectReady, restoreLayoutBtn,
			[updateRestoreTooltip](const ProjectTransitionResult&) { updateRestoreTooltip(); });
	}
	connect(restoreLayoutBtn, &QAbstractButton::clicked,
		mainWindow, [mainWindow]() {
			if (auto* ctrl = mainWindow->layoutController()) { ctrl->restorePreferredPreset(); }
		});
	layoutButtonsLayout->addWidget(restoreLayoutBtn);

	auto* tileWindowsBtn = new WorkspaceLayoutButton(WorkspaceLayoutButton::Mode::TileOpen, layoutButtonsBay);
	connect(tileWindowsBtn, &QAbstractButton::clicked,
		mainWindow, [mainWindow]() {
			if (auto* ctrl = mainWindow->layoutController()) { ctrl->tileOpenWindows(); }
		});
	layoutButtonsLayout->addWidget(tileWindowsBtn);

	mainWindow->addWidgetToToolBar(layoutButtonsBay);

	static_cast<QVBoxLayout *>( layout() )->insertWidget( 0, m_timeLine );

	m_leftRightScroll = new QScrollBar( Qt::Horizontal, this );
	m_leftRightScroll->setMinimum(0);
	m_leftRightScroll->setMaximum(0);
	m_leftRightScroll->setSingleStep(1);
	m_leftRightScroll->setPageStep(20 * TimePos::ticksPerBar());
	static_cast<QVBoxLayout *>( layout() )->addWidget( m_leftRightScroll );
	connect( m_leftRightScroll, SIGNAL(valueChanged(int)),
					this, SLOT(scrolled(int)));
	connect( m_song, SIGNAL(lengthChanged(int)),
			this, SLOT(updateScrollBar(int)));
	connect(m_leftRightScroll, SIGNAL(valueChanged(int)),this, SLOT(updateRubberband()));
	connect(contentWidget()->verticalScrollBar(), SIGNAL(valueChanged(int)),this, SLOT(updateRubberband()));
	connect(m_timeLine, SIGNAL(selectionFinished()), this, SLOT(stopSelectRegion()));


	// Set up zooming model
	m_zoomingModel->setParent(this);
	m_zoomingModel->setJournalling(false);
	connect(m_zoomingModel, SIGNAL(dataChanged()), this, SLOT(zoomingChanged()));
	m_zoomingModel->setInitValue(ConfigManager::inst()->value("ui","songeditorzoom",QString::number(calculateZoomSliderValue(DEFAULT_PIXELS_PER_BAR))).toInt());


	// Set up snapping model
	m_snappingModel->setParent(this);
	for (float bars : SNAP_SIZES)
	{
		if (bars > 1.0f)
		{
			m_snappingModel->addItem(QString("%1 Bars").arg(bars));
		}
		else if (bars == 1.0f)
		{
			m_snappingModel->addItem( "1 Bar" );
		}
		else
		{
			m_snappingModel->addItem(QString("1/%1 Bar").arg(1 / bars));
		}
	}
	m_snappingModel->setInitValue(ConfigManager::inst()->value("ui", "songeditorsnap", QString::number(m_snappingModel->findText( "1/4 Bar" ))).toInt());

	// Actionable empty state and compact single-row inline add-track bar inside scroll content
	if (QWidget* scrollContent = contentWidget()->widget())
	{
		auto* emptyState = new QWidget(scrollContent);
		emptyState->setObjectName(QStringLiteral("trackContainerEmptyState"));
		auto* emptyLayout = new QVBoxLayout(emptyState);
		emptyLayout->setContentsMargins(24, 36, 24, 36);
		emptyLayout->setSpacing(theme::SpaceMD);
		emptyLayout->setAlignment(Qt::AlignCenter);

		auto* title = new QLabel(tr("No tracks in this project yet"), emptyState);
		title->setAlignment(Qt::AlignCenter);
		QFont titleFont = title->font();
		titleFont.setPointSize(theme::FontSizeTitle);
		titleFont.setWeight(QFont::DemiBold);
		title->setFont(titleFont);
		title->setStyleSheet(QStringLiteral("color: %1;").arg(theme::textPrimary().name()));
		emptyLayout->addWidget(title);

		auto* subtitle = new QLabel(tr("Start by adding an instrument, creating a pattern beat, importing media, or opening a template."), emptyState);
		subtitle->setAlignment(Qt::AlignCenter);
		subtitle->setWordWrap(true);
		subtitle->setStyleSheet(QStringLiteral("color: %1;").arg(theme::textSecondary().name()));
		emptyLayout->addWidget(subtitle);

		auto* btnRow = new QHBoxLayout();
		btnRow->setSpacing(theme::SpaceSM);
		btnRow->setAlignment(Qt::AlignCenter);

		auto* addInstrumentEmpty = makeEmptyStateButton(tr("Add Instrument"),
			tr("Open the Instrument Plugins browser tab to add a synth or sampler"), true, emptyState);
		connect(addInstrumentEmpty, &QPushButton::clicked, this, [mainWindow]() {
			openSideBarTab(mainWindow, tr("Instrument Plugins"));
		});
		btnRow->addWidget(addInstrumentEmpty);

		auto* startBeatEmpty = makeEmptyStateButton(tr("Start a Beat"),
			tr("Create a new pattern track to start programming drums or loops"), false, emptyState);
		connect(startBeatEmpty, &QPushButton::clicked, m_song, &Song::addPatternTrack);
		btnRow->addWidget(startBeatEmpty);

		auto* importEmpty = makeEmptyStateButton(tr("Import Audio / MIDI"),
			tr("Import a MIDI file or supported project into this song"), false, emptyState);
		connect(importEmpty, &QPushButton::clicked, this, [mainWindow]() {
			if (mainWindow)
			{
				QMetaObject::invokeMethod(mainWindow, "onImportProject", Qt::DirectConnection);
			}
		});
		btnRow->addWidget(importEmpty);

		auto* templateEmpty = makeEmptyStateButton(tr("Open Template"),
			tr("Browse starter project templates"), false, emptyState);
		connect(templateEmpty, &QPushButton::clicked, templateEmpty, [templateEmpty]() {
			TemplatesMenu menu(templateEmpty);
			menu.exec(templateEmpty->mapToGlobal(QPoint(0, templateEmpty->height())));
		});
		btnRow->addWidget(templateEmpty);

		emptyLayout->addLayout(btnRow);

		// Compact single-row inline add-track bar directly below defined tracks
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
			tr("Add a pattern track to the song"), tr("Add Pattern track"), inlineAddBar);
		connect(inlinePattern, &QPushButton::clicked, m_song, &Song::addPatternTrack);
		inlineLayout->addWidget(inlinePattern);

		auto* inlineAutomation = makeInlineAddButton(tr("+ Automation"),
			tr("Add an automation track to the song"), tr("Add Automation track"), inlineAddBar);
		connect(inlineAutomation, &QPushButton::clicked, m_song, &Song::addAutomationTrack);
		inlineLayout->addWidget(inlineAutomation);

		inlineLayout->addStretch(1);

		realignTracks();
	}

	setFocusPolicy( Qt::StrongFocus );
	setFocus();
}

SongEditor::~SongEditor()
{
	ConfigManager::inst()->setValue("ui", "songeditorzoom", QString::number(m_zoomingModel->value()));
	ConfigManager::inst()->setValue("ui", "songeditorsnap", QString::number(m_snappingModel->value()));
}


void SongEditor::saveSettings( QDomDocument& doc, QDomElement& element )
{
	MainWindow::saveWidgetState( parentWidget(), element );
}

void SongEditor::loadSettings( const QDomElement& element )
{
	MainWindow::restoreWidgetState(parentWidget(), element);
}




float SongEditor::getSnapSize() const
{
	float snapSize = SNAP_SIZES[m_snappingModel->value()];

	// If proportional snap is on, we snap to finer values when zoomed in
	if (m_proportionalSnap)
	{
		// Finds the closest available snap size
		const float optimalSize = snapSize * DEFAULT_PIXELS_PER_BAR / pixelsPerBar();
		return *std::min_element(PROPORTIONAL_SNAP_SIZES.begin(), PROPORTIONAL_SNAP_SIZES.end(), [optimalSize](float a, float b)
		{
			return std::abs(a - optimalSize) < std::abs(b - optimalSize);
		});
	}

	return snapSize;
}

QString SongEditor::getSnapSizeString() const
{
	const float bars = getSnapSize();
	if (bars < 1) { return QString(tr("1/%1 Bar")).arg(round(1 / bars)); }
	if (bars >= 2) { return QString(tr("%1 Bars")).arg(bars); }
	return QString("1 Bar");
}

void SongEditor::scrolled( int new_pos )
{
	update();
	emit positionChanged(m_currentPosition = TimePos(new_pos));
	updatePositionLine();
}




void SongEditor::selectRegionFromPixels(int xStart, int xEnd)
{
	if (!m_selectRegion)
	{
		m_selectRegion = true;

		//deselect all clips
		for (auto &it : findChildren<selectableObject *>()) { it->setSelected(false); }

		rubberBand()->setEnabled(true);
		rubberBand()->show();

		//we save the position of scrollbars, mouse position and zooming level
		m_origin = QPoint(xStart, 0);
		m_scrollPos = QPoint(m_leftRightScroll->value(), contentWidget()->verticalScrollBar()->value());
		m_rubberbandPixelsPerBar = pixelsPerBar();

		//calculate the song position where the mouse was clicked
		m_rubberbandStartTimePos = timePosAtX(xStart);
		m_rubberBandStartTrackview = 0;
	}
	//the current mouse position within the borders of song editor
	m_mousePos = QPoint(qMax(m_trackHeadWidth, qMin(xEnd, width()))
						, std::numeric_limits<int>::max());
	updateRubberband();
}




void SongEditor::stopSelectRegion()
{
	m_selectRegion = false;
}




void SongEditor::updateRubberband()
{
	if (rubberBandActive())
	{
		int originX = m_origin.x();

		//take care of the zooming
		if (m_rubberbandPixelsPerBar != pixelsPerBar())
		{
			originX = m_trackHeadWidth + (originX - m_trackHeadWidth) * pixelsPerBar() / m_rubberbandPixelsPerBar;
		}

		//take care of the scrollbar position
		int hs = (m_leftRightScroll->value() - m_scrollPos.x()) * pixelsPerBar() / TimePos::ticksPerBar();
		int vs = contentWidget()->verticalScrollBar()->value() - m_scrollPos.y();

		//the adjusted origin point
		QPoint origin = QPoint(qMax(originX - hs, m_trackHeadWidth), m_origin.y() - vs);

		//paint the rubber band rect
		rubberBand()->setGeometry(QRect(origin,
										contentWidget()->mapFromParent(QPoint(m_mousePos.x(), m_mousePos.y()))
										).normalized());

		//the index of the TrackView the mouse is hover
		int rubberBandTrackview = trackIndexFromSelectionPoint(m_mousePos.y());

		//the time position the mouse is hover
		TimePos rubberbandTimePos = timePosAtX(qMin(m_mousePos.x(), width()));

		//are clips in the rect of selection?
		for (auto &it : findChildren<selectableObject *>())
		{
			auto clip = dynamic_cast<ClipView*>(it);
			if (clip)
			{
				auto indexOfTrackView = trackViews().indexOf(clip->getTrackView());
				bool isBeetweenRubberbandViews = indexOfTrackView >= qMin(m_rubberBandStartTrackview, rubberBandTrackview)
											  && indexOfTrackView <= qMax(m_rubberBandStartTrackview, rubberBandTrackview);
				bool isBeetweenRubberbandTimePos = clip->getClip()->endPosition() >= qMin(m_rubberbandStartTimePos, rubberbandTimePos)
											  && clip->getClip()->startPosition() <= qMax(m_rubberbandStartTimePos, rubberbandTimePos);
				it->setSelected(isBeetweenRubberbandViews && isBeetweenRubberbandTimePos);
			}
		}
	}
}




void SongEditor::setEditMode( EditMode mode )
{
	m_mode = mode;
}

void SongEditor::toggleProportionalSnap()
{
	m_proportionalSnap = !m_proportionalSnap;
	m_timeLine->setSnapSize(getSnapSize());

	emit proportionalSnapChanged();
}




void SongEditor::keyPressEvent( QKeyEvent * ke )
{
	auto setPlayPosition = [this](tick_t t) {
		m_song->setPlayPos(t, Song::PlayMode::Song);
		if (!m_song->isPlaying()) { m_song->setPlayPos(t, Song::PlayMode::None); }
	};
	bool isShiftPressed = ke->modifiers() & Qt::ShiftModifier;
	if( isShiftPressed &&
						( ke->key() == Qt::Key_Insert || ke->key() == Qt::Key_Enter || ke->key() == Qt::Key_Return ) )
	{
		m_song->insertBar();
	}
	else if( isShiftPressed &&
						( ke->key() == Qt::Key_Delete || ke->key() == Qt::Key_Backspace ) )
	{
		m_song->removeBar();
	}
	else if( ke->key() == Qt::Key_Left )
	{
		tick_t t = m_song->getPlayPos(Song::PlayMode::Song).getTicks() - TimePos::ticksPerBar();
		if( t >= 0 ) { setPlayPosition(t); }
	}
	else if( ke->key() == Qt::Key_Right )
	{
		tick_t t = m_song->getPlayPos(Song::PlayMode::Song).getTicks() + TimePos::ticksPerBar();
		if( t < MaxSongLength ) { setPlayPosition(t); }
	}
	else if( ke->key() == Qt::Key_Home )
	{
		setPlayPosition(0);
	}
	else if( ke->key() == Qt::Key_Delete || ke->key() == Qt::Key_Backspace )
	{
		QVector<selectableObject *> so = selectedObjects();
		for (const auto& selectedClip : so)
		{
			auto clipv = dynamic_cast<ClipView*>(selectedClip);
			clipv->remove();
		}
	}
	else if( ke->key() == Qt::Key_A && ke->modifiers() & Qt::ControlModifier )
	{
		selectAllClips( !isShiftPressed );
	}
	else if( ke->key() == Qt::Key_Escape )
	{
		selectAllClips( false );
	}
	else if (ke->key() == Qt::Key_0 && ke->modifiers() & Qt::ControlModifier)
	{
		m_zoomingModel->reset();
	}
	else
	{
		QWidget::keyPressEvent(ke);
	}
}



void SongEditor::adjustLeftRightScoll(int value)
{
	m_leftRightScroll->setValue(m_leftRightScroll->value()
						- value * DEFAULT_PIXELS_PER_BAR / pixelsPerBar());
}


void SongEditor::wheelEvent( QWheelEvent * we )
{
	const auto posX = we->position().toPoint().x();
	if ((we->modifiers() & Qt::ControlModifier) && (posX > m_trackHeadWidth))
	{
		int x = posX - m_trackHeadWidth;
		// tick based on the mouse x-position where the scroll wheel was used
		int tick = x / pixelsPerBar() * TimePos::ticksPerBar();

		// move zoom slider (pixelsPerBar will change automatically)
		int step = we->modifiers() & Qt::ShiftModifier ? 1 : 5;
		// when Alt is pressed, wheelEvent returns delta for x coordinate (mimics horizontal mouse wheel)
		int direction = (we->angleDelta().y() + we->angleDelta().x()) > 0 ? 1 : -1;
		m_zoomingModel->incValue(step * direction);

		// scroll to zooming around cursor's tick
		int newTick = static_cast<int>(x / pixelsPerBar() * TimePos::ticksPerBar());
		m_leftRightScroll->setValue(m_leftRightScroll->value() + tick - newTick);

		// update timeline
		m_timeLine->setPixelsPerBar(pixelsPerBar());
		// and make sure, all Clip's are resized and relocated
		realignTracks();
	}

	// FIXME: Reconsider if determining orientation is necessary in Qt6.
	else if (std::abs(we->angleDelta().x()) > std::abs(we->angleDelta().y())) // scrolling is horizontal
	{
		adjustLeftRightScoll(we->angleDelta().x());
	}
	else if (we->modifiers() & Qt::ShiftModifier)
	{
		adjustLeftRightScoll(we->angleDelta().y());
	}
	else
	{
		we->ignore();
		return;
	}
	we->accept();
}




void SongEditor::mousePressEvent(QMouseEvent *me)
{
	const auto pos = position(me);
	
	if (allowRubberband())
	{
		//we save the position of scrollbars, mouse position and zooming level
		m_scrollPos = QPoint(m_leftRightScroll->value(), contentWidget()->verticalScrollBar()->value());
		m_origin = contentWidget()->mapFromParent(pos);
		m_rubberbandPixelsPerBar = pixelsPerBar();

		//paint the rubberband
		rubberBand()->setEnabled(true);
		rubberBand()->setGeometry(QRect(m_origin, QSize()));
		rubberBand()->show();

		//the trackView(index) and the time position where the mouse was clicked
		m_rubberBandStartTrackview = trackIndexFromSelectionPoint(pos.y());
		m_rubberbandStartTimePos = timePosAtX(pos.x());
	}
	QWidget::mousePressEvent(me);
}




void SongEditor::mouseMoveEvent(QMouseEvent *me)
{
	m_mousePos = position(me);
	updateRubberband();
	QWidget::mouseMoveEvent(me);
}




void SongEditor::mouseReleaseEvent(QMouseEvent *me)
{
	rubberBand()->hide();
	rubberBand()->setEnabled(false);
	QWidget::mouseReleaseEvent(me);
}




void SongEditor::positionMasterStatus(TextFloat* status, AutomatableSlider* slider)
{
	status->moveGlobal(slider, QPoint(slider->width() + 2, -2));
}

void SongEditor::maybeShowMasterStatus(TextFloat* status, AutomatableSlider* slider)
{
	if (status->isVisible() || m_song->m_loadingProject || !slider->showStatus()) { return; }
	positionMasterStatus(status, slider);
	status->setVisibilityTimeOut(1000);
}

void SongEditor::setMasterVolume( int new_val )
{
	updateMasterVolumeFloat( new_val );
	maybeShowMasterStatus(m_mvsStatus, m_masterVolumeSlider);
	Engine::audioEngine()->setMasterGain( new_val / 100.0f );
}




void SongEditor::showMasterVolumeFloat( void )
{
	positionMasterStatus(m_mvsStatus, m_masterVolumeSlider);
	m_mvsStatus->show();
	updateMasterVolumeFloat( m_song->m_masterVolumeModel.value() );
}




void SongEditor::updateMasterVolumeFloat( int new_val )
{
	m_mvsStatus->setText(tr("Value: %1").arg(formatMasterVolumeDb(new_val)));
}




void SongEditor::hideMasterVolumeFloat( void )
{
	m_mvsStatus->hide();
}




void SongEditor::setMasterPitch( int new_val )
{
	updateMasterPitchFloat( new_val );
	maybeShowMasterStatus(m_mpsStatus, m_masterPitchSlider);
}




void SongEditor::showMasterPitchFloat( void )
{
	positionMasterStatus(m_mpsStatus, m_masterPitchSlider);
	m_mpsStatus->show();
	updateMasterPitchFloat( m_song->m_masterPitchModel.value() );
}




void SongEditor::updateMasterPitchFloat( int new_val )
{
	m_mpsStatus->setText(tr("Value: %1").arg(formatMasterPitchSt(new_val)));
}




void SongEditor::hideMasterPitchFloat( void )
{
	m_mpsStatus->hide();
}




void SongEditor::updateScrollBar(int len)
{
	m_leftRightScroll->setMaximum(len * TimePos::ticksPerBar());
}




static inline void animateScroll( QScrollBar *scrollBar, int newVal, bool smoothScroll )
{
	if( smoothScroll == false )
	{
		scrollBar->setValue( newVal );
	}
	else
	{
		// do smooth scroll animation using QTimeLine
		auto t = scrollBar->findChild<QTimeLine*>();
		if( t == nullptr )
		{
			t = new QTimeLine( 600, scrollBar );
			t->setFrameRange( scrollBar->value(), newVal );
			t->connect( t, SIGNAL(finished()), SLOT(deleteLater()));

			scrollBar->connect( t, SIGNAL(frameChanged(int)), SLOT(setValue(int)));

			t->start();
		}
		else
		{
			// smooth scrolling is still active, therefore just update the end frame
			t->setEndFrame( newVal );
		}
	}
}




void SongEditor::updatePosition()
{
	const TimePos& t = m_timeLine->timeline()->pos();

	if ((m_song->isPlaying() && m_song->m_playMode == Song::PlayMode::Song)
							|| m_scrollBack)
	{
		m_smoothScroll = ConfigManager::inst()->value( "ui", "smoothscroll" ).toInt();
		const int w = width() - trackHeaderWidth()
							- contentWidget()->verticalScrollBar()->width(); // width of right scrollbar
		
		if (m_timeLine->autoScroll() == TimeLineWidget::AutoScrollState::Stepped)
		{
			const auto nextPosition = m_currentPosition + w * TimePos::ticksPerBar() / pixelsPerBar();
			if (t > nextPosition || t < m_currentPosition) 
			{
				animateScroll(m_leftRightScroll, t.getTicks(), m_smoothScroll);
			}
		}
		else if (m_timeLine->autoScroll() == TimeLineWidget::AutoScrollState::Continuous)
		{
			m_leftRightScroll->setValue(std::max(t.getTicks() - w * TimePos::ticksPerBar() / pixelsPerBar() / 2, 0.0f));
		}
		m_scrollBack = false;
	}

	updatePositionLine();
}




void SongEditor::updatePositionLine()
{
	const int x = m_timeLine->markerX(m_timeLine->timeline()->pos());
	const int contentTop = contentWidget() ? contentWidget()->y() : m_timeLine->height();
	if( x >= trackHeaderWidth() - 1 )
	{
		m_positionLine->show();
		m_positionLine->move( x-( m_positionLine->width() - 1 ), contentTop );
	}
	else
	{
		m_positionLine->hide();
	}

	const int trackHeight = totalHeightOfTracks();
	if (m_positionLine->height() != trackHeight) { m_positionLine->setFixedHeight(trackHeight); }
}




int SongEditor::calculatePixelsPerBar() const
{
	// What we need to raise 2 by to get MIN_PIXELS_PER_BAR and MAX_PIXELS_PER_BAR
	static const double stepsInv = 1 / static_cast<double>(ZOOM_STEPS) * (MAX_ZOOM_EXP - MIN_ZOOM_EXP);
	const double exponent = m_zoomingModel->value() * stepsInv + MIN_ZOOM_EXP;

	return static_cast<int>(std::round(std::exp2(exponent)));
}




int SongEditor::calculateZoomSliderValue(int pixelsPerBar) const
{
	// What we need to raise 2 by to get MIN_PIXELS_PER_BAR and MAX_PIXELS_PER_BAR
	const double exponent = std::log2(pixelsPerBar);
	return static_cast<int>(std::round(
		(exponent - MIN_ZOOM_EXP) / (MAX_ZOOM_EXP - MIN_ZOOM_EXP) * ZOOM_STEPS));
}




void SongEditor::zoomingChanged()
{
	int ppb = calculatePixelsPerBar();
	setPixelsPerBar(ppb);

	m_timeLine->setPixelsPerBar(ppb);
	realignTracks();
	updateRubberband();
	m_timeLine->setSnapSize(getSnapSize());

	emit pixelsPerBarChanged(ppb);
}


void SongEditor::selectAllClips( bool select )
{
	QVector<selectableObject *> so = select ? rubberBand()->selectableObjects() : rubberBand()->selectedObjects();
	for( int i = 0; i < so.count(); ++i )
	{
		so.at(i)->setSelected( select );
	}
}




bool SongEditor::allowRubberband() const
{
	return m_mode == EditMode::Select;
}




bool SongEditor::knifeMode() const
{
	return m_mode == EditMode::Knife;
}




int SongEditor::trackIndexFromSelectionPoint(int yPos)
{
	const int contentTop = contentWidget() ? contentWidget()->y() : m_timeLine->height();
	const TrackView * tv = trackViewAt(yPos - contentTop);
	return tv ? indexOfTrackView(tv)
			  : yPos < contentTop ? 0
								  : trackViews().count();
}




int SongEditor::indexOfTrackView(const TrackView *tv)
{
	return static_cast<int>(std::distance(trackViews().begin(),
										  std::find(trackViews().begin(), trackViews().end(), tv)));
}

TimePos SongEditor::timePosAtX(int x) const
{
	return TimePos((x - m_trackHeadWidth) / pixelsPerBar() * TimePos::ticksPerBar())
		+ m_currentPosition;
}




ComboBoxModel *SongEditor::snappingModel() const
{
	return m_snappingModel;
}




SongEditorWindow::SongEditorWindow(Song* song) :
	Editor(false, false),
	m_editor(new SongEditor(song)),
	m_snapSizeLabel( new QLabel( m_toolBar ) )
{
	setWindowTitle( tr( "Song Editor" ) );
	setWindowIcon( embed::getIconPixmap( "songeditor" ) );

	setCentralWidget(m_editor);
	setAcceptDrops(true);
	m_toolBar->setAcceptDrops(true);
	connect(m_toolBar, SIGNAL(dragEntered(QDragEnterEvent*)), m_editor, SLOT(dragEnterEvent(QDragEnterEvent*)));
	connect(m_toolBar, SIGNAL(dropped(QDropEvent*)), m_editor, SLOT(dropEvent(QDropEvent*)));

	// Set up buttons
	m_playAction->setToolTip(tr("Play song (Space)"));
	m_stopAction->setToolTip(tr( "Stop song (Space)" ));
	m_sessionRecordAction = new QAction(embed::getIconPixmap("record"), tr("Record"), this);
	m_sessionRecordAction->setObjectName(QStringLiteral("sessionRecordButton"));
	m_sessionRecordAction->setCheckable(false);
	m_sessionRecordAction->setToolTip(tr("Arm tracks before recording"));
	m_toolBar->insertAction(m_stopAction, m_sessionRecordAction);
	connect(m_sessionRecordAction, &QAction::triggered, this, [this] {
		auto* song = Engine::getSong();
		if (song->recording().isActive()) { song->stop(); }
		else { song->recording().start(RecordingSession::ArmMode::Immediate); }
	});
	m_sessionRecordButton = qobject_cast<QToolButton*>(m_toolBar->widgetForAction(m_sessionRecordAction));
	if (m_sessionRecordButton)
	{
		m_sessionRecordButton->setContextMenuPolicy(Qt::CustomContextMenu);
		m_sessionRecordButton->setStyleSheet(QStringLiteral(
			"QToolButton[armed=\"true\"] {"
			" border: 1px solid rgba(198, 40, 40, 45%);"
			" border-radius: 4px;"
			" background: qradialgradient(cx:0.5, cy:0.5, radius:0.85, fx:0.5, fy:0.5,"
			" stop:0 rgba(198, 40, 40, 34%), stop:0.55 rgba(198, 40, 40, 16%),"
			" stop:1 rgba(198, 40, 40, 0%)); }"
			"QToolButton[recording=\"true\"] {"
			" border: 1px solid rgba(198, 40, 40, 80%);"
			" border-radius: 4px;"
			" background: qradialgradient(cx:0.5, cy:0.5, radius:0.85, fx:0.5, fy:0.5,"
			" stop:0 rgba(158, 58, 58, 90%), stop:0.6 rgba(158, 58, 58, 55%),"
			" stop:1 rgba(158, 58, 58, 12%)); }"));
		connect(m_sessionRecordButton, &QToolButton::customContextMenuRequested, this, [this](const QPoint& pos) {
			QMenu menu(m_sessionRecordButton);
			menu.addAction(tr("Record after countdown"), this, [] {
				Engine::getSong()->recording().start(RecordingSession::ArmMode::CountIn);
			});
			menu.addAction(tr("Record upon detected input"), this, [] {
				Engine::getSong()->recording().start(RecordingSession::ArmMode::InputTrigger);
			});
			menu.exec(m_sessionRecordButton->mapToGlobal(pos));
		});
	}
	m_recordingOverlay = MainWindow::createRecordingStatusOverlay(m_editor);
	connect(song, &Song::recordingStateChanged, this, &SongEditorWindow::updateRecordingStatus);
	connect(getGUI()->mainWindow(), &MainWindow::periodicUpdate, this, &SongEditorWindow::updateRecordingStatus);
	updateRecordingStatus();
	connect(song, &Song::recordingStateChanged, this, [this] {
		const auto capturing = Engine::getSong()->recording().isCapturing();
		m_editor->timeLine()->setRecording(capturing);
		m_editor->positionLine()->setRecording(capturing);
	});


	// Track actions
	auto addSongAction = [&](DropToolBar* bar, const char* icon, const QString& text,
		QObject* receiver, const char* slot, const QString& toolTip = QString()) {
		auto* action = new QAction(embed::getIconPixmap(icon), text, this);
		if (!toolTip.isEmpty())
		{
			action->setToolTip(toolTip);
		}
		bar->addAction(action);
		connect(action, SIGNAL(triggered()), receiver, slot);
	};
	DropToolBar *trackActionsToolBar = addDropToolBarToTop(tr("Track actions"));
	auto* addInstrumentAction = new QAction(embed::getIconPixmap("instrument_track"), tr("+ Instrument"), this);
	addInstrumentAction->setToolTip(tr("Open the Instrument Plugins browser tab to add an instrument track"));
	connect(addInstrumentAction, &QAction::triggered, this, []() {
		openSideBarTab(getGUI() ? getGUI()->mainWindow() : nullptr, tr("Instrument Plugins"));
	});
	trackActionsToolBar->addAction(addInstrumentAction);
	addSongAction(trackActionsToolBar, "add_pattern_track", tr("Add pattern track"), m_editor->m_song, SLOT(addPatternTrack()));
	auto* addSampleAction = new QAction(embed::getIconPixmap("add_sample_track"), tr("+ Sample"), this);
	addSampleAction->setToolTip(tr("Open the Samples browser tab to add a sample track"));
	connect(addSampleAction, &QAction::triggered, this, []() {
		openSideBarTab(getGUI() ? getGUI()->mainWindow() : nullptr, tr("Samples"));
	});
	trackActionsToolBar->addAction(addSampleAction);
	addSongAction(trackActionsToolBar, "add_automation", tr("Add automation track"), m_editor->m_song, SLOT(addAutomationTrack()));

	// Edit actions
	DropToolBar *editActionsToolBar = addDropToolBarToTop(tr("Edit actions"));
	m_editModeGroup = new ActionGroup(this);
	const struct EditModeAction { const char* icon; QString text; QString toolTip; SongEditor::EditMode mode; } editModeActions[] = {
		{"edit_draw", tr("Draw mode"), tr("Draw mode — click or drag to create and move clips"), SongEditor::EditMode::Draw},
		{"edit_knife", tr("Knife mode"), tr("Knife mode — click a clip to split it at the cursor"), SongEditor::EditMode::Knife},
		{"edit_select", tr("Select mode"), tr("Select mode — drag a box to select clips (Ctrl+A select all, Del delete, Esc clear)"), SongEditor::EditMode::Select},
	};
	for (const auto& item : editModeActions)
	{
		auto* action = m_editModeGroup->addAction(embed::getIconPixmap(item.icon), item.text);
		action->setToolTip(item.toolTip);
		if (item.mode == SongEditor::EditMode::Draw) { action->setChecked(true); }
		connect(action, &QAction::triggered, m_editor, [editor = m_editor, mode = item.mode] {
			editor->setEditMode(mode);
		});
		editActionsToolBar->addAction(action);
	}

	DropToolBar *timeLineToolBar = addDropToolBarToTop(tr("Timeline controls"));
	m_editor->m_timeLine->addToolButtons(timeLineToolBar);

	DropToolBar *insertActionsToolBar = addDropToolBarToTop(tr("Bar insert controls"));
	addSongAction(insertActionsToolBar, "insert_bar", tr("Insert bar"), song, SLOT(insertBar()),
		tr("Insert a bar at the playhead, shifting clips starting at or after the playhead right by one bar (Shift+Enter / Shift+Insert)"));
	addSongAction(insertActionsToolBar, "remove_bar", tr("Remove bar"), song, SLOT(removeBar()),
		tr("Remove a bar at the playhead, shifting clips starting at or after the playhead left by one bar (Shift+Backspace / Shift+Delete)"));

	const int toolbarButtonHeight = (m_toolBar && m_playAction && m_toolBar->widgetForAction(m_playAction))
		? m_toolBar->widgetForAction(m_playAction)->sizeHint().height()
		: 36;

	auto makeToolLabel = [&](const char* icon) {
		auto* label = new QLabel(m_toolBar);
		label->setPixmap(embed::getIconPixmap(icon));
		label->setAlignment(Qt::AlignCenter);
		label->setFixedHeight(toolbarButtonHeight);
		label->setContentsMargins(2, 0, 2, 0);
		return label;
	};

	DropToolBar *zoomToolBar = addDropToolBarToTop(tr("Zoom controls"));

	// Set slider zoom
	m_zoomingSlider = new AutomatableSlider(m_toolBar, tr("Zoom"));
	m_zoomingSlider->setModel(m_editor->m_zoomingModel);
	m_zoomingSlider->setOrientation(Qt::Horizontal);
	m_zoomingSlider->setPageStep(1);
	m_zoomingSlider->setFocusPolicy(Qt::NoFocus);
	m_zoomingSlider->setFixedSize(100, 26);
	m_zoomingSlider->setToolTip(tr("Zoom"));
	m_zoomingSlider->setContextMenuPolicy(Qt::NoContextMenu);
	connect(m_editor->m_zoomingModel, SIGNAL(dataChanged()), this, SLOT(updateSnapLabel()));

	zoomToolBar->addWidget(makeToolLabel("zoom"));
	zoomToolBar->addWidget(m_zoomingSlider);

	DropToolBar *snapToolBar = addDropToolBarToTop(tr("Snap controls"));

	//Set up quantization/snapping selector
	m_snappingComboBox = new ComboBox( m_toolBar );
	m_snappingComboBox->setFixedSize( 80, ComboBox::DEFAULT_HEIGHT );
	m_snappingComboBox->setModel(m_editor->m_snappingModel);
	m_snappingComboBox->setToolTip(tr("Clip snapping size"));
	connect(m_editor->snappingModel(), SIGNAL(dataChanged()), this, SLOT(updateSnapLabel()));

	m_setProportionalSnapAction = new QAction(embed::getIconPixmap("proportional_snap"),
											 tr("Toggle proportional snap on/off"), this);
	m_setProportionalSnapAction->setToolTip(tr("Proportional Snap — automatically scales grid snap divisions as you zoom in or out"));
	m_setProportionalSnapAction->setCheckable(true);
	m_setProportionalSnapAction->setChecked(false);
	connect(m_setProportionalSnapAction, SIGNAL(triggered()), m_editor, SLOT(toggleProportionalSnap()));
	connect(m_setProportionalSnapAction, SIGNAL(triggered()), this, SLOT(updateSnapLabel()));

	snapToolBar->addWidget(makeToolLabel("quantize"));
	snapToolBar->addWidget( m_snappingComboBox );
	snapToolBar->addSeparator();
	snapToolBar->addAction( m_setProportionalSnapAction );

	snapToolBar->addSeparator();
	m_snapSizeLabel->setFont(theme::tabularMonoFont(theme::FontSizeCaption));
	snapToolBar->addWidget( m_snapSizeLabel );

	if (getGUI() && getGUI()->mainWindow() && getGUI()->mainWindow()->sessionController())
	{
		connect(getGUI()->mainWindow()->sessionController(),
			&ProjectSessionController::projectReady,
			this,
			[this](const ProjectTransitionResult&)
			{
				adjustUiAfterProjectLoad();
			});
	}
	connect(this, SIGNAL(resized()), m_editor, SLOT(updatePositionLine()));
}

QSize SongEditorWindow::sizeHint() const
{
	return {900, 300};
}

void SongEditorWindow::updateSnapLabel(){
	if (m_setProportionalSnapAction->isChecked())
	{
		m_snapSizeLabel->setText(QString("Snap: ") + m_editor->getSnapSizeString());
		m_snappingComboBox->setToolTip(tr("Base snapping size"));
	}
	else
	{
		m_snappingComboBox->setToolTip(tr("Clip snapping size"));
		m_snapSizeLabel->clear();
	}
}




void SongEditorWindow::syncEditMode(){
	m_editModeGroup->checkedAction()->trigger();
}




void SongEditorWindow::resizeEvent(QResizeEvent *event)
{
	emit resized();
	updateRecordingStatus();
}


void SongEditorWindow::changeEvent(QEvent *event)
{
	QWidget::changeEvent(event);
	if (event->type() == QEvent::WindowStateChange)
	{
		m_editor->realignTracks();
	}
}


void SongEditorWindow::play()
{
	emit playTriggered();
	if( Engine::getSong()->playMode() != Song::PlayMode::Song )
	{
		Engine::getSong()->playSong();
	}
	else
	{
		Engine::getSong()->togglePause();
	}
}


void SongEditorWindow::stop()
{
	auto pianoRoll = getGUI()->pianoRoll();
	if (Engine::getSong()->recording().isActive()) { Engine::getSong()->stop(); }
	else if (pianoRoll->isRecording()) { pianoRoll->stop(); }
	else { m_editor->m_song->stop(); }
	m_editor->m_timeLine->setRecording(false);
	m_editor->m_positionLine->setRecording(false);
}


void SongEditorWindow::updateRecordingStatus()
{
	auto* song = Engine::getSong();
	if (!song || !m_recordingOverlay || !m_sessionRecordAction) { return; }
	const auto armed = song->recording().armedCount() > 0;
	const auto active = song->recording().isActive();
	const auto recording = song->recording().isCapturing();
	const auto canRecordOrStop = armed || active;
	if (m_sessionRecordAction->isEnabled() != canRecordOrStop)
	{
		m_sessionRecordAction->setEnabled(canRecordOrStop);
	}
	if (m_sessionRecordButton)
	{
		if (m_sessionRecordButton->isEnabled() != canRecordOrStop)
		{
			m_sessionRecordButton->setEnabled(canRecordOrStop);
		}
		const bool recordingChanged = m_sessionRecordButton->property("recording").toBool() != recording;
		if (m_sessionRecordButton->property("armed").toBool() != armed || recordingChanged)
		{
			m_sessionRecordButton->setProperty("armed", armed);
			m_sessionRecordButton->setProperty("recording", recording);
			m_sessionRecordButton->style()->unpolish(m_sessionRecordButton);
			m_sessionRecordButton->style()->polish(m_sessionRecordButton);
			m_sessionRecordButton->setDown(recording);
		}
	}
	const QString tip = active ? tr("Stop recording") : armed ?
		tr("Record armed tracks now. Right-click for countdown or input-trigger options.") :
		tr("Arm one or more tracks before recording.");
	if (m_sessionRecordAction->toolTip() != tip) { m_sessionRecordAction->setToolTip(tip); }
	MainWindow::updateRecordingOverlay(m_recordingOverlay, m_editor);
}




void SongEditorWindow::adjustUiAfterProjectLoad()
{
	// make sure to bring us to front as the song editor is the central
	// widget in a song and when just opening a song in order to listen to
	// it, it's very annoying to manually bring up the song editor each time
	getGUI()->mainWindow()->workspace()->setActiveSubWindow(
			qobject_cast<QMdiSubWindow *>( parentWidget() ) );
	m_editor->scrolled(0);
}


} // namespace mxm::gui
