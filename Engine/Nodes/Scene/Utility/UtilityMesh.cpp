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

#include "UtilityMesh.h"

#include <algorithm>
#include <cmath>
#include <functional>
#include <iterator>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <pxr/base/gf/half.h>
#include <pxr/base/gf/matrix4d.h>
#include <pxr/base/gf/range3d.h>
#include <pxr/base/gf/vec2d.h>
#include <pxr/base/gf/vec2f.h>
#include <pxr/base/gf/vec2h.h>
#include <pxr/base/gf/vec2i.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/base/gf/vec3f.h>
#include <pxr/base/gf/vec3h.h>
#include <pxr/base/gf/vec3i.h>
#include <pxr/base/gf/vec4d.h>
#include <pxr/base/gf/vec4f.h>
#include <pxr/base/gf/vec4h.h>
#include <pxr/base/gf/vec4i.h>
#include <pxr/imaging/hd/changeTracker.h>
#include <pxr/imaging/hd/extComputationUtils.h>
#include <pxr/imaging/hd/instancer.h>
#include <pxr/imaging/hd/meshSchema.h>
#include <pxr/imaging/hd/meshTopologySchema.h>
#include <pxr/imaging/hd/meshUtil.h>
#include <pxr/imaging/hd/primvarSchema.h>
#include <pxr/imaging/hd/primvarsSchema.h>
#include <pxr/imaging/hd/renderIndex.h>
#include <pxr/imaging/hd/sceneDelegate.h>
#include <pxr/imaging/hd/sceneIndex.h>
#include <pxr/imaging/hd/timeSampleArray.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/pxOsd/subdivTags.h>
#include <pxr/imaging/pxOsd/tokens.h>

#include "Engine/Nodes/Scene/Utility/UtilityDisplacement.h"
#include "Engine/Nodes/Scene/Utility/UtilityInstancer.h"
#include "Engine/Nodes/Scene/Utility/UtilityMaterial.h"
#include "Engine/Nodes/Scene/Utility/UtilityPrimvars.h"
#include "Engine/Nodes/Scene/Utility/UtilityProfile.h"
#include "Engine/Nodes/Scene/Utility/UtilityRenderDelegate.h"
#include "Engine/Nodes/Scene/Utility/UtilityTextures.h"

#include "mikktspace.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace {
const std::size_t kStopChunk = 1 << 14;

// Polled once a chunk, so a mesh smaller than one is never interrupted.
bool
haltedAt(std::size_t i,
         const UtilitySubdivSurfaces::StopCheck& stopped)
{
    return i > 0 && i % kStopChunk == 0 && stopped && stopped();
}

void
applyEdits(UtilityScene* scene,
           std::vector<std::function<void(UtilityScene*)>>* edits)
{
    for (const std::function<void(UtilityScene*)>& edit : *edits) {
        edit(scene);
    }
    edits->clear();
}

// Finer rates sort later: combining two channels takes the finer one's.
enum ChannelRate {
    eChannelRateConstant,
    eChannelRateUniform,
    eChannelRateVertex,
    eChannelRateCorner,
};

template <class T>
struct Channel {
    ChannelRate rate = eChannelRateConstant;
    VtArray<T> values;
    // False when values holds only the fallback, the primvar missing or unusable.
    bool found = false;
};

bool
convertChannel(const VtValue& value,
               VtVec3fArray* out)
{
    return utilityConvertVec3fs(value, out);
}

bool
convertChannel(const VtValue& value,
               VtFloatArray* out)
{
    return utilityConvertFloats(value, out);
}

bool
convertChannel(const VtValue& value,
               VtVec2fArray* out)
{
    return utilityConvertVec2fs(value, out);
}

HdType
channelType(const VtVec2fArray&)
{
    return HdTypeFloatVec2;
}

HdType
channelType(const VtVec3fArray&)
{
    return HdTypeFloatVec3;
}

HdType
channelType(const VtFloatArray&)
{
    return HdTypeFloat;
}

// A primvar of the wrong type or length falls back rather than reading past the array. *halted is
// set, and the channel is not to be used, when stopped turned true.
template <class T>
Channel<T>
pullChannel(HdSceneDelegate* sceneDelegate,
            const SdfPath& id,
            const TfToken& name,
            const HdMeshTopology& topology,
            std::size_t pointCount,
            std::size_t triangleCount,
            const T& fallback,
            const UtilitySubdivTessellation* subdiv,
            int faceVaryingChannel,
            const UtilitySubdivSurfaces::StopCheck& stopped,
            bool* halted,
            bool (*convert)(const VtValue&, VtArray<T>*))
{
    Channel<T> channel;

    channel.values = VtArray<T>(1, fallback);

    const HdInterpolation interpolations[] = { HdInterpolationConstant,
                                               HdInterpolationUniform,
                                               HdInterpolationVertex,
                                               HdInterpolationVarying,
                                               HdInterpolationFaceVarying };

    for (const HdInterpolation interpolation : interpolations) {
        const HdPrimvarDescriptorVector primvars = sceneDelegate->GetPrimvarDescriptors(id, interpolation);
        const bool found = std::any_of(primvars.begin(), primvars.end(), [&name](const HdPrimvarDescriptor& pv) { return pv.name == name; });

        if (!found) {
            continue;
        }
        VtArray<T> values;

        if (!convert(sceneDelegate->Get(id, name), &values)) {
            return channel;
        }
        switch (interpolation) {
        case HdInterpolationConstant:
            if (!values.empty()) {
                channel.rate = eChannelRateConstant;
                channel.values = values;
                channel.found = true;
            }
            break;
        case HdInterpolationUniform:
            if (values.size() == static_cast<std::size_t>(topology.GetNumFaces())) {
                channel.rate = eChannelRateUniform;
                channel.values = values;
                channel.found = true;
            }
            break;
        case HdInterpolationVertex:
        case HdInterpolationVarying:
            if (values.size() == pointCount) {
                const VtArray<T> refined = subdiv ? subdiv->interpolate(values, interpolation == HdInterpolationVarying, stopped) : values;

                if (refined.empty() && stopped && stopped()) {
                    *halted = true;

                    return channel;
                }
                if (!refined.empty()) {
                    channel.rate = eChannelRateVertex;
                    channel.values = refined;
                    channel.found = true;
                }
            }
            break;
        case HdInterpolationFaceVarying:
            if (subdiv) {
                VtIntArray indices;

                if (faceVaryingChannel >= 0 && convert(sceneDelegate->GetIndexedPrimvar(id, name, &indices), &values)) {
                    const VtArray<T> refined = subdiv->interpolateFaceVarying(faceVaryingChannel, values, stopped);
                    const VtVec3iArray& corners = subdiv->faceVaryingTriangles(faceVaryingChannel);

                    if (refined.empty() && stopped && stopped()) {
                        *halted = true;

                        return channel;
                    }

                    if (!refined.empty() && corners.size() == triangleCount) {
                        channel.rate = eChannelRateCorner;
                        channel.values.resize(triangleCount * 3);
                        T* out = channel.values.data();
                        for (std::size_t t = 0; t < triangleCount; ++t) {
                            if (haltedAt(t, stopped)) {
                                *halted = true;

                                return channel;
                            }
                            for (int corner = 0; corner < 3; ++corner) {
                                out[3 * t + corner] = refined.cdata()[corners.cdata()[t][corner]];
                            }
                        }
                        channel.found = true;
                    }
                }
            } else if (values.size() == static_cast<std::size_t>(topology.GetNumFaceVaryings())) {
                HdMeshUtil util(&topology, id);
                VtValue triangulated;
                const HdMeshComputationResult result = util.ComputeTriangulatedFaceVaryingPrimvar(values.cdata(), static_cast<int>(values.size()), channelType(values), &triangulated);

                if (result == HdMeshComputationResult::Unchanged) {
                    triangulated = VtValue(values);
                }
                if (result != HdMeshComputationResult::Error && triangulated.IsHolding<VtArray<T>>()
                    && triangulated.UncheckedGet<VtArray<T>>().size() == triangleCount * 3) {
                    channel.rate = eChannelRateCorner;
                    channel.values = triangulated.UncheckedGet<VtArray<T>>();
                    channel.found = true;
                }
            }
            break;
        default:
            break;
        }

        return channel;
    }

    return channel;
}

template <class T>
Channel<T>
pullChannel(HdSceneDelegate* sceneDelegate,
            const SdfPath& id,
            const TfToken& name,
            const HdMeshTopology& topology,
            std::size_t pointCount,
            std::size_t triangleCount,
            const T& fallback,
            const UtilitySubdivTessellation* subdiv,
            int faceVaryingChannel,
            const UtilitySubdivSurfaces::StopCheck& stopped,
            bool* halted)
{
    bool (*convert)(const VtValue&, VtArray<T>*) = &convertChannel;

    return pullChannel(sceneDelegate, id, name, topology, pointCount, triangleCount, fallback, subdiv, faceVaryingChannel, stopped, halted, convert);
}

template <class T>
const T&
sampleCorner(const Channel<T>& channel,
             int triangle,
             int corner,
             int face,
             int point)
{
    switch (channel.rate) {
    case eChannelRateUniform:
        return channel.values.cdata()[face];
    case eChannelRateVertex:
        return channel.values.cdata()[point];
    case eChannelRateCorner:
        return channel.values.cdata()[3 * triangle + corner];
    default:
        return channel.values.cdata()[0];
    }
}

