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


#include <QContextMenuEvent>
#include <QDialog>
#include <QDialogButtonBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLayout>
#include <QLineEdit>
#include <QMenu>
#include <QPainter>
#include <QPushButton>
#include <QScrollBar>
#include <QSet>
#include <QSignalBlocker>
#include <QVBoxLayout>
#include <QWheelEvent>

#include <algorithm>
#include <functional>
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
#include "Track.h"
#include "TrackGrip.h"
#include "TrackOperationsWidget.h"
#include "TrackView.h"
#include "UiTheme.h"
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

class TrackGroupHeaderWidget : public QWidget
{
public:
	TrackGroupHeaderWidget(TrackContainer* tc, const QString& groupId, QWidget* parent = nullptr)
		: QWidget(parent)
		, m_tc(tc)
		, m_groupId(groupId)
	{
		setObjectName(QStringLiteral("trackGroupHeader"));
		setAttribute(Qt::WA_StyledBackground, true);
		setFixedHeight(theme::ControlHeightDefault);
		setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);

		m_layout = new QHBoxLayout(this);
		m_layout->setContentsMargins(6, 0, 8, 0);
		m_layout->setSpacing(6);

		m_toggleBtn = new QPushButton(this);
		m_toggleBtn->setObjectName(QStringLiteral("trackGroupToggle"));
		m_toggleBtn->setFlat(true);
		m_toggleBtn->setCursor(Qt::PointingHandCursor);
		connect(m_toggleBtn, &QPushButton::clicked, this, [this]()
		{
			if (!m_tc) { return; }
			if (const auto* g = m_tc->findTrackGroup(m_groupId))
			{
				m_tc->setTrackGroupCollapsed(m_groupId, !g->collapsed);
			}
		});
		m_layout->addWidget(m_toggleBtn);

		m_countLabel = new QLabel(this);
		m_countLabel->setObjectName(QStringLiteral("trackGroupCount"));
		m_countLabel->setFont(theme::tabularMonoFont(theme::FontSizeCaption));
		m_layout->addWidget(m_countLabel);

		m_layout->addStretch(1);

		m_stateBadge = new QLabel(this);
		m_stateBadge->setObjectName(QStringLiteral("trackGroupStateBadge"));
		m_stateBadge->setFont(theme::microLegendFont(font(), theme::FontSizeMicro, true));
		m_stateBadge->hide();
		m_layout->addWidget(m_stateBadge);

		m_muteBtn = new QPushButton(this);
		m_muteBtn->setObjectName(QStringLiteral("btn-mute"));
		m_muteBtn->setCheckable(true);
		connect(m_muteBtn, &QPushButton::toggled, this, [this](bool on)
		{
			if (m_tc) { m_tc->setTrackGroupMuted(m_groupId, on); }
		});
		m_layout->addWidget(m_muteBtn);

		m_soloBtn = new QPushButton(this);
		m_soloBtn->setObjectName(QStringLiteral("btn-solo"));
		m_soloBtn->setCheckable(true);
		connect(m_soloBtn, &QPushButton::toggled, this, [this](bool on)
		{
			if (m_tc) { m_tc->setTrackGroupSolo(m_groupId, on); }
		});
		m_layout->addWidget(m_soloBtn);

