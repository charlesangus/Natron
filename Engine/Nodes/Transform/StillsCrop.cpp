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

/*
 * Knobs, defaults and the crop follow darktable's crop and clipping modules and its composition
 * guides, darktable master (commit f100cb1), src/iop/crop.c, src/iop/clipping.c and
 * src/gui/guides.c, Copyright (C) the darktable developers, distributed under the GNU GPL version
 * 3 or later.
 */

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "StillsCrop.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdio>
#include <list>
#include <string>
#include <utility>
#include <vector>

#include <QCoreApplication>
#include <QMetaObject>
#include <QThread>

#include "Engine/AppInstance.h"
#include "Engine/ChoiceOption.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/KnobReader.h"
#include "Engine/OverlayDrawList.h"
#include "Engine/OverlayPath.h"
#include "Engine/OverlaySupport.h"
#include "Engine/PluginActionShortcut.h"
#include "Engine/Project.h"
#include "Engine/RenderContext.h"
#include "Engine/RenderScale.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewerInstance.h"

NATRON_NAMESPACE_ENTER

using StillsCropGeometry::AspectEnum;
using StillsCropGeometry::Box;
using StillsCropGeometry::CropOrientationEnum;
using StillsCropGeometry::GuideEnum;

namespace {
RectD
toCanonical(const RectI& r,
            double par)
{
    if ((r.x2 <= r.x1) || (r.y2 <= r.y1)) {
        return RectD(0., 0., 0., 0.);
    }

    return RectD(r.x1 * par, r.y1, r.x2 * par, r.y2);
}

void
setSecretAndDisabled(const KnobIPtr& knob,
                     bool secret)
{
    if (!knob) {
        return;
    }
    knob->setSecret(secret);
    knob->setAllDimensionsEnabled(!secret);
}

// A key at time on an animated knob, the value otherwise.
template <typename KNOB, typename T>
void
setPluginValue(const std::shared_ptr<KNOB>& knob,
               T value,
               double time)
{
    if (!knob) {
        return;
    }
    if (knob->isAnimated(0, ViewSpec::all())) {
        knob->setValueAtTime(time, value, ViewSpec::all(), 0, eValueChangedReasonPluginEdited, NULL);
    } else {
        knob->setValue(value, ViewSpec::all(), 0, eValueChangedReasonPluginEdited, NULL);
    }
}

std::vector<ChoiceOption>
options(const std::vector<std::pair<const char*, QString>>& entries)
{
    std::vector<ChoiceOption> ret;

    for (std::size_t i = 0; i < entries.size(); ++i) {
        ret.push_back(ChoiceOption(entries[i].first, entries[i].second.toStdString(), ""));
    }

    return ret;
}

// How close to a corner or an edge of the crop, in screen pixels, a press grabs it.
constexpr double kGrabPixels = 8.;
constexpr double kStraightenMinPixels = 3.;
constexpr float kGuideAlpha = 0.7f;
constexpr float kFineGuideAlpha = 0.35f;
constexpr float kContextDimAlpha = 0.6f;

using OverlaySpace = StillsCrop::OverlaySpaceEnum;

void
mapPoint(const TransformMath::Mat3& m,
         double x,
         double y,
         double* ox,
         double* oy)
{
    const TransformMath::Point3 p = m * TransformMath::Point3(x, y, 1.);
    *ox = p.x / p.z;
    *oy = p.y / p.z;
}

void
frameToView(const StillsCropGeometry::Result& r,
            OverlaySpace space,
            double fx,
            double fy,
            double* vx,
            double* vy)
{
    switch (space) {
    case StillsCrop::eOverlaySpaceOutput:
        *vx = fx - r.outputBox.x1;
        *vy = fy - r.outputBox.y1;
        break;
    case StillsCrop::eOverlaySpaceFrame:
        *vx = fx;
        *vy = fy;
        break;
    case StillsCrop::eOverlaySpaceSource:
        mapPoint(r.frameToSource, fx, fy, vx, vy);
        break;
    }
}

void
viewToFrame(const StillsCropGeometry::Result& r,
            OverlaySpace space,
            double vx,
            double vy,
            double* fx,
            double* fy)
{
    switch (space) {
    case StillsCrop::eOverlaySpaceOutput:
        *fx = vx + r.outputBox.x1;
        *fy = vy + r.outputBox.y1;
        break;
    case StillsCrop::eOverlaySpaceFrame:
        *fx = vx;
        *fy = vy;
        break;
    case StillsCrop::eOverlaySpaceSource:
        mapPoint(r.sourceToFrame, vx, vy, fx, fy);
        break;
    }
}

void
viewToSource(const StillsCropGeometry::Result& r,
             OverlaySpace space,
             double vx,
             double vy,
             double* sx,
             double* sy)
{
    switch (space) {
    case StillsCrop::eOverlaySpaceOutput:
        mapPoint(r.outputToSource, vx, vy, sx, sy);
        break;
    case StillsCrop::eOverlaySpaceFrame:
        mapPoint(r.frameToSource, vx, vy, sx, sy);
        break;
    case StillsCrop::eOverlaySpaceSource:
        *sx = vx;
        *sy = vy;
        break;
    }
}

// The part of the convex polygon in where coordinate axis (0 x, 1 y) is on keep's side of edge
// (below it for keep -1, above it for 1).
std::vector<OverlayDrawList::Point>
clipToHalfPlane(const std::vector<OverlayDrawList::Point>& in,
                int axis,
                double edge,
                int keep)
{
    std::vector<OverlayDrawList::Point> out;
    const auto coord = [axis](const OverlayDrawList::Point& p) {
        return axis == 0 ? p.x : p.y;
    };
    const auto inside = [&](const OverlayDrawList::Point& p) {
        return (coord(p) - edge) * keep >= 0.;
    };
    const std::size_t n = in.size();
    for (std::size_t i = 0; i < n; ++i) {
        const OverlayDrawList::Point& a = in[i];
        const OverlayDrawList::Point& b = in[(i + 1) % n];
        if (inside(a)) {
            out.push_back(a);
        }
        if (inside(a) != inside(b)) {
            const double t = (edge - coord(a)) / (coord(b) - coord(a));
            OverlayDrawList::Point p;
            p.x = a.x + t * (b.x - a.x);
            p.y = a.y + t * (b.y - a.y);
            out.push_back(p);
        }
    }

    return out;
}

double
wrapDegrees(double degrees)
{
    double d = std::fmod(degrees + 180., 360.);
    if (d < 0.) {
        d += 360.;
    }

    return d - 180.;
}

// darktable's "W x H (ratio)" readout.
std::string
sizeLabel(const StillsCropGeometry::Result& r)
{
    const int w = r.output.width();
    const int h = r.output.height();
    const double ratio = (h > 0) ? (w * r.par / h) : 1.;
    char ratioText[32];

    if (std::abs(ratio - 1.) < 0.005) {
        std::snprintf(ratioText, sizeof(ratioText), "(1 : 1)");
    } else if (ratio < 1.) {
        std::snprintf(ratioText, sizeof(ratioText), "(1 : %.2f)", 1. / ratio);
    } else {
        std::snprintf(ratioText, sizeof(ratioText), "(%.2f : 1)", ratio);
    }
    char text[96];
    std::snprintf(text, sizeof(text), "%d x %d %s", w, h, ratioText);

    return text;
}
} // anonymous namespace