float
floatValue(const VtValue& value,
           float fallback)
{
    if (value.IsHolding<float>()) {
        return value.UncheckedGet<float>();
    }
    if (value.IsHolding<VtFloatArray>() && !value.UncheckedGet<VtFloatArray>().empty()) {
        return value.UncheckedGet<VtFloatArray>()[0];
    }
    if (value.CanCast<float>()) {
        return VtValue::Cast<float>(value).UncheckedGet<float>();
    }

    return fallback;
}

bool
subdivisionEnabled(HdSceneDelegate* sceneDelegate)
{
    const VtValue enabled = VtValue::Cast<bool>(sceneDelegate->GetRenderIndex().GetRenderDelegate()->GetRenderSetting(TfToken(kUtilitySettingSubdivisionSurfaces)));

    return !enabled.IsEmpty() && enabled.UncheckedGet<bool>();
}

// What a subdivided mesh's next dice() has to do, each set by the sync that made it necessary and
// cleared once the dicing is handed to the scene.
enum DicePending : unsigned {
    kDiceRates = 1u << 0,
    kDiceEvaluation = 1u << 1,
    kDiceGeometry = 1u << 2,
    kDiceTopology = 1u << 3,
    kDiceNormals = 1u << 4,
    kDiceColors = 1u << 5,
    kDiceMaterial = 1u << 6,
    kDiceAov = 1u << 7,
    kDiceAll = (1u << 8) - 1,
};

// Every instance shares one dicing, and measuring each edge through thousands of instances would cost
// more than the dicing, so only the instances that can look largest are measured edge by edge; the
// rest bound the rates from their placement alone.
const std::size_t kDicingInstances = 4;

TfTokenVector
faceVaryingChannelNames(HdSceneDelegate* sceneDelegate,
                        const SdfPath& id,
                        const TfToken& stName,
                        const TfToken& unwrapName,
                        const TfToken& aovName)
{
    TfTokenVector names;

    for (const HdPrimvarDescriptor& pv : sceneDelegate->GetPrimvarDescriptors(id, HdInterpolationFaceVarying)) {
        if (pv.name == HdTokens->displayColor || pv.name == HdTokens->displayOpacity || pv.name == stName
            || (!unwrapName.IsEmpty() && pv.name == unwrapName) || (!aovName.IsEmpty() && pv.name == aovName)) {
            names.push_back(pv.name);
        }
    }

    return names;
}

int
channelIndex(const TfTokenVector& names,
             const TfToken& name)
{
    const auto it = std::find(names.begin(), names.end(), name);

    return it == names.end() ? -1 : static_cast<int>(it - names.begin());
}

bool
sameTextureRef(const UtilityTextureRef& a,
               const UtilityTextureRef& b)
{
    return a.asset == b.asset && a.scale == b.scale && a.bias == b.bias && a.fallback == b.fallback && a.uvScale == b.uvScale
        && a.uvTranslation == b.uvTranslation && a.uvRotationDegrees == b.uvRotationDegrees && a.wrapS == b.wrapS
        && a.wrapT == b.wrapT && a.colorSpace == b.colorSpace && a.firstChannel == b.firstChannel && a.primvar == b.primvar;
}

// The source a material displaces by; displaces is false for one that moves nothing, which leaves the limit
// surface and its normals exactly as evaluated.
UtilityDisplacementSource
displacementSource(const std::shared_ptr<const UtilityMaterialDesc>& material,
                   const UtilityTextureAsset* asset,
                   bool* displaces)
{
    if (!material) {
        *displaces = false;

        return UtilityDisplacementSource();
    }

    const UtilityDisplacementSource source = UtilityDisplacementSource::fromMaterial(*material, asset);

    *displaces = source.texture || (std::isfinite(source.constant) && source.constant != 0.f);

    return source;
}

// The values of a pulled channel for the kept triangles, bound like the colours; false when stopped.
template <class T>
bool
bindChannel(const Channel<T>& channel,
            const std::vector<int>& kept,
            const VtIntArray& allParams,
            const UtilitySubdivSurfaces::StopCheck& stopped,
            UtilityScene::ColorBinding* binding,
            VtArray<T>* values)
{
    switch (channel.rate) {
    case eChannelRateConstant:
        *binding = UtilityScene::eColorBindingConstant;
        *values = VtArray<T>(1, channel.values.cdata()[0]);
        break;
    case eChannelRateUniform:
        *binding = UtilityScene::eColorBindingTriangle;
        values->resize(kept.size());
        for (std::size_t t = 0; t < kept.size(); ++t) {
            if (haltedAt(t, stopped)) {
                return false;
            }
            (*values)[t] = sampleCorner(channel, kept[t], 0, HdMeshUtil::DecodeFaceIndexFromCoarseFaceParam(allParams.cdata()[kept[t]]), 0);
        }
        break;
    case eChannelRateVertex:
        *binding = UtilityScene::eColorBindingVertex;
        *values = channel.values;
        break;
    case eChannelRateCorner:
        *binding = UtilityScene::eColorBindingCorner;
        values->resize(kept.size() * 3);
        for (std::size_t t = 0; t < kept.size(); ++t) {
            if (haltedAt(t, stopped)) {
                return false;
            }
            for (int corner = 0; corner < 3; ++corner) {
                (*values)[t * 3 + corner] = sampleCorner(channel, kept[t], corner, 0, 0);
            }
        }
        break;
    }

    return true;
}

// Each channel's value per face-vertex; an unindexed primvar holds one value per face-vertex.
std::vector<VtIntArray>
faceVaryingChannelIndices(HdSceneDelegate* sceneDelegate,
                          const SdfPath& id,
                          const TfTokenVector& names)
{
    std::vector<VtIntArray> channels;

    for (const TfToken& name : names) {
        VtIntArray indices;
        const VtValue values = sceneDelegate->GetIndexedPrimvar(id, name, &indices);

        if (indices.empty()) {
            const std::size_t count = values.IsArrayValued() ? values.GetArraySize() : 0;

            indices.resize(count);
            for (std::size_t i = 0; i < count; ++i) {
                indices[i] = static_cast<int>(i);
            }
        }
        channels.push_back(indices);
    }

    return channels;
}

bool
variesWithin(const HdIntArrayDataSourceHandle& source,
             float open,
             float close)
{
    std::vector<HdSampledDataSource::Time> times;

    if (!source || !source->GetContributingSampleTimesForInterval(open, close, &times)) {
        return false;
    }
    const VtIntArray atFrame = source->GetTypedValue(0.f);

    return std::any_of(times.begin(), times.end(), [&source, &atFrame](HdSampledDataSource::Time t) { return source->GetTypedValue(t) != atFrame; });
}

VtIntArray
valueAt(const HdIntArrayDataSourceHandle& source,
        float time,
        const VtIntArray& fallback)
{
    return source ? source->GetTypedValue(time) : fallback;
}

} // anon namespace

UtilityMesh::UtilityMesh(const SdfPath& id)
    : HdMesh(id)
{
}

UtilityMesh::~UtilityMesh()
{
}

HdDirtyBits
UtilityMesh::GetInitialDirtyBitsMask() const
{
    return HdChangeTracker::Clean
        | HdChangeTracker::InitRepr
        | HdChangeTracker::DirtyPrimID
        | HdChangeTracker::DirtyPoints
        | HdChangeTracker::DirtyTopology
        | HdChangeTracker::DirtyTransform
        | HdChangeTracker::DirtyVisibility
        | HdChangeTracker::DirtyDisplayStyle
        | HdChangeTracker::DirtyPrimvar
        | HdChangeTracker::DirtyInstancer
        | HdChangeTracker::DirtyInstanceIndex
        | HdChangeTracker::DirtyMaterialId
        | HdChangeTracker::DirtyCategories;
}

HdDirtyBits
UtilityMesh::_PropagateDirtyBits(HdDirtyBits bits) const
{
    return bits;
}

void
UtilityMesh::_InitRepr(const TfToken& reprToken,
                       HdDirtyBits* /*dirtyBits*/)
{
    if (std::find_if(_reprs.begin(), _reprs.end(), _ReprComparator(reprToken)) == _reprs.end()) {
        _reprs.emplace_back(reprToken, HdReprSharedPtr());
    }
}

// Hydra updates a dirty tag even for a prim it will not sync, and that is the only call a prim whose
// purpose moved out of the tracked tags gets.
void
UtilityMesh::UpdateRenderTag(HdSceneDelegate* delegate,
                             HdRenderParam* renderParam)
{
    HdMesh::UpdateRenderTag(delegate, renderParam);
    if (_geometry) {
        static_cast<UtilityRenderParam*>(renderParam)->scene()->setRenderTag(_geometry, GetRenderTag());
    }
}

