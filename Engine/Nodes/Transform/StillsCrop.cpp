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

#include <cstddef>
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
#include "Engine/Project.h"
#include "Engine/RenderScale.h"
#include "Engine/TimeLine.h"

NATRON_NAMESPACE_ENTER

using StillsCropGeometry::AspectEnum;
using StillsCropGeometry::GuideEnum;
using StillsCropGeometry::OrientationEnum;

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
    p.geometry.orientation = (OrientationEnum)reader.value(orientation);
    p.geometry.marginLeft = reader.value(marginLeft);
    p.geometry.marginRight = reader.value(marginRight);
    p.geometry.marginTop = reader.value(marginTop);
    p.geometry.marginBottom = reader.value(marginBottom);
    p.geometry.autoCrop = reader.value(autoCrop);
    p.filter = filterKnobs.read(reader);
    p.clamp = reader.value(clamp);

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

    return StillsCropGeometry::compute(format, par, params.geometry).identity;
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

    refreshVisibility();
    AppInstancePtr app = getApp();
    if (app) {
        o.filterKnobs.updateVisibility(app->getTimeLine()->currentFrame(), ViewIdx(0));
        ProjectPtr project = app->getProject();
        if (project && !_projectConnected) {
            _projectConnected = true;
            NodeWPtr weakNode = getNode();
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
    p.orientation = (OrientationEnum)choice(o.orientation, (int)p.orientation);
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
    const OrientationEnum swapped = StillsCropGeometry::swappedOrientation(getGeometryParams(time, view), format, par);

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
    // Without a source the input format is the project's, which the crop would shrink each time.
    if (!setsProjectFormat || !app || !getInput(0) || !setsProjectFormat->getValue()) {
        return;
    }
    ProjectPtr project = app->getProject();
    if (!project || project->isLoadingProject()) {
        return;
    }
    if (qApp && (QThread::currentThread() != qApp->thread())) {
        NodeWPtr weakNode = getNode();
        QMetaObject::invokeMethod(qApp, [weakNode]() {
            NodePtr node = weakNode.lock();
            StillsCrop* effect = node ? dynamic_cast<StillsCrop*>(node->getEffectInstance().get()) : NULL;
            if (effect) {
                effect->syncProjectFormat();
            } }, Qt::QueuedConnection);

        return;
    }

    const StillsCropGeometry::Result r = getGeometry(app->getTimeLine()->currentFrame(), ViewIdx(0));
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

    if ((status != eStatusOK) || !getInput(0)) {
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
    const StillsCropGeometry::Result r = StillsCropGeometry::compute(source, par, getGeometryParams(time, view));

    metadata.setOutputFormat(r.output);
    metadata.setEdgeMode(resolvedEdgeMode(time, view));

    return eStatusOK;
}

NATRON_NAMESPACE_EXIT
