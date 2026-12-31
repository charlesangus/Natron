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

#include "GeoFrustumCull.h"

#include <array>
#include <cstddef>
#include <exception>
#include <string>
#include <vector>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/Format.h"
#include "Engine/Geo/GeoGroupOps.h"
#include "Engine/Geo/GeoPacked.h"
#include "Engine/Geo/GeoTopology.h"
#include "Engine/KnobTypes.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Scene/GeoCameraProjection.h"
#include "Engine/Project.h"
#include "Engine/ScenePayload.h"

NATRON_NAMESPACE_ENTER

namespace {

const GeoGroupSelectionRules kGroupRules { { eGeoSelectionClassPoints, eGeoSelectionClassPrimitives },
                                           eGeoSelectionClassPoints };

bool
isPacked(GeoPrimitiveTypeEnum type)
{
    return type == eGeoPrimitivePackedGeometry || type == eGeoPrimitivePackedUSD;
}

} // anonymous namespace

bool
GeoFrustumCull::cull(GeoDetailBuilder& builder,
                     const GeoFrustumCullParams& params,
                     const FrustumCullTest& test,
                     std::string* info,
                     std::string* error)
{
    const GeoDetail& detail = builder.detail();
    GeoGroupSelection selection;
    if (!geoResolveGroupSelection(detail, params.group, params.groupType, kGroupRules, &selection, error)) {
        return false;
    }

    if (params.method == eGeoFrustumCullMethodPoints) {
        GeoElementMask selected = selection.elements(detail, eGeoAttribClassPoint);
        selected.resize(detail.elementOffsetSize(eGeoAttribClassPoint), 0);
        detail.pointMap().forEachLive([&](GeoIndex /*index*/, GeoOffset point) {
            const std::size_t i = std::size_t(point);
            if (selected[i] && !test.culled(detail.pointPosition(point))) {
                selected[i] = 0;
            }
        });
        const std::vector<GeoOffset> doomed = geoMaskedOffsets(selected);
        if (doomed.empty()) {
            return true;
        }
        std::vector<GeoOffset> primitives;
        detail.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
            const GeoVertexRange range = detail.primitiveVertices(prim);
            for (GeoOffset v = range.start; v < range.start + range.count; ++v) {
                if (selected[std::size_t(detail.vertexPoint(v))]) {
                    primitives.push_back(prim);
                    break;
                }
            }
        });
        if (!primitives.empty()) {
            builder.deletePrimitives(primitives, false);
        }
        builder.deletePoints(doomed, eGeoPointDeleteDegenerate);

        return true;
    }

    GeoElementMask selected = selection.elements(detail, eGeoAttribClassPrimitive);
    selected.resize(detail.elementOffsetSize(eGeoAttribClassPrimitive), 0);
    std::vector<GeoOffset> hidden;
    bool unpacked = false;
    detail.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        if (!selected[std::size_t(prim)]) {
            return;
        }
        if (!isPacked(detail.primitiveType(prim))) {
            unpacked = true;

            return;
        }
        const GeoVertexRange range = detail.primitiveVertices(prim);
        if (range.count > 0 && test.culled(detail.pointPosition(detail.vertexPoint(range.start)))) {
            hidden.push_back(prim);
        }
    });
    if (unpacked && info) {
        *info = "Only packed primitives can be hidden; the other primitives of the group stay visible.";
    }
    if (hidden.empty()) {
        return true;
    }
    GeoAttribute& lod = builder.addAttribute(eGeoAttribClassPrimitive,
                                             GeoAttributeDesc { kGeoViewportLodAttr, eGeoStorageString, 1, eGeoTypeInfoNone, false });
    for (GeoOffset prim : hidden) {
        lod.setString(std::size_t(prim), "hidden");
    }

    return true;
} // GeoFrustumCull::cull

GeoFrustumCull::GeoFrustumCull(NodePtr node)
    : NativeEffectBase(node)
{
}

GeoFrustumCull::~GeoFrustumCull()
{
}

