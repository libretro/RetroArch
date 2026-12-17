cmake_minimum_required(VERSION 3.0.2...3.16.3)

option(BUILD_SHARED_LIBS "Create a shared library instead of a static library." ON)

project(overlay_editor_libretro LANGUAGES C)

find_package(ZLIB REQUIRED)
set(LIBRETRO_COMMON_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../libretro-common")

# Sources.
add_library(overlay_editor_libretro
	"libretro.c"
	"overlay.c"
	"text.c"
	"${LIBRETRO_COMMON_DIR}/formats/png/rpng.c"
	"${LIBRETRO_COMMON_DIR}/streams/trans_stream.c"
	"${LIBRETRO_COMMON_DIR}/streams/trans_stream_zlib.c"
	"${LIBRETRO_COMMON_DIR}/streams/trans_stream_pipe.c"
	"${LIBRETRO_COMMON_DIR}/streams/trans_stream_deflate.c"
	"${LIBRETRO_COMMON_DIR}/encodings/encoding_deflate.c"
	"${LIBRETRO_COMMON_DIR}/encodings/encoding_crc32.c"
	"${LIBRETRO_COMMON_DIR}/compat/compat_strl.c"
	"${LIBRETRO_COMMON_DIR}/features/features_cpu.c"
	"${LIBRETRO_COMMON_DIR}/time/rtime.c"
)
target_include_directories(overlay_editor_libretro PRIVATE ${ZLIB_INCLUDE_DIRS})
target_link_libraries(overlay_editor_libretro PRIVATE ${ZLIB_LIBRARIES})
if(NOT MSVC)
	target_link_libraries(overlay_editor_libretro PRIVATE m)
endif()

############################################
# Standard libretro core boilerplate code. #
############################################

# Avoid some relocation-related linker errors when building a shared library that depends on static libraries.
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

# Include libretro-common, so that 'libretro.h' can be found.
target_include_directories(overlay_editor_libretro PRIVATE "${LIBRETRO_COMMON_DIR}/include")

# Provide an 'stdint.h' for older versions of MSVC.
if(MSVC AND MSVC_VERSION LESS 1600)
	target_include_directories(overlay_editor_libretro PRIVATE "${LIBRETRO_COMMON_DIR}/include/compat/msvc")
endif()

# Give the code a way of determining that it is targeting libretro.
target_compile_definitions(overlay_editor_libretro PRIVATE __LIBRETRO__ HAVE_ZLIB)

# Allow only the libretro API functions to be exported.
set_target_properties(overlay_editor_libretro PROPERTIES C_VISIBILITY_PRESET hidden CXX_VISIBILITY_PRESET hidden VISIBILITY_INLINES_HIDDEN ON)

# Adjust the library's filename. This is relied upon by libretro's CI infrastructure.

# Remove the 'lib' prefix.
set_target_properties(overlay_editor_libretro PROPERTIES PREFIX "")

# Append the given suffix.
set_target_properties(overlay_editor_libretro PROPERTIES OUTPUT_NAME "overlay-editor_libretro${LIBRETRO_SUFFIX}")

# Emscripten builds are expected to use the '.bc' file extension instead of '.a'.
if(LIBRETRO_STATIC AND EMSCRIPTEN)
	set_target_properties(overlay_editor_libretro PROPERTIES SUFFIX ".bc")
endif()

# Obtain the Git revision so that it can be displayed in the core's version string.
find_package(Git)
if(GIT_FOUND)
	execute_process(
		COMMAND ${GIT_EXECUTABLE} rev-parse --short HEAD
		OUTPUT_VARIABLE GIT_VERSION
		OUTPUT_STRIP_TRAILING_WHITESPACE
	)
	if(GIT_VERSION)
		target_compile_definitions(overlay_editor_libretro PRIVATE GIT_VERSION=" ${GIT_VERSION}")
	endif()
endif()
