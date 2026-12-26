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

/*
 * The maths are a port of darktable (master, commit f100cb1): the automatic crop and the
 * straighten line of src/iop/clipping.c, the margins, aspect handling and exact-ratio trim of
 * src/iop/crop.c, and the guide constructions of src/gui/guides.c. Copyright (C) 2009-2026
 * darktable developers, distributed under the GNU GPL version 3 or later.
 */

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "StillsCropGeometry.h"

#include <algorithm>
#include <cmath>

NATRON_NAMESPACE_ENTER

namespace StillsCropGeometry {

namespace {

    const double kInvPhi = 0.61803398874989484820;
    // Sizes within this of a whole pixel count as that pixel, so 3999.9999999 is 4000 and not 3999.
    const double kPixelEpsilon = 1e-6;

    using TransformMath::Mat3;

    // Whether degrees is a multiple of 90, and which: 0 to 3 counter-clockwise quarter turns.
    bool
    quarterTurns(double degrees,
                 int* turns)
    {
        const double quarters = degrees / 90.;
        const double nearest = std::round(quarters);

        if (std::abs(quarters - nearest) >= 1e-12) {
            return false;
        }
        *turns = ((static_cast<long long>(nearest) % 4) + 4) % 4;

        return true;
    }

    // Exact zeros and ones at multiples of 90 degrees, so a quarter turn maps width to height exactly.
    void
    cosSin(double degrees,
           double* c,
           double* s)
    {
        int q;

        if (quarterTurns(degrees, &q)) {
            static const double cosTable[4] = { 1., 0., -1., 0. };
            static const double sinTable[4] = { 0., 1., 0., -1. };
            *c = cosTable[q];
            *s = sinTable[q];

            return;
        }
        const double rads = TransformMath::toRadians(degrees);
        *c = std::cos(rads);
        *s = std::sin(rads);
    }

    bool
    isZeroRotation(double degrees)
    {
        return std::fmod(degrees, 360.) == 0.;
    }

    Box
    centredBox(double cx,
               double cy,
               double w,
               double h)
    {
        Box b;

        b.x1 = cx - w / 2.;
        b.x2 = cx + w / 2.;
        b.y1 = cy - h / 2.;
        b.y2 = cy + h / 2.;

        return b;
    }

    // One axis of the margin box: crossing margins collapse to a box of minSize about their midpoint,
    // kept inside the frame.
    void
    marginAxis(double lo,
               double hi,
               double marginLo,
               double marginHi,
               double minSize,
               double* outLo,
               double* outHi)
    {
        const double size = hi - lo;
        double a = lo + std::max(0., std::min(1., marginLo)) * size;
        double b = hi - std::max(0., std::min(1., marginHi)) * size;

        if (b - a < minSize) {
            const double mid = (a + b) / 2.;
            a = mid - minSize / 2.;
            b = mid + minSize / 2.;
            if (a < lo) {
                b += lo - a;
                a = lo;
            }
            if (b > hi) {
                a -= b - hi;
                b = hi;
            }
        }
        *outLo = a;
        *outHi = b;
    }

    // The low edge at lo of a span of count pixels of the given size, moved to the nearest of the
    // pixel edges at gridLo + n * pixel that keeps the span between rangeLo and rangeHi.
    double
    snapToPixels(double lo,
                 int count,
                 double pixel,
                 double gridLo,
                 double rangeLo,
                 double rangeHi)
    {
        const double first = std::ceil((rangeLo - gridLo) / pixel - kPixelEpsilon);
        const double last = std::floor((rangeHi - gridLo) / pixel + kPixelEpsilon) - count;

        if (last < first) {
            return lo;
        }
        const double nearest = std::round((lo - gridLo) / pixel);

        return gridLo + std::max(first, std::min(last, nearest)) * pixel;
    }

    int
    wholePixels(double size)
    {
        return std::max(1, static_cast<int>(std::floor(size + kPixelEpsilon)));
    }

    // The (long, short) integer ratio of a preset, or false for the presets without one.
    bool
    presetRatio(AspectEnum aspect,
                int* longSide,
                int* shortSide)
    {
        switch (aspect) {
        case eAspect1x1:
            *longSide = 1;
            *shortSide = 1;

            return true;
        case eAspect4x5:
            *longSide = 5;
            *shortSide = 4;

            return true;
        case eAspect3x2:
            *longSide = 3;
            *shortSide = 2;

            return true;
        case eAspect16x9:
            *longSide = 16;
            *shortSide = 9;

            return true;
        default:
            return false;
        }
    }