const NodeSpec*
GeoFrustumCull::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
GeoFrustumCull::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    auto createChoice = [this, &page](const QString& label,
                                      const char* name,
                                      const QString& toolTip,
                                      const std::vector<ChoiceOption>& options,
                                      int defaultValue) {
        KnobChoicePtr knob = createKnob<KnobChoice>(label.toStdString());
        knob->setName(name);
        knob->setHintToolTip(toolTip.toStdString());
        knob->populateChoices(options);
        knob->setDefaultValue(defaultValue);
        knob->setAnimationEnabled(false);
        page->addKnob(knob);

        return knob;
    };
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

    _group.declare(this, page, kGeoFrustumCullParamGroup, kGeoFrustumCullParamGroupType, kGroupRules,
                   tr("The points or packed primitives that are culled when the camera does not see them. In Points "
                      "mode, any primitive that uses a culled point is removed with it, even if it is outside the group."));

    _method = createChoice(tr("Method"), kGeoFrustumCullParamMethod,
                           tr("What happens to what the camera does not see."),
                           { ChoiceOption("points", tr("Points").toStdString(),
                                          tr("Deletes the points of the group outside the view, and every primitive using "
                                             "one of them.")
                                              .toStdString()),
                             ChoiceOption("primitives", tr("Primitives").toStdString(),
                                          tr("Hides the packed primitives of the group whose anchor point is outside the "
                                             "view by setting their viewportlod attribute to hidden; they stay in the "
                                             "geometry. Other primitives cannot be hidden and stay visible.")
                                              .toStdString()) },
                           (int)eGeoFrustumCullMethodPoints);

    KnobStringPtr cameraPath = createKnob<KnobString>(tr("Camera Path").toStdString());
    cameraPath->setName(kGeoFrustumCullParamCameraPath);
    cameraPath->setHintToolTip(tr("The path of the camera prim in the scene on the Camera input. Empty uses the "
                                  "scene's first camera. The camera is read at the current frame.")
                                   .toStdString());
    cameraPath->setAnimationEnabled(false);
    cameraPath->setPrimPathHint(KnobString::ePrimPathHintPath);
    page->addKnob(cameraPath);
    _cameraPath = cameraPath;

    _padding = createDouble(tr("Padding"), kGeoFrustumCullParamPadding,
                            tr("Widens the frame by this fraction of its size, half on each side, so 0.1 keeps what is up "
                               "to 5% outside each edge. Motion blur is not accounted for: pad to keep what moves into "
                               "the frame during the shutter."),
                            0., 0.5);
    _backOffset = createDouble(tr("Back Offset"), kGeoFrustumCullParamBackOffset,
                               tr("Moves the frustum's apex this far back behind the camera, so what is just beside or "
                                  "behind the lens, which can still cast shadows or reflect into view, is kept."),
                               1., 10.);
    _limitDistance = createChoice(tr("Limit Distance"), kGeoFrustumCullParamLimitDistance,
                                  tr("Also culls by distance from the camera."),
                                  { ChoiceOption("none", tr("None").toStdString(),
                                                 tr("Only the frustum's sides cull.").toStdString()),
                                    ChoiceOption("distance", tr("Distance").toStdString(),
                                                 tr("Culls everything farther than Max Distance.").toStdString()),
                                    ChoiceOption("falloff", tr("Falloff").toStdString(),
                                                 tr("Culls a growing share from Min Distance, none, to Max Distance, all, "
                                                    "thinning the far field. Which ones go depends only on their positions, "
                                                    "so it does not flicker from frame to frame.")
                                                     .toStdString()) },
                                  (int)eFrustumCullLimitNone);
    _minDistance = createDouble(tr("Min Distance"), kGeoFrustumCullParamMinDistance,
                                tr("For Falloff: the distance from the camera where thinning starts. With Max Distance at "
                                   "or below it, everything beyond it is culled."),
                                100., 10000.);
    _maxDistance = createDouble(tr("Max Distance"), kGeoFrustumCullParamMaxDistance,
                                tr("The distance from the camera beyond which everything is culled."),
                                1000., 10000.);

    updateVisibility();
}

void
GeoFrustumCull::updateVisibility()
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
GeoFrustumCull::onKnobsLoaded()
{
    updateVisibility();
}

