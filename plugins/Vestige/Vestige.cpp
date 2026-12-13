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
#include <QMenu>
#include <QPainter>
#include <QPushButton>
#include <QSharedPointer>
#include <QStringList>
#include <QVector>
#include <QtGlobal>
#include <memory>

#include "AudioChannelBuffer.h"
#include "AudioEngine.h"
#include "Clipboard.h"
#include "ConfigManager.h"
#include "embed.h"
#include "Engine.h"
#include "FileDialog.h"
#include "FontHelper.h"
#include "GuiApplication.h"
#include "InstrumentPlayHandle.h"
#include "InstrumentTrack.h"
#include "MainWindow.h"
#include "MxmPluginBridge.h"
#include "PathUtil.h"
#include "PixmapButton.h"
#include "PluginBusRouting.h"
#include "PluginBusRoutingView.h"
#include "Song.h"
#include "StringPairDrag.h"
#include "SubWindow.h"
#include "TextFloat.h"
#include "Vst2ParameterView.h"
#include "Vst2Plugin.h"
#include "VstPlugin.h"

namespace mxm
{


extern "C"
{

Plugin::Descriptor Q_DECL_EXPORT  vestige_plugin_descriptor =
{
	MXM_STRINGIFY( PLUGIN_NAME ),
	"VeSTige",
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
	nullptr,
} ;

}

namespace gui
{


class vstSubWin : public SubWindow
{
public:
	vstSubWin( QWidget * _parent ) :
		SubWindow( _parent )
	{
		setAttribute(Qt::WA_DeleteOnClose, false);
		setWindowFlag(Qt::WindowMaximizeButtonHint, false);
		setDetachable(false);
	}

	~vstSubWin() override = default;

	void closeEvent( QCloseEvent * e ) override
	{
		// ignore close-events - for some reason otherwise the VST GUI
		// remains hidden when re-opening
		hide();
		e->ignore();
	}
};


} // namespace gui


class VstInstrumentPlugin : public VstPlugin
{
public:
	using VstPlugin::VstPlugin;

	void createUI( QWidget *parent ) override
	{
		Q_UNUSED(parent);
		if ( !hasEditor() ) {
			return;
		}
		if ( embedMethod() != "none" ) {
			m_pluginSubWindow.reset(new gui::vstSubWin( gui::getGUI()->mainWindow()->workspace() ));
			VstPlugin::createUI( m_pluginSubWindow.get() );
			m_pluginSubWindow->setWidget(pluginWidget());
		} else {
			VstPlugin::createUI( nullptr );
		}
	}

