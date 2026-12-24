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

#include "Global/Macros.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <functional>
#include <limits>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include <QColor>
#include <QCoreApplication>
#include <QLatin1String>
#include <QString>
#include <QStringList>
#include <QThread>
#include <QTreeWidget>
#include <QWidget>

#include <gtest/gtest.h>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetCookScheduler.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetNode.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetSampleSet.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetWave.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetwork.h"
#include "Engine/Project.h"
#include "Engine/RectD.h"
#include "Engine/TimeLine.h"
#include "Engine/ViewIdx.h"

#include "Gui/CurveNetCurveGui.h"
#include "Gui/CurveNetEditorContext.h"
#include "Gui/CurveWidget.h"

NATRON_NAMESPACE_USING

namespace {

const CurveNetInterpolation kInterpolations[] = { CurveNetInterpolation::Hold, CurveNetInterpolation::Linear, CurveNetInterpolation::Cubic };
const CurveNetExtend kExtends[] = { CurveNetExtend::Hold, CurveNetExtend::DefaultValue, CurveNetExtend::Cycle, CurveNetExtend::Mirror, CurveNetExtend::Slope };

CurveNetDescription
describe(const std::string& name,
         std::vector<double> samples)
{
    CurveNetDescription description;

    description.name = name;
    description.samples = std::move(samples);

    return description;
}

CurveNetSampleSetConstPtr
makeSet(std::vector<CurveNetDescription> descriptions)
{
    std::shared_ptr<CurveNetSampleSet> set = std::make_shared<CurveNetSampleSet>();

    for (CurveNetDescription& description : descriptions) {
        std::string error;
        EXPECT_TRUE(set->addCurve(std::move(description), &error)) << error;
    }

    return set;
}

CurveNetSampleSetConstPtr
makeNamedSet(const std::vector<std::string>& names,
             double value = 1.)
{
    std::vector<CurveNetDescription> descriptions;

    for (const std::string& name : names) {
        descriptions.push_back(describe(name, { 0., value, 0. }));
    }

    return makeSet(std::move(descriptions));
}

QStringList
namesOf(const std::vector<std::string>& names)
{
    QStringList ret;

    for (const std::string& name : names) {
        ret << QString::fromStdString(name);
    }

    return ret;
}

CurveNetPlotView
makeView(double left,
         double right,
         double bottom,
         double top,
         int columns,
         int rows)
{
    CurveNetPlotView view;

    view.left = left;
    view.right = right;
    view.bottom = bottom;
    view.top = top;
    view.columns = columns;
    view.rows = rows;

    return view;
}

double
rowOf(const CurveNetPlotView& view,
      double value)
{
    return (value - view.bottom) / (view.top - view.bottom) * view.rows;
}

// The lowest and highest the lines get between two columns; false where there is none.
bool
extentBetween(const std::vector<float>& lines,
              double from,
              double to,
              double* low,
              double* high)
{
    bool found = false;

    for (std::size_t i = 0; i + 3 < lines.size(); i += 4) {
        const double x0 = lines[i];
        const double y0 = lines[i + 1];
        const double x1 = lines[i + 2];
        const double y1 = lines[i + 3];
        if ((x1 < from) || (x0 > to)) {
            continue;
        }
        double ends[2] = { y0, y1 };
        if (x1 > x0) {
            ends[0] = y0 + (y1 - y0) * (std::max(from, x0) - x0) / (x1 - x0);
            ends[1] = y0 + (y1 - y0) * (std::min(to, x1) - x0) / (x1 - x0);
        }
        for (double y : ends) {
            *low = found ? std::min(*low, y) : y;
            *high = found ? std::max(*high, y) : y;
            found = true;
        }
    }

    return found;
}

// The segments a set of bands draws: each position's span from low to high, and both edges
// between successive positions.
std::vector<float>
segmentsOf(const CurveNetPlotBands& bands)
{
    std::vector<float> lines;
    const std::size_t positions = bands.positionCount();

    for (std::size_t b = 0; b < bands.starts.size(); ++b) {
        const std::size_t start = bands.starts[b];
        const std::size_t end = (b + 1 < bands.starts.size()) ? bands.starts[b + 1] : positions;
        for (std::size_t p = start; p < end; ++p) {
            const float* const at = &bands.vertices[4 * p];
            lines.insert(lines.end(), { at[0], at[1], at[2], at[3] });
            if (p + 1 < end) {
                const float* const next = at + 4;
                lines.insert(lines.end(), { at[0], at[1], next[0], next[1] });
                lines.insert(lines.end(), { at[2], at[3], next[2], next[3] });
            }
        }
    }

    return lines;
}

// Everything a plot draws as segments.
std::vector<float>
allSegments(const CurveNetPlotGeometry& geometry)
{
    std::vector<float> all = geometry.lines;

    all.insert(all.end(), geometry.extendLines.begin(), geometry.extendLines.end());
    for (const CurveNetPlotBands* bands : { &geometry.bands, &geometry.extendBands }) {
        const std::vector<float> segments = segmentsOf(*bands);
        all.insert(all.end(), segments.begin(), segments.end());
    }

    return all;
}

// The segments of allSegments() in an order that does not depend on which vector holds them.
std::vector<std::vector<float>>
sortedSegments(const CurveNetPlotGeometry& geometry)
{
    const std::vector<float> all = allSegments(geometry);
    std::vector<std::vector<float>> segments;

    for (std::size_t i = 0; i + 3 < all.size(); i += 4) {
        segments.push_back({ all[i], all[i + 1], all[i + 2], all[i + 3] });
    }
    std::sort(segments.begin(), segments.end());

    return segments;
}

std::vector<double>
unevenSamples(std::size_t count)
{
    std::vector<double> samples;

    for (std::size_t i = 0; i < count; ++i) {
        samples.push_back(std::sin(i * 12.9898) * 0.8);
    }

    return samples;
}

} // namespace

TEST(CurveNetPlot, DrawsWhatTheCurveEvaluatesTo)
{
    // Ten pixels per frame, so that no pixel centre is on a sample.
    const CurveNetPlotView view = makeView(-30., 40., -2., 2., 700, 400);

    for (CurveNetInterpolation interpolation : kInterpolations) {
        for (CurveNetExtend extend : kExtends) {
            CurveNetDescription description = describe("c", unevenSamples(9));
            description.interpolation = interpolation;
            description.extendLeft = extend;
            description.extendRight = extend;
            description.defaultValue = 0.33;
            const CurveNetSampleSetConstPtr set = makeSet({ description });
            const CurveNetSampleSet::SampledCurve& sampled = set->curve(0);
            CurveNetPlotGeometry geometry;
            buildCurveNetPlot(sampled, view, &geometry);

            for (int c = 0; c < view.columns; ++c) {
                const double x = c + 0.5;
                const double frame = view.left + x * (view.right - view.left) / view.columns;
                const double expected = rowOf(view, sampled.sample(frame));
                if ((expected < 0.) || (expected > view.rows)) {
                    continue;
                }
                const bool inside = (frame > sampled.startFrame()) && (frame < sampled.endFrame());
                double low = 0., high = 0.;
                ASSERT_TRUE(extentBetween(inside ? geometry.lines : geometry.extendLines, x, x, &low, &high))
                    << "interpolation " << (int)interpolation << ", extend " << (int)extend << ", frame " << frame;
                EXPECT_NEAR(expected, low, 0.75) << "interpolation " << (int)interpolation << ", extend " << (int)extend << ", frame " << frame;
                EXPECT_NEAR(expected, high, 0.75) << "interpolation " << (int)interpolation << ", extend " << (int)extend << ", frame " << frame;
                EXPECT_FALSE(extentBetween(inside ? geometry.extendLines : geometry.lines, x, x, &low, &high));
            }
        }
    }
}

