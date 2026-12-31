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

#include "USDFrustumCull.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include <QCoreApplication>
#include <QString>

#include "Engine/AppInstance.h"
#include "Engine/ChoiceOption.h"
#include "Engine/ContentHasher.h"
#include "Engine/Format.h"
#include "Engine/Geo/FrustumCullTest.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Scene/GeoCameraProjection.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneProjectionCameras.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/Project.h"
#include "Engine/SceneLoadSet.h"
#include "Engine/ScenePayload.h"

NATRON_NAMESPACE_ENTER

namespace {

const U64 kPointInstancerFilterKey = 0x50494e5354414e43ULL;

bool
attributeMightVary(const PXR_NS::UsdAttribute& attribute)
{
    return attribute && attribute.ValueMightBeTimeVarying();
}

bool
cameraMightVary(const PXR_NS::UsdGeomCamera& camera)
{
    return SceneProjectionCameras::transformMightVary(camera.GetPrim())
        || attributeMightVary(camera.GetProjectionAttr())
        || attributeMightVary(camera.GetFocalLengthAttr())
        || attributeMightVary(camera.GetHorizontalApertureAttr())
        || attributeMightVary(camera.GetVerticalApertureAttr())
        || attributeMightVary(camera.GetHorizontalApertureOffsetAttr())
        || attributeMightVary(camera.GetVerticalApertureOffsetAttr());
}

bool
instancerMightVary(const PXR_NS::UsdGeomPointInstancer& instancer)
{
    return SceneProjectionCameras::transformMightVary(instancer.GetPrim())
        || attributeMightVary(instancer.GetPositionsAttr())
        || attributeMightVary(instancer.GetIdsAttr())
        || attributeMightVary(instancer.GetInvisibleIdsAttr());
}

struct CameraSample {
    std::array<double, 16> cameraToWorld {};
    std::array<double, 16> cameraToFrame {};
};

// The invisibleIds one instancer gets: a default when frames is empty, else one per frame.
struct InstancerIds {
    PXR_NS::SdfPath path;
    std::vector<double> frames;
    std::vector<PXR_NS::VtInt64Array> invisible;
};

PXR_NS::VtInt64Array
cullInstancer(const PXR_NS::UsdGeomPointInstancer& instancer,
              const PXR_NS::UsdTimeCode& time,
              const FrustumCullTest& test)
{
    PXR_NS::VtVec3fArray positions;
    instancer.GetPositionsAttr().Get(&positions, time);
    PXR_NS::VtInt64Array ids;
    instancer.GetIdsAttr().Get(&ids, time);
    const bool useIds = (ids.size() == positions.size());
    PXR_NS::VtInt64Array existing;
    instancer.GetInvisibleIdsAttr().Get(&existing, time);

    PXR_NS::UsdGeomXformCache xformCache(time);
    const PXR_NS::GfMatrix4d localToWorld = xformCache.GetLocalToWorldTransform(instancer.GetPrim());

    std::vector<std::int64_t> invisible(existing.cbegin(), existing.cend());
    for (std::size_t i = 0; i < positions.size(); ++i) {
        const PXR_NS::GfVec3d world = localToWorld.Transform(PXR_NS::GfVec3d(positions[i]));
        if (test.culled({ world[0], world[1], world[2] })) {
            invisible.push_back(useIds ? ids[i] : (std::int64_t)i);
        }
    }
    std::sort(invisible.begin(), invisible.end());
    invisible.erase(std::unique(invisible.begin(), invisible.end()), invisible.end());

    return PXR_NS::VtInt64Array(invisible.begin(), invisible.end());
}

} // anonymous namespace

USDFrustumCull::USDFrustumCull(NodePtr node)
    : NativeEffectBase(node)
{
}

USDFrustumCull::~USDFrustumCull()
{
}

