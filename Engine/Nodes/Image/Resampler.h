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

#ifndef Engine_Nodes_Image_Resampler_h
#define Engine_Nodes_Image_Resampler_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <algorithm>
#include <cstddef>
#include <functional>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Image/TransformMath.h"
#include "Engine/RectD.h"
#include "Engine/RectI.h"

/*
 * Knob script names, labels and hints shared by every resampling node, as openfx-misc's
 * ofxsFilter.h and ofxsShutter.h declare them.
 */
#define kResamplerParamFilterType "filter"
#define kResamplerParamFilterTypeLabel "Filter"
#define kResamplerParamFilterTypeHint "Filtering algorithm - some filters may produce values outside of the initial range (*) or modify the values even if there is no movement (+)."
#define kResamplerParamFilterClamp "clamp"
#define kResamplerParamFilterClampLabel "Clamp"
#define kResamplerParamFilterClampHint "Clamp filter output within the original range - useful to avoid negative values in mattes"
#define kResamplerParamFilterBlackOutside "black_outside"
#define kResamplerParamFilterBlackOutsideLabel "Black outside"
#define kResamplerParamFilterBlackOutsideHint "Fill the area outside the source image with black"

#define kResamplerParamLobes "lobes"
#define kResamplerParamLobesLabel "Lobes"
#define kResamplerParamLobesHint "The lobes of the Sinc filter, which are also its radius in source pixels. More lobes are sharper, ring more and read more of the source."
#define kResamplerParamBicubicB "bicubicB"
#define kResamplerParamBicubicBLabel "Bicubic B"
#define kResamplerParamBicubicBHint "The B parameter of the Bicubic filter. Higher values blur more."
#define kResamplerParamBicubicC "bicubicC"
#define kResamplerParamBicubicCLabel "Bicubic C"
#define kResamplerParamBicubicCHint "The C parameter of the Bicubic filter. Higher values sharpen more."

#define kResamplerParamShutterOffset "shutterOffset"
#define kResamplerParamShutterOffsetLabel "Shutter Offset"
#define kResamplerParamShutterOffsetHint "Controls when the shutter should be open/closed. Ignored if there is no motion blur (i.e. shutter=0 or motionBlur=0)."
#define kResamplerParamShutterCustomOffset "shutterCustomOffset"
#define kResamplerParamShutterCustomOffsetLabel "Shutter Custom Offset"
#define kResamplerParamShutterCustomOffsetHint "When custom is selected, the shutter is open at current time plus this offset (in frames). Ignored if there is no motion blur (i.e. shutter=0 or motionBlur=0)."

NATRON_NAMESPACE_ENTER

/**
 * @brief The resampling core of the native spatial nodes: weighted filter kernels that widen
 * when minifying, the per-pixel loop (including motion blur) and the region helpers. Weights
 * are computed in double and pixels accumulated in float.
 *
 * Coordinates are pixel coordinates at the render scale: the centre of pixel (i, j) is
 * (i + 0.5, j + 0.5). Everything here is stateless and thread-safe; nothing spawns threads,
 * so a node parallelises by calling resampleRow() for disjoint rows from its own bands.
 *
 * Typical render of a Transform-like node, per plane:
 *  1. on the calling thread, read the knobs and the source image's bounds and pointer into a
 *     SourceImage (never read Image bounds inside band threads);
 *  2. buildSamplingTransforms() with a CanonicalTransformFn for the node's matrix, then
 *     concatenateInputTransform() if the host handed back an input transform;
 *  3. makeResampleParams(), choosing eFilterImpulse in draft render quality;
 *  4. for each row y of the window: resampleRow() into a float row, then apply mask x mix
 *     against the source pixel at (x, y), as the other image nodes do.
 * And for the region actions: getRegionOfDefinition() / getRegionOfInterest() with a
 * RegionParams filled from the same knobs.
 **/
namespace Resampler {
/// The filter choice, in the knob's option order.
enum FilterEnum {
    eFilterImpulse = 0,
    eFilterBox,
    eFilterBilinear,
    eFilterCubic,
    eFilterKeys,
    eFilterSimon,
    eFilterRifman,
    eFilterMitchell,
    eFilterParzen,
    eFilterNotch,
    eFilterLanczos2,
    eFilterLanczos3,
    eFilterLanczos4,
    eFilterSinc,
    eFilterBlackmanHarris,
    eFilterGaussian,
    eFilterBicubic,
};

/// The most taps a footprint reads per axis; a wider one spreads this many evenly over itself.
const int kFilterMaxTapsPerAxis = 81;

/**
 * @brief A filter choice with its parameters: lobes for eFilterSinc (2 to 8), B and C for
 * eFilterBicubic. Converts implicitly from FilterEnum, taking the knobs' defaults.
 **/
struct FilterSpec {
    FilterEnum filter;
    int lobes;
    double B;
    double C;