TEST(CurveNetPlot, ColumnsSpanTheSamplesInThem)
{
    // About ten samples per column, over the curve and more than a period on each side.
    const CurveNetPlotView view = makeView(-1499., 2500., -1., 1., 400, 200);
    const double indicesPerColumn = 3999. / 400.;

    for (CurveNetInterpolation interpolation : kInterpolations) {
        for (CurveNetExtend extend : { CurveNetExtend::Cycle, CurveNetExtend::Mirror }) {
            CurveNetDescription description = describe("c", unevenSamples(1000));
            description.interpolation = interpolation;
            description.extendLeft = extend;
            description.extendRight = extend;
            const CurveNetSampleSetConstPtr set = makeSet({ description });
            const CurveNetSampleSet::SampledCurve& sampled = set->curve(0);
            CurveNetPlotGeometry geometry;
            buildCurveNetPlot(sampled, view, &geometry);
            const std::vector<float> all = allSegments(geometry);

            for (int c = 0; c < view.columns; ++c) {
                const double from = sampled.indexAtFrame(view.left) + c * indicesPerColumn;
                double sampleLow = std::numeric_limits<double>::infinity();
                double sampleHigh = -sampleLow;
                double nearLow = sampleLow;
                double nearHigh = sampleHigh;
                for (double k = std::ceil(from) - 2.; k <= from + indicesPerColumn + 2.; k += 1.) {
                    const double value = sampled.sampleAtIndex(k);
                    nearLow = std::min(nearLow, value);
                    nearHigh = std::max(nearHigh, value);
                    if ((k >= from) && (k <= from + indicesPerColumn)) {
                        sampleLow = std::min(sampleLow, value);
                        sampleHigh = std::max(sampleHigh, value);
                    }
                }
                double low = 0., high = 0.;
                ASSERT_TRUE(extentBetween(all, c + 0.5, c + 0.5, &low, &high)) << "column " << c;
                EXPECT_LE(low, rowOf(view, sampleLow) + 1.) << "column " << c << ", interpolation " << (int)interpolation << ", extend " << (int)extend;
                EXPECT_GE(high, rowOf(view, sampleHigh) - 1.) << "column " << c << ", interpolation " << (int)interpolation << ", extend " << (int)extend;
                EXPECT_GE(low, rowOf(view, nearLow) - 8.) << "column " << c;
                EXPECT_LE(high, rowOf(view, nearHigh) + 8.) << "column " << c;
            }
        }
    }
}

TEST(CurveNetPlot, OneSampleSpikeShowsZoomedOut)
{
    std::vector<double> samples(1000000, 0.);
    samples[654321] = 1.;
    const CurveNetSampleSetConstPtr set = makeSet({ describe("c", samples) });
    const CurveNetPlotView view = makeView(-1000., 1002000., -0.5, 1.5, 800, 400);
    CurveNetPlotGeometry geometry;

    buildCurveNetPlot(set->curve(0), view, &geometry);

    const std::vector<float> bands = segmentsOf(geometry.bands);
    const double spikeColumn = (654321. - view.left) / (view.right - view.left) * view.columns;
    double low = 0., high = 0.;
    ASSERT_TRUE(extentBetween(bands, 0., view.columns, &low, &high));
    EXPECT_NEAR(rowOf(view, 0.), low, 1e-3);
    EXPECT_NEAR(rowOf(view, 1.), high, 1e-3);
    ASSERT_TRUE(extentBetween(bands, std::floor(spikeColumn) + 0.5, std::floor(spikeColumn) + 0.5, &low, &high));
    EXPECT_NEAR(rowOf(view, 1.), high, 1e-3);
    ASSERT_TRUE(extentBetween(bands, 0., spikeColumn - 2., &low, &high));
    EXPECT_NEAR(rowOf(view, 0.), high, 1e-3);
    EXPECT_TRUE(geometry.points.empty());
    EXPECT_TRUE(geometry.lines.empty());
    // Two ends of two numbers per column, however many samples there are.
    EXPECT_LE(geometry.lines.size() + geometry.extendLines.size() + geometry.bands.vertices.size() + geometry.extendBands.vertices.size(),
              std::size_t(4 * (view.columns + 24)));
}

TEST(CurveNetPlot, StrokesSpanEachBandPositionShowFlatStretchesAndSplitByLength)
{
    std::vector<double> samples(1000000, 0.);
    samples[654321] = 1.;
    const CurveNetSampleSetConstPtr set = makeSet({ describe("c", samples) });
    CurveNetPlotView view = makeView(-1000., 1002000., -0.5, 1.5, 800, 400);
    view.pixelRatio = 2.;
    CurveNetPlotGeometry geometry;

    buildCurveNetPlot(set->curve(0), view, &geometry);

    const float solidLength = static_cast<float>(kCurveNetPlotSolidStrokePixels * view.pixelRatio);
    for (const CurveNetPlotBands* bands : { &geometry.bands, &geometry.extendBands }) {
        ASSERT_EQ(bands->vertices.size(), bands->strokes.size() + bands->solidStrokes.size());
        std::size_t smoothed = 0, solid = 0;
        for (std::size_t p = 0; p < bands->positionCount(); ++p) {
            const float* const at = &bands->vertices[4 * p];
            const float* stroke = nullptr;
            if (std::max(at[3] - at[1], 3.f) <= solidLength) {
                ASSERT_LT(smoothed, bands->strokes.size()) << "position " << p;
                stroke = &bands->strokes[smoothed];
                smoothed += 4;
            } else {
                ASSERT_LT(solid, bands->solidStrokes.size()) << "position " << p;
                stroke = &bands->solidStrokes[solid];
                solid += 4;
            }
            EXPECT_EQ(at[0], stroke[0]);
            EXPECT_EQ(at[2], stroke[2]);
            EXPECT_LE(stroke[1], at[1]);
            EXPECT_GE(stroke[3], at[3]);
            EXPECT_GE(stroke[3] - stroke[1], 3.f - 1e-3f) << "position " << p;
            EXPECT_NEAR(0.5f * (at[1] + at[3]), 0.5f * (stroke[1] + stroke[3]), 1e-3f);
        }
        EXPECT_EQ(bands->strokes.size(), smoothed);
        EXPECT_EQ(bands->solidStrokes.size(), solid);
    }
    ASSERT_FALSE(geometry.bands.strokes.empty());
    ASSERT_FALSE(geometry.bands.solidStrokes.empty());
}