void
UtilityMesh::Sync(HdSceneDelegate* sceneDelegate,
                  HdRenderParam* renderParam,
                  HdDirtyBits* dirtyBits,
                  const TfToken& /*reprToken*/)
{
    const utilityProfile::Scope syncTimed(utilityProfile::Stage::MeshSync);
    const SdfPath& id = GetId();
    const HdDirtyBits bits = *dirtyBits;
    UtilityRenderParam* param = static_cast<UtilityRenderParam*>(renderParam);
    UtilityScene* scene = param->scene();
    const UtilitySubdivSurfaces::StopCheck stopped = [param]() { return param->isStopped(); };

    _aovPrimvar = param->aovPrimvar();
    // A stopped sync leaves nothing half made: the whole sync runs again once restarted.
    const auto syncAgain = [&]() {
        _contentSynced = false;
        param->syncAgain(id, (bits & HdChangeTracker::AllSceneDirtyBits) | HdChangeTracker::DirtyTopology | HdChangeTracker::DirtyPoints);
        *dirtyBits &= ~HdChangeTracker::AllSceneDirtyBits;
    };

    if (_geometry) {
        scene->setPrimId(_geometry, GetPrimId());
    } else {
        _geometry = scene->addGeometry(id, GetPrimId());
        scene->setAssetPath(_geometry, utilityAssetPath(sceneDelegate, id));
        _contentSynced = false;
        _transformMotion.reset();
    }
    utilityProfile::count(utilityProfile::Counter::MeshSync);
    scene->countPrimSync();
    // Other prims syncing meanwhile bump the version too, so this undercounts the unchanged syncs.
    const std::uint64_t versionBefore = utilityProfile::enabled() ? scene->version() : 0;
    scene->setRenderTag(_geometry, GetRenderTag());
    _UpdateVisibility(sceneDelegate, dirtyBits);
    if (!IsVisible()) {
        scene->setInstances(_geometry, std::vector<GfMatrix4d>());
        // A hidden mesh is not diced; showing it again builds its surfaces anew from the cache.
        param->removeDicedMesh(id);
        if (_subdivides || _surfaces) {
            // The scene holds the mesh diced, or the surfaces' cage, which Subdivision Surfaces being
            // turned off meanwhile would leave in place: being shown again rebuilds it all.
            _contentSynced = false;
            *dirtyBits |= HdChangeTracker::DirtyTopology | HdChangeTracker::DirtyPoints;
        }
        _subdivides = false;
        _surfaces.reset();
        _subdiv.reset();
        _edgeRates.clear();
        _cageFallback = false;
        _dicePending = 0;
        // Hydra skips an invisible prim until its visibility is dirtied again, then hands back
        // what is left here, so a hidden mesh costs nothing while it stays hidden.
        *dirtyBits &= ~(HdChangeTracker::DirtyVisibility | HdChangeTracker::NewRepr);

        return;
    }

    const std::size_t previousPointCount = _points.size();
    const VtVec3fArray previousPoints = _points;
    const bool wasMidShutter = _midShutter;
    // A mid-shutter mesh replaced the frame's points and topology, which are needed again to tell
    // whether the topology still varies.
    const HdDirtyBits pulled = _midShutter ? (bits | HdChangeTracker::DirtyPoints | HdChangeTracker::DirtyTopology) : bits;
    const bool pointsPulled = pullPoints(sceneDelegate, pulled);
    bool topologyDirty = false;

    // A replaced sublayer dirties every property it authors even when the new layer gives them the
    // old values: what comes back as the scene already holds it is not triangulated, diced or
    // handed to the scene again.
    if (HdChangeTracker::IsTopologyDirty(pulled, id)) {
        HdMeshTopology topology(GetMeshTopology(sceneDelegate), 0);

        // Hydra serves creases, corners and the interpolation rules apart from the topology.
        topology.SetSubdivTags(sceneDelegate->GetSubdivTags(id));
        topologyDirty = !_contentSynced || wasMidShutter || !(topology == _topology);
        _topology = topology;
        param->setSubdivisionScheme(id, _topology.GetScheme() != PxOsdOpenSubdivTokens->none);
    }
    if (bits & HdChangeTracker::DirtyMaterialId) {
        SetMaterialId(sceneDelegate->GetMaterialId(id));
        scene->setMaterialId(_geometry, GetMaterialId());
    }
    bool pointsDirty = false;

    // A topology that changes within the shutter is replaced by the shutter's middle one, and that
    // is the one to subdivide.
    if (pointsPulled || topologyDirty) {
        const std::shared_ptr<const UtilityScene::PointMotion> motion = samplePointMotion(sceneDelegate);

        topologyDirty = topologyDirty || _midShutter;
        pointsDirty = topologyDirty || !_contentSynced || wasMidShutter || _points != previousPoints || !utilitySamePointMotion(motion, _coarseMotion);
        _coarseMotion = motion;
    }

    const bool subdivides = subdivisionEnabled(sceneDelegate) && _topology.GetScheme() != PxOsdOpenSubdivTokens->none;

    // The dicing rate and the face-varying channels are primvars, and the material names the
    // texture coordinates' one.
    if (topologyDirty || subdivides != _subdivides || HdChangeTracker::IsDisplayStyleDirty(bits, id)
        || (bits & (HdChangeTracker::DirtyPrimvar | HdChangeTracker::DirtyMaterialId))) {
        const SubdivSync surfaces = syncSurfaces(sceneDelegate, param, subdivides, topologyDirty, stopped);

        if (surfaces == SubdivSync::Stopped) {
            syncAgain();

            return;
        }
        topologyDirty = surfaces == SubdivSync::Changed || topologyDirty;
    }

    const bool pointCountChanged = _points.size() != previousPointCount;
    const bool colorsDirty = topologyDirty || pointCountChanged
        || HdChangeTracker::IsPrimvarDirty(bits, id, HdTokens->displayColor)
        || HdChangeTracker::IsPrimvarDirty(bits, id, HdTokens->displayOpacity);
    const bool materialDirty = topologyDirty || pointCountChanged || (bits & (HdChangeTracker::DirtyMaterialId | HdChangeTracker::DirtyPrimvar));
    const bool aovDirty = topologyDirty || pointCountChanged || (bits & HdChangeTracker::DirtyPrimvar);

    if (_surfaces) {
        // The render pass dices the surfaces for its camera, and the scene gets the triangles and
        // their primvars from that.
        if (pointsDirty || topologyDirty) {
            _dicePending |= kDiceRates | kDiceEvaluation;
        }
        _dicePending |= (colorsDirty ? kDiceColors : 0u) | (materialDirty ? kDiceMaterial : 0u) | (aovDirty ? kDiceAov : 0u);
    } else {
        if (pointsDirty || topologyDirty) {
            if (topologyDirty) {
                // The kept list indexes the triangulation, so the same list can name other triangles.
                _kept.clear();
            }
            bool filterChanged = false;

            if (!filterTriangles(stopped, &filterChanged)) {
                syncAgain();

                return;
            }
            if (topologyDirty || filterChanged) {
                scene->setTopology(_geometry, scenePoints(), _triangles);
                topologyDirty = true;
            } else {
                scene->setPoints(_geometry, scenePoints());
            }
            scene->setTopologyVaries(_geometry, _midShutter);
            scene->setPointMotion(_geometry, _coarseMotion);
        }
        // Authored normals only follow the triangles they are bound to.
        const bool normalsDirty = topologyDirty || pointCountChanged || HdChangeTracker::IsPrimvarDirty(bits, id, HdTokens->normals);
        SceneEdits edits;

        if ((normalsDirty && !syncNormals(sceneDelegate, &edits, stopped))
            || (colorsDirty && !syncColors(sceneDelegate, &edits, stopped))
            || (materialDirty && !syncMaterial(sceneDelegate, &edits, stopped))
            || (aovDirty && !syncAovPrimvar(sceneDelegate, &edits, _aovPrimvar, stopped))) {
            syncAgain();

            return;
        }
        applyEdits(scene, &edits);
    }
    if (HdChangeTracker::IsTransformDirty(bits, id)) {
        _transform = sceneDelegate->GetTransform(id);
    }
    if (HdChangeTracker::IsVisibilityDirty(bits, id) || HdChangeTracker::IsTransformDirty(bits, id)
        || HdChangeTracker::IsInstancerDirty(bits, id) || HdChangeTracker::IsInstanceIndexDirty(bits, id)
        || (bits & HdChangeTracker::DirtyCategories)) {
        _UpdateInstancer(sceneDelegate, dirtyBits);
        syncInstances(sceneDelegate, scene);
        if (_surfaces) {
            _dicePending |= kDiceRates;
        }
    }
    if ((bits & HdChangeTracker::DirtyCategories) || HdChangeTracker::IsInstancerDirty(bits, id)) {
        scene->setCategories(_geometry, utilityPrimCategories(sceneDelegate, id, GetInstancerId()));
    }
    if (utilityProfile::enabled() && _contentSynced && (scene->version() == versionBefore)) {
        utilityProfile::count(utilityProfile::Counter::MeshSyncUnchanged);
    }
    _contentSynced = true;
    *dirtyBits &= ~HdChangeTracker::AllSceneDirtyBits;
}

void
UtilityMesh::Finalize(HdRenderParam* renderParam)
{
    UtilityRenderParam* param = static_cast<UtilityRenderParam*>(renderParam);

    param->removeDicedMesh(GetId());
    param->setSubdivisionScheme(GetId(), false);
    if (_geometry) {
        param->scene()->removeGeometry(_geometry);
        _geometry = 0;
    }
}