StillsCropOp::Params
StillsCropOp::bake(const KnobReader& reader) const
{
    Params p;

    p.time = reader.time();
    p.view = reader.view();
    p.geometry.rotation = reader.value(rotation);
    p.geometry.aspect = (AspectEnum)reader.value(aspect);
    p.geometry.customAspectWidth = reader.value(customAspect, 0);
    p.geometry.customAspectHeight = reader.value(customAspect, 1);
    p.geometry.orientation = (CropOrientationEnum)reader.value(orientation);
    p.geometry.marginLeft = reader.value(marginLeft);
    p.geometry.marginRight = reader.value(marginRight);
    p.geometry.marginTop = reader.value(marginTop);
    p.geometry.marginBottom = reader.value(marginBottom);
    p.geometry.autoCrop = reader.value(autoCrop);
    p.filter = filterKnobs.read(reader);
    p.clamp = reader.value(clamp);
    p.context = node && node->contextShown();

    return p;
}

bool
StillsCropOp::isIdentity(const Params& params,
                         const PassContext& /*context*/) const
{
    if (!node) {
        return true;
    }
    RectI format;
    double par = 1.;
    node->getSourceFormat(params.time, params.view, &format, &par);
    const StillsCropGeometry::Result r = StillsCropGeometry::compute(format, par, params.geometry);

    return params.context ? r.unrotated : r.identity;
}

ResampleSettings
StillsCropOp::settings(const Params& params,
                       const PassContext& context) const
{
    ResampleSettings s;

    s.filter = params.filter;
    s.clamp = params.clamp;
    s.invert = false;
    s.transformIsIdentity = isIdentity(params, context);

    return s;
}

bool
StillsCropOp::transform(const Params& params,
                        const PassContext& context,
                        double /*amount*/,
                        bool invert,
                        TransformMath::Mat3* matrix) const
{
    if (!node) {
        return false;
    }
    RectI format;
    double par = 1.;
    node->getSourceFormat(params.time, params.view, &format, &par);
    if (context.pixelAspectRatio > 0.) {
        par = context.pixelAspectRatio;
    }
    const StillsCropGeometry::Result r = StillsCropGeometry::compute(format, par, params.geometry);
    if (params.context) {
        if (r.unrotated) {
            return false;
        }
        *matrix = invert ? r.sourceToFrame : r.frameToSource;

        return true;
    }
    if (r.identity || r.output.isNull()) {
        return false;
    }
    *matrix = invert ? r.sourceToOutput : r.outputToSource;

    return true;
}

bool
StillsCropOp::canConcatenate() const
{
    return false;
}

StillsCrop::StillsCrop(NodePtr node)
    : ImageNode<StillsCropOp>(node)
{
    op().node = this;
}

StillsCrop::~StillsCrop()
{
    if (_contextReads.exchange(false)) {
        removeViewerDisplayReader(_displayReaderId);
        invalidateRenderContextReads();
    }
}

