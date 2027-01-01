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

#ifndef Engine_Nodes_Scene_Utility_UtilityVolume_h
#define Engine_Nodes_Scene_Utility_UtilityVolume_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include <pxr/base/gf/matrix4d.h>
#include <pxr/imaging/hd/field.h>
#include <pxr/imaging/hd/volume.h>

#include "Global/Macros.h"

#include "Engine/Nodes/Scene/Utility/UtilityScene.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief A volume prim: its field bindings, extent, material and placements. The grids themselves are
 * read from the field prims' files when a render needs them.
 **/
class UtilityVolume : public PXR_NS::HdVolume {
public:
    explicit UtilityVolume(const PXR_NS::SdfPath& id);
    virtual ~UtilityVolume();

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
    void syncInstances(PXR_NS::HdSceneDelegate* sceneDelegate,
                       UtilityScene* scene);

    UtilityScene::VolumeId _volume = 0;
    PXR_NS::GfMatrix4d _transform = PXR_NS::GfMatrix4d(1.);
};

/**
 * @brief A field prim (openvdbAsset or field3dAsset) a volume binds, recording where its grid lives.
 **/
class UtilityField : public PXR_NS::HdField {
public:
    UtilityField(const PXR_NS::TfToken& primType,
                 const PXR_NS::SdfPath& id);
    virtual ~UtilityField();

    virtual PXR_NS::HdDirtyBits GetInitialDirtyBitsMask() const OVERRIDE;
    virtual void Sync(PXR_NS::HdSceneDelegate* sceneDelegate,
                      PXR_NS::HdRenderParam* renderParam,
                      PXR_NS::HdDirtyBits* dirtyBits) OVERRIDE;
    virtual void Finalize(PXR_NS::HdRenderParam* renderParam) OVERRIDE;

private:
    PXR_NS::TfToken _primType;
    bool _synced = false;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_Utility_UtilityVolume_h
