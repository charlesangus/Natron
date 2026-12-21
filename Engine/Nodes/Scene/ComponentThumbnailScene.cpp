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

#include "ComponentThumbnailScene.h"

#include <atomic>
#include <cmath>
#include <functional>
#include <vector>

#include "Engine/ContentHasher.h"
#include "Engine/EffectInstance.h"
#include "Engine/Nodes/Scene/ComponentThumbnailCamera.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/USDMerge.h"
#include "Engine/Nodes/Scene/USDWriteExportPlan.h"

NATRON_NAMESPACE_ENTER

namespace ComponentThumbnail {
const char* const kRigPath = "/__thumbnailRig";
const char* const kRigFillName = "fill";
const char* const kRigKeyName = "key";
const double kFittedFieldOfView = 30.;

namespace {
    // Anonymous layer identifiers name addresses, which a later layer can reuse: the hash of a layer
    // built here must not let a renderer take it for one built before.
    U64
    uniqueLayerHash(const PXR_NS::SdfLayerRefPtr& layer)
    {
        static std::atomic<U64> serial(0);
        ContentHasher hasher;

        hasher.appendString("ComponentThumbnail");
        hasher.appendString(layer->GetIdentifier());
        hasher.appendU64(++serial);

        return hasher.finalize();
    }

