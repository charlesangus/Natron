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

#include "LensFlareUsdLights.h"

#include <algorithm>
#include <atomic>
#include <cfloat>
#include <climits>
#include <cmath>
#include <list>
#include <mutex>

#include "Engine/Nodes/Scene/UsdIncludes.h"

#include <pxr/usd/usdLux/blackbody.h>
#include <pxr/usd/usdLux/cylinderLight.h>
#include <pxr/usd/usdLux/diskLight.h>
#include <pxr/usd/usdLux/nonboundableLightBase.h>
#include <pxr/usd/usdLux/portalLight.h>

#include <QtCore/QMetaObject>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobChannelSelect.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/KnobReader.h"
#include "Engine/Nodes/Scene/HydraRenderImpl.h"
#include "Engine/Nodes/Scene/PrimSelector.h"
#include "Engine/Nodes/Scene/RenderSettingsPrim.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneNodeKnobs.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"

NATRON_NAMESPACE_ENTER

namespace {
constexpr double kGoldenAngle = 2.39996322972865332;
// Points a shaped light's angular size is measured over, apart from the occlusion samples so that size does not
// change with Occlusion Samples.
constexpr int kShapeSizeSamples = 64;

double
radicalInverse(unsigned int i)
{
    i = (i << 16u) | (i >> 16u);
    i = ((i & 0x55555555u) << 1u) | ((i & 0xAAAAAAAAu) >> 1u);
    i = ((i & 0x33333333u) << 2u) | ((i & 0xCCCCCCCCu) >> 2u);
    i = ((i & 0x0F0F0F0Fu) << 4u) | ((i & 0xF0F0F0F0u) >> 4u);
    i = ((i & 0x00FF00FFu) << 8u) | ((i & 0xFF00FF00u) >> 8u);

    return (double)i * 2.3283064365386963e-10;
}

template <typename T>
T
attributeValue(const PXR_NS::UsdAttribute& attribute,
               PXR_NS::UsdTimeCode time,
               const T& fallback)
{
    T value = fallback;
    if (!attribute || !attribute.Get(&value, time)) {
        return fallback;
    }

    return value;
}

// Any unit vector at right angles to n.
PXR_NS::GfVec3d
perpendicular(const PXR_NS::GfVec3d& n)
{
    const PXR_NS::GfVec3d other = (std::abs(n[0]) < 0.9) ? PXR_NS::GfVec3d(1., 0., 0.) : PXR_NS::GfVec3d(0., 1., 0.);

    return PXR_NS::GfCross(n, other).GetNormalized();
}

struct CameraView {
    PXR_NS::GfMatrix4d worldToCamera;
    PXR_NS::GfMatrix4d worldToClip;
    PXR_NS::GfVec3d position;
    PXR_NS::GfVec3d viewDirection;
    bool orthographic = false;
    RectD format;

    LensFlareUsdLights::Sample project(const PXR_NS::GfVec3d& world) const
    {
        LensFlareUsdLights::Sample sample;
        sample.depth = -worldToCamera.Transform(world)[2];
        const PXR_NS::GfVec4d clip = PXR_NS::GfVec4d(world[0], world[1], world[2], 1.) * worldToClip;
        if (!(sample.depth > 0.) || (std::abs(clip[3]) < 1e-12)) {
            return sample;
        }
        const double u = 0.5 * (clip[0] / clip[3] + 1.);
        const double v = 0.5 * (clip[1] / clip[3] + 1.);
        sample.x = format.x1 + u * (format.x2 - format.x1);
        sample.y = format.y1 + v * (format.y2 - format.y1);

        return sample;
    }

