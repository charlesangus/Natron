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

#include "UtilityPoints.h"

#include <algorithm>
#include <vector>

#include <pxr/imaging/hd/changeTracker.h>
#include <pxr/imaging/hd/renderIndex.h>
#include <pxr/imaging/hd/sceneDelegate.h>
#include <pxr/imaging/hd/timeSampleArray.h>
#include <pxr/imaging/hd/tokens.h>

#include "Engine/Nodes/Scene/Utility/UtilityPrimvars.h"
#include "Engine/Nodes/Scene/Utility/UtilityRenderDelegate.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace {
const std::size_t kStopChunk = std::size_t(1) << 16;
// The width a prim without usable widths draws its points at.
const float kFallbackWidth = 1.f;

bool
haltedAt(std::size_t i,
         const std::function<bool()>& stopped)
{
    return i > 0 && i % kStopChunk == 0 && stopped();
}

// A primvar of a points prim: one value for the prim, or one per point. found is false, and values holds only
// the fallback, when the prim lacks it or its values fit neither.
template <class T>
struct PointChannel {
    bool perPoint = false;
    bool found = false;
    VtArray<T> values;
};

template <class T>
PointChannel<T>
pullPointChannel(HdSceneDelegate* sceneDelegate,
                 const SdfPath& id,
                 const TfToken& name,
                 std::size_t pointCount,
                 const T& fallback,
                 bool (*convert)(const VtValue&, VtArray<T>*))
{
    PointChannel<T> channel;

    channel.values = VtArray<T>(1, fallback);

    const HdInterpolation interpolations[] = { HdInterpolationConstant,
                                               HdInterpolationUniform,
                                               HdInterpolationVertex,
                                               HdInterpolationVarying,
                                               HdInterpolationFaceVarying };

    for (const HdInterpolation interpolation : interpolations) {
        const HdPrimvarDescriptorVector primvars = sceneDelegate->GetPrimvarDescriptors(id, interpolation);

        if (std::none_of(primvars.begin(), primvars.end(), [&name](const HdPrimvarDescriptor& pv) { return pv.name == name; })) {
            continue;
        }
        VtArray<T> values;

        if (!convert(sceneDelegate->Get(id, name), &values) || values.empty()) {
            return channel;
        }
        // A points prim is a single face, so a uniform value is the prim's.
        if (interpolation == HdInterpolationConstant || interpolation == HdInterpolationUniform) {
            channel.values = VtArray<T>(1, values.cdata()[0]);
            channel.found = true;
        } else if (values.size() == pointCount) {
            channel.values = values;
            channel.perPoint = true;
            channel.found = true;
        }

        return channel;
    }

    return channel;
}

template <class T>
const T&
channelValue(const PointChannel<T>& channel,
             std::size_t point)
{
    return channel.perPoint ? channel.values.cdata()[point] : channel.values.cdata()[0];
}

template <class T>
bool
sameElements(const std::vector<VtArray<T>>& arrays)
{
    return std::all_of(arrays.begin(), arrays.end(), [&arrays](const VtArray<T>& a) { return a == arrays.front(); });
}

// Each element of an array sampled at times, at another time: the samples either side blended, or held
// at the first or the last outside them.
template <class T>
VtArray<T>
sampleAt(const std::vector<float>& times,
         const std::vector<VtArray<T>>& samples,
         float time)
{
    if (time <= times.front()) {
        return samples.front();
    }
    if (time >= times.back()) {
        return samples.back();
    }

    std::size_t next = 1;

    while (times[next] < time) {
        ++next;
    }
    if (times[next] == time) {
        return samples[next];
    }

    const VtArray<T>& a = samples[next - 1];
    const VtArray<T>& b = samples[next];
    const float u = (time - times[next - 1]) / (times[next] - times[next - 1]);
    VtArray<T> out(a.size());
    T* written = out.data();

    for (std::size_t i = 0; i < a.size(); ++i) {
        written[i] = a.cdata()[i] + (b.cdata()[i] - a.cdata()[i]) * u;
    }

    return out;
}
} // anon namespace

UtilityPoints::UtilityPoints(const SdfPath& id)
    : HdPoints(id)
{
}

UtilityPoints::~UtilityPoints()
{
}

HdDirtyBits
UtilityPoints::GetInitialDirtyBitsMask() const
{
    return HdChangeTracker::Clean
        | HdChangeTracker::InitRepr
        | HdChangeTracker::DirtyPrimID
        | HdChangeTracker::DirtyPoints
        | HdChangeTracker::DirtyWidths
        | HdChangeTracker::DirtyTransform
        | HdChangeTracker::DirtyVisibility
        | HdChangeTracker::DirtyPrimvar
        | HdChangeTracker::DirtyInstancer
        | HdChangeTracker::DirtyInstanceIndex
        | HdChangeTracker::DirtyMaterialId
        | HdChangeTracker::DirtyCategories;
}

