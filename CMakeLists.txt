# ***** BEGIN LICENSE BLOCK *****
# This file is part of Natron <https://natrongithub.github.io/>,
# (C) 2018-2023 The Natron developers
# (C) 2013-2018 INRIA and Alexandre Gauthier-Foichat
#
# Natron is free software: you can redistribute it and/or modify
# it under the terms of the GNU General Public License as published by
# the Free Software Foundation; either version 2 of the License, or
# (at your option) any later version.
#
# Natron is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
# GNU General Public License for more details.
#
# You should have received a copy of the GNU General Public License
# along with Natron.  If not, see <http://www.gnu.org/licenses/gpl-2.0.html>
# ***** END LICENSE BLOCK *****

cmake_minimum_required(VERSION 3.16.7)

project(Natron
    VERSION "2.6.0"
    DESCRIPTION "Open Source Compositing Software"
    HOMEPAGE_URL "https://natrongithub.github.io/"
    LANGUAGES CXX C
)

set(CMAKE_CXX_STANDARD 20)

include(GNUInstallDirs)

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")

option(NATRON_SYSTEM_LIBS "use system versions of dependencies instead of bundled ones" OFF)
option(NATRON_BUILD_TESTS "build the Natron test suite" ON)
option(NATRON_GPU "Vulkan compute backend" ON)
set(NATRON_LINK_JOBS "" CACHE STRING "Maximum concurrent link steps (Ninja only); empty leaves links unlimited")

if(NATRON_LINK_JOBS)
    set_property(GLOBAL APPEND PROPERTY JOB_POOLS natron_link=${NATRON_LINK_JOBS})
    set(CMAKE_JOB_POOL_LINK natron_link)
endif()

set(NATRON_HEAVY_COMPILE_JOBS "" CACHE STRING "Maximum concurrent compiles of the memory-hungry (over 2 GB) sources (Ninja, CMake 4.2+ only); empty leaves them unlimited")

if(NATRON_HEAVY_COMPILE_JOBS)
    set_property(GLOBAL APPEND PROPERTY JOB_POOLS natron_heavy=${NATRON_HEAVY_COMPILE_JOBS})
endif()

option(NATRON_COMPILE_MEMORY_LOCK "Make the memory-hungry compiles share two tokens through tools/ci/tu-memory-launcher.sh: a huge source takes both, a heavy one takes one" OFF)

# The launcher runs from the build directory, where ninja runs every compile, and locks only
# while this file exists, so a tree configured without the option compiles unthrottled.
set(NATRON_COMPILE_WEIGHTS_FILE "${CMAKE_BINARY_DIR}/natron-compile-weights.tsv")
if(NATRON_COMPILE_MEMORY_LOCK)
    file(WRITE "${NATRON_COMPILE_WEIGHTS_FILE}" "")
else()
    file(REMOVE "${NATRON_COMPILE_WEIGHTS_FILE}")
endif()

if(NATRON_HEAVY_COMPILE_JOBS AND CMAKE_VERSION VERSION_LESS 4.2)
    message(STATUS "NATRON_HEAVY_COMPILE_JOBS needs CMake 4.2 for per-source job pools; compiles are not limited")
endif()

function(_natron_weigh_sources out weight)
    file(GLOB sources CONFIGURE_DEPENDS ${ARGN})
    if(NATRON_HEAVY_COMPILE_JOBS AND NOT CMAKE_VERSION VERSION_LESS 4.2)
        set_property(SOURCE ${sources} PROPERTY JOB_POOL_COMPILE natron_heavy)
    endif()
    if(NATRON_COMPILE_MEMORY_LOCK)
        foreach(source IN LISTS sources)
            file(APPEND "${NATRON_COMPILE_WEIGHTS_FILE}" "${weight}\t${source}\n")
        endforeach()
    endif()
    set(${out} ${sources} PARENT_SCOPE)
endfunction()

# Each of these translation units peaks above 2 GB at RelWithDebInfo, and cold they sort next
# to each other, so an unpooled -j4 build can have four running at once.
# Source properties are per-directory: call this from the directory that creates the target.
function(natron_pool_heavy_sources)
    _natron_weigh_sources(sources 1 ${ARGN})
endfunction()

