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

#include "ChannelCurveGui.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <unordered_set>

#include "Global/GLIncludes.h" // before the Qt headers that include OpenGL

#include <QColor>
#include <QOpenGLContext>
#include <QPointF>
#include <QPointer>
#include <QString>

#include "Engine/RectD.h"

#include "Gui/CurveWidget.h"
#include "Gui/GuiMacros.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

typedef ChannelSampleSet::Channel Channel;

// Lines are cut this far outside the view, so that their ends and joins never show.
const double kPlotMargin = 8.;

// Below this many pixels between samples their dots would run into the curve.
const double kMinSamplePixels = 8.;

const double kCubicStepPixels = 2.;

const double kExtendAlpha = 0.5;
const double kOutdatedAlpha = 0.4;

// Names spread over less than this overlap and hide the plots.
const double kMinNamePixels = 40.;

// Pixel positions are cut here, where differences and products of them still fit in a double.
const double kMaxPixel = 1e150;

// Beyond this a double no longer tells a sample index from the next.
const double kMaxExactIndex = 4503599627370496.;

class PlotBuilder {
public:
    PlotBuilder(const Channel& channel,
                const ChannelPlotView& view,
                ChannelPlotGeometry* geometry)
        : _channel(channel)
        , _samples(channel.samples())
        , _view(view)
        , _geometry(geometry)
        , _last(_samples.empty() ? 0. : static_cast<double>(_samples.size() - 1))
        , _indicesPerColumn(0.)
        , _columnMode(false)
    {
    }

    void build()
    {
        if ((_view.columns <= 0) || (_view.rows <= 0) || !(_view.right > _view.left) || !(_view.top > _view.bottom)) {
            return;
        }
        const double first = indexAtColumn(-kPlotMargin);
        const double end = indexAtColumn(_view.columns + kPlotMargin);
        if (!std::isfinite(first) || !std::isfinite(end) || !(end > first)) {
            return;
        }
        if (_samples.empty()) {
            addSegment(_geometry->extendLines, -kPlotMargin, row(_channel.defaultValue()),
                       _view.columns + kPlotMargin, row(_channel.defaultValue()));

            return;
        }
        _indicesPerColumn = (end - first) / (_view.columns + 2. * kPlotMargin);
        _columnMode = (_indicesPerColumn > 1.) || (std::max(std::fabs(first), std::fabs(end)) > kMaxExactIndex);

        if (first < 0.) {
            addExtension(first, std::min(0., end), _channel.extendLeft(), true);
        }
        if ((first <= _last) && (end >= 0.)) {
            const double from = std::max(first, 0.);
            const double to = std::min(end, _last);
            addCurve(_geometry->lines, _geometry->bands, from, to, Mapping::Domain, nullptr, (to == _last) ? &_samples.back() : nullptr);
            addPoints(from, to);
        }
        if (end > _last) {
            addExtension(std::max(first, _last), end, _channel.extendRight(), false);
        }
    }

private:
    // How the indices of a stretch of curve fall on the samples.
    enum class Mapping {
        Domain,
        Cycle,
        Mirror,
    };

    double indexAtColumn(double column) const
    {
        return _channel.indexAtFrame(_view.left + column * (_view.right - _view.left) / _view.columns);
    }

    double column(double index) const
    {
        const double x = (_channel.frameAtIndex(index) - _view.left) * _view.columns / (_view.right - _view.left);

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
                      ChannelExtend mode,
                      bool left)
    {
        std::vector<float>& lines = _geometry->extendLines;
        const double joinIndex = left ? 0. : _last;
        const double joinValue = left ? _samples.front() : _samples.back();
        const bool joinInView = left ? (to == joinIndex) : (from == joinIndex);

        if ((_samples.size() < 2) && (mode != ChannelExtend::DefaultValue)) {
            mode = ChannelExtend::Hold;
        }
        switch (mode) {
        case ChannelExtend::Hold:
            addSegment(lines, column(from), row(joinValue), column(to), row(joinValue));
            break;
        case ChannelExtend::DefaultValue:
            addSegment(lines, column(from), row(_channel.defaultValue()), column(to), row(_channel.defaultValue()));
            if (joinInView) {
                addJump(lines, joinIndex, joinValue, _channel.defaultValue());
            }
            break;
        case ChannelExtend::Slope:
            addSegment(lines, column(from), row(_channel.sampleAtIndex(from)), column(to), row(_channel.sampleAtIndex(to)));
            break;
        case ChannelExtend::Cycle:
        case ChannelExtend::Mirror:
            addCurve(lines, _geometry->extendBands, from, to, (mode == ChannelExtend::Cycle) ? Mapping::Cycle : Mapping::Mirror,
                     (joinInView && !left) ? &joinValue : nullptr, (joinInView && left) ? &joinValue : nullptr);
            break;
        }
    }