    FilterSpec(FilterEnum filter_ = eFilterCubic,
               int lobes_ = 4,
               double B_ = 1. / 3.,
               double C_ = 1. / 3.)
        : filter(filter_)
        , lobes(lobes_)
        , B(B_)
        , C(C_)
    {
    }

    /// The support of the unscaled kernel, in source pixels: weight(x) is 0 for |x| >= radius().
    double radius() const;

    /**
     * @brief The unnormalised kernel at x source pixels from the sample point, before scaling.
     * Lanczos and Sinc return exactly 1 at 0 and exactly 0 at nonzero integers.
     **/
    double weight(double x) const;
};

/// The shutterOffset choice, in the OFX option order.
enum ShutterOffsetEnum {
    eShutterOffsetCentered = 0,
    eShutterOffsetStart,
    eShutterOffsetEnd,
    eShutterOffsetCustom,
};

/// One option of a choice knob: label, hint and the option ID scripts use.
struct ChoiceOption {
    const char* label;
    const char* hint;
    const char* id;
};

/// The filter options, indexed by FilterEnum; the knob's default is eFilterCubic.
const std::vector<ChoiceOption>& filterOptions();

/// The four shutterOffset options, indexed by ShutterOffsetEnum.
const std::vector<ChoiceOption>& shutterOffsetOptions();

/// Source pixels the unscaled kernel spans along one axis: the width of its support, rounded up.
int filterTaps(const FilterSpec& filter);

/**
 * @brief Whether the clamp knob affects the filter: Keys, Simon, Rifman, Mitchell, Lanczos 2/3/4,
 * Sinc and Bicubic clamp to the range of the footprint's samples. Cubic is never clamped, and
 * Blackman-Harris, Gaussian, Parzen and Notch never overshoot.
 **/
bool filterHonoursClamp(FilterEnum filter);

/**
 * @brief How much a filter's footprint widens along one source axis, from that axis's row of the
 * back-transform's Jacobian: max(1, hypot(a, b)). A non-finite norm gives 1.
 **/
double kernelScale(double a, double b);

/**
 * @brief How far, in source pixels, a filter reads beyond the back-transformed window along one
 * source axis whose kernel scale is `scale` (kernelScale() of that axis's Jacobian row):
 * radius * scale - 0.5, so 0.5 for bilinear and cubic and 1.5 for the 4-tap filters at scale 1.
 * 0 for impulse and box. A scale below 1 or not finite counts as 1.
 **/
double filterRoIExpansion(const FilterSpec& filter, double scale = 1.);

///////////////////////////////////////////////////////////////////////////////
// 1-D filters. Ip, Ic, In, Ia are the samples at offsets -1, 0, +1, +2 from the
// sample at or left of the point, d in [0, 1] its distance from Ic.

inline double
clampValue(double I,
           double Ic,
           double In)
{
    double Imin = (std::min)(Ic, In);
    if (I < Imin) {
        return Imin;
    }
    double Imax = (std::max)(Ic, In);
    if (I > Imax) {
        return Imax;
    }
    return I;
}

inline double
filterLinear(double Ic,
             double In,
             double d)
{
    return Ic + d * (In - Ic);
}

inline double
filterCubic(double Ic,
            double In,
            double d,
            bool clamp)
{
    double I = Ic + d * d * ((-3 * Ic + 3 * In) + d * (2 * Ic - 2 * In));
    return clamp ? clampValue(I, Ic, In) : I;
}

/// Catmull-Rom (Mitchell-Netravali B = 0, C = 0.5).
inline double
filterKeys(double Ip,
           double Ic,
           double In,
           double Ia,
           double d,
           bool clamp)
{
    double I = Ic + d * ((-Ip + In) + d * ((2 * Ip - 5 * Ic + 4 * In - Ia) + d * (-Ip + 3 * Ic - 3 * In + Ia))) / 2;
    return clamp ? clampValue(I, Ic, In) : I;
}

/// B = 0, C = 0.75.
inline double
filterSimon(double Ip,
            double Ic,
            double In,
            double Ia,
            double d,
            bool clamp)
{
    double I = Ic + d * ((-3 * Ip + 3 * In) + d * ((6 * Ip - 9 * Ic + 6 * In - 3 * Ia) + d * (-3 * Ip + 5 * Ic - 5 * In + 3 * Ia))) / 4;
    return clamp ? clampValue(I, Ic, In) : I;
}

/// B = 0, C = 1.
inline double
filterRifman(double Ip,
             double Ic,
             double In,
             double Ia,
             double d,
             bool clamp)
{
    double I = Ic + d * ((-Ip + In) + d * ((2 * Ip - 2 * Ic + In - Ia) + d * (-Ip + Ic - In + Ia)));
    return clamp ? clampValue(I, Ic, In) : I;
}

/// B = C = 1/3.
inline double
filterMitchell(double Ip,
               double Ic,
               double In,
               double Ia,
               double d,
               bool clamp)
{
    double I = (Ip + 16 * Ic + In + d * ((-9 * Ip + 9 * In) + d * ((15 * Ip - 36 * Ic + 27 * In - 6 * Ia) + d * (-7 * Ip + 21 * Ic - 21 * In + 7 * Ia)))) / 18;
    return clamp ? clampValue(I, Ic, In) : I;
}

/// Cubic B-spline (B = 1, C = 0); never overshoots, so it takes no clamp.
inline double
filterParzen(double Ip,
             double Ic,
             double In,
             double Ia,
             double d)
{
    return (Ip + 4 * Ic + In + d * ((-3 * Ip + 3 * In) + d * ((3 * Ip - 6 * Ic + 3 * In) + d * (-Ip + 3 * Ic - 3 * In + Ia)))) / 6;
}

/// B = 1.5, C = -0.25; never overshoots, so it takes no clamp.
inline double
filterNotch(double Ip,
            double Ic,
            double In,
            double Ia,
            double d)
{
    return (Ip + 2 * Ic + In + d * ((-2 * Ip + 2 * In) + d * ((Ip - Ic - In + Ia)))) / 4;
}

/**
 * @brief The 1-D interpolation of the given filter between (Ip, Ic, In, Ia) at distance d from
 * Ic, applying clamp only where filterHonoursClamp() says so, here to the two centre samples.
 * Impulse picks Ic below d = 0.5 and In from it on, which is what the 2-D sampler's floor(x)
 * choice amounts to; box, which only differs from impulse when minifying, does the same. A filter
 * wider than four samples is truncated to them and renormalised, with its default parameters.
 **/
double filter1D(FilterEnum filter, double Ip, double Ic, double In, double Ia, double d, bool clamp);

/**
 * @brief The weights filter1D() gives the four samples at d (clamp off): w[0..3] for Ip, Ic,
 * In, Ia. They sum to 1 for every filter.
 **/
void filterWeights(FilterEnum filter, double d, double w[4]);

///////////////////////////////////////////////////////////////////////////////
// 2-D sampling

/**
 * @brief bounds cut down to rect: on each axis where they overlap, their overlap, elsewhere the
 * row or column of bounds nearest to rect. Every point of rect clamps to the same pixel in the
 * result as in bounds, so a Stretch read of a point of rect, outside the image or not, is
 * unchanged, as is a Black one. Empty when either is.
 **/
inline RectI
cropToNearest(const RectI& bounds,
              const RectI& rect)
{
    if (bounds.isNull() || rect.isNull()) {
        return RectI();
    }

    return RectI(std::min(std::max(rect.x1, bounds.x1), bounds.x2 - 1),
                 std::min(std::max(rect.y1, bounds.y1), bounds.y2 - 1),
                 std::max(std::min(rect.x2, bounds.x2), bounds.x1 + 1),
                 std::max(std::min(rect.y2, bounds.y2), bounds.y1 + 1));
}

/**
 * @brief A read-only float image as the resampler sees it: `data` points at pixel
 * (bounds.x1, bounds.y1), rows go upwards `rowStride` floats apart, and each pixel holds
 * nComps (1 to 4) interleaved floats. This is the layout of a float Natron Image, whose
 * rowStride is bounds.width() * nComps. A null data or empty bounds is a missing source, which
 * samples as zero everywhere.
 **/
struct SourceImage {
    const float* data;
    RectI bounds;
    int nComps;
    std::size_t rowStride;

