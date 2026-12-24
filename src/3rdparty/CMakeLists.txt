set_directory_properties(PROPERTIES SYSTEM TRUE)

add_library(jack_headers INTERFACE)
target_include_directories(jack_headers INTERFACE jack2/common)

ADD_SUBDIRECTORY(hiir)
ADD_SUBDIRECTORY(weakjack)

# The lockless ring buffer library is linked as part of the core
add_library(ringbuffer OBJECT
	ringbuffer/src/lib/ringbuffer.cpp
)
target_compile_features(ringbuffer PUBLIC cxx_std_20)
target_include_directories(ringbuffer PUBLIC
	ringbuffer/include
	"${CMAKE_CURRENT_BINARY_DIR}"
)
# Create a dummy ringbuffer_export.h, since ringbuffer is not compiled as a library
file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/ringbuffer_export.h.in" [[
	#include "${CMAKE_BINARY_DIR}/src/mxm_export.h"
	#define RINGBUFFER_EXPORT MXM_EXPORT
]])
configure_file("${CMAKE_CURRENT_BINARY_DIR}/ringbuffer_export.h.in" ringbuffer_export.h)
target_compile_definitions(ringbuffer PRIVATE mxmobjs_EXPORTS)
# Enable MLOCK support for ringbuffer if available
INCLUDE(CheckIncludeFiles)
CHECK_INCLUDE_FILES(sys/mman.h HAVE_SYS_MMAN)
IF(HAVE_SYS_MMAN AND NOT CMAKE_SYSTEM_NAME MATCHES "Haiku")
    SET(USE_MLOCK ON)
ELSE()
    SET(USE_MLOCK OFF)
ENDIF()
# Generate ringbuffer configuration headers
configure_file(ringbuffer/src/ringbuffer-config.h.in  ringbuffer-config.h)
configure_file(ringbuffer/src/ringbuffer-version.h.in ringbuffer-version.h)

# Bundled static local-only libgit2 for ProjectHistoryService (Issue #48)
include(FetchContent)

# Save generic option variables so libgit2 does not clobber MXM or plugin builds.
foreach(_mxm_lg2_var BUILD_SHARED_LIBS BUILD_TESTS BUILD_CLI BUILD_EXAMPLES BUILD_FUZZERS)
	if(DEFINED ${_mxm_lg2_var})
		set(_mxm_lg2_had_${_mxm_lg2_var} ON)
		set(_mxm_lg2_prev_${_mxm_lg2_var} "${${_mxm_lg2_var}}")
	else()
		set(_mxm_lg2_had_${_mxm_lg2_var} OFF)
	endif()
endforeach()

set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
set(CMAKE_POLICY_VERSION_MINIMUM 3.10)
set(BUILD_SHARED_LIBS OFF)
set(BUILD_TESTS OFF)
set(BUILD_CLI OFF)
set(BUILD_EXAMPLES OFF)
set(BUILD_FUZZERS OFF)
set(USE_SSH OFF CACHE BOOL "" FORCE)
set(USE_HTTPS OFF CACHE BOOL "" FORCE)
set(USE_NTLMCLIENT OFF CACHE BOOL "" FORCE)
set(USE_GSSAPI OFF CACHE BOOL "" FORCE)
set(USE_ICONV OFF CACHE BOOL "" FORCE)
set(USE_HTTP_PARSER builtin CACHE STRING "" FORCE)
find_package(ZLIB QUIET)
if(TARGET ZLIB::ZLIB)
	set(USE_BUNDLED_ZLIB OFF CACHE BOOL "" FORCE)
else()
	set(USE_BUNDLED_ZLIB ON CACHE BOOL "" FORCE)
endif()
set(REGEX_BACKEND builtin CACHE STRING "" FORCE)
set(USE_SHA1 CollisionDetection CACHE STRING "" FORCE)
set(USE_SHA256 Builtin CACHE STRING "" FORCE)
set(ENABLE_WERROR OFF CACHE BOOL "" FORCE)

if(POLICY CMP0135)
	FetchContent_Declare(libgit2
		URL https://github.com/libgit2/libgit2/archive/refs/tags/v1.8.4.tar.gz
		DOWNLOAD_EXTRACT_TIMESTAMP TRUE
	)
else()
	FetchContent_Declare(libgit2
		URL https://github.com/libgit2/libgit2/archive/refs/tags/v1.8.4.tar.gz
	)
endif()
FetchContent_MakeAvailable(libgit2)

foreach(_mxm_lg2_var BUILD_SHARED_LIBS BUILD_TESTS BUILD_CLI BUILD_EXAMPLES BUILD_FUZZERS)
	if(_mxm_lg2_had_${_mxm_lg2_var})
		set(${_mxm_lg2_var} "${_mxm_lg2_prev_${_mxm_lg2_var}}")
	else()
		unset(${_mxm_lg2_var})
	endif()
endforeach()

add_library(mxm_libgit2 INTERFACE)
if(TARGET libgit2::libgit2package)
	target_link_libraries(mxm_libgit2 INTERFACE libgit2::libgit2package)
elseif(TARGET libgit2package)
	target_link_libraries(mxm_libgit2 INTERFACE libgit2package)
elseif(TARGET git2)
	target_link_libraries(mxm_libgit2 INTERFACE git2)
else()
	message(FATAL_ERROR "libgit2 FetchContent did not define an expected library target")
endif()
target_include_directories(mxm_libgit2 SYSTEM INTERFACE
	"${libgit2_SOURCE_DIR}/include"
)

if(TARGET ZLIB::ZLIB)
	target_link_libraries(mxm_libgit2 INTERFACE ZLIB::ZLIB)
else()
	target_include_directories(mxm_libgit2 SYSTEM BEFORE INTERFACE
		"${libgit2_SOURCE_DIR}/deps/zlib"
	)
endif()
