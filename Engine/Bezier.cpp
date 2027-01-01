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

#include "Bezier.h"

#include <algorithm> // min, max
#include <cassert>
#include <cmath>
#include <limits>
#include <locale>
#include <memory>
#include <sstream>
#include <stdexcept>

#include <QLineF>
#include <QDebug>

#include "Engine/RotoContextPrivate.h"

#include "Engine/AppInstance.h"
#include "Engine/BezierCP.h"
#include "Engine/ContentHasher.h"
#include "Engine/CoonsRegularization.h"
#include "Engine/FeatherPoint.h"
#include "Engine/Format.h"
#include "Engine/Hash64.h"
#include "Engine/Image.h"
#include "Engine/ImageParams.h"
#include "Engine/Interpolation.h"
#include "Engine/KnobTypes.h"
#include "Engine/RenderStats.h"
#include "Engine/RotoCurveContext.h"
#include "Engine/RotoLayer.h"
#include "Engine/Settings.h"
#include "Engine/TimeLine.h"
#include "Engine/TrackMarker.h"
#include "Engine/Transform.h"
#include "Engine/ViewIdx.h"
#include "Engine/ViewerInstance.h"

#define kBlurCImgParamSize "size"

#define kTransformParamTranslate "translate"
#define kTransformParamRotate "rotate"
#define kTransformParamScale "scale"
#define kTransformParamUniform "uniform"
#define kTransformParamSkewX "skewX"
#define kTransformParamSkewY "skewY"
#define kTransformParamSkewOrder "skewOrder"
#define kTransformParamCenter "center"
#define kTransformParamFilter "filter"
#define kTransformParamResetCenter "resetCenter"
#define kTransformParamBlackOutside "black_outside"

//This will enable correct evaluation of beziers
//#define ROTO_USE_MESH_PATTERN_ONLY

// The number of pressure levels is 256 on an old Wacom Graphire 4, and 512 on an entry-level Wacom Bamboo
// 512 should be OK, see:
// http://www.davidrevoy.com/article182/calibrating-wacom-stylus-pressure-on-krita
#define ROTO_PRESSURE_LEVELS 512

#ifndef M_PI
#define M_PI        3.14159265358979323846264338327950288   /* pi             */
#endif


NATRON_NAMESPACE_ENTER


static inline double
lerp(double a,
     double b,
     double t)
{
    return a + (b - a) * t;
}

static inline void
lerpPoint(const Point & a,
          const Point & b,
          double t,
          Point *dest)
{
    dest->x = lerp(a.x, b.x, t);
    dest->y = lerp(a.y, b.y, t);
}

// compute value using the de Casteljau recursive formula
double
Bezier::bezierEval(double p0,
                   double p1,
                   double p2,
                   double p3,
                   double t)
{
    double p0p1, p1p2, p2p3, p0p1_p1p2, p1p2_p2p3;

    p0p1 = lerp(p0, p1, t);
    p1p2 = lerp(p1, p2, t);
    p2p3 = lerp(p2, p3, t);
    p0p1_p1p2 = lerp(p0p1, p1p2, t);
    p1p2_p2p3 = lerp(p1p2, p2p3, t);

    return lerp(p0p1_p1p2, p1p2_p2p3, t);
}

// compute point using the de Casteljau recursive formula
void
Bezier::bezierFullPoint(const Point & p0,
                        const Point & p1,
                        const Point & p2,
                        const Point & p3,
                        double t,
                        Point *p0p1,
                        Point *p1p2,
                        Point *p2p3,
                        Point *p0p1_p1p2,
                        Point *p1p2_p2p3,
                        Point *dest)
{
    lerpPoint(p0, p1, t, p0p1);
    lerpPoint(p1, p2, t, p1p2);
    lerpPoint(p2, p3, t, p2p3);
    lerpPoint(*p0p1, *p1p2, t, p0p1_p1p2);
    lerpPoint(*p1p2, *p2p3, t, p1p2_p2p3);
    lerpPoint(*p0p1_p1p2, *p1p2_p2p3, t, dest);
}

void
Bezier::bezierPoint(const Point & p0,
                    const Point & p1,
                    const Point & p2,
                    const Point & p3,
                    double t,
                    Point *dest)
{
    Point p0p1, p1p2, p2p3, p0p1_p1p2, p1p2_p2p3;

    bezierFullPoint(p0, p1, p2, p3, t, &p0p1, &p1p2, &p2p3, &p0p1_p1p2, &p1p2_p2p3, dest);
}

#if 0 //UNUSED CODE
// compute polynomial coefficients so that
// P(t) = A*t^3 + B*t^2 + C*t + D
static inline void
bezierPolyCoeffs(double p0,
                 double p1,
                 double p2,
                 double p3,
                 double *a,
                 double *b,
                 double *c,
                 double *d)
{
    /*
     These coefficients are obtained from the Bezier formula above (bezierEval).
     Maple code:
     p0p1 := p0 + (p1-p0)*t:
     p1p2 := p1 + (p2-p1)*t:
     p2p3 := p2 + (p3-p2)*t:
     p0p1p1p2 := p0p1 +(p1p2-p0p1)*t:
     p1p2p2p3 := p1p2 +(p2p3-p1p2)*t:
     p := p0p1p1p2 + (p1p2p2p3-p0p1p1p2)*t:
     collect(p,t);
     */
    // d = P0
    *d = p0;
    // c = 3*P1-3*P0
    *c = 3 * p1 - 3 * p0;
    // b = 3*P2-6*P1+3*P0
    *b = 3 * p2 - 6 * p1 + 3 * p0;
    // a = P3-3*P2+3*P1-P0
    *a = p3 - 3 * p2 + 3 * p1 - p0;
}

#endif

// compute polynomial coefficients so that
// P'(t) = A*t^2 + B*t + C
static inline void
bezierPolyDerivativeCoeffs(double p0,
                           double p1,
                           double p2,
                           double p3,
                           double *a,
                           double *b,
                           double *c)
{
    /*
     These coefficients are obtained from the Bezier formula above (bezierEval).
     Maple code:
     p0p1 := p0 + (p1-p0)*t:
     p1p2 := p1 + (p2-p1)*t:
     p2p3 := p2 + (p3-p2)*t:
     p0p1p1p2 := p0p1 +(p1p2-p0p1)*t:
     p1p2p2p3 := p1p2 +(p2p3-p1p2)*t:
     p := p0p1p1p2 + (p1p2p2p3-p0p1p1p2)*t:
     collect(p,t);
     diff(collect(p, t), t);
     */
    // c = 3*P1-3*P0
    *c = 3 * p1 - 3 * p0;
    // b = 2*(3*P2-6*P1+3*P0)
    *b = 2 * (3 * p2 - 6 * p1 + 3 * p0);
    // a = 3*(P3-3*P2+3*P1-P0)
    *a = 3 * (p3 - 3 * p2 + 3 * p1 - p0);
}

static inline void
updateRange(double x,
            double *xmin,
            double *xmax)
{
    if (x < *xmin) {
        *xmin = x;
    }
    if (x > *xmax) {
        *xmax = x;
    }
}

// compute the bounds of the Bezier for t \in [0,1]
// algorithm:
// - compute extrema of the cubic, i.e. values of t for
// which the derivative of the x coordinate of the
// Bezier is 0. If they are in [0,1] then they take part in
// range computation (there can be up to two extrema). the
// Bbox is the Bbox of these points and the
// extremal points (P0,P3)
static inline void
bezierBounds(double p0,
             double p1,
             double p2,
             double p3,
             double *xmin,
             double *xmax)
{
    // initialize with the range of the endpoints
    *xmin = std::min(p0, p3);
    *xmax = std::max(p0, p3);
    double a, b, c;
    bezierPolyDerivativeCoeffs(p0, p1, p2, p3, &a, &b, &c);
    if (a == 0) {
        //aX^2 + bX + c well then then this is a simple line
        //x= -c / b
        double t = b == 0. ? 0. : -c / b;
        if ( (0 < t) && (t < 1) ) {
            updateRange(Bezier::bezierEval(p0, p1, p2, p3, t), xmin, xmax);
        }

        return;
    }
    double disc = b * b - 4 * a * c;
    if (disc < 0) {
        // no real solution
    } else if (disc == 0) {
        double t = -b / (2 * a);
        if ( (0 < t) && (t < 1) ) {
            updateRange(Bezier::bezierEval(p0, p1, p2, p3, t), xmin, xmax);
        }
    } else {
        double t;
        t = ( -b - std::sqrt(disc) ) / (2 * a);
        if ( (0 < t) && (t < 1) ) {
            updateRange(Bezier::bezierEval(p0, p1, p2, p3, t), xmin, xmax);
        }
        t = ( -b + std::sqrt(disc) ) / (2 * a);
        if ( (0 < t) && (t < 1) ) {
            updateRange(Bezier::bezierEval(p0, p1, p2, p3, t), xmin, xmax);
        }
    }
}

// updates param bbox with the bbox of this segment
void
Bezier::bezierPointBboxUpdate(const Point & p0,
                              const Point & p1,
                              const Point & p2,
                              const Point & p3,
                              RectD *bbox) ///< input/output
{
    {
        double x1, x2;
        bezierBounds(p0.x, p1.x, p2.x, p3.x, &x1, &x2);
        if (x1 < bbox->x1) {
            bbox->x1 = x1;
        }
        if (x2 > bbox->x2) {
            bbox->x2 = x2;
        }
    }
    {
        double y1, y2;
        bezierBounds(p0.y, p1.y, p2.y, p3.y, &y1, &y2);
        if (y1 < bbox->y1) {
            bbox->y1 = y1;
        }
        if (y2 > bbox->y2) {
            bbox->y2 = y2;
        }
    }
}

// compute a bounding box for the bezier segment
// algorithm:
// - compute extrema of the cubic, i.e. values of t for
// which the derivative of the x or y coordinate of the
// Bezier is 0. If they are in [0,1] then they take part in
// bbox computation (there can be up to four extrema, 2 for
// x and 2 for y). the Bbox is the Bbox of these points and the
// extremal points (P0,P3)
static void
bezierSegmentBboxUpdate(bool useGuiCurves,
                        const BezierCP & first,
                        const BezierCP & last,
                        double time,
                        ViewIdx view,
                        unsigned int mipmapLevel,
                        const Transform::Matrix3x3& transform,
                        RectD* bbox) ///< input/output
{
    Point p0, p1, p2, p3;
    Transform::Point3D p0M, p1M, p2M, p3M;

    assert(bbox);

    try {
        first.getPositionAtTime(useGuiCurves, time, view, &p0M.x, &p0M.y);
        first.getRightBezierPointAtTime(useGuiCurves, time, view, &p1M.x, &p1M.y);
        last.getPositionAtTime(useGuiCurves, time, view, &p3M.x, &p3M.y);
        last.getLeftBezierPointAtTime(useGuiCurves, time, view, &p2M.x, &p2M.y);
    } catch (const std::exception & e) {
        assert(false);
    }

    p0M.z = p1M.z = p2M.z = p3M.z = 1;

    p0M = Transform::matApply(transform, p0M);
    p1M = Transform::matApply(transform, p1M);
    p2M = Transform::matApply(transform, p2M);
    p3M = Transform::matApply(transform, p3M);

    p0.x = p0M.x / p0M.z;
    p1.x = p1M.x / p1M.z;
    p2.x = p2M.x / p2M.z;
    p3.x = p3M.x / p3M.z;

    p0.y = p0M.y / p0M.z;
    p1.y = p1M.y / p1M.z;
    p2.y = p2M.y / p2M.z;
    p3.y = p3M.y / p3M.z;

    if (mipmapLevel > 0) {
        int pot = 1 << mipmapLevel;
        p0.x /= pot;
        p0.y /= pot;

        p1.x /= pot;
        p1.y /= pot;

        p2.x /= pot;
        p2.y /= pot;

        p3.x /= pot;
        p3.y /= pot;
    }
    Bezier::bezierPointBboxUpdate(p0, p1, p2, p3, bbox);
}

void
Bezier::bezierSegmentListBboxUpdate(bool useGuiCurves,
                                    const BezierCPs & points,
                                    bool finished,
                                    bool isOpenBezier,
                                    double time,
                                    ViewIdx view,
                                    unsigned int mipmapLevel,
                                    const Transform::Matrix3x3& transform,
                                    RectD* bbox) ///< input/output
{
    if ( points.empty() ) {
        return;
    }
    if (points.size() == 1) {
        // only one point
        Transform::Point3D p0;
        const BezierCPPtr& p = points.front();
        p->getPositionAtTime(useGuiCurves, time, view, &p0.x, &p0.y);
        p0.z = 1;
        p0 = Transform::matApplyProjected(transform, p0);
        bbox->x1 = p0.x;
        bbox->x2 = p0.x;
        bbox->y1 = p0.y;
        bbox->y2 = p0.y;

        return;
    }
    BezierCPs::const_iterator next = points.begin();
    if ( next != points.end() ) {
        ++next;
    }
    for (BezierCPs::const_iterator it = points.begin(); it != points.end(); ++it) {
        if ( next == points.end() ) {
            if (!finished && !isOpenBezier) {
                break;
            }
            next = points.begin();
        }
        bezierSegmentBboxUpdate(useGuiCurves, *(*it), *(*next), time, view, mipmapLevel, transform, bbox);

        // increment for next iteration
        if ( next != points.end() ) {
            ++next;
        }
    } // for()
}

inline double euclDist(double x1, double y1, double x2, double y2)
{
    double dx = x2 - x1;
    double dy = y2 - y1;
    return dx * dx + dy * dy;
}


inline void addPointConditionnally(const Point& p, double t, std::list<ParametricPoint >* points)
{
    if (points->empty()) {
        ParametricPoint x;
        x.x = p.x;
        x.y = p.y;
        x.t = t;
        points->push_back(x);
    } else {
        const ParametricPoint& b = points->back();
        if (b.x != p.x || b.y != p.y) {
            ParametricPoint x;
            x.x = p.x;
            x.y = p.y;
            x.t = t;
            points->push_back(x);
        }
    }
}

#ifndef ROTO_BEZIER_EVAL_ITERATIVE
/**
 * @brief Recursively subdivide the bezier segment p0,p1,p2,p3 until the cubic curve is assumed to be flat. The errorScale is used to determine the stopping criterion.
 * The greater it is, the smoother the curve will be.
 **/
static void
recursiveBezierInternal(const Point& p0, const Point& p1, const Point& p2, const Point& p3,
                        double t_p0, double t_p1, double t_p2, double t_p3,
                        double errorScale, int recursionLevel, int maxRecursion, std::list<ParametricPoint >* points)
{

    if (recursionLevel > maxRecursion) {
        return;
    }
    
    double x12   = (p0.x + p1.x) / 2;
    double y12   = (p0.y + p1.y) / 2;
    double x23   = (p1.x + p2.x) / 2;
    double y23   = (p1.y + p2.y) / 2;
    double x34   = (p2.x + p3.x) / 2;
    double y34   = (p2.y + p3.y) / 2;
    double x123  = (x12 + x23) / 2;
    double y123  = (y12 + y23) / 2;
    double x234  = (x23 + x34) / 2;
    double y234  = (y23 + y34) / 2;
    double x1234 = (x123 + x234) / 2;
    double y1234 = (y123 + y234) / 2;

    double t_p12 = (t_p0 + t_p1) / 2.;
    double t_p23 = (t_p1 + t_p2) / 2.;
    double t_p34 = (t_p2 + t_p3) / 2;
    double t_p123 = (t_p12 + t_p23) / 2.;
    double t_p234 = (t_p23 + t_p34) / 2.;
    double t_p1234 = (t_p123 + t_p234) / 2.;

    static const double angleToleranceMax = 0.;
    static const double cuspTolerance = 0.;
    static const double collinearityEps = 1e-30;
    static const double angleToleranceEps = 0.01;

    double distanceToleranceSquare = 0.5 / errorScale;
    distanceToleranceSquare *= distanceToleranceSquare;


    // approximate the cubic curve by a straight line
    // See http://algorithmist.net/docs/subdivision.pdf for stopping criterion
    double dx = p3.x - p0.x;
    double dy = p3.y - p0.y;

    double d2 = std::fabs(((p1.x - p3.x) * dy - (p1.y - p3.y) * dx));
    double d3 = std::fabs(((p2.x - p3.x) * dy - (p2.y - p3.y) * dx));

    double da1, da2;

    double segmentDistanceSq = dx * dx + dy * dy;

    int possibleCases = ((int)(d2 > collinearityEps) << 1) + (int)(d3 > collinearityEps);
    switch (possibleCases) {
        case 0: {
            // collinear OR p0 is p4
            if (segmentDistanceSq == 0) {
                d2 = (p1.x - p0.x) * (p1.x - p0.x) + (p1.y - p0.y) * (p1.y - p0.y);
                d3 = (p3.x - p2.x) * (p3.x - p2.x) + (p3.y - p2.y) * (p3.y - p2.y);
            } else {
                segmentDistanceSq  = 1 / segmentDistanceSq;
                da1 = p1.x - p0.x;
                da2 = p1.y - p0.y;
                d2  = segmentDistanceSq * (da1 * dx + da2 * dy);
                da1 = p2.x - p0.x;
                da2 = p2.y - p0.y;
                d3  = segmentDistanceSq * (da1 * dx + da2 * dy);
                if (d2 > 0 && d2 < 1 && d3 > 0 && d3 < 1) {
                    // Simple collinear case, 1---2---3---4
                    return;
                }
                if (d2 <= 0) {
                    d2 = euclDist(p1.x, p1.y, p0.x, p0.y);
                } else if (d2 >= 1) {
                    d2 = euclDist(p1.x, p3.x, p1.y, p3.y);
                } else  {
                    d2 = euclDist(p1.x, p1.y, p0.x + d2 * dx, p0.y + d2 * dy);
                }

                if (d3 <= 0) {
                    d3 = euclDist(p2.x, p0.y, p2.x, p0.y);
                } else if (d3 >= 1) {
                    d3 = euclDist(p2.x, p2.y, p3.x, p3.y);
                } else {
                    d3 = euclDist(p2.x, p2.y, p0.x + d3 * dx, p0.y + d3 + dy);
                }
            }
            if (d2 > d3) {
                if (d2 < distanceToleranceSquare) {
                    addPointConditionnally(p1, t_p1, points);
                    return;
                }
            } else {
                if (d3 < distanceToleranceSquare) {
                    addPointConditionnally(p2, t_p2, points);
                    return;
                }
            }
        }   break;
        case 1: {
            // p1,p2,p4 are collinear, p3 is significant
            if (d3 * d3 <= distanceToleranceSquare * segmentDistanceSq) {
                if (angleToleranceMax < angleToleranceEps) {
                    Point p;
                    p.x = x23;
                    p.y = y23;
                    addPointConditionnally(p, t_p23, points);
                    return;
                }

                // Check Angle
                da1 = std::fabs(std::atan2(p3.y - p2.y, p3.x - p2.x) - std::atan2(p2.y - p1.y, p2.x - p1.x));
                if (da1 >= M_PI) {
                    da1 = 2. * M_PI - da1;
                }

                if (da1 < angleToleranceMax) {
                    addPointConditionnally(p1, t_p1, points);
                    addPointConditionnally(p2, t_p2, points);
                    return;
                }

                if (cuspTolerance != 0.0) {
                    if (da1 > cuspTolerance) {
                        addPointConditionnally(p2, t_p2, points);
                        return;
                    }
                }
            }
        }   break;
        case 2: {
            // p1,p3,p4 are collinear, p2 is significant
            if (d2 * d2 <= distanceToleranceSquare * segmentDistanceSq) {
                if (angleToleranceMax < angleToleranceEps) {
                    Point p;
                    p.x = x23;
                    p.y = y23;
                    addPointConditionnally(p, t_p23, points);
                    return;
                }
                // Check Angle
                da1 = std::fabs(std::atan2(p2.y - p1.y, p2.x - p1.x) - std::atan2(p1.y - p0.y, p1.x - p0.x));
                if (da1 >= M_PI) {
                    da1 = 2 * M_PI - da1;
                }

                if (da1 < angleToleranceMax) {
                    addPointConditionnally(p1, t_p1, points);
                    addPointConditionnally(p2, t_p2, points);
                    return;
                }

                if (cuspTolerance != 0.0) {
                    if (da1 > cuspTolerance) {
                        addPointConditionnally(p1, t_p1, points);
                        return;
                    }
                }

            }
        }   break;
        case 3: {
            if ((d2 + d3) * (d2 + d3) <= distanceToleranceSquare * segmentDistanceSq) {
                // Check curvature
                if (angleToleranceMax < angleToleranceEps) {
                    Point p;
                    p.x = x23;
                    p.y = y23;
                    addPointConditionnally(p, t_p23, points);
                    return;
                }

                // Handle  cusps
                double a23 = std::atan2(p2.y - p1.y, p2.x - p1.x);
                da1 = std::fabs(a23 - std::atan2(p1.y - p0.y, p1.x - p0.x));
                da2 = std::fabs(std::atan2(p3.y - p2.y, p3.x - p2.x) - a23);
                if (da1 >= M_PI) {
                    da1 = 2 * M_PI - da1;
                }
                if (da2 >= M_PI) {
                    da2 = 2 * M_PI - da2;
                }

                if (da1 + da2 < angleToleranceMax) {
                    Point p;
                    p.x = x23;
                    p.y = y23;
                    addPointConditionnally(p, t_p23, points);
                    return;
                }

                if (cuspTolerance != 0.0) {
                    if (da1 > cuspTolerance) {
                        addPointConditionnally(p1, t_p1, points);
                        return;
                    }

                    if (da2 > cuspTolerance) {
                        addPointConditionnally(p2, t_p2, points);
                        return;
                    }
                }
            }

        }   break;
        default:
            assert(false);
            break;
    } // possibleCases


    // Subdivide
    Point p12 = {x12, y12};
    Point p123 = {x123, y123};
    Point p1234 = {x1234, y1234};
    Point p234 = {x234, y234};
    Point p34 = {x34, y34};


    recursiveBezierInternal(p0, p12, p123, p1234, t_p0, t_p12, t_p123, t_p1234, errorScale, recursionLevel + 1, maxRecursion, points);
    recursiveBezierInternal(p1234, p234, p34, p3, t_p1234, t_p234, t_p34, t_p3, errorScale, recursionLevel + 1, maxRecursion, points);
}

static void
recursiveBezier(const Point& p0, const Point& p1, const Point& p2, const Point& p3, double errorScale, int maxRecursion, std::list<ParametricPoint >* points)
{
    ParametricPoint p0x,p3x;
    p0x.x = p0.x;
    p0x.y = p0.y;
    p0x.t = 0.;
    p3x.x = p3.x;
    p3x.y = p3.y;
    p3x.t = 1.;
    points->push_back(p0x);
    recursiveBezierInternal(p0, p1, p2, p3, 0., 1. / 3., 2. / 3., 1., errorScale, 0, maxRecursion, points);
    points->push_back(p3x);
}
#endif // #ifdef ROTO_BEZIER_EVAL_ITERATIVE

