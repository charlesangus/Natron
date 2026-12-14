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

#ifndef Engine_Nodes_Pyro_PyroSolver_h
#define Engine_Nodes_Pyro_PyroSolver_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/Pyro/PyroCheckpoint.h"
#include "Engine/Geo/Pyro/PyroCollision.h"
#include "Engine/Geo/Pyro/PyroCombustion.h"
#include "Engine/Geo/Pyro/PyroControlField.h"
#include "Engine/Geo/Pyro/PyroFields.h"
#include "Engine/Geo/Pyro/PyroForces.h"
#include "Engine/Geo/Pyro/PyroShape.h"
#include "Engine/Geo/Pyro/PyroSource.h"
#include "Engine/Geo/Pyro/PyroStep.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Loop/GeoSimCache.h"
#include "Engine/Nodes/Loop/GeoSolverCache.h"
#include "Engine/Nodes/Loop/GeoSolverWalk.h"
#include "Engine/Nodes/Loop/LoopEndCooks.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/NativeKnobRepeat.h"
#include "Engine/Nodes/Pyro/PyroBakeVolume.h"
#include "Engine/Nodes/Pyro/PyroGuides.h"
#include "Engine/Nodes/Pyro/PyroPostProcess.h"
#include "Engine/Nodes/Pyro/PyroQuickSetups.h"

#define PLUGINID_NATRON_PYROSOLVER "PyroSolver"

#define kPyroSolverParamResetSimulation "resetSimulation"
#define kPyroSolverParamSimulationEpoch "simulationEpoch"
#define kPyroSolverParamEnableLook "enableLook"
#define kPyroSolverParamStartFrame "startFrame"
#define kPyroSolverParamQuickSetups "quickSetups"

#define kPyroSolverParamVoxelSize "voxelSize"
#define kPyroSolverParamVelocityVoxelScale "velocityVoxelScale"
#define kPyroSolverParamTimeScale "timeScale"
#define kPyroSolverParamSimulationType "simulationType"
#define kPyroSolverParamUseGpu "useGpu"
#define kPyroSolverParamGlobalSubsteps "globalSubsteps"
#define kPyroSolverParamMaxSubsteps "maxSubsteps"
#define kPyroSolverParamCflCondition "cflCondition"
#define kPyroSolverParamAdvectionReflection "advectionReflection"
#define kPyroSolverParamReflectionAmount "reflectionAmount"
#define kPyroSolverParamCacheSimulation "cacheSimulation"
#define kPyroSolverParamCacheMemory "cacheMemory"
#define kPyroSolverParamCheckpoints "checkpoints"
#define kPyroSolverParamSaveCheckpoints "saveCheckpoints"
#define kPyroSolverParamCheckpointBaseName "checkpointBaseName"
#define kPyroSolverParamCheckpointFolder "checkpointFolder"
#define kPyroSolverParamCheckpointVersion "checkpointVersion"
#define kPyroSolverParamCheckpointTrailLength "checkpointTrailLength"
#define kPyroSolverParamCheckpointInterval "checkpointInterval"