bool
UtilityMesh::dicePending() const
{
    return _dicePending != 0;
}

bool
UtilityMesh::diceChanges(const std::vector<int>& rates) const
{
    if (!_geometry) {
        return false;
    }

    return (_dicePending & ~static_cast<unsigned>(kDiceRates)) != 0 || (_surfaces && (rates != _edgeRates || (!_subdiv && !_cageFallback)));
}

std::vector<int>
UtilityMesh::dicingRates(const UtilityDicingCamera* camera,
                         UtilityDicingSettings settings,
                         const UtilitySubdivSurfaces::StopCheck& stopped) const
{
    if (!_surfaces) {
        return std::vector<int>();
    }
    settings.multiplier = _dicingMultiplier;
    settings.displacementBound = _displacement.bound;

    std::vector<VtVec3fArray> shapes(1, _points);

    if (_coarseMotion) {
        shapes.insert(shapes.end(), _coarseMotion->points.begin(), _coarseMotion->points.end());
    }

    const UtilityDicingTopology& topology = _surfaces->dicingTopology();
    const bool pixel = settings.space == UtilityDicingSpace::Pixel && camera && !camera->viewProjections.empty() && camera->width > 0 && camera->height > 0;
    std::vector<GfMatrix4d> transforms;
    // The most pixels a unit of the cage covers in any instance not measured edge by edge.
    double unmeasured = 0.;

    if (pixel) {
        const std::size_t instanceCount = _instanceTransforms.size();
        const auto eachPlacement = [this](std::size_t i, const auto& visit) {
            visit(_instanceTransforms[i]);
            if (_transformMotion) {
                for (const std::vector<GfMatrix4d>& sample : _transformMotion->transforms) {
                    if (i < sample.size()) {
                        visit(sample[i]);
                    }
                }
            }
        };
        std::vector<std::size_t> measured;

        if (instanceCount <= kDicingInstances) {
            for (std::size_t i = 0; i < instanceCount; ++i) {
                measured.push_back(i);
            }
        } else {
            GfRange3d bounds;

            for (const VtVec3fArray& shape : shapes) {
                for (const GfVec3f& p : shape) {
                    bounds.UnionWith(GfVec3d(p));
                }
            }

            const UtilityDicingBound bound(*camera, settings.offscreenScale, settings.displacementBound);
            std::vector<std::pair<double, std::size_t>> sizes;

            sizes.reserve(instanceCount);
            for (std::size_t i = 0; i < instanceCount; ++i) {
                if (haltedAt(i, stopped)) {
                    return std::vector<int>();
                }

                double size = 0.;

                eachPlacement(i, [&](const GfMatrix4d& transform) { size = std::max(size, bound(bounds, transform)); });
                sizes.emplace_back(size, i);
            }
            std::partial_sort(sizes.begin(), sizes.begin() + static_cast<std::ptrdiff_t>(kDicingInstances), sizes.end(),
                              [](const std::pair<double, std::size_t>& x, const std::pair<double, std::size_t>& y) { return x.first > y.first; });
            for (std::size_t k = 0; k < kDicingInstances; ++k) {
                measured.push_back(sizes[k].second);
            }
            for (std::size_t k = kDicingInstances; k < sizes.size(); ++k) {
                unmeasured = std::max(unmeasured, sizes[k].first);
            }
        }
        for (const std::size_t i : measured) {
            eachPlacement(i, [&](const GfMatrix4d& transform) { transforms.push_back(transform); });
        }
        if (transforms.empty()) {
            transforms.push_back(_transform);
        }
    } else {
        transforms.push_back(GfMatrix4d(1.));
    }

    std::vector<UtilityDicingMeshSample> samples;

    samples.reserve(shapes.size() * transforms.size());
    for (const VtVec3fArray& shape : shapes) {
        for (const GfMatrix4d& transform : transforms) {
            UtilityDicingMeshSample sample;

            sample.points = shape;
            sample.transform = transform;
            samples.push_back(sample);
        }
    }

    std::vector<int> rates = UtilityDicing::edgeRates(topology.edgeVertices, samples, camera, settings, &topology);

    if (unmeasured > 0.) {
        const double length = static_cast<double>(settings.rate) * static_cast<double>(settings.multiplier);

        for (std::size_t e = 0; e < rates.size(); ++e) {
            const GfVec2i& ends = topology.edgeVertices.cdata()[e];
            double longest = 0.;

            for (const VtVec3fArray& shape : shapes) {
                if (ends[0] >= 0 && ends[1] >= 0 && static_cast<std::size_t>(ends[0]) < shape.size() && static_cast<std::size_t>(ends[1]) < shape.size()) {
                    longest = std::max(longest, static_cast<double>((shape.cdata()[ends[1]] - shape.cdata()[ends[0]]).GetLength()));
                }
            }
            rates[e] = std::max(rates[e], UtilityDicing::quantize(longest * unmeasured / length, settings.maxLevel));
        }
    }

    return rates;
}

std::size_t
UtilityMesh::estimateTriangles(const std::vector<int>& rates) const
{
    return _surfaces ? UtilityDicing::estimateTriangles(_surfaces->dicingTopology(), rates) : 0;
}

bool
UtilityMesh::evaluateMotion(const UtilitySubdivTessellation& tessellation,
                            const UtilitySubdivSurfaces::StopCheck& stopped,
                            std::shared_ptr<const UtilityScene::PointMotion>* motion) const
{
    motion->reset();
    if (!_coarseMotion) {
        return true;
    }

    const std::shared_ptr<UtilityScene::PointMotion> refined = std::make_shared<UtilityScene::PointMotion>();

    refined->times = _coarseMotion->times;
    for (const VtVec3fArray& coarse : _coarseMotion->points) {
        VtVec3fArray limit;
        VtVec3fArray normals;

        if (!tessellation.evaluate(coarse, &limit, &normals, stopped)) {
            return false;
        }
        refined->points.push_back(limit);
        refined->normals.push_back(normals);
    }
    *motion = refined;

    return true;
}

