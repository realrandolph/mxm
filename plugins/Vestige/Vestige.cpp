/*
 * Vestige.cpp - instrument-plugin for hosting VST-instruments
 *
 * Copyright (c) 2005-2014 Tobias Doerffel <tobydox/at/users.sourceforge.net>
 * Copyright (c) 2026 Randolph Nimmer <dolf/at/dolfsdomain.com>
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

#include "Vestige.h"

#include <QAction>
#include <QDomDocument>
#include <QDomElement>
#include <QDropEvent>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QLabel>
#include <QMenu>
#include <QPushButton>
#include <QSharedPointer>
#include <QStringList>
#include <QThread>
#include <QVBoxLayout>
#include <QVector>
#include <QtGlobal>
#include <memory>
#include <utility>

#include "AudioEngine.h"
#include "Clipboard.h"
#include "ConfigManager.h"
#include "embed.h"
#include "Engine.h"
#include "Mixer.h"
#include "FileDialog.h"
#include "FontHelper.h"
#include "GuiApplication.h"
#include "InstrumentPlayHandle.h"
#include "InstrumentTrack.h"
#include "MainWindow.h"
#include "MxmPluginBridge.h"
#include "PathUtil.h"
#include "PluginBusRouting.h"
#include "PluginBusRoutingView.h"
#include "PluginParameterPanel.h"
#include "Song.h"
#include "StringPairDrag.h"
#include "SubWindow.h"
#include "TextFloat.h"
#include "Vst2ParameterView.h"
#include "Vst2Plugin.h"
#include "VstPlugin.h"
#include "VstSubPluginFeatures.h"

namespace mxm
{


extern "C"
{

Plugin::Descriptor Q_DECL_EXPORT  vestige_plugin_descriptor =
{
	MXM_STRINGIFY( PLUGIN_NAME ),
	"VST2",
	QT_TRANSLATE_NOOP( "PluginBrowser",
			"VST-host for using VST(i)-plugins within MXM" ),
	"Tobias Doerffel <tobydox/at/users.sf.net>",
	0x0100,
	Plugin::Type::Instrument,
	new PluginPixmapLoader( "logo" ),
#if defined(MXM_BUILD_WIN32) || defined(MXM_BUILD_CYGWIN)
	"dll",
#elif defined(MXM_BUILD_LINUX)
#	if defined(MXM_HAVE_VST_32) || defined(MXM_HAVE_VST_64)
		"dll,so",
#	else
		"so",
#	endif
#endif
	new VstSubPluginFeatures( Plugin::Type::Instrument )
} ;

}

namespace
{

thread_local bool s_suppressNativeEditorShow = false;

struct ScopedNativeEditorSuppression
{
	ScopedNativeEditorSuppression() : m_previous(s_suppressNativeEditorShow)
	{
		s_suppressNativeEditorShow = true;
	}
	~ScopedNativeEditorSuppression()
	{
		s_suppressNativeEditorShow = m_previous;
	}
	bool m_previous;
};

} // namespace

namespace gui
{


} // namespace gui


VestigeInstrument::VestigeInstrument( InstrumentTrack * _instrument_track,
	const Plugin::Descriptor::SubPluginFeatures::Key * _key ) :
	Instrument(_instrument_track, &vestige_plugin_descriptor, _key, Flag::IsSingleStreamed | Flag::IsMidiBased)
{
	// now we need a play-handle which cares for calling play()
	auto iph = new InstrumentPlayHandle(this, _instrument_track);
	Engine::audioEngine()->addPlayHandle( iph );

	if( _key != nullptr )
	{
		const QString file = _key->attributes.value( QStringLiteral("file") );
		if( !file.isEmpty() )
		{
			ScopedNativeEditorSuppression suppress;
			loadFile( file );
		}
	}
}




VestigeInstrument::~VestigeInstrument()
{
	clearPluginBusRoutes();
	Engine::audioEngine()->removePlayHandlesOfTypes( instrumentTrack(),
				PlayHandle::Type::NotePlayHandle
				| PlayHandle::Type::InstrumentPlayHandle );
	closePlugin();
}




void VestigeInstrument::loadSettings( const QDomElement & _this )
{
	const QString plugin = _this.attribute( "plugin" );
	if( plugin.isEmpty() )
	{
		return;
	}

	{
		ScopedNativeEditorSuppression suppress;
		if( m_bridge == nullptr
			|| m_pluginDLL != PathUtil::toShortestRelative( plugin ) )
		{
			loadFile( plugin );
		}
	}

	{
		QMutexLocker lock( &m_pluginMutex );
		if( m_bridge == nullptr )
		{
			return;
		}

		loadVst2BridgeSettings( m_bridge.get(), m_vst2, _this );

		if( VstPlugin* vst = vstPlugin() )
		{
			const bool visible = m_vst2 != nullptr
				&& m_vst2->savedEditorVisible().value_or( false );
			if( instrumentTrack() != nullptr && instrumentTrack()->isPreviewMode() )
			{
				vst->hideUI();
			}
			else if( visible )
			{
				vst->showUI();
			}
			else
			{
				vst->hideUI();
			}
		}
	}

	loadPluginBusRoutes( _this );
}




void VestigeInstrument::saveSettings( QDomDocument & _doc, QDomElement & _this )
{
	_this.setAttribute( "plugin", PathUtil::toShortestRelative( m_pluginDLL ) );

	QMutexLocker lock( &m_pluginMutex );
	if( m_bridge != nullptr )
	{
		m_bridge->saveSettings( _doc, _this );
	}
	lock.unlock();

	savePluginBusRoutes( _doc, _this );
}




QString VestigeInstrument::nodeName( void ) const
{
	return( vestige_plugin_descriptor.name );
}




void VestigeInstrument::loadFile( const QString & _file )
{
	const QString relative = PathUtil::toShortestRelative( _file );

	// if the same is loaded don't load again (for preview)
	if( instrumentTrack() != nullptr && instrumentTrack()->isPreviewMode() &&
			m_pluginDLL == relative )
	{
		return;
	}

	QString oldName;
	if( VstPlugin* old = vstPlugin() )
	{
		oldName = old->name();
	}
	const bool setChannelName = instrumentTrack()->name() == InstrumentTrack::tr( "Default preset" )
		|| instrumentTrack()->name() == displayName()
		|| (!oldName.isEmpty() && instrumentTrack()->name() == oldName);

	closePlugin();
	m_pluginDLL = relative;

	gui::TextFloat * tf = nullptr;
	if( gui::getGUI() != nullptr
		&& QThread::currentThread() == gui::getGUI()->thread() )
	{
		tf = gui::TextFloat::displayMessage(
				tr( "Loading plugin" ),
				tr( "Please wait while loading the VST plugin..." ),
				PLUGIN_NAME::getIconPixmap( "logo", 24, 24 ), 0 );
	}

	{
		QMutexLocker lock( &m_pluginMutex );
		auto plugin = QSharedPointer<VstPlugin>( new VstPlugin( m_pluginDLL ) );
		if( plugin->failed() )
		{
			collectErrorForUI( VstPlugin::tr( "The VST plugin %1 could not be loaded." )
				.arg( m_pluginDLL ) );
			m_pluginDLL.clear();
			lock.unlock();
			delete tf;
			emit dataChanged();
			return;
		}

		m_bridge = std::make_unique<MxmPluginBridge>( this,
			std::make_unique<Vst2Plugin>( plugin ) );
		m_vst2 = static_cast<Vst2Plugin*>( m_bridge->plugin() );
		m_bridge->init();
		if( !m_bridge->isValid() )
		{
			m_bridge.reset();
			m_vst2 = nullptr;
			collectErrorForUI( VstPlugin::tr( "The VST plugin %1 could not be loaded." )
				.arg( m_pluginDLL ) );
			m_pluginDLL.clear();
			lock.unlock();
			delete tf;
			emit dataChanged();
			return;
		}

		if( !( instrumentTrack() != nullptr && instrumentTrack()->isPreviewMode() )
			&& !s_suppressNativeEditorShow )
		{
			plugin->showUI();
		}
		else if( s_suppressNativeEditorShow )
		{
			plugin->hideUI();
		}

		if( setChannelName )
		{
			instrumentTrack()->setName( plugin->name() );
		}

		updateBridgeOutputBus();
	}

	if( auto* mixer = Engine::mixer() )
	{
		mixer->refreshPluginBusRoutes();
	}
	emit dataChanged();
	delete tf;
}




void VestigeInstrument::play( SampleFrame* )
{
	if( !m_pluginMutex.tryLock( Engine::getSong()->isExporting() ? -1 : 0 ) )
	{
		return;
	}

	playPluginBridge();

	m_pluginMutex.unlock();
}




bool VestigeInstrument::handleMidiEvent( const MidiEvent& event, const TimePos& time, f_cnt_t offset )
{
	Q_UNUSED(time)

	QMutexLocker lock( &m_pluginMutex );
	if( m_bridge == nullptr )
	{
		return true;
	}

	switch( event.type() )
	{
	case MidiNoteOn:
	case MidiNoteOff:
		m_bridge->handleMidiEvent( event, offset );
		break;
	default:
		// VST2 instruments also consume controllers and pitch bend; the
		// bridge's note model does not represent them.
		if( m_vst2 != nullptr ) { m_vst2->queueMidiEvent( event, offset ); }
		break;
	}
	return true;
}




void VestigeInstrument::closePlugin( void )
{
	std::unique_ptr<MxmPluginBridge> oldBridge;
	{
		QMutexLocker lock( &m_pluginMutex );
		oldBridge = std::move( m_bridge );
		m_vst2 = nullptr;
		updateBridgeOutputBus();
		if( auto* mixer = Engine::mixer() )
		{
			mixer->refreshPluginBusRoutes();
		}
	}
	// Clear attached views while the old bridge and its parameter models are
	// still alive, then let oldBridge destroy the models safely.
	if( oldBridge != nullptr )
	{
		emit dataChanged();
	}
}




VstPlugin* VestigeInstrument::vstPlugin() const
{
	return m_vst2 != nullptr ? m_vst2->vstPlugin() : nullptr;
}




auto VestigeInstrument::pluginBridge() -> MxmPluginBridge*
{
	return m_bridge.get();
}




auto VestigeInstrument::pluginBridge() const -> const MxmPluginBridge*
{
	return m_bridge.get();
}




gui::PluginView * VestigeInstrument::instantiateView( QWidget * _parent )
{
	return new gui::VestigeInstrumentView( this, _parent );
}


namespace gui
{

VestigeInstrumentView::VestigeInstrumentView( Instrument * _instrument,
							QWidget * _parent ) :
	InstrumentView( _instrument, _parent ),
	m_vi( castModel<VestigeInstrument>() ),
	lastPosInMenu( 0 )
{
	setAutoFillBackground( true );

	auto* rootLayout = new QVBoxLayout( this );
	rootLayout->setContentsMargins( 0, 0, 0, 0 );
	rootLayout->setSpacing( 0 );

	m_panel = new PluginParameterPanel( this );
	rootLayout->addWidget( m_panel, 1 );

	m_toggleGUIButton = PluginParameterPanel::createHeaderButton(
		tr( "Show GUI" ), this,
		tr( "Open or close the plugin's native editor window" ),
		tr( "Toggle native plugin GUI" ) );
	m_toggleGUIButton->setIcon( embed::getIconPixmap( "zoom" ) );
	connect( m_toggleGUIButton, &QPushButton::clicked, this, &VestigeInstrumentView::toggleGUI );
	m_panel->headerLayout()->addWidget( m_toggleGUIButton, 0 );

	m_routingButton = PluginParameterPanel::createHeaderButton(
		tr( "Routing..." ), this,
		tr( "Configure plugin audio bus routing" ),
		tr( "Plugin bus routing" ) );
	connect( m_routingButton, &QPushButton::clicked, this, &VestigeInstrumentView::showRouting );
	m_panel->headerLayout()->addWidget( m_routingButton, 0 );

	auto* metaBar = new QWidget( this );
	auto* metaLayout = new QHBoxLayout( metaBar );
	metaLayout->setContentsMargins( 0, 0, 0, 0 );
	metaLayout->setSpacing( 4 );

	m_openPluginButton = PluginParameterPanel::createHeaderButton(
		tr( "Open..." ), metaBar,
		tr( "Open VST2 plugin file" ),
		tr( "Open VST2 plugin" ) );
	m_openPluginButton->setIcon( embed::getIconPixmap( "project_open", 14, 14 ) );
	connect( m_openPluginButton, &QPushButton::clicked, this, &VestigeInstrumentView::openPlugin );
	metaLayout->addWidget( m_openPluginButton, 0 );

	m_pluginLabel = new QLabel( metaBar );
	m_pluginLabel->setFont( adjustedToPixelSize( m_pluginLabel->font(), SMALL_FONT_SIZE ) );
	m_pluginLabel->setStyleSheet( QStringLiteral( "color: #9aa6b8;" ) );
	m_pluginLabel->setSizePolicy( QSizePolicy::Expanding, QSizePolicy::Fixed );
	metaLayout->addWidget( m_pluginLabel, 1 );

	m_rolLPresetButton = new QPushButton( metaBar );
	m_rolLPresetButton->setObjectName( "btn-stepper-left" );
	m_rolLPresetButton->setCursor( Qt::PointingHandCursor );
	m_rolLPresetButton->setToolTip( tr( "Previous preset (-)" ) );
	m_rolLPresetButton->setAccessibleName( tr( "Previous preset" ) );
	m_rolLPresetButton->setShortcut( Qt::Key_Minus );
	connect( m_rolLPresetButton, &QPushButton::clicked, this, &VestigeInstrumentView::previousProgram );
	metaLayout->addWidget( m_rolLPresetButton, 0 );

	m_rolRPresetButton = new QPushButton( metaBar );
	m_rolRPresetButton->setObjectName( "btn-stepper-right" );
	m_rolRPresetButton->setCursor( Qt::PointingHandCursor );
	m_rolRPresetButton->setToolTip( tr( "Next preset (+)" ) );
	m_rolRPresetButton->setAccessibleName( tr( "Next preset" ) );
	m_rolRPresetButton->setShortcut( Qt::Key_Plus );
	connect( m_rolRPresetButton, &QPushButton::clicked, this, &VestigeInstrumentView::nextProgram );
	metaLayout->addWidget( m_rolRPresetButton, 0 );

	m_selPresetButton = new QPushButton( metaBar );
	m_selPresetButton->setObjectName( "btn-stepper-down" );
	m_selPresetButton->setCursor( Qt::PointingHandCursor );
	m_selPresetButton->setToolTip( tr( "Select preset" ) );
	m_selPresetButton->setAccessibleName( tr( "Select preset" ) );
	auto* menu = new QMenu( m_selPresetButton );
	connect( menu, &QMenu::aboutToShow, this, &VestigeInstrumentView::updateMenu );
	m_selPresetButton->setMenu( menu );
	metaLayout->addWidget( m_selPresetButton, 0 );

	m_openPresetButton = PluginParameterPanel::createHeaderButton(
		QString(), metaBar,
		tr( "Load VST preset file" ),
		tr( "Load VST preset" ) );
	m_openPresetButton->setIcon( embed::getIconPixmap( "project_open", 14, 14 ) );
	m_openPresetButton->setFixedSize( 24, 22 );
	connect( m_openPresetButton, &QPushButton::clicked, this, &VestigeInstrumentView::openPreset );
	metaLayout->addWidget( m_openPresetButton, 0 );

	m_savePresetButton = PluginParameterPanel::createHeaderButton(
		QString(), metaBar,
		tr( "Save VST preset file" ),
		tr( "Save VST preset" ) );
	m_savePresetButton->setIcon( embed::getIconPixmap( "project_save", 14, 14 ) );
	m_savePresetButton->setFixedSize( 24, 22 );
	connect( m_savePresetButton, &QPushButton::clicked, this, &VestigeInstrumentView::savePreset );
	metaLayout->addWidget( m_savePresetButton, 0 );

	m_panicButton = PluginParameterPanel::createHeaderButton(
		QString(), metaBar,
		tr( "Turn off all notes" ),
		tr( "All notes off" ) );
	m_panicButton->setIcon( embed::getIconPixmap( "stop", 14, 14 ) );
	m_panicButton->setFixedSize( 24, 22 );
	connect( m_panicButton, &QPushButton::clicked, this, &VestigeInstrumentView::noteOffAll );
	metaLayout->addWidget( m_panicButton, 0 );

	m_panel->addSubHeaderWidget( metaBar );

	if( m_vi != nullptr )
	{
		connect( m_vi, &Model::dataChanged, this, &VestigeInstrumentView::syncPluginView );
	}
	syncPluginView();
	setAcceptDrops( true );
}


void VestigeInstrumentView::showRouting( void )
{
	if( m_vi == nullptr || !m_vi->bridge() )
	{
		return;
	}

	showPluginBusRoutingDialog( this, m_vi );
}


void VestigeInstrumentView::updateMenu( void )
{
	if( m_vi == nullptr ) { return; }

	populateVst2ProgramMenu( m_selPresetButton->menu(), m_vi->vstPlugin(),
		lastPosInMenu, this, [this]( int index )
		{
			lastPosInMenu = index;
			if( Vst2Plugin* vst2 = m_vi->vst2Plugin() ) { vst2->setProgram( index ); }
			updatePluginMetadata();
		} );
}


void VestigeInstrumentView::modelChanged()
{
	if( m_vi != nullptr )
	{
		disconnect( m_vi, &Model::dataChanged, this, &VestigeInstrumentView::syncPluginView );
	}
	m_vi = castModel<VestigeInstrument>();
	if( m_vi != nullptr )
	{
		connect( m_vi, &Model::dataChanged, this, &VestigeInstrumentView::syncPluginView );
	}
	syncPluginView();
}


void VestigeInstrumentView::syncPluginView()
{
	MxmPluginBridge* bridge = ( m_vi != nullptr ) ? m_vi->bridge().get() : nullptr;
	if( m_panel != nullptr )
	{
		m_panel->setBridge( bridge, tr( "Open or drop a VST2 plugin to access its controls." ) );
	}
	updatePluginMetadata();
}


void VestigeInstrumentView::updatePluginMetadata()
{
	VstPlugin* plugin = ( m_vi != nullptr ) ? m_vi->vstPlugin() : nullptr;
	const bool loaded = ( plugin != nullptr );

	if( m_toggleGUIButton ) { m_toggleGUIButton->setEnabled( loaded ); }
	if( m_routingButton ) { m_routingButton->setEnabled( loaded ); }
	if( m_rolLPresetButton ) { m_rolLPresetButton->setEnabled( loaded ); }
	if( m_rolRPresetButton ) { m_rolRPresetButton->setEnabled( loaded ); }
	if( m_selPresetButton ) { m_selPresetButton->setEnabled( loaded ); }
	if( m_openPresetButton ) { m_openPresetButton->setEnabled( loaded ); }
	if( m_savePresetButton ) { m_savePresetButton->setEnabled( loaded ); }
	if( m_panicButton ) { m_panicButton->setEnabled( loaded ); }

	if( m_pluginLabel )
	{
		if( !loaded )
		{
			m_pluginLabel->setText( tr( "No VST2 plugin loaded" ) );
			m_pluginLabel->setToolTip( QString() );
		}
		else
		{
			const QString prog = plugin->currentProgramName().trimmed();
			const QString summary = prog.isEmpty()
				? plugin->name()
				: QStringLiteral( "%1 — %2" ).arg( plugin->name(), prog );
			m_pluginLabel->setText( summary );
			m_pluginLabel->setToolTip( plugin->vendorString().isEmpty()
				? summary
				: QStringLiteral( "%1 (%2)" ).arg( summary, plugin->vendorString() ) );
		}
	}
}


void VestigeInstrumentView::openPlugin()
{
	FileDialog ofd( nullptr, tr( "Open VST plugin" ) );

	// set filters
	QStringList types;
#if defined(MXM_BUILD_WIN32)
	types << tr("VST2 files (*.dll)");
#elif defined(MXM_BUILD_LINUX)
#	if defined(MXM_HAVE_VST_32) || defined(MXM_HAVE_VST_64)
		types << tr("All VST files (*.dll *.so)")
			<< tr("Windows VST2 files (*.dll)");
#	endif
	types << tr("LinuxVST files (*.so)");
#endif

	ofd.setNameFilters(types);

	if( m_vi->m_pluginDLL != "" )
	{
		QString f = PathUtil::toAbsolute( m_vi->m_pluginDLL );
		ofd.setDirectory( QFileInfo( f ).absolutePath() );
		ofd.selectFile( QFileInfo( f ).fileName() );
	}
	else
	{
		ofd.setDirectory( ConfigManager::inst()->vstDir() );
	}

	if ( ofd.exec () == QDialog::Accepted )
	{
		if( ofd.selectedFiles().isEmpty() )
		{
			return;
		}
		Engine::audioEngine()->requestChangeInModel();

		m_vi->loadFile( ofd.selectedFiles()[0] );
		Engine::audioEngine()->doneChangeInModel();
	}
}


void VestigeInstrumentView::openPreset()
{
	if( Vst2Plugin* vst2 = m_vi->vst2Plugin() )
	{
		vst2->openPreset();
		updatePluginMetadata();
	}
}


void VestigeInstrumentView::savePreset()
{
	if( Vst2Plugin* vst2 = m_vi->vst2Plugin() )
	{
		vst2->savePreset();
	}
}


void VestigeInstrumentView::nextProgram()
{
	if( Vst2Plugin* vst2 = m_vi->vst2Plugin() )
	{
		vst2->rotateProgram( 1 );
		updatePluginMetadata();
	}
}


void VestigeInstrumentView::previousProgram()
{
	if( Vst2Plugin* vst2 = m_vi->vst2Plugin() )
	{
		vst2->rotateProgram( -1 );
		updatePluginMetadata();
	}
}


void VestigeInstrumentView::toggleGUI( void )
{
	if( m_vi == nullptr || m_vi->vstPlugin() == nullptr )
	{
		return;
	}
	m_vi->vstPlugin()->toggleUI();
}


void VestigeInstrumentView::noteOffAll( void )
{
	QMutexLocker lock( &m_vi->m_pluginMutex );
	if( m_vi->bridge() != nullptr )
	{
		for( int key = 0; key <= MidiMaxKey; ++key )
		{
			m_vi->bridge()->handleMidiEvent( MidiEvent( MidiNoteOff, 0, key, 0 ), 0 );
		}
	}
}


void VestigeInstrumentView::dragEnterEvent( QDragEnterEvent * _dee )
{
	// For mimeType() and MimeType enum class
	using namespace Clipboard;

	if( _dee->mimeData()->hasFormat( mimeType( MimeType::StringPair ) ) )
	{
		QString txt = _dee->mimeData()->data(
						mimeType( MimeType::StringPair ) );
		if( txt.section( ':', 0, 0 ) == "vstplugin" )
		{
			_dee->acceptProposedAction();
		}
		else
		{
			_dee->ignore();
		}
	}
	else
	{
		_dee->ignore();
	}
}


void VestigeInstrumentView::dropEvent( QDropEvent * _de )
{
	QString type = StringPairDrag::decodeKey( _de );
	QString value = StringPairDrag::decodeValue( _de );
	if( type == "vstplugin" )
	{
		m_vi->loadFile( value );
		_de->accept();
		return;
	}
	_de->ignore();
}


} // namespace gui


extern "C"
{

// necessary for getting instance out of shared lib
Q_DECL_EXPORT Plugin * mxm_plugin_main( Model *m, void * _data )
{
	return new VestigeInstrument( static_cast<InstrumentTrack *>( m ),
		static_cast<const Plugin::Descriptor::SubPluginFeatures::Key *>( _data ) );
}

}


} // namespace mxm
