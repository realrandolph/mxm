/*
 * TrackContainerView.cpp - view-component for TrackContainer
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

#include "TrackContainerView.h"


#include <QHBoxLayout>
#include <QLabel>
#include <QLayout>
#include <QPushButton>
#include <QScrollBar>
#include <QWheelEvent>

#include <utility>

#include "TrackContainer.h"
#include "AudioEngine.h"
#include "DataFile.h"
#include "MainWindow.h"
#include "FileBrowser.h"
#include "ImportFilter.h"
#include "Instrument.h"
#include "InstrumentTrack.h"
#include "PatternTrack.h"
#include "ProjectSessionController.h"
#include "Song.h"
#include "StringPairDrag.h"
#include "TrackView.h"
#include "GuiApplication.h"
#include "PluginFactory.h"

namespace mxm
{

using namespace std;


InstrumentLoaderThread::InstrumentLoaderThread( QObject *parent, InstrumentTrack *it, QString name ) :
	QThread( parent ),
	m_it( it ),
	m_name( name )
{
	m_containerThread = thread();
	connect( this, &QThread::finished, this, &QObject::deleteLater );
}




void InstrumentLoaderThread::run()
{
	Instrument *i = m_it->loadInstrument(m_name, nullptr,
										 true /*always DnD*/);
	if (!i) { return; }
	QObject *parent = i->parent();
	i->setParent( 0 );
	i->moveToThread( m_containerThread );
	i->setParent( parent );
}