bool
UtilityMesh::dice(HdSceneDelegate* sceneDelegate,
                  HdRenderParam* renderParam,
                  const std::vector<int>& rates)
{
    UtilityRenderParam* param = static_cast<UtilityRenderParam*>(renderParam);
    const UtilitySubdivSurfaces::StopCheck stopped = [param]() { return param->isStopped(); };
    const unsigned pendingBefore = _dicePending;

    _dicePending &= ~kDiceRates;
    if (!_geometry || (!_surfaces && !_dicePending)) {
        return true;
    }

    const UtilitySubdivTessellationPtr subdivBefore = _subdiv;
    const std::vector<int> edgeRatesBefore = _edgeRates;
    const bool cageFallbackBefore = _cageFallback;
    const VtVec3fArray refinedPointsBefore = _refinedPoints;
    const VtVec3fArray normalsBefore = _normals;
    const std::shared_ptr<const UtilityScene::PointMotion> refinedMotionBefore = _refinedMotion;
    const VtVec3iArray allTrianglesBefore = _allTriangles;
    const VtIntArray allParamsBefore = _allParams;
    const VtVec3iArray trianglesBefore = _triangles;
    const std::vector<int> keptBefore = _kept;
    const auto halt = [&]() {
        _dicePending = pendingBefore;
        _subdiv = subdivBefore;
        _edgeRates = edgeRatesBefore;
        _cageFallback = cageFallbackBefore;
        _refinedPoints = refinedPointsBefore;
        _normals = normalsBefore;
        _refinedMotion = refinedMotionBefore;
        _allTriangles = allTrianglesBefore;
        _allParams = allParamsBefore;
        _triangles = trianglesBefore;
        _kept = keptBefore;

        return false;
    };
    const UtilityScene::GeometryId geometry = _geometry;
    SceneEdits edits;

    if (_surfaces && (rates != _edgeRates || (!_subdiv && !_cageFallback))) {
        std::string error;
        UtilitySubdivSurfaces::Outcome outcome = UtilitySubdivSurfaces::Outcome::Failed;
        const UtilitySubdivTessellationPtr tessellation = UtilitySubdivTessellation::make(_surfaces, rates, std::vector<int>(), stopped, &outcome, &error);

        if (outcome == UtilitySubdivSurfaces::Outcome::Stopped) {
            return halt();
        }
        if (tessellation) {
            VtVec3fArray points;
            VtVec3fArray normals;
            std::shared_ptr<const UtilityScene::PointMotion> motion;

            if (!tessellation->evaluate(_points, &points, &normals, stopped) || !evaluateMotion(*tessellation, stopped, &motion)
                || !displace(sceneDelegate, *tessellation, stopped, &points, &normals, &motion)) {
                return halt();
            }

            const VtIntArray& coarseFaces = tessellation->coarseFaces();
            VtIntArray params(coarseFaces.size());
            int* out = params.data();

            for (std::size_t t = 0; t < coarseFaces.size(); ++t) {
                if (haltedAt(t, stopped)) {
                    return halt();
                }
                out[t] = HdMeshUtil::EncodeCoarseFaceParam(coarseFaces.cdata()[t], false);
            }
            if (_cageFallback) {
                edits.push_back([geometry](UtilityScene* scene) { scene->setWarning(geometry, std::string()); });
            }
            _subdiv = tessellation;
            _cageFallback = false;
            _refinedPoints = points;
            _normals = normals;
            _refinedMotion = motion;
            _allTriangles = tessellation->triangles();
            _allParams = params;
        } else {
            // What fails is the dicing at these rates, as when it would make more points than a mesh
            // can index, so the surfaces are kept for other rates to try, the cage standing in.
            const std::string warning = GetId().GetString() + ": rendered unrefined, " + error;

            edits.push_back([geometry, warning](UtilityScene* scene) { scene->setWarning(geometry, warning); });
            _subdiv.reset();
            _cageFallback = true;
            _refinedPoints = VtVec3fArray();
            _normals = VtVec3fArray();
            _refinedMotion.reset();

            const HdMeshUtil util(&_topology, GetId());

            util.ComputeTriangleIndices(&_allTriangles, &_allParams);
        }
        _edgeRates = rates;
        // The kept list indexes the triangulation, so the same list can name other triangles.
        _kept.clear();
        _dicePending = (_dicePending & ~kDiceEvaluation) | kDiceGeometry | kDiceTopology | kDiceNormals | kDiceColors | kDiceMaterial | kDiceAov;
    } else if (_dicePending & kDiceEvaluation) {
        if (_subdiv) {
            VtVec3fArray points;
            VtVec3fArray normals;
            std::shared_ptr<const UtilityScene::PointMotion> motion;

            if (!_subdiv->evaluate(_points, &points, &normals, stopped) || !evaluateMotion(*_subdiv, stopped, &motion)
                || !displace(sceneDelegate, *_subdiv, stopped, &points, &normals, &motion)) {
                return halt();
            }
            _refinedPoints = points;
            _normals = normals;
            _refinedMotion = motion;
        }
        _dicePending = (_dicePending & ~kDiceEvaluation) | kDiceGeometry | kDiceNormals;
    }
    if (_dicePending & kDiceGeometry) {
        bool filterChanged = false;

        if (!filterTriangles(stopped, &filterChanged)) {
            return halt();
        }

        const VtVec3fArray points = scenePoints();
        const bool varies = _midShutter;
        const std::shared_ptr<const UtilityScene::PointMotion> motion = _subdiv ? _refinedMotion : _coarseMotion;

        if ((_dicePending & kDiceTopology) || filterChanged) {
            const VtVec3iArray triangles = _triangles;

            edits.push_back([geometry, points, triangles](UtilityScene* scene) { scene->setTopology(geometry, points, triangles); });
        } else {
            edits.push_back([geometry, points](UtilityScene* scene) { scene->setPoints(geometry, points); });
        }
        edits.push_back([geometry, varies, motion](UtilityScene* scene) {
            scene->setTopologyVaries(geometry, varies);
            scene->setPointMotion(geometry, motion);
        });
    }
    if (((_dicePending & kDiceNormals) && !syncNormals(sceneDelegate, &edits, stopped))
        || ((_dicePending & kDiceColors) && !syncColors(sceneDelegate, &edits, stopped))
        || ((_dicePending & kDiceMaterial) && !syncMaterial(sceneDelegate, &edits, stopped))
        || ((_dicePending & kDiceAov) && !syncAovPrimvar(sceneDelegate, &edits, _aovPrimvar, stopped))) {
        return halt();
    }
    applyEdits(param->scene(), &edits);
    _dicePending = 0;
    _displaced = _displacement;

    return true;
}

bool
UtilityMesh::syncDisplacement(HdRenderParam* renderParam)
{
    UtilityRenderParam* param = static_cast<UtilityRenderParam*>(renderParam);
    UtilityScene* scene = param->scene();
    Displacement next;

    if (!GetMaterialId().IsEmpty()) {
        next.material = scene->material(GetMaterialId());
    }
    if (next.material) {
        const UtilityMaterialDesc& material = *next.material;

        if (material.kind == UtilityMaterialDesc::eKindPreviewSurface && material.displacementTexture && scene->textures()) {
            const UtilityTextureRef& ref = *material.displacementTexture;

            if (!ref.asset.empty()) {
                next.asset = scene->textures()->acquire(ref.asset, ref.colorSpace, &param->stopFlag());
                if (!next.asset && param->isStopped()) {
                    return false;
                }
                // The sampler would otherwise build a tile's mips on its first coarse read, inside the
                // displacement, where nothing could stop the build.
                if (next.asset) {
                    for (const UtilityTextureImageConstPtr& tile : next.asset->tiles) {
                        if (tile && tile->levels > 1 && !tile->mips(&param->stopFlag())) {
                            return false;
                        }
                    }
                }
            }
        }

        bool displaces = false;
        const UtilityDisplacementSource source = displacementSource(next.material, next.asset.get(), &displaces);

        next.bound = displaces ? utilityDisplacementBound(source) : 0.f;
    }
    if (!sameDisplacement(next, _displaced)) {
        _dicePending |= kDiceRates | kDiceEvaluation;
    }
    _displacement = next;

    return true;
}

bool
UtilityMesh::sameDisplacement(const Displacement& a,
                              const Displacement& b)
{
    bool aDisplaces = false;
    bool bDisplaces = false;
    const UtilityDisplacementSource x = displacementSource(a.material, a.asset.get(), &aDisplaces);
    const UtilityDisplacementSource y = displacementSource(b.material, b.asset.get(), &bDisplaces);

    if (!aDisplaces || !bDisplaces) {
        return aDisplaces == bDisplaces;
    }
    if (!x.texture || !y.texture) {
        return !x.texture && !y.texture && x.constant == y.constant;
    }

    return sameTextureRef(*x.texture, *y.texture) && x.asset == y.asset;
}

bool
UtilityMesh::displace(HdSceneDelegate* sceneDelegate,
                      const UtilitySubdivTessellation& tessellation,
                      const UtilitySubdivSurfaces::StopCheck& stopped,
                      VtVec3fArray* points,
                      VtVec3fArray* normals,
                      std::shared_ptr<const UtilityScene::PointMotion>* motion) const
{
    bool displaces = false;
    const UtilityDisplacementSource source = displacementSource(_displacement.material, _displacement.asset.get(), &displaces);

    if (!displaces) {
        return true;
    }

    const VtVec3iArray& triangles = tessellation.triangles();
    UtilityDisplacementSt st;

    if (source.texture) {
        const TfToken name = stPrimvarName(sceneDelegate);
        bool halted = false;
        const Channel<GfVec2f> channel = pullChannel<GfVec2f>(sceneDelegate, GetId(), name, _topology, _points.size(), triangles.size(), GfVec2f(0.f), &tessellation, channelIndex(_channelNames, name), stopped, &halted);

        if (halted) {
            return false;
        }
        if (channel.found) {
            switch (channel.rate) {
            case eChannelRateConstant:
                st.binding = UtilityScene::eColorBindingConstant;
                st.values = VtVec2fArray(1, channel.values.cdata()[0]);
                break;
            case eChannelRateUniform: {
                const VtIntArray& coarseFaces = tessellation.coarseFaces();

                if (coarseFaces.size() == triangles.size()) {
                    st.binding = UtilityScene::eColorBindingTriangle;
                    st.values.resize(triangles.size());
                    for (std::size_t t = 0; t < triangles.size(); ++t) {
                        if (haltedAt(t, stopped)) {
                            return false;
                        }

                        const int face = coarseFaces.cdata()[t];

                        if (face < 0 || static_cast<std::size_t>(face) >= channel.values.size()) {
                            st.values = VtVec2fArray();
                            break;
                        }
                        st.values[t] = channel.values.cdata()[face];
                    }
                }
                break;
            }
            case eChannelRateVertex:
                st.binding = UtilityScene::eColorBindingVertex;
                st.values = channel.values;
                break;
            case eChannelRateCorner:
                st.binding = UtilityScene::eColorBindingCorner;
                st.values = channel.values;
                break;
            }
        }
    }

    UtilityDisplaced displaced;

    if (!utilityDisplace(*points, *normals, *motion, triangles, st, source, stopped, &displaced)) {
        return false;
    }
    *points = displaced.points;
    *normals = displaced.normals;
    *motion = displaced.motion;

    return true;
}

