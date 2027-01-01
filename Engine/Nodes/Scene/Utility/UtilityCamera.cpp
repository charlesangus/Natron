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

#include "UtilityCamera.h"

#include <cstddef>
#include <vector>

#include <pxr/base/gf/vec2d.h>
#include <pxr/imaging/hd/renderIndex.h>
#include <pxr/imaging/hd/sceneDelegate.h>
#include <pxr/imaging/hd/timeSampleArray.h>

#include "Engine/Nodes/Scene/Utility/UtilityInstancer.h"
#include "Engine/Nodes/Scene/Utility/UtilityRenderDelegate.h"

NATRON_NAMESPACE_ENTER

PXR_NAMESPACE_USING_DIRECTIVE

UtilityCamera::UtilityCamera(const SdfPath& id)
    : HdCamera(id)
{
}

UtilityCamera::~UtilityCamera() = default;

void
UtilityCamera::Sync(HdSceneDelegate* sceneDelegate,
                    HdRenderParam* renderParam,
                    HdDirtyBits* dirtyBits)
{
    // HdCamera::Sync clears the bits.
    const HdDirtyBits dirty = *dirtyBits;

    HdCamera::Sync(sceneDelegate, renderParam, dirtyBits);
    if (!(dirty & HdCamera::DirtyTransform) || GetId().IsEmpty()) {
        return;
    }
    _transformMotion.clear();

    const SdfPath id = GetId();
    const GfVec2d shutter = utilityMotionShutter(*sceneDelegate->GetRenderIndex().GetRenderDelegate(), kUtilitySettingCameraMotionBlur);

    if (!(shutter[1] > shutter[0])) {
        return;
    }
    HdTimeSampleArray<GfMatrix4d, 4> own;
    std::vector<float> times;

    sceneDelegate->SampleTransform(id, static_cast<float>(shutter[0]), static_cast<float>(shutter[1]), &own);
    for (std::size_t i = 1; i < own.count; ++i) {
        if (own.values[i] != own.values[0]) {
            times.assign(own.times.begin(), own.times.begin() + own.count);
            break;
        }
    }
    times = utilityMotionTimes(times, shutter);
    for (const float time : times) {
        _transformMotion.push_back(utilityTransformAt(own, time));
    }
}

NATRON_NAMESPACE_EXIT