    Mat3
    rotationAbout(double cx,
                  double cy,
                  double c,
                  double s)
    {
        const Mat3 rotate(c, -s, 0., s, c, 0., 0., 0., 1.);

        return TransformMath::translation(cx, cy) * rotate * TransformMath::translation(-cx, -cy);
    }

    // Guide construction, in the unit box with y down as darktable draws it.
    struct GuideBuilder {
        GuideLines lines;

        void segment(double x0,
                     double y0,
                     double x1,
                     double y1,
                     bool fine = false)
        {
            GuideSegment s;

            s.x0 = x0;
            s.y0 = y0;
            s.x1 = x1;
            s.y1 = y1;
            s.fine = fine;
            lines.segments.push_back(s);
        }

        void arc(double cx,
                 double cy,
                 double rx,
                 double ry,
                 double t0,
                 double t1)
        {
            const int steps = 32;
            std::vector<GuidePoint> curve;

            curve.reserve(steps + 1);
            for (int i = 0; i <= steps; ++i) {
                const double t = t0 + (t1 - t0) * i / steps;
                GuidePoint p;
                p.x = cx + rx * std::cos(t);
                p.y = cy + ry * std::sin(t);
                curve.push_back(p);
            }
            lines.curves.push_back(curve);
        }
    };

    struct Rect {
        double l = 0.;
        double t = 0.;
        double w = 0.;
        double h = 0.;

        double r() const
        {
            return l + w;
        }

        double b() const
        {
            return t + h;
        }
    };

    Rect
    makeRect(double l,
             double t,
             double w,
             double h)
    {
        Rect r;

        r.l = l;
        r.t = t;
        r.w = w;
        r.h = h;

        return r;
    }

    void
    goldenGuides(GuideBuilder* g,
                 bool sections,
                 bool spiralSections,
                 bool spiral)
    {
        const Rect R1 = makeRect(0., 0., kInvPhi, 1.);
        const Rect R2 = makeRect(kInvPhi, 1. - kInvPhi, 1. - kInvPhi, kInvPhi);
        const double r3w = kInvPhi * R2.w;
        const Rect R3 = makeRect(1. - r3w, 0., r3w, 1. - R2.h);
        const Rect R4 = makeRect(R2.l, 0., R3.l - R2.l, kInvPhi * R3.h);
        const Rect R5 = makeRect(R4.l, R4.b(), kInvPhi * R4.w, R3.h - R4.h);
        const Rect R6 = makeRect(R5.r(), R5.b() - kInvPhi * R5.h, R3.l - R5.r(), kInvPhi * R5.h);
        const Rect R7 = makeRect(R6.r() - kInvPhi * R6.w, R4.b(), kInvPhi * R6.w, R5.h - R6.h);

        if (sections) {
            g->segment(R1.l, R2.t, R2.r(), R2.t);
            g->segment(R1.l, R1.t + R2.h, R2.r(), R1.t + R2.h);
            g->segment(R1.r(), R1.t, R1.r(), R1.b());
            g->segment(R1.l + R2.w, R1.t, R1.l + R2.w, R1.b());
        }
        if (spiralSections) {
            g->segment(R1.r(), R1.t, R1.r(), R1.b());
            g->segment(R2.l, R2.t, R2.r(), R2.t);
            g->segment(R3.l, R3.t, R3.l, R3.b());
            g->segment(R4.l, R4.b(), R4.r(), R4.b());
            g->segment(R5.r(), R5.t, R5.r(), R5.b());
            g->segment(R6.l, R6.t, R6.r(), R6.t);
            g->segment(R7.l, R7.t, R7.l, R7.b());
        }
        if (spiral) {
            g->arc(R1.r(), R1.t, R1.w, R1.h, M_PI_2, M_PI);
            g->arc(R2.l, R2.t, R2.w, R2.h, 0., M_PI_2);
            g->arc(R3.l, R3.b(), R3.w, R3.h, 1.5 * M_PI, 2. * M_PI);
            g->arc(R4.r(), R4.b(), R4.w, R4.h, M_PI, 1.5 * M_PI);
            g->arc(R5.r(), R5.t, R5.w, R5.h, M_PI_2, M_PI);
            g->arc(R6.l, R6.t, R6.w, R6.h, 0., M_PI_2);
            g->arc(R7.l, R7.b(), R7.w, R7.h, 1.5 * M_PI, 2. * M_PI);
            g->arc(R7.l, R7.b(), R6.w - R7.w, R7.h, TransformMath::toRadians(210.), 1.5 * M_PI);
        }
    }

