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

#ifndef Engine_Geo_Pyro_PyroBake_h
#define Engine_Geo_Pyro_PyroBake_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <string>
#include <vector>

#include "Engine/Geo/GeoVDB.h"
#include "Engine/Geo/GeoVDBConvert.h"
#include "Engine/GeoDetail.h"

NATRON_NAMESPACE_ENTER

/**
 * The look bake: turns a pyro simulation's fields into render-ready grids. Smoke density is
 * scaled and coloured, a scatter field is made from a source field's emission colour, blurred to
 * imitate light scattered inside the smoke, and two fire emissions are coloured from ramps or a
 * blackbody. Every output is a named VDB grid; the inputs are the named VDB primitives of a
 * detail.
 *
 * Every grid an output is built from is resampled into the smoke volume's index space, or the
 * first emission source's when there is no smoke volume, except the scatter volume, which keeps
 * its source's space (made coarser by Downsample).
 **/

// How many evenly spaced samples a ramp knob is read into.
inline constexpr int kPyroBakeRampSamples = 256;

// The temperature, in kelvin, whose blackbody luminance the Planck colour mode calls 1.
inline constexpr double kPyroBakeReferenceKelvin = 2000.;

enum PyroBakeColorModeEnum {
    ePyroBakeColorModeRamp = 0,
    // The blackbody's colour at luminance 1, scaled by its tone-mapped luminance when tone mapping is on.
    ePyroBakeColorModePhysicalBlackbody,
    // The blackbody's colour times its luminance relative to kPyroBakeReferenceKelvin.
    ePyroBakeColorModePlanckBlackbody,
};

enum PyroBakeSmokeColorModeEnum {
    // Smoke Color, times the diffuse volume where there is one.
    ePyroBakeSmokeColorModeConstant = 0,
    // Smoke Color times the colour ramp at the density mapped from Density Range.
    ePyroBakeSmokeColorModeRamp,
};

enum PyroBakeIntensityModeEnum {
    // The intensity volume's value times the scale.
    ePyroBakeIntensityModeConstant = 0,
    // The intensity ramp at the intensity volume's value mapped from the source range, times the scale.
    ePyroBakeIntensityModeRamp,
};

typedef std::array<float, 3> PyroBakeColor;

/**
 * @brief Weighs emission by a mask volume's value v: the weight is 1 at or below
 * center - width / 2 and 0 at or above center + width / 2, linear between, or the ramp at the
 * position between the two when useRamp is set. A width of 0 cuts at the centre: values below it
 * keep their emission, the others lose it.
 **/
struct PyroBakeMask {
    bool enable = false;
    double center = 0.5;
    double width = 1.;
    bool useRamp = false;
    // kPyroBakeRampSamples samples over [0, 1]; empty is the linear fall from 1 to 0.
    std::vector<float> ramp;
};

/** @brief How a source value becomes a blackbody temperature and how its brightness is shaped. */
struct PyroBakeBlackbody {
    // Multiplies the source value before it is mapped to kelvin.
    double temperatureScale = 1.;
    // The kelvin of a scaled source value of 0 and of 1; others extrapolate linearly.
    double kelvinAt0 = 0.;
    double kelvinAt1 = 3000.;
    bool toneMapping = false;
    // Multiplies the relative luminance before tone mapping, lifting or lowering the low end.
    double adaptation = 1.;
    // 0 rolls the high end off towards 1; above 0 lets it climb past 1, burning out.
    double burn = 0.;
};

struct PyroBakeSmoke {
    bool enable = true;
    double densityScale = 1.;
    PyroBakeSmokeColorModeEnum colorMode = ePyroBakeSmokeColorModeConstant;
    std::array<double, 3> color { 1., 1., 1. };
    std::array<double, 2> densityRange { 0., 1. };
    // kPyroBakeRampSamples colours over [0, 1]; empty is black to white.
    std::vector<PyroBakeColor> colorRamp;
    // The look of the smoke's shadows, for the volume material: they are not baked into a grid.
    std::array<double, 3> shadowColor { 0., 0., 0. };
    double shadowDensity = 1.;
    double ambientShadowScale = 1.;
};

struct PyroBakeScatter {
    bool enable = false;
    double intensityScale = 1.;
    // Multiplies the blurred scatter by 1 + hotCoreScale times its luminance.
    double hotCoreScale = 0.;
    PyroBakeColorModeEnum colorMode = ePyroBakeColorModeRamp;
    std::array<double, 2> sourceRange { 0., 1. };
    // kPyroBakeRampSamples colours over [0, 1]; empty is black to white.
    std::vector<PyroBakeColor> colorRamp;
    PyroBakeBlackbody blackbody;

    bool blur = true;
    bool useBlurSteps = false;
    // Step i blurs with the radius times 2^i and weighs falloff^i; the steps are averaged by weight.
    int blurSteps = 3;
    double blurStepFalloff = 0.5;
    bool useWorldSpaceRadius = false;
    // The box radius in voxels of the (downsampled) scatter grid.
    double filterVoxelRadius = 2.;
    // The box radius in world units, with useWorldSpaceRadius.
    double filterRadius = 0.2;
    // Repeated box passes approach a Gaussian.
    int blurIterations = 3;
    // The scatter grid's voxels are this many source voxels across, box-averaged.
    int downsample = 1;

    PyroBakeMask mask;
};