    // The unit vector from local's origin towards the camera, in local's frame.
    PXR_NS::GfVec3d towardsCamera(const PXR_NS::GfMatrix4d& localToWorld) const
    {
        const PXR_NS::GfMatrix4d worldToLocal = localToWorld.GetInverse();
        PXR_NS::GfVec3d towards = orthographic ? worldToLocal.TransformDir(-viewDirection) : worldToLocal.Transform(position);
        const double length = towards.GetLength();

        return (length > 1e-12) ? towards / length : PXR_NS::GfVec3d(0., 0., 1.);
    }
};

// The points of the light's shape the occlusion test looks at, in its own frame.
std::vector<PXR_NS::GfVec3d>
shapePoints(const PXR_NS::UsdPrim& prim,
            PXR_NS::UsdTimeCode time,
            const PXR_NS::GfVec3d& towardsCamera,
            int count)
{
    std::vector<PXR_NS::GfVec3d> points;
    const PXR_NS::GfVec3d origin(0., 0., 0.);
    const auto disc = [&](double radius, const PXR_NS::GfVec3d& a, const PXR_NS::GfVec3d& b) {
        for (int i = 0; i < count; ++i) {
            const double rho = radius * std::sqrt((i + 0.5) / count);
            const double theta = i * kGoldenAngle;
            points.push_back(a * (rho * std::cos(theta)) + b * (rho * std::sin(theta)));
        }
    };

    if (prim.IsA<PXR_NS::UsdLuxSphereLight>()) {
        const PXR_NS::UsdLuxSphereLight sphere(prim);
        const float radius = attributeValue<float>(sphere.GetRadiusAttr(), time, 0.5f);
        if (attributeValue<bool>(sphere.GetTreatAsPointAttr(), time, false) || !(radius > 0.f)) {
            points.push_back(origin);

            return points;
        }
        // The silhouette the camera sees is the disc at right angles to the line to it.
        const PXR_NS::GfVec3d a = perpendicular(towardsCamera);
        disc(radius, a, PXR_NS::GfCross(towardsCamera, a));

        return points;
    }
    if (prim.IsA<PXR_NS::UsdLuxDiskLight>()) {
        const float radius = attributeValue<float>(PXR_NS::UsdLuxDiskLight(prim).GetRadiusAttr(), time, 0.5f);
        if (!(radius > 0.f)) {
            points.push_back(origin);

            return points;
        }
        disc(radius, PXR_NS::GfVec3d(1., 0., 0.), PXR_NS::GfVec3d(0., 1., 0.));

        return points;
    }
    if (prim.IsA<PXR_NS::UsdLuxRectLight>()) {
        const PXR_NS::UsdLuxRectLight rect(prim);
        const double width = attributeValue<float>(rect.GetWidthAttr(), time, 1.f);
        const double height = attributeValue<float>(rect.GetHeightAttr(), time, 1.f);
        for (int i = 0; i < count; ++i) {
            const double u = (i + 0.5) / count;
            const double v = radicalInverse((unsigned int)i);
            points.push_back(PXR_NS::GfVec3d((u - 0.5) * width, (v - 0.5) * height, 0.));
        }

        return points;
    }
    if (prim.IsA<PXR_NS::UsdLuxCylinderLight>()) {
        const PXR_NS::UsdLuxCylinderLight cylinder(prim);
        const double length = attributeValue<float>(cylinder.GetLengthAttr(), time, 1.f);
        const double radius = attributeValue<bool>(cylinder.GetTreatAsLineAttr(), time, false) ? 0. : attributeValue<float>(cylinder.GetRadiusAttr(), time, 0.5f);
        const PXR_NS::GfVec3d axis(1., 0., 0.);
        PXR_NS::GfVec3d across = PXR_NS::GfCross(axis, towardsCamera);
        across = (across.GetLength() > 1e-6) ? across.GetNormalized() : PXR_NS::GfVec3d(0., 1., 0.);
        for (int i = 0; i < count; ++i) {
            const double u = (i + 0.5) / count;
            const double v = radicalInverse((unsigned int)i);
            points.push_back(axis * ((u - 0.5) * length) + across * ((2. * v - 1.) * radius));
        }

        return points;
    }
    points.push_back(origin);

    return points;
} // shapePoints
} // anonymous namespace