    // Liang-Barsky against the unit box; false when the segment misses it.
    bool
    clipToUnitBox(GuideSegment* s)
    {
        const double dx = s->x1 - s->x0;
        const double dy = s->y1 - s->y0;
        const double p[4] = { -dx, dx, -dy, dy };
        const double q[4] = { s->x0, 1. - s->x0, s->y0, 1. - s->y0 };
        double t0 = 0.;
        double t1 = 1.;

        for (int i = 0; i < 4; ++i) {
            if (p[i] == 0.) {
                if (q[i] < 0.) {
                    return false;
                }
                continue;
            }
            const double t = q[i] / p[i];
            if (p[i] < 0.) {
                t0 = std::max(t0, t);
            } else {
                t1 = std::min(t1, t);
            }
        }
        if (t0 > t1) {
            return false;
        }
        const double x0 = s->x0;
        const double y0 = s->y0;
        s->x0 = x0 + t0 * dx;
        s->y0 = y0 + t0 * dy;
        s->x1 = x0 + t1 * dx;
        s->y1 = y0 + t1 * dy;

        return true;
    }

    double
    clampUnit(double v)
    {
        return std::max(0., std::min(1., v));
    }

} // namespace

double
autoCropScale(double width,
              double height,
              double rotationDegrees,
              bool* flip)
{
    double c;
    double s;

    cosSin(rotationDegrees, &c, &s);
    c = std::abs(c);
    s = std::abs(s);
    const double across = std::max(width * c + height * s, 1e-6);
    const double down = std::max(width * s + height * c, 1e-6);
    const double scale0 = std::min(1., std::min(width / across, height / down));
    const double scale1 = std::min(1., std::min(height / across, width / down));
    // darktable compares with >=, so a tie (a square at 45 degrees) takes the flipped frame.
    const bool flipped = scale1 >= scale0;

    if (flip) {
        *flip = flipped;
    }

    return flipped ? scale1 : scale0;
}

namespace {

    // The straightened frame's canonical size: the source scaled by the automatic crop (its width
    // from the source height in the near-90 degree case), or the rotated source's bounding box.
    void
    straightenedFrame(const RectI& source,
                      double par,
                      const Params& params,
                      double* width,
                      double* height,
                      double* scale,
                      bool* flip)
    {
        const double W = source.width() * par;
        const double H = source.height();

        *scale = 1.;
        *flip = false;
        if (params.autoCrop) {
            *scale = autoCropScale(W, H, params.rotation, flip);
            *width = (*flip ? H : W) * *scale;
            *height = (*flip ? W : H) * *scale;

            return;
        }
        double c;
        double s;
        cosSin(params.rotation, &c, &s);
        *width = W * std::abs(c) + H * std::abs(s);
        *height = W * std::abs(s) + H * std::abs(c);
    }

