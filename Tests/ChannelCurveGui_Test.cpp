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
#include "Engine/Nodes/Network/Channel/ChannelCookScheduler.h"
#include "Engine/Nodes/Network/Channel/ChannelNetwork.h"
#include "Engine/Nodes/Network/Channel/ChannelNode.h"
#include "Engine/Nodes/Network/Channel/ChannelSampleSet.h"
#include "Engine/Nodes/Network/Channel/ChannelWave.h"
#include "Engine/Project.h"
#include "Engine/RectD.h"
#include "Engine/TimeLine.h"

#include "Gui/ChannelCurveEditorContext.h"
#include "Gui/ChannelCurveGui.h"
#include "Gui/CurveWidget.h"

NATRON_NAMESPACE_USING

namespace {

const ChannelInterpolation kInterpolations[] = { ChannelInterpolation::Hold, ChannelInterpolation::Linear, ChannelInterpolation::Cubic };
const ChannelExtend kExtends[] = { ChannelExtend::Hold, ChannelExtend::DefaultValue, ChannelExtend::Cycle, ChannelExtend::Mirror, ChannelExtend::Slope };

ChannelDescription
describe(const std::string& name,
         std::vector<double> samples)
{
    ChannelDescription description;

    description.name = name;
    description.samples = std::move(samples);

    return description;
}

ChannelSampleSetConstPtr
makeSet(std::vector<ChannelDescription> descriptions)
{
    std::shared_ptr<ChannelSampleSet> set = std::make_shared<ChannelSampleSet>();

    for (ChannelDescription& description : descriptions) {
        std::string error;
        EXPECT_TRUE(set->addChannel(std::move(description), &error)) << error;
    }

    return set;
}

ChannelSampleSetConstPtr
makeNamedSet(const std::vector<std::string>& names,
             double value = 1.)
{
    std::vector<ChannelDescription> descriptions;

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

ChannelPlotView
makeView(double left,
         double right,
         double bottom,
         double top,
         int columns,
         int rows)
{
    ChannelPlotView view;

    view.left = left;
    view.right = right;
    view.bottom = bottom;
    view.top = top;
    view.columns = columns;
    view.rows = rows;

    return view;
}

double
rowOf(const ChannelPlotView& view,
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
segmentsOf(const ChannelPlotBands& bands)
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
allSegments(const ChannelPlotGeometry& geometry)
{
    std::vector<float> all = geometry.lines;

    all.insert(all.end(), geometry.extendLines.begin(), geometry.extendLines.end());
    for (const ChannelPlotBands* bands : { &geometry.bands, &geometry.extendBands }) {
        const std::vector<float> segments = segmentsOf(*bands);
        all.insert(all.end(), segments.begin(), segments.end());
    }

    return all;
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

TEST(ChannelPlot, DrawsWhatTheChannelEvaluatesTo)
{
    // Ten pixels per frame, so that no pixel centre is on a sample.
    const ChannelPlotView view = makeView(-30., 40., -2., 2., 700, 400);

    for (ChannelInterpolation interpolation : kInterpolations) {
        for (ChannelExtend extend : kExtends) {
            ChannelDescription description = describe("c", unevenSamples(9));
            description.interpolation = interpolation;
            description.extendLeft = extend;
            description.extendRight = extend;
            description.defaultValue = 0.33;
            const ChannelSampleSetConstPtr set = makeSet({ description });
            const ChannelSampleSet::Channel& channel = set->channel(0);
            ChannelPlotGeometry geometry;
            buildChannelPlot(channel, view, &geometry);

            for (int c = 0; c < view.columns; ++c) {
                const double x = c + 0.5;
                const double frame = view.left + x * (view.right - view.left) / view.columns;
                const double expected = rowOf(view, channel.sample(frame));
                if ((expected < 0.) || (expected > view.rows)) {
                    continue;
                }
                const bool inside = (frame > channel.startFrame()) && (frame < channel.endFrame());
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

TEST(ChannelPlot, ColumnsSpanTheSamplesInThem)
{
    // About ten samples per column, over the channel and more than a period on each side.
    const ChannelPlotView view = makeView(-1499., 2500., -1., 1., 400, 200);
    const double indicesPerColumn = 3999. / 400.;

    for (ChannelInterpolation interpolation : kInterpolations) {
        for (ChannelExtend extend : { ChannelExtend::Cycle, ChannelExtend::Mirror }) {
            ChannelDescription description = describe("c", unevenSamples(1000));
            description.interpolation = interpolation;
            description.extendLeft = extend;
            description.extendRight = extend;
            const ChannelSampleSetConstPtr set = makeSet({ description });
            const ChannelSampleSet::Channel& channel = set->channel(0);
            ChannelPlotGeometry geometry;
            buildChannelPlot(channel, view, &geometry);
            const std::vector<float> all = allSegments(geometry);

            for (int c = 0; c < view.columns; ++c) {
                const double from = channel.indexAtFrame(view.left) + c * indicesPerColumn;
                double sampleLow = std::numeric_limits<double>::infinity();
                double sampleHigh = -sampleLow;
                double nearLow = sampleLow;
                double nearHigh = sampleHigh;
                for (double k = std::ceil(from) - 2.; k <= from + indicesPerColumn + 2.; k += 1.) {
                    const double value = channel.sampleAtIndex(k);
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

TEST(ChannelPlot, OneSampleSpikeShowsZoomedOut)
{
    std::vector<double> samples(1000000, 0.);
    samples[654321] = 1.;
    const ChannelSampleSetConstPtr set = makeSet({ describe("c", samples) });
    const ChannelPlotView view = makeView(-1000., 1002000., -0.5, 1.5, 800, 400);
    ChannelPlotGeometry geometry;

    buildChannelPlot(set->channel(0), view, &geometry);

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

TEST(ChannelPlot, StrokesSpanEachBandPositionShowFlatStretchesAndSplitByLength)
{
    std::vector<double> samples(1000000, 0.);
    samples[654321] = 1.;
    const ChannelSampleSetConstPtr set = makeSet({ describe("c", samples) });
    ChannelPlotView view = makeView(-1000., 1002000., -0.5, 1.5, 800, 400);
    view.pixelRatio = 2.;
    ChannelPlotGeometry geometry;

    buildChannelPlot(set->channel(0), view, &geometry);

    const float solidLength = static_cast<float>(kChannelPlotSolidStrokePixels * view.pixelRatio);
    for (const ChannelPlotBands* bands : { &geometry.bands, &geometry.extendBands }) {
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

TEST(ChannelPlot, DimmedColourIsOpaqueAndNearerTheBackground)
{
    const QColor color(200, 100, 0);
    const QColor background(0, 0, 100);
    const QColor dimmed = ChannelCurveGui::dimmedColor(color, background);

    EXPECT_DOUBLE_EQ(1., dimmed.alphaF());
    EXPECT_NEAR(0.4 * color.redF() + 0.6 * background.redF(), dimmed.redF(), 1. / 255.);
    EXPECT_NEAR(0.4 * color.greenF() + 0.6 * background.greenF(), dimmed.greenF(), 1. / 255.);
    EXPECT_NEAR(0.4 * color.blueF() + 0.6 * background.blueF(), dimmed.blueF(), 1. / 255.);
}

TEST(ChannelPlot, BandsRunLeftToRightWithTheLowEdgeUnderTheHighOne)
{
    const ChannelPlotView view = makeView(-1499., 2500., -1., 1., 400, 200);

    for (ChannelExtend extend : kExtends) {
        ChannelDescription description = describe("c", unevenSamples(1000));
        description.extendLeft = extend;
        description.extendRight = extend;
        const ChannelSampleSetConstPtr set = makeSet({ description });
        ChannelPlotGeometry geometry;
        buildChannelPlot(set->channel(0), view, &geometry);

        ASSERT_EQ(std::size_t(1), geometry.bands.starts.size()) << "extend " << (int)extend;
        for (const ChannelPlotBands* bands : { &geometry.bands, &geometry.extendBands }) {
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

TEST(ChannelPlot, SegmentCrossingTheViewKeepsItsSlope)
{
    const ChannelSampleSetConstPtr set = makeSet({ describe("c", { -1e9, 1e9 }) });
    const ChannelPlotView view = makeView(1., 2., -1., 1., 400, 200);
    ChannelPlotGeometry geometry;

    buildChannelPlot(set->channel(0), view, &geometry);

    ASSERT_EQ(std::size_t(4), geometry.lines.size());
    EXPECT_NEAR(200., geometry.lines[0], 1e-3);
    EXPECT_LE(geometry.lines[1], 0.);
    EXPECT_NEAR(200., geometry.lines[2], 1e-3);
    EXPECT_GE(geometry.lines[3], 200.);
}

TEST(ChannelPlot, DotsShowOnlyWhenSamplesAreApart)
{
    const ChannelSampleSetConstPtr set = makeSet({ describe("c", unevenSamples(101)), describe("single", { 0.5 }), describe("empty", {}) });
    ChannelPlotGeometry geometry;

    buildChannelPlot(set->channel(0), makeView(0., 20., -2., 2., 400, 200), &geometry);
    EXPECT_EQ(std::size_t(2 * 20), geometry.points.size());

    buildChannelPlot(set->channel(0), makeView(0., 100., -2., 2., 400, 200), &geometry);
    EXPECT_TRUE(geometry.points.empty());

    buildChannelPlot(set->channel(1), makeView(-1000., 1000., -2., 2., 400, 200), &geometry);
    EXPECT_EQ(std::size_t(2), geometry.points.size());
    EXPECT_FALSE(geometry.extendLines.empty());

    buildChannelPlot(set->channel(2), makeView(-1000., 1000., -2., 2., 400, 200), &geometry);
    EXPECT_TRUE(geometry.points.empty());
    EXPECT_TRUE(geometry.lines.empty());
    EXPECT_EQ(std::size_t(4), geometry.extendLines.size());
}

namespace {

class ChannelCurveEditorContextTest
    : public ::testing::Test {
protected:
    ChannelCurveEditorContextTest()
        : _parent()
        , _curveWidget(new CurveWidget(nullptr, nullptr, TimeLinePtr(), &_parent))
        , _tree(new QTreeWidget(&_parent))
        , _nodeItem(new QTreeWidgetItem(_tree))
        , _channels()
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
        _channels.reset();
        if (_app) {
            _app->getProject()->reset(false, true);
        }
    }

    void makeContext(const NodePtr& node = NodePtr(),
                     bool editorShown = true)
    {
        _channels = std::make_unique<ChannelCurveEditorContext>(_curveWidget, _tree, NodeGuiPtr(), node, editorShown);
        _channels->attach(_nodeItem);
    }

    void publish(const ChannelSampleSetConstPtr& set,
                 bool cooking = false,
                 const std::string& error = std::string())
    {
        ChannelCookScheduler::Published published;

        published.set = set;
        published.cooking = cooking;
        published.error = error;
        _channels->show(published);
    }

    QTreeWidgetItem* channelsItem() const
    {
        return _nodeItem->child(0);
    }

    QStringList rowNames() const
    {
        QStringList names;

        for (int i = 0; i < channelsItem()->childCount(); ++i) {
            names << channelsItem()->child(i)->text(0);
        }

        return names;
    }

    // Selects a row as a click does, and returns its curve.
    ChannelCurveGuiPtr select(QTreeWidgetItem* item)
    {
        std::vector<CurveGuiPtr> curves;

        EXPECT_TRUE(ChannelCurveEditorContext::recursiveSelect(item, &curves));
        _curveWidget->showCurvesAndHideOthers(curves);

        return curves.empty() ? ChannelCurveGuiPtr() : std::dynamic_pointer_cast<ChannelCurveGui>(curves.front());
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
    std::unique_ptr<ChannelCurveEditorContext> _channels;
};

} // namespace

TEST_F(ChannelCurveEditorContextTest, RowsKeepTheirStateWhenNamesChange)
{
    makeContext();
    publish(makeNamedSet({ "a", "b", "c" }));
    ASSERT_EQ(namesOf({ "a", "b", "c" }), rowNames());

    QTreeWidgetItem* const row = channelsItem()->child(1);
    const ChannelCurveGuiPtr curve = select(row);
    ASSERT_TRUE(bool(curve));
    const QColor color = curve->getColor();
    EXPECT_TRUE(curve->isVisible());

    publish(makeNamedSet({ "x", "c", "b", "d" }, 5.));
    EXPECT_EQ(namesOf({ "x", "c", "b", "d" }), rowNames());
    EXPECT_EQ(row, channelsItem()->child(2));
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
    EXPECT_EQ(row, channelsItem()->child(2));
    EXPECT_TRUE(row->isSelected());
    EXPECT_TRUE(curve->isVisible());

    publish(makeNamedSet({ "d" }));
    EXPECT_EQ(namesOf({ "d" }), rowNames());
    EXPECT_TRUE(_tree->selectedItems().isEmpty());
}

TEST_F(ChannelCurveEditorContextTest, NewChannelsShowUnderASelectedGroup)
{
    makeContext();
    publish(makeNamedSet({ "a" }));
    select(channelsItem());

    publish(makeNamedSet({ "a", "b" }));

    std::vector<CurveGuiPtr> curves;
    EXPECT_TRUE(channelsItem()->child(1)->isSelected());
    ChannelCurveEditorContext::recursiveSelect(channelsItem(), &curves);
    ASSERT_EQ(std::size_t(2), curves.size());
    EXPECT_TRUE(curves[0]->isVisible());
    EXPECT_TRUE(curves[1]->isVisible());
}

TEST_F(ChannelCurveEditorContextTest, LastGoodChannelsStayDimmedAndTheRowSaysWhy)
{
    makeContext();
    const ChannelSampleSetConstPtr good = makeNamedSet({ "a" }, 3.);
    publish(good);
    const ChannelCurveGuiPtr curve = select(channelsItem()->child(0));
    ASSERT_TRUE(bool(curve));
    const QString idle = channelsItem()->text(0);
    EXPECT_FALSE(curve->isOutdated());

    publish(ChannelSampleSetConstPtr(), true);
    EXPECT_EQ(3., curve->evaluate(false, 2.));
    EXPECT_TRUE(pumpUntil([&]() { return curve->isOutdated(); }));
    EXPECT_NE(idle, channelsItem()->text(0));

    publish(good, false, "the period is wrong");
    EXPECT_EQ(namesOf({ "a" }), rowNames());
    EXPECT_TRUE(curve->isVisible());
    EXPECT_TRUE(curve->isOutdated());
    EXPECT_TRUE(channelsItem()->text(0).contains(QLatin1String("the period is wrong")));
    EXPECT_TRUE(channelsItem()->toolTip(0).contains(QLatin1String("the period is wrong")));

    publish(makeNamedSet({ "a" }, 4.));
    EXPECT_FALSE(curve->isOutdated());
    EXPECT_EQ(idle, channelsItem()->text(0));
    EXPECT_EQ(4., curve->evaluate(false, 2.));
}

TEST_F(ChannelCurveEditorContextTest, RowsMoveToANewNodeRowAsTheyWere)
{
    makeContext();
    publish(makeNamedSet({ "a", "b" }));
    QTreeWidgetItem* const row = channelsItem()->child(1);
    const ChannelCurveGuiPtr curve = select(row);
    ASSERT_TRUE(bool(curve));

    _channels->detach();
    delete _nodeItem;
    _curveWidget->showCurvesAndHideOthers(std::vector<CurveGuiPtr>());
    _nodeItem = new QTreeWidgetItem(_tree);
    _channels->attach(_nodeItem);

    EXPECT_EQ(namesOf({ "a", "b" }), rowNames());
    EXPECT_EQ(row, channelsItem()->child(1));
    EXPECT_TRUE(row->isSelected());
    EXPECT_FALSE(channelsItem()->isSelected());
    EXPECT_TRUE(curve->isVisible());
}

TEST_F(ChannelCurveEditorContextTest, SubscribesOnlyWhileShown)
{
    const NodePtr container = create(PLUGINID_NATRON_CHANNELNETWORK, _app->getProject());
    ASSERT_TRUE(bool(container));
    const NodePtr wave = create(PLUGINID_CHANNEL_WAVE, std::dynamic_pointer_cast<NodeCollection>(container->getEffectInstance()));
    ASSERT_TRUE(bool(wave));

    makeContext(wave, false);
    EXPECT_FALSE(_channels->isSubscribed());
    EXPECT_EQ(0, channelsItem()->childCount());

    _channels->setEditorShown(true);
    EXPECT_TRUE(_channels->isSubscribed());
    ASSERT_TRUE(pumpUntil([&]() { return channelsItem()->childCount() == 1; }));
    EXPECT_EQ(namesOf({ "wave" }), rowNames());
    const ChannelCurveGuiPtr curve = select(channelsItem()->child(0));
    ASSERT_TRUE(bool(curve));

    KnobDoublePtr amplitude = std::dynamic_pointer_cast<KnobDouble>(wave->getKnobByName(kChannelWaveParamAmplitude));
    ASSERT_TRUE(bool(amplitude));
    const double before = curve->evaluate(false, 5.);
    amplitude->setValue(3.);
    EXPECT_TRUE(pumpUntil([&]() { return std::abs(curve->evaluate(false, 5.) - 3. * before) < 1e-9; }));

    _channels->setVisible(false);
    EXPECT_FALSE(_channels->isSubscribed());
    EXPECT_FALSE(curve->isVisible());
    EXPECT_TRUE(_nodeItem->isHidden());

    _channels->setVisible(true);
    EXPECT_TRUE(_channels->isSubscribed());
    EXPECT_TRUE(curve->isVisible());

    _channels->setEditorShown(false);
    EXPECT_FALSE(_channels->isSubscribed());
    EXPECT_EQ(namesOf({ "wave" }), rowNames());
}

TEST_F(ChannelCurveEditorContextTest, ANetworkShowsItsOutput)
{
    const NodePtr container = create(PLUGINID_NATRON_CHANNELNETWORK, _app->getProject());
    ASSERT_TRUE(bool(container));
    ChannelNetwork* const network = dynamic_cast<ChannelNetwork*>(container->getEffectInstance().get());
    ASSERT_TRUE(network != nullptr);
    const NodePtr wave = create(PLUGINID_CHANNEL_WAVE, std::dynamic_pointer_cast<NodeCollection>(container->getEffectInstance()));
    const NodePtr output = network->getResultNode();
    ASSERT_TRUE(wave && output);

    makeContext(container);
    EXPECT_TRUE(_channels->isSubscribed());
    ChannelNode* const outputEffect = dynamic_cast<ChannelNode*>(output->getEffectInstance().get());
    ASSERT_TRUE(outputEffect != nullptr);
    ASSERT_TRUE(outputEffect->connectPort(0, wave, std::string()));
    EXPECT_TRUE(pumpUntil([&]() { return channelsItem()->childCount() == 1; }));
    EXPECT_EQ(namesOf({ "wave" }), rowNames());

    output->deactivate();
    EXPECT_TRUE(pumpUntil([&]() { return channelsItem()->childCount() == 0; }));
    EXPECT_FALSE(_channels->isSubscribed());

    output->activate();
    EXPECT_TRUE(pumpUntil([&]() { return channelsItem()->childCount() == 1; }));
    EXPECT_TRUE(_channels->isSubscribed());

    // The rows outlive the project's nodes without reading them.
    _app->getProject()->reset(false, true);
    QCoreApplication::processEvents();
    _channels->setEditorShown(false);
    EXPECT_FALSE(_channels->isSubscribed());
}

TEST_F(ChannelCurveEditorContextTest, PlotIsBuiltAgainOnlyWhenTheChannelOrTheViewChanges)
{
    const ChannelSampleSetConstPtr set = makeSet({ describe("a", unevenSamples(5000)), describe("b", unevenSamples(300)) });
    ChannelCurveGui curve(_curveWidget, set, 0);
    const ChannelPlotView view = makeView(0., 5000., -1., 1., 400, 200);

    curve.plotGeometry(view);
    EXPECT_EQ(std::size_t(1), curve.plotBuildCount());
    curve.plotGeometry(view);
    curve.setOutdated(true);
    curve.plotGeometry(view);
    curve.setSelected(true);
    curve.setColor(QColor(10, 200, 30));
    curve.setOutdated(false);
    curve.plotGeometry(view);
    curve.setChannel(set, 0);
    curve.plotGeometry(view);
    EXPECT_EQ(std::size_t(1), curve.plotBuildCount());

    ChannelPlotView panned = view;
    panned.left += 1.;
    panned.right += 1.;
    curve.plotGeometry(panned);
    EXPECT_EQ(std::size_t(2), curve.plotBuildCount());
    ChannelPlotView zoomed = panned;
    zoomed.top = 2.;
    curve.plotGeometry(zoomed);
    EXPECT_EQ(std::size_t(3), curve.plotBuildCount());
    ChannelPlotView sharper = zoomed;
    sharper.pixelRatio = 2.;
    curve.plotGeometry(sharper);
    EXPECT_EQ(std::size_t(4), curve.plotBuildCount());
    ChannelPlotView resized = zoomed;
    resized.columns = 401;
    curve.plotGeometry(resized);
    EXPECT_EQ(std::size_t(5), curve.plotBuildCount());

    curve.setChannel(set, 1);
    ChannelPlotGeometry expected;
    buildChannelPlot(set->channel(1), resized, &expected);
    EXPECT_EQ(expected.lines, curve.plotGeometry(resized).lines);
    EXPECT_EQ(std::size_t(6), curve.plotBuildCount());

    // A newer set may hold other samples under the same name and index.
    curve.setChannel(makeSet({ describe("a", unevenSamples(5000)), describe("b", { 0., 1. }) }), 1);
    curve.plotGeometry(resized);
    EXPECT_EQ(std::size_t(7), curve.plotBuildCount());
}

TEST_F(ChannelCurveEditorContextTest, OutdatedRowsAreDimmedWithoutBuildingTheirPlotsAgain)
{
    makeContext();
    publish(makeNamedSet({ "a", "b" }));
    std::vector<CurveGuiPtr> shown;
    ASSERT_TRUE(ChannelCurveEditorContext::recursiveSelect(channelsItem(), &shown));
    _curveWidget->showCurvesAndHideOthers(shown);
    ASSERT_EQ(std::size_t(2), shown.size());
    std::vector<ChannelCurveGuiPtr> curves;
    for (const CurveGuiPtr& curve : shown) {
        curves.push_back(std::dynamic_pointer_cast<ChannelCurveGui>(curve));
        ASSERT_TRUE(bool(curves.back()));
    }
    const ChannelPlotView view = makeView(0., 100., -2., 2., 400, 200);
    for (const ChannelCurveGuiPtr& curve : curves) {
        curve->plotGeometry(view);
    }

    publish(ChannelSampleSetConstPtr(), true);
    ASSERT_TRUE(pumpUntil([&]() { return curves.front()->isOutdated(); }));
    for (const ChannelCurveGuiPtr& curve : curves) {
        EXPECT_TRUE(curve->isOutdated());
        curve->plotGeometry(view);
        EXPECT_EQ(std::size_t(1), curve->plotBuildCount());
    }
}

TEST_F(ChannelCurveEditorContextTest, ProgressTextChangesAtMostTenTimesASecond)
{
    makeContext();
    const ChannelSampleSetConstPtr set = makeNamedSet({ "a" });
    publish(set);
    const auto publishProgress = [&](double progress) {
        ChannelCookScheduler::Published published;
        published.set = set;
        published.cooking = true;
        published.progress = progress;
        _channels->show(published);
    };
    publishProgress(0.);
    ASSERT_TRUE(pumpUntil([&]() { return channelsItem()->text(0).contains(QLatin1String("0%")); }));

    publishProgress(0.1);
    EXPECT_TRUE(channelsItem()->text(0).contains(QLatin1String("10%")));
    const std::chrono::steady_clock::time_point shown = std::chrono::steady_clock::now();
    QStringList texts;
    for (int i = 2; i <= 9; ++i) {
        publishProgress(i / 10.);
        texts << channelsItem()->text(0);
    }
    const bool tooSoon = std::chrono::steady_clock::now() - shown < std::chrono::milliseconds(100);
    if (tooSoon) {
        for (const QString& text : texts) {
            EXPECT_TRUE(text.contains(QLatin1String("10%"))) << text.toStdString();
        }
    }
    EXPECT_TRUE(pumpUntil([&]() { return channelsItem()->text(0).contains(QLatin1String("90%")); }));
    EXPECT_GE(std::chrono::steady_clock::now() - shown, std::chrono::milliseconds(90));

    publish(set);
    EXPECT_FALSE(channelsItem()->text(0).contains(QLatin1String("%")));
}
