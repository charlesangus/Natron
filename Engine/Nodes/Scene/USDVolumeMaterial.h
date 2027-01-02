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

#ifndef Engine_Nodes_Scene_USDVolumeMaterial_h
#define Engine_Nodes_Scene_USDVolumeMaterial_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <functional>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/NativeEffectBase.h"

// Free of USD: NativeRegistryAll.inc includes every node header into translation units that keep
// Py_LIMITED_API, which USD's headers cannot be compiled under.

#define PLUGINID_NATRON_USDVOLUMEMATERIAL "USDVolumeMaterial"

#define kUSDVolumeMaterialParamDensity "density"
#define kUSDVolumeMaterialParamColor "color"
#define kUSDVolumeMaterialParamAbsorptionColor "absorptionColor"
#define kUSDVolumeMaterialParamAnisotropy "anisotropy"
#define kUSDVolumeMaterialParamEmissionStrength "emissionStrength"
#define kUSDVolumeMaterialParamEmissionColor "emissionColor"
#define kUSDVolumeMaterialParamDensityGrid "densityGrid"
#define kUSDVolumeMaterialParamEmissionGrid "emissionGrid"
#define kUSDVolumeMaterialParamEmissionColorField "emissionColorField"
#define kUSDVolumeMaterialParamEmissionMode "emissionMode"
#define kUSDVolumeMaterialParamEmissionColorRamp "emissionColorRamp"
#define kUSDVolumeMaterialParamEmissionRange "emissionRange"
#define kUSDVolumeMaterialParamTemperatureField "temperatureField"
#define kUSDVolumeMaterialParamKelvinMin "kelvinMin"
#define kUSDVolumeMaterialParamKelvinMax "kelvinMax"
#define kUSDVolumeMaterialParamIntensity "intensity"
#define kUSDVolumeMaterialParamNormalize "normalize"
#define kUSDVolumeMaterialParamSecondEmissionField "secondEmissionField"
#define kUSDVolumeMaterialParamSecondEmissionMode "secondEmissionMode"
#define kUSDVolumeMaterialParamSecondEmissionColor "secondEmissionColor"
#define kUSDVolumeMaterialParamSecondEmissionColorRamp "secondEmissionColorRamp"
#define kUSDVolumeMaterialParamSecondEmissionRange "secondEmissionRange"
#define kUSDVolumeMaterialParamSecondEmissionStrength "secondEmissionStrength"
#define kUSDVolumeMaterialParamScatterEmissionField "scatterEmissionField"
#define kUSDVolumeMaterialParamScatterEmissionColor "scatterEmissionColor"
#define kUSDVolumeMaterialParamScatterEmissionStrength "scatterEmissionStrength"

