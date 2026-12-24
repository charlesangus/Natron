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

#ifndef NATRON_GUI_SELECTIONENGINE_H
#define NATRON_GUI_SELECTIONENGINE_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <memory>
#include <vector>

#include "Engine/Nodes/Scene/InstanceSelector.h"
#include "Gui/SceneSelectionTasks.h"

// See Engine/Nodes/Scene/UsdIncludes.h: oneTBB, which these include, declares members named emit().
#ifdef emit
#define NATRON_SELECTIONENGINE_RESTORE_EMIT
#undef emit
#endif
#include <pxr/imaging/hd/rprimCollection.h>
#include <pxr/imaging/hd/sceneIndex.h>
#include <pxr/imaging/hd/selection.h>
#include <pxr/imaging/hdx/pickTask.h>
#include <pxr/imaging/hgi/texture.h>
#include <pxr/usd/sdf/path.h>
#include <pxr/usd/usd/prim.h>
#include <pxr/usdImaging/usdImagingGL/engine.h>
#include <pxr/usdImaging/usdImagingGL/renderParams.h>
#ifdef NATRON_SELECTIONENGINE_RESTORE_EMIT
#undef NATRON_SELECTIONENGINE_RESTORE_EMIT
#define emit
#endif

NATRON_NAMESPACE_ENTER

/**
 * @brief A UsdImagingGLEngine that also draws the selected prims alone, for the scene view to
 * tint them after its own pass, and picks and highlights points, edges and faces: the base's
 * intersection test always picks whole prims, and its selection is of whole prims. Under Storm, the engine's render index holds the
 * SceneSelectionTasks, so the pass draws the engine's own rprims, with their materials and their
 * depths, into a colour and a depth buffer of its own. Under any other renderer there is no pass.
 *
 * Needs what the engine needs: the GL context current, inside the caller's StormGLSection. It is
 * held by its own type, because the base's destructor is not virtual.
 **/
class SelectionEngine final
    : public PXR_NS::UsdImagingGLEngine {
public:
    explicit SelectionEngine(const Parameters& parameters);

    ~SelectionEngine();

    /**
     * @brief Whether the renderer got the selection tasks: true under Storm, until
     * SetRendererPlugin() replaces the renderer the tasks were merged into.
     **/
    bool hasSelectionPass() const;

    // The prims renderSelection() draws: those at and under these stage paths.
    void setSelection(const PXR_NS::SdfPathVector& selection);

    /**
     * @brief Draws the selected prims into the pass's buffers, after a Render() with the same
     * params: the camera, framing, lighting and draw mode are those the engine last rendered with,
     * and wireframe draws lines. False, with the buffers left as they were, when nothing selected
     * has anything to draw or there is no pass.
     **/
    bool renderSelection(const PXR_NS::UsdImagingGLRenderParams& params);

    // The selected surfaces' colour; its alpha is how much of each pixel they cover.
    PXR_NS::HgiTextureHandle colorTexture() const;

    // Cleared to 1 where nothing selected was drawn.
    PXR_NS::HgiTextureHandle depthTexture() const;

    /**
     * @brief TestIntersection() with a pick target; the hits' object ids are render index paths.
     * What is drawn at or under the stage paths excluded is left out, as if it were not drawn.
     **/
    bool testComponentIntersection(const PXR_NS::TfToken& pickTarget,
                                   const PXR_NS::TfToken& resolveMode,
                                   const PXR_NS::GfVec2i& resolution,
                                   const PXR_NS::GfMatrix4d& viewMatrix,
                                   const PXR_NS::GfMatrix4d& projectionMatrix,
                                   const PXR_NS::UsdPrim& root,
                                   const PXR_NS::UsdImagingGLRenderParams& params,
                                   PXR_NS::HdxPickHitVector* hits,
                                   const PXR_NS::SdfPathVector& excluded = PXR_NS::SdfPathVector());

    /**
     * @brief For each of hits, the instancers drawing it, outermost first, each with the instance
     * hit; empty for a prim drawn once, and for every hit without the selection pass.
     **/
    std::vector<PXR_NS::HdInstancerContext> instancerContexts(const PXR_NS::HdxPickHitVector& hits) const;

    /**
     * @brief The mesh drawn at the render index path of a pick hit, as the renderer was given it:
     * its points placed in the world by its prim's transform and those above it, and its faces'
     * point counts and indices. False for any other prim, and without the selection pass.
     **/
    bool getDrawnMesh(const PXR_NS::SdfPath& path,
                      PXR_NS::VtVec3fArray* points,
                      PXR_NS::GfMatrix4d* toWorld,
                      PXR_NS::VtIntArray* faceCounts,
                      PXR_NS::VtIntArray* faceIndices) const;

    // Highlighted by the engine's own highlight, which the render params' highlight turns on.
    void setComponentSelection(const PXR_NS::HdSelectionSharedPtr& selection);

    /**
     * @brief The prims and point instances drawn in a window, one result per prim and instance,
     * as TestIntersection() gives them but picked at resolution, so that a large window finds
     * small instances. Under Storm only: false without the selection pass.
     **/
    bool testInstanceIntersection(const PXR_NS::TfToken& resolveMode,
                                  const PXR_NS::GfVec2i& resolution,
                                  const PXR_NS::GfMatrix4d& viewMatrix,
                                  const PXR_NS::GfMatrix4d& projectionMatrix,
                                  const PXR_NS::UsdPrim& root,
                                  const PXR_NS::UsdImagingGLRenderParams& params,
                                  IntersectionResultVector* results);

    /**
     * @brief Adds to selection the highlight of the instances entries select, for each rprim that
     * draws them. An instancer inside the prototype of another is drawn once per outer instance:
     * the instances are highlighted in every one. False when nothing drawn is selected.
     **/
    bool addInstanceHighlight(const std::vector<InstanceSelector::Entry>& entries,
                              PXR_NS::HdSelection* selection) const;

    /**
     * @brief Sends Hydra the stage edits made since the last Render(), as Render() would first, so
     * that the scene can be read before it. Until then the prims an edit recomposed or removed stay
     * cached downstream of the stage, and reading one dereferences an expired UsdPrim, which
     * throws. Nothing before the first Render(), which takes the stage in whole.
     **/
    void applyStageEdits(const PXR_NS::UsdImagingGLRenderParams& params);

private:
    SelectionEngine(SceneSelectionTasks::Arming&& arming,
                    const Parameters& parameters);

    PXR_NS::HgiTextureHandle bufferTexture(const PXR_NS::SdfPath& path) const;

    // The scene the renderer draws, in render index paths; null without the selection pass.
    PXR_NS::HdSceneIndexBaseRefPtr sceneInput() const;

    std::shared_ptr<SceneSelectionTasks> _tasks;
    // The task controller the tasks were merged beside.
    PXR_NS::HdSceneIndexBasePtr _armedController;
    // The selection under the engine's scene delegate id, sorted.
    PXR_NS::SdfPathVector _roots;
    bool _selectionChanged = false;
    // The render collection the tasks' collection was last made from.
    PXR_NS::HdRprimCollection _selectedFrom;
};

NATRON_NAMESPACE_EXIT

#endif // NATRON_GUI_SELECTIONENGINE_H
