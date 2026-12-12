/*
 * MidiWinMM.cpp - WinMM MIDI client
 *
 * Copyright (c) 2008-2014 Tobias Doerffel <tobydox/at/users.sourceforge.net>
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

#include "MidiWinMM.h"

#ifdef MXM_HAVE_WINMM

#include <chrono>

#include <QMutex>


namespace mxm
{

namespace
{

// WinMM stamps input messages in milliseconds since midiInStart(). The counter
// is anchored to the steady clock per device so that a drained backlog keeps
// the timing of the individual messages.
struct InputClock
{
	MidiEvent::InputTimestamp anchor;
	DWORD lastTimestamp;
};

QMutex s_inputClockMutex;
QMap<HMIDIIN, InputClock> s_inputClocks;

// Timestamp of the MIM_DATA message currently being dispatched, handed from
// the driver callback to handleInputEvent() on the same thread.
thread_local MidiEvent::InputTimestamp s_callbackTimestamp;
thread_local bool s_hasCallbackTimestamp = false;


MidiEvent::InputTimestamp winmmInputTimestamp(
		HMIDIIN _device,
		DWORD _timestamp,
		MidiEvent::InputTimestamp _receiptTime )
{
	QMutexLocker locker( &s_inputClockMutex );

	auto it = s_inputClocks.find( _device );
	if( it == s_inputClocks.end() )
	{
		return _receiptTime;
	}

	// The millisecond counter wraps after about 49.7 days.
	if( _timestamp < it->lastTimestamp )
	{
		it->anchor += std::chrono::milliseconds( 4294967296LL );
	}
	it->lastTimestamp = _timestamp;

	const auto eventTime = it->anchor + std::chrono::milliseconds( _timestamp );

	// Driver timestamps never run ahead of the receipt time in practice, but
	// clamp anyway to keep the timestamp race-free with now().
	return eventTime < _receiptTime ? eventTime : _receiptTime;
}


void setInputClock( HMIDIIN _device, MidiEvent::InputTimestamp _startTime )
{
	QMutexLocker locker( &s_inputClockMutex );
	s_inputClocks.insert( _device, InputClock{ _startTime, 0 } );
}


void clearInputClocks()
{
	QMutexLocker locker( &s_inputClockMutex );
	s_inputClocks.clear();
}

} // namespace



MidiWinMM::MidiWinMM() :
	MidiClient(),
	m_inputDevices(),
	m_outputDevices(),
	m_inputSubs(),
	m_outputSubs()
{
	openDevices();
}




MidiWinMM::~MidiWinMM()
{
	closeDevices();
}




void MidiWinMM::processOutEvent( const MidiEvent& event, const TimePos& time, const MidiPort* port )
{
	const DWORD shortMsg = ( event.type() + event.channel() ) +
				( ( event.param( 0 ) & 0xff ) << 8 ) +
				( ( event.param( 1 ) & 0xff ) << 16 );

	QStringList outDevs;
	for( SubMap::ConstIterator it = m_outputSubs.begin(); it != m_outputSubs.end(); ++it )
	{
		for( MidiPortList::ConstIterator jt = it.value().begin(); jt != it.value().end(); ++jt )
		{
			if( *jt == port )
			{
				outDevs += it.key();
				break;
			}
		}
	}

	for( QMap<HMIDIOUT, QString>::Iterator it = m_outputDevices.begin(); it != m_outputDevices.end(); ++it )
	{
		if( outDevs.contains( *it ) )
		{
			midiOutShortMsg( it.key(), shortMsg );
		}
	}
}




void MidiWinMM::applyPortMode( MidiPort* port )
{
	// make sure no subscriptions exist which are not possible with
	// current port-mode
	if( !port->isInputEnabled() )
	{
		for( SubMap::Iterator it = m_inputSubs.begin(); it != m_inputSubs.end(); ++it )
		{
			it.value().removeAll( port );
		}
	}

	if( !port->isOutputEnabled() )
	{
		for( SubMap::Iterator it = m_outputSubs.begin(); it != m_outputSubs.end(); ++it )
		{
			it.value().removeAll( port );
		}
	}
}




void MidiWinMM::removePort( MidiPort* port )
{
	for( SubMap::Iterator it = m_inputSubs.begin(); it != m_inputSubs.end(); ++it )
	{
		it.value().removeAll( port );
	}

	for( SubMap::Iterator it = m_outputSubs.begin(); it != m_outputSubs.end(); ++it )
	{
		it.value().removeAll( port );
	}

	MidiClient::removePort( port );
}




QString MidiWinMM::sourcePortName( const MidiEvent& event ) const
{
	if( event.sourcePort() )
	{
		return m_inputDevices.value( *static_cast<const HMIDIIN *>( event.sourcePort() ) );
	}

	return MidiClient::sourcePortName( event );
}




void MidiWinMM::subscribeReadablePort( MidiPort* port, const QString& dest, bool subscribe )
{
	if( subscribe && port->isInputEnabled() == false )
	{
		qWarning( "port %s can't be (un)subscribed!\n", port->displayName().toLatin1().constData() );
		return;
	}

	m_inputSubs[dest].removeAll( port );
	if( subscribe )
	{
		m_inputSubs[dest].push_back( port );
	}
}




void MidiWinMM::subscribeWritablePort( MidiPort* port, const QString& dest, bool subscribe )
{
	if( subscribe && port->isOutputEnabled() == false )
	{
		qWarning( "port %s can't be (un)subscribed!\n", port->displayName().toLatin1().constData() );
		return;
	}

	m_outputSubs[dest].removeAll( port );
	if( subscribe )
	{
		m_outputSubs[dest].push_back( port );
	}
}




void WINAPI CALLBACK MidiWinMM::inputCallback( HMIDIIN hm, UINT msg, DWORD_PTR inst, DWORD_PTR param1, DWORD_PTR param2 )
{
	if( msg == MIM_DATA )
	{
		s_callbackTimestamp = winmmInputTimestamp( hm,
				static_cast<DWORD>( param2 ),
				std::chrono::steady_clock::now() );
		s_hasCallbackTimestamp = true;

		( (MidiWinMM *) inst )->handleInputEvent( hm, param1 );
	}
}




void MidiWinMM::handleInputEvent( HMIDIIN hm, DWORD ev )
{
	const int cmd = ev & 0xff;
	if( cmd == MidiActiveSensing )
	{
		return;
	}
	const int par1 = ( ev >> 8 ) & 0xff;
	const int par2 = ev >> 16;
	const MidiEventTypes cmdtype = static_cast<MidiEventTypes>( cmd & 0xf0 );
	const int chan = cmd & 0x0f;

	const QString d = m_inputDevices.value( hm );
	if( d.isEmpty() || !m_inputSubs.contains( d ) )
	{
		return;
	}

	const MidiEvent::InputTimestamp inputTime = s_hasCallbackTimestamp
			? s_callbackTimestamp
			: std::chrono::steady_clock::now();

	const MidiPortList & l = m_inputSubs[d];
	for (MidiPortList::ConstIterator it = l.begin(); it != l.end(); ++it)
	{
		auto processInput = [&it, inputTime]( MidiEvent event )
		{
			event.setInputTimestamp( inputTime );
			( *it )->processInEvent( event );
		};

		switch (cmdtype)
		{
			case MidiNoteOn:
			case MidiNoteOff:
			case MidiKeyPressure:
			case MidiControlChange:
			case MidiProgramChange:
			case MidiChannelPressure:
				processInput(MidiEvent(cmdtype, chan, par1, par2 & 0xff, &hm));
				break;

			case MidiPitchBend:
				processInput(MidiEvent(cmdtype, chan, par1 + par2 * 128, 0, &hm));
				break;

			default:
				qWarning("MidiWinMM: unhandled input event %d\n", cmdtype);
				break;
		}
	}
}




void MidiWinMM::updateDeviceList()
{
	closeDevices();
	openDevices();

	emit readablePortsChanged();
	emit writablePortsChanged();
}



void MidiWinMM::closeDevices()
{
	m_inputSubs.clear();
	m_outputSubs.clear();

	QMapIterator<HMIDIIN, QString> i( m_inputDevices );

	HMIDIIN hInDev;
	while( i.hasNext() )
	{
		hInDev = i.next().key();
		midiInReset( hInDev );
		midiInClose( hInDev );
	}

	QMapIterator<HMIDIOUT, QString> o( m_outputDevices );
	while( o.hasNext() )
	{
		midiOutClose( o.next().key() );
	}

	m_inputDevices.clear();
	m_outputDevices.clear();

	clearInputClocks();
}




void MidiWinMM::openDevices()
{
	m_inputDevices.clear();
	for( unsigned int i = 0; i < midiInGetNumDevs(); ++i )
	{
		MIDIINCAPSW c;
		midiInGetDevCapsW(i, &c, sizeof(c));
		HMIDIIN hm = 0;
		MMRESULT res = midiInOpen( &hm, i, (DWORD_PTR) &inputCallback,
						(DWORD_PTR) this,
							CALLBACK_FUNCTION );
		if( res == MMSYSERR_NOERROR )
		{
			m_inputDevices[hm] = QString::fromWCharArray(c.szPname);
			// The WinMM timestamp counter starts at midiInStart().
			setInputClock( hm, std::chrono::steady_clock::now() );
			midiInStart( hm );
		}
	}

	m_outputDevices.clear();
	for( unsigned int i = 0; i < midiOutGetNumDevs(); ++i )
	{
		MIDIOUTCAPSW c;
		midiOutGetDevCapsW(i, &c, sizeof(c));
		HMIDIOUT hm = 0;
		MMRESULT res = midiOutOpen( &hm, i, 0, 0, CALLBACK_NULL );
		if( res == MMSYSERR_NOERROR )
		{
			m_outputDevices[hm] = QString::fromWCharArray(c.szPname);
		}
	}
}


} // namespace mxm

#endif // MXM_HAVE_WINMM
