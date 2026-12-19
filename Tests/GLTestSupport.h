/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
 * (C) 2013-2018 INRIA and Alexandre Gauthier-Foichat
 *
 * Natron is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * Natron is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with Natron.  If not, see <http://www.gnu.org/licenses/gpl-2.0.html>
 * ***** END LICENSE BLOCK ***** */

#ifndef NATRON_TESTS_GLTESTSUPPORT_H
#define NATRON_TESTS_GLTESTSUPPORT_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstdlib>
#include <cstring>
#include <iostream>
#include <optional>

#include <gtest/gtest.h>

#include "Engine/AppManager.h"
#include "Engine/GPUContextPool.h"

// Without OpenGL a GL test prints a skip line and passes, so that ctest runs without a display stay green;
// NATRON_TEST_REQUIRE_GL=1 turns that into a failure, so a run meant to exercise GL cannot pass vacuously.
inline bool
skipTestWithoutOpenGL(const char* suite,
                      const char* testName,
                      bool available,
                      const char* why)
{
    if (available) {
        return false;
    }
    const char* require = std::getenv("NATRON_TEST_REQUIRE_GL");
    if (require && (std::strcmp(require, "1") == 0)) {
        ADD_FAILURE() << why;

        return true;
    }
    std::cout << "[  SKIPPED ] " << suite << "." << testName << ": " << why
              << "; run under Tests/gui/run-gl-tests.sh with NATRON_TEST_REQUIRE_GL=1" << std::endl;

    return true;
}

// Under Mesa llvmpipe the pool reports GL rendering disabled and hands out no context, so GL tests override it.
class GLRenderingEnabledGuard {
public:
    GLRenderingEnabledGuard()
    {
        NATRON_NAMESPACE::appPTR->getGPUContextPool()->setRenderingEnabledForTests(true);
    }

    ~GLRenderingEnabledGuard()
    {
        NATRON_NAMESPACE::appPTR->getGPUContextPool()->setRenderingEnabledForTests(std::nullopt);
    }

    GLRenderingEnabledGuard(const GLRenderingEnabledGuard&) = delete;
    GLRenderingEnabledGuard& operator=(const GLRenderingEnabledGuard&) = delete;
};

#endif // NATRON_TESTS_GLTESTSUPPORT_H