    // startJoin and endJoin are the values at the two ends when the curve goes on from there with
    // another mapping, which can make it jump.
    void addCurve(std::vector<float>& lines,
                  ChannelPlotBands& bands,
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
        const bool held = _channel.interpolation() == ChannelInterpolation::Hold;
        const bool cubic = _channel.interpolation() == ChannelInterpolation::Cubic;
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
                // A held channel mirrored about its last sample shows it at that one index only.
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

        return _channel.sampleAtIndex((endSample >= startSample) ? start + t : start - t);
    }

    double clampedRow(double value) const
    {
        return std::min(std::max(row(value), -kPlotMargin), _view.rows + kPlotMargin);
    }

    void addColumns(ChannelPlotBands& bands,
                    double from,
                    double to,
                    Mapping mapping)
    {
        const int firstColumn = static_cast<int>(std::floor(column(from)));
        const int lastColumn = static_cast<int>(std::ceil(column(to)));
        const int endColumn = std::max(lastColumn, firstColumn + 1);
        double edge = _channel.sampleAtIndex(from);
        double u0 = from;

        bands.starts.push_back(bands.positionCount());
        for (int c = firstColumn; c < endColumn; ++c) {
            const double u1 = std::min(std::max(indexAtColumn(c + 1.), u0), to);
            const double nextEdge = _channel.sampleAtIndex(u1);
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
            }
            edge = nextEdge;
            u0 = u1;
        }
    }

    void mergeSamples(std::int64_t first,
                      std::int64_t end,
                      double* low,
                      double* high) const
    {
        double rangeLow, rangeHigh;
        if ((first < end) && _channel.minMax(static_cast<std::size_t>(first), static_cast<std::size_t>(end), &rangeLow, &rangeHigh)) {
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
            // A cycled held channel never gets back to its last sample.
            const bool lastIsRead = (mapping == Mapping::Mirror) || (_channel.interpolation() != ChannelInterpolation::Hold);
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

    const Channel& _channel;
    const std::vector<double>& _samples;
    const ChannelPlotView& _view;
    ChannelPlotGeometry* _geometry;
    double _last; //< index of the last sample
    double _indicesPerColumn;
    bool _columnMode;
};

void
drawVertices(GLenum mode,
             const std::vector<float>& vertices)
{
    if (!vertices.empty()) {
        glVertexPointer(2, GL_FLOAT, 0, vertices.data());
        glDrawArrays(mode, 0, static_cast<GLsizei>(vertices.size() / 2));
    }
}

// The fill is not smoothed: its edges are drawn on top as smoothed lines, so that a band thinner
// than a pixel still shows as an even line.
void
drawBands(const ChannelPlotBands& bands)
{
    const std::size_t positions = bands.positionCount();
    const GLsizei stride = static_cast<GLsizei>(4 * sizeof(float));

    for (std::size_t i = 0; i < bands.starts.size(); ++i) {
        const std::size_t start = bands.starts[i];
        const std::size_t end = (i + 1 < bands.starts.size()) ? bands.starts[i + 1] : positions;
        if (end < start + 2) {
            continue;
        }
        const GLsizei count = static_cast<GLsizei>(end - start);
        const float* const first = bands.vertices.data() + 4 * start;

        glDisable(GL_LINE_SMOOTH);
        glVertexPointer(2, GL_FLOAT, 0, first);
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 2 * count);
        glEnable(GL_LINE_SMOOTH);
        glVertexPointer(2, GL_FLOAT, stride, first);
        glDrawArrays(GL_LINE_STRIP, 0, count);
        glVertexPointer(2, GL_FLOAT, stride, first + 2);
        glDrawArrays(GL_LINE_STRIP, 0, count);
    }
}

