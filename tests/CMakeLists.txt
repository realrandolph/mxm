include(CTest)

set(CMAKE_INCLUDE_CURRENT_DIR ON)
set(CMAKE_AUTOMOC ON)

set(MXM_TESTS
	src/core/AbletonImportTest.cpp
	src/core/ArrayVectorTest.cpp
	src/core/AudioBufferTest.cpp
	src/core/AudioChannelLayoutTest.cpp
	src/core/AudioEngineCaptureTest.cpp
	src/core/AudioEngineClockCorrelationTest.cpp
	src/core/AudioEngineTrackInputTest.cpp
	src/core/AutomatableModelTest.cpp
	src/core/HeadlessCoreInitTest.cpp
	src/core/MathTest.cpp
	src/core/InstrumentRoutingTest.cpp
	src/core/LatencyCompensationTest.cpp
	src/core/MixerLayoutTest.cpp
	src/core/MulticoreSchedulerTest.cpp
	src/core/MxmPluginBridgeTest.cpp
	src/core/NoteProcessorTest.cpp
	src/core/NoteTest.cpp
	src/core/PerTrackRecordingTest.cpp
	src/core/PluginCatalogTest.cpp
	src/core/PluginGroupingTest.cpp
	src/core/PluginParameterSyncTest.cpp
	src/core/ProjectAssetServiceTest.cpp
	src/core/ProjectHistoryServiceTest.cpp
	src/core/ProjectImportServiceTest.cpp
	src/core/ProjectPackageServiceTest.cpp
	src/core/ProjectSchemaTest.cpp
	src/core/ProjectSemanticDiffTest.cpp
	src/core/ProjectSessionControllerTest.cpp
	src/core/ProjectStoragePathsTest.cpp
	src/core/ProjectVersionTest.cpp
	src/core/ProjectWorkingStateTest.cpp
	src/core/RecordingSessionTest.cpp
	src/core/RelativePathsTest.cpp
	src/core/SampleBufferTest.cpp
	src/core/SampleCaptureTest.cpp
	src/core/SampleDecoderChannelTest.cpp
	src/core/SampleClipChannelTest.cpp
	src/core/SampleTrackAssignmentTest.cpp
	src/core/StereoEffectAdapterTest.cpp
	src/core/StereoDelayTest.cpp
	src/core/SurroundHrtfTest.cpp
	src/core/TimelineTest.cpp
	src/core/TrackOrganizationTest.cpp
	src/core/WorkspaceLayoutTest.cpp
	src/core/WorkstationPathsTest.cpp
	src/gui/ModernUiLayoutTest.cpp
	src/tracks/AutomationTrackTest.cpp
)

if(MXM_HAVE_SDL)
	list(APPEND MXM_TESTS src/core/AudioSdlTrackInputTest.cpp)
endif()

if(MXM_HAVE_PORTAUDIO)
	list(APPEND MXM_TESTS src/core/AudioPortAudioTrackInputTest.cpp)
endif()

if(MXM_HAVE_LV2)
	list(APPEND MXM_TESTS src/core/Lv2PortBufferTest.cpp)
endif()

if(MXM_HAVE_VST)
	list(APPEND MXM_TESTS src/core/Vst2BusContractTest.cpp)
endif()

