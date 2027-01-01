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

#include "CurveNetCurveGui.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <string>

#include "Global/GLIncludes.h" // before the Qt headers that include OpenGL

#include <QColor>
#include <QOpenGLContext>
#include <QPointF>
#include <QString>

#include "Engine/RectD.h"

#include "Gui/CurveWidget.h"
#include "Gui/GuiMacros.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

typedef CurveNetSampleSet::SampledCurve SampledCurve;

// Lines are cut this far outside the view, so that their ends and joins never show.
const double kPlotMargin = 8.;

// Below this many pixels between samples their dots would run into the curve.
const double kMinSamplePixels = 8.;

const double kCubicStepPixels = 2.;

const double kExtendAlpha = 0.5;
// How much of its colour a plot being cooked again keeps: enough to stay readable, while still
// telling it apart from a current one.
const double kOutdatedAlpha = 0.75;

// In widget pixels.
const double kLineWidth = 1.5;

// Names spread over less than this overlap and hide the plots.
const double kMinNamePixels = 40.;

// Pixel positions are cut here, where differences and products of them still fit in a double.
const double kMaxPixel = 1e150;

// Beyond this a double no longer tells a sample index from the next.
const double kMaxExactIndex = 4503599627370496.;

class PlotBuilder {
public:
    PlotBuilder(const SampledCurve& sampled,
                const CurveNetPlotView& view,
                CurveNetPlotGeometry* geometry)
        : _sampled(sampled)
        , _samples(sampled.samples())
        , _view(view)
        , _geometry(geometry)
        , _last(_samples.empty() ? 0. : static_cast<double>(_samples.size() - 1))
        , _indicesPerColumn(0.)
        , _columnMode(false)
        , _fromFrame(-std::numeric_limits<double>::infinity())
        , _toFrame(std::numeric_limits<double>::infinity())
    {
    }

    /// Builds only the frames from fromFrame to toFrame of the view.
    void clip(double fromFrame,
              double toFrame)
    {
        _fromFrame = fromFrame;
        _toFrame = toFrame;
    }

    void build()
    {
        if ((_view.columns <= 0) || (_view.rows <= 0) || !(_view.right > _view.left) || !(_view.top > _view.bottom)) {
            return;
        }
        double first = indexAtColumn(-kPlotMargin);
        double end = indexAtColumn(_view.columns + kPlotMargin);
        if (!std::isfinite(first) || !std::isfinite(end) || !(end > first)) {
            return;
        }
        if (_samples.empty()) {
            addSegment(extensionLines(), -kPlotMargin, row(_sampled.defaultValue()),
                       _view.columns + kPlotMargin, row(_sampled.defaultValue()));

            return;
        }
        // Of the whole view, so that a clipped part draws as it would unclipped.
        _indicesPerColumn = (end - first) / (_view.columns + 2. * kPlotMargin);
        _columnMode = (_indicesPerColumn > 1.) || (std::max(std::fabs(first), std::fabs(end)) > kMaxExactIndex);
        if (std::isfinite(_fromFrame)) {
            first = std::max(first, _sampled.indexAtFrame(_fromFrame));
        }
        if (std::isfinite(_toFrame)) {
            end = std::min(end, _sampled.indexAtFrame(_toFrame));
        }
        if (!(end >= first)) {
            return;
        }

        if (first < 0.) {
            addExtension(first, std::min(0., end), _sampled.extendLeft(), true);
        }
        if ((first <= _last) && (end >= 0.)) {
            const double from = std::max(first, 0.);
            const double to = std::min(end, _last);
            addCurve(_geometry->lines, _geometry->bands, from, to, Mapping::Domain, nullptr, (to == _last) ? &_samples.back() : nullptr);
            addPoints(from, to);
        }
        if (end > _last) {
            addExtension(std::max(first, _last), end, _sampled.extendRight(), false);
        }
    }