UtilityMesh::SubdivSync
UtilityMesh::syncSurfaces(HdSceneDelegate* sceneDelegate,
                          UtilityRenderParam* param,
                          bool subdivides,
                          bool topologyChanged,
                          const UtilitySubdivSurfaces::StopCheck& stopped)
{
    const SdfPath& id = GetId();
    float multiplier = 1.f;

    if (subdivides) {
        const TfToken primvar(kUtilityPrimvarDicingRate);

        for (const HdPrimvarDescriptor& pv : sceneDelegate->GetPrimvarDescriptors(id, HdInterpolationConstant)) {
            if (pv.name == primvar) {
                multiplier = floatValue(sceneDelegate->Get(id, primvar), 1.f);
            }
        }
        if (!(multiplier > 0.f) || !std::isfinite(multiplier)) {
            multiplier = 1.f;
        }
    }
    if (multiplier != _dicingMultiplier) {
        _dicingMultiplier = multiplier;
        _dicePending |= kDiceRates;
    }

    TfTokenVector faceVaryingNames = subdivides ? faceVaryingChannelNames(sceneDelegate, id, stPrimvarName(sceneDelegate), unwrapPrimvarName(sceneDelegate), _aovPrimvar) : TfTokenVector();
    std::vector<VtIntArray> faceVaryingIndices = faceVaryingChannelIndices(sceneDelegate, id, faceVaryingNames);

    // A malformed primvar loses its own channel only; the others are still diced.
    for (std::size_t i = faceVaryingNames.size(); i-- > 0;) {
        if (!UtilitySubdivSurfaces::faceVaryingChannelFits(_topology.GetPxOsdMeshTopology(), faceVaryingIndices[i])) {
            faceVaryingNames.erase(faceVaryingNames.begin() + static_cast<std::ptrdiff_t>(i));
            faceVaryingIndices.erase(faceVaryingIndices.begin() + static_cast<std::ptrdiff_t>(i));
        }
    }

    if (!topologyChanged && subdivides == _subdivides && faceVaryingNames == _faceVaryingNames && faceVaryingIndices == _faceVaryingIndices) {
        return SubdivSync::Unchanged;
    }

    std::string warning;
    UtilitySubdivSurfacesPtr surfaces;
    TfTokenVector channelNames = faceVaryingNames;

    if (subdivides) {
        std::string error;
        UtilitySubdivSurfaces::Outcome outcome = UtilitySubdivSurfaces::Outcome::Failed;

        surfaces = UtilitySubdivSurfaces::get(_topology.GetPxOsdMeshTopology(), faceVaryingIndices, stopped, &outcome, &error);
        if (outcome == UtilitySubdivSurfaces::Outcome::Failed && !faceVaryingIndices.empty()) {
            // Face-varying data OpenSubdiv still rejects should cost the channels, not the surfaces;
            // _faceVaryingNames keeps them so that an unchanged mesh is not built again.
            channelNames.clear();
            surfaces = UtilitySubdivSurfaces::get(_topology.GetPxOsdMeshTopology(), std::vector<VtIntArray>(), stopped, &outcome, &error);
        }
        if (outcome == UtilitySubdivSurfaces::Outcome::Stopped) {
            return SubdivSync::Stopped;
        }
        if (!surfaces) {
            warning = id.GetString() + ": rendered unrefined, " + error;
        }
    }
    _subdivides = subdivides;
    _faceVaryingNames = faceVaryingNames;
    _faceVaryingIndices = faceVaryingIndices;
    _channelNames = surfaces ? channelNames : TfTokenVector();
    _surfaces = surfaces;
    _subdiv.reset();
    _edgeRates.clear();
    _cageFallback = false;
    _refinedPoints = VtVec3fArray();
    _normals = VtVec3fArray();
    _refinedMotion.reset();
    if (_surfaces) {
        _dicePending = kDiceAll;
        param->addDicedMesh(id, this);
    } else {
        _dicePending = 0;
        param->removeDicedMesh(id);

        const HdMeshUtil util(&_topology, id);

        util.ComputeTriangleIndices(&_allTriangles, &_allParams);
    }
    param->scene()->setWarning(_geometry, warning);

    return SubdivSync::Changed;
}

const VtVec3fArray&
UtilityMesh::scenePoints() const
{
    return _subdiv ? _refinedPoints : _points;
}

bool
UtilityMesh::pullPoints(HdSceneDelegate* sceneDelegate,
                        HdDirtyBits dirtyBits)
{
    const SdfPath& id = GetId();

    if (!HdChangeTracker::IsPrimvarDirty(dirtyBits, id, HdTokens->points)) {
        return false;
    }
    for (std::size_t i = 0; i < HdInterpolationCount; ++i) {
        for (const HdExtComputationPrimvarDescriptor& pv : sceneDelegate->GetExtComputationPrimvarDescriptors(id, static_cast<HdInterpolation>(i))) {
            if (pv.name == HdTokens->points) {
                const HdExtComputationUtils::ValueStore values = HdExtComputationUtils::GetComputedPrimvarValues({ pv }, sceneDelegate);
                const auto it = values.find(pv.name);

                _points = it == values.end() ? VtVec3fArray() : it->second.GetWithDefault<VtVec3fArray>();
                _pointsComputed = true;

                return true;
            }
        }
    }
    _points = sceneDelegate->Get(id, HdTokens->points).GetWithDefault<VtVec3fArray>();
    _pointsComputed = false;

    return true;
}

// Computed points (skinning and the like) give no samples over an interval, so they do not deform
// within the shutter. A mesh whose topology changes within it cannot be interpolated, so it stays
// still as it is at the shutter's middle, the time the rest of the scene is centred on.
std::shared_ptr<UtilityScene::PointMotion>
UtilityMesh::samplePointMotion(HdSceneDelegate* sceneDelegate)
{
    const SdfPath& id = GetId();
    const GfVec2d shutter = utilityMotionShutter(*sceneDelegate->GetRenderIndex().GetRenderDelegate(), kUtilitySettingDeformationMotionBlur);

    _midShutter = false;
    if (!(shutter[1] > shutter[0]) || _pointsComputed) {
        return nullptr;
    }
    const float open = static_cast<float>(shutter[0]);
    const float close = static_cast<float>(shutter[1]);
    HdTimeSampleArray<VtValue, 4> samples;
    std::shared_ptr<UtilityScene::PointMotion> motion = std::make_shared<UtilityScene::PointMotion>();
    bool topologyVaries = false;

    sceneDelegate->SamplePrimvar(id, HdTokens->points, open, close, &samples);
    for (std::size_t i = 0; i < samples.count; ++i) {
        const VtVec3fArray points = samples.values[i].GetWithDefault<VtVec3fArray>();

        if (points.size() != _points.size()) {
            topologyVaries = true;
            break;
        }
        motion->times.push_back(samples.times[i]);
        motion->points.push_back(points);
    }

    const HdContainerDataSourceHandle prim = utilityPrimSource(sceneDelegate, id);
    const HdMeshTopologySchema topology = HdMeshSchema::GetFromParent(prim).GetTopology();
    const HdIntArrayDataSourceHandle counts = topology.GetFaceVertexCounts();
    const HdIntArrayDataSourceHandle indices = topology.GetFaceVertexIndices();

    topologyVaries = topologyVaries || variesWithin(counts, open, close) || variesWithin(indices, open, close);
    if (topologyVaries) {
        const float middle = 0.5f * (open + close);
        const HdSampledDataSourceHandle points = HdPrimvarsSchema::GetFromParent(prim).GetPrimvar(HdTokens->points).GetPrimvarValue();

        if (points) {
            _points = points->GetValue(middle).GetWithDefault<VtVec3fArray>();
        }
        const PxOsdSubdivTags& frameTags = _topology.GetSubdivTags();
        // Creases and corners name the frame's vertices, which the middle topology need not share;
        // the interpolation rules hold for any topology.
        PxOsdSubdivTags rules;

        rules.SetVertexInterpolationRule(frameTags.GetVertexInterpolationRule());
        rules.SetFaceVaryingInterpolationRule(frameTags.GetFaceVaryingInterpolationRule());
        rules.SetCreaseMethod(frameTags.GetCreaseMethod());
        rules.SetTriangleSubdivision(frameTags.GetTriangleSubdivision());
        _topology = HdMeshTopology(_topology.GetScheme(), _topology.GetOrientation(), valueAt(counts, middle, _topology.GetFaceVertexCounts()),
                                   valueAt(indices, middle, _topology.GetFaceVertexIndices()),
                                   valueAt(topology.GetHoleIndices(), middle, _topology.GetHoleIndices()), 0);
        _topology.SetSubdivTags(rules);
        _midShutter = true;

        return nullptr;
    }
    const bool moves = std::any_of(motion->points.begin(), motion->points.end(), [&motion](const VtVec3fArray& points) { return points != motion->points.front(); });

    return moves ? motion : nullptr;
}

// A triangle with no area has no normal, and one NaN vertex would poison the bounds of whatever
// acceleration structure is built over it, so neither reaches the scene. An unchanged list lets a
// points edit stay a refit.
bool
UtilityMesh::filterTriangles(const UtilitySubdivSurfaces::StopCheck& stopped,
                             bool* changed)
{
    const VtVec3fArray& scene = scenePoints();
    const std::size_t pointCount = scene.size();
    const GfVec3f* points = scene.cdata();
    const GfVec3i* all = _allTriangles.cdata();
    std::vector<int> kept;

    *changed = false;
    kept.reserve(_allTriangles.size());
    for (std::size_t t = 0; t < _allTriangles.size(); ++t) {
        if (haltedAt(t, stopped)) {
            return false;
        }
        const GfVec3i& triangle = all[t];
        const bool inRange = triangle[0] >= 0 && triangle[1] >= 0 && triangle[2] >= 0
            && static_cast<std::size_t>(triangle[0]) < pointCount
            && static_cast<std::size_t>(triangle[1]) < pointCount
            && static_cast<std::size_t>(triangle[2]) < pointCount;

        if (!inRange || triangle[0] == triangle[1] || triangle[1] == triangle[2] || triangle[0] == triangle[2]) {
            continue;
        }
        const GfVec3d a(points[triangle[0]]);
        const GfVec3d cross = GfCross(GfVec3d(points[triangle[1]]) - a, GfVec3d(points[triangle[2]]) - a);
        const double areaSquared = cross.GetLengthSq();

        if (std::isfinite(areaSquared) && areaSquared > 0.) {
            kept.push_back(static_cast<int>(t));
        }
    }
    if (kept == _kept && _triangles.size() == kept.size()) {
        return true;
    }
    VtVec3iArray triangles(kept.size());
    GfVec3i* out = triangles.data();

    for (std::size_t t = 0; t < kept.size(); ++t) {
        if (haltedAt(t, stopped)) {
            return false;
        }
        out[t] = all[kept[t]];
    }
    _kept.swap(kept);
    _triangles = triangles;
    *changed = true;

    return true;
}

