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

#ifndef Engine_Nodes_Geometry_GeoPointsFromVolume_h
#define Engine_Nodes_Geometry_GeoPointsFromVolume_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <functional>
#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_GEOPOINTSFROMVOLUME "GeoPointsFromVolume"

#define kGeoPointsFromVolumeParamSourceType "sourceType"
#define kGeoPointsFromVolumeParamConstructionMethod "constructionMethod"
#define kGeoPointsFromVolumeParamInvertVolume "invertVolume"
#define kGeoPointsFromVolumeParamPointConfiguration "pointConfiguration"
#define kGeoPointsFromVolumeParamPointSeparation "pointSeparation"
#define kGeoPointsFromVolumeParamIsovalue "isovalue"
#define kGeoPointsFromVolumeParamUseMinIsovalue "useMinIsovalue"
#define kGeoPointsFromVolumeParamMinIsovalue "minIsovalue"
#define kGeoPointsFromVolumeParamJitterSeed "jitterSeed"
#define kGeoPointsFromVolumeParamJitterScale "jitterScale"
#define kGeoPointsFromVolumeParamConvertToFog "convertToFog"
#define kGeoPointsFromVolumeParamGridOffset "gridOffset"
#define kGeoPointsFromVolumeParamAddScaleAttribute "addScaleAttribute"
#define kGeoPointsFromVolumeParamParticleRadiusScale "particleRadiusScale"
#define kGeoPointsFromVolumeParamDitherSurface "ditherSurface"
#define kGeoPointsFromVolumeParamDitherNormal "ditherNormal"
#define kGeoPointsFromVolumeParamDitherAngle "ditherAngle"
#define kGeoPointsFromVolumeParamScatterDensity "scatterDensity"
#define kGeoPointsFromVolumeParamRelaxIterations "relaxIterations"
#define kGeoPointsFromVolumeParamOversampling "oversampling"
#define kGeoPointsFromVolumeParamOversamplingBandwidth "oversamplingBandwidth"
#define kGeoPointsFromVolumeParamCreateOutputGroup "createOutputGroup"
#define kGeoPointsFromVolumeParamOutputGroup "outputGroup"

NATRON_NAMESPACE_ENTER

enum GeoPointsFromVolumeSourceEnum {
    // Volumes alone give Fog or SDF by their class; anything else is Geometry.
    eGeoPointsFromVolumeSourceAuto = 0,
    eGeoPointsFromVolumeSourceGeometry,
    eGeoPointsFromVolumeSourceFog,
    eGeoPointsFromVolumeSourceSDF,
};

enum GeoPointsFromVolumeConstructionEnum {
    eGeoPointsFromVolumeConstructionDenseGrid = 0,
    eGeoPointsFromVolumeConstructionSparseVolume,
};

enum GeoPointsFromVolumeConfigurationEnum {
    eGeoPointsFromVolumeConfigurationGrid = 0,
    // Face-centred cubic packing: every point is Point Separation from its twelve nearest.
    eGeoPointsFromVolumeConfigurationTetrahedral,
};

struct GeoPointsFromVolumeParams {
    GeoPointsFromVolumeSourceEnum sourceType = eGeoPointsFromVolumeSourceAuto;
    GeoPointsFromVolumeConstructionEnum constructionMethod = eGeoPointsFromVolumeConstructionSparseVolume;
    bool invertVolume = false;
    GeoPointsFromVolumeConfigurationEnum pointConfiguration = eGeoPointsFromVolumeConfigurationGrid;
    double pointSeparation = 0.1;
    // Sparse Volume only, in signed distance: the outer surface, and the inner one when enabled.
    double isovalue = 0.;
    bool useMinIsovalue = false;
    double minIsovalue = -1.;
    int jitterSeed = 0;
    // A fraction of Point Separation; points keep their lattice place for the inside test.
    double jitterScale = 0.;
    // Dense Grid over geometry: test inside against a volume built from it, instead of the polygons.
    bool convertToFog = false;
    std::array<double, 3> gridOffset { 0., 0., 0. };
    bool addScaleAttribute = false;
    double particleRadiusScale = 2.;
    bool ditherSurface = false;
    std::array<double, 3> ditherNormal { 0., 1., 0. };
    double ditherAngle = 180.;
    // Surface points per Point Separation squared; 0 scatters none.
    double scatterDensity = 0.;
    int relaxIterations = 10;
    // Points per lattice place within Oversampling Bandwidth separations of the surface.
    int oversampling = 1;
    double oversamplingBandwidth = 1.;
    bool createOutputGroup = false;
    std::string outputGroup = "pointsfromvolume";
};

/**
 * @brief Appends to @p output points filling the inside of @p source: closed polygons, a fog
 * volume or an SDF volume. False with @p error set for a source of the wrong kind, polygons that
 * are not closed, a separation that is not positive, or when @p aborted returns true. A Source
 * with no live primitives gives no points. @p warning, when set, receives the surface scatter's
 * warnings, or is cleared.
 **/
bool geoPointsFromVolume(const GeoDetail& source,
                         const GeoPointsFromVolumeParams& params,
                         GeoDetailBuilder& output,
                         std::string* error,
                         const std::function<bool()>& aborted = std::function<bool()>(),
                         std::string* warning = nullptr);

class GeoPointsFromVolume
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Source", .kind = eDataKindGeometry },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOPOINTSFROMVOLUME,
        .label = "GeoPointsFromVolume",
        .description = "Fill the inside of closed polygons, a fog volume or an SDF volume with points on a "
                       "regular grid or a tetrahedral packing, with optional jitter, a dithered or "
                       "oversampled surface layer and points scattered on the surface.",
        .grouping = PLUGIN_GROUP_GEOMETRY_CREATE,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/GeoPointsFromVolume.png",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoPointsFromVolume(node);
    }

    explicit GeoPointsFromVolume(NodePtr node);

    virtual ~GeoPointsFromVolume();

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum renderGeometry(const GeoRenderActionArgs& args,
                                      GeoDetailConstPtr* outputDetail,
                                      std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    GeoPointsFromVolumeParams readParams(double time,
                                         ViewSpec view) const;
    void updateEnabled();

    KnobChoiceWPtr _sourceType;
    KnobChoiceWPtr _constructionMethod;
    KnobBoolWPtr _invertVolume;
    KnobChoiceWPtr _pointConfiguration;
    KnobDoubleWPtr _pointSeparation;
    KnobDoubleWPtr _isovalue;
    KnobBoolWPtr _useMinIsovalue;
    KnobDoubleWPtr _minIsovalue;
    KnobIntWPtr _jitterSeed;
    KnobDoubleWPtr _jitterScale;
    KnobBoolWPtr _convertToFog;
    KnobDoubleWPtr _gridOffset;
    KnobBoolWPtr _addScaleAttribute;
    KnobDoubleWPtr _particleRadiusScale;
    KnobBoolWPtr _ditherSurface;
    KnobDoubleWPtr _ditherNormal;
    KnobDoubleWPtr _ditherAngle;
    KnobDoubleWPtr _scatterDensity;
    KnobIntWPtr _relaxIterations;
    KnobIntWPtr _oversampling;
    KnobDoubleWPtr _oversamplingBandwidth;
    KnobBoolWPtr _createOutputGroup;
    KnobStringWPtr _outputGroup;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoPointsFromVolume_h
