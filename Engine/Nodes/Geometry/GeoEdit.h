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

#ifndef Engine_Nodes_Geometry_GeoEdit_h
#define Engine_Nodes_Geometry_GeoEdit_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <map>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/GeoPacked.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_GEOEDIT "GeoEdit"

#define kGeoEditParamEdits "edits"
#define kGeoEditParamClearEdits "clearEdits"
#define kGeoEditParamTransformSpace "transformSpace"
#define kGeoEditParamLocalFrameMethod "localFrameMethod"
#define kGeoEditParamSoftRadius "softRadius"
#define kGeoEditParamFalloff "falloff"

NATRON_NAMESPACE_ENTER

struct GeoComponentSelection;

/**
 * @brief The edits a GeoEdit holds: offsets added to P of points and transforms multiplied into
 * packed primitives' transforms, keyed by point and primitive number in the input, with the
 * input's point and primitive counts when they were made. Numbers only name the same elements
 * while the counts are the same, so edits made on other counts are not applied.
 **/
struct GeoEditData {
    GeoIndex pointCount = 0;
    GeoIndex primitiveCount = 0;
    std::map<GeoIndex, std::array<double, 3>> pointOffsets;
    // Left-multiplied into the packed primitive's transform.
    std::map<GeoIndex, GeoMatrix4> primitiveTransforms;

    bool empty() const
    {
        return pointOffsets.empty() && primitiveTransforms.empty();
    }

    // Whether the edits apply to @p detail: none are held, or its counts are the recorded ones.
    bool matches(const GeoDetail& detail) const;

    /**
     * @brief One line of ';'-separated records: the format version "1", the counts
     * "<points> <primitives>", then "p <point> <dx> <dy> <dz>" per point and
     * "x <primitive> <16 values, row-major>" per packed primitive, in ascending number. Values
     * are written in the shortest form that reads back exactly. No edits encode as "".
     **/
    std::string encode() const;

    // False with @p error set for text encode() could not have written.
    static bool decode(const std::string& text,
                       GeoEditData* data,
                       std::string* error);

    bool operator==(const GeoEditData&) const = default;
};

/** @brief What a component selection drags: point numbers, and packed primitive numbers. */
struct GeoEditTargets {
    std::vector<GeoIndex> points;
    // How much of a drag each of points takes, in [0, 1]; empty when every point takes all of it.
    std::vector<double> pointWeights;
    std::vector<GeoIndex> packedPrimitives;

    bool empty() const
    {
        return points.empty() && packedPrimitives.empty();
    }

    double weight(std::size_t i) const
    {
        return (i < pointWeights.size()) ? pointWeights[i] : 1.;
    }
};

// The order of the choices of the Transform Space knob.
enum GeoEditSpaceEnum {
    eGeoEditSpaceGlobal = 0,
    eGeoEditSpaceLocalFrame,
    eGeoEditSpaceLocalFrameByConnectivity,
};

// The order of the choices of the Local Frame Method knob.
enum GeoEditFrameMethodEnum {
    eGeoEditFrameMethodComponent = 0,
    eGeoEditFrameMethodNormal,
    eGeoEditFrameMethodOrientedBoundingBox,
};

// The order of the choices of the Falloff knob.
enum GeoEditFalloffEnum {
    eGeoEditFalloffLinear = 0,
    eGeoEditFalloffQuadratic,
    eGeoEditFalloffCubic,
    eGeoEditFalloffMetaball,
};

/** @brief The values of GeoEdit's transform option knobs. */
struct GeoEditOptions {
    GeoEditSpaceEnum space = eGeoEditSpaceGlobal;
    GeoEditFrameMethodEnum frameMethod = eGeoEditFrameMethodComponent;
    double softRadius = 0.;
    GeoEditFalloffEnum falloff = eGeoEditFalloffLinear;

    bool operator==(const GeoEditOptions&) const = default;
};

/** @brief An origin and three orthonormal, right-handed axes in world space. */
struct GeoEditFrame {
    std::array<double, 3> origin { 0., 0., 0. };
    std::array<std::array<double, 3>, 3> axes { { { 1., 0., 0. }, { 0., 1., 0. }, { 0., 0., 1. } } };

    // Maps frame coordinates to world coordinates.
    GeoMatrix4 matrix() const;

    bool operator==(const GeoEditFrame&) const = default;
};

/** @brief Elements a drag moves together, and the frame the drag is made in. */
struct GeoEditIsland {
    GeoEditTargets targets;
    GeoEditFrame frame;
};

/**
 * @brief Offsets points and transforms packed primitives of its input by edits made in a 3D
 * view. Dragging points, edges or primitives picked on the geometry this node shows stores an
 * offset per point dragged (the ends of an edge, the points of a polygon or curve) and a
 * transform per packed primitive. A second drag adds to the first.
 *
 * Edits are keyed by element number, so they are only applied while the input has the point and
 * primitive counts it had when they were made; otherwise the input passes through and the node
 * warns. Pages no edit touches stay shared with the input. N, when the input has it on points,
 * vertices or primitives, is computed again from the edited polygons.
 **/