foreach(MXM_TEST_SRC IN LISTS MXM_TESTS)
	# TODO CMake 3.20: Use cmake_path
	get_filename_component(MXM_TEST_NAME ${MXM_TEST_SRC} NAME_WE)

	add_executable(${MXM_TEST_NAME} ${MXM_TEST_SRC})
	if(WIN32 AND (MXM_TEST_NAME STREQUAL "MulticoreSchedulerTest" OR MXM_TEST_NAME STREQUAL "ProjectHistoryServiceTest" OR MXM_TEST_NAME STREQUAL "ProjectWorkingStateTest" OR MXM_TEST_NAME STREQUAL "AbletonImportTest"))
		set(_extra_test_args)
		if(MXM_TEST_NAME STREQUAL "AbletonImportTest")
			# On Windows, CMake places MODULE DLLs (veal.dll, tap_echo.dll) in
			# CMAKE_RUNTIME_OUTPUT_DIRECTORY (plugins/) rather than plugins/ladspa/.
			list(APPEND _extra_test_args
				-DTEST_MXM_PLUGIN_DIR=${CMAKE_BINARY_DIR}/plugins
				"-DTEST_LADSPA_PATHS=${CMAKE_BINARY_DIR}/plugins/ladspa|${CMAKE_BINARY_DIR}/plugins"
				-DTEST_MXM_EXECUTABLE=$<TARGET_FILE:mxm>)
			add_dependencies(${MXM_TEST_NAME} mxm)
		endif()
		add_test(NAME ${MXM_TEST_NAME} COMMAND ${CMAKE_COMMAND}
			-DTEST_EXECUTABLE=$<TARGET_FILE:${MXM_TEST_NAME}>
			-DTEST_OUTPUT=${CMAKE_CURRENT_BINARY_DIR}/${MXM_TEST_NAME}.txt
			${_extra_test_args}
			-P ${CMAKE_CURRENT_SOURCE_DIR}/RunQtTest.cmake)
	else()
		add_test(NAME ${MXM_TEST_NAME} COMMAND ${MXM_TEST_NAME})
	endif()
	set_tests_properties(${MXM_TEST_NAME} PROPERTIES LABELS "unit")
	if(MXM_TEST_NAME STREQUAL "AudioSdlTrackInputTest")
		set_tests_properties(${MXM_TEST_NAME} PROPERTIES LABELS "unit;audio;sdl" ENVIRONMENT "SDL_AUDIODRIVER=dummy")
	endif()
	if(MXM_TEST_NAME STREQUAL "AudioPortAudioTrackInputTest")
		set_tests_properties(${MXM_TEST_NAME} PROPERTIES LABELS "unit;audio;portaudio" TIMEOUT 60)
	endif()
	if((MXM_TEST_NAME STREQUAL "ModernUiLayoutTest" OR MXM_TEST_NAME STREQUAL "WorkspaceLayoutTest") AND MXM_BUILD_LINUX)
		set_tests_properties(${MXM_TEST_NAME} PROPERTIES LABELS "unit;gui" ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
	endif()
	if(MXM_TEST_NAME STREQUAL "ProjectImportServiceTest" AND MXM_BUILD_LINUX)
		set_tests_properties(${MXM_TEST_NAME} PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen")
	endif()
	if(MXM_TEST_NAME STREQUAL "AbletonImportTest")
		set_target_properties(${MXM_TEST_NAME} PROPERTIES ENABLE_EXPORTS ON)
		set(_ableton_test_env
			"MXM_PLUGIN_DIR=${CMAKE_BINARY_DIR}/plugins"
			"LADSPA_PATH=${CMAKE_BINARY_DIR}/plugins/ladspa")
		if(MXM_BUILD_LINUX)
			list(APPEND _ableton_test_env "QT_QPA_PLATFORM=offscreen")
		endif()
		set_tests_properties(${MXM_TEST_NAME} PROPERTIES
			LABELS "unit"
			ENVIRONMENT "${_ableton_test_env}")
	endif()

	# TODO CMake 3.12: Propagate usage requirements by linking to mxmobjs
	target_include_directories(${MXM_TEST_NAME} PRIVATE $<TARGET_PROPERTY:mxmobjs,INCLUDE_DIRECTORIES>)

	target_static_libraries("${MXM_TEST_NAME}" PRIVATE mxmobjs)
	target_link_libraries(${MXM_TEST_NAME} PRIVATE
		${QT_LIBRARIES}
		${QT_QTTEST_LIBRARY}
	)

	target_compile_features(${MXM_TEST_NAME} PRIVATE cxx_std_20)
	target_compile_definitions(${MXM_TEST_NAME} PRIVATE MXM_TESTING)
endforeach()

target_sources(StereoDelayTest PRIVATE ${CMAKE_SOURCE_DIR}/plugins/Delay/StereoDelay.cpp)
target_include_directories(StereoDelayTest PRIVATE ${CMAKE_SOURCE_DIR}/plugins/Delay)

target_compile_definitions(ProjectSchemaTest PRIVATE
	MXM_GENERATED_SCHEMA_PATH="${CMAKE_BINARY_DIR}/data/schema/mxm-project-schema.json")
add_dependencies(ProjectSchemaTest mxm-project-schema)

target_compile_definitions(ProjectSemanticDiffTest PRIVATE
	MXM_TEST_SOURCE_DIR="${CMAKE_SOURCE_DIR}")

target_compile_definitions(ProjectSessionControllerTest PRIVATE
	MXM_TEST_SOURCE_DIR="${CMAKE_SOURCE_DIR}")

target_compile_definitions(WorkspaceLayoutTest PRIVATE
	MXM_TEST_SOURCE_DIR="${CMAKE_SOURCE_DIR}")

if(MXM_HAVE_OGGVORBIS)
	target_compile_definitions(SampleDecoderChannelTest PRIVATE
		MXM_TEST_HAVE_OGGVORBIS
		MXM_TEST_DATA_DIR="${CMAKE_CURRENT_SOURCE_DIR}/data")
endif()

# LADSPA bridge adapter test. The adapter is compiled directly into the test so
# the plugin module does not need to be loaded or linked.
add_executable(LadspaBridgeTest
	src/core/LadspaBridgeTest.cpp
	${CMAKE_SOURCE_DIR}/plugins/LadspaEffect/LadspaBridge.cpp
)
add_test(NAME LadspaBridgeTest COMMAND LadspaBridgeTest)
set_tests_properties(LadspaBridgeTest PROPERTIES LABELS "unit;ladspa")
target_include_directories(LadspaBridgeTest PRIVATE
	$<TARGET_PROPERTY:mxmobjs,INCLUDE_DIRECTORIES>
	${CMAKE_SOURCE_DIR}/plugins/LadspaEffect
)
target_static_libraries(LadspaBridgeTest PRIVATE mxmobjs)
target_link_libraries(LadspaBridgeTest PRIVATE
	${QT_LIBRARIES}
	${QT_QTTEST_LIBRARY}
)
target_compile_features(LadspaBridgeTest PRIVATE cxx_std_20)
target_compile_definitions(LadspaBridgeTest PRIVATE MXM_TESTING)

# Native VST3 host adapter test (no GUI session required).
if(MXM_HAVE_VST3 AND TARGET vst3base)
	add_executable(Vst3AdapterTest src/core/Vst3AdapterTest.cpp)
	add_test(NAME Vst3AdapterTest COMMAND Vst3AdapterTest)
	set_tests_properties(Vst3AdapterTest PROPERTIES
		LABELS "unit;vst3"
		TIMEOUT 300
	)
	target_include_directories(Vst3AdapterTest PRIVATE ${CMAKE_SOURCE_DIR}/include ${CMAKE_BINARY_DIR})
	target_link_libraries(Vst3AdapterTest PRIVATE vst3base Qt6::Core)
	target_static_libraries(Vst3AdapterTest PRIVATE mxmobjs)
	target_link_libraries(Vst3AdapterTest PRIVATE ${QT_LIBRARIES})
	target_compile_features(Vst3AdapterTest PRIVATE cxx_std_20)
	# End-to-end render test through the mxm CLI (no GUI session required).
	add_executable(Vst3RenderTest src/core/Vst3RenderTest.cpp)
	add_test(NAME Vst3RenderTest COMMAND Vst3RenderTest $<TARGET_FILE:mxm>)
	set_tests_properties(Vst3RenderTest PROPERTIES
		LABELS "integration;render;vst3"
		TIMEOUT 300
	)
	target_include_directories(Vst3RenderTest PRIVATE ${CMAKE_SOURCE_DIR}/include ${CMAKE_BINARY_DIR})
	target_link_libraries(Vst3RenderTest PRIVATE vst3base Qt6::Core)
	target_static_libraries(Vst3RenderTest PRIVATE mxmobjs)
	target_link_libraries(Vst3RenderTest PRIVATE ${QT_LIBRARIES})
	target_compile_features(Vst3RenderTest PRIVATE cxx_std_20)
	if(MXM_BUILD_LINUX)
		set_tests_properties(Vst3AdapterTest Vst3RenderTest PROPERTIES
			ENVIRONMENT "LD_LIBRARY_PATH=${CMAKE_BINARY_DIR}/plugins:$ENV{LD_LIBRARY_PATH}")
	elseif(MXM_BUILD_WIN32)
		# Windows plugin instantiation can require a GUI message loop. The MSVC
		# workflow runs deterministic module discovery directly instead.
		set_tests_properties(Vst3AdapterTest Vst3RenderTest PROPERTIES DISABLED TRUE)
	endif()

	# Third-party modules may not support concurrent initialization from
	# separate processes. Keep the tests sharing VST3_PATH from overlapping.
	set_tests_properties(Vst3AdapterTest Vst3RenderTest PROPERTIES
		RESOURCE_LOCK vst3_test_plugins)
endif()

add_subdirectory(integration)
