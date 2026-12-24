# Finds Little CMS 2 and defines the imported target LCMS2::LCMS2.
#
# The dev image installs lcms2 under /usr/local without a pkg-config file or a CMake config, so
# the header and library are searched directly. The version is read from lcms2.h.
#
#   find_package(LCMS2 2.16 REQUIRED)
#
# Sets LCMS2_FOUND, LCMS2_VERSION, LCMS2_INCLUDE_DIR and LCMS2_LIBRARY.

find_path(LCMS2_INCLUDE_DIR NAMES lcms2.h)
find_library(LCMS2_LIBRARY NAMES lcms2 liblcms2.so.2)

if(LCMS2_INCLUDE_DIR AND EXISTS "${LCMS2_INCLUDE_DIR}/lcms2.h")
    file(STRINGS "${LCMS2_INCLUDE_DIR}/lcms2.h" _lcms2_version_line REGEX "^#define[ \t]+LCMS_VERSION[ \t]+[0-9]+")
    if(_lcms2_version_line MATCHES "LCMS_VERSION[ \t]+([0-9]+)")
        math(EXPR _lcms2_major "${CMAKE_MATCH_1} / 1000")
        math(EXPR _lcms2_minor "(${CMAKE_MATCH_1} % 1000) / 10")
        set(LCMS2_VERSION "${_lcms2_major}.${_lcms2_minor}")
    endif()
    unset(_lcms2_version_line)
    unset(_lcms2_major)
    unset(_lcms2_minor)
endif()

include(FindPackageHandleStandardArgs)
find_package_handle_standard_args(LCMS2
    REQUIRED_VARS LCMS2_LIBRARY LCMS2_INCLUDE_DIR
    VERSION_VAR LCMS2_VERSION
)

# GLOBAL: the Tests directory links the target that the Engine directory found.
if(LCMS2_FOUND AND NOT TARGET LCMS2::LCMS2)
    add_library(LCMS2::LCMS2 UNKNOWN IMPORTED GLOBAL)
    set_target_properties(LCMS2::LCMS2 PROPERTIES
        IMPORTED_LOCATION "${LCMS2_LIBRARY}"
        INTERFACE_INCLUDE_DIRECTORIES "${LCMS2_INCLUDE_DIR}"
    )
endif()

mark_as_advanced(LCMS2_INCLUDE_DIR LCMS2_LIBRARY)