class GeoEdit
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Source", .kind = eDataKindGeometry, .optional = false },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOEDIT,
        .label = "GeoEdit",
        .description = "Move points, edges and primitives by dragging them in the 3D view. "
                       "View this node, pick points, edges or primitives, and drag the handles. "
                       "Edits follow element numbers, so they are skipped with a warning when "
                       "the input's point or primitive count changes.",
        .grouping = PLUGIN_GROUP_GEOMETRY_MODIFY,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/GeoEdit.png",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoEdit(node);
    }

    explicit GeoEdit(NodePtr node);
    virtual ~GeoEdit();

    /**
     * @brief Applies @p data to the builder's detail. False, leaving the detail alone, with
     * @p warning naming both counts, when the edits were made on other counts.
     **/
    static bool apply(GeoDetailBuilder& builder,
                      const GeoEditData& data,
                      std::string* warning);

    /**
     * @brief The points and packed primitives @p selection drags in @p detail: the points
     * picked, the ends of the edges picked, and for primitives picked, the packed ones whole and
     * the points of the others. Numbers not in the detail are dropped.
     **/
    static GeoEditTargets targets(const GeoDetail& detail,
                                  const GeoComponentSelection& selection);

    // The mean of the targets' points and packed primitives' bounds centres; false for none.
    static bool centre(const GeoDetail& detail,
                       const GeoEditTargets& targets,
                       std::array<double, 3>* centre);

    /**
     * @brief Adds a translation by @p delta of the targets, whatever their weights, to @p data,
     * recording @p detail's counts. @p detail must be geometry the edits apply to (see
     * GeoEditData::matches()), as shown with the edits already in @p data.
     **/
    static void translate(GeoEditData* data,
                          const GeoDetail& detail,
                          const GeoEditTargets& targets,
                          const std::array<double, 3>& delta);

    /**
     * @brief Adds @p delta, a world-space transform, of the targets to @p data, recording
     * @p detail's counts: each point moves by its weight times the move from P to delta·P, each
     * packed primitive's transform is left-multiplied by @p delta whatever the weights.
     **/
    static void transform(GeoEditData* data,
                          const GeoDetail& detail,
                          const GeoEditTargets& targets,
                          const GeoMatrix4& delta);

    /**
     * @brief The elements @p selection drags and their frames. Global and Local Frame give one
     * island, Local Frame by Connectivity one per connected piece the selection touches. The
     * island holding @p lead's first element comes first, so a handle drawn at its frame follows
     * the latest pick. A soft radius adds the points around each island, weighted by their
     * distance to its nearest selected point, leaving out those the falloff gives no weight.
     * Empty for a selection that drags nothing.
     **/
    static std::vector<GeoEditIsland> islands(const GeoDetail& detail,
                                              const GeoComponentSelection& selection,
                                              const GeoEditOptions& options,
                                              const GeoComponentSelection* lead = nullptr);

    /**
     * @brief The frame @p method gives the elements of @p selection, as a Local Frame island of
     * them has it. Component and Normal take Z from the elements' mean normal and, when the
     * geometry has an up point or primitive attribute, Y from the mean up turned perpendicular to
     * Z; without one, Component takes X from the elements' mean edge direction, or the world axis
     * furthest from Z, and Normal turns Y towards world Y. False, leaving @p frame on the world
     * axes, when no frame can be found.
     **/
    static bool localFrame(const GeoDetail& detail,
                           const GeoComponentSelection& selection,
                           GeoEditFrameMethodEnum method,
                           GeoEditFrame* frame);

    /**
     * @brief Adds @p worldDelta, made about @p handleFrame, to @p data for every island: each
     * island takes the same change expressed in its own frame.
     **/
    static void transformIslands(GeoEditData* data,
                                 const GeoDetail& detail,
                                 const std::vector<GeoEditIsland>& islands,
                                 const GeoEditFrame& handleFrame,
                                 const GeoMatrix4& worldDelta);

    /**
     * @brief The unit normal of each of the targets' points, in their order: N on points when
     * the detail has it, otherwise normals computed from the polygons; zero for a point without
     * one. Worked out for those points only, so a drag can keep them for its whole length.
     **/
    static std::vector<std::array<double, 3>> peakNormals(const GeoDetail& detail,
                                                          const GeoEditTargets& targets);

    /**
     * @brief Adds a move of each target point by its weight times @p amount along its normal in
     * @p normals, peakNormals()'s result for @p targets. Points with a zero normal and packed
     * primitives stay.
     **/
    static void peak(GeoEditData* data,
                     const GeoDetail& detail,
                     const GeoEditTargets& targets,
                     const std::vector<std::array<double, 3>>& normals,
                     double amount);

    // The weight of a point at @p t, its distance over the soft radius, in [0, 1].
    static double falloffWeight(GeoEditFalloffEnum falloff,
                                double t);

    // The knob holding GeoEditData::encode()'s text.
    KnobStringPtr getEditsKnob() const;

    GeoEditOptions getOptions() const;

    // The option knobs, which a viewer shows with its tools.
    std::vector<KnobIPtr> getOptionKnobs() const;

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum renderGeometry(const GeoRenderActionArgs& args,
                                      GeoDetailConstPtr* outputDetail,
                                      std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    KnobStringWPtr _edits;
    KnobButtonWPtr _clearEdits;
    KnobChoiceWPtr _transformSpace;
    KnobChoiceWPtr _localFrameMethod;
    KnobDoubleWPtr _softRadius;
    KnobChoiceWPtr _falloff;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoEdit_h
