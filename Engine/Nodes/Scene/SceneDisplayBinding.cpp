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

#include "SceneDisplayBinding.h"

#include <atomic>
#include <list>
#include <mutex>
#include <utility>

#include <QString>

#include "Engine/AppInstance.h"
#include "Engine/ContentHasher.h"
#include "Engine/EffectInstance.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoInterpolate.h"
#include "Engine/Nodes/Geometry/GeoUsdConvert.h"
#include "Engine/Nodes/Geometry/GeoViewerLayer.h"
#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/PrimSelector.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/ScenePayloadImpl.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/USDTexturePaintCache.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/Project.h"

#include <pxr/base/tf/stringUtils.h>
#include <pxr/usd/usdGeom/subset.h>

NATRON_NAMESPACE_ENTER

namespace {
const std::size_t kMemoizedLayers = 4;
const char* const kSurfaceName = "PreviewSurface";
const char* const kReaderName = "UvReader";
// The materialBind GeomSubset of a partly selected mesh, a child of the mesh.
const char* const kSubsetName = "NatronViewerPreview";

struct SurfaceInput {
    PXR_NS::SdfValueTypeName type;
    bool isVector = false;
    bool isNormal = false;
};

bool
getSurfaceInput(const std::string& name,
                SurfaceInput* input)
{
    if ((name == "diffuseColor") || (name == "emissiveColor")) {
        input->type = PXR_NS::SdfValueTypeNames->Color3f;
        input->isVector = true;
    } else if (name == "normal") {
        input->type = PXR_NS::SdfValueTypeNames->Normal3f;
        input->isVector = true;
        input->isNormal = true;
    } else if ((name == "roughness") || (name == "metallic")) {
        input->type = PXR_NS::SdfValueTypeNames->Float;
    } else {
        return false;
    }

    return true;
}

struct BoundTexture {
    std::string surfaceInput;
    SurfaceInput input;
    LiveTextureSource live;
};

QString
qs(const std::string& s)
{
    return QString::fromStdString(s);
}

// Every purpose, so that a mesh's own preview or full binding does not win over the one authored
// for all purposes.
const PXR_NS::TfToken*
getPurposes(std::size_t* count)
{
    static const PXR_NS::TfToken purposes[] = { PXR_NS::UsdShadeTokens->allPurpose, PXR_NS::UsdShadeTokens->preview, PXR_NS::UsdShadeTokens->full };

    *count = sizeof(purposes) / sizeof(purposes[0]);

    return purposes;
}

// A mesh prim and the faces of it a binding takes.
typedef std::pair<PXR_NS::SdfPath, PXR_NS::VtIntArray> FaceSubset;

PXR_NS::UsdStageRefPtr
openBindingStage(const SceneLayerEdit& edit,
                 std::string* error)
{
    // Only the time codes are authored: the scene's up axis and units must stay those of base.
    edit.layer->SetTimeCodesPerSecond(SceneNodeAuthoring::getTimeCodesPerSecond(edit));
    const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(edit.layer, PXR_NS::SdfLayerHandle(), PXR_NS::UsdStage::LoadNone);
    if (!stage) {
        *error = EffectInstance::tr("USD could not open a stage on the viewer's binding layer.").toStdString();
    }

    return stage;
}

bool
authorMaterial(const PXR_NS::UsdStageRefPtr& stage,
               const SceneLayerEdit& edit,
               const PXR_NS::SdfPath& materialPath,
               const std::string& uvPrimvar,
               const std::vector<BoundTexture>& textures,
               std::string* error)
{
    const QString pathString = qs(materialPath.GetString());
    const PXR_NS::UsdGeomScope root = PXR_NS::UsdGeomScope::Define(stage, PXR_NS::SdfPath(kSceneDisplayBindingRootPath));
    PXR_NS::UsdShadeMaterial material = root ? PXR_NS::UsdShadeMaterial::Define(stage, materialPath) : PXR_NS::UsdShadeMaterial();
    PXR_NS::UsdShadeShader surface = material ? PXR_NS::UsdShadeShader::Define(stage, materialPath.AppendChild(PXR_NS::TfToken(kSurfaceName))) : PXR_NS::UsdShadeShader();
    if (!root || !root.GetPrim().SetHidden(true) || !material || !surface || !surface.CreateIdAttr(PXR_NS::VtValue(PXR_NS::TfToken("UsdPreviewSurface")))) {
        *error = EffectInstance::tr("USD could not define a material at %1.").arg(pathString).toStdString();

        return false;
    }
    const PXR_NS::UsdShadeOutput surfaceOutput = surface.CreateOutput(PXR_NS::TfToken("surface"), PXR_NS::SdfValueTypeNames->Token);
    PXR_NS::UsdShadeShader reader = PXR_NS::UsdShadeShader::Define(stage, materialPath.AppendChild(PXR_NS::TfToken(kReaderName)));
    const PXR_NS::UsdShadeInput varname = reader ? reader.CreateInput(PXR_NS::TfToken("varname"), PXR_NS::SdfValueTypeNames->String) : PXR_NS::UsdShadeInput();
    const PXR_NS::UsdShadeOutput coordinates = reader ? reader.CreateOutput(PXR_NS::TfToken("result"), PXR_NS::SdfValueTypeNames->Float2) : PXR_NS::UsdShadeOutput();
    if (!surfaceOutput || !material.CreateSurfaceOutput().ConnectToSource(surfaceOutput)
        || !reader || !reader.CreateIdAttr(PXR_NS::VtValue(PXR_NS::TfToken("UsdPrimvarReader_float2"))) || !varname || !varname.Set(uvPrimvar) || !coordinates) {
        *error = EffectInstance::tr("USD could not author the surface of the material at %1.").arg(pathString).toStdString();

        return false;
    }

    for (const BoundTexture& t : textures) {
        const LiveTextureSource recorded = SceneNodeAuthoring::recordLiveTexture(edit, t.live);
        PXR_NS::UsdShadeShader texture = PXR_NS::UsdShadeShader::Define(stage, materialPath.AppendChild(PXR_NS::TfToken(t.surfaceInput + "Texture")));
        const PXR_NS::UsdShadeInput file = texture ? texture.CreateInput(PXR_NS::TfToken("file"), PXR_NS::SdfValueTypeNames->Asset) : PXR_NS::UsdShadeInput();
        const PXR_NS::UsdShadeInput st = texture ? texture.CreateInput(PXR_NS::TfToken("st"), PXR_NS::SdfValueTypeNames->Float2) : PXR_NS::UsdShadeInput();
        const PXR_NS::UsdShadeInput colorSpace = texture ? texture.CreateInput(PXR_NS::TfToken("sourceColorSpace"), PXR_NS::SdfValueTypeNames->Token) : PXR_NS::UsdShadeInput();
        const PXR_NS::UsdShadeOutput output = texture
            ? texture.CreateOutput(PXR_NS::TfToken(t.input.isVector ? "rgb" : "r"), t.input.isVector ? PXR_NS::SdfValueTypeNames->Float3 : PXR_NS::SdfValueTypeNames->Float)
            : PXR_NS::UsdShadeOutput();
        const PXR_NS::UsdShadeInput target = surface.CreateInput(PXR_NS::TfToken(t.surfaceInput), t.input.type);
        bool authored = texture && texture.CreateIdAttr(PXR_NS::VtValue(PXR_NS::TfToken("UsdUVTexture"))) && file && colorSpace && output && target
            && SceneNodeAuthoring::authorValue(file.GetAttr(), edit, recorded.varying, [&recorded](double frame) { return PXR_NS::SdfAssetPath(recorded.getUri(frame)); })
            && colorSpace.Set(PXR_NS::TfToken("raw"))
            && SceneNodeAuthoring::connectLiveTextureCoordinates(stage, edit, materialPath.AppendChild(PXR_NS::TfToken(t.surfaceInput + "Transform")), recorded, coordinates, st)
            && target.ConnectToSource(output);
        if (authored && t.input.isNormal) {
            // A normal map encodes -1..1 in 0..1, as the Normal input of USDPreviewSurface reads it.
            const PXR_NS::UsdShadeInput scale = texture.CreateInput(PXR_NS::TfToken("scale"), PXR_NS::SdfValueTypeNames->Float4);
            const PXR_NS::UsdShadeInput bias = texture.CreateInput(PXR_NS::TfToken("bias"), PXR_NS::SdfValueTypeNames->Float4);
            authored = scale && scale.Set(PXR_NS::GfVec4f(2.f, 2.f, 2.f, 1.f)) && bias && bias.Set(PXR_NS::GfVec4f(-1.f, -1.f, -1.f, 0.f));
        }
        if (!authored) {
            *error = EffectInstance::tr("USD could not author the %1 texture of the material at %2.").arg(qs(t.surfaceInput)).arg(pathString).toStdString();

            return false;
        }
    }

    return true;
} // authorMaterial

// targets holds the paths of subsets too, as kSubsetName children of their meshes.
bool
authorBindings(const PXR_NS::UsdStageRefPtr& stage,
               const PXR_NS::SdfPath& materialPath,
               const std::vector<FaceSubset>& subsets,
               const std::vector<PXR_NS::SdfPath>& targets,
               std::string* error)
{
    for (const FaceSubset& subset : subsets) {
        const PXR_NS::UsdGeomSubset created = PXR_NS::UsdShadeMaterialBindingAPI(stage->OverridePrim(subset.first)).CreateMaterialBindSubset(PXR_NS::TfToken(kSubsetName), subset.second);
        if (!created) {
            *error = EffectInstance::tr("USD could not define the face subset %1 of %2.").arg(qs(kSubsetName)).arg(qs(subset.first.GetString())).toStdString();

            return false;
        }
    }

    std::size_t numPurposes = 0;
    const PXR_NS::TfToken* purposes = getPurposes(&numPurposes);
    for (const PXR_NS::SdfPath& path : targets) {
        const PXR_NS::UsdPrim prim = stage->OverridePrim(path);
        for (std::size_t i = 0; i < numPurposes; ++i) {
            if (!SceneNodeAuthoring::authorMaterialBinding(prim, materialPath.GetString(), error, purposes[i], PXR_NS::UsdShadeTokens->strongerThanDescendants)) {
                return false;
            }
        }
    }

    return true;
} // authorBindings

struct OverriddenTarget {
    PXR_NS::SdfPath target;
    // The material target resolves to instead, and the prim whose binding wins.
    PXR_NS::SdfPath material;
    PXR_NS::SdfPath binder;
};

// The prims of targets that resolve, for some purpose, to a material other than materialPath on
// stage.
std::vector<OverriddenTarget>
findOverriddenTargets(const PXR_NS::UsdStageRefPtr& stage,
                      const PXR_NS::SdfPath& materialPath,
                      const std::vector<PXR_NS::SdfPath>& targets)
{
    std::vector<OverriddenTarget> overridden;
    std::size_t numPurposes = 0;
    const PXR_NS::TfToken* purposes = getPurposes(&numPurposes);

    for (const PXR_NS::SdfPath& path : targets) {
        const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(path);
        if (!prim) {
            continue;
        }
        for (std::size_t i = 0; i < numPurposes; ++i) {
            PXR_NS::UsdRelationship winner;
            const PXR_NS::UsdShadeMaterial bound = PXR_NS::UsdShadeMaterialBindingAPI(prim).ComputeBoundMaterial(purposes[i], &winner);
            if (bound.GetPath() != materialPath) {
                OverriddenTarget kept;
                kept.target = path;
                kept.material = bound.GetPath();
                kept.binder = winner ? winner.GetPrim().GetPath() : PXR_NS::SdfPath();
                overridden.push_back(kept);
                break;
            }
        }
    }

    return overridden;
}

// The `uv` GeoUsdConvert exports as primvars:st, when it is of a class that gives each face its
// own st: a detail `uv` shadows the others and is a constant st, which binds nothing.
bool
hasFaceUv(const GeoDetail& detail)
{
    const GeoAttribClassEnum order[] = { eGeoAttribClassDetail, eGeoAttribClassPrimitive, eGeoAttribClassPoint, eGeoAttribClassVertex };
    for (GeoAttribClassEnum cls : order) {
        const GeoAttribute* uv = detail.findAttribute(cls, "uv");
        if (uv && geoIsNumeric(*uv) && (uv->tupleSize() >= 2) && (uv->tupleSize() <= 3)) {
            return cls != eGeoAttribClassDetail;
        }
    }

    return false;
}

/**
 * The mesh prims of converts whose polygons group all selects, in *prims, and the faces of those
 * it selects some of, in *subsets. Sets *message when nothing is bound. False with *error set for
 * a malformed group.
 **/
bool
findGeometryTargets(const std::vector<std::shared_ptr<const GeoUsdConvert>>& converts,
                    const std::string& group,
                    std::vector<PXR_NS::SdfPath>* prims,
                    std::vector<FaceSubset>* subsets,
                    std::string* message,
                    std::string* error)
{
    std::size_t withoutUv = 0;
    for (const std::shared_ptr<const GeoUsdConvert>& convert : converts) {
        const GeoDetail& detail = *convert->detail();
        GeoElementMask mask;
        if (!geoSelectElements(detail, eGeoAttribClassPrimitive, group, &mask, error)) {
            return false;
        }
        const bool uv = hasFaceUv(detail);
        for (std::size_t partition = 0; partition < convert->partitionCount(); ++partition) {
            if (convert->partitionKind(partition) != eGeoUsdPrimMesh) {
                continue;
            }
            const std::vector<std::size_t>& offsets = convert->partitionPrimitives(partition);
            PXR_NS::VtIntArray faces;
            for (std::size_t i = 0; i < offsets.size(); ++i) {
                if ((offsets[i] < mask.size()) && mask[offsets[i]] && (detail.primitiveType(GeoOffset(offsets[i])) == eGeoPrimitivePolygon)) {
                    faces.push_back(int(i));
                }
            }
            if (faces.empty()) {
                continue;
            }
            if (!uv) {
                withoutUv += faces.size();
            } else if (faces.size() == offsets.size()) {
                prims->push_back(convert->partitionPath(partition));
            } else {
                subsets->emplace_back(convert->partitionPath(partition), faces);
            }
        }
    }
    if (!prims->empty() || !subsets->empty()) {
        return true;
    }
    if (withoutUv > 0) {
        *message = EffectInstance::tr("The %1 polygons shown have no uv attribute, so they are shown untextured: add one with GeoUVProject or GeoUVFlatten.").arg(withoutUv).toStdString();
    } else if (group.empty()) {
        *message = EffectInstance::tr("The geometry shown has no polygons, so it is shown untextured.").toStdString();
    } else {
        *message = EffectInstance::tr("The group %1 selects no polygon of the geometry shown, so it is shown untextured.").arg(qs(group)).toStdString();
    }

    return true;
} // findGeometryTargets

// The assignment of materialPath to meshes and subsets, without its overs layer.
std::shared_ptr<GeoMaterialAssignment>
describeAssignment(const PXR_NS::SdfPath& materialPath,
                   const std::vector<PXR_NS::SdfPath>& meshes,
                   const std::vector<FaceSubset>& subsets)
{
    auto assignment = std::make_shared<GeoMaterialAssignment>();
    assignment->material = materialPath.GetString();
    assignment->subsetName = kSubsetName;
    ContentHasher h;
    h.appendString(assignment->material);
    h.appendString(assignment->subsetName);
    h.appendU64(meshes.size());
    for (const PXR_NS::SdfPath& mesh : meshes) {
        assignment->meshes.push_back(mesh.GetString());
        h.appendString(assignment->meshes.back());
    }
    h.appendU64(subsets.size());
    for (const FaceSubset& subset : subsets) {
        GeoMaterialAssignment::Subset faces;
        faces.mesh = subset.first.GetString();
        faces.faces.assign(subset.second.begin(), subset.second.end());
        h.appendString(faces.mesh);
        h.appendU64(faces.faces.size());
        for (int face : faces.faces) {
            h.appendU64(U64(face));
        }
        assignment->subsets.push_back(std::move(faces));
    }
    assignment->hash = h.finalize();

    return assignment;
} // describeAssignment

bool
authorAssignmentOvers(const PXR_NS::SdfPath& materialPath,
                      const std::vector<FaceSubset>& subsets,
                      const std::vector<PXR_NS::SdfPath>& targets,
                      GeoMaterialAssignment* assignment,
                      std::string* error)
{
    const PXR_NS::SdfLayerRefPtr layer = SceneOps::createNodeLayer("ViewerPreviewBinding_" + materialPath.GetName());
    const PXR_NS::UsdStageRefPtr stage = layer ? PXR_NS::UsdStage::Open(layer, PXR_NS::SdfLayerHandle(), PXR_NS::UsdStage::LoadNone) : PXR_NS::UsdStageRefPtr();
    if (!stage) {
        *error = EffectInstance::tr("Could not create the viewer's binding layer.").toStdString();

        return false;
    }
    if (!authorBindings(stage, materialPath, subsets, targets, error)) {
        return false;
    }
    layer->SetPermissionToEdit(false);
    auto overs = std::make_shared<SceneLayerEntry>();
    overs->layer = layer;
    overs->hash = assignment->hash;
    overs->links = std::make_shared<const SceneLinkIndex>(SceneOps::findLayerLinks(layer));
    assignment->overs = overs;

    return true;
} // authorAssignmentOvers
} // anonymous namespace