// Colours blended into a transparent image come out premultiplied, ready to be drawn over the
// widget at any opacity.
void
drawGeometryWith(const ChannelPlotGeometry& geometry,
                 const ChannelPlotView& view,
                 const QColor& color,
                 double alpha,
                 double screenPixelRatio,
                 bool intoImage)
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
    if (intoImage) {
        glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    } else {
        glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
    }
    glEnable(GL_LINE_SMOOTH);
    glHint(GL_LINE_SMOOTH_HINT, GL_DONT_CARE);
    glEnable(GL_POINT_SMOOTH);
    glLineWidth(1.5f * screenPixelRatio);
    glPointSize(5.f * screenPixelRatio);

    glColor4d(color.redF(), color.greenF(), color.blueF(), alpha * kExtendAlpha);
    drawVertices(GL_LINES, geometry.extendLines);
    drawBands(geometry.extendBands);
    glColor4d(color.redF(), color.greenF(), color.blueF(), alpha);
    drawVertices(GL_LINES, geometry.lines);
    drawBands(geometry.bands);
    drawVertices(GL_POINTS, geometry.points);

    glPopClientAttrib();
    glCheckError();
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

void
buildChannelPlot(const ChannelSampleSet::Channel& channel,
                 const ChannelPlotView& view,
                 ChannelPlotGeometry* geometry)
{
    geometry->clear();
    PlotBuilder(channel, view, geometry).build();
}

struct ChannelPlotSnapshot::Implementation {
    QPointer<CurveWidget> curveWidget;
    std::vector<ChannelCurveGui*> curves;

    // What the image shows.
    std::vector<Member> members;
    std::unordered_set<const ChannelCurveGui*> memberCurves;
    ChannelPlotView view;
    bool valid = false;

    // Members drawn since the paint the image was last drawn in.
    std::unordered_set<const ChannelCurveGui*> drawnInPaint;
    int lastCurveIndex = -1;

    QOpenGLContext* context = nullptr;
    GLuint framebuffer = 0;
    GLuint texture = 0;
    GLsizei textureWidth = 0;
    GLsizei textureHeight = 0;

    explicit Implementation(CurveWidget* widget)
        : curveWidget(widget)
    {
    }

    ~Implementation()
    {
        release();
    }

    void release()
    {
        valid = false;
        members.clear();
        memberCurves.clear();
        drawnInPaint.clear();
        lastCurveIndex = -1;
        if (context && (framebuffer || texture)) {
            const bool current = QOpenGLContext::currentContext() == context;
            // Without the context the names went with it.
            if (current || (curveWidget && (curveWidget->context() == context))) {
                if (!current) {
                    curveWidget->makeCurrent();
                }
                if (framebuffer) {
                    glDeleteFramebuffers(1, &framebuffer);
                }
                if (texture) {
                    glDeleteTextures(1, &texture);
                }
                if (!current) {
                    curveWidget->doneCurrent();
                }
            }
        }
        framebuffer = 0;
        texture = 0;
        textureWidth = 0;
        textureHeight = 0;
    }

    bool render(double screenPixelRatio);

    void drawImage() const;

    void drawDirectly(double screenPixelRatio);
};

bool
ChannelPlotSnapshot::Implementation::render(double screenPixelRatio)
{
    QOpenGLContext* const current = QOpenGLContext::currentContext();
    if (current != context) {
        // A widget gets a new context when it moves to another window; the old names went with
        // the old one.
        context = current;
        framebuffer = 0;
        texture = 0;
        textureWidth = 0;
        textureHeight = 0;
    }

    GLint viewport[4];
    glGetIntegerv(GL_VIEWPORT, viewport);
    if ((viewport[2] <= 0) || (viewport[3] <= 0)) {
        return false;
    }
    if (!texture) {
        glGenTextures(1, &texture);
    }
    if (!framebuffer) {
        glGenFramebuffers(1, &framebuffer);
    }

    GLint previousTexture = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &previousTexture);
    if ((textureWidth != viewport[2]) || (textureHeight != viewport[3])) {
        glBindTexture(GL_TEXTURE_2D, texture);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, viewport[2], viewport[3], 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
        glBindTexture(GL_TEXTURE_2D, static_cast<GLuint>(previousTexture));
        textureWidth = viewport[2];
        textureHeight = viewport[3];
    }

    GLint previousFramebuffer = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &previousFramebuffer);
    glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, texture, 0);
    const bool complete = glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE;
    if (complete) {
        GLProtectAttrib attributes(GL_COLOR_BUFFER_BIT | GL_ENABLE_BIT);
        glDisable(GL_SCISSOR_TEST);
        glClearColor(0.f, 0.f, 0.f, 0.f);
        glClear(GL_COLOR_BUFFER_BIT);
        for (const Member& member : members) {
            ChannelCurveGui* const curve = const_cast<ChannelCurveGui*>(member.curve);
            drawGeometryWith(curve->plotGeometry(view), view, member.color, 1., screenPixelRatio, true);
        }
    }
    glBindFramebuffer(GL_FRAMEBUFFER, static_cast<GLuint>(previousFramebuffer));
    glCheckError();

    return complete;
}