#define kPyroSolverParamLimitMaximumSize "limitMaximumSize"
#define kPyroSolverParamSize "size"
#define kPyroSolverParamCenter "center"
#define kPyroSolverParamPadding "padding"
#define kPyroSolverParamReferenceFields "referenceFields"
#define kPyroSolverParamReferenceThreshold "referenceThreshold"
#define kPyroSolverParamExtraFields "extraFields"
#define kPyroSolverParamAdvection "advection"
#define kPyroSolverParamAdvectionScheme "advectionScheme"
#define kPyroSolverParamAdvectionClampValues "advectionClampValues"
#define kPyroSolverParamAdvectionBlend "advectionBlend"
#define kPyroSolverParamAdvectionTraceMethod "advectionTraceMethod"
#define kPyroSolverParamAdvectionCflCondition "advectionCflCondition"
#define kPyroSolverParamAdvectionLimitSteps "advectionLimitSteps"
#define kPyroSolverParamAdvectionMaxSteps "advectionMaxSteps"
#define kPyroSolverParamAdvectionLimitBatchSize "advectionLimitBatchSize"
#define kPyroSolverParamAdvectionMaxBatchSize "advectionMaxBatchSize"
#define kPyroSolverParamAdvectionExtraFields "advectionExtraFields"
#define kPyroSolverParamUseFieldAdvectionSettingsForVelocity "useFieldAdvectionSettingsForVelocity"
#define kPyroSolverParamVelocityAdvectionScheme "velocityAdvectionScheme"
#define kPyroSolverParamVelocityAdvectionClampValues "velocityAdvectionClampValues"
#define kPyroSolverParamVelocityAdvectionBlend "velocityAdvectionBlend"
#define kPyroSolverParamVelocityAdvectionTraceMethod "velocityAdvectionTraceMethod"
#define kPyroSolverParamVelocityAdvectionCflCondition "velocityAdvectionCflCondition"
#define kPyroSolverParamResizeInFullTiles "resizeInFullTiles"
#define kPyroSolverParamExtrapolateVelocityIntoNewTiles "extrapolateVelocityIntoNewTiles"
#define kPyroSolverParamFalloff "falloff"
#define kPyroSolverParamBlendWidth "blendWidth"
#define kPyroSolverParamExpandByVelocity "expandByVelocity"
#define kPyroSolverParamMinPadding "minPadding"
#define kPyroSolverParamMaxPadding "maxPadding"
#define kPyroSolverParamExpansionRate "expansionRate"
#define kPyroSolverParamTangentialRate "tangentialRate"
#define kPyroSolverParamLimitSourceRange "limitSourceRange"
#define kPyroSolverParamRangeType "rangeType"
#define kPyroSolverParamFrame "frame"
#define kPyroSolverParamSourceFrameRange "sourceFrameRange"
#define kPyroSolverParamCycleLength "cycleLength"
#define kPyroSolverParamSourceInstances "sourceInstances"
#define kPyroSolverParamNumberOfSources "numberOfSources"
#define kPyroSolverSourceGroup "source"
#define kPyroSolverSourceActivation "activation"
#define kPyroSolverSourceOperation "operation"
#define kPyroSolverSourceRank "sourceRank"
#define kPyroSolverSourceVolume "sourceVolume"
#define kPyroSolverSourceTargetField "targetField"
#define kPyroSolverSourceWeight "sourceWeight"
#define kPyroSolverSourceTargetWeight "targetWeight"
#define kPyroSolverSourceScale "sourceScale"
#define kPyroSolverSourceUseTimestep "useTimestep"
#define kPyroSolverSourceAccelerationStrength "accelerationStrength"
#define kPyroSolverSourceDecelerationStrength "decelerationStrength"
#define kPyroSolverSourceDirectionStrength "directionStrength"
#define kPyroSolverSourceUseVectorLength "useVectorLength"
#define kPyroSolverSourceAvoidNegatives "avoidNegatives"
#define kPyroSolverParamLimitCollisionRange "limitCollisionRange"
#define kPyroSolverParamCollisionRangeType "collisionRangeType"
#define kPyroSolverParamCollisionFrame "collisionFrame"
#define kPyroSolverParamCollisionFrameRange "collisionFrameRange"
#define kPyroSolverParamCollisionCycleLength "collisionCycleLength"
#define kPyroSolverParamCollisionType "collisionType"
#define kPyroSolverParamCollisionVoxelSize "collisionVoxelSize"
#define kPyroSolverParamCollisionOffset "collisionOffset"
#define kPyroSolverParamCollisionVelocityScale "collisionVelocityScale"
#define kPyroSolverParamCollisionSdf "collisionSdf"
#define kPyroSolverParamCollisionVelocityVolume "collisionVelocityVolume"
#define kPyroSolverParamCollisionDeformingGeometry "collisionDeformingGeometry"
#define kPyroSolverParamCollisionXGroundPlane "collisionXGroundPlane"
#define kPyroSolverParamCollisionXGroundPlanePosition "collisionXGroundPlanePosition"
#define kPyroSolverParamCollisionYGroundPlane "collisionYGroundPlane"
#define kPyroSolverParamCollisionYGroundPlanePosition "collisionYGroundPlanePosition"
#define kPyroSolverParamCollisionZGroundPlane "collisionZGroundPlane"
#define kPyroSolverParamCollisionZGroundPlanePosition "collisionZGroundPlanePosition"
#define kPyroSolverParamBuildCollisionMask "buildCollisionMask"
#define kPyroSolverParamLimitCollisionBandwidth "limitCollisionBandwidth"
#define kPyroSolverParamCollisionBandwidth "collisionBandwidth"
#define kPyroSolverParamUsePointVelocityForCollisions "usePointVelocityForCollisions"
#define kPyroSolverParamUseVolumeVelocityForCollisions "useVolumeVelocityForCollisions"
#define kPyroSolverParamCollideWithNonSdf "collideWithNonSdf"
#define kPyroSolverParamCorrectCollisions "correctCollisions"
#define kPyroSolverParamFieldsToCorrect "fieldsToCorrect"
#define kPyroSolverParamBuoyancyScale "buoyancyScale"
#define kPyroSolverParamAmbientTemp "ambientTemp"
#define kPyroSolverParamReferenceTemp "referenceTemp"
#define kPyroSolverParamGravityAcceleration "gravityAcceleration"
#define kPyroSolverParamGravityDirection "gravityDirection"
#define kPyroSolverParamEnableDensityInfluencesGravity "enableDensityInfluencesGravity"
#define kPyroSolverParamGravityScale "gravityScale"
#define kPyroSolverParamDensityField "densityField"
#define kPyroSolverParamDensityRange "densityRange"
#define kPyroSolverParamComputeRange "computeRange"
#define kPyroSolverParamDensityRamp "densityRamp"
#define kPyroSolverParamTerminalVelocity "terminalVelocity"
#define kPyroSolverParamWindSpeed "windSpeed"
#define kPyroSolverParamWindDirection "windDirection"
#define kPyroSolverParamScaledForces "scaledForces"
#define kPyroSolverParamAbsoluteForces "absoluteForces"
#define kPyroSolverParamMinimalGpuSolve "minimalGpuSolve"
#define kPyroSolverParamEnableSparseSolving "enableSparseSolving"
#define kPyroSolverParamQuantizeToMaxSubsteps "quantizeToMaxSubsteps"
#define kPyroSolverParamFramesBeforeSolve "framesBeforeSolve"
#define kPyroSolverParamSingleVCycleForPressureProjection "singleVCycleForPressureProjection"
#define kPyroSolverParamResetRule "resetRule"
#define kPyroSolverParamFieldsToReset "fieldsToReset"
#define kPyroSolverParamDissipation "dissipation"
#define kPyroSolverParamDissipationRate "dissipationRate"
#define kPyroSolverParamClampBelow "clampBelow"
#define kPyroSolverParamClampThreshold "clampThreshold"
#define kPyroSolverParamUseControlField "useControlField"
#define kPyroSolverParamControlField "controlField"
#define kPyroSolverParamControlRange "controlRange"
#define kPyroSolverParamComputeControlRange "computeControlRange"
#define kPyroSolverParamRemapControlField "remapControlField"
#define kPyroSolverParamControlRamp "controlRamp"
#define kPyroSolverParamEmitDensityFromFlame "emitDensityFromFlame"
#define kPyroSolverParamDensityOperation "densityOperation"
#define kPyroSolverParamDensityEmissionScale "densityEmissionScale"
#define kPyroSolverParamDensityFlameRange "densityFlameRange"
#define kPyroSolverParamComputeDensityFlameRange "computeDensityFlameRange"
#define kPyroSolverParamRemapDensityFlameRange "remapDensityFlameRange"
#define kPyroSolverParamDensityFlameRamp "densityFlameRamp"
#define kPyroSolverParamTemperatureDiffusion "temperatureDiffusion"
#define kPyroSolverParamCoolingRate "coolingRate"
#define kPyroSolverParamEmitTemperatureFromFlame "emitTemperatureFromFlame"
#define kPyroSolverParamTemperatureOperation "temperatureOperation"
#define kPyroSolverParamTemperatureStrength "temperatureStrength"
#define kPyroSolverParamTemperatureEmissionScale "temperatureEmissionScale"
#define kPyroSolverParamTemperatureFlameRange "temperatureFlameRange"
#define kPyroSolverParamComputeTemperatureFlameRange "computeTemperatureFlameRange"
#define kPyroSolverParamRemapTemperatureFlameRange "remapTemperatureFlameRange"
#define kPyroSolverParamTemperatureFlameRamp "temperatureFlameRamp"
#define kPyroSolverParamCreateFlameField "createFlameField"
#define kPyroSolverParamFlameLifespan "flameLifespan"
#define kPyroSolverParamAddExpansion "addExpansion"
#define kPyroSolverParamFlameExpansionRate "flameExpansionRate"
#define kPyroSolverParamExpansionFlameRange "expansionFlameRange"
#define kPyroSolverParamRemapExpansionFlameRange "remapExpansionFlameRange"
#define kPyroSolverParamExpansionFlameRamp "expansionFlameRamp"
#define kPyroSolverParamCreateCdAndAlphaFields "createCdAndAlphaFields"
#define kPyroSolverParamDefaultColor "defaultColor"
#define kPyroSolverParamDefaultAlpha "defaultAlpha"
#define kPyroSolverParamColorDissipation "colorDissipation"
#define kPyroSolverParamOnlyDissipateAlpha "onlyDissipateAlpha"
#define kPyroSolverParamColorControlField "colorControlField"
#define kPyroSolverParamColorControlRange "colorControlRange"
#define kPyroSolverParamRemapColorControlField "remapColorControlField"
#define kPyroSolverParamColorControlFieldRamp "colorControlFieldRamp"
#define kPyroSolverParamBlur "blur"
#define kPyroSolverParamBlurRadius "blurRadius"
#define kPyroSolverParamSharpening "sharpening"
#define kPyroSolverParamSharpenRadius "sharpenRadius"
#define kPyroSolverParamSharpenThreshold "sharpenThreshold"
#define kPyroSolverParamCalculateSpeedField "calculateSpeedField"
#define kPyroSolverParamViscosity "viscosity"
#define kPyroSolverParamFieldsToExport "fieldsToExport"
#define kPyroSolverParamDisturbance "disturbance"
#define kPyroSolverParamDisturbanceMode "disturbanceMode"
#define kPyroSolverParamDisturbanceReferenceScale "disturbanceReferenceScale"
#define kPyroSolverParamDisturbanceBlockSize "disturbanceBlockSize"
#define kPyroSolverParamDisturbanceRoughness "disturbanceRoughness"
#define kPyroSolverParamDisturbancePulseLength "disturbancePulseLength"
#define kPyroSolverParamDisturbanceMaxOctaves "disturbanceMaxOctaves"
#define kPyroSolverParamDisturbanceLacunarity "disturbanceLacunarity"
#define kPyroSolverParamDisturbanceThresholdField "disturbanceThresholdField"
#define kPyroSolverParamDisturbanceThresholdRange "disturbanceThresholdRange"
#define kPyroSolverParamDisturbanceUseControlField "disturbanceUseControlField"
#define kPyroSolverParamDisturbanceControlField "disturbanceControlField"
#define kPyroSolverParamDisturbanceControlRange "disturbanceControlRange"
#define kPyroSolverParamDisturbanceComputeControlRange "disturbanceComputeControlRange"
#define kPyroSolverParamDisturbanceRemapControlField "disturbanceRemapControlField"
#define kPyroSolverParamDisturbanceControlRamp "disturbanceControlRamp"
#define kPyroSolverParamTurbulence "turbulence"
#define kPyroSolverParamTurbulenceSwirlSize "turbulenceSwirlSize"
#define kPyroSolverParamTurbulenceRoughness "turbulenceRoughness"
#define kPyroSolverParamTurbulencePulseLength "turbulencePulseLength"
#define kPyroSolverParamTurbulenceMaxOctaves "turbulenceMaxOctaves"
#define kPyroSolverParamTurbulenceSeed "turbulenceSeed"
#define kPyroSolverParamTurbulenceThresholdField "turbulenceThresholdField"
#define kPyroSolverParamTurbulenceInfluenceRange "turbulenceInfluenceRange"
#define kPyroSolverParamTurbulenceUseAsRange "turbulenceUseAsRange"
#define kPyroSolverParamTurbulenceUseControlField "turbulenceUseControlField"
#define kPyroSolverParamTurbulenceControlField "turbulenceControlField"
#define kPyroSolverParamTurbulenceControlRange "turbulenceControlRange"
#define kPyroSolverParamTurbulenceComputeControlRange "turbulenceComputeControlRange"
#define kPyroSolverParamTurbulenceRemapControlField "turbulenceRemapControlField"
#define kPyroSolverParamTurbulenceControlRamp "turbulenceControlRamp"
#define kPyroSolverParamShredding "shredding"
#define kPyroSolverParamShreddingMode "shreddingMode"
#define kPyroSolverParamShreddingBlockSize "shreddingBlockSize"
#define kPyroSolverParamShreddingRoughness "shreddingRoughness"
#define kPyroSolverParamShreddingPulseLength "shreddingPulseLength"
#define kPyroSolverParamShreddingMaxOctaves "shreddingMaxOctaves"
#define kPyroSolverParamShreddingLacunarity "shreddingLacunarity"
#define kPyroSolverParamShreddingThresholdField "shreddingThresholdField"
#define kPyroSolverParamShreddingThresholdRange "shreddingThresholdRange"
#define kPyroSolverParamShreddingUseControlField "shreddingUseControlField"
#define kPyroSolverParamShreddingControlField "shreddingControlField"
#define kPyroSolverParamShreddingControlRange "shreddingControlRange"
#define kPyroSolverParamShreddingComputeControlRange "shreddingComputeControlRange"
#define kPyroSolverParamShreddingRemapControlField "shreddingRemapControlField"
#define kPyroSolverParamShreddingControlRamp "shreddingControlRamp"
#define kPyroSolverParamHourglassAmount "hourglassAmount"
#define kPyroSolverParamHourglassScaleByDivergence "hourglassScaleByDivergence"
#define kPyroSolverParamHourglassUseRelativeDivergence "hourglassUseRelativeDivergence"
#define kPyroSolverParamHourglassDivergenceScale "hourglassDivergenceScale"
#define kPyroSolverParamShapeGuide "shapeGuide"
#define kPyroSolverParamShapeGuideVisualizeAs "shapeGuideVisualizeAs"
#define kPyroSolverParamShapeGuidePlaneOrientation "shapeGuidePlaneOrientation"
#define kPyroSolverParamShapeGuidePlanePosition "shapeGuidePlanePosition"
#define kPyroSolverParamShapeGuideRange "shapeGuideRange"
#define kPyroSolverParamShapeGuideComputeRange "shapeGuideComputeRange"
#define kPyroSolverParamShapeGuideDivisions "shapeGuideDivisions"
#define kPyroSolverParamFieldGuide "fieldGuide"
#define kPyroSolverParamVisualizeAs "visualizeAs"
#define kPyroSolverParamPlaneOrientation "planeOrientation"
#define kPyroSolverParamPlanePosition "planePosition"
#define kPyroSolverParamGuideRange "guideRange"
#define kPyroSolverParamComputeGuideRange "computeGuideRange"
#define kPyroSolverParamGuideDivisions "guideDivisions"
#define kPyroSolverExportGroup "exportField"
#define kPyroSolverExportEnabled "export"
#define kPyroSolverExportField "field"
#define kPyroSolverExportVisualization "visualization"

