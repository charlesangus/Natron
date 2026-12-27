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


#ifndef GPUCONTEXTPOOL_H
#define GPUCONTEXTPOOL_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <optional>
#include <string>

#include "Engine/EngineFwd.h"

NATRON_NAMESPACE_ENTER

struct GPUContextPoolPrivate;
class GPUContextPool
{
public:

    GPUContextPool();

    ~GPUContextPool();

    // The number of contexts that exist at once, leased or idle, when no test override is set. It bounds how many
    // threads render through the GL suite at the same time.
    static constexpr int kMaxRenderGLContexts = 2;

    /**
     * @brief Records whether the GL suite may render, on which GL renderer, and the status line describing why.
     * Called once at startup, before any render. The reads below are thread-safe.
     **/
    void setRenderingState(bool enabled, const GLRendererID& rendererID, const std::string& status);

    bool isRenderingEnabled() const;

    GLRendererID getRendererID() const;

    std::string getRendererStatus() const;

    /**
     * @brief Overrides isRenderingEnabled() until reset with std::nullopt. For tests only.
     **/
    void setRenderingEnabledForTests(std::optional<bool> enabled);

    /**
     * @brief Overrides kMaxRenderGLContexts until reset with std::nullopt. Values below 1 count as 1. For tests only.
     **/
    void setMaxContextsForTests(std::optional<int> maxContexts);

    //////////////////////////////// OpenGL related /////////////////////////////////

    /**
     * @brief Returns the thread-exclusive OpenGL context leased to the calling thread. A thread without one takes an
     * idle context, or a new one while fewer than the maximum exist, and keeps it until
     * releaseContextForCurrentThread(). Returns null when OpenGL rendering is unavailable or disabled, or when every
     * context is leased to another thread. These are the only render contexts. They share nothing with any other
     * context, so a texture made on one is only valid on it.
     * The caller must leave the context unbound when it is done rendering, so that the context is never current on a
     * thread other than the one it is leased to.
     **/
    OSGLContextPtr getOrCreateContextForCurrentThread();

    /**
     * @brief Hands the calling thread's context back for any thread to take, unless a render still has it bound.
     * renderRoI() calls it when its outermost call on a thread returns, so that neither scheduler workers nor the
     * threads that pull directly (previews, samplers, trackers) keep a context between renders.
     **/
    void releaseContextForCurrentThread();

    /**
     * @brief The context getOrCreateContextForCurrentThread() returned on the calling thread, or null if it never ran
     * there. Never creates one.
     **/
    OSGLContextPtr getContextForCurrentThread() const;

    /**
     * @brief Number of live contexts, leased or idle, that were bound for a render at least once.
     **/
    std::size_t getNumThreadContextsUsedForRender() const;

    /**
     * @brief Number of contexts getOrCreateContextForCurrentThread() has created since startup. Never decreases, not
     * even on clear().
     **/
    std::size_t getNumContextsCreated() const;

    /**
     * @brief Returns the max texture size, i.e: the value returned by glGetIntegerv(GL_MAX_TEXTURE_SIZE,&v)
     * read when the first thread context is handed out, 0 before that.
     * This does not call glGetIntegerv and does not require a context to be bound.
     **/
    int getCurrentOpenGLRendererMaxTextureSize() const;

    ////////////////////////////////////////////////////////////////

    /**
     * @brief Clear all created contexts
     **/
    void clear();

private:


    std::unique_ptr<GPUContextPoolPrivate> _imp;
};

NATRON_NAMESPACE_EXIT

#endif // GPUCONTEXTPOOL_H