void
StillsCrop::initializeKnobs()
{
    const KnobPagePtr page = createControlsPage();
    StillsCropOp& o = op();

    const auto makeDouble = [&](const QString& label, const char* name, const QString& hint, double def, double mini, double maxi,
                                double dispMin, double dispMax) {
        KnobDoublePtr knob = createKnob<KnobDouble>(label);
        knob->setName(name);
        knob->setHintToolTip(hint);
        knob->setMinimum(mini);
        knob->setMaximum(maxi);
        knob->setDisplayMinimum(dispMin);
        knob->setDisplayMaximum(dispMax);
        knob->setDefaultValue(def);
        knob->setIsMetadataSlave(true);
        page->addKnob(knob);

        return knob;
    };
    const auto makeChoice = [&](const QString& label, const char* name, const QString& hint, const std::vector<ChoiceOption>& entries, int def) {
        KnobChoicePtr knob = createKnob<KnobChoice>(label);
        knob->setName(name);
        knob->setHintToolTip(hint);
        knob->populateChoices(entries);
        knob->setDefaultValue(def);
        page->addKnob(knob);

        return knob;
    };
    const auto makeButton = [&](const QString& label, const char* name, const QString& hint) {
        KnobButtonPtr knob = createKnob<KnobButton>(label);
        knob->setName(name);
        knob->setHintToolTip(hint);
        knob->setEvaluateOnChange(false);
        page->addKnob(knob);

        return knob;
    };
    // Overlay only: never part of the render.
    const auto makeGuideKnob = [](const KnobIPtr& knob) {
        knob->setAnimationEnabled(false);
        knob->setEvaluateOnChange(false);
        knob->setHashExempt(true);
    };

    KnobDoublePtr rotation = makeDouble(tr("Rotation"), kStillsCropParamRotation,
                                        tr("Straighten the picture: turn it about the source format's centre, in degrees. Positive angles turn "
                                           "it counter-clockwise, the same sign as darktable's displayed angle."),
                                        0., -180., 180., -45., 45.);
    rotation->setValueRole(eValueRoleRotate);
    o.rotation = rotation;

    KnobChoicePtr aspect = makeChoice(tr("Aspect"), kStillsCropParamAspect,
                                      tr("The width-to-height ratio of the crop. Free keeps the box the margins give; the others fit the "
                                         "largest box of that ratio, centred, inside it. Original is the source's ratio."),
                                      options({ { "free", tr("Free") },
                                                { "original", tr("Original") },
                                                { "1:1", tr("1:1") },
                                                { "4:5", tr("4:5") },
                                                { "3:2", tr("3:2") },
                                                { "16:9", tr("16:9") },
                                                { "custom", tr("Custom") } }),
                                      (int)StillsCropGeometry::eAspectOriginal);
    aspect->setIsMetadataSlave(true);
    o.aspect = aspect;

    KnobDoublePtr customAspect = createKnob<KnobDouble>(tr("Custom Aspect"), 2);
    customAspect->setName(kStillsCropParamCustomAspect);
    customAspect->setHintToolTip(tr("The ratio of the Custom aspect, as width and height; their order does not matter, Orientation "
                                    "decides which side is the longer."));
    const double customDefaults[2] = { 3., 2. };
    for (int d = 0; d < 2; ++d) {
        customAspect->setMinimum(0.01, d);
        customAspect->setMaximum(1000., d);
        customAspect->setDisplayMinimum(1., d);
        customAspect->setDisplayMaximum(21., d);
        customAspect->setDefaultValue(customDefaults[d], d);
    }
    customAspect->setIsMetadataSlave(true);
    page->addKnob(customAspect);
    o.customAspect = customAspect;

    KnobChoicePtr orientation = makeChoice(tr("Orientation"), kStillsCropParamOrientation,
                                           tr("Whether the crop is wider than tall. Auto follows the straightened picture, so a quarter turn "
                                              "of a landscape photograph gives a portrait crop."),
                                           options({ { "auto", tr("Auto") },
                                                     { "landscape", tr("Landscape") },
                                                     { "portrait", tr("Portrait") } }),
                                           (int)StillsCropGeometry::eOrientationAuto);
    orientation->setIsMetadataSlave(true);
    orientation->setAddNewLine(false);
    o.orientation = orientation;

    _swapOrientation = makeButton(tr("Swap Orientation"), kStillsCropParamSwapOrientation,
                                  tr("Swap the crop between landscape and portrait."));

    const QString marginHint = tr("The part of the straightened picture's %1 cut away on that side, in percent.");
    o.marginLeft = makeDouble(tr("Margin Left"), kStillsCropParamMarginLeft, marginHint.arg(tr("width")), 0., 0., 100., 0., 100.);
    o.marginRight = makeDouble(tr("Margin Right"), kStillsCropParamMarginRight, marginHint.arg(tr("width")), 0., 0., 100., 0., 100.);
    o.marginTop = makeDouble(tr("Margin Top"), kStillsCropParamMarginTop, marginHint.arg(tr("height")), 0., 0., 100., 0., 100.);
    o.marginBottom = makeDouble(tr("Margin Bottom"), kStillsCropParamMarginBottom, marginHint.arg(tr("height")), 0., 0., 100., 0., 100.);

    KnobBoolPtr autoCrop = createKnob<KnobBool>(tr("Auto Crop"));
    autoCrop->setName(kStillsCropParamAutoCrop);
    autoCrop->setHintToolTip(tr("Shrink the crop about the picture's centre so no empty corner of the rotated picture shows. Off, the "
                                "crop frames the whole rotated picture and the corners are transparent."));
    autoCrop->setDefaultValue(true);
    autoCrop->setIsMetadataSlave(true);
    autoCrop->setAddNewLine(false);
    page->addKnob(autoCrop);
    o.autoCrop = autoCrop;

    _resetCrop = makeButton(tr("Reset Crop"), kStillsCropParamResetCrop, tr("Set the margins and the rotation back to 0."));

    KnobChoicePtr guides = makeChoice(tr("Guides"), kStillsCropParamGuides,
                                      tr("The composition guides drawn inside the crop in the viewer."),
                                      options({ { "none", tr("None") },
                                                { "grid", tr("Grid") },
                                                { "ruleOfThirds", tr("Rule Of Thirds") },
                                                { "metering", tr("Metering") },
                                                { "perspective", tr("Perspective") },
                                                { "diagonalMethod", tr("Diagonal Method") },
                                                { "harmoniousTriangles", tr("Harmonious Triangles") },
                                                { "goldenSections", tr("Golden Sections") },
                                                { "goldenSpiral", tr("Golden Spiral") },
                                                { "goldenSpiralSections", tr("Golden Spiral Sections") },
                                                { "goldenMean", tr("Golden Mean") } }),
                                      (int)StillsCropGeometry::eGuideRuleOfThirds);
    makeGuideKnob(guides);
    _guides = guides;

    KnobChoicePtr guidesFlip = makeChoice(tr("Guides Flip"), kStillsCropParamGuidesFlip,
                                          tr("Mirror the harmonious triangles and the golden guides."),
                                          options({ { "none", tr("None") },
                                                    { "horizontal", tr("Horizontal") },
                                                    { "vertical", tr("Vertical") },
                                                    { "both", tr("Both") } }),
                                          (int)StillsCropGeometry::eGuidesFlipNone);
    makeGuideKnob(guidesFlip);
    _guidesFlip = guidesFlip;

    const auto makeGridKnob = [&](const QString& label, const char* name, const QString& hint, int maxi) {
        KnobIntPtr knob = createKnob<KnobInt>(label);
        knob->setName(name);
        knob->setHintToolTip(hint);
        knob->setMinimum(0);
        knob->setMaximum(maxi);
        knob->setDisplayMinimum(0);
        knob->setDisplayMaximum(maxi);
        knob->setDefaultValue(3);
        makeGuideKnob(knob);
        page->addKnob(knob);

        return knob;
    };
    _gridHorizontal = makeGridKnob(tr("Grid Horizontal"), kStillsCropParamGridHorizontal, tr("The number of horizontal grid lines."), 12);
    _gridVertical = makeGridKnob(tr("Grid Vertical"), kStillsCropParamGridVertical, tr("The number of vertical grid lines."), 12);
    _gridSubdivisions = makeGridKnob(tr("Grid Subdivisions"), kStillsCropParamGridSubdivisions,
                                     tr("The number of fainter lines between two grid lines."), 10);

    KnobBoolPtr showContext = createKnob<KnobBool>(tr("Show Context"));
    showContext->setName(kStillsCropParamShowContext);
    showContext->setHintToolTip(tr("While this panel is open, show the whole straightened picture in the viewer, darkened outside the "
                                   "crop, so the crop is edited in place and the picture stays still under it. Off, the viewer shows the "
                                   "crop as it is output. Only the viewer shows it: renders, Writes and exports always get the crop."));
    showContext->setDefaultValue(true);
    showContext->setInViewerContextLabel(tr("Show Context"));
    makeGuideKnob(showContext);
    page->addKnob(showContext);
    _showContext = showContext;

    KnobBoolPtr setsProjectFormat = createKnob<KnobBool>(tr("Sets Project Format"));
    setsProjectFormat->setName(kStillsCropParamSetsProjectFormat);
    setsProjectFormat->setHintToolTip(tr("Keep the project format equal to this node's output format. Turn it on for one node only: "
                                         "the last one to change wins."));
    setsProjectFormat->setDefaultValue(false);
    setsProjectFormat->setAnimationEnabled(false);
    setsProjectFormat->setEvaluateOnChange(false);
    setsProjectFormat->setHashExempt(true);
    page->addKnob(setsProjectFormat);
    _setsProjectFormat = setsProjectFormat;

    KnobChoicePtr filter = createKnob<KnobChoice>(tr(kResamplerParamFilterTypeLabel));
    filter->setName(kResamplerParamFilterType);
    filter->setHintToolTip(tr(kResamplerParamFilterTypeHint));
    {
        const std::vector<Resampler::ChoiceOption>& filters = Resampler::filterOptions();
        std::vector<ChoiceOption> entries;
        for (std::size_t i = 0; i < filters.size(); ++i) {
            entries.push_back(ChoiceOption(filters[i].id, filters[i].label, filters[i].hint));
        }
        filter->populateChoices(entries);
    }
    filter->setDefaultValue((int)Resampler::eFilterCubic);
    filter->setAddNewLine(false);
    filter->setSpacingBetweenItems(1);
    page->addKnob(filter);
    o.filter = filter;

    KnobBoolPtr clamp = createKnob<KnobBool>(tr(kResamplerParamFilterClampLabel));
    clamp->setName(kResamplerParamFilterClamp);
    clamp->setHintToolTip(tr(kResamplerParamFilterClampHint));
    clamp->setDefaultValue(false);
    clamp->setAddNewLine(false);
    clamp->setSpacingBetweenItems(1);
    page->addKnob(clamp);
    o.clamp = clamp;

    o.filterKnobs.create(this, page, filter, clamp);

    addStageKnobs(page);

    createToolbarKnobs();
    const KnobIPtr overlayKnobs[] = { rotation, aspect, customAspect, orientation, o.marginLeft.lock(), o.marginRight.lock(),
                                      o.marginTop.lock(), o.marginBottom.lock(), autoCrop, guides, guidesFlip, _gridHorizontal.lock(),
                                      _gridVertical.lock(), _gridSubdivisions.lock() };
    for (const KnobIPtr& knob : overlayKnobs) {
        addOverlaySlaveParam(knob);
    }
    addKnobToViewerUI(showContext);

    refreshVisibility();
    AppInstancePtr app = getApp();
    if (app) {
        o.filterKnobs.updateVisibility(app->getTimeLine()->currentFrame(), ViewIdx(0));
        ProjectPtr project = app->getProject();
        if (project && !_projectConnected) {
            _projectConnected = true;
            NodeWPtr weakNode = getNode();
            if (const NodePtr node = weakNode.lock()) {
                // Node::deactivated is emitted before isActivated() turns false.
                QObject::connect(node.get(), &Node::deactivated, this, [this]() { refreshContextView(false); });
                QObject::connect(node.get(), &Node::activated, this, [this]() { refreshContextView(true); });
            }
            QObject::connect(project.get(), &Project::loaded, this, [weakNode]() {
                NodePtr node = weakNode.lock();
                StillsCrop* effect = node ? dynamic_cast<StillsCrop*>(node->getEffectInstance().get()) : NULL;
                if (effect) {
                    effect->syncProjectFormat();
                }
            });
        }
    }
} // StillsCrop::initializeKnobs