#define kPyroSolverDefaultCacheMemoryMB 4096

NATRON_NAMESPACE_ENTER

enum PyroSimulationTypeEnum {
    ePyroSimulationSparse = 0,
    ePyroSimulationDense,
    ePyroSimulationMinimalGpu,
};

enum PyroUseGpuEnum {
    ePyroUseGpuAuto = 0,
    ePyroUseGpuOn,
    ePyroUseGpuOff,
};

enum PyroExportVisualizationEnum {
    // The grid as solved: a scalar field is a fog volume, which the viewer draws.
    ePyroExportVisualizationSmoke = 0,
    // A scalar field's grid class becomes unknown, so the viewer does not draw it; its values are the same.
    ePyroExportVisualizationInvisible,
};

struct PyroExportField {
    std::string field;
    PyroExportVisualizationEnum visualization = ePyroExportVisualizationSmoke;
};

/**
 * @brief A smoke simulation on a sparse grid of 8^3 tiles. Each frame after Start Frame is solved
 * from the one before: the source volumes are taken in, the bounds follow the smoke, then the
 * fields are advected and the velocity is made divergence-free. Solved frames are kept as VDB
 * primitives in the node's simulation cache, and the last solved state stays in memory as a tile
 * field, on the GPU when it solved there, so playing forward solves only the next frame.
 **/
