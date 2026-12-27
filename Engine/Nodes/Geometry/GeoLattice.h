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

#ifndef Engine_Nodes_Geometry_GeoLattice_h
#define Engine_Nodes_Geometry_GeoLattice_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/GeoCaptureCache.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoGroupKnobs.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_GEOLATTICE "GeoLattice"

#define kGeoLatticeParamGroup "group"
#define kGeoLatticeParamDivisions "divisions"
#define kGeoLatticeParamInterpolation "interpolation"
#define kGeoLatticeParamOrder "order"
#define kGeoLatticeParamFalloff "falloff"
#define kGeoLatticeParamMode "mode"
#define kGeoLatticeParamRestGroup "restGroup"
#define kGeoLatticeParamKernelFunction "kernelFunction"
#define kGeoLatticeParamRadius "radius"
#define kGeoLatticeParamNormalizeThreshold "normalizeThreshold"
#define kGeoLatticeParamVisualizeRadii "visualizeRadii"

// The primitive group holding the circles Visualize Radii adds.
#define kGeoLatticeRadiiGroup "latticeRadii"

NATRON_NAMESPACE_ENTER

enum GeoLatticeModeEnum {
    // A box lattice of divisions.
    eGeoLatticeModeLattice = 0,
    // Any point cloud, each rest point capturing the points within a radius.
    eGeoLatticeModePoints,
};

enum GeoLatticeInterpolationEnum {
    eGeoLatticeInterpolationLinear = 0,
    eGeoLatticeInterpolationBezier,
    eGeoLatticeInterpolationNurbs,
};

struct GeoLatticeParams {
    // A point group pattern (see geoSelectGroupAs()); empty selects every point.
    std::string group;
    GeoLatticeModeEnum mode = eGeoLatticeModeLattice;
    // Cells of the lattice along x, y and z; it has divisions + 1 points along each.
    std::array<int, 3> divisions = { 2, 2, 2 };
    GeoLatticeInterpolationEnum interpolation = eGeoLatticeInterpolationBezier;
    // NURBS order along x, y and z (degree + 1), at least 2; above divisions + 1 it acts as divisions + 1.
    std::array<int, 3> order = { 3, 3, 3 };
    // How far outside the rest lattice the deformation fades out; 0 leaves outside points alone, negative deforms every point.
    double falloff = 0.;
    // Points mode: a point group pattern over the rest points that capture; empty selects every point.
    std::string restGroup;
    GeoCaptureKernelEnum kernel = eGeoCaptureKernelWyvill;
    double radius = 1.;
    // Points mode: a point whose capture weights sum to more than this has them divided by their sum.
    double normalizeThreshold = 1.;
    // Points mode: adds three circles of the radius around each capturing rest point to the output.
    bool visualizeRadii = false;
};

/**
 * @brief Deforms the selected points of @p builder by how the lattice moved from @p rest to @p deformed.
 *
 * The rest lattice's bounding box, cut into divisions cells, gives the lattice grid; each rest
 * point is the grid point it lies on (several coincident points share one), and every grid
 * point on the box's surface must have one. Missing interior grid points follow the surface
 * points they lie between. A point moves by the lattice's motion (deformed minus rest)
 * interpolated at its place in the box, so identical rest and deformed lattices change nothing.
 * Points outside the box take the motion at the nearest place on it, faded by falloff.
 *
 * In Points mode any rest point cloud works instead: each rest point in restGroup captures the
 * points within radius, weighted by the kernel of their distance over the radius. A point whose
 * weights sum to more than normalizeThreshold has them divided by their sum, so it follows the
 * blended motion fully; below it, the weights are kept and the motion fades out. A point moves
 * by the weighted motion of its capturing rest points. With visualizeRadii, three circles of the
 * radius around each capturing rest point, at its rest position, are added in kGeoLatticeRadiiGroup.
 *
 * Weights depend only on the selected points' rest positions, @p rest and @p params, so they
 * are captured once into @p cache (when not null) and re-applied while only @p deformed changes.
 *
 * Fails, with *errorMessage set, for a malformed group pattern, rest and deformed lattices with
 * different point counts (naming both), a flat rest lattice, a rest point off the grid or a
 * surface grid point without a rest point; in Points mode, for a non-positive radius.
 **/
bool geoLattice(GeoDetailBuilder& builder,
                const GeoDetail& rest,
                const GeoDetail& deformed,
                const GeoLatticeParams& params,
                GeoCaptureCache* cache,
                std::string* errorMessage);

/**
 * @brief Deforms geometry by the motion of a box lattice or a point cloud from its rest to its deformed shape.
 **/
class GeoLattice
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Geometry", .kind = eDataKindGeometry },
        InputSpec { .label = "Rest Lattice", .kind = eDataKindGeometry },
        InputSpec { .label = "Deformed Lattice", .kind = eDataKindGeometry },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOLATTICE,
        .label = "GeoLattice",
        .description = "Deform geometry with a box lattice or any point cloud: the motion from the Rest Lattice "
                       "to the Deformed Lattice is interpolated linearly, as a Bezier volume or as a NURBS "
                       "volume over the points inside, or, in Points mode, blended from the rest points whose "
                       "radius reaches each point. Weights are captured once from the rest lattice.",
        .grouping = PLUGIN_GROUP_GEOMETRY_MODIFY,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/GeoLattice.png",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
        .geoGroupKnob = kGeoLatticeParamGroup,
        .geoGroupClasses = eGeoGroupClassPoints,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoLattice(node);
    }

    explicit GeoLattice(NodePtr node);

    virtual ~GeoLattice();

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

    GeoLatticeParams readParams(double time,
                                ViewSpec view) const;
    void updateEnabled();

    GeoGroupKnobs _group;
    KnobIntWPtr _divisions;
    KnobChoiceWPtr _interpolation;
    KnobIntWPtr _order;
    KnobDoubleWPtr _falloff;
    KnobChoiceWPtr _mode;
    KnobGroupWPtr _latticeGroup;
    KnobGroupWPtr _pointsGroup;
    GeoGroupKnobs _restGroup;
    KnobChoiceWPtr _kernelFunction;
    KnobDoubleWPtr _radius;
    KnobDoubleWPtr _normalizeThreshold;
    KnobBoolWPtr _visualizeRadii;
    GeoCaptureCache _captureCache;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoLattice_h