    SourceImage()
        : data(0)
        , bounds()
        , nComps(0)
        , rowStride(0)
    {
    }

    SourceImage(const float* data_,
                const RectI& bounds_,
                int nComps_)
        : data(data_)
        , bounds(bounds_)
        , nComps(nComps_)
        , rowStride((std::size_t)bounds_.width() * (std::size_t)nComps_)
    {
    }

    bool isValid() const
    {
        return data && nComps > 0 && bounds.x2 > bounds.x1 && bounds.y2 > bounds.y1;
    }

    /// The pixel at (x, y), or null outside the bounds.
    const float* pixel(int x,
                       int y) const
    {
        if ((x < bounds.x1) || (x >= bounds.x2) || (y < bounds.y1) || (y >= bounds.y2)) {
            return 0;
        }
        return data + (std::size_t)(y - bounds.y1) * rowStride + (std::size_t)(x - bounds.x1) * (std::size_t)nComps;
    }

    /// The part of the image cropToNearest(bounds, rect) keeps, sharing its pixels; a missing
    /// source when rect or the image is empty.
    SourceImage cropped(const RectI& rect) const
    {
        SourceImage out;
        out.nComps = nComps;
        const RectI inside = cropToNearest(bounds, rect);
        if (!isValid() || inside.isNull()) {
            return out;
        }
        out.data = pixel(inside.x1, inside.y1);
        out.bounds = inside;
        out.rowStride = rowStride;

        return out;
    }
};

/**
 * @brief Samples src at (fx, fy) with the unscaled filter, writing src.nComps floats to out.
 * Impulse and box read the nearest pixel; every other filter weights the pixels inside its
 * support, normalised over all of them, including those outside the bounds. Taps outside the
 * bounds read by edgeMode (EdgeSample::coord()): 0 for Black, the nearest pixel for Stretch.
 * Returns false (and writes zeros) when every tap is outside, i.e. the point is in the black
 * surround. clamp only acts on the filters filterHonoursClamp() names.
 **/
bool interpolate(const FilterSpec& filter, bool clamp, double fx, double fy, const SourceImage& src, EdgeMode edgeMode, float* out);

/**
 * @brief Samples src at (fx, fy) for a destination pixel whose back-transform has the given
 * Jacobian. The kernel widens per source axis by kernelScale() of the Jacobian's row, so
 * magnification, 1:1, pure rotation and a zeroed row use the plain kernel. Past
 * kFilterMaxTapsPerAxis taps, that many spread evenly with bilinear reads over the part of the
 * footprint where the source varies, and each part beyond the source, where every read is the
 * edge pixel or black, is one read weighted by the kernel's integral over it. A zero Jacobian samples like interpolate(), and so does impulse with any Jacobian. The
 * box filter instead integrates src over the bounding box of the back-transformed pixel.
 **/
void interpolateSuper(const FilterSpec& filter, bool clamp, double fx, double fy, double Jxx, double Jxy, double Jyx, double Jyy, const SourceImage& src, EdgeMode edgeMode, float* out);

///////////////////////////////////////////////////////////////////////////////
// Per-pixel coordinates (STMap, IDistort, lens distortion)

/**
 * @brief How a coordinate-map sample folds a coordinate back into the wrap domain [lo, hi) of
 * one axis (w = hi - lo), before sampling:
 *  - eWrapNone leaves it alone, so outside the source edgeMode decides;
 *  - eWrapClamp clamps it to the centres of the edge pixels, [lo + 0.5, hi - 0.5];
 *  - eWrapRepeat tiles the domain: s - w * floor((s - lo) / w);
 *  - eWrapMirror tiles it mirrored, period 2w: r = (s - lo) - 2w * floor((s - lo) / (2w)),
 *    then lo + r for r <= w, lo + 2w - r otherwise.
 * The same as openfx-misc STMap's wrap on the normalized coordinate, done in pixels so that
 * points already inside the domain come out unchanged.
 **/
enum WrapMode {
    eWrapNone = 0,
    eWrapClamp,
    eWrapRepeat,
    eWrapMirror,
};

/**
 * @brief Samples src at n per-pixel source coordinates (sx[i], sy[i]), pixel coordinates at the
 * render scale as everywhere here, writing nComps floats per pixel to out (src.nComps of them
 * sampled, any further ones 0). Per pixel:
 *  1. each coordinate is wrapped (WrapMode) in wrapDomain, src.bounds when null or empty;
 *  2. a coordinate that is not finite after wrapping (NaN, or an infinity under any mode but
 *     eWrapClamp) is outside the source and the pixel is 0 whatever edgeMode says;
 *     finite ones are clamped to +-2^30;
 *  3. eFilterImpulse, or a null jacobian, samples with interpolate();
 *  4. otherwise jacobian holds four floats per pixel, (Jxx, Jxy, Jyx, Jyy) as interpolateSuper()
 *     takes them. Non-finite entries read 0; an axis eWrapClamp moved has its row zeroed (Jxx,
 *     Jxy for x, Jyx, Jyy for y); then, as resampleRow() does, an axis whose coordinate s has
 *     no pixel within half a pixel (s + 0.5 < bounds lo or s - 0.5 >= bounds hi, src.bounds)
 *     has its row zeroed, both rows for Black and either axis is out; and the pixel
 *     goes through interpolateSuper().
 * The Jacobian is not changed by wrapping (bar the clamp rule), as in openfx-misc.
 **/
void resampleRowFromCoords(const SourceImage& src,
                           const float* sx,
                           const float* sy,
                           const float* jacobian,
                           int n,
                           const FilterSpec& filter,
                           bool clamp,
                           EdgeMode edgeMode,
                           WrapMode wrapU,
                           WrapMode wrapV,
                           float* out,
                           int nComps,
                           const RectI* wrapDomain = 0);

/**
 * @brief Step 1 and 2 of resampleRowFromCoords() on their own, in place, for a caller that maps
 * the wrapped coordinates further before sampling them with eWrapNone: each (sx[i], sy[i]) is
 * wrapped in domain (which must not be empty), a coordinate that is not finite after wrapping
 * makes both NaN, and where eWrapClamp moved an axis that axis's row of the point's Jacobian
 * (four doubles per point, Jxx, Jxy, Jyx, Jyy; null for none) is zeroed, the rule
 * resampleRowFromCoords() applies, so a wrap-then-map-then-sample matches a wrap-then-sample.
 **/
void wrapRow(double* sx,
             double* sy,
             double* jacobian,
             int n,
             WrapMode wrapU,
             WrapMode wrapV,
             const RectI& domain);

/**
 * @brief The rows sampleRowThroughChain() maps and samples, owned by the caller so that a band
 * or a thread allocates them once rather than per row. x, y and jacobian are the points the
 * caller fills; jacobian holds four doubles per point in resampleRowFromCoords()'s layout, and
 * is empty when the points carry none.
 **/
struct ChainRowScratch {
    std::vector<double> x;
    std::vector<double> y;
    std::vector<double> jacobian;
    std::vector<float> fx;
    std::vector<float> fy;
    std::vector<float> fjacobian;