TEST(CurveNetPlot, DimmedColourIsOpaqueAndNearerTheBackground)
{
    const QColor color(200, 100, 0);
    const QColor background(0, 0, 100);
    const QColor dimmed = CurveNetCurveGui::dimmedColor(color, background);

    EXPECT_DOUBLE_EQ(1., dimmed.alphaF());
    EXPECT_NEAR(0.75 * color.redF() + 0.25 * background.redF(), dimmed.redF(), 1. / 255.);
    EXPECT_NEAR(0.75 * color.greenF() + 0.25 * background.greenF(), dimmed.greenF(), 1. / 255.);
    EXPECT_NEAR(0.75 * color.blueF() + 0.25 * background.blueF(), dimmed.blueF(), 1. / 255.);
}

TEST(CurveNetPlot, BandsRunLeftToRightWithTheLowEdgeUnderTheHighOne)
{
    const CurveNetPlotView view = makeView(-1499., 2500., -1., 1., 400, 200);

    for (CurveNetExtend extend : kExtends) {
        CurveNetDescription description = describe("c", unevenSamples(1000));
        description.extendLeft = extend;
        description.extendRight = extend;
        const CurveNetSampleSetConstPtr set = makeSet({ description });
        CurveNetPlotGeometry geometry;
        buildCurveNetPlot(set->curve(0), view, &geometry);

        ASSERT_EQ(std::size_t(1), geometry.bands.starts.size()) << "extend " << (int)extend;
        for (const CurveNetPlotBands* bands : { &geometry.bands, &geometry.extendBands }) {
            const std::size_t positions = bands->positionCount();
            for (std::size_t b = 0; b < bands->starts.size(); ++b) {
                const std::size_t start = bands->starts[b];
                const std::size_t end = (b + 1 < bands->starts.size()) ? bands->starts[b + 1] : positions;
                ASSERT_GE(end, start + 2) << "extend " << (int)extend;
                for (std::size_t p = start; p < end; ++p) {
                    const float* const at = &bands->vertices[4 * p];
                    EXPECT_EQ(at[0], at[2]);
                    EXPECT_LE(at[1], at[3]);
                    EXPECT_GE(at[1], -8.f);
                    EXPECT_LE(at[3], view.rows + 8.f);
                    if (p > start) {
                        EXPECT_GT(at[0], at[-4]);
                    }
                }
            }
        }
    }
}

TEST(CurveNetPlot, SegmentCrossingTheViewKeepsItsSlope)
{
    const CurveNetSampleSetConstPtr set = makeSet({ describe("c", { -1e9, 1e9 }) });
    const CurveNetPlotView view = makeView(1., 2., -1., 1., 400, 200);
    CurveNetPlotGeometry geometry;

    buildCurveNetPlot(set->curve(0), view, &geometry);

    ASSERT_EQ(std::size_t(4), geometry.lines.size());
    EXPECT_NEAR(200., geometry.lines[0], 1e-3);
    EXPECT_LE(geometry.lines[1], 0.);
    EXPECT_NEAR(200., geometry.lines[2], 1e-3);
    EXPECT_GE(geometry.lines[3], 200.);
}

TEST(CurveNetPlot, DotsShowOnlyWhenSamplesAreApart)
{
    const CurveNetSampleSetConstPtr set = makeSet({ describe("c", unevenSamples(101)), describe("single", { 0.5 }), describe("empty", {}) });
    CurveNetPlotGeometry geometry;

    buildCurveNetPlot(set->curve(0), makeView(0., 20., -2., 2., 400, 200), &geometry);
    EXPECT_EQ(std::size_t(2 * 20), geometry.points.size());

    buildCurveNetPlot(set->curve(0), makeView(0., 100., -2., 2., 400, 200), &geometry);
    EXPECT_TRUE(geometry.points.empty());

    buildCurveNetPlot(set->curve(1), makeView(-1000., 1000., -2., 2., 400, 200), &geometry);
    EXPECT_EQ(std::size_t(2), geometry.points.size());
    EXPECT_FALSE(geometry.extendLines.empty());

    buildCurveNetPlot(set->curve(2), makeView(-1000., 1000., -2., 2., 400, 200), &geometry);
    EXPECT_TRUE(geometry.points.empty());
    EXPECT_TRUE(geometry.lines.empty());
    EXPECT_EQ(std::size_t(4), geometry.extendLines.size());
}

TEST(CurveNetPlot, UnboundedCurvesDrawNoExtension)
{
    // Ten pixels per frame, and about ten samples per column, each past both ends of the curve.
    const CurveNetPlotView views[] = { makeView(-30., 40., -2., 2., 700, 400), makeView(-1499., 2500., -1., 1., 400, 200) };

    for (const CurveNetPlotView& view : views) {
        for (CurveNetExtend extend : kExtends) {
            CurveNetDescription description = describe("c", unevenSamples(view.right > 100. ? 1000 : 9));
            description.extendLeft = extend;
            description.extendRight = extend;
            description.unbounded = true;
            const CurveNetSampleSetConstPtr unbounded = makeSet({ description });
            description.unbounded = false;
            const CurveNetSampleSetConstPtr bounded = makeSet({ description });
            CurveNetPlotGeometry boundedGeometry;
            buildCurveNetPlot(bounded->curve(0), view, &boundedGeometry);
            CurveNetPlotGeometry geometry;
            buildCurveNetPlot(unbounded->curve(0), view, &geometry);

            EXPECT_FALSE(boundedGeometry.extendLines.empty() && boundedGeometry.extendBands.vertices.empty()) << "extend " << (int)extend;
            EXPECT_TRUE(geometry.extendLines.empty()) << "extend " << (int)extend;
            EXPECT_TRUE(geometry.extendBands.vertices.empty()) << "extend " << (int)extend;
            EXPECT_EQ(sortedSegments(boundedGeometry), sortedSegments(geometry)) << "extend " << (int)extend;
        }
    }

    CurveNetDescription emptyUnbounded = describe("empty", {});
    emptyUnbounded.unbounded = true;
    CurveNetPlotGeometry geometry;
    buildCurveNetPlot(makeSet({ emptyUnbounded })->curve(0), makeView(-10., 10., -1., 1., 400, 200), &geometry);
    EXPECT_TRUE(geometry.extendLines.empty());
    EXPECT_EQ(std::size_t(4), geometry.lines.size());
}