HdDirtyBits
UtilityPoints::_PropagateDirtyBits(HdDirtyBits bits) const
{
    return bits;
}

void
UtilityPoints::_InitRepr(const TfToken& reprToken,
                         HdDirtyBits* /*dirtyBits*/)
{
    if (std::find_if(_reprs.begin(), _reprs.end(), _ReprComparator(reprToken)) == _reprs.end()) {
        _reprs.emplace_back(reprToken, HdReprSharedPtr());
    }
}

// Hydra updates a dirty tag even for a prim it will not sync, and that is the only call a prim whose
// purpose moved out of the tracked tags gets.
void
UtilityPoints::UpdateRenderTag(HdSceneDelegate* delegate,
                               HdRenderParam* renderParam)
{
    HdPoints::UpdateRenderTag(delegate, renderParam);
    if (_geometry) {
        static_cast<UtilityRenderParam*>(renderParam)->scene()->setRenderTag(_geometry, GetRenderTag());
    }
}

void
UtilityPoints::Sync(HdSceneDelegate* sceneDelegate,
                    HdRenderParam* renderParam,
                    HdDirtyBits* dirtyBits,
                    const TfToken& /*reprToken*/)
{
    const SdfPath& id = GetId();
    const HdDirtyBits bits = *dirtyBits;
    UtilityRenderParam* param = static_cast<UtilityRenderParam*>(renderParam);
    UtilityScene* scene = param->scene();
    const std::function<bool()> stopped = [param]() { return param->isStopped(); };
    const bool fresh = !_geometry;
    const auto syncAgain = [&]() {
        param->syncAgain(id, (bits & HdChangeTracker::AllSceneDirtyBits) | HdChangeTracker::DirtyPoints | HdChangeTracker::DirtyWidths | HdChangeTracker::DirtyPrimvar);
        *dirtyBits &= ~HdChangeTracker::AllSceneDirtyBits;
    };

    _aovPrimvar = param->aovPrimvar();
    if (fresh) {
        _geometry = scene->addGeometry(id, GetPrimId());
        scene->setAssetPath(_geometry, utilityAssetPath(sceneDelegate, id));
        _points = VtVec3fArray();
        _shapeSynced = false;
        _motion.reset();
        _transformMotion.reset();
    } else {
        scene->setPrimId(_geometry, GetPrimId());
    }
    scene->countPrimSync();
    scene->setRenderTag(_geometry, GetRenderTag());
    _UpdateVisibility(sceneDelegate, dirtyBits);
    if (!IsVisible()) {
        scene->setInstances(_geometry, std::vector<GfMatrix4d>());
        // Hydra skips an invisible prim until its visibility is dirtied again, then hands back what is left
        // here, so hidden points cost nothing while they stay hidden.
        *dirtyBits &= ~(HdChangeTracker::DirtyVisibility | HdChangeTracker::NewRepr);

        return;
    }
    if (bits & HdChangeTracker::DirtyMaterialId) {
        SetMaterialId(sceneDelegate->GetMaterialId(id));
        scene->setMaterialId(_geometry, GetMaterialId());
    }

    bool countChanged = false;

    if (fresh || HdChangeTracker::IsPrimvarDirty(bits, id, HdTokens->points) || HdChangeTracker::IsPrimvarDirty(bits, id, HdTokens->widths)) {
        if (!syncShape(sceneDelegate, scene, stopped, &countChanged)) {
            syncAgain();

            return;
        }
    }
    if ((fresh || countChanged || HdChangeTracker::IsPrimvarDirty(bits, id, HdTokens->displayColor) || HdChangeTracker::IsPrimvarDirty(bits, id, HdTokens->displayOpacity))
        && !syncColors(sceneDelegate, scene, stopped)) {
        syncAgain();

        return;
    }
    if (fresh || countChanged || (bits & HdChangeTracker::DirtyPrimvar)) {
        syncAovPrimvar(sceneDelegate, scene);
    }
    if (HdChangeTracker::IsTransformDirty(bits, id)) {
        _transform = sceneDelegate->GetTransform(id);
    }
    if (HdChangeTracker::IsVisibilityDirty(bits, id) || HdChangeTracker::IsTransformDirty(bits, id)
        || HdChangeTracker::IsInstancerDirty(bits, id) || HdChangeTracker::IsInstanceIndexDirty(bits, id)
        || (bits & HdChangeTracker::DirtyCategories)) {
        _UpdateInstancer(sceneDelegate, dirtyBits);
        utilitySyncInstances(sceneDelegate, id, GetInstancerId(), _transform, scene, _geometry, &_transformMotion);
    }
    if ((bits & HdChangeTracker::DirtyCategories) || HdChangeTracker::IsInstancerDirty(bits, id)) {
        scene->setCategories(_geometry, utilityPrimCategories(sceneDelegate, id, GetInstancerId()));
    }
    *dirtyBits &= ~HdChangeTracker::AllSceneDirtyBits;
}

