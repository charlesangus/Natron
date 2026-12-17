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
#include "Engine/OSGLContext.h"

NATRON_NAMESPACE_USING

namespace {

// Without OpenGL the test prints a skip line and passes, so that ctest runs without a display stay green;
// NATRON_TEST_REQUIRE_GL=1 turns that into a failure, so a run meant to exercise GL cannot pass vacuously.
bool
skipWithoutOpenGL(const char* testName,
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
    std::cout << "[  SKIPPED ] OSGLContext." << testName << ": " << why
              << "; run under Tests/gui/run-gl-tests.sh with NATRON_TEST_REQUIRE_GL=1" << std::endl;

    return true;
}

// Under Mesa llvmpipe the pool reports GL rendering disabled and hands out no context, so the test overrides it.
class RenderingEnabledGuard {
public:
    RenderingEnabledGuard()
    {
        appPTR->getGPUContextPool()->setRenderingEnabledForTests(true);
    }

    ~RenderingEnabledGuard()
    {
        appPTR->getGPUContextPool()->setRenderingEnabledForTests(std::nullopt);
    }

    RenderingEnabledGuard(const RenderingEnabledGuard&) = delete;
    RenderingEnabledGuard& operator=(const RenderingEnabledGuard&) = delete;
};

} // namespace

TEST(OSGLContext, ThreadContextBindsAndUnbinds)
{
    if (skipWithoutOpenGL("ThreadContextBindsAndUnbinds", appPTR->isOpenGLLoaded(), "OpenGL did not load")) {
        return;
    }
    RenderingEnabledGuard guard;
    GPUContextPool* pool = appPTR->getGPUContextPool();
    if (skipWithoutOpenGL("ThreadContextBindsAndUnbinds", pool->isRenderingEnabled(),
                          "OpenGL rendering stayed disabled in the GPU context pool")) {
        return;
    }
    // Contexts left by earlier tests count against the limit.
    pool->clear();

    ASSERT_FALSE(OSGLContext::threadHasACurrentContext());

    const std::size_t createdBefore = pool->getNumContextsCreated();
    const OSGLContextPtr context = pool->getOrCreateContextForCurrentThread();
    ASSERT_TRUE(bool(context));
    EXPECT_TRUE(context->isThreadExclusive());
    EXPECT_EQ(createdBefore + 1, pool->getNumContextsCreated());
    EXPECT_EQ(context.get(), pool->getContextForCurrentThread().get());
    EXPECT_FALSE(OSGLContext::threadHasACurrentContext()) << "handing out the context left it bound";

    EXPECT_EQ(context.get(), pool->getOrCreateContextForCurrentThread().get());
    EXPECT_EQ(createdBefore + 1, pool->getNumContextsCreated()) << "asking again created another context";

    context->setContextCurrentNoRender();
    EXPECT_TRUE(OSGLContext::threadHasACurrentContext());
    EXPECT_TRUE(glGetString(GL_RENDERER) != nullptr);
    EXPECT_GT(pool->getCurrentOpenGLRendererMaxTextureSize(), 0);

    OSGLContext::unsetCurrentContextNoRender();
    EXPECT_FALSE(OSGLContext::threadHasACurrentContext());
}