    /// The curve from one value at a frame to another with no samples between: held, or straight.
    void addJoin(double fromFrame,
                 double fromValue,
                 double toFrame,
                 double toValue) const
    {
        const double x0 = columnAtFrame(fromFrame);
        const double x1 = columnAtFrame(toFrame);
        if (_sampled.interpolation() == CurveNetInterpolation::Hold) {
            addSegment(_geometry->lines, x0, row(fromValue), x1, row(fromValue));
            if (fromValue != toValue) {
                addSegment(_geometry->lines, x1, row(fromValue), x1, row(toValue));
            }
        } else {
            addSegment(_geometry->lines, x0, row(fromValue), x1, row(toValue));
        }
    }

private:
    // How the indices of a stretch of curve fall on the samples.
    enum class Mapping {
        Domain,
        Cycle,
        Mirror,
    };

    // An unbounded curve has no ends of its own, so past its samples is no extension of it to tell
    // apart: the frames there are only not cooked yet.
    std::vector<float>& extensionLines() const
    {
        return _sampled.isUnbounded() ? _geometry->lines : _geometry->extendLines;
    }

    double indexAtColumn(double column) const
    {
        return _sampled.indexAtFrame(_view.left + column * (_view.right - _view.left) / _view.columns);
    }

    double column(double index) const
    {
        return columnAtFrame(_sampled.frameAtIndex(index));
    }

    double columnAtFrame(double frame) const
    {
        const double x = (frame - _view.left) * _view.columns / (_view.right - _view.left);

        return std::min(std::max(x, -kMaxPixel), kMaxPixel);
    }

    double row(double value) const
    {
        const double y = (value - _view.bottom) / (_view.top - _view.bottom) * _view.rows;

        return std::min(std::max(y, -kMaxPixel), kMaxPixel);
    }

    // Cutting at the top and bottom here, in doubles, keeps the slope of a segment that crosses the
    // view on its way between two far values.
    void addSegment(std::vector<float>& lines,
                    double x0,
                    double y0,
                    double x1,
                    double y1) const
    {
        const double low = -kPlotMargin;
        const double high = _view.rows + kPlotMargin;
        if (((y0 < low) && (y1 < low)) || ((y0 > high) && (y1 > high))) {
            return;
        }
        double t0 = 0.;
        double t1 = 1.;
        if (y0 != y1) {
            const double atLow = (low - y0) / (y1 - y0);
            const double atHigh = (high - y0) / (y1 - y0);
            t0 = std::max(t0, std::min(atLow, atHigh));
            t1 = std::min(t1, std::max(atLow, atHigh));
        }
        lines.push_back(static_cast<float>(x0 + (x1 - x0) * t0));
        lines.push_back(static_cast<float>(std::min(std::max(y0 + (y1 - y0) * t0, low), high)));
        lines.push_back(static_cast<float>(x0 + (x1 - x0) * t1));
        lines.push_back(static_cast<float>(std::min(std::max(y0 + (y1 - y0) * t1, low), high)));
    }

    void addJump(std::vector<float>& lines,
                 double index,
                 double from,
                 double to) const
    {
        if (from != to) {
            const double x = column(index);
            addSegment(lines, x, row(from), x, row(to));
        }
    }

    void addExtension(double from,
                      double to,
                      CurveNetExtend mode,
                      bool left)
    {
        std::vector<float>& lines = extensionLines();
        const double joinIndex = left ? 0. : _last;
        const double joinValue = left ? _samples.front() : _samples.back();
        const bool joinInView = left ? (to == joinIndex) : (from == joinIndex);

        if ((_samples.size() < 2) && (mode != CurveNetExtend::DefaultValue)) {
            mode = CurveNetExtend::Hold;
        }
        switch (mode) {
        case CurveNetExtend::Hold:
            addSegment(lines, column(from), row(joinValue), column(to), row(joinValue));
            break;
        case CurveNetExtend::DefaultValue:
            addSegment(lines, column(from), row(_sampled.defaultValue()), column(to), row(_sampled.defaultValue()));
            if (joinInView) {
                addJump(lines, joinIndex, joinValue, _sampled.defaultValue());
            }
            break;
        case CurveNetExtend::Slope:
            addSegment(lines, column(from), row(_sampled.sampleAtIndex(from)), column(to), row(_sampled.sampleAtIndex(to)));
            break;
        case CurveNetExtend::Cycle:
        case CurveNetExtend::Mirror:
            addCurve(lines, _sampled.isUnbounded() ? _geometry->bands : _geometry->extendBands, from, to, (mode == CurveNetExtend::Cycle) ? Mapping::Cycle : Mapping::Mirror,
                     (joinInView && !left) ? &joinValue : nullptr, (joinInView && left) ? &joinValue : nullptr);
            break;
        }
    }

