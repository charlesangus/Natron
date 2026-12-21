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

#ifndef Gui_ChannelCurveGui_h
#define Gui_ChannelCurveGui_h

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

#include "Engine/Nodes/Network/Channel/ChannelSampleSet.h"

#include "Gui/CurveGui.h"
#include "Gui/GuiFwd.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief The part of a plot to draw, in frames and values, and the size it is drawn at in screen
 * pixels.
 **/
struct ChannelPlotView {
    double left = 0.;
    double right = 0.;
    double bottom = 0.;
    double top = 0.;
    int columns = 0;
    int rows = 0;

    bool operator==(const ChannelPlotView& other) const
    {
        return (left == other.left) && (right == other.right) && (bottom == other.bottom) && (top == other.top) && (columns == other.columns) && (rows == other.rows);
    }

    bool operator!=(const ChannelPlotView& other) const
    {
        return !(*this == other);
    }
};

/**
 * @brief Filled bands, each from a lower to an upper edge. vertices holds x, low, x, high for one
 * position after the other, which a triangle strip fills and which strides of 4 floats split into
 * the two edges. A band runs from starts[i] to starts[i + 1] (or the end), counted in positions.
 **/
struct ChannelPlotBands {
    std::vector<float> vertices;
    std::vector<std::size_t> starts;

    std::size_t positionCount() const
    {
        return vertices.size() / 4;
    }

    void clear()
    {
        vertices.clear();
        starts.clear();
    }
};

/**
 * @brief What to draw of a channel: x, y pairs in screen pixels from the bottom left corner. Two
 * successive pairs of a lines vector make one segment.
 **/
struct ChannelPlotGeometry {
    /// Between the first and the last sample.
    std::vector<float> lines;

    /// Outside of them.
    std::vector<float> extendLines;

    /// The samples themselves, filled only while they are far enough apart to be told from each
    /// other, or for a channel of one sample.
    std::vector<float> points;

    /// Where there are several samples per pixel column: the lowest to the highest value of each
    /// column, between the first and the last sample.
    ChannelPlotBands bands;

    /// The same outside of them.
    ChannelPlotBands extendBands;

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
 * @brief Replaces *geometry with the channel as it evaluates over the view: its interpolation
 * inside the sampled range and its extend modes outside.
 *
 * With one sample per pixel column or fewer the curve is drawn exactly, held steps included. Above
 * that, a band spans the lowest to the highest value of each column, at the column's centre, so
 * that a spike of one sample always shows; a cubic's overshoot between two samples of the same
 * column does not.
 * Either way the cost depends on the number of columns, and only on the logarithm of the number of
 * samples.
 **/
void buildChannelPlot(const ChannelSampleSet::Channel& channel,
                      const ChannelPlotView& view,
                      ChannelPlotGeometry* geometry);

class ChannelCurveGui;

/**
 * @brief One image of the outdated plots of a set of channel curves drawn in one widget, which
 * every paint while they stay outdated shows dimmed instead of plotting them again. Owned by
 * whatever creates the curves and handed to each of them; the image is drawn again only when the
 * view, the widget size or a member's channel, colour or visibility changes.
 **/
class ChannelPlotSnapshot {
public:
    explicit ChannelPlotSnapshot(CurveWidget* curveWidget);

    ~ChannelPlotSnapshot();

    void add(ChannelCurveGui* curve);

    void remove(ChannelCurveGui* curve);

    /**
     * @brief Called by each outdated member curve as a paint reaches it; the first in a paint
     * draws the image of them all.
     **/
    void drawOutdated(const ChannelCurveGui* curve,
                      int curveIndex,
                      const ChannelPlotView& view,
                      double screenPixelRatio);

    /**
     * @brief Frees the image, for when no member is outdated any more. The next outdated paint
     * draws it again.
     **/
    void release();

    bool holdsImage() const;

    /// How many times the image was drawn from the plots.
    std::size_t renderCount() const
    {
        return _renderCount;
    }

    /**
     * @brief What the image shows: one entry per outdated and visible member. Comparing it with
     * the last one is how a paint tells whether the image is still good.
     **/
    struct Member {
        const ChannelCurveGui* curve = nullptr;
        const void* set = nullptr;
        std::size_t channelIndex = 0;
        QColor color;

        bool operator==(const Member& other) const
        {
            return (curve == other.curve) && (set == other.set) && (channelIndex == other.channelIndex) && (color == other.color);
        }
    };

    std::vector<Member> outdatedMembers() const;

private:
    struct Implementation;
    std::unique_ptr<Implementation> _imp;
    std::size_t _renderCount;
};

typedef std::shared_ptr<ChannelPlotSnapshot> ChannelPlotSnapshotPtr;

/**
 * @brief The read-only plot of one channel. It shares the set the channel is in, so showing a newer
 * one copies no samples.
 **/
class ChannelCurveGui
    : public CurveGui {
public:
    ChannelCurveGui(CurveWidget* curveWidget,
                    const ChannelSampleSetConstPtr& set,
                    std::size_t channelIndex);

    virtual ~ChannelCurveGui();

    /**
     * @brief Shows a channel of another set, keeping the colour, visibility and selection. The
     * caller repaints.
     **/
    void setChannel(const ChannelSampleSetConstPtr& set,
                    std::size_t channelIndex);

    const ChannelSampleSet::Channel& getChannel() const
    {
        return _set->channel(_channelIndex);
    }

    const ChannelSampleSetConstPtr& channelSet() const
    {
        return _set;
    }

    std::size_t channelIndex() const
    {
        return _channelIndex;
    }

    /// The colour the plot is drawn in now, the selection's when selected.
    QColor plotColor() const
    {
        return getDrawColor();
    }

    /**
     * @brief An outdated plot is dimmed. The caller repaints.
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

    virtual bool getPlotBounds(RectD* bounds) const OVERRIDE FINAL;

    virtual void drawCurve(int curveIndex, int curvesCount, double screenPixelRatio) OVERRIDE FINAL;

    /**
     * @brief Outdated plots are drawn from snapshot's image instead of one by one. The caller
     * repaints.
     **/
    void setSnapshot(const ChannelPlotSnapshotPtr& snapshot);

    const ChannelPlotSnapshotPtr& snapshot() const
    {
        return _snapshot;
    }

    /// The part of the curve widget's view the plot fills, in the curve widget's device pixels.
    ChannelPlotView currentView(double screenPixelRatio) const;

    /**
     * @brief The plot of the channel over view, built again only when the view or the channel
     * differ from those of the last call: colour, selection and dimming never rebuild it.
     **/
    const ChannelPlotGeometry& plotGeometry(const ChannelPlotView& view);

    /// How many times plotGeometry() built the plot.
    std::size_t plotBuildCount() const
    {
        return _plotBuilds;
    }

    /// Draws a plot in the current GL context, in pixels from the bottom left corner of view.
    static void drawGeometry(const ChannelPlotGeometry& geometry,
                             const ChannelPlotView& view,
                             const QColor& color,
                             double alpha,
                             double screenPixelRatio);

private:
    ChannelSampleSetConstPtr _set;
    std::size_t _channelIndex;
    bool _outdated;
    ChannelPlotSnapshotPtr _snapshot;
    ChannelPlotGeometry _geometry;
    ChannelPlotView _geometryView;
    bool _geometryValid;
    std::size_t _plotBuilds;
};

typedef std::shared_ptr<ChannelCurveGui> ChannelCurveGuiPtr;

NATRON_NAMESPACE_EXIT

#endif // Gui_ChannelCurveGui_h
