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

#include "VolumeVisualize.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <exception>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/Geo/GeoVDB.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoMerge.h"
#include "Engine/Nodes/Geometry/GeoNodeKnobUtils.h"
#include "Engine/Nodes/Image/CurveSnapshot.h"
#include "Engine/Nodes/Loop/LoopBegin.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/TLSHolder.h"

NATRON_NAMESPACE_ENTER

namespace {

constexpr int kRampSamples = 64;

void
installRampPainter(const KnobParametricPtr& ramp)
{
    const KnobParametricWPtr weakRamp = ramp;
    ramp->setBackgroundPainter([weakRamp](const ParametricBackgroundContext& context) {
        ParametricBackground background;
        const KnobParametricPtr knob = weakRamp.lock();
        const double x0 = (std::max)(0., context.xMin);
        const double x1 = (std::min)(1., context.xMax);
        if (!knob || !(x1 > x0)) {
            return background;
        }
        const int kSliceWidthPixels = 2;
        const int kMaxSlices = 512;
        int slices = 1;
        if (context.pixelScaleX > 0.) {
            slices = (int)std::ceil((x1 - x0) / (kSliceWidthPixels * context.pixelScaleX));
        }
        slices = (std::max)(1, (std::min)(slices, kMaxSlices));
        background.quads.resize(slices);
        auto colorAt = [&knob](double position) {
            std::array<float, 3> color;
            for (int c = 0; c < 3; ++c) {
                double value = 0.;
                if (knob->getValue(c, position, &value) != eStatusOK) {
                    value = 0.;
                }
                color[c] = (float)value;
            }
            return color;
        };
        for (int i = 0; i < slices; ++i) {
            const double left = x0 + (x1 - x0) * double(i) / slices;
            const double right = x0 + (x1 - x0) * double(i + 1) / slices;
            const std::array<float, 3> l = colorAt(left);
            const std::array<float, 3> r = colorAt(right);
            ParametricBackgroundQuad& quad = background.quads[i];
            quad.v[0] = ParametricBackgroundVertex(left, context.yMin, l[0], l[1], l[2]);
            quad.v[1] = ParametricBackgroundVertex(right, context.yMin, r[0], r[1], r[2]);
            quad.v[2] = ParametricBackgroundVertex(right, context.yMax, r[0], r[1], r[2]);
            quad.v[3] = ParametricBackgroundVertex(left, context.yMax, l[0], l[1], l[2]);
        }

        return background;
    });
}

std::vector<VolumeGuideColor>
sampledRamp(const KnobParametricWPtr& knob)
{
    std::vector<VolumeGuideColor> samples;
    if (const KnobParametricPtr ramp = knob.lock()) {
        samples.resize(kRampSamples);
        for (int c = 0; c < 3; ++c) {
            const CurveSnapshot curve(ramp->getParametricCurve(c));
            for (int i = 0; i < kRampSamples; ++i) {
                samples[static_cast<std::size_t>(i)][c] = (float)curve.valueAt((double)i / (double)(kRampSamples - 1));
            }
        }
    }

    return samples;
}

} // anonymous namespace

VolumeVisualize::VolumeVisualize(NodePtr node)
    : NativeEffectBase(node)
{
}

VolumeVisualize::~VolumeVisualize()
{
    _backgroundJobs.cancelAll();
}

void
VolumeVisualize::quitBackgroundWork(bool blocking)
{
    NativeEffectBase::quitBackgroundWork(blocking);
    _backgroundJobs.cancelAll();
}

void
VolumeVisualize::postMessage(MessageTypeEnum type,
                             const std::string& message)
{
    std::lock_guard<std::mutex> lock(_messageMutex);

    refreshLoopMessage(getNode(), type, message, &_posted);
}