// The names of the shader prims under the material, one network per renderer.
#define kUSDVolumeMaterialCyclesShader "CyclesVolume"
#define kUSDVolumeMaterialCyclesEmissionGrid "CyclesEmissionGrid"
#define kUSDVolumeMaterialCyclesEmissionColorField "CyclesEmissionColorField"
#define kUSDVolumeMaterialCyclesEmission "CyclesEmission"
#define kUSDVolumeMaterialCyclesEmissionRange "CyclesEmissionRange"
#define kUSDVolumeMaterialCyclesEmissionRamp "CyclesEmissionRamp"
#define kUSDVolumeMaterialCyclesTemperature "CyclesTemperature"
#define kUSDVolumeMaterialCyclesKelvin "CyclesKelvin"
#define kUSDVolumeMaterialCyclesKelvinClamp "CyclesKelvinClamp"
#define kUSDVolumeMaterialCyclesBlackbody "CyclesBlackbody"
#define kUSDVolumeMaterialCyclesKelvinFloor "CyclesKelvinFloor"
#define kUSDVolumeMaterialCyclesInverseKelvin "CyclesInverseKelvin"
#define kUSDVolumeMaterialCyclesLuminanceSlope "CyclesLuminanceSlope"
#define kUSDVolumeMaterialCyclesLuminanceInverseTerms "CyclesLuminanceInverseTerms"
#define kUSDVolumeMaterialCyclesLogKelvin "CyclesLogKelvin"
#define kUSDVolumeMaterialCyclesLuminanceExponent "CyclesLuminanceExponent"
#define kUSDVolumeMaterialCyclesLuminance "CyclesLuminance"
#define kUSDVolumeMaterialCyclesPrimaryEmission "CyclesPrimaryEmission"
#define kUSDVolumeMaterialCyclesSecondEmissionGrid "CyclesSecondEmissionGrid"
#define kUSDVolumeMaterialCyclesSecondEmissionRange "CyclesSecondEmissionRange"
#define kUSDVolumeMaterialCyclesSecondEmissionRamp "CyclesSecondEmissionRamp"
#define kUSDVolumeMaterialCyclesSecondEmission "CyclesSecondEmission"
#define kUSDVolumeMaterialCyclesScatterEmissionGrid "CyclesScatterEmissionGrid"
#define kUSDVolumeMaterialCyclesScatterEmission "CyclesScatterEmission"
#define kUSDVolumeMaterialCyclesEmissionSum "CyclesEmissionSum"
#define kUSDVolumeMaterialCyclesEmissionTotal "CyclesEmissionTotal"
#define kUSDVolumeMaterialMoonRayShader "MoonRayVolume"
#define kUSDVolumeMaterialMoonRayTemperature "MoonRayTemperature"
#define kUSDVolumeMaterialMoonRayTemperatureChannel "MoonRayTemperatureChannel"
#define kUSDVolumeMaterialMoonRayBlackbody "MoonRayBlackbody"
#define kUSDVolumeMaterialMoonRayEmissionGrid "MoonRayEmissionGrid"
#define kUSDVolumeMaterialMoonRayEmissionChannel "MoonRayEmissionChannel"
#define kUSDVolumeMaterialMoonRayEmissionRamp "MoonRayEmissionRamp"
#define kUSDVolumeMaterialMoonRayPrimaryEmission "MoonRayPrimaryEmission"
#define kUSDVolumeMaterialMoonRaySecondEmissionGrid "MoonRaySecondEmissionGrid"
#define kUSDVolumeMaterialMoonRaySecondEmissionChannel "MoonRaySecondEmissionChannel"
#define kUSDVolumeMaterialMoonRaySecondEmissionRamp "MoonRaySecondEmissionRamp"
#define kUSDVolumeMaterialMoonRaySecondEmission "MoonRaySecondEmission"
#define kUSDVolumeMaterialMoonRayScatterEmissionGrid "MoonRayScatterEmissionGrid"
#define kUSDVolumeMaterialMoonRayScatterEmissionChannel "MoonRayScatterEmissionChannel"
#define kUSDVolumeMaterialMoonRayScatterEmission "MoonRayScatterEmission"
#define kUSDVolumeMaterialMoonRayEmissionSum "MoonRayEmissionSum"
// The OpMap whose sum of the emissions is the BaseVolume's emission_color when the material has a
// second or scatter emission; MoonRayVolumeFields binds a grid of ones as emission under it.
#define kUSDVolumeMaterialMoonRayEmission "MoonRayEmission"
#define kUSDVolumeMaterialStormShader "StormVolume"
#define kUSDVolumeMaterialStormDensityField "StormDensityField"
#define kUSDVolumeMaterialStormEmissionField "StormEmissionField"
#define kUSDVolumeMaterialStormEmissionColorField "StormEmissionColorField"
#define kUSDVolumeMaterialStormSecondEmissionGrid "StormSecondEmissionGrid"
#define kUSDVolumeMaterialStormScatterEmissionGrid "StormScatterEmissionGrid"

// natronVolume.glslfx's emission inputs besides those named as the knobs and the ramp stops, whose
// names USDVolumeMaterial::getStormRampStopName() gives.
#define kUSDVolumeMaterialStormUseEmissionRamp "useEmissionRamp"
#define kUSDVolumeMaterialStormEmissionRangeMin "emissionRangeMin"
#define kUSDVolumeMaterialStormEmissionRangeMax "emissionRangeMax"
#define kUSDVolumeMaterialStormUseEmissionColorField "useEmissionColorField"
#define kUSDVolumeMaterialStormUseBlackbody "useBlackbody"
#define kUSDVolumeMaterialStormBlackbodyNormalize "blackbodyNormalize"
#define kUSDVolumeMaterialStormBlackbodyXyzToWorkingR "blackbodyXyzToWorkingR"
#define kUSDVolumeMaterialStormBlackbodyXyzToWorkingG "blackbodyXyzToWorkingG"
#define kUSDVolumeMaterialStormBlackbodyXyzToWorkingB "blackbodyXyzToWorkingB"
#define kUSDVolumeMaterialStormSecondEmissionField "secondEmissionField"
#define kUSDVolumeMaterialStormUseSecondEmissionRamp "useSecondEmissionRamp"
#define kUSDVolumeMaterialStormSecondEmissionRangeMin "secondEmissionRangeMin"
#define kUSDVolumeMaterialStormSecondEmissionRangeMax "secondEmissionRangeMax"
#define kUSDVolumeMaterialStormScatterEmissionField "scatterEmissionField"

