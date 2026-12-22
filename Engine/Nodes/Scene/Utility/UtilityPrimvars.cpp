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

#include "UtilityPrimvars.h"

#include <pxr/base/gf/half.h>
#include <pxr/base/gf/vec2d.h>
#include <pxr/base/gf/vec2f.h>
#include <pxr/base/gf/vec2h.h>
#include <pxr/base/gf/vec2i.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/gf/vec3h.h>
#include <pxr/base/gf/vec3i.h>
#include <pxr/base/gf/vec4d.h>
#include <pxr/base/gf/vec4h.h>
#include <pxr/base/gf/vec4i.h>
#include <pxr/base/tf/diagnostic.h>
#include <pxr/imaging/hd/instancer.h>
#include <pxr/imaging/hd/renderIndex.h>
#include <pxr/imaging/hd/sceneIndex.h>
#include <pxr/imaging/hd/timeSampleArray.h>

#include "Engine/Nodes/Scene/Utility/UtilityInstancer.h"
#include "Engine/Nodes/Scene/Utility/UtilityRenderDelegate.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace {
template <class In, class Out>
bool
convertValue(const VtValue& value,
             VtArray<Out>* out)
{
    if (value.IsHolding<In>()) {
        *out = VtArray<Out>(1, Out(value.UncheckedGet<In>()));

        return true;
    }
    if (value.IsHolding<VtArray<In>>()) {
        const VtArray<In>& in = value.UncheckedGet<VtArray<In>>();

        out->resize(in.size());
        Out* data = out->data();
        for (std::size_t i = 0; i < in.size(); ++i) {
            data[i] = Out(in.cdata()[i]);
        }

        return true;
    }

    return false;
}

template <class In>
GfVec3f
aovPrimvarValue(const In& value)
{
    GfVec3f out(0.f);
    const std::size_t count = (In::dimension < 3) ? In::dimension : 3;

    for (std::size_t i = 0; i < count; ++i) {
        out[i] = static_cast<float>(value[i]);
    }

    return out;
}

GfVec3f
aovPrimvarValue(float value)
{
    return GfVec3f(value, 0.f, 0.f);
}

GfVec3f
aovPrimvarValue(double value)
{
    return GfVec3f(static_cast<float>(value), 0.f, 0.f);
}

GfVec3f
aovPrimvarValue(int value)
{
    return GfVec3f(static_cast<float>(value), 0.f, 0.f);
}

GfVec3f
aovPrimvarValue(GfHalf value)
{
    return GfVec3f(static_cast<float>(value), 0.f, 0.f);
}

template <class In>
bool
convertAovPrimvarValue(const VtValue& value,
                       VtVec3fArray* out)
{
    if (value.IsHolding<In>()) {
        *out = VtVec3fArray(1, aovPrimvarValue(value.UncheckedGet<In>()));

        return true;
    }
    if (value.IsHolding<VtArray<In>>()) {
        const VtArray<In>& in = value.UncheckedGet<VtArray<In>>();

        out->resize(in.size());
        GfVec3f* data = out->data();
        for (std::size_t i = 0; i < in.size(); ++i) {
            data[i] = aovPrimvarValue(in.cdata()[i]);
        }

        return true;
    }

    return false;
}
} // anon namespace

bool
utilityConvertFloats(const VtValue& value,
                     VtFloatArray* out)
{
    return convertValue<float>(value, out) || convertValue<double>(value, out);
}

bool
utilityConvertVec2fs(const VtValue& value,
                     VtVec2fArray* out)
{
    return convertValue<GfVec2f>(value, out) || convertValue<GfVec2d>(value, out);
}

bool
utilityConvertVec3fs(const VtValue& value,
                     VtVec3fArray* out)
{
    return convertValue<GfVec3f>(value, out) || convertValue<GfVec3d>(value, out);
}

bool
utilityConvertAovPrimvar(const VtValue& value,
                         VtVec3fArray* out)
{
    return convertAovPrimvarValue<GfVec3f>(value, out) || convertAovPrimvarValue<GfVec3d>(value, out) || convertAovPrimvarValue<GfVec3h>(value, out) || convertAovPrimvarValue<GfVec3i>(value, out)
        || convertAovPrimvarValue<float>(value, out) || convertAovPrimvarValue<double>(value, out) || convertAovPrimvarValue<GfHalf>(value, out) || convertAovPrimvarValue<int>(value, out)
        || convertAovPrimvarValue<GfVec2f>(value, out) || convertAovPrimvarValue<GfVec2d>(value, out) || convertAovPrimvarValue<GfVec2h>(value, out) || convertAovPrimvarValue<GfVec2i>(value, out)
        || convertAovPrimvarValue<GfVec4f>(value, out) || convertAovPrimvarValue<GfVec4d>(value, out) || convertAovPrimvarValue<GfVec4h>(value, out) || convertAovPrimvarValue<GfVec4i>(value, out);
}

bool
utilityHasPrimvar(HdSceneDelegate* sceneDelegate,
                  const SdfPath& id,
                  const TfToken& name)
{
    for (int i = 0; i < HdInterpolationCount; ++i) {
        for (const HdPrimvarDescriptor& pv : sceneDelegate->GetPrimvarDescriptors(id, static_cast<HdInterpolation>(i))) {
            if (pv.name == name) {
                return true;
            }
        }
    }

    return false;
}

