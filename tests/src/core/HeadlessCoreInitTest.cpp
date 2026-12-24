/*
 * HeadlessCoreInitTest.cpp - verify MXM core services initialize without GUI widgets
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

#include <QCoreApplication>
#include <QTest>

#include "AudioEngine.h"
#include "ConfigManager.h"
#include "Engine.h"
#include "GuiApplication.h"
#include "Metronome.h"
#include "Mixer.h"
#include "PatternStore.h"
#include "Song.h"

using namespace mxm;

class HeadlessCoreInitTest : public QObject
{
	Q_OBJECT

private slots:
	void initTestCase()
	{
		QVERIFY(qobject_cast<QCoreApplication*>(QCoreApplication::instance()) != nullptr);
		Engine::init(true);
	}

	void cleanupTestCase()
	{
		Engine::destroy();
	}

	void coreServicesWorkWithoutGui()
	{
		QCOMPARE(gui::GuiApplication::instance(), nullptr);
		QVERIFY(ConfigManager::inst() != nullptr);
		QVERIFY(Engine::audioEngine() != nullptr);
		QVERIFY(Engine::mixer() != nullptr);
		QVERIFY(Engine::getSong() != nullptr);
		QVERIFY(Engine::patternStore() != nullptr);

		// Core transport & song state must operate without GUI widgets.
		Song* song = Engine::getSong();
		const auto applyResult = song->applyEmptyProject();
		QVERIFY(applyResult.success);
		song->setTempo(132);
		QCOMPARE(song->getTempo(), 132);

		song->metronome().setActive(true);
		QVERIFY(song->metronome().active());
		song->metronome().setActive(false);
		QVERIFY(!song->metronome().active());

		// Mixer routing & channel management must operate without MixerView.
		Mixer* mixer = Engine::mixer();
		const int before = mixer->numChannels();
		const int chIdx = mixer->createChannel();
		QCOMPARE(mixer->numChannels(), before + 1);
		QVERIFY(mixer->mixerChannel(chIdx) != nullptr);
	}
};

QTEST_GUILESS_MAIN(HeadlessCoreInitTest)
#include "HeadlessCoreInitTest.moc"
