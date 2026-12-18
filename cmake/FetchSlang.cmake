# Resolves the Slang compiler and prelude headers into SLANG_ROOT,
# SLANG_COMPILER and SLANG_INCLUDE_DIR. Only slangc and the headers are used;
# libslang is never linked into a Natron binary.

set(NATRON_SLANG_VERSION "2026.19")
set(NATRON_SLANG_SHA256
    "bd6cfc47b7353b2cffa36a866b1584749f76f4b2dbebf6dda26bc3fb40dc3c0e")
set(NATRON_SLANG_URL
    "https://github.com/shader-slang/slang/releases/download/v${NATRON_SLANG_VERSION}/slang-${NATRON_SLANG_VERSION}-linux-x86_64.tar.gz")
set(NATRON_SLANG_MIRROR_URL
    "https://github.com/charlesangus/natron-deps/releases/download/slang-${NATRON_SLANG_VERSION}/slang-${NATRON_SLANG_VERSION}-linux-x86_64.tar.gz")

function(_natron_slang_use_slang_root root)
  find_program(_slangc slangc PATHS "${root}/bin" NO_DEFAULT_PATH)
  find_path(_slang_inc slang-cpp-prelude.h PATHS "${root}/include" NO_DEFAULT_PATH)
  if(NOT _slangc OR NOT _slang_inc)
    message(FATAL_ERROR "SLANG_ROOT '${root}' lacks bin/slangc or include/slang-cpp-prelude.h")
  endif()
  set(SLANG_ROOT "${root}" PARENT_SCOPE)
  set(SLANG_COMPILER "${_slangc}" PARENT_SCOPE)
  set(SLANG_INCLUDE_DIR "${_slang_inc}" PARENT_SCOPE)
endfunction()

if(NOT SLANG_ROOT AND DEFINED ENV{SLANG_ROOT})
  set(SLANG_ROOT "$ENV{SLANG_ROOT}")
endif()

if(SLANG_ROOT)
  _natron_slang_use_slang_root("${SLANG_ROOT}")
else()
  if(DEFINED ENV{NATRON_DEPS_CACHE} AND NOT "$ENV{NATRON_DEPS_CACHE}" STREQUAL "")
    set(_cache "$ENV{NATRON_DEPS_CACHE}")
  else()
    # Generated targets bake this absolute path, and containers sharing one
    # build dir have different HOMEs, so the default lives in the repo.
    get_filename_component(_cache "${CMAKE_CURRENT_LIST_DIR}/../.natron-deps" ABSOLUTE)
  endif()
  set(_root "${_cache}/slang-${NATRON_SLANG_VERSION}")

  if(NOT EXISTS "${_root}/bin/slangc")
    set(_tarball "${_cache}/slang-${NATRON_SLANG_VERSION}-linux-x86_64.tar.gz")
    message(STATUS "Downloading Slang ${NATRON_SLANG_VERSION} to ${_cache}")
    file(MAKE_DIRECTORY "${_cache}")
    set(_urls "${NATRON_SLANG_MIRROR_URL}")
    if("$ENV{NATRON_DEPS_MIRROR_ONLY}" MATCHES "^(|0|OFF|NO|FALSE|N)$")
      list(APPEND _urls "${NATRON_SLANG_URL}")
    endif()
    set(_attempts "")
    set(_downloaded FALSE)
    foreach(_url IN LISTS _urls)
      # EXPECTED_HASH would abort on a mirror miss instead of falling through,
      # so the hash is checked by hand.
      file(DOWNLOAD "${_url}" "${_tarball}" STATUS _status SHOW_PROGRESS)
      list(GET _status 0 _code)
      if(_code EQUAL 0)
        file(SHA256 "${_tarball}" _actual)
        if(_actual STREQUAL NATRON_SLANG_SHA256)
          set(_downloaded TRUE)
          break()
        endif()
        set(_status "sha256 ${_actual} does not match ${NATRON_SLANG_SHA256}")
      endif()
      file(REMOVE "${_tarball}")
      string(APPEND _attempts "\n  ${_url}: ${_status}")
    endforeach()
    if(NOT _downloaded)
      message(FATAL_ERROR "Could not download Slang ${NATRON_SLANG_VERSION}:${_attempts}")
    endif()
    # Extract beside the final directory and rename so an interrupted
    # extraction is never mistaken for a complete install.
    set(_stage "${_root}.partial")
    file(REMOVE_RECURSE "${_stage}")
    file(MAKE_DIRECTORY "${_stage}")
    file(ARCHIVE_EXTRACT INPUT "${_tarball}" DESTINATION "${_stage}")
    file(REMOVE_RECURSE "${_root}")
    file(RENAME "${_stage}" "${_root}")
  endif()
  _natron_slang_use_slang_root("${_root}")
endif()

message(STATUS "Slang: ${SLANG_COMPILER} (headers ${SLANG_INCLUDE_DIR})")