TEST(CurveNetViewDemand, ViewsPastTheProjectRangeAskForWholeBlocks)
{
    const CurveNetDemand project = CurveNetDemand::frames(1., 100.);
    const int columns = 1000;

    EXPECT_TRUE(curveNetViewDemand(CurveNetDemand::frames(5., 90.), project, CurveNetDemand(), columns).isEmpty());
    EXPECT_TRUE(curveNetViewDemand(CurveNetDemand(), project, CurveNetDemand(), columns).isEmpty());

    const CurveNetDemand past = curveNetViewDemand(CurveNetDemand::frames(400., 500.), project, CurveNetDemand(), columns);
    EXPECT_EQ(CurveNetDemand::frames(256., 512.), past);
    EXPECT_EQ(CurveNetDemand::frames(-256., 0.), curveNetViewDemand(CurveNetDemand::frames(-200., -100.), project, CurveNetDemand(), columns));

    // Showing only frames already asked for, or in the project range, asks for nothing new.
    EXPECT_EQ(past, curveNetViewDemand(CurveNetDemand::frames(410., 505.), project, past, columns));
    EXPECT_EQ(past, curveNetViewDemand(CurveNetDemand::frames(50., 480.), project, past, columns));
    EXPECT_EQ(past, curveNetViewDemand(CurveNetDemand::frames(450., 460.), project, past, columns));

    EXPECT_EQ(CurveNetDemand::frames(768., 1280.), curveNetViewDemand(CurveNetDemand::frames(1000., 1100.), project, past, columns));
    EXPECT_EQ(CurveNetDemand::frames(0., 4096.).strided(4.), curveNetViewDemand(CurveNetDemand::frames(500., 3500.), project, past, columns));

    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double inf = std::numeric_limits<double>::infinity();
    EXPECT_EQ(past, curveNetViewDemand(CurveNetDemand::frames(nan, 600.), project, past, columns));
    EXPECT_EQ(past, curveNetViewDemand(CurveNetDemand::frames(-inf, inf), project, past, columns));

    // Two blocks hold any view, so at any zoom the frames asked for stay within four times those shown.
    for (double span = 1.; span < 1e12; span *= 3.7) {
        for (double start : { 150., 1e6 + 0.5, -3. * span }) {
            const CurveNetDemand view = CurveNetDemand::frames(start, start + span);
            const CurveNetDemand demand = curveNetViewDemand(view, project, CurveNetDemand(), columns);
            ASSERT_FALSE(demand.isEmpty()) << span << " from " << start;
            EXPECT_LE(demand.startFrame, view.startFrame) << span << " from " << start;
            EXPECT_GE(demand.endFrame, view.endFrame) << span << " from " << start;
            EXPECT_LE(demand.endFrame - demand.startFrame, std::max(4. * span, 2. * kCurveNetViewMinBlockFrames)) << span << " from " << start;
            EXPECT_LE((demand.endFrame - demand.startFrame) / demand.step, std::max(4. * columns, 2. * kCurveNetViewMinBlockFrames)) << span << " from " << start;
            EXPECT_EQ(span <= columns, demand.step == 1.) << span << " from " << start;
        }
    }
}

TEST(CurveNetViewDemand, WideViewsAskForAboutOneSamplePerPixel)
{
    const CurveNetDemand project = CurveNetDemand::frames(1., 100.);
    const int columns = 1000;

    EXPECT_EQ(1., curveNetViewStep(1000., columns));
    EXPECT_EQ(2., curveNetViewStep(1001., columns));
    EXPECT_EQ(16384., curveNetViewStep(1e7, columns));
    EXPECT_EQ(1., curveNetViewStep(1e7, 0));
    EXPECT_EQ(1., curveNetViewStep(std::numeric_limits<double>::infinity(), columns));

    const CurveNetDemand wide = curveNetViewDemand(CurveNetDemand::frames(1e6, 1.1e7), project, CurveNetDemand(), columns);
    EXPECT_EQ(16384., wide.step);
    EXPECT_LE(wide.startFrame, 1e6);
    EXPECT_GE(wide.endFrame, 1.1e7);
    EXPECT_LE((wide.endFrame - wide.startFrame) / wide.step, 4. * columns);
    EXPECT_TRUE(CurveNetCookScheduler::isCookedApart(wide, project));

    // Zooming by less than a factor of two keeps the step and what was cooked at it.
    EXPECT_EQ(wide, curveNetViewDemand(CurveNetDemand::frames(2e6, 1.4e7), project, wide, columns));
    EXPECT_EQ(wide, curveNetViewDemand(CurveNetDemand::frames(3e6, 1.2e7), project, wide, columns));

    // Where single frames show, every frame is asked for again, and cooked apart from the project
    // range rather than with every frame between.
    const CurveNetDemand close = curveNetViewDemand(CurveNetDemand::frames(5e6, 5e6 + 500.), project, wide, columns);
    EXPECT_EQ(1., close.step);
    EXPECT_LE(close.startFrame, 5e6);
    EXPECT_GE(close.endFrame, 5e6 + 500.);
    EXPECT_LE(close.endFrame - close.startFrame, 4. * 500.);
    EXPECT_TRUE(CurveNetCookScheduler::isCookedApart(close, project));
    EXPECT_FALSE(CurveNetCookScheduler::isCookedApart(CurveNetDemand::frames(256., 512.), project));
}

TEST(CurveNetCurveGuiPlot, StridedSamplesJoinTheExactOnes)
{
    // Frames 0 to 10 every frame, and every 100 frames from -1000 to 1000.
    CurveNetDescription exactCurve;
    exactCurve.name = "c";
    exactCurve.startFrame = 0.;
    exactCurve.sampleRate = 24.;
    exactCurve.fps = 24.;
    exactCurve.unbounded = true;
    exactCurve.interpolation = CurveNetInterpolation::Linear;
    for (int i = 0; i <= 10; ++i) {
        exactCurve.samples.push_back(i);
    }
    CurveNetDescription coarseCurve = exactCurve;
    coarseCurve.startFrame = -1000.;
    coarseCurve.sampleRate = 24. / 100.;
    coarseCurve.sampleStride = 100.;
    coarseCurve.samples.clear();
    for (int i = 0; i <= 20; ++i) {
        coarseCurve.samples.push_back(-1000. + 100. * i);
    }
    CurveNetSampleSet exactSet, coarseSet;
    std::string error;
    ASSERT_TRUE(exactSet.addCurve(std::move(exactCurve), &error)) << error;
    ASSERT_TRUE(coarseSet.addCurve(std::move(coarseCurve), &error)) << error;
    const CurveNetSampleSet::SampledCurve& exact = exactSet.curve(0);
    const CurveNetSampleSet::SampledCurve& coarse = coarseSet.curve(0);

    EXPECT_EQ(5., curveNetPlotValue(exact, &coarse, 5.));
    EXPECT_EQ(-700., curveNetPlotValue(exact, &coarse, -700.));
    EXPECT_EQ(300., curveNetPlotValue(exact, &coarse, 300.));
    // Between the last exact sample and the next strided one, a straight line.
    EXPECT_NEAR(-50., curveNetPlotValue(exact, &coarse, -50.), 1e-12);
    EXPECT_NEAR(10. + 0.5 * (100. - 10.), curveNetPlotValue(exact, &coarse, 55.), 1e-12);
    EXPECT_EQ(10., curveNetPlotValue(exact, nullptr, 55.));

    // Past the exact samples, the value read back follows the strided curve's interpolation, as
    // the join drawn there does.
    CurveNetDescription heldCurve;
    heldCurve.name = "c";
    heldCurve.startFrame = -1000.;
    heldCurve.sampleRate = 24. / 100.;
    heldCurve.sampleStride = 100.;
    heldCurve.fps = 24.;
    heldCurve.unbounded = true;
    heldCurve.interpolation = CurveNetInterpolation::Hold;
    for (int i = 0; i <= 20; ++i) {
        heldCurve.samples.push_back(-1000. + 100. * i);
    }
    CurveNetSampleSet heldSet;
    ASSERT_TRUE(heldSet.addCurve(std::move(heldCurve), &error)) << error;
    EXPECT_EQ(10., curveNetPlotValue(exact, &heldSet.curve(0), 55.));

    CurveNetPlotGeometry alone, joined;
    const CurveNetPlotView view = makeView(-1000., 1000., -1000., 1000., 400, 200);
    buildCurveNetPlot(exact, view, &alone);
    buildCurveNetPlot(exact, &coarse, view, &joined);
    EXPECT_FALSE(joined.lines.empty());
    EXPECT_TRUE(joined.extendLines.empty());
    // Every point drawn between the first and the last sample lies on the line through them, y = x.
    for (std::size_t i = 0; i + 1 < joined.lines.size(); i += 2) {
        const double x = view.left + joined.lines[i] * (view.right - view.left) / view.columns;
        const double y = view.bottom + joined.lines[i + 1] * (view.top - view.bottom) / view.rows;
        if (std::fabs(x) <= 995.) {
            EXPECT_NEAR(x, y, 15.) << i;
        }
    }
    EXPECT_NE(alone.lines, joined.lines);
}

