/*
 * ConfigManager.cpp - implementation of class ConfigManager
 *
 * Copyright (c) 2005-2014 Tobias Doerffel <tobydox/at/users.sourceforge.net>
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

#include "ConfigManager.h"

#include <algorithm>

#include <QApplication>
#include <QDir>
#include <QDomElement>
#include <QMessageBox>
#include <QSet>
#include <QStandardPaths>
#include <QTextStream>

#include "DeprecationHelper.h"
#include "GuiApplication.h"
#include "MainWindow.h"
#include "PathUtil.h"
#include "ProjectVersion.h"
#include "mxmversion.h"

namespace mxm
{


// Vector with all the upgrade methods
const std::vector<ConfigManager::UpgradeMethod> ConfigManager::UPGRADE_METHODS = {
	&ConfigManager::upgrade_1_1_90    ,    &ConfigManager::upgrade_1_1_91,
	&ConfigManager::upgrade_1_2_2
};

static inline QString ensureTrailingSlash(const QString & s )
{
	if(! s.isEmpty() && !s.endsWith('/') && !s.endsWith('\\'))
	{
		return s + '/';
	}
	return s;
}


ConfigManager * ConfigManager::s_instanceOfMe = nullptr;


ConfigManager::ConfigManager() :
	m_version(defaultVersion()),
	m_configVersion( UPGRADE_METHODS.size() )
{
	if (QFileInfo::exists(qApp->applicationDirPath() + PORTABLE_MODE_FILE))
	{
		initPortableWorkingDir();
	}
	else
	{
		initInstalledWorkingDir();
	}
	m_dataDir = "data:/";
	m_vstDir = m_workingDir + "vst/";
	m_sf2Dir = m_workingDir + SF2_PATH;
	m_gigDir = m_workingDir + GIG_PATH;
	m_themeDir = defaultThemeDir();
	if (std::getenv("MXM_DATA_DIR"))
	{
		QDir::addSearchPath("data", QString::fromLocal8Bit(std::getenv("MXM_DATA_DIR")));
	}
	initDevelopmentWorkingDir();

#ifdef MXM_BUILD_WIN32
	QDir::addSearchPath("data", qApp->applicationDirPath() + "/data/");
#else
	QDir::addSearchPath("data", qApp->applicationDirPath().section('/', 0, -2) + "/share/mxm/");
#endif

}




ConfigManager::~ConfigManager()
{
	saveConfigFile();
}


void ConfigManager::upgrade_1_1_90()
{
	// Remove trailing " (bad latency!)" string which was once saved with PulseAudio
	if(value("mixer", "audiodev").startsWith("PulseAudio ("))
	{
		setValue("mixer", "audiodev", "PulseAudio");
	}

	// MidiAlsaRaw used to store the device info as "Device" instead of "device"
	if (value("MidiAlsaRaw", "device").isNull())
	{
		// copy "device" = "Device" and then delete the old "Device" (further down)
		QString oldDevice = value("MidiAlsaRaw", "Device");
		setValue("MidiAlsaRaw", "device", oldDevice);
	}
	if (!value("MidiAlsaRaw", "device").isNull())
	{
		// delete the old "Device" in the case that we just copied it to "device"
		//   or if the user somehow set both the "Device" and "device" fields
		deleteValue("MidiAlsaRaw", "Device");
	}
}

void ConfigManager::upgrade_1_1_91()
{
	// rename displaydbv to displaydbfs
	if (!value("app", "displaydbv").isNull())
	{
		setValue("app", "displaydbfs", value("app", "displaydbv"));
		deleteValue("app", "displaydbv");
	}
}

void ConfigManager::upgrade_1_2_2()
{
	// Since mixer has been renamed to audioengine, we need to transfer the
	// attributes from the old element to the new one
	std::vector<QString> attrs = {
		"audiodev", "mididev", "framesperaudiobuffer", "hqaudio", "samplerate"
	};

	for (auto attr : attrs)
	{
		if (!value("mixer", attr).isNull())
		{
			setValue("audioengine", attr, value("mixer", attr));
			deleteValue("mixer", attr);
		}
	}

	m_settings.remove("mixer");
}

void ConfigManager::upgrade()
{
	// Skip the upgrade if versions match
	if (m_version == MXM_VERSION)
	{
		return;
	}

	// Runs all necessary upgrade methods
	std::size_t max = std::min(static_cast<std::size_t>(m_configVersion), UPGRADE_METHODS.size());
	std::for_each( UPGRADE_METHODS.begin() + max, UPGRADE_METHODS.end(),
		[this](UpgradeMethod um)
		{
			(this->*um)();
		}
	);
	
	ProjectVersion createdWith = m_version;
	
	// Don't use old themes as they break the UI (i.e. 0.4 != 1.0, etc)
	if (createdWith.setCompareType(ProjectVersion::CompareType::Minor) != MXM_VERSION)
	{
		m_themeDir = defaultThemeDir();
	}

	// Bump the version, now that we are upgraded
	m_version = MXM_VERSION;
	m_configVersion = UPGRADE_METHODS.size();
}

QString ConfigManager::defaultVersion() const
{
	return MXM_VERSION;
}

bool ConfigManager::enableBlockedPlugins()
{
	const char* envVar = getenv("MXM_ENABLE_BLOCKED_PLUGINS");
	return (envVar && *envVar);
}

bool ConfigManager::hasWorkingDir() const
{
	return QDir(m_workingDir).exists();
}


void ConfigManager::setWorkingDir(const QString & workingDir)
{
	m_workingDir = ensureTrailingSlash(QDir::cleanPath(workingDir));
}




void ConfigManager::setVSTDir(const QString & vstDir)
{
	m_vstDir = ensureTrailingSlash(vstDir);
}




void ConfigManager::setLADSPADir(const QString & ladspaDir)
{
	m_ladspaDir = ladspaDir;
}




void ConfigManager::setSTKDir(const QString & stkDir)
{
#ifdef MXM_HAVE_STK
	m_stkDir = ensureTrailingSlash(stkDir);
#endif
}




void ConfigManager::setSF2Dir(const QString & sf2Dir)
{
	m_sf2Dir = sf2Dir;
}




void ConfigManager::setSF2File(const QString & sf2File)
{
#ifdef MXM_HAVE_FLUIDSYNTH
	m_sf2File = sf2File;
#endif
}




void ConfigManager::setGIGDir(const QString & gigDir)
{
	m_gigDir = gigDir;
}




void ConfigManager::setThemeDir(const QString & themeDir)
{
	m_themeDir = ensureTrailingSlash(themeDir);
}

void ConfigManager::refreshThemeSearchPaths()
{
	QStringList resourcePaths;
	if (const char* envThemePath = std::getenv("MXM_THEME_PATH"))
	{
		const QString envPath = QString::fromLocal8Bit(envThemePath).trimmed();
		if (!envPath.isEmpty())
		{
			resourcePaths << ensureTrailingSlash(QDir::cleanPath(envPath));
		}
	}
	resourcePaths << m_themeDir << defaultThemeDir();
	QDir::setSearchPaths("resources", resourcePaths);

	QStringList artworkPaths = resourcePaths;
	artworkPaths << QStringLiteral(":/artwork");
	QDir::setSearchPaths("artwork", artworkPaths);
}

QList<ConfigManager::ThemeOption> ConfigManager::availableThemes() const
{
	QList<ThemeOption> result;
	QSet<QString> seenIds;
	const QString currentNormalized = ensureTrailingSlash(QDir::cleanPath(m_themeDir));
	const bool currentIsDefault = currentNormalized == defaultThemeDir();

	auto displayNameForId = [this](const QString& id) {
		if (id.compare(QStringLiteral("default"), Qt::CaseInsensitive) == 0)
		{
			return tr("Neomachina (Default)");
		}
		QString display;
		bool capitalize = true;
		for (const QChar ch : id)
		{
			if (ch == QLatin1Char('-') || ch == QLatin1Char('_') || ch == QLatin1Char(' '))
			{
				display.append(QLatin1Char(' '));
				capitalize = true;
			}
			else
			{
				display.append(capitalize ? ch.toUpper() : ch);
				capitalize = false;
			}
		}
		return display.trimmed();
	};

	auto addThemeDirectory = [&](const QString& directoryPath) {
		if (directoryPath.isEmpty())
		{
			return;
		}
		const QString cleaned = QDir::cleanPath(QDir(directoryPath).absolutePath());
		if (!QDir(cleaned).exists()
			|| !QFileInfo(QDir(cleaned).filePath(QStringLiteral("style.css"))).exists())
		{
			return;
		}
		const QString id = QFileInfo(cleaned).fileName();
		const QString idKey = id.toLower();
		// The legacy classic theme is kept on disk for compatibility but is not
		// offered as a selectable theme.
		if (id.isEmpty() || idKey == QStringLiteral("classic") || seenIds.contains(idKey))
		{
			return;
		}
		seenIds.insert(idKey);
		ThemeOption option;
		option.id = id;
		option.displayName = displayNameForId(id);
		option.path = ensureTrailingSlash(cleaned);
		option.current = ensureTrailingSlash(cleaned) == currentNormalized
			|| (currentIsDefault && idKey == QStringLiteral("default"));
		result.append(std::move(option));
	};

	for (const QString& root : QDir::searchPaths(QStringLiteral("data")))
	{
		const QDir themesDir(QDir(root).filePath(QStringLiteral("themes")));
		if (!themesDir.exists())
		{
			continue;
		}
		for (const QFileInfo& entry : themesDir.entryInfoList(
			QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name))
		{
			addThemeDirectory(entry.absoluteFilePath());
		}
	}

	if (const char* envThemePath = std::getenv("MXM_THEME_PATH"))
	{
		addThemeDirectory(QString::fromLocal8Bit(envThemePath));
	}
	if (!m_themeDir.startsWith(QStringLiteral("data:/")))
	{
		addThemeDirectory(m_themeDir);
	}

	std::sort(result.begin(), result.end(), [](const ThemeOption& a, const ThemeOption& b) {
		const bool aDefault = a.id.compare(QStringLiteral("default"), Qt::CaseInsensitive) == 0;
		const bool bDefault = b.id.compare(QStringLiteral("default"), Qt::CaseInsensitive) == 0;
		if (aDefault != bDefault)
		{
			return aDefault;
		}
		return a.displayName.compare(b.displayName, Qt::CaseInsensitive) < 0;
	});
	return result;
}

bool ConfigManager::applyThemeDirectory(const QString& themeDirectory, QString* errorOut)
{
	if (errorOut)
	{
		errorOut->clear();
	}
	const QString cleaned = QDir::cleanPath(QDir(themeDirectory).absolutePath());
	if (themeDirectory.trimmed().isEmpty()
		|| !QDir(cleaned).exists()
		|| !QFileInfo(QDir(cleaned).filePath(QStringLiteral("style.css"))).exists())
	{
		if (errorOut)
		{
			*errorOut = tr("The selected theme directory does not contain a valid style.css.");
		}
		return false;
	}

	const QString normalized = ensureTrailingSlash(cleaned);
	if (ensureTrailingSlash(QDir::cleanPath(m_themeDir)) == normalized)
	{
		refreshThemeSearchPaths();
		return true;
	}

	m_themeDir = normalized;
	setValue("paths", "theme", m_themeDir);
	refreshThemeSearchPaths();
	saveConfigFile();
	emit themeChanged(m_themeDir);
	return true;
}




void ConfigManager::setBackgroundPicFile(const QString & backgroundPicFile)
{
	m_backgroundPicFile = backgroundPicFile;
}

void ConfigManager::createWorkingDir()
{
	QDir().mkpath(m_workingDir);

	QDir().mkpath(userProjectsDir());
	QDir().mkpath(userTemplateDir());
	QDir().mkpath(userSamplesDir());
	QDir().mkpath(userPresetsDir());
	QDir().mkpath(userGigDir());
	QDir().mkpath(userSf2Dir());
	QDir().mkpath(userVstDir());
	QDir().mkpath(userLadspaDir());
}



void ConfigManager::addRecentlyOpenedProject(const QString & file)
{
	QFileInfo recentFile(file);
	if(recentFile.suffix().toLower() == "mmp" ||
		recentFile.suffix().toLower() == "mmpz" ||
		recentFile.suffix().toLower() == "mpt")
	{
		m_recentlyOpenedProjects.removeAll(file);
		if(m_recentlyOpenedProjects.size() > 50)
		{
			m_recentlyOpenedProjects.removeLast();
		}
		m_recentlyOpenedProjects.push_front(file);
		ConfigManager::inst()->saveConfigFile();
	}
}

void ConfigManager::addFavoriteItem(const QString& item)
{
	m_favoriteItems.push_back(item);
	saveConfigFile();
	emit favoritesChanged();
}

void ConfigManager::removeFavoriteItem(const QString& item)
{
	m_favoriteItems.removeAll(item);
	saveConfigFile();
	emit favoritesChanged();
}

bool ConfigManager::isFavoriteItem(const QString& item)
{
	const auto& items = favoriteItems();
	const auto it = std::find_if(items.begin(), items.end(),
		[&](const auto& favoriteItem) { return QFileInfo{item} == QFileInfo{favoriteItem}; });
	return it != items.end();
}

QString ConfigManager::value(const QString& cls, const QString& attribute, const QString& defaultVal) const
{
	if (m_settings.find(cls) != m_settings.end())
	{
		for (const auto& setting : m_settings[cls])
		{
			if (setting.first == attribute)
			{
				return setting.second;
			}
		}
	}
	return defaultVal;
}




void ConfigManager::setValue(const QString & cls,
				const QString & attribute,
				const QString & value)
{
	if(m_settings.contains(cls))
	{
		for(QPair<QString, QString>& pair : m_settings[cls])
		{
			if(pair.first == attribute)
			{
				if (pair.second != value)
				{
					pair.second = value;
					emit valueChanged(cls, attribute, value);
				}
				return;
			}
		}
	}
	// not in map yet, so we have to add it...
	m_settings[cls].push_back(qMakePair(attribute, value));
}


void ConfigManager::deleteValue(const QString & cls, const QString & attribute)
{
	if(m_settings.contains(cls))
	{
		for(stringPairVector::iterator it = m_settings[cls].begin();
					it != m_settings[cls].end(); ++it)
		{
			if((*it).first == attribute)
			{
				m_settings[cls].erase(it);
				return;
			}
		}
	}
}


void ConfigManager::loadConfigFile(const QString & configFile)
{
	// read the XML file and create DOM tree
	// Allow configuration file override through --config commandline option
	if (!configFile.isEmpty())
	{
		m_mxmRcFile = configFile;
	}

	QFile cfg_file(m_mxmRcFile);
	QDomDocument dom_tree;

	if(cfg_file.open(QIODevice::ReadOnly))
	{
		QString errorString;
		int errorLine, errorCol;
		if (mxm::setContent(dom_tree, &cfg_file, false, &errorString, &errorLine, &errorCol))
		{
			// get the head information from the DOM
			QDomElement root = dom_tree.documentElement();

			QDomNode node = root.firstChild();

			// Cache MXM version
			if (!root.attribute("version").isNull()) {
				m_version = root.attribute("version");
			}

			// Get the version of the configuration file (for upgrade purposes)
			if( root.attribute("configversion").isNull() )
			{
				m_configVersion = legacyConfigVersion(); // No configversion attribute found
			}
			else
			{
				bool success;
				m_configVersion = root.attribute("configversion").toUInt(&success);
				if( !success ) qWarning("Config Version conversion failure.");
			}

			// create the settings-map out of the DOM
			while(!node.isNull())
			{
				if(node.isElement() &&
					node.toElement().hasAttributes ())
				{
					stringPairVector attr;
					QDomNamedNodeMap node_attr =
						node.toElement().attributes();
					for(int i = 0; i < node_attr.count();
									++i)
					{
						QDomNode n = node_attr.item(i);
						if(n.isAttr())
						{
							attr.push_back(qMakePair(n.toAttr().name(),
											n.toAttr().value()));
						}
					}
					m_settings[node.nodeName()] = attr;
				}
				else if(node.nodeName() == "recentfiles")
				{
					m_recentlyOpenedProjects.clear();
					QDomNode n = node.firstChild();
					while(!n.isNull())
					{
						if(n.isElement() && n.toElement().hasAttributes())
						{
							m_recentlyOpenedProjects << n.toElement().attribute("path");
						}
						n = n.nextSibling();
					}
				}
				else if (node.nodeName() == "favoriteitems")
				{
					m_favoriteItems.clear();
					QDomNode n = node.firstChild();
					while (!n.isNull())
					{
						if (n.isElement() && n.toElement().hasAttributes())
						{
							m_favoriteItems << n.toElement().attribute("path");
						}
						n = n.nextSibling();
					}
				}
				node = node.nextSibling();
			}

			if(value("paths", "theme") != "")
			{
				m_themeDir = value("paths", "theme");
#ifdef MXM_BUILD_WIN32
				// Detect a QDir/QFile hang on Windows
				// see issue #3417 on github
				bool badPath = (m_themeDir == "/" || m_themeDir == "\\");
#else
				bool badPath = false;
#endif

				const QString themeId = QFileInfo(QDir::cleanPath(m_themeDir)).fileName();
				if(badPath || !QDir(m_themeDir).exists() ||
						!QFile(m_themeDir + "/style.css").exists() ||
						themeId.compare(QStringLiteral("classic"), Qt::CaseInsensitive) == 0)
				{
					m_themeDir = defaultThemeDir();
				}
				m_themeDir = ensureTrailingSlash(m_themeDir);
			}
			setWorkingDir(value("paths", "workingdir"));

			setGIGDir(value("paths", "gigdir") == "" ? gigDir() : value("paths", "gigdir"));
			setSF2Dir(value("paths", "sf2dir") == "" ? sf2Dir() : value("paths", "sf2dir"));
			setVSTDir(value("paths", "vstdir"));
			setLADSPADir(value("paths", "ladspadir"));
		#ifdef MXM_HAVE_STK
			setSTKDir(value("paths", "stkdir"));
		#endif
		#ifdef MXM_HAVE_FLUIDSYNTH
			setSF2File(value("paths", "defaultsf2"));
		#endif
			setBackgroundPicFile(value("paths", "backgroundtheme"));
		}
		else if (gui::getGUI() != nullptr)
		{
			QMessageBox::warning(nullptr, gui::MainWindow::tr("Configuration file"),
									gui::MainWindow::tr("Error while parsing configuration file at line %1:%2: %3").
													arg(errorLine).
													arg(errorCol).
													arg(errorString));
		}
		cfg_file.close();
	}

	// Plugins are searched recursively, block problematic locations
	if( m_vstDir.isEmpty() || m_vstDir == QDir::separator() || m_vstDir == "/" ||
			m_vstDir == ensureTrailingSlash( QDir::homePath() ) ||
			!QDir( m_vstDir ).exists() )
	{
#ifdef MXM_BUILD_WIN32
		QString programFiles = QString::fromLocal8Bit(getenv("ProgramFiles"));
		m_vstDir =  programFiles + "/VstPlugins/";
#else
		m_vstDir =  m_workingDir + "plugins/vst/";
#endif
	}

	if(m_ladspaDir.isEmpty() )
	{
		m_ladspaDir = userLadspaDir();
	}

#ifdef MXM_HAVE_STK
	if(m_stkDir.isEmpty() || m_stkDir == QDir::separator() || m_stkDir == "/" ||
			!QDir(m_stkDir).exists())
	{
#if defined(MXM_BUILD_WIN32)
		m_stkDir = m_dataDir + "stk/rawwaves/";
#else
		// Look for bundled raw waves first
		m_stkDir = qApp->applicationDirPath() + "/../share/stk/rawwaves/";
		// Try system installations if not exists
		if (!QDir(m_stkDir).exists())
		{
			m_stkDir = "/usr/local/share/stk/rawwaves/";
		}
		if (!QDir(m_stkDir).exists())
		{
			m_stkDir = "/usr/share/stk/rawwaves/";
		}
#endif
	}
#endif // MXM_HAVE_STK

	upgrade();
	refreshThemeSearchPaths();

	// Create any missing subdirectories in the working dir, but only if the working dir exists
	if(hasWorkingDir())
	{
		createWorkingDir();
	}

	for (auto& file : m_recentlyOpenedProjects)
	{
		file = PathUtil::toAbsolute(file);
	}

	for (auto& file : m_favoriteItems)
	{
		file = PathUtil::toAbsolute(file);
	}
}




void ConfigManager::saveConfigFile()
{
	setValue("paths", "theme", m_themeDir);
	setValue("paths", "workingdir", m_workingDir);
	setValue("paths", "vstdir", m_vstDir);
	setValue("paths", "gigdir", m_gigDir);
	setValue("paths", "sf2dir", m_sf2Dir);
	setValue("paths", "ladspadir", m_ladspaDir);
#ifdef MXM_HAVE_STK
	setValue("paths", "stkdir", m_stkDir);
#endif
#ifdef MXM_HAVE_FLUIDSYNTH
	setValue("paths", "defaultsf2", m_sf2File);
#endif
	setValue("paths", "backgroundtheme", m_backgroundPicFile);

	QDomDocument doc("mxm-config-file");

	QDomElement mxm_config = doc.createElement("mxm");
	mxm_config.setAttribute("version", m_version);
	mxm_config.setAttribute("configversion", m_configVersion);
	doc.appendChild(mxm_config);

	for (auto it = m_settings.begin(); it != m_settings.end(); ++it)
	{
		QDomElement n = doc.createElement(it.key());
		for (const auto& [first, second] : *it)
		{
			n.setAttribute(first, second);
		}
		mxm_config.appendChild(n);
	}

	QDomElement recent_files = doc.createElement("recentfiles");

	for (const auto& recentlyOpenedProject : m_recentlyOpenedProjects)
	{
		QDomElement n = doc.createElement("file");
		n.setAttribute("path", PathUtil::toShortestRelative(recentlyOpenedProject));
		recent_files.appendChild(n);
	}
	mxm_config.appendChild(recent_files);

	QDomElement favorite_items = doc.createElement("favoriteitems");

	for (const auto& favoriteItem : m_favoriteItems)
	{
		QDomElement n = doc.createElement("item");
		n.setAttribute("path", PathUtil::toShortestRelative(favoriteItem));
		favorite_items.appendChild(n);
	}

	mxm_config.appendChild(favorite_items);

	QString xml = "<?xml version=\"1.0\"?>\n" + doc.toString(2);

	QFile outfile(m_mxmRcFile);
	if(!outfile.open(QIODevice::WriteOnly | QIODevice::Truncate))
	{
		using gui::MainWindow;

		QString title, message;
		title = MainWindow::tr("Could not open file");
		message = MainWindow::tr("Could not open file %1 "
					"for writing.\nPlease make "
					"sure you have write "
					"permission to the file and "
					"the directory containing the "
					"file and try again!"
						).arg(m_mxmRcFile);
		if (gui::getGUI() != nullptr)
		{
			QMessageBox::critical(nullptr, title, message,
						QMessageBox::Ok,
						QMessageBox::NoButton);
		}
		return;
	}

	outfile.write(xml.toUtf8());
	outfile.close();
}

void ConfigManager::initPortableWorkingDir()
{
	QString applicationPath = qApp->applicationDirPath();
	m_workingDir = applicationPath + "/mxm-workspace/";
	m_mxmRcFile = applicationPath + "/.mxmrc.xml";
}

void ConfigManager::initInstalledWorkingDir()
{
	m_workingDir = QStandardPaths::writableLocation(QStandardPaths::DocumentsLocation) + "/mxm/";
	m_mxmRcFile = QDir::home().absolutePath() +"/.mxmrc.xml";
	// Detect < 1.2.0 working directory as a courtesy
	if ( QFileInfo( QDir::home().absolutePath() + "/mxm/projects/" ).exists() )
		m_workingDir = QDir::home().absolutePath() + "/mxm/";
}

void ConfigManager::initDevelopmentWorkingDir()
{
	// If we're in development (mxm is not installed) let's get the source and
	// binary directories by reading the CMake Cache
	QDir appPath = qApp->applicationDirPath();
	// If in tests, get parent directory
	if (appPath.dirName() == "tests") {
		appPath.cdUp();
	}
	QFile cmakeCache(appPath.absoluteFilePath("CMakeCache.txt"));
	if (cmakeCache.exists()) {
		cmakeCache.open(QFile::ReadOnly);
		QTextStream stream(&cmakeCache);

		// Find the lines containing something like mxm_SOURCE_DIR:static=<dir>
		// and mxm_BINARY_DIR:static=<dir>
		int done = 0;
		while(! stream.atEnd())
		{
			QString line = stream.readLine();

			if (line.startsWith("mxm_SOURCE_DIR:")) {
				QString srcDir = line.section('=', -1).trimmed();
				QDir::addSearchPath("data", srcDir + "/data/");
				done++;
			}
			if (line.startsWith("mxm_BINARY_DIR:")) {
				m_mxmRcFile = line.section('=', -1).trimmed() +  QDir::separator() +
							   ".mxmrc.xml";
				done++;
			}
			if (done == 2)
			{
				break;
			}
		}

		cmakeCache.close();
	}
}

// If configversion is not present, we will convert the MXM version to the appropriate
// configuration file version for backwards compatibility.
unsigned int ConfigManager::legacyConfigVersion()
{
	ProjectVersion createdWith = m_version;

	createdWith.setCompareType(ProjectVersion::CompareType::Build);

	if( createdWith < "1.1.90" )
	{
		return 0;
	}
	else if( createdWith < "1.1.91" )
	{
		return 1;
	}
	else
	{
		return 2;
	}
}


} // namespace mxm
