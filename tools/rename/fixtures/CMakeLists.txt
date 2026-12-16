# This file is part of Natron <https://natrongithub.github.io/>,
# (C) 2018-2023 The Natron developers

cmake_minimum_required(VERSION 3.16)
project(Natron CXX)
option(NATRON_BUILD_TESTS "Build the tests" ON)
add_library(NatronEngine
    Engine/NatronThing.cpp
    Engine/User.cpp
    Engine/Text.cpp
)