const NodeSpec*
USDFrustumCull::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
USDFrustumCull::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    auto createDouble = [this, &page](const QString& label,
                                      const char* name,
                                      const QString& toolTip,
                                      double defaultValue,
                                      double displayMaximum) {
        KnobDoublePtr knob = createKnob<KnobDouble>(label.toStdString());
        knob->setName(name);
        knob->setHintToolTip(toolTip.toStdString());
        knob->setDefaultValue(defaultValue);
        knob->setMinimum(0.);
        knob->setDisplayMinimum(0.);
        knob->setDisplayMaximum(displayMaximum);
        page->addKnob(knob);

        return knob;
    };

    _pointInstancers.create(this, page, kUSDFrustumCullParamPointInstancers, tr("Point Instancers"),
                            tr("The point instancers whose instances are hidden when the camera does not see them. "
                               "Matched prims that are not point instancers are left alone."));

    KnobStringPtr cameraPath = createKnob<KnobString>(tr("Camera Path").toStdString());
    cameraPath->setName(kUSDFrustumCullParamCameraPath);
    cameraPath->setHintToolTip(tr("The path of the camera prim in the scene. Empty uses the scene's first camera.")
                                   .toStdString());
    cameraPath->setAnimationEnabled(false);
    cameraPath->setPrimPathHint(KnobString::ePrimPathHintPath);
    page->addKnob(cameraPath);
    _cameraPath = cameraPath;

    _padding = createDouble(tr("Padding"), kUSDFrustumCullParamPadding,
                            tr("Widens the frame by this fraction of its size, half on each side, so 0.1 keeps what is up "
                               "to 5% outside each edge. Motion blur is not accounted for: pad to keep what moves into "
                               "the frame during the shutter."),
                            0., 0.5);
    _backOffset = createDouble(tr("Back Offset"), kUSDFrustumCullParamBackOffset,
                               tr("Moves the frustum's apex this far back behind the camera, so what is just beside or "
                                  "behind the lens, which can still cast shadows or reflect into view, is kept."),
                               0., 10.);

    KnobChoicePtr limit = createKnob<KnobChoice>(tr("Limit Distance").toStdString());
    limit->setName(kUSDFrustumCullParamLimitDistance);
    limit->setHintToolTip(tr("Also culls by distance from the camera.").toStdString());
    limit->populateChoices({ ChoiceOption("none", tr("None").toStdString(),
                                          tr("Only the frustum's sides cull.").toStdString()),
                             ChoiceOption("distance", tr("Distance").toStdString(),
                                          tr("Culls everything farther than Max Distance.").toStdString()),
                             ChoiceOption("falloff", tr("Falloff").toStdString(),
                                          tr("Culls a growing share from Min Distance, none, to Max Distance, all, "
                                             "thinning the far field. Which ones go depends only on their positions, "
                                             "so it does not flicker from frame to frame.")
                                              .toStdString()) });
    limit->setDefaultValue((int)eFrustumCullLimitNone);
    limit->setAnimationEnabled(false);
    page->addKnob(limit);
    _limitDistance = limit;

    _minDistance = createDouble(tr("Min Distance"), kUSDFrustumCullParamMinDistance,
                                tr("For Falloff: the distance from the camera where thinning starts. With Max Distance at "
                                   "or below it, everything beyond it is culled."),
                                1000., 10000.);
    _maxDistance = createDouble(tr("Max Distance"), kUSDFrustumCullParamMaxDistance,
                                tr("The distance from the camera beyond which everything is culled."),
                                1000., 10000.);

    updateVisibility();
} // USDFrustumCull::initializeKnobs

void
USDFrustumCull::updateVisibility()
{
    const KnobChoicePtr limit = _limitDistance.lock();
    const KnobDoublePtr minDistance = _minDistance.lock();
    const KnobDoublePtr maxDistance = _maxDistance.lock();
    if (!limit || !minDistance || !maxDistance) {
        return;
    }
    const int mode = limit->getValue();
    minDistance->setSecret(mode != (int)eFrustumCullLimitFalloff);
    maxDistance->setSecret(mode == (int)eFrustumCullLimitNone);
}

void
USDFrustumCull::onKnobsLoaded()
{
    updateVisibility();
}

bool
USDFrustumCull::knobChanged(KnobI* k,
                            ValueChangedReasonEnum /*reason*/,
                            ViewSpec /*view*/,
                            double /*time*/,
                            bool /*originatedFromMainThread*/)
{
    const KnobChoicePtr limit = _limitDistance.lock();
    if (limit && k == limit.get()) {
        updateVisibility();

        return true;
    }

    return false;
}

double
USDFrustumCull::getFormatAspect() const
{
    Format format;
    getApp()->getProject()->getProjectDefaultFormat(&format);

    return (format.height() > 0) ? format.width() * format.getPixelAspectRatio() / format.height() : 1.;
}

