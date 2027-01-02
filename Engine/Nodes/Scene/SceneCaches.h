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

#ifndef Engine_Nodes_Scene_SceneCaches_h
#define Engine_Nodes_Scene_SceneCaches_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>
#include <utility>
#include <vector>

#include "Engine/EngineFwd.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Entry points into the scene caches for code that cannot include pxr headers: the
 * project and AppManager are compiled under Py_LIMITED_API. Implemented beside the caches they
 * reach (SceneQueryPool.cpp, HydraRenderImpl.cpp, LiveTextureStore.cpp, LiveTextureResolver.cpp,
 * SceneOverlayMaps.cpp).
 **/
namespace SceneCaches {
/**
 * @brief Drops the idle stages of SceneQueryPool, and with them the layers only those stages
 * kept open. Borrowed stages are dropped when they come back past the pool's capacity. MT-safe.
 **/
void releaseIdleQueryStages();

/**
 * @brief Aborts the scene queries of expressions running on workers, forgets their outcomes and
 * empties the query result cache (SceneExpressionQuery::releaseAll()). MT-safe.
 **/
void releaseExpressionQueries();

/**
 * @brief releaseExpressionQueries(), then waits up to timeoutMs for the workers to end, after which
 * no query starts and a worker past the wait never reaches the application
 * (SceneExpressionQuery::shutDown()). At exit, main thread only.
 **/
bool shutDownExpressionQueries(int timeoutMs);

/**
 * @brief Aborts the scene queries of expressions that read node, and those only the expressions of
 * node's knobs wait for, and forgets their outcomes, so that nothing waits for them
 * (SceneExpressionQuery::abortReading()). Does not wait. MT-safe.
 **/
void abortExpressionQueriesReading(const Node* node);

/**
 * @brief Stops the stages SceneQueryPool is building on its worker threads at their next
 * checkpoint, and waits up to waitMs for those threads to end. Whether they all did. For the end
 * of the process, before SceneTeardown::shutdown(). MT-safe.
 **/
bool stopQueryBuilds(int waitMs);

/**
 * @brief Appends each of @p files that OpenUSD still has open as a layer, layers waiting for
 * SceneTeardown included, and each pattern of @p sequences (pattern, member paths) of a layer
 * format with any member open. Opening such a file again gives that layer, not the file on disk.
 * Can wait for a layer still loading, and can run the last release of a layer on the calling
 * thread, so the candidates are a copy taken beforehand
 * (FileStampRegistry::recordedPaths()), not read under a lock. MT-safe.
 **/
void appendOpenFileLayerPaths(const std::vector<std::string>& files,
                              const std::vector<std::pair<std::string, std::vector<std::string>>>& sequences,
                              std::vector<std::string>* paths);

/**
 * @brief Stops the triangle hierarchies building for overlays on surfaces and drops them with
 * the prepared overlay paths, which hold them and the 2D chains they map through, then waits up
 * to waitMs for the stopped builds to end. Whether they all did. MT-safe.
 **/
bool releaseOverlayMaps(int waitMs);

/**
 * @brief Drops every USDRender node's stage and Storm engine, and the GPU frames the Natron Utility
 * engines handed over, and has every Natron Utility engine give back the GPU memory it keeps between
 * frames while keeping its stage. Engines of other delegates stay. The next render of a node makes
 * what it needs again. Does not wait. MT-safe.
 **/
void releaseRenderEngines();

/**
 * @brief Drops every USDRender node's stage and engine, of every render delegate, and waits until
 * the render threads ran all that was queued before, so that no engine or queued job still uses the
 * GPU context. MT-safe; not from a render thread.
 **/
void releaseRenderEnginesAndWait();

/**
 * @brief releaseRenderEngines(), and once the Natron Utility engines gave back the GPU memory they
 * keep between frames, empties the GPU pool of its free buffers. Does not wait. MT-safe.
 **/
void releaseRenderEnginesGpuMemory();

/**
 * @brief Drops every USDRender node's stage and engine of a render delegate other than Storm, and
 * with them the host memory they hold. Free GPU Memory leaves these; the purge of scene memory
 * drops them. Does not wait. MT-safe.
 **/
void releaseCpuRenderEngines();

/**
 * @brief The same, waiting up to timeoutMs for the engines to be gone: for the end of the process,
 * which would otherwise cut short a delegate's teardown, such as MoonRay's stopping of its render
 * process. False if they were not gone by then. MT-safe.
 **/
bool releaseCpuRenderEnginesAndWait(int timeoutMs);

/**
 * @brief Waits up to timeoutMs for the viewers' background render workers that outlived their
 * viewer to end: they stop their delegates on their own, after the viewer has gone. False, with a
 * warning, if some still run then. MT-safe.
 **/
bool waitForViewerRenderWorkers(int timeoutMs);

/**
 * @brief Drops every rendered live texture; the consumers that need one render it again. MT-safe.
 **/
void releaseLiveTextures();

/**
 * @brief Registers the natron:// asset resolver and image reader and the Natron Utility renderer with
 * OpenUSD, from the plugInfo.json in Resources/usd/natronLiveTexture beside the executable. OpenUSD
 * reads which resolvers, image readers and renderers exist once, so this must run before anything
 * asks it for one. Runs once; returns false,
 * with errorMessage set if not null, when the registration failed. MT-safe.
 **/
bool registerLiveTextures(std::string* errorMessage);
} // namespace SceneCaches

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_SceneCaches_h
