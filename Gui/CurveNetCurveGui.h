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

#ifndef Gui_CurveNetCurveGui_h
#define Gui_CurveNetCurveGui_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstddef>
#include <memory>
#include <vector>

#include <QColor>

#include "Engine/Nodes/Network/CurveNet/CurveNetSampleSet.h"

#include "Gui/CurveGui.h"
#include "Gui/GuiFwd.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief The part of a plot to draw, in frames and values, and the size it is drawn at in screen
 * pixels.
 **/
struct CurveNetPlotView {
    double left = 0.;
    double right = 0.;
    double bottom = 0.;
    double top = 0.;
    int columns = 0;
    int rows = 0;
    /// Device pixels per widget pixel, which lines are drawn wider by.
    double pixelRatio = 1.;

    bool operator==(const CurveNetPlotView& other) const
    {
        return (left == other.left) && (right == other.right) && (bottom == other.bottom) && (top == other.top) && (columns == other.columns) && (rows == other.rows) && (pixelRatio == other.pixelRatio);
    }

    bool operator!=(const CurveNetPlotView& other) const
    {
        return !(*this == other);
    }
};

/**
 * @brief Filled bands, each from a lower to an upper edge. vertices holds x, low, x, high for one
 * position after the other, and strides of 4 floats split it into the two edges. A band runs from
 * starts[i] to starts[i + 1] (or the end), counted in positions.
 *
 * What is drawn is one vertical segment per position, x, from, x, to, one pixel wide, so that the
 * segments of neighbouring columns abut and fill the band. Each is lengthened about its middle to
 * at least the width of a line, so that a flat stretch still shows as a line. Those up to
 * kCurveNetPlotSolidStrokePixels long are in strokes, drawn smoothed; the longer ones are in
 * solidStrokes, drawn neither smoothed nor blended when opaque. Every position has its segment in
 * exactly one of them.
 **/
struct CurveNetPlotBands {
    std::vector<float> vertices;
    std::vector<std::size_t> starts;
    std::vector<float> strokes;
    std::vector<float> solidStrokes;

    std::size_t positionCount() const
    {
        return vertices.size() / 4;
    }

    void clear()
    {
        vertices.clear();
        starts.clear();
        strokes.clear();
        solidStrokes.clear();
    }
};

/**
 * @brief In widget pixels, the length above which a band's segment is drawn solid. Software GL
 * smooths a segment by blending a coverage over a quad wider than the line, at several times the
 * cost per pixel of a solid one, and the plot of a dense noisy curve is mostly long segments,
 * whose smoothed ends would be a small part of them.
 **/
const double kCurveNetPlotSolidStrokePixels = 4.;

/**
 * @brief What to draw of a curve: x, y pairs in screen pixels from the bottom left corner. Two
 * successive pairs of a lines vector make one segment.
 **/
struct CurveNetPlotGeometry {
    /// Between the first and the last sample, and outside of them too for an unbounded curve
    /// (CurveNetSampleSet::SampledCurve::isUnbounded()).
    std::vector<float> lines;

    /// Outside of them, for a curve that is not unbounded; drawn tinted.
    std::vector<float> extendLines;

    /// The samples themselves, filled only while they are far enough apart to be told from each
    /// other, or for a curve of one sample.
    std::vector<float> points;

    /// Where there are several samples per pixel column: the lowest to the highest value of each
    /// column, between the first and the last sample.
    CurveNetPlotBands bands;

    /// The same outside of them, as for extendLines.
    CurveNetPlotBands extendBands;

    void clear()
    {
        lines.clear();
        extendLines.clear();
        points.clear();
        bands.clear();
        extendBands.clear();
    }
};

/**
 * @brief Replaces *geometry with the curve as it evaluates over the view: its interpolation
 * inside the sampled range and its extend modes outside.
 *
 * With one sample per pixel column or fewer the curve is drawn exactly, held steps included. Above
 * that, a band spans the lowest to the highest value of each column, at the column's centre, so
 * that a spike of one sample always shows; a cubic's overshoot between two samples of the same
 * column does not.
 * Either way the cost depends on the number of columns, and only on the logarithm of the number of
 * samples.
 **/
void buildCurveNetPlot(const CurveNetSampleSet::SampledCurve& sampled,
                       const CurveNetPlotView& view,
                       CurveNetPlotGeometry* geometry);

/**
 * @brief The same for an unbounded curve with the strided samples of a wide view, strided, which
 * hold every so many frames where sampled has none. sampled is drawn over its own samples and
 * strided on either side of them, from the last of its samples before sampled's first and from
 * the first after sampled's last, each joined to sampled's end, held or by a straight line, so that the
 * plot reads as one curve through samples exact at their frames. A side strided holds no samples
 * of is drawn from sampled's extend mode, as is all of it when strided is null or sampled is not
 * unbounded.
 **/