const NodeSpec*
VolumeVisualize::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
VolumeVisualize::initializeKnobs()
{
    const VolumeGuideSettings defaults;
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    _group = geoAddStringKnob(this, page, tr("Group").toStdString(), kVolumeVisualizeParamGroup,
                              tr("The VDB primitives to draw, by name: space-separated globs, ^ in front of one to "
                                 "leave out what it matches. * draws every one.")
                                  .toStdString(),
                              "*");
    {
        std::vector<ChoiceOption> modes;
        modes.push_back(ChoiceOption("plane", tr("Plane").toStdString(),
                                     tr("A slice through the voxels, one coloured square per voxel or per cell with Override "
                                        "Divisions on. SDFs show their "
                                        "sign, inside below the middle of the ramp and outside above it; vector "
                                        "grids show their length.")
                                         .toStdString()));
        modes.push_back(ChoiceOption("points", tr("Points").toStdString(),
                                     tr("A point at the centre of every active voxel, or of every cell over active voxels with "
                                        "Override Divisions on, coloured by its value.")
                                         .toStdString()));
        modes.push_back(ChoiceOption("vectors", tr("Vectors").toStdString(),
                                     tr("A line from the centre of every active voxel of a vector grid, along its "
                                        "vector, up to one voxel long at the top of Range; with Override Divisions on, one from "
                                        "every cell over active voxels, up to one cell long.")
                                         .toStdString()));
        modes.push_back(ChoiceOption("bounds", tr("Bounds").toStdString(),
                                     tr("The box around the active voxels, for grids of any type.").toStdString()));
        _mode = geoAddChoiceKnob(this, page, tr("Mode").toStdString(), kVolumeVisualizeParamMode,
                                 tr("What to draw for each grid.").toStdString(), modes, int(defaults.mode));
    }
    {
        std::vector<ChoiceOption> axes;
        axes.push_back(ChoiceOption("x", tr("X").toStdString(), ""));
        axes.push_back(ChoiceOption("y", tr("Y").toStdString(), ""));
        axes.push_back(ChoiceOption("z", tr("Z").toStdString(), ""));
        _planeAxis = geoAddChoiceKnob(this, page, tr("Plane Axis").toStdString(), kVolumeVisualizeParamPlaneAxis,
                                      tr("The index axis the slice faces, or the world axis with Override Divisions on.").toStdString(), axes,
                                      int(defaults.planeAxis));
    }
    KnobDoublePtr planeOffset = geoAddDoubleKnob(this, page, tr("Plane Offset").toStdString(), kVolumeVisualizeParamPlaneOffset,
                                                 tr("Where the slice cuts along Plane Axis, from 0 at the first "
                                                    "active voxel to 1 at the last.")
                                                     .toStdString(),
                                                 defaults.planeOffset, 0., 1.);
    planeOffset->setMaximum(1.);
    _planeOffset = planeOffset;
    _overrideDivisions = geoAddBoolKnob(this, page, tr("Override Divisions").toStdString(), kVolumeVisualizeParamOverrideDivisions,
                                        tr("Sample the grid at the centres of a lattice of Divisions cells spread over the "
                                           "world bounds of its active voxels, instead of once per voxel, in Plane, Points "
                                           "and Vectors. Values between voxels are interpolated; cells outside the active "
                                           "voxels draw nothing.")
                                            .toStdString(),
                                        defaults.overrideDivisions);
    {
        KnobIntPtr divisions = AppManager::createKnob<KnobInt>(this, tr("Divisions").toStdString(), 3);
        divisions->setName(kVolumeVisualizeParamDivisions);
        divisions->setHintToolTip(tr("The number of cells along world X, Y and Z with Override Divisions on. More than "
                                     "the grid has voxels samples between them. Plane uses the two axes of its slice; "
                                     "points are half a cell across and a vector at the end of Range is one cell long.")
                                      .toStdString());
        for (int d = 0; d < 3; ++d) {
            divisions->setDefaultValue(defaults.divisions[static_cast<std::size_t>(d)], d);
            divisions->setMinimum(1, d);
            divisions->setDisplayMinimum(1, d);
            divisions->setDisplayMaximum(200, d);
        }
        divisions->setAnimationEnabled(false);
        page->addKnob(divisions);
        _divisions = divisions;
    }
    {
        KnobDoublePtr range = AppManager::createKnob<KnobDouble>(this, tr("Range").toStdString(), 2);
        range->setName(kVolumeVisualizeParamRange);
        for (int d = 0; d < 2; ++d) {
            range->setDisplayMinimum(0., d);
            range->setDisplayMaximum(10., d);
        }
        range->setHintToolTip(tr("The values at the start and the end of Color Ramp; values outside take the end "
                                 "colours. In Vectors mode a vector as long as the end is drawn one voxel long. SDFs "
                                 "ignore it and map their band around the middle of the ramp instead.")
                                  .toStdString());
        range->setDefaultValue(defaults.range[0], 0);
        range->setDefaultValue(defaults.range[1], 1);
        page->addKnob(range);
        _range = range;
    }
    {
        KnobButtonPtr compute = createKnob<KnobButton>(tr("Compute Range").toStdString());
        compute->setName(kVolumeVisualizeParamComputeRange);
        compute->setHashExempt(true);
        compute->setHintToolTip(tr("Sets Range to the smallest and largest active value of the first grid Group "
                                   "matches, the lengths for a vector grid, in the Source input at the current frame.")
                                    .toStdString());
        page->addKnob(compute);
        _computeRange = compute;
    }
    {
        KnobParametricPtr ramp = AppManager::createKnob<KnobParametric>(this, tr("Color Ramp").toStdString(), 3);
        ramp->setName(kVolumeVisualizeParamColorRamp);
        ramp->setHintToolTip(tr("The colours values are drawn with, from the start of Range on the left to its end "
                                "on the right.")
                                 .toStdString());
        ramp->setDimensionName(0, "red");
        ramp->setDimensionName(1, "green");
        ramp->setDimensionName(2, "blue");
        ramp->setCurveColor(0, 0.711519527404004, 0.164533420851110, 0.164533420851110);
        ramp->setCurveColor(1, 0., 0.546986106552894, 0.);
        ramp->setCurveColor(2, 0.288480472595996, 0.288480472595996, 0.835466579148890);
        ramp->setParametricRange(0., 1.);
        ramp->setDisplayMinimumsAndMaximums(std::vector<double>(3, 0.), std::vector<double>(3, 1.));
        const std::vector<VolumeGuideColor>& stops = volumeGuideDefaultRamp();
        for (int c = 0; c < 3; ++c) {
            for (std::size_t s = 0; s < stops.size(); ++s) {
                const double position = double(s) / double(stops.size() - 1);
                (void)ramp->addControlPoint(eValueChangedReasonPluginEdited, c, position, stops[s][c], eKeyframeTypeLinear);
            }
        }
        ramp->setDefaultCurvesFromCurves();
        page->addKnob(ramp);
        installRampPainter(ramp);
        _colorRamp = ramp;
    }
    _guidesOnly = geoAddBoolKnob(this, page, tr("Guides Only").toStdString(), kVolumeVisualizeParamGuidesOnly,
                                 tr("Output only the guides, without the input geometry.").toStdString(), false);

    updateVisibility();
    refreshEnabledKnobs();
} // VolumeVisualize::initializeKnobs