class PyroSolver
    : public NativeEffectBase,
      public GeoSolverCache {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Volumes For Sourcing", .kind = eDataKindGeometry, .role = InputRole::Source, .optional = false, .time = InputTime::Any },
        InputSpec { .label = "Volumes Or Geometry For Collision", .kind = eDataKindGeometry, .role = InputRole::Aux, .optional = true, .time = InputTime::Any },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_PYROSOLVER,
        .label = "PyroSolver",
        .description = "Simulates smoke and fire from source volumes. Each frame after Start Frame is solved from the frame "
                       "before: the Source Volumes list merges VDB primitives of Volumes For Sourcing into the fields "
                       "(by default density and temperature take the larger of their value and the source's), the "
                       "simulated region grows and shrinks with the smoke (Bounds), buoyancy, gravity, wind and force "
                       "volumes push the velocity, colliders from Volumes Or Geometry For Collision and the "
                       "ground planes keep the smoke out, density dissipates, temperature diffuses and cools, flame burns "
                       "away and can emit density, heat and expansion, and the fields are carried by a velocity kept "
                       "divergence-free. "
                       "Before Start Frame the output is empty; from it, one VDB primitive per field the Export Fields "
                       "list names, density, temperature and vel by default. Solved frames are kept, "
                       "in RAM and then on disk, so playing back or scrubbing does not solve them again; an edit to a "
                       "parameter or an input starts the simulation over.",
        .grouping = PLUGIN_GROUP_VDB_PYRO,
        .majorVersion = 1,
        .minorVersion = 0,
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new PyroSolver(node);
    }

    explicit PyroSolver(NodePtr node);
    virtual ~PyroSolver();

    struct Settings {
        int startFrame = 1;
        PyroSimulationTypeEnum simulationType = ePyroSimulationSparse;
        PyroUseGpuEnum useGpu = ePyroUseGpuAuto;
        double voxelSize = 0.1;
        double velocityVoxelScale = 1.;
        bool cacheSimulation = true;
        std::size_t cacheBytes = 0;
        int framesBeforeSolve = 0;
        PyroCheckpointSettings checkpoints;
    };

    Settings readSettings() const WARN_UNUSED_RETURN;

    /** @brief The source range, Limit Source Range being on in Minimal GPU whatever its value. */
    PyroSourceRange readSourceRange(double time) const WARN_UNUSED_RETURN;

    /** @brief The Source Volumes list at @p time, in list order. */
    std::vector<PyroSourceEntry> readSourceEntries(double time) const WARN_UNUSED_RETURN;

    PyroForceSettings readForceSettings(double time) const WARN_UNUSED_RETURN;

    /** @brief The Shape page at @p time. */
    PyroShapeSettings readShapeSettings(double time) const WARN_UNUSED_RETURN;

    /** @brief The Export Fields entries turned on at @p time, in list order, each field once. */
    std::vector<PyroExportField> readExportFields(double time) const WARN_UNUSED_RETURN;

    /** @brief The Density, Temperature, Color and Speed pages at @p time. */
    PyroFieldSettings readFieldSettings(double time) const WARN_UNUSED_RETURN;

    /** @brief The Flame page at @p time. */
    PyroCombustionSettings readCombustionSettings(double time) const WARN_UNUSED_RETURN;

    /** @brief The Field Guides page at @p time. */
    PyroGuideSettings readGuideSettings(double time) const WARN_UNUSED_RETURN;

    /** @brief The Shape page's Shape Guides group at @p time. */
    PyroShapeGuideSettings readShapeGuideSettings(double time) const WARN_UNUSED_RETURN;

    /** @brief The Shape page's Advanced group at @p time. */
    PyroHourglassSettings readHourglassSettings(double time) const WARN_UNUSED_RETURN;

    struct CollisionSettings {
        // The collision range, read like the source range but never limited by the simulation type.
        PyroSourceRange range;
        bool buildMask = true;
        // The collision voxel size resolved: 0 on the knob takes Voxel Size.
        PyroCollisionSettings collider;
        PyroGroundPlanes groundPlanes;
        bool correctCollisions = true;
        std::vector<std::string> correctFields;
    };

    /** @brief The Collision page at @p time. */
    CollisionSettings readCollisionSettings(double time) const WARN_UNUSED_RETURN;

    /** @brief The step settings at @p time, with the simulation type's restrictions applied. */
    PyroStepSettings readStepSettings(double time) const WARN_UNUSED_RETURN;

    /** @brief The Advection group at @p time. */
    PyroAdvectSettings readAdvectSettings(double time) const WARN_UNUSED_RETURN;

    void resetSimulation();

    /** @brief The Source Volumes list, one entry per block. */
    std::vector<PyroQuickSource> getSourceEntries() const WARN_UNUSED_RETURN;

    /** @brief Replaces the Source Volumes list with @p entries, keeping the other settings of the blocks that stay. */
    void setSourceEntries(const std::vector<PyroQuickSource>& entries);

    /** @brief The Export Fields list, one entry per block. */
    std::vector<PyroQuickExport> getExportEntries() const WARN_UNUSED_RETURN;

    /** @brief Replaces the Export Fields list with @p entries. */
    void setExportEntries(const std::vector<PyroQuickExport>& entries);

    /**
     * @brief Drops the solved frames kept, in RAM and on disk, and the solved state held in memory,
     * without starting the simulation over: the next render goes on from a checkpoint, or else
     * solves again from Start Frame.
     **/
    void forgetSolvedFrames();

    /** @brief Frames solved since the node was created, cached or not. */
    std::uint64_t getSolvedFrameCount() const WARN_UNUSED_RETURN;

    /** @brief Frames solved on the GPU since the node was created. */
    std::uint64_t getGpuSolvedFrameCount() const WARN_UNUSED_RETURN;

    const GeoSimCache& getSimCache() const WARN_UNUSED_RETURN;

    /**
     * @brief The frames kept of the series last rendered, true for those in RAM, false for those
     * spilled to disk.
     **/
    virtual std::map<int, bool> getKeptFrames() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /**
     * @brief Whether frame, shown now, is one solved before rather than by the render that
     * output it: output from the frames kept or the resident state, or kept and output again
     * from elsewhere.
     **/
    virtual bool outputKeptFrame(int frame) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /** @brief The frame of the solved state held in memory to go on from, false when none is. */
    bool getResidentFrame(int* frame) const WARN_UNUSED_RETURN;

    /**
     * @brief The Field Guide and the Shape Guide of the solved frame at @p time held in memory,
     * drawn from the solved state as it is; never solves. False, with @p note saying why, when that frame is not held.
     **/
    virtual bool getGeoNodeGuides(double time,
                                  const std::atomic<bool>* cancelled,
                                  GeoDetailConstPtr* guide,
                                  std::string* note) const OVERRIDE FINAL WARN_UNUSED_RETURN;

    /** @brief The post-process parameters at @p time; its wind is the solver's own Wind Speed and Wind Direction. */
    PyroPostParams postParams(double time,
                              ViewSpec view) const WARN_UNUSED_RETURN;

    /**
     * @brief A stepper going on from @p solved, the output of a solved frame, or from an empty
     * field when it is null. A non-empty @p tiles is the active set to read @p solved into, which
     * the grids then add to. Null, with @p error set, when @p solved cannot be read back.
     **/
    static std::unique_ptr<PyroStepper> stepperFrom(const GeoDetailConstPtr& solved,
                                                    double voxelSize,
                                                    double velocityVoxelScale,
                                                    std::string* error,
                                                    const std::vector<SparseTileCoord>& tiles = std::vector<SparseTileCoord>()) WARN_UNUSED_RETURN;