struct SceneDisplayBinding::Implementation {
    struct Memoized {
        U64 key = 0;
        bool bound = false;
        // The layer's entry, its hash the key; no layer when nothing is bound.
        SceneLayerEntry entry;
        // For a primitive group, the entry holds the material only, and this the faces it binds.
        std::shared_ptr<const GeoMaterialAssignment> assignment;
        std::vector<std::string> messages;
        std::vector<std::string> loadReach;
    };

    // What a primitive group selects of the details shown, kept so that re-showing the same
    // details does not select again.
    struct Selection {
        U64 key = 0;
        bool valid = false;
        bool ok = false;
        std::vector<PXR_NS::SdfPath> meshes;
        std::vector<FaceSubset> subsets;
        std::string message;
        std::string error;
    };

    mutable std::mutex mutex;
    // Most recently used first.
    std::list<Memoized> memoized;
    Selection selection;
    // The latest primitive group assignment, which a material layer re-authored for new texture
    // content takes on unchanged, so the scene index is not told its bindings moved.
    std::shared_ptr<const GeoMaterialAssignment> assignment;
    std::atomic<U64> authorCount { 0 };
    std::atomic<U64> assignmentAuthorCount { 0 };

    bool find(U64 key,
              Memoized* found)
    {
        std::lock_guard<std::mutex> lock(mutex);

        for (std::list<Memoized>::iterator it = memoized.begin(); it != memoized.end(); ++it) {
            if (it->key == key) {
                memoized.splice(memoized.begin(), memoized, it);
                *found = memoized.front();

                return true;
            }
        }

        return false;
    }