	/// Overwrite editor() to return the sub window instead of the embed widget
	/// itself. This makes toggleUI() and related functions toggle the
	/// sub window's visibility.
	QWidget* editor() override
	{
		return m_pluginSubWindow.get();
	}
private:
	std::unique_ptr<QMdiSubWindow> m_pluginSubWindow;
};



VestigeInstrument::VestigeInstrument( InstrumentTrack * _instrument_track ) :
	Instrument(_instrument_track, &vestige_plugin_descriptor, nullptr, Flag::IsSingleStreamed | Flag::IsMidiBased)
{
	m_outputLayout = AudioChannelLayout::stereo();

	// now we need a play-handle which cares for calling play()
	auto iph = new InstrumentPlayHandle(this, _instrument_track);
	Engine::audioEngine()->addPlayHandle( iph );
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

	loadFile( plugin );

	{
		QMutexLocker lock( &m_pluginMutex );
		if( m_bridge == nullptr )
		{
			return;
		}

		// Projects saved before the bridge stored the plugin state as direct
		// attributes and parameter automation as direct <paramN> children.
		// Restore both before the bridge syncs its models.
		const bool bridged = !_this.firstChildElement( "state" ).isNull();
		QDomElement source = _this;
		QDomDocument legacy;
		if( !bridged )
		{
			if( m_vst2 != nullptr )
			{
				m_vst2->loadLegacySettings( _this );
			}
			QDomElement models = legacyVst2ParameterModels( _this, legacy );
			if( !models.isNull() )
			{
				auto root = legacy.createElement( "legacy" );
				legacy.appendChild( root );
				root.appendChild( models );
				source = root;
			}
		}
		m_bridge->loadSettings( source );

		if( VstPlugin* vst = vstPlugin() )
		{
			if( instrumentTrack() != nullptr && instrumentTrack()->isPreviewMode() )
			{
				vst->hideUI();
			}
			else if( _this.attribute( "guivisible" ).toInt() )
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
	if( gui::getGUI() != nullptr )
	{
		tf = gui::TextFloat::displayMessage(
				tr( "Loading plugin" ),
				tr( "Please wait while loading the VST plugin..." ),
				PLUGIN_NAME::getIconPixmap( "logo", 24, 24 ), 0 );
	}

	{
		QMutexLocker lock( &m_pluginMutex );
		auto plugin = QSharedPointer<VstPlugin>( new VstInstrumentPlugin( m_pluginDLL ) );
		if( plugin->failed() )
		{
			collectErrorForUI( VstPlugin::tr( "The VST plugin %1 could not be loaded." )
				.arg( m_pluginDLL ) );
			m_pluginDLL.clear();
			delete tf;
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
			delete tf;
			return;
		}

		if( !( instrumentTrack() != nullptr && instrumentTrack()->isPreviewMode() ) )
		{
			plugin->createUI( nullptr );
			plugin->showUI();
		}

		if( setChannelName )
		{
			instrumentTrack()->setName( plugin->name() );
		}

		updateOutputBus();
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

	if( m_bridge == nullptr || !m_bridge->isValid() )
	{
		m_pluginMutex.unlock();
		return;
	}

	const f_cnt_t frames = Engine::audioEngine()->framesPerPeriod();
	if( !m_outputBuffer || m_outputBuffer->frames() != frames )
	{
		updateOutputBus();
	}

	m_bridge->run( frames );
	if( m_outputBuffer )
	{
		m_bridge->copyBuffersToLmms(
			logicalBuffers( *m_outputBuffer, m_outputLayout ), m_outputLayout, frames );
		m_outputBuffer->updateAllSilenceFlags();
	}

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




void VestigeInstrument::updateOutputBus()
{
	m_outputBuffer.reset();
	m_outputLayout = AudioChannelLayout::stereo();
	if( m_bridge == nullptr || !m_bridge->isValid() ) { return; }

	int mainIndex = 0;
	for( int index = 0; index < m_bridge->audioBusCount( bridge::BusDirection::Output ); ++index )
	{
		bridge::AudioBusInfo info;
		if( m_bridge->audioBusInfo( bridge::BusDirection::Output, index, info )
			&& info.isMain )
		{
			mainIndex = info.index;
			break;
		}
	}

	bridge::AudioBusInfo info;
	if( !m_bridge->audioBusInfo( bridge::BusDirection::Output, mainIndex, info )
		|| info.channels <= 0 )
	{
		return;
	}

	m_outputLayout = info.layout;
	const auto frames = Engine::audioEngine() ? Engine::audioEngine()->framesPerPeriod() : 256;
	m_outputBuffer = createChannelBuffer( frames, m_outputLayout );
}




void VestigeInstrument::closePlugin( void )
{
	QMutexLocker lock( &m_pluginMutex );
	m_bridge.reset();
	m_vst2 = nullptr;
	m_outputBuffer.reset();
	m_outputLayout = AudioChannelLayout::stereo();
	if( auto* mixer = Engine::mixer() )
	{
		mixer->refreshPluginBusRoutes();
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
	InstrumentViewFixedSize( _instrument, _parent ),
	m_vi( castModel<VestigeInstrument>() ),
	lastPosInMenu( 0 )
{
	m_openPluginButton = new PixmapButton( this, "" );
	m_openPluginButton->setCheckable( false );
	m_openPluginButton->setCursor( Qt::PointingHandCursor );
	m_openPluginButton->move( 216, 81 );
	m_openPluginButton->setActiveGraphic( PLUGIN_NAME::getIconPixmap(
							"select_file_active" ) );
	m_openPluginButton->setInactiveGraphic( PLUGIN_NAME::getIconPixmap(
							"select_file" ) );
	connect( m_openPluginButton, SIGNAL( clicked() ), this,
						SLOT( openPlugin() ) );
	m_openPluginButton->setToolTip(tr("Open VST plugin"));

	m_openPresetButton = new PixmapButton( this, "" );
	m_openPresetButton->setCheckable( false );
	m_openPresetButton->setCursor( Qt::PointingHandCursor );
	m_openPresetButton->move( 200, 224 );
	m_openPresetButton->setActiveGraphic( embed::getIconPixmap(
							"project_open", 20, 20 ) );
	m_openPresetButton->setInactiveGraphic( embed::getIconPixmap(
							"project_open", 20, 20 ) );
	connect( m_openPresetButton, SIGNAL( clicked() ), this,
						SLOT( openPreset() ) );
	m_openPresetButton->setToolTip(tr("Open VST plugin preset"));


	m_rolLPresetButton = new QPushButton(this);
	m_rolLPresetButton->setObjectName("btn-stepper-left");
	m_rolLPresetButton->setCursor(Qt::PointingHandCursor);
	m_rolLPresetButton->move( 190, 201 );
	connect( m_rolLPresetButton, SIGNAL( clicked() ), this,
						SLOT( previousProgram() ) );
	m_rolLPresetButton->setToolTip(tr("Previous (-)"));

	m_rolLPresetButton->setShortcut( Qt::Key_Minus );


	m_savePresetButton = new PixmapButton( this, "" );
	m_savePresetButton->setCheckable( false );
	m_savePresetButton->setCursor( Qt::PointingHandCursor );
	m_savePresetButton->move( 224, 224 );
	m_savePresetButton->setActiveGraphic( embed::getIconPixmap(
							"project_save", 20, 20  ) );
	m_savePresetButton->setInactiveGraphic( embed::getIconPixmap(
							"project_save", 20, 20  ) );
	connect( m_savePresetButton, SIGNAL( clicked() ), this,
						SLOT( savePreset() ) );
	m_savePresetButton->setToolTip(tr("Save preset"));


	m_rolRPresetButton = new QPushButton(this);
	m_rolRPresetButton->setObjectName("btn-stepper-right");
	m_rolRPresetButton->setCursor(Qt::PointingHandCursor);
	m_rolRPresetButton->move( 209, 201 );
	connect( m_rolRPresetButton, SIGNAL( clicked() ), this,
						SLOT( nextProgram() ) );
	m_rolRPresetButton->setToolTip(tr("Next (+)"));

	m_rolRPresetButton->setShortcut( Qt::Key_Plus );


	m_selPresetButton = new QPushButton(this);
	m_selPresetButton->setObjectName("btn-stepper-down");
	m_selPresetButton->setCursor(Qt::PointingHandCursor);
	m_selPresetButton->move(228, 201);

	auto menu = new QMenu;

	connect( menu, SIGNAL( aboutToShow() ), this, SLOT( updateMenu() ) );

	m_selPresetButton->setMenu(menu);

	m_toggleGUIButton = new QPushButton( tr( "Show/hide GUI" ), this );
	m_toggleGUIButton->setGeometry( 20, 130, 200, 24 );
	m_toggleGUIButton->setIcon( embed::getIconPixmap( "zoom" ) );
	m_toggleGUIButton->setFont(adjustedToPixelSize(m_toggleGUIButton->font(), LARGE_FONT_SIZE));
	connect( m_toggleGUIButton, SIGNAL( clicked() ), this,
							SLOT( toggleGUI() ) );

	auto note_off_all_btn = new QPushButton(tr("Turn off all "
											   "notes"),
		this);
	note_off_all_btn->setGeometry( 20, 160, 200, 24 );
	note_off_all_btn->setIcon( embed::getIconPixmap( "stop" ) );
	note_off_all_btn->setFont(adjustedToPixelSize(note_off_all_btn->font(), LARGE_FONT_SIZE));
	connect( note_off_all_btn, SIGNAL( clicked() ), this,
							SLOT( noteOffAll() ) );

	m_routingButton = new QPushButton( tr( "Plugin bus routing..." ), this );
	m_routingButton->setGeometry( 20, 190, 200, 24 );
	connect( m_routingButton, SIGNAL( clicked() ), this,
							SLOT( showRouting() ) );

	auto* parameters = new QPushButton( tr( "Plugin parameters..." ), this );
	parameters->setGeometry( 20, 220, 200, 24 );
	connect( parameters, &QPushButton::clicked, this, [this]
	{
		if( m_vi != nullptr && m_vi->bridge() )
		{
			(new Vst2ParameterView( m_vi->bridge().get(), this ))->show();
		}
	});

	setAcceptDrops( true );
}


void VestigeInstrumentView::showRouting( void )
{
	if( m_vi == nullptr || !m_vi->bridge() )
	{
		return;
	}

	showPluginBusRoutingDialog( this, m_vi->bridge().get(), m_vi->pluginBusRoutes(),
		[this]( const PluginBusRoute& route )
		{
			return m_vi->setPluginBusRoute( route );
		},
		[this]( bridge::BusDirection direction, const QString& busId )
		{
			return m_vi->removePluginBusRoute( direction, busId );
		},
		true );
}


void VestigeInstrumentView::updateMenu( void )
{
	if( m_vi == nullptr || m_vi->vstPlugin() == nullptr )
	{
		return;
	}

	m_vi->vstPlugin()->loadProgramNames();
	const QStringList programs = m_vi->vstPlugin()->allProgramNames().split( "|" );

	QMenu * to_menu = m_selPresetButton->menu();
	to_menu->clear();

	QVector<QAction*> presetActions(programs.size());

	for( int i = 0; i < programs.size(); i++ )
	{
		presetActions[i] = new QAction(this);
		connect(presetActions[i], SIGNAL(triggered()), this, SLOT(selPreset()));

		presetActions[i]->setText(QString("%1. %2").arg(QString::number(i+1), programs.at(i)));
		presetActions[i]->setData(i);
		if (i == lastPosInMenu) {
			presetActions[i]->setIcon(embed::getIconPixmap( "sample_file", 16, 16 ));
		} else  presetActions[i]->setIcon(embed::getIconPixmap( "edit_copy", 16, 16 ));
		to_menu->addAction( presetActions[i] );
	}
}


void VestigeInstrumentView::modelChanged()
{
	m_vi = castModel<VestigeInstrument>();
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
		if( VstPlugin* plugin = m_vi->vstPlugin() )
		{
			if( plugin->pluginWidget() )
			{
				plugin->pluginWidget()->setWindowIcon( PLUGIN_NAME::getIconPixmap( "logo" ) );
			}
		}
	}
}


void VestigeInstrumentView::openPreset()
{
	if( m_vi->vstPlugin() != nullptr )
	{
		m_vi->vstPlugin()->openPreset();
	}
}


void VestigeInstrumentView::savePreset()
{
	if( m_vi->vstPlugin() != nullptr )
	{
		m_vi->vstPlugin()->savePreset();
	}
}


void VestigeInstrumentView::nextProgram()
{
	if( m_vi->vstPlugin() != nullptr )
	{
		m_vi->vstPlugin()->rotateProgram( 1 );
	}
}


void VestigeInstrumentView::previousProgram()
{
	if( m_vi->vstPlugin() != nullptr )
	{
		m_vi->vstPlugin()->rotateProgram( -1 );
	}
}


void VestigeInstrumentView::selPreset( void )
{
	auto action = qobject_cast<QAction*>(sender());
	if (action && m_vi->vstPlugin() != nullptr)
	{
		lastPosInMenu = action->data().toInt();
		m_vi->vstPlugin()->setProgram(action->data().toInt());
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


void VestigeInstrumentView::paintEvent( QPaintEvent * )
{
	QPainter p( this );

	static auto s_artwork = PLUGIN_NAME::getIconPixmap("artwork");
	p.drawPixmap(0, 0, s_artwork);

	VstPlugin* plugin = m_vi->vstPlugin();
	QString plugin_name = ( plugin != nullptr ) ? plugin->name()
				: tr( "No VST plugin loaded" );
	QFont f = p.font();
	f.setBold( true );
	p.setFont(adjustedToPixelSize(f, DEFAULT_FONT_SIZE));
	p.setPen( QColor( 255, 255, 255 ) );
	p.drawText( 10, 100, plugin_name );

	p.setPen( QColor( 50, 50, 50 ) );
	p.drawText( 10, 211, tr( "Preset" ) );

	if( plugin != nullptr )
	{
		p.setPen( QColor( 0, 0, 0 ) );
		f.setBold( false );
		p.setFont(adjustedToPixelSize(f, SMALL_FONT_SIZE));
		p.drawText( 10, 114, tr( "by " ) + plugin->vendorString() );
		p.setPen( QColor( 255, 255, 255 ) );
		p.drawText( 10, 225, plugin->currentProgramName() );
	}
}


} // namespace gui


extern "C"
{

// necessary for getting instance out of shared lib
Q_DECL_EXPORT Plugin * mxm_plugin_main( Model *m, void * )
{
	return new VestigeInstrument( static_cast<InstrumentTrack *>( m ) );
}

}


} // namespace mxm
