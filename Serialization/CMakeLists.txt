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

file(GLOB NatronSerialization_HEADERS *.h)
file(GLOB NatronSerialization_SOURCES *.cpp)

file(GLOB_RECURSE NatronSerializationBundle_HEADERS Bundle/*.h)
file(GLOB_RECURSE NatronSerializationBundle_SOURCES Bundle/*.cpp)
file(GLOB_RECURSE NatronSerializationYaml_HEADERS Yaml/*.h)
file(GLOB_RECURSE NatronSerializationYaml_SOURCES Yaml/*.cpp)
file(GLOB_RECURSE NatronSerializationOps_HEADERS Ops/*.h)
file(GLOB_RECURSE NatronSerializationOps_SOURCES Ops/*.cpp)
file(GLOB_RECURSE NatronSerializationMerge_HEADERS Merge/*.h)
file(GLOB_RECURSE NatronSerializationMerge_SOURCES Merge/*.cpp)
file(GLOB_RECURSE NatronSerializationSession_HEADERS Session/*.h)
file(GLOB_RECURSE NatronSerializationSession_SOURCES Session/*.cpp)
list(APPEND NatronSerialization_HEADERS ${NatronSerializationBundle_HEADERS} ${NatronSerializationYaml_HEADERS} ${NatronSerializationOps_HEADERS} ${NatronSerializationMerge_HEADERS} ${NatronSerializationSession_HEADERS})
list(APPEND NatronSerialization_SOURCES ${NatronSerializationBundle_SOURCES} ${NatronSerializationYaml_SOURCES} ${NatronSerializationOps_SOURCES} ${NatronSerializationMerge_SOURCES} ${NatronSerializationSession_SOURCES})

add_library(NatronSerialization STATIC ${NatronSerialization_HEADERS} ${NatronSerialization_SOURCES})

target_include_directories(NatronSerialization
    PUBLIC
        ..
)

# yaml-cpp is PRIVATE so NatronSerialization's own public interface -- what
# Engine links PUBLIC -- depends on the standard library alone.
target_link_libraries(NatronSerialization
    PRIVATE
        yaml-cpp::yaml-cpp
        ZLIB::ZLIB
)