namespace {

class CurveNetEditorContextTest
    : public ::testing::Test {
protected:
    CurveNetEditorContextTest()
        : _parent()
        , _curveWidget(new CurveWidget(nullptr, nullptr, TimeLinePtr(), &_parent))
        , _tree(new QTreeWidget(&_parent))
        , _nodeItem(new QTreeWidgetItem(_tree))
        , _curves()
    {
        _tree->setSelectionMode(QAbstractItemView::ExtendedSelection);
    }

    virtual void SetUp() OVERRIDE
    {
        _app = appPTR->getTopLevelInstance();
        ASSERT_TRUE(bool(_app));
    }

    virtual void TearDown() OVERRIDE
    {
        _curves.reset();
        if (_app) {
            _app->getProject()->reset(false, true);
        }
    }

    void makeContext(const NodePtr& node = NodePtr(),
                     bool editorShown = true)
    {
        _curves = std::make_unique<CurveNetEditorContext>(_curveWidget, _tree, NodeGuiPtr(), node, editorShown);
        _curves->attach(_nodeItem);
    }

    void publish(const CurveNetSampleSetConstPtr& set,
                 bool cooking = false,
                 const std::string& error = std::string())
    {
        CurveNetCookScheduler::Published published;

        published.set = set;
        published.cooking = cooking;
        published.error = error;
        _curves->show(published);
    }

    QTreeWidgetItem* curvesItem() const
    {
        return _nodeItem->child(0);
    }

    QStringList rowNames() const
    {
        QStringList names;

        for (int i = 0; i < curvesItem()->childCount(); ++i) {
            names << curvesItem()->child(i)->text(0);
        }

        return names;
    }

    // Selects a row as a click does, and returns its curve.
    CurveNetCurveGuiPtr select(QTreeWidgetItem* item)
    {
        std::vector<CurveGuiPtr> curves;

        EXPECT_TRUE(CurveNetEditorContext::recursiveSelect(item, &curves));
        _curveWidget->showCurvesAndHideOthers(curves);

        return curves.empty() ? CurveNetCurveGuiPtr() : std::dynamic_pointer_cast<CurveNetCurveGui>(curves.front());
    }

    // Runs the event loop until done() holds. The limit only ends a test that would hang.
    static bool pumpUntil(const std::function<bool()>& done)
    {
        const std::chrono::steady_clock::time_point limit = std::chrono::steady_clock::now() + std::chrono::seconds(60);
        while (!done()) {
            if (std::chrono::steady_clock::now() > limit) {
                return false;
            }
            QCoreApplication::processEvents();
            QThread::msleep(1);
        }

        return true;
    }

    NodePtr create(const std::string& pluginId,
                   const NodeCollectionPtr& collection)
    {
        CreateNodeArgs args(pluginId, collection);
        args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
        args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
        args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);

        return _app->createNode(args);
    }

    AppInstancePtr _app;
    QWidget _parent;
    CurveWidget* _curveWidget;
    QTreeWidget* _tree;
    QTreeWidgetItem* _nodeItem;
    std::unique_ptr<CurveNetEditorContext> _curves;
};

} // namespace

TEST_F(CurveNetEditorContextTest, RowsKeepTheirStateWhenNamesChange)
{
    makeContext();
    publish(makeNamedSet({ "a", "b", "c" }));
    ASSERT_EQ(namesOf({ "a", "b", "c" }), rowNames());

    QTreeWidgetItem* const row = curvesItem()->child(1);
    const CurveNetCurveGuiPtr curve = select(row);
    ASSERT_TRUE(bool(curve));
    const QColor color = curve->getColor();
    EXPECT_TRUE(curve->isVisible());

    publish(makeNamedSet({ "x", "c", "b", "d" }, 5.));
    EXPECT_EQ(namesOf({ "x", "c", "b", "d" }), rowNames());
    EXPECT_EQ(row, curvesItem()->child(2));
    EXPECT_TRUE(row->isSelected());
    EXPECT_EQ(1, _tree->selectedItems().size());
    EXPECT_TRUE(curve->isVisible());
    EXPECT_EQ(color, curve->getColor());
    EXPECT_EQ(5., curve->evaluate(false, 2.));
    RectD bounds;
    ASSERT_TRUE(curve->getPlotBounds(&bounds));
    EXPECT_EQ(RectD(1., 0., 3., 5.), bounds);

    // A rename keeps the row as well.
    publish(makeNamedSet({ "x", "c", "renamed", "d" }));
    EXPECT_EQ(row, curvesItem()->child(2));
    EXPECT_TRUE(row->isSelected());
    EXPECT_TRUE(curve->isVisible());

    publish(makeNamedSet({ "d" }));
    EXPECT_EQ(namesOf({ "d" }), rowNames());
    EXPECT_TRUE(_tree->selectedItems().isEmpty());
}

TEST_F(CurveNetEditorContextTest, NewCurvesShowUnderASelectedGroup)
{
    makeContext();
    publish(makeNamedSet({ "a" }));
    select(curvesItem());

    publish(makeNamedSet({ "a", "b" }));

    std::vector<CurveGuiPtr> curves;
    EXPECT_TRUE(curvesItem()->child(1)->isSelected());
    CurveNetEditorContext::recursiveSelect(curvesItem(), &curves);
    ASSERT_EQ(std::size_t(2), curves.size());
    EXPECT_TRUE(curves[0]->isVisible());
    EXPECT_TRUE(curves[1]->isVisible());
}