		m_menuBtn = new QPushButton(QStringLiteral("⋯"), this);
		m_menuBtn->setObjectName(QStringLiteral("trackGroupMenuBtn"));
		m_menuBtn->setFlat(true);
		m_menuBtn->setCursor(Qt::PointingHandCursor);
		m_menuBtn->setFixedSize(theme::ControlHeightCompact, theme::ControlHeightCompact);
		m_menuBtn->setToolTip(TrackContainer::tr("Group actions (Rename, New Subgroup, Ungroup)"));
		m_menuBtn->setAccessibleName(TrackContainer::tr("Group actions menu"));
		connect(m_menuBtn, &QPushButton::clicked, this, [this]()
		{
			showGroupMenu(m_menuBtn->mapToGlobal(QPoint(0, m_menuBtn->height())));
		});
		m_layout->addWidget(m_menuBtn);
	}

	void updateFromGroup(const TrackContainer::TrackGroup& group, int depth, int memberCount)
	{
		m_depth = depth;
		m_layout->setContentsMargins(8 + depth * 12, 0, 8, 0);

		const QString glyph = group.collapsed ? QStringLiteral("▸") : QStringLiteral("▾");
		m_toggleBtn->setText(QStringLiteral("%1 %2").arg(glyph, group.name));
		m_toggleBtn->setToolTip(group.collapsed
			? TrackContainer::tr("Expand group \"%1\"").arg(group.name)
			: TrackContainer::tr("Collapse group \"%1\"").arg(group.name));
		m_toggleBtn->setAccessibleName(TrackContainer::tr("Toggle group %1").arg(group.name));

		m_countLabel->setText(TrackContainer::tr("%n track(s)", "", memberCount));
		m_countLabel->setToolTip(TrackContainer::tr("%n track(s) in group \"%1\"", "", memberCount).arg(group.name));

		{
			const QSignalBlocker blockMute(m_muteBtn);
			m_muteBtn->setChecked(group.muted);
		}
		m_muteBtn->setToolTip(TrackContainer::tr("Mute group \"%1\"").arg(group.name));
		m_muteBtn->setAccessibleName(TrackContainer::tr("Mute group %1").arg(group.name));

		{
			const QSignalBlocker blockSolo(m_soloBtn);
			m_soloBtn->setChecked(group.solo);
		}
		m_soloBtn->setToolTip(TrackContainer::tr("Solo group \"%1\"").arg(group.name));
		m_soloBtn->setAccessibleName(TrackContainer::tr("Solo group %1").arg(group.name));

		m_menuBtn->setAccessibleName(TrackContainer::tr("Group actions menu for %1").arg(group.name));

		// Non-color state badge for muted / soloed groups
		if (group.muted && group.solo)
		{
			m_stateBadge->setText(TrackContainer::tr("MUTE · SOLO"));
			m_stateBadge->setStyleSheet(QStringLiteral(
				"QLabel { color: %1; border: 1px solid %1; border-radius: 2px; padding: 0 4px; }")
				.arg(theme::semanticColor(theme::SemanticState::Muted).name()));
			m_stateBadge->setAccessibleName(TrackContainer::tr("Group is muted and soloed"));
			m_stateBadge->show();
		}
		else if (group.muted)
		{
			m_stateBadge->setText(TrackContainer::tr("MUTE"));
			m_stateBadge->setStyleSheet(QStringLiteral(
				"QLabel { color: %1; border: 1px solid %1; border-radius: 2px; padding: 0 4px; }")
				.arg(theme::semanticColor(theme::SemanticState::Muted).name()));
			m_stateBadge->setAccessibleName(TrackContainer::tr("Group is muted"));
			m_stateBadge->show();
		}
		else if (group.solo)
		{
			m_stateBadge->setText(TrackContainer::tr("SOLO"));
			m_stateBadge->setStyleSheet(QStringLiteral(
				"QLabel { color: %1; border: 1px solid %1; border-radius: 2px; padding: 0 4px; }")
				.arg(theme::semanticColor(theme::SemanticState::Active).name()));
			m_stateBadge->setAccessibleName(TrackContainer::tr("Group is soloed"));
			m_stateBadge->show();
		}
		else
		{
			m_stateBadge->hide();
		}

		setToolTip(TrackContainer::tr("Track Group \"%1\" (organizational only; audio routing unchanged)").arg(group.name));
		update();
	}

protected:
	void paintEvent(QPaintEvent* event) override
	{
		QWidget::paintEvent(event);
		QPainter p(this);
		const int railCount = std::clamp(m_depth + 1, 1, 3);
		const QColor baseRail = theme::semanticColor(theme::SemanticState::Selection);
		constexpr int alphas[3] = {255, 185, 125};
		for (int i = 0; i < railCount; ++i)
		{
			QColor rail = baseRail;
			rail.setAlpha(alphas[i]);
			const int x = (i == 0) ? 0 : 1 + i * 3;
			const int w = (i == 0) ? 3 : 2;
			p.fillRect(x, 0, w, height(), rail);
		}
	}

	void contextMenuEvent(QContextMenuEvent* event) override
	{
		showGroupMenu(event->globalPos());
	}