namespace gui
{

TrackContainerView::TrackContainerView( TrackContainer * _tc ) :
	QWidget(),
	ModelView( nullptr, this ),
	JournallingObject(),
	SerializingObjectHook(),
	m_currentPosition( 0, 0 ),
	m_tc( _tc ),
	m_trackViews(),
	m_scrollArea( new scrollArea( this ) ),
	m_ppb( DEFAULT_PIXELS_PER_BAR ),
	m_rubberBand( new RubberBand( m_scrollArea ) )
{
	m_tc->setHook( this );
	//keeps the direction of the widget, undepended on the locale
	setLayoutDirection( Qt::LeftToRight );

	// The main layout - by default it only contains the scroll area,
	// but SongEditor uses the layout to add a TimeLineWidget on top
	auto layout = new QVBoxLayout(this);
	layout->setContentsMargins(0, 0, 0, 0);
	layout->setSpacing( 0 );

	// Dynamic bar for track folders and organizational groups (hidden when empty).
	m_orgBar = new QWidget(this);
	m_orgBar->setObjectName(QStringLiteral("trackOrganizationBar"));
	m_orgBarLayout = new QHBoxLayout(m_orgBar);
	m_orgBarLayout->setContentsMargins(6, 3, 6, 3);
	m_orgBarLayout->setSpacing(6);
	m_orgBar->hide();
	layout->addWidget(m_orgBar);
	layout->addWidget( m_scrollArea );

	// The widget that will contain all TrackViews
	auto scrollContent = new QWidget;
	m_scrollLayout = new QVBoxLayout( scrollContent );
	m_scrollLayout->setContentsMargins(0, 0, 0, 0);
	m_scrollLayout->setSpacing( 0 );
	m_scrollLayout->setSizeConstraint( QLayout::SetMinAndMaxSize );

	m_scrollArea->setWidget( scrollContent );
	m_scrollArea->setWidgetResizable(true);

	m_scrollArea->show();
	m_rubberBand->hide();
	m_rubberBand->setEnabled( false );

	setAcceptDrops( true );

	connect( Engine::getSong(), SIGNAL(timeSignatureChanged(int,int)),
						this, SLOT(realignTracks()));
	connect( m_tc, SIGNAL(trackAdded(mxm::Track*)),
			this, SLOT(createTrackView(mxm::Track*)),
			Qt::QueuedConnection );
	connect( m_tc, &TrackContainer::organizationChanged, this, [this]()
	{
		refreshOrganizationBar();
		realignTracks();
		for (TrackView* tv : m_trackViews)
		{
			if (tv)
			{
				tv->update();
				if (auto* tcw = tv->getTrackContentWidget()) { tcw->update(); }
			}
		}
	});
	refreshOrganizationBar();
}




TrackContainerView::~TrackContainerView()
{
	while( !m_trackViews.empty() )
	{
		delete m_trackViews.takeLast();
	}
}





void TrackContainerView::saveSettings( QDomDocument & _doc,
							QDomElement & _this )
{
	MainWindow::saveWidgetState( this, _this );
}




void TrackContainerView::loadSettings( const QDomElement & _this )
{
	MainWindow::restoreWidgetState( this, _this );
}




TrackView * TrackContainerView::addTrackView( TrackView * _tv )
{
	m_trackViews.push_back( _tv );
	m_scrollLayout->addWidget( _tv );
	connect(this, &TrackContainerView::positionChanged,
		_tv->getTrackContentWidget(), &TrackContentWidget::changePosition);
	realignTracks();
	return( _tv );
}




void TrackContainerView::removeTrackView( TrackView * _tv )
{
	int index = m_trackViews.indexOf( _tv );
	if( index != -1 )
	{
		m_trackViews.removeAt( index );

		disconnect(_tv->getTrackContentWidget());
		m_scrollLayout->removeWidget( _tv );

		realignTracks();
		if( Engine::getSong() )
		{
			Engine::getSong()->setModified();
		}
	}
}




void TrackContainerView::moveTrackView( TrackView * trackView, int indexTo )
{
	// Can't move out of bounds
	if ( indexTo >= m_trackViews.size() || indexTo < 0 ) { return; }

	// Does not need to move to itself
	int indexFrom = m_trackViews.indexOf( trackView );
	if ( indexFrom == indexTo ) { return; }

	PatternTrack::swapPatternTracks( trackView->getTrack(),
			m_trackViews[indexTo]->getTrack() );

	m_tc->moveTrack(trackView->getTrack(), indexTo);

	m_scrollLayout->removeWidget( trackView );
	m_scrollLayout->insertWidget( indexTo, trackView );

	m_trackViews.move( indexFrom, indexTo );

	realignTracks();
}




void TrackContainerView::moveTrackViewUp( TrackView * trackView )
{
	int index = m_trackViews.indexOf( trackView );

	moveTrackView( trackView, index - 1 );
}




void TrackContainerView::moveTrackViewDown( TrackView * trackView )
{
	int index = m_trackViews.indexOf( trackView );

	moveTrackView( trackView, index + 1 );
}

void TrackContainerView::scrollToTrackView( TrackView * _tv )
{
	if (!m_trackViews.contains(_tv))
	{
		qWarning("TrackContainerView::scrollToTrackView: TrackView is not owned by this");
	}
	else
	{
		int currentScrollTop = m_scrollArea->verticalScrollBar()->value();
		int scrollAreaHeight = m_scrollArea->size().height();
		int trackViewTop = _tv->pos().y();
		int trackViewBottom = trackViewTop + _tv->size().height();

		// displayed_location = widget_location - currentScrollTop
		// want to make sure that the widget top has displayed location > 0,
		// and widget bottom < scrollAreaHeight
		// trackViewTop - scrollY > 0 && trackViewBottom - scrollY < scrollAreaHeight
		// therefore scrollY < trackViewTop && scrollY > trackViewBottom - scrollAreaHeight
		int newScroll = std::max( trackViewBottom-scrollAreaHeight, std::min(currentScrollTop, trackViewTop) );
		m_scrollArea->verticalScrollBar()->setValue(newScroll);
	}
}




void TrackContainerView::refreshOrganizationBar()
{
	if (!m_orgBar || !m_orgBarLayout || !m_tc) { return; }

	while (QLayoutItem* item = m_orgBarLayout->takeAt(0))
	{
		if (QWidget* w = item->widget())
		{
			w->hide();
			w->deleteLater();
		}
		delete item;
	}

	const auto& folders = m_tc->folders();
	const auto& groups = m_tc->trackGroups();
	if (folders.empty() && groups.empty())
	{
		m_orgBar->hide();
		return;
	}

	const auto makePill = [this]()
	{
		auto* pill = new QWidget(m_orgBar);
		auto* row = new QHBoxLayout(pill);
		row->setContentsMargins(4, 1, 4, 1);
		row->setSpacing(2);
		m_orgBarLayout->addWidget(pill);
		return std::pair{pill, row};
	};

	const auto addMuteSolo = [this](QHBoxLayout* row, QWidget* parent,
		const QString& muteTip, const QString& muteName,
		const QString& soloTip, const QString& soloName,
		bool muted, bool solo, auto setMuted, auto setSolo)
	{
		auto* muteBtn = new QPushButton(QStringLiteral("M"), parent);
		muteBtn->setObjectName(QStringLiteral("orgMuteBtn"));
		muteBtn->setCheckable(true);
		muteBtn->setChecked(muted);
		muteBtn->setFixedWidth(22);
		muteBtn->setToolTip(muteTip);
		muteBtn->setAccessibleName(muteName);
		connect(muteBtn, &QPushButton::toggled, this, [setMuted](bool on) { setMuted(on); });

		auto* soloBtn = new QPushButton(QStringLiteral("S"), parent);
		soloBtn->setObjectName(QStringLiteral("orgSoloBtn"));
		soloBtn->setCheckable(true);
		soloBtn->setChecked(solo);
		soloBtn->setFixedWidth(22);
		soloBtn->setToolTip(soloTip);
		soloBtn->setAccessibleName(soloName);
		connect(soloBtn, &QPushButton::toggled, this, [setSolo](bool on) { setSolo(on); });

		row->addWidget(muteBtn);
		row->addWidget(soloBtn);
	};

	for (const auto& folder : folders)
	{
		auto [pill, row] = makePill();
		const QString fid = folder.id;
		auto* toggleBtn = new QPushButton(
			QStringLiteral("%1 %2").arg(folder.collapsed ? QStringLiteral("▸") : QStringLiteral("▾"), folder.name),
			pill);
		toggleBtn->setToolTip(folder.collapsed
			? tr("Expand folder \"%1\"").arg(folder.name)
			: tr("Collapse folder \"%1\"").arg(folder.name));
		toggleBtn->setAccessibleName(tr("Toggle folder %1").arg(folder.name));
		connect(toggleBtn, &QPushButton::clicked, this, [this, fid, collapsed = folder.collapsed]()
		{
			m_tc->setFolderCollapsed(fid, !collapsed);
		});
		row->addWidget(toggleBtn);
		addMuteSolo(row, pill,
			tr("Mute folder \"%1\"").arg(folder.name), tr("Mute folder %1").arg(folder.name),
			tr("Solo folder \"%1\"").arg(folder.name), tr("Solo folder %1").arg(folder.name),
			folder.muted, folder.solo,
			[this, fid](bool on) { m_tc->setFolderMuted(fid, on); },
			[this, fid](bool on) { m_tc->setFolderSolo(fid, on); });
	}

	for (const auto& group : groups)
	{
		auto [pill, row] = makePill();
		const QString gid = group.id;
		auto* lbl = new QLabel(QStringLiteral("◆ %1").arg(group.name), pill);
		lbl->setToolTip(tr("Track Group \"%1\" (organizational only; audio routing unchanged)").arg(group.name));
		row->addWidget(lbl);
		addMuteSolo(row, pill,
			tr("Mute group \"%1\"").arg(group.name), tr("Mute group %1").arg(group.name),
			tr("Solo group \"%1\"").arg(group.name), tr("Solo group %1").arg(group.name),
			group.muted, group.solo,
			[this, gid](bool on) { m_tc->setTrackGroupMuted(gid, on); },
			[this, gid](bool on) { m_tc->setTrackGroupSolo(gid, on); });
	}

	m_orgBarLayout->addStretch(1);
	m_orgBar->show();
}

void TrackContainerView::realignTracks()
{
	for (const auto& trackView : m_trackViews)
	{
		const Track* track = trackView->getTrack();
		const bool hidden = m_tc && track && m_tc->isTrackHiddenByCollapsedFolder(track);
		trackView->setVisible(!hidden);
		if (!hidden)
		{
			if (m_tc && track)
			{
				QStringList tags;
				if (const auto* f = m_tc->findFolder(track->folderId()))
				{
					tags << tr("Folder: %1").arg(f->name);
				}
				if (const auto* g = m_tc->findTrackGroup(track->groupId()))
				{
					tags << tr("Group: %1").arg(g->name);
				}
				if (track->muteGroup() > 0)
				{
					tags << tr("Mute Group: %1").arg(track->muteGroup());
				}
				trackView->setToolTip(tags.join(QStringLiteral(" • ")));
			}
			trackView->update();
		}
	}

	emit tracksRealigned();
}




TrackView * TrackContainerView::createTrackView( Track * _t )
{
	//m_tc->addJournalCheckPoint();

	// Avoid duplicating track views
	for (const auto& trackView : m_trackViews)
	{
		if (trackView->getTrack() == _t) { return trackView; }
	}

	return _t->createView( this );
}




void TrackContainerView::deleteTrackView( TrackView * _tv )
{
	//m_tc->addJournalCheckPoint();

	Track * t = _tv->getTrack();
	removeTrackView( _tv );
	delete _tv;

	Engine::audioEngine()->requestChangeInModel();
	delete t;
	Engine::audioEngine()->doneChangeInModel();
}




const TrackView * TrackContainerView::trackViewAt( const int _y ) const
{
	const int abs_y = _y + m_scrollArea->verticalScrollBar()->value();
	int y_cnt = 0;

//	debug code
//	qDebug( "abs_y %d", abs_y );

	for (const auto& trackView : m_trackViews)
	{
		if (trackView->isHidden()) { continue; }
		const int y_cnt1 = y_cnt;
		y_cnt += trackView->height();
		if (abs_y >= y_cnt1 && abs_y < y_cnt) { return trackView; }
	}
	return( nullptr );
}




bool TrackContainerView::allowRubberband() const
{
	return( false );
}




bool TrackContainerView::knifeMode() const
{
	return false;
}




void TrackContainerView::setPixelsPerBar( int ppb )
{
	m_ppb = ppb;

	// tell all TrackContentWidgets to update their background tile pixmap
	for (const auto& trackView : m_trackViews)
	{
		trackView->getTrackContentWidget()->updateBackground();
	}
}




void TrackContainerView::clearAllTracks()
{
	while( !m_trackViews.empty() )
	{
		TrackView * tv = m_trackViews.takeLast();
		Track * t = tv->getTrack();
		delete tv;
		delete t;
	}
}




void TrackContainerView::dragEnterEvent( QDragEnterEvent * _dee )
{
	StringPairDrag::processDragEnterEvent( _dee,
		QString( "presetfile,pluginpresetfile,samplefile,instrument,"
				"importedproject,soundfontfile,patchfile,vstpluginfile,projectfile,"
				"track_%1,track_%2" ).
						arg( static_cast<int>(Track::Type::Instrument) ).
						arg( static_cast<int>(Track::Type::Sample) ) );
}




void TrackContainerView::stopRubberBand()
{
	m_rubberBand->hide();
	m_rubberBand->setEnabled( false );
}




void TrackContainerView::dropEvent( QDropEvent * _de )
{
	QString type = StringPairDrag::decodeKey( _de );
	QString value = StringPairDrag::decodeValue( _de );
	if( type == "instrument" )
	{
		auto it = dynamic_cast<InstrumentTrack*>(Track::create(Track::Type::Instrument, m_tc));
		if( value == QLatin1String( "vestige" ) )
		{
			it->loadInstrument( value, nullptr, true );
		}
		else
		{
			auto ilt = new InstrumentLoaderThread(this, it, value);
			ilt->start();
		}
		//it->toggledInstrumentTrackButton( true );
		_de->accept();
	}
	else if( type == "samplefile" || type == "pluginpresetfile"
		|| type == "soundfontfile" || type == "vstpluginfile"
		|| type == "patchfile" )
	{
		auto it = dynamic_cast<InstrumentTrack*>(Track::create(Track::Type::Instrument, m_tc));
		PluginFactory::PluginInfoAndKey piakn =
			getPluginFactory()->pluginSupportingExtension(FileItem::extension(value));
		Instrument * i = it->loadInstrument(piakn.info.name(), &piakn.key);
		i->loadFile( value );
		//it->toggledInstrumentTrackButton( true );
		_de->accept();
	}
	else if( type == "presetfile" )
	{
		DataFile dataFile( value );
		auto it = dynamic_cast<InstrumentTrack*>(Track::create(Track::Type::Instrument, m_tc));
		it->loadPreset(dataFile.content().toElement());

		//it->toggledInstrumentTrackButton( true );
		_de->accept();
	}
	else if( type == "importedproject" )
	{
		ImportFilter::import( value, m_tc );
		_de->accept();
	}

	else if( type == "projectfile")
	{
		if( getGUI()->mainWindow()->mayChangeProject(true) )
		{
			if (auto* controller = getGUI()->mainWindow()->sessionController())
			{
				if (value.endsWith(QStringLiteral(".mxmp"), Qt::CaseInsensitive))
				{
					controller->requestOpenPackage(value);
				}
				else
				{
					controller->requestOpenFile(value);
				}
			}
		}
		_de->accept();
	}

	else if( type.left( 6 ) == "track_" )
	{
		DataFile dataFile( value.toUtf8() );
		Track::create( dataFile.content().firstChild().toElement(), m_tc );
		_de->accept();
	}
}




RubberBand *TrackContainerView::rubberBand() const
{
	return m_rubberBand;
}




TrackContainerView::scrollArea::scrollArea( TrackContainerView * _parent ) :
	QScrollArea( _parent ),
	m_trackContainerView( _parent )
{
	setFrameStyle( QFrame::NoFrame );
	setHorizontalScrollBarPolicy( Qt::ScrollBarAlwaysOff );
}




void TrackContainerView::scrollArea::wheelEvent( QWheelEvent * _we )
{
	// always pass wheel-event to parent-widget (song-editor
	// pattern-editor etc.) because they might want to use it for zooming
	// or scrolling left/right if a modifier-key is pressed, otherwise
	// they do not accept it and we pass it up to QScrollArea
	m_trackContainerView->wheelEvent( _we );
	if( !_we->isAccepted() )
	{
		QScrollArea::wheelEvent( _we );
	}
}




unsigned int TrackContainerView::totalHeightOfTracks() const
{
	unsigned int heightSum = 0;
	for (auto & trackView : m_trackViews)
	{
		if (trackView->isHidden()) { continue; }
		heightSum += trackView->getTrack()->getHeight();
	}
	return heightSum;
}

} // namespace gui


} // namespace mxm