    // startJoin and endJoin are the values at the two ends when the curve goes on from there with
    // another mapping, which can make it jump.
    void addCurve(std::vector<float>& lines,
                  CurveNetPlotBands& bands,
                  double from,
                  double to,
                  Mapping mapping,
                  const double* startJoin,
                  const double* endJoin)
    {
        if (_columnMode) {
            addColumns(bands, from, to, mapping);
        } else {
            addCells(lines, from, to, mapping, startJoin, endJoin);
        }
    }

    // The sample a whole index reads.
    std::size_t sampleOf(std::int64_t index,
                         Mapping mapping) const
    {
        const std::int64_t last = static_cast<std::int64_t>(_samples.size()) - 1;
        if ((mapping == Mapping::Domain) || (last == 0)) {
            return static_cast<std::size_t>(index);
        }
        const std::int64_t period = (mapping == Mapping::Cycle) ? last : 2 * last;
        const std::int64_t wrapped = ((index % period) + period) % period;

        return static_cast<std::size_t>((wrapped <= last) ? wrapped : period - wrapped);
    }

    // Draws the curve between one whole index and the next, one after the other.
    void addCells(std::vector<float>& lines,
                  double from,
                  double to,
                  Mapping mapping,
                  const double* startJoin,
                  const double* endJoin)
    {
        const bool held = _sampled.interpolation() == CurveNetInterpolation::Hold;
        const bool cubic = _sampled.interpolation() == CurveNetInterpolation::Cubic;
        bool hasPrevious = startJoin != nullptr;
        double previous = startJoin ? *startJoin : 0.;

        for (std::int64_t k = static_cast<std::int64_t>(std::floor(from)); static_cast<double>(k) < to; ++k) {
            const double cell = static_cast<double>(k);
            const double u0 = std::max(from, cell);
            const double u1 = std::min(to, cell + 1.);
            const std::size_t startSample = sampleOf(k, mapping);
            std::size_t endSample = sampleOf(k + 1, mapping);
            if ((mapping == Mapping::Cycle) && (endSample == 0)) {
                endSample = _samples.size() - 1;
            }
            const double startValue = held ? _samples[std::min(startSample, endSample)] : _samples[startSample];
            const double endValue = held ? startValue : _samples[endSample];

            if (u0 == cell) {
                // A held curve mirrored about its last sample shows it at that one index only.
                const double here = _samples[startSample];
                if (hasPrevious) {
                    addJump(lines, u0, previous, here);
                }
                addJump(lines, u0, here, startValue);
            }
            if (cubic) {
                const double pixels = column(u1) - column(u0);
                const int steps = std::max(2, static_cast<int>(std::ceil(pixels / kCubicStepPixels)));
                double x0 = column(u0);
                double y0 = row(cubicAt(u0 - cell, startSample, endSample));
                for (int i = 1; i <= steps; ++i) {
                    const double u = (i == steps) ? u1 : u0 + (u1 - u0) * i / steps;
                    const double x1 = column(u);
                    const double y1 = row(cubicAt(u - cell, startSample, endSample));
                    addSegment(lines, x0, y0, x1, y1);
                    x0 = x1;
                    y0 = y1;
                }
            } else {
                const double t0 = u0 - cell;
                const double t1 = u1 - cell;
                addSegment(lines, column(u0), row((1. - t0) * startValue + t0 * endValue),
                           column(u1), row((1. - t1) * startValue + t1 * endValue));
            }
            previous = endValue;
            hasPrevious = true;
        }
        if (endJoin && hasPrevious) {
            addJump(lines, to, previous, *endJoin);
        }
    }