void
UtilityPoints::Finalize(HdRenderParam* renderParam)
{
    if (_geometry) {
        static_cast<UtilityRenderParam*>(renderParam)->scene()->removeGeometry(_geometry);
        _geometry = 0;
    }
}

UtilityPoints::Radii
UtilityPoints::radiiOf(const VtValue& widths,
                       std::size_t pointCount,
                       bool found,
                       const std::function<bool()>& stopped,
                       bool* halted) const
{
    Radii radii;
    VtFloatArray values;
    radii.values = VtFloatArray(1, 0.5f * kFallbackWidth);
    if (!found) {
        radii.warning = GetId().GetString() + " has no widths, so its points are drawn 1 wide.";

        return radii;
    }
    if (!utilityConvertFloats(widths, &values)) {
        radii.warning = GetId().GetString() + " has widths that are not numbers, so its points are drawn 1 wide.";

        return radii;
    }
    if (values.empty()) {
        radii.warning = GetId().GetString() + " has no widths, so its points are drawn 1 wide.";

        return radii;
    }
    if (values.size() != 1 && values.size() != pointCount) {
        radii.warning = GetId().GetString() + " has " + std::to_string(values.size()) + " widths for its " + std::to_string(pointCount)
            + " points, so its points are drawn 1 wide.";

        return radii;
    }
    radii.binding = values.size() == 1 ? UtilityScene::eColorBindingConstant : UtilityScene::eColorBindingVertex;
    radii.values = VtFloatArray(values.size());

    float* written = radii.values.data();

    for (std::size_t i = 0; i < values.size(); ++i) {
        if (haltedAt(i, stopped)) {
            *halted = true;

            return radii;
        }
        written[i] = 0.5f * values.cdata()[i];
    }

    return radii;
}

std::shared_ptr<UtilityScene::PointMotion>
UtilityPoints::sampleMotion(HdSceneDelegate* sceneDelegate,
                            const Radii& radii,
                            bool* countVaries) const
{
    const SdfPath& id = GetId();
    const GfVec2d shutter = utilityMotionShutter(*sceneDelegate->GetRenderIndex().GetRenderDelegate(), kUtilitySettingDeformationMotionBlur);

    *countVaries = false;
    if (!(shutter[1] > shutter[0])) {
        return nullptr;
    }
    const float open = static_cast<float>(shutter[0]);
    const float close = static_cast<float>(shutter[1]);
    HdTimeSampleArray<VtValue, 4> samples;
    std::vector<float> pointTimes;
    std::vector<VtVec3fArray> pointSamples;

    sceneDelegate->SamplePrimvar(id, HdTokens->points, open, close, &samples);
    for (std::size_t i = 0; i < samples.count; ++i) {
        VtVec3fArray points;

        if (!utilityConvertVec3fs(samples.values[i], &points) || points.size() != _points.size()) {
            *countVaries = true;

            return nullptr;
        }
        pointTimes.push_back(samples.times[i]);
        pointSamples.push_back(points);
    }

    std::vector<float> radiusTimes;
    std::vector<VtFloatArray> radiusSamples;

    // Radii in a warning's fallback stay as they are; others follow the widths the shutter samples.
    if (radii.warning.empty()) {
        HdTimeSampleArray<VtValue, 4> widths;

        sceneDelegate->SamplePrimvar(id, HdTokens->widths, open, close, &widths);
        for (std::size_t i = 0; i < widths.count; ++i) {
            VtFloatArray values;

            if (!utilityConvertFloats(widths.values[i], &values) || values.size() != radii.values.size()) {
                radiusTimes.clear();
                radiusSamples.clear();
                break;
            }
            for (float& value : values) {
                value *= 0.5f;
            }
            radiusTimes.push_back(widths.times[i]);
            radiusSamples.push_back(values);
        }
    }

    const bool pointsMove = !pointSamples.empty() && !sameElements(pointSamples);
    const bool radiiChange = !radiusSamples.empty() && !sameElements(radiusSamples);

    if (!pointsMove && !radiiChange) {
        return nullptr;
    }

    std::vector<float> times = pointsMove ? pointTimes : std::vector<float>();

    if (radiiChange) {
        times.insert(times.end(), radiusTimes.begin(), radiusTimes.end());
    }
    std::sort(times.begin(), times.end());
    times.erase(std::unique(times.begin(), times.end()), times.end());

    const std::shared_ptr<UtilityScene::PointMotion> motion = std::make_shared<UtilityScene::PointMotion>();

    for (const float time : times) {
        motion->times.push_back(time);
        motion->points.push_back(pointsMove ? sampleAt(pointTimes, pointSamples, time) : _points);
        if (radiiChange) {
            motion->radii.push_back(sampleAt(radiusTimes, radiusSamples, time));
        }
    }

    return motion;
}