    bool
    frameIsLandscape(const Params& params,
                     const RectI& source,
                     double par)
    {
        double w;
        double h;
        double scale;
        bool flip;

        straightenedFrame(source, par, params, &w, &h, &scale, &flip);

        return w >= h;
    }

} // namespace

bool
resolveLandscape(const Params& params,
                 const RectI& source,
                 double par)
{
    switch (params.orientation) {
    case eOrientationLandscape:
        return true;
    case eOrientationPortrait:
        return false;
    case eOrientationAuto:
    default:
        return frameIsLandscape(params, source, par > 0. ? par : 1.);
    }
}

CropOrientationEnum
swappedOrientation(const Params& params,
                   const RectI& source,
                   double par)
{
    return resolveLandscape(params, source, par) ? eOrientationPortrait : eOrientationLandscape;
}

double
resolveAspect(const Params& params,
              const RectI& source,
              double par)
{
    if (!(par > 0.)) {
        par = 1.;
    }
    const double w = source.width() * par;
    const double h = source.height();

    if (params.aspect == eAspectFree || w <= 0. || h <= 0.) {
        return 0.;
    }
    const bool landscape = resolveLandscape(params, source, par);
    // The exact source ratio when it already has the wanted orientation, so the defaults stay identity.
    if (params.aspect == eAspectOriginal && landscape == (w >= h)) {
        return w / h;
    }
    double a;
    double b;
    int longSide;
    int shortSide;
    if (params.aspect == eAspectOriginal) {
        a = w;
        b = h;
    } else if (params.aspect == eAspectCustom) {
        a = params.customAspectWidth;
        b = params.customAspectHeight;
        if (!(a > 0.) || !(b > 0.)) {
            return 0.;
        }
    } else if (presetRatio(params.aspect, &longSide, &shortSide)) {
        a = longSide;
        b = shortSide;
    } else {
        return 0.;
    }
    const double ratio = std::max(a, b) / std::min(a, b);

    return landscape ? ratio : 1. / ratio;
}

Result
compute(const RectI& source,
        double par,
        const Params& params)
{
    Result r;

    r.source = source;
    r.par = par > 0. ? par : 1.;
    par = r.par;
    r.sourceToOutput = Mat3::identity();
    r.outputToSource = Mat3::identity();
    r.sourceToFrame = Mat3::identity();
    r.frameToSource = Mat3::identity();

    const double W = source.width() * par;
    const double H = source.height();
    if (W <= 0. || H <= 0.) {
        r.output = RectI(0, 0, 0, 0);

        return r;
    }

    const double cx = (source.x1 + source.x2) * par / 2.;
    const double cy = (source.y1 + source.y2) / 2.;
    double c;
    double s;
    cosSin(params.rotation, &c, &s);

    double frameW;
    double frameH;
    straightenedFrame(source, par, params, &frameW, &frameH, &r.autoCropScale, &r.autoCropFlip);
    r.frame = centredBox(cx, cy, frameW, frameH);

    marginAxis(r.frame.x1, r.frame.x2, params.marginLeft / 100., params.marginRight / 100., std::min(par, frameW), &r.marginBox.x1, &r.marginBox.x2);
    marginAxis(r.frame.y1, r.frame.y2, params.marginBottom / 100., params.marginTop / 100., std::min(1., frameH), &r.marginBox.y1, &r.marginBox.y2);

    r.aspect = resolveAspect(params, source, par);
    r.landscape = resolveLandscape(params, source, par);
    r.aspectBox = r.marginBox;
    if (r.aspect > 0.) {
        const double mw = r.marginBox.width();
        const double mh = r.marginBox.height();
        double w = mw;
        double h = mw / r.aspect;
        if (h > mh) {
            h = mh;
            w = mh * r.aspect;
        }
        r.aspectBox = centredBox((r.marginBox.x1 + r.marginBox.x2) / 2., (r.marginBox.y1 + r.marginBox.y2) / 2., w, h);
    }

    int outW = wholePixels(r.aspectBox.width() / par);
    int outH = wholePixels(r.aspectBox.height());
    int longSide;
    int shortSide;
    // darktable's exact-ratio trim, made exact for any size: whole multiples of the reduced ratio.
    // Pixel counts only carry the ratio when the pixels are square.
    if (par == 1. && presetRatio(params.aspect, &longSide, &shortSide)) {
        const int aw = outW >= outH ? longSide : shortSide;
        const int ah = outW >= outH ? shortSide : longSide;
        const int k = std::min(outW / aw, outH / ah);
        if (k >= 1) {
            outW = k * aw;
            outH = k * ah;
        }
    }
    r.output = RectI(0, 0, outW, outH);
    r.outputBox = centredBox((r.aspectBox.x1 + r.aspectBox.x2) / 2., (r.aspectBox.y1 + r.aspectBox.y2) / 2., outW * par, outH);

    // Without a resampling rotation the output must be the source's own pixels. A quarter turn of
    // pixels that are not square never lands on them.
    int turns;
    if (quarterTurns(params.rotation, &turns) && ((turns % 2 == 0) || (par == 1.))) {
        const bool swapped = turns % 2 != 0;
        const double gridX = cx - (swapped ? H : W) / 2.;
        const double gridY = cy - (swapped ? W : H) / 2.;
        r.outputBox.x1 = snapToPixels(r.outputBox.x1, outW, par, gridX, r.frame.x1, r.frame.x2);
        r.outputBox.y1 = snapToPixels(r.outputBox.y1, outH, 1., gridY, r.frame.y1, r.frame.y2);
        r.outputBox.x2 = r.outputBox.x1 + outW * par;
        r.outputBox.y2 = r.outputBox.y1 + outH;
    }

    r.unrotated = isZeroRotation(params.rotation);
    if (!r.unrotated) {
        r.sourceToFrame = rotationAbout(cx, cy, c, s);
        r.frameToSource = rotationAbout(cx, cy, c, -s);
    }

    r.identity = isZeroRotation(params.rotation) && source.x1 == 0 && source.y1 == 0 && outW == source.width() && outH == source.height() && std::abs(r.outputBox.x1) < kPixelEpsilon && std::abs(r.outputBox.y1) < kPixelEpsilon;
    if (r.identity) {
        r.outputBox.x1 = 0.;
        r.outputBox.y1 = 0.;
        r.outputBox.x2 = W;
        r.outputBox.y2 = H;

        return r;
    }

    r.sourceToOutput = TransformMath::translation(-r.outputBox.x1, -r.outputBox.y1) * rotationAbout(cx, cy, c, s);
    r.outputToSource = rotationAbout(cx, cy, c, -s) * TransformMath::translation(r.outputBox.x1, r.outputBox.y1);

    return r;
}

void
setMarginsFromBox(const Box& box,
                  const Box& frame,
                  Params* params)
{
    const double fw = frame.width();
    const double fh = frame.height();

    if ((fw <= 0.) || (fh <= 0.)) {
        return;
    }
    const auto percent = [](double v) {
        return std::max(0., std::min(100., v * 100.));
    };
    params->marginLeft = percent((box.x1 - frame.x1) / fw);
    params->marginRight = percent((frame.x2 - box.x2) / fw);
    params->marginBottom = percent((box.y1 - frame.y1) / fh);
    params->marginTop = percent((frame.y2 - box.y2) / fh);
}

namespace {