void
StillsCrop::refreshVisibility()
{
    KnobChoicePtr aspect = op().aspect.lock();
    KnobChoicePtr guides = _guides.lock();
    const bool custom = aspect && (aspect->getValue() == (int)StillsCropGeometry::eAspectCustom);
    const GuideEnum guide = guides ? (GuideEnum)guides->getValue() : StillsCropGeometry::eGuideRuleOfThirds;
    const bool grid = guide == StillsCropGeometry::eGuideGrid;

    setSecretAndDisabled(op().customAspect.lock(), !custom);
    setSecretAndDisabled(_guidesFlip.lock(), !StillsCropGeometry::guideSupportsFlip(guide));
    setSecretAndDisabled(_gridHorizontal.lock(), !grid);
    setSecretAndDisabled(_gridVertical.lock(), !grid);
    setSecretAndDisabled(_gridSubdivisions.lock(), !grid);
}

void
StillsCrop::onKnobsLoaded()
{
    refreshVisibility();
    refreshContextView();
    AppInstancePtr app = getApp();
    if (app) {
        op().filterKnobs.updateVisibility(app->getTimeLine()->currentFrame(), ViewIdx(0));
    }
}

bool
StillsCrop::knobChanged(KnobI* k,
                        ValueChangedReasonEnum /*reason*/,
                        ViewSpec view,
                        double time,
                        bool /*originatedFromMainThread*/)
{
    if (!k) {
        return false;
    }
    KnobGroupPtr cropTool = _cropTool.lock();
    KnobGroupPtr straightenTool = _straightenTool.lock();
    if ((cropTool && (k == cropTool.get())) || (straightenTool && (k == straightenTool.get()))) {
        const bool dragging = _drag.type != eDragNone;
        _drag = OverlayDrag();
        if (dragging) {
            syncProjectFormat();
        }
        redrawOverlayInteract();

        return true;
    }
    const ViewIdx viewIdx = (view.isAll() || view.isCurrent()) ? ViewIdx(0) : ViewIdx(view);
    KnobChoicePtr filterKnob = op().filter.lock();
    if (filterKnob && (k == filterKnob.get())) {
        op().filterKnobs.updateVisibility(time, viewIdx);

        return true;
    }
    KnobButtonPtr swap = _swapOrientation.lock();
    if (swap && (k == swap.get())) {
        swapOrientation(time, viewIdx);

        return true;
    }
    KnobButtonPtr reset = _resetCrop.lock();
    if (reset && (k == reset.get())) {
        resetCrop(time);

        return true;
    }
    KnobBoolPtr showContext = _showContext.lock();
    if (showContext && (k == showContext.get())) {
        refreshContextView();

        return true;
    }
    KnobBoolPtr setsProjectFormat = _setsProjectFormat.lock();
    if (setsProjectFormat && (k == setsProjectFormat.get())) {
        // Turning it on applies at once, even to a format set before it was last turned off.
        _hasLastSetFormat = false;
        syncProjectFormat();

        return true;
    }
    KnobChoicePtr aspect = op().aspect.lock();
    KnobChoicePtr guides = _guides.lock();
    if ((aspect && (k == aspect.get())) || (guides && (k == guides.get()))) {
        refreshVisibility();
    }
    syncProjectFormat();

    return false;
}

void
StillsCrop::onInputChanged(int /*inputNo*/)
{
    syncProjectFormat();
}

void
StillsCrop::onNodeHashChanged(U64 hash)
{
    ImageNode<StillsCropOp>::onNodeHashChanged(hash);
    // Nothing else tells a node that the format of the image it is given has changed.
    queueProjectFormatSync();
}

void
StillsCrop::onSettingsPanelVisibilityChanged(bool visible)
{
    _panelVisible = visible;
    refreshContextView();
}

RenderContextReadSet
StillsCrop::getExtraContextReads() const
{
    RenderContextReadSet reads;
    if (_contextReads.load()) {
        reads.add(RenderContextName::viewerDisplay());
    }

    return reads;
}

bool
StillsCrop::contextShown() const
{
    if (!_contextReads.load()) {
        return false;
    }
    // Restricted by the read-set the context key was computed from, so the output never differs
    // from what that key names while the read-set catches up with _contextReads.
    const RenderContextPtr context = getCurrentRestrictedRenderContext();

    return context && context->find(RenderContextName::viewerDisplay());
}

void
StillsCrop::refreshContextView()
{
    const NodePtr node = getNode();

    refreshContextView(node && node->isActivated());
}