bool
LensFlareUsdLights::collect(const ScenePayload& scene,
                            const Settings& settings,
                            Result* result,
                            std::string* errorMessage)
{
    *result = Result();
    errorMessage->clear();
    if (scene.isEmpty()) {
        *errorMessage = "The Scene input holds no scene.";

        return false;
    }
    const double width = settings.format.x2 - settings.format.x1;
    const double height = settings.format.y2 - settings.format.y1;
    if (!(width > 0.) || !(height > 0.)) {
        *errorMessage = "There is no format to place the lights on.";

        return false;
    }
    const SceneLoadSetPtr baseLoadSet = SceneEvaluationContext::current().loadSet;
    const SceneLoadSetPtr loadSet = settings.cameraPath.empty() ? baseLoadSet : SceneLoadSet::withPaths(baseLoadSet, std::vector<std::string>(1, settings.cameraPath));
    SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(scene, loadSet, errorMessage);
    const PXR_NS::UsdStageRefPtr stage = lease.getStage();
    if (!stage) {
        if (errorMessage->empty()) {
            *errorMessage = "USD could not compose the Scene input.";
        }

        return false;
    }

    std::string cameraPath = settings.cameraPath;
    HydraRender::FitModeEnum fit = HydraRender::eFitModeExpand;
    const PXR_NS::UsdRenderSettings settingsPrim = RenderSettingsPrim::activePrim(stage, scene.getMetadata().renderSettingsPrimPath, nullptr);
    if (settingsPrim) {
        const RenderSettingsPrim::StandardAttributes standard = RenderSettingsPrim::standardAttributes(settingsPrim);
        // A policy no fit does falls back to expanding, as USDRender's render does.
        (void)HydraRender::fitModeForPolicy(standard.aspectRatioConformPolicy, &fit);
        if (cameraPath.empty() && !standard.camera.IsEmpty()) {
            cameraPath = standard.camera.GetString();
        }
    }
    if (cameraPath.empty()) {
        const std::vector<PXR_NS::SdfPath> cameras = HydraRender::cameraPaths(stage);
        if (cameras.empty()) {
            *errorMessage = "The Scene input has no camera to see its lights through.";

            return false;
        }
        cameraPath = cameras.front().GetString();
    }
    if (!PXR_NS::SdfPath::IsValidPathString(cameraPath) || !PXR_NS::SdfPath(cameraPath).IsAbsolutePath()) {
        *errorMessage = "\"" + cameraPath + "\" is not a valid camera path.";

        return false;
    }
    const PXR_NS::UsdGeomCamera camera(stage->GetPrimAtPath(PXR_NS::SdfPath(cameraPath)));
    if (!camera) {
        *errorMessage = "The Scene input has no camera at " + cameraPath + ".";

        return false;
    }

    const PXR_NS::UsdTimeCode time(SceneOps::frameToTimeCode(scene, settings.frame, settings.framesPerSecond));
    const double aspect = width / height;
    PXR_NS::GfFrustum frustum;
    if (!HydraRender::cameraFrustum(stage, PXR_NS::SdfPath(cameraPath), time, aspect, fit, &frustum, errorMessage)) {
        return false;
    }
    CameraView view;
    view.worldToCamera = frustum.ComputeViewMatrix();
    view.worldToClip = view.worldToCamera * frustum.ComputeProjectionMatrix();
    view.position = frustum.GetPosition();
    view.viewDirection = frustum.ComputeViewDirection();
    view.orthographic = frustum.GetProjectionType() == PXR_NS::GfFrustum::Orthographic;
    view.format = settings.format;

    const double horizontalAperture = attributeValue<float>(camera.GetHorizontalApertureAttr(), time, 20.955f);
    const double verticalAperture = attributeValue<float>(camera.GetVerticalApertureAttr(), time, 15.2908f);
    result->cameraPath = cameraPath;
    switch (fit) {
    case HydraRender::eFitModeFill:
        result->sensorWidthMm = std::min(horizontalAperture, verticalAperture * aspect);
        break;
    case HydraRender::eFitModeHorizontal:
        result->sensorWidthMm = horizontalAperture;
        break;
    case HydraRender::eFitModeVertical:
        result->sensorWidthMm = verticalAperture * aspect;
        break;
    case HydraRender::eFitModeExpand:
        result->sensorWidthMm = std::max(horizontalAperture, verticalAperture * aspect);
        break;
    }

    std::vector<PXR_NS::SdfPath> paths;
    if (!SceneOps::selectPrims(stage, settings.pattern, &paths, errorMessage, true /*traverseInstanceProxies*/)) {
        if (errorMessage->empty()) {
            *errorMessage = "Light Pattern selects nothing it can parse.";
        } else {
            *errorMessage = "Light Pattern: " + *errorMessage;
        }

        return false;
    }

    const int count = std::max(1, settings.occlusionSamples);
    PXR_NS::UsdGeomXformCache xforms(time);
    for (const PXR_NS::SdfPath& path : paths) {
        const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(path);
        if (!prim || !prim.HasAPI<PXR_NS::UsdLuxLightAPI>() || prim.IsA<PXR_NS::UsdLuxNonboundableLightBase>() || prim.IsA<PXR_NS::UsdLuxPortalLight>()) {
            continue;
        }
        const PXR_NS::UsdGeomImageable imageable(prim);
        if (imageable && (imageable.ComputeVisibility(time) == PXR_NS::UsdGeomTokens->invisible)) {
            continue;
        }
        const PXR_NS::UsdLuxLightAPI lightApi(prim);
        const double intensity = attributeValue<float>(lightApi.GetIntensityAttr(), time, 1.f)
            * std::exp2((double)attributeValue<float>(lightApi.GetExposureAttr(), time, 0.f))
            * settings.intensityScale;
        if (!(intensity > 0.) || !std::isfinite(intensity)) {
            continue;
        }
        const PXR_NS::GfMatrix4d localToWorld = xforms.GetLocalToWorldTransform(prim);
        const PXR_NS::GfVec3d centre = localToWorld.Transform(PXR_NS::GfVec3d(0., 0., 0.));
        const Sample centreSample = view.project(centre);
        if (!(centreSample.depth > 0.)) {
            continue;
        }

        Light light;
        light.path = path.GetString();
        light.x = centreSample.x;
        light.y = centreSample.y;
        light.depth = centreSample.depth;
        light.intensity = intensity;
        if (!view.orthographic) {
            const PXR_NS::GfVec3d local = view.worldToCamera.Transform(centre);
            const PXR_NS::GfVec3d direction = PXR_NS::GfVec3d(local[0], local[1], -local[2]).GetNormalized();
            light.direction = { direction[0], direction[1], direction[2] };
        }
        PXR_NS::GfVec3f colour = attributeValue<PXR_NS::GfVec3f>(lightApi.GetColorAttr(), time, PXR_NS::GfVec3f(1.f));
        if (attributeValue<bool>(lightApi.GetEnableColorTemperatureAttr(), time, false)) {
            const PXR_NS::GfVec3f blackbody = PXR_NS::UsdLuxBlackbodyTemperatureAsRgb(attributeValue<float>(lightApi.GetColorTemperatureAttr(), time, 6500.f));
            colour = PXR_NS::GfCompMult(colour, blackbody);
        }
        light.tint = { colour[0], colour[1], colour[2] };

        const PXR_NS::GfVec3d towardsCamera = view.towardsCamera(localToWorld);
        for (const PXR_NS::GfVec3d& point : shapePoints(prim, time, towardsCamera, count)) {
            light.samples.push_back(view.project(localToWorld.Transform(point)));
        }
        if (!view.orthographic) {
            const PXR_NS::GfVec3d centreDirection(light.direction[0], light.direction[1], light.direction[2]);
            double squaredAngles = 0.;
            int angles = 0;
            for (const PXR_NS::GfVec3d& point : shapePoints(prim, time, towardsCamera, kShapeSizeSamples)) {
                const PXR_NS::GfVec3d local = view.worldToCamera.Transform(localToWorld.Transform(point));
                const PXR_NS::GfVec3d towards(local[0], local[1], -local[2]);
                if (towards.GetLength() > 0.) {
                    const double angle = std::atan2(PXR_NS::GfCross(towards, centreDirection).GetLength(), PXR_NS::GfDot(towards, centreDirection));
                    squaredAngles += angle * angle;
                    ++angles;
                }
            }
            // The points spread evenly by area, and such points over a disc of radius R lie at a mean
            // squared distance of R * R / 2 from its centre. A point light gives a single point.
            if (angles > 1) {
                light.angularRadius = std::sqrt(2. * squaredAngles / angles);
            }
        }
        result->lights.push_back(light);
    }

    return true;
} // LensFlareUsdLights::collect

