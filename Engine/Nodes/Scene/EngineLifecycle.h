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

#ifndef Engine_Nodes_Scene_EngineLifecycle_h
#define Engine_Nodes_Scene_EngineLifecycle_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief The process's one section in which a UsdImagingGLEngine is built or destroyed.
 *
 * Every UsdImagingGLEngine registers itself, on construction, in a static tracker of
 * usdImagingGL's engine.cpp, which keys its instances by name, and leaves it on destruction; the
 * tracker has no lock. HdSceneIndexPluginRegistry's registrations are not locked either, and an
 * engine walks them while it builds its scene index chain. Natron builds and destroys engines on
 * several threads at once (the scene view on the main thread, USDRender's render threads, the
 * progressive render's worker), so each of those steps must be inside a section.
 *
 * Sections are serialized across threads and nest on one thread. Hold one only around the
 * engine's construction or deletion: never wait on another thread inside one, as that thread
 * may be waiting to enter.
 **/
namespace EngineLifecycle {
class Section {
public:
    Section();

    ~Section();

private:
    Section(const Section&) = delete;
    Section& operator=(const Section&) = delete;
};

// Deletes an engine held by its own type, UsdImagingGLEngine's destructor not being virtual.
template <typename Engine>
struct Deleter {
    void operator()(Engine* engine) const
    {
        const Section section;

        delete engine;
    }
};

/**
 * @brief Registers every Natron scene index with HdSceneIndexPluginRegistry, then each one
 * addSceneIndexRegistration() has added since. Only engines built afterwards get them, so it is
 * called before any engine is built and again inside each construction's section, where it costs
 * nothing once everything is registered. MT-safe; may be called inside a section.
 **/
void registerAllSceneIndices();

/**
 * @brief Adds a registration for registerAllSceneIndices() to make, for a library the engine
 * cannot depend on. Each is made once, in the order added, after Natron's engine ones.
 **/
void addSceneIndexRegistration(void (*registration)());

// How many threads are inside a section now, and the most there have ever been at once.
int getThreadsInside() WARN_UNUSED_RETURN;
int getMaxThreadsInside() WARN_UNUSED_RETURN;
} // namespace EngineLifecycle

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_EngineLifecycle_h