void
StillsCrop::refreshContextView(bool nodeActive)
{
    KnobBoolPtr showContext = _showContext.lock();
    const bool shown = nodeActive && _panelVisible && showContext && showContext->getValue();

    if (_contextReads.exchange(shown) == shown) {
        return;
    }
    if (shown) {
        const NodePtr node = getNode();
        _displayReaderId = node ? node->getFullyQualifiedName() : std::string();
        addViewerDisplayReader(_displayReaderId);
    } else {
        removeViewerDisplayReader(_displayReaderId);
    }
    invalidateRenderContextReads();
    // The overlay's coordinates change with what the viewer shows, so a gesture cannot carry on.
    if (_drag.type != eDragNone) {
        _drag = OverlayDrag();
        syncProjectFormat();
    }
    AppInstancePtr app = getApp();
    if (!app || !app->getProject() || app->getProject()->isProjectClosing()) {
        return;
    }
    std::list<ViewerInstance*> viewers;
    app->getProject()->getViewers(&viewers);
    for (ViewerInstance* viewer : viewers) {
        viewer->onViewerDisplayReadersChanged();
    }
    app->renderAllViewers(true);
    redrawOverlayInteract();
}

void
StillsCrop::queueProjectFormatSync()
{
    NodePtr node = getNode();
    if (!node || !qApp || _projectFormatSyncQueued.exchange(true)) {
        return;
    }
    NodeWPtr weakNode = node;
    QMetaObject::invokeMethod(qApp, [weakNode]() {
        NodePtr queuedNode = weakNode.lock();
        StillsCrop* effect = queuedNode ? dynamic_cast<StillsCrop*>(queuedNode->getEffectInstance().get()) : NULL;
        if (effect) {
            effect->_projectFormatSyncQueued = false;
            effect->syncProjectFormat();
        } }, Qt::QueuedConnection);
}

void
StillsCrop::getSourceFormat(double time,
                            ViewIdx view,
                            RectI* format,
                            double* par) const
{
    NodeMetadataConstPtr metadata = getInput(0) ? getInputMetadataAt(0, time, view) : NodeMetadataConstPtr();

    if (metadata) {
        *format = metadata->getOutputFormat();
        *par = metadata->getPixelAspectRatio(-1);
    } else {
        Format f;
        getApp()->getProject()->getProjectDefaultFormat(&f);
        *format = RectI(f.x1, f.y1, f.x2, f.y2);
        *par = f.getPixelAspectRatio();
    }
    if (*par <= 0.) {
        *par = 1.;
    }
}

StillsCropGeometry::Params
StillsCrop::getGeometryParams(double time,
                              ViewIdx view) const
{
    const StillsCropOp& o = op();
    StillsCropGeometry::Params p;
    const auto value = [&](const KnobDoubleWPtr& w, double fallback, int dimension) {
        KnobDoublePtr knob = w.lock();
        return knob ? knob->getValueAtTime(time, dimension, view) : fallback;
    };
    const auto choice = [&](const KnobChoiceWPtr& w, int fallback) {
        KnobChoicePtr knob = w.lock();
        return knob ? knob->getValueAtTime(time, 0, view) : fallback;
    };
    KnobBoolPtr autoCrop = o.autoCrop.lock();

    p.rotation = value(o.rotation, p.rotation, 0);
    p.aspect = (AspectEnum)choice(o.aspect, (int)p.aspect);
    p.customAspectWidth = value(o.customAspect, p.customAspectWidth, 0);
    p.customAspectHeight = value(o.customAspect, p.customAspectHeight, 1);
    p.orientation = (CropOrientationEnum)choice(o.orientation, (int)p.orientation);
    p.marginLeft = value(o.marginLeft, 0., 0);
    p.marginRight = value(o.marginRight, 0., 0);
    p.marginTop = value(o.marginTop, 0., 0);
    p.marginBottom = value(o.marginBottom, 0., 0);
    p.autoCrop = autoCrop ? autoCrop->getValueAtTime(time, 0, view) : p.autoCrop;

    return p;
}

StillsCropGeometry::Result
StillsCrop::getGeometry(double time,
                        ViewIdx view) const
{
    RectI format;
    double par = 1.;
    getSourceFormat(time, view, &format, &par);

    return StillsCropGeometry::compute(format, par, getGeometryParams(time, view));
}

bool
StillsCrop::beginUndoStep()
{
    AppInstancePtr app = getApp();
    const bool opened = app && !app->isCreatingPythonGroup();

    if (opened) {
        setMultipleParamsEditLevel(KnobHolder::eMultipleParamsEditOnCreateNewCommand);
    }
    beginChanges();

    return opened;
}

void
StillsCrop::endUndoStep(bool opened)
{
    endChanges();
    if (opened) {
        setMultipleParamsEditLevel(KnobHolder::eMultipleParamsEditOff);
    }
}

void
StillsCrop::swapOrientation(double time,
                            ViewIdx view)
{
    KnobChoicePtr orientation = op().orientation.lock();
    if (!orientation) {
        return;
    }
    RectI format;
    double par = 1.;
    getSourceFormat(time, view, &format, &par);
    const CropOrientationEnum swapped = StillsCropGeometry::swappedOrientation(getGeometryParams(time, view), format, par);

    const bool opened = beginUndoStep();
    setPluginValue(orientation, (int)swapped, time);
    endUndoStep(opened);
}

void
StillsCrop::resetCrop(double time)
{
    const StillsCropOp& o = op();
    const KnobDoublePtr knobs[5] = { o.marginLeft.lock(), o.marginRight.lock(), o.marginTop.lock(), o.marginBottom.lock(), o.rotation.lock() };

    const bool opened = beginUndoStep();
    for (int i = 0; i < 5; ++i) {
        setPluginValue(knobs[i], 0., time);
    }
    endUndoStep(opened);
}

void
StillsCrop::syncProjectFormat()
{
    KnobBoolPtr setsProjectFormat = _setsProjectFormat.lock();
    AppInstancePtr app = getApp();
    if (!setsProjectFormat || !app || !getInput(0) || !setsProjectFormat->getValue()) {
        return;
    }
    ProjectPtr project = app->getProject();
    if (!project || project->isLoadingProject()) {
        return;
    }
    if (qApp && (QThread::currentThread() != qApp->thread())) {
        queueProjectFormatSync();

        return;
    }
    // The crop follows the project's format here, so setting that would crop it again.
    const double time = app->getTimeLine()->currentFrame();
    const NodeMetadataConstPtr source = getInputMetadataAt(0, time, ViewIdx(0));
    if (!source || source->isOutputFormatFromProject()) {
        return;
    }
    // A gesture changes the crop at every pen motion; the format follows when it ends.
    if (_drag.type != eDragNone) {
        return;
    }

    const StillsCropGeometry::Result r = getGeometry(time, ViewIdx(0));
    if (r.output.isNull()) {
        return;
    }
    const Format format(r.output, r.par);
    if (_hasLastSetFormat && (format == _lastSetFormat)) {
        return;
    }
    _lastSetFormat = format;
    _hasLastSetFormat = true;
    Format current;
    project->getProjectDefaultFormat(&current);
    if (format == current) {
        return;
    }
    project->setProjectFormat(format);
} // StillsCrop::syncProjectFormat