void
VolumeVisualize::updateVisibility()
{
    const KnobChoicePtr mode = _mode.lock();
    const bool plane = (mode ? mode->getValue() : int(VolumeGuideMode::ePlane)) == int(VolumeGuideMode::ePlane);
    geoSetKnobVisible(_planeAxis, plane);
    geoSetKnobVisible(_planeOffset, plane);
    const bool bounds = mode && (mode->getValue() == int(VolumeGuideMode::eBounds));
    geoSetKnobVisible(_overrideDivisions, !bounds);
    geoSetKnobVisible(_divisions, !bounds);
}

void
VolumeVisualize::refreshEnabledKnobs()
{
    const KnobBoolPtr overrideDivisions = _overrideDivisions.lock();
    if (const KnobIntPtr divisions = _divisions.lock()) {
        divisions->setAllDimensionsEnabled(overrideDivisions && overrideDivisions->getValue());
    }
}

void
VolumeVisualize::onKnobsLoaded()
{
    updateVisibility();
    refreshEnabledKnobs();
}

void
VolumeVisualize::computeRange()
{
    const KnobButtonPtr button = _computeRange.lock();
    if (!button) {
        return;
    }
    const std::string prefix = getScriptName_mt_safe() + ": ";
    const EffectInstancePtr source = getInput(0);
    const double time = getCurrentTime();
    const ViewIdx view = getCurrentView();
    const KnobStringPtr groupKnob = _group.lock();
    const std::string group = groupKnob ? groupKnob->getValue() : std::string("*");
    const QString groupName = QString::fromUtf8(group.c_str());
    NodeBackgroundJobs::ExplainedRangeCompute compute;
    std::string missing;
    std::string computing;
    if (!source) {
        missing = prefix + tr("Compute Range found nothing on the Source input, so Range is kept.").toStdString();
    } else {
        missing = prefix + tr("Compute Range could not evaluate the Source input at frame %1, so Range is kept.").arg(time).toStdString();
        computing = prefix + tr("Compute Range: computing the range of the first grid Group \"%1\" matches.").arg(groupName).toStdString();
        const EffectInstanceWPtr weakSource = source;
        compute = [weakSource, time, view, group, groupName, prefix](const std::atomic<bool>* cancelled, std::array<double, 2>& range, std::string* why) {
            GeoDetailConstPtr detail;
            {
                // The worker may hold the last reference to the source node; it is released on the main thread.
                SceneNodeAuthoring::EffectReleasedOnMainThread held(weakSource.lock());
                if (held.get()) {
                    std::string error;
                    try {
                        // A frame already drawn comes from the geometry cache rather than being cooked again.
                        (void)held.get()->evaluateGeometry(EffectInstance::EvaluateGeometryArgs(time, view), &detail, &error);
                    } catch (const std::exception&) {
                        detail.reset();
                    }
                    appPTR->getAppTLS()->cleanupTLSForThread();
                }
            }
            if (!detail || cancelled->load()) {
                return false;
            }
            const std::vector<VolumeGuideGrid> grids = volumeGuideGridsOf(*detail, group);
            if (grids.empty() || !grids.front().grid) {
                *why = prefix + tr("Compute Range found no VDB primitive matching Group \"%1\", so Range is kept.").arg(groupName).toStdString();

                return false;
            }
            const openvdb::GridBase& grid = *grids.front().grid;
            const QString name = QString::fromUtf8(grids.front().name.empty() ? "the first grid" : grids.front().name.c_str());
            if (!geoVDBHasValueRange(grid)) {
                *why = prefix + tr("Compute Range: %1 holds %2 values, which have no range, so Range is kept.").arg(name, QString::fromUtf8(geoVDBValueTypeName(grid).c_str())).toStdString();

                return false;
            }
            if (!geoVDBValueRange(grid, &range, [cancelled]() { return cancelled->load(std::memory_order_relaxed); })) {
                *why = prefix + tr("Compute Range found no active voxel with a finite value in %1, so Range is kept.").arg(name).toStdString();

                return false;
            }

            return true;
        };
    }
    _backgroundJobs.startRangeJob(button, _range, compute, computing, missing, [this](MessageTypeEnum type, const std::string& message) {
        postMessage(type, message);
    });
}