TEST_F(CurveNetEditorContextTest, LastGoodCurvesStayUndimmedAfterAnErrorAndTheRowSaysWhy)
{
    makeContext();
    const CurveNetSampleSetConstPtr good = makeNamedSet({ "a" }, 3.);
    publish(good);
    const CurveNetCurveGuiPtr curve = select(curvesItem()->child(0));
    ASSERT_TRUE(bool(curve));
    const QString idle = curvesItem()->text(0);
    EXPECT_FALSE(curve->isOutdated());

    publish(CurveNetSampleSetConstPtr(), true);
    EXPECT_EQ(3., curve->evaluate(false, 2.));
    EXPECT_TRUE(pumpUntil([&]() { return curve->isOutdated(); }));
    EXPECT_NE(idle, curvesItem()->text(0));

    publish(good, false, "the period is wrong");
    EXPECT_EQ(namesOf({ "a" }), rowNames());
    EXPECT_TRUE(curve->isVisible());
    EXPECT_FALSE(curve->isOutdated());
    EXPECT_TRUE(curvesItem()->text(0).contains(QLatin1String("the period is wrong")));
    EXPECT_TRUE(curvesItem()->toolTip(0).contains(QLatin1String("the period is wrong")));

    publish(makeNamedSet({ "a" }, 4.));
    EXPECT_FALSE(curve->isOutdated());
    EXPECT_EQ(idle, curvesItem()->text(0));
    EXPECT_EQ(4., curve->evaluate(false, 2.));
}

TEST_F(CurveNetEditorContextTest, RowsMoveToANewNodeRowAsTheyWere)
{
    makeContext();
    publish(makeNamedSet({ "a", "b" }));
    QTreeWidgetItem* const row = curvesItem()->child(1);
    const CurveNetCurveGuiPtr curve = select(row);
    ASSERT_TRUE(bool(curve));

    _curves->detach();
    delete _nodeItem;
    _curveWidget->showCurvesAndHideOthers(std::vector<CurveGuiPtr>());
    _nodeItem = new QTreeWidgetItem(_tree);
    _curves->attach(_nodeItem);

    EXPECT_EQ(namesOf({ "a", "b" }), rowNames());
    EXPECT_EQ(row, curvesItem()->child(1));
    EXPECT_TRUE(row->isSelected());
    EXPECT_FALSE(curvesItem()->isSelected());
    EXPECT_TRUE(curve->isVisible());
}

TEST_F(CurveNetEditorContextTest, SubscribesOnlyWhileShown)
{
    const NodePtr container = create(PLUGINID_NATRON_CURVENETWORK, _app->getProject());
    ASSERT_TRUE(bool(container));
    const NodePtr wave = create(PLUGINID_CURVE_WAVE, std::dynamic_pointer_cast<NodeCollection>(container->getEffectInstance()));
    ASSERT_TRUE(bool(wave));

    makeContext(wave, false);
    EXPECT_FALSE(_curves->isSubscribed());
    EXPECT_EQ(0, curvesItem()->childCount());

    _curves->setEditorShown(true);
    EXPECT_TRUE(_curves->isSubscribed());
    ASSERT_TRUE(pumpUntil([&]() { return curvesItem()->childCount() == 1; }));
    EXPECT_EQ(namesOf({ "wave" }), rowNames());
    const CurveNetCurveGuiPtr curve = select(curvesItem()->child(0));
    ASSERT_TRUE(bool(curve));

    KnobDoublePtr amplitude = std::dynamic_pointer_cast<KnobDouble>(wave->getKnobByName(kCurveNetWaveParamAmplitude));
    ASSERT_TRUE(bool(amplitude));
    const double before = curve->evaluate(false, 5.);
    amplitude->setValue(3.);
    EXPECT_TRUE(pumpUntil([&]() { return std::abs(curve->evaluate(false, 5.) - 3. * before) < 1e-9; }));

    _curves->setVisible(false);
    EXPECT_FALSE(_curves->isSubscribed());
    EXPECT_FALSE(curve->isVisible());
    EXPECT_TRUE(_nodeItem->isHidden());

    _curves->setVisible(true);
    EXPECT_TRUE(_curves->isSubscribed());
    EXPECT_TRUE(curve->isVisible());

    _curves->setEditorShown(false);
    EXPECT_FALSE(_curves->isSubscribed());
    EXPECT_EQ(namesOf({ "wave" }), rowNames());
}

TEST_F(CurveNetEditorContextTest, ANetworkShowsItsOutput)
{
    const NodePtr container = create(PLUGINID_NATRON_CURVENETWORK, _app->getProject());
    ASSERT_TRUE(bool(container));
    CurveNetwork* const network = dynamic_cast<CurveNetwork*>(container->getEffectInstance().get());
    ASSERT_TRUE(network != nullptr);
    const NodePtr wave = create(PLUGINID_CURVE_WAVE, std::dynamic_pointer_cast<NodeCollection>(container->getEffectInstance()));
    const NodePtr output = network->getResultNode();
    ASSERT_TRUE(wave && output);

    makeContext(container);
    EXPECT_TRUE(_curves->isSubscribed());
    CurveNetNode* const outputEffect = dynamic_cast<CurveNetNode*>(output->getEffectInstance().get());
    ASSERT_TRUE(outputEffect != nullptr);
    ASSERT_TRUE(outputEffect->connectPort(0, wave, std::string()));
    EXPECT_TRUE(pumpUntil([&]() { return curvesItem()->childCount() == 1; }));
    EXPECT_EQ(namesOf({ "wave" }), rowNames());

    // The viewed node's curves draw with no row selected, and a selection elsewhere keeps them.
    EXPECT_TRUE(_tree->selectedItems().isEmpty());
    std::vector<CurveGuiPtr> drawn;
    _curveWidget->getVisibleCurves(&drawn);
    EXPECT_EQ(std::size_t(1), drawn.size());
    _curveWidget->showCurvesAndHideOthers(std::vector<CurveGuiPtr>());
    drawn.clear();
    _curveWidget->getVisibleCurves(&drawn);
    EXPECT_EQ(std::size_t(1), drawn.size());
    _curves->setVisible(false);
    drawn.clear();
    _curveWidget->getVisibleCurves(&drawn);
    EXPECT_TRUE(drawn.empty());
    _curveWidget->showCurvesAndHideOthers(std::vector<CurveGuiPtr>());
    drawn.clear();
    _curveWidget->getVisibleCurves(&drawn);
    EXPECT_TRUE(drawn.empty());
    _curves->setVisible(true);

    // Like any removed node, a removed Output hands its outputs, the Curve Viewer here, its input.
    output->deactivate();
    EXPECT_TRUE(pumpUntil([&]() { return network->getEditorNode() == wave; }));
    EXPECT_EQ(namesOf({ "wave" }), rowNames());
    EXPECT_TRUE(_curves->isSubscribed());

    output->activate();
    EXPECT_TRUE(pumpUntil([&]() { return network->getEditorNode() == output; }));
    EXPECT_EQ(namesOf({ "wave" }), rowNames());
    EXPECT_TRUE(_curves->isSubscribed());

    const NodePtr viewer = network->getCurveViewerNode();
    ASSERT_TRUE(bool(viewer));
    viewer->disconnectInput(0);
    EXPECT_TRUE(pumpUntil([&]() { return curvesItem()->childCount() == 0; }));
    EXPECT_FALSE(_curves->isSubscribed());

    ASSERT_TRUE(viewer->connectInput(output, 0));
    EXPECT_TRUE(pumpUntil([&]() { return curvesItem()->childCount() == 1; }));
    EXPECT_TRUE(_curves->isSubscribed());

    // The rows outlive the project's nodes without reading them.
    _app->getProject()->reset(false, true);
    QCoreApplication::processEvents();
    _curves->setEditorShown(false);
    EXPECT_FALSE(_curves->isSubscribed());
}