    /// Room for n points, with Jacobians when jacobians is true.
    void resize(std::size_t n,
                bool jacobians);

    double* jacobianData()
    {
        return jacobian.empty() ? NULL : jacobian.data();
    }

    /// The pixel centres x1 to x1 + n - 1 of row, with identity Jacobians.
    void loadPixelCentres(std::size_t n,
                          int x1,
                          int row);

    /// The Jacobians of the n points from J, four floats per point, or the identity when null.
    void loadJacobians(std::size_t n,
                       const float* J);
};

/**
 * @brief Maps scratch's first n points, and their Jacobians when it holds them, through chain,
 * then samples src at them into out as resampleRowFromCoords() does with eWrapNone.
 **/
void sampleRowThroughChain(const InverseWarpChain& chain,
                           std::size_t n,
                           ChainRowScratch* scratch,
                           const SourceImage& src,
                           const FilterSpec& filter,
                           bool clamp,
                           EdgeMode edgeMode,
                           float* out,
                           int nComps);

/**
 * @brief The Jacobians of a coordinate map from central differences, four floats per pixel into
 * jacobian (the layout resampleRowFromCoords() reads): Jxx = dsx/dx, Jxy = dsx/dy,
 * Jyx = dsy/dx, Jyy = dsy/dy. sx/sy hold the n coordinates of row y, the *Prev rows those of
 * y - 1 and the *Next rows those of y + 1. Along x the difference is (s[i+1] - s[i-1]) / 2,
 * one-sided (s[1] - s[0], s[n-1] - s[n-2]) at the row's ends and 0 for n = 1; along y it is
 * (next - prev) / 2, one-sided when one of the two rows is null and 0 when both are. A non-finite
 * difference is 0. Pass the coordinates unwrapped. The row ends depend on where the row stops,
 * so a caller that wants the result independent of its render window passes rows one pixel
 * wider on each side and drops the first and last Jacobians.
 **/
void coordJacobians(const float* sxPrev,
                    const float* sx,
                    const float* sxNext,
                    const float* syPrev,
                    const float* sy,
                    const float* syNext,
                    int n,
                    float* jacobian);

/**
 * @brief coordJacobians() for a coordinate map read from U and V images that end, as openfx-misc's
 * Distortion takes it: where a pixel's U was read from inside uBounds and a neighbour's was not
 * (it read 0), the neighbour counts as having the pixel's U, so no difference is taken across
 * the edge of the U image; the same for V, sy and vBounds. With U and V held constant the map
 * moves by stepX per pixel along x in sx and by stepY per pixel along y in sy: 1 for an offset
 * map such as IDistort's, 0 for an absolute one such as STMap's. The rows hold pixels x0 to
 * x0 + n - 1 of rows y - 1, y and y + 1. The row ends and null rows keep coordJacobians()'s
 * one-sided rules.
 **/
void coordJacobiansWithinBounds(const float* sxPrev,
                                const float* sx,
                                const float* sxNext,
                                const float* syPrev,
                                const float* sy,
                                const float* syNext,
                                int x0,
                                int y,
                                int n,
                                const RectI& uBounds,
                                const RectI& vBounds,
                                double stepX,
                                double stepY,
                                float* jacobian);

///////////////////////////////////////////////////////////////////////////////
// Motion blur

/// The number of matrices sampled over the shutter (or the directional blur's amount range).
const int kMotionBlurTransformCount = 1000;

/// The most samples per pixel: int(motionBlur * 40).
inline int
motionBlurMaxIterations(double motionBlur)
{
    return (int)(motionBlur * 40);
}

/// The samples always taken per pixel, evenly stratified: max(13, maxIterations / 3).
inline int
motionBlurMinSamples(double motionBlur)
{
    return (std::max)(13, motionBlurMaxIterations(motionBlur) / 3);
}

/// The standard error of the mean at which sampling stops: motionBlur / 1000 (float images).
inline double
motionBlurMaxError(double motionBlur)
{
    return motionBlur / 1000.;
}

/// The seed-th element of the base-2 van der Corput sequence, in [0, 1).
double vanDerCorput2(unsigned int seed);

/// The integer hash seeding a pixel's van der Corput sequence.
unsigned int motionBlurHash(unsigned int a);

/// The shutter interval [*tMin, *tMax] at time for the shutterOffset choice.
void shutterRange(double time, double shutter, ShutterOffsetEnum offset, double customOffset, double* tMin, double* tMax);

/**
 * @brief The node's canonical matrix at (time, amount): with invert false the inverse
 * (destination to source) matrix the render samples with, with invert true the forward one.
 * amount is the motion- or directional-blur blend factor, 1 for a plain render. Returns false
 * when no matrix exists at that time. A Transform node implements it with
 * TransformMath::inverseTransformCanonical(params at time, amount, invert).
 **/
typedef std::function<bool(double time, double amount, bool invert, TransformMath::Mat3* matrix)> CanonicalTransformFn;

/**
 * @brief The blur knobs of a Transform-like node. motionBlur is the quality knob (0 disables
 * every blur); shutter, shutterOffset and shutterCustomOffset the shutter; directionalBlur
 * blurs along the amount range [amountFrom, amountTo] instead of over time. fading is
 * DirBlur's fade exponent, 0 (no fading) for Transform. A node without blur knobs (Reformat)
 * keeps the defaults.
 **/
struct BlurSettings {
    double motionBlur;
    bool directionalBlur;
    double shutter;
    ShutterOffsetEnum shutterOffset;
    double shutterCustomOffset;
    double amountFrom;
    double amountTo;
    double fading;