// compute nbPointsperSegment points and update the bbox bounding box for the Bezier
// segment from 'first' to 'last' evaluated at 'time'
// If nbPointsPerSegment is -1 then it is computed from the segment's size and density
static void
bezierSegmentEval(bool useGuiCurves,
                  const BezierCP& first,
                  const BezierCP& last,
                  double time,
                  ViewIdx view,
                  unsigned int mipmapLevel,
#ifdef ROTO_BEZIER_EVAL_ITERATIVE
                  int nbPointsPerSegment,
#else
                  double errorScale,
#endif
                  const Transform::Matrix3x3& transform,
                  std::list<ParametricPoint>* points, ///< output
                  RectD* bbox = NULL, ///< input/output (optional)
                  const BezierSegmentDensity& density = BezierSegmentDensity())
{
    Transform::Point3D p0M, p1M, p2M, p3M;
    Point p0, p1, p2, p3;

    try {
        first.getPositionAtTime(useGuiCurves, time, view, &p0M.x, &p0M.y);
        first.getRightBezierPointAtTime(useGuiCurves, time, view, &p1M.x, &p1M.y);
        last.getPositionAtTime(useGuiCurves, time, view, &p3M.x, &p3M.y);
        last.getLeftBezierPointAtTime(useGuiCurves, time, view, &p2M.x, &p2M.y);
    } catch (const std::exception & e) {
        assert(false);
    }

    p0M.z = p1M.z = p2M.z = p3M.z = 1;

    p0M = matApply(transform, p0M);
    p1M = matApply(transform, p1M);
    p2M = matApply(transform, p2M);
    p3M = matApply(transform, p3M);

    p0.x = p0M.x / p0M.z; p0.y = p0M.y / p0M.z;
    p1.x = p1M.x / p1M.z; p1.y = p1M.y / p1M.z;
    p2.x = p2M.x / p2M.z; p2.y = p2M.y / p2M.z;
    p3.x = p3M.x / p3M.z; p3.y = p3M.y / p3M.z;


    if (mipmapLevel > 0) {
        int pot = 1 << mipmapLevel;
        p0.x /= pot;
        p0.y /= pot;

        p1.x /= pot;
        p1.y /= pot;

        p2.x /= pot;
        p2.y /= pot;

        p3.x /= pot;
        p3.y /= pot;
    }

#ifdef ROTO_BEZIER_EVAL_ITERATIVE
    if (nbPointsPerSegment == -1) {
        /*
         * Approximate the necessary number of line segments, using http://antigrain.com/research/adaptive_bezier/
         */
        double dx1, dy1, dx2, dy2, dx3, dy3;
        dx1 = p1.x - p0.x;
        dy1 = p1.y - p0.y;
        dx2 = p2.x - p1.x;
        dy2 = p2.y - p1.y;
        dx3 = p3.x - p2.x;
        dy3 = p3.y - p2.y;
        double length = std::sqrt(dx1 * dx1 + dy1 * dy1) +
                        std::sqrt(dx2 * dx2 + dy2 * dy2) +
                        std::sqrt(dx3 * dx3 + dy3 * dy3);
        double count = length / density.unitsPerPoint;
        if (!(count >= density.minPoints)) {
            count = density.minPoints;
        }
        if (count > density.maxPoints) {
            count = density.maxPoints;
        }
        nbPointsPerSegment = (int)count;
    }

    double incr = 1. / (double)(nbPointsPerSegment - 1);
    Point cur;
    for (int i = 0; i < nbPointsPerSegment; ++i) {
        ParametricPoint p;
        p.t = incr * i;
        Bezier::bezierPoint(p0, p1, p2, p3, p.t, &cur);
        p.x = cur.x;
        p.y = cur.y;
        points->push_back(p);
    }
#else
    Q_UNUSED(density);
    static const int maxRecursion = 32;
    recursiveBezier(p0, p1, p2, p3, errorScale, maxRecursion, points);
#endif
    if (bbox) {
        Bezier::bezierPointBboxUpdate(p0,  p1,  p2,  p3, bbox);
    }
} // bezierSegmentEval

/**
 * @brief Determines if the point (x,y) lies on the bezier curve segment defined by first and last.
 * @returns True if the point is close (according to the acceptance) to the curve, false otherwise.
 * @param param[out] It is set to the parametric value at which the subdivision of the bezier segment
 * yields the closest point to (x,y) on the curve.
 **/
static bool
bezierSegmentMeetsPoint(bool useGuiCurves,
                        const BezierCP & first,
                        const BezierCP & last,
                        const Transform::Matrix3x3& transform,
                        double time,
                        ViewIdx view,
                        double x,
                        double y,
                        double distance,
                        double *param) ///< output
{
    Transform::Point3D p0, p1, p2, p3;

    p0.z = p1.z = p2.z = p3.z = 1;

    first.getPositionAtTime(useGuiCurves, time, view, &p0.x, &p0.y);
    first.getRightBezierPointAtTime(useGuiCurves, time, view, &p1.x, &p1.y);
    last.getPositionAtTime(useGuiCurves, time, view, &p3.x, &p3.y);
    last.getLeftBezierPointAtTime(useGuiCurves, time, view, &p2.x, &p2.y);

    p0 = Transform::matApplyProjected(transform, p0);
    p1 = Transform::matApplyProjected(transform, p1);
    p2 = Transform::matApplyProjected(transform, p2);
    p3 = Transform::matApplyProjected(transform, p3);

    ///Use the control polygon to approximate segment length
    double length = ( std::sqrt( (p1.x - p0.x) * (p1.x - p0.x) + (p1.y - p0.y) * (p1.y - p0.y) ) +
                      std::sqrt( (p2.x - p1.x) * (p2.x - p1.x) + (p2.y - p1.y) * (p2.y - p1.y) ) +
                      std::sqrt( (p3.x - p2.x) * (p3.x - p2.x) + (p3.y - p2.y) * (p3.y - p2.y) ) );
    // increment is the distance divided by the  segment length
    double incr = length == 0. ? 1. : distance / length;
    Point p02d, p12d, p22d, p32d;
    {
        p02d.x = p0.x; p02d.y = p0.y;
        p12d.x = p1.x; p12d.y = p1.y;
        p22d.x = p2.x; p22d.y = p2.y;
        p32d.x = p3.x; p32d.y = p3.y;
    }
    ///the minimum square distance between a decasteljau point an the given (x,y) point
    ///we save a sqrt call
    double sqDistance = distance * distance;
    double minSqDistance = std::numeric_limits<double>::infinity();
    double tForMin = -1.;
    // 1/incr = 0.9 -> 2 points   +                + o
    // 1/incr = 1.0 -> 2 points   +                o
    // 1/incr = 1.1 -> 3 points   +              o +
    // 1/incr = 2.0 -> 3 points   +        o       o
    // 1/incr = 2.1 -> 4 points   +       o       o+
    int nbPoints = std::ceil(1. / incr) + 1;
    for (int i = 0; i < nbPoints; ++i) {
        double t = std::min(i * incr, 1.);
        // the last point should be t == 1;
        assert( t < 1 || (t == 1. && i == nbPoints - 1) );
        Point p;
        Bezier::bezierPoint(p02d, p12d, p22d, p32d, t, &p);
        double sqdist = (p.x - x) * (p.x - x) + (p.y - y) * (p.y - y);
        if ( (sqdist <= sqDistance) && (sqdist < minSqDistance) ) {
            minSqDistance = sqdist;
            tForMin = t;
        }
    }

    if (minSqDistance <= sqDistance) {
        // The samples are about one acceptance apart along the curve, so the best of them can be
        // that far from the pen; an insert there would not land under the click.
        double lo = std::max(tForMin - incr, 0.);
        double hi = std::min(tForMin + incr, 1.);
        const double invPhi = (std::sqrt(5.) - 1.) / 2.;
        double a = hi - invPhi * (hi - lo);
        double b = lo + invPhi * (hi - lo);
        Point pa, pb;
        Bezier::bezierPoint(p02d, p12d, p22d, p32d, a, &pa);
        Bezier::bezierPoint(p02d, p12d, p22d, p32d, b, &pb);
        double da = (pa.x - x) * (pa.x - x) + (pa.y - y) * (pa.y - y);
        double db = (pb.x - x) * (pb.x - x) + (pb.y - y) * (pb.y - y);
        for (int i = 0; i < 60; ++i) {
            if (da <= db) {
                hi = b;
                b = a;
                db = da;
                a = hi - invPhi * (hi - lo);
                Bezier::bezierPoint(p02d, p12d, p22d, p32d, a, &pa);
                da = (pa.x - x) * (pa.x - x) + (pa.y - y) * (pa.y - y);
            } else {
                lo = a;
                a = b;
                da = db;
                b = lo + invPhi * (hi - lo);
                Bezier::bezierPoint(p02d, p12d, p22d, p32d, b, &pb);
                db = (pb.x - x) * (pb.x - x) + (pb.y - y) * (pb.y - y);
            }
        }
        if (std::min(da, db) < minSqDistance) {
            tForMin = (da <= db) ? a : b;
        }
        *param = tForMin;

        return true;
    }

    return false;
} // bezierSegmentMeetsPoint

static bool
isPointCloseTo(bool useGuiCurves,
               double time,
               ViewIdx view,
               const BezierCP & p,
               double x,
               double y,
               const Transform::Matrix3x3& transform,
               double acceptance)
{
    Transform::Point3D pos;

    pos.z = 1;
    p.getPositionAtTime(useGuiCurves, time, view, &pos.x, &pos.y);
    pos = Transform::matApplyProjected(transform, pos);
    if ( ( pos.x >= (x - acceptance) ) && ( pos.x <= (x + acceptance) ) && ( pos.y >= (y - acceptance) ) && ( pos.y <= (y + acceptance) ) ) {
        return true;
    }

    return false;
}

static bool
bezierSegmenEqual(bool useGuiCurves,
                  double time,
                  ViewIdx view,
                  const BezierCP & p0,
                  const BezierCP & p1,
                  const BezierCP & s0,
                  const BezierCP & s1)
{
    double prevX, prevY, prevXF, prevYF;
    double nextX, nextY, nextXF, nextYF;

    p0.getPositionAtTime(useGuiCurves, time, view, &prevX, &prevY);
    p1.getPositionAtTime(useGuiCurves, time, view, &nextX, &nextY);
    s0.getPositionAtTime(useGuiCurves, time, view, &prevXF, &prevYF);
    s1.getPositionAtTime(useGuiCurves, time, view, &nextXF, &nextYF);
    if ( (prevX != prevXF) || (prevY != prevYF) || (nextX != nextXF) || (nextY != nextYF) ) {
        return true;
    } else {
        ///check derivatives
        double prevRightX, prevRightY, nextLeftX, nextLeftY;
        double prevRightXF, prevRightYF, nextLeftXF, nextLeftYF;
        p0.getRightBezierPointAtTime(useGuiCurves, time, view, &prevRightX, &prevRightY);
        p1.getLeftBezierPointAtTime(useGuiCurves, time, view, &nextLeftX, &nextLeftY);
        s0.getRightBezierPointAtTime(useGuiCurves, time, view, &prevRightXF, &prevRightYF);
        s1.getLeftBezierPointAtTime(useGuiCurves, time, view, &nextLeftXF, &nextLeftYF);
        if ( (prevRightX != prevRightXF) || (prevRightY != prevRightYF) || (nextLeftX != nextLeftXF) || (nextLeftY != nextLeftYF) ) {
            return true;
        } else {
            return false;
        }
    }
}

////////////////////////////////////Bezier////////////////////////////////////

namespace  {
enum SplineChangedReason
{
    DERIVATIVES_CHANGED = 0,
    CONTROL_POINT_CHANGED = 1
};
}

Bezier::Bezier(const RotoCurveContextPtr& ctx,
               const std::string& name,
               const RotoLayerPtr& parent,
               bool isOpenBezier)
    : RotoDrawableItem(ctx, name, parent, false)
    , _imp(new BezierPrivate(isOpenBezier))
{
}

bool
Bezier::isOpenBezier(bool useGuiCurve) const
{
    return _imp->openFor(useGuiCurve);
}

class Bezier::EditSide {
public:
    explicit EditSide(Bezier* bezier)
        : _heldNode()
    {
        assert(QThread::currentThread() == qApp->thread());
        NodePtr node = bezier->getContext()->getNode();
        if (!node->holdRenderStartsForEdit()) {
            return;
        }
        _heldNode = node;
        bezier->flushGuiEdits();
    }

    ~EditSide()
    {
        if (_heldNode) {
            _heldNode->releaseRenderStartsForEdit();
        }
    }

    bool useGuiCurve() const
    {
        return !_heldNode;
    }

private:
    EditSide(const EditSide&);
    EditSide& operator=(const EditSide&);

    NodePtr _heldNode;
};

bool
Bezier::dequeueGuiActions()
{
    bool all = false;
    bool list = false;
    std::set<double> times;
    std::set<BezierCPPtr> dirtyPoints;
    if (!_imp->takeGuiDirty(&all, &list, &times, &dirtyPoints)) {
        return false;
    }

    QMutexLocker k(&itemMutex);

    if (list) {
        // A render still iterating the old list keeps the points it holds alive.
        _imp->copyGuiListsToRenderLists();
        eraseOrientation(false);
    }
    if (all) {
        for (BezierCPs::iterator it = _imp->guiPoints.begin(); it != _imp->guiPoints.end(); ++it) {
            (*it)->cloneGuiCurvesToInternalCurves();
        }
        for (BezierCPs::iterator it = _imp->guiFeatherPoints.begin(); it != _imp->guiFeatherPoints.end(); ++it) {
            (*it)->cloneGuiCurvesToInternalCurves();
        }

        _imp->isClockwiseOriented = _imp->guiIsClockwiseOriented;
        _imp->isClockwiseOrientedStatic = _imp->guiIsClockwiseOrientedStatic;
        _imp->isClockwiseOrientedStaticDirty = _imp->guiIsClockwiseOrientedStaticDirty;
    } else {
        for (std::set<BezierCPPtr>::iterator it = dirtyPoints.begin(); it != dirtyPoints.end(); ++it) {
            (*it)->cloneGuiCurvesToInternalCurves();
        }
        if (!dirtyPoints.empty()) {
            eraseOrientation(false);
        }
        for (std::set<double>::iterator t = times.begin(); t != times.end(); ++t) {
            for (BezierCPs::iterator it = _imp->guiPoints.begin(); it != _imp->guiPoints.end(); ++it) {
                (*it)->cloneGuiCurvesToInternalCurvesAtTime(*t);
            }
            for (BezierCPs::iterator it = _imp->guiFeatherPoints.begin(); it != _imp->guiFeatherPoints.end(); ++it) {
                (*it)->cloneGuiCurvesToInternalCurvesAtTime(*t);
            }
            copyOrientationAroundTime(false, *t);
        }
        _imp->isClockwiseOrientedStatic = _imp->guiIsClockwiseOrientedStatic;
        _imp->isClockwiseOrientedStaticDirty = _imp->guiIsClockwiseOrientedStaticDirty;
    }
    invalidateContentHash();

    return true;
}

void
Bezier::restorePointState(const BezierCPPtr& point,
                          const BezierCP& state)
{
    const EditSide side(this);
    const bool useGuiCurve = side.useGuiCurve();
    {
        QMutexLocker k(&itemMutex);
        point->cloneGuiState(state, !useGuiCurve);
        if (_imp->autoRecomputeOrientation) {
            eraseOrientation(true);
            if (!useGuiCurve) {
                eraseOrientation(false);
            }
        }
    }
    if (useGuiCurve) {
        _imp->markGuiDirtyPoint(point);
    } else {
        invalidateContentHash();
    }
}

void
Bezier::copyInternalPointsToGuiPoints()
{
    assert( !itemMutex.tryLock() );
    BezierPtr this_shared = std::dynamic_pointer_cast<Bezier>( shared_from_this() );
    assert(this_shared);
    for (BezierCPs::iterator it = _imp->guiPoints.begin(); it != _imp->guiPoints.end(); ++it) {
        (*it)->cloneInternalCurvesToGuiCurves();
    }
    for (BezierCPs::iterator it = _imp->guiFeatherPoints.begin(); it != _imp->guiFeatherPoints.end(); ++it) {
        (*it)->cloneInternalCurvesToGuiCurves();
    }
    _imp->guiIsClockwiseOriented = _imp->isClockwiseOriented;
    _imp->guiIsClockwiseOrientedStatic = _imp->isClockwiseOrientedStatic;
    _imp->guiIsClockwiseOrientedStaticDirty = _imp->isClockwiseOrientedStaticDirty;
}

void
Bezier::copyInternalPointsToGuiAtTime(double time)
{
    assert(!itemMutex.tryLock());
    for (BezierCPs::iterator it = _imp->guiPoints.begin(); it != _imp->guiPoints.end(); ++it) {
        (*it)->cloneInternalCurvesToGuiCurvesAtTime(time);
    }
    for (BezierCPs::iterator it = _imp->guiFeatherPoints.begin(); it != _imp->guiFeatherPoints.end(); ++it) {
        (*it)->cloneInternalCurvesToGuiCurvesAtTime(time);
    }
    copyOrientationAroundTime(true, time);
}

void
Bezier::copyInternalPointToGui(BezierCP* cp,
                               BezierCP* fp)
{
    assert(!itemMutex.tryLock());
    if (cp) {
        cp->cloneInternalCurvesToGuiCurves();
    }
    if (fp && (fp != cp)) {
        fp->cloneInternalCurvesToGuiCurves();
    }
}

void
Bezier::copyInternalPointToGuiAtTime(BezierCP* cp,
                                     BezierCP* fp,
                                     double time)
{
    assert(!itemMutex.tryLock());
    if (cp) {
        cp->cloneInternalCurvesToGuiCurvesAtTime(time);
    }
    if (fp && (fp != cp)) {
        fp->cloneInternalCurvesToGuiCurvesAtTime(time);
    }
}

void
Bezier::copyOrientationAroundTime(bool toGui,
                                  double time)
{
    assert(!itemMutex.tryLock());
    const std::map<double, bool>& src = toGui ? _imp->isClockwiseOriented : _imp->guiIsClockwiseOriented;
    std::map<double, bool>& dst = toGui ? _imp->guiIsClockwiseOriented : _imp->isClockwiseOriented;

    double from, to;
    getOrientationSpan(!toGui, time, &from, &to);
    dst.erase(dst.lower_bound(from), dst.upper_bound(to));
    dst.insert(src.lower_bound(from), src.upper_bound(to));

    if (toGui) {
        _imp->guiIsClockwiseOrientedStatic = _imp->isClockwiseOrientedStatic;
        _imp->guiIsClockwiseOrientedStaticDirty = _imp->isClockwiseOrientedStaticDirty;
    } else {
        _imp->isClockwiseOrientedStatic = _imp->guiIsClockwiseOrientedStatic;
        _imp->isClockwiseOrientedStaticDirty = _imp->guiIsClockwiseOrientedStaticDirty;
    }
}

void
Bezier::syncGuiAfterEdit(bool useGuiCurve,
                         const BezierCPPtr& cp,
                         const BezierCPPtr& fp,
                         double time,
                         bool allTimes,
                         bool keyedAllPoints)
{
    if (useGuiCurve) {
        if (allTimes) {
            _imp->markGuiDirtyPoint(cp);
            _imp->markGuiDirtyPoint(fp);
            QMutexLocker k(&itemMutex);
            if (_imp->autoRecomputeOrientation) {
                eraseOrientation(true);
            }
        }
        _imp->markGuiDirtyAtTime(time);

        return;
    }

    QMutexLocker k(&itemMutex);
    if (allTimes) {
        copyInternalPointToGui(cp.get(), fp.get());
        if (_imp->autoRecomputeOrientation) {
            eraseOrientation(false);
            eraseOrientation(true);
        }
    }
    if (keyedAllPoints) {
        copyInternalPointsToGuiAtTime(time);
    } else {
        if (!allTimes) {
            copyInternalPointToGuiAtTime(cp.get(), fp.get(), time);
        }
        copyOrientationAroundTime(true, time);
    }
}

bool
Bezier::canSetInternalPoints() const
{
    return !getContext()->getNode()->isNodeRendering();
}

void
Bezier::flushGuiEdits()
{
    if ((QThread::currentThread() == qApp->thread()) && canSetInternalPoints()) {
        dequeueGuiActions();
    }
}

void
Bezier::clearAllPoints()
{
    removeAnimation();
    const EditSide side(this);
    const bool useGuiCurve = side.useGuiCurve();
    {
        QMutexLocker k(&itemMutex);
        _imp->guiPoints.clear();
        _imp->guiFeatherPoints.clear();
        _imp->pointListsEdited();
        _imp->guiFinished = false;
        eraseOrientation(true);
        if (!useGuiCurve) {
            _imp->copyGuiListsToRenderLists();
            eraseOrientation(false);
        }
    }
    if (useGuiCurve) {
        _imp->markGuiDirtyList();
    } else {
        invalidateContentHash();
    }
    Q_EMIT controlPointsChanged();
}

void
Bezier::appendGeometryContentHash(ContentHasher& h) const
{
    // Distinguishes a Bezier from a stroke whose own fields happen to hash alike.
    h.appendI64(1);

    const bool useFeather = useFeatherPoints();
    QMutexLocker l(&itemMutex);

    h.appendBool(_imp->isOpenBezier);
    h.appendBool(_imp->finished);
    h.appendBool(useFeather);
    h.appendU64(_imp->points.size());
    for (BezierCPs::const_iterator it = _imp->points.begin(); it != _imp->points.end(); ++it) {
        (*it)->appendContentHash(h);
    }
    if (useFeather) {
        h.appendU64(_imp->featherPoints.size());
        for (BezierCPs::const_iterator it = _imp->featherPoints.begin(); it != _imp->featherPoints.end(); ++it) {
            (*it)->appendContentHash(h);
        }
    }
}

void
Bezier::clone(const RotoItem* other)
{
    BezierPtr this_shared = std::dynamic_pointer_cast<Bezier>( shared_from_this() );

    assert(this_shared);

    const Bezier* otherBezier = dynamic_cast<const Bezier*>(other);
    if (!otherBezier || (otherBezier == this)) {
        return;
    }

    // Built under the source's lock alone: the source's GUI list and state are what the user
    // sees, and never behind its render side. The new points are in no list yet, so both of
    // their sides can be written whichever side the lists end up taking.
    std::list<BezierCPPtr> newPoints, newFeatherPoints;
    bool isOpen, finished;
    {
        const bool useFeather = otherBezier->useFeatherPoints();
        QMutexLocker l(&otherBezier->itemMutex);
        isOpen = otherBezier->_imp->guiIsOpenBezier;
        finished = otherBezier->_imp->guiFinished && !isOpen;
        BezierCPs::const_iterator itF = otherBezier->_imp->guiFeatherPoints.begin();
        for (BezierCPs::const_iterator it = otherBezier->_imp->guiPoints.begin(); it != otherBezier->_imp->guiPoints.end(); ++it) {
            BezierCPPtr cp = std::make_shared<BezierCP>(this_shared);
            cp->cloneGuiState(**it, true);
            newPoints.push_back(cp);
            if (useFeather && (itF != otherBezier->_imp->guiFeatherPoints.end())) {
                BezierCPPtr fp = std::make_shared<FeatherPoint>(this_shared);
                fp->cloneGuiState(**itF, true);
                newFeatherPoints.push_back(fp);
                ++itF;
            }
        }
    }

    if (QThread::currentThread() == qApp->thread()) {
        Q_EMIT aboutToClone();
        applyClonedLists(&newPoints, &newFeatherPoints, isOpen, finished);
        RotoDrawableItem::clone(other);
        Q_EMIT cloned();

        return;
    }

    // The render-start hold, and so the choice of side, exists on the main thread only, and
    // main-thread readers iterate the GUI lists without expecting another thread to swap them.
    // The knobs are cloned here, not in the queued call: Knob::clone needs the live source knob,
    // and a detached snapshot of it would drop its expressions and links.
    RotoDrawableItem::clone(other);
    std::weak_ptr<Bezier> weakThis = this_shared;
    QMetaObject::invokeMethod(qApp, [weakThis, newPoints, newFeatherPoints, isOpen, finished]() mutable {
        BezierPtr bezier = weakThis.lock();
        if (!bezier) {
            return;
        }
        // A shape whose context or node is gone is being torn down: nothing renders or shows
        // it, and EditSide needs the node.
        RotoCurveContextPtr context = bezier->getContext();
        if (!context || !context->getNode()) {
            return;
        }
        Q_EMIT bezier->aboutToClone();
        bezier->applyClonedLists(&newPoints, &newFeatherPoints, isOpen, finished);
        Q_EMIT bezier->cloned(); }, Qt::QueuedConnection);
}