TEST_F(CurveNetEditorContextTest, PlotIsBuiltAgainOnlyWhenTheCurveOrTheViewChanges)
{
    const CurveNetSampleSetConstPtr set = makeSet({ describe("a", unevenSamples(5000)), describe("b", unevenSamples(300)) });
    CurveNetCurveGui curve(_curveWidget, set, 0);
    const CurveNetPlotView view = makeView(0., 5000., -1., 1., 400, 200);

    curve.plotGeometry(view);
    EXPECT_EQ(std::size_t(1), curve.plotBuildCount());
    curve.plotGeometry(view);
    curve.setOutdated(true);
    curve.plotGeometry(view);
    curve.setSelected(true);
    curve.setColor(QColor(10, 200, 30));
    curve.setOutdated(false);
    curve.plotGeometry(view);
    curve.setSampledCurve(set, 0);
    curve.plotGeometry(view);
    EXPECT_EQ(std::size_t(1), curve.plotBuildCount());

    CurveNetPlotView panned = view;
    panned.left += 1.;
    panned.right += 1.;
    curve.plotGeometry(panned);
    EXPECT_EQ(std::size_t(2), curve.plotBuildCount());
    CurveNetPlotView zoomed = panned;
    zoomed.top = 2.;
    curve.plotGeometry(zoomed);
    EXPECT_EQ(std::size_t(3), curve.plotBuildCount());
    CurveNetPlotView sharper = zoomed;
    sharper.pixelRatio = 2.;
    curve.plotGeometry(sharper);
    EXPECT_EQ(std::size_t(4), curve.plotBuildCount());
    CurveNetPlotView resized = zoomed;
    resized.columns = 401;
    curve.plotGeometry(resized);
    EXPECT_EQ(std::size_t(5), curve.plotBuildCount());

    curve.setSampledCurve(set, 1);
    CurveNetPlotGeometry expected;
    buildCurveNetPlot(set->curve(1), resized, &expected);
    EXPECT_EQ(expected.lines, curve.plotGeometry(resized).lines);
    EXPECT_EQ(std::size_t(6), curve.plotBuildCount());

    // A newer set may hold other samples under the same name and index.
    curve.setSampledCurve(makeSet({ describe("a", unevenSamples(5000)), describe("b", { 0., 1. }) }), 1);
    curve.plotGeometry(resized);
    EXPECT_EQ(std::size_t(7), curve.plotBuildCount());
}

TEST_F(CurveNetEditorContextTest, OutdatedRowsAreDimmedWithoutBuildingTheirPlotsAgain)
{
    makeContext();
    publish(makeNamedSet({ "a", "b" }));
    std::vector<CurveGuiPtr> shown;
    ASSERT_TRUE(CurveNetEditorContext::recursiveSelect(curvesItem(), &shown));
    _curveWidget->showCurvesAndHideOthers(shown);
    ASSERT_EQ(std::size_t(2), shown.size());
    std::vector<CurveNetCurveGuiPtr> curves;
    for (const CurveGuiPtr& curve : shown) {
        curves.push_back(std::dynamic_pointer_cast<CurveNetCurveGui>(curve));
        ASSERT_TRUE(bool(curves.back()));
    }
    const CurveNetPlotView view = makeView(0., 100., -2., 2., 400, 200);
    for (const CurveNetCurveGuiPtr& curve : curves) {
        curve->plotGeometry(view);
    }

    publish(CurveNetSampleSetConstPtr(), true);
    ASSERT_TRUE(pumpUntil([&]() { return curves.front()->isOutdated(); }));
    for (const CurveNetCurveGuiPtr& curve : curves) {
        EXPECT_TRUE(curve->isOutdated());
        curve->plotGeometry(view);
        EXPECT_EQ(std::size_t(1), curve->plotBuildCount());
    }
}

TEST_F(CurveNetEditorContextTest, ProgressTextChangesAtMostTenTimesASecond)
{
    makeContext();
    const CurveNetSampleSetConstPtr set = makeNamedSet({ "a" });
    publish(set);
    const auto publishProgress = [&](double progress) {
        CurveNetCookScheduler::Published published;
        published.set = set;
        published.cooking = true;
        published.progress = progress;
        _curves->show(published);
    };
    publishProgress(0.);
    ASSERT_TRUE(pumpUntil([&]() { return curvesItem()->text(0).contains(QLatin1String("0%")); }));

    publishProgress(0.1);
    EXPECT_TRUE(curvesItem()->text(0).contains(QLatin1String("10%")));
    const std::chrono::steady_clock::time_point shown = std::chrono::steady_clock::now();
    QStringList texts;
    for (int i = 2; i <= 9; ++i) {
        publishProgress(i / 10.);
        texts << curvesItem()->text(0);
    }
    const bool tooSoon = std::chrono::steady_clock::now() - shown < std::chrono::milliseconds(100);
    if (tooSoon) {
        for (const QString& text : texts) {
            EXPECT_TRUE(text.contains(QLatin1String("10%"))) << text.toStdString();
        }
    }
    EXPECT_TRUE(pumpUntil([&]() { return curvesItem()->text(0).contains(QLatin1String("90%")); }));
    EXPECT_GE(std::chrono::steady_clock::now() - shown, std::chrono::milliseconds(90));

    publish(set);
    EXPECT_FALSE(curvesItem()->text(0).contains(QLatin1String("%")));
}