    double cubicAt(double t,
                   std::size_t startSample,
                   std::size_t endSample) const
    {
        const double start = static_cast<double>(startSample);

        return _sampled.sampleAtIndex((endSample >= startSample) ? start + t : start - t);
    }

    double clampedRow(double value) const
    {
        return std::min(std::max(row(value), -kPlotMargin), _view.rows + kPlotMargin);
    }

    void addColumns(CurveNetPlotBands& bands,
                    double from,
                    double to,
                    Mapping mapping)
    {
        const int firstColumn = static_cast<int>(std::floor(column(from)));
        const int lastColumn = static_cast<int>(std::ceil(column(to)));
        const int endColumn = std::max(lastColumn, firstColumn + 1);
        double edge = _sampled.sampleAtIndex(from);
        double u0 = from;

        bands.starts.push_back(bands.positionCount());
        for (int c = firstColumn; c < endColumn; ++c) {
            const double u1 = std::min(std::max(indexAtColumn(c + 1.), u0), to);
            const double nextEdge = _sampled.sampleAtIndex(u1);
            double low = std::min(edge, nextEdge);
            double high = std::max(edge, nextEdge);
            addExtent(u0, u1, mapping, &low, &high);

            const float lowRow = static_cast<float>(clampedRow(low));
            const float highRow = static_cast<float>(clampedRow(high));
            // A band of one column would have no width between its two edges.
            const int positions = (endColumn - firstColumn == 1) ? 2 : 1;
            for (int i = 0; i < positions; ++i) {
                const float x = static_cast<float>((positions == 1) ? c + 0.5 : c + i);
                bands.vertices.push_back(x);
                bands.vertices.push_back(lowRow);
                bands.vertices.push_back(x);
                bands.vertices.push_back(highRow);
                addStroke(bands, x, lowRow, highRow);
            }
            edge = nextEdge;
            u0 = u1;
        }
    }

    void addStroke(CurveNetPlotBands& bands,
                   float x,
                   float low,
                   float high) const
    {
        const float half = static_cast<float>(0.5 * kLineWidth * _view.pixelRatio);
        const float middle = 0.5f * (low + high);
        const float from = std::min(low, middle - half);
        const float to = std::max(high, middle + half);
        std::vector<float>& strokes = (to - from > kCurveNetPlotSolidStrokePixels * _view.pixelRatio) ? bands.solidStrokes : bands.strokes;
        strokes.push_back(x);
        strokes.push_back(from);
        strokes.push_back(x);
        strokes.push_back(to);
    }

    void mergeSamples(std::int64_t first,
                      std::int64_t end,
                      double* low,
                      double* high) const
    {
        double rangeLow, rangeHigh;
        if ((first < end) && _sampled.minMax(static_cast<std::size_t>(first), static_cast<std::size_t>(end), &rangeLow, &rangeHigh)) {
            *low = std::min(*low, rangeLow);
            *high = std::max(*high, rangeHigh);
        }
    }

