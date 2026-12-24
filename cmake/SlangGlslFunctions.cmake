# slang_add_glsl_functions(<target> <file.slang> ENTRY <name> SINK <buffer> FUNCTION <slang name>...
#                          NAME <glsl name>... [RESULT <glsl type>...]
#                          [SOURCE <buffer> SLOT <static uint>] [FLAGS <flag>...])
#
# Compiles a Slang module to GLSL and keeps only its functions and structs, for a runtime GLSL
# generator to paste into its own shaders: <target>_glsl.h defines
# `inline constexpr const char <target>_glsl[]`. The entry point exists only to make slangc emit
# the functions: it must call each FUNCTION with arguments read from the storage buffer SINK and
# write the results back there; the entry, SINK and the shader header are cut away. Each FUNCTION,
# which must return the RESULT at its position, float when RESULT is not given, is renamed the NAME
# at its position, so callers do not depend on slangc's name mangling.
#
# SOURCE is a StructuredBuffer<float> the functions read, which the pasting shader provides in the
# buffer's place: every read becomes `kImageWord(index)`, declared at the top for that shader to
# define. A GLSL function cannot be passed a buffer, so one that reads several selects among them by
# the global `kImageSlot`, which is the module's static SLOT renamed: the functions set it before
# they read, and the entry must write it to SINK or slangc drops it as unused.
#
# slangc's GLSL keeps `precise` only where the source wrote it, whatever -fp-mode says, so every
# float or struct local, struct member and function result is made precise: glslang then marks the
# arithmetic NoContraction, as -fp-mode precise does in SPIR-V, and a driver cannot fuse a
# multiply-add the C++ mirror rounds twice.

