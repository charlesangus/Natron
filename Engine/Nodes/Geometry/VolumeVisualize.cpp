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
#include <cmath>
#include <exception>
#include <memory>
#include <span>
#include <string>
#include <vector>

#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoMerge.h"
#include "Engine/Nodes/Geometry/GeoNodeKnobUtils.h"
#include "Engine/Nodes/Image/CurveSnapshot.h"

NATRON_NAMESPACE_ENTER

namespace {

constexpr int kRampSamples = 64;

// Paints the ramp's colours behind its curves, across the whole height of the view.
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
                                     tr("A slice through the voxels, one coloured square per voxel. SDFs show their "
                                        "sign, inside below the middle of the ramp and outside above it; vector "
                                        "grids show their length.")
                                         .toStdString()));
        modes.push_back(ChoiceOption("points", tr("Points").toStdString(),
                                     tr("A point at the centre of every active voxel, coloured by its value.")
                                         .toStdString()));
        modes.push_back(ChoiceOption("vectors", tr("Vectors").toStdString(),
                                     tr("A line from the centre of every active voxel of a vector grid, along its "
                                        "vector, up to one voxel long at the top of Range.")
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
                                      tr("The index axis the slice faces.").toStdString(), axes,
                                      int(defaults.planeAxis));
    }
    KnobDoublePtr planeOffset = geoAddDoubleKnob(this, page, tr("Plane Offset").toStdString(), kVolumeVisualizeParamPlaneOffset,
                                                 tr("Where the slice cuts along Plane Axis, from 0 at the first "
                                                    "active voxel to 1 at the last.")
                                                     .toStdString(),
                                                 defaults.planeOffset, 0., 1.);
    planeOffset->setMaximum(1.);
    _planeOffset = planeOffset;
    {
        KnobDoublePtr range = AppManager::createKnob<KnobDouble>(this, tr("Range").toStdString(), 2);
        range->setName(kVolumeVisualizeParamRange);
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
} // VolumeVisualize::initializeKnobs

void
VolumeVisualize::updateVisibility()
{
    const KnobChoicePtr mode = _mode.lock();
    const bool plane = (mode ? mode->getValue() : int(VolumeGuideMode::ePlane)) == int(VolumeGuideMode::ePlane);
    geoSetKnobVisible(_planeAxis, plane);
    geoSetKnobVisible(_planeOffset, plane);
}

void
VolumeVisualize::onKnobsLoaded()
{
    updateVisibility();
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