# Sources peaking above 5 GB. Two of them, or one beside a 4.5 GB heavy source, overrun a 16 GB
# runner, which the pool alone cannot prevent, so under NATRON_COMPILE_MEMORY_LOCK each runs
# with no other pooled compile. Their cc1plus memory is largely GCC's variable-location
# tracking; dropping that keeps -g line tables and types and leaves the generated code unchanged,
# so it applies to every RelWithDebInfo build and local objects stay identical to CI's.
# A source both here and in natron_pool_heavy_sources counts as huge.
function(natron_pool_huge_sources)
    _natron_weigh_sources(sources 2 ${ARGN})
    set_property(SOURCE ${sources} APPEND PROPERTY COMPILE_OPTIONS
        $<$<AND:$<CXX_COMPILER_ID:GNU>,$<CONFIG:RelWithDebInfo>>:-fno-var-tracking-assignments>)
endfunction()

if(NOT DEFINED CMAKE_BUILD_TYPE OR CMAKE_BUILD_TYPE STREQUAL "")
    set(CMAKE_BUILD_TYPE "RelWithDebInfo" CACHE STRING "Choose the type of build." FORCE)
    message(STATUS "Setting build type to '${CMAKE_BUILD_TYPE}' as none was specified.")
endif()

option(NATRON_LINK_LOW_MEMORY "Debug and RelWithDebInfo builds: split DWARF into .dwo files and link with mold or lld, so the Tests link fits a 16 GB runner" ON)
if(NATRON_LINK_LOW_MEMORY AND CMAKE_BUILD_TYPE MATCHES "^(debug|Debug|DEBUG|relwithdebinfo|RelWithDebInfo|RELWITHDEBINFO)$")
    include(CheckCXXCompilerFlag)
    include(CheckLinkerFlag)

    # With -g the linker copies every object's DWARF into the output, which put the
    # Tests link at ~14 GB peak; -gsplit-dwarf leaves only skeleton units in the objects.
    set(_natron_lowmem_compile_flags -gsplit-dwarf)
    # -fuse-ld resolves ld.mold / ld.lld through the compiler driver's own search, so the
    # check_linker_flag result alone says whether that exact linker will be used.
    set(_natron_lowmem_linker "")
    check_linker_flag(CXX "-fuse-ld=mold" NATRON_HAVE_FUSE_LD_MOLD)
    if(NATRON_HAVE_FUSE_LD_MOLD)
        set(_natron_lowmem_linker mold)
    else()
        check_linker_flag(CXX "-fuse-ld=lld" NATRON_HAVE_FUSE_LD_LLD)
        if(NATRON_HAVE_FUSE_LD_LLD)
            set(_natron_lowmem_linker lld)
        endif()
    endif()
    if(_natron_lowmem_linker)
        # --gdb-index builds its symbol table from the gnu pubnames sections; without them the
        # index is incomplete and gdb, trusting it, fails name lookups such as `info line main`.
        list(APPEND _natron_lowmem_compile_flags -ggnu-pubnames)
        set(_natron_lowmem_link_flags -fuse-ld=${_natron_lowmem_linker} -Wl,--gdb-index)
    else()
        set(_natron_lowmem_linker "GNU ld")
        set(_natron_lowmem_link_flags -Wl,--no-keep-memory)
    endif()
    set(NATRON_LINK_LOW_MEMORY_LINKER "${_natron_lowmem_linker}" CACHE INTERNAL "Linker chosen for the low-memory link")
    string(MAKE_C_IDENTIFIER "${_natron_lowmem_linker}" _natron_linker_id)

    # zstd-compressed sections are read by gdb 13 and later and by elfutils 0.189 and later.
    # gdb is the backtrace fallback when eu-stack fails, so zstd needs both tools to be known
    # to support it; an absent or unrecognisable tool keeps zlib.
    set(_natron_lowmem_gz "")
    set(_natron_gdb_zstd OFF)
    find_program(NATRON_GDB gdb)
    find_program(NATRON_EU_STACK eu-stack)
    if(NATRON_GDB AND NATRON_EU_STACK)
        execute_process(COMMAND "${NATRON_GDB}" --configuration OUTPUT_VARIABLE _natron_gdb_config ERROR_QUIET)
        execute_process(COMMAND "${NATRON_EU_STACK}" --version OUTPUT_VARIABLE _natron_eu_version ERROR_QUIET)
        if(_natron_gdb_config MATCHES "--with-zstd" AND _natron_eu_version MATCHES "elfutils\\) ([0-9]+)\\.([0-9]+)")
            set(_natron_eu_major "${CMAKE_MATCH_1}")
            set(_natron_eu_minor "${CMAKE_MATCH_2}")
            if(_natron_eu_major GREATER 0 OR _natron_eu_minor GREATER_EQUAL 189)
                set(_natron_gdb_zstd ON)
            endif()
        endif()
    endif()
    set(_natron_saved_link_options ${CMAKE_REQUIRED_LINK_OPTIONS})
    set(CMAKE_REQUIRED_LINK_OPTIONS ${_natron_lowmem_link_flags})
    if(_natron_gdb_zstd)
        check_cxx_compiler_flag("-gz=zstd" NATRON_HAVE_GZ_ZSTD_COMPILE_${_natron_linker_id})
        check_linker_flag(CXX "-gz=zstd" NATRON_HAVE_GZ_ZSTD_LINK_${_natron_linker_id})
        if(NATRON_HAVE_GZ_ZSTD_COMPILE_${_natron_linker_id} AND NATRON_HAVE_GZ_ZSTD_LINK_${_natron_linker_id})
            set(_natron_lowmem_gz -gz=zstd)
        endif()
    endif()
    if(NOT _natron_lowmem_gz)
        check_cxx_compiler_flag("-gz" NATRON_HAVE_GZ_COMPILE_${_natron_linker_id})
        check_linker_flag(CXX "-gz" NATRON_HAVE_GZ_LINK_${_natron_linker_id})
        if(NATRON_HAVE_GZ_COMPILE_${_natron_linker_id} AND NATRON_HAVE_GZ_LINK_${_natron_linker_id})
            set(_natron_lowmem_gz -gz)
        endif()
    endif()
    set(CMAKE_REQUIRED_LINK_OPTIONS ${_natron_saved_link_options})
    if(_natron_lowmem_gz)
        list(APPEND _natron_lowmem_compile_flags ${_natron_lowmem_gz})
        list(APPEND _natron_lowmem_link_flags ${_natron_lowmem_gz})
    endif()

    add_compile_options("$<$<AND:$<OR:$<CONFIG:Debug>,$<CONFIG:RelWithDebInfo>>,$<COMPILE_LANGUAGE:C,CXX>>:${_natron_lowmem_compile_flags}>")
    add_link_options("$<$<OR:$<CONFIG:Debug>,$<CONFIG:RelWithDebInfo>>:${_natron_lowmem_link_flags}>")
    string(REPLACE ";" " " _natron_lowmem_compile_text "${_natron_lowmem_compile_flags}")
    string(REPLACE ";" " " _natron_lowmem_link_text "${_natron_lowmem_link_flags}")
    message(STATUS "Low-memory link: ${_natron_lowmem_linker}; compile ${_natron_lowmem_compile_text}; link ${_natron_lowmem_link_text}")
