INCLUDE(BuildPlugin)

BUILD_PLUGIN(ladspaeffect LadspaBridge.cpp LadspaEffect.cpp LadspaControls.cpp LadspaControlDialog.cpp LadspaMatrixControlDialog.cpp LadspaSubPluginFeatures.cpp LadspaWidgetFactory.cpp LadspaBridge.h LadspaEffect.h LadspaControls.h LadspaControlDialog.h LadspaMatrixControlDialog.h LadspaSubPluginFeatures.h LadspaWidgetFactory.h MOCFILES LadspaEffect.h LadspaControls.h LadspaControlDialog.h LadspaMatrixControlDialog.h EMBEDDED_RESOURCES logo.png)

SET(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_LIBRARY_OUTPUT_DIRECTORY}/ladspa")

# TODO: Plugins themselves should use __attribute__((visibility("default"))) to export "ladspa_descriptor"
set(CMAKE_C_VISIBILITY_PRESET default)
set(CMAKE_CXX_VISIBILITY_PRESET default)

IF(MXM_HAVE_CAPS)
ADD_SUBDIRECTORY(caps)
ENDIF()

IF(MXM_HAVE_TAP)
ADD_SUBDIRECTORY(tap)
ENDIF()

IF(MXM_HAVE_SWH)
ADD_SUBDIRECTORY(swh)
ENDIF()

IF(MXM_HAVE_CMT)
ADD_SUBDIRECTORY(cmt)
ENDIF()

IF(MXM_HAVE_CALF)
ADD_SUBDIRECTORY(calf)
ENDIF()