bool
VolumeVisualize::knobChanged(KnobI* k,
                             ValueChangedReasonEnum /*reason*/,
                             ViewSpec /*view*/,
                             double /*time*/,
                             bool /*originatedFromMainThread*/)
{
    const KnobChoicePtr mode = _mode.lock();
    if (mode && (k == mode.get())) {
        updateVisibility();

        return true;
    }
    const KnobButtonPtr compute = _computeRange.lock();
    if (compute && (k == compute.get())) {
        computeRange();

        return true;
    }
    const KnobBoolPtr overrideDivisions = _overrideDivisions.lock();
    if (overrideDivisions && (k == overrideDivisions.get())) {
        refreshEnabledKnobs();

        return true;
    }

    return false;
}

VolumeGuideSettings
VolumeVisualize::readSettings(double time,
                              ViewSpec view) const
{
    VolumeGuideSettings s;
    const int mode = geoKnobValueAt<int>(_mode, int(s.mode), time, view);
    if ((mode >= int(VolumeGuideMode::ePlane)) && (mode <= int(VolumeGuideMode::eBounds))) {
        s.mode = VolumeGuideMode(mode);
    }
    const int axis = geoKnobValueAt<int>(_planeAxis, int(s.planeAxis), time, view);
    if ((axis >= int(VolumeGuideAxis::eX)) && (axis <= int(VolumeGuideAxis::eZ))) {
        s.planeAxis = VolumeGuideAxis(axis);
    }
    s.planeOffset = geoKnobValueAt<double>(_planeOffset, s.planeOffset, time, view);
    for (int d = 0; d < 2; ++d) {
        s.range[d] = geoKnobValueAt<double>(_range, s.range[d], time, view, d);
    }
    s.colorRamp = sampledRamp(_colorRamp);
    s.overrideDivisions = geoKnobValueAt<bool>(_overrideDivisions, s.overrideDivisions, time, view);
    for (int d = 0; d < 3; ++d) {
        s.divisions[static_cast<std::size_t>(d)] = std::max(1, geoKnobValueAt<int>(_divisions, s.divisions[static_cast<std::size_t>(d)], time, view, d));
    }

    return s;
}

