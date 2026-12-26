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

#ifndef Engine_Nodes_Transform_StillsCropGeometry_h
#define Engine_Nodes_Transform_StillsCropGeometry_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <vector>

#include "Engine/Nodes/Image/TransformMath.h"
#include "Engine/RectI.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief The geometry of the stills crop: straighten, margins, aspect and automatic cropping, after
 * darktable's crop and clipping modules, plus darktable's composition guides.
 *
 * All boxes are in canonical coordinates (x scaled by the pixel aspect ratio, y up) of the
 * straightened frame, which shares its origin with the source: rotating the source about its centre
 * leaves the centre where it was.
 **/
namespace StillsCropGeometry {

enum AspectEnum {
    eAspectFree = 0,
    eAspectOriginal,
    eAspect1x1,
    eAspect4x5,
    eAspect3x2,
    eAspect16x9,
    eAspectCustom,
};

enum CropOrientationEnum {
    eOrientationAuto = 0,
    eOrientationLandscape,
    eOrientationPortrait,
};

enum GuideEnum {
    eGuideNone = 0,
    eGuideGrid,
    eGuideRuleOfThirds,
    eGuideMetering,
    eGuidePerspective,
    eGuideDiagonalMethod,
    eGuideHarmoniousTriangles,
    eGuideGoldenSections,
    eGuideGoldenSpiral,
    eGuideGoldenSpiralSections,
    eGuideGoldenMean,
};

enum GuidesFlipEnum {
    eGuidesFlipNone = 0,
    eGuidesFlipHorizontal,
    eGuidesFlipVertical,
    eGuidesFlipBoth,
};

/**
 * @brief The knob values the geometry depends on. Margins are percentages of the straightened
 * frame; rotation is in degrees, positive counter-clockwise.
 **/
struct Params {
    double rotation = 0.;
    AspectEnum aspect = eAspectOriginal;
    double customAspectWidth = 3.;
    double customAspectHeight = 2.;
    CropOrientationEnum orientation = eOrientationAuto;
    double marginLeft = 0.;
    double marginRight = 0.;
    double marginTop = 0.;
    double marginBottom = 0.;
    bool autoCrop = true;
};

struct Box {
    double x1 = 0.;
    double y1 = 0.;
    double x2 = 0.;
    double y2 = 0.;

    double width() const
    {
        return x2 - x1;
    }

    double height() const
    {
        return y2 - y1;
    }
};

struct Result {
    RectI source;
    double par = 1.;
    /// Width over height of the forced box in canonical units; 0 under Free.
    double aspect = 0.;
    bool landscape = true;
    double autoCropScale = 1.;
    /// The automatic crop took the frame's width from the source height (the near-90° case).
    bool autoCropFlip = false;
    /// The straightened frame the margins are fractions of.
    Box frame;
    Box marginBox;
    Box aspectBox;
    /// The aspect box with its size rounded down to whole output pixels, about the same centre; at
    /// rotations that keep the source's pixels whole, its edges are on pixel edges.
    Box outputBox;
    /// The output format: bottom-left at (0, 0), in pixels at the source's pixel aspect ratio.
    RectI output;
    /// Canonical source -> canonical output, and its inverse.
    TransformMath::Mat3 sourceToOutput;
    TransformMath::Mat3 outputToSource;
    /// Canonical source -> the straightened frame's coordinates, which the boxes above are in: the
    /// rotation about the source centre alone. And its inverse.
    TransformMath::Mat3 sourceToFrame;
    TransformMath::Mat3 frameToSource;
    /// No rotation: the frame's coordinates are the source's.
    bool unrotated = true;
    /// The output is the source pixels as they are: no rotation, the format unchanged and at (0, 0).
    bool identity = true;
};

/**
 * @brief darktable clipping's automatic crop: the uniform scale about the source centre that keeps
 * the straightened frame inside the rotated picture. width and height are canonical.
 **/
double autoCropScale(double width, double height, double rotationDegrees, bool* flip);

/**
 * @brief The box orientation: Auto resolves to the straightened frame's (landscape when its width
 * >= its height), so a quarter turn of a landscape picture gives a portrait box.
 **/
bool resolveLandscape(const Params& params, const RectI& source, double par);

/// The orientation the swap button sets: the opposite of the resolved one.
CropOrientationEnum swappedOrientation(const Params& params, const RectI& source, double par);

/**
 * @brief The forced width / height in canonical units, or 0 for Free. Original is the source's
 * ratio in the resolved orientation.
 **/
double resolveAspect(const Params& params, const RectI& source, double par);

Result compute(const RectI& source, double par, const Params& params);

/**
 * @brief The margins, in percent of the frame, that make box the margin box.
 **/
void setMarginsFromBox(const Box& box, const Box& frame, Params* params);

enum BoxDragEnum {
    eBoxDragMove = 0,
    eBoxDragResize,
};

/**
 * @brief A viewer drag of the crop box, as the press decided it.
 **/
struct BoxDrag {
    BoxDragEnum type = eBoxDragMove;
    /// The side a resize moves on each axis: -1 the low one, 1 the high one, 0 neither.
    int sideX = 0;
    int sideY = 0;
    /// A resize that keeps the ratio and the centre, whatever the aspect.
    bool centred = false;
    /// A move that keeps the box where it is across, or up and down.
    bool keepX = false;
    bool keepY = false;
};

/**
 * @brief The box a drag of (dx, dy) frame units from the press gives, for the crop start was at
 * the press. Every pen position is measured from the press, never from the step before, so the
 * same position always gives the same box and the box never drifts.
 *
 * A move shifts the aspect box and keeps it inside the frame. A resize starts from the output box,
 * the frame drawn in the viewer: the moved side follows the pen, the fixed side stays exactly where
 * it was, a locked ratio is applied once to the result, then the box is kept inside the frame and
 * at least the smallest crop, and sized to the whole output pixels compute() gives it, so that
 * compute() keeps the fixed side where the drag left it.
 **/
Box dragBox(const Result& start, const Params& params, const BoxDrag& drag, double dx, double dy);

/**
 * @brief The rotation that makes the line from (x0, y0) to (x1, y1) level or plumb, whichever is
 * nearer. The points are in the source's canonical coordinates (y up); the result is wrapped into
 * [-45, 45] degrees.
 **/
double straightenRotation(double x0, double y0, double x1, double y1);

struct GuideSegment {
    double x0 = 0.;
    double y0 = 0.;
    double x1 = 0.;
    double y1 = 0.;
    /// The grid's subdivision lines, drawn fainter than the rest.
    bool fine = false;
};

struct GuidePoint {
    double x = 0.;
    double y = 0.;
};

struct GuideParams {
    GuideEnum type = eGuideRuleOfThirds;
    GuidesFlipEnum flip = eGuidesFlipNone;
    int gridHorizontal = 3;
    int gridVertical = 3;
    int gridSubdivisions = 3;
};

/**
 * @brief Guide lines in the unit box [0, 1]^2 with y up, clipped to it. Curves are polylines.
 **/
struct GuideLines {
    std::vector<GuideSegment> segments;
    std::vector<std::vector<GuidePoint>> curves;
};

/// Whether the flip applies to this guide type.
bool guideSupportsFlip(GuideEnum type);

/**
 * @brief The guides for a box of boxWidth x boxHeight canonical units; the size matters for the
 * guides drawn at 45 degrees or in proportion to the shorter side.
 **/
GuideLines guideLines(const GuideParams& params, double boxWidth, double boxHeight);

} // namespace StillsCropGeometry

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Transform_StillsCropGeometry_h
