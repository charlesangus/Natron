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

#ifndef Engine_Nodes_Geometry_GeoUVEdit_h
#define Engine_Nodes_Geometry_GeoUVEdit_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <map>
#include <mutex>
#include <span>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_GEOUVEDIT "GeoUVEdit"

#define kGeoUVEditParamUVAttribute "uvAttribute"
#define kGeoUVEditParamReset "reset"
#define kGeoUVEditParamEdits "edits"
#define kGeoUVEditParamEditedClass "editedClass"

NATRON_NAMESPACE_ENTER

/**
 * @brief The edits a GeoUVEdit holds: (du, dv) offsets added to the first two components of a uv
 * attribute, keyed by vertex number when the attribute is on vertices and by point number when it
 * is on points, with the class and the topology fingerprint of the input they were made on.
 * Numbers only name the same corners or points while the fingerprint is the same, so edits made
 * on other topology are not applied.
 **/
struct GeoUVEditData {
    // eGeoAttribClassVertex or eGeoAttribClassPoint.
    GeoAttribClassEnum attributeClass = eGeoAttribClassVertex;
    std::uint64_t topology = 0;
    std::map<GeoIndex, std::array<double, 2>> offsets;

    bool empty() const
    {
        return offsets.empty();
    }

    // Whether the edits apply to @p cls of @p detail: none are held, or the class and fingerprint are the recorded ones.
    bool matches(const GeoDetail& detail,
                 GeoAttribClassEnum cls) const;

    /**
     * @brief One line of ';'-separated records: the format version "1", the class and fingerprint
     * "<v|p> <16 hex digits>", then "<number> <du> <dv>" per edited element in ascending number.
     * Values are written in the shortest form that reads back exactly. No edits encode as "".
     **/
    std::string encode() const;

    // False with @p error set for text encode() could not have written.
    static bool decode(const std::string& text,
                       GeoUVEditData* data,
                       std::string* error);

    bool operator==(const GeoUVEditData&) const = default;
};

/** @brief Where a uv attribute name resolves on a detail. */
struct GeoUVEditTarget {
    bool found = false;
    // eGeoAttribClassVertex or eGeoAttribClassPoint; vertex when found is false.
    GeoAttribClassEnum attributeClass = eGeoAttribClassVertex;
};

/**
 * @brief Moves the uvs of its input by edits made in the viewer's UV view. Each edit offsets the
 * uv of one vertex, moving only that corner, or, when the chosen attribute is on points, of one
 * point, moving it in every face that shares the point. A second edit of an element adds to the
 * first.
 *
 * Edits are keyed by element number and carry a fingerprint of the input's topology. When the
 * input's topology or the attribute's class changes they are no longer applied: the input passes
 * through and the node warns. The edits stay stored, so reconnecting the input they were made on
 * applies them again.
 **/
class GeoUVEdit
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Source", .kind = eDataKindGeometry, .optional = false },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOUVEDIT,
        .label = "GeoUVEdit",
        .description = "Move uvs of the input geometry by dragging them in the viewer's UV view. "
                       "Edits on a vertex uv move one face corner; edits on a point uv move the point "
                       "in every face that shares it. Edits follow element numbers, so they are skipped "
                       "with a warning when the input's topology changes.",
        .grouping = PLUGIN_GROUP_GEOMETRY_MODIFY,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/GeoUVEdit.png",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoUVEdit(node);
    }

    explicit GeoUVEdit(NodePtr node);
    virtual ~GeoUVEdit();

    /**
     * @brief A hash of @p detail's point, vertex and primitive counts, each primitive's type and
     * vertex count, and the point number of every vertex. Editing uvs leaves it unchanged, so the
     * node's output has its input's fingerprint.
     **/
    static std::uint64_t topologyFingerprint(const GeoDetail& detail);

    /**
     * @brief Where @p name is on @p detail: on vertices when a float vertex attribute of 2 to 4
     * components has the name, else on points when a point one does, else not found.
     **/
    static GeoUVEditTarget resolveTarget(const GeoDetail& detail,
                                         const std::string& name);

    /**
     * @brief Applies @p data to @p name on the builder's detail. True, changing nothing, when there
     * are no edits. False, leaving the detail alone, with @p warning set, when the attribute is
     * missing or the edits were made on another class or topology.
     **/
    static bool apply(GeoDetailBuilder& builder,
                      const std::string& name,
                      const GeoUVEditData& data,
                      std::string* warning);

    /**
     * @brief Adds @p deltas[i] to the offset of @p elements[i], vertex or point numbers of class
     * @p cls in @p detail, recording the class and @p detail's fingerprint. @p detail is the
     * geometry the edits apply to, the node's input or output. A non-empty @p data made on another
     * class or topology is replaced, not added to. False, leaving @p data alone, when the spans
     * differ in length or a number is not an element of @p detail.
     **/
    static bool addOffsets(GeoUVEditData* data,
                           const GeoDetail& detail,
                           GeoAttribClassEnum cls,
                           std::span<const GeoIndex> elements,
                           std::span<const std::array<double, 2>> deltas);

    // As addOffsets(), but each listed element's offset becomes its delta; a zero delta removes it.
    static bool setOffsets(GeoUVEditData* data,
                           const GeoDetail& detail,
                           GeoAttribClassEnum cls,
                           std::span<const GeoIndex> elements,
                           std::span<const std::array<double, 2>> deltas);

    // The edits stored on the node; empty when its edits knob holds text decode() refuses.
    GeoUVEditData getEdits() const;

    /**
     * @brief Stores @p data as one undoable edit. Does nothing when @p data is what is stored.
     * Main thread.
     **/
    void writeEdits(const GeoUVEditData& data);

    /**
     * @brief addOffsets() or setOffsets() on the stored edits, then writeEdits(): one undoable
     * edit for the whole list. The class is where UV Attribute resolves on @p detail. False,
     * storing nothing, when the attribute is not on @p detail or addOffsets() refuses. Main thread.
     **/
    bool addDeltas(const GeoDetail& detail,
                   std::span<const GeoIndex> elements,
                   std::span<const std::array<double, 2>> deltas);
    bool setDeltas(const GeoDetail& detail,
                   std::span<const GeoIndex> elements,
                   std::span<const std::array<double, 2>> deltas);

    // The name UV Attribute holds.
    std::string getUVAttributeName() const;

    /**
     * @brief The class the last cook found UV Attribute on, which edits are keyed by. False before
     * a cook found the attribute.
     **/
    bool getEditedClass(GeoAttribClassEnum* cls) const;

    // The knob holding GeoUVEditData::encode()'s text, for a view that writes live drags itself.
    KnobStringPtr getEditsKnob() const;

    /**
     * @brief The detail the last cook output, or null before one. A cook the cache answers does
     * not run, so this can be an older output; compare topologyFingerprint() and the edits
     * before relying on its uvs.
     **/
    GeoDetailConstPtr getCookedOutput() const;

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

    bool editDeltas(const GeoDetail& detail,
                    std::span<const GeoIndex> elements,
                    std::span<const std::array<double, 2>> deltas,
                    bool add);

    // Fills UV Attribute's menu and Edited Class from what the last cook saw. Main thread.
    void refreshFromCook();

    KnobChoiceWPtr _uvAttribute;
    KnobButtonWPtr _reset;
    KnobStringWPtr _edits;
    KnobStringWPtr _editedClass;

    mutable std::mutex _cookMutex;
    std::vector<std::string> _cookNames;
    GeoUVEditTarget _cookTarget;
    GeoDetailConstPtr _cookOutput;
    bool _cookSeen = false;
    std::atomic<bool> _refreshPending { false };
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoUVEdit_h