StatusEnum
VolumeVisualize::renderGeometry(const GeoRenderActionArgs& args,
                                GeoDetailConstPtr* outputDetail,
                                std::string* errorMessage)
{
    const GeoDetailConstPtr input = args.getInputDetail(0);
    if (!input) {
        if (errorMessage) {
            *errorMessage = "VolumeVisualize needs geometry on its Source input.";
        }

        return eStatusFailed;
    }
    const VolumeGuideSettings settings = readSettings(args.time, args.view);
    const std::string group = geoKnobValueAt<std::string>(_group, std::string("*"), args.time, args.view);
    const bool guidesOnly = geoKnobValueAt<bool>(_guidesOnly, false, args.time, args.view);
    std::vector<std::string> notes;
    try {
        const std::vector<VolumeGuideGrid> grids = volumeGuideGridsOf(*input, group);
        GeoDetailBuilder builder;
        (void)volumeAppendGuides(builder, std::span<const VolumeGuideGrid>(grids), settings, &notes, [this]() { return aborted(); });
        if (aborted()) {
            if (errorMessage) {
                *errorMessage = "aborted";
            }

            return eStatusFailed;
        }
        const GeoDetailConstPtr guides = std::make_shared<const GeoDetail>(builder.finish());
        if (guidesOnly) {
            *outputDetail = guides;
        } else {
            const GeoDetailConstPtr parts[] = { input, guides };
            *outputDetail = std::make_shared<const GeoDetail>(GeoMerge::merge(std::span<const GeoDetailConstPtr>(parts, 2), &notes));
        }
    } catch (const std::exception& e) {
        if (errorMessage) {
            *errorMessage = e.what();
        }

        return eStatusFailed;
    }
    if (notes.empty()) {
        clearPersistentMessage(false);
    } else {
        setPersistentMessage(eMessageTypeWarning, geoJoinNotes(notes));
    }

    return eStatusOK;
} // VolumeVisualize::renderGeometry

NATRON_NAMESPACE_EXIT