if(CMAKE_SCRIPT_MODE_FILE)
  # Script mode: `cmake -DGLSL_IN=.. -DOUT=.. -DSYMBOL=.. -DSINK=.. -DFUNCTION=.. -DNAME=..
  # [-DRESULT=..] [-DSOURCE=.. -DSLOT=..] -P <this>`, FUNCTION, NAME and RESULT comma-separated.
  string(REPLACE "," ";" _functions "${FUNCTION}")
  string(REPLACE "," ";" _names "${NAME}")
  string(REPLACE "," ";" _results "${RESULT}")
  list(LENGTH _functions _count)
  list(LENGTH _names _nameCount)
  if(NOT _count EQUAL _nameCount)
    message(FATAL_ERROR "${GLSL_IN}: ${_count} functions to rename but ${_nameCount} names")
  endif()
  if(NOT _results)
    foreach(_name ${_names})
      list(APPEND _results float)
    endforeach()
  endif()
  list(LENGTH _results _resultCount)
  if(NOT _count EQUAL _resultCount)
    message(FATAL_ERROR "${GLSL_IN}: ${_count} functions but ${_resultCount} results")
  endif()
  file(READ "${GLSL_IN}" _glsl)
  string(FIND "${_glsl}" "layout(local_size_x" _end)
  if(_end EQUAL -1)
    message(FATAL_ERROR "${GLSL_IN}: no compute entry point to cut away")
  endif()
  string(SUBSTRING "${_glsl}" 0 ${_end} _glsl)
  string(REGEX REPLACE "^#version [0-9]+\n" "" _glsl "${_glsl}")
  string(REPLACE "layout(row_major) uniform;\n" "" _glsl "${_glsl}")
  string(REPLACE "layout(row_major) buffer;\n" "" _glsl "${_glsl}")
  string(REGEX REPLACE "layout\\(std430, binding = 0\\) buffer [A-Za-z0-9_]+ {\n[^}]*} ${SINK}_0;\n" "" _glsl "${_glsl}")
  # Loop hints, which change no result, need an extension the pasting shader would have to enable.
  string(REPLACE "#extension GL_EXT_control_flow_attributes : require\n" "" _glsl "${_glsl}")
  string(REPLACE "[[dont_unroll]]\n" "" _glsl "${_glsl}")
  set(_leftovers "#" "layout(" "${SINK}" ${_names})
  if(SOURCE)
    set(_buffer "layout\\(std430, binding = [0-9]+\\) readonly buffer [A-Za-z0-9_]+ {\n    float _data\\[\\];\n} ${SOURCE}_0;\n")
    if(NOT _glsl MATCHES "${_buffer}")
      message(FATAL_ERROR "${GLSL_IN}: no read-only float buffer ${SOURCE}_0; the post-processing no longer fits slangc's output")
    endif()
    string(REGEX REPLACE "${_buffer}" "" _glsl "${_glsl}")
    # An index holding brackets of its own is not matched, and fails below as a leftover.
    set(_read "${SOURCE}_0\\._data\\[([^][]+)\\]")
    if(NOT _glsl MATCHES "${_read}")
      message(FATAL_ERROR "${GLSL_IN}: no read of ${SOURCE}_0; the post-processing no longer fits slangc's output")
    endif()
    string(REGEX REPLACE "${_read}" "kImageWord(\\1)" _glsl "${_glsl}")
    if(NOT _glsl MATCHES "(^|\n)uint ${SLOT}_0;\n")
      message(FATAL_ERROR "${GLSL_IN}: no global uint ${SLOT}_0; the entry must write it to ${SINK}")
    endif()
    string(REGEX REPLACE "([^A-Za-z0-9_])${SLOT}_0([^A-Za-z0-9_])" "\\1kImageSlot\\2" _glsl "${_glsl}")
    list(APPEND _leftovers "${SOURCE}" "${SLOT}")
  endif()
  # Not an item of the list below, which an unbalanced bracket would keep CMake from splitting.
  string(FIND "${_glsl}" "[[" _at)
  if(NOT _at EQUAL -1)
    message(FATAL_ERROR "${GLSL_IN}: an attribute is left in the functions; the post-processing no longer fits slangc's output")
  endif()
  foreach(_left IN LISTS _leftovers)
    string(FIND "${_glsl}" "${_left}" _at)
    if(NOT _at EQUAL -1)
      message(FATAL_ERROR "${GLSL_IN}: '${_left}' is left in the functions; the post-processing no longer fits slangc's output")
    endif()
  endforeach()

  set(_glsl "\n${_glsl}")
  math(EXPR _last "${_count} - 1")
  foreach(_i RANGE ${_last})
    list(GET _functions ${_i} _function)
    list(GET _names ${_i} _name)
    list(GET _results ${_i} _result)
    string(REGEX REPLACE "([^A-Za-z0-9_])${_function}_0\\(" "\\1${_name}(" _glsl "${_glsl}")
    if(NOT _glsl MATCHES "\n${_result} ${_name}\\(")
      message(FATAL_ERROR "${GLSL_IN}: no ${_result} ${_function}_0() to rename ${_name}")
    endif()
  endforeach()
  string(REGEX REPLACE "\n([ ]+)(float|vec[234]|[A-Z][A-Za-z0-9]*_[0-9]+)[ ]+([A-Za-z_][A-Za-z0-9_]*)( =|;|\\[)"
         "\n\\1precise \\2 \\3\\4" _glsl "${_glsl}")
  string(REGEX REPLACE "\n(float|vec[234]|[A-Z][A-Za-z0-9]*_[0-9]+)[ ]+([A-Za-z_][A-Za-z0-9_]*)\\("
         "\nprecise \\1 \\2(" _glsl "${_glsl}")
  if(SOURCE)
    set(_glsl "\nfloat kImageWord(uint index);\n${_glsl}")
  endif()

  file(WRITE "${OUT}"
"#pragma once

inline constexpr const char ${SYMBOL}_glsl[] = R\"glsl(${_glsl})glsl\";
")
  return()
endif()

set(_SLANG_GLSL_FUNCTIONS_SELF "${CMAKE_CURRENT_LIST_FILE}")

function(slang_add_glsl_functions target source)
  cmake_parse_arguments(ARG "" "ENTRY;SINK;SOURCE;SLOT" "FUNCTION;NAME;RESULT;FLAGS" ${ARGN})
  foreach(_required ENTRY SINK FUNCTION NAME)
    if(NOT ARG_${_required})
      message(FATAL_ERROR "slang_add_glsl_functions(${target}): ${_required} is required")
    endif()
  endforeach()
  list(LENGTH ARG_FUNCTION _functionCount)
  list(LENGTH ARG_NAME _nameCount)
  if(NOT _functionCount EQUAL _nameCount)
    message(FATAL_ERROR "slang_add_glsl_functions(${target}): FUNCTION and NAME differ in length")
  endif()
  if((ARG_SOURCE AND NOT ARG_SLOT) OR (ARG_SLOT AND NOT ARG_SOURCE))
    message(FATAL_ERROR "slang_add_glsl_functions(${target}): SOURCE and SLOT go together")
  endif()
  string(REPLACE ";" "," _functions "${ARG_FUNCTION}")
  string(REPLACE ";" "," _names "${ARG_NAME}")
  string(REPLACE ";" "," _results "${ARG_RESULT}")
  get_filename_component(_src "${source}" ABSOLUTE)
  get_filename_component(_srcdir "${_src}" DIRECTORY)
  file(GLOB _modules CONFIGURE_DEPENDS "${_srcdir}/*.slang")
  set(_gen "${CMAKE_CURRENT_BINARY_DIR}/gen/${target}")
  set(_comp "${_gen}/${target}.comp")
  set(_hdr "${_gen}/${target}_glsl.h")
  add_custom_command(
    OUTPUT "${_hdr}"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${_gen}"
    COMMAND "${SLANG_COMPILER}" "${_src}" -entry ${ARG_ENTRY} -stage compute
            -target glsl -line-directive-mode none ${ARG_FLAGS} -o "${_comp}"
    COMMAND ${CMAKE_COMMAND} -DGLSL_IN=${_comp} -DOUT=${_hdr} -DSYMBOL=${target} -DSINK=${ARG_SINK}
            -DFUNCTION=${_functions} -DNAME=${_names} -DRESULT=${_results}
            -DSOURCE=${ARG_SOURCE} -DSLOT=${ARG_SLOT}
            -P "${_SLANG_GLSL_FUNCTIONS_SELF}"
    DEPENDS "${_src}" ${_modules} "${_SLANG_GLSL_FUNCTIONS_SELF}"
    VERBATIM)
  add_custom_target(${target}_gen DEPENDS "${_hdr}")
  add_library(${target} INTERFACE)
  add_dependencies(${target} ${target}_gen)
  target_include_directories(${target} INTERFACE "${_gen}")
  set_property(GLOBAL APPEND PROPERTY SLANG_GLSL_FUNCTION_LIBRARIES "${target}")
endfunction()