endif()

if(NATRON_GPU)
    find_package(Vulkan)
    if(NOT Vulkan_FOUND)
        message(STATUS "Vulkan not found: building without the GPU backend (NATRON_GPU=OFF)")
        set(NATRON_GPU OFF)
    endif()
endif()

set(IS_DEBUG_BUILD OFF)
if(CMAKE_BUILD_TYPE MATCHES "^(debug|Debug|DEBUG)$")
    set(IS_DEBUG_BUILD ON)
    add_definitions(-DDEBUG)

    if(WIN32)
        # Debug builds need minimal optimizations to avoid excessive link times and link errors related to Eigen.
        add_compile_options(-O)
    endif()
else()
    add_definitions(-DQT_NO_DEBUG_OUTPUT)
endif()

find_package(Boost COMPONENTS headers serialization CONFIG)
# yaml-cpp and zlib are consumed PRIVATE by the static NatronSerialization, but
# a static library's private link dependencies still reach every executable
# that links it, so the imported targets must be visible from the top level.
# The ASWF image ships yaml-cpp 0.9 with a CMake config, which satisfies 0.8.
find_package(yaml-cpp 0.8 CONFIG REQUIRED)
find_package(ZLIB REQUIRED)
if(WIN32)
    # Prevent looking in the registry so that the MinGW python can be found.
    set(Python3_FIND_REGISTRY NEVER)