private:
	void showGroupMenu(const QPoint& globalPos)
	{
		if (!m_tc) { return; }
		const auto* group = m_tc->findTrackGroup(m_groupId);
		if (!group) { return; }

		QMenu menu(this);
		menu.addAction(TrackContainer::tr("Rename Group..."), this, [this, currentName = group->name]()
		{
			const QString name = TrackContainerView::promptGroupName(
				window(),
				TrackContainer::tr("Rename Track Group"),
				TrackContainer::tr("Group name:"),
				currentName,
				TrackContainer::tr("Rename"),
				TrackContainer::tr("Save the new name for this track group"),
				TrackContainer::tr("Cancel without renaming"));
			if (!name.isEmpty() && m_tc)
			{
				m_tc->setTrackGroupName(m_groupId, name);
			}
		});
		menu.addAction(TrackContainer::tr("New Subgroup..."), this, [this]()
		{
			const QString name = TrackContainerView::promptGroupName(
				window(),
				TrackContainer::tr("New Subgroup"),
				TrackContainer::tr("Subgroup name:"),
				TrackContainer::tr("Subgroup"),
				TrackContainer::tr("Create"),
				TrackContainer::tr("Create the new subgroup inside this group"),
				TrackContainer::tr("Cancel without creating a subgroup"));
			if (!name.isEmpty() && m_tc)
			{
				m_tc->createTrackGroup(name, m_groupId);
			}
		});
		menu.addSeparator();
		menu.addAction(TrackContainer::tr("Ungroup (Remove Group)"), this, [this]()
		{
			if (m_tc) { m_tc->removeTrackGroup(m_groupId); }
		});
		menu.exec(globalPos);
	}

	TrackContainer* m_tc = nullptr;
	QString m_groupId;
	int m_depth = 0;
	QHBoxLayout* m_layout = nullptr;
	QPushButton* m_toggleBtn = nullptr;
	QLabel* m_countLabel = nullptr;
	QLabel* m_stateBadge = nullptr;
	QPushButton* m_muteBtn = nullptr;
	QPushButton* m_soloBtn = nullptr;
	QPushButton* m_menuBtn = nullptr;
};

class TrackGroupFooterWidget : public QWidget
{
public:
	explicit TrackGroupFooterWidget(QWidget* parent = nullptr)
		: QWidget(parent)
	{
		setObjectName(QStringLiteral("trackGroupFooter"));
		setAttribute(Qt::WA_NoSystemBackground, false);
		setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
		setFixedHeight(8);
	}

	void setDepth(int depth)
	{
		m_depth = depth;
		setFixedHeight(depth == 0 ? 8 : 5);
		update();
	}

protected:
	void paintEvent(QPaintEvent*) override
	{
		QPainter p(this);
		const QColor outerRail = theme::semanticColor(theme::SemanticState::Selection);
		if (m_depth == 0)
		{
			// Outer group closing bracket: vertical rail down into full-width bottom rule,
			// followed by a clean dark gap below to separate from subsequent tracks/groups.
			p.fillRect(0, 0, 3, 4, outerRail);
			p.fillRect(0, 3, width(), 1, outerRail);
		}
		else
		{
			// Nested subgroup closing bracket: keep outer group rail running continuously.
			p.fillRect(0, 0, 3, height(), outerRail);
			QColor innerRail = outerRail;
			innerRail.setAlpha(180);
			p.fillRect(5, 0, 2, 3, innerRail);
			p.fillRect(5, 2, width() - 5, 1, innerRail);
		}
	}

private:
	int m_depth = 0;
};

QString TrackContainerView::promptGroupName(QWidget* parent,
	const QString& title,
	const QString& label,
	const QString& defaultName,
	const QString& okText,
	const QString& okTooltip,
	const QString& cancelTooltip)
{
	QDialog dialog(parent ? parent->window() : nullptr);
	dialog.setWindowTitle(title);
	dialog.setAccessibleName(title);
	dialog.setMinimumWidth(320);

	auto* layout = new QVBoxLayout(&dialog);
	layout->setContentsMargins(theme::SpaceLG, theme::SpaceLG, theme::SpaceLG, theme::SpaceLG);
	layout->setSpacing(theme::SpaceSM);

	auto* nameLabel = new QLabel(label, &dialog);
	layout->addWidget(nameLabel);

	auto* nameEdit = new QLineEdit(defaultName, &dialog);
	nameEdit->setAccessibleName(label);
	nameEdit->selectAll();
	layout->addWidget(nameEdit);

	auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &dialog);
	if (QPushButton* okBtn = buttons->button(QDialogButtonBox::Ok))
	{
		okBtn->setText(okText);
		okBtn->setToolTip(okTooltip);
		okBtn->setAccessibleName(okText);
		okBtn->setDefault(true);
	}
	if (QPushButton* cancelBtn = buttons->button(QDialogButtonBox::Cancel))
	{
		cancelBtn->setText(tr("Cancel"));
		cancelBtn->setToolTip(cancelTooltip);
		cancelBtn->setAccessibleName(tr("Cancel"));
	}
	QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
	QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
	layout->addWidget(buttons);

	nameEdit->setFocus();
	if (dialog.exec() != QDialog::Accepted)
	{
		return {};
	}
	return nameEdit->text().trimmed();
}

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
	realignTracks();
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




