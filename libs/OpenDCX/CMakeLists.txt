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

# DreamWorks OpenDCX core library (opendcx/ only); see VERSION for the pin and the local patch.
if(NOT TARGET OpenEXR::OpenEXR)
    find_package(OpenEXR CONFIG REQUIRED)
endif()

file(GLOB OpenDCX_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/opendcx/*.cpp)
add_library(OpenDCX STATIC ${OpenDCX_SOURCES})
add_library(OpenDCX::OpenDCX ALIAS OpenDCX)
set_target_properties(OpenDCX PROPERTIES POSITION_INDEPENDENT_CODE ON)
# Consumers write #include <opendcx/DcxDeepPixel.h>. SYSTEM keeps the vendored headers' warnings
# out of Natron's own translation units.
target_include_directories(OpenDCX SYSTEM PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(OpenDCX PUBLIC OpenEXR::OpenEXR OpenEXR::OpenEXRUtil)
# The sources are third-party and unchanged beyond the OpenEXR 3 patch, so their warnings are not ours to fix.
target_compile_options(OpenDCX PRIVATE -w)