NATRON_NAMESPACE_ANONYMOUS_ENTER

void
carryPointOverrides(const BezierCPs& from,
                    std::list<BezierCPPtr>* to)
{
    BezierCPs::const_iterator it = from.begin();
    for (std::list<BezierCPPtr>::iterator jt = to->begin(); (jt != to->end()) && (it != from.end()); ++jt, ++it) {
        for (int component = 0; component < 2; ++component) {
            (*jt)->setPositionOverride(false, component, (*it)->getPositionOverride(true, component));
        }
    }
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

void
Bezier::applyClonedLists(std::list<BezierCPPtr>* points,
                         std::list<BezierCPPtr>* featherPoints,
                         bool isOpen,
                         bool finished)
{
    assert(QThread::currentThread() == qApp->thread());
    bool useGuiCurve = true;
    bool countChanged = false;
    {
        const EditSide side(this);
        useGuiCurve = side.useGuiCurve();
        QMutexLocker l(&itemMutex);
        countChanged = (points->size() != _imp->guiPoints.size()) || (featherPoints->size() != _imp->guiFeatherPoints.size());
        // An override drives a point slot, not its keys, so it stays on the slot when undo or
        // redo replaces the points.
        carryPointOverrides(_imp->guiPoints, points);
        carryPointOverrides(_imp->guiFeatherPoints, featherPoints);
        _imp->guiIsOpenBezier = isOpen;
        _imp->guiPoints.swap(*points);
        _imp->guiFeatherPoints.swap(*featherPoints);
        _imp->pointListsEdited();
        _imp->guiFinished = finished;
        eraseOrientation(true);
        if (useGuiCurve) {
            _imp->markGuiDirtyAll();
            _imp->markGuiDirtyList();
        } else {
            _imp->copyGuiListsToRenderLists();
            eraseOrientation(false);
        }
    }
    if (!useGuiCurve) {
        invalidateContentHash();
    }
    // The overrides were carried by index, which is right only while the points keep theirs.
    if (countChanged) {
        Q_EMIT controlPointsChanged();
    }
}

Bezier::~Bezier()
{
}

BezierCPPtr
Bezier::addControlPoint(double x,
                        double y,
                        double time)
{
    ///only called on the main-thread
    assert( QThread::currentThread() == qApp->thread() );

    if ( isCurveFinished() ) {
        return BezierCPPtr();
    }

    const EditSide side(this);
    const bool useGuiCurve = side.useGuiCurve();

    double keyframeTime;
    ///if the curve is empty make a new keyframe at the current timeline's time
    ///otherwise re-use the time at which the keyframe was set on the first control point
    BezierCPPtr p;
    BezierPtr this_shared = std::dynamic_pointer_cast<Bezier>( shared_from_this() );
    assert(this_shared);
    bool autoKeying = getContext()->isAutoKeyingEnabled();
    bool createdKeyframe = false;
    {
        QMutexLocker l(&itemMutex);
        assert(!_imp->guiFinished);
        if (_imp->guiPoints.empty()) {
            keyframeTime = time;
            createdKeyframe = autoKeying;
        } else {
            keyframeTime = _imp->guiPoints.front()->getKeyframeTime(useGuiCurve, 0);
            if (keyframeTime == std::numeric_limits<int>::max()) {
                keyframeTime = getContext()->getTimelineCurrentTime();
            }
        }

        p = std::make_shared<BezierCP>(this_shared);
        if (autoKeying) {
            p->setPositionAtTime(useGuiCurve, keyframeTime, x, y);
            p->setLeftBezierPointAtTime(useGuiCurve, keyframeTime, x, y);
            p->setRightBezierPointAtTime(useGuiCurve, keyframeTime, x, y);
        } else {
            p->setStaticPosition(useGuiCurve, x, y);
            p->setLeftBezierStaticPosition(useGuiCurve, x, y);
            p->setRightBezierStaticPosition(useGuiCurve, x, y);
        }
        _imp->guiPoints.insert(_imp->guiPoints.end(), p);

        if ( useFeatherPoints() ) {
            BezierCPPtr fp = std::make_shared<FeatherPoint>(this_shared);
            if (autoKeying) {
                fp->setPositionAtTime(useGuiCurve, keyframeTime, x, y);
                fp->setLeftBezierPointAtTime(useGuiCurve, keyframeTime, x, y);
                fp->setRightBezierPointAtTime(useGuiCurve, keyframeTime, x, y);
            } else {
                fp->setStaticPosition(useGuiCurve, x, y);
                fp->setLeftBezierStaticPosition(useGuiCurve, x, y);
                fp->setRightBezierStaticPosition(useGuiCurve, x, y);
            }
            _imp->guiFeatherPoints.insert(_imp->guiFeatherPoints.end(), fp);
        }
        _imp->pointListsEdited();

        // The other points are untouched: the new ones only have to be copied whole.
        BezierCP* newFp = useFeatherPoints() ? _imp->guiFeatherPoints.back().get() : 0;
        if (useGuiCurve) {
            _imp->markGuiDirtyList();
            _imp->markGuiDirtyPoint(p);
            if (newFp) {
                _imp->markGuiDirtyPoint(_imp->guiFeatherPoints.back());
            }
        } else {
            copyInternalPointToGui(p.get(), newFp);
            _imp->copyGuiListsToRenderLists();
        }
        eraseOrientation(false);
        eraseOrientation(true);
    }

    if (!useGuiCurve) {
        invalidateContentHash();
    }

    if (createdKeyframe) {
        Q_EMIT keyframeSet(keyframeTime);
    }
    Q_EMIT controlPointsChanged();

    return p;
} // Bezier::addControlPoint

BezierCPPtr
Bezier::addControlPointAfterIndex(int index,
                                  double t)
{
    ///only called on the main-thread
    assert( QThread::currentThread() == qApp->thread() );

    BezierPtr this_shared = std::dynamic_pointer_cast<Bezier>( shared_from_this() );
    assert(this_shared);

    BezierCPPtr p = std::make_shared<BezierCP>(this_shared);
    BezierCPPtr fp;
    const EditSide side(this);
    const bool useGuiCurve = side.useGuiCurve();

    if ( useFeatherPoints() ) {
        fp = std::make_shared<FeatherPoint>(this_shared);
    }
    // Read before itemMutex: the context's lock is taken around item locks by region-of-definition
    // readers on render threads, so taking it under this item's lock can deadlock with them.
    const int currentTime = getContext()->getTimelineCurrentTime();
    const bool autoKeying = getContext()->isAutoKeyingEnabled();
    {
        QMutexLocker l(&itemMutex);

        if ((index >= (int)_imp->guiPoints.size()) || (index < -1)) {
            throw std::invalid_argument("Spline control point index out of range.");
        }

        ///we set the new control point position to be in the exact position the curve would have at each keyframe
        std::set<double> existingKeyframes;
        _imp->getKeyframeTimes(useGuiCurve, &existingKeyframes);

        BezierCPs::const_iterator prev, next, prevF, nextF;
        if (index == -1) {
            prev = _imp->guiPoints.end();
            if (prev != _imp->guiPoints.begin()) {
                --prev;
            }
            next = _imp->guiPoints.begin();

            if ( useFeatherPoints() ) {
                prevF = _imp->guiFeatherPoints.end();
                if (prevF != _imp->guiFeatherPoints.begin()) {
                    --prevF;
                }
                nextF = _imp->guiFeatherPoints.begin();
            }
        } else {
            prev = _imp->atIndex(index);
            next = prev;
            if (next != _imp->guiPoints.end()) {
                ++next;
            }
            if (_imp->guiFinished && (next == _imp->guiPoints.end())) {
                next = _imp->guiPoints.begin();
            }
            assert(next != _imp->guiPoints.end());

            if ( useFeatherPoints() ) {
                prevF = _imp->guiFeatherPoints.begin();
                std::advance(prevF, index);
                nextF = prevF;
                if (nextF != _imp->guiFeatherPoints.end()) {
                    ++nextF;
                }
                if (_imp->guiFinished && (nextF == _imp->guiFeatherPoints.end())) {
                    nextF = _imp->guiFeatherPoints.begin();
                }
            }
        }


        for (std::set<double>::iterator it = existingKeyframes.begin(); it != existingKeyframes.end(); ++it) {
            Point p0, p1, p2, p3;
            (*prev)->getPositionAtTime(useGuiCurve, *it, ViewIdx(0), &p0.x, &p0.y);
            (*prev)->getRightBezierPointAtTime(useGuiCurve, *it, ViewIdx(0), &p1.x, &p1.y);
            (*next)->getPositionAtTime(useGuiCurve, *it, ViewIdx(0), &p3.x, &p3.y);
            (*next)->getLeftBezierPointAtTime(useGuiCurve, *it, ViewIdx(0), &p2.x, &p2.y);

            Point p0f;
            Point p1f;
            if (useFeatherPoints() && prevF != _imp->guiFeatherPoints.end() && *prevF) {
                (*prevF)->getPositionAtTime(useGuiCurve, *it, ViewIdx(0), &p0f.x, &p0f.y);
                (*prevF)->getRightBezierPointAtTime(useGuiCurve, *it, ViewIdx(0), &p1f.x, &p1f.y);
            } else {
                p0f = p0;
                p1f = p1;
            }
            Point p2f;
            Point p3f;
            if (useFeatherPoints() && nextF != _imp->guiFeatherPoints.end() && *nextF) {
                (*nextF)->getPositionAtTime(useGuiCurve, *it, ViewIdx(0), &p3f.x, &p3f.y);
                (*nextF)->getLeftBezierPointAtTime(useGuiCurve, *it, ViewIdx(0), &p2f.x, &p2f.y);
            } else {
                p2f = p2;
                p3f = p3;
            }

            Point dest;
            Point p0p1, p1p2, p2p3, p0p1_p1p2, p1p2_p2p3;
            bezierFullPoint(p0, p1, p2, p3, t, &p0p1, &p1p2, &p2p3, &p0p1_p1p2, &p1p2_p2p3, &dest);

            Point destf;
            Point p0p1f, p1p2f, p2p3f, p0p1_p1p2f, p1p2_p2p3f;
            bezierFullPoint(p0f, p1f, p2f, p3f, t, &p0p1f, &p1p2f, &p2p3f, &p0p1_p1p2f, &p1p2_p2p3f, &destf);

            //update prev and next inner control points
            (*prev)->setRightBezierPointAtTime(useGuiCurve, *it, p0p1.x, p0p1.y);
            (*next)->setLeftBezierPointAtTime(useGuiCurve, *it, p2p3.x, p2p3.y);

            if ( useFeatherPoints() ) {
                if (prevF != _imp->guiFeatherPoints.end() && *prevF) {
                    (*prevF)->setRightBezierPointAtTime(useGuiCurve, *it, p0p1f.x, p0p1f.y);
                }
                if (nextF != _imp->guiFeatherPoints.end() && *nextF) {
                    (*nextF)->setLeftBezierPointAtTime(useGuiCurve, *it, p2p3f.x, p2p3f.y);
                }
            }


            p->setPositionAtTime(useGuiCurve, *it, dest.x, dest.y);
            ///The left control point of p is p0p1_p1p2 and the right control point is p1p2_p2p3
            p->setLeftBezierPointAtTime(useGuiCurve, *it, p0p1_p1p2.x, p0p1_p1p2.y);
            p->setRightBezierPointAtTime(useGuiCurve, *it, p1p2_p2p3.x, p1p2_p2p3.y);

            if ( useFeatherPoints() ) {
                fp->setPositionAtTime(useGuiCurve, *it, destf.x, destf.y);
                fp->setLeftBezierPointAtTime(useGuiCurve, *it, p0p1_p1p2f.x, p0p1_p1p2f.y);
                fp->setRightBezierPointAtTime(useGuiCurve, *it, p1p2_p2p3f.x, p1p2_p2p3f.y);
            }
        }

        ///if there's no keyframes
        if ( existingKeyframes.empty() ) {
            Point p0, p1, p2, p3;

            (*prev)->getPositionAtTime(useGuiCurve, 0, ViewIdx(0), &p0.x, &p0.y);
            (*prev)->getRightBezierPointAtTime(useGuiCurve, 0, ViewIdx(0), &p1.x, &p1.y);
            (*next)->getPositionAtTime(useGuiCurve, 0, ViewIdx(0), &p3.x, &p3.y);
            (*next)->getLeftBezierPointAtTime(useGuiCurve, 0, ViewIdx(0), &p2.x, &p2.y);


            Point dest;
            Point p0p1, p1p2, p2p3, p0p1_p1p2, p1p2_p2p3;
            bezierFullPoint(p0, p1, p2, p3, t, &p0p1, &p1p2, &p2p3, &p0p1_p1p2, &p1p2_p2p3, &dest);

            //update prev and next inner control points
            (*prev)->setRightBezierStaticPosition(useGuiCurve, p0p1.x, p0p1.y);
            (*next)->setLeftBezierStaticPosition(useGuiCurve, p2p3.x, p2p3.y);

            if ( useFeatherPoints() ) {
                (*prevF)->setRightBezierStaticPosition(useGuiCurve, p0p1.x, p0p1.y);
                (*nextF)->setLeftBezierStaticPosition(useGuiCurve, p2p3.x, p2p3.y);
            }

            p->setStaticPosition(useGuiCurve, dest.x, dest.y);
            ///The left control point of p is p0p1_p1p2 and the right control point is p1p2_p2p3
            p->setLeftBezierStaticPosition(useGuiCurve, p0p1_p1p2.x, p0p1_p1p2.y);
            p->setRightBezierStaticPosition(useGuiCurve, p1p2_p2p3.x, p1p2_p2p3.y);

            if ( useFeatherPoints() ) {
                fp->setStaticPosition(useGuiCurve, dest.x, dest.y);
                fp->setLeftBezierStaticPosition(useGuiCurve, p0p1_p1p2.x, p0p1_p1p2.y);
                fp->setRightBezierStaticPosition(useGuiCurve, p1p2_p2p3.x, p1p2_p2p3.y);
            }
        }

        ////Insert the point into the container
        if (index != -1) {
            BezierCPs::iterator it = _imp->guiPoints.begin();
            ///it will point at the element right after index
            std::advance(it, index + 1);
            _imp->guiPoints.insert(it, p);

            if ( useFeatherPoints() ) {
                ///insert the feather point
                BezierCPs::iterator itF = _imp->guiFeatherPoints.begin();
                std::advance(itF, index + 1);
                _imp->guiFeatherPoints.insert(itF, fp);
            }
        } else {
            _imp->guiPoints.push_front(p);
            if ( useFeatherPoints() ) {
                _imp->guiFeatherPoints.push_front(fp);
            }
        }
        _imp->pointListsEdited();

        // The new point and the tangents of its neighbours changed at every keyframe.
        std::list<BezierCPPtr> changed;
        changed.push_back(p);
        changed.push_back(*prev);
        changed.push_back(*next);
        if (useFeatherPoints()) {
            changed.push_back(fp);
            if ((prevF != _imp->guiFeatherPoints.end()) && *prevF) {
                changed.push_back(*prevF);
            }
            if ((nextF != _imp->guiFeatherPoints.end()) && *nextF) {
                changed.push_back(*nextF);
            }
        }

        /// If auto-keying is enabled, set a new keyframe
        bool keyedAllPoints = false;
        if (autoKeying && !_imp->hasKeyframeAtTime(useGuiCurve, currentTime)) {
            keyedAllPoints = !_imp->hasKeyframeAtTime(true, currentTime);
            l.unlock();
            setKeyframeInternal(currentTime, useGuiCurve);
            l.relock();
        }

        for (std::list<BezierCPPtr>::iterator it = changed.begin(); it != changed.end(); ++it) {
            if (useGuiCurve) {
                _imp->markGuiDirtyPoint(*it);
            } else {
                copyInternalPointToGui(it->get(), 0);
            }
        }
        if (keyedAllPoints) {
            if (useGuiCurve) {
                _imp->markGuiDirtyAtTime(currentTime);
            } else {
                copyInternalPointsToGuiAtTime(currentTime);
            }
        }
        if (useGuiCurve) {
            _imp->markGuiDirtyList();
        } else {
            _imp->copyGuiListsToRenderLists();
        }
        eraseOrientation(false);
        eraseOrientation(true);
    }

    if (!useGuiCurve) {
        invalidateContentHash();
    }

    RotoCurveContextPtr context = getContext();
    if (context) {
        context->onControlPointInserted(this_shared, index, t);
    }
    Q_EMIT controlPointsChanged();

    return p;
} // addControlPointAfterIndex

int
Bezier::getControlPointsCount(bool useGuiCurve) const
{
    QMutexLocker l(&itemMutex);

    return (int)_imp->pointsFor(useGuiCurve).size();
}

int
Bezier::isPointOnCurve(double x,
                       double y,
                       double distance,
                       double* t,
                       bool* feather,
                       OverlayHitLookups* lookups) const
{
    ///only called on the main-thread
    assert( QThread::currentThread() == qApp->thread() );

    double time = getContext()->getTimelineCurrentTime();
    Transform::Matrix3x3 transform;
    RectD bbox;
    if (getCachedOverlayBBox(time, &transform, &bbox, lookups) && overlayBBoxMisses(bbox, x, y, distance)) {
        return -1;
    }

    QMutexLocker l(&itemMutex);

    ///special case: if the curve has only 1 control point, just check if the point
    ///is nearby that sole control point
    if (_imp->guiPoints.size() == 1) {
        const BezierCPPtr& cp = _imp->guiPoints.front();
        if ( isPointCloseTo(true, time, ViewIdx(0), *cp, x, y, transform, distance) ) {
            *feather = false;

            return 0;
        } else {
            if ( useFeatherPoints() ) {
                ///do the same with the feather points
                const BezierCPPtr& fp = _imp->guiFeatherPoints.front();
                if ( isPointCloseTo(true, time, ViewIdx(0), *fp, x, y, transform, distance) ) {
                    *feather = true;

                    return 0;
                }
            }
        }

        return -1;
    }

    ///For each segment find out if the point lies on the bezier
    int index = 0;
    bool useFeather = useFeatherPoints();

    assert(_imp->guiFeatherPoints.size() == _imp->guiPoints.size() || !useFeather);

    BezierCPs::const_iterator fp = _imp->guiFeatherPoints.begin();
    for (BezierCPs::const_iterator it = _imp->guiPoints.begin(); it != _imp->guiPoints.end(); ++it, ++index) {
        BezierCPs::const_iterator next = it;
        BezierCPs::const_iterator nextFp = fp;

        if (useFeather && (nextFp != _imp->guiFeatherPoints.end())) {
            ++nextFp;
        }
        if (next != _imp->guiPoints.end()) {
            ++next;
        }
        if (next == _imp->guiPoints.end()) {
            if (!_imp->guiFinished) {
                return -1;
            } else {
                next = _imp->guiPoints.begin();
                if (useFeather) {
                    nextFp = _imp->guiFeatherPoints.begin();
                }
            }
        }
        if ( bezierSegmentMeetsPoint(true, *(*it), *(*next), transform, time, ViewIdx(0), x, y, distance, t) ) {
            *feather = false;

            return index;
        }

        if ( useFeather && bezierSegmentMeetsPoint(true, **fp, **nextFp, transform, time, ViewIdx(0), x, y, distance, t) ) {
            *feather = true;

            return index;
        }
        if (useFeather) {
            ++fp;
        }
    }

    return -1;
} // isPointOnCurve

void
Bezier::setCurveFinished(bool finished)
{
    ///only called on the main-thread
    assert( QThread::currentThread() == qApp->thread() );

    bool changed = false;
    bool useGuiCurve = true;
    {
        const EditSide side(this);
        useGuiCurve = side.useGuiCurve();
        if (!_imp->guiIsOpenBezier) {
            QMutexLocker l(&itemMutex);
            changed = (_imp->guiFinished != finished);
            _imp->guiFinished = finished;
            if (!useGuiCurve) {
                _imp->finished = finished;
            }
        }
    }
    if (changed && useGuiCurve) {
        _imp->markGuiDirtyList();
    }

    resetTransformCenter();

    if (!useGuiCurve) {
        invalidateContentHash();
    }
    invalidatePolygonOrientation();

    RotoCurveContextPtr context = getContext();
    if (changed && context) {
        context->onCurveFinishedChanged(std::dynamic_pointer_cast<Bezier>(shared_from_this()));
    }
}

bool
Bezier::isCurveFinished(bool useGuiCurve) const
{
    QMutexLocker l(&itemMutex);

    return _imp->finishedFor(useGuiCurve);
}

void
Bezier::removeControlPointByIndex(int index)
{
    ///only called on the main-thread
    assert( QThread::currentThread() == qApp->thread() );

    RotoCurveContextPtr context = getContext();
    if (context) {
        context->onControlPointAboutToBeRemoved(std::dynamic_pointer_cast<Bezier>(shared_from_this()), index);
    }

    bool useGuiCurve = true;
    {
        const EditSide side(this);
        useGuiCurve = side.useGuiCurve();
        QMutexLocker l(&itemMutex);
        BezierCPs::iterator it;
        try {
            it = _imp->atIndex(index);
        } catch (...) {
            ///attempt to remove an unexsiting point
            return;
        }

        _imp->guiPoints.erase(it);

        if (useFeatherPoints() && (index < (int)_imp->guiFeatherPoints.size())) {
            BezierCPs::iterator itF = _imp->guiFeatherPoints.begin();
            std::advance(itF, index);
            _imp->guiFeatherPoints.erase(itF);
        }
        _imp->pointListsEdited();
        if (!useGuiCurve) {
            _imp->copyGuiListsToRenderLists();
        }
    }

    if (useGuiCurve) {
        _imp->markGuiDirtyList();
    } else {
        invalidateContentHash();
    }
    invalidatePolygonOrientation();

    Q_EMIT controlPointRemoved();
    Q_EMIT controlPointsChanged();
}

void
Bezier::movePointByIndexInternal(bool useGuiCurve,
                                 int index,
                                 double time,
                                 double dx,
                                 double dy,
                                 bool onlyFeather)
{
    ///only called on the main-thread
    assert( QThread::currentThread() == qApp->thread() );

    if (refusesBoundedRipple(getControlPointAtIndex(index).get())) {
        return;
    }

    const RippleEditKeys ripple = getContext()->getRippleEditKeys();
    bool rippleEdit = ripple.enabled;
    bool autoKeying = getContext()->isAutoKeyingEnabled();
    bool fLinkEnabled = ( onlyFeather ? true : getContext()->isFeatherLinkEnabled() );
    bool keySet = false;
    bool keyedAllPoints = false;
    BezierCPPtr editedCp, editedFp;
    Transform::Matrix3x3 trans, invTrans;
    getTransformAtTime(time, &trans);
    invTrans = Transform::matInverse(trans);

    {
        QMutexLocker l(&itemMutex);
        Transform::Point3D p, left, right;
        p.z = left.z = right.z = 1;

        BezierCPPtr cp;
        bool isOnKeyframe = false;
        if (!onlyFeather) {
            BezierCPs::iterator it = _imp->guiPoints.begin();
            if ((index < 0) || (index >= (int)_imp->guiPoints.size())) {
                throw std::runtime_error("invalid index");
            }
            std::advance(it, index);
            assert(it != _imp->guiPoints.end());
            cp = *it;
            cp->getPositionAtTime(useGuiCurve, time, ViewIdx(0), &p.x, &p.y);
            isOnKeyframe |= cp->getLeftBezierPointAtTime(useGuiCurve, time, ViewIdx(0), &left.x, &left.y);
            cp->getRightBezierPointAtTime(useGuiCurve, time, ViewIdx(0), &right.x, &right.y);

            p = Transform::matApplyProjected(trans, p);
            left = Transform::matApplyProjected(trans, left);
            right = Transform::matApplyProjected(trans, right);

            p.x += dx;
            p.y += dy;
            left.x += dx;
            left.y += dy;
            right.x += dx;
            right.y += dy;
        }

        bool useFeather = useFeatherPoints();
        Transform::Point3D pF, leftF, rightF;
        pF.z = leftF.z = rightF.z = 1;
        BezierCPPtr fp;
        if (useFeather) {
            BezierCPs::iterator itF = _imp->guiFeatherPoints.begin();
            std::advance(itF, index);
            assert(itF != _imp->guiFeatherPoints.end());
            fp = *itF;
            fp->getPositionAtTime(useGuiCurve, time, ViewIdx(0), &pF.x, &pF.y);
            isOnKeyframe |= fp->getLeftBezierPointAtTime(useGuiCurve, time, ViewIdx(0), &leftF.x, &leftF.y);
            fp->getRightBezierPointAtTime(useGuiCurve, time, ViewIdx(0), &rightF.x, &rightF.y);

            pF = Transform::matApplyProjected(trans, pF);
            rightF = Transform::matApplyProjected(trans, rightF);
            leftF = Transform::matApplyProjected(trans, leftF);

            pF.x += dx;
            pF.y += dy;
            leftF.x += dx;
            leftF.y += dy;
            rightF.x += dx;
            rightF.y += dy;
        }

        bool moveFeather = ( fLinkEnabled || ( useFeather && fp && cp->equalsAtTime(useGuiCurve, time, ViewIdx(0), *fp) ) );


        if ( !onlyFeather && (autoKeying || isOnKeyframe) ) {
            p = Transform::matApplyProjected(invTrans, p);
            right = Transform::matApplyProjected(invTrans, right);
            left = Transform::matApplyProjected(invTrans, left);

            assert(cp);
            cp->setPositionAtTime(useGuiCurve, time, p.x, p.y );
            cp->setLeftBezierPointAtTime(useGuiCurve, time, left.x, left.y);
            cp->setRightBezierPointAtTime(useGuiCurve, time, right.x, right.y);
            if (!isOnKeyframe) {
                keySet = true;
            }
        }

        if (moveFeather && useFeather) {
            if (autoKeying || isOnKeyframe) {
                assert(fp);

                pF = Transform::matApplyProjected(invTrans, pF);
                rightF = Transform::matApplyProjected(invTrans, rightF);
                leftF = Transform::matApplyProjected(invTrans, leftF);

                fp->setPositionAtTime(useGuiCurve, time, pF.x, pF.y);
                fp->setLeftBezierPointAtTime(useGuiCurve, time, leftF.x, leftF.y);
                fp->setRightBezierPointAtTime(useGuiCurve, time, rightF.x, rightF.y);
            }
        }

        if (rippleEdit) {
            std::set<double> keyframes;
            _imp->getKeyframeTimes(useGuiCurve, &keyframes);
            for (std::set<double>::iterator it2 = keyframes.begin(); it2 != keyframes.end(); ++it2) {
                if ((*it2 == time) || !ripple.includes(*it2, time)) {
                    continue;
                }
                // A linked point's offsets already hold at every time.
                if (!onlyFeather && !cp->isLinkedToTrack()) {
                    assert(cp);
                    cp->getPositionAtTime(useGuiCurve, *it2, ViewIdx(0), &p.x, &p.y);
                    cp->getLeftBezierPointAtTime(useGuiCurve, *it2, ViewIdx(0), &left.x, &left.y);
                    cp->getRightBezierPointAtTime(useGuiCurve, *it2, ViewIdx(0), &right.x, &right.y);

                    p = Transform::matApplyProjected(trans, p);
                    left = Transform::matApplyProjected(trans, left);
                    right = Transform::matApplyProjected(trans, right);

                    p.x += dx;
                    p.y += dy;
                    left.x += dx;
                    left.y += dy;
                    right.x += dx;
                    right.y += dy;

                    p = Transform::matApplyProjected(invTrans, p);
                    right = Transform::matApplyProjected(invTrans, right);
                    left = Transform::matApplyProjected(invTrans, left);

                    cp->setPositionAtTime(useGuiCurve, *it2, p.x, p.y );
                    cp->setLeftBezierPointAtTime(useGuiCurve, *it2, left.x, left.y);
                    cp->setRightBezierPointAtTime(useGuiCurve, *it2, right.x, right.y);
                }
                if (moveFeather && useFeather && !fp->isLinkedToTrack()) {
                    assert(fp);
                    fp->getPositionAtTime(useGuiCurve, *it2, ViewIdx(0), &pF.x, &pF.y);
                    fp->getLeftBezierPointAtTime(useGuiCurve, *it2, ViewIdx(0), &leftF.x, &leftF.y);
                    fp->getRightBezierPointAtTime(useGuiCurve, *it2, ViewIdx(0), &rightF.x, &rightF.y);

                    pF = Transform::matApplyProjected(trans, pF);
                    rightF = Transform::matApplyProjected(trans, rightF);
                    leftF = Transform::matApplyProjected(trans, leftF);

                    pF.x += dx;
                    pF.y += dy;
                    leftF.x += dx;
                    leftF.y += dy;
                    rightF.x += dx;
                    rightF.y += dy;

                    pF = Transform::matApplyProjected(invTrans, pF);
                    rightF = Transform::matApplyProjected(invTrans, rightF);
                    leftF = Transform::matApplyProjected(invTrans, leftF);

                    fp->setPositionAtTime(useGuiCurve, *it2, pF.x, pF.y);
                    fp->setLeftBezierPointAtTime(useGuiCurve, *it2, leftF.x, leftF.y);
                    fp->setRightBezierPointAtTime(useGuiCurve, *it2, rightF.x, rightF.y);
                }
            }
        }
        editedCp = cp;
        editedFp = fp;
        keyedAllPoints = autoKeying && !_imp->hasKeyframeAtTime(true, time);
    }

    invalidateContentHash();
    invalidatePolygonOrientation(useGuiCurve, time);
    if (autoKeying) {
        setKeyframeInternal(time, useGuiCurve);
    }
    syncGuiAfterEdit(useGuiCurve, editedCp, editedFp, time, rippleEdit, keyedAllPoints);
    if (keySet) {
        Q_EMIT keyframeSet(time);
    }
} // movePointByIndexInternal

void
Bezier::setPointByIndexInternal(bool useGuiCurve,
                                int index,
                                double time,
                                double x,
                                double y)
{
    ///only called on the main-thread
    assert( QThread::currentThread() == qApp->thread() );

    Transform::Matrix3x3 trans, invTrans;
    getTransformAtTime(time, &trans);
    invTrans = Transform::matInverse(trans);


    double dx, dy;

    {
        QMutexLocker l(&itemMutex);
        Transform::Point3D p(0., 0., 1.);
        Transform::Point3D left(0., 0., 1.);
        Transform::Point3D right(0., 0., 1.);
        BezierCPPtr cp;
        BezierCPs::const_iterator it = _imp->atIndex(index);
        assert(it != _imp->guiPoints.end());
        cp = *it;
        cp->getPositionAtTime(useGuiCurve, time, ViewIdx(0), &p.x, &p.y);
        cp->getLeftBezierPointAtTime(useGuiCurve, time, ViewIdx(0), &left.x, &left.y);
        cp->getRightBezierPointAtTime(useGuiCurve, time, ViewIdx(0), &right.x, &right.y);

        p = Transform::matApplyProjected(trans, p);
        left = Transform::matApplyProjected(trans, left);
        right = Transform::matApplyProjected(trans, right);

        dx = x - p.x;
        dy = y - p.y;
    }

    movePointByIndexInternal(useGuiCurve, index, time, dx, dy, false);
} // setPointByIndexInternal

void
Bezier::movePointByIndex(int index,
                         double time,
                         double dx,
                         double dy)
{
    const EditSide side(this);
    const bool useGuiCurve = side.useGuiCurve();

    movePointByIndexInternal(useGuiCurve, index, time, dx, dy, false);
} // movePointByIndex

void
Bezier::setPointByIndex(int index,
                        double time,
                        double x,
                        double y)
{
    const EditSide side(this);
    const bool useGuiCurve = side.useGuiCurve();

    setPointByIndexInternal(useGuiCurve, index, time, x, y);
} // setPointByIndex

void
Bezier::moveFeatherByIndex(int index,
                           double time,
                           double dx,
                           double dy)
{
    const EditSide side(this);
    const bool useGuiCurve = side.useGuiCurve();

    movePointByIndexInternal(useGuiCurve, index, time, dx, dy, true);
} // moveFeatherByIndex

void
Bezier::scaleFeatherTangentsByIndex(int index,
                                    double time,
                                    double leftScale,
                                    double rightScale)
{
    /// only called on the main-thread
    assert(QThread::currentThread() == qApp->thread());
    if ((leftScale == 1.) && (rightScale == 1.)) {
        return;
    }
    if (refusesBoundedRipple(getControlPointAtIndex(index).get())) {
        return;
    }
    const EditSide side(this);
    const bool useGuiCurve = side.useGuiCurve();
    bool autoKeying = getContext()->isAutoKeyingEnabled();
    const RippleEditKeys ripple = getContext()->getRippleEditKeys();
    bool keySet = false;
    bool keyedAllPoints = false;
    BezierCPPtr editedFp;

    {
        QMutexLocker l(&itemMutex);
        if (!useFeatherPoints() || (index < 0) || (index >= (int)_imp->guiFeatherPoints.size())) {
            return;
        }
        BezierCPs::iterator it = _imp->guiFeatherPoints.begin();
        std::advance(it, index);
        editedFp = *it;

        std::set<double> times;
        double x, y, lx, ly, rx, ry;
        editedFp->getPositionAtTime(useGuiCurve, time, ViewIdx(0), &x, &y);
        bool isOnKeyframe = editedFp->getLeftBezierPointAtTime(useGuiCurve, time, ViewIdx(0), &lx, &ly);
        if (autoKeying || isOnKeyframe) {
            times.insert(time);
            if (!isOnKeyframe) {
                keySet = true;
            }
        }
        if (ripple.enabled) {
            std::set<double> keyframes;
            _imp->getKeyframeTimes(useGuiCurve, &keyframes);
            for (std::set<double>::iterator k = keyframes.begin(); k != keyframes.end(); ++k) {
                if ((*k != time) && ripple.includes(*k, time)) {
                    times.insert(*k);
                }
            }
        }
        for (std::set<double>::iterator t = times.begin(); t != times.end(); ++t) {
            editedFp->getPositionAtTime(useGuiCurve, *t, ViewIdx(0), &x, &y);
            editedFp->getLeftBezierPointAtTime(useGuiCurve, *t, ViewIdx(0), &lx, &ly);
            editedFp->getRightBezierPointAtTime(useGuiCurve, *t, ViewIdx(0), &rx, &ry);
            editedFp->setLeftBezierPointAtTime(useGuiCurve, *t, x + (lx - x) * leftScale, y + (ly - y) * leftScale);
            editedFp->setRightBezierPointAtTime(useGuiCurve, *t, x + (rx - x) * rightScale, y + (ry - y) * rightScale);
        }
        keyedAllPoints = autoKeying && !_imp->hasKeyframeAtTime(true, time);
    }

    invalidateContentHash();
    invalidatePolygonOrientation(useGuiCurve, time);
    if (autoKeying) {
        setKeyframeInternal(time, useGuiCurve);
    }
    syncGuiAfterEdit(useGuiCurve, BezierCPPtr(), editedFp, time, ripple.enabled, keyedAllPoints);
    if (keySet) {
        Q_EMIT keyframeSet(time);
    }
} // scaleFeatherTangentsByIndex

void
Bezier::moveBezierPointInternal(BezierCP* cpParam,
                                BezierCP* fpParam,
                                int index,
                                double time,
                                double lx,
                                double ly,
                                double rx,
                                double ry,
                                double flx,
                                double fly,
                                double frx,
                                double fry,
                                bool isLeft,
                                bool moveBoth,
                                bool breakTangents,
                                bool onlyFeather)
{
    ///only called on the main-thread
    assert( QThread::currentThread() == qApp->thread() );

    if (refusesBoundedRipple(cpParam ? cpParam : (fpParam ? fpParam : getControlPointAtIndex(index).get()))) {
        return;
    }

    bool autoKeying = getContext()->isAutoKeyingEnabled();
    bool featherLink = getContext()->isFeatherLinkEnabled();
    const RippleEditKeys ripple = getContext()->getRippleEditKeys();
    bool rippleEdit = ripple.enabled;
    Transform::Matrix3x3 trans, invTrans;
    getTransformAtTime(time, &trans);
    invTrans = Transform::matInverse(trans);

    const EditSide side(this);
    const bool useGuiCurve = side.useGuiCurve();

    bool keySet = false;
    bool keyedAllPoints = false;
    BezierCPPtr editedCp, editedFp;
    {
        QMutexLocker l(&itemMutex);
        BezierCP* cp = 0;
        BezierCP* fp = 0;
        bool moveControlPoint = !onlyFeather;
        if (cpParam) {
            cp = cpParam;
        } else {
            BezierCPs::iterator cpIt = _imp->guiPoints.begin();
            std::advance(cpIt, index);
            assert(cpIt != _imp->guiPoints.end());
            cp = cpIt->get();
            assert(cp);
        }

        if (fpParam) {
            fp = fpParam;
        } else {
            BezierCPs::iterator fpIt = _imp->guiFeatherPoints.begin();
            std::advance(fpIt, index);
            assert(fpIt != _imp->guiFeatherPoints.end());
            fp = fpIt->get();
            assert(fp);
        }

        // A broken point stays broken until Smooth is applied.
        breakTangents = breakTangents || cp->getBroken() || (fp && fp->getBroken());

        bool isOnKeyframe = false;
        Transform::Point3D left, right;
        left.z = right.z = 1;
        if (isLeft || moveBoth) {
            isOnKeyframe = (cp)->getLeftBezierPointAtTime(useGuiCurve, time, ViewIdx(0), &left.x, &left.y);
            left = Transform::matApplyProjected(trans, left);
        }
        if (!isLeft || moveBoth) {
            isOnKeyframe = (cp)->getRightBezierPointAtTime(useGuiCurve, time, ViewIdx(0), &right.x, &right.y);
            right = Transform::matApplyProjected(trans, right);
        }

        // Move the feather point if feather link is enabled
        bool moveFeather = (onlyFeather || featherLink) && fp;
        Transform::Point3D leftF, rightF;
        leftF.z = rightF.z = 1;
        if (useFeatherPoints() && fp) {
            if (isLeft || moveBoth) {
                (fp)->getLeftBezierPointAtTime(useGuiCurve, time, ViewIdx(0), &leftF.x, &leftF.y);
                leftF = Transform::matApplyProjected(trans, leftF);

                // Move the feather point if it is identical to the control point
                if ( (left.x == leftF.x) && (left.y == leftF.y) ) {
                    moveFeather = true;
                }
            }
            if (!isLeft || moveBoth) {
                (fp)->getRightBezierPointAtTime(useGuiCurve, time, ViewIdx(0), &rightF.x, &rightF.y);
                rightF = Transform::matApplyProjected(trans, rightF);

                // Move the feather point if it is identical to the control point
                if ( (right.x == rightF.x) && (right.y == rightF.y) ) {
                    moveFeather = true;
                }
            }
        }

        if (autoKeying || isOnKeyframe) {
            if (moveControlPoint) {
                if (isLeft || moveBoth) {
                    left.x += lx;
                    left.y += ly;
                    left = Transform::matApplyProjected(invTrans, left);
                    (cp)->setLeftBezierPointAtTime(useGuiCurve, time, left.x, left.y);
                }
                if (!isLeft || moveBoth) {
                    right.x += rx;
                    right.y += ry;
                    right = Transform::matApplyProjected(invTrans, right);
                    (cp)->setRightBezierPointAtTime(useGuiCurve, time, right.x, right.y);
                }
                (cp)->setBroken(useGuiCurve, breakTangents);
            }
            if ( moveFeather && useFeatherPoints() ) {
                if (isLeft || moveBoth) {
                    leftF.x += flx;
                    leftF.y += fly;
                    leftF = Transform::matApplyProjected(invTrans, leftF);
                    (fp)->setLeftBezierPointAtTime(useGuiCurve, time, leftF.x, leftF.y);
                }
                if (!isLeft || moveBoth) {
                    rightF.x += frx;
                    rightF.y += fry;
                    rightF = Transform::matApplyProjected(invTrans, rightF);
                    (fp)->setRightBezierPointAtTime(useGuiCurve, time, rightF.x, rightF.y);
                }
                (fp)->setBroken(useGuiCurve, breakTangents);
            }
            if (!isOnKeyframe) {
                keySet = true;
            }
        } else {
            ///this function is called when building a new bezier we must
            ///move the static position if there is no keyframe, otherwise the
            ///curve would never be built
            if (moveControlPoint) {
                if (isLeft || moveBoth) {
                    left.x += lx;
                    left.y += ly;
                    left = Transform::matApplyProjected(invTrans, left);
                    (cp)->setLeftBezierStaticPosition(useGuiCurve, left.x, left.y);
                }
                if (!isLeft || moveBoth) {
                    right.x += rx;
                    right.y += ry;
                    right = Transform::matApplyProjected(invTrans, right);
                    (cp)->setRightBezierStaticPosition(useGuiCurve, right.x, right.y);
                }
                (cp)->setBroken(useGuiCurve, breakTangents);
            }
            if ( moveFeather && useFeatherPoints() ) {
                if (isLeft || moveBoth) {
                    leftF.x += flx;
                    leftF.y += fly;
                    leftF = Transform::matApplyProjected(invTrans, leftF);
                    (fp)->setLeftBezierStaticPosition(useGuiCurve, leftF.x, leftF.y);
                }
                if (!isLeft || moveBoth) {
                    rightF.x += frx;
                    rightF.y += fry;
                    rightF = Transform::matApplyProjected(invTrans, rightF);
                    (fp)->setRightBezierStaticPosition(useGuiCurve, rightF.x, rightF.y);
                }
                (fp)->setBroken(useGuiCurve, breakTangents);
            }
        }

        if (rippleEdit) {
            std::set<double> keyframes;
            _imp->getKeyframeTimes(useGuiCurve, &keyframes);
            for (std::set<double>::iterator it2 = keyframes.begin(); it2 != keyframes.end(); ++it2) {
                if ((*it2 == time) || !ripple.includes(*it2, time)) {
                    continue;
                }

                if (isLeft || moveBoth) {
                    if (moveControlPoint && !cp->isLinkedToTrack()) {
                        (cp)->getLeftBezierPointAtTime(useGuiCurve, *it2, ViewIdx(0), &left.x, &left.y);
                        left = Transform::matApplyProjected(trans, left);
                        left.x += lx; left.y += ly;
                        left = Transform::matApplyProjected(invTrans, left);
                        (cp)->setLeftBezierPointAtTime(useGuiCurve, *it2, left.x, left.y);
                        (cp)->setBroken(useGuiCurve, breakTangents);
                    }
                    if (moveFeather && useFeatherPoints() && !fp->isLinkedToTrack()) {
                        (fp)->getLeftBezierPointAtTime(useGuiCurve, *it2, ViewIdx(0), &leftF.x, &leftF.y);
                        leftF = Transform::matApplyProjected(trans, leftF);
                        leftF.x += flx; leftF.y += fly;
                        leftF = Transform::matApplyProjected(invTrans, leftF);
                        (fp)->setLeftBezierPointAtTime(useGuiCurve, *it2, leftF.x, leftF.y);
                        (fp)->setBroken(useGuiCurve, breakTangents);
                    }
                } else {
                    if (moveControlPoint && !cp->isLinkedToTrack()) {
                        (cp)->getRightBezierPointAtTime(useGuiCurve, *it2, ViewIdx(0), &right.x, &right.y);
                        right = Transform::matApplyProjected(trans, right);
                        right.x += rx; right.y += ry;
                        right = Transform::matApplyProjected(invTrans, right);
                        (cp)->setRightBezierPointAtTime(useGuiCurve, *it2, right.x, right.y);
                        (cp)->setBroken(useGuiCurve, breakTangents);
                    }
                    if (moveFeather && useFeatherPoints() && !fp->isLinkedToTrack()) {
                        (fp)->getRightBezierPointAtTime(useGuiCurve, *it2, ViewIdx(0), &rightF.x, &rightF.y);
                        rightF = Transform::matApplyProjected(trans, rightF);
                        rightF.x += frx; rightF.y += fry;
                        rightF = Transform::matApplyProjected(invTrans, rightF);
                        (fp)->setRightBezierPointAtTime(useGuiCurve, *it2, rightF.x, rightF.y);
                        (fp)->setBroken(useGuiCurve, breakTangents);
                    }
                }
            }
        }
        editedCp = _imp->findOwnedPoint(cp);
        editedFp = _imp->findOwnedPoint(fp);
        keyedAllPoints = autoKeying && !_imp->hasKeyframeAtTime(true, time);
    }

    invalidateContentHash();
    invalidatePolygonOrientation(useGuiCurve, time);
    if (autoKeying) {
        setKeyframeInternal(time, useGuiCurve);
    }
    syncGuiAfterEdit(useGuiCurve, editedCp, editedFp, time, rippleEdit, keyedAllPoints);
    if (keySet) {
        Q_EMIT keyframeSet(time);
    }
} // moveBezierPointInternal

void
Bezier::moveLeftBezierPoint(int index,
                            double time,
                            double dx,
                            double dy)
{
    moveBezierPointInternal(NULL, NULL, index, time, dx, dy, 0, 0, dx, dy, 0, 0, true, false, false, false);
} // moveLeftBezierPoint

void
Bezier::moveRightBezierPoint(int index,
                             double time,
                             double dx,
                             double dy)
{
    moveBezierPointInternal(NULL, NULL, index, time, 0, 0, dx, dy, 0, 0, dx, dy, false, false, false, false);
} // moveRightBezierPoint

void
Bezier::movePointLeftAndRightIndex(BezierCP & cp,
                                   BezierCP & fp,
                                   double time,
                                   double lx,
                                   double ly,
                                   double rx,
                                   double ry,
                                   double flx,
                                   double fly,
                                   double frx,
                                   double fry,
                                   bool breakTangents,
                                   bool onlyFeather)
{
    moveBezierPointInternal(&cp, &fp, -1, time, lx, ly, rx, ry, flx, fly, frx, fry, false, true, breakTangents, onlyFeather);
}

void
Bezier::setPointAtIndexInternal(bool setLeft,
                                bool setRight,
                                bool setPoint,
                                bool feather,
                                bool featherAndCp,
                                int index,
                                double time,
                                double x,
                                double y,
                                double lx,
                                double ly,
                                double rx,
                                double ry)
{
    ///only called on the main-thread
    assert( QThread::currentThread() == qApp->thread() );
    if (refusesBoundedRipple(getControlPointAtIndex(index).get())) {
        return;
    }
    bool autoKeying = getContext()->isAutoKeyingEnabled();
    const RippleEditKeys ripple = getContext()->getRippleEditKeys();
    bool rippleEdit = ripple.enabled;
    bool keySet = false;
    bool keyedAllPoints = false;
    BezierCPPtr editedCp, editedFp;
    const EditSide side(this);
    const bool useGuiCurve = side.useGuiCurve();

    {
        QMutexLocker l(&itemMutex);
        bool isOnKeyframe = _imp->hasKeyframeAtTime(useGuiCurve, time);

        if (index >= (int)_imp->guiPoints.size()) {
            throw std::invalid_argument("Bezier::setPointAtIndex: Index out of range.");
        }

        BezierCPs::iterator fp = _imp->guiFeatherPoints.begin();
        BezierCPs::iterator cp = _imp->guiPoints.begin();
        if (!feather && !featherAndCp) {
            fp = cp;
        }
        std::advance(fp, index);
        if (featherAndCp) {
            std::advance(cp, index);
        }

        if (autoKeying || isOnKeyframe) {
            if (setPoint) {
                (*fp)->setPositionAtTime(useGuiCurve, time, x, y);
                if (featherAndCp) {
                    (*cp)->setPositionAtTime(useGuiCurve, time, x, y);
                }
            }
            if (setLeft) {
                (*fp)->setLeftBezierPointAtTime(useGuiCurve, time, lx, ly);
                if (featherAndCp) {
                    (*cp)->setLeftBezierPointAtTime(useGuiCurve, time, lx, ly);
                }
            }
            if (setRight) {
                (*fp)->setRightBezierPointAtTime(useGuiCurve, time, rx, ry);
                if (featherAndCp) {
                    (*cp)->setRightBezierPointAtTime(useGuiCurve, time, rx, ry);
                }
            }
            if (!isOnKeyframe) {
                keySet = true;
            }
        }

        if (rippleEdit) {
            std::set<double> keyframes;
            _imp->getKeyframeTimes(useGuiCurve, &keyframes);
            // A linked point's offsets already hold at every time.
            const bool fpLinked = (*fp)->isLinkedToTrack();
            const bool cpLinked = featherAndCp && (*cp)->isLinkedToTrack();
            for (std::set<double>::iterator it2 = keyframes.begin(); it2 != keyframes.end(); ++it2) {
                if (!ripple.includes(*it2, time)) {
                    continue;
                }
                if (setPoint) {
                    if (!fpLinked) {
                        (*fp)->setPositionAtTime(useGuiCurve, *it2, x, y);
                    }
                    if (featherAndCp && !cpLinked) {
                        (*cp)->setPositionAtTime(useGuiCurve, *it2, x, y);
                    }
                }
                if (setLeft) {
                    if (!fpLinked) {
                        (*fp)->setLeftBezierPointAtTime(useGuiCurve, *it2, lx, ly);
                    }
                    if (featherAndCp && !cpLinked) {
                        (*cp)->setLeftBezierPointAtTime(useGuiCurve, *it2, lx, ly);
                    }
                }
                if (setRight) {
                    if (!fpLinked) {
                        (*fp)->setRightBezierPointAtTime(useGuiCurve, *it2, rx, ry);
                    }
                    if (featherAndCp && !cpLinked) {
                        (*cp)->setRightBezierPointAtTime(useGuiCurve, *it2, rx, ry);
                    }
                }
            }
        }
        editedFp = *fp;
        if (featherAndCp) {
            editedCp = *cp;
        }
        keyedAllPoints = autoKeying && !_imp->hasKeyframeAtTime(true, time);
    }

    invalidateContentHash();
    invalidatePolygonOrientation(useGuiCurve, time);
    if (autoKeying) {
        setKeyframeInternal(time, useGuiCurve);
    }
    syncGuiAfterEdit(useGuiCurve, editedCp, editedFp, time, rippleEdit, keyedAllPoints);
    if (keySet) {
        Q_EMIT keyframeSet(time);
    }
} // setPointAtIndexInternal

void
Bezier::setLeftBezierPoint(int index,
                           double time,
                           double x,
                           double y)
{
    setPointAtIndexInternal(true, false, false, false, true, index, time, 0, 0, x, y, 0, 0);
}

void
Bezier::setRightBezierPoint(int index,
                            double time,
                            double x,
                            double y)
{
    setPointAtIndexInternal(false, true, false, false, true, index, time, 0, 0, 0, 0, x, y);
}

void
Bezier::setPointAtIndex(bool feather,
                        int index,
                        double time,
                        double x,
                        double y,
                        double lx,
                        double ly,
                        double rx,
                        double ry)
{
    setPointAtIndexInternal(true, true, true, feather, false, index, time, x, y, lx, ly, rx, ry);
}

bool
Bezier::setPointPositionAtKeyframe(int index,
                                   double time,
                                   double x,
                                   double y)
{
    /// only called on the main-thread
    assert(QThread::currentThread() == qApp->thread());
    const EditSide side(this);
    const bool useGuiCurve = side.useGuiCurve();
    bool featherLink = getContext()->isFeatherLinkEnabled();
    bool useFeather = useFeatherPoints();
    BezierCPPtr cp, fp;

    {
        QMutexLocker l(&itemMutex);
        if ((index < 0) || (index >= (int)_imp->guiPoints.size())) {
            return false;
        }
        BezierCPs::iterator cpIt = _imp->guiPoints.begin();
        std::advance(cpIt, index);
        cp = *cpIt;
        if (!cp->hasKeyFrameAtTime(useGuiCurve, time)) {
            return false;
        }
        if (useFeather && (index < (int)_imp->guiFeatherPoints.size())) {
            BezierCPs::iterator fpIt = _imp->guiFeatherPoints.begin();
            std::advance(fpIt, index);
            fp = *fpIt;
        }
        // Decided before the move, which would separate them.
        bool moveFeather = fp && (featherLink || cp->equalsAtTime(useGuiCurve, time, ViewIdx(0), *fp));

        double px, py;
        cp->getPositionAtTime(useGuiCurve, time, ViewIdx(0), &px, &py);
        const double dx = x - px;
        const double dy = y - py;

        BezierCP* toMove[2] = { cp.get(), moveFeather ? fp.get() : 0 };
        for (int i = 0; i < 2; ++i) {
            BezierCP* p = toMove[i];
            if (!p) {
                continue;
            }
            double ox, oy, lx, ly, rx, ry;
            p->getPositionAtTime(useGuiCurve, time, ViewIdx(0), &ox, &oy);
            p->getLeftBezierPointAtTime(useGuiCurve, time, ViewIdx(0), &lx, &ly);
            p->getRightBezierPointAtTime(useGuiCurve, time, ViewIdx(0), &rx, &ry);
            p->setPositionAtTime(useGuiCurve, time, ox + dx, oy + dy);
            p->setLeftBezierPointAtTime(useGuiCurve, time, lx + dx, ly + dy);
            p->setRightBezierPointAtTime(useGuiCurve, time, rx + dx, ry + dy);
        }
        if (!moveFeather) {
            fp.reset();
        }
    }

    invalidateContentHash();
    invalidatePolygonOrientation(useGuiCurve, time);
    syncGuiAfterEdit(useGuiCurve, cp, fp, time, false, false);

    return true;
} // setPointPositionAtKeyframe

bool
Bezier::getPointPositionForEdit(int index,
                                double time,
                                double* x,
                                double* y) const
{
    QMutexLocker l(&itemMutex);

    if ((index < 0) || (index >= (int)_imp->guiPoints.size())) {
        return false;
    }
    BezierCPs::const_iterator cpIt = _imp->guiPoints.begin();
    std::advance(cpIt, index);
    // The GUI copy is never behind the internal one, and alone holds edits made during a render
    // until they are written back, possibly after that render has ended.
    (*cpIt)->getPositionAtTime(true, time, ViewIdx(0), x, y);

    return true;
}

void
Bezier::requestPointsInCurveEditor(const std::list<BezierCPPtr>& points,
                                   bool show)
{
    Q_EMIT curveEditorPointsRequested(points, show);
}

void
Bezier::onTransformSet(double time)
{
    invalidatePolygonOrientation(true, time);
}

void
Bezier::transformPoint(const BezierCPPtr & point,
                       double time,
                       Transform::Matrix3x3* matrix)
{
    if (refusesBoundedRipple(point.get())) {
        return;
    }
    bool autoKeying = getContext()->isAutoKeyingEnabled();
    bool keySet = false;
    const EditSide side(this);
    const bool useGuiCurve = side.useGuiCurve();

    {
        QMutexLocker l(&itemMutex);
        Transform::Point3D cp, leftCp, rightCp;
        point->getPositionAtTime(useGuiCurve, time, ViewIdx(0), &cp.x, &cp.y);
        point->getLeftBezierPointAtTime(useGuiCurve, time, ViewIdx(0), &leftCp.x, &leftCp.y);
        bool isonKeyframe = point->getRightBezierPointAtTime(useGuiCurve, time, ViewIdx(0), &rightCp.x, &rightCp.y);


        cp.z = 1.;
        leftCp.z = 1.;
        rightCp.z = 1.;

        cp = matApply(*matrix, cp);
        leftCp = matApply(*matrix, leftCp);
        rightCp = matApply(*matrix, rightCp);

        cp.x /= cp.z; cp.y /= cp.z;
        leftCp.x /= leftCp.z; leftCp.y /= leftCp.z;
        rightCp.x /= rightCp.z; rightCp.y /= rightCp.z;

        if (autoKeying || isonKeyframe) {
            point->setPositionAtTime(useGuiCurve, time, cp.x, cp.y);
            point->setLeftBezierPointAtTime(useGuiCurve, time, leftCp.x, leftCp.y);
            point->setRightBezierPointAtTime(useGuiCurve, time, rightCp.x, rightCp.y);
            if (!isonKeyframe) {
                keySet = true;
            }
        }
    }

    invalidateContentHash();
    invalidatePolygonOrientation(useGuiCurve, time);
    syncGuiAfterEdit(useGuiCurve, point, BezierCPPtr(), time, false, false);
    if (keySet) {
        Q_EMIT keyframeSet(time);
    }
} // Bezier::transformPoint

void
Bezier::removeFeatherAtIndex(int index)
{
    ///only called on the main-thread
    assert( QThread::currentThread() == qApp->thread() );
    assert( useFeatherPoints() );

    BezierCPPtr cp, fp;
    {
        QMutexLocker l(&itemMutex);

        if (index >= (int)_imp->guiPoints.size()) {
            throw std::invalid_argument("Bezier::removeFeatherAtIndex: Index out of range.");
        }

        BezierCPs::iterator cpIt = _imp->guiPoints.begin();
        std::advance(cpIt, index);
        BezierCPs::iterator fpIt = _imp->guiFeatherPoints.begin();
        std::advance(fpIt, index);

        assert(cpIt != _imp->guiPoints.end() && fpIt != _imp->guiFeatherPoints.end());
        cp = *cpIt;
        fp = *fpIt;
    }

    restorePointState(fp, *cp);
}

void
Bezier::smoothOrCuspPointAtIndex(bool isSmooth,
                                 int index,
                                 double time,
                                 const std::pair<double, double>& pixelScale)
{
    ///only called on the main-thread
    assert( QThread::currentThread() == qApp->thread() );
    if (refusesBoundedRipple(getControlPointAtIndex(index).get())) {
        return;
    }
    bool keySet = false;
    bool autoKeying = getContext()->isAutoKeyingEnabled();
    const RippleEditKeys ripple = getContext()->getRippleEditKeys();
    bool rippleEdit = ripple.enabled;
    const EditSide side(this);
    const bool useGuiCurve = side.useGuiCurve();
    bool keyedAllPoints = false;
    BezierCPPtr editedCp, editedFp;

    // A context's composeItemTransform may lock this item's itemMutex, which is not recursive.
    Transform::Matrix3x3 transform;
    getTransformAtTime(time, &transform);

    {
        QMutexLocker l(&itemMutex);
        if (index >= (int)_imp->guiPoints.size()) {
            throw std::invalid_argument("Bezier::smoothOrCuspPointAtIndex: Index out of range.");
        }

        BezierCPs::iterator cp = _imp->guiPoints.begin();
        std::advance(cp, index);
        BezierCPs::iterator fp;
        bool useFeather = useFeatherPoints();

        if (useFeather) {
            fp = _imp->guiFeatherPoints.begin();
            std::advance(fp, index);
        }
        assert(cp != _imp->guiPoints.end() && fp != _imp->guiFeatherPoints.end());
        editedCp = *cp;
        if (useFeather) {
            editedFp = *fp;
        }

        if (isSmooth) {
            keySet = editedCp->smoothPoint(useGuiCurve, time, ViewIdx(0), autoKeying, ripple, transform, pixelScale);
            if (editedFp) {
                editedFp->smoothPoint(useGuiCurve, time, ViewIdx(0), autoKeying, ripple, transform, pixelScale);
            }
        } else {
            keySet = editedCp->cuspPoint(useGuiCurve, time, ViewIdx(0), autoKeying, ripple, pixelScale);
            if (editedFp) {
                editedFp->cuspPoint(useGuiCurve, time, ViewIdx(0), autoKeying, ripple, pixelScale);
            }
        }
        keyedAllPoints = autoKeying && !_imp->hasKeyframeAtTime(true, time);
    }

    invalidateContentHash();
    invalidatePolygonOrientation(useGuiCurve, time);
    if (autoKeying) {
        setKeyframeInternal(time, useGuiCurve);
    }
    syncGuiAfterEdit(useGuiCurve, editedCp, editedFp, time, rippleEdit, keyedAllPoints);
    if (keySet) {
        Q_EMIT keyframeSet(time);
    }
} // Bezier::smoothOrCuspPointAtIndex

void
Bezier::setTangentsBroken(const BezierCPPtr& cp,
                          const BezierCPPtr& fp,
                          double time)
{
    /// only called on the main-thread
    assert(QThread::currentThread() == qApp->thread());
    const EditSide side(this);
    const bool useGuiCurve = side.useGuiCurve();
    {
        QMutexLocker l(&itemMutex);
        if (cp) {
            cp->setBroken(useGuiCurve, true);
        }
        if (fp) {
            fp->setBroken(useGuiCurve, true);
        }
    }
    invalidateContentHash();
    invalidatePolygonOrientation(useGuiCurve, time);
    // Every read realigns the handles of an unbroken point, so the flag counts at every time.
    syncGuiAfterEdit(useGuiCurve, cp, fp, time, true, false);
}

namespace {

// point's position and left handle stay what they are at every key. They are read without realigning,
// because the point is about to break and from then on its handles read as stored.
void
collapseRightHandle(BezierCP& point,
                    bool useGuiCurve,
                    double time,
                    bool writeAtTime,
                    const RippleEditKeys& ripple)
{
    double x, y;
    if (writeAtTime) {
        point.getPositionAtTime(useGuiCurve, time, ViewIdx(0), &x, &y);
        if (!point.hasKeyFrameAtTime(useGuiCurve, time)) {
            double lx, ly;
            point.getLeftBezierPointAtTime(useGuiCurve, time, ViewIdx(0), &lx, &ly, false);
            point.setPositionAtTime(useGuiCurve, time, x, y);
            point.setLeftBezierPointAtTime(useGuiCurve, time, lx, ly);
        }
        point.setRightBezierPointAtTime(useGuiCurve, time, x, y);
    }
    // A linked point's offsets already hold at every time.
    if (ripple.enabled && !point.isLinkedToTrack()) {
        std::set<double> keyframes;
        point.getKeyframeTimes(useGuiCurve, &keyframes);
        for (std::set<double>::const_iterator it = keyframes.begin(); it != keyframes.end(); ++it) {
            if ((*it == time) || !ripple.includes(*it, time)) {
                continue;
            }
            point.getPositionAtTime(useGuiCurve, *it, ViewIdx(0), &x, &y);
            point.setRightBezierPointAtTime(useGuiCurve, *it, x, y);
        }
    }
    point.setBroken(useGuiCurve, true);
}

} // namespace

void
Bezier::collapseRightHandleAtIndex(int index,
                                   double time)
{
    /// only called on the main-thread
    assert(QThread::currentThread() == qApp->thread());
    BezierCPPtr cp = getControlPointAtIndex(index);
    if (!cp || refusesBoundedRipple(cp.get())) {
        return;
    }
    BezierCPPtr fp = getFeatherPointAtIndex(index);
    const bool autoKeying = getContext()->isAutoKeyingEnabled();
    const RippleEditKeys ripple = getContext()->getRippleEditKeys();
    const EditSide side(this);
    const bool useGuiCurve = side.useGuiCurve();
    bool keySet = false;
    bool keyedAllPoints = false;
    {
        QMutexLocker l(&itemMutex);
        const bool isOnKeyframe = _imp->hasKeyframeAtTime(useGuiCurve, time);
        const bool writeAtTime = autoKeying || isOnKeyframe;
        collapseRightHandle(*cp, useGuiCurve, time, writeAtTime, ripple);
        if (fp) {
            collapseRightHandle(*fp, useGuiCurve, time, writeAtTime, ripple);
        }
        keySet = writeAtTime && !isOnKeyframe;
        keyedAllPoints = autoKeying && !_imp->hasKeyframeAtTime(true, time);
    }
    invalidateContentHash();
    invalidatePolygonOrientation(useGuiCurve, time);
    if (autoKeying) {
        setKeyframeInternal(time, useGuiCurve);
    }
    syncGuiAfterEdit(useGuiCurve, cp, fp, time, true, keyedAllPoints);
    if (keySet) {
        Q_EMIT keyframeSet(time);
    }
} // Bezier::collapseRightHandleAtIndex

bool
Bezier::refusesBoundedRipple(const BezierCP* point)
{
    RotoCurveContextPtr context = getContext();
    if (!point || !point->isLinkedToTrack() || !context->getRippleEditKeys().isBounded()) {
        context->noteRippleEditCheck(false);

        return false;
    }
    context->noteRippleEditCheck(true);
    context->warnBoundedRippleOnLinkedPoint();

    return true;
}

void
Bezier::smoothPointAtIndex(int index,
                           double time,
                           const std::pair<double, double>& pixelScale)
{
    smoothOrCuspPointAtIndex(true, index, time, pixelScale);
}

void
Bezier::cuspPointAtIndex(int index,
                         double time,
                         const std::pair<double, double>& pixelScale)
{
    smoothOrCuspPointAtIndex(false, index, time, pixelScale);
}

void
Bezier::setKeyframe(double time)
{
    const EditSide side(this);
    setKeyframeInternal(time, side.useGuiCurve());
}

void
Bezier::setKeyframeInternal(double time,
                            bool useGuiCurve)
{
    ///only called on the main-thread
    assert( QThread::currentThread() == qApp->thread() );

    {
        QMutexLocker l(&itemMutex);
        bool useFeather = useFeatherPoints();
        assert(_imp->guiPoints.size() == _imp->guiFeatherPoints.size() || !useFeather);

        // Checked per point: an auto-keying edit has already keyed the points it edited, which
        // may include the first one, before the rest of the shape is keyed here.
        bool keyed = false;
        for (int pass = 0; pass < 2; ++pass) {
            if ((pass == 1) && !useFeather) {
                break;
            }
            BezierCPs& points = (pass == 0) ? _imp->guiPoints : _imp->guiFeatherPoints;
            for (BezierCPs::iterator it = points.begin(); it != points.end(); ++it) {
                if ((*it)->hasKeyFrameAtTime(useGuiCurve, time)) {
                    continue;
                }
                double x, y;
                double leftDerivX, rightDerivX, leftDerivY, rightDerivY;

                (*it)->getPositionAtTime(useGuiCurve, time, ViewIdx(0), &x, &y);
                (*it)->setPositionAtTime(useGuiCurve, time, x, y);

                (*it)->getLeftBezierPointAtTime(useGuiCurve, time, ViewIdx(0), &leftDerivX, &leftDerivY);
                (*it)->getRightBezierPointAtTime(useGuiCurve, time, ViewIdx(0), &rightDerivX, &rightDerivY);
                (*it)->setLeftBezierPointAtTime(useGuiCurve, time, leftDerivX, leftDerivY);
                (*it)->setRightBezierPointAtTime(useGuiCurve, time, rightDerivX, rightDerivY);
                keyed = true;
            }
        }
        if (!keyed) {
            return;
        }
        eraseOrientationAroundTime(useGuiCurve, time);
        if (!useGuiCurve) {
            copyInternalPointsToGuiAtTime(time);
        }
    }
    if (useGuiCurve) {
        _imp->markGuiDirtyAtTime(time);
    } else {
        invalidateContentHash();
    }
    Q_EMIT keyframeSet(time);
}

bool
Bezier::removeKeyframeInternal(double time)
{
    ///only called on the main-thread
    assert( QThread::currentThread() == qApp->thread() );
    const EditSide side(this);
    const bool useGuiCurve = side.useGuiCurve();
    {
        QMutexLocker l(&itemMutex);

        if (!_imp->hasKeyframeAtTime(useGuiCurve, time)) {
            return false;
        }
        assert(_imp->guiFeatherPoints.size() == _imp->guiPoints.size() || !useFeatherPoints());

        bool useFeather = useFeatherPoints();
        BezierCPs::iterator fp = _imp->guiFeatherPoints.begin();
        for (BezierCPs::iterator it = _imp->guiPoints.begin(); it != _imp->guiPoints.end(); ++it) {
            (*it)->removeKeyframe(useGuiCurve, time);
            if (useFeather) {
                (*fp)->removeKeyframe(useGuiCurve, time);
                ++fp;
            }
        }

        eraseOrientationAroundTime(useGuiCurve, time);
        if (!useGuiCurve) {
            copyInternalPointsToGuiAtTime(time);
        }
    }

    if (useGuiCurve) {
        _imp->markGuiDirtyAtTime(time);
    } else {
        invalidateContentHash();
    }

    return true;
}

void
Bezier::removeKeyframe(double time)
{
    if (!removeKeyframeInternal(time)) {
        return;
    }
    getContext()->evaluateChange();
    Q_EMIT keyframeRemoved(time);
}

void
Bezier::removeKeyframes(const std::set<double>& times)
{
    for (std::set<double>::const_iterator it = times.begin(); it != times.end(); ++it) {
        if (removeKeyframeInternal(*it)) {
            Q_EMIT keyframeRemoved(*it);
        }
    }
}

void
Bezier::setFollowedPoints(double time,
                          const std::vector<FollowedPoint>& points)
{
    assert(QThread::currentThread() == qApp->thread());

    const EditSide side(this);
    const bool useGuiCurve = side.useGuiCurve();
    std::vector<BezierCPPtr> targets;
    targets.reserve(points.size());
    for (std::vector<FollowedPoint>::const_iterator it = points.begin(); it != points.end(); ++it) {
        targets.push_back(it->feather ? getFeatherPointAtIndex(it->index) : getControlPointAtIndex(it->index));
    }
    bool keySet = false;
    {
        QMutexLocker l(&itemMutex);
        keySet = !_imp->hasKeyframeAtTime(useGuiCurve, time);
        if (keySet) {
            const BezierCPs* const lists[] = { &_imp->points, useFeatherPoints() ? &_imp->featherPoints : nullptr };
            for (const BezierCPs* list : lists) {
                if (!list) {
                    continue;
                }
                for (BezierCPs::const_iterator it = list->begin(); it != list->end(); ++it) {
                    double x, y, leftX, leftY, rightX, rightY;
                    (*it)->getPositionAtTime(useGuiCurve, time, ViewIdx(0), &x, &y);
                    (*it)->getLeftBezierPointAtTime(useGuiCurve, time, ViewIdx(0), &leftX, &leftY);
                    (*it)->getRightBezierPointAtTime(useGuiCurve, time, ViewIdx(0), &rightX, &rightY);
                    (*it)->setPositionAtTime(useGuiCurve, time, x, y);
                    (*it)->setLeftBezierPointAtTime(useGuiCurve, time, leftX, leftY);
                    (*it)->setRightBezierPointAtTime(useGuiCurve, time, rightX, rightY);
                }
            }
        }
        for (std::size_t i = 0; i < points.size(); ++i) {
            if (!targets[i]) {
                continue;
            }
            targets[i]->setPositionAtTime(useGuiCurve, time, points[i].x, points[i].y);
            targets[i]->setLeftBezierPointAtTime(useGuiCurve, time, points[i].leftX, points[i].leftY);
            targets[i]->setRightBezierPointAtTime(useGuiCurve, time, points[i].rightX, points[i].rightY);
        }
    }
    invalidateContentHash();
    invalidatePolygonOrientation(useGuiCurve, time);
    syncGuiAfterEdit(useGuiCurve, BezierCPPtr(), BezierCPPtr(), time, false, true);
    if (keySet) {
        Q_EMIT keyframeSet(time);
    }
}

void
Bezier::notifyKeyframesRestored(const std::set<double>& before,
                                const std::set<double>& after)
{
    for (std::set<double>::const_iterator it = before.begin(); it != before.end(); ++it) {
        if (after.find(*it) == after.end()) {
            Q_EMIT keyframeRemoved(*it);
        }
    }
    for (std::set<double>::const_iterator it = after.begin(); it != after.end(); ++it) {
        if (before.find(*it) == before.end()) {
            Q_EMIT keyframeSet(*it);
        }
    }
}

void
Bezier::removeAnimation()
{
    ///only called on the main-thread
    assert( QThread::currentThread() == qApp->thread() );
    const EditSide side(this);
    const bool useGuiCurve = side.useGuiCurve();

    double time = getContext()->getTimelineCurrentTime();
    {
        QMutexLocker l(&itemMutex);

        assert(_imp->guiFeatherPoints.size() == _imp->guiPoints.size() || !useFeatherPoints());

        bool useFeather = useFeatherPoints();
        BezierCPs::iterator fp = _imp->guiFeatherPoints.begin();
        for (BezierCPs::iterator it = _imp->guiPoints.begin(); it != _imp->guiPoints.end(); ++it) {
            (*it)->removeAnimation(useGuiCurve, time);
            if (useFeather) {
                (*fp)->removeAnimation(useGuiCurve, time);
                ++fp;
            }
        }

        eraseOrientation(useGuiCurve);
        if (!useGuiCurve) {
            copyInternalPointsToGuiPoints();
        }
    }

    if (useGuiCurve) {
        _imp->markGuiDirtyAll();
    } else {
        invalidateContentHash();
    }
    Q_EMIT animationRemoved();
}

void
Bezier::moveKeyframe(double oldTime,
                     double newTime)
{
    assert( QThread::currentThread() == qApp->thread() );
    if (oldTime == newTime) {
        return;
    }
    const EditSide side(this);
    const bool useGuiCurve = side.useGuiCurve();
    bool useFeather = useFeatherPoints();
    {
        QMutexLocker k(&itemMutex);
        for (int pass = 0; pass < 2; ++pass) {
            if ((pass == 1) && !useFeather) {
                break;
            }
            BezierCPs& points = (pass == 0) ? _imp->guiPoints : _imp->guiFeatherPoints;
            for (BezierCPs::iterator it = points.begin(); it != points.end(); ++it) {
                double x, y, lx, ly, rx, ry;
                (*it)->getPositionAtTime(useGuiCurve, oldTime, ViewIdx(0), &x, &y);
                (*it)->getLeftBezierPointAtTime(useGuiCurve, oldTime, ViewIdx(0), &lx, &ly);
                (*it)->getRightBezierPointAtTime(useGuiCurve, oldTime, ViewIdx(0), &rx, &ry);
                // A retimed key keeps its own value, so an additive layer that differs between the
                // two frames must not leak into it.
                double oldX, oldY, newX, newY;
                if ((*it)->getAdditiveOffsetAtTime(useGuiCurve, oldTime, &oldX, &oldY) | (*it)->getAdditiveOffsetAtTime(useGuiCurve, newTime, &newX, &newY)) {
                    const double shiftX = newX - oldX;
                    const double shiftY = newY - oldY;
                    x += shiftX;
                    lx += shiftX;
                    rx += shiftX;
                    y += shiftY;
                    ly += shiftY;
                    ry += shiftY;
                }

                (*it)->removeKeyframe(useGuiCurve, oldTime);

                (*it)->setPositionAtTime(useGuiCurve, newTime, x, y);
                (*it)->setLeftBezierPointAtTime(useGuiCurve, newTime, lx, ly);
                (*it)->setRightBezierPointAtTime(useGuiCurve, newTime, rx, ry);
            }
        }

        eraseOrientationAroundTime(useGuiCurve, oldTime);
        eraseOrientationAroundTime(useGuiCurve, newTime);
        if (!useGuiCurve) {
            copyInternalPointsToGuiAtTime(oldTime);
            copyInternalPointsToGuiAtTime(newTime);
        }
    }

    if (useGuiCurve) {
        _imp->markGuiDirtyAtTime(oldTime);
        _imp->markGuiDirtyAtTime(newTime);
    } else {
        invalidateContentHash();
    }
    Q_EMIT keyframeRemoved(oldTime);
    Q_EMIT keyframeSet(newTime);
} // Bezier::moveKeyframe

int
Bezier::getKeyframesCount() const
{
    QMutexLocker l(&itemMutex);

    if (_imp->guiPoints.empty()) {
        return 0;
    } else {
        return _imp->guiPoints.front()->getKeyframesCount(true);
    }
}

void
Bezier::deCastelJau(bool isOpenBezier,
                    bool useGuiCurves,
                    const std::list<BezierCPPtr>& cps,
                    double time,
                    unsigned int mipmapLevel,
                    bool finished,
                    int nBPointsPerSegment,
                    const Transform::Matrix3x3& transform,
                    std::list<std::list<ParametricPoint>>* points,
                    std::list<ParametricPoint>* pointsSingleList,
                    RectD* bbox,
                    const BezierSegmentDensity& density)
{
    assert((points && !pointsSingleList) || (!points && pointsSingleList));
    BezierCPs::const_iterator next = cps.begin();

    if ( next != cps.end() ) {
        ++next;
    }
    BezierCPs::const_iterator nextnext = next;
    if ( nextnext != cps.end() ) {
        ++nextnext;
    }

    const bool isClosed = finished && !isOpenBezier;

    for (BezierCPs::const_iterator it = cps.begin(); it != cps.end(); ++it) {
        if ( next == cps.end() ) {
            if (!finished) {
                break;
            }
            next = cps.begin();
        }

        const bool isLastSegment = nextnext == cps.end();

        if (points) {
            std::list<ParametricPoint> segmentPoints;
            bezierSegmentEval(useGuiCurves, *(*it), *(*next), time, ViewIdx(0), mipmapLevel, nBPointsPerSegment, transform, &segmentPoints, bbox, density);

            // If we are a closed bezier or we are not on the last segment, remove the last point so we don't add duplicates
            if (isClosed || !isLastSegment) {
                if (!segmentPoints.empty()) {
                    segmentPoints.pop_back();
                }
            }
            points->push_back(segmentPoints);
        } else {
            assert(pointsSingleList);
            bezierSegmentEval(useGuiCurves, *(*it), *(*next), time, ViewIdx(0), mipmapLevel, nBPointsPerSegment, transform, pointsSingleList, bbox, density);
            // If we are a closed bezier or we are not on the last segment, remove the last point so we don't add duplicates
            if (isClosed || !isLastSegment) {
                if (!pointsSingleList->empty()) {
                    pointsSingleList->pop_back();
                }
            }
        }

        // increment for next iteration
        if ( next != cps.end() ) {
            ++next;
        }
        if ( nextnext != cps.end() ) {
            ++nextnext;
        }
    } // for()
}

void
Bezier::evaluateAtTime_DeCasteljau(bool useGuiPoints,
                                   double time,
                                   unsigned int mipmapLevel,
#ifdef ROTO_BEZIER_EVAL_ITERATIVE
                                   int nbPointsPerSegment,
#else
                                   double errorScale,
#endif
                                   std::list<std::list<ParametricPoint> >* points,
                                   RectD* bbox) const
{
    evaluateAtTime_DeCasteljau_internal(useGuiPoints, time, mipmapLevel,
#ifdef ROTO_BEZIER_EVAL_ITERATIVE
                                        nbPointsPerSegment,
#else
                                        errorScale,
#endif
                                        points, 0, bbox);
}

void
Bezier::evaluateAtTime_DeCasteljau(bool useGuiPoints,
                                   double time,
                                   unsigned int mipmapLevel,
#ifdef ROTO_BEZIER_EVAL_ITERATIVE
                                   int nbPointsPerSegment,
#else
                                   double errorScale,
#endif
                                   std::list<ParametricPoint >* pointsSingleList,
                                   RectD* bbox) const
{
    evaluateAtTime_DeCasteljau_internal(useGuiPoints, time, mipmapLevel,
#ifdef ROTO_BEZIER_EVAL_ITERATIVE
                                        nbPointsPerSegment,
#else
                                        errorScale,
#endif
                                         0, pointsSingleList, bbox);
}

void
Bezier::evaluateAtTime_DeCasteljau_internal(bool useGuiCurves,
                                            double time,
                                            unsigned int mipmapLevel,
#ifdef ROTO_BEZIER_EVAL_ITERATIVE
                                            int nbPointsPerSegment,
#else
                                            double errorScale,
#endif
                                            std::list<std::list<ParametricPoint>>* points,
                                            std::list<ParametricPoint>* pointsSingleList,
                                            RectD* bbox,
                                            const BezierSegmentDensity& density) const
{
    assert((points && !pointsSingleList) || (!points && pointsSingleList));
    Transform::Matrix3x3 transform;

    getTransformAtTime(time, &transform);
    QMutexLocker l(&itemMutex);
    deCastelJau(_imp->openFor(useGuiCurves), useGuiCurves, _imp->pointsFor(useGuiCurves), time, mipmapLevel, _imp->finishedFor(useGuiCurves),
#ifdef ROTO_BEZIER_EVAL_ITERATIVE
                nbPointsPerSegment,
#else
                errorScale,
#endif
                transform, points, pointsSingleList, bbox, density);
}

void
Bezier::evaluateAtTime_DeCasteljau_autoNbPoints(bool useGuiPoints,
                                                double time,
                                                unsigned int mipmapLevel,
                                                std::list<std::list<ParametricPoint> >* points,
                                                RectD* bbox) const
{
    evaluateAtTime_DeCasteljau(useGuiPoints, time, mipmapLevel,
#ifdef ROTO_BEZIER_EVAL_ITERATIVE
                               -1,
#else
                               1,
#endif
                               points, bbox);
}

void
Bezier::evaluateFeatherPointsAtTime_DeCasteljau(bool useGuiCurves,
                                             double time,
                                             unsigned int mipmapLevel,
#ifdef ROTO_BEZIER_EVAL_ITERATIVE
                                                int nbPointsPerSegment,
#else
                                                double errorScale,
#endif
                                             bool evaluateIfEqual,
                                             std::list<ParametricPoint >* points,
                                             RectD* bbox) const
{
    evaluateFeatherPointsAtTime_DeCasteljau_internal(useGuiCurves, time, mipmapLevel,
#ifdef ROTO_BEZIER_EVAL_ITERATIVE
                                                     nbPointsPerSegment,
#else
                                                     errorScale,
#endif
                                                      evaluateIfEqual, 0, points, bbox);
}

void
Bezier::evaluateFeatherPointsAtTime_DeCasteljau_internal(bool useGuiPoints,
                                                         double time,
                                                         unsigned int mipmapLevel,
#ifdef ROTO_BEZIER_EVAL_ITERATIVE
                                                         int nbPointsPerSegment,
#else
                                                         double errorScale,
#endif
                                                         bool evaluateIfEqual,
                                                         std::list<std::list<ParametricPoint>>* points,
                                                         std::list<ParametricPoint>* pointsSingleList,
                                                         RectD* bbox,
                                                         const BezierSegmentDensity& density) const
{
    assert((points && !pointsSingleList) || (!points && pointsSingleList));
    assert( useFeatherPoints() );
    // A context's composeItemTransform may lock this item's itemMutex, which is not recursive.
    Transform::Matrix3x3 transform;
    getTransformAtTime(time, &transform);

    QMutexLocker l(&itemMutex);

    const BezierCPs& cps = _imp->pointsFor(useGuiPoints);
    const BezierCPs& fps = _imp->featherPointsFor(useGuiPoints);
    const bool finished = _imp->finishedFor(useGuiPoints);
    if (cps.empty()) {
        return;
    }
    BezierCPs::const_iterator itCp = cps.begin();
    BezierCPs::const_iterator next = fps.begin();
    if (next != fps.end()) {
        ++next;
    }
    BezierCPs::const_iterator nextCp = itCp;
    if (nextCp != cps.end()) {
        ++nextCp;
    }

    for (BezierCPs::const_iterator it = fps.begin(); it != fps.end();
         ++it) {
        if (next == fps.end()) {
            next = fps.begin();
        }
        if (nextCp == cps.end()) {
            if (!finished) {
                break;
            }
            nextCp = cps.begin();
        }
        if ( !evaluateIfEqual && bezierSegmenEqual(useGuiPoints, time, ViewIdx(0), **itCp, **nextCp, **it, **next) ) {
            continue;
        }
        if (points) {
            std::list<ParametricPoint> segmentPoints;
            bezierSegmentEval(useGuiPoints, *(*it), *(*next), time, ViewIdx(0), mipmapLevel,
#ifdef ROTO_BEZIER_EVAL_ITERATIVE
                              nbPointsPerSegment,
#else
                              errorScale,
#endif
                              transform, &segmentPoints, bbox, density);

            // If we are a closed bezier or we are not on the last segment, remove the last point so we don't add duplicates
            if (!_imp->openFor(useGuiPoints) || next != fps.end()) {
                if (!segmentPoints.empty()) {
                    segmentPoints.pop_back();
                }
            }
            points->push_back(segmentPoints);
        } else {
            assert(pointsSingleList);
            bezierSegmentEval(useGuiPoints, *(*it), *(*next), time, ViewIdx(0), mipmapLevel,
#ifdef ROTO_BEZIER_EVAL_ITERATIVE
                              nbPointsPerSegment,
#else
                              errorScale,
#endif
                              transform, pointsSingleList, bbox, density);
            // If we are a closed bezier or we are not on the last segment, remove the last point so we don't add duplicates
            if (!_imp->openFor(useGuiPoints) || next != fps.end()) {
                if (!pointsSingleList->empty()) {
                    pointsSingleList->pop_back();
                }
            }
        }

        // increment for next iteration
        if (itCp != cps.end()) {
            ++itCp;
        }
        if (next != fps.end()) {
            ++next;
        }
        if (nextCp != cps.end()) {
            ++nextCp;
        }
    } // for(it)
}

void
Bezier::evaluateFeatherPointsAtTime_DeCasteljau(bool useGuiPoints,
                                                double time,
                                                unsigned int mipmapLevel,
#ifdef ROTO_BEZIER_EVAL_ITERATIVE
                                                int nbPointsPerSegment,
#else
                                                double errorScale,
#endif
                                                bool evaluateIfEqual, ///< evaluate only if feather points are different from control points
                                                std::list<std::list<ParametricPoint> >* points, ///< output
                                                RectD* bbox) const ///< output
{
    evaluateFeatherPointsAtTime_DeCasteljau_internal(useGuiPoints, time, mipmapLevel,
#ifdef ROTO_BEZIER_EVAL_ITERATIVE
                                                     nbPointsPerSegment,
#else
                                                     errorScale,
#endif
                                                     evaluateIfEqual, points, 0, bbox);
} // Bezier::evaluateFeatherPointsAtTime_DeCasteljau

void
Bezier::getMotionBlurSettings(const double time,
                              bool useGuiCurves,
                              double* startTime,
                              double* endTime,
                              double* timeStep) const
{
    *startTime = time, *timeStep = 1., *endTime = time;
#ifdef NATRON_ROTO_ENABLE_MOTION_BLUR

    double motionBlurAmnt = getMotionBlurAmountKnob()->getValueAtTime(time);
    if (isOpenBezier(useGuiCurves) || (motionBlurAmnt == 0)) {
        return;
    }
    int nbSamples = std::floor(motionBlurAmnt * 10 + 0.5);
    double shutterInterval = getShutterKnob()->getValueAtTime(time);
    if (shutterInterval == 0) {
        return;
    }
    int shutterType_i = getShutterTypeKnob()->getValueAtTime(time);
    if (nbSamples != 0) {
        *timeStep = shutterInterval / nbSamples;
    }
    if (shutterType_i == 0) { // centered
        *startTime = time - shutterInterval / 2.;
        *endTime = time + shutterInterval / 2.;
    } else if (shutterType_i == 1) { // start
        *startTime = time;
        *endTime = time + shutterInterval;
    } else if (shutterType_i == 2) { // end
        *startTime = time - shutterInterval;
        *endTime = time;
    } else if (shutterType_i == 3) { // custom
        *startTime = time + getShutterOffsetKnob()->getValueAtTime(time);
        *endTime = *startTime + shutterInterval;
    } else {
        assert(false);
    }

#else
    (void)useGuiCurves;
#endif
}

RectD
Bezier::getBoundingBox(double time,
                       bool useGuiCurves) const
{
    double startTime = time, mbFrameStep = 1., endTime = time;

#ifdef NATRON_ROTO_ENABLE_MOTION_BLUR
    int mbType_i = getContext()->getMotionBlurTypeKnob()->getValue();
    bool applyPerShapeMotionBlur = mbType_i == 0;
    if (applyPerShapeMotionBlur) {
        getMotionBlurSettings(time, useGuiCurves, &startTime, &endTime, &mbFrameStep);
    }
#endif

    RectD bbox;
    bool bboxSet = false;
    for (double t = startTime; t <= endTime; t += mbFrameStep) {
        RectD subBbox; // a very empty bbox
        subBbox.setupInfinity();

        Transform::Matrix3x3 transform;
        getTransformAtTime(t, &transform);

        QMutexLocker l(&itemMutex);
        const bool finished = _imp->finishedFor(useGuiCurves);
        const bool isOpen = _imp->openFor(useGuiCurves);
        bezierSegmentListBboxUpdate(useGuiCurves, _imp->pointsFor(useGuiCurves), finished, isOpen, t, ViewIdx(0), 0, transform, &subBbox);

        if (useFeatherPoints() && !isOpen) {
            bezierSegmentListBboxUpdate(useGuiCurves, _imp->featherPointsFor(useGuiCurves), finished, isOpen, t, ViewIdx(0), 0, transform, &subBbox);
            // EDIT: Partial fix, just pad the BBOX by the feather distance. This might not be accurate but gives at least something
            // enclosing the real bbox and close enough
            double featherDistance = getFeatherDistance(t);
            subBbox.x1 -= featherDistance;
            subBbox.x2 += featherDistance;
            subBbox.y1 -= featherDistance;
            subBbox.y2 += featherDistance;
        } else if (isOpen) {
            double brushSize = getBrushSizeKnob()->getValueAtTime(t);
            double halfBrushSize = brushSize / 2. + 1;
            subBbox.x1 -= halfBrushSize;
            subBbox.x2 += halfBrushSize;
            subBbox.y1 -= halfBrushSize;
            subBbox.y2 += halfBrushSize;
        }
        if (!bboxSet) {
            bboxSet = true;
            bbox = subBbox;
        } else {
            bbox.merge(subBbox);
        }
    }

    return bbox;
} // Bezier::getBoundingBox

NATRON_NAMESPACE_ANONYMOUS_ENTER

bool
sameMatrix(const Transform::Matrix3x3& m,
           const Transform::Matrix3x3& n)
{
    return (m.a == n.a) && (m.b == n.b) && (m.c == n.c) && (m.d == n.d) && (m.e == n.e) && (m.f == n.f) && (m.g == n.g) && (m.h == n.h) && (m.i == n.i);
}

bool overlayHitBoxesEnabled = true;
U64 overlayHitLookupCount = 0;

// Whether bbox holds anything; fewer than two points evaluate no segment and leave a box empty.
bool
overlayBBoxUsable(const RectD& bbox)
{
    return std::isfinite(bbox.x1) && std::isfinite(bbox.x2) && std::isfinite(bbox.y1) && std::isfinite(bbox.y2) && (bbox.x1 <= bbox.x2) && (bbox.y1 <= bbox.y2);
}

// The boxes come from the cubic's extrema and hit tests sample it, both in double: allow for rounding.
void
padOverlayBBox(RectD* bbox)
{
    const double magnitude = std::max(std::max(std::abs(bbox->x1), std::abs(bbox->x2)), std::max(std::abs(bbox->y1), std::abs(bbox->y2)));
    const double pad = 1e-6 * (1. + magnitude);
    bbox->x1 -= pad;
    bbox->y1 -= pad;
    bbox->x2 += pad;
    bbox->y2 += pad;
}

void
extendOverlayBBox(const Transform::Point3D& p,
                  RectD* bbox)
{
    bbox->x1 = std::min(bbox->x1, p.x);
    bbox->y1 = std::min(bbox->y1, p.y);
    bbox->x2 = std::max(bbox->x2, p.x);
    bbox->y2 = std::max(bbox->y2, p.y);
}

void
appendVertices(const std::list<ParametricPoint>& points,
               std::vector<float>* vertices)
{
    vertices->reserve(points.size() * 2);
    for (std::list<ParametricPoint>::const_iterator it = points.begin(); it != points.end(); ++it) {
        vertices->push_back((float)it->x);
        vertices->push_back((float)it->y);
    }
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

bool
Bezier::overlayPolygonsHold(double time,
                            const Transform::Matrix3x3& transform,
                            U64* geometryGeneration,
                            U64* guiEditGeneration,
                            U64* trackLinkHash,
                            bool* trackLinked) const
{
    // The transform comes from knobs, which edit neither generation.
    *geometryGeneration = getGeometryGeneration();
    *guiEditGeneration = _imp->guiEditGeneration.load(std::memory_order_acquire);
    // Editing a track moves the points linked to it without advancing either generation.
    *trackLinkHash = 0;
    const bool linked = hasTrackLinks();
    if (trackLinked) {
        *trackLinked = linked;
    }
    if (linked) {
        ContentHasher hasher;
        appendLiveContentHash(hasher);
        *trackLinkHash = hasher.finalize();
    }

    return _imp->overlayPolygons && (_imp->overlayTime == time) && (_imp->overlayGeometryGeneration == *geometryGeneration) && (_imp->overlayGuiEditGeneration == *guiEditGeneration) && (_imp->overlayTrackLinkHash == *trackLinkHash) && sameMatrix(_imp->overlayTransform, transform);
}

void
Bezier::setOverlayHitBoxesEnabled(bool enabled)
{
    overlayHitBoxesEnabled = enabled;
}

U64
Bezier::getOverlayHitLookupCount()
{
    return overlayHitLookupCount;
}

bool
Bezier::getCachedOverlayBBox(double time,
                             Transform::Matrix3x3* transform,
                             RectD* bbox,
                             OverlayHitLookups* lookups) const
{
    const BezierOverlayPolygons* polygons = getHitTestOverlayPolygons(time, transform, lookups);
    // Feather points and feather segments are hit-tested whether or not the feather was drawn.
    if (!polygons || !polygons->hasFeather) {
        return false;
    }
    const RectD& c = polygons->curveBBox;
    const RectD& f = polygons->featherBBox;
    // A lone point is still hit though it leaves the boxes empty.
    if (!overlayBBoxUsable(c) || !overlayBBoxUsable(f)) {
        return false;
    }
    bbox->x1 = std::min(c.x1, f.x1);
    bbox->y1 = std::min(c.y1, f.y1);
    bbox->x2 = std::max(c.x2, f.x2);
    bbox->y2 = std::max(c.y2, f.y2);
    padOverlayBBox(bbox);

    return true;
} // Bezier::getCachedOverlayBBox

const BezierOverlayPolygons*
Bezier::getHitTestOverlayPolygons(double time,
                                  Transform::Matrix3x3* transform,
                                  OverlayHitLookups* lookups) const
{
    assert(QThread::currentThread() == qApp->thread());

    if (lookups) {
        std::unordered_map<const Bezier*, OverlayHitLookups::Lookup>::const_iterator found = lookups->_lookups.find(this);
        if ((found != lookups->_lookups.end()) && (found->second.time == time)) {
            *transform = found->second.transform;

            return found->second.polygons.get();
        }
    }

    ++overlayHitLookupCount;
    getOverlayTransformAtTime(time, transform);
    BezierOverlayPolygonsConstPtr polygons;
    // The polygons divide by w even when it is 0, where hit tests leave the point undivided; an
    // affine transform keeps w at 1 so both see the same positions.
    const Transform::Matrix3x3& m = *transform;
    if (overlayHitBoxesEnabled && (m.g == 0.) && (m.h == 0.) && (m.i == 1.)) {
        U64 geometryGeneration, guiEditGeneration, trackLinkHash;
        if (overlayPolygonsHold(time, *transform, &geometryGeneration, &guiEditGeneration, &trackLinkHash)) {
            polygons = _imp->overlayPolygons;
        }
    }
    if (lookups) {
        OverlayHitLookups::Lookup& lookup = lookups->_lookups[this];
        lookup.time = time;
        lookup.transform = *transform;
        lookup.polygons = polygons;
    }

    return polygons.get();
}

bool
Bezier::getCachedOverlayHandleBBox(double time,
                                   Transform::Matrix3x3* transform,
                                   RectD* bbox,
                                   OverlayHitLookups* lookups) const
{
    const BezierOverlayPolygons* polygons = getHitTestOverlayPolygons(time, transform, lookups);
    if (!polygons) {
        return false;
    }
    *bbox = polygons->handleBBox;
    if (!overlayBBoxUsable(*bbox)) {
        return false;
    }
    padOverlayBBox(bbox);

    return true;
}

bool
Bezier::overlayBBoxMisses(const RectD& bbox,
                          double x,
                          double y,
                          double margin)
{
    return (x < (bbox.x1 - margin)) || (x > (bbox.x2 + margin)) || (y < (bbox.y1 - margin)) || (y > (bbox.y2 + margin));
}

BezierOverlayPolygonsConstPtr
Bezier::getOverlayPolygons(double time,
                           bool withFeather) const
{
    return getOverlayPolygons(time, withFeather, 0.);
}

BezierOverlayPolygonsConstPtr
Bezier::getOverlayPolygons(double time,
                           bool withFeather,
                           double pixelSize) const
{
    assert(QThread::currentThread() == qApp->thread());

    Transform::Matrix3x3 transform;
    getOverlayTransformAtTime(time, &transform);

    return getOverlayPolygons(time, withFeather, transform, nullptr, pixelSize);
}

BezierOverlayPolygonsConstPtr
Bezier::getOverlayPolygons(double time,
                           bool withFeather,
                           const Transform::Matrix3x3& transform,
                           bool* trackLinked,
                           double pixelSize) const
{
    assert(QThread::currentThread() == qApp->thread());

    bool adaptive = _imp->overlayAdaptive;
    int pixelStep = _imp->overlayPixelStep;
    if ((pixelSize > 0.) && std::isfinite(pixelSize)) {
        adaptive = true;
        pixelStep = (int)std::floor(2. * std::log2(pixelSize));
    }

    U64 geometryGeneration, guiEditGeneration, trackLinkHash;
    const BezierOverlayPolygonsConstPtr& cached = _imp->overlayPolygons;
    if (overlayPolygonsHold(time, transform, &geometryGeneration, &guiEditGeneration, &trackLinkHash, trackLinked) && (cached->hasFeather || !withFeather) && (_imp->overlayAdaptive == adaptive) && (!adaptive || (_imp->overlayPixelStep == pixelStep))) {
        return cached;
    }

    BezierSegmentDensity density;
    density.minPoints = kOverlayMinPointsPerSegment;
    density.maxPoints = kOverlayMaxPointsPerSegment;
    // The smallest pixel size of the step, so no zoom inside it draws fewer points than asked.
    density.unitsPerPoint = kOverlayPixelsPerPoint * std::exp2(0.5 * pixelStep);
#ifdef ROTO_BEZIER_EVAL_ITERATIVE
    const int nbPointsPerSegment = adaptive ? -1 : kOverlayMaxPointsPerSegment;
#endif

    std::shared_ptr<BezierOverlayPolygons> polygons = std::make_shared<BezierOverlayPolygons>();
    const RectD empty(std::numeric_limits<double>::infinity(),
                      std::numeric_limits<double>::infinity(),
                      -std::numeric_limits<double>::infinity(),
                      -std::numeric_limits<double>::infinity());
    polygons->curveBBox = empty;
    polygons->featherBBox = empty;
    polygons->hasFeather = withFeather;
    {
        std::list<ParametricPoint> points;
        evaluateAtTime_DeCasteljau_internal(true, time, 0,
#ifdef ROTO_BEZIER_EVAL_ITERATIVE
                                            nbPointsPerSegment,
#else
                                            1,
#endif
                                            nullptr, &points, &polygons->curveBBox, density);
        appendVertices(points, &polygons->curve);
    }
    if (withFeather) {
        std::list<ParametricPoint> points;
        evaluateFeatherPointsAtTime_DeCasteljau_internal(true, time, 0,
#ifdef ROTO_BEZIER_EVAL_ITERATIVE
                                                         nbPointsPerSegment,
#else
                                                         1,
#endif
                                                         true, nullptr, &points, &polygons->featherBBox, density);
        appendVertices(points, &polygons->feather);
    }
    // Every point and handle is read and transformed as isNearbyTangent() does, so the box holds
    // the very values it compares.
    polygons->handleBBox = empty;
    {
        const std::list<BezierCPPtr>* lists[] = { &getControlPoints(), &getFeatherPoints() };
        for (const std::list<BezierCPPtr>* list : lists) {
            for (std::list<BezierCPPtr>::const_iterator it = list->begin(); it != list->end(); ++it) {
                Transform::Point3D p, left, right;
                p.z = left.z = right.z = 1;
                (*it)->getPositionAtTime(true, time, ViewIdx(0), &p.x, &p.y);
                (*it)->getLeftBezierPointAtTime(true, time, ViewIdx(0), &left.x, &left.y);
                (*it)->getRightBezierPointAtTime(true, time, ViewIdx(0), &right.x, &right.y);
                extendOverlayBBox(Transform::matApplyProjected(transform, p), &polygons->handleBBox);
                extendOverlayBBox(Transform::matApplyProjected(transform, left), &polygons->handleBBox);
                extendOverlayBBox(Transform::matApplyProjected(transform, right), &polygons->handleBBox);
            }
        }
    }

    _imp->overlayPolygons = polygons;
    _imp->overlayTime = time;
    _imp->overlayGeometryGeneration = geometryGeneration;
    _imp->overlayGuiEditGeneration = guiEditGeneration;
    _imp->overlayTrackLinkHash = trackLinkHash;
    _imp->overlayTransform = transform;
    _imp->overlayAdaptive = adaptive;
    _imp->overlayPixelStep = pixelStep;

    return polygons;
} // Bezier::getOverlayPolygons

const std::list<BezierCPPtr> &
Bezier::getControlPoints() const
{
    ///only called on the main-thread
    assert( QThread::currentThread() == qApp->thread() );

    return _imp->guiPoints;
}

//protected only
std::list<BezierCPPtr> &
Bezier::getControlPoints_internal()
{
    return _imp->guiPoints;
}

std::list<BezierCPPtr>
Bezier::getControlPoints_mt_safe(bool useGuiCurve) const
{
    QMutexLocker l(&itemMutex);

    return _imp->pointsFor(useGuiCurve);
}

const std::list<BezierCPPtr> &
Bezier::getFeatherPoints() const
{
    ///only called on the main-thread
    assert( QThread::currentThread() == qApp->thread() );

    return _imp->guiFeatherPoints;
}

std::list<BezierCPPtr>
Bezier::getFeatherPoints_mt_safe(bool useGuiCurve) const
{
    QMutexLocker l(&itemMutex);

    return _imp->featherPointsFor(useGuiCurve);
}

std::pair<BezierCPPtr, BezierCPPtr>
Bezier::isNearbyControlPoint(double x,
                             double y,
                             double acceptance,
                             ControlPointSelectionPrefEnum pref,
                             int* index,
                             OverlayHitLookups* lookups) const
{
    ///only called on the main-thread
    assert( QThread::currentThread() == qApp->thread() );
    double time = getContext()->getTimelineCurrentTime();
    Transform::Matrix3x3 transform;
    RectD bbox;
    if (getCachedOverlayBBox(time, &transform, &bbox, lookups) && overlayBBoxMisses(bbox, x, y, acceptance)) {
        *index = -1;

        return std::make_pair(BezierCPPtr(), BezierCPPtr());
    }
    QMutexLocker l(&itemMutex);
    BezierCPPtr cp, fp;

    switch (pref) {
    case eControlPointSelectionPrefFeatherFirst: {
        BezierCPs::const_iterator itF = _imp->findFeatherPointNearby(x, y, acceptance, time, ViewIdx(0), transform, index);
        if (itF != _imp->guiFeatherPoints.end()) {
            fp = *itF;
            BezierCPs::const_iterator it = _imp->guiPoints.begin();
            std::advance(it, *index);
            cp = *it;

            return std::make_pair(fp, cp);
        } else {
            BezierCPs::const_iterator it = _imp->findControlPointNearby(x, y, acceptance, time, ViewIdx(0), transform, index);
            if (it != _imp->guiPoints.end()) {
                cp = *it;
                itF = _imp->guiFeatherPoints.begin();
                std::advance(itF, *index);
                fp = *itF;

                return std::make_pair(cp, fp);
            }
        }
        break;
    }
    case eControlPointSelectionPrefControlPointFirst:
    case eControlPointSelectionPrefWhateverFirst:
    default: {
        BezierCPs::const_iterator it = _imp->findControlPointNearby(x, y, acceptance, time, ViewIdx(0), transform, index);
        if (it != _imp->guiPoints.end()) {
            cp = *it;
            BezierCPs::const_iterator itF = _imp->guiFeatherPoints.begin();
            std::advance(itF, *index);
            fp = *itF;

            return std::make_pair(cp, fp);
        } else {
            BezierCPs::const_iterator itF = _imp->findFeatherPointNearby(x, y, acceptance, time, ViewIdx(0), transform, index);
            if (itF != _imp->guiFeatherPoints.end()) {
                fp = *itF;
                it = _imp->guiPoints.begin();
                std::advance(it, *index);
                cp = *it;

                return std::make_pair(fp, cp);
            }
        }
        break;
    }
    }

    ///empty pair
    *index = -1;

    return std::make_pair(cp, fp);
} // isNearbyControlPoint

int
Bezier::getControlPointIndex(const BezierCPPtr & cp) const
{
    return getControlPointIndex( cp.get() );
}

int
Bezier::getControlPointIndex(const BezierCP* cp) const
{
    ///only called on the main-thread
    assert(cp);
    QMutexLocker l(&itemMutex);
    int i = 0;
    for (BezierCPs::const_iterator it = _imp->guiPoints.begin(); it != _imp->guiPoints.end(); ++it, ++i) {
        if (it->get() == cp) {
            return i;
        }
    }

    return -1;
}

int
Bezier::getFeatherPointIndex(const BezierCPPtr & fp) const
{
    ///only called on the main-thread
    QMutexLocker l(&itemMutex);
    int i = 0;

    for (BezierCPs::const_iterator it = _imp->guiFeatherPoints.begin(); it != _imp->guiFeatherPoints.end(); ++it, ++i) {
        if (*it == fp) {
            return i;
        }
    }

    return -1;
}

BezierCPPtr
Bezier::getControlPointAtIndex(int index) const
{
    QMutexLocker l(&itemMutex);

    if ((index < 0) || (index >= (int)_imp->guiPoints.size())) {
        return BezierCPPtr();
    }

    BezierCPs::const_iterator it = _imp->guiPoints.begin();
    std::advance(it, index);

    return *it;
}

BezierCPPtr
Bezier::getFeatherPointAtIndex(int index) const
{
    QMutexLocker l(&itemMutex);

    if ((index < 0) || (index >= (int)_imp->guiFeatherPoints.size())) {
        return BezierCPPtr();
    }

    BezierCPs::const_iterator it = _imp->guiFeatherPoints.begin();
    std::advance(it, index);

    return *it;
}

void
Bezier::linkPointToTrack(int index,
                         const TrackMarkerPtr& marker,
                         double time)
{
    assert(QThread::currentThread() == qApp->thread());
    if (!marker) {
        throw std::invalid_argument("Bezier::linkPointToTrack: no track given.");
    }
    BezierCPPtr cp = getControlPointAtIndex(index);
    if (!cp) {
        throw std::invalid_argument("Bezier::linkPointToTrack: index out of range.");
    }
    BezierCPPtr fp = getFeatherPointAtIndex(index);
    const EditSide side(this);
    const bool useGuiCurve = side.useGuiCurve();
    {
        QMutexLocker l(&itemMutex);
        cp->linkToTrack(marker, time, useGuiCurve);
        if (fp && (fp != cp)) {
            fp->linkToTrack(marker, time, useGuiCurve);
        }
        if (!useGuiCurve) {
            copyInternalPointToGui(cp.get(), fp.get());
        }
    }
    if (useGuiCurve) {
        _imp->markGuiDirtyPoint(cp);
        _imp->markGuiDirtyPoint(fp);
    } else {
        invalidateContentHash();
    }
    invalidatePolygonOrientation();
    getContext()->refreshTrackLinkListeners();
    getContext()->evaluateChange();
}

bool
Bezier::setPointOverride(int index,
                         bool feather,
                         int component,
                         const KnobValueOverridePtr& valueOverride)
{
    assert(QThread::currentThread() == qApp->thread());
    if ((component < 0) || (component > 1) || (feather && !useFeatherPoints())) {
        return false;
    }
    const BezierCPPtr point = feather ? getFeatherPointAtIndex(index) : getControlPointAtIndex(index);
    if (!point) {
        return false;
    }
    if (point->getPositionOverride(true, component) == valueOverride) {
        return true;
    }
    // Loading a shape fills its lists without pairing them.
    const BezierCPPtr follower = feather ? BezierCPPtr() : getFeatherPointAtIndex(index);
    const RotoCurveContextPtr context = getContext();
    if (!context || !context->getNode()) {
        // A shape outside any node renders nowhere, and EditSide needs the node.
        QMutexLocker l(&itemMutex);
        if (follower) {
            follower->setOverrideLeader(point);
        }
        point->setPositionOverride(false, component, valueOverride);

        return true;
    }
    const EditSide side(this);
    const bool useGuiCurve = side.useGuiCurve();
    {
        QMutexLocker l(&itemMutex);
        if (follower) {
            follower->setOverrideLeader(point);
        }
        point->setPositionOverride(useGuiCurve, component, valueOverride);
    }
    if (useGuiCurve) {
        _imp->markGuiDirtyPoint(point);
    } else {
        invalidateContentHash();
    }
    invalidatePolygonOrientation();
    context->evaluateChange();

    return true;
}

KnobValueOverridePtr
Bezier::getPointOverride(int index,
                         bool feather,
                         int component) const
{
    const BezierCPPtr point = feather ? getFeatherPointAtIndex(index) : getControlPointAtIndex(index);

    return point ? point->getPositionOverride(true, component) : KnobValueOverridePtr();
}

bool
Bezier::hasPointOverrides() const
{
    QMutexLocker l(&itemMutex);
    for (const BezierCPs* list : { &_imp->guiPoints, &_imp->guiFeatherPoints }) {
        for (BezierCPs::const_iterator it = list->begin(); it != list->end(); ++it) {
            if ((*it)->hasPositionOverride(true)) {
                return true;
            }
        }
    }

    return false;
}

void
Bezier::clearPointOverrides()
{
    assert(QThread::currentThread() == qApp->thread());
    if (!hasPointOverrides()) {
        return;
    }
    const RotoCurveContextPtr context = getContext();
    if (!context || !context->getNode()) {
        QMutexLocker l(&itemMutex);
        for (const BezierCPs* list : { &_imp->guiPoints, &_imp->guiFeatherPoints }) {
            for (BezierCPs::const_iterator it = list->begin(); it != list->end(); ++it) {
                for (int component = 0; component < 2; ++component) {
                    (*it)->setPositionOverride(false, component, KnobValueOverridePtr());
                }
            }
        }

        return;
    }
    const EditSide side(this);
    const bool useGuiCurve = side.useGuiCurve();
    std::list<BezierCPPtr> cleared;
    {
        QMutexLocker l(&itemMutex);
        for (const BezierCPs* list : { &_imp->guiPoints, &_imp->guiFeatherPoints }) {
            for (BezierCPs::const_iterator it = list->begin(); it != list->end(); ++it) {
                if (!(*it)->hasPositionOverride(true)) {
                    continue;
                }
                for (int component = 0; component < 2; ++component) {
                    (*it)->setPositionOverride(useGuiCurve, component, KnobValueOverridePtr());
                }
                cleared.push_back(*it);
            }
        }
    }
    if (useGuiCurve) {
        for (const BezierCPPtr& point : cleared) {
            _imp->markGuiDirtyPoint(point);
        }
    } else {
        invalidateContentHash();
    }
    invalidatePolygonOrientation();
    context->evaluateChange();
}

void
Bezier::unlinkPoint(int index,
                    bool bake)
{
    assert(QThread::currentThread() == qApp->thread());
    BezierCPPtr cp = getControlPointAtIndex(index);
    if (!cp) {
        throw std::invalid_argument("Bezier::unlinkPoint: index out of range.");
    }
    BezierCPPtr fp = getFeatherPointAtIndex(index);
    if (fp == cp) {
        fp.reset();
    }
    if (!cp->isLinkedToTrack() && (!fp || !fp->isLinkedToTrack())) {
        return;
    }

    const EditSide side(this);
    const bool useGuiCurve = side.useGuiCurve();
    std::set<double> frames;
    if (bake) {
        TrackMarkerPtr marker = cp->getResolvedTrack();
        if (!marker && fp) {
            marker = fp->getResolvedTrack();
        }
        if (marker) {
            std::set<double> keys;
            marker->getCenterKeyframes(&keys);
            if (!keys.empty()) {
                for (double f = std::ceil(*keys.begin()); f <= std::floor(*keys.rbegin()); f += 1.) {
                    frames.insert(f);
                }
            }
        }
        {
            QMutexLocker l(&itemMutex);
            _imp->getKeyframeTimes(useGuiCurve, &frames);
        }
        if (frames.empty()) {
            frames.insert(getContext()->getTimelineCurrentTime());
        }
        // Key the whole curve, so every point keeps the same keyframes.
        for (std::set<double>::const_iterator it = frames.begin(); it != frames.end(); ++it) {
            setKeyframeInternal(*it, useGuiCurve);
        }
    }

    struct BakedValue {
        double x, y, lx, ly, rx, ry;
    };
    std::vector<BakedValue> cpValues, fpValues;
    for (int pass = 0; pass < 2; ++pass) {
        const BezierCPPtr& p = (pass == 0) ? cp : fp;
        std::vector<BakedValue>& values = (pass == 0) ? cpValues : fpValues;
        if (!p || !p->isLinkedToTrack()) {
            continue;
        }
        for (std::set<double>::const_iterator it = frames.begin(); it != frames.end(); ++it) {
            BakedValue v;
            p->getPositionAtTime(useGuiCurve, *it, ViewIdx(0), &v.x, &v.y);
            p->getLeftBezierPointAtTime(useGuiCurve, *it, ViewIdx(0), &v.lx, &v.ly, false);
            p->getRightBezierPointAtTime(useGuiCurve, *it, ViewIdx(0), &v.rx, &v.ry, false);
            // Keys are what the point returns to once undriven, so the override is left out. The
            // setters below take an additive offset off themselves.
            double dx, dy;
            if (p->getOverrideOffsetAtTime(useGuiCurve, *it, &dx, &dy)) {
                double ax, ay;
                p->getAdditiveOffsetAtTime(useGuiCurve, *it, &ax, &ay);
                dx -= ax;
                dy -= ay;
                v.x -= dx;
                v.y -= dy;
                v.lx -= dx;
                v.ly -= dy;
                v.rx -= dx;
                v.ry -= dy;
            }
            values.push_back(v);
        }
    }

    {
        QMutexLocker l(&itemMutex);
        for (int pass = 0; pass < 2; ++pass) {
            const BezierCPPtr& p = (pass == 0) ? cp : fp;
            const std::vector<BakedValue>& values = (pass == 0) ? cpValues : fpValues;
            if (!p || !p->isLinkedToTrack()) {
                continue;
            }
            p->unlinkFromTrack(useGuiCurve);
            std::size_t i = 0;
            for (std::set<double>::const_iterator it = frames.begin(); it != frames.end() && i < values.size(); ++it, ++i) {
                p->setPositionAtTime(useGuiCurve, *it, values[i].x, values[i].y);
                p->setLeftBezierPointAtTime(useGuiCurve, *it, values[i].lx, values[i].ly);
                p->setRightBezierPointAtTime(useGuiCurve, *it, values[i].rx, values[i].ry);
            }
        }
        if (!useGuiCurve) {
            copyInternalPointsToGuiPoints();
        }
    }
    if (useGuiCurve) {
        _imp->markGuiDirtyPoint(cp);
        _imp->markGuiDirtyPoint(fp);
    } else {
        invalidateContentHash();
    }
    invalidatePolygonOrientation();
    getContext()->refreshTrackLinkListeners();
    getContext()->evaluateChange();
}

BezierCPs
Bezier::allPointsLocked() const
{
    assert(!itemMutex.tryLock());
    BezierCPs ret = _imp->points;
    ret.insert(ret.end(), _imp->featherPoints.begin(), _imp->featherPoints.end());
    if ((_imp->points != _imp->guiPoints) || (_imp->featherPoints != _imp->guiFeatherPoints)) {
        std::set<BezierCP*> seen;
        for (BezierCPs::const_iterator it = ret.begin(); it != ret.end(); ++it) {
            seen.insert(it->get());
        }
        for (int pass = 0; pass < 2; ++pass) {
            const BezierCPs& list = (pass == 0) ? _imp->guiPoints : _imp->guiFeatherPoints;
            for (BezierCPs::const_iterator it = list.begin(); it != list.end(); ++it) {
                if (seen.insert(it->get()).second) {
                    ret.push_back(*it);
                }
            }
        }
    }

    return ret;
}

bool
Bezier::hasTrackLinks() const
{
    // Read before the lists: an edit after the read leaves the answer stored against an old key.
    const U64 epoch = BezierCP::getTrackLinkEpoch();
    QMutexLocker l(&itemMutex);
    const U64 listGeneration = _imp->pointListGeneration.load(std::memory_order_acquire);
    if (_imp->trackLinksKnown && (_imp->trackLinksEpoch == epoch) && (_imp->trackLinksListGeneration == listGeneration)) {
        return _imp->trackLinks;
    }
    _imp->trackLinks = anyPointTrackLinkedLocked();
    _imp->trackLinksEpoch = epoch;
    _imp->trackLinksListGeneration = listGeneration;
    _imp->trackLinksKnown = true;

    return _imp->trackLinks;
}

bool
Bezier::anyPointTrackLinkedLocked() const
{
    // Walks the lists in place rather than through allPointsLocked(): the overlay asks every
    // shape on every redraw, and a point listed twice answers the same.
    const BezierCPs* lists[] = { &_imp->points, &_imp->featherPoints, &_imp->guiPoints, &_imp->guiFeatherPoints };
    for (const BezierCPs* list : lists) {
        for (BezierCPs::const_iterator it = list->begin(); it != list->end(); ++it) {
            if ((*it)->isLinkedToTrack(false) || (*it)->isLinkedToTrack(true)) {
                return true;
            }
        }
    }

    return false;
}

bool
Bezier::refreshTrackLinks(double time,
                          std::list<std::string>* missing)
{
    BezierCPs points;
    {
        QMutexLocker l(&itemMutex);
        points = allPointsLocked();
    }
    bool changed = false;
    for (BezierCPs::const_iterator it = points.begin(); it != points.end(); ++it) {
        if (!(*it)->isLinkedToTrack()) {
            continue;
        }
        changed |= (*it)->updateTrackLinkState(time);
        if (missing && !(*it)->getResolvedTrack()) {
            const std::string name = (*it)->getTrackLinkTrackerName() + " / " + (*it)->getTrackLinkTrackName();
            if (std::find(missing->begin(), missing->end(), name) == missing->end()) {
                missing->push_back(name);
            }
        }
    }
    if (changed) {
        invalidateContentHash();
    }

    return changed;
}

void
Bezier::appendLiveContentHash(ContentHasher& h) const
{
    RotoDrawableItem::appendLiveContentHash(h);

    // Unlinked curves, the usual case, skip copying their points.
    if (!hasTrackLinks()) {
        return;
    }
    BezierCPs points;
    {
        QMutexLocker l(&itemMutex);
        points = allPointsLocked();
    }
    // Renders follow the internal link and the overlay the GUI one, which differ while a link
    // change made during a render waits to be written back.
    for (BezierCPs::const_iterator it = points.begin(); it != points.end(); ++it) {
        TrackMarkerPtr renderMarker;
        for (int gui = 0; gui < 2; ++gui) {
            if (!(*it)->isLinkedToTrack(gui == 1)) {
                continue;
            }
            TrackMarkerPtr marker = (*it)->getResolvedTrack(gui == 1);
            if ((gui == 1) && (marker == renderMarker) && (*it)->isLinkedToTrack(false)) {
                continue;
            }
            renderMarker = marker;
            KnobDoublePtr centre = marker ? marker->getCenterKnob() : KnobDoublePtr();
            h.appendBool(bool(centre));
            if (centre) {
                h.appendU64(centre->getContentHash());
            }
        }
    }
}

bool
Bezier::readsUntrackedContentState() const
{
    // A linked point follows its track's centre knob, which belongs to no item.
    return hasTrackLinks();
}

std::list<std::pair<BezierCPPtr, BezierCPPtr> >
Bezier::controlPointsWithinRect(double l,
                                double r,
                                double b,
                                double t,
                                double acceptance,
                                int mode) const
{
    return controlPointsWhere([=](double x, double y) {
        return (x >= (l - acceptance)) && (x <= (r + acceptance)) && (y >= (b - acceptance)) && (y <= (t - acceptance));
    },
                              mode);
}

std::list<std::pair<BezierCPPtr, BezierCPPtr>>
Bezier::controlPointsWhere(const std::function<bool(double x, double y)>& inside,
                           int mode) const
{
    ///only called on the main-thread
    assert(QThread::currentThread() == qApp->thread());
    double time = getContext()->getTimelineCurrentTime();
    // The rectangle is drawn over the points where the viewer shows them. Read before itemMutex,
    // which a context's composeItemTransform may lock.
    Transform::Matrix3x3 transform;
    getTransformAtTime(time, &transform);

    struct Shown {
        BezierCPPtr point;
        BezierCPPtr counterpart;
        double x;
        double y;
    };
    std::vector<Shown> points, feathers;
    {
        QMutexLocker locker(&itemMutex);
        const auto shownPosition = [&](const BezierCP& cp, double* x, double* y) {
            Transform::Point3D p(0., 0., 1.);
            cp.getPositionAtTime(true, time, ViewIdx(0), &p.x, &p.y);
            p = Transform::matApplyProjected(transform, p);
            *x = p.x;
            *y = p.y;
        };
        const auto collect = [&](const BezierCPs& from, const BezierCPs& counterparts, std::vector<Shown>* to) {
            BezierCPs::const_iterator itC = counterparts.begin();
            for (BezierCPs::const_iterator it = from.begin(); (it != from.end()) && (itC != counterparts.end()); ++it, ++itC) {
                Shown shown { *it, *itC, 0., 0. };
                shownPosition(**it, &shown.x, &shown.y);
                to->push_back(shown);
            }
        };
        if ((mode == 0) || (mode == 1)) {
            collect(_imp->guiPoints, _imp->guiFeatherPoints, &points);
        }
        if ((mode == 0) || (mode == 2)) {
            collect(_imp->guiFeatherPoints, _imp->guiPoints, &feathers);
        }
    }

    // inside may map each point through other nodes' warps, so it runs without itemMutex held.
    std::list<std::pair<BezierCPPtr, BezierCPPtr>> ret;
    for (const Shown& shown : points) {
        if (inside(shown.x, shown.y)) {
            ret.push_back(std::make_pair(shown.point, shown.counterpart));
        }
    }
    for (const Shown& shown : feathers) {
        if (!inside(shown.x, shown.y)) {
            continue;
        }
        bool found = false;
        for (const std::pair<BezierCPPtr, BezierCPPtr>& existing : ret) {
            if (existing.first == shown.counterpart) {
                found = true;
                break;
            }
        }
        if (!found) {
            ret.push_back(std::make_pair(shown.point, shown.counterpart));
        }
    }

    return ret;
} // controlPointsWhere

BezierCPPtr
Bezier::getFeatherPointForControlPoint(const BezierCPPtr & cp) const
{
    assert( !cp->isFeatherPoint() );
    int index = getControlPointIndex(cp);
    assert(index != -1);

    return getFeatherPointAtIndex(index);
}

BezierCPPtr
Bezier::getControlPointForFeatherPoint(const BezierCPPtr & fp) const
{
    assert( fp->isFeatherPoint() );
    int index = getFeatherPointIndex(fp);
    assert(index != -1);
    if (index == -1) {
        return BezierCPPtr();
    }

    return getControlPointAtIndex(index);
}

void
Bezier::leftDerivativeAtPoint(bool useGuiCurves,
                              double time,
                              const BezierCP & p,
                              const BezierCP & prev,
                              const Transform::Matrix3x3& transform,
                              double *dx,
                              double *dy)
{
    ///First-off, determine if the segment is a linear/quadratic/cubic bezier segment.
    assert( !p.equalsAtTime(useGuiCurves, time, ViewIdx(0), prev) );
    bool p0equalsP1, p1equalsP2, p2equalsP3;
    Transform::Point3D p0, p1, p2, p3;
    p0.z = p1.z = p2.z = p3.z = 1;
    prev.getPositionAtTime(useGuiCurves, time, ViewIdx(0), &p0.x, &p0.y);
    prev.getRightBezierPointAtTime(useGuiCurves, time, ViewIdx(0), &p1.x, &p1.y);
    p.getLeftBezierPointAtTime(useGuiCurves, time, ViewIdx(0), &p2.x, &p2.y);
    p.getPositionAtTime(useGuiCurves, time, ViewIdx(0), &p3.x, &p3.y);
    p0equalsP1 = p0.x == p1.x && p0.y == p1.y;
    p1equalsP2 = p1.x == p2.x && p1.y == p2.y;
    p2equalsP3 = p2.x == p3.x && p2.y == p3.y;

    p0 = Transform::matApplyProjected(transform, p0);
    p1 = Transform::matApplyProjected(transform, p1);
    p2 = Transform::matApplyProjected(transform, p2);
    p3 = Transform::matApplyProjected(transform, p3);

    int degree = 3;
    if (p0equalsP1) {
        --degree;
    }
    if (p1equalsP2) {
        --degree;
    }
    if (p2equalsP3) {
        --degree;
    }
    assert(degree >= 1 && degree <= 3);

    ///derivatives for t == 1.
    if (degree == 1) {
        *dx = p0.x - p3.x;
        *dy = p0.y - p3.y;
    } else if (degree == 2) {
        if (p0equalsP1) {
            p1 = p2;
        }
        *dx = 2. * (p1.x - p3.x);
        *dy = 2. * (p1.y - p3.y);
    } else {
        *dx = 3. * (p2.x - p3.x);
        *dy = 3. * (p2.y - p3.y);
    }
}

void
Bezier::rightDerivativeAtPoint(bool useGuiCurves,
                               double time,
                               const BezierCP & p,
                               const BezierCP & next,
                               const Transform::Matrix3x3& transform,
                               double *dx,
                               double *dy)
{
    ///First-off, determine if the segment is a linear/quadratic/cubic bezier segment.
    assert( !p.equalsAtTime(useGuiCurves, time, ViewIdx(0), next) );
    bool p0equalsP1, p1equalsP2, p2equalsP3;
    Transform::Point3D p0, p1, p2, p3;
    p0.z = p1.z = p2.z = p3.z = 1;
    p.getPositionAtTime(useGuiCurves, time, ViewIdx(0), &p0.x, &p0.y);
    p.getRightBezierPointAtTime(useGuiCurves, time, ViewIdx(0), &p1.x, &p1.y);
    next.getLeftBezierPointAtTime(useGuiCurves, time, ViewIdx(0), &p2.x, &p2.y);
    next.getPositionAtTime(useGuiCurves, time, ViewIdx(0), &p3.x, &p3.y);
    p0equalsP1 = p0.x == p1.x && p0.y == p1.y;
    p1equalsP2 = p1.x == p2.x && p1.y == p2.y;
    p2equalsP3 = p2.x == p3.x && p2.y == p3.y;

    p0 = Transform::matApplyProjected(transform, p0);
    p1 = Transform::matApplyProjected(transform, p1);
    p2 = Transform::matApplyProjected(transform, p2);
    p3 = Transform::matApplyProjected(transform, p3);

    int degree = 3;
    if (p0equalsP1) {
        --degree;
    }
    if (p1equalsP2) {
        --degree;
    }
    if (p2equalsP3) {
        --degree;
    }
    assert(degree >= 1 && degree <= 3);

    ///derivatives for t == 0.
    if (degree == 1) {
        *dx = p3.x - p0.x;
        *dy = p3.y - p0.y;
    } else if (degree == 2) {
        if (p0equalsP1) {
            p1 = p2;
        }
        *dx = 2. * (p1.x - p0.x);
        *dy = 2. * (p1.y - p0.y);
    } else {
        *dx = 3. * (p1.x - p0.x);
        *dy = 3. * (p1.y - p0.y);
    }
}

void
Bezier::getKeyframeTimes(std::set<double> *times) const
{
    QMutexLocker l(&itemMutex);

    _imp->getKeyframeTimes(true, times);
}

void
Bezier::getKeyframeTimesAndInterpolation(std::list<std::pair<double, KeyframeTypeEnum> > *keys) const
{
    QMutexLocker l(&itemMutex);

    if (_imp->guiPoints.empty()) {
        return;
    }
    _imp->guiPoints.front()->getKeyFrames(true, keys);
}

int
Bezier::getPreviousKeyframeTime(double time) const
{
    std::set<double> times;
    QMutexLocker l(&itemMutex);

    _imp->getKeyframeTimes(true, &times);
    for (std::set<double>::reverse_iterator it = times.rbegin(); it != times.rend(); ++it) {
        if (*it < time) {
            return *it;
        }
    }

    return std::numeric_limits<int>::min();
}

int
Bezier::getNextKeyframeTime(double time) const
{
    std::set<double> times;
    QMutexLocker l(&itemMutex);

    _imp->getKeyframeTimes(true, &times);
    for (std::set<double>::iterator it = times.begin(); it != times.end(); ++it) {
        if (*it > time) {
            return *it;
        }
    }

    return std::numeric_limits<int>::max();
}

int
Bezier::getKeyFrameIndex(double time) const
{
    QMutexLocker l(&itemMutex);

    if (_imp->guiPoints.empty()) {
        return -1;
    }

    return _imp->guiPoints.front()->getKeyFrameIndex(true, time);
}

void
Bezier::setKeyFrameInterpolation(KeyframeTypeEnum interp,
                                 int index)
{
    const EditSide side(this);
    const bool useGuiCurve = side.useGuiCurve();
    double time = 0.;
    bool hasTime = false;
    {
        QMutexLocker l(&itemMutex);
        bool useFeather = useFeatherPoints();
        BezierCPs::iterator fp = _imp->guiFeatherPoints.begin();

        if (!_imp->guiPoints.empty()) {
            time = _imp->guiPoints.front()->getKeyframeTime(useGuiCurve, index);
            hasTime = time != std::numeric_limits<int>::max();
        }
        // The viewer overlay draws the GUI curves, and later edits copy key tangents from the
        // internal curves to them, so both must carry the same interpolation.
        for (BezierCPs::iterator it = _imp->guiPoints.begin(); it != _imp->guiPoints.end(); ++it) {
            if (!useGuiCurve) {
                (*it)->setKeyFrameInterpolation(false, interp, index);
            }
            (*it)->setKeyFrameInterpolation(true, interp, index);

            if (useFeather) {
                if (!useGuiCurve) {
                    (*fp)->setKeyFrameInterpolation(false, interp, index);
                }
                (*fp)->setKeyFrameInterpolation(true, interp, index);
                ++fp;
            }
        }
    }
    if (useGuiCurve) {
        if (hasTime) {
            invalidatePolygonOrientation(true, time);
        }

        return;
    }
    invalidateContentHash();
    if (hasTime) {
        invalidatePolygonOrientation(false, time);
        invalidatePolygonOrientation(true, time);
    } else {
        invalidatePolygonOrientation();
    }
}

void
Bezier::point_line_intersection(const Point &p1,
                                const Point &p2,
                                const Point &pos,
                                int *winding)
{
    double x1 = p1.x;
    double y1 = p1.y;
    double x2 = p2.x;
    double y2 = p2.y;
    double y = pos.y;
    int dir = 1;

    if ( qFuzzyCompare(y1, y2) ) {
        // ignore horizontal lines according to scan conversion rule
        return;
    } else if (y2 < y1) {
        double x_tmp = x2; x2 = x1; x1 = x_tmp;
        double y_tmp = y2; y2 = y1; y1 = y_tmp;
        dir = -1;
    }

    if ( (y >= y1) && (y < y2) ) {
        double x = x1 + ( (x2 - x1) / (y2 - y1) ) * (y - y1);

        // count up the winding number if we're
        if (x <= pos.x) {
            (*winding) += dir;
        }
    }
}

bool
Bezier::isFeatherPolygonClockwiseOrientedInternal(bool useGuiCurve,
                                                  double time) const
{
    assert(!itemMutex.tryLock());
    const BezierCPs& cps = _imp->pointsFor(useGuiCurve);
    const int kfCount = cps.empty() ? 0 : cps.front()->getKeyframesCount(useGuiCurve);

    if (kfCount == 0) {
        bool& dirty = useGuiCurve ? _imp->guiIsClockwiseOrientedStaticDirty : _imp->isClockwiseOrientedStaticDirty;
        if (dirty) {
            computePolygonOrientation(useGuiCurve, 0, true);
            dirty = false;
        }

        return useGuiCurve ? _imp->guiIsClockwiseOrientedStatic : _imp->isClockwiseOrientedStatic;
    }

    const std::map<double, bool>& cache = useGuiCurve ? _imp->guiIsClockwiseOriented : _imp->isClockwiseOriented;
    std::map<double, bool>::const_iterator it = cache.find(time);
    if (it == cache.end()) {
        computePolygonOrientation(useGuiCurve, time, false);
        it = cache.find(time);
    }

    return (it != cache.end()) ? it->second : false;
}

bool
Bezier::isFeatherPolygonClockwiseOriented(bool useGuiCurve,
                                          double time) const
{
    QMutexLocker k(&itemMutex);

    return isFeatherPolygonClockwiseOrientedInternal(useGuiCurve, time);
}

void
Bezier::setAutoOrientationComputation(bool autoCompute)
{
    assert( QThread::currentThread() == qApp->thread() );
    _imp->autoRecomputeOrientation = autoCompute;
}

void
Bezier::invalidatePolygonOrientation(bool useGuiCurve,
                                     double time)
{
    if (useGuiCurve) {
        _imp->markGuiDirtyAtTime(time);
    }
    QMutexLocker k(&itemMutex);
    if (!_imp->autoRecomputeOrientation) {
        return;
    }
    eraseOrientationAroundTime(useGuiCurve, time);
}

void
Bezier::invalidatePolygonOrientation()
{
    QMutexLocker k(&itemMutex);

    if (!_imp->autoRecomputeOrientation) {
        return;
    }
    eraseOrientation(false);
    eraseOrientation(true);
}

void
Bezier::getOrientationSpan(bool useGuiCurve,
                           double time,
                           double* from,
                           double* to) const
{
    const BezierCPs& cps = _imp->pointsFor(useGuiCurve);
    if (cps.empty()) {
        *from = -std::numeric_limits<double>::infinity();
        *to = std::numeric_limits<double>::infinity();

        return;
    }
    cps.front()->getKeyframeTimesAround(useGuiCurve, time, 2, from, to);
}

void
Bezier::eraseOrientationAroundTime(bool useGuiCurve,
                                   double time)
{
    assert(!itemMutex.tryLock());
    double from, to;
    getOrientationSpan(useGuiCurve, time, &from, &to);
    std::map<double, bool>& cache = useGuiCurve ? _imp->guiIsClockwiseOriented : _imp->isClockwiseOriented;
    cache.erase(cache.lower_bound(from), cache.upper_bound(to));
    if (useGuiCurve) {
        _imp->guiIsClockwiseOrientedStaticDirty = true;
    } else {
        _imp->isClockwiseOrientedStaticDirty = true;
    }
}

void
Bezier::eraseOrientation(bool useGuiCurve)
{
    assert(!itemMutex.tryLock());
    if (useGuiCurve) {
        _imp->guiIsClockwiseOriented.clear();
        _imp->guiIsClockwiseOrientedStaticDirty = true;
    } else {
        _imp->isClockwiseOriented.clear();
        _imp->isClockwiseOrientedStaticDirty = true;
    }
}

/*
   The algorithm to know which side is the outside of a polygon consists in computing the global polygon orientation.
   To compute the orientation, compute its surface. If positive the polygon is clockwise, if negative it's counterclockwise.
   to compute the surface, take the starting point of the polygon, and imagine a fan made of all the triangles
   pointing at this point. The surface of a tringle is half the cross-product of two of its sides issued from
   the same point (the starting point of the polygon, in this case.
   The orientation of a polygon has to be computed only once for each modification of the polygon (whenever it's edited), and
   should be stored with the polygon.
   Of course an 8-shaped polygon doesn't have an outside, but it still has an orientation. The feather direction
   should follow this orientation.
 */
void
Bezier::computePolygonOrientation(bool useGuiCurves,
                                  double time,
                                  bool isStatic) const
{
    //Private - should already be locked
    assert( !itemMutex.tryLock() );

    const BezierCPs& points = _imp->pointsFor(useGuiCurves);
    if (points.size() <= 1) {
        return;
    }

    bool useFeather = useFeatherPoints();
    const BezierCPs& cps = useFeather ? _imp->featherPointsFor(useGuiCurves) : points;
    double polygonSurface = 0.;
    if (points.size() == 2) {
        //It does not matter since there are only 2 points
        polygonSurface = -1;
    } else {
        Point originalPoint;
        BezierCPs::const_iterator it = cps.begin();
        (*it)->getPositionAtTime(useGuiCurves, time, ViewIdx(0), &originalPoint.x, &originalPoint.y);
        ++it;
        BezierCPs::const_iterator next = it;
        if ( next != cps.end() ) {
            ++next;
        }
        for (; next != cps.end(); ++it, ++next) {
            assert( it != cps.end() );
            double x, y;
            (*it)->getPositionAtTime(useGuiCurves, time, ViewIdx(0), &x, &y);
            double xN, yN;
            (*next)->getPositionAtTime(useGuiCurves, time, ViewIdx(0), &xN, &yN);
            Point u;
            u.x = x - originalPoint.x;
            u.y = y - originalPoint.y;

            Point v;
            v.x = xN - originalPoint.x;
            v.y = yN - originalPoint.y;

            //This is the area of the parallelogram defined by the U and V sides
            //Since a triangle is half a parallelogram, just half the cross-product
            double crossProduct = v.y * u.x - v.x * u.y;
            polygonSurface += (crossProduct / 2.);
        }
    } // for()
    if (isStatic) {
        if (!useGuiCurves) {
            _imp->isClockwiseOrientedStatic = polygonSurface < 0;
        } else {
            _imp->guiIsClockwiseOrientedStatic = polygonSurface < 0;
        }
    } else {
        if (!useGuiCurves) {
            _imp->isClockwiseOriented[time] = polygonSurface < 0;
        } else {
            _imp->guiIsClockwiseOriented[time] = polygonSurface < 0;
        }
    }
} // Bezier::computePolygonOrientation

/**
 * @brief Computes the location of the feather extent relative to the current feather point position and
 * the given feather distance.
 * In the case the control point and the feather point of the bezier are distinct, this function just makes use
 * of Thales theorem.
 * If the feather point and the control point are equal then this function computes the left and right derivative
 * of the bezier at that point to determine the direction in which the extent is.
 * @returns The delta from the given feather point to apply to find out the extent position.
 *
 * Note that the delta will be applied to fp.
 **/
Point
Bezier::expandToFeatherDistance(bool useGuiCurve,
                                const Point & cp, //< the point
                                Point* fp, //< the feather point
                                double featherDistance, //< feather distance
                                double time, //< time
                                bool clockWise, //< is the bezier  clockwise oriented or not
                                const Transform::Matrix3x3& transform,
                                BezierCPs::const_iterator prevFp, //< iterator pointing to the feather before curFp
                                BezierCPs::const_iterator curFp, //< iterator pointing to fp
                                BezierCPs::const_iterator nextFp) //< iterator pointing after curFp
{
    Point ret;

    if (featherDistance != 0) {
        ///shortcut when the feather point is different than the control point
        if ((cp.x != fp->x) || (cp.y != fp->y)) {
            double dx = (fp->x - cp.x);
            double dy = (fp->y - cp.y);
            double dist = sqrt(dx * dx + dy * dy);
            ret.x = ( dx * (dist + featherDistance) ) / dist;
            ret.y = ( dy * (dist + featherDistance) ) / dist;
            fp->x =  ret.x + cp.x;
            fp->y =  ret.y + cp.y;
        } else {
            //compute derivatives to determine the feather extent
            double leftX, leftY, rightX, rightY, norm;
            Bezier::leftDerivativeAtPoint(useGuiCurve, time, **curFp, **prevFp, transform, &leftX, &leftY);
            Bezier::rightDerivativeAtPoint(useGuiCurve, time, **curFp, **nextFp, transform, &rightX, &rightY);
            norm = sqrt( (rightX - leftX) * (rightX - leftX) + (rightY - leftY) * (rightY - leftY) );

            ///normalize derivatives by their norm
            if (norm != 0) {
                ret.x = -( (rightY - leftY) / norm );
                ret.y = ( (rightX - leftX) / norm );
            } else {
                ///both derivatives are the same, use the direction of the left one
                norm = sqrt( (leftX - cp.x) * (leftX - cp.x) + (leftY - cp.y) * (leftY - cp.y) );
                if (norm != 0) {
                    ret.x = -( (leftY - cp.y) / norm );
                    ret.y = ( (leftX - cp.x) / norm );
                } else {
                    ///both derivatives and control point are equal, just use 0
                    ret.x = ret.y = 0;
                }
            }

            if (clockWise) {
                fp->x = cp.x + ret.x * featherDistance;
                fp->y = cp.y + ret.y * featherDistance;
            } else {
                fp->x = cp.x - ret.x * featherDistance;
                fp->y = cp.y - ret.y * featherDistance;
            }
        }
    } else {
        ret.x = ret.y = 0;
    }

    return ret;
} // expandToFeatherDistance

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_Bezier.cpp"