double
LensFlareUsdLights::visibleFraction(const Light& light,
                                    const DepthSampler& depthAt,
                                    double tolerance)
{
    if (light.samples.empty() || !depthAt) {
        return 1.;
    }
    int visible = 0;
    for (const Sample& sample : light.samples) {
        if (!(sample.depth > 0.)) {
            ++visible;
            continue;
        }
        const float depth = depthAt(sample.x, sample.y);
        if (!std::isfinite(depth) || !(depth > 0.f) || (depth >= sample.depth * (1. - tolerance))) {
            ++visible;
        }
    }

    return (double)visible / (double)light.samples.size();
}

bool
LensFlareUsdLights::sampleBounds(const std::vector<Light>& lights,
                                 RectD* bounds)
{
    bool any = false;
    for (const Light& light : lights) {
        for (const Sample& sample : light.samples) {
            if (!(sample.depth > 0.)) {
                continue;
            }
            if (!any) {
                *bounds = RectD(sample.x, sample.y, sample.x, sample.y);
                any = true;
            } else {
                bounds->x1 = std::min(bounds->x1, sample.x);
                bounds->y1 = std::min(bounds->y1, sample.y);
                bounds->x2 = std::max(bounds->x2, sample.x);
                bounds->y2 = std::max(bounds->y2, sample.y);
            }
        }
    }

    return any;
}

