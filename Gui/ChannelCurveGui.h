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
#include <vector>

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

    void clear()
    {
        lines.clear();
        extendLines.clear();
        points.clear();
    }
};

/**
 * @brief Replaces *geometry with the channel as it evaluates over the view: its interpolation
 * inside the sampled range and its extend modes outside.
 *
 * With one sample per pixel column or fewer the curve is drawn exactly, held steps included. Above
 * that, each column gets a line from the lowest to the highest value in it, so that a spike of one
 * sample always shows; a cubic's overshoot between two samples of the same column does not.
 * Either way the cost depends on the number of columns, and only on the logarithm of the number of
 * samples.
 **/
void buildChannelPlot(const ChannelSampleSet::Channel& channel,
                      const ChannelPlotView& view,
                      ChannelPlotGeometry* geometry);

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

private:
    ChannelSampleSetConstPtr _set;
    std::size_t _channelIndex;
    bool _outdated;
};

typedef std::shared_ptr<ChannelCurveGui> ChannelCurveGuiPtr;

NATRON_NAMESPACE_EXIT

#endif // Gui_ChannelCurveGui_h