// The scene delegate serves a prim's topology at the frame only; its sampled sources in the terminal scene
// index are what can be asked about other times within the shutter.
HdContainerDataSourceHandle
utilityPrimSource(HdSceneDelegate* sceneDelegate,
                  const SdfPath& id)
{
    const HdSceneIndexBaseRefPtr index = sceneDelegate->GetRenderIndex().GetTerminalSceneIndex();

    return index ? index->GetPrim(id).dataSource : HdContainerDataSourceHandle();
}

// A USD model is the ancestor the scene index gives a model container.
SdfPath
utilityAssetPath(HdSceneDelegate* sceneDelegate,
                 const SdfPath& id)
{
    const SdfPathVector prefixes = id.GetPrefixes();

    if (prefixes.empty()) {
        return SdfPath();
    }

    static const TfToken model("model");

    for (auto prefix = prefixes.rbegin(); prefix != prefixes.rend(); ++prefix) {
        const HdContainerDataSourceHandle prim = utilityPrimSource(sceneDelegate, *prefix);

        if (prim && prim->Get(model)) {
            return *prefix;
        }
    }

    return prefixes.front();
}

bool
utilitySamePointMotion(const std::shared_ptr<const UtilityScene::PointMotion>& a,
                       const std::shared_ptr<const UtilityScene::PointMotion>& b)
{
    if (!a || !b || (a == b)) {
        return a == b;
    }

    return (a->times == b->times) && (a->points == b->points) && (a->normals == b->normals) && (a->radii == b->radii);
}

bool
utilitySameTransformMotion(const std::shared_ptr<const UtilityScene::TransformMotion>& a,
                           const std::shared_ptr<const UtilityScene::TransformMotion>& b)
{
    if (!a || !b || (a == b)) {
        return a == b;
    }

    return (a->times == b->times) && (a->transforms == b->transforms);
}

TfTokenVector
utilityPrimCategories(HdSceneDelegate* sceneDelegate,
                      const SdfPath& id,
                      const SdfPath& instancerId)
{
    const VtArray<TfToken> own = sceneDelegate->GetCategories(id);
    TfTokenVector categories(own.begin(), own.end());

    if (!instancerId.IsEmpty()) {
        SdfPath outermost = instancerId;

        for (SdfPath parent = sceneDelegate->GetInstancerId(outermost); !parent.IsEmpty(); parent = sceneDelegate->GetInstancerId(outermost)) {
            outermost = parent;
        }

        const VtArray<TfToken> inherited = sceneDelegate->GetCategories(outermost);

        categories.insert(categories.end(), inherited.begin(), inherited.end());
    }

    return categories;
}

std::vector<GfMatrix4d>
utilitySyncInstances(HdSceneDelegate* sceneDelegate,
                     const SdfPath& id,
                     const SdfPath& instancerId,
                     const GfMatrix4d& transform,
                     UtilityScene* scene,
                     UtilityScene::GeometryId geometry,
                     std::shared_ptr<const UtilityScene::TransformMotion>* held)
{
    HdRenderIndex& renderIndex = sceneDelegate->GetRenderIndex();
    UtilityInstancer* instancer = nullptr;
    std::vector<GfMatrix4d> transforms;
    std::vector<TfTokenVector> categories;

    if (instancerId.IsEmpty()) {
        transforms.push_back(transform);
    } else {
        HdInstancer::_SyncInstancerAndParents(renderIndex, instancerId);
        instancer = static_cast<UtilityInstancer*>(renderIndex.GetInstancer(instancerId));
        if (TF_VERIFY(instancer)) {
            const VtMatrix4dArray instances = instancer->computeInstanceTransforms(id);
            transforms.reserve(instances.size());
            for (const GfMatrix4d& instance : instances) {
                transforms.push_back(transform * instance);
            }
            categories = instancer->computeInstanceCategories(id);
            if (categories.size() != transforms.size()) {
                categories.clear();
            }
        }
    }
    scene->setInstances(geometry, transforms, categories);

    const GfVec2d shutter = utilityMotionShutter(*renderIndex.GetRenderDelegate(), kUtilitySettingTransformMotionBlur);
    std::shared_ptr<UtilityScene::TransformMotion> motion;

    if (shutter[1] > shutter[0] && !transforms.empty()) {
        HdTimeSampleArray<GfMatrix4d, 4> own;
        std::vector<float> times;

        sceneDelegate->SampleTransform(id, static_cast<float>(shutter[0]), static_cast<float>(shutter[1]), &own);
        for (std::size_t i = 1; i < own.count; ++i) {
            if (own.values[i] != own.values[0]) {
                times.assign(own.times.begin(), own.times.begin() + own.count);
                break;
            }
        }
        if (instancer) {
            const std::vector<float> placed = instancer->motionTimes(id);

            times.insert(times.end(), placed.begin(), placed.end());
        }
        times = utilityMotionTimes(times, shutter);
        if (!times.empty()) {
            motion = std::make_shared<UtilityScene::TransformMotion>();
        }
        for (const float time : times) {
            const GfMatrix4d at = own.count > 0 ? utilityTransformAt(own, time) : transform;
            std::vector<GfMatrix4d> placed;

            if (instancer) {
                const VtMatrix4dArray instances = instancer->computeInstanceTransformsAt(id, time);
                placed.reserve(instances.size());
                for (const GfMatrix4d& instance : instances) {
                    placed.push_back(at * instance);
                }
            } else {
                placed.push_back(at);
            }
            if (placed.size() != transforms.size()) {
                motion.reset();
                break;
            }
            motion->times.push_back(time);
            motion->transforms.push_back(placed);
        }
    }
    if (!utilitySameTransformMotion(motion, *held)) {
        scene->setTransformMotion(geometry, motion);
    }
    *held = motion;

    return transforms;
}

NATRON_NAMESPACE_EXIT
