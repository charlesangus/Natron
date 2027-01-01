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

#ifndef Engine_Nodes_Scene_Utility_UtilityCamera_h
#define Engine_Nodes_Scene_Utility_UtilityCamera_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include <vector>

#include <pxr/base/gf/matrix4d.h>
#include <pxr/imaging/hd/camera.h>

#include "Global/Macros.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief The delegate's camera sprim. Hydra's camera keeps only the transform at the frame, so this
 * also records the transform over the shutter, which a named Dicing Camera needs to dice at the
 * largest rate the camera reaches while the shutter is open.
 **/
class UtilityCamera : public PXR_NS::HdCamera {
public:
    explicit UtilityCamera(const PXR_NS::SdfPath& id);
    virtual ~UtilityCamera();

    virtual void Sync(PXR_NS::HdSceneDelegate* sceneDelegate,
                      PXR_NS::HdRenderParam* renderParam,
                      PXR_NS::HdDirtyBits* dirtyBits) OVERRIDE;

    /**
     * @brief The transform at each sample time across the Camera Motion Blur shutter. Empty when the
     * camera holds still over it or the shutter is closed.
     **/
    const std::vector<PXR_NS::GfMatrix4d>& transformMotion() const
    {
        return _transformMotion;
    }

private:
    std::vector<PXR_NS::GfMatrix4d> _transformMotion;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Utility_UtilityCamera_h