    // darktable's MIN_CROP_SIZE: the smallest crop, as a fraction of the straightened frame.
    const double kMinCropFraction = 0.01;

    // The smallest crop: darktable's fraction of the frame, and at least one pixel.
    void
    minimumSize(const Result& r,
                double* minW,
                double* minH)
    {
        const double fw = r.frame.width();
        const double fh = r.frame.height();

        *minW = std::min(fw, std::max(kMinCropFraction * fw, r.par));
        *minH = std::min(fh, std::max(kMinCropFraction * fh, 1.));
    }

    Box
    moveBox(const Box& start,
            const Box& frame,
            double dx,
            double dy)
    {
        dx = std::max(frame.x1 - start.x1, std::min(frame.x2 - start.x2, dx));
        dy = std::max(frame.y1 - start.y1, std::min(frame.y2 - start.y2, dy));
        Box b = start;
        b.x1 += dx;
        b.x2 += dx;
        b.y1 += dy;
        b.y2 += dy;

        return b;
    }

    // darktable's Shift resize: the size scales about the box centre, keeping its ratio, then the
    // box is moved back inside the frame.
    Box
    resizeCentred(const Box& start,
                  const Box& frame,
                  int sideX,
                  int sideY,
                  double dx,
                  double dy,
                  double minW,
                  double minH)
    {
        const double w = start.width();
        const double h = start.height();
        double scale = 0.;

        if (sideX != 0) {
            scale = (w + 2. * sideX * dx) / w;
        }
        if (sideY != 0) {
            scale = std::max(scale, (h + 2. * sideY * dy) / h);
        }
        scale = std::max(scale, std::max(minW / w, minH / h));
        scale = std::min(scale, std::min(frame.width() / w, frame.height() / h));

        const Box b = centredBox((start.x1 + start.x2) / 2., (start.y1 + start.y2) / 2., w * scale, h * scale);

        return moveBox(b, frame, 0., 0.);
    }

    // One axis of a resize from the fixed side at fixed towards side (+1 or -1): the size the pen
    // asks for, at least minSize and at most what the frame leaves.
    double
    axisSize(double fixed,
             double moved,
             int side,
             double lo,
             double hi,
             double minSize)
    {
        const double room = (side > 0) ? (hi - fixed) : (fixed - lo);

        return std::min(room, std::max(minSize, (moved - fixed) * side));
    }

    Box
    resizeFree(const Box& start,
               const Box& frame,
               int sideX,
               int sideY,
               double dx,
               double dy,
               double minW,
               double minH)
    {
        Box b = start;

        if (sideX != 0) {
            const double fixed = (sideX > 0) ? start.x1 : start.x2;
            const double moved = ((sideX > 0) ? start.x2 : start.x1) + dx;
            const double w = axisSize(fixed, moved, sideX, frame.x1, frame.x2, minW);
            b.x1 = (sideX > 0) ? fixed : fixed - w;
            b.x2 = (sideX > 0) ? fixed + w : fixed;
        }
        if (sideY != 0) {
            const double fixed = (sideY > 0) ? start.y1 : start.y2;
            const double moved = ((sideY > 0) ? start.y2 : start.y1) + dy;
            const double h = axisSize(fixed, moved, sideY, frame.y1, frame.y2, minH);
            b.y1 = (sideY > 0) ? fixed : fixed - h;
            b.y2 = (sideY > 0) ? fixed + h : fixed;
        }

        return b;
    }