StatusEnum
StillsCrop::getRegionOfDefinition(U64 hash,
                                  double time,
                                  const RenderScale& scale,
                                  ViewIdx view,
                                  RectD* rod)
{
    const StatusEnum status = ImageNode<StillsCropOp>::getRegionOfDefinition(hash, time, scale, view, rod);

    if ((status != eStatusOK) || !getInput(0) || contextShown()) {
        return status;
    }
    const StillsCropGeometry::Result r = getGeometry(time, view);
    rod->clip(toCanonical(r.output, r.par));

    return eStatusOK;
}

StatusEnum
StillsCrop::getPreferredMetadataAt(double time,
                                   ViewIdx view,
                                   NodeMetadata& metadata)
{
    // The metadata being computed hold the source's format and pixel aspect ratio.
    const RectI source = metadata.getOutputFormat();
    const double par = (metadata.getPixelAspectRatio(0) > 0.) ? metadata.getPixelAspectRatio(0) : 1.;
    if (!contextShown()) {
        const StillsCropGeometry::Result r = StillsCropGeometry::compute(source, par, getGeometryParams(time, view));
        metadata.setDerivedOutputFormat(r.output);
    }
    metadata.setEdgeMode(resolvedEdgeMode(time, view));

    return eStatusOK;
}

void
StillsCrop::createToolbarKnobs()
{
    KnobPagePtr toolbar = createKnob<KnobPage>(tr("Toolbar"));
    toolbar->setName(kStillsCropUIParamToolbar);
    toolbar->setAsToolBar(true);
    toolbar->setEvaluateOnChange(false);
    toolbar->setSecretByDefault(true);

    const auto makeTool = [&](const char* groupLabel, const char* groupName, const char* actionLabel, const char* actionName,
                              const QString& hint, const char* icon, bool active) {
        KnobGroupPtr group = createKnob<KnobGroup>(tr(groupLabel));
        group->setName(groupName);
        group->setAsToolButton(true);
        group->setEvaluateOnChange(false);
        group->setSecretByDefault(true);
        group->setInViewerContextCanHaveShortcut(true);
        group->setIsPersistent(false);
        group->setDefaultValue(active);
        toolbar->addKnob(group);

        KnobButtonPtr action = createKnob<KnobButton>(tr(actionLabel));
        action->setName(actionName);
        action->setHintToolTip(hint);
        action->setCheckable(true);
        action->setDefaultValue(true);
        action->setSecretByDefault(true);
        action->setEvaluateOnChange(false);
        action->setIconLabel(icon);
        action->setIsPersistent(false);
        group->addKnob(action);

        return group;
    };
    _cropTool = makeTool(kStillsCropUIParamCropToolLabel, kStillsCropUIParamCropTool, kStillsCropUIParamCropToolActionLabel,
                         kStillsCropUIParamCropToolAction,
                         tr("Drag a corner or an edge to resize the crop, inside it to move it and outside it to rotate the picture. "
                            "Shift keeps the ratio and the centre while resizing, and keeps the crop from moving sideways while "
                            "moving it; Ctrl keeps it from moving up or down. X swaps landscape and portrait."),
                         NATRON_ICONS_PATH "lucide/scan.svg", true);
    _straightenTool = makeTool(kStillsCropUIParamStraightenToolLabel, kStillsCropUIParamStraightenTool, kStillsCropUIParamStraightenToolActionLabel,
                               kStillsCropUIParamStraightenToolAction,
                               tr("Draw a line along something that should be level or plumb: on release the rotation straightens it."),
                               NATRON_ICONS_PATH "lucide/rotate-ccw.svg", false);
} // StillsCrop::createToolbarKnobs

void
StillsCrop::getPluginShortcuts(std::list<PluginActionShortcut>* shortcuts)
{
    shortcuts->push_back(PluginActionShortcut(kStillsCropUIParamCropTool, kStillsCropUIParamCropToolLabel, Key_C));
    shortcuts->push_back(PluginActionShortcut(kStillsCropUIParamStraightenTool, kStillsCropUIParamStraightenToolLabel, Key_S));
}

StillsCrop::OverlaySpaceEnum
StillsCrop::overlaySpace(double time,
                         ViewIdx view) const
{
    OverlaySupport* viewport = getCurrentViewportForOverlays();
    ViewerInstance* viewer = viewport ? viewport->getInternalViewerNode() : NULL;
    const OverlaySpaceEnum downstream = showsContextInViewers() ? eOverlaySpaceFrame : eOverlaySpaceOutput;

    if (!viewer) {
        return downstream;
    }

    return (resolveOverlayPath(viewer, getNode(), time, view, false).relation == OverlayPathRelation::eDownstream) ? downstream : eOverlaySpaceSource;
}

bool
StillsCrop::overlayPixelScale(double* scale) const
{
    OverlaySupport* viewport = getCurrentViewportForOverlays();

    if (!viewport) {
        return false;
    }
    double sx = 1.;
    double sy = 1.;
    viewport->getPixelScale(sx, sy);
    *scale = std::max(std::abs(sx), std::abs(sy));

    return *scale > 0.;
}

bool
StillsCrop::straightenToolActive() const
{
    KnobGroupPtr straighten = _straightenTool.lock();

    return straighten && straighten->getValue();
}

void
StillsCrop::setMargins(const Box& box,
                       const Box& frame,
                       double time)
{
    if ((frame.width() <= 0.) || (frame.height() <= 0.)) {
        return;
    }
    const StillsCropOp& o = op();
    StillsCropGeometry::Params margins;
    StillsCropGeometry::setMarginsFromBox(box, frame, &margins);
    const bool opened = beginUndoStep();
    setPluginValue(o.marginLeft.lock(), margins.marginLeft, time);
    setPluginValue(o.marginRight.lock(), margins.marginRight, time);
    setPluginValue(o.marginBottom.lock(), margins.marginBottom, time);
    setPluginValue(o.marginTop.lock(), margins.marginTop, time);
    endUndoStep(opened);
}

