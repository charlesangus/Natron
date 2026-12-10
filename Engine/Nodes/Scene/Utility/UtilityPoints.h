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

#ifndef Engine_Nodes_Scene_Utility_UtilityPoints_h
#define Engine_Nodes_Scene_Utility_UtilityPoints_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include <functional>
#include <memory>
#include <string>

#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/vt/array.h>
#include <pxr/imaging/hd/points.h>

#include "Global/Macros.h"

#include "Engine/Nodes/Scene/Utility/UtilityScene.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief A points prim's contribution to the UtilityScene: a points geometry whose radii are half its
 * widths, constant or one per point. A prim without usable widths draws its points one wide and says so
 * in a scene warning.
 **/
class UtilityPoints : public PXR_NS::HdPoints {
public:
    explicit UtilityPoints(const PXR_NS::SdfPath& id);
    virtual ~UtilityPoints();

    virtual PXR_NS::HdDirtyBits GetInitialDirtyBitsMask() const OVERRIDE;
    virtual void Sync(PXR_NS::HdSceneDelegate* sceneDelegate,
                      PXR_NS::HdRenderParam* renderParam,
                      PXR_NS::HdDirtyBits* dirtyBits,
                      const PXR_NS::TfToken& reprToken) OVERRIDE;
    virtual void Finalize(PXR_NS::HdRenderParam* renderParam) OVERRIDE;
    virtual void UpdateRenderTag(PXR_NS::HdSceneDelegate* delegate,
                                 PXR_NS::HdRenderParam* renderParam) OVERRIDE;

protected:
    virtual PXR_NS::HdDirtyBits _PropagateDirtyBits(PXR_NS::HdDirtyBits bits) const OVERRIDE;
    virtual void _InitRepr(const PXR_NS::TfToken& reprToken,
                           PXR_NS::HdDirtyBits* dirtyBits) OVERRIDE;

private:
    struct Radii {
        UtilityScene::ColorBinding binding = UtilityScene::eColorBindingConstant;
        PXR_NS::VtFloatArray values;
        // Empty when the widths were usable.
        std::string warning;
    };

    // Half the widths, or the fallback with a warning when they are missing or do not match the points.
    Radii radiiOf(const PXR_NS::VtValue& widths,
                  std::size_t pointCount,
                  bool found,
                  const std::function<bool()>& stopped,
                  bool* halted) const;
    // These two return false when stopped, having changed nothing in the scene.
    bool syncShape(PXR_NS::HdSceneDelegate* sceneDelegate,
                   UtilityScene* scene,
                   const std::function<bool()>& stopped,
                   bool* countChanged);
    bool syncColors(PXR_NS::HdSceneDelegate* sceneDelegate,
                    UtilityScene* scene,
                    const std::function<bool()>& stopped);
    void syncAovPrimvar(PXR_NS::HdSceneDelegate* sceneDelegate,
                        UtilityScene* scene);
    // Null when nothing moves within the deformation shutter or the point count changes within it.
    std::shared_ptr<UtilityScene::PointMotion> sampleMotion(PXR_NS::HdSceneDelegate* sceneDelegate,
                                                            const Radii& radii,
                                                            bool* countVaries) const;

    UtilityScene::GeometryId _geometry = 0;
    PXR_NS::GfMatrix4d _transform = PXR_NS::GfMatrix4d(1.);
    PXR_NS::VtVec3fArray _points;
    // Whether the scene holds this prim's points, so that a sync with as many updates them in place.
    bool _shapeSynced = false;
    std::shared_ptr<const UtilityScene::PointMotion> _motion;
    std::shared_ptr<const UtilityScene::TransformMotion> _transformMotion;
    PXR_NS::TfToken _aovPrimvar;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Utility_UtilityPoints_h
