/*
 * PianoView.cpp - implementation of piano-widget used in instrument-track-window
 *             for testing + according model class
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

/** \file piano.cpp
 *  \brief A piano keyboard to play notes on in the instrument plugin window.
 */

/*
 * \mainpage Instrument plugin keyboard display classes
 *
 * \section introduction Introduction
 *
 * \todo fill this out
 * \todo write isWhite inline function and replace throughout
 */

#include <cmath>

#include <QCursor>
#include <QKeyEvent>
#include <QPainter>
#include <QPainterPath>  // IWYU pragma: keep
#include <QVBoxLayout>

#include "AudioEngine.h"
#include "AutomatableModelView.h"
#include "DeprecationHelper.h"
#include "PianoView.h"
#include "Piano.h"
#include "CaptionMenu.h"
#include "Engine.h"
#include "FontHelper.h"
#include "InstrumentTrack.h"
#include "Song.h"
#include "StringPairDrag.h"
#include "UiTheme.h"


namespace mxm::gui
{


//! @brief The scale of C Major - white keys only.
auto WhiteKeys = std::array
{
	Key::C, Key::D, Key::E, Key::F, Key::G, Key::A, Key::H
} ;

const int PIANO_BASE = 11;          /*!< The height of the root note display */
const int PW_WHITE_KEY_WIDTH = 10;  /*!< The width of a white key */
const int PW_BLACK_KEY_WIDTH = 8;   /*!< The width of a black key */
const int PW_WHITE_KEY_HEIGHT = 57; /*!< The height of a white key */
const int PW_BLACK_KEY_HEIGHT = 38; /*!< The height of a black key */
const int LABEL_TEXT_SIZE = 8;      /*!< The height of the key label text */




PianoView::PianoView(QWidget *parent)
	: QWidget(parent)
	, ModelView(nullptr, this)
	, m_startKey{Octave::Octave_3 + Key::C}
{
	setFocusPolicy(Qt::StrongFocus);

	// Black keys are drawn halfway between successive white keys, so they do not
	// contribute to the total width. Half of a black key is added in case the last
	// octave is incomplete and ends with a black key. Drawing always starts at
	// a white key, so no similar modification is needed at the beginning.
	setMaximumWidth(Piano::NumWhiteKeys * PW_WHITE_KEY_WIDTH +
		(Piano::isBlackKey(NumKeys-1) ? PW_BLACK_KEY_WIDTH / 2 : 0));

	// create scrollbar at the bottom
	m_pianoScroll = new QScrollBar( Qt::Horizontal, this );
	m_pianoScroll->setSingleStep( 1 );
	m_pianoScroll->setPageStep( 20 );
	m_pianoScroll->setValue(static_cast<int>(Octave::Octave_3) * Piano::WhiteKeysPerOctave);

	// and connect it to this widget
	connect( m_pianoScroll, SIGNAL(valueChanged(int)),
			this, SLOT(pianoScrolled(int)));

	// create a layout for ourselves
	auto layout = new QVBoxLayout(this);
	layout->setSpacing( 0 );
	layout->setContentsMargins(0, 0, 0, 0);
	layout->addSpacing( PIANO_BASE+PW_WHITE_KEY_HEIGHT );
	layout->addWidget( m_pianoScroll );

	// trigger a redraw if keymap definitions change (different keys may become disabled)
	connect(Engine::getSong(), SIGNAL(keymapListChanged(int)), this, SLOT(update()));
}

static int getKeyOffsetFromKeyEvent( QKeyEvent * _ke )
{
#ifdef MXM_BUILD_APPLE
	const int k = _ke->nativeVirtualKey();
#else
	const int k = _ke->nativeScanCode();
#endif

	// Each entry maps a platform scan/key code to a semitone offset from C.
#ifdef MXM_BUILD_WIN32
	constexpr std::array winKeyMap{
		std::pair{44, 0}, std::pair{31, 1}, std::pair{45, 2}, std::pair{32, 3},
		std::pair{46, 4}, std::pair{47, 5}, std::pair{34, 6}, std::pair{48, 7},
		std::pair{35, 8}, std::pair{49, 9}, std::pair{36, 10}, std::pair{50, 11},
		std::pair{51, 12}, std::pair{38, 13}, std::pair{52, 14}, std::pair{39, 15},
		std::pair{53, 16}, std::pair{16, 12}, std::pair{3, 13}, std::pair{17, 14},
		std::pair{4, 15}, std::pair{18, 16}, std::pair{19, 17}, std::pair{6, 18},
		std::pair{20, 19}, std::pair{7, 20}, std::pair{21, 21}, std::pair{8, 22},
		std::pair{22, 23}, std::pair{23, 24}, std::pair{10, 25}, std::pair{24, 26},
		std::pair{11, 27}, std::pair{25, 28}, std::pair{26, 29}, std::pair{13, 30},
		std::pair{27, 31}
	};
	for (const auto& [scanCode, offset] : winKeyMap)
	{
		if (k == scanCode) { return offset; }
	}
#endif // MXM_BUILD_WIN32

#if defined(MXM_BUILD_LINUX) || defined(MXM_BUILD_OPENBSD) || defined(MXM_BUILD_FREEBSD) || defined(MXM_BUILD_CYGWIN)
	constexpr std::array linuxKeyMap{
		std::pair{52, 0}, std::pair{39, 1}, std::pair{53, 2}, std::pair{40, 3},
		std::pair{54, 4}, std::pair{55, 5}, std::pair{42, 6}, std::pair{56, 7},
		std::pair{43, 8}, std::pair{57, 9}, std::pair{44, 10}, std::pair{58, 11},
		std::pair{59, 12}, std::pair{46, 13}, std::pair{60, 14}, std::pair{47, 15},
		std::pair{61, 16}, std::pair{24, 12}, std::pair{11, 13}, std::pair{25, 14},
		std::pair{12, 15}, std::pair{26, 16}, std::pair{27, 17}, std::pair{14, 18},
		std::pair{28, 19}, std::pair{15, 20}, std::pair{29, 21}, std::pair{16, 22},
		std::pair{30, 23}, std::pair{31, 24}, std::pair{18, 25}, std::pair{32, 26},
		std::pair{19, 27}, std::pair{33, 28}, std::pair{34, 29}, std::pair{21, 30},
		std::pair{35, 31}
	};
	for (const auto& [scanCode, offset] : linuxKeyMap)
	{
		if (k == scanCode) { return offset; }
	}
#endif
#ifdef MXM_BUILD_APPLE
	constexpr std::array appleKeyMap{
		std::pair{6, 0}, std::pair{1, 1}, std::pair{7, 2}, std::pair{2, 3},
		std::pair{8, 4}, std::pair{9, 5}, std::pair{5, 6}, std::pair{11, 7},
		std::pair{4, 8}, std::pair{45, 9}, std::pair{38, 10}, std::pair{46, 11},
		std::pair{43, 12}, std::pair{37, 13}, std::pair{47, 14}, std::pair{41, 15},
		std::pair{44, 16}, std::pair{12, 12}, std::pair{19, 13}, std::pair{13, 14},
		std::pair{20, 15}, std::pair{14, 16}, std::pair{15, 17}, std::pair{23, 18},
		std::pair{17, 19}, std::pair{22, 20}, std::pair{16, 21}, std::pair{26, 22},
		std::pair{32, 23}, std::pair{34, 24}, std::pair{25, 25}, std::pair{31, 26},
		std::pair{29, 27}, std::pair{35, 28}
	};
	for (const auto& [keyCode, offset] : appleKeyMap)
	{
		if (k == keyCode) { return offset; }
	}
#endif // MXM_BUILD_APPLE

	return -100;
}

int PianoView::getKeyFromKeyEvent( QKeyEvent * ke )
{
	const auto key = static_cast<Key>(getKeyOffsetFromKeyEvent(ke));
	return DefaultOctave + key - KeysPerOctave;
}

void PianoView::modelChanged()
{
	m_piano = castModel<Piano>();
	if (m_piano != nullptr)
	{
		connect(m_piano->instrumentTrack()->baseNoteModel(), SIGNAL(dataChanged()), this, SLOT(update()));
		connect(m_piano->instrumentTrack()->firstKeyModel(), SIGNAL(dataChanged()), this, SLOT(update()));
		connect(m_piano->instrumentTrack()->lastKeyModel(), SIGNAL(dataChanged()), this, SLOT(update()));
		connect(m_piano->instrumentTrack()->microtuner()->enabledModel(), SIGNAL(dataChanged()), this, SLOT(update()));
		connect(m_piano->instrumentTrack()->microtuner()->keymapModel(), SIGNAL(dataChanged()), this, SLOT(update()));
		connect(m_piano->instrumentTrack()->microtuner()->keyRangeImportModel(), SIGNAL(dataChanged()),
				this, SLOT(update()));
	}
}



int PianoView::getKeyFromMouse(const QPoint& p) const
{
	// The left-most key visible in the piano display is always white
	const int startingWhiteKey = m_pianoScroll->value();

	// Adjust the mouse x position as if x == 0 was the left side of the lowest key
	const int adjX = p.x() + (startingWhiteKey * PW_WHITE_KEY_WIDTH);

	// Can early return for notes too low
	if (adjX <= 0) { return 0; }

	// Now we can calculate the key number (in only white keys) and the octave
	const int whiteKey = adjX / PW_WHITE_KEY_WIDTH;
	const int octave = whiteKey / Piano::WhiteKeysPerOctave;

	// Calculate for full octaves
	int key = octave * KeysPerOctave;

	// Adjust for white notes in the current octave
	// (WhiteKeys maps each white key to the number of notes to their left in the octave)
	key += static_cast<int>(WhiteKeys[whiteKey % Piano::WhiteKeysPerOctave]);

	// Might be a black key, which would require further adjustment
	if (p.y() < PIANO_BASE + PW_BLACK_KEY_HEIGHT)
	{
		// Maps white keys to neighboring black keys
		static constexpr std::array neighboringKeyMap {
			std::pair{ 0, 1 }, // C --> no B#; C#
			std::pair{ 1, 1 }, // D --> C#; D#
			std::pair{ 1, 0 }, // E --> D#; no E#
			std::pair{ 0, 1 }, // F --> no E#; F#
			std::pair{ 1, 1 }, // G --> F#; G#
			std::pair{ 1, 1 }, // A --> G#; A#
			std::pair{ 1, 0 }, // B --> A#; no B#
		};

		const auto neighboringBlackKeys = neighboringKeyMap[whiteKey % Piano::WhiteKeysPerOctave];
		const int offset = adjX - (whiteKey * PW_WHITE_KEY_WIDTH); // mouse X offset from white key

		if (offset < PW_BLACK_KEY_WIDTH / 2)
		{
			// At the location of a (possibly non-existent) black key on the left side
			key -= neighboringBlackKeys.first;
		}
		else if (offset > PW_WHITE_KEY_WIDTH - (PW_BLACK_KEY_WIDTH / 2))
		{
			// At the location of a (possibly non-existent) black key on the right side
			key += neighboringBlackKeys.second;
		}

		// For white keys in between black keys, no further adjustment is needed
	}

	return std::clamp(key, 0, NumKeys - 1);
}




void PianoView::pianoScrolled(int newPos)
{
	m_startKey = static_cast<Octave>(newPos / Piano::WhiteKeysPerOctave)
		+ WhiteKeys[newPos % Piano::WhiteKeysPerOctave];

	update();
}




void PianoView::contextMenuEvent(QContextMenuEvent *me)
{
	if (me->pos().y() > PIANO_BASE || m_piano == nullptr ||
		m_piano->instrumentTrack()->keyRangeImport())
	{
		QWidget::contextMenuEvent(me);
		return;
	}

	// check which control element is closest to the mouse and open the appropriate menu
	QString title;
	IntModel *noteModel = getNearestMarker(getKeyFromMouse(me->pos()), &title);

	CaptionMenu contextMenu(title);
	AutomatableModelView amv(noteModel, &contextMenu);
	amv.addDefaultActions(&contextMenu);
	contextMenu.exec(QCursor::pos());
}




void PianoView::mousePressEvent(QMouseEvent *me)
{
	if (me->button() == Qt::LeftButton && m_piano != nullptr)
	{
		const auto pos = position(me);

		// get pressed key
		int key_num = getKeyFromMouse(pos);
		if (pos.y() > PIANO_BASE)
		{
			const int velocity = velocityAt(pos.y(), key_num);
			// set note on
			m_piano->midiEventProcessor()->processInEvent(MidiEvent(MidiNoteOn, -1, key_num, velocity));
			m_piano->setKeyState(key_num, true);
			m_lastKey = key_num;
			m_lastVelocity = velocity;

			emit keyPressed(key_num);
		}
		else if (!m_piano->instrumentTrack()->keyRangeImport())
		{
			// upper section, select which marker (base / first / last note) will be moved
			m_movedNoteModel = getNearestMarker(key_num);

			if (me->modifiers() & Qt::ControlModifier)
			{
				new StringPairDrag("automatable_model",	QString::number(m_movedNoteModel->id()), QPixmap(), this);
				me->accept();
			}
			else
			{
				m_movedNoteModel->setInitValue(static_cast<float>(key_num));
				if (m_movedNoteModel == m_piano->instrumentTrack()->baseNoteModel()) { emit baseNoteChanged(); }	// TODO: not actually used by anything?
			}
		}
		else
		{
			m_movedNoteModel = nullptr;
		}

		// and let the user see that he pressed a key... :)
		update();
	}
}




void PianoView::mouseReleaseEvent( QMouseEvent * )
{
	if( m_lastKey != -1 )
	{
		if( m_piano != nullptr )
		{
			m_piano->midiEventProcessor()->processInEvent( MidiEvent( MidiNoteOff, -1, m_lastKey, 0 ) );
			m_piano->setKeyState( m_lastKey, false );
		}

		// and let the user see that he released a key... :)
		update();

		m_lastKey = -1;
		m_lastVelocity = -1;
		m_movedNoteModel = nullptr;
	}
}




void PianoView::mouseMoveEvent( QMouseEvent * _me )
{
	if( m_piano == nullptr )
	{
		return;
	}

	const auto pos = position(_me);

	int key_num = getKeyFromMouse(pos);
	const int velocity = velocityAt(pos.y(), key_num);

	// is the calculated key different from current key? (could be the
	// user just moved the cursor one pixel left but on the same key)
	if( key_num != m_lastKey )
	{
		const bool triggerNewKey = (_me->buttons() & Qt::LeftButton) && (pos.y() > PIANO_BASE);
		if (m_lastKey != -1 || triggerNewKey)
		{
			const int oldKey = m_lastKey;
			// Batch glissando key-off and key-on under one short audio guard so
			// the transition lands atomically without emitting GUI signals under the lock.
			{
				const auto guard = Engine::audioEngine()->requestChangesGuard();
				if (oldKey != -1)
				{
					m_piano->midiEventProcessor()->processInEvent(MidiEvent(MidiNoteOff, -1, oldKey, 0));
				}
				if (triggerNewKey)
				{
					m_piano->midiEventProcessor()->processInEvent(MidiEvent(MidiNoteOn, -1, key_num, velocity));
				}
			}
			if (oldKey != -1)
			{
				m_piano->setKeyState(oldKey, false);
				m_lastKey = -1;
				m_lastVelocity = -1;
			}
			if (triggerNewKey)
			{
				m_piano->setKeyState(key_num, true);
				m_lastKey = key_num;
				m_lastVelocity = velocity;
			}
		}
		else if ((_me->buttons() & Qt::LeftButton) && m_movedNoteModel != nullptr)
		{
			// upper section, move the base / first / last note marker
			m_movedNoteModel->setInitValue(static_cast<float>(key_num));
		}
		// and let the user see that he pressed a key... :)
		update();
	}
	else if (m_piano->isKeyPressed(key_num) && velocity != m_lastVelocity)
	{
		m_lastVelocity = velocity;
		m_piano->midiEventProcessor()->processInEvent( MidiEvent( MidiKeyPressure, -1, key_num, velocity ) );
	}

}




void PianoView::keyPressEvent( QKeyEvent * _ke )
{
	const int key_num = getKeyFromKeyEvent( _ke );

	if( _ke->isAutoRepeat() == false && key_num > -1 )
	{
		if( m_piano != nullptr )
		{
			m_piano->handleKeyPress( key_num );
			_ke->accept();
			update();
		}
	}
	else
	{
		_ke->ignore();
	}
}




void PianoView::keyReleaseEvent( QKeyEvent * _ke )
{
	const int key_num = getKeyFromKeyEvent( _ke );
	if( _ke->isAutoRepeat() == false && key_num > -1 )
	{
		if( m_piano != nullptr )
		{
			m_piano->handleKeyRelease( key_num );
			_ke->accept();
			update();
		}
	}
	else
	{
		_ke->ignore();
	}
}




void PianoView::focusOutEvent( QFocusEvent * )
{
	if( m_piano == nullptr )
	{
		return;
	}

	// focus just switched to another control inside the instrument track
	// window we live in?
	if( parentWidget()->parentWidget()->focusWidget() != this &&
		parentWidget()->parentWidget()->focusWidget() != nullptr &&
		!(parentWidget()->parentWidget()->
				focusWidget()->inherits( "QLineEdit" ) ||
		parentWidget()->parentWidget()->
				focusWidget()->inherits( "QPlainTextEdit" ) ))
	{
		// then reclaim keyboard focus!
		setFocus();
		return;
	}

	// if we lose focus, we HAVE to note off all running notes because
	// we don't receive key-release-events anymore and so the notes would
	// hang otherwise
	QVector<int> pressedKeys;
	for (int i = 0; i < NumKeys; ++i)
	{
		if (m_piano->isKeyPressed(i)) { pressedKeys.append(i); }
	}
	if (!pressedKeys.isEmpty())
	{
		{
			const auto guard = Engine::audioEngine()->requestChangesGuard();
			for (int key : pressedKeys)
			{
				m_piano->midiEventProcessor()->processInEvent(MidiEvent(MidiNoteOff, -1, key, 0));
			}
		}
		for (int key : pressedKeys)
		{
			m_piano->setKeyState(key, false);
		}
	}
	m_lastKey = -1;
	m_lastVelocity = -1;


	update();
}


void PianoView::focusInEvent( QFocusEvent * )
{
	m_piano->instrumentTrack()->autoAssignMidiDevice(true);
}



void PianoView::resizeEvent(QResizeEvent* event)
{
	QWidget::resizeEvent(event);
	m_pianoScroll->setRange(0, Piano::NumWhiteKeys -
		static_cast<int>(floor(static_cast<float>(width()) / PW_WHITE_KEY_WIDTH)));
}



// TODO: Replace the final subtract with initialising x to width / 2.
int PianoView::getKeyX( int _key_num ) const
{
	int k = m_startKey;
	if( _key_num < m_startKey )
	{
		return ( _key_num - k ) * PW_WHITE_KEY_WIDTH / 2;
	}

	int x = 0;
	int white_cnt = 0;

	while( k <= _key_num )
	{
		if( Piano::isWhiteKey( k ) )
		{
			++white_cnt;
			if( white_cnt > 1 )
			{
				x += PW_WHITE_KEY_WIDTH;
			}
			else
			{
				x += PW_WHITE_KEY_WIDTH/2;
			}
		}
		else
		{
			white_cnt = 0;
			x += PW_WHITE_KEY_WIDTH/2;
		}
		++k;
	}

	x -= PW_WHITE_KEY_WIDTH / 2;

	return x;

}



int PianoView::getKeyWidth(int key_num) const
{
	return Piano::isWhiteKey(key_num) ? PW_WHITE_KEY_WIDTH : PW_BLACK_KEY_WIDTH;
}

int PianoView::getKeyHeight(int key_num) const
{
	return Piano::isWhiteKey(key_num) ? PW_WHITE_KEY_HEIGHT : PW_BLACK_KEY_HEIGHT;
}

int PianoView::velocityAt(int y, int key_num) const
{
	const int yDiff = y - PIANO_BASE;
	if (yDiff < 0) { return 0; }
	const int maxVelocity = m_piano->instrumentTrack()->midiPort()->baseVelocity();
	const int keyHeight = getKeyHeight(key_num);
	if (yDiff > keyHeight) { return maxVelocity; }
	return static_cast<int>(static_cast<float>(yDiff) / keyHeight * maxVelocity);
}


IntModel* PianoView::getNearestMarker(int key, QString* title)
{
	const int base = m_piano->instrumentTrack()->baseNote();
	const int first = m_piano->instrumentTrack()->firstKey();
	const int last = m_piano->instrumentTrack()->lastKey();

	if (std::abs(key - base) < std::abs(key - first) && std::abs(key - base) < std::abs(key - last))
	{
		if (title) {*title = tr("Base note");}
		return m_piano->instrumentTrack()->baseNoteModel();
	}
	else if (std::abs(key - first) < std::abs(key - last))
	{
		if (title) {*title = tr("First note");}
		return m_piano->instrumentTrack()->firstKeyModel();
	}
	else
	{
		if (title) {*title = tr("Last note");}
		return m_piano->instrumentTrack()->lastKeyModel();
	}
}


void PianoView::paintEvent( QPaintEvent * )
{
	QPainter p( this );

	// set smaller font for printing number of every octave
	p.setFont(adjustedToPixelSize(p.font(), LABEL_TEXT_SIZE));


	// draw recessed Neo-Machina bar above the keyboard for octave labels and base/range markers
	p.fillRect(QRect(0, 1, width(), PIANO_BASE - 2), theme::recessedBg());

	// draw crisp hairlines framing the header bar
	p.setPen(theme::hairline());
	p.drawLine(0, 0, width(), 0);
	p.drawLine(0, PIANO_BASE - 1, width(), PIANO_BASE - 1);

	p.setPen(theme::textSecondary());

	// Controls for first / last / base key models are shown only if microtuner or its key range import are disabled
	if (m_piano != nullptr && !m_piano->instrumentTrack()->keyRangeImport())
	{
		// Draw the base note marker and first / last note boundary markers
		const int base_key = m_piano->instrumentTrack()->baseNoteModel()->value();
		const int first_key = m_piano->instrumentTrack()->firstKeyModel()->value();
		const int last_key = m_piano->instrumentTrack()->lastKeyModel()->value();
		const QColor markerColor = theme::neonCyan();

		// - prepare triangle shapes for start / end markers
		QPainterPath first_marker(QPoint(getKeyX(first_key) + 1, 1));
		first_marker.lineTo(getKeyX(first_key) + 1, PIANO_BASE);
		first_marker.lineTo(getKeyX(first_key) + PIANO_BASE / 2 + 1, PIANO_BASE / 2);

		QPainterPath last_marker(QPoint(getKeyX(last_key) + getKeyWidth(last_key), 1));
		last_marker.lineTo(getKeyX(last_key) + getKeyWidth(last_key), PIANO_BASE);
		last_marker.lineTo(getKeyX(last_key) + getKeyWidth(last_key) - PIANO_BASE / 2, PIANO_BASE / 2);

		// - fill all markers with subtle neon highlight on base key
		const QRect baseRect(getKeyX(base_key), 1, getKeyWidth(base_key) - 1, PIANO_BASE - 2);
		p.fillRect(baseRect.adjusted(-2, 0, 2, 0), theme::withAlpha(markerColor, 55));
		p.fillRect(baseRect, markerColor);
		p.fillPath(first_marker, markerColor);
		p.fillPath(last_marker, markerColor);
	}

	auto paintPressedGlow = [&](const QRect& keyRect, bool isBlack) {
		p.save();
		const QColor glow = theme::neonCyan();
		p.fillRect(keyRect, theme::withAlpha(glow, isBlack ? 115 : 95));
		p.setPen(QPen(theme::withAlpha(glow, 220), 1.0));
		p.drawRect(keyRect.adjusted(0, 0, -1, -1));
		const QRect tipRect(keyRect.left() + 1, keyRect.bottom() - 4, std::max(1, keyRect.width() - 2), 3);
		p.fillRect(tipRect, theme::withAlpha(glow.lighter(135), 220));
		p.restore();
	};

	auto paintKey = [&](int key, int x, bool black) {
		const bool mapped = m_piano && m_piano->instrumentTrack()->isKeyMapped(key);
		const bool pressed = mapped && m_piano->isKeyPressed(key);
		const QPixmap& pm = !mapped
			? (black ? m_blackKeyDisabledPm : m_whiteKeyDisabledPm)
			: pressed
				? (black ? m_blackKeyPressedPm : m_whiteKeyPressedPm)
				: (black ? m_blackKeyPm : m_whiteKeyPm);
		p.drawPixmap(x, PIANO_BASE, pm);
		if (pressed)
		{
			paintPressedGlow(QRect(x, PIANO_BASE,
				black ? PW_BLACK_KEY_WIDTH : PW_WHITE_KEY_WIDTH,
				black ? PW_BLACK_KEY_HEIGHT : PW_WHITE_KEY_HEIGHT), black);
		}
	};

	int cur_key = m_startKey;

	// draw all white keys...
	for (int x = 0; x < width();)
	{
		while (Piano::isBlackKey(cur_key))
		{
			++cur_key;
		}

		paintKey(cur_key, x, false);

		x += PW_WHITE_KEY_WIDTH;

		if ((Key)(cur_key % KeysPerOctave) == Key::C)
		{
			// label key of note C with "C" and number of current octave
			p.setPen(theme::textSecondary());
			p.drawText(x - PW_WHITE_KEY_WIDTH, LABEL_TEXT_SIZE + 2,
					   QString("C") + QString::number(FirstOctave + cur_key / KeysPerOctave));
		}
		++cur_key;
	}

	// reset all values, because now we're going to draw all black keys
	cur_key = m_startKey;
	int white_cnt = 0;

	int startKey = m_startKey;
	if (startKey > 0 && Piano::isBlackKey(--startKey))
	{
		paintKey(startKey, 0 - PW_WHITE_KEY_WIDTH / 2, true);
	}

	// now draw all black keys...
	for (int x = 0; x < width();)
	{
		if (Piano::isBlackKey(cur_key))
		{
			paintKey(cur_key, x + PW_WHITE_KEY_WIDTH / 2, true);
			x += PW_WHITE_KEY_WIDTH;
			white_cnt = 0;
		}
		else
		{
			// simple workaround for increasing x if there were two
			// white keys (e.g. between E and F)
			++white_cnt;
			if (white_cnt > 1)
			{
				x += PW_WHITE_KEY_WIDTH;
			}
		}
		// stop drawing when all keys are drawn, even if an extra black key could fit
		if (++cur_key == NumKeys) {break;}
	}
}


} // namespace mxm::gui