    void remember(const Memoized& entry)
    {
        std::lock_guard<std::mutex> lock(mutex);

        for (std::list<Memoized>::iterator it = memoized.begin(); it != memoized.end(); ++it) {
            if (it->key == entry.key) {
                memoized.erase(it);
                break;
            }
        }
        memoized.push_front(entry);
        while (memoized.size() > kMemoizedLayers) {
            memoized.pop_back();
        }
    }
};

SceneDisplayBinding::SceneDisplayBinding()
    : _imp(new Implementation())
{
}

SceneDisplayBinding::~SceneDisplayBinding()
{
}

U64
SceneDisplayBinding::getAuthorCount() const
{
    return _imp->authorCount.load();
}

U64
SceneDisplayBinding::getAssignmentAuthorCount() const
{
    return _imp->assignmentAuthorCount.load();
}

std::string
SceneDisplayBinding::getMaterialPath(const EffectInstance& source)
{
    return std::string(kSceneDisplayBindingRootPath) + "/" + PXR_NS::TfMakeValidIdentifier(source.getFullyQualifiedName());
}

SceneDisplayBinding::ResultEnum
SceneDisplayBinding::apply(const ScenePayload& base,
                           const EffectInstance& source,
                           const EffectInstance& consumer,
                           const OutputBinding& binding,
                           const SceneEvaluationContext& context,
                           double time,
                           const std::function<bool()>& aborted,
                           ScenePayload* payload,
                           std::vector<std::string>* messages,
                           const GeoDetailConstPtr& geometryDetail)
{
    *payload = base;
    messages->clear();
    const auto isAborted = [&aborted]() {
        return aborted && aborted();
    };
    if (isAborted()) {
        return eResultAborted;
    }
    if (base.isEmpty()) {
        return eResultUnbound;
    }

    // GeoUsdConvert exports `uv` as st.
    const std::string uvPrimvar = (binding.primitiveGroup || binding.uvPrimvar.empty()) ? std::string("st") : binding.uvPrimvar;
    std::vector<BoundTexture> textures;
    for (const OutputBinding::Texture& texture : binding.textures) {
        BoundTexture bound;
        bound.surfaceInput = texture.surfaceInput;
        if (!getSurfaceInput(texture.surfaceInput, &bound.input)) {
            messages->push_back(EffectInstance::tr("%1 is not a surface input the viewer binds; the %2 layer is not shown.")
                                    .arg(qs(texture.surfaceInput))
                                    .arg(qs(texture.imageLayer))
                                    .toStdString());
            continue;
        }
        std::string udimError;
        if (!SceneNodeAuthoring::getOwnLiveTextureSource(source, consumer, texture.imageLayer, &bound.live, &udimError)) {
            continue;
        }
        // The binding reads no opacity from the alpha, so nothing else multiplies the colour by it.
        bound.live.premultiplied = SceneNodeAuthoring::isPremultipliedPaintSource(bound.live);
        if (!udimError.empty()) {
            messages->push_back(EffectInstance::tr("The UDIM tiles declared by %1 are ignored, and its %2 layer is shown as a single texture: %3.")
                                    .arg(qs(bound.live.nodeName))
                                    .arg(qs(texture.imageLayer))
                                    .arg(qs(udimError))
                                    .toStdString());
        }
        textures.push_back(bound);
    }
    if (textures.empty()) {
        messages->push_back(EffectInstance::tr("%1 binds no texture to the scene.").arg(qs(source.getScriptName_mt_safe())).toStdString());

        return eResultUnbound;
    }

    const PXR_NS::SdfPath materialPath(getMaterialPath(source));
    SceneLayerEdit edit;
    edit.upstream = base;
    const AppInstancePtr app = source.getApp();
    if (app && app->getProject()) {
        app->getProject()->getFrameRange(&edit.firstFrame, &edit.lastFrame);
        edit.framesPerSecond = app->getProject()->getProjectFrameRate();
    }

    // The viewer geometry layers keep their stack hash as their detail changes, and are refreshed
    // in place: the key is what the group selects rather than the details, so that an edit
    // selecting the same faces keeps the binding layer and the stack.
    Implementation::Selection selection;
    std::size_t convertCount = 0;
    if (binding.primitiveGroup) {
        std::vector<std::shared_ptr<const GeoUsdConvert>> converts;
        std::vector<GeoDetailConstPtr> convertedDetails;
        if (base.getGeometry()) {
            const GeoDetailConstPtr detail = geometryDetail ? geometryDetail : base.getGeometry()->getDetail();
            if (detail) {
                converts.push_back(std::make_shared<const GeoUsdConvert>(detail, GeoUsdConvertOptions()));
                convertedDetails.push_back(detail);
            }
        }
        convertCount = converts.size();
        ContentHasher sh;
        sh.appendString(*binding.primitiveGroup);
        for (std::size_t i = 0; i < converts.size(); ++i) {
            const GeoUsdInputSceneConstPtr& inputScene = converts[i]->options().inputScene;
            sh.appendU64(convertedDetails[i]->contentHash());
            sh.appendU64(inputScene ? inputScene->hash : 0);
            sh.appendString(converts[i]->options().rootPath.GetString());
        }
        selection.key = sh.finalize();
        {
            std::lock_guard<std::mutex> lock(_imp->mutex);
            if (_imp->selection.valid && (_imp->selection.key == selection.key)) {
                selection = _imp->selection;
            }
        }
        if (!selection.valid) {
            for (std::size_t i = 0; i < converts.size(); ++i) {
                if (isAborted()) {
                    return eResultAborted;
                }
                if (convertedDetails[i] != converts[i]->detail()) {
                    // The layer is refreshed to this detail after the binding is published.
                    converts[i] = std::make_shared<const GeoUsdConvert>(convertedDetails[i], converts[i]->options());
                }
            }
            if (isAborted()) {
                return eResultAborted;
            }
            selection.ok = findGeometryTargets(converts, *binding.primitiveGroup, &selection.meshes, &selection.subsets, &selection.message, &selection.error);
            selection.valid = true;
            std::lock_guard<std::mutex> lock(_imp->mutex);
            _imp->selection = selection;
        }
        if (!selection.ok) {
            messages->push_back(EffectInstance::tr("The group %1 is not valid: %2").arg(qs(*binding.primitiveGroup)).arg(qs(selection.error)).toStdString());

            return eResultFailed;
        }
    }

    ContentHasher h;
    h.appendU64(base.getStackHash());
    h.appendU64(context.includesEverything() ? 0 : context.loadSet->getHash());
    if (binding.primitiveGroup) {
        h.appendString("primitiveGroup");
        h.appendU64(convertCount);
        for (const PXR_NS::SdfPath& mesh : selection.meshes) {
            h.appendString(mesh.GetString());
        }
        h.appendU64(selection.subsets.size());
        for (const FaceSubset& subset : selection.subsets) {
            h.appendString(subset.first.GetString());
            h.appendU64(subset.second.size());
            for (int face : subset.second) {
                h.appendU64(U64(face));
            }
        }
        h.appendString(selection.message);
    } else {
        h.appendString(binding.primPattern);
        h.appendString(uvPrimvar);
    }
    h.appendString(materialPath.GetString());
    h.appendDouble(edit.firstFrame);
    h.appendDouble(edit.lastFrame);
    h.appendDouble(edit.framesPerSecond);
    h.appendU64(textures.size());
    for (const BoundTexture& t : textures) {
        h.appendString(t.surfaceInput);
        SceneNodeAuthoring::appendLiveTextureSource(t.live, &h);
    }
    const U64 key = h.finalize();

    Implementation::Memoized result;
    if (!_imp->find(key, &result)) {
        if (isAborted()) {
            return eResultAborted;
        }
        result.key = key;
        std::string error;
        std::vector<PXR_NS::SdfPath> meshes;
        std::vector<PXR_NS::SdfPath> targets;
        std::vector<FaceSubset> subsets;
        if (binding.primitiveGroup) {
            if (convertCount == 0) {
                result.messages.push_back(EffectInstance::tr("The scene shown holds no geometry, so nothing is textured.").toStdString());
            } else if (!selection.message.empty()) {
                result.messages.push_back(selection.message);
            }
            meshes = selection.meshes;
            subsets = selection.subsets;
            targets = meshes;
            for (const FaceSubset& subset : subsets) {
                targets.push_back(subset.first.AppendChild(PXR_NS::TfToken(kSubsetName)));
            }
        } else {
            SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(base, context.loadSet, &error);
            if (!lease.isValid()) {
                messages->push_back(error);

                return eResultFailed;
            }
            const PXR_NS::UsdStageRefPtr stage = lease.getStage();
            PrimSelector::Reach reach;
            std::string reachError;
            if (PrimSelector::getReach(binding.primPattern, &reach, &reachError)) {
                result.loadReach = SceneOps::getLoadReach(stage, reach.prefixes);
            }
            if (!USDTexturePaintCache::matchedMeshes(stage, binding.primPattern, PXR_NS::TfToken(uvPrimvar), &meshes, &error)) {
                messages->push_back(EffectInstance::tr("The prim pattern %1 is not valid: %2").arg(qs(binding.primPattern)).arg(qs(error)).toStdString());

                return eResultFailed;
            }
            if (isAborted()) {
                return eResultAborted;
            }
            if (meshes.empty()) {
                std::vector<PXR_NS::SdfPath> selected;
                std::string selectError;
                bool anyMesh = false;
                if (SceneOps::selectPrims(stage, binding.primPattern, &selected, &selectError)) {
                    for (const PXR_NS::SdfPath& path : selected) {
                        const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(path);
                        if (prim && prim.IsA<PXR_NS::UsdGeomMesh>()) {
                            anyMesh = true;
                            break;
                        }
                    }
                }
                result.messages.push_back(anyMesh
                                              ? EffectInstance::tr("The meshes %1 matches have no %2 primvar, so the scene is shown untextured.").arg(qs(binding.primPattern)).arg(qs(uvPrimvar)).toStdString()
                                              : EffectInstance::tr("%1 matches no loaded mesh, so the scene is shown untextured.").arg(qs(binding.primPattern)).toStdString());
            }
            for (const PXR_NS::SdfPath& mesh : meshes) {
                targets.push_back(mesh);
                PXR_NS::UsdShadeMaterialBindingAPI api(stage->GetPrimAtPath(mesh));
                for (const PXR_NS::UsdGeomSubset& subset : api.GetMaterialBindSubsets()) {
                    targets.push_back(subset.GetPath());
                }
            }
        }
        if (!targets.empty()) {
            if (isAborted()) {
                return eResultAborted;
            }
            LiveTextureSourceList liveTextures;
            edit.layer = SceneOps::createNodeLayer("ViewerPreview_" + materialPath.GetName());
            edit.liveTextures = &liveTextures;
            if (!edit.layer) {
                messages->push_back(EffectInstance::tr("Could not create the viewer's binding layer.").toStdString());

                return eResultFailed;
            }
            const PXR_NS::UsdStageRefPtr stage = openBindingStage(edit, &error);
            const bool authored = stage && authorMaterial(stage, edit, materialPath, uvPrimvar, textures, &error)
                && (binding.primitiveGroup || authorBindings(stage, materialPath, subsets, targets, &error));
            if (!authored) {
                messages->push_back(error);

                return eResultFailed;
            }
            if (binding.primitiveGroup) {
                const std::shared_ptr<GeoMaterialAssignment> described = describeAssignment(materialPath, meshes, subsets);
                {
                    std::lock_guard<std::mutex> lock(_imp->mutex);
                    if (_imp->assignment && (_imp->assignment->hash == described->hash)) {
                        result.assignment = _imp->assignment;
                    }
                }
                if (!result.assignment) {
                    if (!authorAssignmentOvers(materialPath, subsets, targets, described.get(), &error)) {
                        messages->push_back(error);

                        return eResultFailed;
                    }
                    ++_imp->assignmentAuthorCount;
                    result.assignment = described;
                    std::lock_guard<std::mutex> lock(_imp->mutex);
                    _imp->assignment = described;
                }
            }
            ++_imp->authorCount;
            edit.layer->SetPermissionToEdit(false);
            result.bound = true;
            result.entry.layer = edit.layer;
            result.entry.hash = key;
            result.entry.links = std::make_shared<const SceneLinkIndex>(SceneOps::findLayerLinks(edit.layer));
            result.entry.liveTextures = std::make_shared<const LiveTextureSourceList>(std::move(liveTextures));
            if (isAborted()) {
                return eResultAborted;
            }

            // Converted geometry binds no materials of its own, so only a scene is checked.
            SceneQueryPool::Lease lease = binding.primitiveGroup ? SceneQueryPool::Lease() : SceneQueryPool::instance().borrow(SceneOps::appendEntry(base, result.entry), context.loadSet, &error);
            if (lease.isValid()) {
                for (const OverriddenTarget& kept : findOverriddenTargets(lease.getStage(), materialPath, targets)) {
                    result.messages.push_back(EffectInstance::tr("%1 keeps the material %2, which %3 binds with strongerThanDescendants, so the viewer does not show its texture there.")
                                                  .arg(qs(kept.target.GetString()))
                                                  .arg(qs(kept.material.IsEmpty() ? std::string("(none)") : kept.material.GetString()))
                                                  .arg(qs(kept.binder.IsEmpty() ? std::string("an ancestor") : kept.binder.GetString()))
                                                  .toStdString());
                }
            }
        }
        _imp->remember(result);
    }

    if (context.reach) {
        context.reach->add(result.loadReach);
    }
    messages->insert(messages->end(), result.messages.begin(), result.messages.end());
    if (!result.bound) {
        return eResultUnbound;
    }
    *payload = SceneOps::appendEntry(base, result.entry).withGeometry(base.getGeometry()).withGeometryBinding(result.assignment);
    if (result.entry.liveTextures) {
        for (const LiveTextureSource& live : *result.entry.liveTextures) {
            const std::vector<std::string> warnings = SceneNodeAuthoring::getLiveTextureWarnings(live, time);
            messages->insert(messages->end(), warnings.begin(), warnings.end());
        }
    }

    return eResultBound;
} // SceneDisplayBinding::apply

NATRON_NAMESPACE_EXIT
