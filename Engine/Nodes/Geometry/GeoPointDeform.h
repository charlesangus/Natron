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

#ifndef Engine_Nodes_Geometry_GeoPointDeform_h
#define Engine_Nodes_Geometry_GeoPointDeform_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/GeoCaptureCache.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_GEOPOINTDEFORM "GeoPointDeform"

#define kGeoPointDeformParamGroup "group"
#define kGeoPointDeformParamRadius "radius"
#define kGeoPointDeformParamMinPoints "minPoints"
#define kGeoPointDeformParamMaxPoints "maxPoints"
#define kGeoPointDeformParamFalloff "falloff"
#define kGeoPointDeformParamPieceAttribute "pieceAttribute"
#define kGeoPointDeformParamRigidProjection "rigidProjection"
#define kGeoPointDeformParamEnableMask "enableMask"
#define kGeoPointDeformParamMask "mask"
#define kGeoPointDeformParamMaskAttribute "maskAttribute"
#define kGeoPointDeformParamMode "mode"
#define kGeoPointDeformParamPreSeparatePieces "preSeparatePieces"
#define kGeoPointDeformParamRecomputeAffectedNormals "recomputeAffectedNormals"
#define kGeoPointDeformParamAttributesToTransform "attributesToTransform"
#define kGeoPointDeformParamDeleteCaptureAttributes "deleteCaptureAttributes"

// The capture as point attributes: per point, an integer array of the capturing rest points (their
// id when both point inputs have one, else their point numbers) and a float array of their weights.
#define kGeoPointDeformCapturePointsAttribute "capturePoints"
#define kGeoPointDeformCaptureWeightsAttribute "captureWeights"

NATRON_NAMESPACE_ENTER

enum GeoPointDeformModeEnum {
    eGeoPointDeformModeCaptureAndDeform = 0,
    // Writes the capture attributes and leaves the geometry where it is.
    eGeoPointDeformModeCapture,
    // Deforms by the capture attributes on the geometry, capturing as the other modes do when it has none.
    eGeoPointDeformModeDeform,
};

enum GeoPointDeformFalloffEnum {
    // Weight 1 / distance squared.
    eGeoPointDeformFalloffInverseDistance = 0,
    // The Elendt metaball kernel (see geoCaptureKernel()) over the capture radius, smooth to zero at its edge.
    eGeoPointDeformFalloffElendt,
};

struct GeoPointDeformParams {
    // A point group pattern (see geoSelectElements()); empty selects every point.
    std::string group;
    GeoPointDeformModeEnum mode = eGeoPointDeformModeCaptureAndDeform;
    double radius = 1.;
    // Points captured by fewer rest points within the radius take this many nearest ones regardless.
    int minPoints = 1;
    int maxPoints = 8;
    GeoPointDeformFalloffEnum falloff = eGeoPointDeformFalloffInverseDistance;
    // A point string or integer attribute on the geometry and the rest points; when set, points capture only rest points of the same value.
    std::string pieceAttribute;
    // Points capture only rest points of their own piece: the piece attribute's value when one is
    // set, else the geometry's connected piece, which each rest point joins through its nearest geometry point.
    bool preSeparatePieces = false;
    // Local transforms are rotations only; off, they are the best-fitting linear transforms, with shear and scale.
    bool rigidProjection = true;
    bool enableMask = false;
    double mask = 1.;
    // A numeric point attribute scaling the mask per point; empty for none.
    std::string maskAttribute;
    // Recomputes the N point attribute of the points of polygons with both deformed and undeformed points.
    bool recomputeAffectedNormals = true;
    // A pattern (see geoNameMatchesPattern()) of the point and vertex attributes transformed along with P.
    std::string attributesToTransform = "*";
    // Leaves the capture attributes out of a deformed output; a capture-only output always has them.
    bool deleteCaptureAttributes = true;
};

/**
 * @brief Deforms the selected points of @p builder by how the point cloud moved from @p rest to @p deformed.
 *
 * Each selected point captures the nearest maxPoints rest points within radius (at least
 * minPoints, past the radius if need be), weighted by the falloff. Rest and deformed points
 * correspond by their integer id point attribute when both have one, else by point number. Each
 * rest point has a local transform: the one that best carries the offsets to its own nearest
 * rest points onto their deformed offsets. A point moves to the weighted blend of its capture
 * points' deformed positions plus their local transforms applied to its offset from them, so
 * rigid motion of the points, rotation included, moves it rigidly. The float point and vertex
 * attributes attributesToTransform names move with it by their type: points like P, vectors by
 * the blended transforms, normals by their inverse transpose keeping their length, and
 * quaternions (x y z w) by the blended rotations; an untyped N counts as a normal and an untyped
 * 4-component orient as a quaternion. With the mask, the result blends back toward the input by
 * 1 - mask.
 *
 * Weights depend only on the selected points' positions, the pieces, @p rest and the capture
 * settings, so they are captured once into @p cache (when not null) and re-applied while only
 * @p deformed changes. In capture mode the weights are written as the kGeoPointDeformCapture*
 * attributes and nothing moves; in deform mode those attributes, when the geometry has them,
 * are used instead of capturing.
 *
 * Fails, with *errorMessage set, for a malformed group pattern, rest and deformed points with
 * different point counts (naming both), a non-positive radius or maximum, a piece attribute
 * missing from either input, a mask attribute that is not numeric, an id repeated or missing
 * from one of the point inputs, or capture attributes that are malformed or name a rest point
 * that does not exist.
 **/
bool geoPointDeform(GeoDetailBuilder& builder,
                    const GeoDetail& rest,
                    const GeoDetail& deformed,
                    const GeoPointDeformParams& params,
                    GeoCaptureCache* cache,
                    std::string* errorMessage);

/**
 * @brief Deforms geometry by the motion of a point cloud from its rest to its deformed positions.
 **/
class GeoPointDeform
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Geometry", .kind = eDataKindGeometry },
        InputSpec { .label = "Rest Points", .kind = eDataKindGeometry },
        InputSpec { .label = "Deformed Points", .kind = eDataKindGeometry },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOPOINTDEFORM,
        .label = "GeoPointDeform",
        .description = "Deform geometry by the motion of a point cloud: each point is captured by nearby Rest "
                       "Points and follows their Deformed Points, rotating with them. Weights are captured "
                       "once from the rest points, and can be written out as attributes to deform with later.",
        .grouping = PLUGIN_GROUP_GEOMETRY,
        .majorVersion = 1,
        .minorVersion = 0,
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
        .geoGroupKnob = kGeoPointDeformParamGroup,
        .geoGroupClasses = eGeoGroupClassPoints,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoPointDeform(node);
    }

    explicit GeoPointDeform(NodePtr node);

    virtual ~GeoPointDeform();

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

    GeoPointDeformParams readParams(double time,
                                    ViewSpec view) const;
    void updateEnabled();

    KnobStringWPtr _group;
    KnobDoubleWPtr _radius;
    KnobIntWPtr _minPoints;
    KnobIntWPtr _maxPoints;
    KnobChoiceWPtr _falloff;
    KnobStringWPtr _pieceAttribute;
    KnobBoolWPtr _rigidProjection;
    KnobBoolWPtr _enableMask;
    KnobDoubleWPtr _mask;
    KnobStringWPtr _maskAttribute;
    KnobChoiceWPtr _mode;
    KnobBoolWPtr _preSeparatePieces;
    KnobBoolWPtr _recomputeAffectedNormals;
    KnobStringWPtr _attributesToTransform;
    KnobBoolWPtr _deleteCaptureAttributes;
    GeoCaptureCache _captureCache;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoPointDeform_h