    BlurSettings()
        : motionBlur(0.)
        , directionalBlur(false)
        , shutter(0.)
        , shutterOffset(eShutterOffsetStart)
        , shutterCustomOffset(0.)
        , amountFrom(0.)
        , amountTo(1.)
        , fading(0.)
    {
    }
};

/**
 * @brief The pixel-space inverse matrices a render samples, with their weights.
 * invTransforms map destination pixels to source pixels; alphas is empty for uniform weights
 * (motion blur) or holds one weight per matrix (directional blur). motionBlur is the quality to
 * render with: the knob value, or 0 when there is only one distinct matrix.
 **/
struct SamplingTransforms {
    std::vector<TransformMath::Mat3> invTransforms;
    std::vector<double> alphas;
    double motionBlur;

    SamplingTransforms()
        : invTransforms()
        , alphas()
        , motionBlur(0.)
    {
    }
};

/**
 * @brief Builds the render's matrices the way the OFX Transform3x3 render does when its source
 * is connected:
 *  - shutter != 0 and motionBlur != 0 (and not directional): kMotionBlurTransformCount matrices
 *    evenly over the shutter range, collapsed to one when they are all equal;
 *  - directionalBlur (whatever motionBlur is): kMotionBlurTransformCount matrices at amounts
 *    amountFrom + (amountTo - amountFrom) * (1 - (i + 1) / count), weighted by
 *    (1 - |amount| / amountTo)^fading (1 when fading <= 0);
 *  - otherwise the single matrix at amount 1, or a matrix sampling nothing if fn fails.
 * Pass shutter 0 for a directional blur, as the OFX node ignores the shutter then. Matrices are
 * converted with TransformMath::inverseToPixel() at render scale (sx, sy).
 **/
void buildSamplingTransforms(const CanonicalTransformFn& fn,
                             double time,
                             bool invert,
                             const BlurSettings& blur,
                             double sx,
                             double sy,
                             bool fielded,
                             double srcPar,
                             double dstPar,
                             SamplingTransforms* out);

/**
 * @brief Folds in the transform of a concatenated input (source to destination, pixel
 * coordinates, as getImage() hands it back): every inverse matrix is premultiplied by its
 * inverse. A singular input transform is ignored.
 **/
void concatenateInputTransform(const TransformMath::Mat3& inputTransformPixel, SamplingTransforms* transforms);

/**
 * @brief What resampleRow() needs, all borrowed: the matrices and weights must outlive it.
 **/
struct ResampleParams {
    const TransformMath::Mat3* invTransforms;
    const double* alphas;
    std::size_t count;
    FilterSpec filter;
    bool clamp;
    EdgeMode edgeMode;
    double motionBlur;