bool
LensFlareUsdLights::depthRegion(const std::vector<Light>& lights,
                                double par,
                                unsigned int mipmapLevel,
                                RectD* region)
{
    if (!sampleBounds(lights, region)) {
        return false;
    }
    const double pixel = (double)(1u << mipmapLevel);
    const double pixelWidth = pixel * ((par > 0.) ? par : 1.);
    region->x1 -= pixelWidth;
    region->x2 += pixelWidth;
    region->y1 -= pixel;
    region->y2 += pixel;

    return true;
}

bool
LensFlareUsdLights::Cache::Key::operator==(const Key& other) const
{
    return (hash == other.hash) && (time == other.time) && (view == other.view) && (format == other.format);
}

LensFlareUsdLights::Cache::Cache(std::size_t capacity)
    : _capacity(std::max<std::size_t>(1, capacity))
{
}

bool
LensFlareUsdLights::Cache::find(const Key& key,
                                OutcomeEnum* status,
                                Result* result,
                                std::string* errorMessage) const
{
    std::lock_guard<std::mutex> lock(_mutex);
    for (const Entry& entry : _entries) {
        if (entry.key == key) {
            *status = entry.status;
            *result = entry.result;
            *errorMessage = entry.errorMessage;

            return true;
        }
    }

    return false;
}

