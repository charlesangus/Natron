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

#include "GLTestSupport.h"

NATRON_NAMESPACE_USING

namespace {

bool
skipWithoutOpenGL(const char* testName,
                  bool available,
                  const char* why)
{
    return skipTestWithoutOpenGL("OSGLContext", testName, available, why);
}

} // namespace

TEST(OSGLContext, ThreadContextBindsAndUnbinds)
{
    if (skipWithoutOpenGL("ThreadContextBindsAndUnbinds", appPTR->isOpenGLLoaded(), "OpenGL did not load")) {
        return;
    }
    GLRenderingEnabledGuard guard;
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

    {
#ifdef DEBUG
        OSGLContextAttacher attacher(context, AbortableRenderInfoPtr(), 0.);
#else
        OSGLContextAttacher attacher(context, AbortableRenderInfoPtr());
#endif
        attacher.attach();
        pool->releaseContextForCurrentThread();
        EXPECT_EQ(context.get(), pool->getContextForCurrentThread().get()) << "a context bound for a render was released";
    }
    EXPECT_FALSE(OSGLContext::threadHasACurrentContext());

    pool->releaseContextForCurrentThread();
    EXPECT_FALSE(bool(pool->getContextForCurrentThread())) << "releasing left the context leased to this thread";
    EXPECT_EQ(context.get(), pool->getOrCreateContextForCurrentThread().get()) << "the idle context was not handed out again";
    EXPECT_EQ(createdBefore + 1, pool->getNumContextsCreated()) << "taking the idle context created another one";
    pool->releaseContextForCurrentThread();
}