    ResampleParams()
        : invTransforms(0)
        , alphas(0)
        , count(0)
        , filter(eFilterCubic)
        , clamp(false)
        , edgeMode(EdgeMode::Black)
        , motionBlur(0.)
    {
    }
};

ResampleParams makeResampleParams(const SamplingTransforms& transforms, const FilterSpec& filter, bool clamp, EdgeMode edgeMode);

/**
 * @brief Resamples destination pixels [x1, x2) of row y into dst, src.nComps floats per pixel,
 * without mask or mix. Each pixel centre (x + 0.5, y + 0.5) is mapped through the inverse
 * matrix; a point at or behind infinity (z <= 0) is 0. Impulse samples the nearest pixel,
 * every other filter goes through interpolateSuper() with the Jacobian of the matrix at that
 * point, also past the source's bounds, so that the footprint filters the source extended by
 * edgeMode as it would that image materialised. With motionBlur != 0 and several matrices, each pixel is a
 * Monte Carlo average over the matrices: at least motionBlurMinSamples() stratified samples,
 * then more until the standard error falls under motionBlurMaxError() or
 * motionBlurMaxIterations() is reached, the sequence seeded by (x, y, motionBlur) so the result
 * does not depend on the row order or the thread.
 **/
void resampleRow(const ResampleParams& params, const SourceImage& src, int y, int x1, int x2, float* dst);

/**
 * @brief One motion-blurred pixel, as resampleRow() computes it, also reporting how many
 * samples it took. params.motionBlur must be non-zero.
 **/
void motionBlurPixel(const ResampleParams& params, const SourceImage& src, int x, int y, float* out, int* samplesTaken);

///////////////////////////////////////////////////////////////////////////////
// Regions. Rectangles are canonical; kOfxFlagInfiniteMin/Max mark infinite edges.

/**
 * @brief The bounding box of the quadrilateral the matrix makes of rect, ignoring corners at or
 * behind infinity; where an edge crosses z = 0 the box extends to infinity in that direction.
 * Empty (all zeros) when every corner is behind.
 **/
void transformRegionFromRect(const RectD& rect, const TransformMath::Mat3& transform, RectD* out);

/**
 * @brief The region rectFrom maps to through fn(·, ·, invert): one matrix at time, or, with
 * motion blur (shutter != 0 or directionalBlur, and motionBlur != 0), the union over the
 * shutter at every quarter frame (or over 9 amounts for a directional blur), grown by the
 * largest corner step between consecutive positions. isIdentity without motion blur returns
 * rectFrom unchanged; fn failing gives an infinite region.
 **/
void transformRegion(const CanonicalTransformFn& fn,
                     const RectD& rectFrom,
                     double time,
                     bool invert,
                     const BlurSettings& blur,
                     bool isIdentity,
                     RectD* rectTo);

/**
 * @brief Grows a non-empty RoD by one output pixel on each finite side for Black, so
 * the edge fades to black. (sx, sy) is the render scale and par the output's.
 **/
void expandRoD(double par, double sx, double sy, EdgeMode edgeMode, RectD* rod);

/**
 * @brief Grows srcRoI, the back-transformed roi, by filterRoIExpansion() source pixels on each
 * finite side (scaleX along x, scaleY along y), then unions it with roi when masking or mixing
 * (mix != 1), which read the source under the output pixel. An empty roi gives srcRoI = roi.
 **/
void expandRoI(const RectD& roi, double par, double sx, double sy, const FilterSpec& filter, bool doMasking, double mix, RectD* srcRoI, double scaleX = 1., double scaleY = 1.);

/**
 * @brief The knob state the region actions depend on. invert is the node's invert knob;
 * isIdentity what the node's own identity test says at that time (it stops the RoD from
 * growing, so an identity node keeps its source's RoD); doMasking whether a mask is connected
 * and applied; mix the node's mix, read with or without a mask.
 **/
struct RegionParams {
    bool invert;
    BlurSettings blur;
    FilterSpec filter;
    EdgeMode edgeMode;
    bool isIdentity;
    bool doMasking;
    double mix;
    bool readsUnprocessed;