    // darktable's resize at a locked ratio (width / height): a corner keeps the opposite corner and
    // takes the mean of the two sizes the pen asks for; an edge keeps the opposite edge and changes
    // the other size about the box centre.
    Box
    resizeLocked(const Box& start,
                 const Box& frame,
                 int sideX,
                 int sideY,
                 double dx,
                 double dy,
                 double ratio,
                 double minW,
                 double minH)
    {
        const double minWidth = std::max(minW, minH * ratio);
        Box b = start;

        if ((sideX != 0) && (sideY != 0)) {
            const double fixedX = (sideX > 0) ? start.x1 : start.x2;
            const double fixedY = (sideY > 0) ? start.y1 : start.y2;
            const double w = ((sideX > 0) ? start.x2 + dx : start.x1 + dx) - fixedX;
            const double h = ((sideY > 0) ? start.y2 + dy : start.y1 + dy) - fixedY;
            const double roomX = (sideX > 0) ? (frame.x2 - fixedX) : (fixedX - frame.x1);
            const double roomY = (sideY > 0) ? (frame.y2 - fixedY) : (fixedY - frame.y1);
            double width = (w * sideX + h * sideY * ratio) / 2.;
            width = std::min(std::min(roomX, roomY * ratio), std::max(minWidth, width));
            const double height = width / ratio;
            b.x1 = (sideX > 0) ? fixedX : fixedX - width;
            b.x2 = (sideX > 0) ? fixedX + width : fixedX;
            b.y1 = (sideY > 0) ? fixedY : fixedY - height;
            b.y2 = (sideY > 0) ? fixedY + height : fixedY;

            return b;
        }
        if (sideX != 0) {
            const double cy = (start.y1 + start.y2) / 2.;
            const double roomY = 2. * std::min(cy - frame.y1, frame.y2 - cy);
            const double fixed = (sideX > 0) ? start.x1 : start.x2;
            const double moved = ((sideX > 0) ? start.x2 : start.x1) + dx;
            double width = axisSize(fixed, moved, sideX, frame.x1, frame.x2, minWidth);
            width = std::min(width, roomY * ratio);
            b.x1 = (sideX > 0) ? fixed : fixed - width;
            b.x2 = (sideX > 0) ? fixed + width : fixed;
            b.y1 = cy - width / ratio / 2.;
            b.y2 = cy + width / ratio / 2.;

            return b;
        }
        const double cx = (start.x1 + start.x2) / 2.;
        const double roomX = 2. * std::min(cx - frame.x1, frame.x2 - cx);
        const double fixed = (sideY > 0) ? start.y1 : start.y2;
        const double moved = ((sideY > 0) ? start.y2 : start.y1) + dy;
        double height = axisSize(fixed, moved, sideY, frame.y1, frame.y2, minWidth / ratio);
        height = std::min(height, roomX / ratio);
        b.y1 = (sideY > 0) ? fixed : fixed - height;
        b.y2 = (sideY > 0) ? fixed + height : fixed;
        b.x1 = cx - height * ratio / 2.;
        b.x2 = cx + height * ratio / 2.;

        return b;
    }

    // The room along one axis for a span that keeps lo (side 1), hi (side -1) or its centre (0).
    double
    anchoredRoom(double lo,
                 double hi,
                 double frameLo,
                 double frameHi,
                 int side)
    {
        if (side > 0) {
            return frameHi - lo;
        }
        if (side < 0) {
            return hi - frameLo;
        }
        const double c = (lo + hi) / 2.;

        return 2. * std::min(c - frameLo, frameHi - c);
    }

    void
    anchorSpan(double* lo,
               double* hi,
               double size,
               int side)
    {
        if (side > 0) {
            *hi = *lo + size;
        } else if (side < 0) {
            *lo = *hi - size;
        } else {
            const double c = (*lo + *hi) / 2.;
            *lo = c - size / 2.;
            *hi = c + size / 2.;
        }
    }

    // Whole pixels nearest size / pixel, from 1 to what room holds.
    int
    nearestPixels(double size,
                  double pixel,
                  double room)
    {
        const int most = std::max(1, static_cast<int>(std::floor(room / pixel + kPixelEpsilon)));

        return std::max(1, std::min(most, static_cast<int>(std::lround(size / pixel))));
    }

