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

#ifndef Engine_Nodes_Geometry_GeoAttribCreate_h
#define Engine_Nodes_Geometry_GeoAttribCreate_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/NativeEffectBase.h"
#include "Engine/Nodes/NativeKnobRepeat.h"

#define PLUGINID_NATRON_GEOATTRIBCREATE "GeoAttribCreate"

#define kGeoAttribCreateParamGroup "group"
#define kGeoAttribCreateParamGroupType "groupType"
#define kGeoAttribCreateParamEncodeInvalidNames "encodeInvalidAttributeNames"
#define kGeoAttribCreateParamCount "numberOfAttributes"

#define kGeoAttribCreateEntryEnable "enable"
#define kGeoAttribCreateEntryName "name"
#define kGeoAttribCreateEntryExisting "existingName"
#define kGeoAttribCreateEntryClass "class"
#define kGeoAttribCreateEntryType "type"
#define kGeoAttribCreateEntryQualifier "typeQualifier"
#define kGeoAttribCreateEntryPrecision "precision"
#define kGeoAttribCreateEntrySize "size"
#define kGeoAttribCreateEntryDefault "default"
#define kGeoAttribCreateEntryWriteValues "writeValues"
#define kGeoAttribCreateEntryValue "value"
#define kGeoAttribCreateEntryString "string"
#define kGeoAttribCreateEntryDictionary "dictionary"

NATRON_NAMESPACE_ENTER

/** @brief What happens when the input already has an attribute of the entry's name and class. */
enum GeoAttribCreateExistingEnum {
    // The existing attribute and the requested one are merged into one with the wider type, larger size and higher precision.
    eGeoAttribCreateExistingBetter = 0,
    eGeoAttribCreateExistingError,
    // The existing attribute is kept and the entry is skipped.
    eGeoAttribCreateExistingWarning,
    eGeoAttribCreateExistingReplace,
};

/** @brief Matches GeoAttribClassEnum. */
enum GeoAttribCreateClassEnum {
    eGeoAttribCreateClassPoint = 0,
    eGeoAttribCreateClassVertex,
    eGeoAttribCreateClassPrimitive,
    eGeoAttribCreateClassDetail,
};

enum GeoAttribCreateTypeEnum {
    eGeoAttribCreateTypeFloat = 0,
    eGeoAttribCreateTypeInteger,
    eGeoAttribCreateTypeVector,
    eGeoAttribCreateTypeString,
    eGeoAttribCreateTypeFloatArray,
    eGeoAttribCreateTypeIntegerArray,
    eGeoAttribCreateTypeStringArray,
    eGeoAttribCreateTypeDictionary,
    eGeoAttribCreateTypeDictionaryArray,
};

enum GeoAttribCreateQualifierEnum {
    eGeoAttribCreateQualifierGuess = 0,
    eGeoAttribCreateQualifierNone,
    eGeoAttribCreateQualifierPosition,
    eGeoAttribCreateQualifierVector,
    eGeoAttribCreateQualifierNormal,
    eGeoAttribCreateQualifierColor,
    eGeoAttribCreateQualifierQuaternion,
    eGeoAttribCreateQualifierMatrix,
    eGeoAttribCreateQualifierTextureCoord,
};

enum GeoAttribCreateGroupTypeEnum {
    eGeoAttribCreateGroupGuess = 0,
    eGeoAttribCreateGroupPoints,
    eGeoAttribCreateGroupVertices,
    eGeoAttribCreateGroupPrimitives,
};

/** @brief One attribute to create; the defaults are the knobs' defaults. */
struct GeoAttribCreateEntry {
    bool enable = true;
    std::string name = "attribute1";
    GeoAttribCreateExistingEnum existing = eGeoAttribCreateExistingBetter;
    GeoAttribCreateClassEnum cls = eGeoAttribCreateClassPoint;
    GeoAttribCreateTypeEnum type = eGeoAttribCreateTypeFloat;
    GeoAttribCreateQualifierEnum qualifier = eGeoAttribCreateQualifierGuess;
    bool precision64 = false;
    int size = 1;
    std::array<double, 4> defaultValue = { 0., 0., 0., 0. };
    bool writeValues = true;
    std::array<double, 4> value = { 0., 0., 0., 0. };
    std::string text;
    std::string dictionary = "{}";
};

struct GeoAttribCreateParams {
    std::string group;
    GeoAttribCreateGroupTypeEnum groupType = eGeoAttribCreateGroupGuess;
    bool encodeInvalidNames = false;
    std::vector<GeoAttribCreateEntry> entries;
};

/**
 * @brief Creates attributes with a constant default and a constant value for the elements of a group.
 *
 * Every entry reads the input, never the attributes earlier entries made, so two entries of one
 * name leave the later one's result. An entry's elements outside the group take the entry's
 * default; where the existing attribute is kept (Use the better type), its values outside the
 * group are kept. A group of another class than the attribute's is converted: to points, points
 * of the selected primitives or vertices; to vertices, the vertices of the selected points or
 * primitives; to primitives, those whose points or vertices are all selected. Only the pages the
 * values land in are written.
 **/
class GeoAttribCreate
    : public NativeEffectBase {
public:
    static constexpr InputSpec kInputs[] = {
        InputSpec { .label = "Source", .kind = eDataKindGeometry, .optional = false },
    };

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_GEOATTRIBCREATE,
        .label = "GeoAttribCreate",
        .description = "Create attributes on points, vertices, primitives or the whole geometry, with a default and a constant value for a group.",
        .grouping = PLUGIN_GROUP_GEOMETRY_MODIFY,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/GeoAttribCreate.png",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kInputs,
        .geoGroupKnob = kGeoAttribCreateParamGroup,
        .geoGroupClasses = eGeoGroupClassPoints | eGeoGroupClassPrimitives,
        .geoGroupTypeKnob = kGeoAttribCreateParamGroupType,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new GeoAttribCreate(node);
    }

    explicit GeoAttribCreate(NodePtr node);
    virtual ~GeoAttribCreate();

    /**
     * @brief False with @p error set when an entry fails: a malformed group, an invalid name, a
     * clash in Error mode, attributes that cannot be merged, a qualifier the type cannot carry or
     * invalid dictionary text. Skipped entries (Warning mode) add to @p warnings.
     **/
    static bool createAttributes(GeoDetailBuilder& builder,
                                 const GeoAttribCreateParams& params,
                                 std::string* error,
                                 std::vector<std::string>* warnings);

    /** @brief The type info a name carries when the qualifier is guessed; none for other names or sizes. */
    static GeoTypeInfoEnum guessTypeInfo(const std::string& name,
                                         int tupleSize);

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void onKnobsAboutToBeLoaded(const Serialization::NodeSerializationPtr& serialization) OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum renderGeometry(const GeoRenderActionArgs& args,
                                      GeoDetailConstPtr* outputDetail,
                                      std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    void updateVisibility();
    void updateEntryVisibility(int block);

    static RepeatedBlockSpec entrySpec();

    NativeKnobRepeat _entries;
    KnobStringWPtr _group;
    KnobChoiceWPtr _groupType;
    KnobBoolWPtr _encodeNames;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoAttribCreate_h