    RegionParams()
        : invert(false)
        , blur()
        , filter(eFilterCubic)
        , edgeMode(EdgeMode::Black)
        , isIdentity(false)
        , doMasking(false)
        , mix(1.)
        , readsUnprocessed(false)
    {
    }
};

/**
 * @brief The output RoD from the source RoD, as the OFX Transform3x3 computes it: infinite in,
 * infinite out; empty in, empty out; mix 0 under a mask gives srcRoD; otherwise the forward
 * transformRegion() of srcRoD, expanded by expandRoD() unless identity, and unioned with
 * srcRoD when masking or mixing (mix != 1), whose output blends in the source under the pixel.
 * Unlike the OFX Transform3x3, a mix without a mask also unions. dstPar is the output's PAR,
 * (sx, sy) the render scale.
 **/
void getRegionOfDefinition(const CanonicalTransformFn& fn,
                           const RectD& srcRoD,
                           double time,
                           double dstPar,
                           double sx,
                           double sy,
                           const RegionParams& params,
                           RectD* rod);

/**
 * @brief Raises *scaleX and *scaleY to the largest kernelScale() per source axis of canonical
 * matrix's Jacobian in pixels, over the corners of roi. Sets *cornerBehind when a corner falls at
 * or behind z = 0, which has no footprint to measure.
 **/
void growKernelScales(const TransformMath::Mat3& matrix,
                      const RectD& roi,
                      double srcPar,
                      double dstPar,
                      double sx,
                      double sy,
                      double* scaleX,
                      double* scaleY,
                      bool* cornerBehind);

/**
 * @brief The source RoI for an output roi, as the OFX Transform3x3 computes it: roi itself for
 * mix 0 under a mask; otherwise the back-transformed roi (transformRegion() with the render's
 * inverse matrix), expanded by expandRoI(). The expansion follows the kernel's widening: the
 * scale per source axis is the largest kernelScale() of the pixel matrix's Jacobian over the
 * corners of roi and over every matrix buildSamplingTransforms() evaluates for the blur (each of
 * them, not a sample), whose back-transformed roi is also unioned in. That is
 * kMotionBlurTransformCount calls of fn for a blur. A kernel filter whose corner falls at or behind
 * z = 0 reads the whole of srcRoD. An infinite result is replaced by its intersection with
 * srcRoD, unioned with the project rectangle projectRect. srcPar and dstPar are the source's and
 * the output's PAR.
 **/
void getRegionOfInterest(const CanonicalTransformFn& fn,
                         const RectD& roi,
                         const RectD& srcRoD,
                         const RectD& projectRect,
                         double time,
                         double srcPar,
                         double dstPar,
                         double sx,
                         double sy,
                         const RegionParams& params,
                         RectD* srcRoI);
} // namespace Resampler

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Image_Resampler_h