struct PyroBakeFire {
    bool enable = false;
    double intensityScale = 1.;
    PyroBakeIntensityModeEnum intensityMode = ePyroBakeIntensityModeRamp;
    std::array<double, 2> intensityRange { 0., 1. };
    // kPyroBakeRampSamples samples over [0, 1]; empty is the identity.
    std::vector<float> intensityRamp;
    PyroBakeColorModeEnum colorMode = ePyroBakeColorModeRamp;
    std::array<double, 2> colorRange { 0., 1. };
    // kPyroBakeRampSamples colours over [0, 1]; empty is black to white.
    std::vector<PyroBakeColor> colorRamp;
    PyroBakeBlackbody blackbody;
    // Ignored for the second fire.
    PyroBakeMask mask;
};

/** @brief The names of the volumes read and written. */
struct PyroBakeBindings {
    // Read for the smoke and written back with Density Scale applied.
    std::string smokeVolume = "density";
    // Read: a colour volume that tints the smoke in the Constant colour mode.
    std::string diffuseVolume = "Cd";
    // Written: the smoke colour.
    std::string smokeColorVolume = "Cd";
    std::string scatterSourceVolume = "temperature";
    // Written: the scatter emission.
    std::string scatterVolume = "scatter";
    std::string scatterMaskVolume = "density";
    std::string fireIntensityVolume = "flame";
    std::string fireColorVolume = "temperature";
    std::string fireMaskVolume = "density";
    std::string secondFireIntensityVolume = "temperature";
    std::string secondFireColorVolume = "temperature";
    // Written: scatter, fire and second fire emission summed, colour times intensity.
    std::string emissionVolume = "emission";
};

struct PyroBakeParams {
    PyroBakeSmoke smoke;
    PyroBakeScatter scatter;
    PyroBakeFire fire;
    PyroBakeFire secondFire;
    PyroBakeBindings bindings;
    bool bakeEmissionVolume = true;
    // Raises the smoke density to the fire intensity times fireDensityScale where that is higher,
    // so fire without smoke still has the density a renderer needs to draw it. With the smoke
    // part off, the input's smoke volume, if any, is raised unscaled.
    bool bakeFireDensity = false;
    double fireDensityScale = 1.;
};

/**
 * @brief The colour of a blackbody at @p kelvin in linear Rec.709 primaries, at luminance 1,
 * negative components clamped to 0. Temperatures below 400 K take the colour at 400 K.
 **/
PyroBakeColor pyroBlackbodyColor(double kelvin);

/** @brief The blackbody's luminance at @p kelvin over its luminance at kPyroBakeReferenceKelvin; 0 at or below 0 K. */
double pyroBlackbodyLuminance(double kelvin);

/** @brief The tone curve x (1 + burn x) / (1 + x) of x = adaptation times @p luminance. */
double pyroBakeToneMap(double luminance,
                       double adaptation,
                       double burn);

/** @brief The emission colour the blackbody modes give for source value @p value. */
PyroBakeColor pyroBakeBlackbodyEmission(const PyroBakeBlackbody& blackbody,
                                        PyroBakeColorModeEnum mode,
                                        double value);

/** @brief The weight @p mask gives a mask volume value of @p value; 1 when the mask is off. */
double pyroBakeMaskWeight(const PyroBakeMask& mask,
                          double value);

/** @brief @p value mapped from @p range to [0, 1], clamped; an empty range is a step at its value. */
double pyroBakeFit(double value,
                   const std::array<double, 2>& range);

/**
 * @brief Bakes @p input's volumes into @p result: the smoke volume (scaled), the smoke colour
 * volume, the scatter volume and the emission volume, each only when its part is enabled and
 * something feeds it. Missing or mistyped volumes are skipped and named in result->notes; float
 * fields must be openvdb::FloatGrid and the diffuse volume an openvdb::Vec3SGrid. Returns false
 * with @p error set when @p aborted asks to stop ("aborted") or the parameters are unusable.
 **/
bool pyroBake(const GeoDetail& input,
              const PyroBakeParams& params,
              GeoVDBConvertResult* result,
              std::string* error,
              const GeoVDBAbortFunc& aborted = GeoVDBAbortFunc());

/**
 * @brief Writes @p result's grids into @p builder: each grid goes onto the VDB primitive of its
 * name, or onto a new primitive when no primitive has that name.
 **/
void pyroBakeApply(GeoDetailBuilder& builder,
                   const GeoVDBConvertResult& result);

// The primitive attributes the proxy step writes: the volume prim path and its USD purpose.
inline constexpr const char* kPyroBakePathAttr = "path";
inline constexpr const char* kPyroBakePurposeAttr = "usdpurpose";
inline constexpr const char* kPyroBakeMaterialPathAttr = "usdmaterialpath";

/**
 * @brief When the largest axis of any VDB primitive's active bounding box in @p builder exceeds
 * @p maxResolution voxels, appends a box-filtered copy of every float and vector VDB primitive
 * (a level set is resampled with its distance field rebuilt instead), all coarsened by one integer
 * factor so no copy's largest axis passes @p maxResolution, and
 * tags the originals with purpose render and path "<path>/render" and the copies with purpose
 * proxy and path "<path>/proxy" (the primitive's own path attribute, or none). A level set whose
 * rebuilt narrow band alone is wider than @p maxResolution gets no copy. Returns false and
 * writes nothing when every volume already fits or no copy fits.
 **/
bool pyroBakeAddProxy(GeoDetailBuilder& builder,
                      int maxResolution);

/**
 * @brief The smallest and largest value of the float VDB named @p name in @p detail, the
 * background included. False when there is no such float VDB.
 **/
bool pyroBakeVolumeRange(const GeoDetail& detail,
                         const std::string& name,
                         std::array<double, 2>* range);

NATRON_NAMESPACE_EXIT

#endif // Engine_Geo_Pyro_PyroBake_h
