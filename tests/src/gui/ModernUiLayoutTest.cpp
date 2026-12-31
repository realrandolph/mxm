/*
 * ModernUiLayoutTest.cpp - verify stable SideBar navigation, SideBarWidget
 * header actions, and procedural Neo-Machina widgets under Qt 6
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

#include <algorithm>
#include <cmath>
#include <memory>
#include <vector>

#include <QCheckBox>
#include <QComboBox>
#include <QDir>
#include <QHBoxLayout>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QMdiArea>
#include <QPushButton>
#include <QScrollBar>
#include <QSet>
#include <QSignalSpy>
#include <QSplitter>
#include <QTest>
#include <QFileSystemModel>
#include <QItemSelectionModel>
#include <QTemporaryDir>
#include <QToolButton>
#include <QTreeView>
#include <QTreeWidget>
#include <QVBoxLayout>
#include <QWidget>

#include "AudioChannelLayout.h"
#include "AutomatableModel.h"
#include "ComboBox.h"
#include "ComboBoxModel.h"
#include "ControlLayout.h"
#include "Engine.h"
#include "ExternalModificationBar.h"
#include "Knob.h"
#include "LcdSpinBox.h"
#include "LcdWidget.h"
#include "LedCheckBox.h"
#include "MainWindow.h"
#include "MxmBridge.h"
#include "FileBrowser.h"
#include "MultiFolderDialog.h"
#include "MxmPluginBridge.h"
#include "NeoMultiSwitch.h"
#include "NeoSlider.h"
#include "PluginParameterPanel.h"
#include "ProjectImportReportDialog.h"
#include "ProjectImportService.h"
#include "SideBar.h"
#include "SideBarWidget.h"
#include "Song.h"
#include "SubWindow.h"
#include "SurroundPannerWidget.h"
#include "TrackContainer.h"
#include "TrackContainerView.h"
#include "UiTheme.h"
#include "WorkspaceLayout.h"

using namespace mxm;
using namespace mxm::gui;

namespace
{

QPixmap makeTestIcon()
{
	QImage img(16, 16, QImage::Format_ARGB32_Premultiplied);
	img.fill(QColor(0x2e, 0xe6, 0xd6));
	return QPixmap::fromImage(img);
}

} // namespace

class ModernUiLayoutTest : public QObject
{
	Q_OBJECT

private slots:
	void initTestCase()
	{
		Engine::init(true);
	}

	void cleanupTestCase()
	{
		Engine::destroy();
	}

	void sideBarNavigationStaysFixedAndPersistentlyLabeled()
	{
		QWidget host;
		auto* layout = new QHBoxLayout(&host);
		layout->setContentsMargins(0, 0, 0, 0);
		layout->setSpacing(0);

		auto* sideBar = new SideBar(Qt::Vertical, &host, false);
		auto* splitter = new QSplitter(Qt::Horizontal, &host);

		const QStringList titles = {
			QStringLiteral("Favorites"),
			QStringLiteral("Instrument Plugins"),
			QStringLiteral("Projects"),
			QStringLiteral("Samples"),
			QStringLiteral("Presets"),
		};

		QList<SideBarWidget*> panels;
		for (const QString& title : titles)
		{
			auto* panel = new SideBarWidget(title, makeTestIcon(), splitter);
			// Verify #31 header action slot accepts custom panel actions cleanly
			auto* addFolderBtn = new QPushButton(QStringLiteral("+"), panel);
			panel->addHeaderActionWidget(addFolderBtn);
			sideBar->appendTab(panel);
			panels.append(panel);
		}

		auto* workspacePlaceholder = new QWidget(splitter);
		workspacePlaceholder->setMinimumSize(400, 300);

		layout->addWidget(sideBar);
		layout->addWidget(splitter, 1);
		host.resize(1200, 760);
		host.show();
		QVERIFY(QTest::qWaitForWindowExposed(&host));
		QCoreApplication::processEvents();

		const auto& buttons = sideBar->tabButtons();
		QCOMPARE(buttons.size(), titles.size());

		// Every destination must display its title persistently before any selection
		QList<QRect> initialRects;
		for (int i = 0; i < buttons.size(); ++i)
		{
			QVERIFY(buttons[i]->isVisible());
			QCOMPARE(buttons[i]->text(), titles[i]);
			QCOMPARE(buttons[i]->toolButtonStyle(), Qt::ToolButtonTextBesideIcon);
			QVERIFY(buttons[i]->width() >= 100);
			QVERIFY(buttons[i]->height() >= 30);
			initialRects.append(buttons[i]->geometry());
			QVERIFY(!panels[i]->isVisible());
		}

		// Selecting each browser must switch panel visibility WITHOUT moving/reflowing any button
		for (int activeIdx = 0; activeIdx < buttons.size(); ++activeIdx)
		{
			buttons[activeIdx]->click();
			QCoreApplication::processEvents();

			QCOMPARE(sideBar->activeWidget(), panels[activeIdx]);
			for (int i = 0; i < buttons.size(); ++i)
			{
				QCOMPARE(buttons[i]->geometry(), initialRects[i]);
				QCOMPARE(buttons[i]->toolButtonStyle(), Qt::ToolButtonTextBesideIcon);
				QCOMPARE(buttons[i]->isChecked(), i == activeIdx);
				QCOMPARE(panels[i]->isVisible(), i == activeIdx);
			}
		}

		// Clicking the active tab again collapses the panel while keeping rail geometry invariant
		buttons.last()->click();
		QCoreApplication::processEvents();
		QCOMPARE(sideBar->activeWidget(), nullptr);
		for (int i = 0; i < buttons.size(); ++i)
		{
			QCOMPARE(buttons[i]->geometry(), initialRects[i]);
			QVERIFY(!panels[i]->isVisible());
		}
	}

	void externalModificationBarShowsWarningAndActions()
	{
		QWidget host;
		auto* layout = new QVBoxLayout(&host);
		auto* bar = new ExternalModificationBar(&host);
		layout->addWidget(bar);
		host.resize(900, 120);
		host.show();
		QVERIFY(QTest::qWaitForWindowExposed(&host));
		QCoreApplication::processEvents();

		QVERIFY(!bar->isVisible());
		QVERIFY(!bar->isWarningShown());
		bar->showWarning(QStringLiteral("The project file \"demo.mmp\" was modified on disk outside MXM."));
		QCoreApplication::processEvents();
		QVERIFY(bar->isVisible());
		QVERIFY(bar->isWarningShown());
		QVERIFY(bar->message().contains(QStringLiteral("demo.mmp")));

		auto* cue = bar->findChild<QLabel*>(QStringLiteral("externalModificationCue"));
		auto* switchButton = bar->findChild<QPushButton*>(QStringLiteral("externalModificationSwitchButton"));
		auto* dismissButton = bar->findChild<QPushButton*>(QStringLiteral("externalModificationDismissButton"));
		QVERIFY(cue != nullptr);
		QVERIFY(switchButton != nullptr);
		QVERIFY(dismissButton != nullptr);
		QVERIFY(cue->text().contains(QStringLiteral("WARN")));
		QVERIFY(!switchButton->accessibleName().isEmpty());
		QVERIFY(!switchButton->toolTip().isEmpty());
		QVERIFY(!dismissButton->accessibleName().isEmpty());
		QVERIFY(switchButton->isVisible());

		QSignalSpy switchSpy(bar, &ExternalModificationBar::switchToDiskRequested);
		QSignalSpy dismissSpy(bar, &ExternalModificationBar::dismissRequested);
		switchButton->click();
		dismissButton->click();
		QCOMPARE(switchSpy.count(), 1);
		QCOMPARE(dismissSpy.count(), 1);

		bar->setBusy(true);
		QVERIFY(!switchButton->isEnabled());
		QVERIFY(!dismissButton->isEnabled());
		bar->setBusy(false);
		QVERIFY(switchButton->isEnabled());

		bar->showWarning(QStringLiteral("Project file is missing."), false);
		QVERIFY(!switchButton->isVisible());
		bar->hideWarning();
		QVERIFY(!bar->isVisible());
		QVERIFY(!bar->isWarningShown());
	}

	void proceduralNeonWidgetsRenderCleanly()
	{
		QWidget host;
		auto* layout = new QHBoxLayout(&host);

		auto* lcd = new LcdWidget(3, QStringLiteral("19amber"), &host, QStringLiteral("Tempo"));
		lcd->setLabel(QStringLiteral("TEMPO"));
		lcd->setValue(128);
		layout->addWidget(lcd);

		FloatModel knobModel(0.65f, 0.0f, 1.0f, 0.01f, nullptr, QStringLiteral("Cutoff"));
		auto* knob = new Knob(KnobType::Bright26, QStringLiteral("CUTOFF"), &host);
		knob->setModel(&knobModel);
		layout->addWidget(knob);

		BoolModel ledModel(true, nullptr, QStringLiteral("Active"));
		auto* led = new LedCheckBox(QStringLiteral("ACTIVE"), &host, QStringLiteral("Active"), LedCheckBox::LedColor::Green, false);
		led->setModel(&ledModel);
		layout->addWidget(led);

		host.show();
		QVERIFY(QTest::qWaitForWindowExposed(&host));
		QCoreApplication::processEvents();

		for (QWidget* w : {static_cast<QWidget*>(lcd), static_cast<QWidget*>(knob), static_cast<QWidget*>(led)})
		{
			QVERIFY(w->width() > 10);
			QVERIFY(w->height() > 10);
			const QPixmap shot = w->grab();
			QVERIFY(!shot.isNull());
			QVERIFY(shot.width() > 0 && shot.height() > 0);
		}
	}

	void semanticRolesContrastCvdAndResponsiveSurround712()
	{
		// Verify semantic roles have distinct cues and WCAG-compliant contrast against dark chassis.
		const QColor bg = theme::chassisBg();
		QVERIFY(theme::contrastRatio(theme::textPrimary(), bg) >= 7.0);
		QVERIFY(theme::contrastRatio(theme::textSecondary(), bg) >= 4.5);

		const theme::SemanticState states[] = {
			theme::SemanticState::Selection,
			theme::SemanticState::Focus,
			theme::SemanticState::Active,
			theme::SemanticState::Armed,
			theme::SemanticState::Muted,
			theme::SemanticState::Bypassed,
			theme::SemanticState::Warning,
			theme::SemanticState::Error
		};
		for (theme::SemanticState st : states)
		{
			const QColor c = theme::semanticColor(st);
			QVERIFY2(theme::contrastRatio(c, bg) >= 3.0,
				qPrintable(QStringLiteral("Low contrast for state cue %1").arg(theme::semanticStateCue(st))));
			QVERIFY(!theme::semanticStateCue(st).isEmpty());
			// Verify contrast remains >= 3.0 under both deuteranopia and protanopia simulations.
			QVERIFY(theme::contrastRatio(theme::simulateDeuteranopia(c), theme::simulateDeuteranopia(bg)) >= 3.0);
			QVERIFY(theme::contrastRatio(theme::simulateProtanopia(c), theme::simulateProtanopia(bg)) >= 3.0);
		}

		// Verify 7.1.2 SurroundPannerWidget renders cleanly across compact and wide form factors.
		FloatModel panX(0.f, -100.f, 100.f, 0.1f);
		FloatModel panY(0.f, -100.f, 100.f, 0.1f);
		FloatModel lfe(35.f, 0.f, 100.f, 0.1f);
		FloatModel panZ(75.f, 0.f, 100.f, 0.1f);

		SurroundPannerWidget panner;
		panner.setChannelLayout(AudioChannelLayout::surround712());
		panner.setModels(&panX, &panY, &lfe, &panZ);
		for (const QSize& sz : {QSize(224, 160), QSize(360, 160)})
		{
			panner.resize(sz);
			panner.show();
			QCoreApplication::processEvents();
			const QPixmap shot = panner.grab();
			QVERIFY(!shot.isNull());
			QCOMPARE(shot.size(), sz);
		}
	}

	void controlGridAndBoundedScrollArea()
	{
		// 1. Small control set: single aligned row, compact sizeHint, no scrollbar needed.
		{
			ControlScrollArea scroll;
			auto* container = new QWidget;
			auto* grid = new ControlLayout(container);
			QList<QWidget*> items;
			for (int i = 0; i < 4; ++i)
			{
				auto* cell = new QLabel(QStringLiteral("P%1").arg(i), container);
				cell->setObjectName(QStringLiteral("Param %1").arg(i));
				cell->setFixedSize(64, 48);
				grid->addWidget(cell);
				items.push_back(cell);
			}
			scroll.setWidget(container);
			const QSize hint = scroll.sizeHint();
			QVERIFY(hint.height() < ControlScrollArea::DefaultMaxHeight);
			scroll.resize(hint);
			scroll.show();
			QVERIFY(QTest::qWaitForWindowExposed(&scroll));
			QCoreApplication::processEvents();
			QCOMPARE(scroll.verticalScrollBar()->maximum(), 0);
			// All 4 items fit on row 0 with aligned bottom baseline and ascending X positions.
			for (int i = 1; i < items.size(); ++i)
			{
				QCOMPARE(items[i]->y(), items[0]->y());
				QVERIFY(items[i]->x() > items[i - 1]->x());
			}
		}

		// 2. Large control bank: bounded default height with vertical scrollbar, filterable.
		{
			ControlScrollArea scroll;
			auto* container = new QWidget;
			auto* grid = new ControlLayout(container);
			for (int i = 0; i < 40; ++i)
			{
				auto* cell = new QLabel(QStringLiteral("C%1").arg(i), container);
				cell->setObjectName(QStringLiteral("Detune %1").arg(i, 2, 10, QLatin1Char('0')));
				cell->setFixedSize(68, 48);
				grid->addWidget(cell);
			}
			scroll.setWidget(container);
			const QSize hint = scroll.sizeHint();
			QCOMPARE(hint.height(), ControlScrollArea::DefaultMaxHeight);
			QCOMPARE(scroll.minimumSizeHint().height(), ControlScrollArea::MinViewportHeight);

			scroll.resize(hint);
			scroll.show();
			QVERIFY(QTest::qWaitForWindowExposed(&scroll));
			QCoreApplication::processEvents();
			QVERIFY(scroll.verticalScrollBar()->maximum() > 0);

			// Filtering down to a couple controls shrinks content so scrollbar disappears.
			grid->setFilterText(QStringLiteral("Detune 01"));
			QCoreApplication::processEvents();
			QCOMPARE(scroll.verticalScrollBar()->maximum(), 0);
		}
	}

	void pluginParameterPanelGroupedAndBatched()
	{
		struct MockBridgePlugin : bridge::IPlugin
		{
			std::vector<bridge::ParameterInfo> params;

			bool isValid() const override { return true; }
			QString name() const override { return QStringLiteral("MockSynth"); }
			bool initialize(double, int32_t) override { return true; }
			int32_t audioBusCount(bridge::BusDirection dir) const override
			{
				return dir == bridge::BusDirection::Output ? 1 : 0;
			}
			bool audioBusInfo(bridge::BusDirection dir, int32_t index, bridge::AudioBusInfo& out) const override
			{
				if (dir != bridge::BusDirection::Output || index != 0) { return false; }
				out = {0, QStringLiteral("Main"), 2, true, QStringLiteral("output.main"), AudioChannelLayout::stereo()};
				return true;
			}
			int audioInputCount() const override { return 0; }
			int audioOutputCount() const override { return 2; }
			void process(float* const*, float* const*, int32_t, const bridge::ProcessContext&) override {}
			int32_t parameterCount() const override { return static_cast<int32_t>(params.size()); }
			bool parameterInfo(int32_t index, bridge::ParameterInfo& out) const override
			{
				if (index < 0 || index >= static_cast<int32_t>(params.size())) { return false; }
				out = params[static_cast<std::size_t>(index)];
				return true;
			}
		};

		// 1. Small flat bridge plugin (4 params): no search box, no group dropdown, no scrollbar.
		{
			auto mock = std::make_unique<MockBridgePlugin>();
			for (int i = 0; i < 4; ++i)
			{
				bridge::ParameterInfo info;
				info.id = static_cast<uint32_t>(i);
				info.name = QStringLiteral("Gain %1").arg(i);
				info.flags = bridge::ParameterInfo::CanAutomate;
				mock->params.push_back(info);
			}
			Model owner(nullptr);
			MxmPluginBridge bridge(&owner, std::move(mock));
			bridge.init();

			PluginParameterPanel panel(&bridge);
			QVERIFY(!panel.searchEdit()->isVisibleTo(&panel));
			QVERIFY(!panel.groupCombo()->isVisibleTo(&panel));
			QCOMPARE(panel.totalParameterCount(), 4);
			QCOMPARE(panel.renderedParameterCount(), 4);
			QVERIFY(panel.scrollArea()->sizeHint().height() < ControlScrollArea::DefaultMaxHeight);

			panel.resize(panel.sizeHint());
			panel.show();
			QVERIFY(QTest::qWaitForWindowExposed(&panel));
			QCoreApplication::processEvents();
			QCOMPARE(panel.scrollArea()->verticalScrollBar()->maximum(), 0);
		}

		// 2. Massive grouped VST3-style plugin (2500 params across 5 groups):
		//    lazy batching caps initial widgets, preserves group order, bounds height,
		//    and narrows cleanly by group or search text.
		{
			const QStringList groupNames = {
				QStringLiteral("Oscillator 1"),
				QStringLiteral("Filter"),
				QStringLiteral("Envelope"),
				QStringLiteral("LFO"),
				QStringLiteral("Effects")
			};
			auto mock = std::make_unique<MockBridgePlugin>();
			mock->params.reserve(2500);
			for (int i = 0; i < 2500; ++i)
			{
				bridge::ParameterInfo info;
				info.id = static_cast<uint32_t>(i);
				info.group = groupNames[i / 500];
				info.name = QStringLiteral("%1 Param %2").arg(info.group).arg(i % 500, 3, 10, QLatin1Char('0'));
				info.flags = bridge::ParameterInfo::CanAutomate;
				info.stepCount = (i % 17 == 0) ? 1 : ((i % 19 == 0) ? 8 : 0);
				mock->params.push_back(info);
			}
			Model owner(nullptr);
			MxmPluginBridge bridge(&owner, std::move(mock));
			bridge.init();

			PluginParameterPanel panel(&bridge);
			QCOMPARE(panel.totalParameterCount(), 2500);
			QCOMPARE(panel.matchedParameterCount(), 2500);
			QCOMPARE(panel.renderedParameterCount(), PluginParameterPanel::DefaultBatchSize);
			QCOMPARE(panel.groups(), groupNames);
			QVERIFY(panel.searchEdit()->isVisibleTo(&panel));
			QVERIFY(panel.groupCombo()->isVisibleTo(&panel));
			QCOMPARE(panel.scrollArea()->sizeHint().height(), ControlScrollArea::DefaultMaxHeight);

			panel.resize(panel.sizeHint());
			panel.show();
			QVERIFY(QTest::qWaitForWindowExposed(&panel));
			QCoreApplication::processEvents();
			QVERIFY(panel.scrollArea()->verticalScrollBar()->maximum() > 0);

			// Selecting a specific group filters immediately to that group's 500 params.
			panel.setGroupFilter(QStringLiteral("Filter"));
			QCoreApplication::processEvents();
			QCOMPARE(panel.matchedParameterCount(), 500);
			QCOMPARE(panel.renderedParameterCount(), PluginParameterPanel::DefaultBatchSize);

			// Expanding batch loads additional widgets on demand.
			panel.showMore();
			QCoreApplication::processEvents();
			QCOMPARE(panel.renderedParameterCount(), PluginParameterPanel::DefaultBatchSize * 2);

			// Narrowing via search text drops straight to 1 matching parameter with no scrollbar.
			panel.setFilterText(QStringLiteral("Filter Param 042"));
			QCoreApplication::processEvents();
			QCOMPARE(panel.matchedParameterCount(), 1);
			QCOMPARE(panel.renderedParameterCount(), 1);
			QCOMPARE(panel.scrollArea()->verticalScrollBar()->maximum(), 0);
		}
	}

	void semanticGroupsAndSpatialArrangement()
	{
		struct SemanticMockPlugin : bridge::IPlugin
		{
			std::vector<bridge::ParameterInfo> params;

			bool isValid() const override { return true; }
			QString name() const override { return QStringLiteral("SemanticSynth"); }
			bool initialize(double, int32_t) override { return true; }
			int32_t audioBusCount(bridge::BusDirection dir) const override
			{
				return dir == bridge::BusDirection::Output ? 1 : 0;
			}
			bool audioBusInfo(bridge::BusDirection dir, int32_t index,
				bridge::AudioBusInfo& out) const override
			{
				if (dir != bridge::BusDirection::Output || index != 0) { return false; }
				out = {0, QStringLiteral("Main"), 2, true,
					QStringLiteral("output.main"), AudioChannelLayout::stereo()};
				return true;
			}
			int audioInputCount() const override { return 0; }
			int audioOutputCount() const override { return 2; }
			void process(float* const*, float* const*, int32_t,
				const bridge::ProcessContext&) override {}
			int32_t parameterCount() const override
			{
				return static_cast<int32_t>(params.size());
			}
			bool parameterInfo(int32_t index, bridge::ParameterInfo& out) const override
			{
				if (index < 0 || index >= static_cast<int32_t>(params.size())) { return false; }
				out = params[static_cast<std::size_t>(index)];
				return true;
			}
			QString formatParameterValue(uint32_t id, float norm) const override
			{
				if (id == 100 || id == 101 || id == 102 || id == 103 ||
					id == 104 || id == 105 || id == 112)
				{
					return QStringLiteral("%1 %").arg(norm * 100.0f, 0, 'f', 1);
				}
				if (id == 106 || id == 107)
				{
					return QStringLiteral("%1 ms").arg(norm * 1000.0f, 0, 'f', 1);
				}
				if (id == 108 || id == 110)
				{
					static const char* shapes[] = {"Linear", "Convex", "Concave"};
					return QString::fromLatin1(shapes[std::clamp(
						static_cast<int>(std::lround(norm * 2.0f)), 0, 2)]);
				}
				if (id == 120 || id == 121 || id == 122 || id == 123 ||
					id == 124 || id == 125)
				{
					return QStringLiteral("%1 dB").arg(-48.0f + norm * 48.0f, 0, 'f', 1);
				}
				if (id == 126 || id == 127 || id == 128)
				{
					return norm < 0.5f ? QStringLiteral("Off") : QStringLiteral("Reverb");
				}
				return {};
			}
		};

		// Ungrouped plugin: semantic categories, repeated name-family sections,
		// and contiguous vertical sliders within a family.
		{
			auto mock = std::make_unique<SemanticMockPlugin>();
			auto addParam = [&mock](uint32_t id, const QString& name, const QString& group)
			{
				bridge::ParameterInfo info;
				info.id = id;
				info.name = name;
				info.group = group;
				info.flags = bridge::ParameterInfo::CanAutomate;
				mock->params.push_back(info);
			};
			addParam(90, QStringLiteral("Bypass"), {});
			addParam(100, QStringLiteral("Osc 1 Pitch"), {});
			addParam(101, QStringLiteral("Osc 1 Shape"), {});
			addParam(102, QStringLiteral("Osc 2 Pitch"), {});
			addParam(103, QStringLiteral("Osc 2 Shape"), {});
			addParam(104, QStringLiteral("Filter Cutoff"), {});
			addParam(105, QStringLiteral("Filter Resonance"), {});
			addParam(112, QStringLiteral("Filter FEG Mod Amount"), {});
			addParam(106, QStringLiteral("Amp EG Attack"), {});
			addParam(108, QStringLiteral("Amp EG Attack Shape"), {});
			addParam(107, QStringLiteral("Amp EG Decay"), {});
			addParam(110, QStringLiteral("Amp EG Decay Shape"), {});
			addParam(91, QStringLiteral("MIDI CC 1"), {});

			Model owner(nullptr);
			MxmPluginBridge bridge(&owner, std::move(mock));
			bridge.init();

			PluginParameterPanel panel(&bridge);
			QCOMPARE(panel.groups(), QStringList({
				QStringLiteral("Global & Controls"),
				QStringLiteral("Oscillator"),
				QStringLiteral("Filter"),
				QStringLiteral("Envelope"),
				QStringLiteral("MIDI & Mapping")
			}));

			panel.resize(520, 700);
			panel.show();
			QVERIFY(QTest::qWaitForWindowExposed(&panel));
			QCoreApplication::processEvents();

			QSet<QString> headerTexts;
			for (auto* label : panel.findChildren<QLabel*>())
			{
				if (label->objectName().startsWith(QStringLiteral("controlGroupHeader:")))
				{
					headerTexts.insert(label->text());
				}
			}
			QVERIFY(headerTexts.contains(QStringLiteral("Oscillator")));
			QVERIFY(headerTexts.contains(QStringLiteral("Oscillator 1")));
			QVERIFY(headerTexts.contains(QStringLiteral("Oscillator 2")));
			QVERIFY(headerTexts.contains(QStringLiteral("Filter")));
			QVERIFY(headerTexts.contains(QStringLiteral("Envelope")));

			NeoSlider* attack = nullptr;
			NeoSlider* decay = nullptr;
			for (auto* slider : panel.findChildren<NeoSlider*>())
			{
				if (slider->accessibleName() == QStringLiteral("Amp EG Attack"))
				{
					attack = slider;
				}
				else if (slider->accessibleName() == QStringLiteral("Amp EG Decay"))
				{
					decay = slider;
				}
			}
			QVERIFY(attack != nullptr);
			QVERIFY(decay != nullptr);
			QCOMPARE(attack->label(), QStringLiteral("Attack"));
			QCOMPARE(decay->label(), QStringLiteral("Decay"));
			NeoSlider* oscPitch = nullptr;
			for (auto* slider : panel.findChildren<NeoSlider*>())
			{
				if (slider->accessibleName() == QStringLiteral("Osc 1 Pitch"))
				{
					oscPitch = slider;
				}
			}
			QVERIFY(oscPitch != nullptr);
			QCOMPARE(oscPitch->label(), QStringLiteral("Pitch"));
			QCOMPARE(panel.findChildren<NeoSlider*>().size(), 9);
			NeoSlider* cutoff = nullptr;
			NeoSlider* fegAmount = nullptr;
			for (auto* slider : panel.findChildren<NeoSlider*>())
			{
				if (slider->accessibleName() == QStringLiteral("Filter Cutoff"))
				{
					cutoff = slider;
				}
				else if (slider->accessibleName() == QStringLiteral("Filter FEG Mod Amount"))
				{
					fegAmount = slider;
				}
			}
			QVERIFY(cutoff != nullptr);
			QCOMPARE(cutoff->label(), QStringLiteral("Cutoff Frequency"));
			QVERIFY(fegAmount != nullptr);
			QCOMPARE(fegAmount->label(), QStringLiteral("Filter Envelope Amount"));
			panel.setFilterText(QStringLiteral("Filter Envelope Amount"));
			QCoreApplication::processEvents();
			QCOMPARE(panel.matchedParameterCount(), 1);
			panel.setFilterText(QString());
			QCoreApplication::processEvents();
			const auto panelY = [&panel](QWidget* widget)
			{
				return widget->mapTo(&panel, QPoint(0, 0)).y();
			};
			QCOMPARE(panelY(attack), panelY(decay));

			NeoMultiSwitch* shape = nullptr;
			for (auto* control : panel.findChildren<NeoMultiSwitch*>())
			{
				if (control->accessibleName() == QStringLiteral("Amp EG Attack Shape"))
				{
					shape = control;
				}
			}
			QVERIFY(shape != nullptr);
			QVERIFY(panelY(shape) > panelY(attack));
		}

		// Plugin-declared group path is normalized, and repeated FX families are
		// split into positioned sub-sections.
		{
			auto mock = std::make_unique<SemanticMockPlugin>();
			auto addParam = [&mock](uint32_t id, const QString& name, const QString& group)
			{
				bridge::ParameterInfo info;
				info.id = id;
				info.name = name;
				info.group = group;
				info.flags = bridge::ParameterInfo::CanAutomate;
				mock->params.push_back(info);
			};
			addParam(120, QStringLiteral("FX A1 FX Type"), QStringLiteral("Root / Global & FX"));
			addParam(121, QStringLiteral("FX A1 Param 1"), QStringLiteral("Root / Global & FX"));
			addParam(122, QStringLiteral("FX A1 Param 2"), QStringLiteral("Root / Global & FX"));
			addParam(123, QStringLiteral("FX A2 FX Type"), QStringLiteral("Root / Global & FX"));
			addParam(124, QStringLiteral("FX A2 Param 1"), QStringLiteral("Root / Global & FX"));
			addParam(125, QStringLiteral("FX A2 Param 2"), QStringLiteral("Root / Global & FX"));
			addParam(126, QStringLiteral("Global Volume"), QStringLiteral("Root / Global & FX"));
			addParam(127, QStringLiteral("Character"), QStringLiteral("Root / Global & FX"));

			Model owner(nullptr);
			MxmPluginBridge bridge(&owner, std::move(mock));
			bridge.init();

			PluginParameterPanel panel(&bridge);
			QCOMPARE(panel.groups(), QStringList({QStringLiteral("Global & FX")}));
			panel.resize(480, 600);
			panel.show();
			QVERIFY(QTest::qWaitForWindowExposed(&panel));
			QCoreApplication::processEvents();

			QSet<QString> headerTexts;
			for (auto* label : panel.findChildren<QLabel*>())
			{
				if (label->objectName().startsWith(QStringLiteral("controlGroupHeader:")))
				{
					headerTexts.insert(label->text());
				}
			}
			QVERIFY(headerTexts.contains(QStringLiteral("Global & Effects")));
			QVERIFY(headerTexts.contains(QStringLiteral("Effects A1")));
			QVERIFY(headerTexts.contains(QStringLiteral("Effects A2")));
			QVERIFY(headerTexts.contains(QStringLiteral("Global")));

			NeoSlider* fxParam = nullptr;
			for (auto* slider : panel.findChildren<NeoSlider*>())
			{
				if (slider->accessibleName() == QStringLiteral("FX A1 Param 1"))
				{
					fxParam = slider;
				}
			}
			QVERIFY(fxParam != nullptr);
			QCOMPARE(fxParam->label(), QStringLiteral("Parameter 1"));
		}
	}

	void pluginParameterControlStylesMatchFormattedSemantics()
	{
		struct StyledMockPlugin : bridge::IPlugin
		{
			std::vector<bridge::ParameterInfo> params;

			bool isValid() const override { return true; }
			QString name() const override { return QStringLiteral("StyledSynth"); }
			bool initialize(double, int32_t) override { return true; }
			int32_t audioBusCount(bridge::BusDirection dir) const override
			{
				return dir == bridge::BusDirection::Output ? 1 : 0;
			}
			bool audioBusInfo(bridge::BusDirection dir, int32_t index,
				bridge::AudioBusInfo& out) const override
			{
				if (dir != bridge::BusDirection::Output || index != 0) { return false; }
				out = {0, QStringLiteral("Main"), 2, true,
					QStringLiteral("output.main"), AudioChannelLayout::stereo()};
				return true;
			}
			int audioInputCount() const override { return 0; }
			int audioOutputCount() const override { return 2; }
			void process(float* const*, float* const*, int32_t,
				const bridge::ProcessContext&) override {}
			int32_t parameterCount() const override
			{
				return static_cast<int32_t>(params.size());
			}
			bool parameterInfo(int32_t index, bridge::ParameterInfo& out) const override
			{
				if (index < 0 || index >= static_cast<int32_t>(params.size())) { return false; }
				out = params[static_cast<std::size_t>(index)];
				return true;
			}
			QString formatParameterValue(uint32_t id, float norm) const override
			{
				switch (id)
				{
				case 0:
					return QStringLiteral("%1 dB").arg(-48.0f + norm * 48.0f, 0, 'f', 2);
				case 1:
					return QStringLiteral("%1 ms").arg(norm * 1000.0f, 0, 'f', 1);
				case 2:
					return norm < 0.5f ? QStringLiteral("Off") : QStringLiteral("On");
				case 3:
				{
					static const char* modes[] = {"Single", "Key Split", "Dual", "Channel Split"};
					return QString::fromLatin1(modes[std::clamp(
						static_cast<int>(std::lround(norm * 3.0f)), 0, 3)]);
				}
				case 4:
				{
					static const char* filters[] = {"LP 24 dB", "HP 12 dB", "BP 12 dB",
						"FX Comb +", "FX Comb -", "Muted", "Saw", "Square", "Triangle", "Noise"};
					return QString::fromLatin1(filters[std::clamp(
						static_cast<int>(std::lround(norm * 9.0f)), 0, 9)]);
				}
				case 5:
					return QString::number(-3 + static_cast<int>(std::lround(norm * 6.0f)));
				default:
					return {};
				}
			}
		};

		auto mock = std::make_unique<StyledMockPlugin>();
		auto addParam = [&mock](uint32_t id, const QString& name, const QString& group)
		{
			bridge::ParameterInfo info;
			info.id = id;
			info.name = name;
			info.group = group;
			info.flags = bridge::ParameterInfo::CanAutomate;
			mock->params.push_back(info);
		};
		addParam(0, QStringLiteral("Volume"), QStringLiteral("Global"));
		addParam(1, QStringLiteral("A Envelope Attack"), QStringLiteral("A Envelope"));
		addParam(2, QStringLiteral("Keytrack"), QStringLiteral("Oscillator"));
		addParam(3, QStringLiteral("Scene Mode"), QStringLiteral("Global"));
		addParam(4, QStringLiteral("Filter Type"), QStringLiteral("Filter"));
		addParam(5, QStringLiteral("Octave"), QStringLiteral("Oscillator"));
		addParam(6, QStringLiteral("Unformatted"), QStringLiteral("Oscillator"));

		Model owner(nullptr);
		MxmPluginBridge bridge(&owner, std::move(mock));
		bridge.init();

		using Style = MxmPluginBridge::ParameterControlStyle;
		QCOMPARE(bridge.parameterControlStyle(0), Style::HorizontalSlider);
		QCOMPARE(bridge.parameterControlStyle(1), Style::VerticalSlider);
		QCOMPARE(bridge.parameterControlStyle(2), Style::Toggle);
		QCOMPARE(bridge.parameterControlStyle(3), Style::SegmentedSelector);
		QCOMPARE(bridge.parameterControlStyle(4), Style::ComboBox);
		QCOMPARE(bridge.parameterControlStyle(5), Style::NumberField);
		QCOMPARE(bridge.parameterControlStyle(6), Style::Knob);
		QCOMPARE(bridge.parameterChoices(3).size(), 4);
		QVERIFY(dynamic_cast<BoolModel*>(bridge.parameterModel(2)) != nullptr);
		QVERIFY(dynamic_cast<ComboBoxModel*>(bridge.parameterModel(3)) != nullptr);
		QVERIFY(dynamic_cast<ComboBoxModel*>(bridge.parameterModel(4)) != nullptr);
		QVERIFY(dynamic_cast<IntModel*>(bridge.parameterModel(5)) != nullptr);
		QCOMPARE(bridge.parameterStepCount(5), 6);
		QVERIFY(dynamic_cast<FloatModel*>(bridge.parameterModel(6)) != nullptr);

		PluginParameterPanel panel(&bridge);
		panel.resize(panel.sizeHint());
		panel.show();
		QVERIFY(QTest::qWaitForWindowExposed(&panel));
		QCoreApplication::processEvents();

		QCOMPARE(panel.findChildren<NeoSlider*>().size(), 2);
		QCOMPARE(panel.findChildren<NeoMultiSwitch*>().size(), 1);
		QCOMPARE(panel.findChildren<ComboBox*>().size(), 1);
		QCOMPARE(panel.findChildren<LcdSpinBox*>().size(), 1);
		QCOMPARE(panel.findChildren<LedCheckBox*>().size(), 1);
		QCOMPARE(panel.findChildren<Knob*>().size(), 1);
		QVERIFY(!panel.grab().isNull());
	}

	void multiFolderDialogSupportsMultipleSelection()
	{
		QTemporaryDir temp;
		QVERIFY(temp.isValid());
		for (const char* name : { "kick", "snare", "hat" })
		{
			QVERIFY(QDir().mkpath(temp.filePath(QString::fromLatin1(name))));
		}

		MultiFolderDialog dialog(nullptr,
			QStringLiteral("Add Folders"), temp.path());
		dialog.show();
		auto* tree = dialog.findChild<QTreeView*>();
		QVERIFY(tree != nullptr);
		auto* model = qobject_cast<QFileSystemModel*>(tree->model());
		QVERIFY(model != nullptr);

		const QModelIndex root = tree->rootIndex();
		QTRY_VERIFY(model->rowCount(root) >= 3);
		QModelIndex kickIndex;
		QModelIndex snareIndex;
		for (int row = 0; row < model->rowCount(root); ++row)
		{
			const QModelIndex index = model->index(row, 0, root);
			const QString name = model->fileName(index);
			if (name == QStringLiteral("kick")) { kickIndex = index; }
			if (name == QStringLiteral("snare")) { snareIndex = index; }
		}
		QVERIFY(kickIndex.isValid());
		QVERIFY(snareIndex.isValid());

		tree->selectionModel()->select(kickIndex,
			QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
		tree->selectionModel()->select(snareIndex,
			QItemSelectionModel::Select | QItemSelectionModel::Rows);
		QStringList selected = dialog.selectedDirectories();
		QStringList expected = {
			QDir::cleanPath(temp.filePath(QStringLiteral("kick"))),
			QDir::cleanPath(temp.filePath(QStringLiteral("snare")))
		};
		selected.sort(Qt::CaseInsensitive);
		expected.sort(Qt::CaseInsensitive);
		QCOMPARE(selected, expected);

		auto* includeCurrent = dialog.findChild<QCheckBox*>();
		QVERIFY(includeCurrent != nullptr);
		includeCurrent->setChecked(true);
		selected = dialog.selectedDirectories();
		QVERIFY(selected.contains(QDir::cleanPath(temp.path())));
		QVERIFY(selected.contains(expected.at(0)));
		QVERIFY(selected.contains(expected.at(1)));
	}

	void fileBrowserGroupsUserAndFactoryFoldersAlphabetically()
	{
		QTemporaryDir temp;
		QVERIFY(temp.isValid());
		const QString userDir = temp.filePath(QStringLiteral("user"));
		const QString factoryDir = temp.filePath(QStringLiteral("factory"));
		for (const QString& path : {
			userDir + QStringLiteral("/Zebra"),
			userDir + QStringLiteral("/alpha"),
			userDir + QStringLiteral("/shared"),
			factoryDir + QStringLiteral("/Beta"),
			factoryDir + QStringLiteral("/shared"),
			factoryDir + QStringLiteral("/Zygote")
		})
		{
			QVERIFY(QDir().mkpath(path));
		}

		auto& paths = WorkstationPaths::instance();
		const QStringList oldSamples = paths.additionalPaths(LibraryCategory::Samples);
		paths.setAdditionalPaths(LibraryCategory::Samples, {});

		FileBrowser browser(FileBrowser::Type::Normal,
			QDir::cleanPath(userDir) + QStringLiteral("*")
				+ QDir::cleanPath(factoryDir),
			FileItem::defaultFilters(), QStringLiteral("Samples"),
			QPixmap(), nullptr,
			QDir::cleanPath(userDir), QDir::cleanPath(factoryDir),
			LibraryCategory::Samples);
		auto* tree = browser.findChild<FileBrowserTreeWidget*>();
		QVERIFY(tree != nullptr);
		QCOMPARE(tree->topLevelItemCount(), 2);

		QTreeWidgetItem* userGroup = tree->topLevelItem(0);
		QTreeWidgetItem* factoryGroup = tree->topLevelItem(1);
		QCOMPARE(userGroup->text(0), QStringLiteral("User Samples"));
		QCOMPARE(factoryGroup->text(0), QStringLiteral("Factory Samples"));
		QVERIFY(userGroup->isExpanded());
		QVERIFY(factoryGroup->isExpanded());

		QStringList userChildren;
		for (int i = 0; i < userGroup->childCount(); ++i)
		{
			userChildren.append(userGroup->child(i)->text(0));
		}
		QCOMPARE(userChildren, QStringList({ QStringLiteral("alpha"),
			QStringLiteral("shared"), QStringLiteral("Zebra") }));

		QStringList factoryChildren;
		for (int i = 0; i < factoryGroup->childCount(); ++i)
		{
			factoryChildren.append(factoryGroup->child(i)->text(0));
		}
		QCOMPARE(factoryChildren, QStringList({ QStringLiteral("Beta"),
			QStringLiteral("shared"), QStringLiteral("Zygote") }));

		paths.setAdditionalPaths(LibraryCategory::Samples, oldSamples);
	}

	void controlLayoutDuplicateNamesAndMultiSwitchOffset()
	{
		// 1. ControlLayout must retain widgets with duplicate names without overwriting or leaking.
		{
			QWidget host;
			auto* layout = new ControlLayout(&host);
			auto* first = new QLabel(QStringLiteral("A"), &host);
			first->setObjectName(QStringLiteral("Gain"));
			first->setFixedSize(64, 40);
			auto* second = new QLabel(QStringLiteral("B"), &host);
			second->setObjectName(QStringLiteral("Gain"));
			second->setFixedSize(64, 40);
			layout->addWidget(first);
			layout->addWidget(second);
			QCOMPARE(layout->count(), 2);

			host.resize(320, 120);
			host.show();
			QVERIFY(QTest::qWaitForWindowExposed(&host));
			QCoreApplication::processEvents();
			QVERIFY(first->isVisible());
			QVERIFY(second->isVisible());
			QVERIFY(second->x() > first->x());
		}

		// 2. NeoMultiSwitch handles non-zero IntModel minValue() cleanly via keyboard navigation.
		{
			IntModel model(10, 10, 12, nullptr, QStringLiteral("Mode"));
			NeoMultiSwitch sw(
				{ QStringLiteral("Low"), QStringLiteral("Mid"), QStringLiteral("High") },
				QStringLiteral("Mode"));
			sw.setModel(&model);
			sw.resize(sw.sizeHint());
			sw.show();
			QVERIFY(QTest::qWaitForWindowExposed(&sw));
			QCoreApplication::processEvents();

			QTest::keyClick(&sw, Qt::Key_Right);
			QCOMPARE(model.value(), 11);
			QTest::keyClick(&sw, Qt::Key_End);
			QCOMPARE(model.value(), 12);
			QTest::keyClick(&sw, Qt::Key_Home);
			QCOMPARE(model.value(), 10);
		}
	}

	void projectImportReportDialogAccessibilityLayoutAndRelink()
	{
		// 1. Dynamic adapter registry lists Ableton Live with .als and .zip filter.
		const auto adapters = ProjectImportService::instance().adapters();
		QVERIFY(!adapters.isEmpty());
		bool foundAbleton = false;
		for (const auto& info : adapters)
		{
			if (info.id == QStringLiteral("ableton-live"))
			{
				foundAbleton = true;
				QVERIFY(info.displayName.contains(QStringLiteral("Ableton"), Qt::CaseInsensitive));
				QVERIFY(info.fileDialogFilter.contains(QStringLiteral("*.als"), Qt::CaseInsensitive));
				QVERIFY(info.fileDialogFilter.contains(QStringLiteral("*.zip"), Qt::CaseInsensitive));
			}
		}
		QVERIFY(foundAbleton);

		// 2. Clean report has no compatibility issues (dialog should be skipped).
		ImportReport cleanReport;
		cleanReport.ok = true;
		cleanReport.sourceDisplayName = QStringLiteral("CleanSet.als");
		QVERIFY(!cleanReport.hasCompatibilityIssues());

		// 3. Multi-category partial compatibility report.
		ImportReport report;
		report.ok = true;
		report.adapterId = QStringLiteral("ableton-live");
		report.sourceDisplayName = QStringLiteral("DemoSet.als");
		report.sourceVersion = QStringLiteral("Ableton Live 12");

		ImportAssetRequirement missingAsset;
		missingAsset.key = QStringLiteral("asset-kick-1");
		missingAsset.displayName = QStringLiteral("Kick.wav");
		missingAsset.originalReference = QStringLiteral("Samples/Recorded/Kick.wav");
		missingAsset.missing = true;
		report.assets.push_back(missingAsset);

		report.diagnostics.push_back({
			ImportDiagnosticSeverity::Warning,
			ImportDiagnosticCategory::MissingAsset,
			QStringLiteral("Track 1 · Kick"),
			QStringLiteral("Kick.wav"),
			QStringLiteral("Referenced audio file could not be found."),
			QStringLiteral("asset-kick-1")
		});
		report.diagnostics.push_back({
			ImportDiagnosticSeverity::Warning,
			ImportDiagnosticCategory::UnavailablePlugin,
			QStringLiteral("Track 2 · Synth"),
			QStringLiteral("MissingSynth (VST3)"),
			QStringLiteral("Plugin is not installed; placeholder instrument will be used."),
			{}
		});
		report.diagnostics.push_back({
			ImportDiagnosticSeverity::Warning,
			ImportDiagnosticCategory::UnsupportedFeature,
			QStringLiteral("Project"),
			QStringLiteral("Session View"),
			QStringLiteral("Arrangement View clips are imported; Session clips are omitted."),
			{}
		});
		report.diagnostics.push_back({
			ImportDiagnosticSeverity::Warning,
			ImportDiagnosticCategory::PartialConversion,
			QStringLiteral("Track 1 · Clip 1"),
			QStringLiteral("Audio Warp"),
			QStringLiteral("Clip timing is preserved without real-time warp markers."),
			{}
		});

		QVERIFY(report.hasCompatibilityIssues());

		ProjectImportReportDialog dialog(report);
		dialog.show();
		QVERIFY(QTest::qWaitForWindowExposed(&dialog));
		QCoreApplication::processEvents();

		// Key controls & accessibility metadata.
		auto* tree = dialog.findChild<QTreeWidget*>(QStringLiteral("importReportTree"));
		auto* importBtn = dialog.findChild<QPushButton*>(QStringLiteral("importAnywayButton"));
		auto* cancelBtn = dialog.findChild<QPushButton*>(QStringLiteral("importCancelButton"));
		auto* relinkBtn = dialog.findChild<QPushButton*>(QStringLiteral("relinkAssetButton"));

		QVERIFY(tree != nullptr);
		QVERIFY(importBtn != nullptr);
		QVERIFY(cancelBtn != nullptr);
		QVERIFY(relinkBtn != nullptr);

		QVERIFY(!tree->accessibleName().isEmpty());
		QVERIFY(!tree->toolTip().isEmpty());
		QVERIFY(!importBtn->accessibleName().isEmpty());
		QVERIFY(!importBtn->toolTip().isEmpty());
		QVERIFY(!cancelBtn->accessibleName().isEmpty());
		QVERIFY(!cancelBtn->toolTip().isEmpty());
		QVERIFY(!relinkBtn->accessibleName().isEmpty());
		QVERIFY(!relinkBtn->toolTip().isEmpty());

		// Non-color semantic badges present in tree text.
		QString allTreeText;
		for (int i = 0; i < tree->topLevelItemCount(); ++i)
		{
			QTreeWidgetItem* group = tree->topLevelItem(i);
			allTreeText += group->text(0) + QLatin1Char('\n');
			for (int j = 0; j < group->childCount(); ++j)
			{
				allTreeText += group->child(j)->text(0) + QLatin1Char('\n');
			}
		}
		QVERIFY(allTreeText.contains(QStringLiteral("MISSING")));
		QVERIFY(allTreeText.contains(QStringLiteral("UNAVAILABLE")));
		QVERIFY(allTreeText.contains(QStringLiteral("UNSUPPORTED")));
		QVERIFY(allTreeText.contains(QStringLiteral("PARTIAL")));
		QCOMPARE(tree->topLevelItemCount(), 4);

		// Responsive minimum and wide workstation geometry checks.
		for (const QSize& sz : { QSize(560, 420), QSize(1100, 760) })
		{
			dialog.resize(sz);
			QCoreApplication::processEvents();
			QVERIFY(importBtn->isVisible());
			QVERIFY(cancelBtn->isVisible());
			QVERIFY(dialog.rect().contains(importBtn->geometry()));
			QVERIFY(dialog.rect().contains(cancelBtn->geometry()));
			QVERIFY(tree->height() > 100);
		}

		// Live relink clears the resolved missing asset group.
		QVERIFY(dialog.applyRelink(QStringLiteral("asset-kick-1"), QStringLiteral("/tmp/relinked_kick.wav")));
		QCoreApplication::processEvents();
		QCOMPARE(dialog.relinkedAssets().value(QStringLiteral("asset-kick-1")),
			QStringLiteral("/tmp/relinked_kick.wav"));
		QCOMPARE(tree->topLevelItemCount(), 3);
		QCOMPARE(dialog.currentReport().missingAssetCount(), 0);
	}

	void inlineTrackGroupHeadersUseMuteSoloIcons()
	{
		class DummyContainer : public TrackContainer
		{
		public:
			QString nodeName() const override { return QStringLiteral("song"); }
		};

		DummyContainer tc;
		const QString drumsId = tc.createTrackGroup(QStringLiteral("Drums"));
		const QString topsId = tc.createTrackGroup(QStringLiteral("Tops"), drumsId);
		QVERIFY(!drumsId.isEmpty());
		QVERIFY(!topsId.isEmpty());

		TrackContainerView view(&tc);
		view.realignTracks();

		// Old disconnected top organization bar must not exist.
		QVERIFY(view.findChild<QWidget*>(QStringLiteral("trackOrganizationBar")) == nullptr);

		// Inline group header rows must be created inside the scroll layout.
		const auto headers = view.findChildren<QWidget*>(QStringLiteral("trackGroupHeader"));
		QCOMPARE(headers.size(), 2);

		for (QWidget* header : headers)
		{
			auto* muteBtn = header->findChild<QPushButton*>(QStringLiteral("btn-mute"));
			auto* soloBtn = header->findChild<QPushButton*>(QStringLiteral("btn-solo"));
			auto* toggleBtn = header->findChild<QPushButton*>(QStringLiteral("trackGroupToggle"));
			QVERIFY(muteBtn != nullptr);
			QVERIFY(soloBtn != nullptr);
			QVERIFY(toggleBtn != nullptr);

			// Icon-only buttons matching established track mute/solo buttons.
			QVERIFY(muteBtn->text().isEmpty());
			QVERIFY(soloBtn->text().isEmpty());
			QVERIFY(muteBtn->isCheckable());
			QVERIFY(soloBtn->isCheckable());
			QVERIFY(!muteBtn->accessibleName().isEmpty());
			QVERIFY(!soloBtn->accessibleName().isEmpty());
			QVERIFY(!muteBtn->toolTip().isEmpty());
			QVERIFY(!soloBtn->toolTip().isEmpty());
			QVERIFY(!toggleBtn->accessibleName().isEmpty());
			QVERIFY(!toggleBtn->toolTip().isEmpty());
		}

		// Collapsing parent group hides child subgroup header row and footers.
		const auto footers = view.findChildren<QWidget*>(QStringLiteral("trackGroupFooter"));
		QCOMPARE(footers.size(), 2);

		tc.setTrackGroupCollapsed(drumsId, true);
		QCoreApplication::processEvents();
		int visibleHeaders = 0;
		for (QWidget* header : view.findChildren<QWidget*>(QStringLiteral("trackGroupHeader")))
		{
			if (!header->isHidden()) { ++visibleHeaders; }
		}
		QCOMPARE(visibleHeaders, 1);

		int visibleFooters = 0;
		for (QWidget* footer : view.findChildren<QWidget*>(QStringLiteral("trackGroupFooter")))
		{
			if (!footer->isHidden()) { ++visibleFooters; }
		}
		QCOMPARE(visibleFooters, 0);
	}

	void detachedSubWindowGeometryPreservesOffscreenScreenPositions()
	{
		QMdiArea area;
		area.resize(1000, 700);
		area.show();
		QVERIFY(QTest::qWaitForWindowExposed(&area));
		QCoreApplication::processEvents();

		auto* content = new QWidget;
		content->setMinimumSize(120, 80);
		auto* sub = new SubWindow;
		sub->setWidget(content);
		area.addSubWindow(sub);
		sub->resize(600, 400);
		sub->show();
		QCoreApplication::processEvents();
		QVERIFY(!sub->isDetached());

		sub->setDetached(true);
		QCoreApplication::processEvents();
		QVERIFY(sub->isDetached());
		QWidget* top = sub->widget();
		QVERIFY(top != nullptr);

		const QPoint viewportOrigin = area.viewport()->mapToGlobal(QPoint(0, 0));
		const QSize viewportSize = area.viewport()->size();
		QVERIFY(viewportSize.width() >= 320);
		QVERIFY(viewportSize.height() >= 240);

		const QVector<QRect> globalTargets = {
			// Offscreen left/above the workspace.
			QRect(-260, -180, 720, 460),
			// Second monitor to the right of the workspace.
			QRect(viewportOrigin.x() + viewportSize.width() + 480,
				viewportOrigin.y() + 90, 900, 560),
			// Oversized beyond the workspace viewport.
			QRect(viewportOrigin.x() + 30, viewportOrigin.y() + 20,
				viewportSize.width() + 900, viewportSize.height() + 600),
		};

		for (const QRect& globalTarget : globalTargets)
		{
			top->setGeometry(globalTarget);
			QCoreApplication::processEvents();

			const QRect viewportRect = WorkspaceLayoutSnapshot::globalRectToViewport(
				top->normalGeometry(), viewportOrigin);
			WorkspaceWindowEntry entry;
			entry.id = QStringLiteral("pianoroll");
			entry.visible = true;
			entry.detached = true;
			WorkspaceLayoutSnapshot::setRelativeGeometry(entry, viewportRect, viewportSize);
			QVERIFY(entry.hasDetachedGeometry());

			WorkspaceLayoutSnapshot snapshot;
			snapshot.activeWindowId = entry.id;
			snapshot.windows = {entry};
			const WorkspaceLayoutSnapshot restored =
				WorkspaceLayoutSnapshot::fromJson(snapshot.toJson());
			const auto* restoredEntry = restored.findWindow(entry.id);
			QVERIFY(restoredEntry != nullptr);
			const QRect resolved = WorkspaceLayoutSnapshot::resolveWindowRect(
				*restoredEntry, viewportSize, QSize(120, 80));
			QCOMPARE(resolved, viewportRect);

			const QRect appliedGlobal =
				WorkspaceLayoutSnapshot::viewportRectToGlobal(resolved, viewportOrigin);
			top->setGeometry(appliedGlobal);
			QCoreApplication::processEvents();
			QCOMPARE(top->geometry().topLeft(), appliedGlobal.topLeft());
			QCOMPARE(top->geometry().size(), appliedGlobal.size());
		}

		sub->setDetached(false);
		QCoreApplication::processEvents();
		QVERIFY(!sub->isDetached());
	}

	void metronomePulseTracksBeatModeAndTimeSignature()
	{
		Song* song = Engine::getSong();
		QVERIFY(song != nullptr);

		const bool originalActive = song->metronome().active();
		const int originalNumerator = song->getTimeSigModel().getNumerator();
		const int originalDenominator = song->getTimeSigModel().getDenominator();

		song->metronome().setActive(true);
		song->getTimeSigModel().setNumerator(4);
		song->getTimeSigModel().setDenominator(4);
		song->playSong();

		// 4/4: 192 ticks/bar, 48 ticks/beat, 12-tick pulse window.
		song->setPlayPos(0, Song::PlayMode::Song);
		QCOMPARE(metronomePulseState(song), 2);
		song->setPlayPos(48, Song::PlayMode::Song);
		QCOMPARE(metronomePulseState(song), 1);
		song->setPlayPos(96 + 4, Song::PlayMode::Song);
		QCOMPARE(metronomePulseState(song), 1);
		song->setPlayPos(96 + 12, Song::PlayMode::Song);
		QCOMPARE(metronomePulseState(song), 0);
		song->setPlayPos(192 + 47, Song::PlayMode::Song);
		QCOMPARE(metronomePulseState(song), 0);
		song->setPlayPos(192 + 48, Song::PlayMode::Song);
		QCOMPARE(metronomePulseState(song), 1);

		// Pattern playback must use the pattern timeline, not the song timeline.
		song->playPattern();
		song->setPlayPos(24, Song::PlayMode::Song);
		song->setPlayPos(48, Song::PlayMode::Pattern);
		QCOMPARE(metronomePulseState(song), 1);

		// 3/4 bar is 144 ticks; the bar start must pulse as a downbeat.
		song->playSong();
		song->getTimeSigModel().setNumerator(3);
		song->getTimeSigModel().setDenominator(4);
		song->setPlayPos(144, Song::PlayMode::Song);
		QCOMPARE(metronomePulseState(song), 2);
		song->setPlayPos(144 + 48, Song::PlayMode::Song);
		QCOMPARE(metronomePulseState(song), 1);
		song->setPlayPos(144 + 48 + 12, Song::PlayMode::Song);
		QCOMPARE(metronomePulseState(song), 0);

		song->metronome().setActive(false);
		QCOMPARE(metronomePulseState(song), 0);

		song->stop();
		song->metronome().setActive(originalActive);
		song->getTimeSigModel().setNumerator(originalNumerator);
		song->getTimeSigModel().setDenominator(originalDenominator);
		song->setPlayPos(0, Song::PlayMode::Song);
		song->setPlayPos(0, Song::PlayMode::Pattern);
	}
};

QTEST_MAIN(ModernUiLayoutTest)
#include "ModernUiLayoutTest.moc"