endif()
find_package(Python3 COMPONENTS Interpreter Development)
# OpenUSD, for the scene data kind; checked against the Python just found.
include(NatronUsd)

# For every executable that embeds the interpreter. libshiboken exports its own PyStaticMethod_New,
# a shim that only works once the interpreter is running; when libshiboken precedes libpython in the
# executable's DT_NEEDED order, the shim interposes CPython's own during Py_Initialize() and the
# interpreter segfaults building its builtin types. The executable listing Python3::Python does not
# fix that order: CMake emits a shared library once, after the last target linking it, and OpenUSD's
# targets link Python3::Python after libshiboken. So libpython is named ahead of everything.
function(natron_link_embedded_python target)
    target_link_options(${target} BEFORE PRIVATE
        "LINKER:--push-state,--no-as-needed"
        "$<TARGET_LINKER_FILE:Python3::Python>"
        "LINKER:--pop-state")
endfunction()

if(IS_DEBUG_BUILD AND WIN32)
    # Explicitly setting SHIBOKEN_PYTHON_LIBRARIES variable to avoid PYTHON_DEBUG_LIBRARY-NOTFOUND
    # link errors on Windows debug builds.
    set(SHIBOKEN_PYTHON_LIBRARIES ${Python3_LIBRARIES})
endif()

set(QT_COMPONENTS Core Gui Network Widgets Concurrent)
list(APPEND QT_COMPONENTS OpenGLWidgets Svg)
find_package(Qt6 6.8 CONFIG REQUIRED COMPONENTS ${QT_COMPONENTS})
find_package(Shiboken6 6.8 CONFIG REQUIRED COMPONENTS libshiboken6)
find_package(Shiboken6Tools 6.8 CONFIG REQUIRED COMPONENTS shiboken6)
find_package(PySide6 6.8 CONFIG REQUIRED COMPONENTS pyside6)
set(QT_VERSION_MAJOR 6)
set(PYSIDE_VERSION_MAJOR 6)

# The ASWF image's HarfBuzz config exports harfbuzz::harfbuzz but no package
# version file, so requesting a version rejects an otherwise usable config.
# Found here (rather than in Engine/CMakeLists.txt, where it is consumed) so
# the imported target is visible in every directory that links NatronEngine:
# find_package() imported targets are scoped to the directory that finds
# them (and its subdirectories), and Renderer/Gui/Tests/App are siblings of
# Engine, not descendants of it.
find_package(harfbuzz CONFIG REQUIRED)