bool
UtilityMesh::syncColors(HdSceneDelegate* sceneDelegate,
                        SceneEdits* edits,
                        const UtilitySubdivSurfaces::StopCheck& stopped)
{
    const SdfPath& id = GetId();
    bool halted = false;
    const Channel<GfVec3f> color = pullChannel<GfVec3f>(sceneDelegate, id, HdTokens->displayColor, _topology, _points.size(), _allTriangles.size(), GfVec3f(0.18f), _subdiv.get(), channelIndex(_channelNames, HdTokens->displayColor), stopped, &halted);
    const Channel<float> opacity = pullChannel<float>(sceneDelegate, id, HdTokens->displayOpacity, _topology, _points.size(), _allTriangles.size(), 1.f, _subdiv.get(), channelIndex(_channelNames, HdTokens->displayOpacity), stopped, &halted);

    if (halted) {
        return false;
    }

    const ChannelRate rate = std::max(color.rate, opacity.rate);
    const bool mixedFinerRates = (color.rate == eChannelRateUniform && opacity.rate == eChannelRateVertex)
        || (color.rate == eChannelRateVertex && opacity.rate == eChannelRateUniform);
    const auto faceOf = [this](std::size_t t) {
        return HdMeshUtil::DecodeFaceIndexFromCoarseFaceParam(_allParams.cdata()[_kept[t]]);
    };
    VtVec4fArray colors;
    UtilityScene::ColorBinding binding = UtilityScene::eColorBindingConstant;

    if (rate == eChannelRateConstant) {
        colors = VtVec4fArray(1, utilityStraightRGBA(color.values.cdata()[0], opacity.values.cdata()[0]));
    } else if (rate == eChannelRateUniform) {
        binding = UtilityScene::eColorBindingTriangle;
        colors.resize(_kept.size());
        GfVec4f* out = colors.data();
        for (std::size_t t = 0; t < _kept.size(); ++t) {
            if (haltedAt(t, stopped)) {
                return false;
            }
            const int face = faceOf(t);

            out[t] = utilityStraightRGBA(sampleCorner(color, _kept[t], 0, face, 0), sampleCorner(opacity, _kept[t], 0, face, 0));
        }
    } else if (rate == eChannelRateVertex && !mixedFinerRates) {
        binding = UtilityScene::eColorBindingVertex;
        colors.resize(scenePoints().size());
        GfVec4f* out = colors.data();
        for (std::size_t p = 0; p < colors.size(); ++p) {
            if (haltedAt(p, stopped)) {
                return false;
            }
            out[p] = utilityStraightRGBA(sampleCorner(color, 0, 0, 0, static_cast<int>(p)), sampleCorner(opacity, 0, 0, 0, static_cast<int>(p)));
        }
    } else {
        binding = UtilityScene::eColorBindingCorner;
        colors.resize(_kept.size() * 3);
        GfVec4f* out = colors.data();
        const GfVec3i* triangles = _triangles.cdata();
        for (std::size_t t = 0; t < _kept.size(); ++t) {
            if (haltedAt(t, stopped)) {
                return false;
            }
            const int face = faceOf(t);

            for (int corner = 0; corner < 3; ++corner) {
                const int point = triangles[t][corner];

                out[t * 3 + corner] = utilityStraightRGBA(sampleCorner(color, _kept[t], corner, face, point), sampleCorner(opacity, _kept[t], corner, face, point));
            }
        }
    }
    const UtilityScene::GeometryId geometry = _geometry;
    const bool hasColor = color.found;
    const bool hasOpacity = opacity.found;

    edits->push_back([geometry, binding, colors, hasColor, hasOpacity](UtilityScene* scene) { scene->setColors(geometry, binding, colors, hasColor, hasOpacity); });

    return true;
}

// A refinement's limit normals, else the authored ones normalised; none, for faceted shading, when
// the refinement is not smooth or the mesh has no usable normals.
bool
UtilityMesh::syncNormals(HdSceneDelegate* sceneDelegate,
                         SceneEdits* edits,
                         const UtilitySubdivSurfaces::StopCheck& stopped)
{
    const UtilityScene::GeometryId geometry = _geometry;
    const auto setNormals = [geometry, edits](UtilityScene::ColorBinding binding, const VtVec3fArray& normals) {
        edits->push_back([geometry, binding, normals](UtilityScene* scene) { scene->setNormals(geometry, binding, normals); });
    };

    if (_subdiv) {
        setNormals(UtilityScene::eColorBindingVertex, _normals);

        return true;
    }

    const SdfPath& id = GetId();
    bool halted = false;
    const Channel<GfVec3f> authored = pullChannel<GfVec3f>(sceneDelegate, id, HdTokens->normals, _topology, _points.size(), _allTriangles.size(), GfVec3f(0.f), nullptr, -1, stopped, &halted);

    if (halted) {
        return false;
    }
    if (!authored.found) {
        setNormals(UtilityScene::eColorBindingVertex, VtVec3fArray());

        return true;
    }

    const auto unit = [](const GfVec3f& n) {
        const float length = n.GetLength();

        return length > 0.f && std::isfinite(length) ? n / length : GfVec3f(0.f);
    };
    VtVec3fArray normals;
    UtilityScene::ColorBinding binding = UtilityScene::eColorBindingConstant;

    switch (authored.rate) {
    case eChannelRateConstant:
        normals = VtVec3fArray(1, unit(authored.values.cdata()[0]));
        break;
    case eChannelRateUniform:
        binding = UtilityScene::eColorBindingTriangle;
        normals.resize(_kept.size());
        for (std::size_t t = 0; t < _kept.size(); ++t) {
            if (haltedAt(t, stopped)) {
                return false;
            }
            normals[t] = unit(sampleCorner(authored, _kept[t], 0, HdMeshUtil::DecodeFaceIndexFromCoarseFaceParam(_allParams.cdata()[_kept[t]]), 0));
        }
        break;
    case eChannelRateVertex:
        binding = UtilityScene::eColorBindingVertex;
        normals.resize(authored.values.size());
        for (std::size_t p = 0; p < normals.size(); ++p) {
            if (haltedAt(p, stopped)) {
                return false;
            }
            normals[p] = unit(authored.values.cdata()[p]);
        }
        break;
    case eChannelRateCorner:
        binding = UtilityScene::eColorBindingCorner;
        normals.resize(_kept.size() * 3);
        for (std::size_t t = 0; t < _kept.size(); ++t) {
            if (haltedAt(t, stopped)) {
                return false;
            }
            for (int corner = 0; corner < 3; ++corner) {
                normals[t * 3 + corner] = unit(sampleCorner(authored, _kept[t], corner, 0, 0));
            }
        }
        break;
    }
    setNormals(binding, normals);

    return true;
}

bool
utilityValuesFitBinding(UtilityScene::ColorBinding binding,
                        std::size_t count,
                        const VtVec3iArray& triangles)
{
    switch (binding) {
    case UtilityScene::eColorBindingConstant:
        return count >= 1;
    case UtilityScene::eColorBindingTriangle:
        return count >= triangles.size();
    case UtilityScene::eColorBindingCorner:
        return count >= triangles.size() * 3;
    case UtilityScene::eColorBindingVertex:
        for (const GfVec3i& triangle : triangles) {
            for (int corner = 0; corner < 3; ++corner) {
                if (triangle[corner] < 0 || static_cast<std::size_t>(triangle[corner]) >= count) {
                    return false;
                }
            }
        }

        return true;
    }

    return false;
}