void
ChannelPlotSnapshot::Implementation::drawImage() const
{
    GLProtectAttrib attributes(GL_ENABLE_BIT | GL_COLOR_BUFFER_BIT | GL_TEXTURE_BIT | GL_CURRENT_BIT);
    GLProtectMatrix modelView(GL_MODELVIEW);
    glLoadIdentity();
    GLProtectMatrix projection(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(0., 1., 0., 1., -1., 1.);

    glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, texture);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    glEnable(GL_BLEND);
    glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glColor4d(kOutdatedAlpha, kOutdatedAlpha, kOutdatedAlpha, kOutdatedAlpha);
    glBegin(GL_QUADS);
    glTexCoord2d(0., 0.);
    glVertex2d(0., 0.);
    glTexCoord2d(1., 0.);
    glVertex2d(1., 0.);
    glTexCoord2d(1., 1.);
    glVertex2d(1., 1.);
    glTexCoord2d(0., 1.);
    glVertex2d(0., 1.);
    glEnd();
    glBindTexture(GL_TEXTURE_2D, 0);
    glCheckError();
}

void
ChannelPlotSnapshot::Implementation::drawDirectly(double screenPixelRatio)
{
    for (const Member& member : members) {
        ChannelCurveGui* const curve = const_cast<ChannelCurveGui*>(member.curve);
        drawGeometryWith(curve->plotGeometry(view), view, member.color, kOutdatedAlpha, screenPixelRatio, false);
    }
}

ChannelPlotSnapshot::ChannelPlotSnapshot(CurveWidget* curveWidget)
    : _imp(new Implementation(curveWidget))
    , _renderCount(0)
{
}

ChannelPlotSnapshot::~ChannelPlotSnapshot()
{
}

void
ChannelPlotSnapshot::release()
{
    _imp->release();
}

bool
ChannelPlotSnapshot::holdsImage() const
{
    return _imp->texture != 0;
}

void
ChannelPlotSnapshot::add(ChannelCurveGui* curve)
{
    if (std::find(_imp->curves.begin(), _imp->curves.end(), curve) == _imp->curves.end()) {
        _imp->curves.push_back(curve);
    }
}

void
ChannelPlotSnapshot::remove(ChannelCurveGui* curve)
{
    _imp->curves.erase(std::remove(_imp->curves.begin(), _imp->curves.end(), curve), _imp->curves.end());
    if (_imp->memberCurves.count(curve)) {
        _imp->valid = false;
        _imp->members.clear();
        _imp->memberCurves.clear();
    }
    _imp->drawnInPaint.erase(curve);
}

std::vector<ChannelPlotSnapshot::Member>
ChannelPlotSnapshot::outdatedMembers() const
{
    std::vector<Member> members;

    for (const ChannelCurveGui* curve : _imp->curves) {
        if (curve->isVisible() && curve->isOutdated()) {
            Member member;
            member.curve = curve;
            member.set = curve->channelSet().get();
            member.channelIndex = curve->channelIndex();
            member.color = curve->plotColor();
            members.push_back(member);
        }
    }

    return members;
}

void
ChannelPlotSnapshot::drawOutdated(const ChannelCurveGui* curve,
                                  int curveIndex,
                                  const ChannelPlotView& view,
                                  double screenPixelRatio)
{
    // A paint draws each curve once, in increasing order, and the image it drew covers every
    // outdated curve of that paint: any other order is the next paint.
    const bool samePaint = (curveIndex > _imp->lastCurveIndex) && !_imp->drawnInPaint.count(curve) && _imp->memberCurves.count(curve);
    _imp->lastCurveIndex = curveIndex;
    if (samePaint) {
        _imp->drawnInPaint.insert(curve);

        return;
    }
    _imp->drawnInPaint.clear();
    _imp->drawnInPaint.insert(curve);

    std::vector<Member> members = outdatedMembers();
    const bool imageIsGood = _imp->valid && (_imp->view == view) && (_imp->members == members) && (QOpenGLContext::currentContext() == _imp->context);
    if (!imageIsGood) {
        _imp->members.swap(members);
        _imp->memberCurves.clear();
        for (const Member& member : _imp->members) {
            _imp->memberCurves.insert(member.curve);
        }
        _imp->view = view;
        _imp->valid = _imp->render(screenPixelRatio);
        ++_renderCount;
    } else {
        GLint viewport[4];
        glGetIntegerv(GL_VIEWPORT, viewport);
        if ((viewport[2] != _imp->textureWidth) || (viewport[3] != _imp->textureHeight)) {
            _imp->valid = _imp->render(screenPixelRatio);
            ++_renderCount;
        }
    }
    if (_imp->valid) {
        _imp->drawImage();
    } else {
        _imp->drawDirectly(screenPixelRatio);
    }
}

