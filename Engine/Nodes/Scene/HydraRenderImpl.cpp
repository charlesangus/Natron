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

#include "HydraRenderImpl.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <functional>
#include <future>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <thread>
#include <unordered_map>
#include <utility>

#if defined(__x86_64__)
#include <immintrin.h>
#endif

#include <sys/resource.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <QCoreApplication>
#include <QDebug>
#include <QDir>
#include <QFileInfo>
#include <QStringList>
#include <QThread>

#ifdef emit
#define NATRON_HYDRARENDER_RESTORE_EMIT
#undef emit
#endif
#include <pxr/base/gf/half.h>
#include <pxr/base/gf/rect2i.h>
#include <pxr/base/gf/vec2f.h>
#include <pxr/base/gf/vec2i.h>
#include <pxr/base/gf/vec3d.h>
#include <pxr/base/gf/vec4d.h>
#include <pxr/base/gf/vec4f.h>
#include <pxr/base/tf/errorMark.h>
#include <pxr/base/tf/stringUtils.h>
#include <pxr/base/vt/types.h>
#include <pxr/imaging/cameraUtil/conformWindow.h>
#include <pxr/imaging/cameraUtil/framing.h>
#include <pxr/imaging/garch/glApi.h>
#include <pxr/imaging/glf/simpleLight.h>
#include <pxr/imaging/glf/simpleMaterial.h>
#include <pxr/imaging/hd/aov.h>
#include <pxr/imaging/hd/driver.h>
#include <pxr/imaging/hd/renderBuffer.h>
#include <pxr/imaging/hd/sceneIndex.h>
#include <pxr/imaging/hd/tokens.h>
#include <pxr/imaging/hd/types.h>
#include <pxr/imaging/hd/visibilitySchema.h>
#include <pxr/imaging/hdx/taskControllerSceneIndex.h>
#include <pxr/imaging/hdx/tokens.h>
#include <pxr/imaging/hgi/hgi.h>
#include <pxr/imaging/hgi/texture.h>
#include <pxr/imaging/hgi/tokens.h>
#include <pxr/imaging/hgiGL/texture.h>
#include <pxr/usd/sdf/layer.h>
#include <pxr/usd/sdf/schema.h>
#include <pxr/usd/usd/primRange.h>
#include <pxr/usd/usd/tokens.h>
#include <pxr/usd/usdGeom/camera.h>
#include <pxr/usd/usdGeom/tokens.h>
#include <pxr/usd/usdVol/openVDBAsset.h>
#include <pxr/usd/usdVol/volume.h>
#include <pxr/usdImaging/usdImagingGL/engine.h>
#include <pxr/usdImaging/usdImagingGL/renderParams.h>
#ifdef NATRON_HYDRARENDER_RESTORE_EMIT
#undef NATRON_HYDRARENDER_RESTORE_EMIT
#define emit
#endif

#include "Engine/DeepCompaction.h"
#include "Engine/MemoryGuard.h"
#include "Engine/Nodes/Keyer/CryptomatteSupport.h"
#include "Engine/Nodes/Scene/AovLayers.h"
#include "Engine/Nodes/Scene/CyclesAovs.h"
#include "Engine/Nodes/Scene/DelegateSupport.h"
#include "Engine/Nodes/Scene/EngineLifecycle.h"
#include "Engine/Nodes/Scene/EngineReaper.h"
#include "Engine/Nodes/Scene/HeadlessGLContext.h"
#include "Engine/Nodes/Scene/HydraDeepHost.h"
#include "Engine/Nodes/Scene/HydraGLContext.h"
#include "Engine/Nodes/Scene/LiveTextureSceneIndex.h"
#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/MoonRayAovs.h"
#include "Engine/Nodes/Scene/MoonRayRuntime.h"
#include "Engine/Nodes/Scene/MoonRaySettings.h"
#include "Engine/Nodes/Scene/MoonRayStall.h"
#include "Engine/Nodes/Scene/MoonRayVolumeFields.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxColour.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxDiagnostics.h"
#include "Engine/Nodes/Scene/Mtlx/MtlxSceneIndex.h"
#include "Engine/Nodes/Scene/RenderDelegates.h"
#include "Engine/Nodes/Scene/RenderSettingsKnobs.h"
#include "Engine/Nodes/Scene/SceneCaches.h"
#include "Engine/Nodes/Scene/SceneDrawFilter.h"
#include "Engine/Nodes/Scene/SceneStage.h"
#include "Engine/Nodes/Scene/SceneWriteBarrier.h"
#include "Engine/Nodes/Scene/StormGLSection.h"
#include "Engine/Nodes/Scene/StormIdPass.h"
#include "Engine/Nodes/Scene/StormLightUnitsFilter.h"
#include "Engine/Nodes/Scene/StormPtexBindingFilter.h"
#include "Engine/Nodes/Scene/StormPtexBudget.h"
#include "Engine/Nodes/Scene/Utility/UtilityRenderBuffer.h"
#include "Engine/Nodes/Scene/Utility/UtilityRenderDelegate.h"
#ifdef NATRON_HAVE_GPU
#include "Engine/AppManager.h"
#include "Engine/Gpu/GpuDevice.h"
#include "Engine/Gpu/GpuRecord.h"
#include "Engine/GpuContext.h"
#include "Engine/Nodes/Image/GpuRender.h"
#include "Engine/Nodes/Scene/Utility/WavefrontGpu.h"
#include "Engine/RectI.h"
#endif
#include "Engine/Nodes/Scene/StormTextureBudget.h"
#include "Engine/Nodes/Scene/Utility/UtilityProfile.h"
#include "Engine/PoolParallelFor.h"
#include "Engine/Project.h"
#include "Engine/TLSHolder.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

using namespace HydraStall;

namespace {
// Storm renders a frame in passes until it converges; a rasterizer needs one.
const int kMaxRenderPasses = 8;

// Hydra's worker threads rethrow into the caller of Render(), and nothing above it handles an
// exception. False with what() in *what when one came out, and with *what empty when stopped()
// was true just before the Render() call, which is then not made: the render thread must not
// begin a pass for a cancel the waiting caller has not yet relayed.
bool
renderGuarded(UsdImagingGLEngine* engine,
              const UsdPrim& root,
              const UsdImagingGLRenderParams& params,
              std::string* what,
              const std::function<bool()>& stopped = std::function<bool()>(),
              const char* site = "viewer")
{
    try {
        RenderDelegates::runRenderFaultHook();
        const bool skipped = stopped && stopped();
        if (utilityProfile::probeEnabled()) {
            std::fprintf(stderr, "[  PROBE   ] hydra render pass from %s, skipped %d\n", site, (int)skipped);
        }
        if (skipped) {
            return false;
        }
        RenderDelegates::runRenderStartHook();
        if (RenderDelegates::isStorm(engine->GetCurrentRendererId().GetString())) {
            StormTextureBudget::sampleFreeVideoMemory();
        }
        const utilityProfile::Scope timed(utilityProfile::Stage::RenderCall);
        engine->Render(root, params);
    } catch (const std::exception& e) {
        *what = e.what();
        if (what->empty()) {
            *what = "unknown exception";
        }

        return false;
    } catch (...) {
        *what = "unknown exception";

        return false;
    }

    return true;
}

// How long a render of another delegate waits between its passes, polling for convergence.
const std::chrono::milliseconds kConvergencePoll(10);

// How long a delegate may show no sign of a restart in its progress before its engine is made
// again: until it shows one its buffers may hold the render of before, which is not read.
const std::chrono::milliseconds kRestartUnseen(2000);

// The error notices MoonRay logged, those of a stalled session then those of log, distinct ones in
// order, one per line; empty if none.
std::string
loggedErrorsOf(const std::vector<MoonRayAovs::Notice>& stalledNotices,
               const MoonRayAovs::LogCapture* log)
{
    std::vector<MoonRayAovs::Notice> notices = stalledNotices;
    if (log) {
        const std::vector<MoonRayAovs::Notice> current = log->notices();
        notices.insert(notices.end(), current.begin(), current.end());
    }
    std::string errors;
    std::set<std::string> seen;
    for (const MoonRayAovs::Notice& notice : notices) {
        if ((notice.level == MoonRayAovs::Notice::eLevelError) && !notice.text.empty() && seen.insert(notice.text).second) {
            errors += (errors.empty() ? std::string() : std::string("\n")) + notice.text;
        }
    }

    return errors;
}

// How long a render waits, before restarting a converged Cycles session, for it to say it is idle:
// it marks its buffers converged a moment before, and its progress holds still only after.
const std::chrono::milliseconds kIdleSettle(250);
// How often that wait reads the stats again.
const std::chrono::milliseconds kSettlePoll(5);

// The samples per pixel the delegate reports rendered, -1 if it reports none: Cycles' annotation
// carries "Sample N/M", "Sample N" when uncapped.
int
samplesOf(const VtDictionary& stats,
          int cap)
{
    const VtDictionary::const_iterator annotation = stats.find("renderProgressAnnotation");
    if ((annotation != stats.end()) && annotation->second.IsHolding<std::string>()) {
        const std::string& text = annotation->second.UncheckedGet<std::string>();
        const std::string::size_type at = text.find("Sample ");
        if (at != std::string::npos) {
            int samples = -1;
            if (std::sscanf(text.c_str() + at + 7, "%d", &samples) == 1) {
                return samples;
            }
        }
    }
    const VtDictionary::const_iterator fraction = stats.find("fractionDone");
    if ((cap > 0) && (fraction != stats.end()) && fraction->second.IsHolding<double>()) {
        return (int)std::floor(fraction->second.UncheckedGet<double>() * cap + 1e-6);
    }

    return -1;
}

int
intOf(const VtValue& value,
      int fallback)
{
    if (value.IsHolding<int>()) {
        return value.UncheckedGet<int>();
    }
    if (value.IsHolding<unsigned int>()) {
        return (int)value.UncheckedGet<unsigned int>();
    }
    if (value.IsHolding<long>()) {
        return (int)value.UncheckedGet<long>();
    }
    if (value.IsHolding<long long>()) {
        return (int)value.UncheckedGet<long long>();
    }
    if (value.IsHolding<double>()) {
        return (int)value.UncheckedGet<double>();
    }
    if (value.IsHolding<float>()) {
        return (int)value.UncheckedGet<float>();
    }

    return fallback;
}

// How many images hdMoonray has taken in from its render session, -1 when its stats carry none:
// messages of statistics alone leave it as it was. It is there only while the frame is incomplete,
// and starts again at 0 with a new session, so only a count unlike the last one means a new image.
int
moonRayImageCountOf(const VtDictionary& stats)
{
    const VtDictionary::const_iterator count = stats.find("imageCount");

    return (count == stats.end()) ? -1 : intOf(count->second, -1);
}

// The delegate's setting of its samples per pixel: Hydra's generic one, or one of its own ending
// in "samples".
TfToken
samplesSettingKey(const UsdImagingGLRendererSettingsList& settings)
{
    for (const UsdImagingGLRendererSetting& setting : settings) {
        if (setting.key == HdRenderSettingsTokens->convergedSamplesPerPixel) {
            return setting.key;
        }
    }
    for (const UsdImagingGLRendererSetting& setting : settings) {
        const std::string& key = setting.key.GetString();
        const std::string suffix = ":samples";
        if ((setting.type == UsdImagingGLRendererSetting::TYPE_INT) && ((key == "samples") || ((key.size() > suffix.size()) && (key.compare(key.size() - suffix.size(), suffix.size(), suffix) == 0)))) {
            return setting.key;
        }
    }

    return TfToken();
}

// The samples per pixel engine's settings ask for, 0 if it says none. MoonRay's pixel samples are a
// scene variable its delegate does not declare, and the square root of the samples per pixel the
// count is.
int
targetSamplesOf(UsdImagingGLEngine* engine,
                bool moonRay)
{
    const UsdImagingGLRendererSettingsList list = engine->GetRendererSettingsList();
    const TfToken key = moonRay ? TfToken(MoonRaySettings::samplesKey()) : samplesSettingKey(list);
    int target = 0;
    if (!key.IsEmpty()) {
        target = intOf(engine->GetRendererSetting(key), 0);
        for (const UsdImagingGLRendererSetting& setting : list) {
            if ((target <= 0) && (setting.key == key)) {
                target = intOf(setting.defValue, 0);
            }
        }
    }
    // A pixel samples knob left at MoonRay's default sends no setting, and the delegate answers
    // nothing for a key it was never given.
    if (moonRay && (target <= 0)) {
        target = MoonRaySettings::defaultPixelSamples();
    }
    if (moonRay && (target > 0)) {
        target *= target;
    }

    return target;
}

// What Natron Utility's stats say of the passes its running or last frame has shown.
struct UtilityShownPasses {
    std::uint64_t frame = 0;
    std::size_t passes = 0;
    std::size_t wanted = 0;
    bool progressive = false;
};

UtilityShownPasses
utilityShownPasses(const VtDictionary& stats)
{
    UtilityShownPasses shown;
    const VtDictionary::const_iterator frame = stats.find(kUtilityStatFrame);
    const VtDictionary::const_iterator passes = stats.find(kUtilityStatSamples);
    const VtDictionary::const_iterator wanted = stats.find(kUtilityStatSamplesWanted);
    const VtDictionary::const_iterator progressive = stats.find(kUtilityStatProgressive);
    if ((frame != stats.end()) && frame->second.IsHolding<std::uint64_t>()) {
        shown.frame = frame->second.UncheckedGet<std::uint64_t>();
    }
    if ((passes != stats.end()) && passes->second.IsHolding<std::size_t>()) {
        shown.passes = passes->second.UncheckedGet<std::size_t>();
    }
    if ((wanted != stats.end()) && wanted->second.IsHolding<std::size_t>()) {
        shown.wanted = wanted->second.UncheckedGet<std::size_t>();
    }
    shown.progressive = (progressive != stats.end()) && progressive->second.IsHolding<bool>() && progressive->second.UncheckedGet<bool>();

    return shown;
}

// MoonRay's samples per pixel out of a cap in samples per pixel, read off the progress of a pass
// that rendered, -1 when there is none. It renders the square of the pixel samples the cap takes,
// which may be more than the cap: the count stays under the cap until the frame is complete, so
// that n of n means done. A frame with any pixels counts at least one, so that it is shown.
// hdMoonray reports no stats once its frame is complete, and its IsConverged says so only on the
// call after that. Stats without progress count as done only once it converged: until then the
// count holds at previous, the count of the pass before, and under the cap.
int
moonRaySamplesOf(const VtDictionary& stats,
                 int cap,
                 bool rendered,
                 bool converged,
                 int previous)
{
    if ((cap <= 0) || !rendered) {
        return -1;
    }
    if (stats.find("percentDone") == stats.end()) {
        return converged ? cap : std::min(std::max(1, cap - 1), std::max(1, previous));
    }
    const double done = moonRayPercentOf(stats);
    if (done < 0.) {
        return -1;
    }
    if (done == 0.) {
        return 0;
    }
    const int side = MoonRaySettings::pixelSamplesFor(cap);
    const double rendering = (double)side * side;
    const int samples = (int)std::lround(std::min(100., done) / 100. * rendering);

    return std::min(std::max(1, cap - 1), std::max(1, samples));
}

std::int64_t
countOf(const VtDictionary& stats,
        const char* key)
{
    const VtDictionary::const_iterator count = stats.find(key);
    if ((count != stats.end()) && count->second.IsHolding<std::uint64_t>()) {
        return (std::int64_t)count->second.UncheckedGet<std::uint64_t>();
    }

    return -1;
}

template <typename T>
std::optional<T>
statOf(const VtDictionary& stats,
       const char* key)
{
    const VtDictionary::const_iterator stat = stats.find(key);
    if ((stat != stats.end()) && stat->second.IsHolding<T>()) {
        return stat->second.UncheckedGet<T>();
    }

    return std::nullopt;
}

std::vector<std::string>
stringsOf(const VtDictionary& stats,
          const char* key)
{
    const std::optional<VtStringArray> strings = statOf<VtStringArray>(stats, key);

    return strings ? std::vector<std::string>(strings->begin(), strings->end()) : std::vector<std::string>();
}

// Whether filter hands the prim at path to the delegate, and visible.
bool
filterDraws(const SceneDrawFilter& filter,
            const SdfPath& path)
{
    const HdSceneIndexPrim prim = filter.GetPrim(path);
    if (prim.primType.IsEmpty()) {
        return false;
    }
    const HdBoolDataSourceHandle visibility = HdVisibilitySchema::GetFromParent(prim.dataSource).GetVisibility();

    return !visibility || visibility->GetTypedValue(0.f);
}

/**
 * How many of the stage's volumes a Cycles frame under an open shutter must move by their velocity
 * field: the visible ones of default purpose whose velocity binds an OpenVDB asset, as Cycles binds no
 * other. A volume whose velocity field the stats name as failed, absent or read again is left out:
 * the field notes report those, and Cycles counted them as it reset, before the read that recovered.
 * An instance's volume is left out too. Leaving a volume out only lets a still frame of it by, where
 * counting one Cycles does not draw would fail a frame that is right.
 **/
int
stageVelocityVolumes(const VtDictionary& stats,
                     const UsdStageRefPtr& stage,
                     const UsdTimeCode& time,
                     const SceneDrawFilter* filter)
{
    std::set<std::string> unread;
    for (const char* key : { "fieldLoadFailures", "fieldsAbsent", "fieldLoadFailuresRecovered" }) {
        for (const std::string& line : stringsOf(stats, key)) {
            unread.insert(line.substr(0, line.find(": ")));
        }
    }
    static const TfToken velocity("velocity");
    int count = 0;
    for (const SdfPath& path : DelegateSupport::volumePrims(stage)) {
        const UsdPrim prim = stage->GetPrimAtPath(path);
        if (!prim || prim.IsInstanceProxy()) {
            continue;
        }
        const UsdVolVolume volume(prim);
        const SdfPath field = volume.GetFieldPath(velocity);
        if (field.IsEmpty() || unread.count(field.GetString()) || !stage->GetPrimAtPath(field).IsA<UsdVolOpenVDBAsset>()) {
            continue;
        }
        if ((volume.ComputeVisibility(time) == UsdGeomTokens->invisible) || (volume.ComputePurpose() != UsdGeomTokens->default_)) {
            continue;
        }
        if (filter && !filterDraws(*filter, path)) {
            continue;
        }
        ++count;
    }

    return count;
}

} // anon namespace

namespace HydraRender {
/**
 * Judges a converged Cycles frame by stats read once it converged, against what the stage asked of
 * it: Cycles turns motion blur on whenever the render camera's shutter is open, and on nothing else. Its counts show the buffers belong to the last reset, not that the scene
 * then held what the stage gives it: a camera shutter that reached the delegate late, or a velocity
 * grid that did not load, renders a still volume that converges like any other, and Cycles then
 * reports motion blur off, or no volume to move, as if none were asked for. A Cycles build that reports
 * no reset record is trusted. A field that failed to load was already read again by Cycles, so a new
 * engine would only read it again in vain. filter, if any, is the engine's draw filter.
 **/
CyclesFrameCheck
checkCyclesFrame(const VtDictionary& stats,
                 const UsdStageRefPtr& stage,
                 const SdfPath& cameraPath,
                 const UsdTimeCode& time,
                 const SceneDrawFilter* filter,
                 bool remade)
{
    CyclesFrameCheck check;
    const std::optional<std::uint64_t> renderedReset = statOf<std::uint64_t>(stats, "renderedReset");
    if (!renderedReset) {
        return check;
    }
    const std::int64_t convergedReset = countOf(stats, "resetsConverged");
    if (((std::int64_t)*renderedReset != convergedReset) || (countOf(stats, "resetsRequested") != convergedReset) || statOf<bool>(stats, "fieldLoadRetryPending").value_or(false)) {
        check.verdict = CyclesFrameCheck::eWait;

        return check;
    }
    std::vector<std::string> mismatches;
    double shutterOpen = 0.;
    double shutterClose = 0.;
    if (!cameraPath.IsEmpty()) {
        const UsdGeomCamera camera(stage->GetPrimAtPath(cameraPath));
        (void)camera.GetShutterOpenAttr().Get(&shutterOpen, time);
        (void)camera.GetShutterCloseAttr().Get(&shutterClose, time);
    }
    const bool blurs = shutterOpen < shutterClose;
    // Under a closed shutter, motion blur on renders the same still frame as off, and the shutter
    // Cycles reports is checked below either way.
    const std::optional<bool> renderedBlur = statOf<bool>(stats, "motionBlur");
    if (blurs && renderedBlur && !*renderedBlur) {
        mismatches.push_back("it rendered with motion blur off where the camera's shutter turns it on");
    }
    // Cycles keeps the shutter as floats.
    const GfVec2f wanted = blurs ? GfVec2f((float)shutterOpen, (float)shutterClose) : GfVec2f(0.f);
    const GfVec2f shutter = statOf<GfVec2f>(stats, "motionShutter").value_or(wanted);
    const float kShutterTolerance = 1e-4f;
    if ((std::abs(shutter[0] - wanted[0]) > kShutterTolerance) || (std::abs(shutter[1] - wanted[1]) > kShutterTolerance)) {
        mismatches.push_back("it rendered the shutter " + std::to_string(shutter[0]) + " to " + std::to_string(shutter[1]) + " for the camera's " + std::to_string(wanted[0]) + " to " + std::to_string(wanted[1]));
    }
    const std::optional<int> withVelocity = statOf<int>(stats, "volumesWithVelocityField");
    const std::optional<int> withMotion = statOf<int>(stats, "volumesWithMotion");
    if (blurs && withVelocity && withMotion) {
        const int toMove = std::max(*withVelocity, stageVelocityVolumes(stats, stage, time, filter));
        if (*withMotion < toMove) {
            mismatches.push_back(std::to_string(toMove - *withMotion) + " of its " + std::to_string(toMove) + " volumes with a velocity field did not move");
        }
    }
    const double rate = statOf<double>(stats, "timeCodesPerSecond").value_or(0.);
    const double stageRate = stage->GetTimeCodesPerSecond();
    if ((withMotion.value_or(0) > 0) && (std::abs(rate - stageRate) > 1e-6 * stageRate)) {
        mismatches.push_back("its volumes moved at " + std::to_string(rate) + " time codes a second for the stage's " + std::to_string(stageRate));
    }
    const std::vector<std::string> failures = stringsOf(stats, "fieldLoadFailures");
    if (mismatches.empty() && failures.empty()) {
        return check;
    }
    check.verdict = (remade || mismatches.empty()) ? CyclesFrameCheck::eFail : CyclesFrameCheck::eRemake;
    for (const std::string& failure : failures) {
        mismatches.insert(mismatches.begin(), "a volume field did not load, " + failure);
    }
    for (const std::string& mismatch : mismatches) {
        check.mismatch += (check.mismatch.empty() ? std::string() : std::string("; ")) + mismatch;
    }

    return check;
}

} // namespace HydraRender

namespace {
using HydraRender::checkCyclesFrame;
using HydraRender::CyclesFrameCheck;

std::string
cyclesMismatchError(const std::string& rendererName,
                    const std::string& mismatch)
{
    return "The " + rendererName + " render did not render what was asked: " + mismatch;
}

/**
 * Whether a Cycles engine made at engineRate time codes a second must be made again for the stage's:
 * the delegate reads the scene's globals only as it populates, so a volume's velocity keeps the rate
 * its engine was made at. engineRate is 0 before the engine first rendered.
 **/
bool
cyclesRateMoved(const std::string& renderer,
                double engineRate,
                const UsdStageRefPtr& stage)
{
    return CyclesAovs::isCycles(renderer) && (engineRate > 0.) && stage && (stage->GetTimeCodesPerSecond() != engineRate);
}

/**
 * The lines a Cycles render reports for its volume fields: as errors, the read failures Cycles
 * recovered from since *recoveredReported, which it then counts; as warnings, the fields whose file
 * or grid is not there, which render without them.
 **/
void
cyclesFieldNotes(const VtDictionary& stats,
                 const std::string& rendererName,
                 std::size_t* recoveredReported,
                 std::vector<std::string>* errors,
                 std::vector<std::string>* warnings)
{
    const std::vector<std::string> recovered = stringsOf(stats, "fieldLoadFailuresRecovered");
    for (std::size_t i = std::min(*recoveredReported, recovered.size()); i < recovered.size(); ++i) {
        errors->push_back("A volume field " + rendererName + " read again after it failed to load: " + recovered[i]);
    }
    *recoveredReported = recovered.size();
    for (const std::string& absent : stringsOf(stats, "fieldsAbsent")) {
        warnings->push_back("A volume renders without a field whose grid is not there: " + absent);
    }
}

double
secondsOf(const VtDictionary& stats,
          const char* key)
{
    const VtDictionary::const_iterator seconds = stats.find(key);
    if ((seconds != stats.end()) && seconds->second.IsHolding<double>()) {
        return seconds->second.UncheckedGet<double>();
    }

    return -1.;
}

std::string
annotationOf(const VtDictionary& stats)
{
    const VtDictionary::const_iterator annotation = stats.find("renderProgressAnnotation");
    if ((annotation != stats.end()) && annotation->second.IsHolding<std::string>()) {
        return annotation->second.UncheckedGet<std::string>();
    }

    return std::string();
}

// The memory renderer's delegate says it renders in, from its own stats alone, -1 where it reports none.
std::int64_t
rendererMemoryOf(const std::string& renderer,
                 const VtDictionary& stats)
{
    if (CyclesAovs::isCycles(renderer)) {
        return countOf(stats, "totalMemory");
    }
    if (RenderDelegates::isStorm(renderer)) {
        const VtDictionary::const_iterator used = stats.find(HdPerfTokens->gpuMemoryUsed.GetString());
        if ((used != stats.end()) && used->second.IsHolding<size_t>()) {
            return (std::int64_t)used->second.UncheckedGet<size_t>();
        }
    }

    return -1;
}

struct LiveEntry {
    HydraRender::LiveStatus status;
    // The renders of the owner under way, which a render and a deep render of one node may overlap.
    int renders = 0;
};

std::mutex gLiveStatusMutex;
// Under gLiveStatusMutex: by owner, while one of its renders runs.
std::map<const void*, LiveEntry> gLiveStatus;

// Holds owner's live status for as long as it lives, the render's.
class LiveStatusScope {
public:
    LiveStatusScope(const void* owner,
                    const std::string& initialStatus)
        : _owner(owner)
    {
        const std::lock_guard<std::mutex> lock(gLiveStatusMutex);
        LiveEntry& entry = gLiveStatus[_owner];
        if (entry.renders++ == 0) {
            entry.status = HydraRender::LiveStatus();
            entry.status.status = initialStatus;
        }
    }

    ~LiveStatusScope()
    {
        const std::lock_guard<std::mutex> lock(gLiveStatusMutex);
        const std::map<const void*, LiveEntry>::iterator found = gLiveStatus.find(_owner);
        if ((found != gLiveStatus.end()) && (--found->second.renders <= 0)) {
            gLiveStatus.erase(found);
        }
    }

    void publish(const HydraRender::LiveStatus& status)
    {
        const std::lock_guard<std::mutex> lock(gLiveStatusMutex);
        const std::map<const void*, LiveEntry>::iterator found = gLiveStatus.find(_owner);
        if (found != gLiveStatus.end()) {
            found->second.status = status;
        }
    }

    LiveStatusScope(const LiveStatusScope&) = delete;
    LiveStatusScope& operator=(const LiveStatusScope&) = delete;

private:
    const void* const _owner;
};

// The stats that move only as a render gets on: clocks and memory are left out, as they can keep
// moving while a stuck render shows nothing new.
VtDictionary
progressStatsOf(const VtDictionary& stats)
{
    static const char* const kProgressKeys[] = {
        "percentDone", "fractionDone", "renderProgressAnnotation", "resetsRequested", "resetsWritten", "resetsConverged", "deepBytes", kUtilityStatFrame, kUtilityStatSamples
    };
    VtDictionary progress;
    for (const char* key : kProgressKeys) {
        const VtDictionary::const_iterator found = stats.find(key);
        if (found != stats.end()) {
            progress[key] = found->second;
        }
    }

    return progress;
}

void
recordTimeline(HydraRender::RenderTrace* trace,
               std::chrono::steady_clock::time_point began,
               bool restartSeen)
{
    RenderTimeline::State state;
    state.requested = trace->resetsRequested;
    state.written = trace->resetsWritten;
    state.convergedResets = trace->resetsConverged;
    state.memory = trace->memory;
    state.converged = trace->converged;
    state.restartSeen = restartSeen;
    state.phase = RenderTimeline::phaseOf(trace->status);
    if (!trace->timeline.changed(state)) {
        return;
    }
    state.samples = trace->samples;
    const long long ms = (long long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - began).count();
    trace->timeline.append(state, trace->passes, ms);
}

// Whether a layer the stage composes authors time samples, splines or value clips. Read from the
// layers, without composing: a stage with none shows the delegate nothing new at another time.
bool
mayVaryInTime(const UsdStageRefPtr& stage)
{
    for (const SdfLayerHandle& layer : stage->GetUsedLayers()) {
        if (!layer) {
            continue;
        }
        if (!layer->ListAllTimeSamples().empty()) {
            return true;
        }
        bool varies = false;
        layer->Traverse(SdfPath::AbsoluteRootPath(), [&](const SdfPath& path) {
            varies = varies || layer->HasField(path, SdfFieldKeys->Spline) || layer->HasField(path, UsdTokens->clips) || layer->HasField(path, UsdTokens->clipSets);
        });
        if (varies) {
            return true;
        }
    }

    return false;
}

/**
 * Whether a delegate whose render restarted has shown since that its buffers hold the new render.
 * Until they do they may hold the pixels of before, and its word that it converged means nothing:
 * Cycles resets its session on its own thread, after the pass that edits it, and a render a reset
 * cuts short may still write its buffers and mark them converged.
 *
 * Its progress cannot tell: a small render can begin and finish between two reads, its samples and
 * clock where they were, and a session woken while it holds its scene, as its cache eviction does,
 * takes the change the pass synced without a reset, its buffers keeping the render of before.
 * What tells is the count of resets the session was asked for, and the reset the render that last
 * wrote its buffers began with: a reset asked for after the pass synced renders that pass's scene.
 **/
class RestartWatch {
public:
    // Seen from the start when nothing could be mistaken for the new render's: an engine that has
    // not rendered has no pixels from before, and a delegate that is not watched is trusted.
    void restart(bool seen)
    {
        _fresh = false;
        _trusted = seen;
        _seen = seen;
        _converged = seen;
        _requestsAtRestart = -1;
        _capAtRestart = 0;
        _idleAtRestart = false;
        _inFlight = false;
        _busy = false;
        _overCap = false;
    }

    // An engine that has not rendered has no pixels from before, but its first render is not yet
    // the one its buffers must show: a pass that finds its scene changed again, as one taken while
    // the session loads its kernels may, resets it anew, and the render that reset cuts short still
    // marks the buffers converged. Its buffers show the new render once one began at or after its
    // last reset wrote them; until its first reset it is still syncing, and is restarting().
    void restartFresh()
    {
        restart(false);
        _fresh = true;
    }

    // A Cycles that counts no resets is trusted, as every delegate was before its counts were
    // read: waiting on a count it never reports would make its engine again at every edit.
    void before(const VtDictionary& stats,
                int cap)
    {
        _requestsAtRestart = countOf(stats, "resetsRequested");
        if (_requestsAtRestart < 0) {
            restart(true);

            return;
        }
        _capAtRestart = cap;
        _idleAtRestart = idle(stats);
    }

    // Reads the delegate's progress after a pass; returns seen(). A later pass may ask for another
    // reset, which the buffers must then show in turn.
    bool after(const VtDictionary& stats,
               int samples)
    {
        if (_trusted) {
            return true;
        }
        const std::int64_t requested = countOf(stats, "resetsRequested");
        if (_fresh) {
            if (requested < 0) {
                restart(true);

                return true;
            }
            _inFlight = (requested == 0) || (countOf(stats, "resetsWritten") < requested);
            _seen = !_inFlight;
            _converged = _seen && (countOf(stats, "resetsConverged") >= requested);

            return _seen;
        }
        const bool asked = (_requestsAtRestart >= 0) && (requested > _requestsAtRestart);
        // More samples than the cap the restart set are the render of before: Cycles takes a lower
        // sample count only from a session it makes, and renders on to the count it had.
        _overCap = (_capAtRestart > 0) && (samples > _capAtRestart);
        _inFlight = asked && (countOf(stats, "resetsWritten") < requested);
        // A session idle at the restart that wakes without being asked for a reset is updating the
        // scene the pass synced, which it may spend long on.
        _busy = _idleAtRestart && !idle(stats);
        _seen = asked && !_inFlight && !_overCap;
        _converged = _seen && (countOf(stats, "resetsConverged") >= requested);

        return _seen;
    }

    // Cycles takes a higher sample count without a reset and samples on past the cap the restart
    // set, which is then no sign of the render of before.
    void raiseCap(int cap)
    {
        if ((_capAtRestart > 0) && (cap > _capAtRestart)) {
            _capAtRestart = cap;
        }
    }

    bool seen() const
    {
        return _seen;
    }

    // Whether the render the buffers hold finished: until then the delegate's word that it
    // converged may be the word of a render a reset cut short.
    bool converged() const
    {
        return _converged;
    }

    // Whether the delegate's session took the restart or may be taking it: it may spend long
    // syncing a heavy stage before its first sample, and making it again would only begin that
    // sync over. One that took the change without a reset, or renders past the cap, never shows
    // it.
    bool restarting() const
    {
        return !_overCap && (_inFlight || _busy);
    }

    // Whether a delegate's progress is known to show its restarts: Cycles counts its resets.
    // MoonRay reports none, and a watch waiting on one would make its engine again for nothing.
    static bool watches(const std::string& renderer)
    {
        return CyclesAovs::isCycles(renderer);
    }

    static bool idle(const VtDictionary& stats)
    {
        const VtDictionary::const_iterator annotation = stats.find("renderProgressAnnotation");

        return (annotation != stats.end()) && annotation->second.IsHolding<std::string>() && (annotation->second.UncheckedGet<std::string>().find("Rendering Done") != std::string::npos);
    }

private:
    bool _fresh = false;
    bool _trusted = true;
    bool _seen = true;
    bool _converged = true;
    std::int64_t _requestsAtRestart = -1;
    int _capAtRestart = 0;
    bool _idleAtRestart = false;
    bool _inFlight = false;
    bool _busy = false;
    bool _overCap = false;
};

// The GPU memory the engines may hold together by default.
const std::size_t kDefaultMemoryBudget = (std::size_t)2 << 30;

std::mutex gFactoryMutex;
HydraGLContextFactory gFactory;

std::atomic<std::size_t> gMemoryBudget(kDefaultMemoryBudget);
std::atomic<std::uint64_t> gEngineBuilds(0);
std::atomic<std::uint64_t> gMemoryTerminations(0);
std::atomic<std::uint64_t> gEngineRenders(0);
std::mutex gStormSubSampleHookMutex;
std::function<void(std::size_t)> gStormSubSampleHook;

// Startup phases of the latest render, in seconds; all are reset when a render starts and -1 means the phase did not run
// in it, as an engine already made skips the reaper wait and newEngine.
std::atomic<double> gStartupReaperSeconds(-1.);
std::atomic<double> gStartupEngineSeconds(-1.);
std::atomic<double> gStartupFirstPassSeconds(-1.);
// Bit 0: cancel seen before the reaper wait ended; bit 1: after newEngine; bit 2: after the first pass.
std::atomic<int> gStartupCancelBits(0);

double
secondsSince(const std::chrono::steady_clock::time_point& start)
{
    return std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
}
// How many threads waitForReaperIdle() keeps waiting for a busy reaper.
std::atomic<int> gReaperWaiters(0);

// A cancel asked for on the waiting caller's thread while the render thread is inside
// UsdImagingGLEngine::Render, which only the delegate's stop can cut short. The render thread takes
// _mutex only outside Render, so a stop blocking under it on the running pass cannot deadlock.
class RenderCancel {
public:
    void request()
    {
        _requested.store(true);
        // A render thread waiting for Natron Utility to converge sees the cancel now, not at the wait's bound.
        UtilityRenderBuffer::wakeConvergedWaiters();
        const std::lock_guard<std::mutex> l(_mutex);
        stopEngine();
    }

    // Read from the render thread, so source must be safe to call from any thread.
    void setSource(std::function<bool()> source)
    {
        _source = std::move(source);
    }

    bool requested() const
    {
        return _requested.load() || (_source && _source());
    }

    // For the stage walks that poll an atomic flag rather than a RenderCancel.
    const std::atomic<bool>* requestedFlag() const
    {
        return &_requested;
    }

    bool stopped() const
    {
        const std::lock_guard<std::mutex> l(_mutex);

        return _stopped;
    }

    // A LiveTextureStore::ExportAbortScope's callback: whether a cancel was asked for, which cuts
    // the export waiting on it short. Called from TBB's threads too.
    bool abortExport()
    {
        if (!_requested.load()) {
            return false;
        }
        _exportCut.store(true);

        return true;
    }

    // Whether abortExport() cut an export short.
    bool exportCut() const
    {
        return _exportCut.load();
    }

    // Makes the engine stoppable for its scope, past which it may be destroyed.
    class Attachment {
    public:
        Attachment(RenderCancel* cancel,
                   UsdImagingGLEngine* engine)
            : _cancel(cancel)
        {
            if (_cancel) {
                const std::lock_guard<std::mutex> l(_cancel->_mutex);
                _cancel->_engine = engine;
                _cancel->stopEngine();
            }
        }

        ~Attachment()
        {
            if (_cancel) {
                const std::lock_guard<std::mutex> l(_cancel->_mutex);
                _cancel->_engine = nullptr;
            }
        }

        Attachment(const Attachment&) = delete;
        Attachment& operator=(const Attachment&) = delete;

    private:
        RenderCancel* _cancel;
    };

private:
    void stopEngine()
    {
        if (_requested.load() && _engine && !_stopTried) {
            _stopTried = true;
            _stopped = _engine->IsStopRendererSupported() && _engine->StopRenderer();
        }
    }

    std::function<bool()> _source;
    std::atomic<bool> _requested { false };
    std::atomic<bool> _exportCut { false };
    mutable std::mutex _mutex;
    UsdImagingGLEngine* _engine = nullptr;
    bool _stopTried = false;
    bool _stopped = false;
};

// How long a render may show no progress before it is stopped and failed, when nothing set it:
// NATRON_RENDER_NO_PROGRESS_S overrides it, in seconds. Progress is anything new the delegate
// reports, so a slow render that moves on never meets it.
const std::chrono::seconds kNoProgressLimit(120);

// The limit in force in milliseconds, 0 for none; -1 until first read.
std::atomic<long long> gNoProgressLimitMs(-1);

std::chrono::milliseconds
noProgressLimit()
{
    long long limit = gNoProgressLimitMs.load();
    if (limit < 0) {
        limit = (long long)stallBoundOf("NATRON_RENDER_NO_PROGRESS_S", kNoProgressLimit).count();
        long long unset = -1;
        if (!gNoProgressLimitMs.compare_exchange_strong(unset, limit)) {
            limit = unset;
        }
    }

    return std::chrono::milliseconds(limit);
}

// Where a delegate writes the logs a stalled render's diagnosis needs, those that exist, newest first.
std::vector<std::string>
delegateLogPaths(const std::string& renderer)
{
    std::vector<std::string> paths;
    if (!MoonRayAovs::isMoonRay(renderer)) {
        return paths;
    }
    // Arras appends a line per local session to $HOME/.arras/localsessions, and writes each
    // computation's execComp config, and its IPC socket beside it, to /tmp/exec-<name>-<id>.
    const char* home = std::getenv("HOME");
    if (home && *home) {
        const QFileInfo sessions(QString::fromUtf8(home) + QString::fromUtf8("/.arras/localsessions"));
        if (sessions.exists()) {
            paths.push_back(sessions.absoluteFilePath().toStdString());
        }
    }
    const QFileInfoList execs = QDir(QString::fromUtf8("/tmp")).entryInfoList(QStringList() << QString::fromUtf8("exec-*"), QDir::Files | QDir::System | QDir::Hidden, QDir::Time);
    const int kMaxExecs = 8;
    for (int i = 0; (i < execs.size()) && (i < kMaxExecs); ++i) {
        paths.push_back(execs[i].absoluteFilePath().toStdString());
    }

    return paths;
}

// Written by the render thread and read by the waiter: every decision to fire is taken under the
// same lock as progress and disarming, so a render that progressed or ended is never failed.
class ProgressWatch {
public:
    typedef std::chrono::steady_clock Clock;

    class Armed {
    public:
        Armed(ProgressWatch* watch,
              const std::string& renderer,
              const std::string& rendererName,
              RenderCancel* cancel,
              bool interactive = false,
              const std::function<void(const std::string&)>& memoryWarning = std::function<void(const std::string&)>())
            : _watch(watch)
        {
            if (_watch) {
                const std::lock_guard<std::mutex> l(_watch->_mutex);
                _watch->_renderer = renderer;
                _watch->_rendererName = rendererName;
                _watch->_cancel = cancel;
                _watch->_interactive = interactive;
                _watch->_memoryWarning = memoryWarning;
                _watch->_memoryReported = false;
                _watch->_last = Clock::now();
                ++_watch->_armed;
            }
        }

        ~Armed()
        {
            if (_watch) {
                const std::lock_guard<std::mutex> l(_watch->_mutex);
                --_watch->_armed;
                _watch->_cancel = nullptr;
                _watch->_memoryWarning = std::function<void(const std::string&)>();
            }
        }

        Armed(const Armed&) = delete;
        Armed& operator=(const Armed&) = delete;

    private:
        ProgressWatch* _watch;
    };

    // A barrier write can hold the render thread longer than the limit while its delegate is fine.
    class Suspended {
    public:
        explicit Suspended(ProgressWatch* watch)
            : _watch(watch)
        {
            if (_watch) {
                const std::lock_guard<std::mutex> l(_watch->_mutex);
                ++_watch->_suspended;
            }
        }

        ~Suspended()
        {
            if (_watch) {
                const std::lock_guard<std::mutex> l(_watch->_mutex);
                _watch->_last = Clock::now();
                --_watch->_suspended;
            }
        }

        Suspended(const Suspended&) = delete;
        Suspended& operator=(const Suspended&) = delete;

    private:
        ProgressWatch* _watch;
    };

    void progressed()
    {
        const std::lock_guard<std::mutex> l(_mutex);
        _last = Clock::now();
    }

    void setStatus(const std::string& status)
    {
        const std::lock_guard<std::mutex> l(_mutex);
        _status = status;
    }

    // The render processes of the render about to be armed are those thread forks, other than foreign.
    void ownRenderProcesses(pid_t thread,
                            const std::vector<pid_t>& foreign)
    {
        const std::lock_guard<std::mutex> l(_mutex);
        _processThread = thread;
        _foreignProcesses = foreign;
    }

    // Empty unless the armed, unsuspended watch has gone limit without progress, in which case the
    // render is stopped and the failure returned.
    std::string fireIfStalled(std::chrono::milliseconds limit)
    {
        RenderCancel* cancel = nullptr;
        std::string renderer;
        std::string name;
        std::string status;
        std::chrono::milliseconds stalled(0);
        {
            const std::lock_guard<std::mutex> l(_mutex);
            if (_fired || _interactive || (limit.count() <= 0) || (_armed <= 0) || (_suspended > 0)) {
                return std::string();
            }
            const Clock::time_point now = Clock::now();
            if (now > _last) {
                stalled = std::chrono::duration_cast<std::chrono::milliseconds>(now - _last);
            }
            if (stalled < limit) {
                return std::string();
            }
            _fired = true;
            cancel = _cancel;
            renderer = _renderer;
            name = _rendererName.empty() ? _renderer : _rendererName;
            status = _status;
        }
        char seconds[32];
        std::snprintf(seconds, sizeof(seconds), "%g", std::chrono::duration<double>(stalled).count());
        std::string failure = "The " + name + " render made no progress for " + seconds + " s and was stopped.";
        if (!status.empty()) {
            failure += " It last reported: " + status;
        }
        std::string report = failure;
        const std::vector<std::string> logs = delegateLogPaths(renderer);
        for (const std::string& path : logs) {
            report += "\n  " + name + " log: " + path;
        }
        if (MoonRayAovs::isMoonRay(renderer)) {
            report += "\n  MoonRay's own messages go to the natron.render.moonray logging category; its render process prints to this process's console.";
        }
        qWarning("%s", report.c_str());
        // Off the watch's lock: a stop can block until the delegate's pass returns.
        if (cancel) {
            cancel->request();
        }

        return failure;
    }

    /**
     * Empty unless the machine is low on memory while a render is armed. A render nobody watches
     * is then stopped and the failure returned; a viewer's only has its warning reported, and
     * cleared once the machine recovers.
     **/
    std::string guardMemory()
    {
        {
            const std::lock_guard<std::mutex> l(_mutex);
            if (_fired || (_armed <= 0)) {
                return std::string();
            }
        }
        MemoryGuard::Rule rule;
        const bool low = MemoryGuard::Machine::instance().poll(Clock::now(), &rule);
        RenderCancel* cancel = nullptr;
        std::string name;
        std::function<void(const std::string&)> warn;
        bool stops = false;
        {
            const std::lock_guard<std::mutex> l(_mutex);
            if (_fired || (_armed <= 0)) {
                return std::string();
            }
            name = _rendererName.empty() ? _renderer : _rendererName;
            if (_interactive) {
                if (_memoryWarning && (!_memoryReported || (low != _memoryWarned))) {
                    _memoryReported = true;
                    _memoryWarned = low;
                    warn = _memoryWarning;
                }
            } else if (low) {
                _fired = true;
                _memoryFired = true;
                _stoppedThread = _processThread;
                _stoppedForeign = _foreignProcesses;
                stops = true;
                cancel = _cancel;
            }
        }
        if (warn) {
            warn(low ? MemoryGuard::warningText(name, rule) : std::string());
        }
        if (!stops) {
            return std::string();
        }
        const std::string failure = MemoryGuard::abortError(name, rule);
        qWarning("%s", failure.c_str());
        if (cancel) {
            cancel->request();
        }

        return failure;
    }

    bool fired() const
    {
        const std::lock_guard<std::mutex> l(_mutex);

        return _fired;
    }

    // The delegate of a render guardMemory() stopped, empty for any other.
    std::string memoryStoppedRenderer() const
    {
        const std::lock_guard<std::mutex> l(_mutex);

        return _memoryFired ? _renderer : std::string();
    }

    // The render processes still running of the render guardMemory() stopped, empty for any other.
    std::vector<pid_t> memoryStoppedProcesses() const
    {
        pid_t thread = 0;
        std::vector<pid_t> foreign;
        {
            const std::lock_guard<std::mutex> l(_mutex);
            if (!_memoryFired || (_stoppedThread == 0)) {
                return std::vector<pid_t>();
            }
            thread = _stoppedThread;
            foreign = _stoppedForeign;
        }
        std::vector<pid_t> own;
        for (pid_t pid : MoonRayRuntime::renderProcessesForkedBy(thread)) {
            if (std::find(foreign.begin(), foreign.end(), pid) == foreign.end()) {
                own.push_back(pid);
            }
        }

        return own;
    }

private:
    mutable std::mutex _mutex;
    std::string _renderer;
    std::string _rendererName;
    std::string _status;
    RenderCancel* _cancel = nullptr;
    bool _interactive = false;
    std::function<void(const std::string&)> _memoryWarning;
    bool _memoryReported = false;
    bool _memoryWarned = false;
    bool _memoryFired = false;
    pid_t _processThread = 0;
    std::vector<pid_t> _foreignProcesses;
    pid_t _stoppedThread = 0;
    std::vector<pid_t> _stoppedForeign;
    bool _fired = false;
    int _armed = 0;
    int _suspended = 0;
    Clock::time_point _last;
};

#ifdef NATRON_HAVE_GPU
struct DeviceFallback {
    std::uint64_t generation = 0;
    std::uint64_t budget = 0;
    std::string device;
};

std::string
deviceSetting(const std::map<std::string, VtValue>& settings)
{
    const std::map<std::string, VtValue>::const_iterator found = settings.find(kUtilitySettingDevice);
    if ((found == settings.end()) || !found->second.IsHolding<TfToken>()) {
        return kUtilityDeviceAuto;
    }

    return found->second.UncheckedGet<TfToken>().GetString();
}

std::mutex gDeviceFallbacksMutex;
std::map<const void*, DeviceFallback> gDeviceFallbacks;

void
forgetDeviceFallback(const void* owner)
{
    const std::lock_guard<std::mutex> lock(gDeviceFallbacksMutex);

    gDeviceFallbacks.erase(owner);
}

void
rememberDeviceFallback(const void* owner,
                       const std::map<std::string, VtValue>& settings)
{
    GpuContext* gpu = appPTR ? appPTR->getGpuContext() : nullptr;
    const std::uint64_t generation = gpu ? gpu->generation() : 0;
    const std::uint64_t budget = utilityGpuBudget();
    const std::lock_guard<std::mutex> lock(gDeviceFallbacksMutex);
    DeviceFallback& fallback = gDeviceFallbacks[owner];

    fallback.generation = generation;
    fallback.budget = budget;
    fallback.device = deviceSetting(settings);
}
#endif
std::atomic<std::uint64_t> gMoonRayProgressReads(0);
// The status every MoonRay session reads as stuck in, when a test asks for one; null for none.
std::atomic<const char*> gMoonRayStuckStatus(nullptr);

// What a render reads of a MoonRay session stuck before its first frame, when a test asks for one:
// hdMoonray's stats and convergence while it waits, whatever the session sends meanwhile.
void
readAsStuckForTests(const std::string& renderer,
                    VtDictionary* stats,
                    bool* converged)
{
    const char* const status = gMoonRayStuckStatus.load();
    if (!status || !MoonRayAovs::isMoonRay(renderer)) {
        return;
    }
    VtDictionary waiting;
    waiting["renderProgressAnnotation"] = VtValue(std::string(status));
    waiting["percentDone"] = VtValue(0.f);
    waiting["totalClockTime"] = VtValue(0.);
    waiting["imageCount"] = VtValue(0);
    *stats = waiting;
    *converged = false;
}
std::atomic<bool> gStormTranslucentIds(true);

typedef std::map<std::string, VtValue> RendererSettings;
std::mutex gSettingsMutex;
std::map<std::string, RendererSettings> gSettings;

std::map<std::string, VtDictionary> gTestStats;

VtDictionary
testStats(const std::string& renderer)
{
    std::lock_guard<std::mutex> lock(gSettingsMutex);
    std::map<std::string, VtDictionary>::const_iterator found = gTestStats.find(renderer);

    return (found == gTestStats.end()) ? VtDictionary() : found->second;
}

RendererSettings
rendererSettings(const std::string& renderer)
{
    std::lock_guard<std::mutex> lock(gSettingsMutex);
    std::map<std::string, RendererSettings>::const_iterator found = gSettings.find(renderer);

    return (found == gSettings.end()) ? RendererSettings() : found->second;
}

// Whether a and b differ only in settings the Utility render pass reads on each frame, and restarts the frame
// under: they change how it samples and traces, not what Hydra syncs, so they must not cost a new engine,
// whose resync and structure builds take far longer than the frame.
bool
onlyUtilityFrameSettingsDiffer(const RendererSettings& a,
                               const RendererSettings& b)
{
    static const char* const frameSettings[] = {
        kUtilitySettingSeed,
        kUtilitySettingPixelSamples,
        kUtilitySettingPixelFilter,
        kUtilitySettingFilterWidth,
        kUtilitySettingRenderMode,
        kUtilitySettingRasterSamples,
        kUtilitySettingMaxRayDepth,
        kUtilitySettingReflectionDepth,
        kUtilitySettingRefractionDepth,
        kUtilitySettingMaxCutouts,
        kUtilitySettingMotionVectorMode,
        kUtilitySettingPointShape,
        kUtilitySettingPointBlend,
        kUtilitySettingCryptomatteDepth,
        kUtilitySettingDeepMergeDistance,
        kUtilitySettingDeepMaxSamples,
        kUtilitySettingDeepAlphaCull,
        kUtilitySettingDeepOcclusionCutoff,
        kUtilitySettingDeepWorkingSamples,
        HdRenderSettingsTokens->domeLightCameraVisibility.GetText(),
    };

    const auto isFrameSetting = [](const std::string& key) {
        return std::find_if(std::begin(frameSettings), std::end(frameSettings), [&key](const char* name) { return key == name; }) != std::end(frameSettings);
    };
    // A setting at the delegate's default is left out of the map, so the first change of one adds its key and
    // changing it back removes it.
    const auto onlyFrameSettingsMissing = [&isFrameSetting](const RendererSettings& from,
                                                            const RendererSettings& other) {
        for (RendererSettings::const_iterator x = from.begin(); x != from.end(); ++x) {
            const RendererSettings::const_iterator y = other.find(x->first);

            if ((y == other.end() || y->second != x->second) && !isFrameSetting(x->first)) {
                return false;
            }
        }

        return true;
    };

    return onlyFrameSettingsMissing(a, b) && onlyFrameSettingsMissing(b, a);
}

// Storm takes no light-level setting of its own; its light units filter does.
void
setRendererSetting(UsdImagingGLEngine* engine,
                   const TfToken& key,
                   const VtValue& value)
{
    engine->SetRendererSetting(key, value);
    if (key == StormLightUnitsFilter::matchLightLevelsKey()) {
        StormLightUnitsFilter::setMatchLightLevels(engine, !value.IsHolding<bool>() || value.UncheckedGet<bool>());
    }
}

// Sets on engine each setting whose value differs from from to to, but those overrides holds, which the
// engine already has in their place.
void
applyChangedSettings(UsdImagingGLEngine* engine,
                     const RendererSettings& from,
                     const RendererSettings& to,
                     const RendererSettings& overrides)
{
    for (const std::pair<const std::string, VtValue>& setting : to) {
        const RendererSettings::const_iterator old = from.find(setting.first);

        if ((old == from.end() || old->second != setting.second) && !overrides.count(setting.first)) {
            setRendererSetting(engine, TfToken(setting.first), setting.second);
        }
    }
    // A setting dropped from the map is back at the delegate's default, which the engine holds only once told.
    for (const std::pair<const std::string, VtValue>& setting : from) {
        if (to.count(setting.first) || overrides.count(setting.first)) {
            continue;
        }
        if (setting.first == StormLightUnitsFilter::matchLightLevelsKey().GetString()) {
            StormLightUnitsFilter::setMatchLightLevels(engine, true);
        }
        for (const HdRenderSettingDescriptor& descriptor : UtilityRenderDelegate::settingDescriptors()) {
            if (descriptor.key.GetString() == setting.first) {
                engine->SetRendererSetting(descriptor.key, descriptor.defaultValue);
                break;
            }
        }
    }
}

/**
 * The one thread count every Cycles session of the process is made under. Cycles' TaskScheduler is
 * process-wide and counted: the first session to live fixes the threads of every session made while
 * any lives, so USDRender's engines and the viewers' progressive ones cannot each have a count.
 *
 * The count is the one asked for last: USDRender's thread asks for the scheduler's budget, a viewer
 * for its CPU budget less one, each only when what it wants changes, so that an engine dropped for
 * another's count comes back under that count instead of asking for its own again, and two holders
 * never take turns rebuilding each other. A viewer keeps the interface responsive through its
 * worker's low priority (kRefineNice), which the delegate's threads inherit, not through a count.
 *
 * A change of the count tells every holder, which drops its Cycles engines at its next boundary:
 * USDRender's thread after the render under way, a viewer before its next pass. A session opens
 * only while none lives under another count; until then its holder retries at its boundaries.
 **/
class CyclesThreads {
public:
    static CyclesThreads& instance()
    {
        static CyclesThreads* threads = new CyclesThreads;

        return *threads;
    }

    // onChange runs on the thread that changed the count, and must not call back into this.
    int addHolder(std::function<void()> onChange)
    {
        std::lock_guard<std::mutex> notify(_notifyMutex);
        std::lock_guard<std::mutex> l(_mutex);
        _holders[++_lastHolder] = std::move(onChange);

        return _lastHolder;
    }

    // No onChange of id runs once this returns.
    void removeHolder(int id)
    {
        std::lock_guard<std::mutex> notify(_notifyMutex);
        std::lock_guard<std::mutex> l(_mutex);
        _holders.erase(id);
    }

    void ask(int threads)
    {
        std::lock_guard<std::mutex> notify(_notifyMutex);
        std::map<int, std::function<void()>> holders;
        {
            std::lock_guard<std::mutex> l(_mutex);
            if (threads == _count) {
                return;
            }
            _count = threads;
            holders = _holders;
        }
        for (std::map<int, std::function<void()>>::const_iterator it = holders.begin(); it != holders.end(); ++it) {
            it->second();
        }
    }

    // 0 for any.
    int count() const
    {
        std::lock_guard<std::mutex> l(_mutex);

        return _count;
    }

    // Counts a session about to be made under count(), which *threads gets; false, counting
    // nothing, while one lives under another count.
    bool open(int* threads)
    {
        std::lock_guard<std::mutex> l(_mutex);
        if ((_live > 0) && (_liveThreads != _count)) {
            return false;
        }
        if (_live == 0) {
            _liveThreads = _count;
        }
        ++_live;
        *threads = _count;

        return true;
    }

    void close()
    {
        std::lock_guard<std::mutex> l(_mutex);
        --_live;
    }

private:
    // Held while holders are told, so that removeHolder() waits for a call under way.
    std::mutex _notifyMutex;
    mutable std::mutex _mutex;
    int _count = 0;
    int _live = 0;
    int _liveThreads = 0;
    int _lastHolder = 0;
    std::map<int, std::function<void()>> _holders;
};

// UsdImagingGLEngine has no call for an AOV's descriptor settings, which its task controller holds.
// The controller is reached through a member pointer, so that this works on every engine newEngine()
// makes, a StormIdEngine included; the class itself is never made.
class EngineAovSettings
    : public UsdImagingGLEngine {
public:
    EngineAovSettings() = delete;

    // Takes effect for an AOV SetRendererAovs() asked for, and only until it is called again.
    static bool set(UsdImagingGLEngine* engine,
                    const TfToken& aov,
                    const VtDictionary& settings)
    {
        const auto& controller = engine->*(&EngineAovSettings::_taskControllerSceneIndex);
        if (!controller) {
            return false;
        }
        HdAovDescriptor descriptor = controller->GetRenderOutputSettings(aov);
        for (const std::pair<const std::string, VtValue>& entry : settings) {
            descriptor.aovSettings[TfToken(entry.first)] = entry.second;
        }
        controller->SetRenderOutputSettings(aov, descriptor);

        return true;
    }

    static bool get(const UsdImagingGLEngine* engine,
                    const TfToken& aov,
                    VtDictionary* settings)
    {
        const auto& controller = engine->*(&EngineAovSettings::_taskControllerSceneIndex);
        if (!controller) {
            return false;
        }
        const HdAovDescriptor descriptor = controller->GetRenderOutputSettings(aov);
        for (const std::pair<const TfToken, VtValue>& entry : descriptor.aovSettings) {
            (*settings)[entry.first.GetString()] = entry.second;
        }

        return true;
    }
};

// Closes the engine's Cycles session (CyclesThreads::open()) after the engine, which ends it, goes.
struct EngineDeleter {
    bool cyclesSession = false;
    // Whether the engine is a StormIdEngine, which UsdImagingGLEngine's destructor, not virtual,
    // would not destroy.
    bool stormIds = false;

    void operator()(UsdImagingGLEngine* engine) const
    {
        if (stormIds) {
            EngineLifecycle::Deleter<StormIdEngine>()(static_cast<StormIdEngine*>(engine));
        } else {
            EngineLifecycle::Deleter<UsdImagingGLEngine>()(engine);
        }
        if (cyclesSession) {
            CyclesThreads::instance().close();
        }
    }
};

typedef std::unique_ptr<UsdImagingGLEngine, EngineDeleter> EnginePtr;

/**
 * A new engine of parameters. A Cycles one (cycles), whose session the caller has opened, is made
 * so that its CPU device renders on threads threads, and closes the session when it goes. A Cycles
 * engine made with subdivides subdivides the meshes that author subdivision. A StormIdEngine
 * (stormIds) is made for Storm on the GPU. Only an engine made with wantFilter gets a
 * SceneDrawFilter, whose renderInstanceId goes to *filterId if given; the viewer's draw states
 * mean nothing to the others. The engine's MtlxSceneIndex instances convert MaterialX colours into
 * mtlxColour, and their renderInstanceIds go to *mtlxIds if given. A Storm engine's light units
 * filter starts with matchLightLevels.
 **/
EnginePtr
newEngine(const UsdImagingGLEngine::Parameters& parameters,
          bool cycles,
          int threads,
          bool subdivides,
          bool stormIds,
          bool matchLightLevels,
          bool wantFilter,
          std::string* filterId = nullptr,
          const std::shared_ptr<const MtlxColour>& mtlxColour = std::shared_ptr<const MtlxColour>(),
          std::vector<std::string>* mtlxIds = nullptr)
{
    EnginePtr engine(nullptr, EngineDeleter { cycles, stormIds });
    StormLightUnitsFilter::EngineScope lightUnits(matchLightLevels);
    std::unique_ptr<SceneDrawFilter::EngineScope> scope;
    if (wantFilter) {
        scope.reset(new SceneDrawFilter::EngineScope);
    }
    const MtlxSceneIndex::EngineScope mtlxScope(mtlxColour);
    const std::function<void()> make = [&]() {
        engine.reset(EngineLifecycle::run([&]() -> UsdImagingGLEngine* {
            EngineLifecycle::registerAllSceneIndices();
            if (stormIds) {
                return new StormIdEngine(parameters);
            }

            return new UsdImagingGLEngine(parameters);
        }));
        if (scope && filterId) {
            *filterId = scope->getInstanceId();
        }
        if (mtlxIds) {
            *mtlxIds = mtlxScope.instanceIds();
        }
        lightUnits.bind(engine.get());
    };

    if (!cycles) {
        make();

        return engine;
    }
    try {
        CyclesAovs::withSubdivision(subdivides, [&]() { CyclesAovs::withThreadBudget(threads, make); });
    } catch (...) {
        if (!engine) {
            CyclesThreads::instance().close();
        }
        throw;
    }

    return engine;
}

const std::string&
mtlxColourKey(const std::shared_ptr<const MtlxColour>& colour)
{
    static const std::string none;

    return colour ? colour->cacheKey() : none;
}

// Outside any sync of the engine the indices belong to: a change of colour sends scene notices.
void
recolourMtlx(const std::vector<std::string>& instanceIds,
             const std::shared_ptr<const MtlxColour>& colour)
{
    for (const std::string& id : instanceIds) {
        const MtlxSceneIndexPtr index = MtlxSceneIndex::find(id);
        if (MtlxSceneIndex* found = get_pointer(index)) {
            found->setColour(colour);
        }
    }
}

// The frame the frame and time nodes of a MaterialX material translate to for a render at time.
double
mtlxFrameOf(const UsdTimeCode& time)
{
    return time.IsNumeric() ? time.GetValue() : 1.0;
}

// Outside any sync of the engine the indices belong to: a change of frame sends scene notices for
// the materials that read it.
void
retimeMtlx(const std::vector<std::string>& instanceIds,
           double frame)
{
    for (const std::string& id : instanceIds) {
        const MtlxSceneIndexPtr index = MtlxSceneIndex::find(id);
        if (MtlxSceneIndex* found = get_pointer(index)) {
            found->setFrame(frame);
        }
    }
}

std::shared_ptr<MtlxDiagnostics>
attachMtlxDiagnostics(const std::vector<std::string>& instanceIds)
{
    if (instanceIds.empty()) {
        return std::shared_ptr<MtlxDiagnostics>();
    }
    const std::shared_ptr<MtlxDiagnostics> diagnostics = std::make_shared<MtlxDiagnostics>();
    for (const std::string& id : instanceIds) {
        const MtlxSceneIndexPtr index = MtlxSceneIndex::find(id);
        if (MtlxSceneIndex* found = get_pointer(index)) {
            found->setDiagnosticsSink(diagnostics);
        }
    }

    return diagnostics;
}

// Storm's texture memory limit per volume field, in MB: the setting when the render sets it, else
// the default Storm declares, else the 128 MB of HdStVolume::defaultMaxTextureMemoryPerField.
double
stormFieldMemoryLimit(const std::map<std::string, VtValue>& settings,
                      const std::string& renderer)
{
    const char* const key = "volumeMaxTextureMemoryPerField";
    VtValue value;
    const std::map<std::string, VtValue>::const_iterator set = settings.find(key);
    if (set != settings.end()) {
        value = set->second;
    } else {
        for (const RenderSettingsKnobs::Descriptor& d : RenderSettingsKnobs::descriptors(renderer)) {
            if (d.key == key) {
                value = d.defaultValue;
                break;
            }
        }
    }
    const VtValue number = VtValue::Cast<double>(value);

    return number.IsEmpty() ? 128. : number.UncheckedGet<double>();
}

// A GL texture an entry owns, deleted with it on the render thread, whose context is current
// wherever an entry goes; release() gives it up without a GL call where the context is lost.
class OwnedTexture {
public:
    OwnedTexture() = default;
    OwnedTexture(const OwnedTexture&) = delete;
    OwnedTexture& operator=(const OwnedTexture&) = delete;

    OwnedTexture(OwnedTexture&& other) noexcept
        : _name(other._name)
        , _width(other._width)
        , _height(other._height)
    {
        other.release();
    }

    OwnedTexture& operator=(OwnedTexture&& other) noexcept
    {
        if (this != &other) {
            reset();
            _name = other._name;
            _width = other._width;
            _height = other._height;
            other.release();
        }

        return *this;
    }

    ~OwnedTexture()
    {
        reset();
    }

    // An RGBA32F texture of width x height, kept when it already is one; false when GL fails to make it.
    bool ensureRgba32f(int width,
                       int height)
    {
        if (_name && (_width == width) && (_height == height)) {
            return true;
        }
        reset();
        glCreateTextures(GL_TEXTURE_2D, 1, &_name);
        if (!_name) {
            return false;
        }
        glTextureStorage2D(_name, 1, GL_RGBA32F, width, height);
        _width = width;
        _height = height;

        return true;
    }

    void reset()
    {
        if (_name) {
            glDeleteTextures(1, &_name);
        }
        release();
    }

    void release()
    {
        _name = 0;
        _width = 0;
        _height = 0;
    }

    GLuint name() const
    {
        return _name;
    }

    std::size_t bytes() const
    {
        return (std::size_t)_width * (std::size_t)_height * 16;
    }

private:
    GLuint _name = 0;
    int _width = 0;
    int _height = 0;
};

// What the NATRON_TEST_PROBE line of a MoonRay render reports, filled in only while that variable is set.
struct MoonRayProbe {
    struct Read {
        bool done = false;
        double arrival = -1.;
        double ms = -1.;
        std::uint64_t hash = 0;
    };

    bool pending = false;
    std::chrono::steady_clock::time_point began;
    // The last ones reported: hdMoonray drops both from its stats once the frame is complete.
    double percentDone = -1.;
    double arrival = -1.;
    double loopEndMs = -1.;
    Read beauty;
    Read deep;
    std::uint64_t deepSamples = 0;
    std::uint64_t deepHashNoZ = 0;
    // -1 when there is no colour of the deep frame's size to compare with.
    double flatWorst = -1.;
    std::uint32_t flatWorstX = 0;
    std::uint32_t flatWorstY = 0;
    int flatPast = 0;
};

struct EngineEntry {
    // The render delegate the engine was made with, and the name its errors give it.
    std::string renderer;
    std::string rendererName;
    // The stage the engine shows, for the entry's whole life; each render syncs it to the
    // request's scene. Declared first so that the engine, which reads it, goes first.
    std::unique_ptr<SceneStage> stage;
    EnginePtr engine;
    // Whether the engine lights the stage with a light at the camera.
    bool headlight = false;
    // Whether the engine renders through a scene camera rather than a free one.
    bool throughCamera = false;
    // Whether a cancel left the delegate stopped. It stays so until the next render, or its threads
    // would resume the cancelled frame.
    bool stopped = false;
    // Whether a request holding the frame paused the delegate's own threads. They stay paused until the engine renders
    // again; a paused Cycles or MoonRay session ends as a running one does, so an engine let go of needs no resume.
    bool paused = false;
    // When the delegate was last paused, and how many seconds its time limit was raised by, from timeLimitBase, for
    // the pauses of the frame it is drawing. Cycles counts its limit in wall time from the frame's start, paused or
    // not; raised by each pause, the limit counts only the time spent drawing.
    std::chrono::steady_clock::time_point pausedAt;
    double timeLimitRaise = 0.;
    double timeLimitBase = 0.;
    // The render settings the engine was made with: the request's, setRendererSettings()'s on top.
    std::map<std::string, VtValue> settings;
    // The last request's deep compaction for Cycles and MoonRay, whose deep frames the host compacts,
    // kept out of settings so that changing it recompacts the frame rather than making the engine again.
    DeepCompaction::Settings deepCompaction;
    // The stage's rate the engine was made at: the delegate reads the scene's globals only as it
    // populates, so a volume's velocity keeps the rate it was made with.
    double timeCodesPerSecond = 0.;
    // How many of the volume fields Cycles read again after a failure the renders have reported.
    std::size_t fieldFailuresReported = 0;
    std::uint64_t engineBuild = 0;
    // The thread budget a MoonRay engine was made with: its Arras session takes its cores when it starts.
    int threads = 0;
    // The AOV depth is read from, and whether the delegate renders the normal AOV, which only some
    // do, and whether it writes that in camera space rather than Hydra's world space.
    TfToken depthAov;
    bool normal = false;
    bool normalInCameraSpace = false;
    // The request's AOVs the engine was made with, and those of them it was not asked to render.
    std::vector<HydraRender::Aov> aovs;
    std::vector<TfToken> refusedAovs;
    std::vector<HydraRender::Aov> builtInAovs;
    // What DelegateSupport finds the delegate cannot render of the stage, and whether that was
    // found since the stage or the delegate last changed.
    std::string supportWarning;
    bool supportChecked = false;
    // The renderInstanceIds of the engine's MtlxSceneIndex instances, the cacheKey() of the colour
    // they convert into, and where they report each material; null without any. mtlxWarning and
    // mtlxInfo are what was made of the reports at their version mtlxVersion.
    std::vector<std::string> mtlxInstanceIds;
    std::string mtlxKey;
    std::shared_ptr<MtlxDiagnostics> mtlxDiagnostics;
    std::uint64_t mtlxVersion = 0;
    bool mtlxRead = false;
    std::string mtlxWarning;
    std::string mtlxInfo;
    // The stage's volumes, found once per stage edit, and what their fields at volumeTime and the
    // write count volumeWrites lack; a field's file can change in time, so on a stage that may vary
    // in time that is checked again at each new time.
    std::vector<SdfPath> volumes;
    std::string volumeWarning;
    UsdTimeCode volumeTime = UsdTimeCode::Default();
    U64 volumeWrites = 0;
    // Storm's texture memory limit per field, in MB, volumeWarning was worked out under.
    double volumeLimit = 0.;
    bool volumeChecked = false;
    bool volumesFound = false;
    // Whether the stage authors values that change in time, found at the stage edit and write
    // counts beside it; unknown until a render at another time asks.
    bool timeVarying = false;
    bool timeVaryingKnown = false;
    U64 timeVaryingEdits = 0;
    U64 timeVaryingWrites = 0;
    // When the entry last rendered, by the thread's render serial, for the LRU.
    std::uint64_t lastUse = 0;
    // The GPU memory the engine held after its last render.
    std::size_t bytes = 0;
    // The part of bytes that is the translucent id pass's own depth buffer, which is made after
    // the render and which Storm's count may leave out.
    std::size_t idPassBytes = 0;

    // What the engine last rendered, which its AOVs hold until it renders again.
    bool rendered = false;
    // Whether that render returned before its frame converged, for a request that refines, and the frame
    // (kUtilityStatFrame) and passes Natron Utility showed, or the samples Cycles or MoonRay counted, it returned at:
    // a request for the same render goes on from there.
    bool partial = false;
    std::uint64_t partialFrame = 0;
    std::size_t partialPasses = 0;
    int partialSamples = 0;
    // MoonRay's count of the images its session took in, at that render, -1 for none: a new engine's session
    // counts from 0 again.
    int partialImageCount = -1;
    // The request (Request::sequence) that render was for.
    std::uint64_t partialSequence = 0;
    // Why the engine was made again for that frame: a frame refined over several requests is made again
    // for a mismatch once, as one rendered in a single request is.
    std::string partialMismatch;
    // A render held before its delegate showed a frame, then cancelled, left partial with no frame in its AOVs
    // to copy: the next request goes on rendering it, held or not.
    bool unshown = false;
    // What that render returns as Result::samples, targetSamples and engineLost.
    int samples = -1;
    int targetSamples = -1;
    bool engineLost = false;
    std::uint64_t serial = 0;
    U64 writeCount = 0;
    // What the delegate could not render of that render's stage, by DelegateSupport and by its
    // log, and the errors it logged naming no prim of it; empty for a delegate that reports neither.
    // info is what it renders only approximately.
    std::string warning;
    std::string info;
    std::string errors;
    HydraRender::RenderTrace trace;
    MoonRayProbe moonRayProbe;
    std::string device;
    UsdTimeCode time;
    GfMatrix4d view;
    GfMatrix4d projection;
    int width = 0;
    int height = 0;
    CameraUtilFraming framing;
    SdfPath camera;
    HydraRender::FitModeEnum fit = HydraRender::eFitModeExpand;
    double pixelAspect = 1.;
    // The last request's exposure scale. The delegate's buffers hold the light without it, so a change
    // needs no new render, only the colour read back again.
    float exposureScale = 1.f;
    bool showRender = false;
    bool showProxy = false;
    bool showGuides = false;
    std::vector<std::pair<double, GfFrustum>> cameraMotion;
    std::vector<HydraRender::SubSample> subSamples;
    // The average of that render's sub-samples' colours, which stands for the colour AOV while
    // accumulated is set; held only while the requests ask for sub-samples.
    OwnedTexture accumulation;
    bool accumulated = false;
    // The projection that render's last pass drew through, which its depth AOV is read back by.
    GfMatrix4d depthProjection;
    // The parameters of that render's Render() calls, which the translucent id pass draws with.
    UsdImagingGLRenderParams params;

    // That render's primId plane and the paths of its hashes, decoded on the CPU when first asked for.
    bool idsDecoded = false;
    std::vector<float> primId;
    std::map<std::uint32_t, std::string> primPaths;

    // A CPU engine's render converted by cpuFrame(), plane by plane as they are first asked for, for the
    // windows of the render with serial cpuSerial, so tiles and planes do not each convert the whole frame.
    // cpuPlanes has bit 1 << PlaneEnum set for each plane cpuResult holds; the prim ids stay in primId.
    std::uint64_t cpuSerial = 0;
    unsigned int cpuPlanes = 0;
    HydraRender::Result cpuResult;
};

// Packs a window of a plane of Storm's AOVs into a buffer, the one conversion every way USDRender
// hands its pixels over goes through, so they all give the same bits. Depth goes from the window
// depth back to camera space in double precision, as the inverse projection's third and fourth
// columns give it; primId is a copy of the plane decoded on the CPU.
const char* const kPackShader = R"GLSL(#version 450 core
layout(local_size_x = 8, local_size_y = 8) in;
layout(std430, binding = 0) writeonly buffer OutPixels { float outPixels[]; };
layout(std430, binding = 1) readonly buffer Ids { uint ids[]; };
layout(binding = 0) uniform sampler2D colorAov;
layout(binding = 1) uniform sampler2D depthAov;
uniform ivec4 windowRect;
uniform ivec2 renderSize;
uniform int plane;
uniform int nComps;
uniform dvec4 inverseZ;
uniform dvec4 inverseW;
uniform float exposureScale;

void main()
{
    const ivec2 at = ivec2(gl_GlobalInvocationID.xy);
    const int width = windowRect.z - windowRect.x;
    if ((at.x >= width) || (at.y >= windowRect.w - windowRect.y)) {
        return;
    }
    const ivec2 pixel = windowRect.xy + at;
    const bool inside = all(greaterThanEqual(pixel, ivec2(0))) && all(lessThan(pixel, renderSize));
    const uint base = uint(at.y * width + at.x) * uint(nComps);
    if (plane == 0) {
        vec4 rgba = inside ? texelFetch(colorAov, pixel, 0) : vec4(0.0);
        if (exposureScale != 1.0) {
            for (int c = 0; c < 3; ++c) {
                rgba[c] = (isinf(rgba[c]) ? sign(rgba[c]) * 65504.0 : rgba[c]) * exposureScale;
            }
        }
        for (int c = 0; c < nComps; ++c) {
            const int channel = (nComps == 1) ? 3 : c;
            outPixels[base + uint(c)] = (channel < 4) ? rgba[channel] : 0.0;
        }
    } else if (plane == 1) {
        float value = uintBitsToFloat(0x7f800000u);
        if (inside) {
            const double depth = double(texelFetch(depthAov, pixel, 0).r);
            if (depth < 1.0LF) {
                precise dvec4 ndc = dvec4((double(pixel.x) + 0.5LF) / double(renderSize.x) * 2.0LF - 1.0LF,
                                          (double(pixel.y) + 0.5LF) / double(renderSize.y) * 2.0LF - 1.0LF,
                                          depth * 2.0LF - 1.0LF,
                                          1.0LF);
                precise double z = ndc.x * inverseZ.x + ndc.y * inverseZ.y + ndc.z * inverseZ.z + inverseZ.w;
                precise double w = ndc.x * inverseW.x + ndc.y * inverseW.y + ndc.z * inverseW.z + inverseW.w;
                value = float(-z / w);
            }
        }
        for (int c = 0; c < nComps; ++c) {
            outPixels[base + uint(c)] = value;
        }
    } else {
        const float value = inside ? uintBitsToFloat(ids[uint(pixel.y * renderSize.x + pixel.x)]) : 0.0;
        for (int c = 0; c < nComps; ++c) {
            outPixels[base + uint(c)] = value;
        }
    }
}
)GLSL";

// Adds a pass's colour AOV, times weight, into the accumulation; the first pass replaces it. Float
// only, so it builds where the pack shader's doubles do not.
const char* const kAccumulateShader = R"GLSL(#version 450 core
layout(local_size_x = 8, local_size_y = 8) in;
layout(binding = 0) uniform sampler2D colorAov;
layout(rgba32f, binding = 0) uniform image2D accumulation;
uniform ivec2 renderSize;
uniform float weight;
uniform int first;

void main()
{
    const ivec2 at = ivec2(gl_GlobalInvocationID.xy);
    if (any(greaterThanEqual(at, renderSize))) {
        return;
    }
    vec4 sum = texelFetch(colorAov, at, 0) * weight;
    if (first == 0) {
        sum += imageLoad(accumulation, at);
    }
    imageStore(accumulation, at, sum);
}
)GLSL";

// Drains GL's errors; the first, or GL_NO_ERROR.
GLenum
takeGlError()
{
    GLenum first = GL_NO_ERROR;

    for (GLenum e = glGetError(); e != GL_NO_ERROR; e = glGetError()) {
        if (first == GL_NO_ERROR) {
            first = e;
        }
    }

    return first;
}

// framing with its display window moved so that each pixel samples the scene at jitter, in
// pixels down and to the right, from its centre.
CameraUtilFraming
jitteredFraming(const CameraUtilFraming& framing,
                const GfVec2d& jitter)
{
    CameraUtilFraming moved = framing;
    const GfVec2f shift((float)-jitter[0], (float)-jitter[1]);
    moved.displayWindow = GfRange2f(moved.displayWindow.GetMin() + shift, moved.displayWindow.GetMax() + shift);

    return moved;
}

/**
 * The light at the camera usdview gives a stage, which the request may ask for. Storm places a
 * camera-space light from its position alone; the distant light HdxTaskController makes for any
 * other delegate is placed by the light's transform, so a delegate's headlight follows the camera
 * only when transform is the camera's to world.
 **/
void
setHeadlight(UsdImagingGLEngine* engine,
             const GfMatrix4d& transform = GfMatrix4d(1.))
{
    GlfSimpleLight light;

    light.SetTransform(transform);
    light.SetIsCameraSpaceLight(true);
    light.SetPosition(GfVec4f(0.f, 0.f, 0.f, 1.f));
    light.SetAmbient(GfVec4f(0.f, 0.f, 0.f, 1.f));
    light.SetDiffuse(GfVec4f(1.f, 1.f, 1.f, 1.f));
    light.SetSpecular(GfVec4f(0.2f, 0.2f, 0.2f, 1.f));
    GlfSimpleMaterial material;
    material.SetAmbient(GfVec4f(0.2f, 0.2f, 0.2f, 1.f));
    material.SetSpecular(GfVec4f(0.1f, 0.1f, 0.1f, 1.f));
    material.SetShininess(32.);
    engine->SetLightingState(GlfSimpleLightVector(1, light), material, GfVec4f(0.01f, 0.01f, 0.01f, 1.f));
}

/**
 * Waits until the reaper holds no engine, polling every kConvergencePoll and calling yield between
 * polls. False as soon as cancelled() is true. Returns true at once inside an engine lifecycle
 * section, which the reaper needs to destroy an engine.
 *
 * Every engine is made after this: the reaped engine ends inside the engine lifecycle section,
 * which the new one would wait for, uncancellable, as it is made.
 **/
bool
waitForReaperIdle(const std::function<bool()>& cancelled,
                  const std::function<void()>& yield)
{
    if (EngineLifecycle::isHeldOnThisThread()) {
        return true;
    }
    const EngineReaper& reaper = EngineReaper::instance();
    if (reaper.isIdle()) {
        return true;
    }
    struct Waiter {
        Waiter() { ++gReaperWaiters; }
        ~Waiter() { --gReaperWaiters; }
    } const waiter;
    for (;;) {
        if (cancelled && cancelled()) {
            return false;
        }
        if (yield) {
            yield();
        }
        std::this_thread::sleep_for(kConvergencePoll);
        if (reaper.isIdle()) {
            return true;
        }
    }
}

/**
 * A thread renders run on, and what only it touches: Storm's has the GL context, its engines and
 * the framebuffer Storm renders under; the other delegates' has their engines and no GL. Never
 * destroyed: at exit the thread is still waiting for work, and the context and engines go with
 * the process.
 **/
class RenderThread {
public:
    struct Job {
        std::function<void()> run;
        // Posted from the main thread.
        bool mainThread;
    };

    static RenderThread& storm()
    {
        static RenderThread* thread = new RenderThread(true);

        return *thread;
    }

    static RenderThread& cpu()
    {
        static RenderThread* thread = new RenderThread(false);
#ifdef NATRON_HAVE_GPU
        // A Natron Utility engine idle since its device was lost would keep it from recovering.
        static std::once_flag releaser;
        std::call_once(releaser, []() {
            GpuContext::addLossReleaser([]() {
                RenderThread& lost = cpu();
                (void)lost.post([&lost]() { lost.releaseLostUtilityGpu(); }, false);
            });
        });
#endif

        return *thread;
    }

    bool usesGl() const
    {
        return _gl;
    }

    // Queues job; starts the thread if it has not started and start is set. False if the
    // thread was not running and start is not set: the job is dropped.
    bool post(std::function<void()> job,
              bool start)
    {
        std::call_once(_registered, [this]() {
            // Never unregistered: the thread lives as long as the process.
            (void)SceneWriteBarrier::registerParticipant([this]() { pause(); },
                                                         [this]() { resume(); },
                                                         SceneWriteBarrier::eQuiesceOrderNormal,
                                                         [this](const std::function<void()>& parked) { park(parked); },
                                                         [this]() { unpark(); });
        });
        // A parked thread still runs the main thread's jobs: the main thread waits for them, and
        // a write waiting on the parking runs on the main thread.
        const bool mainThread = QCoreApplication::instance() && (QThread::currentThread() == QCoreApplication::instance()->thread());
        {
            std::lock_guard<std::mutex> l(_mutex);
            if (!_started) {
                if (!start) {
                    return false;
                }
                _started = true;
                std::thread(&RenderThread::run, this).detach();
            }
            _jobs.push_back(Job { std::move(job), mainThread });
        }
        _wake.notify_one();

        return true;
    }

    /**
     * @brief Runs job on the thread and waits for it. False, with *error set if error is not
     * null, if job threw: the exception stops at the thread, which goes on to its next job.
     * Also false if a render the job runs went noProgressLimit() without progress: the render is
     * stopped through its cancel and the wait goes on until the job returns.
     **/
    template <typename Fn>
    bool runAndWait(Fn job,
                    std::string* error,
                    const std::function<void()>& whileWaiting = std::function<void()>())
    {
        std::promise<std::string> done;
        std::future<std::string> finished = done.get_future();
        ProgressWatch watch;
        post([this, &job, &done, &watch]() {
            ProgressWatch* const outer = _watch;
            _watch = &watch;
            std::string failure;
            try {
                job();
            } catch (const std::exception& e) {
                failure = std::string("USDRender's render thread failed: ") + e.what();
            } catch (...) {
                failure = "USDRender's render thread failed.";
            }
            _watch = outer;
            done.set_value(failure);
        },
             true);
        std::string stall;
        const std::chrono::milliseconds poll(whileWaiting ? 20 : 100);
        // A MoonRay process killed before it connects back holds its session's start for Arras's
        // 20 s connect timeout, so the processes are terminated only if the cancel goes unanswered,
        // as a process thrashing in swap can leave it.
        const std::chrono::milliseconds kMemoryCancelGrace(2000);
        std::optional<std::chrono::steady_clock::time_point> memoryStoppedAt;
        bool terminated = false;
        while (finished.wait_for(poll) != std::future_status::ready) {
            if (whileWaiting) {
                whileWaiting();
            }
            if (stall.empty()) {
                stall = watch.fireIfStalled(noProgressLimit());
            }
            if (stall.empty()) {
                stall = watch.guardMemory();
                if (!stall.empty() && !watch.memoryStoppedRenderer().empty()) {
                    memoryStoppedAt = std::chrono::steady_clock::now();
                }
            }
            if (memoryStoppedAt && !terminated && (std::chrono::steady_clock::now() - *memoryStoppedAt >= kMemoryCancelGrace)) {
                terminated = true;
                if (MoonRayAovs::isMoonRay(watch.memoryStoppedRenderer())) {
                    ++gMemoryTerminations;
                    (void)MoonRayRuntime::terminateRenderProcesses(watch.memoryStoppedProcesses());
                }
            }
        }
        const std::string failure = stall.empty() ? finished.get() : stall;
        if (failure.empty()) {
            return true;
        }
        if (error) {
            *error = failure;
        }

        return false;
    }

    // Runs task under this job's progress watch, armed as a render of renderer arms it.
    bool watchedForTests(const std::string& renderer,
                         RenderCancel* cancel,
                         const std::function<bool(const std::function<void()>& progressed, const std::function<bool()>& stopped)>& task)
    {
        const ProgressWatch::Armed watched(_watch, renderer, renderer, cancel);
        ProgressWatch* const watch = _watch;

        return task([watch]() {
            if (watch) {
                watch->progressed();
            } },
                    [cancel]() { return cancel && cancel->requested(); });
    }

    // The members below are the thread's alone.

    bool ensureContext(std::string* error)
    {
        if (!_contextTried) {
            _contextTried = true;
            HydraGLContextFactory factory;
            {
                std::lock_guard<std::mutex> l(gFactoryMutex);
                factory = gFactory;
            }
            std::string message;
            if (factory) {
                _context = factory(&message);
            } else {
                _context = HeadlessGLContext::create(&message);
            }
            if (!_context) {
                _contextError = message.empty() ? std::string("USDRender could not make an OpenGL 4.5 compatibility context.") : message;
            } else if (!_context->makeCurrent()) {
                _contextError = "USDRender could not make its OpenGL context current (" + _context->description() + ").";
                _context.reset();
            } else if (!GarchGLApiLoad()) {
                _contextError = "USDRender could not load the OpenGL entry points of its context (" + _context->description() + ").";
                _context.reset();
            } else {
                // Before HgiGL and Storm compile anything on this thread: the factory's own guard has ended.
                const GLubyte* renderer = glGetString(GL_RENDERER);
                noteSoftwareGLRenderer(renderer ? reinterpret_cast<const char*>(renderer) : "");
                // An HgiGL that goes collects every thread's garbage.
                StormGLSection section;
                _hgi = Hgi::CreateNamedHgi(HgiTokens->OpenGL);
                if (!_hgi || !_hgi->IsBackendSupported()) {
                    _contextError = "Storm cannot draw through OpenGL on " + _context->description() + ".";
                    _hgi.reset();
                    _context.reset();
                }
            }
        }
        if (!_context) {
            *error = _contextError;

            return false;
        }
        if (!_context->makeCurrent()) {
            *error = "USDRender could not make its OpenGL context current (" + _context->description() + ").";

            return false;
        }

        return true;
    }

    std::string contextDescription() const
    {
        return _context ? _context->description() : std::string();
    }

    bool engineAovSettings(const void* owner,
                           const TfToken& aov,
                           VtDictionary* settings) const
    {
        std::map<const void*, EngineEntry>::const_iterator found = _engines.find(owner);
        if ((found == _engines.end()) || !found->second.engine) {
            return false;
        }

        return EngineAovSettings::get(found->second.engine.get(), aov, settings);
    }

    // The setting key of owner's engine; false if owner has none.
    bool engineSetting(const void* owner,
                       const TfToken& key,
                       VtValue* value) const
    {
        std::map<const void*, EngineEntry>::const_iterator found = _engines.find(owner);
        if ((found == _engines.end()) || !found->second.engine) {
            return false;
        }
        *value = found->second.engine->GetRendererSetting(key);

        return true;
    }

    // Whether an engine deleted here would wait for the engine lifecycle section inside a
    // StormGLSection, against the order of EngineLifecycle.h.
    bool mustRetireEngines() const
    {
        return _gl && StormGLSection::isHeldOnThisThread() && !EngineLifecycle::isHeldOnThisThread();
    }

    // Lets entry's engine go, now, by mustRetireEngines() once the job is over, or by reapsEngine() on the reaper.
    void discardEngine(EngineEntry& entry)
    {
        // MoonRay pauses by stopping its render process, which then cannot act on the end of its session.
        if (entry.paused && entry.engine) {
            (void)entry.engine->ResumeRenderer();
        }
        if (entry.engine && mustRetireEngines()) {
            _retired.push_back(RetiredEngine { std::unique_ptr<SceneStage>(), std::move(entry.engine) });
        } else if (entry.engine && reapsEngine(entry.renderer)) {
            reapEngine(entry);
        }
        entry.engine.reset();
        entry.paused = false;
        entry.partialImageCount = -1;
        entry.unshown = false;
    }

    // Whether an engine of renderer let go of here goes on the reaper: Cycles and MoonRay end their sessions as the
    // engine goes, for a second or more, and hold no state tied to this thread. Storm's engines are bound to the GL
    // context, and other delegates' are not known to be free of thread affinity.
    bool reapsEngine(const std::string& renderer) const
    {
        return !_gl && (CyclesAovs::isCycles(renderer) || MoonRayAovs::isMoonRay(renderer));
    }

    /**
     * Hands entry's engine to the reaper, with entry's stage, which the next render makes again. The engine's scene
     * delegate listens to that UsdStage's notices for as long as it lives, and UsdImagingGLEngine has no call that
     * detaches it short of destroying it, so the stage cannot stay with the entry. It is first synced to no layers:
     * an edit of a layer it composed would otherwise notify the engine on the editing thread while the reaper
     * destroys it, outside the barrier that keeps writes off this thread's jobs. When the reaper is full both go here.
     **/
    void reapEngine(EngineEntry& entry)
    {
        std::unique_ptr<ReapedEngine> reaped(new ReapedEngine);
        if (entry.stage) {
            (void)entry.stage->sync(ScenePayload());
        }
        reaped->stage = std::move(entry.stage);
        reaped->engine = std::move(entry.engine);
        entry.supportChecked = false;
        entry.volumesFound = false;
        entry.volumeChecked = false;
        entry.timeVaryingKnown = false;
        std::unique_ptr<EngineReaper::Item> item(reaped.release());
        if (!EngineReaper::instance().reap(&item, ownerOf(entry))) {
            item.reset();
        }
    }

    // waitForReaperIdle(), letting barrier writes through; false, with *error set when error is, if cancel is requested first.
    bool waitForReaper(RenderCancel* cancel,
                       const std::string& rendererName,
                       std::string* error)
    {
        const bool idle = waitForReaperIdle([cancel]() { return cancel && cancel->requested(); }, [this]() { (void)yieldToBarrier(); });
        if (!idle && error) {
            *error = "The " + rendererName + " render was cancelled.";
        }

        return idle;
    }

    // Stops the delegate's threads drawing entry's frame further, where it can; the frame keeps its samples.
    static void pauseEngine(EngineEntry& entry)
    {
        if (!entry.paused && entry.engine && entry.engine->IsPauseRendererSupported()) {
            entry.paused = entry.engine->PauseRenderer();
            entry.pausedAt = std::chrono::steady_clock::now();
        }
    }

    // Lets entry's delegate draw again, before anything renders, restarts or stops it.
    static void resumeEngine(EngineEntry& entry)
    {
        if (entry.paused && entry.engine) {
            // Raised while still paused, so that the delegate's next pass already reads the new limit.
            raiseTimeLimit(entry, std::chrono::duration<double>(std::chrono::steady_clock::now() - entry.pausedAt).count());
            (void)entry.engine->ResumeRenderer();
        }
        entry.paused = false;
    }

    static const TfToken& cyclesTimeLimitKey()
    {
        static const TfToken key("cycles:time_limit");

        return key;
    }

    // The time limit entry's delegate stops its frame at, in seconds; 0 when it has none.
    static double timeLimit(const EngineEntry& entry)
    {
        const VtValue limit = VtValue::Cast<double>(entry.engine->GetRendererSetting(cyclesTimeLimitKey()));

        return limit.IsEmpty() ? 0. : limit.UncheckedGet<double>();
    }

    static void raiseTimeLimit(EngineEntry& entry,
                               double seconds)
    {
        if (!entry.engine || !CyclesAovs::isCycles(entry.renderer) || (seconds <= 0.)) {
            return;
        }
        const double limit = timeLimit(entry);
        if (limit <= 0.) {
            return;
        }
        if (entry.timeLimitRaise == 0.) {
            entry.timeLimitBase = limit;
        }
        entry.timeLimitRaise += seconds;
        entry.engine->SetRendererSetting(cyclesTimeLimitKey(), VtValue(entry.timeLimitBase + entry.timeLimitRaise));
    }

    // A frame begun again has its whole time limit from its own start.
    static void restoreTimeLimit(EngineEntry& entry)
    {
        if ((entry.timeLimitRaise != 0.) && entry.engine) {
            entry.engine->SetRendererSetting(cyclesTimeLimitKey(), VtValue(entry.timeLimitBase));
        }
        entry.timeLimitRaise = 0.;
    }

    // Pauses the delegate of owner's frame left refining, keeping its samples; nothing for a frame that converged.
    void pauseRefining(const void* owner)
    {
        std::map<const void*, EngineEntry>::iterator found = _engines.find(owner);
        if ((found != _engines.end()) && found->second.rendered && found->second.partial) {
            pauseEngine(found->second);
        }
    }

    bool enginePaused(const void* owner) const
    {
        std::map<const void*, EngineEntry>::const_iterator found = _engines.find(owner);

        return (found != _engines.end()) && found->second.engine && found->second.paused;
    }

    // Deletes the engines let go of during a job. Outside any StormGLSection.
    void destroyRetiredEngines()
    {
        if (_retired.empty()) {
            return;
        }
        const EngineLifecycle::Section lifecycle;
        StormGLSection section;
        if (_context && _context->makeCurrent()) {
            section.collectWith(_hgi.get());
        } else {
            // Their GL objects cannot be freed without the context; leak them with the engines.
            for (RetiredEngine& retired : _retired) {
                (void)retired.engine.release();
            }
        }
        _retired.clear();
    }

    // Sets key on owner's engine as if it had been made with it; false if owner has none.
    bool setEngineSetting(const void* owner,
                          const TfToken& key,
                          const VtValue& value)
    {
        std::map<const void*, EngineEntry>::iterator found = _engines.find(owner);
        if ((found == _engines.end()) || !found->second.engine) {
            return false;
        }
        setRendererSetting(found->second.engine.get(), key, value);
        // The limit set replaces the one the pauses raised, and a restart must not put that back.
        if (key == cyclesTimeLimitKey()) {
            found->second.timeLimitRaise = 0.;
        }
        found->second.settings[key.GetString()] = value;
        found->second.rendered = false;

        return true;
    }

    void releaseEngine(const void* owner)
    {
        std::map<const void*, EngineEntry>::iterator found = _engines.find(owner);
        if (found == _engines.end()) {
            return;
        }
        // As in discardEngine(): a stopped MoonRay render process cannot act on the end of its session.
        if (found->second.paused && found->second.engine) {
            (void)found->second.engine->ResumeRenderer();
            found->second.paused = false;
        }
        if (mustRetireEngines()) {
            _retired.push_back(RetiredEngine { std::move(found->second.stage), std::move(found->second.engine) });
            _engines.erase(found);
            _engineCount = _engines.size();

            return;
        }
        // A Cycles or MoonRay engine ends its session on the reaper, for a second or more, rather than here ahead of
        // every other owner's render or cancel. Process teardown drains the reaper.
        if (found->second.engine && reapsEngine(found->second.renderer)) {
            reapEngine(found->second);
        }
        std::optional<EngineLifecycle::Section> lifecycle;
        std::optional<StormGLSection> section;
        if (_gl) {
            lifecycle.emplace();
            section.emplace();
        }
        if (_gl && (!_context || !_context->makeCurrent())) {
            // Its GL objects cannot be freed without the context; leak them with the engine.
            (void)found->second.engine.release();
            found->second.accumulation.release();
        } else if (_gl) {
            section->collectWith(_hgi.get());
        }
        _engines.erase(found);
        _engineCount = _engines.size();
    }

    // Unlike releaseEngine, which also drops the engine of an owner that is still alive and must
    // see its next refining request reported lost, this is for an owner that is gone: a later
    // owner at the same address must start clean.
    void forgetOwner(const void* owner)
    {
        releaseEngine(owner);
        _refining.erase(owner);
    }

    void releaseAllEngines()
    {
        while (!_engines.empty()) {
            releaseEngine(_engines.begin()->first);
        }
    }

    // Has every Natron Utility engine give back what it keeps on the GPU. The engines and their stages stay,
    // so that the next render only builds the GPU's side again.
    void releaseUtilityGpu()
    {
        for (std::map<const void*, EngineEntry>::iterator it = _engines.begin(); it != _engines.end(); ++it) {
            if (it->second.engine && (it->second.renderer == kRenderDelegateUtilityId)) {
                (void)it->second.engine->InvokeRendererCommand(TfToken(kUtilityCommandReleaseGpu));
                it->second.rendered = false;
            }
        }
    }

    void releaseLostUtilityGpu()
    {
        for (std::map<const void*, EngineEntry>::iterator it = _engines.begin(); it != _engines.end(); ++it) {
            if (it->second.engine && (it->second.renderer == kRenderDelegateUtilityId)) {
                (void)it->second.engine->InvokeRendererCommand(TfToken(kUtilityCommandReleaseLostGpu));
            }
        }
    }

    /**
     * Drops every Cycles engine unless they were all made under threads. A Cycles session sizes
     * its CPU device once, when it is made, from TaskScheduler::max_concurrency(), which is the
     * TBB arena concurrency the first live session was made in for as long as any session lives;
     * nothing changes it afterwards. So a session follows a new budget only if it is made when no
     * other lives. The next render of each makes it again.
     *
     * Each engine but rendering's goes on the reaper with its stage. rendering's is destroyed here
     * and keeps its stage: the job under way has synced that stage to its request and reads it on.
     **/
    void dropCyclesEnginesUnlessMadeFor(int threads,
                                        const void* rendering = nullptr)
    {
        if (threads == _cyclesThreads) {
            return;
        }
        for (std::map<const void*, EngineEntry>::iterator it = _engines.begin(); it != _engines.end(); ++it) {
            if (it->second.engine && CyclesAovs::isCycles(it->second.renderer)) {
                if ((it->first != rendering) && reapsEngine(it->second.renderer)) {
                    reapEngine(it->second);
                } else {
                    it->second.engine.reset();
                }
                it->second.paused = false;
                it->second.rendered = false;
            }
        }
        _cyclesThreads = threads;
    }

    // Asks CyclesThreads for threads if this thread last asked for another count, and drops its
    // Cycles engines made under another count than the one in force; see dropCyclesEnginesUnlessMadeFor().
    void followCyclesThreads(int threads,
                             const void* rendering)
    {
        if (!_cyclesHolder) {
            _cyclesHolder = CyclesThreads::instance().addHolder([this]() {
                (void)post([this]() { dropCyclesEnginesUnlessMadeFor(CyclesThreads::instance().count()); }, false);
            });
        }
        if (threads != _cyclesAsked) {
            _cyclesAsked = threads;
            CyclesThreads::instance().ask(threads);
        }
        dropCyclesEnginesUnlessMadeFor(CyclesThreads::instance().count(), rendering);
    }

    /**
     * Opens a Cycles session for an engine about to be made, under the count in force, into
     * *threads. While another holder's sessions live under another count it waits for that holder
     * to drop them at its next boundary, letting barrier writes through, until cancelled.
     **/
    bool openCyclesSession(RenderCancel* cancel,
                           int* threads,
                           std::string* error)
    {
        for (;;) {
            dropCyclesEnginesUnlessMadeFor(CyclesThreads::instance().count());
            if (CyclesThreads::instance().open(threads)) {
                _cyclesThreads = *threads;

                return true;
            }
            if (cancel && cancel->requested()) {
                *error = "The Cycles render was cancelled.";

                return false;
            }
            yieldToBarrier();
            std::this_thread::sleep_for(kConvergencePoll);
        }
    }

    // Drops the least recently used engines other than keep's while they hold more than the budget.
    void enforceBudget(const void* keep)
    {
        const std::size_t budget = gMemoryBudget.load();
        for (;;) {
            std::size_t total = 0;
            std::map<const void*, EngineEntry>::iterator oldest = _engines.end();
            for (std::map<const void*, EngineEntry>::iterator it = _engines.begin(); it != _engines.end(); ++it) {
                total += it->second.bytes;
                if ((it->first != keep) && ((oldest == _engines.end()) || (it->second.lastUse < oldest->second.lastUse))) {
                    oldest = it;
                }
            }
            if ((total <= budget) || (oldest == _engines.end())) {
                return;
            }
            releaseEngine(oldest->first);
        }
    }

    const void* ownerOf(const EngineEntry& entry) const
    {
        for (std::map<const void*, EngineEntry>::const_iterator it = _engines.begin(); it != _engines.end(); ++it) {
            if (&it->second == &entry) {
                return it->first;
            }
        }

        return nullptr;
    }

    std::size_t engineCount() const
    {
        return _engineCount.load();
    }

    // Renders request with its owner's engine, or reuses the engine's last render of the same
    // request; null with *error set on failure. cancel, when set, stops the render before it
    // starts and between its passes, and stops a delegate other than Storm that can stop within one.
    EngineEntry* renderEngine(const HydraRender::Request& request,
                              RenderCancel* cancel,
                              std::string* error);

    bool makeEngine(EngineEntry& entry,
                    const HydraRender::Request& request,
                    const std::string& renderer,
                    const RendererSettings& settings,
                    RenderCancel* cancel,
                    std::string* error);

    // The whole frame's planes of entry's render, as pack() gives them, or converted on the CPU
    // when the context cannot pack. cancel, when set, stops it between rows of the requested AOVs;
    // aovPixels, when set, names the AOVs whose pixels are read; deepFlat fills result->deepFlat.
    bool frame(EngineEntry& entry,
               unsigned int planes,
               const RenderCancel* cancel,
               const std::set<TfToken>* aovPixels,
               bool deepFlat,
               HydraRender::Result* result,
               std::string* error);

    bool decodeIds(EngineEntry& entry,
                   std::string* error);

    // Writes the translucent prims' ids into a Storm render's primId and instanceId AOVs, before
    // they are first decoded. False, with the engine dropped, if the pass threw.
    bool translucentIds(EngineEntry& entry,
                        std::string* error);

    bool packAvailable(std::string* error);

    bool pack(EngineEntry& entry,
              const HydraRender::PlaneWindow& window,
              GLuint buffer,
              std::string* error);

    // window of entry's render read back into *pixels.
    bool readWindow(EngineEntry& entry,
                    const HydraRender::PlaneWindow& window,
                    std::vector<float>* pixels,
                    std::string* error);

    void* getProcAddress(const char* name) const
    {
        return _context ? _context->getProcAddress(name) : nullptr;
    }

    // Makes the context current if it was made; false if it was not or cannot be.
    bool makeCurrentIfMade()
    {
        return _context && _context->makeCurrent();
    }

private:
    // Converts into entry.cpuResult those of planes, as bits 1 << PlaneEnum, it does not hold yet.
    bool cpuFrame(EngineEntry& entry,
                  unsigned int planes,
                  std::string* error);

    // window of entry's render cut from cpuFrame()'s planes, as pack() would give it.
    bool cpuWindow(EngineEntry& entry,
                   const HydraRender::PlaneWindow& window,
                   std::vector<float>* pixels,
                   std::string* error);

    // The GL name of Storm's resolved texture of AOV name, or 0 with *error set.
    GLuint aovTexture(EngineEntry& entry,
                      const TfToken& name,
                      std::string* error);

    // Builds the accumulation program on first use; false with *error when it cannot be.
    bool accumulateAvailable(std::string* error);

    // Adds the colour AOV of the pass entry's engine just rendered, times weight, into its
    // accumulation, which first replaces; false with *error set.
    bool accumulate(EngineEntry& entry,
                    bool first,
                    float weight,
                    std::string* error);

    explicit RenderThread(bool gl)
        : _gl(gl)
    {
    }

    // Storm's thread enters the process's HgiGL section, collecting with its Hgi. The other
    // delegates' thread draws nothing through HgiGL, and must not hold the section through a
    // render that runs until it converges.
    void enterGLSection(std::optional<StormGLSection>* section)
    {
        if (_gl) {
            section->emplace();
            (*section)->collectWith(_hgi.get());
        }
    }

    // Lets a barrier write that is waiting for the running job through, then carries on: called by
    // a long render between its passes, when it is not reading the scene's layers. Parks there too,
    // unless the job is the main thread's, which a write waiting on the parking would wait for.
    // Returns whether it let a write through, which may have changed the stage the job renders.
    bool yieldToBarrier()
    {
        std::unique_lock<std::mutex> l(_mutex);
        const bool parks = _parkAsked && !_runningMainJob;
        if (!_paused && !parks) {
            return false;
        }
        _busy = false;
        if (parks) {
            const std::function<void()> parked = std::move(_parked);
            _parked = std::function<void()>();
            if (parked) {
                l.unlock();
                parked();
                l.lock();
            }
        }
        _idle.notify_all();
        {
            const ProgressWatch::Suspended suspended(_watch);
            _wake.wait(l, [this]() { return !_paused && (!_parkAsked || _runningMainJob); });
        }
        _busy = true;

        return true;
    }

    // The barrier's park: at once when no job runs, else at the job's end or its next yield.
    void park(const std::function<void()>& parked)
    {
        bool now = false;
        {
            std::lock_guard<std::mutex> l(_mutex);
            _parkAsked = true;
            now = !_busy || _runningMainJob;
            _parked = now ? std::function<void()>() : parked;
        }
        if (now) {
            parked();
        }
    }

    void unpark()
    {
        {
            std::lock_guard<std::mutex> l(_mutex);
            _parkAsked = false;
            _parked = std::function<void()>();
        }
        _wake.notify_all();
    }

    // The barrier's quiesce: waits for the running job and holds the queue until resume().
    void pause()
    {
        std::unique_lock<std::mutex> l(_mutex);
        _paused = true;
        _idle.wait(l, [this]() { return !_busy; });
    }

    void resume()
    {
        {
            std::lock_guard<std::mutex> l(_mutex);
            _paused = false;
        }
        _wake.notify_one();
    }

    // Under _mutex: the next job that may start, or _jobs.end().
    std::deque<Job>::iterator nextJob()
    {
        if (_paused) {
            return _jobs.end();
        }
        for (std::deque<Job>::iterator it = _jobs.begin(); it != _jobs.end(); ++it) {
            if (!_parkAsked || it->mainThread) {
                return it;
            }
        }

        return _jobs.end();
    }

    void run()
    {
        for (;;) {
            std::function<void()> job;
            {
                std::unique_lock<std::mutex> l(_mutex);
                _wake.wait(l, [this]() { return nextJob() != _jobs.end(); });
                const std::deque<Job>::iterator next = nextJob();
                job = std::move(next->run);
                _runningMainJob = next->mainThread;
                _jobs.erase(next);
                _busy = true;
            }
            // A job that does not wait has no one to report to; its exception must not end the
            // thread.
            try {
                job();
            } catch (...) {
            }
            // After the job, which may have reported to a waiter already: those deletions wait
            // for whichever thread is inside the engine lifecycle section.
            try {
                destroyRetiredEngines();
            } catch (...) {
            }
            std::function<void()> parked;
            {
                std::lock_guard<std::mutex> l(_mutex);
                _busy = false;
                _runningMainJob = false;
                if (_parkAsked) {
                    parked = std::move(_parked);
                    _parked = std::function<void()>();
                }
            }
            if (parked) {
                parked();
            }
            _idle.notify_all();
        }
    }

    // Binds a framebuffer of width x height: Storm draws into its own AOV textures, but HgiGL's
    // draws fail as an invalid framebuffer operation when the bound one is incomplete, as the
    // default framebuffer of a context without a surface is.
    void bindFramebuffer(int width,
                         int height)
    {
        if (!_framebuffer) {
            glGenFramebuffers(1, &_framebuffer);
            glGenRenderbuffers(2, _renderbuffers);
        }
        glBindFramebuffer(GL_FRAMEBUFFER, _framebuffer);
        if ((width != _framebufferWidth) || (height != _framebufferHeight)) {
            glBindRenderbuffer(GL_RENDERBUFFER, _renderbuffers[0]);
            glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, width, height);
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, _renderbuffers[0]);
            glBindRenderbuffer(GL_RENDERBUFFER, _renderbuffers[1]);
            glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH24_STENCIL8, width, height);
            glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_STENCIL_ATTACHMENT, GL_RENDERBUFFER, _renderbuffers[1]);
            glBindRenderbuffer(GL_RENDERBUFFER, 0);
            _framebufferWidth = width;
            _framebufferHeight = height;
        }
        glViewport(0, 0, width, height);
    }

    // Storm's thread, with the GL context; the other delegates' has none.
    const bool _gl;
    std::once_flag _registered;
    std::mutex _mutex;
    std::condition_variable _wake;
    std::condition_variable _idle;
    std::deque<Job> _jobs;
    bool _started = false;
    // A barrier write is in progress: no job starts.
    bool _paused = false;
    // A job is running.
    bool _busy = false;
    bool _runningMainJob = false;
    // A barrier write waits for the thread to park: only the main thread's jobs start. _parked
    // is the report still to make, empty once made.
    bool _parkAsked = false;
    std::function<void()> _parked;

    // The progress watch of the job running now, if its waiter keeps one.
    ProgressWatch* _watch = nullptr;
    std::unique_ptr<HydraGLContext> _context;
    bool _contextTried = false;
    std::string _contextError;
    // The one Hgi every engine draws through, made with the context; declared before the engines,
    // which must go first.
    HgiUniquePtr _hgi;
    std::map<const void*, EngineEntry> _engines;
    // The MoonRay render processes this thread forked for each owner's engine, as of its last render.
    std::map<const void*, std::vector<pid_t>> _renderProcesses;

    /**
     * Tells the job's progress watch which render processes owner's render owns, for the memory guard
     * to end only those: the other owners' sessions, a viewer's among them, are not its to end. Those
     * forked while it renders become owner's.
     **/
    class OwnedRenderProcesses {
    public:
        OwnedRenderProcesses(RenderThread* thread,
                             const void* owner)
            : _thread(thread)
            , _owner(owner)
            , _id(MoonRayRuntime::currentThread())
        {
            const std::vector<pid_t> forked = MoonRayRuntime::renderProcessesForkedBy(_id);
            const auto gone = [&forked](pid_t pid) { return std::find(forked.begin(), forked.end(), pid) == forked.end(); };
            std::map<const void*, std::vector<pid_t>>& owned = _thread->_renderProcesses;
            for (std::map<const void*, std::vector<pid_t>>::iterator it = owned.begin(); it != owned.end();) {
                it->second.erase(std::remove_if(it->second.begin(), it->second.end(), gone), it->second.end());
                it = it->second.empty() ? owned.erase(it) : std::next(it);
            }
            const std::map<const void*, std::vector<pid_t>>::const_iterator mine = owned.find(_owner);
            for (pid_t pid : forked) {
                if ((mine == owned.end()) || (std::find(mine->second.begin(), mine->second.end(), pid) == mine->second.end())) {
                    _foreign.push_back(pid);
                }
            }
            if (_thread->_watch) {
                _thread->_watch->ownRenderProcesses(_id, _foreign);
            }
        }

        ~OwnedRenderProcesses()
        {
            std::vector<pid_t> own;
            for (pid_t pid : MoonRayRuntime::renderProcessesForkedBy(_id)) {
                if (std::find(_foreign.begin(), _foreign.end(), pid) == _foreign.end()) {
                    own.push_back(pid);
                }
            }
            if (own.empty()) {
                _thread->_renderProcesses.erase(_owner);
            } else {
                _thread->_renderProcesses[_owner] = own;
            }
        }

        OwnedRenderProcesses(const OwnedRenderProcesses&) = delete;
        OwnedRenderProcesses& operator=(const OwnedRenderProcesses&) = delete;

    private:
        RenderThread* _thread;
        const void* _owner;
        pid_t _id;
        std::vector<pid_t> _foreign;
    };

    // Request::refineKey of each owner's last partial Cycles or MoonRay result, kept past its engine, whose loss
    // the next request for that key then reports.
    std::map<const void*, std::uint64_t> _refining;
    // Engines let go of inside a StormGLSection, whose deletion would wait for the engine
    // lifecycle section there: destroyRetiredEngines() deletes them once the job is over. The
    // stage is declared first so that the engine, which reads it, goes first.
    struct RetiredEngine {
        std::unique_ptr<SceneStage> stage;
        EnginePtr engine;
    };
    std::vector<RetiredEngine> _retired;
    // An engine reapEngine() handed to the reaper, and its stage, declared first so that the engine goes first.
    struct ReapedEngine : public EngineReaper::Item {
        std::unique_ptr<SceneStage> stage;
        EnginePtr engine;
    };
    std::atomic<std::size_t> _engineCount { 0 };
    // The thread budget every live Cycles engine was made under; see dropCyclesEnginesUnlessMadeFor().
    int _cyclesThreads = 0;
    // The count this thread last asked CyclesThreads for, -1 before it asked, and its holder id.
    int _cyclesAsked = -1;
    int _cyclesHolder = 0;
    GLuint _framebuffer = 0;
    GLuint _renderbuffers[2] = { 0, 0 };
    std::uint64_t _renderSerial = 0;
    std::uint64_t _useSerial = 0;
    // The pack program: 0 untried, 1 built, -1 failed with _packError.
    int _packState = 0;
    std::string _packError;
    GLuint _packProgram = 0;
    GLuint _packSampler = 0;
    GLint _packUniforms[7] = { -1, -1, -1, -1, -1, -1, -1 };
    // The accumulation program, as the pack program's state.
    int _accumulateState = 0;
    std::string _accumulateError;
    GLuint _accumulateProgram = 0;
    GLuint _accumulateSampler = 0;
    GLint _accumulateUniforms[3] = { -1, -1, -1 };
    // The primId plane of the render of serial _idsSerial, for pack().
    GLuint _idsBuffer = 0;
    std::uint64_t _idsSerial = 0;
    GLuint _readBuffer = 0;
    int _framebufferWidth = 0;
    int _framebufferHeight = 0;
};

// The AOV buffer of name, resolved and mapped, or null with *error set. Unmaps on destruction.
class MappedAov {
public:
    MappedAov(const EngineEntry& entry,
              const TfToken& name,
              std::string* error)
    {
        map(entry.engine.get(), entry.rendererName, entry.width, entry.height, name, error);
    }

    MappedAov(UsdImagingGLEngine* engine,
              const std::string& rendererName,
              int width,
              int height,
              const TfToken& name,
              std::string* error)
    {
        map(engine, rendererName, width, height, name, error);
    }

    ~MappedAov()
    {
        if (_buffer) {
            _buffer->Unmap();
        }
    }

    bool valid() const
    {
        return _data != nullptr;
    }

    HdFormat format() const
    {
        return _format;
    }

    const unsigned char* pixel(std::size_t index) const
    {
        return _data + index * _stride;
    }

private:
    void map(UsdImagingGLEngine* engine,
             const std::string& renderer,
             int width,
             int height,
             const TfToken& name,
             std::string* error)
    {
        const utilityProfile::Scope timed(utilityProfile::Stage::MapAov);
        _buffer = engine->GetAovRenderBuffer(name);
        if (!_buffer) {
            *error = renderer + " rendered no " + name.GetString() + " AOV.";

            return;
        }
        _buffer->Resolve();
        if (((int)_buffer->GetWidth() != width) || ((int)_buffer->GetHeight() != height)) {
            *error = renderer + "'s " + name.GetString() + " AOV is not the size asked for.";
            _buffer = nullptr;

            return;
        }
        _data = static_cast<const unsigned char*>(_buffer->Map());
        if (!_data) {
            *error = renderer + "'s " + name.GetString() + " AOV could not be read back.";
            _buffer = nullptr;

            return;
        }
        _format = _buffer->GetFormat();
        _stride = HdDataSizeOfFormat(_format);
    }

    HdRenderBuffer* _buffer = nullptr;
    const unsigned char* _data = nullptr;
    HdFormat _format = HdFormatInvalid;
    std::size_t _stride = 0;
};

// hdMoonray keeps its buffers at their old size until an image of the new size arrives, and until
// then its progress and convergence are still those of the render before: an engine kept across a
// change of size has nothing of the render asked for to show before its colour is of that size.
// True when the engine has no colour buffer, which the read that follows reports.
bool
moonRayColourIsOfSize(UsdImagingGLEngine* engine,
                      int width,
                      int height)
{
    HdRenderBuffer* const colour = engine->GetAovRenderBuffer(HdAovTokens->color);
    if (!colour) {
        return true;
    }
    colour->Resolve();

    return ((int)colour->GetWidth() == width) && ((int)colour->GetHeight() == height);
}

float
componentToFloat(HdFormat componentFormat,
                 const unsigned char* at)
{
    switch (componentFormat) {
    case HdFormatUNorm8:
        return *at / 255.f;
    case HdFormatSNorm8:
        return std::max(-1.f, *reinterpret_cast<const signed char*>(at) / 127.f);
    case HdFormatFloat16: {
        GfHalf value;
        std::memcpy(&value, at, sizeof(value));

        return float(value);
    }
    case HdFormatFloat32: {
        float value;
        std::memcpy(&value, at, sizeof(value));

        return value;
    }
    case HdFormatInt32: {
        std::int32_t value;
        std::memcpy(&value, at, sizeof(value));

        return (float)value;
    }
    default:
        return 0.f;
    }
}

// A finite value stays finite as a half: past the largest half it saturates, where a plain
// conversion gives infinity, which no later scale such as the viewer's exposure can bring back.
GfHalf
saturatedHalf(float value)
{
    const float largest = 65504.f;
    if (std::isnan(value)) {
        return GfHalf(value);
    }

    return GfHalf(std::min(std::max(value, -largest), largest));
}

void
saturatedHalvesScalar(const float* from,
                      GfHalf* to,
                      std::size_t count)
{
    for (std::size_t i = 0; i < count; ++i) {
        to[i] = saturatedHalf(from[i]);
    }
}

#if defined(__x86_64__)
// F16C rounds to nearest even as GfHalf does. It quiets a signalling NaN where GfHalf keeps it, so
// any group of eight holding a NaN goes through GfHalf.
[[gnu::target("avx,f16c")]] void
saturatedHalvesF16c(const float* from,
                    GfHalf* to,
                    std::size_t count)
{
    const __m256 largest = _mm256_set1_ps(65504.f);
    const __m256 smallest = _mm256_set1_ps(-65504.f);
    std::size_t i = 0;
    for (; i + 8 <= count; i += 8) {
        const __m256 value = _mm256_loadu_ps(from + i);
        if (_mm256_movemask_ps(_mm256_cmp_ps(value, value, _CMP_UNORD_Q)) != 0) {
            saturatedHalvesScalar(from + i, to + i, 8);
            continue;
        }
        const __m256 clamped = _mm256_max_ps(_mm256_min_ps(value, largest), smallest);
        _mm_storeu_si128(reinterpret_cast<__m128i*>(to + i), _mm256_cvtps_ph(clamped, _MM_FROUND_TO_NEAREST_INT));
    }
    saturatedHalvesScalar(from + i, to + i, count - i);
}
#endif

const TfToken kDeepAovName("deep");

// The infinities of entry's light are replaced by this before it is exposed. Storm's colour is half
// float: a highlight past the largest half has become infinite, which no exposure would bring back down.
float
infiniteLight(const EngineEntry& entry)
{
    return RenderDelegates::isStorm(entry.renderer) ? 65504.f : std::numeric_limits<float>::infinity();
}

// value times scale, in single precision as the pack shader computes it, so both give the same bits.
inline float
exposed(float value,
        float scale,
        float infinite)
{
    return (std::isinf(value) ? std::copysign(infinite, value) : value) * scale;
}

// Copies into *deep the HydraDeepBuffer the delegate's resource for AOV name holds; false, with *why
// saying which step failed, when the delegate has no such buffer, its buffer is not a deep buffer,
// or its resource is not a valid HydraDeepBuffer. *layoutVersion is set to the resource's layout
// version when it is not the one this header has, and left as it is otherwise.
bool
readDeepResource(const EngineEntry& entry,
                 const TfToken& name,
                 HydraDeepBuffer* deep,
                 std::string* why,
                 std::optional<std::uint32_t>* layoutVersion)
{
    if (std::find(entry.refusedAovs.begin(), entry.refusedAovs.end(), name) != entry.refusedAovs.end()) {
        *why = "the engine refused the AOV";

        return false;
    }
    HdRenderBuffer* buffer = entry.engine->GetAovRenderBuffer(name);
    if (!buffer) {
        *why = "no render buffer is bound for the AOV";

        return false;
    }
    buffer->Resolve();
    const VtValue resource = buffer->GetResource(false);
    // A deep buffer with no samples to hand out hands out why instead.
    if (resource.IsHolding<std::string>() && !resource.UncheckedGet<std::string>().empty()) {
        *why = resource.UncheckedGet<std::string>();

        return false;
    }
    if (!resource.IsHolding<HydraDeepBuffer>()) {
        *why = "the render buffer bound for the AOV holds no deep data (id " + buffer->GetId().GetString() + ")";

        return false;
    }
    const HydraDeepBuffer& held = resource.UncheckedGet<HydraDeepBuffer>();
    // Any other member of a buffer of another layout may lie elsewhere.
    if (held.layoutVersion != HydraDeepBuffer::kLayoutVersion) {
        *layoutVersion = held.layoutVersion;
        *why = "the deep buffer's layout version is " + std::to_string(held.layoutVersion) + ", not " + std::to_string(HydraDeepBuffer::kLayoutVersion);

        return false;
    }
    if (!held.valid()) {
        *why = "the deep buffer's resource is not a valid layout (" + std::to_string(held.width) + "x" + std::to_string(held.height) + ", " + std::to_string(held.channelNames.size()) + " channels): " + held.invalidReason();

        return false;
    }
    *deep = held;

    return true;
}

// Utility's and Cycles' deep primId.id hold Hydra prim indices and their instanceId.id instance
// indices, which mean nothing past this engine: primId.id becomes the hash of the prim's path, as the
// flat primId holds. Both are decoded with the instance index as the delegate hands it out.
bool
decodeDeepIds(const EngineEntry& entry,
              HydraDeepHost::IdEncoding encoding,
              const RenderCancel* cancel,
              HydraDeepBuffer* deep)
{
    UsdImagingGLEngine* engine = entry.engine.get();

    return HydraDeepHost::decodeIds([engine](std::int32_t prim, std::int32_t instance) {
        SdfPath path;
        if (!engine->DecodeIntersection(prim, instance, &path) || path.IsEmpty()) {
            return 0.f;
        }

        return HydraRender::hashToFloat(HydraRender::primPathHash(path.GetString()));
    },
                                    encoding, cancel ? cancel->requestedFlag() : nullptr, deep);
}

const std::uint64_t kProbeHashSeed = 14695981039346656037ULL;

std::uint64_t
probeHash(std::uint64_t hash,
          const void* words,
          std::size_t count)
{
    const unsigned char* at = static_cast<const unsigned char*>(words);
    for (std::size_t i = 0; i < count; ++i) {
        std::uint32_t word;
        std::memcpy(&word, at + i * sizeof(word), sizeof(word));
        hash = (hash ^ word) * 1099511628211ULL;
    }

    return hash;
}

double
probeMs(const MoonRayProbe& probe)
{
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - probe.began).count();
}

// Called before the image is hashed, so that the time hashing takes is not counted.
void
probeRead(UsdImagingGLEngine* engine,
          const MoonRayProbe& probe,
          MoonRayProbe::Read* read)
{
    read->done = true;
    read->arrival = realStatOf(engine->GetRenderStats(), "totalClockTime");
    read->ms = probeMs(probe);
}

// Hashes deep pixel by pixel, so that where its arrays hold a pixel does not count.
void
probeDeep(const HydraDeepBuffer& deep,
          MoonRayProbe* probe)
{
    const int zIndex = deep.channelIndex("Z");
    const int zBackIndex = deep.channelIndex("ZBack");
    std::uint64_t hash = kProbeHashSeed;
    std::uint64_t hashNoZ = kProbeHashSeed;
    for (std::uint32_t y = 0; y < deep.height; ++y) {
        for (std::uint32_t x = 0; x < deep.width; ++x) {
            const std::uint32_t count = deep.sampleCount(x, y);
            hash = probeHash(hash, &count, 1);
            hashNoZ = probeHash(hashNoZ, &count, 1);
            probe->deepSamples += count;
            for (std::size_t c = 0; c < deep.channelNames.size(); ++c) {
                const float* values = deep.channel((int)c, x, y);
                hash = probeHash(hash, values, count);
                if (((int)c != zIndex) && ((int)c != zBackIndex)) {
                    hashNoZ = probeHash(hashNoZ, values, count);
                }
            }
        }
    }
    probe->deep.hash = hash;
    probe->deepHashNoZ = hashNoZ;
}

const double kProbeFlatDifference = 0.01;

void
probeDeepAgainstFlat(const HydraDeepBuffer& deep,
                     const std::vector<float>& rgba,
                     MoonRayProbe* probe)
{
    const int alpha = deep.channelIndex("A");
    if ((alpha < 0) || !deep.valid() || (rgba.size() != (std::size_t)deep.width * (std::size_t)deep.height * 4)) {
        return;
    }
    const int channels[4] = { deep.channelIndex("R"), deep.channelIndex("G"), deep.channelIndex("B"), alpha };
    probe->flatWorst = 0.;
    for (std::uint32_t y = 0; y < deep.height; ++y) {
        for (std::uint32_t x = 0; x < deep.width; ++x) {
            const std::uint32_t count = deep.sampleCount(x, y);
            const float* alphas = deep.channel(alpha, x, y);
            const float* flat = &rgba[((std::size_t)y * deep.width + x) * 4];
            double worst = 0.;
            for (int c = 0; c < 4; ++c) {
                if (channels[c] < 0) {
                    continue;
                }
                const float* values = deep.channel(channels[c], x, y);
                double sum = 0.;
                double remaining = 1.;
                for (std::uint32_t s = 0; s < count; ++s) {
                    sum += remaining * values[s];
                    remaining *= 1. - alphas[s];
                }
                worst = std::max(worst, std::abs(sum - flat[c]));
            }
            probe->flatPast += (worst > kProbeFlatDifference) ? 1 : 0;
            if (worst > probe->flatWorst) {
                probe->flatWorst = worst;
                probe->flatWorstX = x;
                probe->flatWorstY = y;
            }
        }
    }
}

std::string
probeReadText(const MoonRayProbe::Read& read)
{
    if (!read.done) {
        return "unread";
    }
    char text[96];
    std::snprintf(text, sizeof(text), "arrival %.3f s at %.1f ms hash %016llx", read.arrival, read.ms, (unsigned long long)read.hash);

    return text;
}

void
printMoonRayProbe(EngineEntry& entry)
{
    MoonRayProbe& probe = entry.moonRayProbe;
    if (!probe.pending) {
        return;
    }
    probe.pending = false;
    const TfToken key(MoonRaySettings::samplesKey());
    const std::map<std::string, VtValue>::const_iterator made = entry.settings.find(key.GetString());
    const int madeWith = (made != entry.settings.end()) ? intOf(made->second, -1) : -1;
    const int inEngine = intOf(entry.engine->GetRendererSetting(key), -1);
    char flat[96] = "deep against flat unread";
    if (probe.flatWorst >= 0.) {
        std::snprintf(flat, sizeof(flat), "deep against flat worst %.6f at %u,%u past %.2f %d", probe.flatWorst, probe.flatWorstX, probe.flatWorstY, kProbeFlatDifference, probe.flatPast);
    }
    const int hardware = (int)std::thread::hardware_concurrency();
    const int threads = std::max(0, hardware - MoonRayAovs::reservedCores(entry.threads, hardware));
    std::fprintf(stderr, "[  PROBE   ] moonray render: engine build %llu fresh %d, pixel samples %d engine has %d, passes %d samples %d, percentDone %.3f arrival %.3f s, converged %d at %.1f ms, beauty %s, deep %s samples %llu, hash without z %016llx, %s, requested execution mode %s, threads %d\n",
                 (unsigned long long)entry.engineBuild, (int)entry.trace.freshEngine, madeWith, inEngine, entry.trace.passes, entry.trace.samples, probe.percentDone, probe.arrival,
                 (int)entry.trace.converged, probe.loopEndMs, probeReadText(probe.beauty).c_str(), probeReadText(probe.deep).c_str(), (unsigned long long)probe.deepSamples,
                 (unsigned long long)probe.deepHashNoZ, flat, TfStringify(entry.engine->GetRendererSetting(TfToken("executionMode"))).c_str(), threads);
}

// The request's AOVs of entry's last render, the pixels of those in aovPixels (of all when it is
// null), Cycles' flat deep pixels when deepFlat is set, and the metadata its delegate's stats hold
// for them; false when cancel is set before they are all read. probe, null for none, gets what a
// MoonRay deep read held and how it compares with result->rgba.
bool
readAovs(const EngineEntry& entry,
         const RenderCancel* cancel,
         const std::set<TfToken>* aovPixels,
         bool deepFlat,
         MoonRayProbe* probe,
         HydraRender::Result* result)
{
    const int kRowsPerCancelCheck = 64;
    const std::size_t pixels = (std::size_t)entry.width * (std::size_t)entry.height;

    result->aovs.clear();
    result->rejectedAovs.clear();
    result->aovMetadata.clear();
    result->deep = HydraDeepBuffer();
    result->deepFailure.clear();
    result->deepLayoutVersion.reset();
    result->deepFlat.clear();
    for (const HydraRender::Aov& aov : entry.aovs) {
        if ((aov.name == kDeepAovName) || (aov.name == CyclesAovs::deepAov())) {
            if (!readDeepResource(entry, aov.name, &result->deep, &result->deepFailure, &result->deepLayoutVersion)) {
                result->rejectedAovs.push_back(aov.name);
                continue;
            }
            if (MoonRayAovs::isMoonRay(entry.renderer)) {
                if (probe) {
                    probeRead(entry.engine.get(), *probe, &probe->deep);
                    probeDeep(result->deep, probe);
                }
                if (!HydraDeepHost::tidyAndCompact(entry.deepCompaction, cancel ? cancel->requestedFlag() : nullptr, &result->deep)) {
                    return false;
                }
                if (probe) {
                    probeDeepAgainstFlat(result->deep, result->rgba, probe);
                }
                continue;
            }
            if (!CyclesAovs::isCycles(entry.renderer)) {
                if (!decodeDeepIds(entry, HydraDeepHost::IdEncoding::eInt32Bits, cancel, &result->deep)) {
                    return false;
                }
                continue;
            }
            if (deepFlat && (!aovPixels || aovPixels->count(aov.name))) {
                std::string mapError;
                MappedAov mapped(entry, aov.name, &mapError);
                if (mapped.valid() && (HdGetComponentCount(mapped.format()) == 4)) {
                    const HdFormat componentFormat = HdGetComponentFormat(mapped.format());
                    const std::size_t componentSize = HdDataSizeOfFormat(componentFormat);
                    result->deepFlat.resize(pixels * 4);
                    for (std::size_t i = 0; i < pixels; ++i) {
                        const unsigned char* at = mapped.pixel(i);
                        for (std::size_t c = 0; c < 4; ++c) {
                            result->deepFlat[i * 4 + c] = componentToFloat(componentFormat, at + c * componentSize);
                        }
                    }
                }
            }
            if (!HydraDeepHost::tidyAndCompact(entry.deepCompaction, cancel ? cancel->requestedFlag() : nullptr, &result->deep)) {
                return false;
            }
            if (!decodeDeepIds(entry, HydraDeepHost::IdEncoding::eValue, cancel, &result->deep)) {
                return false;
            }
            continue;
        }
        if (std::find(entry.refusedAovs.begin(), entry.refusedAovs.end(), aov.name) != entry.refusedAovs.end()) {
            result->rejectedAovs.push_back(aov.name);
            continue;
        }
        std::string mapError;
        MappedAov mapped(entry, aov.name, &mapError);
        if (!mapped.valid()) {
            result->rejectedAovs.push_back(aov.name);
            continue;
        }
        const HdFormat componentFormat = HdGetComponentFormat(mapped.format());
        const std::size_t components = HdGetComponentCount(mapped.format());
        const std::size_t componentSize = HdDataSizeOfFormat(componentFormat);
        HydraRender::AovPlane plane;
        plane.name = aov.name;
        plane.channels = (int)components;
        AovLayers::rememberFormatChannels(entry.renderer, aov.name.GetString(), plane.channels);
        if (aovPixels && !aovPixels->count(aov.name)) {
            result->aovs.push_back(std::move(plane));
            continue;
        }
        const bool expose = (entry.exposureScale != 1.f) && AovLayers::isLight(aov.name.GetString());
        const float infinite = infiniteLight(entry);
        plane.pixels.resize(pixels * components);
        for (int y = 0; y < entry.height; ++y) {
            if (cancel && ((y % kRowsPerCancelCheck) == 0) && cancel->requested()) {
                return false;
            }
            const std::size_t rowStart = (std::size_t)y * (std::size_t)entry.width;
            for (std::size_t i = rowStart; i < rowStart + (std::size_t)entry.width; ++i) {
                const unsigned char* at = mapped.pixel(i);
                for (std::size_t c = 0; c < components; ++c) {
                    const float value = componentToFloat(componentFormat, at + c * componentSize);
                    plane.pixels[i * components + c] = (expose && (c < 3)) ? exposed(value, entry.exposureScale, infinite) : value;
                }
            }
        }
        result->aovs.push_back(std::move(plane));
    }
    if (entry.aovs.empty() && entry.builtInAovs.empty()) {
        return true;
    }
    VtDictionary stats = entry.engine->GetRenderStats();
    for (const std::pair<const std::string, VtValue>& stat : testStats(entry.renderer)) {
        stats[stat.first] = stat.second;
    }
    static const std::string prefix = "aovMetadata:";
    for (const std::pair<const std::string, VtValue>& stat : stats) {
        if ((stat.first.compare(0, prefix.size(), prefix) == 0) && (stat.first.size() > prefix.size()) && stat.second.IsHolding<VtDictionary>()) {
            result->aovMetadata[TfToken(stat.first.substr(prefix.size()))] = stat.second.UncheckedGet<VtDictionary>();
        }
    }

    return true;
}

std::int32_t
readInt(const unsigned char* at)
{
    std::int32_t value;
    std::memcpy(&value, at, sizeof(value));

    return value;
}

/**
 * Makes entry's engine again for request, with renderer under settings, its stage kept. False
 * with *error set if it could not be made; entry may then have been erased. On Storm's thread,
 * inside the engine lifecycle section, which the StormGLSection comes after.
 **/
bool
RenderThread::makeEngine(EngineEntry& entry,
                         const HydraRender::Request& request,
                         const std::string& renderer,
                         const RendererSettings& settings,
                         RenderCancel* cancel,
                         std::string* error)
{
    const bool cycles = CyclesAovs::isCycles(renderer);
    entry.engine.reset();
    entry.paused = false;
    entry.partialImageCount = -1;
    entry.timeLimitRaise = 0.;
    entry.rendered = false;
    entry.stopped = false;
    entry.throughCamera = false;
    // Named even for Storm: with no id the engine takes USD's default delegate, the first by
    // plugInfo priority that loads, which need not be Storm.
    UsdImagingGLEngine::Parameters parameters;
    parameters.rendererPluginId = TfToken(renderer);
    if (_gl) {
        parameters.driver.name = HgiTokens->renderDriver;
        parameters.driver.driver = VtValue(_hgi.get());
    } else {
        // No Hgi is made without the GPU: the delegate's AOVs are host buffers, and nothing
        // touches GL.
        parameters.gpuEnabled = false;
    }
    // A reaped engine ends inside the engine lifecycle section, which any engine would wait for, uncancellable, as it
    // is made: the wait is here instead, where a cancel ends it. Only one path tracer's buffers then live at once, and
    // the reaped engine's Cycles session is closed before this one opens. Storm's thread holds the section by now and
    // has waited before entering it.
    const std::chrono::steady_clock::time_point reaperStart = std::chrono::steady_clock::now();
    const bool reaperWaited = waitForReaper(cancel, entry.rendererName, error);
    gStartupReaperSeconds.store(secondsSince(reaperStart), std::memory_order_relaxed);
    if (cancel && cancel->requested()) {
        gStartupCancelBits.fetch_or(1, std::memory_order_relaxed);
    }
    if (!reaperWaited) {
        return false;
    }
    int threads = 0;
    if (cycles && !openCyclesSession(cancel, &threads, error)) {
        return false;
    }
    std::string startError;
    {
        TfErrorMark mark;
        std::vector<std::string> mtlxIds;
        const std::chrono::steady_clock::time_point engineStart = std::chrono::steady_clock::now();
        entry.engine = newEngine(parameters, cycles, threads, cycles && CyclesAovs::subdivides(settings), _gl && RenderDelegates::isStorm(renderer), StormLightUnitsFilter::matchLightLevels(settings), false, nullptr, request.mtlxColour, &mtlxIds);
        gStartupEngineSeconds.store(secondsSince(engineStart), std::memory_order_relaxed);
        if (cancel && cancel->requested()) {
            gStartupCancelBits.fetch_or(2, std::memory_order_relaxed);
        }
        entry.engineBuild = ++gEngineBuilds;
        entry.mtlxDiagnostics = attachMtlxDiagnostics(mtlxIds);
        entry.mtlxInstanceIds.swap(mtlxIds);
        entry.mtlxKey = mtlxColourKey(request.mtlxColour);
        entry.mtlxRead = false;
        // The engine reports a delegate it could not start as coding errors and renders nothing.
        if (entry.engine->GetCurrentRendererId() != TfToken(renderer)) {
            for (TfErrorMark::Iterator it = mark.GetBegin(); it != mark.GetEnd(); ++it) {
                startError += (startError.empty() ? ": " : "; ") + it->GetCommentary();
            }
            mark.Clear();
            startError = "The renderer " + entry.rendererName + " could not be started" + startError + ".";
        }
    }
    if (!startError.empty()) {
        *error = startError;
        _engines.erase(request.owner);
        _engineCount = _engines.size();

        return false;
    }
    if (_gl) {
        applyStormPtexBudget(_hgi.get());
    }
    entry.engine->SetEnablePresentation(false);
    // Before the prim's settings, which override them.
    for (const std::pair<const std::string, VtValue>& setting : RenderSettingsKnobs::engineDefaults(renderer)) {
        entry.engine->SetRendererSetting(TfToken(setting.first), setting.second);
    }
    for (RendererSettings::const_iterator it = settings.begin(); it != settings.end(); ++it) {
        entry.engine->SetRendererSetting(TfToken(it->first), it->second);
    }
    // Last: a prim's settings must not override these.
    if (CyclesAovs::isCycles(renderer)) {
        CyclesAovs::configureEngine(entry.engine.get());
    } else if (MoonRayAovs::isMoonRay(renderer)) {
        MoonRayAovs::configureEngine(entry.engine.get(), request.threads);
    }
    entry.threads = request.threads;
    entry.settings = settings;
    TfTokenVector aovs = { HdAovTokens->color, HdAovTokens->depth, HdAovTokens->primId, HdAovTokens->instanceId };
    entry.depthAov = HdAovTokens->depth;
    entry.normal = false;
    entry.normalInCameraSpace = false;
    if (MoonRayAovs::isMoonRay(renderer)) {
        aovs = MoonRayAovs::aovs();
        entry.depthAov = MoonRayAovs::depthAov();
        entry.normal = true;
        entry.normalInCameraSpace = true;
    } else if (!_gl) {
        const TfTokenVector offered = entry.engine->GetRendererAovs();
        entry.normal = std::find(offered.begin(), offered.end(), HdAovTokens->normal) != offered.end();
        if (entry.normal) {
            aovs.push_back(HdAovTokens->normal);
        }
    }
    entry.aovs = request.aovs;
    entry.builtInAovs = request.builtInAovs;
    entry.refusedAovs.clear();
    TfTokenVector extras;
    for (const HydraRender::Aov& aov : request.aovs) {
        // Cycles' elementId buffer holds no ids, only instanceId's again.
        if (CyclesAovs::isCycles(renderer) && (aov.name == HdAovTokens->elementId)) {
            entry.refusedAovs.push_back(aov.name);
        } else if (std::find(aovs.begin(), aovs.end(), aov.name) == aovs.end()) {
            extras.push_back(aov.name);
        }
    }
    TfTokenVector all = aovs;
    all.insert(all.end(), extras.begin(), extras.end());
    if (!extras.empty() && !entry.engine->SetRendererAovs(all)) {
        entry.refusedAovs.insert(entry.refusedAovs.end(), extras.begin(), extras.end());
        extras.clear();
    }
    if (extras.empty() && !entry.engine->SetRendererAovs(aovs)) {
        std::string names;
        for (std::size_t i = 0; i < aovs.size(); ++i) {
            if (i > 0) {
                names += (i + 1 == aovs.size()) ? " and " : ", ";
            }
            names += aovs[i].GetString();
        }
        *error = _gl ? "Storm on " + contextDescription() + " offers no " + names + " AOVs."
                     : entry.rendererName + " offers no " + names + " AOVs.";
        _engines.erase(request.owner);
        _engineCount = _engines.size();

        return false;
    }
    // A request's AOV can be one the engine renders anyway (instanceId), whose settings it takes too.
    const TfTokenVector& rendered = extras.empty() ? aovs : all;
    for (const std::vector<HydraRender::Aov>* list : { &request.aovs, &request.builtInAovs }) {
        for (const HydraRender::Aov& aov : *list) {
            if (!aov.settings.empty() && (std::find(rendered.begin(), rendered.end(), aov.name) != rendered.end())) {
                (void)EngineAovSettings::set(entry.engine.get(), aov.name, aov.settings);
            }
        }
    }
    entry.headlight = request.headlight;
    if (entry.headlight) {
        setHeadlight(entry.engine.get());
    }
    entry.timeCodesPerSecond = entry.stage->getStage()->GetTimeCodesPerSecond();
    entry.fieldFailuresReported = 0;

    return true;
}

EngineEntry*
RenderThread::renderEngine(const HydraRender::Request& request,
                           RenderCancel* cancel,
                           std::string* error)
{
    if (cancel && cancel->requested()) {
        *error = "The render was cancelled.";

        return nullptr;
    }
    if (_gl && !ensureContext(error)) {
        return nullptr;
    }
    const int width = request.width;
    const int height = request.height;
    const CameraUtilFraming framing = HydraRender::framing(request);
    const std::string renderer = request.renderer.empty() ? std::string(kRenderDelegateStormId) : request.renderer;

    std::optional<OwnedRenderProcesses> ownedProcesses;
    if (MoonRayAovs::isMoonRay(renderer)) {
        ownedProcesses.emplace(this, request.owner);
    }
    EngineEntry& entry = _engines[request.owner];
    _engineCount = _engines.size();
    // A frame that has shown no count yet is still starting, whichever request takes it further.
    const auto startingUnlessCounted = [&entry](const std::string& kept) {
        return (kept.empty() && (entry.partialSamples <= 0)) ? std::string(HydraRender::kLiveStatusStarting) : kept;
    };
    // Shown through the reaper's wait and the engine's making, before the delegate says anything. A kept engine's
    // unfinished frame keeps its last status; its finished frame shows none, as a request answered from its buffers
    // runs no pass, and a status shown for it would outlast it in the 2D viewer.
    const bool frameFinished = entry.rendered && !entry.partial;
    LiveStatusScope live(request.owner, !entry.engine ? std::string(HydraRender::kLiveStatusStarting) : (frameFinished ? std::string() : startingUnlessCounted(entry.trace.status)));
    const bool rendererChanged = (entry.renderer != renderer);
    if (rendererChanged) {
        RenderDelegates::Delegate delegate;
        entry.renderer = renderer;
        entry.rendererName = RenderDelegates::find(renderer, &delegate) ? delegate.displayName : renderer;
    }
    if (!entry.stage) {
        entry.stage.reset(new SceneStage);
        if (!entry.stage->isValid()) {
            _engines.erase(request.owner);
            _engineCount = _engines.size();
            *error = "USD could not open a stage to render.";

            return nullptr;
        }
    }
    const bool edited = entry.stage->sync(request.scene);
    if (edited || rendererChanged) {
        entry.supportWarning.clear();
        entry.supportChecked = false;
        entry.volumesFound = false;
    }
    RendererSettings settings = request.settings;
    for (const std::pair<const std::string, VtValue>& setting : rendererSettings(renderer)) {
        settings[setting.first] = setting.second;
    }
    if (MoonRayAovs::isMoonRay(renderer)) {
        entry.deepCompaction = MoonRayAovs::deepCompaction(settings);
    } else if (CyclesAovs::isCycles(renderer)) {
        entry.deepCompaction = CyclesAovs::deepCompaction(settings);
    }
    HydraDeepHost::eraseHostSettings(&settings);
    // The shutter decides which motion samples the delegate syncs, so a new one makes the engine
    // again, as its settings do; the camera's motion is only traced, so it is set on each render.
    if (renderer == kRenderDelegateUtilityId) {
        settings[kRenderDelegateUtilityShutterSetting] = VtValue(HydraRender::shutterInterval(request));
    }
    const bool cycles = CyclesAovs::isCycles(renderer);
    if (cycles) {
        followCyclesThreads(request.threads, request.owner);
    }
    // A headlight once set cannot be taken back, so the engine is made again when the request
    // drops it; and some settings, such as Cycles' integrator's, restart a render only when they
    // change, so an engine is made again under new ones too, as a MoonRay engine is under a new
    // thread budget.
    const bool budgetChanged = MoonRayAovs::isMoonRay(renderer) && (request.threads != entry.threads);
    gStartupReaperSeconds.store(-1., std::memory_order_relaxed);
    gStartupEngineSeconds.store(-1., std::memory_order_relaxed);
    gStartupFirstPassSeconds.store(-1., std::memory_order_relaxed);
    gStartupCancelBits.store(0, std::memory_order_relaxed);
    bool freshEngine = false;
    const bool settingsChanged = settings != entry.settings;
    const bool settingsInPlace = settingsChanged && entry.engine && (renderer == kRenderDelegateUtilityId) && onlyUtilityFrameSettingsDiffer(settings, entry.settings);
    const bool aovsChanged = (request.aovs != entry.aovs) || (request.builtInAovs != entry.builtInAovs);
    const bool rateChanged = entry.engine && cyclesRateMoved(renderer, entry.timeCodesPerSecond, entry.stage->getStage());
    const bool engineChanges = !entry.engine || rendererChanged || (request.headlight != entry.headlight) || (settingsChanged && !settingsInPlace) || budgetChanged || aovsChanged || rateChanged;
    if (engineChanges && entry.engine) {
        HydraRender::LiveStatus status;
        status.status = HydraRender::kLiveStatusStarting;
        live.publish(status);
    }
    // A Storm engine is made and goes inside the StormGLSection, which comes after the lifecycle
    // section: see EngineLifecycle.h. The reaper's teardowns hold that section too, so the wait for
    // them comes first, where a cancel ends it.
    if (_gl && engineChanges && !waitForReaper(cancel, entry.rendererName, error)) {
        return nullptr;
    }
    std::optional<EngineLifecycle::Section> lifecycle;
    if (_gl && engineChanges) {
        lifecycle.emplace();
    }
    std::optional<StormGLSection> section;
    enterGLSection(&section);
    // A Storm engine goes inside the section: its HgiGL garbage is shared with the main thread's.
    if (rendererChanged && entry.engine) {
        entry.engine.reset();
        entry.paused = false;
        entry.rendered = false;
    }
    const UsdStageRefPtr& stage = entry.stage->getStage();
    if (!request.camera.IsEmpty() && !HydraRender::renderableCamera(stage, request.camera, error)) {
        return nullptr;
    }
    if (engineChanges) {
        const bool made = makeEngine(entry, request, renderer, settings, cancel, error);
        lifecycle.reset();
        if (!made) {
            return nullptr;
        }
        freshEngine = true;
    } else if (settingsInPlace) {
        applyChangedSettings(entry.engine.get(), entry.settings, settings, RendererSettings());
        entry.settings = settings;
        // What the buffers hold was drawn under the old settings.
        entry.rendered = false;
    }
    // Retranslating only the MaterialX materials costs the delegate far less than a new engine,
    // which would sync the whole stage again.
    bool recoloured = false;
    const std::string colourKey = mtlxColourKey(request.mtlxColour);
    if (colourKey != entry.mtlxKey) {
        recolourMtlx(entry.mtlxInstanceIds, request.mtlxColour);
        entry.mtlxKey = colourKey;
        recoloured = !entry.mtlxInstanceIds.empty();
    }
    retimeMtlx(entry.mtlxInstanceIds, mtlxFrameOf(request.time));
    UsdImagingGLEngine* engine = entry.engine.get();
    const GfMatrix4d view = request.frustum.ComputeViewMatrix();
    const GfMatrix4d projection = request.frustum.ComputeProjectionMatrix();
    HydraRender::EngineCamera engineCamera;
    engineCamera.camera = request.camera;
    engineCamera.fit = request.fit;
    engineCamera.pixelAspect = request.pixelAspect;
    engineCamera.frustum = request.frustum;
    engineCamera.width = width;
    engineCamera.height = height;
    engineCamera.framing = framing;
    // Two cameras with one frustum can differ in what else the delegate reads of them, such as
    // their shutter.
    const bool cameraMoved = (entry.camera != request.camera) || (entry.fit != request.fit) || (entry.pixelAspect != request.pixelAspect);
    const U64 writeCount = SceneWriteBarrier::getWriteCount();
    entry.lastUse = ++_useSerial;
    if (entry.exposureScale != (float)request.exposureScale) {
        entry.exposureScale = (float)request.exposureScale;
        entry.cpuResult.rgba.clear();
        entry.cpuPlanes &= ~(1u << HydraRender::ePlaneColor);
    }
    const bool sameRender = entry.rendered && !edited && !recoloured && (entry.writeCount == writeCount) && (entry.time == request.time) && (entry.view == view) && (entry.projection == projection) && (entry.width == width) && (entry.height == height) && (entry.framing == framing) && !cameraMoved && (entry.showRender == request.showRender) && (entry.showProxy == request.showProxy) && (entry.showGuides == request.showGuides) && (entry.cameraMotion == request.cameraMotion) && (entry.subSamples == request.subSamples);
    // The windows of one request all copy the same pass of a frame still refining, as does a request that holds it.
    if (sameRender && !entry.unshown && (!entry.partial || (request.refine && (request.hold || ((request.sequence != 0) && (request.sequence == entry.partialSequence)))))) {
        // Held, the delegate would go on drawing the frame on its own threads, changing the pixels copied from it.
        if (entry.partial && request.hold) {
            pauseEngine(entry);
        }

        return &entry;
    }
    resumeEngine(entry);
    // A frame left refining is still drawing in the delegate: the passes below take it further, never from the start.
    const bool continuing = sameRender && entry.partial;
    if (!continuing) {
        restoreTimeLimit(entry);
    }
    if (!entry.volumesFound) {
        std::vector<SdfPath> volumes = DelegateSupport::volumePrims(stage, cancel ? cancel->requestedFlag() : nullptr);
        if (cancel && cancel->requested()) {
            *error = "The " + entry.rendererName + " render was cancelled.";
            // The stage may have been edited since that render.
            entry.rendered = false;
            entry.partial = false;

            return nullptr;
        }
        entry.volumes.swap(volumes);
        entry.volumesFound = true;
        entry.volumeChecked = false;
    }
    const auto timeVarying = [&]() {
        const U64 edits = entry.stage->getEditCount();
        if (!entry.timeVaryingKnown || (entry.timeVaryingEdits != edits) || (entry.timeVaryingWrites != writeCount)) {
            entry.timeVarying = mayVaryInTime(stage);
            entry.timeVaryingKnown = true;
            entry.timeVaryingEdits = edits;
            entry.timeVaryingWrites = writeCount;
        }

        return entry.timeVarying;
    };
    // Cycles shows a restart in its progress only once a change reaches it: a request changing
    // nothing it sees would wait out kRestartUnseen for one, then make the engine again.
    bool watchRestart = false;
    if (!freshEngine && RestartWatch::watches(renderer)) {
        watchRestart = !entry.rendered || edited || recoloured || (entry.writeCount != writeCount) || (entry.view != view) || (entry.projection != projection) || (entry.width != width) || (entry.height != height) || (entry.framing != framing) || cameraMoved;
        if (!watchRestart && (entry.time != request.time)) {
            watchRestart = timeVarying();
        }
    }
    entry.rendered = false;
    entry.accumulated = false;
    // Set ahead of the rest of the render's description: accumulate() reads the AOVs at this size.
    entry.width = width;
    entry.height = height;
    entry.idsDecoded = false;
    entry.primId.clear();
    entry.primPaths.clear();
    // What a later request compares to tell whether it asks for the same render.
    const auto noteRenderKeys = [&]() {
        entry.writeCount = writeCount;
        entry.time = request.time;
        entry.view = view;
        entry.projection = projection;
        entry.width = width;
        entry.height = height;
        entry.framing = framing;
        entry.camera = request.camera;
        entry.fit = request.fit;
        entry.pixelAspect = request.pixelAspect;
        entry.showRender = request.showRender;
        entry.showProxy = request.showProxy;
        entry.showGuides = request.showGuides;
        entry.cameraMotion = request.cameraMotion;
        entry.subSamples = request.subSamples;
    };

    if (_gl) {
        bindFramebuffer(width, height);
    }
    HydraRender::setEngineCamera(engine, engineCamera, &entry.throughCamera);
    if (renderer == kRenderDelegateUtilityId) {
        VtDoubleArray times;
        VtMatrix4dArray views;
        VtMatrix4dArray projections;
        for (const std::pair<double, GfFrustum>& sample : request.cameraMotion) {
            times.push_back(sample.first);
            views.push_back(sample.second.ComputeViewMatrix());
            projections.push_back(sample.second.ComputeProjectionMatrix());
        }
        engine->SetRendererSetting(TfToken(kRenderDelegateUtilityCameraTimesSetting), VtValue(times));
        engine->SetRendererSetting(TfToken(kRenderDelegateUtilityCameraViewsSetting), VtValue(views));
        engine->SetRendererSetting(TfToken(kRenderDelegateUtilityCameraProjectionsSetting), VtValue(projections));
        engine->SetRendererSetting(TfToken(kRenderDelegateUtilityInteractiveSetting), VtValue(request.interactive));
        // Read as the frame starts, so the frame a continuing request takes further keeps the value it began with.
        if (!continuing) {
            engine->SetRendererSetting(TfToken(kRenderDelegateUtilityProgressiveSetting), VtValue(request.refine && request.interactive));
        }
    }

    UsdImagingGLRenderParams params;
    params.frame = request.time;
    params.drawMode = UsdImagingGLDrawMode::DRAW_SHADED_SMOOTH;
    params.enableLighting = true;
    params.enableSceneLights = true;
    params.enableSceneMaterials = true;
    params.clearColor = GfVec4f(0.f, 0.f, 0.f, 0.f);
    // The colour AOV is read as Storm shades it, in the scene's linear space.
    params.colorCorrectionMode = HdxColorCorrectionTokens->disabled;
    params.highlight = false;
    HydraRender::setPurposes(engine, renderer, request.showRender, request.showProxy, request.showGuides, &params);
    std::string renderFailure;
    // Reading the fields' files initialises OpenVDB for the whole process, so it waits until the
    // delegate has read them: one that does not initialise the library itself then fails its own
    // first read instead of passing on Natron's. False when cancelled.
    const auto checkVolumes = [&]() {
        const bool storm = RenderDelegates::isStorm(renderer);
        const double limit = storm ? stormFieldMemoryLimit(entry.settings, renderer) : 0.;
        if (!entry.volumeChecked || (entry.volumeLimit != limit) || (entry.volumeWrites != writeCount) || ((entry.volumeTime != request.time) && !entry.volumes.empty() && timeVarying())) {
            const DelegateSupport::VolumeLimits limits = MoonRayAovs::isMoonRay(renderer) ? DelegateSupport::VolumeLimits::moonRay() : DelegateSupport::VolumeLimits();
            std::string warning = DelegateSupport::volumeWarningText(stage, entry.volumes, request.time, limits, entry.rendererName, cancel ? cancel->requestedFlag() : nullptr);
            if (cancel && cancel->requested()) {
                return false;
            }
            if (storm) {
                const std::string downsampled = DelegateSupport::downsampleText(stage, entry.volumes, request.time, limit, entry.rendererName, cancel ? cancel->requestedFlag() : nullptr);
                if (cancel && cancel->requested()) {
                    return false;
                }
                if (!downsampled.empty()) {
                    warning += (warning.empty() ? "" : "\n") + downsampled;
                }
            }
            entry.volumeWarning.swap(warning);
            entry.volumeLimit = limit;
            entry.volumeTime = request.time;
            entry.volumeWrites = writeCount;
            entry.volumeChecked = true;
        }
        entry.warning = entry.volumeWarning;

        return true;
    };
    entry.warning.clear();
    entry.info.clear();
    entry.errors.clear();
    entry.device.clear();
    // A MoonRay engine kept from an earlier request still has that session's render process, busy with its frame,
    // and Render Prep included: holding a new frame back pauses that process too, and shows the status it last had.
    const bool sessionKept = !freshEngine && MoonRayAovs::isMoonRay(renderer);
    const std::string continuedStatus = (continuing || sessionKept) ? entry.trace.status : std::string();
    entry.trace = HydraRender::RenderTrace();
    // A held request cancelled before its first pass must leave the status for the one that holds it next.
    entry.trace.status = continuedStatus;
    entry.trace.freshEngine = freshEngine;
    // A pass whose stats carry no annotation yet must not blank the status shown before it.
    std::string shownStatus = continuing ? startingUnlessCounted(continuedStatus) : (continuedStatus.empty() ? std::string(HydraRender::kLiveStatusStarting) : continuedStatus);
    {
        HydraRender::LiveStatus status;
        status.status = shownStatus;
        live.publish(status);
    }
    entry.moonRayProbe = MoonRayProbe();
    if (utilityProfile::probeEnabled() && MoonRayAovs::isMoonRay(renderer)) {
        entry.moonRayProbe.pending = true;
        entry.moonRayProbe.began = std::chrono::steady_clock::now();
    }
    entry.samples = -1;
    entry.targetSamples = -1;
    entry.engineLost = false;
    if (_gl) {
        const std::vector<HydraRender::SubSample>& subSamples = request.subSamples;
        std::string accumulateFailure;
        if (subSamples.empty()) {
            entry.accumulation.reset();
        } else if (!accumulateAvailable(&accumulateFailure)) {
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            *error = accumulateFailure;

            return nullptr;
        }
        const std::size_t subSampleCount = std::max<std::size_t>(subSamples.size(), 1);
        std::optional<ProgressWatch::Armed> watched;
        watched.emplace(_watch, renderer, entry.rendererName, cancel, request.interactive, request.memoryWarning);
        for (std::size_t s = 0; s < subSampleCount; ++s) {
            if (cancel && cancel->requested()) {
                break;
            }
            if (!subSamples.empty()) {
                // Out of the section between passes, so that the main thread's scene views draw
                // while a frame of many passes renders.
                if (s > 0) {
                    section.reset();
                    enterGLSection(&section);
                }
                const HydraRender::SubSample& sub = subSamples[s];
                HydraRender::EngineCamera passCamera = engineCamera;
                if (request.camera.IsEmpty()) {
                    passCamera.frustum = sub.frustum;
                }
                passCamera.framing = jitteredFraming(framing, sub.jitter);
                HydraRender::setEngineCamera(engine, passCamera, &entry.throughCamera);
                params.frame = sub.time;
            }
            for (int pass = 0; pass < kMaxRenderPasses; ++pass) {
                if (cancel && cancel->requested()) {
                    break;
                }
                if (!renderGuarded(engine, stage->GetPseudoRoot(), params, &renderFailure, [cancel]() { return cancel && cancel->requested(); }, "storm")) {
                    break;
                }
                // Storm draws each pass whole before it returns: a pass is progress.
                if (_watch) {
                    _watch->progressed();
                }
                if (engine->IsConverged()) {
                    break;
                }
            }
            if (!renderFailure.empty() || (cancel && cancel->requested())) {
                break;
            }
            {
                HydraRender::LiveStatus status;
                status.memoryBytes = rendererMemoryOf(renderer, engine->GetRenderStats());
                live.publish(status);
            }
            if (!subSamples.empty() && !accumulate(entry, s == 0, (float)(1. / (double)subSampleCount), &accumulateFailure)) {
                break;
            }
            if (!subSamples.empty()) {
                std::function<void(std::size_t)> hook;
                {
                    const std::lock_guard<std::mutex> l(gStormSubSampleHookMutex);
                    hook = gStormSubSampleHook;
                }
                if (hook) {
                    hook(s);
                }
            }
        }
        watched.reset();
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        if (renderFailure.empty() && !accumulateFailure.empty()) {
            *error = accumulateFailure;

            return nullptr;
        }
        if (renderFailure.empty() && cancel && cancel->requested()) {
            *error = "The " + entry.rendererName + " render was cancelled.";
            // Unlike the path tracers' engines, Storm's runs nothing between passes and takes no
            // live texture through shared memory, so the next render goes on with it.
            return nullptr;
        }
        if (!checkVolumes()) {
            *error = "The " + entry.rendererName + " render was cancelled.";

            return nullptr;
        }
    } else {
        // A path tracer renders on threads of its own and converges when it is done; each Render()
        // syncs the stage's changes into it. MoonRay's log is taken off the console for the
        // render, after the engine, whose making loads the libraries that print it.
        std::unique_ptr<MoonRayAovs::LogCapture> log;
        if (MoonRayAovs::isMoonRay(renderer)) {
            log.reset(new MoonRayAovs::LogCapture);
        }
        std::chrono::steady_clock::time_point restarted = std::chrono::steady_clock::now();
        const std::chrono::steady_clock::time_point traceBegan = restarted;
        if (entry.stopped) {
            engine->RestartRenderer();
            entry.stopped = false;
        }
        RestartWatch restartWatch;
        const bool watchFresh = freshEngine && RestartWatch::watches(renderer);
        if (watchFresh) {
            restartWatch.restartFresh();
        } else {
            restartWatch.restart(!watchRestart);
        }
        entry.trace.watched = watchFresh || watchRestart;
        if (watchRestart) {
            VtDictionary stats = engine->GetRenderStats();
            while (!RestartWatch::idle(stats) && engine->IsConverged() && !(cancel && cancel->requested()) && (std::chrono::steady_clock::now() - restarted < kIdleSettle)) {
                yieldToBarrier();
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                stats = engine->GetRenderStats();
            }
            restartWatch.before(stats, 0);
        }
        std::string sessionFailure;
        std::string firstMismatch = continuing ? entry.partialMismatch : std::string();
        bool cancelled = false;
        // MoonRay shows no restart for kRestartUnseen to catch, nor a session that went silent. A
        // viewer's render is left to its user to cancel: a heavy scene may hold still for longer
        // than any bound, and nobody is waiting on a batch that a hang would block.
        const bool watchStall = MoonRayAovs::isMoonRay(renderer) && !request.interactive;
        // Natron Utility converges on its own thread and says so as it does; the others are polled.
        const bool waitsForConverged = (renderer == kRenderDelegateUtilityId);
        // A pass counts as shown only if it is of a frame begun since this render started, or, going on with a
        // partial render, of a later pass of its frame: the delegate's stats still describe the frame an edit
        // cancelled until the next Render() begins the new one.
        const bool refines = waitsForConverged && request.refine && request.interactive;
        // Cycles and MoonRay accumulate samples into the frame they show: a pass is shown once their count passes the
        // count last returned, which a frame begun again, on a new engine or after an edit, counts from nothing.
        const bool moonRay = MoonRayAovs::isMoonRay(renderer);
        const bool tracerRefines = (cycles || moonRay) && request.refine && request.interactive;
        // A frame of a refinement key rendered to final without refining, after its engine was lost twice, still
        // reports the samples it holds.
        const bool tracerCounts = (cycles || moonRay) && request.interactive && (request.refine || (request.refineKey != 0));
        const int targetSamples = tracerCounts ? targetSamplesOf(engine, moonRay) : -1;
        int publishedSamples = continuing ? entry.partialSamples : 0;
        // MoonRay's sample count, read from how far it says it is, can hold still while images keep arriving.
        int publishedImageCount = continuing ? entry.partialImageCount : -1;
        int imageCount = -1;
        int samples = -1;
        bool tracerFinished = false;
        bool remade = false;
        UtilityShownPasses base;
        if (refines) {
            if (continuing) {
                base.frame = entry.partialFrame;
                base.passes = entry.partialPasses;
            } else {
                base = utilityShownPasses(engine->GetRenderStats());
                base.passes = std::numeric_limits<std::size_t>::max();
            }
        }
        UtilityShownPasses shown;
        bool partial = false;
        RemakeOnceStall stall;
        // What the stalled session logged, which its remaking drops with its log.
        std::vector<MoonRayAovs::Notice> stalledNotices;
        bool passRan = false;
        // Whether request.holding held the render at some point, and whether it holds it as of the last poll.
        bool held = false;
        bool holdingNow = false;
        {
            std::unique_ptr<RenderCancel::Attachment> attachment(new RenderCancel::Attachment(cancel, engine));
            const ProgressWatch::Armed watched(_watch, renderer, entry.rendererName, cancel, request.interactive, request.memoryWarning);
            VtDictionary reportedProgress;
            bool reportedConverged = false;
            bool reported = false;
            const auto noteReport = [&](const VtDictionary& stats,
                                        bool converged) {
                if (!_watch) {
                    return;
                }
                // The render process sends nothing while it decodes the scene, for as long as the
                // scene is heavy, so that wait is never taken for a stall.
                if (moonRay && !moonRayProgressed(stats) && ProgressStall::annotated(stats, kMoonRayLoadingScene)) {
                    _watch->progressed();
                }
                VtDictionary progress = progressStatsOf(stats);
                if (reported && (converged == reportedConverged) && (progress == reportedProgress)) {
                    return;
                }
                reported = true;
                reportedProgress = std::move(progress);
                reportedConverged = converged;
                _watch->progressed();
                _watch->setStatus(annotationOf(stats));
            };
            // The old engine goes, so it is no longer stoppable. A new engine has no pixels from
            // before to mistake for this render's.
            const auto remakeEngine = [&]() -> bool {
                attachment.reset();
                if (!makeEngine(entry, request, renderer, settings, cancel, error)) {
                    return false;
                }
                engine = entry.engine.get();
                remade = true;
                publishedSamples = 0;
                publishedImageCount = -1;
                imageCount = -1;
                samples = -1;
                reported = false;
                if (_watch) {
                    _watch->progressed();
                }
                HydraRender::setEngineCamera(engine, engineCamera, &entry.throughCamera);
                HydraRender::setPurposes(engine, renderer, request.showRender, request.showProxy, request.showGuides, &params);
                attachment.reset(new RenderCancel::Attachment(cancel, engine));
                if (log) {
                    // What it kept of the session dropped must not fail the new one.
                    log.reset();
                    log.reset(new MoonRayAovs::LogCapture);
                }

                return true;
            };

            const auto colourSized = [&]() {
                return !moonRay || moonRayColourIsOfSize(engine, entry.width, entry.height);
            };

            for (;;) {
                // A cancel during the idle settle or the poll must not cost a sync of the stage.
                if (cancel && cancel->requested()) {
                    cancelled = true;
                    break;
                }
                // Before the first pass there is no session to pause: asking for none holds it back. MoonRay pauses
                // its render process, in Render Prep too, where it has shown no frame for the hold to keep. A frame
                // continued from an earlier request has its session already.
                holdingNow = tracerRefines && request.holding && request.holding();
                if (holdingNow) {
                    if (!held && !continuedStatus.empty()) {
                        HydraRender::LiveStatus status;
                        status.status = continuedStatus;
                        live.publish(status);
                    }
                    held = true;
                    if (passRan || continuing || (sessionKept && !remade)) {
                        pauseEngine(entry);
                    }
                    yieldToBarrier();
                    std::this_thread::sleep_for(kConvergencePoll);
                    continue;
                }
                if (entry.paused) {
                    resumeEngine(entry);
                    restarted = std::chrono::steady_clock::now();
                    stall.reset();
                }
                // Read before the pass, so a frame converging between the pass and the wait ends the wait at once.
                const std::uint64_t convergedBefore = waitsForConverged ? UtilityRenderBuffer::convergedCount() : 0;
                passRan = true;
                ++entry.trace.passes;
                const bool firstPass = entry.trace.passes == 1;
                const std::chrono::steady_clock::time_point passStart = std::chrono::steady_clock::now();
                const bool passOk = renderGuarded(engine, stage->GetPseudoRoot(), params, &renderFailure, [cancel]() { return cancel && cancel->requested(); }, "cpu");
                if (firstPass) {
                    gStartupFirstPassSeconds.store(secondsSince(passStart), std::memory_order_relaxed);
                    if (cancel && cancel->requested()) {
                        gStartupCancelBits.fetch_or(4, std::memory_order_relaxed);
                    }
                }
                if (!passOk) {
                    cancelled = renderFailure.empty();
                    break;
                }
                // The progress is read before the convergence: once it shows the new render, the
                // delegate's word that it converged is about that render. A cancelled pass can have
                // synced a texture it gave up on as missing, which the engine would keep: even
                // converged, it goes.
                VtDictionary stats = engine->GetRenderStats();
                bool converged = engine->IsConverged();
                readAsStuckForTests(renderer, &stats, &converged);
                noteReport(stats, converged);
                const bool restartSeen = restartWatch.after(stats, samplesOf(stats, 0));
                entry.trace.samples = samplesOf(stats, 0);
                entry.trace.resetsRequested = countOf(stats, "resetsRequested");
                entry.trace.resetsWritten = countOf(stats, "resetsWritten");
                entry.trace.resetsConverged = countOf(stats, "resetsConverged");
                entry.trace.deepBytes = countOf(stats, "deepBytes");
                entry.trace.converged = converged;
                entry.trace.memory = countOf(stats, "totalMemory");
                entry.trace.loadSeconds = secondsOf(stats, "loadClockTime");
                entry.trace.totalSeconds = secondsOf(stats, "totalClockTime");
                entry.trace.status = annotationOf(stats);
                recordTimeline(&entry.trace, traceBegan, restartSeen);
                if (entry.moonRayProbe.pending) {
                    MoonRayProbe& probe = entry.moonRayProbe;
                    if (moonRayPercentOf(stats) >= 0.) {
                        probe.percentDone = moonRayPercentOf(stats);
                        probe.arrival = realStatOf(stats, "totalClockTime");
                    }
                    probe.loopEndMs = probeMs(probe);
                }
                int counted = -1;
                if (tracerCounts) {
                    counted = moonRay ? (moonRayProgressed(stats) ? moonRaySamplesOf(stats, targetSamples, true, converged, samples) : -1) : samplesOf(stats, targetSamples);
                    if (restartSeen && (counted >= 0)) {
                        samples = counted;
                    }
                }
                if (moonRay) {
                    imageCount = moonRayImageCountOf(stats);
                }
                {
                    HydraRender::LiveStatus status;
                    if (!entry.trace.status.empty() || (samples >= 0)) {
                        shownStatus = entry.trace.status;
                    }
                    status.status = shownStatus;
                    status.memoryBytes = rendererMemoryOf(renderer, stats);
                    status.samples = samples;
                    status.targetSamples = targetSamples;
                    live.publish(status);
                }
                if (restartSeen && restartWatch.converged() && converged && !(cancel && cancel->requested()) && colourSized()) {
                    // Read again: the stats above predate the convergence.
                    const CyclesFrameCheck check = cycles ? checkCyclesFrame(engine->GetRenderStats(), stage, request.camera, request.time, nullptr, !firstMismatch.empty()) : CyclesFrameCheck();
                    if (check.verdict == CyclesFrameCheck::eAccept) {
                        // Cycles says it converged before its progress counts the last batch of samples, so
                        // a count read now can fall short of what the buffers hold until it reads as done.
                        if (cycles && tracerCounts) {
                            const std::chrono::steady_clock::time_point convergedAt = std::chrono::steady_clock::now();
                            VtDictionary settled = engine->GetRenderStats();
                            const auto countedAll = [&]() {
                                return (targetSamples > 0) && (samplesOf(settled, targetSamples) >= targetSamples);
                            };
                            while (!RestartWatch::idle(settled) && !countedAll() && !(cancel && cancel->requested()) && (std::chrono::steady_clock::now() - convergedAt < kIdleSettle)) {
                                yieldToBarrier();
                                std::this_thread::sleep_for(kSettlePoll);
                                settled = engine->GetRenderStats();
                            }
                            samples = std::max(samples, samplesOf(settled, targetSamples));
                        }
                        tracerFinished = tracerCounts;
                        break;
                    }
                    if (check.verdict == CyclesFrameCheck::eFail) {
                        sessionFailure = cyclesMismatchError(entry.rendererName, check.mismatch);
                        break;
                    }
                    if (check.verdict == CyclesFrameCheck::eRemake) {
                        firstMismatch = check.mismatch;
                        ++entry.trace.mismatches;
                        if (!remakeEngine()) {
                            return nullptr;
                        }
                        stall.reset();
                        restartWatch.restartFresh();
                        restarted = std::chrono::steady_clock::now();
                        passRan = false;
                        continue;
                    }
                }
                // A MoonRay session that could not start or broke never converges.
                if (log) {
                    sessionFailure = MoonRayAovs::sessionFailure(stats, log->notices());
                    if (!sessionFailure.empty()) {
                        break;
                    }
                }
                if (cancel && cancel->requested()) {
                    cancelled = true;
                    break;
                }
                // MoonRay's count can rise with the image the last partial already held.
                if (tracerRefines && restartSeen && !converged && (counted > publishedSamples) && (counted < targetSamples) && (!moonRay || (imageCount != publishedImageCount)) && colourSized()) {
                    partial = true;
                    break;
                }
                // The count is 0 until the first image, which the progress then shows too.
                if (moonRay && tracerRefines && restartSeen && !converged && moonRayProgressed(stats) && (imageCount >= 0) && (imageCount != publishedImageCount) && colourSized()) {
                    partial = true;
                    break;
                }
                if (refines) {
                    const UtilityShownPasses progress = utilityShownPasses(stats);
                    // The last pass shown is followed at once by the frame converging, which the loop waits for.
                    if (progress.progressive && (progress.passes > 0) && (progress.passes < progress.wanted) && ((progress.frame != base.frame) || (progress.passes > base.passes))) {
                        shown = progress;
                        partial = true;
                        break;
                    }
                }
                const std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
                const StallVerdict verdict = watchStall ? stall.read(stats, now) : StallVerdict::Waiting;
                if (watchStall && stall.framed()) {
                    ++gMoonRayProgressReads;
                }
                if (verdict == StallVerdict::Fail) {
                    // Handled as a broken session past the loop, once the engine is no longer
                    // attached to the cancel.
                    sessionFailure = stall.failure(loggedErrorsOf(stalledNotices, log.get()));
                    break;
                }
                if (verdict == StallVerdict::Remake) {
                    if (log) {
                        stalledNotices = log->notices();
                    }
                    if (!remakeEngine()) {
                        return nullptr;
                    }
                    stall.reset();
                    restartWatch.restartFresh();
                    restarted = now;
                    passRan = false;
                    continue;
                }
                if (!restartSeen && !restartWatch.restarting() && (now - restarted >= kRestartUnseen)) {
                    if (!remakeEngine()) {
                        return nullptr;
                    }
                    stall.reset();
                    restartWatch.restartFresh();
                    ++entry.trace.remakes;
                    restarted = now;
                    passRan = false;
                    continue;
                }
                if (waitsForConverged) {
                    // The frame draws on the delegate's thread, which says when it converges or shows a pass: another
                    // pass would only sync the stage again to be told so. One is needed only once the frame stops
                    // short, to begin the frame a cancelled one held back or to throw a failed one, or once a write
                    // let through may have changed the stage.
                    std::uint64_t seen = convergedBefore;
                    bool done = false;
                    const utilityProfile::Span waitSpan("hydra_converged_wait");
                    const utilityProfile::Scope waitTimed(utilityProfile::Stage::ConvergedWait);
                    while (!yieldToBarrier()) {
                        UtilityRenderBuffer::waitForConverged(seen, kConvergencePoll);
                        const std::uint64_t convergedNow = UtilityRenderBuffer::convergedCount();
                        if ((convergedNow != seen) && _watch) {
                            _watch->progressed();
                        }
                        seen = convergedNow;
                        if (cancel && cancel->requested()) {
                            cancelled = true;
                            done = true;
                            break;
                        }
                        std::optional<utilityProfile::Scope> statsTimed;
                        statsTimed.emplace(utilityProfile::Stage::ConvergedStats);
                        if (restartWatch.converged() && engine->IsConverged()) {
                            done = true;
                            break;
                        }
                        const VtDictionary waited = engine->GetRenderStats();
                        statsTimed.reset();
                        noteReport(waited, reportedConverged);
                        if (refines) {
                            const UtilityShownPasses progress = utilityShownPasses(waited);
                            if (progress.progressive && (progress.passes > 0) && (progress.passes < progress.wanted) && ((progress.frame != base.frame) || (progress.passes > base.passes))) {
                                shown = progress;
                                partial = true;
                                done = true;
                                break;
                            }
                        }
                        const VtDictionary::const_iterator running = waited.find(kUtilityStatFrameRunning);
                        if ((running == waited.end()) || !running->second.IsHolding<bool>() || !running->second.UncheckedGet<bool>()) {
                            break;
                        }
                    }
                    if (done) {
                        break;
                    }
                } else {
                    yieldToBarrier();
                    std::this_thread::sleep_for(kConvergencePoll);
                }
            }
        }
        entry.stopped = cancel && cancel->stopped();
        // A session that went without progress is not one to go on with: it goes as a broken one.
        if (sessionFailure.empty() && cancelled && _watch && _watch->fired()) {
            sessionFailure = "The " + entry.rendererName + " render made no progress and was stopped.";
        }
        if (!sessionFailure.empty()) {
            *error = sessionFailure;
            discardEngine(entry);
            entry.stopped = false;
            entry.rendered = false;

            return nullptr;
        }
        // A cancel during the volume check comes after a pass, so the engine goes as on a cancelled pass.
        if (!cancelled && !checkVolumes()) {
            cancelled = true;
        }
        if (cancelled) {
            *error = "The " + entry.rendererName + " render was cancelled.";
            // A viewer cancels the frame it refines at every pan or zoom: neither delegate can stop, so the engine
            // goes on drawing that frame, and the next request for it continues from there.
            const bool ending = request.endsSession && request.endsSession();
            // A pause cancels the render it holds, and resuming renders again: the session goes on in the next
            // request, paused until then. A Cycles pass the cancel cut short may have cancelled its session, where a
            // MoonRay one only returns.
            const bool holdingAtCancel = tracerRefines && request.holding && request.holding();
            if (!ending && tracerRefines && continuing && !remade && !(cancel && cancel->exportCut())) {
                if (holdingAtCancel) {
                    pauseEngine(entry);
                }
                entry.rendered = true;

                return nullptr;
            }
            const bool keepsHeld = held ? (holdingNow || moonRay) : (holdingAtCancel && moonRay);
            if (!ending && tracerRefines && keepsHeld && !(cancel && cancel->exportCut())) {
                if (holdingAtCancel && (passRan || (sessionKept && !remade))) {
                    pauseEngine(entry);
                }
                noteRenderKeys();
                entry.rendered = true;
                entry.partial = true;
                entry.unshown = entry.unshown || !continuing || remade;
                entry.partialSamples = publishedSamples;
                entry.partialImageCount = publishedImageCount;
                entry.partialSequence = request.sequence;
                entry.partialMismatch = firstMismatch;

                return nullptr;
            }
            entry.rendered = false;
            entry.partial = false;
            if (ending) {
                if (!entry.stopped && engine->IsStopRendererSupported()) {
                    (void)engine->StopRenderer();
                }
                discardEngine(entry);
                entry.stopped = false;

                return nullptr;
            }
            // Edits cancel constantly: an engine no pass of this render reached keeps its session,
            // which would otherwise be made again at every one, and so does one the cancel stopped,
            // whose threads stay stopped until the next render. A delegate that cannot stop would go
            // on rendering the cancelled frame on its own threads, so the next render makes the
            // engine again: Cycles has no stop, its render pass cancels the session and its session
            // joins its thread as the engine goes; nor has MoonRay, whose Arras session ends its
            // render process as the engine goes. An engine whose pass had a live texture's export
            // cut short goes too, as it keeps the missing-texture colour in that texture's place.
            if (passRan && (!entry.stopped || cancel->exportCut())) {
                if (!entry.stopped && engine->IsStopRendererSupported()) {
                    (void)engine->StopRenderer();
                }
                discardEngine(entry);
                entry.stopped = false;
            }

            return nullptr;
        }
        entry.partial = partial;
        entry.unshown = false;
        entry.partialFrame = shown.frame;
        entry.partialPasses = shown.passes;
        entry.partialSamples = partial ? samples : 0;
        entry.partialImageCount = partial ? imageCount : -1;
        entry.partialSequence = request.sequence;
        entry.partialMismatch = partial ? firstMismatch : std::string();
        if (tracerCounts) {
            const std::map<const void*, std::uint64_t>::iterator last = _refining.find(request.owner);
            entry.engineLost = (last != _refining.end()) && (last->second == request.refineKey) && (freshEngine || remade);
            entry.targetSamples = targetSamples;
            entry.samples = (tracerFinished && (moonRay || (samples < 0))) ? targetSamples : samples;
            if (partial) {
                _refining[request.owner] = request.refineKey;
            } else if (last != _refining.end()) {
                _refining.erase(last);
            }
        } else if (partial) {
            entry.samples = (int)shown.passes;
            entry.targetSamples = (int)shown.wanted;
        }
        if (utilityProfile::probeEnabled() && tracerCounts) {
            std::fprintf(stderr, "[  PROBE   ] refine pass %lld ms: owner %p key %llu sequence %llu, partial %d, finished %d, samples %d of %d, published before %d, fresh engine %d, remade %d, trace passes %d samples %d converged %d\n", (long long)std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(), request.owner, (unsigned long long)request.refineKey, (unsigned long long)request.sequence, (int)partial, (int)tracerFinished, entry.samples, entry.targetSamples, publishedSamples, (int)freshEngine, (int)remade, entry.trace.passes, entry.trace.samples, (int)entry.trace.converged);
        }
        // Only Cycles is probed: making a delegate to ask it its types may start a render.
        if (!entry.supportChecked) {
            entry.supportWarning = CyclesAovs::isCycles(renderer) ? DelegateSupport::warningText(stage, CyclesAovs::support(), entry.rendererName) : std::string();
            entry.supportChecked = true;
        }
        // The materials are translated as the pass syncs them, so what they report is read after it.
        if (!entry.mtlxDiagnostics) {
            entry.mtlxWarning.clear();
            entry.mtlxInfo.clear();
        } else if (!entry.mtlxRead || (entry.mtlxDiagnostics->version() != entry.mtlxVersion)) {
            entry.mtlxVersion = entry.mtlxDiagnostics->version();
            const std::vector<MtlxMaterialReport> reports = entry.mtlxDiagnostics->reports();
            entry.mtlxWarning = DelegateSupport::mtlxWarningText(reports, entry.rendererName);
            entry.mtlxInfo = DelegateSupport::mtlxInfoText(reports, entry.rendererName);
            entry.mtlxRead = true;
        }
        if (!entry.mtlxWarning.empty()) {
            entry.warning = entry.mtlxWarning + (entry.warning.empty() ? std::string() : std::string("\n") + entry.warning);
        }
        entry.info = entry.mtlxInfo;
        if (!entry.supportWarning.empty()) {
            entry.warning = entry.supportWarning + (entry.warning.empty() ? std::string() : std::string("\n") + entry.warning);
        }
        if (CyclesAovs::isCycles(renderer)) {
            const std::string rejected = CyclesAovs::rejectionText(engine->GetRenderStats());
            if (!rejected.empty()) {
                entry.warning += (entry.warning.empty() ? std::string() : std::string("\n")) + rejected;
            }
        }
        if (renderer == kRenderDelegateUtilityId) {
            const VtDictionary utilityStats = engine->GetRenderStats();
            const VtDictionary::const_iterator device = utilityStats.find(kUtilityStatDevice);
            const VtDictionary::const_iterator warning = utilityStats.find(kUtilityStatWarning);
            if ((device != utilityStats.end()) && device->second.IsHolding<std::string>()) {
                entry.device = device->second.UncheckedGet<std::string>();
            }
#ifdef NATRON_HAVE_GPU
            if (entry.device.rfind("GPU", 0) == 0) {
                forgetDeviceFallback(request.owner);
            } else if (!VtDictionaryGet<std::string>(utilityStats, kUtilityStatFrameWarning, VtDefault = std::string()).empty()) {
                // A frame the scheduler took off the GPU before the delegate saw it, for want of room for the
                // output, renders here, so the delegate's own fallback is only ever reported on this path.
                rememberDeviceFallback(request.owner, request.settings);
            }
#endif
            if ((warning != utilityStats.end()) && warning->second.IsHolding<std::string>() && !warning->second.UncheckedGet<std::string>().empty()) {
                entry.warning += (entry.warning.empty() ? std::string() : std::string("\n")) + warning->second.UncheckedGet<std::string>();
            }

            const VtDictionary::const_iterator scene = utilityStats.find(kUtilityStatSceneWarning);

            if ((scene != utilityStats.end()) && scene->second.IsHolding<std::string>() && !scene->second.UncheckedGet<std::string>().empty()) {
                entry.warning += (entry.warning.empty() ? std::string() : std::string("\n")) + scene->second.UncheckedGet<std::string>();
            }

            const VtDictionary::const_iterator motion = utilityStats.find(kUtilityStatMotionWarning);

            if ((motion != utilityStats.end()) && motion->second.IsHolding<std::string>() && !motion->second.UncheckedGet<std::string>().empty()) {
                entry.warning += (entry.warning.empty() ? std::string() : std::string("\n")) + motion->second.UncheckedGet<std::string>();
            }
        }
        if (log) {
            const std::vector<MoonRayAovs::Notice> notices = log->notices();
            const std::string logged = MoonRayAovs::warningText(stage, MoonRayAovs::unsupportedLights(stage, MoonRayAovs::supportedPrimTypes()), notices);
            if (!logged.empty()) {
                entry.warning += (entry.warning.empty() ? std::string() : std::string("\n")) + logged;
            }
            const std::string rejected = MoonRayAovs::rejectionText(engine->GetRenderStats());
            if (!rejected.empty()) {
                entry.warning += (entry.warning.empty() ? std::string() : std::string("\n")) + rejected;
            }
            const std::string combined = MoonRayVolumeFields::warningText([&stage](const SdfPath& volume) {
                return bool(stage->GetPrimAtPath(volume));
            });
            if (!combined.empty()) {
                entry.warning += (entry.warning.empty() ? std::string() : std::string("\n")) + combined;
            }
            entry.errors = MoonRayAovs::errorText(stage, notices);
        }
        if (cycles) {
            std::vector<std::string> lines;
            std::vector<std::string> warnings;
            if (!firstMismatch.empty()) {
                lines.push_back("The " + entry.rendererName + " render was made again: " + firstMismatch + ".");
            }
            cyclesFieldNotes(engine->GetRenderStats(), entry.rendererName, &entry.fieldFailuresReported, &lines, &warnings);
            for (const std::string& line : lines) {
                entry.errors += (entry.errors.empty() ? std::string() : std::string("\n")) + line;
            }
            for (const std::string& line : warnings) {
                entry.warning += (entry.warning.empty() ? std::string() : std::string("\n")) + line;
            }
        }
    }

    if (!renderFailure.empty()) {
        *error = "The " + entry.rendererName + " render failed: " + renderFailure;
        // Hydra's state after an exception is unknown; the next render makes the engine again.
        discardEngine(entry);
        entry.rendered = false;

        return nullptr;
    }

    entry.rendered = true;
    ++gEngineRenders;
    entry.serial = ++_renderSerial;
    noteRenderKeys();
    entry.accumulated = _gl && !request.subSamples.empty();
    entry.depthProjection = request.subSamples.empty() ? projection : request.subSamples.back().frustum.ComputeProjectionMatrix();
    entry.params = params;
    // A held frame begun again, after an edit, stays at its first pass as one found held stays at its last.
    if (entry.partial && request.hold) {
        pauseEngine(entry);
    }

    if (!_gl) {
        // Host memory, which the GPU budget does not count.
        entry.bytes = 0;

        return &entry;
    }
    // Storm's own count of its buffers and textures, or failing that the AOVs alone (four of four
    // bytes or less a pixel).
    std::size_t bytes = (std::size_t)width * (std::size_t)height * 16;
    const VtDictionary stats = engine->GetRenderStats();
    const VtDictionary::const_iterator used = stats.find(HdPerfTokens->gpuMemoryUsed.GetString());
    if ((used != stats.end()) && used->second.IsHolding<size_t>()) {
        bytes = std::max(bytes, used->second.UncheckedGet<size_t>());
    }
    entry.idPassBytes = entry.engine.get_deleter().stormIds ? static_cast<StormIdEngine*>(engine)->getIdPassBytes() : 0;
    entry.bytes = bytes + entry.idPassBytes + entry.accumulation.bytes();
    const void* owner = request.owner;
    enforceBudget(owner);

    return &_engines[owner];
} // RenderThread::renderEngine

namespace {
    // The threads a CPU conversion runs on: the calling task's budget, or every core without one.
    int
    conversionThreads()
    {
        const int budget = AppTLS::currentThreadBudget();

        return (budget > 0) ? budget : std::max(1, (int)std::thread::hardware_concurrency());
    }
} // anon namespace

bool
RenderThread::cpuFrame(EngineEntry& entry,
                       unsigned int planes,
                       std::string* error)
{
    const utilityProfile::Scope timed(utilityProfile::Stage::CpuFrame);

    if (entry.cpuSerial != entry.serial) {
        entry.cpuResult = HydraRender::Result();
        entry.cpuPlanes = 0;
        entry.cpuSerial = entry.serial;
    }
    if (!entry.normal) {
        planes &= ~(1u << HydraRender::ePlaneNormal);
    }

    const unsigned int wanted = planes & ~entry.cpuPlanes;
    const int width = entry.width;
    const int height = entry.height;
    const GfMatrix4d& projection = entry.depthProjection;
    const std::size_t pixels = (std::size_t)width * (std::size_t)height;
    const int threads = conversionThreads();
    HydraRender::Result* result = &entry.cpuResult;
    const auto exposeColor = [&]() {
        const float scale = entry.exposureScale;
        if (scale == 1.f) {
            return;
        }
        const float infinite = infiniteLight(entry);
        float* const rgba = result->rgba.data();
        parallelForOnGlobalPool(height, threads, [&](int y) {
            const std::size_t first = (std::size_t)y * (std::size_t)width;
            for (std::size_t i = first; i < first + (std::size_t)width; ++i) {
                for (std::size_t c = 0; c < 3; ++c) {
                    rgba[i * 4 + c] = exposed(rgba[i * 4 + c], scale, infinite);
                }
            }
        });
    };

    if ((wanted & (1u << HydraRender::ePlaneColor)) && entry.accumulated) {
        result->rgba.resize(pixels * 4);
        (void)takeGlError();
        glBindBuffer(GL_PIXEL_PACK_BUFFER, 0);
        glPixelStorei(GL_PACK_ALIGNMENT, 4);
        glGetTextureImage(entry.accumulation.name(), 0, GL_RGBA, GL_FLOAT, (GLsizei)(result->rgba.size() * sizeof(float)), result->rgba.data());
        const GLenum failed = takeGlError();
        if (failed != GL_NO_ERROR) {
            char code[16];
            std::snprintf(code, sizeof(code), "0x%04x", failed);
            *error = std::string("Reading Storm's accumulated samples back raised GL error ") + code + ".";
            result->rgba.clear();

            return false;
        }
        exposeColor();
        entry.cpuPlanes |= 1u << HydraRender::ePlaneColor;
    } else if (wanted & (1u << HydraRender::ePlaneColor)) {
        MappedAov color(entry, HdAovTokens->color, error);
        if (!color.valid()) {
            return false;
        }
        MoonRayProbe& probe = entry.moonRayProbe;
        if (probe.pending) {
            probeRead(entry.engine.get(), probe, &probe.beauty);
        }
        const HdFormat componentFormat = HdGetComponentFormat(color.format());
        const std::size_t components = HdGetComponentCount(color.format());
        const std::size_t componentSize = HdDataSizeOfFormat(componentFormat);
        const bool asIs = color.format() == HdFormatFloat32Vec4;
        result->rgba.resize(pixels * 4);
        float* const rgba = result->rgba.data();
        parallelForOnGlobalPool(height, threads, [&](int y) {
            const std::size_t first = (std::size_t)y * (std::size_t)width;
            if (asIs) {
                std::memcpy(rgba + first * 4, color.pixel(first), (std::size_t)width * 4 * sizeof(float));

                return;
            }
            for (std::size_t i = first; i < first + (std::size_t)width; ++i) {
                const unsigned char* at = color.pixel(i);
                for (std::size_t c = 0; c < 4; ++c) {
                    rgba[i * 4 + c] = (c < components) ? componentToFloat(componentFormat, at + c * componentSize) : (c == 3) ? 1.f
                                                                                                                              : 0.f;
                }
            }
        });
        if (probe.pending) {
            probe.beauty.hash = probeHash(kProbeHashSeed, rgba, result->rgba.size());
        }
        exposeColor();
        entry.cpuPlanes |= 1u << HydraRender::ePlaneColor;
        // An image may have arrived since the render's stats were read, and the colour above is then
        // that newer one: a count read now is never short of the pixels it labels, so the next
        // request does not return them again as a new image.
        if (entry.partial && MoonRayAovs::isMoonRay(entry.renderer)) {
            const int count = moonRayImageCountOf(entry.engine->GetRenderStats());
            if (count >= 0) {
                entry.partialImageCount = count;
            }
        }
    }

    if (wanted & (1u << HydraRender::ePlaneDepth)) {
        MappedAov depth(entry, entry.depthAov, error);
        if (!depth.valid()) {
            return false;
        }
        const HdFormat componentFormat = HdGetComponentFormat(depth.format());
        const GfMatrix4d inverse = projection.GetInverse();
        result->depth.resize(pixels);
        float* const out = result->depth.data();
        const bool cycles = CyclesAovs::isCycles(entry.renderer);
        const bool moonRay = MoonRayAovs::isMoonRay(entry.renderer);
        parallelForOnGlobalPool(height, threads, [&](int y) {
            const std::size_t first = (std::size_t)y * (std::size_t)width;
            // Cycles' depth and MoonRay's cameraDepth are already the distance along the view axis.
            if (cycles || moonRay) {
                for (std::size_t i = first; i < first + (std::size_t)width; ++i) {
                    const float value = componentToFloat(componentFormat, depth.pixel(i));
                    out[i] = cycles ? CyclesAovs::depthToDistance(value) : MoonRayAovs::cameraDepth(value);
                }

                return;
            }
            // Storm's depth, and that of the delegates keeping to Hydra's convention, is the window
            // depth in [0, 1]: back to the camera space, the inverse projection gives the point's
            // distance along the view axis.
            const double ndcY = (y + 0.5) / height * 2. - 1.;
            for (int x = 0; x < width; ++x) {
                const std::size_t i = first + (std::size_t)x;
                const double window = componentToFloat(componentFormat, depth.pixel(i));
                if (window >= 1.) {
                    out[i] = std::numeric_limits<float>::infinity();
                    continue;
                }
                const double ndcX = (x + 0.5) / width * 2. - 1.;
                const double ndcZ = window * 2. - 1.;
                const double z = ndcX * inverse[0][2] + ndcY * inverse[1][2] + ndcZ * inverse[2][2] + inverse[3][2];
                const double w = ndcX * inverse[0][3] + ndcY * inverse[1][3] + ndcZ * inverse[2][3] + inverse[3][3];
                out[i] = (float)(-z / w);
            }
        });
        entry.cpuPlanes |= 1u << HydraRender::ePlaneDepth;
    }

    if (wanted & (1u << HydraRender::ePlaneNormal)) {
        // Hydra's normal AOV is in world space; the normal matrix of the view takes it to the
        // camera's. MoonRay's is in camera space already.
        MappedAov normal(entry, HdAovTokens->normal, error);
        if (!normal.valid()) {
            return false;
        }
        const HdFormat componentFormat = HdGetComponentFormat(normal.format());
        const std::size_t components = HdGetComponentCount(normal.format());
        const std::size_t componentSize = HdDataSizeOfFormat(componentFormat);
        const GfMatrix4d toCamera = entry.view.GetInverse().GetTranspose();
        result->normal.assign(pixels * 3, 0.f);
        float* const out = result->normal.data();
        parallelForOnGlobalPool((components >= 3) ? height : 0, threads, [&](int y) {
            const std::size_t first = (std::size_t)y * (std::size_t)width;
            for (std::size_t i = first; i < first + (std::size_t)width; ++i) {
                const unsigned char* at = normal.pixel(i);
                GfVec3d n(componentToFloat(componentFormat, at), componentToFloat(componentFormat, at + componentSize), componentToFloat(componentFormat, at + 2 * componentSize));
                if (n.GetLengthSq() == 0.) {
                    continue;
                }
                if (!entry.normalInCameraSpace) {
                    n = toCamera.TransformDir(n);
                }
                n.Normalize();
                for (int c = 0; c < 3; ++c) {
                    out[i * 3 + (std::size_t)c] = (float)n[c];
                }
            }
        });
        entry.cpuPlanes |= 1u << HydraRender::ePlaneNormal;
    }

    if (wanted & (1u << HydraRender::ePlanePrimId)) {
        if (!decodeIds(entry, error)) {
            return false;
        }
        entry.cpuPlanes |= 1u << HydraRender::ePlanePrimId;
    }

    return true;
} // RenderThread::cpuFrame

bool
RenderThread::cpuWindow(EngineEntry& entry,
                        const HydraRender::PlaneWindow& window,
                        std::vector<float>* pixels,
                        std::string* error)
{
    const utilityProfile::Scope timed(utilityProfile::Stage::CpuWindow);

    if (!cpuFrame(entry, 1u << window.plane, error)) {
        return false;
    }
    const HydraRender::Result& frame = entry.cpuResult;
    const int width = entry.width;
    const int height = entry.height;
    const int nComps = window.nComps;
    const int windowWidth = window.x2 - window.x1;
    const float outside = (window.plane == HydraRender::ePlaneDepth) ? std::numeric_limits<float>::infinity() : 0.f;
    // The value of channel c of pixel i of the render.
    auto value = [&](std::size_t i, int c) -> float {
        switch (window.plane) {
        case HydraRender::ePlaneColor: {
            // A one-channel colour plane is alpha.
            const int channel = (nComps == 1) ? 3 : c;

            return (channel < 4) ? frame.rgba[i * 4 + (std::size_t)channel] : 0.f;
        }
        case HydraRender::ePlaneDepth:
            return frame.depth[i];
        case HydraRender::ePlanePrimId:
            return entry.primId[i];
        case HydraRender::ePlaneNormal:
            return ((c < 3) && !frame.normal.empty()) ? frame.normal[i * 3 + (std::size_t)c] : 0.f;
        }

        return 0.f;
    };
    // The part of the window's rows the render covers, which goes as it is when the plane has the window's channels.
    const float* asIs = nullptr;
    if ((window.plane == HydraRender::ePlaneColor) && (nComps == 4)) {
        asIs = frame.rgba.data();
    } else if ((window.plane == HydraRender::ePlaneDepth) && (nComps == 1)) {
        asIs = frame.depth.data();
    } else if ((window.plane == HydraRender::ePlanePrimId) && (nComps == 1)) {
        asIs = entry.primId.data();
    }
    const int x1 = std::clamp(window.x1, 0, width);
    const int x2 = std::clamp(window.x2, 0, width);

    parallelForOnGlobalPool(window.y2 - window.y1, conversionThreads(), [&](int row) {
        const int y = window.y1 + row;
        float* const out = pixels->data() + (std::size_t)row * (std::size_t)windowWidth * (std::size_t)nComps;
        const bool rowInside = (y >= 0) && (y < height);
        if (asIs && rowInside && (x1 < x2)) {
            std::fill(out, out + (std::size_t)(x1 - window.x1) * (std::size_t)nComps, outside);
            std::memcpy(out + (std::size_t)(x1 - window.x1) * (std::size_t)nComps,
                        asIs + ((std::size_t)y * (std::size_t)width + (std::size_t)x1) * (std::size_t)nComps,
                        (std::size_t)(x2 - x1) * (std::size_t)nComps * sizeof(float));
            std::fill(out + (std::size_t)(x2 - window.x1) * (std::size_t)nComps, out + (std::size_t)windowWidth * (std::size_t)nComps, outside);

            return;
        }
        for (int x = window.x1; x < window.x2; ++x) {
            const bool inside = rowInside && (x >= 0) && (x < width);
            const std::size_t i = inside ? (std::size_t)y * (std::size_t)width + (std::size_t)x : 0;
            float* const at = out + (std::size_t)(x - window.x1) * (std::size_t)nComps;
            for (int c = 0; c < nComps; ++c) {
                at[c] = inside ? value(i, c) : outside;
            }
        }
    });

    return true;
} // RenderThread::cpuWindow

bool
RenderThread::decodeIds(EngineEntry& entry,
                        std::string* error)
{
    std::optional<StormGLSection> section;
    enterGLSection(&section);
    if (entry.idsDecoded) {
        return true;
    }
    if (!translucentIds(entry, error)) {
        return false;
    }
    UsdImagingGLEngine* engine = entry.engine.get();
    const int width = entry.width;
    const int height = entry.height;
    const std::size_t pixels = (std::size_t)width * (std::size_t)height;
    {
        MappedAov primIds(entry, HdAovTokens->primId, error);
        if (!primIds.valid()) {
            return false;
        }
        MappedAov instanceIds(entry, HdAovTokens->instanceId, error);
        if (!instanceIds.valid()) {
            return false;
        }
        entry.primId.assign(pixels, 0.f);
        entry.primPaths.clear();
        const bool cycles = CyclesAovs::isCycles(entry.renderer);
        const utilityProfile::Scope timed(utilityProfile::Stage::DecodeIds);
        // Neighbouring pixels mostly show the same prim, so the last key is tried before the map.
        std::unordered_map<std::uint64_t, std::uint32_t> decoded;
        std::uint64_t lastKey = 0;
        std::uint32_t lastHash = 0;
        bool haveLast = false;
        for (std::size_t i = 0; i < pixels; ++i) {
            const std::int32_t prim = readInt(primIds.pixel(i));
            if (prim < 0) {
                continue;
            }
            const std::int32_t instance = readInt(instanceIds.pixel(i));
            const std::int32_t index = cycles ? CyclesAovs::instanceIndex(instance) : instance;
            const std::uint64_t key = ((std::uint64_t)(std::uint32_t)prim << 32) | (std::uint64_t)(std::uint32_t)index;
            std::uint32_t hash = 0;
            if (haveLast && (key == lastKey)) {
                hash = lastHash;
            } else {
                std::unordered_map<std::uint64_t, std::uint32_t>::const_iterator found = decoded.find(key);
                if (found != decoded.end()) {
                    hash = found->second;
                } else {
                    SdfPath path;
                    if (engine->DecodeIntersection(prim, index, &path) && !path.IsEmpty()) {
                        hash = HydraRender::primPathHash(path.GetString());
                        entry.primPaths[hash] = path.GetString();
                    }
                    decoded.emplace(key, hash);
                }
                lastKey = key;
                lastHash = hash;
                haveLast = true;
            }
            if (hash) {
                entry.primId[i] = HydraRender::hashToFloat(hash);
            }
        }
    }

    entry.idsDecoded = true;

    return true;
} // RenderThread::decodeIds

bool
RenderThread::translucentIds(EngineEntry& entry,
                             std::string* error)
{
    // The pass draws the stage as it is: once a write has changed it since the render, the ids
    // would not be the render's.
    if (!_gl || !entry.rendered || !entry.engine || !entry.engine.get_deleter().stormIds || !gStormTranslucentIds.load() || (entry.writeCount != SceneWriteBarrier::getWriteCount())) {
        return true;
    }
    StormIdEngine* const engine = static_cast<StormIdEngine*>(entry.engine.get());
    if (!engine->hasIdPass()) {
        return true;
    }
    std::string failure;
    bindFramebuffer(entry.width, entry.height);
    try {
        (void)engine->renderTranslucentIds(entry.params);
    } catch (const std::exception& e) {
        failure = e.what();
        if (failure.empty()) {
            failure = "unknown exception";
        }
    } catch (...) {
        failure = "unknown exception";
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    if (failure.empty()) {
        const std::size_t passBytes = engine->getIdPassBytes();
        if (passBytes != entry.idPassBytes) {
            const bool grew = (passBytes > entry.idPassBytes);
            entry.bytes = entry.bytes - entry.idPassBytes + passBytes;
            entry.idPassBytes = passBytes;
            if (grew) {
                enforceBudget(ownerOf(entry));
            }
        }

        return true;
    }
    *error = "The " + entry.rendererName + " translucent id pass failed: " + failure;
    discardEngine(entry);
    entry.rendered = false;

    return false;
} // RenderThread::translucentIds

bool
RenderThread::frame(EngineEntry& entry,
                    unsigned int planes,
                    const RenderCancel* cancel,
                    const std::set<TfToken>* aovPixels,
                    bool deepFlat,
                    HydraRender::Result* result,
                    std::string* error)
{
    std::optional<StormGLSection> section;
    enterGLSection(&section);
    std::string packError;
    if (!_gl || !packAvailable(&packError)) {
        if (!cpuFrame(entry, planes, error)) {
            return false;
        }
        // The planes move out rather than copy: a window asked of them after converts them again. A pass of a frame
        // still refining is copied and kept instead, as the delegate goes on drawing into the buffers they are
        // converted from, and a request repeating that pass must get the same pixels.
        const bool keep = entry.partial;
        HydraRender::Result& converted = entry.cpuResult;
        const struct {
            HydraRender::PlaneEnum plane;
            std::vector<float>* from;
            std::vector<float>* to;
        } moved[] = {
            { HydraRender::ePlaneColor, &converted.rgba, &result->rgba },
            { HydraRender::ePlaneDepth, &converted.depth, &result->depth },
            { HydraRender::ePlaneNormal, &converted.normal, &result->normal },
        };
        for (const auto& plane : moved) {
            plane.to->clear();
            if (!(planes & (1u << plane.plane))) {
                continue;
            }
            if (keep) {
                *plane.to = *plane.from;
            } else {
                *plane.to = std::move(*plane.from);
                plane.from->clear();
                entry.cpuPlanes &= ~(1u << plane.plane);
            }
        }
        result->primId.clear();
        result->primPaths.clear();
        if (planes & (1u << HydraRender::ePlanePrimId)) {
            result->primId = entry.primId;
            result->primPaths = entry.primPaths;
        }
        result->warning = entry.warning;
        result->info = entry.info;
        result->errors = entry.errors;
        result->trace = entry.trace;
        if (!readAovs(entry, cancel, aovPixels, deepFlat, entry.moonRayProbe.pending ? &entry.moonRayProbe : nullptr, result)) {
            *error = "The " + entry.rendererName + " render was cancelled.";

            return false;
        }
        printMoonRayProbe(entry);
        result->device = entry.device;

        return true;
    }
    HydraRender::PlaneWindow window;
    window.x2 = entry.width;
    window.y2 = entry.height;
    window.plane = HydraRender::ePlaneColor;
    window.nComps = 4;
    if (!readWindow(entry, window, &result->rgba, error)) {
        return false;
    }
    window.nComps = 1;
    window.plane = HydraRender::ePlaneDepth;
    if (!readWindow(entry, window, &result->depth, error)) {
        return false;
    }
    window.plane = HydraRender::ePlanePrimId;
    if (!readWindow(entry, window, &result->primId, error)) {
        return false;
    }
    result->primPaths = entry.primPaths;
    result->warning = entry.warning;
    result->info = entry.info;
    result->errors = entry.errors;
    result->trace = entry.trace;
    if (!readAovs(entry, cancel, aovPixels, deepFlat, nullptr, result)) {
        *error = "The " + entry.rendererName + " render was cancelled.";

        return false;
    }

    return true;
}

bool
RenderThread::packAvailable(std::string* error)
{
    if (_packState == 0) {
        _packState = -1;
        GLuint shader = glCreateShader(GL_COMPUTE_SHADER);
        glShaderSource(shader, 1, &kPackShader, nullptr);
        glCompileShader(shader);
        GLint compiled = GL_FALSE;
        glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
        GLint linked = GL_FALSE;
        if (compiled == GL_TRUE) {
            _packProgram = glCreateProgram();
            glAttachShader(_packProgram, shader);
            glLinkProgram(_packProgram);
            glGetProgramiv(_packProgram, GL_LINK_STATUS, &linked);
        }
        if ((compiled != GL_TRUE) || (linked != GL_TRUE)) {
            char log[1024] = { 0 };
            if (compiled != GL_TRUE) {
                glGetShaderInfoLog(shader, sizeof(log) - 1, nullptr, log);
            } else {
                glGetProgramInfoLog(_packProgram, sizeof(log) - 1, nullptr, log);
            }
            _packError = "USDRender's pack shader does not build on " + contextDescription() + ": " + log;
            if (_packProgram) {
                glDeleteProgram(_packProgram);
                _packProgram = 0;
            }
        } else {
            const char* const names[7] = { "windowRect", "renderSize", "plane", "nComps", "inverseZ", "inverseW", "exposureScale" };
            for (int i = 0; i < 7; ++i) {
                _packUniforms[i] = glGetUniformLocation(_packProgram, names[i]);
            }
            glCreateSamplers(1, &_packSampler);
            glSamplerParameteri(_packSampler, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glSamplerParameteri(_packSampler, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glSamplerParameteri(_packSampler, GL_TEXTURE_COMPARE_MODE, GL_NONE);
            glGenBuffers(1, &_idsBuffer);
            glGenBuffers(1, &_readBuffer);
            _packState = (takeGlError() == GL_NO_ERROR) ? 1 : -1;
            if (_packState < 0) {
                _packError = "USDRender's pack shader could not be set up on " + contextDescription() + ".";
            }
        }
        glDeleteShader(shader);
    }
    if (_packState < 0) {
        *error = _packError;

        return false;
    }

    return true;
} // RenderThread::packAvailable

bool
RenderThread::accumulateAvailable(std::string* error)
{
    if (_accumulateState == 0) {
        _accumulateState = -1;
        GLuint shader = glCreateShader(GL_COMPUTE_SHADER);
        glShaderSource(shader, 1, &kAccumulateShader, nullptr);
        glCompileShader(shader);
        GLint compiled = GL_FALSE;
        glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
        GLint linked = GL_FALSE;
        if (compiled == GL_TRUE) {
            _accumulateProgram = glCreateProgram();
            glAttachShader(_accumulateProgram, shader);
            glLinkProgram(_accumulateProgram);
            glGetProgramiv(_accumulateProgram, GL_LINK_STATUS, &linked);
        }
        if ((compiled != GL_TRUE) || (linked != GL_TRUE)) {
            char log[1024] = { 0 };
            if (compiled != GL_TRUE) {
                glGetShaderInfoLog(shader, sizeof(log) - 1, nullptr, log);
            } else {
                glGetProgramInfoLog(_accumulateProgram, sizeof(log) - 1, nullptr, log);
            }
            _accumulateError = "Storm's sample accumulation shader does not build on " + contextDescription() + ": " + log;
            if (_accumulateProgram) {
                glDeleteProgram(_accumulateProgram);
                _accumulateProgram = 0;
            }
        } else {
            const char* const names[3] = { "renderSize", "weight", "first" };
            for (int i = 0; i < 3; ++i) {
                _accumulateUniforms[i] = glGetUniformLocation(_accumulateProgram, names[i]);
            }
            glCreateSamplers(1, &_accumulateSampler);
            glSamplerParameteri(_accumulateSampler, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glSamplerParameteri(_accumulateSampler, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glSamplerParameteri(_accumulateSampler, GL_TEXTURE_COMPARE_MODE, GL_NONE);
            _accumulateState = (takeGlError() == GL_NO_ERROR) ? 1 : -1;
            if (_accumulateState < 0) {
                _accumulateError = "Storm's sample accumulation shader could not be set up on " + contextDescription() + ".";
            }
        }
        glDeleteShader(shader);
    }
    if (_accumulateState < 0) {
        *error = _accumulateError;

        return false;
    }

    return true;
} // RenderThread::accumulateAvailable

bool
RenderThread::accumulate(EngineEntry& entry,
                         bool first,
                         float weight,
                         std::string* error)
{
    if (!accumulateAvailable(error)) {
        return false;
    }
    (void)takeGlError();
    const GLuint color = aovTexture(entry, HdAovTokens->color, error);
    if (!color) {
        return false;
    }
    if (!entry.accumulation.ensureRgba32f(entry.width, entry.height)) {
        *error = "Storm's sample accumulation texture could not be made on " + contextDescription() + ".";

        return false;
    }
    glUseProgram(_accumulateProgram);
    glUniform2i(_accumulateUniforms[0], entry.width, entry.height);
    glUniform1f(_accumulateUniforms[1], weight);
    glUniform1i(_accumulateUniforms[2], first ? 1 : 0);
    glBindTextureUnit(0, color);
    glBindSampler(0, _accumulateSampler);
    glBindImageTexture(0, entry.accumulation.name(), 0, GL_FALSE, 0, GL_READ_WRITE, GL_RGBA32F);
    glDispatchCompute((GLuint)((entry.width + 7) / 8), (GLuint)((entry.height + 7) / 8), 1);
    glMemoryBarrier(GL_ALL_BARRIER_BITS);
    glBindImageTexture(0, 0, 0, GL_FALSE, 0, GL_READ_WRITE, GL_RGBA32F);
    glBindSampler(0, 0);
    glBindTextureUnit(0, 0);
    glUseProgram(0);
    const GLenum failed = takeGlError();
    if (failed != GL_NO_ERROR) {
        char code[16];
        std::snprintf(code, sizeof(code), "0x%04x", failed);
        *error = std::string("Storm's sample accumulation shader raised GL error ") + code + ".";

        return false;
    }

    return true;
} // RenderThread::accumulate

GLuint
RenderThread::aovTexture(EngineEntry& entry,
                         const TfToken& name,
                         std::string* error)
{
    HdRenderBuffer* buffer = entry.engine->GetAovRenderBuffer(name);
    if (!buffer) {
        *error = "Storm rendered no " + name.GetString() + " AOV.";

        return 0;
    }
    buffer->Resolve();
    if (((int)buffer->GetWidth() != entry.width) || ((int)buffer->GetHeight() != entry.height)) {
        *error = "Storm's " + name.GetString() + " AOV is not the size asked for.";

        return 0;
    }
    const VtValue resource = buffer->GetResource(false);
    HgiTextureHandle texture;
    if (resource.IsHolding<HgiTextureHandle>()) {
        texture = resource.UncheckedGet<HgiTextureHandle>();
    }
    const HgiGLTexture* glTexture = dynamic_cast<const HgiGLTexture*>(texture.Get());
    if (!glTexture || !glTexture->GetTextureId()) {
        *error = "Storm's " + name.GetString() + " AOV is not a GL texture.";

        return 0;
    }

    return glTexture->GetTextureId();
}

bool
RenderThread::pack(EngineEntry& entry,
                   const HydraRender::PlaneWindow& window,
                   GLuint buffer,
                   std::string* error)
{
    std::optional<StormGLSection> section;
    enterGLSection(&section);
    if (!packAvailable(error)) {
        return false;
    }
    if ((window.x2 <= window.x1) || (window.y2 <= window.y1) || (window.nComps <= 0)) {
        return true;
    }
    (void)takeGlError();
    GLuint color = 0;
    GLuint depth = 0;
    switch (window.plane) {
    case HydraRender::ePlaneColor:
        color = entry.accumulated ? entry.accumulation.name() : aovTexture(entry, HdAovTokens->color, error);
        if (!color) {
            return false;
        }
        break;
    case HydraRender::ePlaneDepth:
        depth = aovTexture(entry, HdAovTokens->depth, error);
        if (!depth) {
            return false;
        }
        // A depth-stencil texture is read as its depth.
        glTextureParameteri(depth, GL_DEPTH_STENCIL_TEXTURE_MODE, GL_DEPTH_COMPONENT);
        (void)takeGlError();
        break;
    case HydraRender::ePlaneNormal:
        *error = "Storm renders no normal AOV.";

        return false;
    case HydraRender::ePlanePrimId:
        if (!decodeIds(entry, error)) {
            return false;
        }
        if (_idsSerial != entry.serial) {
            glBindBuffer(GL_SHADER_STORAGE_BUFFER, _idsBuffer);
            glBufferData(GL_SHADER_STORAGE_BUFFER, (GLsizeiptr)(entry.primId.size() * sizeof(float)), entry.primId.data(), GL_STATIC_DRAW);
            glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
            _idsSerial = entry.serial;
        }
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, _idsBuffer);
        break;
    }
    const GfMatrix4d inverse = entry.depthProjection.GetInverse();
    const double inverseZ[4] = { inverse[0][2], inverse[1][2], inverse[2][2], inverse[3][2] };
    const double inverseW[4] = { inverse[0][3], inverse[1][3], inverse[2][3], inverse[3][3] };

    glUseProgram(_packProgram);
    glUniform4i(_packUniforms[0], window.x1, window.y1, window.x2, window.y2);
    glUniform2i(_packUniforms[1], entry.width, entry.height);
    glUniform1i(_packUniforms[2], (int)window.plane);
    glUniform1i(_packUniforms[3], window.nComps);
    glUniform4dv(_packUniforms[4], 1, inverseZ);
    glUniform4dv(_packUniforms[5], 1, inverseW);
    glUniform1f(_packUniforms[6], entry.exposureScale);
    glBindTextureUnit(0, color);
    glBindTextureUnit(1, depth);
    glBindSampler(0, _packSampler);
    glBindSampler(1, _packSampler);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, buffer);
    glDispatchCompute((GLuint)((window.x2 - window.x1 + 7) / 8), (GLuint)((window.y2 - window.y1 + 7) / 8), 1);
    glMemoryBarrier(GL_ALL_BARRIER_BITS);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 0, 0);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, 0);
    glBindSampler(0, 0);
    glBindSampler(1, 0);
    glBindTextureUnit(0, 0);
    glBindTextureUnit(1, 0);
    glUseProgram(0);
    const GLenum failed = takeGlError();
    if (failed != GL_NO_ERROR) {
        char code[16];
        std::snprintf(code, sizeof(code), "0x%04x", failed);
        *error = std::string("USDRender's pack shader raised GL error ") + code + ".";

        return false;
    }

    return true;
} // RenderThread::pack

bool
RenderThread::readWindow(EngineEntry& entry,
                         const HydraRender::PlaneWindow& window,
                         std::vector<float>* pixels,
                         std::string* error)
{
    std::optional<StormGLSection> section;
    enterGLSection(&section);
    const std::size_t count = window.floatCount();
    pixels->assign(count, 0.f);
    if (count == 0) {
        return true;
    }
    if (!_gl) {
        return cpuWindow(entry, window, pixels, error);
    }
    if (!packAvailable(error)) {
        return false;
    }
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, _readBuffer);
    glBufferData(GL_SHADER_STORAGE_BUFFER, (GLsizeiptr)(count * sizeof(float)), nullptr, GL_STREAM_READ);
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    if (!pack(entry, window, _readBuffer, error)) {
        return false;
    }
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, _readBuffer);
    glGetBufferSubData(GL_SHADER_STORAGE_BUFFER, 0, (GLsizeiptr)(count * sizeof(float)), pixels->data());
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, 0);
    if (takeGlError() != GL_NO_ERROR) {
        *error = "USDRender could not read its pixels back from GL.";

        return false;
    }

    return true;
}

// The render access a withRender() job gets.
class EntryAccess
    : public HydraRender::RenderAccess {
public:
    EntryAccess(RenderThread& thread,
                EngineEntry& entry)
        : _thread(thread)
        , _entry(entry)
    {
    }

    virtual bool pack(const HydraRender::PlaneWindow& window,
                      unsigned int glBuffer,
                      std::string* error) OVERRIDE FINAL
    {
        return _thread.pack(_entry, window, glBuffer, error);
    }

    virtual bool primPaths(std::map<std::uint32_t, std::string>* paths,
                           std::string* error) OVERRIDE FINAL
    {
        if (!_thread.decodeIds(_entry, error)) {
            return false;
        }
        *paths = _entry.primPaths;

        return true;
    }

    virtual void* getProcAddress(const char* name) const OVERRIDE FINAL
    {
        return _thread.getProcAddress(name);
    }

private:
    RenderThread& _thread;
    EngineEntry& _entry;
};
} // anon namespace

void
setHydraGLContextFactory(const HydraGLContextFactory& factory)
{
    std::lock_guard<std::mutex> l(gFactoryMutex);

    gFactory = factory;
}

namespace HydraRender {
namespace {
    RendererSettings
    requestSettings(const Request& request)
    {
        RendererSettings settings = request.settings;

        for (const std::pair<const std::string, VtValue>& setting : rendererSettings(request.renderer)) {
            settings[setting.first] = setting.second;
        }

        return settings;
    }

    template <typename T>
    T
    settingOr(const RendererSettings& settings,
              const char* key,
              const T& fallback)
    {
        RendererSettings::const_iterator found = settings.find(key);

        if (found == settings.end()) {
            return fallback;
        }
        if (found->second.IsHolding<T>()) {
            return found->second.UncheckedGet<T>();
        }
        const VtValue cast = VtValue::Cast<T>(found->second);

        return cast.IsHolding<T>() ? cast.UncheckedGet<T>() : fallback;
    }

    bool
    utilityBlurs(const RendererSettings& settings)
    {
        return settingOr<bool>(settings, kUtilitySettingCameraMotionBlur, true) || settingOr<bool>(settings, kUtilitySettingTransformMotionBlur, true) || settingOr<bool>(settings, kUtilitySettingDeformationMotionBlur, true);
    }
} // anon namespace

CameraUtilFraming
framing(const Request& request)
{
    const GfRect2i data(GfVec2i(0, 0), request.width, request.height);
    const float left = static_cast<float>(request.overscanLeft);
    const float top = static_cast<float>(request.overscanTop);
    const float right = static_cast<float>(request.width - request.overscanRight);
    const float bottom = static_cast<float>(request.height - request.overscanBottom);

    if ((right <= left) || (bottom <= top)) {
        return CameraUtilFraming(data);
    }

    return CameraUtilFraming(GfRange2f(GfVec2f(left, top), GfVec2f(right, bottom)), data);
}

std::shared_ptr<const MtlxColour>
mtlxColourOf(const Project* project)
{
    if (!project) {
        return std::shared_ptr<const MtlxColour>();
    }
    const ProjectColorManagementPtr colour = project->getColorManagement();
    if (!colour) {
        return MtlxColour::shared(OCIO_NAMESPACE::ConstConfigRcPtr(), std::string());
    }

    return MtlxColour::shared(colour->getConfig(), project->getWorkingColorSpace());
}

GfVec2d
shutterInterval(const Request& request)
{
    if (request.renderer != kRenderDelegateUtilityId) {
        return GfVec2d(0.);
    }
    const RendererSettings settings = requestSettings(request);
    const double open = request.shutterOpen;
    const double close = request.shutterClose;
    if (!(close > open) || !utilityBlurs(settings)) {
        return GfVec2d(0.);
    }

    return GfVec2d(open, close);
}

bool
cameraMotionBlur(const Request& request)
{
    const GfVec2d shutter = shutterInterval(request);

    return (shutter[1] > shutter[0]) && settingOr<bool>(requestSettings(request), kUtilitySettingCameraMotionBlur, true);
}

namespace {
    CameraUtilConformWindowPolicy
    windowPolicy(FitModeEnum fit)
    {
        switch (fit) {
        case eFitModeFill:
            return CameraUtilCrop;
        case eFitModeHorizontal:
            return CameraUtilMatchHorizontally;
        case eFitModeVertical:
            return CameraUtilMatchVertically;
        case eFitModeExpand:
            return CameraUtilFit;
        }

        return CameraUtilFit;
    }
} // anon namespace

bool
cameraFrustum(const UsdStageRefPtr& stage,
              const SdfPath& cameraPath,
              UsdTimeCode time,
              double aspect,
              FitModeEnum fit,
              GfFrustum* frustum,
              std::string* error)
{
    const UsdPrim prim = stage ? stage->GetPrimAtPath(cameraPath) : UsdPrim();
    const UsdGeomCamera camera(prim);

    if (!camera) {
        *error = "No camera at " + cameraPath.GetString() + " on the input scene.";

        return false;
    }
    GfCamera gfCamera = camera.GetCamera(time);
    CameraUtilConformWindow(&gfCamera, windowPolicy(fit), aspect);
    *frustum = gfCamera.GetFrustum();

    return true;
}

void
setEngineCamera(UsdImagingGLEngine* engine,
                const EngineCamera& view,
                bool* throughCamera)
{
    engine->SetRenderBufferSize(GfVec2i(view.width, view.height));
    CameraUtilFraming framing = view.framing.IsValid() ? view.framing : CameraUtilFraming(GfRect2i(GfVec2i(0, 0), view.width, view.height));
    // The framing's aspect, its pixels' included, is the frustum's, which conforming to it then
    // leaves as it is: the format's pixels, or a proxy's rounded size, can make it other than the
    // display window's width over its height.
    const GfVec2f shown = framing.displayWindow.GetSize();
    framing.pixelAspectRatio = (float)(view.frustum.ComputeAspectRatio() * shown[1] / shown[0]);
    if (view.camera.IsEmpty()) {
        const GfMatrix4d viewMatrix = view.frustum.ComputeViewMatrix();
        const GfMatrix4d projection = view.frustum.ComputeProjectionMatrix();
        if (*throughCamera) {
            engine->SetCameraPath(SdfPath());
            engine->SetOverrideWindowPolicy(std::nullopt);
            // The scene-index task controller points its tasks back at the free camera only when
            // its matrices change, and they may be the ones it last rendered through: moved off
            // them first, the tasks would otherwise keep the empty path, with no camera to draw or
            // light by.
            engine->SetCameraState(viewMatrix * GfMatrix4d(1.).SetTranslate(GfVec3d(1., 0., 0.)), projection);
            *throughCamera = false;
        }
        engine->SetFraming(framing);
        engine->SetCameraState(viewMatrix, projection);

        return;
    }
    engine->SetFraming(framing);
    engine->SetOverrideWindowPolicy(windowPolicy(view.fit));
    engine->SetCameraPath(view.camera);
    *throughCamera = true;
}

std::vector<SdfPath>
cameraPaths(const UsdStageRefPtr& stage)
{
    std::vector<SdfPath> paths;

    if (!stage) {
        return paths;
    }
    for (const UsdPrim& prim : stage->Traverse()) {
        if (prim.IsA<UsdGeomCamera>()) {
            paths.push_back(prim.GetPath());
        }
    }

    return paths;
}

bool
renderableCamera(const UsdStageRefPtr& stage,
                 const SdfPath& cameraPath,
                 std::string* error)
{
    const UsdPrim prim = stage ? stage->GetPrimAtPath(cameraPath) : UsdPrim();
    const std::string at = "The camera at " + cameraPath.GetString() + " on the input scene ";

    if (!UsdGeomCamera(prim)) {
        *error = "No camera at " + cameraPath.GetString() + " on the input scene.";

        return false;
    }
    if (!prim.IsDefined()) {
        *error = at + "is not defined.";

        return false;
    }
    if (!prim.IsActive()) {
        *error = at + "is inactive.";

        return false;
    }
    if (!prim.IsLoaded()) {
        *error = at + "is not loaded.";

        return false;
    }
    if (prim.IsInstanceProxy()) {
        *error = at + "is inside an instance.";

        return false;
    }

    return true;
}

std::uint32_t
primPathHash(const std::string& path)
{
    return CryptomatteSupport::hashName(path);
}

float
hashToFloat(std::uint32_t hash)
{
    return CryptomatteSupport::hashToFloat(hash);
}

namespace {
    /**
     * The thread of request's delegate, after dropping the owner's engine on the other one; null with
     * *error naming the delegate when it is not installed or cannot render here, before any engine or
     * GL work.
     **/
    RenderThread*
    routeRequest(const Request& request,
                 std::string* error)
    {
        const std::string renderer = request.renderer.empty() ? std::string(kRenderDelegateStormId) : request.renderer;
        const std::string unavailable = RenderDelegates::unavailableMessage(renderer);

        if (!unavailable.empty()) {
            *error = unavailable;

            return nullptr;
        }
        const bool storm = RenderDelegates::isStorm(renderer);
        RenderThread& other = storm ? RenderThread::cpu() : RenderThread::storm();
        const void* owner = request.owner;
        (void)other.post([&other, owner]() { other.releaseEngine(owner); }, false);

        return storm ? &RenderThread::storm() : &RenderThread::cpu();
    }

    /**
     * Polls request's abort callback into *cancel while the render thread runs the request, and
     * once now, so a request aborted while it was queued renders nothing. The callback runs on the
     * calling thread only: Natron's abort state is the calling render's, held in its thread.
     **/
    std::function<void()>
    pollAborted(const Request& request,
                RenderCancel* cancel)
    {
        if (!request.aborted) {
            return std::function<void()>();
        }
        const std::function<void()> poll = [&request, cancel]() {
            if (request.aborted()) {
                cancel->request();
            }
        };
        poll();

        return poll;
    }

    // Waits for thread's queue to drain, then reads how many engines it holds.
    std::size_t
    drainedEngineCount(RenderThread& thread)
    {
        // Runs nothing if the thread never started, in which case there is no engine.
        std::promise<void> drained;
        std::future<void> done = drained.get_future();
        if (thread.post([&drained]() { drained.set_value(); }, false)) {
            done.wait();
        }

        return thread.engineCount();
    }
} // anon namespace

std::optional<LiveStatus>
liveStatus(const void* owner)
{
    const std::lock_guard<std::mutex> lock(gLiveStatusMutex);
    const std::map<const void*, LiveEntry>::const_iterator found = gLiveStatus.find(owner);
    if (found == gLiveStatus.end()) {
        return std::nullopt;
    }

    return found->second.status;
}

bool
anyLiveStatus()
{
    const std::lock_guard<std::mutex> lock(gLiveStatusMutex);

    return !gLiveStatus.empty();
}

bool
render(const Request& request,
       Result* result,
       std::string* error)
{
    const UtilityProfileHydraCall profiled("render", request.renderer, request.width, request.height);
    if (request.scene.isEmpty() || (request.width <= 0) || (request.height <= 0)) {
        *error = "Nothing to render.";

        return false;
    }
    RenderThread* routed = routeRequest(request, error);
    if (!routed) {
        return false;
    }
    RenderThread& thread = *routed;
    bool ok = false;
    RenderCancel cancel;
    cancel.setSource(request.abortedAnyThread);
    const std::function<void()> whileWaiting = pollAborted(request, &cancel);
    const int threadBudget = AppTLS::currentThreadBudget();
    const bool ran = thread.runAndWait([&]() {
        // The budget is the waiting caller's, and a delegate parallelising on this thread must see it.
        AppTLS::ThreadBudgetScope budget(threadBudget);
        const LiveTextureStore::ExportAbortScope exportAbort([&cancel]() { return cancel.abortExport(); });

        try {
            EngineEntry* entry = thread.renderEngine(request, &cancel, error);
            ok = entry && thread.frame(*entry, request.planes, &cancel, request.aovPixels ? &*request.aovPixels : nullptr, request.deepFlat, result, error);
            if (ok) {
                result->partial = entry->partial;
                result->samples = entry->samples;
                result->targetSamples = entry->targetSamples;
                result->engineLost = entry->engineLost;
                // Every window of a request copies the pass that found the loss: only the first may count it.
                entry->engineLost = false;
            }
        } catch (const std::exception& e) {
            *error = std::string("Hydra failed: ") + e.what();
            ok = false;
        }
    },
                                       error, whileWaiting);

    return ran && ok;
}

bool
withRender(const Request& request,
           const std::function<bool(RenderAccess& access, std::string* error)>& job,
           std::string* error)
{
    if (request.scene.isEmpty() || (request.width <= 0) || (request.height <= 0)) {
        *error = "Nothing to render.";

        return false;
    }
    RenderThread* routed = routeRequest(request, error);
    if (!routed) {
        return false;
    }
    if (!routed->usesGl()) {
        *error = "Only Storm renders into GL; " + request.renderer + "'s pixels are read back.";

        return false;
    }
    bool ok = false;
    RenderThread& thread = *routed;
    RenderCancel cancel;
    const std::function<void()> whileWaiting = pollAborted(request, &cancel);
    const bool ran = thread.runAndWait([&]() {
        try {
            EngineEntry* entry = thread.renderEngine(request, &cancel, error);
            if (entry) {
                EntryAccess access(thread, *entry);
                ok = job(access, error);
            }
        } catch (const std::exception& e) {
            *error = std::string("Storm failed: ") + e.what();
            ok = false;
        }
    },
                                       error, whileWaiting);

    return ran && ok;
}

bool
withContext(const std::function<void(const std::function<void*(const char*)>& getProcAddress)>& job,
            std::string* error)
{
    bool ok = false;
    RenderThread& thread = RenderThread::storm();

    const bool ran = thread.runAndWait([&]() {
        if (thread.ensureContext(error)) {
            ok = true;
            const std::function<void*(const char*)> getProcAddress = [&thread](const char* name) { return thread.getProcAddress(name); };
            job(getProcAddress);
        }
    },
                                       error);

    return ran && ok;
}

void
postToContext(std::function<void(const std::function<void*(const char*)>* getProcAddress)> job)
{
    RenderThread& thread = RenderThread::storm();

    (void)thread.post([&thread, job]() {
        const std::function<void*(const char*)> getProcAddress = [&thread](const char* name) { return thread.getProcAddress(name); };
        job(thread.makeCurrentIfMade() ? &getProcAddress : nullptr);
    },
                      false);
}

bool
renderWindow(const Request& request,
             const PlaneWindow& window,
             std::vector<float>* pixels,
             std::map<std::uint32_t, std::string>* primPaths,
             std::string* error)
{
    const UtilityProfileHydraCall profiled("window", request.renderer, request.width, request.height);
    if (request.scene.isEmpty() || (request.width <= 0) || (request.height <= 0)) {
        *error = "Nothing to render.";

        return false;
    }
    RenderThread* routed = routeRequest(request, error);
    if (!routed) {
        return false;
    }
    RenderThread& thread = *routed;
    bool ok = false;
    RenderCancel cancel;
    const std::function<void()> whileWaiting = pollAborted(request, &cancel);
    const int threadBudget = AppTLS::currentThreadBudget();
    const bool ran = thread.runAndWait([&]() {
        // The budget is the waiting caller's, and a delegate parallelising on this thread must see it.
        AppTLS::ThreadBudgetScope budget(threadBudget);
        const LiveTextureStore::ExportAbortScope exportAbort([&cancel]() { return cancel.abortExport(); });

        try {
            EngineEntry* entry = thread.renderEngine(request, &cancel, error);
            if (!entry) {
                return;
            }
            ok = thread.readWindow(*entry, window, pixels, error);
            if (ok && primPaths && (window.plane == ePlanePrimId)) {
                ok = thread.decodeIds(*entry, error);
                *primPaths = entry->primPaths;
            }
        } catch (const std::exception& e) {
            *error = std::string("Hydra failed: ") + e.what();
            ok = false;
        }
    },
                                       error, whileWaiting);

    return ran && ok;
}

bool
packsOnGpu()
{
    bool ok = false;
    RenderThread& thread = RenderThread::storm();

    const bool ran = thread.runAndWait([&]() {
        std::string error;
        ok = thread.ensureContext(&error) && thread.packAvailable(&error);
    },
                                       nullptr);

    return ran && ok;
}

#ifdef NATRON_HAVE_GPU
namespace {
    // What makes two requests the same frame of an owner, its window included.
    struct DeviceFrameKey {
        std::string renderer;
        U64 stackHash = 0;
        SceneMetadata metadata;
        U64 writeCount = 0;
        UsdTimeCode time;
        GfMatrix4d view;
        GfMatrix4d projection;
        int width = 0;
        int height = 0;
        CameraUtilFraming framing;
        SdfPath camera;
        FitModeEnum fit = eFitModeExpand;
        double pixelAspect = 1.;
        bool headlight = false;
        bool showRender = false;
        bool showProxy = false;
        bool showGuides = false;
        RendererSettings settings;
        GfVec2d shutter;
        std::vector<std::pair<double, GfFrustum>> cameraMotion;
        std::vector<SubSample> subSamples;

        bool operator==(const DeviceFrameKey& other) const
        {
            return (shutter == other.shutter) && (cameraMotion == other.cameraMotion) && (subSamples == other.subSamples) && (renderer == other.renderer) && (stackHash == other.stackHash) && (metadata == other.metadata) && (writeCount == other.writeCount) && (time == other.time) && (view == other.view) && (projection == other.projection) && (width == other.width) && (height == other.height) && (framing == other.framing) && (camera == other.camera) && (fit == other.fit) && (pixelAspect == other.pixelAspect) && (headlight == other.headlight) && (showRender == other.showRender) && (showProxy == other.showProxy) && (showGuides == other.showGuides) && (settings == other.settings);
        }
    };

    DeviceFrameKey
    deviceFrameKey(const Request& request)
    {
        DeviceFrameKey key;
        key.renderer = request.renderer.empty() ? std::string(kRenderDelegateStormId) : request.renderer;
        key.stackHash = request.scene.getStackHash();
        key.metadata = request.scene.getMetadata();
        key.writeCount = SceneWriteBarrier::getWriteCount();
        key.time = request.time;
        key.view = request.frustum.ComputeViewMatrix();
        key.projection = request.frustum.ComputeProjectionMatrix();
        key.width = request.width;
        key.height = request.height;
        key.framing = HydraRender::framing(request);
        key.camera = request.camera;
        key.fit = request.fit;
        key.pixelAspect = request.pixelAspect;
        key.headlight = request.headlight;
        key.showRender = request.showRender;
        key.showProxy = request.showProxy;
        key.showGuides = request.showGuides;
        key.settings = request.settings;
        for (const std::pair<const std::string, VtValue>& setting : rendererSettings(key.renderer)) {
            key.settings[setting.first] = setting.second;
        }
        key.shutter = HydraRender::shutterInterval(request);
        key.cameraMotion = request.cameraMotion;
        key.subSamples = request.subSamples;

        return key;
    }

    // An owner's last frame left on the device, which every strip of a region copies its window from.
    // The mutex is held across the render, so strips running at once wait for the one that renders.
    // Timed, so a waiter wakes as the render lets go rather than on its next abort poll: a playing
    // frame waits here for the one before it, and the device idles until the waiter wakes.
    struct DeviceFrame {
        std::timed_mutex mutex;
        bool valid = false;
        DeviceFrameKey key;
        // Whether the frame is a pass of a render still refining, and the request (Request::sequence) it was taken for.
        bool partial = false;
        std::uint64_t sequence = 0;
        int samples = -1;
        int targetSamples = -1;
        // Each plane is taken off the engine when a window first asks for it.
        UtilityDeviceResource film;
        UtilityDevicePicks depth;
        UtilityDevicePicks primId;
        std::shared_ptr<const UtilityDeviceIds> ids;
        std::map<std::uint32_t, std::string> primPaths;
        std::array<float, 8> depthFromWindow {};
        std::string warning;
        std::string info;
        std::string errors;
        std::string device;
    };

    using DeviceFrameSlot = std::pair<const void*, int>;

    std::mutex gDeviceFramesMutex;
    std::map<DeviceFrameSlot, std::shared_ptr<DeviceFrame>> gDeviceFrames;

    std::shared_ptr<DeviceFrame>
    deviceFrameOf(const void* owner,
                  int view)
    {
        const std::lock_guard<std::mutex> lock(gDeviceFramesMutex);
        std::shared_ptr<DeviceFrame>& frame = gDeviceFrames[DeviceFrameSlot(owner, view)];
        if (!frame) {
            frame = std::make_shared<DeviceFrame>();
        }

        return frame;
    }
} // anon namespace

bool
recordDeviceWindow(const Request& request,
                   const PlaneWindow& window,
                   gpu::GpuRecordContext& context,
                   const GpuImageView& output,
                   const RectI& outputRect,
                   Result* info,
                   std::string* error)
{
    const UtilityProfileHydraCall profiled("device_window", request.renderer, request.width, request.height);
    if (request.scene.isEmpty() || (request.width <= 0) || (request.height <= 0)) {
        *error = "Nothing to render.";

        return false;
    }
    const int width = window.x2 - window.x1;
    const int height = window.y2 - window.y1;
    if (((window.plane != ePlaneColor) && (window.plane != ePlaneDepth) && (window.plane != ePlanePrimId)) || !output.buffer || (width != outputRect.width()) || (height != outputRect.height()) || (window.nComps != output.nComps) || !output.bounds.contains(outputRect)) {
        *error = "USDRender's GPU output does not match the window it renders.";

        return false;
    }
    RenderThread* routed = routeRequest(request, error);
    if (!routed) {
        return false;
    }
    RenderThread& thread = *routed;
    if (thread.usesGl()) {
        *error = "Storm hands its pixels over through GL, not from a frame on the device.";

        return false;
    }
    const DeviceFrameKey key = deviceFrameKey(request);
    const std::shared_ptr<DeviceFrame> frame = deviceFrameOf(request.owner, request.view);
    UtilityDeviceResource film;
    UtilityDevicePicks picks;
    std::shared_ptr<const UtilityDeviceIds> ids;
    std::array<float, 8> depthFromWindow {};
    {
        // A strip waiting for the one that renders must still see its own abort.
        std::unique_lock<std::timed_mutex> frameLock(frame->mutex, std::defer_lock);
        {
            const utilityProfile::Span waitSpan("device_window_frame_wait");
            while (!frameLock.try_lock_for(std::chrono::milliseconds(5))) {
                if (request.aborted && request.aborted()) {
                    *error = "The render was cancelled while it waited for its frame.";

                    return false;
                }
            }
        }
        if (frame->valid) {
            frame->film.releaseIfLost();
            frame->depth.releaseIfLost();
            frame->primId.releaseIfLost();
        }
        // A pass of a refining frame is the frame only for the request it was taken for, or one that holds it: any other
        // request takes the engine on to its next pass, or to convergence when it does not refine, with every plane taken
        // again.
        const bool samePass = !frame->partial || (request.refine && (request.hold || ((request.sequence != 0) && (frame->sequence == request.sequence))));
        if (!frame->valid || !(frame->key == key) || !samePass) {
            // The engine's next frame goes into these films when nothing else holds them.
            frame->valid = false;
            frame->partial = false;
            frame->samples = -1;
            frame->targetSamples = -1;
            frame->film = UtilityDeviceResource();
            frame->depth = UtilityDevicePicks();
            frame->primId = UtilityDevicePicks();
            frame->ids.reset();
            frame->primPaths.clear();
        }
        const auto held = [&]() {
            switch (window.plane) {
            case ePlaneColor:
                return frame->film.device() != nullptr;
            case ePlaneDepth:
                return frame->depth.device() != nullptr;
            case ePlanePrimId:
                return (frame->primId.device() != nullptr) && frame->ids;
            case ePlaneNormal:
                break;
            }

            return false;
        };
        if (!held()) {
            bool ok = false;
            UtilityDeviceResource rendered;
            UtilityDevicePicks renderedPicks;
            std::shared_ptr<const UtilityDeviceIds> renderedIds;
            std::map<std::uint32_t, std::string> renderedPaths;
            std::array<float, 8> renderedDepth {};
            Result renderedInfo;
            RenderCancel cancel;
            const std::function<void()> whileWaiting = pollAborted(request, &cancel);
            const int threadBudget = AppTLS::currentThreadBudget();
            bool fellBack = false;
            bool renderedPartial = false;
            const std::chrono::steady_clock::time_point posted = utilityProfile::enabled() ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point();
            const bool ran = thread.runAndWait([&]() {
                utilityProfile::writeSpanSince("device_window_queued", posted);
                const utilityProfile::Span jobSpan("device_window_job");
                // The budget is the waiting caller's, and a delegate parallelising on this thread must see it.
                AppTLS::ThreadBudgetScope budget(threadBudget);
                const LiveTextureStore::ExportAbortScope exportAbort([&cancel]() { return cancel.abortExport(); });

                try {
                    EngineEntry* entry = thread.renderEngine(request, &cancel, error);
                    if (!entry) {
                        return;
                    }
                    renderedPartial = entry->partial;
                    const TfToken aov = (window.plane == ePlaneColor) ? HdAovTokens->color : (window.plane == ePlaneDepth) ? entry->depthAov
                                                                                                                           : HdAovTokens->primId;
                    HdRenderBuffer* buffer = entry->engine->GetAovRenderBuffer(aov);
                    if (!buffer) {
                        *error = entry->rendererName + " rendered no " + aov.GetString() + " AOV.";

                        return;
                    }
                    buffer->Resolve();
                    if (((int)buffer->GetWidth() != entry->width) || ((int)buffer->GetHeight() != entry->height)) {
                        *error = entry->rendererName + "'s " + aov.GetString() + " AOV is not the size asked for.";

                        return;
                    }
                    const VtValue resource = buffer->GetResource(false);
                    if (window.plane == ePlaneColor) {
                        if (!resource.IsHolding<UtilityDeviceResource>()) {
                            *error = entry->rendererName + " did not leave its frame on the GPU.";
                            fellBack = true;

                            return;
                        }
                        rendered = resource.UncheckedGet<UtilityDeviceResource>();
                    } else {
                        // Depth and ids too large for one binding are read back tile by tile, and those of a frame
                        // drawn on the CPU never reach the device: both render on the CPU, the colour staying here.
                        if (!resource.IsHolding<UtilityDevicePicks>()) {
                            *error = entry->rendererName + " did not leave its " + aov.GetString() + " on the GPU.";

                            return;
                        }
                        renderedPicks = resource.UncheckedGet<UtilityDevicePicks>();
                        if (window.plane == ePlaneDepth) {
                            const GfMatrix4d inverse = entry->projection.GetInverse();
                            for (int row = 0; row < 4; ++row) {
                                renderedDepth[(std::size_t)row] = (float)inverse[row][2];
                                renderedDepth[4 + (std::size_t)row] = (float)inverse[row][3];
                            }
                        } else {
                            const utilityProfile::Scope timed(utilityProfile::Stage::DecodeIds);
                            UsdImagingGLEngine* engine = entry->engine.get();
                            const auto hashOf = [engine, &renderedPaths](std::int32_t prim, std::int32_t instance) -> std::uint32_t {
                                SdfPath path;
                                if (!engine->DecodeIntersection(prim, instance, &path) || path.IsEmpty()) {
                                    return 0;
                                }
                                const std::uint32_t hash = HydraRender::primPathHash(path.GetString());
                                renderedPaths[hash] = path.GetString();

                                return hash;
                            };
                            if (!renderedPicks.resolveIds(hashOf, &renderedIds, error)) {
                                return;
                            }
                        }
                    }
                    renderedInfo.warning = entry->warning;
                    renderedInfo.info = entry->info;
                    renderedInfo.errors = entry->errors;
                    renderedInfo.device = entry->device;
                    renderedInfo.samples = entry->samples;
                    renderedInfo.targetSamples = entry->targetSamples;
                    ok = true;
                } catch (const std::exception& e) {
                    *error = std::string("Hydra failed: ") + e.what();
                    ok = false;
                }
            },
                                               error, whileWaiting);
            if (ran && fellBack) {
                rememberDeviceFallback(request.owner, request.settings);
            }
            if (!ran || !ok) {
                return false;
            }
            switch (window.plane) {
            case ePlaneColor:
                frame->film = rendered;
                break;
            case ePlaneDepth:
                frame->depth = renderedPicks;
                frame->depthFromWindow = renderedDepth;
                break;
            case ePlanePrimId:
                frame->primId = renderedPicks;
                frame->ids = renderedIds;
                frame->primPaths = std::move(renderedPaths);
                break;
            case ePlaneNormal:
                break;
            }
            frame->key = key;
            frame->partial = renderedPartial;
            frame->sequence = request.sequence;
            frame->samples = renderedInfo.samples;
            frame->targetSamples = renderedInfo.targetSamples;
            frame->warning = renderedInfo.warning;
            frame->info = renderedInfo.info;
            frame->errors = renderedInfo.errors;
            frame->device = renderedInfo.device;
            frame->valid = true;
        }
        film = frame->film;
        picks = (window.plane == ePlaneDepth) ? frame->depth : frame->primId;
        ids = frame->ids;
        depthFromWindow = frame->depthFromWindow;
        info->warning = frame->warning;
        info->info = frame->info;
        info->errors = frame->errors;
        info->device = frame->device;
        info->partial = frame->partial;
        info->samples = frame->samples;
        info->targetSamples = frame->targetSamples;
        if (window.plane == ePlanePrimId) {
            info->primPaths = frame->primPaths;
        }
    }
    // A record context belongs to the thread that made it, so the copy is recorded here, not on the render thread.
    const gpu::GpuDevice* device = (window.plane == ePlaneColor) ? film.device() : picks.device();
    if (device != &context.device()) {
        *error = "Natron Utility rendered on another GPU than the one its output is on.";

        return false;
    }
    if ((width <= 0) || (height <= 0)) {
        return true;
    }
    const std::int64_t origin = (std::int64_t)(output.byteOffset / sizeof(float)) + ((std::int64_t)(outputRect.y1 - output.bounds.y1) * output.rowStrideFloats) + (std::int64_t)(outputRect.x1 - output.bounds.x1) * output.nComps;
    const utilityProfile::Span copySpan("device_window_copy");
    const gpu::GpuStatus status = (window.plane == ePlaneColor)
        ? film.recordWindow(context, window.x1, window.y1, window.x2, window.y2, window.nComps, *output.buffer, (std::uint64_t)origin, (std::uint32_t)output.rowStrideFloats)
        : picks.recordWindow(context, window.x1, window.y1, window.x2, window.y2, window.nComps, *output.buffer, (std::uint64_t)origin, (std::uint32_t)output.rowStrideFloats, depthFromWindow, (window.plane == ePlanePrimId) ? ids : std::shared_ptr<const UtilityDeviceIds>());
    if (!status) {
        *error = "Natron Utility's frame could not be copied on the GPU: " + status.message;

        return false;
    }

    return true;
} // recordDeviceWindow
#endif // NATRON_HAVE_GPU

#ifdef NATRON_HAVE_GPU
bool
deviceFrameFellBack(const void* owner,
                    std::uint64_t generation,
                    std::uint64_t budget,
                    const std::string& device)
{
    const std::lock_guard<std::mutex> lock(gDeviceFallbacksMutex);
    const std::map<const void*, DeviceFallback>::const_iterator found = gDeviceFallbacks.find(owner);

    return (found != gDeviceFallbacks.end()) && (found->second.generation == generation) && (found->second.budget == budget) && (found->second.device == device);
}
#endif

namespace {
    void
    releaseDeviceState(const void* owner)
    {
#ifdef NATRON_HAVE_GPU
    {
        const std::lock_guard<std::mutex> lock(gDeviceFramesMutex);
        gDeviceFrames.erase(gDeviceFrames.lower_bound(DeviceFrameSlot(owner, std::numeric_limits<int>::min())),
                            gDeviceFrames.upper_bound(DeviceFrameSlot(owner, std::numeric_limits<int>::max())));
    }
    forgetDeviceFallback(owner);
#else
        (void)owner;
#endif
    }
} // anon namespace

void
release(const void* owner)
{
    releaseDeviceState(owner);
    RenderThread& storm = RenderThread::storm();
    RenderThread& cpu = RenderThread::cpu();

    (void)storm.post([&storm, owner]() { storm.releaseEngine(owner); }, false);
    (void)cpu.post([&cpu, owner]() { cpu.releaseEngine(owner); }, false);
}

void
forget(const void* owner)
{
    releaseDeviceState(owner);
    RenderThread& storm = RenderThread::storm();
    RenderThread& cpu = RenderThread::cpu();

    (void)storm.post([&storm, owner]() { storm.forgetOwner(owner); }, false);
    (void)cpu.post([&cpu, owner]() { cpu.forgetOwner(owner); }, false);
}

void
pauseRefining(const void* owner)
{
    RenderThread& cpu = RenderThread::cpu();

    // The engines are the thread's alone: queued behind a pass in flight, the pause lands once that pass returns.
    (void)cpu.post([&cpu, owner]() { cpu.pauseRefining(owner); }, false);
}

bool
enginePaused(const void* owner)
{
    RenderThread& cpu = RenderThread::cpu();
    std::promise<bool> read;
    std::future<bool> done = read.get_future();

    return cpu.post([&cpu, owner, &read]() { read.set_value(cpu.enginePaused(owner)); }, false) && done.get();
}

void
releaseAll()
{
#ifdef NATRON_HAVE_GPU
    {
        const std::lock_guard<std::mutex> lock(gDeviceFramesMutex);
        gDeviceFrames.clear();
    }
    {
        // The memory given back may be what the delegates fell back for.
        const std::lock_guard<std::mutex> lock(gDeviceFallbacksMutex);
        gDeviceFallbacks.clear();
    }
#endif
    RenderThread& thread = RenderThread::storm();
    RenderThread& cpu = RenderThread::cpu();

    (void)thread.post([&thread]() { thread.releaseAllEngines(); }, false);
    (void)cpu.post([&cpu]() { cpu.releaseUtilityGpu(); }, false);
}

void
releaseAllGpuMemory()
{
    releaseAll();
#ifdef NATRON_HAVE_GPU
    ProgressiveRender::releaseAllGpu();
    // Queued behind releaseAll()'s job, so the pool is trimmed after the engines gave their buffers back.
    (void)RenderThread::cpu().post([]() {
        if (GpuContext* gpu = appPTR ? appPTR->getGpuContext() : nullptr) {
            gpu->releaseIdleMemory();
        }
    },
                                   false);
#endif
}

void
setRendererSettings(const std::string& renderer,
                    const std::map<std::string, VtValue>& settings)
{
    std::lock_guard<std::mutex> lock(gSettingsMutex);

    if (settings.empty()) {
        gSettings.erase(renderer);
    } else {
        gSettings[renderer] = settings;
    }
}

void
setRenderStatsForTests(const std::string& renderer,
                       const VtDictionary& stats)
{
    std::lock_guard<std::mutex> lock(gSettingsMutex);

    if (stats.empty()) {
        gTestStats.erase(renderer);
    } else {
        gTestStats[renderer] = stats;
    }
}

void
setMoonRayEngineNeverReadyForTests(bool neverReady)
{
    gMoonRayStuckStatus = neverReady ? kMoonRayWaitingForEngine : nullptr;
}

void
setMoonRaySessionSilentForTests(bool silent)
{
    gMoonRayStuckStatus = silent ? "Connected" : nullptr;
}

void
setMoonRaySceneLoadingForTests(bool loading)
{
    gMoonRayStuckStatus = loading ? kMoonRayLoadingScene : nullptr;
}

void
setNoProgressLimit(std::chrono::milliseconds limit)
{
    gNoProgressLimitMs.store(std::max<long long>(0, (long long)limit.count()));
}

std::chrono::milliseconds
getNoProgressLimit()
{
    return noProgressLimit();
}

bool
runWatchedForTests(const std::string& renderer,
                   const std::function<bool(const std::function<void()>& progressed, const std::function<bool()>& stopped)>& task,
                   const std::function<bool()>& aborted,
                   std::string* error)
{
    RenderThread& thread = RenderThread::cpu();
    Request request;
    request.aborted = aborted;
    RenderCancel cancel;
    const std::function<void()> whileWaiting = pollAborted(request, &cancel);
    bool ok = false;
    std::string failure;
    const bool ran = thread.runAndWait([&]() {
        ok = thread.watchedForTests(renderer, &cancel, task);
        if (!ok) {
            failure = cancel.requested() ? "The " + renderer + " render was cancelled." : "The " + renderer + " render failed.";
        }
    },
                                       &failure, whileWaiting);
    if (error && !(ran && ok)) {
        *error = failure;
    }

    return ran && ok;
}

bool
engineAovSettings(const void* owner,
                  const std::string& aov,
                  VtDictionary* settings)
{
    for (RenderThread* thread : { &RenderThread::storm(), &RenderThread::cpu() }) {
        std::promise<bool> read;
        std::future<bool> done = read.get_future();
        if (thread->post([thread, owner, &aov, settings, &read]() { read.set_value(thread->engineAovSettings(owner, TfToken(aov), settings)); }, false) && done.get()) {
            return true;
        }
    }

    return false;
}

void
setPurposes(UsdImagingGLEngine* engine,
            const std::string& renderer,
            bool showRender,
            bool showProxy,
            bool showGuides,
            UsdImagingGLRenderParams* params)
{
    params->showRender = showRender;
    params->showProxy = showProxy;
    params->showGuides = showGuides;
    if (renderer != kRenderDelegateUtilityId) {
        return;
    }

    VtTokenArray shown(1, HdRenderTagTokens->geometry);

    if (showGuides) {
        shown.push_back(HdRenderTagTokens->guide);
    }
    if (showProxy) {
        shown.push_back(HdRenderTagTokens->proxy);
    }
    if (showRender) {
        shown.push_back(HdRenderTagTokens->render);
    }
    engine->SetRendererSetting(TfToken(kRenderDelegateUtilityShownTagsSetting), VtValue(shown));
    params->showRender = true;
    params->showProxy = true;
    params->showGuides = true;
}

bool
engineSetting(const void* owner,
              const std::string& key,
              VtValue* value)
{
    for (RenderThread* thread : { &RenderThread::storm(), &RenderThread::cpu() }) {
        // Posted without starting a thread that never ran, which holds no engine.
        std::promise<bool> read;
        std::future<bool> done = read.get_future();
        if (thread->post([thread, owner, &key, value, &read]() { read.set_value(thread->engineSetting(owner, TfToken(key), value)); }, false) && done.get()) {
            return true;
        }
    }

    return false;
}

bool
setEngineSetting(const void* owner,
                 const std::string& key,
                 const VtValue& value)
{
    for (RenderThread* thread : { &RenderThread::storm(), &RenderThread::cpu() }) {
        // Posted without starting a thread that never ran, which holds no engine.
        std::promise<bool> set;
        std::future<bool> done = set.get_future();
        if (thread->post([thread, owner, &key, &value, &set]() { set.set_value(thread->setEngineSetting(owner, TfToken(key), value)); }, false) && done.get()) {
            return true;
        }
    }

    return false;
}

void
releaseAllCpuEngines()
{
    RenderThread& thread = RenderThread::cpu();

    (void)thread.post([&thread]() { thread.releaseAllEngines(); }, false);
}

bool
releaseAllCpuEnginesAndWait(int timeoutMs)
{
    RenderThread& thread = RenderThread::cpu();
    // Shared with the job, which outlives a wait that times out.
    std::shared_ptr<std::promise<void>> released = std::make_shared<std::promise<void>>();
    std::future<void> done = released->get_future();

    const auto job = [&thread, released]() {
        // Set however the release ends, a throw included, so the wait reports it rather than
        // running out.
        struct SetOnExit {
            std::promise<void>& promise;
            ~SetOnExit() { promise.set_value(); }
        } setOnExit { *released };
        thread.releaseAllEngines();
    };

    typedef std::chrono::steady_clock Clock;
    const Clock::time_point deadline = Clock::now() + std::chrono::milliseconds(std::max(0, timeoutMs));
    // A thread that never started holds no engine.
    if (thread.post(job, false) && (done.wait_until(deadline) != std::future_status::ready)) {
        return false;
    }
    // The engines released or left by cancelled renders end their sessions on the reaper, MoonRay's render
    // processes included, and must be gone before the teardown goes on.
    const long long left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();

    return waitForReapedEngines((int)std::max(0LL, left));
}

bool
waitForReapedEngines(int timeoutMs)
{
    return EngineReaper::instance().waitIdle(timeoutMs);
}

void
setMemoryBudget(std::size_t bytes)
{
    gMemoryBudget = bytes;
}

std::size_t
getMemoryBudget()
{
    return gMemoryBudget.load();
}

std::size_t
getEngineCount()
{
    return drainedEngineCount(RenderThread::storm());
}

std::size_t
getCpuEngineCount()
{
    return drainedEngineCount(RenderThread::cpu());
}

int
getCyclesThreads()
{
    return CyclesThreads::instance().count();
}

std::uint64_t
getEngineBuildCount()
{
    return gEngineBuilds.load();
}

std::uint64_t
getMemoryTerminationCount()
{
    return gMemoryTerminations.load();
}

StartupTiming
getStartupTiming()
{
    StartupTiming timing;
    timing.reaperSeconds = gStartupReaperSeconds.load(std::memory_order_relaxed);
    timing.engineSeconds = gStartupEngineSeconds.load(std::memory_order_relaxed);
    timing.firstPassSeconds = gStartupFirstPassSeconds.load(std::memory_order_relaxed);
    const int bits = gStartupCancelBits.load(std::memory_order_relaxed);
    timing.cancelRequestedByReaperEnd = (bits & 1) != 0;
    timing.cancelRequestedByEngineEnd = (bits & 2) != 0;
    timing.cancelRequestedByFirstPassEnd = (bits & 4) != 0;
    return timing;
}

int
getReaperWaiterCount()
{
    return gReaperWaiters.load();
}

bool
buildCpuEngineForTests(const std::string& renderer,
                       std::string* error)
{
    const bool cycles = CyclesAovs::isCycles(renderer);
    int threads = 0;
    if (cycles && !CyclesThreads::instance().open(&threads)) {
        *error = "a Cycles session lives under another thread count";

        return false;
    }
    UsdImagingGLEngine::Parameters parameters;
    parameters.rendererPluginId = TfToken(renderer);
    parameters.gpuEnabled = false;
    TfErrorMark mark;
    EnginePtr engine = newEngine(parameters, cycles, threads, false, false, true, false);
    ++gEngineBuilds;
    if (engine->GetCurrentRendererId() != TfToken(renderer)) {
        *error = "the renderer " + renderer + " could not be started";
        mark.Clear();

        return false;
    }

    return true;
}

void
setStormSubSampleHook(const std::function<void(std::size_t)>& hook)
{
    const std::lock_guard<std::mutex> l(gStormSubSampleHookMutex);
    gStormSubSampleHook = hook;
}

std::uint64_t
getEngineRenderCount()
{
    return gEngineRenders.load();
}

std::uint64_t
getMoonRayProgressReads()
{
    return gMoonRayProgressReads.load();
}

void
toSaturatedHalves(const float* from,
                  GfHalf* to,
                  std::size_t count)
{
#if defined(__x86_64__)
    static const bool f16c = []() {
        __builtin_cpu_init();
        return __builtin_cpu_supports("avx") && __builtin_cpu_supports("f16c");
    }();
    if (f16c) {
        saturatedHalvesF16c(from, to, count);

        return;
    }
#endif
    saturatedHalvesScalar(from, to, count);
}

void
setStormTranslucentIds(bool enabled)
{
    gStormTranslucentIds = enabled;
}

std::string
contextDescription(std::string* error)
{
    std::string description;
    RenderThread& thread = RenderThread::storm();

    const bool ran = thread.runAndWait([&]() {
        if (thread.ensureContext(error)) {
            description = thread.contextDescription();
        }
    },
                                       error);

    return ran ? description : std::string();
}

bool
ProgressiveRender::View::operator==(const View& other) const
{
    return (width == other.width) && (height == other.height) && (time == other.time) && (showRender == other.showRender) && (showProxy == other.showProxy) && (showGuides == other.showGuides) && (headlight == other.headlight) && (frustum.ComputeViewMatrix() == other.frustum.ComputeViewMatrix()) && (frustum.ComputeProjectionMatrix() == other.frustum.ComputeProjectionMatrix()) && (camera == other.camera) && (fit == other.fit) && (pixelAspect == other.pixelAspect);
}

namespace {
    // Pixels [first, first + count) of a mapped colour AOV as a Frame's rgba holds them.
    void
    colourHalvesOf(const MappedAov& color,
                   std::size_t first,
                   std::size_t count,
                   GfHalf* to)
    {
        if (color.format() == HdFormatFloat16Vec4) {
            std::memcpy(to, color.pixel(first), count * 4 * sizeof(GfHalf));

            return;
        }
        if (color.format() == HdFormatFloat32Vec4) {
            toSaturatedHalves(reinterpret_cast<const float*>(color.pixel(first)), to, count * 4);

            return;
        }
        const HdFormat componentFormat = HdGetComponentFormat(color.format());
        const std::size_t components = HdGetComponentCount(color.format());
        const std::size_t componentSize = HdDataSizeOfFormat(componentFormat);
        for (std::size_t i = 0; i < count; ++i) {
            const unsigned char* at = color.pixel(first + i);
            float c[4] = { 0.f, 0.f, 0.f, 1.f };
            for (std::size_t k = 0; (k < components) && (k < 4); ++k) {
                c[k] = componentToFloat(componentFormat, at + k * componentSize);
            }
            for (int k = 0; k < 4; ++k) {
                to[i * 4 + k] = saturatedHalf(c[k]);
            }
        }
    }

    // How often the worker reads a refining delegate's progress, and publishes its pixels if they
    // gained samples.
    const std::chrono::milliseconds kRefinePoll(50);
    // A restart waits for this long without an edit, but no longer than kRestartMaxWait after the
    // first edit it waits on.
    const std::chrono::milliseconds kRestartQuiet(20);
    const std::chrono::milliseconds kRestartMaxWait(100);
    // How long a converged delegate may hold a sample count short of the cap: an adaptive sampler
    // stops early.
    const std::chrono::milliseconds kConvergedStall(1000);
    // The niceness of the worker, which the threads the delegate starts from it inherit.
    const int kRefineNice = 10;

    std::mutex gPassHookMutex;
    std::function<void()> gPassHook;
    std::function<void()> gSnapshotHook;

    // The workers alive and the ProgressiveRenders alive: the workers beyond those are the
    // detached ones still ending. Never destroyed, as a worker may end during static destruction.
    struct WorkerCounts {
        std::mutex mutex;
        std::condition_variable ended;
        int workers = 0;
        int renders = 0;
    };

    WorkerCounts&
    workerCounts()
    {
        static WorkerCounts* counts = new WorkerCounts;

        return *counts;
    }

    // Every ProgressiveRender alive, for the GPU releases that reach them all.
    std::mutex gProgressivesMutex;
    std::set<ProgressiveRender::Implementation*> gProgressives;

    void
    lowerThreadPriority()
    {
        (void)setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), kRefineNice);
    }

    /**
     * Whether an engine of the delegate id lights the view from the camera when on asks it to:
     * HdxTaskController makes the light a simpleLight or distantLight sprim, and MoonRay may make
     * neither, when it renders the stage's lights instead, saying so once. May make a MoonRay
     * delegate, once, to read its types.
     **/
    bool
    headlightFor(const std::string& id,
                 bool on)
    {
        if (!on || !MoonRayAovs::isMoonRay(id)) {
            return on;
        }
        const TfTokenVector& types = MoonRayAovs::supportedPrimTypes();
        for (const TfToken& type : types) {
            if ((type == HdPrimTypeTokens->distantLight) || (type == HdPrimTypeTokens->simpleLight)) {
                return true;
            }
        }
        static std::atomic<bool> warned { false };
        if (!warned.exchange(true)) {
            qWarning("MoonRay has no distant light to light the view from the camera: it renders the stage's lights instead.");
        }

        return false;
    }
} // anon namespace

struct ProgressiveRender::Implementation {
    typedef std::chrono::steady_clock Clock;

    StageLock stageLock;
    const std::function<bool(SceneStageSnapshot*)> snapshotOf;
    const std::function<void()> listener;
    // setDeviceColor()'s; readFrame() reads it without mutex.
    std::atomic<bool> deviceColor { false };
    SceneWriteBarrier::ParticipantId participant = 0;

    // Held by the worker through each call of what the caller owns: stageLock, snapshotOf,
    // listener and threadsOf. The destructor sets detached under it, after which the worker calls
    // none of them, as the caller may be gone. Taken before stageLock and mutex.
    std::mutex callerMutex;
    bool detached = false;

    // Guards the requests, the status and the frame; never held while taking stageLock.
    mutable std::mutex mutex;
    std::condition_variable wake;
    std::string renderer;
    std::function<int()> threadsOf;
    View view;
    bool hasView = false;
    int maxSamples = 0;
    // The settings of the stage's render settings prim for the renderer (setSettings()).
    RendererSettings settings;
    // The colour MaterialX constants are converted into (setMtlxColour()).
    std::shared_ptr<const MtlxColour> mtlxColour;
    bool stopped = false;
    // cancel() was asked under generation cancelledGeneration; an edit since starts a render again.
    bool cancelled = false;
    std::uint64_t cancelledGeneration = 0;
    bool quit = false;
    // A barrier write waits for the worker to park; parkedReport is the report still to make.
    bool parkAsked = false;
    std::function<void()> parkedReport;
    // quit, read without the mutex by a texture export the pass is waiting on.
    std::atomic<bool> quitting { false };
    // Bumped by each change that makes the engine again, read without the mutex by a texture
    // export the pass is waiting on: the new engine syncs every material afresh, so the export
    // cut short is asked for again.
    std::atomic<std::uint64_t> engineChanges { 0 };
    // Bumped by each edit; a pass begun under another is not published.
    std::uint64_t generation = 0;
    bool pending = false;
    // Every edit pending raised the cap and did nothing else.
    bool pendingCapRaise = false;
    Clock::time_point firstPending;
    Clock::time_point lastPending;
    Status status;
    std::shared_ptr<const Frame> frame;
    int defaultMaxSamples = 0;
    SceneDrawFilter::Rules drawRules;
    bool renderEverything = false;
    // Bumped by each change of what the filter is to draw by.
    std::uint64_t drawEdits = 0;

    // The worker's; engineMutex guards them against pick() and barrier writes. The stage is made
    // on the first pass and kept until the worker ends, as an engine binds the first stage it
    // renders for good; declared ahead of the engine, which is subscribed to its notices.
    std::mutex engineMutex;
    std::unique_ptr<SceneStage> workerStage;
    EnginePtr engine;
    std::string engineRenderer;
    // The settings the engine was made under, and the AOV its depth is read from.
    RendererSettings engineSettings;
    // The renderInstanceIds of the engine's MtlxSceneIndex instances and the cacheKey() of the
    // colour they convert into.
    std::vector<std::string> engineMtlxIds;
    std::string engineMtlxKey;
    double engineMtlxFrame = 1.0;
    TfToken depthAov;
    std::string rendererName;
    std::string failedRenderer;
    // Bumped by each edit of the scene or the settings, and the count a failure happened under: a
    // later edit may be what the delegate needed, while a resize or an orbit changes nothing it failed on.
    std::uint64_t sceneEdits = 0;
    std::uint64_t failedEdits = 0;
    // What the worker's current iteration is about, for a failure that escapes it.
    std::string workingRenderer;
    std::uint64_t workingEdits = 0;
    TfToken samplesKey;
    int appliedCap = 0;
    // The engine's filter, null if its delegate's render index has none, and the drawEdits its
    // rules are of.
    SceneDrawFilter::WeakPtr drawFilter;
    std::uint64_t appliedDrawEdits = 0;
    // The display overrides set, under mutex, and those the engine's filter holds, under engineMutex.
    std::shared_ptr<const SceneDisplayOverrides> displayOverrides;
    std::shared_ptr<const SceneDisplayOverrides> appliedOverrides;
    // Whether the engine has the headlight that stands in for the scene's lights while the rules
    // hide every one, as Storm's viewer lights such a scene.
    bool headlit = false;
    // An engine made again because its delegate did not show a restart starts with the headlight
    // its predecessor had. Its filter learns the stage's lights only in its first render, so finding
    // the headlight missing after that pass would restart the render; that restart may come too
    // soon after the delegate starts for its counts to show it, which makes the engine again, and
    // so on without end on a loaded machine.
    bool carriedHeadlight = false;
    // The view's headlight the engine rendered with, which decides its enableSceneLights.
    bool engineViewHeadlight = false;
    bool engineLightsKnown = false;
    bool paused = false;
    // StopRenderer() stopped the delegate's threads for an edit, or for stop() where it cannot
    // pause; the next pass restarts them.
    bool rendererStopped = false;
    View engineView;
    bool engineHasView = false;
    bool engineThroughCamera = false;
    // The count the engine's Cycles session was opened under, and the one the worker last asked
    // CyclesThreads for, -1 before it asked.
    int engineThreads = 0;
    int askedThreads = -1;
    int cyclesHolder = 0;
    // The stage's rate the engine first rendered at, 0 before: see cyclesRateMoved().
    double engineTimeCodesPerSecond = 0.;
    // What releaseGpu() and releaseLostGpu() asked of the worker, under mutex.
    bool gpuReleaseAsked = false;
    bool lostGpuReleaseAsked = false;

    std::thread worker;

    Implementation(const StageLock& stageLock_,
                   const std::function<bool(SceneStageSnapshot*)>& snapshot_,
                   const std::function<void()>& listener_)
        : stageLock(stageLock_)
        , snapshotOf(snapshot_)
        , listener(listener_)
    {
    }

    // Under mutex.
    SceneDrawFilter::Rules drawTarget() const
    {
        return renderEverything ? SceneDrawFilter::Rules() : drawRules;
    }

    // Under mutex.
    void drawEdited()
    {
        ++drawEdits;
        ++sceneEdits;
        edited();
    }

    /**
     * Whether the engine needs the headlight: the stage has lights and the rules keep all of them
     * from Hydra. The task controller's own lights reach the filter too, and only the stage's
     * count, or adding the headlight would take it away again. stage is the worker's; under
     * engineMutex. The filter knows the stage's lights once a render has synced them.
     **/
    bool wantsHeadlight(const UsdStageRefPtr& stage) const
    {
        const SceneDrawFilter* filter = get_pointer(drawFilter);

        return filter && filter->hidesEveryLight([&stage](const SdfPath& light) {
            return bool(stage->GetPrimAtPath(light));
        });
    }

    // Under engineMutex.
    void applyHeadlight(bool on,
                        const View& v)
    {
        if (on) {
            setHeadlight(engine.get(), v.frustum.ComputeViewInverse());
        } else {
            engine->SetLightingState(GlfSimpleLightVector(), GlfSimpleMaterial(), GfVec4f(0.f, 0.f, 0.f, 1.f));
        }
        headlit = on;
    }

    // Under mutex.
    void edited()
    {
        pendingCapRaise = false;
        ++generation;
        const Clock::time_point now = Clock::now();
        if (!pending) {
            firstPending = now;
        }
        pending = true;
        lastPending = now;
        wake.notify_all();
    }

    // Must not throw: it ends the worker. The engine's stage scene index stays subscribed to the
    // stage's notices until it is gone, its destructor does not revoke them and delivery holds no
    // reference to it, so it may only die while no edit of the stage can be under way: the
    // worker's stage is edited only by the worker, which is here, and its shared file layers only
    // by a barrier write, which waits for the worker to park, as it does nowhere in here. So the
    // engine dies after engineMutex is let go: its destructor waits for the engine lifecycle
    // section, which pick() and a write's quiesce must not wait out behind engineMutex.
    void dropEngine()
    {
        EnginePtr dropped;
        {
            std::lock_guard<std::mutex> l(engineMutex);
            if (engine && !rendererStopped && engine->IsStopRendererSupported()) {
                try {
                    (void)engine->StopRenderer();
                } catch (...) {
                    qWarning("A render delegate threw while stopping to be released.");
                }
            }
            if (engine && paused) {
                try {
                    (void)engine->ResumeRenderer();
                } catch (...) {
                    qWarning("A render delegate threw while resuming to be released.");
                }
            }
            drawFilter = SceneDrawFilter::WeakPtr();
            headlit = false;
            engineLightsKnown = false;
            dropped = std::move(engine);
            engineRenderer.clear();
            engineMtlxIds.clear();
            engineMtlxKey.clear();
            engineMtlxFrame = 1.0;
            samplesKey = TfToken();
            appliedCap = 0;
            paused = false;
            rendererStopped = false;
            engineHasView = false;
            engineThroughCamera = false;
            engineTimeCodesPerSecond = 0.;
        }
        dropped.reset();
    }

    // Under mutex, and again on return. The delegate's render is of before an edit: one that can
    // stop its threads does so now instead of rendering on through the quiet time. Called from
    // the worker only, as no delegate promises that Stop() is safe beside a Render() on another
    // thread. One that cannot stop keeps its engine: the sync that brings the edit resets its
    // render, while a new engine would make every edit, a camera move included, a full sync.
    void interruptRender(std::unique_lock<std::mutex>& lock)
    {
        if (!engine || rendererStopped || paused) {
            return;
        }
        lock.unlock();
        {
            std::lock_guard<std::mutex> l(engineMutex);
            if (engine->IsStopRendererSupported()) {
                rendererStopped = engine->StopRenderer();
            }
        }
        lock.lock();
    }

    // Under mutex, and again on return. Parks while a barrier write asks it to, holding no
    // engineMutex, so the write's quiesce does not wait out a delegate call. True if it parked:
    // the caller starts its iteration again, as anything may have changed meanwhile. A write
    // while parked reloaded layers the worker's stage composes, which its engine picks up at its
    // next sync: that is an edit like any other.
    bool parkPoint(std::unique_lock<std::mutex>& lock)
    {
        if (!parkAsked || quit) {
            return false;
        }
        interruptRender(lock);
        const U64 writes = SceneWriteBarrier::getWriteCount();
        while (parkAsked && !quit) {
            if (parkedReport) {
                const std::function<void()> report = std::move(parkedReport);
                parkedReport = std::function<void()>();
                lock.unlock();
                report();
                lock.lock();
                continue;
            }
            wake.wait(lock);
        }
        if (SceneWriteBarrier::getWriteCount() != writes) {
            ++sceneEdits;
            edited();
        }

        return true;
    }

    // Makes the engine of id, on the worker; false with *error set if the delegate cannot start.
    bool makeEngine(const std::string& id,
                    bool cycles,
                    int threads,
                    const RendererSettings& primSettings,
                    const std::shared_ptr<const MtlxColour>& colour,
                    const SceneDrawFilter::Rules& rules,
                    std::uint64_t rulesEdits,
                    int* defaultCap,
                    std::string* error)
    {
        RenderDelegates::Delegate delegate;
        const std::string name = RenderDelegates::find(id, &delegate) ? delegate.displayName : id;
        UsdImagingGLEngine::Parameters parameters;
        parameters.rendererPluginId = TfToken(id);
        parameters.gpuEnabled = false;
        // The renderer's engine defaults, the prim's settings, then those set for tests, as a USDRender's engine takes them.
        RendererSettings settings = RenderSettingsKnobs::engineDefaults(id);
        for (const std::pair<const std::string, VtValue>& setting : primSettings) {
            settings[setting.first] = setting.second;
        }
        for (const std::pair<const std::string, VtValue>& setting : rendererSettings(id)) {
            settings[setting.first] = setting.second;
        }
        EnginePtr made;
        std::string filterId;
        std::vector<std::string> mtlxIds;
        {
            TfErrorMark mark;
            made = newEngine(parameters, cycles, threads, cycles && CyclesAovs::subdivides(settings), false, StormLightUnitsFilter::matchLightLevels(settings), true, &filterId, colour, &mtlxIds);
            ++gEngineBuilds;
            if (made->GetCurrentRendererId() != TfToken(id)) {
                std::string reasons;
                for (TfErrorMark::Iterator it = mark.GetBegin(); it != mark.GetEnd(); ++it) {
                    reasons += (reasons.empty() ? ": " : "; ") + it->GetCommentary();
                }
                mark.Clear();
                *error = "The renderer " + name + " could not be started" + reasons + ".";
            }
        }
        if (!error->empty()) {
            return false;
        }
        made->SetEnablePresentation(false);
        const bool moonRay = MoonRayAovs::isMoonRay(id);
        for (RendererSettings::const_iterator it = settings.begin(); it != settings.end(); ++it) {
            made->SetRendererSetting(TfToken(it->first), it->second);
        }
        // Last: a prim's settings must not override these. These frames go through the viewer's
        // display grade, which applies the camera's exposure.
        made->SetRendererSetting(HdRenderSettingsTokens->enableExposureCompensation, VtValue(false));
        if (id == kRenderDelegateUtilityId) {
            made->SetRendererSetting(TfToken(kRenderDelegateUtilityProgressiveSetting), VtValue(true));
        }
        if (cycles) {
            CyclesAovs::configureEngine(made.get());
        } else if (moonRay) {
            // Its AOVs and thread budget, as a USDRender's MoonRay engine has them.
            MoonRayAovs::configureEngine(made.get(), threads);
        }
        const TfTokenVector aovs = moonRay ? MoonRayAovs::aovs() : TfTokenVector { HdAovTokens->color, HdAovTokens->depth, HdAovTokens->primId, HdAovTokens->instanceId };
        if (!made->SetRendererAovs(aovs)) {
            std::string names;
            for (std::size_t i = 0; i < aovs.size(); ++i) {
                if (i > 0) {
                    names += (i + 1 == aovs.size()) ? " and " : ", ";
                }
                names += aovs[i].GetString();
            }
            *error = name + " offers no " + names + " AOVs.";

            return false;
        }
        const int cap = targetSamplesOf(made.get(), moonRay);
        const TfToken key = moonRay ? TfToken(MoonRaySettings::samplesKey()) : samplesSettingKey(made->GetRendererSettingsList());
        // Before the first render, which populates the render index, so seeding sends nothing.
        const SceneDrawFilter::WeakPtr filter = filterId.empty() ? SceneDrawFilter::WeakPtr() : SceneDrawFilter::find(filterId);
        if (SceneDrawFilter* f = get_pointer(filter)) {
            f->seedRules(rules);
        }
        std::lock_guard<std::mutex> l(engineMutex);
        engine = std::move(made);
        rendererStopped = false;
        drawFilter = filter;
        appliedDrawEdits = rulesEdits;
        appliedOverrides.reset();
        headlit = false;
        engineLightsKnown = false;
        engineRenderer = id;
        engineSettings = primSettings;
        engineMtlxIds.swap(mtlxIds);
        engineMtlxKey = mtlxColourKey(colour);
        engineMtlxFrame = 1.0;
        depthAov = moonRay ? MoonRayAovs::depthAov() : HdAovTokens->depth;
        engineThreads = threads;
        rendererName = name;
        samplesKey = key;
        appliedCap = cap;
        paused = false;
        engineHasView = false;
        engineThroughCamera = false;
        *defaultCap = cap;

        return true;
    } // makeEngine

    // The pixels of the engine's colour and depth AOVs, as a frame of view. Under engineMutex.
    bool readFrame(const View& v,
                   Frame* out,
                   std::string* error)
    {
        const int width = v.width;
        const int height = v.height;
        const std::size_t pixels = (std::size_t)width * (std::size_t)height;
        out->width = width;
        out->height = height;
#ifdef NATRON_HAVE_GPU
        if (deviceColor.load() && (engineRenderer == kRenderDelegateUtilityId)) {
            HdRenderBuffer* buffer = engine->GetAovRenderBuffer(HdAovTokens->color);
            if (buffer && ((int)buffer->GetWidth() == width) && ((int)buffer->GetHeight() == height)) {
                const VtValue resource = buffer->GetResource(false);
                if (resource.IsHolding<UtilityDeviceResource>()) {
                    out->deviceColor = std::make_shared<const UtilityDeviceResource>(resource.UncheckedGet<UtilityDeviceResource>());
                }
            }
        }
        if (!out->deviceColor)
#endif
        {
            MappedAov color(engine.get(), rendererName, width, height, HdAovTokens->color, error);
            if (!color.valid()) {
                return false;
            }
            out->rgba.resize(pixels * 4);
            colourHalvesOf(color, 0, pixels, out->rgba.data());
        }
        {
            MappedAov depth(engine.get(), rendererName, width, height, depthAov, error);
            if (!depth.valid()) {
                return false;
            }
            const HdFormat componentFormat = HdGetComponentFormat(depth.format());
            out->depth.assign(pixels, 1.f);
            const bool cycles = CyclesAovs::isCycles(engineRenderer);
            if (cycles || MoonRayAovs::isMoonRay(engineRenderer)) {
                // Cycles' depth and MoonRay's cameraDepth are the distance along the view axis:
                // through the projection to the window depth.
                const GfMatrix4d projection = v.frustum.ComputeProjectionMatrix();
                for (std::size_t i = 0; i < pixels; ++i) {
                    const float value = componentToFloat(componentFormat, depth.pixel(i));
                    const double distance = cycles ? CyclesAovs::depthToDistance(value) : MoonRayAovs::cameraDepth(value);
                    if (!std::isfinite(distance)) {
                        continue;
                    }
                    const double z = -distance;
                    const double clipZ = z * projection[2][2] + projection[3][2];
                    const double clipW = z * projection[2][3] + projection[3][3];
                    if (clipW == 0.) {
                        continue;
                    }
                    const double window = (clipZ / clipW + 1.) * 0.5;
                    out->depth[i] = (float)std::min(1., std::max(0., window));
                }
            } else {
                for (std::size_t i = 0; i < pixels; ++i) {
                    out->depth[i] = std::min(1.f, std::max(0.f, componentToFloat(componentFormat, depth.pixel(i))));
                }
            }
        }

        return true;
    } // readFrame

    // Asks CyclesThreads for what threads gives when it changed since the worker last asked. Without
    // mutex: the count's change notifies this.
    void askThreads(const std::function<int()>& threads)
    {
        const int wanted = threadsWanted(threads);
        if ((wanted >= 0) && (wanted != askedThreads)) {
            askedThreads = wanted;
            CyclesThreads::instance().ask(wanted);
        }
    }

    // What threads gives, 0 without one, -1 once the caller is gone.
    int threadsWanted(const std::function<int()>& threads)
    {
        std::lock_guard<std::mutex> caller(callerMutex);
        if (detached) {
            return -1;
        }

        return threads ? std::max(0, threads()) : 0;
    }

    // Without mutex. May throw what the listener throws.
    void callListener()
    {
        std::lock_guard<std::mutex> caller(callerMutex);
        if (!detached && listener) {
            listener();
        }
    }

    void notifyListener()
    {
        try {
            callListener();
        } catch (...) {
            qWarning("A progressive render listener threw.");
        }
    }

    // Without mutex: what each pass reads under the stage lock. False, taking nothing, once the
    // caller is gone.
    bool takeSnapshot(SceneStageSnapshot* snapshot,
                      bool* hasStage,
                      View* v,
                      int* cap,
                      std::uint64_t* passGeneration,
                      std::uint64_t* restartIndex,
                      std::uint64_t* passDrawEdits,
                      SceneDrawFilter::Rules* passRules,
                      std::shared_ptr<const SceneDisplayOverrides>* passOverrides)
    {
        std::unique_lock<std::mutex> caller(callerMutex);
        // The caller edits its stage and bumps the generation under stageLock, so the generation
        // read with the snapshot is the one it was taken under. The caller may hold stageLock
        // through a long sync of its own: blocking on it with callerMutex held would make the
        // destructor, which takes callerMutex, wait out that sync.
        std::unique_lock<StageLock> stageGuard(stageLock, std::defer_lock);
        for (;;) {
            if (detached) {
                return false;
            }
            if (stageGuard.try_lock()) {
                break;
            }
            caller.unlock();
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
            caller.lock();
        }
        *hasStage = snapshotOf(snapshot);
        std::lock_guard<std::mutex> l(mutex);
        *v = view;
        *cap = (maxSamples > 0) ? maxSamples : defaultMaxSamples;
        *passGeneration = generation;
        *restartIndex = status.restarts;
        *passDrawEdits = drawEdits;
        if (drawEdits != appliedDrawEdits) {
            *passRules = drawTarget();
        }
        *passOverrides = displayOverrides;

        return true;
    }

    // Under mutex, and again on return. The delegate of id failed in an iteration begun at edits;
    // it stays failed, without an engine, until a later edit or until another is chosen.
    void fail(std::unique_lock<std::mutex>& lock,
              const std::string& id,
              const std::string& error,
              std::uint64_t edits)
    {
        // Chosen away from during the iteration: the failure is not the new renderer's.
        const bool current = id == renderer;
        if (current) {
            failedRenderer = id;
            failedEdits = edits;
            status.error = error;
            status.warning.clear();
            status.active = false;
        }
        lock.unlock();
        dropEngine();
        if (current) {
            notifyListener();
        }
        lock.lock();
    }

    // A delegate can throw from any call, not only Render(), and nothing above the worker's thread
    // would catch it: the process would terminate.
    void failWorker(std::unique_lock<std::mutex>& lock,
                    const char* what)
    {
        if (!lock.owns_lock()) {
            lock.lock();
        }
        RenderDelegates::Delegate delegate;
        const std::string name = RenderDelegates::find(workingRenderer, &delegate) ? delegate.displayName : workingRenderer;
        const std::string reason = (what && what[0]) ? what : "unknown exception";
        fail(lock, workingRenderer, "The " + name + " render failed: " + reason, workingEdits);
    }

#ifdef NATRON_HAVE_GPU
    bool hostColorOf(const Frame& from,
                     std::vector<GfHalf>* rgba,
                     std::string* error) const
    {
        if (!from.deviceColor) {
            *error = "The frame's colour is not on the device.";

            return false;
        }
        const std::size_t pixels = (std::size_t)from.width * (std::size_t)from.height;
        if (((std::size_t)from.deviceColor->width() * from.deviceColor->height()) != pixels) {
            *error = "The frame's colour on the device is not the frame's size.";

            return false;
        }
        std::vector<float> linear;
        if (!from.deviceColor->download(&linear, error)) {
            return false;
        }
        rgba->resize(pixels * 4);
        toSaturatedHalves(linear.data(), rgba->data(), pixels * 4);

        return true;
    }
#endif

    // Under mutex, and again on return: what releaseGpu() and releaseLostGpu() asked for. Only the
    // worker changes the engine, so it is read here without engineMutex.
    void runGpuReleases(std::unique_lock<std::mutex>& lock)
    {
        const bool full = gpuReleaseAsked;
        gpuReleaseAsked = false;
        lostGpuReleaseAsked = false;
#ifdef NATRON_HAVE_GPU
        if (!engine || (engineRenderer != kRenderDelegateUtilityId)) {
            return;
        }
        const std::shared_ptr<const Frame> shown = (full && frame && frame->deviceColor) ? frame : std::shared_ptr<const Frame>();
        lock.unlock();
        std::shared_ptr<Frame> hosted;
        if (shown) {
            // Read back while the film is still held: the engine's release lets go of it.
            std::vector<GfHalf> rgba;
            std::string error;
            if (hostColorOf(*shown, &rgba, &error)) {
                hosted = std::make_shared<Frame>(*shown);
                hosted->deviceColor.reset();
                hosted->rgba = std::move(rgba);
            } else {
                qWarning("The 3D viewer's frame could not be read back from the GPU: %s", error.c_str());
            }
        }
        {
            std::lock_guard<std::mutex> l(engineMutex);
            try {
                (void)engine->InvokeRendererCommand(TfToken(full ? kUtilityCommandReleaseGpu : kUtilityCommandReleaseLostGpu));
            } catch (...) {
                qWarning("A render delegate threw while giving its GPU memory back.");
            }
        }
        if (shown) {
            // The viewer still holds the frame it shows, and with it the film.
            shown->deviceColor->release();
        }
        if (full) {
            if (GpuContext* gpu = appPTR ? appPTR->getGpuContext() : nullptr) {
                gpu->releaseIdleMemory();
            }
        }
        lock.lock();
        if (hosted && (frame == shown)) {
            frame = hosted;
            lock.unlock();
            notifyListener();
            lock.lock();
        }
#else
        Q_UNUSED(lock);
        Q_UNUSED(full);
#endif
    }

    void refine(std::unique_lock<std::mutex>& lock);
    void run();
};

void
ProgressiveRender::Implementation::run()
{
    lowerThreadPriority();
    std::unique_lock<std::mutex> lock(mutex);

    while (!quit) {
        try {
            refine(lock);
        } catch (const std::exception& e) {
            failWorker(lock, e.what());
        } catch (...) {
            failWorker(lock, nullptr);
        }
    }
    lock.unlock();
    dropEngine();
    std::lock_guard<std::mutex> l(engineMutex);
    workerStage.reset();
}

namespace {
    // The worker's thread: renders until told to quit, then lets go of what the render registered,
    // last of all the implementation, which may be the last reference to it.
    void
    runWorker(std::shared_ptr<ProgressiveRender::Implementation> imp)
    {
        imp->run();
        // The stage it composed is gone: no reload has to wait for it.
        SceneWriteBarrier::unregisterParticipant(imp->participant);
        CyclesThreads::instance().removeHolder(imp->cyclesHolder);
        imp.reset();
        WorkerCounts& counts = workerCounts();
        {
            std::lock_guard<std::mutex> l(counts.mutex);
            --counts.workers;
        }
        counts.ended.notify_all();
    }
} // anon namespace

// Returns with lock held. Its record of the render's progress dies with a failure, as the engine does.
// Each untimed wait reads quit first: a step that lets go of mutex, as asking for the Cycles
// thread count does, may miss the destructor's notify.
void
ProgressiveRender::Implementation::refine(std::unique_lock<std::mutex>& lock)
{
    int lastSamples = -1;
    // MoonRay's image refines between whole samples per pixel: a move of its progress, or a new
    // image from its session, is a new one.
    double lastProgress = -1.;
    // The image count read just after the pixels of the frame last published: no image after it
    // is in that frame.
    int lastImageCount = -1;
    std::size_t lastUtilitySamples = 0;
    RestartWatch restartWatch;
    bool lastConverged = false;
    bool firstPass = false;
    bool engineFresh = false;
    // Whether the engine has rendered a pass, so that its delegate may be sampling on its own threads.
    bool engineRendered = false;
    Clock::time_point restartTime = Clock::now();
    Clock::time_point stallSince = restartTime;
    // A Cycles engine whose converged frame left out what was asked is made again once; until an
    // edit, or a frame that passes, a second such frame fails the render.
    bool mismatchRemade = false;
    bool done = false;
    bool needRestart = true;
    // The engine is being made again for the same render: the frame shown stays until the new one.
    bool keepFrame = false;
    // Lives no longer than the engine: what it kept of an earlier session must not fail a later one.
    std::unique_ptr<MoonRayAovs::LogCapture> log;

    while (!quit) {
        bool capRaised = false;
        if (parkPoint(lock)) {
            done = false;
            continue;
        }
        if (gpuReleaseAsked || lostGpuReleaseAsked) {
            runGpuReleases(lock);
            continue;
        }
        workingRenderer = renderer;
        workingEdits = sceneEdits;
        if (cancelled && (generation != cancelledGeneration)) {
            cancelled = false;
        }
        const bool idle = renderer.empty() || (renderer == kRenderDelegateStormId) || !hasView || !snapshotOf || cancelled;
        if (idle || (renderer != engineRenderer)) {
            if (engine) {
                const bool wasCancelled = cancelled;
                lock.unlock();
                dropEngine();
                // The view shows the cancel once the delegate is gone; nothing else repaints it.
                if (wasCancelled) {
                    notifyListener();
                }
                lock.lock();
                keepFrame = wasCancelled;
                continue;
            }
            log.reset();
            status.active = false;
            status.converged = false;
            status.paused = false;
            status.samples = -1;
            status.headlightAsked = false;
            status.headlight = false;
            status.delegateStatus.clear();
            status.memoryBytes = -1;
            if ((renderer == failedRenderer) && (sceneEdits != failedEdits)) {
                if (pending) {
                    const Clock::time_point due = std::min(lastPending + kRestartQuiet, firstPending + kRestartMaxWait);
                    if (Clock::now() < due) {
                        wake.wait_until(lock, due);
                        continue;
                    }
                }
                failedRenderer.clear();
                mismatchRemade = false;
            }
            if (renderer != failedRenderer) {
                status.error.clear();
            }
            if (idle || (renderer == failedRenderer)) {
                keepFrame = cancelled;
                if (!quit) {
                    wake.wait(lock);
                }
                continue;
            }
            const std::string id = renderer;
            const std::function<int()> threadsFn = threadsOf;
            const RendererSettings primSettings = settings;
            const std::shared_ptr<const MtlxColour> colour = mtlxColour;
            const SceneDrawFilter::Rules rules = drawTarget();
            const std::uint64_t rulesEdits = drawEdits;
            const std::uint64_t buildGeneration = generation;
            lock.unlock();
            const bool cycles = CyclesAovs::isCycles(id);
            // Every engine waits here, as makeEngine() of the render threads does: a reaped engine ends inside the
            // engine lifecycle section its making needs. Before a Cycles session is opened, so a cut-short wait leaves
            // none counted. An edit supersedes the build, and the next iteration parks, releases or remakes as it asks.
            const bool reaped = waitForReaperIdle([this, buildGeneration]() {
                std::lock_guard<std::mutex> l(mutex);

                return quit || parkAsked || gpuReleaseAsked || lostGpuReleaseAsked || cancelled || (generation != buildGeneration); }, std::function<void()>());
            if (!reaped) {
                lock.lock();
                continue;
            }
            int threads = 0;
            if (MoonRayAovs::isMoonRay(id)) {
                threads = std::max(0, threadsWanted(threadsFn));
            }
            if (cycles) {
                askThreads(threadsFn);
                if (!CyclesThreads::instance().open(&threads)) {
                    // Their holders drop the sessions of another count at their next boundary.
                    lock.lock();
                    wake.wait_for(lock, kRefinePoll);
                    continue;
                }
            }
            std::string error;
            int cap = 0;
            const bool made = makeEngine(id, cycles, threads, primSettings, colour, rules, rulesEdits, &cap, &error);
            lock.lock();
            if (!made) {
                fail(lock, id, error, workingEdits);
                continue;
            }
            if (MoonRayAovs::isMoonRay(id)) {
                // After the engine, whose making loads the libraries that print.
                log.reset(new MoonRayAovs::LogCapture);
            }
            failedRenderer.clear();
            status.error.clear();
            defaultMaxSamples = cap;
            if (!keepFrame) {
                frame.reset();
            }
            keepFrame = false;
            lastSamples = -1;
            lastProgress = -1.;
            lastImageCount = -1;
            lastUtilitySamples = 0;
            lastConverged = false;
            engineRendered = false;
            engineFresh = true;
            ++status.engines;
            needRestart = true;
            continue;
        }
        if (hasView && !engineMtlxIds.empty() && (mtlxFrameOf(view.time) != engineMtlxFrame)) {
            // The view change that comes with a new time restarts the render, so this only has to
            // dirty the materials before that sync.
            const double wanted = mtlxFrameOf(view.time);
            lock.unlock();
            {
                std::lock_guard<std::mutex> l(engineMutex);
                retimeMtlx(engineMtlxIds, wanted);
                engineMtlxFrame = wanted;
            }
            lock.lock();
        }
        if (CyclesAovs::isCycles(engineRenderer)) {
            const std::function<int()> threadsFn = threadsOf;
            lock.unlock();
            askThreads(threadsFn);
            const bool stale = engineThreads != CyclesThreads::instance().count();
            if (stale) {
                dropEngine();
            }
            lock.lock();
            if (stale) {
                keepFrame = true;
                continue;
            }
        }
        if ((settings != engineSettings) && (engineRenderer == kRenderDelegateUtilityId) && onlyUtilityFrameSettingsDiffer(settings, engineSettings)) {
            const RendererSettings changed = settings;
            const RendererSettings overrides = rendererSettings(engineRenderer);
            lock.unlock();
            {
                std::lock_guard<std::mutex> l(engineMutex);
                applyChangedSettings(engine.get(), engineSettings, changed, overrides);
                engineSettings = changed;
            }
            lock.lock();
            lastSamples = -1;
            lastUtilitySamples = 0;
            lastConverged = false;
            needRestart = true;
            continue;
        }
        if ((mtlxColourKey(mtlxColour) != engineMtlxKey) && engineMtlxIds.empty()) {
            engineMtlxKey = mtlxColourKey(mtlxColour);
        }
        if (mtlxColourKey(mtlxColour) != engineMtlxKey) {
            const std::shared_ptr<const MtlxColour> colour = mtlxColour;
            lock.unlock();
            {
                std::lock_guard<std::mutex> l(engineMutex);
                recolourMtlx(engineMtlxIds, colour);
                engineMtlxKey = mtlxColourKey(colour);
            }
            lock.lock();
            lastSamples = -1;
            lastUtilitySamples = 0;
            lastConverged = false;
            needRestart = true;
            continue;
        }
        if (settings != engineSettings) {
            // Some settings, such as Cycles' integrator's, restart a render only when the engine
            // is made under them: the engine is made again, the frame shown kept until the new one.
            lock.unlock();
            dropEngine();
            lock.lock();
            keepFrame = true;
            continue;
        }
        if (engineLightsKnown && hasView && (headlightFor(engineRenderer, view.headlight) != engineViewHeadlight)) {
            // Turning enableSceneLights back on for a live engine leaves a refining delegate's
            // restored lights unlit: a change of the lighting mode makes the engine again.
            lock.unlock();
            dropEngine();
            lock.lock();
            keepFrame = true;
            continue;
        }
        status.active = true;

        if (stopped) {
            if (!paused) {
                if (parkPoint(lock)) {
                    continue;
                }
                lock.unlock();
                {
                    std::lock_guard<std::mutex> l(engineMutex);
                    if (engine->IsPauseRendererSupported()) {
                        (void)engine->PauseRenderer();
                    }
                    paused = true;
                    if (!engine->IsPauseRendererSupported() && !rendererStopped && engine->IsStopRendererSupported()) {
                        rendererStopped = engine->StopRenderer();
                    }
                }
                lock.lock();
                continue;
            }
            status.stopped = true;
            status.paused = true;
            if (!quit) {
                wake.wait(lock);
            }
            continue;
        }
        status.stopped = false;
        status.paused = false;
        if (paused) {
            if (parkPoint(lock)) {
                continue;
            }
            lock.unlock();
            {
                std::lock_guard<std::mutex> l(engineMutex);
                if (engine->IsPauseRendererSupported()) {
                    (void)engine->ResumeRenderer();
                }
                paused = false;
            }
            lock.lock();
            stallSince = Clock::now();
            continue;
        }

        if (pending) {
            const Clock::time_point now = Clock::now();
            const Clock::time_point due = std::min(lastPending + kRestartQuiet, firstPending + kRestartMaxWait);
            if (now < due) {
                interruptRender(lock);
                if (!quit) {
                    wake.wait_until(lock, due);
                }
                continue;
            }
            const int capNow = (maxSamples > 0) ? maxSamples : defaultMaxSamples;
            capRaised = !needRestart && pendingCapRaise && engine && engineRendered && CyclesAovs::isCycles(engineRenderer) && !samplesKey.IsEmpty() && (appliedCap > 0) && (capNow > appliedCap);
            pendingCapRaise = false;
            pending = false;
            needRestart = true;
            mismatchRemade = false;
        }
        if (needRestart) {
            needRestart = false;
            done = false;
            ++status.restarts;
            status.converged = false;
            if (capRaised) {
                // Cycles samples on to a raised cap without a reset, so none will show for the watch: it
                // goes on with the restart before, which a new one here would wait out kRestartUnseen for
                // and then make the engine again, showing no frame meanwhile.
                restartWatch.raiseCap((maxSamples > 0) ? maxSamples : defaultMaxSamples);
                stallSince = Clock::now();
            } else {
                restartTime = Clock::now();
                stallSince = restartTime;
                firstPass = true;
                restartWatch.restart(engineFresh || !RestartWatch::watches(engineRenderer));
            }
            engineFresh = false;
        }
        if (done) {
            if (!quit) {
                wake.wait(lock);
            }
            continue;
        }
        if (parkPoint(lock)) {
            done = false;
            continue;
        }

        if (engine && engineRendered && CyclesAovs::isCycles(engineRenderer) && !samplesKey.IsEmpty() && (appliedCap > 0) && !lastConverged) {
            const int capNow = (maxSamples > 0) ? maxSamples : defaultMaxSamples;
            if ((capNow > 0) && (capNow < appliedCap)) {
                // Cycles told mid-render to stop at or below the samples it already holds resets to no
                // sample and renders none again, with its AOVs cleared: a new engine starts under the
                // cap, and the frame shown stays until it draws. Any lowering of a render under way
                // counts, not only one below the samples last read: Cycles samples on between passes.
                const bool lit = headlit;
                lock.unlock();
                dropEngine();
                lock.lock();
                carriedHeadlight = lit;
                keepFrame = true;
                continue;
            }
        }
        lock.unlock();
        {
            std::function<void()> hook;
            {
                std::lock_guard<std::mutex> hookLock(gPassHookMutex);
                hook = gSnapshotHook;
            }
            if (hook) {
                hook();
            }
        }
        View v;
        int cap = 0;
        std::uint64_t passGeneration = 0;
        std::uint64_t restartIndex = 0;
        std::uint64_t passDrawEdits = 0;
        SceneDrawFilter::Rules passRules;
        std::shared_ptr<const SceneDisplayOverrides> passOverrides;
        SceneStageSnapshot snapshot;
        bool hasStage = false;
        if (!takeSnapshot(&snapshot, &hasStage, &v, &cap, &passGeneration, &restartIndex, &passDrawEdits, &passRules, &passOverrides)) {
            lock.lock();
            break;
        }

        const bool readsRestart = firstPass;
        bool rendered = false;
        bool converged = false;
        VtDictionary before;
        VtDictionary stats;
        std::string error;
        std::string renderFailure;
        std::string sessionFailure;
        std::shared_ptr<Frame> read;
        bool lightsChanged = false;
        bool viewHeadlight = false;
        bool lightingMoved = false;
        bool rateMoved = false;
        const std::uint64_t passEngineChanges = engineChanges.load();
        std::atomic<bool> exportCut { false };
        if (hasStage) {
            std::lock_guard<std::mutex> l(engineMutex);
            if (!workerStage) {
                // Composes no payload until syncTo() applies the snapshot's load set.
                workerStage.reset(new SceneStage(UsdStage::LoadNone));
            }
            const LiveTextureStore::ExportAbortScope exportAbort([this, passEngineChanges, &exportCut]() {
                if (engineChanges.load() != passEngineChanges) {
                    exportCut = true;
                }

                return exportCut.load() || quitting.load();
            });
            (void)workerStage->syncTo(snapshot);
            {
                std::function<void()> hook;
                {
                    std::lock_guard<std::mutex> hookLock(gPassHookMutex);
                    hook = gPassHook;
                }
                if (hook) {
                    hook();
                }
            }
            const UsdStageRefPtr stage = workerStage->getStage();
            // The lighting mode the snapshot took may have changed after the check that makes the
            // engine again for it.
            lightingMoved = engine && engineLightsKnown && (headlightFor(engineRenderer, v.headlight) != engineViewHeadlight);
            rateMoved = engine && cyclesRateMoved(engineRenderer, engineTimeCodesPerSecond, stage);
            if (stage && engine && !lightingMoved && !rateMoved) {
                if (engineTimeCodesPerSecond == 0.) {
                    // The render below is the one the delegate populates in.
                    engineTimeCodesPerSecond = stage->GetTimeCodesPerSecond();
                }
                if (rendererStopped) {
                    (void)engine->RestartRenderer();
                    rendererStopped = false;
                }
                if (!samplesKey.IsEmpty() && (cap > 0) && (cap != appliedCap)) {
                    // A change of a setting restarts the delegate's render.
                    const int value = MoonRayAovs::isMoonRay(engineRenderer) ? MoonRaySettings::pixelSamplesFor(cap) : cap;
                    engine->SetRendererSetting(samplesKey, VtValue(value));
                    appliedCap = cap;
                }
                const bool viewMoved = !engineHasView || (engineView != v);
                if (viewMoved) {
                    EngineCamera camera;
                    camera.camera = v.camera;
                    camera.fit = v.fit;
                    camera.pixelAspect = v.pixelAspect;
                    camera.frustum = v.frustum;
                    camera.width = v.width;
                    camera.height = v.height;
                    setEngineCamera(engine.get(), camera, &engineThroughCamera);
                    engineView = v;
                    engineHasView = true;
                }
                viewHeadlight = headlightFor(engineRenderer, v.headlight);
                engineViewHeadlight = viewHeadlight;
                engineLightsKnown = true;
                UsdImagingGLRenderParams params;
                params.frame = v.time;
                params.drawMode = UsdImagingGLDrawMode::DRAW_SHADED_SMOOTH;
                params.enableLighting = true;
                // UsdImagingGL prunes the stage's lights from any delegate's scene without them.
                params.enableSceneLights = !viewHeadlight;
                params.enableSceneMaterials = true;
                params.clearColor = GfVec4f(0.f, 0.f, 0.f, 0.f);
                params.colorCorrectionMode = HdxColorCorrectionTokens->disabled;
                params.highlight = false;
                HydraRender::setPurposes(engine.get(), engineRenderer, v.showRender, v.showProxy, v.showGuides, &params);
                SceneDrawFilter* filter = get_pointer(drawFilter);
                if (passDrawEdits != appliedDrawEdits) {
                    // All at once: each step of a paced reveal would restart the delegate.
                    if (filter) {
                        filter->replaceRules(passRules);
                    }
                    appliedDrawEdits = passDrawEdits;
                }
                if (passOverrides != appliedOverrides) {
                    if (filter) {
                        filter->applyDisplayOverrides(passOverrides ? *passOverrides : SceneDisplayOverrides());
                    }
                    appliedOverrides = passOverrides;
                }
                const bool headlight = viewHeadlight || carriedHeadlight || wantsHeadlight(stage);
                carriedHeadlight = false;
                if ((headlight != headlit) || (headlight && viewMoved)) {
                    applyHeadlight(headlight, v);
                }
                if (readsRestart) {
                    before = engine->GetRenderStats();
                }
                const bool renderedPass = renderGuarded(engine.get(), stage->GetPseudoRoot(), params, &renderFailure);
                if (filter) {
                    filter->endRender();
                }
                // The render's sync may have brought the stage's lights to the filter, as an
                // engine's first does, or taken them away.
                lightsChanged = renderedPass && ((viewHeadlight || wantsHeadlight(stage)) != headlit);
                if (renderedPass) {
                    rendered = true;
                    converged = engine->IsConverged();
                    stats = engine->GetRenderStats();
                    readAsStuckForTests(engineRenderer, &stats, &converged);
                    if (log && !converged) {
                        // A MoonRay session that could not start or broke never converges.
                        sessionFailure = MoonRayAovs::sessionFailure(stats, log->notices());
                    }
                }
            }
        }
        const bool moonRay = MoonRayAovs::isMoonRay(engineRenderer);
        const int samples = moonRay ? moonRaySamplesOf(stats, cap, rendered, converged, lastSamples) : samplesOf(stats, cap);
        const double progress = moonRay ? moonRayPercentOf(stats) : -1.;
        const int imageCount = moonRay ? moonRayImageCountOf(stats) : -1;
        lock.lock();
        engineRendered = engineRendered || rendered;
        if (hasStage && !lightingMoved) {
            status.headlightAsked = v.headlight;
            status.headlight = viewHeadlight;
        }
        if (quit) {
            break;
        }
        if (lightingMoved) {
            lock.unlock();
            dropEngine();
            lock.lock();
            keepFrame = true;
            continue;
        }
        if (rateMoved) {
            const bool lit = headlit;
            lock.unlock();
            dropEngine();
            lock.lock();
            carriedHeadlight = lit;
            keepFrame = true;
            continue;
        }
        if (exportCut) {
            // The engine has the missing-texture colour where the cut export's image goes, and
            // a later edit need not touch that material again: only a new engine asks for it.
            lock.unlock();
            dropEngine();
            lock.lock();
            keepFrame = true;
            continue;
        }
        if (!renderFailure.empty()) {
            // The engine is left in an unknown state: a retry builds a fresh one. Ahead of the
            // generation, or an edit during the pass would hide the failure.
            fail(lock, workingRenderer, "The " + rendererName + " render failed: " + renderFailure, workingEdits);
            continue;
        }
        if (!sessionFailure.empty()) {
            fail(lock, workingRenderer, sessionFailure, workingEdits);
            continue;
        }
        {
            // Failing keeps it from asking again: the next edit's sync clears the store's note and tries.
            const std::string noRoom = LiveTextureStore::instance().getAnyNoRoom();
            if (!noRoom.empty()) {
                fail(lock, workingRenderer, noRoom, workingEdits);
                continue;
            }
        }
        if (generation != passGeneration) {
            // Edited during the pass: what it rendered is stale.
            continue;
        }
        if (lightsChanged) {
            // Lit otherwise than the scene now asks: the next pass sets the headlight and restarts.
            edited();
            continue;
        }
        if (!rendered) {
            // No stage yet: the sync that brings one edits it, and restarts.
            if (!quit) {
                wake.wait(lock);
            }
            continue;
        }
        status.warning = CyclesAovs::isCycles(engineRenderer) ? CyclesAovs::rejectionText(stats) : (MoonRayAovs::isMoonRay(engineRenderer) ? MoonRayVolumeFields::warningText() : std::string());
        if (readsRestart) {
            firstPass = false;
            restartWatch.before(before, cap);
        }
        const Clock::time_point now = Clock::now();
        const bool restartSeen = restartWatch.after(stats, samples);
        if (!restartSeen) {
            if (!restartWatch.restarting() && (now - restartTime >= kRestartUnseen)) {
                // A new engine has no pixels from before to mistake for the restart's.
                const bool lit = headlit;
                lock.unlock();
                dropEngine();
                lock.lock();
                carriedHeadlight = lit;
                ++status.unseenRemakes;
                keepFrame = true;
                continue;
            }
        }
        const bool changed = (samples != lastSamples) || (converged != lastConverged) || (progress != lastProgress);
        if (samples != lastSamples) {
            stallSince = now;
        }
        lastSamples = samples;
        lastProgress = progress;
        const bool arrived = (imageCount >= 0) && (imageCount != lastImageCount);
        lastConverged = converged;
        status.samples = samples;
        status.maxSamples = cap;
        status.delegateStatus = annotationOf(stats);
        status.memoryBytes = rendererMemoryOf(engineRenderer, stats);
        // Done at the cap; or, for a delegate counting no samples, or one whose adaptive sampling
        // stopped short of the cap, once it converged and held still. A delegate's word alone is
        // not enough: Cycles marks its buffers converged when a reset cuts a render short.
        const bool atCap = (cap > 0) && (samples >= cap);
        bool finished = restartSeen && converged && restartWatch.converged() && (atCap || (samples < 0) || (now - stallSince >= kConvergedStall));
        if (finished && CyclesAovs::isCycles(engineRenderer)) {
            CyclesFrameCheck check;
            lock.unlock();
            {
                std::lock_guard<std::mutex> l(engineMutex);
                if (engine && workerStage) {
                    // Read again: the pass's stats predate the convergence.
                    check = checkCyclesFrame(engine->GetRenderStats(), workerStage->getStage(), v.camera, v.time, get_pointer(drawFilter), mismatchRemade);
                }
            }
            lock.lock();
            if (quit) {
                break;
            }
            if (generation != passGeneration) {
                continue;
            }
            if (check.verdict == CyclesFrameCheck::eFail) {
                fail(lock, workingRenderer, cyclesMismatchError(rendererName, check.mismatch), workingEdits);
                continue;
            }
            if (check.verdict == CyclesFrameCheck::eRemake) {
                mismatchRemade = true;
                const bool lit = headlit;
                lock.unlock();
                dropEngine();
                lock.lock();
                carriedHeadlight = lit;
                ++status.mismatchRemakes;
                keepFrame = true;
                continue;
            }
            finished = check.verdict == CyclesFrameCheck::eAccept;
        }
        // Natron Utility's tiles land in no order and count no samples the viewer reads, so its frame is
        // a picture once a whole sample per pixel has landed, and again as each later one lands.
        const bool wholeFrames = engineRenderer == kRenderDelegateUtilityId;
        const VtDictionary::const_iterator utilityStat = stats.find(kUtilityStatSamples);
        const std::size_t utilitySamples = (utilityStat != stats.end() && utilityStat->second.IsHolding<std::size_t>()) ? utilityStat->second.UncheckedGet<std::size_t>() : 0;
        const bool samplesLanded = (utilitySamples > 0) && (utilitySamples != lastUtilitySamples);
        lastUtilitySamples = utilitySamples;
        const bool shows = changed || finished || (samples < 0) || !frame || (frame->restart != restartIndex);
        const bool moonRayArrived = moonRay && arrived;
        bool publish = restartSeen && (samples != 0) && (wholeFrames ? (finished || samplesLanded) : (shows || moonRayArrived));
        if (publish && parkPoint(lock)) {
            // What the pass rendered may be of the layers before the write.
            done = false;
            continue;
        }
        // hdMoonray counts an image once it is in its buffers, and a read takes whichever image is
        // there as it reads: the image read is no older than the count read just before, nor newer
        // than the count read just after. Images arriving during a read leave it unknown which one
        // it took, but a frame whose count before passes the last frame's count after cannot show
        // the last frame's image.
        int imageBefore = -1;
        int imageAfter = -1;
        if (publish) {
            lock.unlock();
            {
                std::lock_guard<std::mutex> l(engineMutex);
                read.reset(new Frame);
                const auto imageCountNow = [&]() {
                    VtDictionary current = engine->GetRenderStats();
                    bool currentConverged = false;
                    readAsStuckForTests(engineRenderer, &current, &currentConverged);

                    return moonRayImageCountOf(current);
                };
                if (engine && moonRay && !moonRayColourIsOfSize(engine.get(), v.width, v.height)) {
                    publish = false;
                } else if (engine && moonRay) {
                    imageBefore = imageCountNow();
                    publish = readFrame(v, read.get(), &error);
                    imageAfter = imageCountNow();
                } else {
                    publish = engine && readFrame(v, read.get(), &error);
                }
            }
            lock.lock();
            if (quit) {
                break;
            }
            if (!publish && !error.empty()) {
                fail(lock, workingRenderer, error, workingEdits);
                continue;
            }
            if (generation != passGeneration) {
                continue;
            }
        }
        // A pass shown for a move of its progress alone may hold the image the last frame showed.
        // The converged frame is published all the same, as it ends the refinement.
        if (publish && moonRay && !finished && (imageBefore >= 0) && (imageBefore == lastImageCount)) {
            publish = false;
        }
        if (publish) {
            read->samples = samples;
            read->generation = passGeneration;
            read->maxSamples = cap;
            read->imageCount = imageBefore;
            if (imageAfter >= 0) {
                lastImageCount = imageAfter;
            } else if (imageBefore >= 0) {
                lastImageCount = imageBefore;
            }
            read->converged = finished;
            read->restart = restartIndex;
            read->serial = ++status.frames;
            frame = read;
        }
        done = finished && publish;
        if (done) {
            mismatchRemade = false;
        }
        status.converged = done;
        if (publish && listener) {
            lock.unlock();
            callListener();
            lock.lock();
        }
        if (!done) {
            wake.wait_for(lock, kRefinePoll);
        }
    }
} // ProgressiveRender::Implementation::refine

ProgressiveRender::ProgressiveRender(std::mutex* stageLock,
                                     const std::function<bool(SceneStageSnapshot*)>& snapshot,
                                     const std::function<void()>& listener)
    : ProgressiveRender(StageLock { [stageLock]() { return stageLock->try_lock(); }, [stageLock]() { stageLock->unlock(); } }, snapshot, listener)
{
}

ProgressiveRender::ProgressiveRender(const StageLock& stageLock,
                                     const std::function<bool(SceneStageSnapshot*)>& snapshot,
                                     const std::function<void()>& listener)
    : _imp(new Implementation(stageLock, snapshot, listener))
{
#ifdef NATRON_HAVE_GPU
    // A Natron Utility engine idle since its device was lost would keep it from recovering.
    static std::once_flag releaser;
    std::call_once(releaser, []() { GpuContext::addLossReleaser(&ProgressiveRender::releaseAllLostGpu); });
#endif
    Implementation* imp = _imp.get();
    // The worker's stage composes the caller's layers read from files outside any ReadScope: a
    // reload keeps every delegate call out until it is done. It cannot cut a call short, as the
    // call reads the very layers the reload edits and the reload delivers its change notices to
    // the worker's stage and the engine on its own thread. Parking the worker between calls
    // before the write keeps readers, the GUI among them, from waiting while the call runs out.
    std::mutex* engineMutex = &_imp->engineMutex;
    const auto park = [imp](const std::function<void()>& parked) {
        std::lock_guard<std::mutex> l(imp->mutex);
        imp->parkAsked = true;
        imp->parkedReport = parked;
        imp->wake.notify_all();
    };
    const auto unpark = [imp]() {
        std::lock_guard<std::mutex> l(imp->mutex);
        imp->parkAsked = false;
        imp->parkedReport = std::function<void()>();
        imp->wake.notify_all();
    };
    _imp->participant = SceneWriteBarrier::registerParticipant([engineMutex]() { engineMutex->lock(); },
                                                               [engineMutex]() { engineMutex->unlock(); },
                                                               SceneWriteBarrier::eQuiesceOrderNormal,
                                                               park,
                                                               unpark);
    _imp->cyclesHolder = CyclesThreads::instance().addHolder([imp]() {
        std::lock_guard<std::mutex> l(imp->mutex);
        imp->wake.notify_all();
    });
    WorkerCounts& counts = workerCounts();
    {
        std::lock_guard<std::mutex> l(counts.mutex);
        ++counts.workers;
        ++counts.renders;
    }
    _imp->worker = std::thread(runWorker, _imp);
    {
        const std::lock_guard<std::mutex> l(gProgressivesMutex);
        gProgressives.insert(_imp.get());
    }
}

ProgressiveRender::~ProgressiveRender()
{
    {
        const std::lock_guard<std::mutex> l(gProgressivesMutex);
        gProgressives.erase(_imp.get());
    }
    {
        std::lock_guard<std::mutex> l(_imp->mutex);
        _imp->quit = true;
        _imp->quitting = true;
        _imp->wake.notify_all();
    }
    {
        // Waits only for a call into the caller under way, never for the delegate.
        std::lock_guard<std::mutex> caller(_imp->callerMutex);
        _imp->detached = true;
    }
    WorkerCounts& counts = workerCounts();
    {
        std::lock_guard<std::mutex> l(counts.mutex);
        --counts.renders;
    }
    if (_imp->worker.joinable()) {
        _imp->worker.detach();
    }
}

void
ProgressiveRender::setRenderer(const std::string& id)
{
    std::lock_guard<std::mutex> l(_imp->mutex);

    if (id == _imp->renderer) {
        return;
    }
    _imp->renderer = id;
    ++_imp->engineChanges;
    _imp->defaultMaxSamples = 0;
    _imp->failedRenderer.clear();
    _imp->status = Status();
    _imp->frame.reset();
    _imp->edited();
}

void
ProgressiveRender::setThreads(const std::function<int()>& threads)
{
    std::lock_guard<std::mutex> l(_imp->mutex);

    _imp->threadsOf = threads;
    _imp->wake.notify_all();
}

void
ProgressiveRender::setView(const View& view)
{
    std::lock_guard<std::mutex> l(_imp->mutex);

    if (_imp->hasView && (_imp->view == view)) {
        return;
    }
    _imp->view = view;
    _imp->hasView = (view.width > 0) && (view.height > 0);
    _imp->edited();
}

void
ProgressiveRender::invalidate()
{
    std::lock_guard<std::mutex> l(_imp->mutex);

    ++_imp->sceneEdits;
    _imp->edited();
}

void
ProgressiveRender::setSettings(const std::map<std::string, VtValue>& settings)
{
    // The viewer renders no deep frame, so the host's compaction settings would only remake the engine.
    std::map<std::string, VtValue> engineSettings = settings;
    HydraDeepHost::eraseHostSettings(&engineSettings);
    std::lock_guard<std::mutex> l(_imp->mutex);

    if (engineSettings == _imp->settings) {
        return;
    }
    _imp->settings = engineSettings;
    ++_imp->engineChanges;
    ++_imp->sceneEdits;
    _imp->edited();
}

void
ProgressiveRender::setMtlxColour(const std::shared_ptr<const MtlxColour>& colour)
{
    std::lock_guard<std::mutex> l(_imp->mutex);

    if (mtlxColourKey(colour) == mtlxColourKey(_imp->mtlxColour)) {
        return;
    }
    _imp->mtlxColour = colour;
    ++_imp->sceneEdits;
    _imp->edited();
}

void
ProgressiveRender::setMaxSamples(int samples)
{
    std::lock_guard<std::mutex> l(_imp->mutex);

    samples = std::max(0, samples);
    if (samples == _imp->maxSamples) {
        return;
    }
    const int capBefore = (_imp->maxSamples > 0) ? _imp->maxSamples : _imp->defaultMaxSamples;
    const bool onlyRaises = !_imp->pending || _imp->pendingCapRaise;
    _imp->maxSamples = samples;
    ++_imp->sceneEdits;
    _imp->edited();
    const int capAfter = (samples > 0) ? samples : _imp->defaultMaxSamples;
    _imp->pendingCapRaise = onlyRaises && (capBefore > 0) && (capAfter > capBefore);
}

void
ProgressiveRender::setDrawRules(const SceneDrawFilter::Rules& rules)
{
    std::lock_guard<std::mutex> l(_imp->mutex);

    if (rules == _imp->drawRules) {
        return;
    }
    _imp->drawRules = rules;
    if (!_imp->renderEverything) {
        _imp->drawEdited();
    }
}

void
ProgressiveRender::applyDrawDeltas(const std::vector<SceneDrawDelta>& deltas)
{
    std::lock_guard<std::mutex> l(_imp->mutex);
    SceneDrawFilter::Rules rules = _imp->drawRules;

    for (const SceneDrawDelta& delta : deltas) {
        SceneDrawFilter::applyToRules(delta, &rules);
    }
    if (rules == _imp->drawRules) {
        return;
    }
    _imp->drawRules = std::move(rules);
    if (!_imp->renderEverything) {
        _imp->drawEdited();
    }
}

void
ProgressiveRender::setDisplayOverrides(const std::shared_ptr<const SceneDisplayOverrides>& overrides)
{
    std::lock_guard<std::mutex> l(_imp->mutex);

    if (overrides == _imp->displayOverrides) {
        return;
    }
    _imp->displayOverrides = overrides;
    ++_imp->sceneEdits;
    _imp->edited();
}

void
ProgressiveRender::setRenderEverything(bool on)
{
    std::lock_guard<std::mutex> l(_imp->mutex);

    if (on == _imp->renderEverything) {
        return;
    }
    _imp->renderEverything = on;
    if (!_imp->drawRules.empty()) {
        _imp->drawEdited();
    }
}

int
ProgressiveRender::getMaxSamples() const
{
    std::lock_guard<std::mutex> l(_imp->mutex);

    return (_imp->maxSamples > 0) ? _imp->maxSamples : _imp->defaultMaxSamples;
}

void
ProgressiveRender::stop()
{
    std::lock_guard<std::mutex> l(_imp->mutex);

    _imp->stopped = true;
    _imp->wake.notify_all();
}

void
ProgressiveRender::resume()
{
    std::lock_guard<std::mutex> l(_imp->mutex);

    _imp->stopped = false;
    _imp->wake.notify_all();
}

void
ProgressiveRender::cancel()
{
    std::lock_guard<std::mutex> l(_imp->mutex);

    _imp->cancelled = true;
    _imp->cancelledGeneration = _imp->generation;
    _imp->wake.notify_all();
}

ProgressiveRender::Status
ProgressiveRender::getStatus() const
{
    std::lock_guard<std::mutex> l(_imp->mutex);
    Status status = _imp->status;

    // An edit waits out the quiet period before the worker restarts; until then the last frame
    // is not what the render converges to.
    if (_imp->pending) {
        status.converged = false;
    }
    status.stopped = _imp->stopped;
    status.cancelled = _imp->cancelled && (_imp->generation == _imp->cancelledGeneration);
    status.maxSamples = (_imp->maxSamples > 0) ? _imp->maxSamples : _imp->defaultMaxSamples;

    return status;
}

std::optional<LiveStatus>
ProgressiveRender::liveStatus() const
{
    const Status status = getStatus();
    if (!status.active) {
        return std::nullopt;
    }
    LiveStatus live;
    live.status = status.delegateStatus;
    live.memoryBytes = status.memoryBytes;
    live.samples = status.samples;
    live.targetSamples = status.maxSamples;

    return live;
}

std::shared_ptr<const ProgressiveRender::Frame>
ProgressiveRender::getFrame() const
{
    std::lock_guard<std::mutex> l(_imp->mutex);

    return _imp->frame;
}

std::uint64_t
ProgressiveRender::getRestartCount() const
{
    std::lock_guard<std::mutex> l(_imp->mutex);

    return _imp->status.restarts;
}

#ifdef NATRON_HAVE_GPU
void
ProgressiveRender::setDeviceColor(bool onDevice)
{
    _imp->deviceColor.store(onDevice);
}

bool
ProgressiveRender::hostColor(const Frame& frame,
                             std::vector<GfHalf>* rgba,
                             std::string* error) const
{
    return _imp->hostColorOf(frame, rgba, error);
}

void
ProgressiveRender::releaseGpu()
{
    std::lock_guard<std::mutex> l(_imp->mutex);

    _imp->gpuReleaseAsked = true;
    _imp->wake.notify_all();
}

void
ProgressiveRender::releaseLostGpu()
{
    std::lock_guard<std::mutex> l(_imp->mutex);

    _imp->lostGpuReleaseAsked = true;
    _imp->wake.notify_all();
}

void
ProgressiveRender::releaseAllGpu()
{
    const std::lock_guard<std::mutex> l(gProgressivesMutex);

    for (Implementation* imp : gProgressives) {
        std::lock_guard<std::mutex> k(imp->mutex);
        imp->gpuReleaseAsked = true;
        imp->wake.notify_all();
    }
}

void
ProgressiveRender::releaseAllLostGpu()
{
    const std::lock_guard<std::mutex> l(gProgressivesMutex);

    for (Implementation* imp : gProgressives) {
        std::lock_guard<std::mutex> k(imp->mutex);
        imp->lostGpuReleaseAsked = true;
        imp->wake.notify_all();
    }
}
#endif

std::string
ProgressiveRender::pick(const Frame& frame,
                        int x,
                        int y)
{
    // A pass under way holds the engine: the pick gives up rather than wait for it.
    std::unique_lock<std::mutex> l(_imp->engineMutex, std::try_to_lock);
    if (!l.owns_lock()) {
        return std::string();
    }
    UsdImagingGLEngine* engine = _imp->engine.get();

    if (!engine || !_imp->engineHasView) {
        return std::string();
    }
    {
        // Every edit bumps the generation before the engine sees it, and the worker changes the
        // engine only under engineMutex: an unchanged generation means the AOVs are frame's render.
        std::lock_guard<std::mutex> g(_imp->mutex);
        if (frame.generation != _imp->generation) {
            return std::string();
        }
    }
    const int width = _imp->engineView.width;
    const int height = _imp->engineView.height;
    if ((width != frame.width) || (height != frame.height)) {
        return std::string();
    }
    if ((x < 0) || (y < 0) || (x >= width) || (y >= height)) {
        return std::string();
    }
    std::string error;
    MappedAov primIds(engine, _imp->rendererName, width, height, HdAovTokens->primId, &error);
    if (!primIds.valid()) {
        return std::string();
    }
    MappedAov instanceIds(engine, _imp->rendererName, width, height, HdAovTokens->instanceId, &error);
    if (!instanceIds.valid()) {
        return std::string();
    }
    const std::size_t i = (std::size_t)y * (std::size_t)width + (std::size_t)x;
    const std::int32_t prim = readInt(primIds.pixel(i));
    if (prim < 0) {
        return std::string();
    }
    const std::int32_t instance = readInt(instanceIds.pixel(i));
    SdfPath path;
    if (!engine->DecodeIntersection(prim, CyclesAovs::isCycles(_imp->engineRenderer) ? CyclesAovs::instanceIndex(instance) : instance, &path)) {
        return std::string();
    }

    return path.IsEmpty() ? std::string() : path.GetString();
}

int
ProgressiveRender::getLiveCount()
{
    WorkerCounts& counts = workerCounts();
    std::lock_guard<std::mutex> l(counts.mutex);

    return counts.workers;
}

bool
ProgressiveRender::waitForDetachedWorkers(int timeoutMs)
{
    WorkerCounts& counts = workerCounts();
    std::unique_lock<std::mutex> l(counts.mutex);

    if (counts.ended.wait_for(l, std::chrono::milliseconds(std::max(0, timeoutMs)), [&counts]() { return counts.workers <= counts.renders; })) {
        return true;
    }
    qWarning("%d progressive render workers are still ending after %d ms.", counts.workers - counts.renders, timeoutMs);

    return false;
}

void
ProgressiveRender::setPassHook(const std::function<void()>& hook)
{
    std::lock_guard<std::mutex> l(gPassHookMutex);

    gPassHook = hook;
}

void
ProgressiveRender::setSnapshotHook(const std::function<void()>& hook)
{
    std::lock_guard<std::mutex> l(gPassHookMutex);

    gSnapshotHook = hook;
}
} // namespace HydraRender

namespace SceneCaches {
void
releaseRenderEngines()
{
    HydraRender::releaseAll();
}

void
releaseRenderEnginesAndWait()
{
    HydraRender::releaseAll();
    HydraRender::releaseAllCpuEngines();
    (void)HydraRender::getEngineCount();
    (void)HydraRender::getCpuEngineCount();
}

void
releaseRenderEnginesGpuMemory()
{
    HydraRender::releaseAllGpuMemory();
}

void
releaseCpuRenderEngines()
{
    HydraRender::releaseAllCpuEngines();
}

bool
releaseCpuRenderEnginesAndWait(int timeoutMs)
{
    return HydraRender::releaseAllCpuEnginesAndWait(timeoutMs);
}

bool
waitForViewerRenderWorkers(int timeoutMs)
{
    return HydraRender::ProgressiveRender::waitForDetachedWorkers(timeoutMs);
}
} // namespace SceneCaches

NATRON_NAMESPACE_EXIT