// The Storm volume shader, installed beside the natronLiveTexture plug-in's plugInfo.json.
#define kUSDVolumeMaterialShaderFile "natronVolume.glslfx"

NATRON_NAMESPACE_ENTER

struct SceneLayerEdit;

enum USDVolumeMaterialEmissionModeEnum {
    eUSDVolumeMaterialEmissionModeGrid = 0,
    eUSDVolumeMaterialEmissionModeRamp,
    eUSDVolumeMaterialEmissionModeBlackbody,
};

enum USDVolumeMaterialSecondEmissionModeEnum {
    eUSDVolumeMaterialSecondEmissionModeColor = 0,
    eUSDVolumeMaterialSecondEmissionModeRamp,
};

/**
 * @brief Authors a volume material at its prim path, as a scene source: one set of controls
 * written as a volume shader for each renderer, on one UsdShadeMaterial. Cycles reads a
 * principled_volume through outputs:cycles:volume, MoonRay a BaseVolume through
 * outputs:moonray:volume and Storm natronVolume.glslfx through outputs:glslfx:volume. There is no
 * universal output, so a renderer without its own draws its default volume. USDAssignMaterial
 * binds it to volume prims; on any other prim the renderers ignore it.
 *
 * Where a renderer cannot take a control as it is, the node writes the nearest equivalent, and
 * the control's tooltip says how.
 **/