void
StillsCrop::buildOverlay(double time,
                         const RenderScale& /*renderScale*/,
                         ViewIdx view,
                         OverlayDrawList* list)
{
    const StillsCropGeometry::Result r = getGeometry(time, view);

    if (r.output.isNull()) {
        return;
    }
    const OverlaySpaceEnum space = overlaySpace(time, view);
    const Box& b = r.outputBox;
    const auto toView = [&](double fx, double fy) {
        OverlayDrawList::Point p;
        frameToView(r, space, fx, fy, &p.x, &p.y);

        return p;
    };

    if (space == eOverlaySpaceFrame) {
        // The picture around the crop is darkened by the overlay rather than in the image, so the
        // pixels shown, and those a colour picker reads, are the node's output as it is.
        const double par = r.par;
        const RectI& src = r.source;
        const double sx[4] = { src.x1 * par, src.x2 * par, src.x2 * par, src.x1 * par };
        const double sy[4] = { (double)src.y1, (double)src.y1, (double)src.y2, (double)src.y2 };
        std::vector<OverlayDrawList::Point> picture(4);
        for (int i = 0; i < 4; ++i) {
            mapPoint(r.sourceToFrame, sx[i], sy[i], &picture[i].x, &picture[i].y);
        }
        const std::vector<OverlayDrawList::Point> below = clipToHalfPlane(picture, 1, b.y1, -1);
        const std::vector<OverlayDrawList::Point> above = clipToHalfPlane(picture, 1, b.y2, 1);
        const std::vector<OverlayDrawList::Point> band = clipToHalfPlane(clipToHalfPlane(picture, 1, b.y1, 1), 1, b.y2, -1);
        const std::vector<OverlayDrawList::Point> left = clipToHalfPlane(band, 0, b.x1, -1);
        const std::vector<OverlayDrawList::Point> right = clipToHalfPlane(band, 0, b.x2, 1);
        const OverlayColor dim = OverlayColor::fromRGBA(0.f, 0.f, 0.f, kContextDimAlpha);
        for (const std::vector<OverlayDrawList::Point>* part : { &below, &above, &left, &right }) {
            if (part->size() >= 3) {
                list->addPolygon(*part, dim);
            }
        }
    }

    KnobChoicePtr guidesKnob = _guides.lock();
    StillsCropGeometry::GuideParams guide;
    guide.type = guidesKnob ? (GuideEnum)guidesKnob->getValue() : StillsCropGeometry::eGuideNone;
    if (guide.type != StillsCropGeometry::eGuideNone) {
        KnobChoicePtr flip = _guidesFlip.lock();
        KnobIntPtr gridH = _gridHorizontal.lock();
        KnobIntPtr gridV = _gridVertical.lock();
        KnobIntPtr gridSub = _gridSubdivisions.lock();
        guide.flip = flip ? (StillsCropGeometry::GuidesFlipEnum)flip->getValue() : StillsCropGeometry::eGuidesFlipNone;
        guide.gridHorizontal = gridH ? gridH->getValue() : guide.gridHorizontal;
        guide.gridVertical = gridV ? gridV->getValue() : guide.gridVertical;
        guide.gridSubdivisions = gridSub ? gridSub->getValue() : guide.gridSubdivisions;

        const StillsCropGeometry::GuideLines lines = StillsCropGeometry::guideLines(guide, b.width(), b.height());
        const auto unitToView = [&](double u, double v) {
            return toView(b.x1 + u * b.width(), b.y1 + v * b.height());
        };
        std::vector<OverlayDrawList::Point> coarse;
        std::vector<OverlayDrawList::Point> fine;
        for (const StillsCropGeometry::GuideSegment& seg : lines.segments) {
            std::vector<OverlayDrawList::Point>& out = seg.fine ? fine : coarse;
            out.push_back(unitToView(seg.x0, seg.y0));
            out.push_back(unitToView(seg.x1, seg.y1));
        }
        if (!fine.empty()) {
            list->addLines(fine, OverlayColor::fromNode(kFineGuideAlpha), 1.f);
        }
        if (!coarse.empty()) {
            list->addLines(coarse, OverlayColor::fromNode(kGuideAlpha), 1.f);
        }
        for (const std::vector<StillsCropGeometry::GuidePoint>& curve : lines.curves) {
            std::vector<OverlayDrawList::Point> points;
            points.reserve(curve.size());
            for (const StillsCropGeometry::GuidePoint& gp : curve) {
                points.push_back(unitToView(gp.x, gp.y));
            }
            list->addPolyline(points, false, OverlayColor::fromNode(kGuideAlpha), 1.f);
        }
    }

    const std::vector<OverlayDrawList::Point> corners = { toView(b.x1, b.y1), toView(b.x2, b.y1), toView(b.x2, b.y2), toView(b.x1, b.y2) };
    list->addPolyline(corners, true, OverlayColor());

    // Handle ids go round from the bottom left corner: corners even, edge midpoints odd.
    const double mx = (b.x1 + b.x2) / 2.;
    const double my = (b.y1 + b.y2) / 2.;
    const double hx[8] = { b.x1, mx, b.x2, b.x2, b.x2, mx, b.x1, b.x1 };
    const double hy[8] = { b.y1, b.y1, b.y1, my, b.y2, b.y2, b.y2, my };
    for (int i = 0; i < 8; ++i) {
        const OverlayDrawList::Point p = toView(hx[i], hy[i]);
        list->addHandle(i, p.x, p.y);
    }

    if ((_drag.type == eDragResize) || (_drag.type == eDragMove) || (_drag.type == eDragRotate)) {
        const OverlayDrawList::Point c = toView(mx, my);
        list->addText(c.x, c.y, sizeLabel(r), OverlayColor(), -60., 0.);
    } else if (_drag.type == eDragStraighten) {
        list->addLine(_drag.startX, _drag.startY, _drag.lastX, _drag.lastY, OverlayColor(), 2.f);
        double x0, y0, x1, y1;
        viewToSource(_drag.geometry, _drag.space, _drag.startX, _drag.startY, &x0, &y0);
        viewToSource(_drag.geometry, _drag.space, _drag.lastX, _drag.lastY, &x1, &y1);
        char text[32];
        std::snprintf(text, sizeof(text), "%.2f\xC2\xB0", StillsCropGeometry::straightenRotation(x0, y0, x1, y1));
        list->addText(_drag.lastX, _drag.lastY, text, OverlayColor(), 10., 10.);
    }
} // StillsCrop::buildOverlay

void
StillsCrop::onOverlayPenDownModifiers(KeyboardModifiers modifiers)
{
    _shiftHeld = modifiers.testFlag(eKeyboardModifierShift);
    _controlHeld = modifiers.testFlag(eKeyboardModifierControl);
}