    // Widens [*low, *high] to the samples read from u0 to u1.
    void addExtent(double u0,
                   double u1,
                   Mapping mapping,
                   double* low,
                   double* high) const
    {
        const std::int64_t last = static_cast<std::int64_t>(_samples.size()) - 1;
        const double period = (mapping == Mapping::Mirror) ? 2. * _last : _last;
        if (mapping != Mapping::Domain) {
            // A cycled held curve never gets back to its last sample.
            const bool lastIsRead = (mapping == Mapping::Mirror) || (_sampled.interpolation() != CurveNetInterpolation::Hold);
            if ((u1 - u0 >= period) || (std::max(std::fabs(u0), std::fabs(u1)) > kMaxExactIndex)) {
                mergeSamples(0, lastIsRead ? last + 1 : last, low, high);

                return;
            }
            if (lastIsRead && (mapping == Mapping::Cycle) && (std::floor(u1 / period) > std::floor(u0 / period))) {
                mergeSamples(last, last + 1, low, high);
            }
        }
        const std::int64_t first = static_cast<std::int64_t>(std::ceil(u0));
        std::int64_t count = static_cast<std::int64_t>(std::floor(u1)) - first + 1;
        if (mapping == Mapping::Domain) {
            mergeSamples(first, first + count, low, high);

            return;
        }
        const std::int64_t wholePeriod = (mapping == Mapping::Mirror) ? 2 * last : last;
        std::int64_t at = ((first % wholePeriod) + wholePeriod) % wholePeriod;
        while (count > 0) {
            std::int64_t taken;
            if (mapping == Mapping::Cycle) {
                taken = std::min(count, last - at);
                mergeSamples(at, at + taken, low, high);
            } else if (at <= last) {
                taken = std::min(count, last - at + 1);
                mergeSamples(at, at + taken, low, high);
            } else {
                taken = std::min(count, wholePeriod - at);
                mergeSamples(wholePeriod - at - taken + 1, wholePeriod - at + 1, low, high);
            }
            count -= taken;
            at = (at + taken) % wholePeriod;
        }
    }

    void addPoints(double from,
                   double to)
    {
        if ((_samples.size() > 1) && (_columnMode || (_indicesPerColumn * kMinSamplePixels > 1.))) {
            return;
        }
        for (std::int64_t k = static_cast<std::int64_t>(std::ceil(from)); static_cast<double>(k) <= to; ++k) {
            const double y = row(_samples[static_cast<std::size_t>(k)]);
            if ((y >= -kPlotMargin) && (y <= _view.rows + kPlotMargin)) {
                _geometry->points.push_back(static_cast<float>(column(static_cast<double>(k))));
                _geometry->points.push_back(static_cast<float>(y));
            }
        }
    }

    const SampledCurve& _sampled;
    const std::vector<double>& _samples;
    const CurveNetPlotView& _view;
    CurveNetPlotGeometry* _geometry;
    double _last; //< index of the last sample
    double _indicesPerColumn;
    bool _columnMode;
    double _fromFrame;
    double _toFrame;
};

// The strided samples of a curve next to the frames of its exact one: the last before them, the
// first after them, or neither.
struct StridedSides {
    bool hasLeft = false;
    double leftFrame = 0.;
    bool hasRight = false;
    double rightFrame = 0.;
};

StridedSides
stridedSides(const SampledCurve& exact,
             const SampledCurve& strided)
{
    StridedSides sides;
    const std::size_t count = strided.sampleCount();
    if (exact.sampleCount() == 0 || count == 0) {
        return sides;
    }
    const double last = static_cast<double>(count - 1);
    const double before = std::min(std::ceil(strided.indexAtFrame(exact.startFrame()) - 1e-9) - 1., last);
    if (std::isfinite(before) && (before >= 0.)) {
        sides.hasLeft = true;
        sides.leftFrame = strided.frameAtIndex(before);
    }
    const double after = std::max(std::floor(strided.indexAtFrame(exact.endFrame()) + 1e-9) + 1., 0.);
    if (std::isfinite(after) && (after <= last)) {
        sides.hasRight = true;
        sides.rightFrame = strided.frameAtIndex(after);
    }

    return sides;
}

void
drawVertices(GLenum mode,
             const std::vector<float>& vertices)
{
    if (!vertices.empty()) {
        glVertexPointer(2, GL_FLOAT, 0, vertices.data());
        glDrawArrays(mode, 0, static_cast<GLsizei>(vertices.size() / 2));
    }
}