void TrackContainerView::realignTracks()
{
	const std::vector<TrackContainer::TrackGroup> emptyGroups;
	const auto& groups = m_tc ? m_tc->trackGroups() : emptyGroups;

	// Remove header widgets for groups that no longer exist.
	QSet<QString> validGroupIds;
	validGroupIds.reserve(static_cast<qsizetype>(groups.size()));
	for (const auto& g : groups)
	{
		validGroupIds.insert(g.id);
	}
	for (auto it = m_groupHeaders.begin(); it != m_groupHeaders.end(); )
	{
		if (!validGroupIds.contains(it.key()))
		{
			if (QWidget* w = it.value())
			{
				m_scrollLayout->removeWidget(w);
				w->hide();
				w->setParent(nullptr);
				w->deleteLater();
			}
			it = m_groupHeaders.erase(it);
		}
		else
		{
			++it;
		}
	}
	for (auto it = m_groupFooters.begin(); it != m_groupFooters.end(); )
	{
		if (!validGroupIds.contains(it.key()))
		{
			if (QWidget* w = it.value())
			{
				m_scrollLayout->removeWidget(w);
				w->hide();
				w->setParent(nullptr);
				w->deleteLater();
			}
			it = m_groupFooters.erase(it);
		}
		else
		{
			++it;
		}
	}

	QVector<QWidget*> desiredOrder;
	desiredOrder.reserve(m_trackViews.size() + static_cast<qsizetype>(groups.size()));

	if (groups.empty())
	{
		for (TrackView* trackView : m_trackViews)
		{
			if (!trackView) { continue; }
			trackView->setVisible(true);
			if (const Track* track = trackView->getTrack())
			{
				trackView->setToolTip(track->muteGroup() > 0
					? tr("Mute Group: %1").arg(track->muteGroup())
					: QString());
			}
			trackView->update();
			if (TrackGrip* grip = trackView->getTrackOperationsWidget()->getTrackGrip())
			{
				grip->update();
			}
			desiredOrder.push_back(trackView);
		}
	}
	else
	{
		QHash<QString, const TrackContainer::TrackGroup*> groupById;
		QHash<QString, QVector<QString>> childGroupIds;
		for (const auto& g : groups)
		{
			groupById.insert(g.id, &g);
		}
		for (const auto& g : groups)
		{
			const QString parentId = (!g.parentGroupId.isEmpty() && groupById.contains(g.parentGroupId))
				? g.parentGroupId
				: QString();
			childGroupIds[parentId].push_back(g.id);
		}

		QHash<QString, QVector<TrackView*>> directMembers;
		for (TrackView* tv : m_trackViews)
		{
			if (!tv || !tv->getTrack()) { continue; }
			const QString& gid = tv->getTrack()->groupId();
			if (!gid.isEmpty() && groupById.contains(gid))
			{
				directMembers[gid].push_back(tv);
			}
		}

		const auto rootAncestorOf = [&](const QString& startId) -> QString
		{
			QString cursor = startId;
			for (int guard = 0; guard < 16; ++guard)
			{
				const auto* g = groupById.value(cursor, nullptr);
				if (!g) { return {}; }
				if (g->parentGroupId.isEmpty() || !groupById.contains(g->parentGroupId))
				{
					return g->id;
				}
				cursor = g->parentGroupId;
			}
			return cursor;
		};

		std::function<int(const QString&)> countDescendants = [&](const QString& gid) -> int
		{
			int count = static_cast<int>(directMembers.value(gid).size());
			for (const QString& childId : childGroupIds.value(gid))
			{
				count += countDescendants(childId);
			}
			return count;
		};

		const auto updateTrackTooltip = [this](TrackView* tv)
		{
			const Track* track = tv->getTrack();
			if (!track) { return; }
			QStringList tags;
			if (const auto* g = m_tc ? m_tc->findTrackGroup(track->groupId()) : nullptr)
			{
				tags << tr("Group: %1").arg(g->name);
			}
			if (track->muteGroup() > 0)
			{
				tags << tr("Mute Group: %1").arg(track->muteGroup());
			}
			tv->setToolTip(tags.join(QStringLiteral(" • ")));
		};

		QSet<QString> emittedGroups;
		std::function<void(const QString&, int, bool)> emitGroup =
			[&](const QString& gid, int depth, bool parentHidden)
		{
			if (emittedGroups.contains(gid)) { return; }
			const auto* g = groupById.value(gid, nullptr);
			if (!g) { return; }
			emittedGroups.insert(gid);

			auto* header = static_cast<TrackGroupHeaderWidget*>(m_groupHeaders.value(gid, nullptr));
			if (!header)
			{
				header = new TrackGroupHeaderWidget(m_tc, gid, m_scrollArea->widget());
				m_groupHeaders.insert(gid, header);
			}
			header->updateFromGroup(*g, depth, countDescendants(gid));
			header->setVisible(!parentHidden);
			desiredOrder.push_back(header);

			const bool childrenHidden = parentHidden || g->collapsed;
			for (TrackView* tv : directMembers.value(gid))
			{
				tv->setVisible(!childrenHidden);
				if (!childrenHidden)
				{
					updateTrackTooltip(tv);
					tv->update();
					if (TrackGrip* grip = tv->getTrackOperationsWidget()->getTrackGrip())
					{
						grip->update();
					}
				}
				desiredOrder.push_back(tv);
			}
			for (const QString& childId : childGroupIds.value(gid))
			{
				emitGroup(childId, depth + 1, childrenHidden);
			}

			auto* footer = static_cast<TrackGroupFooterWidget*>(m_groupFooters.value(gid, nullptr));
			if (!footer)
			{
				footer = new TrackGroupFooterWidget(m_scrollArea->widget());
				m_groupFooters.insert(gid, footer);
			}
			footer->setDepth(depth);
			footer->setVisible(!childrenHidden);
			desiredOrder.push_back(footer);
		};

		for (TrackView* tv : m_trackViews)
		{
			if (!tv) { continue; }
			const Track* track = tv->getTrack();
			const QString gid = track ? track->groupId() : QString();
			const QString rootId = (!gid.isEmpty() && groupById.contains(gid)) ? rootAncestorOf(gid) : QString();
			if (rootId.isEmpty())
			{
				tv->setVisible(true);
				updateTrackTooltip(tv);
				tv->update();
				if (TrackGrip* grip = tv->getTrackOperationsWidget()->getTrackGrip())
				{
					grip->update();
				}
				desiredOrder.push_back(tv);
			}
			else if (!emittedGroups.contains(rootId))
			{
				emitGroup(rootId, 0, false);
			}
		}

		// Ensure empty root groups remain visible and interactive.
		for (const QString& rootId : childGroupIds.value(QString()))
		{
			if (!emittedGroups.contains(rootId))
			{
				emitGroup(rootId, 0, false);
			}
		}
	}

	// Preserve optional editor-provided empty state and inline add-track bar directly beneath tracks.
	const bool isEmpty = m_trackViews.isEmpty() && groups.empty();
	if (QWidget* scrollContent = m_scrollArea->widget())
	{
		if (auto* emptyState = scrollContent->findChild<QWidget*>(
				QStringLiteral("trackContainerEmptyState"), Qt::FindDirectChildrenOnly))
		{
			emptyState->setVisible(isEmpty);
			if (isEmpty)
			{
				desiredOrder.push_back(emptyState);
			}
		}
		if (auto* inlineAddBar = scrollContent->findChild<QWidget*>(
				QStringLiteral("trackContainerInlineAddBar"), Qt::FindDirectChildrenOnly))
		{
			inlineAddBar->setVisible(!isEmpty);
			if (!isEmpty)
			{
				desiredOrder.push_back(inlineAddBar);
			}
		}
	}

	// Only tear down and rebuild m_scrollLayout when the widget order actually changed.
	bool orderChanged = (m_scrollLayout->count() != desiredOrder.size());
	if (!orderChanged)
	{
		for (int i = 0; i < desiredOrder.size(); ++i)
		{
			if (m_scrollLayout->itemAt(i)->widget() != desiredOrder.at(i))
			{
				orderChanged = true;
				break;
			}
		}
	}

	if (orderChanged)
	{
		while (m_scrollLayout->count() > 0)
		{
			delete m_scrollLayout->takeAt(0);
		}
		for (QWidget* w : desiredOrder)
		{
			m_scrollLayout->addWidget(w);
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

	for (int i = 0; i < m_scrollLayout->count(); ++i)
	{
		QWidget* w = m_scrollLayout->itemAt(i)->widget();
		if (!w || w->isHidden()) { continue; }
		const int y_cnt1 = y_cnt;
		y_cnt += w->height();
		if (abs_y >= y_cnt1 && abs_y < y_cnt)
		{
			return qobject_cast<const TrackView*>(w);
		}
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
	for (QWidget* header : m_groupHeaders)
	{
		if (header && !header->isHidden())
		{
			heightSum += header->height();
		}
	}
	for (QWidget* footer : m_groupFooters)
	{
		if (footer && !footer->isHidden())
		{
			heightSum += footer->height();
		}
	}
	return heightSum;
}

} // namespace gui


} // namespace mxm