void
LensFlareUsdLights::Cache::store(const Key& key,
                                 OutcomeEnum status,
                                 const Result& result,
                                 const std::string& errorMessage)
{
    if (status == eOutcomeAborted) {
        return;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    for (std::deque<Entry>::iterator it = _entries.begin(); it != _entries.end(); ++it) {
        if (it->key == key) {
            _entries.erase(it);
            break;
        }
    }
    Entry entry;
    entry.key = key;
    entry.status = status;
    entry.result = result;
    entry.errorMessage = errorMessage;
    _entries.push_front(std::move(entry));
    while (_entries.size() > _capacity) {
        _entries.pop_back();
    }
}

struct LensFlareUsdLights::Implementation {
    EffectInstance* effect = nullptr;
    int sceneInput = -1;
    int depthInput = -1;

    KnobBoolWPtr usdLights;
    SceneCameraPathKnobs camera;
    PrimSelector pattern;
    KnobDoubleWPtr intensityScale;
    KnobChannelSelectWPtr depthLayer;
    KnobIntWPtr occlusionSamples;
    KnobDoubleWPtr occlusionTolerance;
    KnobDoubleWPtr sensorSize;

    SceneMenuRefresh menuRefresh;
    std::atomic<bool> menuRefreshPending { false };

    Cache cache;

    void updateSensorSize(bool active)
    {
        if (KnobDoublePtr knob = sensorSize.lock()) {
            knob->setAllDimensionsEnabled(!active);
        }
    }

    void scheduleMenuRefresh()
    {
        if (menuRefreshPending.exchange(true)) {
            return;
        }
        // The hooks that call this fire mid-recompute of a hash, before the upstream scene settled.
        QMetaObject::invokeMethod(effect, [this]() {
            menuRefreshPending = false;
            refreshMenu(); }, Qt::QueuedConnection);
    }

    std::shared_ptr<SceneMenuJob> refreshMenu()
    {
        bool noViewer = false;
        const SceneEvaluationContext viewerContext = menuRefresh.getContext(effect, &noViewer);
        const EffectInstancePtr input = effect->getInput(sceneInput);
        const double time = effect->getCurrentTime();
        SceneEvaluationContext context = viewerContext;
        if (input) {
            context = SceneNodeAuthoring::getCameraMenuContext(viewerContext, camera.getPath());
            if (!context.hasSameLoadSet(viewerContext)) {
                context.id = menuRefresh.getMappedContextId();
            }
            context.reach = std::make_shared<SceneLoadReach>();
        }
        SceneMenuRefresh::WorkFunc work = [weakInput = EffectInstanceWPtr(input), time, context](const SceneMenuJob& job,
                                                                                                 SceneMenuJob::Result* result) {
            result->lists.resize(1);
            // The menu lists what the whole stage holds.
            if (context.reach) {
                context.reach->add(std::vector<std::string>(1, std::string("/")));
            }
            ScenePayload scene;
            SceneQueryPool::Lease lease;
            if (!SceneNodeAuthoring::borrowMenuScene(weakInput, time, context, job, &scene, &lease)) {
                return;
            }
            for (const PXR_NS::SdfPath& path : HydraRender::cameraPaths(lease.getStage())) {
                result->lists[0].push_back(path.GetString());
            }
            result->unsearched = SceneNodeAuthoring::countMenuUnsearched(lease.getStage(), context);
        };

        return menuRefresh.start(effect, context, noViewer, work, [this](const std::shared_ptr<SceneMenuJob>& job) {
            if (!menuRefresh.take(job)) {
                return;
            }
            const SceneMenuJob::Result result = job->getResult();
            camera.refreshMenu(result.lists.empty() ? std::vector<std::string>() : result.lists[0], false, result.unsearched, job->hasNoViewer());
        });
    }
};

LensFlareUsdLights::LensFlareUsdLights(EffectInstance* effect,
                                       int sceneInput,
                                       int depthInput)
    : _imp(new Implementation())
{
    _imp->effect = effect;
    _imp->sceneInput = sceneInput;
    _imp->depthInput = depthInput;
    Implementation* imp = _imp.get();
    _imp->menuRefresh.setRerun([imp]() { return imp->refreshMenu(); });
}

LensFlareUsdLights::~LensFlareUsdLights()
{
}

void
LensFlareUsdLights::createKnobs(const KnobDoublePtr& sensorSize)
{
    EffectInstance* effect = _imp->effect;
    _imp->sensorSize = sensorSize;
    const KnobPagePtr page = AppManager::createKnob<KnobPage>(effect, EffectInstance::tr("USD"));

    {
        KnobBoolPtr knob = AppManager::createKnob<KnobBool>(effect, EffectInstance::tr("USD Lights"));
        knob->setName(kLensFlareParamUsdLights);
        knob->setHintToolTip(EffectInstance::tr("Flares the UsdLux lights of the Scene input's scene, seen through Camera, besides the lights "
                                                "of the Controls page. Sensor Size then comes from the camera's aperture. Distant and dome "
                                                "lights, invisible lights and lights behind the camera give no flare. Has no effect with nothing connected "
                                                "to Scene."));
        knob->setAnimationEnabled(false);
        knob->setDefaultValue(true);
        page->addKnob(knob);
        _imp->usdLights = knob;
    }
    _imp->camera.create(effect, page, kLensFlareParamCamera, kLensFlareParamCameraPath,
                        EffectInstance::tr("The cameras of the Scene input's scene: picking one sets Camera Path to it."),
                        EffectInstance::tr("The path of the camera the lights are seen through. Empty, the camera of the scene's "
                                           "active render settings prim is used, else its first camera, as USDRender does. The "
                                           "camera's aperture is conformed to the format as USDRender conforms it, by the render "
                                           "settings prim's aspect ratio conform policy or else by expanding it, so the flares land "
                                           "on the lights of its image."));
    _imp->pattern.create(effect, page, kLensFlareParamLightPattern, EffectInstance::tr("Light Pattern"),
                         EffectInstance::tr("The lights to flare. Only prims with the UsdLux light API among those it selects "
                                            "flare; the default selects every light."));
    if (KnobStringPtr knob = _imp->pattern.getKnob()) {
        knob->setDefaultValue(kLensFlareDefaultLightPattern);
    }
    {
        KnobDoublePtr knob = AppManager::createKnob<KnobDouble>(effect, EffectInstance::tr("USD Intensity Scale"));
        knob->setName(kLensFlareParamUsdIntensityScale);
        knob->setHintToolTip(EffectInstance::tr("Multiplies the brightness of every USD light: its intensity times two to its exposure, "
                                                "times its colour and, when enabled, its colour temperature's colour."));
        knob->setMinimum(0.);
        knob->setMaximum(DBL_MAX);
        knob->setDisplayMinimum(0.);
        knob->setDisplayMaximum(10.);
        knob->setDefaultValue(1.);
        page->addKnob(knob);
        _imp->intensityScale = knob;
    }
    {
        KnobChannelSelectPtr knob = AppManager::createKnob<KnobChannelSelect>(effect, EffectInstance::tr("Depth Layer"));
        knob->setName(kLensFlareParamDepthLayer);
        knob->setAnimationEnabled(false);
        knob->setDefaultValue(knob->encode(kLensFlareDefaultDepthLayer));
        knob->setHintToolTip(EffectInstance::tr("The channel of the Depth input holding the distance along the camera's view axis, as "
                                                "USDRender's depth.Z does. A USD light's flare is dimmed by the share of its shape this "
                                                "depth hides. With nothing connected to Depth, or None, nothing is hidden."));
        page->addKnob(knob);
        _imp->depthLayer = knob;
        // An undeclared channel selector has no input to list, so every value reads as missing.
        effect->getNode()->declareLayerKnob(knob, _imp->depthInput, LayerKnobSpec::eRoleInputBound);
    }
    {
        KnobIntPtr knob = AppManager::createKnob<KnobInt>(effect, EffectInstance::tr("Occlusion Samples"));
        knob->setName(kLensFlareParamOcclusionSamples);
        knob->setHintToolTip(EffectInstance::tr("How many points over a sphere, disk, rect or cylinder light the depth is compared at; "
                                                "the flare is scaled by the share of them that are visible. A point light is one point."));
        knob->setMinimum(1);
        knob->setMaximum(INT_MAX);
        knob->setDisplayMinimum(1);
        knob->setDisplayMaximum(64);
        knob->setDefaultValue(kLensFlareDefaultOcclusionSamples);
        page->addKnob(knob);
        _imp->occlusionSamples = knob;
    }
    {
        KnobDoublePtr knob = AppManager::createKnob<KnobDouble>(effect, EffectInstance::tr("Occlusion Tolerance"));
        knob->setName(kLensFlareParamOcclusionTolerance);
        knob->setHintToolTip(EffectInstance::tr("How much nearer than a point of the light, as a fraction of its distance, the depth must "
                                                "be to hide it, so that the light's own surface in the depth does not."));
        knob->setMinimum(0.);
        knob->setMaximum(1.);
        knob->setDisplayMinimum(0.);
        knob->setDisplayMaximum(0.1);
        knob->setDefaultValue(kLensFlareDefaultOcclusionTolerance);
        page->addKnob(knob);
        _imp->occlusionTolerance = knob;
    }
} // LensFlareUsdLights::createKnobs

bool
LensFlareUsdLights::knobChanged(KnobI* k,
                                ValueChangedReasonEnum reason)
{
    if (!k || (reason == eValueChangedReasonTimeChanged)) {
        return false;
    }
    bool menuStale = false;
    if (_imp->camera.knobChanged(k, reason, &menuStale)) {
        if (menuStale) {
            _imp->scheduleMenuRefresh();
        }

        return true;
    }
    if (k == _imp->usdLights.lock().get()) {
        _imp->updateSensorSize(isActive());

        return true;
    }

    return false;
}

void
LensFlareUsdLights::onInputChanged(int inputNb)
{
    if (inputNb != _imp->sceneInput) {
        return;
    }
    _imp->updateSensorSize(isActive());
    _imp->scheduleMenuRefresh();
}

void
LensFlareUsdLights::onNodeHashChanged()
{
    if (_imp->effect->getInput(_imp->sceneInput)) {
        _imp->scheduleMenuRefresh();
    }
}

void
LensFlareUsdLights::quitBackgroundWork(bool blocking)
{
    _imp->menuRefresh.quit(blocking);
}

bool
LensFlareUsdLights::isActive() const
{
    const KnobBoolPtr knob = _imp->usdLights.lock();

    return knob && knob->getValue() && _imp->effect->getInput(_imp->sceneInput);
}

LensFlareUsdLights::OutcomeEnum
LensFlareUsdLights::lightsAt(U64 renderHash,
                             double time,
                             ViewIdx view,
                             const RectD& format,
                             Result* result,
                             std::string* errorMessage)
{
    Cache::Key key;
    key.hash = renderHash;
    key.time = time;
    key.view = (int)view;
    key.format = format;
    OutcomeEnum status = eOutcomeOk;
    if (_imp->cache.find(key, &status, result, errorMessage)) {
        return status;
    }

    const KnobReader reader(time, view);
    Settings settings;
    settings.cameraPath = _imp->camera.getPath();
    settings.pattern = _imp->pattern.getExpression();
    settings.frame = time;
    const AppInstancePtr app = _imp->effect->getApp();
    settings.framesPerSecond = app ? app->getProjectFrameRate() : 24.;
    settings.format = format;
    settings.intensityScale = reader.valueOr(_imp->intensityScale, 1.);
    settings.occlusionSamples = reader.valueOr(_imp->occlusionSamples, kLensFlareDefaultOcclusionSamples);

    *result = Result();
    errorMessage->clear();
    const EffectInstancePtr input = _imp->effect->getInput(_imp->sceneInput);
    ScenePayload scene;
    if (!input) {
        status = eOutcomeFailed;
        *errorMessage = "Nothing is connected to the Scene input.";
    } else {
        const EffectInstance::RenderRoIRetCode code = input->evaluateScene(EffectInstance::EvaluateSceneArgs(time, view), &scene, errorMessage);
        if ((code == EffectInstance::eRenderRoIRetCodeAborted) || _imp->effect->aborted()) {
            status = eOutcomeAborted;
            errorMessage->clear();
        } else if (code != EffectInstance::eRenderRoIRetCodeOk) {
            status = eOutcomeFailed;
            if (errorMessage->empty()) {
                *errorMessage = "The Scene input could not be evaluated.";
            }
        } else if (!collect(scene, settings, result, errorMessage)) {
            status = eOutcomeFailed;
        }
    }
    if (status != eOutcomeOk) {
        *result = Result();
    }
    _imp->cache.store(key, status, *result, *errorMessage);

    return status;
} // LensFlareUsdLights::lightsAt

bool
LensFlareUsdLights::depthChannel(double time,
                                 ViewIdx view,
                                 ImageLayerDesc* layer,
                                 int* channel) const
{
    const KnobChannelSelectPtr knob = _imp->depthLayer.lock();
    if (!knob || knob->isNone() || !_imp->effect->getInput(_imp->depthInput)) {
        return false;
    }
    std::list<ImageLayerDesc> present;
    _imp->effect->getPresentLayers(time, view, _imp->depthInput, &present);

    return knob->resolve(present, layer, channel) && (*channel >= 0);
}

double
LensFlareUsdLights::occlusionTolerance(double time,
                                       ViewIdx view) const
{
    const KnobReader reader(time, view);

    return reader.valueOr(_imp->occlusionTolerance, kLensFlareDefaultOcclusionTolerance);
}

NATRON_NAMESPACE_EXIT