    // compute() centres whole output pixels in the aspect box: a box already that size keeps both
    // its sides, where any other would move its fixed side by the rounding.
    Box
    fitToOutputPixels(const Box& b,
                      const Result& start,
                      const Params& params,
                      const BoxDrag& drag)
    {
        const int sideX = drag.centred ? 0 : drag.sideX;
        const int sideY = drag.centred ? 0 : drag.sideY;
        const Box& frame = start.frame;
        const double par = start.par;
        Box out = b;
        int longSide;
        int shortSide;

        if (start.aspect <= 0.) {
            const int w = nearestPixels(b.width(), par, anchoredRoom(b.x1, b.x2, frame.x1, frame.x2, sideX));
            const int h = nearestPixels(b.height(), 1., anchoredRoom(b.y1, b.y2, frame.y1, frame.y2, sideY));
            anchorSpan(&out.x1, &out.x2, w * par, sideX);
            anchorSpan(&out.y1, &out.y2, h, sideY);
        } else if ((par == 1.) && presetRatio(params.aspect, &longSide, &shortSide)) {
            const bool wide = b.width() >= b.height();
            const int aw = wide ? longSide : shortSide;
            const int ah = wide ? shortSide : longSide;
            const double roomX = anchoredRoom(b.x1, b.x2, frame.x1, frame.x2, sideX);
            const double roomY = anchoredRoom(b.y1, b.y2, frame.y1, frame.y2, sideY);
            const int most = std::min(static_cast<int>(std::floor(roomX / aw + kPixelEpsilon)),
                                      static_cast<int>(std::floor(roomY / ah + kPixelEpsilon)));
            if (most < 1) {
                return b;
            }
            const int k = std::max(1, std::min(most, static_cast<int>(std::lround(b.width() / aw))));
            anchorSpan(&out.x1, &out.x2, k * aw, sideX);
            anchorSpan(&out.y1, &out.y2, k * ah, sideY);
        } else {
            return b;
        }

        return moveBox(out, frame, 0., 0.);
    }

} // namespace

Box
dragBox(const Result& start,
        const Params& params,
        const BoxDrag& drag,
        double dx,
        double dy)
{
    if (drag.type == eBoxDragMove) {
        return moveBox(start.aspectBox, start.frame, drag.keepX ? 0. : dx, drag.keepY ? 0. : dy);
    }
    double minW;
    double minH;
    minimumSize(start, &minW, &minH);
    const Box& from = start.outputBox;
    Box b;
    if (drag.centred) {
        b = resizeCentred(from, start.frame, drag.sideX, drag.sideY, dx, dy, minW, minH);
    } else if (start.aspect > 0.) {
        b = resizeLocked(from, start.frame, drag.sideX, drag.sideY, dx, dy, start.aspect, minW, minH);
    } else {
        b = resizeFree(from, start.frame, drag.sideX, drag.sideY, dx, dy, minW, minH);
    }

    return fitToOutputPixels(b, start, params, drag);
}

double
straightenRotation(double x0,
                   double y0,
                   double x1,
                   double y1)
{
    double dx = x1 - x0;
    double dy = y1 - y0;

    if (dx == 0. && dy == 0.) {
        return 0.;
    }
    if (dx < 0.) {
        dx = -dx;
        dy = -dy;
    }
    double angle = std::atan2(dy, dx) * 180. / M_PI;
    if (angle > 45.) {
        angle -= 90.;
    } else if (angle < -45.) {
        angle += 90.;
    }

    return 0. - angle;
}

bool
guideSupportsFlip(GuideEnum type)
{
    switch (type) {
    case eGuideHarmoniousTriangles:
    case eGuideGoldenSections:
    case eGuideGoldenSpiral:
    case eGuideGoldenSpiralSections:
    case eGuideGoldenMean:
        return true;
    default:
        return false;
    }
}

GuideLines
guideLines(const GuideParams& params,
           double boxWidth,
           double boxHeight)
{
    GuideBuilder g;
    const double w = boxWidth > 0. ? boxWidth : 1.;
    const double h = boxHeight > 0. ? boxHeight : 1.;

    switch (params.type) {
    case eGuideNone:
        break;
    case eGuideGrid: {
        const int nh = std::max(0, params.gridHorizontal);
        const int nv = std::max(0, params.gridVertical);
        const int sub = std::max(0, params.gridSubdivisions);
        const int fineH = (1 + nh) * (1 + sub);
        const int fineV = (1 + nv) * (1 + sub);
        for (int k = 1; k < fineH; ++k) {
            if (k % (1 + sub) != 0) {
                const double y = static_cast<double>(k) / fineH;
                g.segment(0., y, 1., y, true);
            }
        }
        for (int k = 1; k < fineV; ++k) {
            if (k % (1 + sub) != 0) {
                const double x = static_cast<double>(k) / fineV;
                g.segment(x, 0., x, 1., true);
            }
        }
        for (int k = 1; k <= nh; ++k) {
            const double y = static_cast<double>(k) / (1 + nh);
            g.segment(0., y, 1., y);
        }
        for (int k = 1; k <= nv; ++k) {
            const double x = static_cast<double>(k) / (1 + nv);
            g.segment(x, 0., x, 1.);
        }
        break;
    }
    case eGuideRuleOfThirds:
        for (int k = 1; k <= 2; ++k) {
            g.segment(k / 3., 0., k / 3., 1.);
            g.segment(0., k / 3., 1., k / 3.);
        }
        break;
    case eGuideMetering: {
        const int xLines = 49;
        const int yLines = 33;
        const int crosses = 6;
        const double shortLen = 0.02 * std::min(w, h);
        const double middleLen = 1.5 * shortLen;
        const double longLen = 1.5 * middleLen;
        for (int i = 0; i < xLines; ++i) {
            const double x = static_cast<double>(i) / (xLines - 1);
            double half;
            if (i % 4 != 0) {
                half = shortLen;
            } else if (i % 12 != 0) {
                half = middleLen;
            } else if (i != xLines / 2) {
                half = longLen;
            } else {
                half = h / 2.;
            }
            g.segment(x, 0.5 - half / h, x, 0.5 + half / h);
        }
        for (int i = 0; i < yLines; ++i) {
            const double y = static_cast<double>(i) / (yLines - 1);
            double half;
            // The (i - 4) offset is darktable's: it moves the long ticks off the ends of the line.
            if ((i - 4) % 4 != 0) {
                half = shortLen;
            } else if (i == yLines / 2) {
                half = w / 2.;
            } else if ((i - 4) % 12 != 0) {
                half = middleLen;
            } else {
                half = longLen;
            }
            g.segment(0.5 - half / w, y, 0.5 + half / w, y);
        }
        const double cross = 0.5 * shortLen;
        for (int ix = 1; ix < crosses; ++ix) {
            for (int iy = 1; iy < crosses; ++iy) {
                if (ix != crosses / 2 && iy != crosses / 2) {
                    const double x = static_cast<double>(ix) / crosses;
                    const double y = static_cast<double>(iy) / crosses;
                    g.segment(x - cross / w, y, x + cross / w, y);
                    g.segment(x, y - cross / h, x, y + cross / h);
                }
            }
        }
        break;
    }
    case eGuidePerspective:
        for (int k = 0; k < 16; ++k) {
            double c;
            double s;
            cosSin(-22.5 * k, &c, &s);
            const double tx = c != 0. ? (w / 2.) / std::abs(c) : HUGE_VAL;
            const double ty = s != 0. ? (h / 2.) / std::abs(s) : HUGE_VAL;
            const double t = std::min(tx, ty);
            g.segment(0.5, 0.5, 0.5 + t * c / w, 0.5 + t * s / h);
        }
        break;
    case eGuideDiagonalMethod:
        if (w > h) {
            g.segment(0., 0., h / w, 1.);
            g.segment(0., 1., h / w, 0.);
            g.segment((w - h) / w, 0., 1., 1.);
            g.segment((w - h) / w, 1., 1., 0.);
        } else {
            g.segment(0., 0., 1., w / h);
            g.segment(0., w / h, 1., 0.);
            g.segment(0., (h - w) / h, 1., 1.);
            g.segment(0., 1., 1., (h - w) / h);
        }
        break;
    case eGuideHarmoniousTriangles: {
        // The feet of the perpendiculars from the two free corners to the diagonal, carried on to
        // the far edge; darktable truncates this distance to whole pixels.
        const double dst = h * h / w / w;
        g.segment(0., 0., 1., 1.);
        g.segment(dst, 0., 0., 1.);
        g.segment(1., 0., 1. - dst, 1.);
        break;
    }
    case eGuideGoldenSections:
        goldenGuides(&g, true, false, false);
        break;
    case eGuideGoldenSpiral:
        goldenGuides(&g, false, false, true);
        break;
    case eGuideGoldenSpiralSections:
        goldenGuides(&g, false, true, false);
        break;
    case eGuideGoldenMean:
        goldenGuides(&g, true, true, true);
        break;
    }

    const bool flipX = guideSupportsFlip(params.type) && (params.flip == eGuidesFlipHorizontal || params.flip == eGuidesFlipBoth);
    const bool flipY = guideSupportsFlip(params.type) && (params.flip == eGuidesFlipVertical || params.flip == eGuidesFlipBoth);
    GuideLines out;

    for (GuideSegment s : g.lines.segments) {
        if (flipX) {
            s.x0 = 1. - s.x0;
            s.x1 = 1. - s.x1;
        }
        // y down to y up; a vertical flip cancels it.
        if (!flipY) {
            s.y0 = 1. - s.y0;
            s.y1 = 1. - s.y1;
        }
        if (clipToUnitBox(&s)) {
            out.segments.push_back(s);
        }
    }
    for (std::vector<GuidePoint> curve : g.lines.curves) {
        for (GuidePoint& p : curve) {
            p.x = clampUnit(flipX ? 1. - p.x : p.x);
            p.y = clampUnit(flipY ? p.y : 1. - p.y);
        }
        out.curves.push_back(curve);
    }

    return out;
}

} // namespace StillsCropGeometry

NATRON_NAMESPACE_EXIT