TEST_F(CurveNetEditorContextTest, TheViewAsksForRealValuesPastTheProjectRange)
{
    const double fps = 24.;
    KnobInt* const range = dynamic_cast<KnobInt*>(_app->getProject()->getKnobByName("frameRange").get());
    KnobDouble* const frameRate = dynamic_cast<KnobDouble*>(_app->getProject()->getKnobByName("frameRate").get());
    ASSERT_TRUE(range != nullptr);
    ASSERT_TRUE(frameRate != nullptr);
    range->setValue(1, ViewSpec::all(), 0);
    range->setValue(100, ViewSpec::all(), 1);
    frameRate->setValue(fps);
    const NodePtr container = create(PLUGINID_NATRON_CURVENETWORK, _app->getProject());
    ASSERT_TRUE(bool(container));
    const NodePtr wave = create(PLUGINID_CURVE_WAVE, std::dynamic_pointer_cast<NodeCollection>(container->getEffectInstance()));
    ASSERT_TRUE(bool(wave));
    CurveNetCookScheduler* const scheduler = _app->getCurveNetCookScheduler();
    ASSERT_TRUE(scheduler != nullptr);
    const auto waveAt = [&](double frame) { return std::sin(2. * std::acos(-1.) * frame / fps); };

    makeContext(wave);
    ASSERT_TRUE(pumpUntil([&]() { return curvesItem()->childCount() == 1; }));
    const CurveNetCurveGuiPtr curve = select(curvesItem()->child(0));
    ASSERT_TRUE(bool(curve));
    EXPECT_TRUE(curve->getSampledCurve().isUnbounded());

    _curves->setViewFrames(400., 500.);
    EXPECT_EQ(CurveNetDemand::frames(256., 512.), _curves->viewDemand());
    ASSERT_TRUE(pumpUntil([&]() { return curve->getSampledCurve().endFrame() >= 500. && !scheduler->published(wave).cooking; }));
    for (double frame = 400.; frame <= 500.; frame += 7.) {
        EXPECT_NEAR(waveAt(frame), curve->evaluate(false, frame), 1e-9) << frame;
    }
    EXPECT_NEAR(waveAt(13.), curve->evaluate(false, 13.), 1e-9);

    // Panning and zooming within the frames cooked asks for nothing and cooks nothing.
    const CurveNetSampleSetConstPtr cooked = curve->sampleSet();
    _curves->setViewFrames(410., 505.);
    _curves->setViewFrames(450., 460.);
    _curves->setViewFrames(20., 300.);
    EXPECT_EQ(CurveNetDemand::frames(256., 512.), _curves->viewDemand());
    EXPECT_FALSE(scheduler->published(wave).cooking);
    QCoreApplication::processEvents();
    EXPECT_FALSE(scheduler->published(wave).cooking);
    EXPECT_EQ(cooked, curve->sampleSet());

    _curves->setViewFrames(1000., 1100.);
    EXPECT_EQ(CurveNetDemand::frames(768., 1280.), _curves->viewDemand());
    ASSERT_TRUE(pumpUntil([&]() { return curve->getSampledCurve().endFrame() >= 1100. && !scheduler->published(wave).cooking; }));
    EXPECT_NEAR(waveAt(1050.), curve->evaluate(false, 1050.), 1e-9);
}

TEST_F(CurveNetEditorContextTest, AProjectRangeChangeAsksAgainForTheViewsFrames)
{
    KnobInt* const range = dynamic_cast<KnobInt*>(_app->getProject()->getKnobByName("frameRange").get());
    ASSERT_TRUE(range != nullptr);
    range->setValue(1, ViewSpec::all(), 0);
    range->setValue(1000, ViewSpec::all(), 1);
    const NodePtr container = create(PLUGINID_NATRON_CURVENETWORK, _app->getProject());
    ASSERT_TRUE(bool(container));
    const NodePtr wave = create(PLUGINID_CURVE_WAVE, std::dynamic_pointer_cast<NodeCollection>(container->getEffectInstance()));
    ASSERT_TRUE(bool(wave));

    makeContext(wave);
    ASSERT_TRUE(pumpUntil([&]() { return curvesItem()->childCount() == 1; }));
    _curves->setViewFrames(400., 500.);
    EXPECT_TRUE(_curves->viewDemand().isEmpty());

    // The view is now past the project range, with no edit of the view to say so.
    range->setValue(100, ViewSpec::all(), 1);
    EXPECT_EQ(CurveNetDemand::frames(256., 512.), _curves->viewDemand());
}

TEST_F(CurveNetEditorContextTest, AWideViewCooksAboutOneSamplePerPixel)
{
    const double fps = 24.;
    const int columns = 1000;
    KnobInt* const range = dynamic_cast<KnobInt*>(_app->getProject()->getKnobByName("frameRange").get());
    KnobDouble* const frameRate = dynamic_cast<KnobDouble*>(_app->getProject()->getKnobByName("frameRate").get());
    ASSERT_TRUE(range != nullptr);
    ASSERT_TRUE(frameRate != nullptr);
    range->setValue(1, ViewSpec::all(), 0);
    range->setValue(100, ViewSpec::all(), 1);
    frameRate->setValue(fps);
    const NodePtr container = create(PLUGINID_NATRON_CURVENETWORK, _app->getProject());
    ASSERT_TRUE(bool(container));
    const NodePtr wave = create(PLUGINID_CURVE_WAVE, std::dynamic_pointer_cast<NodeCollection>(container->getEffectInstance()));
    ASSERT_TRUE(bool(wave));
    CurveNetCookScheduler* const scheduler = _app->getCurveNetCookScheduler();
    ASSERT_TRUE(scheduler != nullptr);
    const auto waveAt = [&](double frame) { return std::sin(2. * std::acos(-1.) * frame / fps); };

    makeContext(wave);
    ASSERT_TRUE(pumpUntil([&]() { return curvesItem()->childCount() == 1; }));
    const CurveNetCurveGuiPtr curve = select(curvesItem()->child(0));
    ASSERT_TRUE(bool(curve));

    _curves->setViewFrames(1e6, 1.1e7, columns);
    EXPECT_EQ(16384., _curves->viewDemand().step);
    ASSERT_TRUE(pumpUntil([&]() {
        const CurveNetSampleSet::SampledCurve* strided = curve->stridedCurve();

        return strided && (strided->sampleStride() > 1.) && (strided->endFrame() >= 1.1e7);
    }));
    const CurveNetSampleSet::SampledCurve* const wide = curve->stridedCurve();
    EXPECT_LE(wide->startFrame(), 1e6);
    EXPECT_LE(wide->sampleCount(), std::size_t(4 * columns));
    EXPECT_EQ(16384., wide->sampleStride());
    for (std::size_t i = 0; i < wide->sampleCount(); ++i) {
        const double frame = wide->frameAtIndex(static_cast<double>(i));
        EXPECT_EQ(frame, std::round(frame)) << i;
        EXPECT_NEAR(waveAt(frame), wide->samples()[i], 1e-6) << frame;
        if (frame > 1000.) {
            EXPECT_NEAR(waveAt(frame), curve->evaluate(false, frame), 1e-6) << frame;
        }
    }
    // The project range is still cooked at every frame, and the view's frames apart from it.
    EXPECT_LT(curve->getSampledCurve().endFrame(), 1000.);
    EXPECT_NEAR(waveAt(13.), curve->evaluate(false, 13.), 1e-9);

    // Zoomed in to where single frames show, every frame is cooked again.
    _curves->setViewFrames(5e6, 5e6 + 500., columns);
    EXPECT_EQ(1., _curves->viewDemand().step);
    ASSERT_TRUE(pumpUntil([&]() {
        const CurveNetSampleSet::SampledCurve* strided = curve->stridedCurve();

        return strided && (strided->sampleStride() == 1.) && (strided->startFrame() <= 5e6) && (strided->endFrame() >= 5e6 + 500.) && !scheduler->published(wave).cooking;
    }));
    const CurveNetSampleSet::SampledCurve* const close = curve->stridedCurve();
    EXPECT_LE(close->sampleCount(), std::size_t(4 * 500 + 1));
    for (double frame = 5e6; frame <= 5e6 + 500.; frame += 1.) {
        EXPECT_NEAR(waveAt(frame), curve->evaluate(false, frame), 1e-6) << frame;
    }
    EXPECT_LT(curve->getSampledCurve().endFrame(), 1000.);
}