// One segment per column, as many as a line through the columns takes. Filling the band and
// smoothing both of its edges as lines costs over twice that on software GL, which sets up
// smoothed segments on the calling thread. An unsmoothed opaque segment covers each pixel fully,
// so blending it would give the same pixels at a higher cost.
void
drawBands(const CurveNetPlotBands& bands,
          bool opaque)
{
    if (bands.strokes.empty() && bands.solidStrokes.empty()) {
        return;
    }
    glLineWidth(1.f);
    if (!bands.solidStrokes.empty()) {
        glDisable(GL_LINE_SMOOTH);
        if (opaque) {
            glDisable(GL_BLEND);
        }
        drawVertices(GL_LINES, bands.solidStrokes);
        glEnable(GL_BLEND);
        glEnable(GL_LINE_SMOOTH);
    }
    drawVertices(GL_LINES, bands.strokes);
}

void
drawGeometryWith(const CurveNetPlotGeometry& geometry,
                 const CurveNetPlotView& view,
                 const QColor& color)
{
    GLProtectAttrib attributes(GL_HINT_BIT | GL_ENABLE_BIT | GL_LINE_BIT | GL_COLOR_BUFFER_BIT | GL_POINT_BIT | GL_CURRENT_BIT);
    // Frames and values can be too large for a float to tell neighbouring pixels apart, so the
    // vertices are in pixels.
    GLProtectMatrix modelView(GL_MODELVIEW);
    glLoadIdentity();
    GLProtectMatrix projection(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0., view.columns, 0., view.rows, -1., 1.);

    glPushClientAttrib(GL_CLIENT_VERTEX_ARRAY_BIT);
    glBindBuffer(GL_ARRAY_BUFFER, 0);
    glEnableClientState(GL_VERTEX_ARRAY);

    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    glEnable(GL_LINE_SMOOTH);
    glHint(GL_LINE_SMOOTH_HINT, GL_DONT_CARE);
    glEnable(GL_POINT_SMOOTH);
    const GLfloat lineWidth = static_cast<GLfloat>(kLineWidth * view.pixelRatio);
    glPointSize(static_cast<GLfloat>(5. * view.pixelRatio));

    glColor4d(color.redF(), color.greenF(), color.blueF(), color.alphaF() * kExtendAlpha);
    glLineWidth(lineWidth);
    drawVertices(GL_LINES, geometry.extendLines);
    drawBands(geometry.extendBands, false);
    glColor4d(color.redF(), color.greenF(), color.blueF(), color.alphaF());
    glLineWidth(lineWidth);
    drawVertices(GL_LINES, geometry.lines);
    drawBands(geometry.bands, color.alpha() == 255);
    drawVertices(GL_POINTS, geometry.points);

    glPopClientAttrib();
    glCheckError();
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

void
buildCurveNetPlot(const CurveNetSampleSet::SampledCurve& sampled,
                  const CurveNetPlotView& view,
                  CurveNetPlotGeometry* geometry)
{
    geometry->clear();
    PlotBuilder(sampled, view, geometry).build();
}

void
buildCurveNetPlot(const CurveNetSampleSet::SampledCurve& sampled,
                  const CurveNetSampleSet::SampledCurve* strided,
                  const CurveNetPlotView& view,
                  CurveNetPlotGeometry* geometry)
{
    const StridedSides sides = (strided && sampled.isUnbounded()) ? stridedSides(sampled, *strided) : StridedSides();
    if (!sides.hasLeft && !sides.hasRight) {
        buildCurveNetPlot(sampled, view, geometry);

        return;
    }
    const double infinity = std::numeric_limits<double>::infinity();
    geometry->clear();
    PlotBuilder exact(sampled, view, geometry);
    exact.clip(sides.hasLeft ? sampled.startFrame() : -infinity, sides.hasRight ? sampled.endFrame() : infinity);
    exact.build();
    if (sides.hasLeft) {
        PlotBuilder left(*strided, view, geometry);
        left.clip(-infinity, sides.leftFrame);
        left.build();
        left.addJoin(sides.leftFrame, strided->sample(sides.leftFrame), sampled.startFrame(), sampled.samples().front());
    }
    if (sides.hasRight) {
        PlotBuilder right(*strided, view, geometry);
        right.clip(sides.rightFrame, infinity);
        right.build();
        right.addJoin(sampled.endFrame(), sampled.samples().back(), sides.rightFrame, strided->sample(sides.rightFrame));
    }
}

double
curveNetPlotValue(const CurveNetSampleSet::SampledCurve& sampled,
                  const CurveNetSampleSet::SampledCurve* strided,
                  double frame)
{
    const StridedSides sides = (strided && sampled.isUnbounded()) ? stridedSides(sampled, *strided) : StridedSides();
    if (sides.hasLeft && (frame < sampled.startFrame())) {
        if (frame <= sides.leftFrame) {
            return strided->sample(frame);
        }
        if (strided->interpolation() == CurveNetInterpolation::Hold) {
            return strided->sample(sides.leftFrame);
        }
        const double t = (frame - sides.leftFrame) / (sampled.startFrame() - sides.leftFrame);

        return strided->sample(sides.leftFrame) + t * (sampled.samples().front() - strided->sample(sides.leftFrame));
    }
    if (sides.hasRight && (frame > sampled.endFrame())) {
        if (frame >= sides.rightFrame) {
            return strided->sample(frame);
        }
        if (strided->interpolation() == CurveNetInterpolation::Hold) {
            return sampled.samples().back();
        }
        const double t = (frame - sampled.endFrame()) / (sides.rightFrame - sampled.endFrame());

        return sampled.samples().back() + t * (strided->sample(sides.rightFrame) - sampled.samples().back());
    }

    return sampled.sample(frame);
}

CurveNetCurveGui::CurveNetCurveGui(CurveWidget* curveWidget,
                                   const CurveNetSampleSetConstPtr& set,
                                   std::size_t sampledCurveIndex)
    : CurveGui(curveWidget, CurvePtr(), QString::fromStdString(set->curve(sampledCurveIndex).name()), QColor())
    , _set(set)
    , _sampledCurveIndex(sampledCurveIndex)
    , _viewSet()
    , _strided(nullptr)
    , _outdated(false)
    , _geometryValid(false)
    , _plotBuilds(0)
{
}

CurveNetCurveGui::~CurveNetCurveGui()
{
}

void
CurveNetCurveGui::setSampledCurve(const CurveNetSampleSetConstPtr& set,
                                  std::size_t sampledCurveIndex)
{
    if ((set != _set) || (sampledCurveIndex != _sampledCurveIndex)) {
        _geometryValid = false;
    }
    _set = set;
    _sampledCurveIndex = sampledCurveIndex;
    findStridedCurve();
}

void
CurveNetCurveGui::setViewSet(const CurveNetSampleSetConstPtr& viewSet)
{
    if (viewSet != _viewSet) {
        _geometryValid = false;
    }
    _viewSet = viewSet;
    findStridedCurve();
}

void
CurveNetCurveGui::findStridedCurve()
{
    _strided = nullptr;
    if (!_viewSet || !_set || (_sampledCurveIndex >= _set->curveCount())) {
        return;
    }
    const std::string& name = getSampledCurve().name();
    for (std::size_t i = 0; i < _viewSet->curveCount(); ++i) {
        if (_viewSet->curve(i).name() == name) {
            _strided = &_viewSet->curve(i);

            return;
        }
    }
}

const CurveNetSampleSet::SampledCurve*
CurveNetCurveGui::stridedCurve() const
{
    return _strided;
}

double
CurveNetCurveGui::evaluate(bool /*useExpr*/,
                           double x) const
{
    return curveNetPlotValue(getSampledCurve(), stridedCurve(), x);
}

bool
curveNetPlotBounds(const CurveNetSampleSet::SampledCurve& sampled,
                   const CurveWidget* widget,
                   RectD* bounds)
{
    double projectFirst = 0., projectLast = 0.;
    if (sampled.isUnbounded() && widget && widget->projectFrameRange(&projectFirst, &projectLast)) {
        // The samples of an unbounded curve also hold the frames the view asked for, so framing
        // them all would widen the view, cook more frames and widen it again on the next frame.
        const double firstIndex = std::max(0., std::ceil(sampled.indexAtFrame(projectFirst)));
        const double endIndex = std::min(static_cast<double>(sampled.sampleCount()), std::floor(sampled.indexAtFrame(projectLast)) + 1.);
        double low, high;
        if (std::isfinite(firstIndex) && std::isfinite(endIndex) && (endIndex > firstIndex)
            && sampled.minMax(static_cast<std::size_t>(firstIndex), static_cast<std::size_t>(endIndex), &low, &high)) {
            *bounds = RectD(sampled.frameAtIndex(firstIndex), low, sampled.frameAtIndex(endIndex - 1.), high);

            return true;
        }
    }
    double low, high;
    if (!sampled.minMax(0, sampled.sampleCount(), &low, &high)) {
        return false;
    }
    *bounds = RectD(sampled.startFrame(), low, sampled.endFrame(), high);

    return true;
}

bool
CurveNetCurveGui::getPlotBounds(RectD* bounds) const
{
    return curveNetPlotBounds(getSampledCurve(), _curveWidget, bounds);
}

CurveNetPlotView
CurveNetCurveGui::currentView(double screenPixelRatio) const
{
    const double width = _curveWidget->width();
    const double height = _curveWidget->height();
    const QPointF topLeft = toCurveCoordinates(0., 0.);
    const QPointF bottomRight = toCurveCoordinates(width, height);

    CurveNetPlotView view;
    view.left = topLeft.x();
    view.right = bottomRight.x();
    view.bottom = bottomRight.y();
    view.top = topLeft.y();
    view.columns = static_cast<int>(std::lround(width * screenPixelRatio));
    view.rows = static_cast<int>(std::lround(height * screenPixelRatio));
    view.pixelRatio = screenPixelRatio;

    return view;
}

const CurveNetPlotGeometry&
CurveNetCurveGui::plotGeometry(const CurveNetPlotView& view)
{
    if (!_geometryValid || (view != _geometryView)) {
        buildCurveNetPlot(getSampledCurve(), stridedCurve(), view, &_geometry);
        _geometryView = view;
        _geometryValid = true;
        ++_plotBuilds;
    }

    return _geometry;
}

QColor
CurveNetCurveGui::dimmedColor(const QColor& color,
                              const QColor& background)
{
    const auto mix = [](double from, double to) {
        return from + kOutdatedAlpha * (to - from);
    };

    return QColor::fromRgbF(static_cast<float>(mix(background.redF(), color.redF())),
                            static_cast<float>(mix(background.greenF(), color.greenF())),
                            static_cast<float>(mix(background.blueF(), color.blueF())));
}

void
CurveNetCurveGui::drawGeometry(const CurveNetPlotGeometry& geometry,
                               const CurveNetPlotView& view,
                               const QColor& color)
{
    drawGeometryWith(geometry, view, color);
}

void
CurveNetCurveGui::drawCurve(int curveIndex,
                            int curvesCount,
                            double screenPixelRatio)
{
    if (!isVisible()) {
        return;
    }
    assert(QOpenGLContext::currentContext() == _curveWidget->context());

    const CurveNetPlotView view = currentView(screenPixelRatio);
    QColor color = getDrawColor();
    if (_outdated) {
        // Mixed rather than drawn translucent, under which the overlapping ends of a plot's
        // segments would show darker than the rest.
        double r, g, b;
        _curveWidget->getBackgroundColour(r, g, b);
        color = dimmedColor(color, QColor::fromRgbF(static_cast<float>(r), static_cast<float>(g), static_cast<float>(b)));
    }
    drawGeometry(plotGeometry(view), view, color);

    if (isSelected() || (_curveWidget->width() >= curvesCount * kMinNamePixels)) {
        drawName(curveIndex, curvesCount);
    }
}

NATRON_NAMESPACE_EXIT