bool
StillsCrop::onOverlayPenDown(double time,
                             const RenderScale& /*renderScale*/,
                             ViewIdx view,
                             const QPointF& /*viewportPos*/,
                             const QPointF& pos,
                             double /*pressure*/,
                             double /*timestamp*/,
                             PenType pen)
{
    double scale = 1.;

    if ((pen != ePenTypeLMB) || !overlayPixelScale(&scale)) {
        return false;
    }
    const StillsCropGeometry::Result r = getGeometry(time, view);
    if (r.output.isNull()) {
        return false;
    }
    OverlayDrag drag;
    drag.time = time;
    drag.view = view;
    drag.geometry = r;
    drag.params = getGeometryParams(time, view);
    drag.space = overlaySpace(time, view);
    drag.startX = drag.lastX = pos.x();
    drag.startY = drag.lastY = pos.y();
    KnobDoublePtr rotation = op().rotation.lock();
    drag.rotation = rotation ? rotation->getValueAtTime(time, 0, view) : 0.;

    if (straightenToolActive()) {
        drag.type = eDragStraighten;
    } else {
        double fx, fy;
        viewToFrame(r, drag.space, pos.x(), pos.y(), &fx, &fy);
        const Box& b = r.outputBox;
        const double tol = kGrabPixels * scale;
        const bool nearX1 = std::abs(fx - b.x1) <= tol;
        const bool nearX2 = !nearX1 && (std::abs(fx - b.x2) <= tol);
        const bool nearY1 = std::abs(fy - b.y1) <= tol;
        const bool nearY2 = !nearY1 && (std::abs(fy - b.y2) <= tol);
        const bool withinX = (fx >= b.x1 - tol) && (fx <= b.x2 + tol);
        const bool withinY = (fy >= b.y1 - tol) && (fy <= b.y2 + tol);
        drag.sideX = (withinY && nearX1) ? -1 : ((withinY && nearX2) ? 1 : 0);
        drag.sideY = (withinX && nearY1) ? -1 : ((withinX && nearY2) ? 1 : 0);
        if ((drag.sideX != 0) || (drag.sideY != 0)) {
            drag.type = eDragResize;
        } else if ((fx > b.x1) && (fx < b.x2) && (fy > b.y1) && (fy < b.y2)) {
            drag.type = eDragMove;
        } else {
            drag.type = eDragRotate;
        }
    }
    _drag = drag;
    redrawOverlayInteract();

    return true;
} // StillsCrop::onOverlayPenDown

bool
StillsCrop::onOverlayPenMotion(double /*time*/,
                               const RenderScale& /*renderScale*/,
                               ViewIdx /*view*/,
                               const QPointF& /*viewportPos*/,
                               const QPointF& pos,
                               double /*pressure*/,
                               double /*timestamp*/)
{
    if (_drag.type == eDragNone) {
        return false;
    }
    _drag.lastX = pos.x();
    _drag.lastY = pos.y();
    const StillsCropGeometry::Result& r = _drag.geometry;

    switch (_drag.type) {
    case eDragStraighten:
        break;
    case eDragRotate: {
        double cx, cy;
        frameToView(r, _drag.space, (r.frame.x1 + r.frame.x2) / 2., (r.frame.y1 + r.frame.y2) / 2., &cx, &cy);
        const double a0 = std::atan2(_drag.startY - cy, _drag.startX - cx);
        const double a1 = std::atan2(pos.y() - cy, pos.x() - cx);
        const double delta = wrapDegrees((a1 - a0) * 180. / M_PI);
        // Over the output the picture turns with the pen; over the source the frame does, the other way.
        const bool pictureTurns = _drag.space != eOverlaySpaceSource;
        const double value = wrapDegrees(pictureTurns ? (_drag.rotation + delta) : (_drag.rotation - delta));
        const bool opened = beginUndoStep();
        setPluginValue(op().rotation.lock(), value, _drag.time);
        endUndoStep(opened);
        break;
    }
    case eDragResize:
    case eDragMove: {
        // Both ends are read through the press's geometry: over the output, the knobs this sets
        // move the output's origin, and the pen is measured against where it was.
        double fx0, fy0, fx1, fy1;
        viewToFrame(r, _drag.space, _drag.startX, _drag.startY, &fx0, &fy0);
        viewToFrame(r, _drag.space, pos.x(), pos.y(), &fx1, &fy1);
        StillsCropGeometry::BoxDrag boxDrag;
        boxDrag.type = (_drag.type == eDragMove) ? StillsCropGeometry::eBoxDragMove : StillsCropGeometry::eBoxDragResize;
        boxDrag.sideX = _drag.sideX;
        boxDrag.sideY = _drag.sideY;
        boxDrag.centred = _shiftHeld;
        boxDrag.keepX = _shiftHeld;
        boxDrag.keepY = _controlHeld;
        const Box box = StillsCropGeometry::dragBox(r, _drag.params, boxDrag, fx1 - fx0, fy1 - fy0);
        setMargins(box, r.frame, _drag.time);
        break;
    }
    case eDragNone:
        break;
    } // switch
    redrawOverlayInteract();

    return true;
} // StillsCrop::onOverlayPenMotion

bool
StillsCrop::onOverlayPenUp(double /*time*/,
                           const RenderScale& /*renderScale*/,
                           ViewIdx /*view*/,
                           const QPointF& /*viewportPos*/,
                           const QPointF& pos,
                           double /*pressure*/,
                           double /*timestamp*/)
{
    if (_drag.type == eDragNone) {
        return false;
    }
    const OverlayDrag drag = _drag;
    _drag = OverlayDrag();

    double scale = 1.;
    if ((drag.type == eDragStraighten) && overlayPixelScale(&scale) && (std::hypot(pos.x() - drag.startX, pos.y() - drag.startY) >= kStraightenMinPixels * scale)) {
        double x0, y0, x1, y1;
        viewToSource(drag.geometry, drag.space, drag.startX, drag.startY, &x0, &y0);
        viewToSource(drag.geometry, drag.space, pos.x(), pos.y(), &x1, &y1);
        const bool opened = beginUndoStep();
        setPluginValue(op().rotation.lock(), StillsCropGeometry::straightenRotation(x0, y0, x1, y1), drag.time);
        endUndoStep(opened);
    }
    syncProjectFormat();
    redrawOverlayInteract();

    return true;
}

bool
StillsCrop::onOverlayKeyDown(double time,
                             const RenderScale& /*renderScale*/,
                             ViewIdx view,
                             Key key,
                             KeyboardModifiers /*modifiers*/)
{
    if ((key == Key_Shift_L) || (key == Key_Shift_R)) {
        _shiftHeld = true;

        return false;
    }
    if ((key == Key_Control_L) || (key == Key_Control_R)) {
        _controlHeld = true;

        return false;
    }
    if (((key == Key_x) || (key == Key_X)) && (_drag.type == eDragNone)) {
        swapOrientation(time, view);
        redrawOverlayInteract();

        return true;
    }

    return false;
}

bool
StillsCrop::onOverlayKeyUp(double /*time*/,
                           const RenderScale& /*renderScale*/,
                           ViewIdx /*view*/,
                           Key key,
                           KeyboardModifiers /*modifiers*/)
{
    if ((key == Key_Shift_L) || (key == Key_Shift_R)) {
        _shiftHeld = false;
    } else if ((key == Key_Control_L) || (key == Key_Control_R)) {
        _controlHeld = false;
    }

    return false;
}

bool
StillsCrop::onOverlayFocusLost(double /*time*/,
                               const RenderScale& /*renderScale*/,
                               ViewIdx /*view*/)
{
    _shiftHeld = false;
    _controlHeld = false;

    return false;
}

NATRON_NAMESPACE_EXIT