# rawspeed is built and installed by tools/ci/local/fetch-assets.sh, which writes the package
# config found here. Found at the top level for the same reason as harfbuzz: NatronEngine links it
# statically, so every executable linking NatronEngine links it too.
set(NATRON_RAWSPEED_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/build/assets/rawspeed" CACHE PATH "The rawspeed install fetch-assets.sh produces")
if(NOT EXISTS "${NATRON_RAWSPEED_ROOT}/lib/cmake/rawspeed/rawspeedConfig.cmake")
    message(FATAL_ERROR "rawspeed is not installed at ${NATRON_RAWSPEED_ROOT}. Run tools/ci/local/fetch-assets.sh first.")
endif()
find_package(rawspeed CONFIG REQUIRED PATHS "${NATRON_RAWSPEED_ROOT}" NO_DEFAULT_PATH)
# fetch-assets.sh rewrites the config when the pin moves; rawspeed_REF must follow it.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${NATRON_RAWSPEED_ROOT}/lib/cmake/rawspeed/rawspeedConfig.cmake")

# lensfun is built and installed by tools/ci/local/fetch-assets.sh the same way, and found here for
# the same reason.
set(NATRON_LENSFUN_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/build/assets/lensfun" CACHE PATH "The lensfun install fetch-assets.sh produces")
if(NOT EXISTS "${NATRON_LENSFUN_ROOT}/lib/cmake/lensfun/lensfunConfig.cmake")
    message(FATAL_ERROR "lensfun is not installed at ${NATRON_LENSFUN_ROOT}. Run tools/ci/local/fetch-assets.sh first.")
endif()
find_package(lensfun CONFIG REQUIRED PATHS "${NATRON_LENSFUN_ROOT}" NO_DEFAULT_PATH)

# exiv2 is built and installed by tools/ci/local/fetch-assets.sh the same way, and found here for
# the same reason. Its package config finds expat and zlib from the image.
set(NATRON_EXIV2_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/build/assets/exiv2" CACHE PATH "The exiv2 install fetch-assets.sh produces")
if(NOT EXISTS "${NATRON_EXIV2_ROOT}/lib/cmake/exiv2/exiv2Config.cmake")
    message(FATAL_ERROR "exiv2 is not installed at ${NATRON_EXIV2_ROOT}. Run tools/ci/local/fetch-assets.sh first.")
endif()
find_package(exiv2 CONFIG REQUIRED PATHS "${NATRON_EXIV2_ROOT}" NO_DEFAULT_PATH)

# The photo catalog is a SQLite database; the system library is shared and stage-bundle.sh ships it.
find_package(SQLite3 REQUIRED)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${NATRON_LENSFUN_ROOT}/lib/cmake/lensfun/lensfunConfig.cmake")

# glslang and ncnn are built static by tools/ci/local/fetch-assets.sh, and ncnn is built against
# that glslang, so the process holds exactly one. ncnn's config file needs the Threads target
# defined before it is read.
set(NATRON_GLSLANG_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/build/assets/glslang" CACHE PATH "The glslang install fetch-assets.sh produces")
if(NOT EXISTS "${NATRON_GLSLANG_ROOT}/lib/cmake/glslang/glslang-config.cmake")
    message(FATAL_ERROR "glslang is not installed at ${NATRON_GLSLANG_ROOT}. Run tools/ci/local/fetch-assets.sh first.")
endif()
find_package(glslang 16.6.0 EXACT CONFIG REQUIRED PATHS "${NATRON_GLSLANG_ROOT}/lib/cmake/glslang" NO_DEFAULT_PATH)
find_package(Threads REQUIRED)
set(NATRON_NCNN_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/build/assets/ncnn" CACHE PATH "The ncnn install fetch-assets.sh produces")
if(NOT EXISTS "${NATRON_NCNN_ROOT}/lib/cmake/ncnn/ncnnConfig.cmake")
    message(FATAL_ERROR "ncnn is not installed at ${NATRON_NCNN_ROOT}. Run tools/ci/local/fetch-assets.sh first.")
endif()
find_package(ncnn CONFIG REQUIRED PATHS "${NATRON_NCNN_ROOT}/lib/cmake/ncnn" NO_DEFAULT_PATH)

# OpenVINO is shared and built against the image's oneTBB (fetch-assets.sh), so the config must
# resolve the same TBB rather than hunt for another.
set(NATRON_OPENVINO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/build/assets/openvino" CACHE PATH "The OpenVINO install fetch-assets.sh produces")
if(NOT EXISTS "${NATRON_OPENVINO_ROOT}/runtime/cmake/OpenVINOConfig.cmake")
    message(FATAL_ERROR "OpenVINO is not installed at ${NATRON_OPENVINO_ROOT}. Run tools/ci/local/fetch-assets.sh first.")
endif()
if(NOT TBB_DIR)
    foreach(tbb_candidate /usr/local/lib64/cmake/TBB /usr/local/lib/cmake/TBB)
        if(EXISTS "${tbb_candidate}/TBBConfig.cmake")
            set(TBB_DIR "${tbb_candidate}" CACHE PATH "oneTBB package the OpenVINO build used")
            break()
        endif()
    endforeach()
endif()
if(TBB_DIR AND EXISTS "${TBB_DIR}/TBBConfigVersion.cmake" AND EXISTS "${NATRON_OPENVINO_ROOT}/.natron-openvino-pin")
    file(READ "${NATRON_OPENVINO_ROOT}/.natron-openvino-pin" openvino_pin)
    string(REGEX MATCH "tbb=([^ \n]+)" openvino_pin_tbb "${openvino_pin}")
    set(openvino_tbb_version "${CMAKE_MATCH_1}")
    file(STRINGS "${TBB_DIR}/TBBConfigVersion.cmake" tbb_version_line REGEX "^set\\(PACKAGE_VERSION \"")
    string(REGEX MATCH "\"([^\"]*)\"" tbb_version_match "${tbb_version_line}")
    set(tbb_found_version "${CMAKE_MATCH_1}")
    if(openvino_tbb_version AND NOT tbb_found_version STREQUAL openvino_tbb_version)
        message(FATAL_ERROR "OpenVINO at ${NATRON_OPENVINO_ROOT} was built against oneTBB ${openvino_tbb_version}, but TBB_DIR ${TBB_DIR} is oneTBB ${tbb_found_version}. Point TBB_DIR at the oneTBB OpenVINO was built with, or rebuild it with tools/ci/local/fetch-assets.sh.")
    endif()
endif()
find_package(OpenVINO CONFIG REQUIRED COMPONENTS Runtime ONNX PATHS "${NATRON_OPENVINO_ROOT}/runtime/cmake" NO_DEFAULT_PATH)

get_target_property(PYSIDE_INCLUDE_DIRS PySide6::pyside6 INTERFACE_INCLUDE_DIRECTORIES)
set(QTCORE_INCLUDE_DIRS ${Qt6Core_INCLUDE_DIRS})
set(QTGUI_INCLUDE_DIRS ${Qt6Gui_INCLUDE_DIRS})
set(QTWIDGETS_INCLUDE_DIRS ${Qt6Widgets_INCLUDE_DIRS})

set(SHIBOKEN_EXE Shiboken6::shiboken6)
set(SHIBOKEN_LIB Shiboken6::libshiboken)
set(PYSIDE_LIB PySide6::pyside6)

if(IS_DEBUG_BUILD)
    # The installed Shiboken6 package exports NDEBUG as an interface definition, which would
    # silence assert() in every target linking it.
    get_property(SHIBOKEN_DEFS TARGET ${SHIBOKEN_LIB} PROPERTY INTERFACE_COMPILE_DEFINITIONS)
    list(REMOVE_ITEM SHIBOKEN_DEFS NDEBUG)
    set_property(TARGET ${SHIBOKEN_LIB} PROPERTY INTERFACE_COMPILE_DEFINITIONS "${SHIBOKEN_DEFS}")
endif()

#Since in Natron and OpenFX all strings are supposed UTF-8 and that the constructor
#for QString(const char*) assumes ASCII strings, we may run into troubles
add_compile_definitions(QT_NO_CAST_FROM_ASCII)

if (MSVC)
    # Allow __cplusplus to properly reflect the c++ standard version.
    add_compile_options(/Zc:__cplusplus)
    add_compile_definitions(__STDC_LIMIT_MACROS WIN32_LEAN_AND_MEAN _USE_MATH_DEFINES)
else()
    SET(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -Wmissing-prototypes" )
    add_compile_options(-Wall -Wextra -Wmissing-declarations -Wno-multichar -Winit-self -Wno-long-long
                        -Wvla -Wdate-time -Wno-format-overflow -Wno-deprecated-copy)
    if (CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
        add_compile_options(-Wshift-overflow=2 -Wduplicated-cond -Wno-stringop-overflow)
    endif()
endif()

if(NATRON_SYSTEM_LIBS)
    find_package(glog)
    find_package(Ceres)
endif()

if(UNIX AND NOT APPLE)
    find_package(X11 REQUIRED)
elseif(APPLE)
    enable_language(OBJCXX)
elseif(WIN32)
    enable_language(RC)
    add_compile_definitions(WINDOWS WIN32 _UNICODE UNICODE NOMINMAX QHTTP_SERVER_STATIC)
    add_compile_definitions(COMPILED_FROM_DSP XML_STATIC) # for expat
    if (NOT MSVC)
        add_compile_options(-municode)
        if (CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
            add_compile_options(-mwindows -mthreads)
        endif()
        add_link_options(-mwindows -municode)
        set(CMAKE_RC_COMPILER_INIT windres)
        set(CMAKE_RC_COMPILE_OBJECT
            "<CMAKE_RC_COMPILER> <FLAGS> -O coff <DEFINES> -i <SOURCE> -o <OBJECT>")
    endif()
endif()

set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)

enable_testing()

add_subdirectory(libs)

add_subdirectory(HostSupport)

add_subdirectory(Serialization)

add_subdirectory(MergeTool)

add_subdirectory(Engine)

add_subdirectory(PythonBin)

add_subdirectory(Renderer)

add_subdirectory(Gui)

if(NATRON_BUILD_TESTS)
    add_subdirectory(Tests)
endif()

add_subdirectory(App)

include(cmake/NatronBundleAssets.cmake)