void buildCurveNetPlot(const CurveNetSampleSet::SampledCurve& sampled,
                       const CurveNetSampleSet::SampledCurve* strided,
                       const CurveNetPlotView& view,
                       CurveNetPlotGeometry* geometry);

/// The value that plot draws at frame.
double curveNetPlotValue(const CurveNetSampleSet::SampledCurve& sampled,
                         const CurveNetSampleSet::SampledCurve* strided,
                         double frame) WARN_UNUSED_RETURN;

/**
 * @brief The extent of sampled's samples; for an unbounded curve, of those over widget's project
 * range only. False when sampled holds no finite sample.
 **/
bool curveNetPlotBounds(const CurveNetSampleSet::SampledCurve& sampled,
                        const CurveWidget* widget,
                        RectD* bounds) WARN_UNUSED_RETURN;

/**
 * @brief The read-only plot of one curve. It shares the set the curve is in, so showing a newer
 * one copies no samples.
 **/
class CurveNetCurveGui
    : public CurveGui {
public:
    CurveNetCurveGui(CurveWidget* curveWidget,
                     const CurveNetSampleSetConstPtr& set,
                     std::size_t sampledCurveIndex);

    virtual ~CurveNetCurveGui();

    /**
     * @brief Shows a curve of another set, keeping the colour, visibility and selection. The
     * caller repaints.
     **/
    void setSampledCurve(const CurveNetSampleSetConstPtr& set,
                         std::size_t sampledCurveIndex);

    const CurveNetSampleSet::SampledCurve& getSampledCurve() const
    {
        return _set->curve(_sampledCurveIndex);
    }

    const CurveNetSampleSetConstPtr& sampleSet() const
    {
        return _set;
    }

    /**
     * @brief Takes the curve of the same name in viewSet, the strided set of a wide view
     * (CurveNetCookScheduler::Published::viewSet), for the frames outside the sampled curve's
     * own; null for none. The caller repaints.
     **/
    void setViewSet(const CurveNetSampleSetConstPtr& viewSet);

    const CurveNetSampleSetConstPtr& viewSet() const
    {
        return _viewSet;
    }

    /// The curve of the view set that is drawn past the sampled curve's samples, or null.
    const CurveNetSampleSet::SampledCurve* stridedCurve() const;

    std::size_t sampledCurveIndex() const
    {
        return _sampledCurveIndex;
    }

    /// The colour the plot is drawn in now, the selection's when selected.
    QColor plotColor() const
    {
        return getDrawColor();
    }

    /**
     * @brief An outdated plot, one being cooked again, is dimmed: drawn from the same geometry in
     * its colour mixed a little toward the background, so dimming neither builds nor draws
     * anything more. The caller repaints.
     **/
    void setOutdated(bool outdated)
    {
        _outdated = outdated;
    }

    bool isOutdated() const
    {
        return _outdated;
    }

    virtual bool isEditable() const OVERRIDE FINAL
    {
        return false;
    }

    virtual double evaluate(bool useExpr, double x) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /// The extent of the samples; for an unbounded curve, of those over the project range only.
    virtual bool getPlotBounds(RectD* bounds) const OVERRIDE FINAL;

    virtual void drawCurve(int curveIndex, int curvesCount, double screenPixelRatio) OVERRIDE FINAL;

    /// The part of the curve widget's view the plot fills, in the curve widget's device pixels.
    CurveNetPlotView currentView(double screenPixelRatio) const;

    /**
     * @brief The plot of the curve over view, built again only when the view or the curve
     * differ from those of the last call: colour, selection and dimming never rebuild it.
     **/
    const CurveNetPlotGeometry& plotGeometry(const CurveNetPlotView& view);

    /// How many times plotGeometry() built the plot.
    std::size_t plotBuildCount() const
    {
        return _plotBuilds;
    }

    /// The colour an outdated plot is drawn in, opaque.
    static QColor dimmedColor(const QColor& color,
                              const QColor& background);

    /// Draws a plot in the current GL context, in pixels from the bottom left corner of view.
    static void drawGeometry(const CurveNetPlotGeometry& geometry,
                             const CurveNetPlotView& view,
                             const QColor& color);

private:
    void findStridedCurve();

    CurveNetSampleSetConstPtr _set;
    std::size_t _sampledCurveIndex;
    CurveNetSampleSetConstPtr _viewSet;
    const CurveNetSampleSet::SampledCurve* _strided; //< in _viewSet, by the sampled curve's name
    bool _outdated;
    CurveNetPlotGeometry _geometry;
    CurveNetPlotView _geometryView;
    bool _geometryValid;
    std::size_t _plotBuilds;
};

typedef std::shared_ptr<CurveNetCurveGui> CurveNetCurveGuiPtr;

NATRON_NAMESPACE_EXIT

#endif // Gui_CurveNetCurveGui_h