bool
UtilityPoints::syncShape(HdSceneDelegate* sceneDelegate,
                         UtilityScene* scene,
                         const std::function<bool()>& stopped,
                         bool* countChanged)
{
    const SdfPath& id = GetId();
    VtVec3fArray points;

    if (!utilityConvertVec3fs(sceneDelegate->Get(id, HdTokens->points), &points)) {
        points = VtVec3fArray();
    }

    const bool widthsFound = utilityHasPrimvar(sceneDelegate, id, HdTokens->widths);
    bool halted = false;
    const Radii radii = radiiOf(widthsFound ? sceneDelegate->Get(id, HdTokens->widths) : VtValue(), points.size(), widthsFound, stopped, &halted);

    if (halted) {
        return false;
    }

    const VtVec3fArray previous = _points;
    const bool firstShape = !_shapeSynced;

    _points = points;

    bool countVaries = false;
    const std::shared_ptr<const UtilityScene::PointMotion> motion = sampleMotion(sceneDelegate, radii, &countVaries);

    *countChanged = firstShape || points.size() != previous.size();
    _shapeSynced = true;
    if (*countChanged) {
        scene->setPointTopology(_geometry, points, radii.binding, radii.values);
    } else {
        if (points != previous) {
            scene->setPoints(_geometry, points);
        }
        scene->setRadii(_geometry, radii.binding, radii.values);
    }
    scene->setWarning(_geometry, radii.warning);
    scene->setTopologyVaries(_geometry, countVaries);
    if (!utilitySamePointMotion(motion, _motion)) {
        scene->setPointMotion(_geometry, motion);
    }
    _motion = motion;

    return true;
}

bool
UtilityPoints::syncColors(HdSceneDelegate* sceneDelegate,
                          UtilityScene* scene,
                          const std::function<bool()>& stopped)
{
    const SdfPath& id = GetId();
    const std::size_t count = _points.size();
    bool (*convertColor)(const VtValue&, VtVec3fArray*) = &utilityConvertVec3fs;
    bool (*convertOpacity)(const VtValue&, VtFloatArray*) = &utilityConvertFloats;
    const PointChannel<GfVec3f> color = pullPointChannel<GfVec3f>(sceneDelegate, id, HdTokens->displayColor, count, GfVec3f(0.18f), convertColor);
    const PointChannel<float> opacity = pullPointChannel<float>(sceneDelegate, id, HdTokens->displayOpacity, count, 1.f, convertOpacity);
    VtVec4fArray colors;
    UtilityScene::ColorBinding binding = UtilityScene::eColorBindingConstant;

    if (color.perPoint || opacity.perPoint) {
        binding = UtilityScene::eColorBindingVertex;
        colors.resize(count);

        GfVec4f* out = colors.data();

        for (std::size_t p = 0; p < count; ++p) {
            if (haltedAt(p, stopped)) {
                return false;
            }
            out[p] = utilityStraightRGBA(channelValue(color, p), channelValue(opacity, p));
        }
    } else {
        colors = VtVec4fArray(1, utilityStraightRGBA(color.values.cdata()[0], opacity.values.cdata()[0]));
    }
    scene->setColors(_geometry, binding, colors, color.found, opacity.found);

    return true;
}

void
UtilityPoints::syncAovPrimvar(HdSceneDelegate* sceneDelegate,
                              UtilityScene* scene)
{
    const SdfPath& id = GetId();

    if (_aovPrimvar.IsEmpty() || !utilityHasPrimvar(sceneDelegate, id, _aovPrimvar)) {
        scene->setAovPrimvar(_geometry, false, UtilityScene::eColorBindingConstant, VtVec3fArray());

        return;
    }

    bool (*convert)(const VtValue&, VtVec3fArray*) = &utilityConvertAovPrimvar;
    const PointChannel<GfVec3f> channel = pullPointChannel<GfVec3f>(sceneDelegate, id, _aovPrimvar, _points.size(), GfVec3f(0.f), convert);

    if (!channel.found) {
        scene->setAovPrimvar(_geometry, false, UtilityScene::eColorBindingConstant, VtVec3fArray());

        return;
    }
    scene->setAovPrimvar(_geometry, true, channel.perPoint ? UtilityScene::eColorBindingVertex : UtilityScene::eColorBindingConstant, channel.values);
}

NATRON_NAMESPACE_EXIT