bool
GeoFrustumCull::knobChanged(KnobI* k,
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

StatusEnum
GeoFrustumCull::getPreferredMetadataAt(double /*time*/,
                                       ViewIdx /*view*/,
                                       NodeMetadata& metadata)
{
    // The scene payload is one per layer stack, not per frame, so nothing upstream tells the
    // cache that an animated camera changes the result from frame to frame.
    if (getInput(1)) {
        metadata.setIsFrameVarying(true);
    }

    return eStatusOK;
}

double
GeoFrustumCull::getFormatAspect() const
{
    Format format;
    getApp()->getProject()->getProjectDefaultFormat(&format);

    return (format.height() > 0) ? format.width() * format.getPixelAspectRatio() / format.height() : 1.;
}

GeoFrustumCullParams
GeoFrustumCull::readParams(double time,
                           ViewSpec view) const
{
    GeoFrustumCullParams p;
    p.group = _group.pattern(time, view);
    p.groupType = _group.type(time, view);
    if (const KnobChoicePtr method = _method.lock()) {
        p.method = (GeoFrustumCullMethodEnum)method->getValueAtTime(time, 0, view);
    }
    if (const KnobStringPtr cameraPath = _cameraPath.lock()) {
        p.cameraPath = cameraPath->getValueAtTime(time, 0, view);
    }
    auto number = [time, view](const KnobDoubleWPtr& weak,
                               double fallback) {
        const KnobDoublePtr knob = weak.lock();

        return knob ? knob->getValueAtTime(time, 0, view) : fallback;
    };
    p.padding = number(_padding, p.padding);
    p.backOffset = number(_backOffset, p.backOffset);
    if (const KnobChoicePtr limit = _limitDistance.lock()) {
        p.limit = (FrustumCullLimitEnum)limit->getValueAtTime(time, 0, view);
    }
    p.minDistance = number(_minDistance, p.minDistance);
    p.maxDistance = number(_maxDistance, p.maxDistance);

    return p;
}

StatusEnum
GeoFrustumCull::renderGeometry(const GeoRenderActionArgs& args,
                               GeoDetailConstPtr* outputDetail,
                               std::string* errorMessage)
{
    const GeoFrustumCullParams params = readParams(args.time, args.view);

    const EffectInstancePtr cameraInput = getInput(1);
    if (!cameraInput) {
        if (errorMessage) {
            *errorMessage = tr("GeoFrustumCull needs a scene with a camera on the Camera input.").toStdString();
        }

        return eStatusFailed;
    }
    std::string error;
    ScenePayload scene;
    if (cameraInput->evaluateScene(EvaluateSceneArgs(args.time, args.view), &scene, &error) != eRenderRoIRetCodeOk) {
        if (errorMessage) {
            *errorMessage = error;
        }

        return eStatusFailed;
    }
    std::array<double, 16> cameraToWorld {};
    std::array<double, 16> cameraToFrame {};
    std::string usedPath;
    if (!GeoCameraProjection::cameraMatrices(scene, params.cameraPath, args.time, getApp()->getProjectFrameRate(),
                                             getFormatAspect(), 0, &cameraToWorld, &cameraToFrame, &usedPath, &error,
                                             SceneEvaluationContext::current().loadSet, [this]() { return aborted(); })) {
        if (errorMessage && !aborted()) {
            *errorMessage = error;
        }

        return eStatusFailed;
    }
    FrustumCullParams cullParams;
    cullParams.padding = params.padding;
    cullParams.backOffset = params.backOffset;
    cullParams.limit = params.limit;
    cullParams.minDistance = params.minDistance;
    cullParams.maxDistance = params.maxDistance;
    const std::optional<FrustumCullTest> test = FrustumCullTest::create(cameraToWorld, cameraToFrame, cullParams);
    if (!test) {
        if (errorMessage) {
            *errorMessage = tr("The camera %1 has a singular transform.").arg(QString::fromStdString(usedPath)).toStdString();
        }

        return eStatusFailed;
    }

    std::string info;
    const StatusEnum status = renderGeometryFromInput(args, 0, [&params, &test, &info](GeoDetailBuilder& detail, std::string* error) {
        try {
            return cull(detail, params, *test, &info, error) ? eStatusOK : eStatusFailed;
        } catch (const std::exception& e) {
            if (error) {
                *error = e.what();
            }

            return eStatusFailed;
        } }, outputDetail, errorMessage);
    if (status == eStatusOK) {
        if (info.empty()) {
            clearPersistentMessage(false);
        } else {
            setPersistentMessage(eMessageTypeInfo, info);
        }
    }

    return status;
} // GeoFrustumCull::renderGeometry

NATRON_NAMESPACE_EXIT