StatusEnum
USDFrustumCull::renderScene(const SceneRenderActionArgs& args,
                            ScenePayload* outputScene,
                            std::string* errorMessage)
{
    const ScenePayload upstream = args.getInputScene(0);
    const std::string pattern = _pointInstancers.getExpression();
    const KnobStringPtr cameraPathKnob = _cameraPath.lock();
    const std::string cameraPath = cameraPathKnob ? QString::fromStdString(cameraPathKnob->getValue()).trimmed().toStdString() : std::string();
    const KnobDoublePtr padding = _padding.lock();
    const KnobDoublePtr backOffset = _backOffset.lock();
    const KnobChoicePtr limit = _limitDistance.lock();
    const KnobDoublePtr minDistance = _minDistance.lock();
    const KnobDoublePtr maxDistance = _maxDistance.lock();
    if (!padding || !backOffset || !limit || !minDistance || !maxDistance) {
        *outputScene = upstream;

        return eStatusOK;
    }

    if (!PrimSelector::validate(pattern, errorMessage)) {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    if (upstream.isEmpty() || PrimSelector::isBlank(pattern)) {
        *outputScene = upstream;
        clearPersistentMessage(false);

        return eStatusOK;
    }

    SceneLayerMemo::Key layerKey;
    if (!getSceneLayerKey(SceneLayerReads(), &layerKey, errorMessage)) {
        return eStatusFailed;
    }
    const double fps = layerKey.framesPerSecond;
    SceneLayerEdit range;
    range.firstFrame = layerKey.firstFrame;
    range.lastFrame = layerKey.lastFrame;
    const std::vector<double> frames = SceneNodeAuthoring::getSampleFrames(range);
    if (frames.empty()) {
        *outputScene = upstream;
        clearPersistentMessage(false);

        return eStatusOK;
    }
    const double aspect = getFormatAspect();
    const std::function<bool()> isAborted = [this]() { return aborted(); };

    if (args.context.reach) {
        args.context.reach->add(std::vector<std::string>(1, cameraPath.empty() ? std::string("/") : cameraPath));
    }
    std::vector<CameraSample> cameraSamples(1);
    std::string usedPath;
    if (!GeoCameraProjection::cameraMatrices(upstream, cameraPath, frames.front(), fps, aspect, 0,
                                             &cameraSamples.front().cameraToWorld, &cameraSamples.front().cameraToFrame,
                                             &usedPath, errorMessage, args.context.loadSet, isAborted)) {
        if (!aborted()) {
            setPersistentMessage(eMessageTypeError, *errorMessage);
        }

        return eStatusFailed;
    }

    const bool knobsAnimated = SceneNodeAuthoring::isAnimated(padding) || SceneNodeAuthoring::isAnimated(backOffset)
        || SceneNodeAuthoring::isAnimated(minDistance) || SceneNodeAuthoring::isAnimated(maxDistance);
    const SceneNodeAuthoring::PatternFilter isPointInstancer = [](const PXR_NS::UsdPrim& prim) {
        return prim.IsA<PXR_NS::UsdGeomPointInstancer>();
    };
    SceneNodeAuthoring::PatternMatches found;
    bool cameraVaries = false;
    {
        SceneQueryPool::Lease lease;
        if (!SceneNodeAuthoring::matchPattern(&_matches, upstream, pattern, args.context, kPointInstancerFilterKey, isPointInstancer, &lease, &found, errorMessage)) {
            setPersistentMessage(eMessageTypeError, *errorMessage);

            return eStatusFailed;
        }
        if (found.paths.empty()) {
            *outputScene = upstream;
            setPersistentMessage(eMessageTypeWarning,
                                 SceneNodeAuthoring::describeNoMatch(pattern, found, tr("the scene is passed through unchanged").toStdString()));

            return eStatusOK;
        }
        if (!lease.isValid()) {
            lease = SceneQueryPool::instance().borrow(upstream, args.context.loadSet, errorMessage, isAborted);
        }
        const PXR_NS::UsdStageRefPtr stage = lease.getStage();
        if (!stage) {
            if (lease.wasAborted()) {
                return eStatusFailed;
            }
            if (errorMessage->empty()) {
                *errorMessage = tr("USD could not compose the input scene.").toStdString();
            }
            setPersistentMessage(eMessageTypeError, *errorMessage);

            return eStatusFailed;
        }
        const PXR_NS::UsdGeomCamera camera(stage->GetPrimAtPath(PXR_NS::SdfPath(usedPath)));
        cameraVaries = camera && cameraMightVary(camera);
    }

    // The camera is read with the scene given back: cameraMatrices() borrows a stage of its own.
    if (cameraVaries || knobsAnimated) {
        cameraSamples.resize(frames.size());
        std::string samplePath;
        for (std::size_t f = 1; f < frames.size(); ++f) {
            if (!GeoCameraProjection::cameraMatrices(upstream, usedPath, frames[f], fps, aspect, 0,
                                                     &cameraSamples[f].cameraToWorld, &cameraSamples[f].cameraToFrame,
                                                     &samplePath, errorMessage, args.context.loadSet, isAborted)) {
                if (!aborted()) {
                    setPersistentMessage(eMessageTypeError, *errorMessage);
                }

                return eStatusFailed;
            }
        }
    }

    std::vector<std::optional<FrustumCullTest>> tests(cameraSamples.size());
    for (std::size_t f = 0; f < cameraSamples.size(); ++f) {
        FrustumCullParams params;
        params.padding = padding->getValueAtTime(frames[f]);
        params.backOffset = backOffset->getValueAtTime(frames[f]);
        params.limit = (FrustumCullLimitEnum)limit->getValue();
        params.minDistance = minDistance->getValueAtTime(frames[f]);
        params.maxDistance = maxDistance->getValueAtTime(frames[f]);
        tests[f] = FrustumCullTest::create(cameraSamples[f].cameraToWorld, cameraSamples[f].cameraToFrame, params);
        if (!tests[f]) {
            *errorMessage = tr("The camera %1 has a singular transform.").arg(QString::fromStdString(usedPath)).toStdString();
            setPersistentMessage(eMessageTypeError, *errorMessage);

            return eStatusFailed;
        }
    }

    std::vector<InstancerIds> results;
    {
        SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(upstream, args.context.loadSet, errorMessage, isAborted);
        const PXR_NS::UsdStageRefPtr stage = lease.getStage();
        if (!stage) {
            if (lease.wasAborted()) {
                return eStatusFailed;
            }
            if (errorMessage->empty()) {
                *errorMessage = tr("USD could not compose the input scene.").toStdString();
            }
            setPersistentMessage(eMessageTypeError, *errorMessage);

            return eStatusFailed;
        }
        for (const PXR_NS::SdfPath& path : found.paths) {
            const PXR_NS::UsdGeomPointInstancer instancer(stage->GetPrimAtPath(path));
            if (!instancer) {
                continue;
            }
            InstancerIds ids;
            ids.path = path;
            if (knobsAnimated || cameraVaries || instancerMightVary(instancer)) {
                ids.frames = frames;
                for (std::size_t f = 0; f < frames.size(); ++f) {
                    if (aborted()) {
                        return eStatusFailed;
                    }
                    const FrustumCullTest& test = *tests[std::min(f, tests.size() - 1)];
                    const PXR_NS::UsdTimeCode time(SceneOps::frameToTimeCode(upstream, frames[f], fps));
                    ids.invisible.push_back(cullInstancer(instancer, time, test));
                }
            } else {
                const PXR_NS::UsdTimeCode time(SceneOps::frameToTimeCode(upstream, frames.front(), fps));
                ids.invisible.push_back(cullInstancer(instancer, time, *tests.front()));
            }
            results.push_back(std::move(ids));
        }
    }

    ContentHasher facts;
    SceneNodeAuthoring::appendUpstreamMetadata(upstream, &facts);
    facts.appendU64(results.size());
    for (const InstancerIds& ids : results) {
        facts.appendString(ids.path.GetString());
        facts.appendU64(ids.frames.size());
        for (double frame : ids.frames) {
            facts.appendDouble(frame);
        }
        for (const PXR_NS::VtInt64Array& invisible : ids.invisible) {
            facts.appendU64(invisible.size());
            facts.appendBytes(invisible.cdata(), invisible.size() * sizeof(std::int64_t));
        }
    }
    bool animated = false;
    for (const InstancerIds& ids : results) {
        animated = animated || !ids.frames.empty();
    }

    SceneLayerMemo::AuthorFunc author = [results](const SceneLayerEdit& edit,
                                                  std::string* error) {
        PXR_NS::UsdStageRefPtr stage = SceneNodeAuthoring::openLayerStage(edit, error);
        if (!stage) {
            if (error->empty()) {
                *error = tr("USD could not open the node's layer.").toStdString();
            }

            return false;
        }
        for (const InstancerIds& ids : results) {
            const PXR_NS::UsdPrim prim = stage->OverridePrim(ids.path);
            const PXR_NS::UsdAttribute attribute = prim ? PXR_NS::UsdGeomPointInstancer(prim).CreateInvisibleIdsAttr() : PXR_NS::UsdAttribute();
            bool authored = bool(attribute);
            if (authored && ids.frames.empty()) {
                authored = attribute.Set(ids.invisible.front());
            } else {
                for (std::size_t s = 0; authored && (s < ids.frames.size()); ++s) {
                    authored = attribute.Set(ids.invisible[s], SceneNodeAuthoring::frameToTimeCode(edit, ids.frames[s]));
                }
            }
            if (!authored) {
                *error = tr("USD could not author the invisible ids of %1.").arg(QString::fromStdString(ids.path.GetString())).toStdString();

                return false;
            }
        }

        return true;
    };

    SceneLayerReads reads;
    reads.upstream = SceneLayerMemo::Key::eUpstreamReadFacts;
    reads.factsDigest = facts.finalize();
    reads.frameRange = animated;
    reads.valuesRead = true;
    reads.valuesReadUnder = layerKey;
    if (!emitSceneLayer(upstream, reads, author, outputScene, errorMessage)) {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    clearPersistentMessage(false);

    return eStatusOK;
} // USDFrustumCull::renderScene

NATRON_NAMESPACE_EXIT