namespace {
template <typename T>
const T&
boundValue(const VtArray<T>& values,
           UtilityScene::ColorBinding binding,
           const GfVec3i& triangle,
           std::size_t face,
           int corner)
{
    switch (binding) {
    case UtilityScene::eColorBindingConstant:
        return values.cdata()[0];
    case UtilityScene::eColorBindingTriangle:
        return values.cdata()[face];
    case UtilityScene::eColorBindingCorner:
        return values.cdata()[face * 3 + corner];
    case UtilityScene::eColorBindingVertex:
        break;
    }

    return values.cdata()[triangle[corner]];
}

// What genTangSpaceDefault() reads the triangles from and writes their corners' tangents to.
struct TangentInput {
    const UtilityTangentSource* source = nullptr;
    // Per triangle, its geometric normal, for faceted shading.
    std::vector<GfVec3f> faceNormals;
    GfVec4f* tangents = nullptr;
};

const TangentInput&
tangentInput(const SMikkTSpaceContext* context)
{
    return *static_cast<const TangentInput*>(context->m_pUserData);
}

int
mikkNumFaces(const SMikkTSpaceContext* context)
{
    return static_cast<int>(tangentInput(context).source->triangles.size());
}

int
mikkNumVerticesOfFace(const SMikkTSpaceContext* /*context*/,
                      const int /*face*/)
{
    return 3;
}

void
mikkPosition(const SMikkTSpaceContext* context,
             float out[],
             const int face,
             const int vert)
{
    const UtilityTangentSource& source = *tangentInput(context).source;
    const GfVec3f& p = source.points.cdata()[source.triangles.cdata()[face][vert]];

    out[0] = p[0];
    out[1] = p[1];
    out[2] = p[2];
}

void
mikkNormal(const SMikkTSpaceContext* context,
           float out[],
           const int face,
           const int vert)
{
    const TangentInput& input = tangentInput(context);
    const UtilityTangentSource& source = *input.source;
    const std::size_t f = static_cast<std::size_t>(face);
    const GfVec3f& n = source.normals.empty() ? input.faceNormals[f] : boundValue(source.normals, source.normalBinding, source.triangles.cdata()[f], f, vert);

    out[0] = n[0];
    out[1] = n[1];
    out[2] = n[2];
}

void
mikkTexCoord(const SMikkTSpaceContext* context,
             float out[],
             const int face,
             const int vert)
{
    const UtilityTangentSource& source = *tangentInput(context).source;
    const std::size_t f = static_cast<std::size_t>(face);
    const GfVec2f& st = boundValue(source.st, source.stBinding, source.triangles.cdata()[f], f, vert);

    out[0] = st[0];
    out[1] = st[1];
}

void
mikkSetTangent(const SMikkTSpaceContext* context,
               const float tangent[],
               const float sign,
               const int face,
               const int vert)
{
    const GfVec3f t(tangent[0], tangent[1], tangent[2]);
    const float length = t.GetLength();
    GfVec4f& out = tangentInput(context).tangents[static_cast<std::size_t>(face) * 3 + vert];

    // Left at w 0, a corner MikkTSpace found no frame for keeps the decode's own.
    if (length > 0.f && std::isfinite(length)) {
        const GfVec3f unit = t / length;

        out = GfVec4f(unit[0], unit[1], unit[2], (sign < 0.f) ? -1.f : 1.f);
    }
}
} // anon namespace

VtVec4fArray
utilityMikkTangents(const UtilityTangentSource& source)
{
    const std::size_t pointCount = source.points.size();

    if (source.triangles.empty() || source.st.empty() || !utilityValuesFitBinding(source.stBinding, source.st.size(), source.triangles)
        || (!source.normals.empty() && !utilityValuesFitBinding(source.normalBinding, source.normals.size(), source.triangles))) {
        return VtVec4fArray();
    }
    for (const GfVec3i& triangle : source.triangles) {
        for (int corner = 0; corner < 3; ++corner) {
            if (triangle[corner] < 0 || static_cast<std::size_t>(triangle[corner]) >= pointCount) {
                return VtVec4fArray();
            }
        }
    }

    VtVec4fArray tangents(source.triangles.size() * 3, GfVec4f(0.f));
    TangentInput input;

    input.source = &source;
    input.tangents = tangents.data();
    if (source.normals.empty()) {
        input.faceNormals.reserve(source.triangles.size());
        for (const GfVec3i& triangle : source.triangles) {
            const GfVec3f* p = source.points.cdata();
            const GfVec3f n = GfCross(p[triangle[1]] - p[triangle[0]], p[triangle[2]] - p[triangle[0]]);
            const float length = n.GetLength();

            input.faceNormals.push_back(length > 0.f && std::isfinite(length) ? n / length : GfVec3f(0.f, 0.f, 1.f));
        }
    }

    SMikkTSpaceInterface callbacks;

    callbacks.m_getNumFaces = mikkNumFaces;
    callbacks.m_getNumVerticesOfFace = mikkNumVerticesOfFace;
    callbacks.m_getPosition = mikkPosition;
    callbacks.m_getNormal = mikkNormal;
    callbacks.m_getTexCoord = mikkTexCoord;
    callbacks.m_setTSpaceBasic = mikkSetTangent;
    callbacks.m_setTSpace = nullptr;

    SMikkTSpaceContext context;

    context.m_pInterface = &callbacks;
    context.m_pUserData = &input;
    if (genTangSpaceDefault(&context) == 0) {
        return VtVec4fArray();
    }

    return tangents;
}

void
UtilityMesh::syncInstances(HdSceneDelegate* sceneDelegate,
                           UtilityScene* scene)
{
    _instanceTransforms = utilitySyncInstances(sceneDelegate, GetId(), GetInstancerId(), _transform, scene, _geometry, &_transformMotion);
}

TfToken
UtilityMesh::stPrimvarName(HdSceneDelegate* sceneDelegate) const
{
    const HdSprim* material = GetMaterialId().IsEmpty() ? nullptr : sceneDelegate->GetRenderIndex().GetSprim(HdPrimTypeTokens->material, GetMaterialId());

    return TfToken(material ? static_cast<const UtilityMaterial*>(material)->stPrimvar() : std::string("st"));
}

bool
UtilityMesh::pullCoordinates(HdSceneDelegate* sceneDelegate,
                             const TfToken& name,
                             const UtilitySubdivSurfaces::StopCheck& stopped,
                             Coordinates* out) const
{
    const SdfPath& id = GetId();

    *out = Coordinates();
    if (!utilityHasPrimvar(sceneDelegate, id, name)) {
        return true;
    }

    bool halted = false;
    const Channel<GfVec2f> st = pullChannel<GfVec2f>(sceneDelegate, id, name, _topology, _points.size(), _allTriangles.size(), GfVec2f(0.f), _subdiv.get(), channelIndex(_channelNames, name), stopped, &halted);

    if (halted) {
        return false;
    }
    if (!st.found) {
        return true;
    }
    if (!bindChannel(st, _kept, _allParams, stopped, &out->binding, &out->values)) {
        return false;
    }
    out->found = true;

    return true;
}

bool
UtilityMesh::syncAovPrimvar(HdSceneDelegate* sceneDelegate,
                            SceneEdits* edits,
                            const TfToken& name,
                            const UtilitySubdivSurfaces::StopCheck& stopped)
{
    const SdfPath& id = GetId();
    const UtilityScene::GeometryId geometry = _geometry;
    const auto setAovPrimvar = [geometry, edits](bool found, UtilityScene::ColorBinding binding, const VtVec3fArray& values) {
        edits->push_back([geometry, found, binding, values](UtilityScene* scene) { scene->setAovPrimvar(geometry, found, binding, values); });
    };

    if (name.IsEmpty() || !utilityHasPrimvar(sceneDelegate, id, name)) {
        setAovPrimvar(false, UtilityScene::eColorBindingConstant, VtVec3fArray());

        return true;
    }

    bool halted = false;
    const Channel<GfVec3f> channel = pullChannel<GfVec3f>(sceneDelegate, id, name, _topology, _points.size(), _allTriangles.size(), GfVec3f(0.f), _subdiv.get(), channelIndex(_channelNames, name), stopped, &halted, &utilityConvertAovPrimvar);

    if (halted) {
        return false;
    }
    if (!channel.found) {
        setAovPrimvar(false, UtilityScene::eColorBindingConstant, VtVec3fArray());

        return true;
    }

    UtilityScene::ColorBinding binding = UtilityScene::eColorBindingConstant;
    VtVec3fArray values;

    if (!bindChannel(channel, _kept, _allParams, stopped, &binding, &values)) {
        return false;
    }
    setAovPrimvar(true, binding, values);

    return true;
}

bool
UtilityMesh::syncMaterial(HdSceneDelegate* sceneDelegate,
                          SceneEdits* edits,
                          const UtilitySubdivSurfaces::StopCheck& stopped)
{
    Coordinates st;

    if (!pullCoordinates(sceneDelegate, stPrimvarName(sceneDelegate), stopped, &st)) {
        return false;
    }

    const TfToken unwrapName = unwrapPrimvarName(sceneDelegate);
    Coordinates unwrap;

    if (!unwrapName.IsEmpty() && !pullCoordinates(sceneDelegate, unwrapName, stopped, &unwrap)) {
        return false;
    }
    const UtilityScene::GeometryId geometry = _geometry;

    edits->push_back([geometry, st, unwrap](UtilityScene* scene) {
        scene->setSt(geometry, st.found, st.binding, st.values);
        scene->setUnwrapSt(geometry, unwrap.found, unwrap.binding, unwrap.values);
    });

    return true;
}

TfToken
UtilityMesh::unwrapPrimvarName(HdSceneDelegate* sceneDelegate) const
{
    const UtilityUnwrapTarget target = utilityUnwrapTarget(*sceneDelegate->GetRenderIndex().GetRenderDelegate());

    return (target.prim == GetId() && !target.primvar.empty()) ? TfToken(target.primvar) : TfToken();
}

NATRON_NAMESPACE_EXIT