private:
    struct Resident;
    struct GpuChoice;

    // A range, its Compute button, the toggle that turns the ramp on and the ramp, as one group.
    struct RemapKnobs {
        KnobDoubleWPtr range;
        KnobButtonWPtr compute;
        KnobBoolWPtr remap;
        KnobParametricWPtr ramp;
    };

    // The knobs of one shaping force; those the force does not have stay null.
    struct ShapeForceKnobs {
        KnobDoubleWPtr amount;
        KnobChoiceWPtr mode;
        KnobDoubleWPtr scale;
        KnobDoubleWPtr blockSize;
        KnobDoubleWPtr roughness;
        KnobDoubleWPtr pulseLength;
        KnobIntWPtr maxOctaves;
        KnobDoubleWPtr lacunarity;
        KnobIntWPtr seed;
        KnobStringWPtr thresholdField;
        KnobDoubleWPtr thresholdRange;
        KnobBoolWPtr useAsRange;
        KnobBoolWPtr useControlField;
        KnobStringWPtr controlField;
        RemapKnobs control;
    };
    struct ShapeForceSpec;

    // Leaves @p resident at its last solved frame by dropping the stepper whose field holds part of
    // the next one; a walk taking the resident rebuilds a stepper from its output.
    static void dropPartialFrame(Resident& resident);

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void onKnobsAboutToBeLoaded(const Serialization::NodeSerializationPtr& serialization) OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual void onEffectCreated(bool mayCreateFileDialog, const CreateNodeArgs& args) OVERRIDE FINAL;
    virtual void quitBackgroundWork(bool blocking) OVERRIDE FINAL;
    virtual bool needsOrderedFrames() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum getPreferredMetadataAt(double time,
                                              ViewIdx view,
                                              NodeMetadata& metadata) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual bool pullsInputInRender(int inputNb,
                                    double time,
                                    ViewIdx view,
                                    const RenderContextPtr& context) const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void appendNodeContentHash(ContentHasher& h) const OVERRIDE FINAL;
    virtual void onNodeHashChanged(U64 hash) OVERRIDE FINAL;
    virtual void abortCooksStaleAfterEdit() OVERRIDE FINAL;
    virtual StatusEnum renderGeometry(const GeoRenderActionArgs& args,
                                      GeoDetailConstPtr* outputDetail,
                                      std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    void initializeSetupKnobs(const KnobPagePtr& page);
    void initializeCheckpointKnobs(const KnobPagePtr& page);
    void initializeBoundsKnobs(const KnobPagePtr& page);
    void initializeSourcingKnobs(const KnobPagePtr& page);
    void initializeCollisionKnobs(const KnobPagePtr& page);
    void initializeForceKnobs(const KnobPagePtr& buoyancy,
                              const KnobPagePtr& wind,
                              const KnobPagePtr& external);
    void initializeAdvancedKnobs(const KnobPagePtr& page);
    void initializeAdvectionKnobs(const KnobPagePtr& page);
    void initializeLookKnobs(const KnobPagePtr& page);
    void initializePostProcessKnobs(const KnobPagePtr& page);
    void initializeDensityKnobs(const KnobPagePtr& page);
    void initializeTemperatureKnobs(const KnobPagePtr& page);
    void initializeFlameKnobs(const KnobPagePtr& page);
    void initializeColorKnobs(const KnobPagePtr& page);
    void initializeSpeedAndViscosityKnobs(const KnobPagePtr& page);
    void initializeShapeKnobs(const KnobPagePtr& page);
    void addShapeForceKnobs(const KnobPagePtr& page,
                            ShapeForceKnobs& knobs,
                            const ShapeForceSpec& spec);
    // Reads @p knobs over @p noise, @p range and @p control, which hold the defaults.
    void readShapeForce(const ShapeForceKnobs& knobs,
                        double time,
                        PyroNoiseSettings& noise,
                        std::string& thresholdField,
                        std::array<double, 2>& range,
                        PyroControlSettings& control) const;
    void enableShapeForceKnobs(const ShapeForceKnobs& knobs);
    void initializeHourglassKnobs(const KnobPagePtr& page);
    void initializeShapeGuideKnobs(const KnobPagePtr& page);
    void initializeGuideKnobs(const KnobPagePtr& page);
    // Adds the knobs of @p group that are named; a null name skips that knob.
    void addRemapKnobs(const KnobPagePtr& page,
                       RemapKnobs& group,
                       const char* rangeName,
                       const char* computeName,
                       const char* remapName,
                       const char* rampName,
                       const std::string& what);
    PyroRemapSettings readRemap(const RemapKnobs& group,
                                double time) const WARN_UNUSED_RETURN;
    void enableRemapKnobs(const RemapKnobs& group,
                          bool enabled);
    // Starts a range job for the solved field @p fieldName held in memory; the range is set later
    // on the main thread, or left with a message posted when there is none or it is empty.
    void computeFieldRange(const std::string& fieldName,
                           const KnobDoubleWPtr& range,
                           const KnobButtonPtr& button);
    using RangeCompute = std::function<bool(const GeoDetail& solved,
                                            const Settings& settings,
                                            const std::atomic<bool>* cancelled,
                                            std::array<double, 2>& range)>;
    // Runs @p compute on the solved frame held in memory on a worker, superseding the job last
    // started from @p button, and sets @p rangeKnob from it on the main thread. Posts @p missing
    // and keeps the range when no frame is held or @p compute finds nothing.
    void cancelRangeJobs();
    void startRangeJob(const KnobButtonPtr& button,
                       const KnobDoubleWPtr& rangeKnob,
                       const RangeCompute& compute,
                       const std::string& missing);
    void finishRangeJob(const KnobI* button,
                        const std::shared_ptr<std::atomic<bool>>& job,
                        const KnobDoubleWPtr& rangeKnob,
                        bool found,
                        const std::array<double, 2>& range,
                        const std::string& computing,
                        const std::string& missing);
    static RepeatedBlockSpec sourceSpec();
    static RepeatedBlockSpec exportSpec();
    void refreshEnabledKnobs();
    void refreshSourceKnobs(int block);
    void computeDensityRange();
    void computeGuideRange();
    void computeShapeGuideRange();
    // The noise time, in seconds, at the end of solved frame @p frame, with Time Scale read at @p time.
    double shapeGuideTime(int frame,
                          double time) const WARN_UNUSED_RETURN;

    void postMessage(MessageTypeEnum type,
                     const std::string& message);
    StatusEnum fail(const std::string& message,
                    std::string* errorMessage);

    // The exported fields of the solved state @p solved, with @p look's grids put over them when
    // given, and an info message naming the fields it lacks. @p post processes the exported and
    // baked volumes, so it sees the look's grids, before the proxies are made from them; what it
    // skipped is added to @p postNotes. A non-empty @p materialPath is written onto every VDB
    // primitive of the output. A @p maxVisResolution above 0 adds the proxy-purpose copies of the
    // volumes larger than it. Null with @p postError set when the post-process stops.
    GeoDetailConstPtr exportOutput(const GeoDetailConstPtr& solved,
                                   int frame,
                                   const GeoVDBConvertResult* look,
                                   const PyroPostParams& post,
                                   const GeoVDBAbortFunc& stop,
                                   const std::string& materialPath,
                                   int maxVisResolution,
                                   std::string* note,
                                   std::vector<std::string>* postNotes,
                                   std::string* postError) const;

    // Outputs solved frame @p frame of @p solved, never null: its exported fields with the look
    // baked over them while Enable Look is on, and posts the message about it. An empty message
    // clears the one posted only when @p clearMessage is true.
    StatusEnum outputFrame(const GeoDetailConstPtr& solved,
                           int frame,
                           ViewIdx view,
                           bool clearMessage,
                           GeoDetailConstPtr* outputDetail,
                           std::string* errorMessage);

    // The hash a solved series is kept under: the render hash's ingredients without the Look and
    // Output Post-Process controls, so editing them re-bakes or re-processes the cached frames
    // instead of solving them again.
    U64 solveHash() const WARN_UNUSED_RETURN;

    // The VDB primitives of Volumes For Sourcing at @p frame, copied to its instance points under
    // Source Instances.
    StatusEnum readVolumes(const GeoRenderActionArgs& args,
                           int frame,
                           bool instances,
                           std::vector<PyroSourceVolume>* volumes,
                           std::string* errorMessage);

    // Volumes Or Geometry For Collision at @p frame; null when nothing is connected.
    StatusEnum readCollisionInput(const GeoRenderActionArgs& args,
                                  int frame,
                                  GeoDetailConstPtr* detail,
                                  std::string* errorMessage);

    GpuChoice chooseGpu(const Settings& s,
                        std::size_t activeVoxels);

    std::unique_ptr<Resident> takeResident(const GeoSimSeries& series,
                                           int lastFrame);
    void keepResident(std::unique_ptr<Resident> resident);

    KnobButtonWPtr _resetSimulation;
    KnobIntWPtr _simulationEpoch;
    KnobIntWPtr _startFrame;
    KnobChoiceWPtr _quickSetups;

    void runQuickSetup(const KnobChoicePtr& menu,
                       ValueChangedReasonEnum reason);

    KnobDoubleWPtr _voxelSize;
    KnobDoubleWPtr _velocityVoxelScale;
    KnobDoubleWPtr _timeScale;
    KnobChoiceWPtr _simulationType;
    KnobChoiceWPtr _useGpu;
    KnobIntWPtr _globalSubsteps;
    KnobIntWPtr _maxSubsteps;
    KnobDoubleWPtr _cflCondition;
    KnobChoiceWPtr _advectionReflection;
    KnobDoubleWPtr _reflectionAmount;
    KnobBoolWPtr _cacheSimulation;
    KnobIntWPtr _cacheMemory;
    KnobBoolWPtr _saveCheckpoints;
    KnobStringWPtr _checkpointBaseName;
    KnobPathWPtr _checkpointFolder;
    KnobIntWPtr _checkpointVersion;
    KnobIntWPtr _checkpointTrailLength;
    KnobIntWPtr _checkpointInterval;

    struct AdvectSchemeKnobs {
        KnobChoiceWPtr scheme;
        KnobChoiceWPtr clampValues;
        KnobDoubleWPtr blend;
        KnobChoiceWPtr traceMethod;
        KnobDoubleWPtr cflCondition;
    };
    void addAdvectSchemeKnobs(const KnobPagePtr& page,
                              const KnobGroupPtr& group,
                              AdvectSchemeKnobs& knobs,
                              const char* prefix,
                              const PyroAdvectSchemeSettings& defaults);
    PyroAdvectSchemeSettings readAdvectScheme(const AdvectSchemeKnobs& knobs,
                                              const PyroAdvectSchemeSettings& fallback,
                                              double time) const WARN_UNUSED_RETURN;
    AdvectSchemeKnobs _fieldAdvection;
    AdvectSchemeKnobs _velocityAdvection;
    KnobBoolWPtr _advectionLimitSteps;
    KnobIntWPtr _advectionMaxSteps;
    KnobBoolWPtr _advectionLimitBatchSize;
    KnobIntWPtr _advectionMaxBatchSize;
    KnobStringWPtr _advectionExtraFields;
    KnobBoolWPtr _useFieldAdvectionSettingsForVelocity;

    KnobBoolWPtr _limitMaximumSize;
    KnobDoubleWPtr _size;
    KnobDoubleWPtr _center;
    KnobDoubleWPtr _padding;
    KnobStringWPtr _referenceFields;
    KnobDoubleWPtr _referenceThreshold;
    KnobStringWPtr _extraFields;
    KnobBoolWPtr _resizeInFullTiles;
    KnobBoolWPtr _extrapolateVelocityIntoNewTiles;
    KnobDoubleWPtr _falloff;
    KnobDoubleWPtr _blendWidth;
    KnobBoolWPtr _expandByVelocity;
    KnobDoubleWPtr _minPadding;
    KnobDoubleWPtr _maxPadding;
    KnobDoubleWPtr _expansionRate;
    KnobDoubleWPtr _tangentialRate;
    KnobBoolWPtr _limitSourceRange;
    KnobChoiceWPtr _rangeType;
    KnobIntWPtr _frame;
    KnobIntWPtr _sourceFrameRange;
    KnobIntWPtr _cycleLength;
    KnobBoolWPtr _sourceInstances;

    KnobBoolWPtr _limitCollisionRange;
    KnobChoiceWPtr _collisionRangeType;
    KnobIntWPtr _collisionFrame;
    KnobIntWPtr _collisionFrameRange;
    KnobIntWPtr _collisionCycleLength;
    KnobChoiceWPtr _collisionType;
    KnobDoubleWPtr _collisionVoxelSize;
    KnobDoubleWPtr _collisionOffset;
    KnobDoubleWPtr _collisionVelocityScale;
    KnobStringWPtr _collisionSdf;
    KnobStringWPtr _collisionVelocityVolume;
    KnobBoolWPtr _collisionDeformingGeometry;
    std::array<KnobChoiceWPtr, 3> _groundPlane;
    std::array<KnobDoubleWPtr, 3> _groundPlanePosition;
    KnobBoolWPtr _buildCollisionMask;
    KnobBoolWPtr _limitCollisionBandwidth;
    KnobDoubleWPtr _collisionBandwidth;
    KnobBoolWPtr _usePointVelocityForCollisions;
    KnobBoolWPtr _useVolumeVelocityForCollisions;
    KnobBoolWPtr _collideWithNonSdf;
    KnobBoolWPtr _correctCollisions;
    KnobStringWPtr _fieldsToCorrect;
    NativeKnobRepeat _sources;
    KnobDoubleWPtr _buoyancyScale;
    KnobDoubleWPtr _ambientTemp;
    KnobDoubleWPtr _referenceTemp;
    KnobDoubleWPtr _gravityAcceleration;
    KnobDoubleWPtr _gravityDirection;
    KnobBoolWPtr _enableDensityInfluencesGravity;
    KnobDoubleWPtr _gravityScale;
    KnobStringWPtr _densityField;
    KnobDoubleWPtr _densityRange;
    KnobButtonWPtr _computeRange;
    KnobParametricWPtr _densityRamp;
    KnobDoubleWPtr _terminalVelocity;
    KnobDoubleWPtr _windSpeed;
    KnobDoubleWPtr _windDirection;
    KnobStringWPtr _scaledForces;
    KnobStringWPtr _absoluteForces;
    KnobBoolWPtr _minimalGpuSolve;
    KnobBoolWPtr _enableSparseSolving;
    KnobBoolWPtr _quantizeToMaxSubsteps;
    KnobIntWPtr _framesBeforeSolve;
    KnobBoolWPtr _singleVCycleForPressureProjection;
    KnobChoiceWPtr _resetRule;
    KnobStringWPtr _fieldsToReset;
    KnobBoolWPtr _dissipation;
    KnobDoubleWPtr _dissipationRate;
    KnobBoolWPtr _clampBelow;
    KnobDoubleWPtr _clampThreshold;
    KnobBoolWPtr _useControlField;
    KnobStringWPtr _controlField;
    RemapKnobs _control;
    KnobBoolWPtr _emitDensityFromFlame;
    KnobChoiceWPtr _densityOperation;
    KnobDoubleWPtr _densityEmissionScale;
    RemapKnobs _densityFlame;
    KnobDoubleWPtr _temperatureDiffusion;
    KnobDoubleWPtr _coolingRate;
    KnobBoolWPtr _emitTemperatureFromFlame;
    KnobChoiceWPtr _temperatureOperation;
    KnobDoubleWPtr _temperatureStrength;
    KnobDoubleWPtr _temperatureEmissionScale;
    RemapKnobs _temperatureFlame;
    KnobBoolWPtr _createFlameField;
    KnobDoubleWPtr _flameLifespan;
    KnobBoolWPtr _addExpansion;
    KnobDoubleWPtr _flameExpansionRate;
    RemapKnobs _expansionFlame;
    KnobBoolWPtr _createCdAndAlphaFields;
    KnobColorWPtr _defaultColor;
    KnobDoubleWPtr _defaultAlpha;
    KnobDoubleWPtr _colorDissipation;
    KnobBoolWPtr _onlyDissipateAlpha;
    KnobStringWPtr _colorControlField;
    RemapKnobs _colorControl;
    KnobBoolWPtr _blur;
    KnobDoubleWPtr _blurRadius;
    KnobDoubleWPtr _sharpening;
    KnobDoubleWPtr _sharpenRadius;
    KnobDoubleWPtr _sharpenThreshold;
    KnobBoolWPtr _calculateSpeedField;
    KnobDoubleWPtr _viscosity;
    ShapeForceKnobs _disturbance;
    ShapeForceKnobs _turbulence;
    ShapeForceKnobs _shredding;
    KnobDoubleWPtr _hourglassAmount;
    KnobBoolWPtr _hourglassScaleByDivergence;
    KnobBoolWPtr _hourglassUseRelativeDivergence;
    KnobDoubleWPtr _hourglassDivergenceScale;
    KnobChoiceWPtr _shapeGuide;
    KnobChoiceWPtr _shapeGuideVisualizeAs;
    KnobChoiceWPtr _shapeGuidePlaneOrientation;
    KnobDoubleWPtr _shapeGuidePlanePosition;
    KnobDoubleWPtr _shapeGuideRange;
    KnobButtonWPtr _shapeGuideComputeRange;
    KnobIntWPtr _shapeGuideDivisions;
    KnobChoiceWPtr _fieldGuide;
    KnobChoiceWPtr _visualizeAs;
    KnobChoiceWPtr _planeOrientation;
    KnobDoubleWPtr _planePosition;
    KnobDoubleWPtr _guideRange;
    KnobButtonWPtr _computeGuideRange;
    KnobIntWPtr _guideDivisions;
    NativeKnobRepeat _exports;
    KnobBoolWPtr _enableLook;
    PyroBakeLookKnobs _look;
    PyroPostKnobs _post;

    LoopEndCooks _cooks { this };

    std::mutex _messageMutex;
    std::string _posted;
    MessageTypeEnum _postedType = eMessageTypeInfo;

    // Bumped by Reset Simulation; a walk started before it commits nothing.
    std::atomic<std::uint64_t> _resetGeneration { 0 };
    std::atomic<std::uint64_t> _solvedFrames { 0 };
    std::atomic<std::uint64_t> _gpuSolvedFrames { 0 };

    std::unique_ptr<GeoSimCache> _simCache;

    /**
     * @brief Inserts solved into the cache, when given, and records frame of series as the one
     * output; false, doing neither, when an edit or a reset since resetGeneration was read left
     * series stale.
     **/
    bool commitOutput(const GeoSimSeries& series,
                      std::uint64_t resetGeneration,
                      int frame,
                      bool kept,
                      const GeoDetailConstPtr& solved = GeoDetailConstPtr(),
                      bool retainOnlySolved = false);

    // Held across invalidating the cache and committing to it, so a solve that finishes during an
    // edit or a reset either has its frame removed by it or sees its series stale and commits none.
    std::mutex _commitMutex;
    // The simulation hash before the last reset: no later hash equals it, but until the hash is next
    // computed it is still the one reported.
    U64 _resetFromHash = 0;
    bool _resetFromHashKnown = false;

    mutable std::mutex _outputMutex;
    GeoSimSeries _outputSeries;
    int _outputFrame = 0;
    bool _outputKept = false;
    bool _hasOutput = false;

    // The cancel flag of the range job running for each Compute Range button; main thread only.
    std::map<const KnobI*, std::shared_ptr<std::atomic<bool>>> _rangeJobs;

    // The cache holds only details; the solved state a walk can go on from without converting VDB
    // primitives back, and the GPU buffers holding it, live here.
    mutable std::mutex _residentMutex;
    std::unique_ptr<Resident> _resident;
    // The simulation hash as of the node hash last reported, against which a walk's state is kept
    // or dropped; Look and post-process knobs leave it unchanged.
    U64 _nodeHash = 0;
    bool _nodeHashKnown = false;

    GeoSolverWalks _walks { this };
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Pyro_PyroSolver_h