ChannelCurveGui::ChannelCurveGui(CurveWidget* curveWidget,
                                 const ChannelSampleSetConstPtr& set,
                                 std::size_t channelIndex)
    : CurveGui(curveWidget, CurvePtr(), QString::fromStdString(set->channel(channelIndex).name()), QColor())
    , _set(set)
    , _channelIndex(channelIndex)
    , _outdated(false)
    , _geometryValid(false)
    , _plotBuilds(0)
{
}

ChannelCurveGui::~ChannelCurveGui()
{
    if (_snapshot) {
        _snapshot->remove(this);
    }
}

void
ChannelCurveGui::setChannel(const ChannelSampleSetConstPtr& set,
                            std::size_t channelIndex)
{
    if ((set != _set) || (channelIndex != _channelIndex)) {
        _geometryValid = false;
    }
    _set = set;
    _channelIndex = channelIndex;
}

void
ChannelCurveGui::setSnapshot(const ChannelPlotSnapshotPtr& snapshot)
{
    if (_snapshot) {
        _snapshot->remove(this);
    }
    _snapshot = snapshot;
    if (_snapshot) {
        _snapshot->add(this);
    }
}

double
ChannelCurveGui::evaluate(bool /*useExpr*/,
                          double x) const
{
    return getChannel().sample(x);
}

bool
ChannelCurveGui::getPlotBounds(RectD* bounds) const
{
    const ChannelSampleSet::Channel& channel = getChannel();
    double low, high;
    if (!channel.minMax(0, channel.sampleCount(), &low, &high)) {
        return false;
    }
    *bounds = RectD(channel.startFrame(), low, channel.endFrame(), high);

    return true;
}

ChannelPlotView
ChannelCurveGui::currentView(double screenPixelRatio) const
{
    const double width = _curveWidget->width();
    const double height = _curveWidget->height();
    const QPointF topLeft = toCurveCoordinates(0., 0.);
    const QPointF bottomRight = toCurveCoordinates(width, height);

    ChannelPlotView view;
    view.left = topLeft.x();
    view.right = bottomRight.x();
    view.bottom = bottomRight.y();
    view.top = topLeft.y();
    view.columns = static_cast<int>(std::lround(width * screenPixelRatio));
    view.rows = static_cast<int>(std::lround(height * screenPixelRatio));

    return view;
}

const ChannelPlotGeometry&
ChannelCurveGui::plotGeometry(const ChannelPlotView& view)
{
    if (!_geometryValid || (view != _geometryView)) {
        buildChannelPlot(getChannel(), view, &_geometry);
        _geometryView = view;
        _geometryValid = true;
        ++_plotBuilds;
    }

    return _geometry;
}

void
ChannelCurveGui::drawGeometry(const ChannelPlotGeometry& geometry,
                              const ChannelPlotView& view,
                              const QColor& color,
                              double alpha,
                              double screenPixelRatio)
{
    drawGeometryWith(geometry, view, color, alpha, screenPixelRatio, false);
}

void
ChannelCurveGui::drawCurve(int curveIndex,
                           int curvesCount,
                           double screenPixelRatio)
{
    if (!isVisible()) {
        return;
    }
    assert(QOpenGLContext::currentContext() == _curveWidget->context());

    const ChannelPlotView view = currentView(screenPixelRatio);
    if (_outdated && _snapshot) {
        _snapshot->drawOutdated(this, curveIndex, view, screenPixelRatio);
    } else {
        drawGeometry(plotGeometry(view), view, getDrawColor(), _outdated ? kOutdatedAlpha : 1., screenPixelRatio);
    }

    if (isSelected() || (_curveWidget->width() >= curvesCount * kMinNamePixels)) {
        drawName(curveIndex, curvesCount);
    }
}

NATRON_NAMESPACE_EXIT