    bool
    authorRig(const PXR_NS::SdfLayerRefPtr& layer,
              const PXR_NS::GfFrustum& view)
    {
        const PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(layer, PXR_NS::SdfLayerHandle(), PXR_NS::UsdStage::LoadNone);
        if (!stage) {
            return false;
        }
        const PXR_NS::SdfPath rig(kRigPath);
        if (!PXR_NS::UsdGeomScope::Define(stage, rig)) {
            return false;
        }
        PXR_NS::UsdLuxDomeLight fill = PXR_NS::UsdLuxDomeLight::Define(stage, rig.AppendChild(PXR_NS::TfToken(kRigFillName)));
        if (!fill || !fill.CreateIntensityAttr(PXR_NS::VtValue(0.4f))) {
            return false;
        }

        PXR_NS::GfVec3d side;
        PXR_NS::GfVec3d up;
        PXR_NS::GfVec3d direction;
        view.ComputeViewFrame(&side, &up, &direction);
        // Towards the light: behind the camera, above it and to its left.
        PXR_NS::GfVec3d towardLight = -direction + up * 0.8 - side * 0.7;
        if (towardLight.Normalize() <= 0.) {
            return false;
        }
        PXR_NS::UsdLuxDistantLight key = PXR_NS::UsdLuxDistantLight::Define(stage, rig.AppendChild(PXR_NS::TfToken(kRigKeyName)));
        if (!key || !key.CreateIntensityAttr(PXR_NS::VtValue(1.f)) || !key.CreateAngleAttr(PXR_NS::VtValue(1.f))) {
            return false;
        }
        // A distant light shines down its -Z axis.
        PXR_NS::GfMatrix4d orientation(1.);
        orientation.SetRotate(PXR_NS::GfRotation(PXR_NS::GfVec3d(0., 0., 1.), towardLight));
        const PXR_NS::UsdGeomXformOp op = key.MakeMatrixXform();

        return op && op.Set(orientation);
    }
} // anonymous namespace

bool
buildScene(const SceneSettings& settings,
           Scene* out,
           QStringList* warnings)
{
    *out = Scene();
    std::string usdError;
    if (!SceneOps::checkUsdRuntime(&usdError)) {
        *warnings += QString::fromStdString(usdError);

        return false;
    }

    PXR_NS::TfErrorMark mark;
    const PXR_NS::SdfLayerRefPtr top = PXR_NS::SdfLayer::FindOrOpen(settings.topPath.toStdString());
    if (!top) {
        const std::string errors = UsdExportLayout::takeUsdErrors(mark);
        *warnings += EffectInstance::tr("cannot read %1%2").arg(settings.topPath).arg(errors.empty() ? QString::fromUtf8(".") : QString::fromUtf8(": ") + QString::fromStdString(errors));

        return false;
    }
    const PXR_NS::SdfPath rootPath = top->GetDefaultPrimAsPath();
    if (!rootPath.IsRootPrimPath()) {
        *warnings += EffectInstance::tr("%1 names no root prim as its default prim.").arg(settings.topPath);

        return false;
    }

    // Referenced through its default prim, the component composes as a USDReference of the file
    // loads it, its default variant selections included.
    const PXR_NS::SdfLayerRefPtr component = SceneOps::createNodeLayer("component-thumbnail");
    const PXR_NS::SdfPrimSpecHandle root = component ? PXR_NS::SdfPrimSpec::New(component, rootPath.GetName(), PXR_NS::SdfSpecifierDef) : PXR_NS::SdfPrimSpecHandle();
    if (!root) {
        *warnings += EffectInstance::tr("USD could not author the layer referencing %1.").arg(settings.topPath);

        return false;
    }
    root->GetReferenceList().Prepend(PXR_NS::SdfReference(settings.topPath.toStdString()));
    SceneMetadata metadata = SceneOps::readLayerMetadata(top, SceneMetadata());
    metadata.defaultPrim = rootPath.GetName();
    SceneOps::writeRootMetadata(component, metadata, nullptr);

    // Stacked over the Thumbnail Scene, the component's layer keeps its stage metadata.
    std::vector<ScenePayload> stacks;
    stacks.push_back(settings.extraScene);
    stacks.push_back(SceneOps::appendLayer(ScenePayload(), component, uniqueLayerHash(component)));
    out->payload = USDMerge::mergeStacks(stacks);
    // The lights added below bring no projection: this serves both compositions.
    if (!SceneOps::loadProjectionLensMaps(out->payload, settings.aborted)) {
        return false;
    }
    out->stage = SceneOps::compose(out->payload);
    out->rootPath = rootPath;
    if (!out->stage) {
        const std::string errors = UsdExportLayout::takeUsdErrors(mark);
        *warnings += EffectInstance::tr("USD could not compose the thumbnail's scene%1").arg(errors.empty() ? QString::fromUtf8(".") : QString::fromUtf8(": ") + QString::fromStdString(errors));

        return false;
    }
    out->time = PXR_NS::UsdTimeCode(SceneOps::frameToTimeCode(out->payload, settings.frame, settings.framesPerSecond));

    const PXR_NS::UsdPrim prim = out->stage->GetPrimAtPath(rootPath);
    if (prim) {
        PXR_NS::UsdGeomBBoxCache bboxes(out->time, PXR_NS::TfTokenVector { PXR_NS::UsdGeomTokens->default_, PXR_NS::UsdGeomTokens->render });
        out->bounds = bboxes.ComputeWorldBound(prim).ComputeAlignedRange();
    }
    const bool hasExtent = !out->bounds.IsEmpty() && (out->bounds.GetSize().GetLength() > 0.) && std::isfinite(out->bounds.GetSize().GetLength());
    if (!hasExtent) {
        *warnings += EffectInstance::tr("there is nothing to frame: %1 has no extent at frame %2.").arg(QString::fromStdString(rootPath.GetString())).arg(settings.frame);

        return false;
    }

    if ((settings.width <= 0) || (settings.height <= 0)) {
        *warnings += EffectInstance::tr("Thumbnail Resolution, %1 x %2, is empty.").arg(settings.width).arg(settings.height);

        return false;
    }
    const double aspect = double(settings.width) / double(settings.height);
    if (settings.camera.empty()) {
        if (!fitFrustum(out->bounds, (metadata.upAxis == SceneMetadata::eUpAxisZ) ? eUpAxisZ : eUpAxisY, settings.yawDeg, settings.pitchDeg, aspect, kFittedFieldOfView, settings.padding, &out->frustum)) {
            *warnings += EffectInstance::tr("no camera fits %1 with Thumbnail Padding %2.").arg(QString::fromStdString(rootPath.GetString())).arg(settings.padding);

            return false;
        }
    } else {
        if (!PXR_NS::SdfPath::IsValidPathString(settings.camera) || !PXR_NS::SdfPath(settings.camera).IsAbsolutePath() || !PXR_NS::SdfPath(settings.camera).IsPrimPath()) {
            *warnings += EffectInstance::tr("Thumbnail Camera, \"%1\", is not an absolute prim path such as /World/Camera.").arg(QString::fromStdString(settings.camera));

            return false;
        }
        const PXR_NS::SdfPath camera(settings.camera);
        std::string error;
        if (!HydraRender::renderableCamera(out->stage, camera, &error) || !HydraRender::cameraFrustum(out->stage, camera, out->time, aspect, HydraRender::eFitModeExpand, &out->frustum, &error)) {
            *warnings += EffectInstance::tr("Thumbnail Camera: %1").arg(QString::fromStdString(error));

            return false;
        }
        out->camera = camera;
    }

    if (settings.defaultLights) {
        const PXR_NS::SdfLayerRefPtr rig = SceneOps::createNodeLayer("component-thumbnail-rig");
        if (!rig || !authorRig(rig, out->frustum)) {
            const std::string errors = UsdExportLayout::takeUsdErrors(mark);
            *warnings += EffectInstance::tr("USD could not author the default lights%1").arg(errors.empty() ? QString::fromUtf8(".") : QString::fromUtf8(": ") + QString::fromStdString(errors));

            return false;
        }
        out->payload = SceneOps::appendLayer(out->payload, rig, uniqueLayerHash(rig));
        // Composed while the first stage still holds the files the component reads.
        const PXR_NS::UsdStageRefPtr lit = SceneOps::compose(out->payload);
        if (!lit) {
            const std::string errors = UsdExportLayout::takeUsdErrors(mark);
            *warnings += EffectInstance::tr("USD could not compose the thumbnail's scene%1").arg(errors.empty() ? QString::fromUtf8(".") : QString::fromUtf8(": ") + QString::fromStdString(errors));

            return false;
        }
        out->stage = lit;
    }

    return true;
} // buildScene
} // namespace ComponentThumbnail

NATRON_NAMESPACE_EXIT