class USDVolumeMaterial
    : public NativeEffectBase {
public:
    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_USDVOLUMEMATERIAL,
        .label = "USDVolumeMaterial",
        .description = "Author a material for volumes, with one set of controls for every renderer: density, "
                       "colour, absorption, anisotropy and emission, and the grids they read. Storm, Cycles and "
                       "MoonRay each get a volume shader of their own on the same material; Storm's viewer preview "
                       "approximates the look. Connect the node to the Material input of a USDAssignMaterial whose "
                       "pattern names the volume prims.",
        .grouping = PLUGIN_GROUP_USD_MATERIALS,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/USDVolumeMaterial.png",
        .isWriter = false,
        .outputKind = eDataKindScene,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new USDVolumeMaterial(node);
    }

    explicit USDVolumeMaterial(NodePtr node);

    virtual ~USDVolumeMaterial();

    // The installed natronVolume.glslfx, empty when the plug-in that carries it is not registered.
    static std::string getShaderPath();

    typedef std::array<float, 3> RampColor;

    // natronVolume.glslfx has this many evenly spaced emission ramp stops, the first at the
    // bottom of the emission range and the last at its top.
    static constexpr int kStormRampStops = 16;
    // The length of the table Cycles' rgb_ramp is given, evenly spaced as Storm's stops are.
    static constexpr int kCyclesRampStops = 256;
    // The stops of the Planck table MoonRay's RampMap is given in the Blackbody mode, evenly spaced
    // from Kelvin Min to Kelvin Max; RampMap takes no more than 20.
    static constexpr int kMoonRayBlackbodyStops = 20;
    // The evenly spaced stops of the colour ramps MoonRay's RampMap is given for a second
    // emission or, alongside one, the Ramp emission mode.
    static constexpr int kMoonRayRampStops = 20;

    // The default emission colour ramp's colour at position, 0 to 1: black through red and
    // orange to a yellowish white, as a fire's colours run with its temperature.
    static RampColor getFireRampColor(double position);

    // colorAt at count evenly spaced positions from 0 to 1, both included.
    static std::vector<RampColor> sampleRamp(const std::function<RampColor(double)>& colorAt,
                                             int count);

    // The name of natronVolume.glslfx's input for emission ramp stop index.
    static std::string getStormRampStopName(int index);

    // The name of natronVolume.glslfx's input for second emission ramp stop index.
    static std::string getStormSecondRampStopName(int index);

    // The blackbody spectrum natronVolume.glslfx sums: this many wavelengths, kBlackbodyStepNm
    // apart from kBlackbodyFirstNm.
    static constexpr int kBlackbodyWavelengths = 41;
    static constexpr double kBlackbodyFirstNm = 380.;
    static constexpr double kBlackbodyStepNm = 10.;
    // The temperature whose blackbody luminance the blackbody emission calls 1.
    static constexpr double kBlackbodyReferenceKelvin = 2000.;
    // Cycles' blackbody luminance is exp(inverse (1/T - 1/Tr) + inverseSquare (1/T^2 - 1/Tr^2)
    // + log ln(T / Tr)) of T no lower than kBlackbodyKelvinFloor, Tr the reference: a fit of
    // getBlackbodyLuminance() within 3% from 500 K to 12000 K. Below the floor the fit's
    // inverse-square term would turn it back up, and the true luminance is negligible there.
    static constexpr double kBlackbodyFitInverse = -25110.9358;
    static constexpr double kBlackbodyFitInverseSquare = 927312.438;
    static constexpr double kBlackbodyFitLog = 0.271252056;
    static constexpr double kBlackbodyKelvinFloor = 200.;

    // The CIE 1931 X, Y and Z colour matching functions at wavelength index over the wavelength
    // in micrometres to the fifth, divided by the reference temperature's Y sum: summed with the
    // Planck terms e / (1 - e), e = exp(-c2 / (wavelength kelvin)), they give XYZ relative to the
    // reference. natronVolume.glslfx holds the same table.
    static std::array<double, 3> getBlackbodyWeights(int index);

    // A blackbody's colour at kelvin in linear Rec.709 primaries, its luminance relative to the
    // reference temperature's, negative components clamped to 0; black at or below 0 K.
    static RampColor getBlackbodyEmissionRec709(double kelvin);

    // As above in the space xyzToWorking takes CIE XYZ D65 to, row-major so that rgb =
    // xyzToWorking·XYZ, negative components clamped to 0 in that space.
    static RampColor getBlackbodyEmission(double kelvin,
                                          const double xyzToWorking[9]);

    // Fills xyzToWorking, row-major, with the inverse of the project working space's matrix to
    // CIE XYZ D65 (ProjectColorManagement::getWorkingToXYZ). Returns false and leaves it untouched
    // when holder has no project, or the working space has no such matrix (a log one for example)
    // or an uninvertible one.
    static bool getXyzToWorking(const KnobHolder* holder,
                                double xyzToWorking[9]);

    // A blackbody's luminance at kelvin relative to the reference temperature's; 0 at or below 0 K.
    static double getBlackbodyLuminance(double kelvin);

    // The luminance Cycles' math nodes give for kelvin, per the kBlackbodyFit* constants.
    static double getBlackbodyLuminanceFit(double kelvin);

    // The constant term the Cycles fit adds to its 1/T and ln T terms.
    static double getBlackbodyFitOffset();

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void onScriptNameChanged(const std::string& fullyQualifiedName) OVERRIDE FINAL;
    virtual StatusEnum renderScene(const SceneRenderActionArgs& args,
                                   ScenePayload* outputScene,
                                   std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    bool authorLayer(const SceneLayerEdit& edit,
                     const std::string& shaderPath,
                     std::string* errorMessage) const;

    KnobStringWPtr _primPath;
    KnobDoubleWPtr _density;
    KnobColorWPtr _color;
    KnobColorWPtr _absorptionColor;
    KnobDoubleWPtr _anisotropy;
    KnobDoubleWPtr _emissionStrength;
    KnobColorWPtr _emissionColor;
    KnobStringWPtr _densityGrid;
    KnobStringWPtr _emissionGrid;
    KnobStringWPtr _emissionColorField;
    KnobChoiceWPtr _emissionMode;
    KnobParametricWPtr _emissionColorRamp;
    KnobDoubleWPtr _emissionRange;
    KnobStringWPtr _temperatureField;
    KnobDoubleWPtr _kelvinMin;
    KnobDoubleWPtr _kelvinMax;
    KnobDoubleWPtr _intensity;
    KnobBoolWPtr _normalize;
    KnobStringWPtr _secondEmissionField;
    KnobChoiceWPtr _secondEmissionMode;
    KnobColorWPtr _secondEmissionColor;
    KnobParametricWPtr _secondEmissionColorRamp;
    KnobDoubleWPtr _secondEmissionRange;
    KnobDoubleWPtr _secondEmissionStrength;
    KnobStringWPtr _scatterEmissionField;
    KnobColorWPtr _scatterEmissionColor;
    KnobDoubleWPtr _scatterEmissionStrength;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_USDVolumeMaterial_h
