SET(PLUGIN_FILES "")
IF(MXM_BUILD_WIN32)
        INSTALL(FILES $<TARGET_FILE:Qt6::QWindowsIntegrationPlugin> DESTINATION platforms)
        INSTALL(FILES $<TARGET_FILE:Qt6::QSvgIconPlugin> DESTINATION iconengines)
        INSTALL(FILES $<TARGET_FILE:Qt6::QSvgPlugin> DESTINATION imageformats)
        INSTALL(FILES $<TARGET_FILE:Qt6::Svg> DESTINATION .)
        # Qt SQL drivers are loaded dynamically and are not discovered from mxm.exe.
        if(NOT TARGET Qt6::QSQLiteDriverPlugin)
                message(FATAL_ERROR "The Qt SQLite driver is required for Windows project history and working state.")
        endif()
        INSTALL(FILES $<TARGET_FILE:Qt6::QSQLiteDriverPlugin> DESTINATION sqldrivers)
ENDIF()

IF(MXM_BUILD_WIN32 OR MXM_INSTALL_DEPENDENCIES)
	include(InstallTargetDependencies)

	# Collect directories to search for DLLs
	GET_FILENAME_COMPONENT(QTBIN_DIR "${QT_QMAKE_EXECUTABLE}" PATH)
	set(LIB_DIRS "${QTBIN_DIR}")

	GET_PROPERTY(PLUGINS_BUILT GLOBAL PROPERTY PLUGINS_BUILT)

	SET(MXM_DEP_TARGETS mxm)
	IF(MXM_BUILD_WIN32)
		# Include the driver in the DLL dependency scan as well as installing it above.
		LIST(APPEND MXM_DEP_TARGETS Qt6::QSQLiteDriverPlugin)
		SET(MXM_DEP_DESTINATION ${BIN_DIR})
		SET(PLUGIN_DEP_DESTINATION ${BIN_DIR})
	ELSE()
		SET(MXM_DEP_DESTINATION ${LIB_DIR})
		SET(PLUGIN_DEP_DESTINATION ${LIB_DIR})
	ENDIF()

	INSTALL_TARGET_DEPENDENCIES(
			NAME "main_binary"
			TARGETS ${MXM_DEP_TARGETS}
			DESTINATION "${MXM_DEP_DESTINATION}"
			LIB_DIRS  ${LIB_DIRS}
	)

	INSTALL_TARGET_DEPENDENCIES(
			NAME "plugins"
			TARGETS ${PLUGINS_BUILT}
			DESTINATION ${PLUGIN_DEP_DESTINATION}
			LIB_DIRS ${LIB_DIRS} "${PLUGIN_DIR}" "${PLUGIN_DIR}/optional"
			SEARCH_PATHS "${PLUGIN_DIR}" "${PLUGIN_DIR}/optional"
	)
ENDIF()

# Install STK rawwaves
if(MXM_HAVE_STK AND (MXM_BUILD_WIN32 OR MXM_BUILD_APPLE))
	if(STK_RAWWAVE_ROOT)
		file(GLOB RAWWAVES "${STK_RAWWAVE_ROOT}/*.raw")
		list(SORT RAWWAVES)
		install(FILES ${RAWWAVES} DESTINATION "${DATA_DIR}/stk/rawwaves")
	else()
		message(WARNING "Can't find STK rawwave root!")
	endif()
endif()

