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

#ifndef Serialization_KnobSerialization_h
#define Serialization_KnobSerialization_h

#include "Global/Macros.h"

#include <list>
#include <map>
#include <optional>
#include <string>
#include <variant>
#include <vector>

#include "Serialization/CurveSerialization.h"
#include "Serialization/SerializationFwd.h"

// The knob, value and master class versions the XML writer stamps on what it writes.

NATRON_NAMESPACE_ENTER
namespace Serialization {

/**
 * @brief The static value of one knob dimension: the T of the Engine Knob<T> holding it.
 **/
typedef std::variant<bool, int, double, std::string> KnobValueSerialization;

/**
 * @brief Where one knob dimension is linked to: a knob of another node (or of a track of
 * another node). masterDimension is -1 when the link exists but is not meant to be saved.
 **/
struct KnobMasterSerialization {
    int masterDimension;
    std::string masterNodeName;
    std::string masterNodeNameFull;
    std::string masterTrackName;
    std::string masterKnobName;

    KnobMasterSerialization()
        : masterDimension(-1)
        , masterNodeName()
        , masterNodeNameFull()
        , masterTrackName()
        , masterKnobName()
    {
    }

    bool operator==(const KnobMasterSerialization&) const = default;
};

/**
 * @brief The two-way link group one knob dimension belongs to. The id is only meaningful within
 * what was saved together (a project, a clipboard, a preset): dimensions with the same id are
 * linked to each other again on load, never to anything else.
 **/
struct KnobLinkGroupSerialization {
    std::string id;

    // False when the dimension was unlinked and keeps its own value until re-linked.
    bool linked;

    // True when the dimension joined the group through a Linked Node.
    bool nodeLink;

    KnobLinkGroupSerialization()
        : id()
        , linked(true)
        , nodeLink(false)
    {
    }

    bool operator==(const KnobLinkGroupSerialization&) const = default;
};

/**
 * @brief A driver on one knob dimension: under a render context holding variable, the dimension
 * reads start + (end - start) * ease(t), t being the variable's value. easing is "linear",
 * "smooth" or "curve"; curve, the easing curve over [0, 1], is present only for "curve".
 **/
struct KnobDriverSerialization {
    std::string variable;
    double start;
    double end;
    std::string easing;
    std::optional<CurveSerialization> curve;

    // Present when start or end is keyed over time.
    std::optional<CurveSerialization> startCurve;
    std::optional<CurveSerialization> endCurve;

    KnobDriverSerialization()
        : variable()
        , start(0.)
        , end(1.)
        , easing()
        , curve()
        , startCurve()
        , endCurve()
    {
    }

    bool operator==(const KnobDriverSerialization&) const = default;
};

/**
 * @brief The saved state of one knob dimension.
 **/
struct KnobDimensionSerialization {
    bool enabled;

    // Present when the dimension is animated.
    std::optional<CurveSerialization> curve;

    // Present for knob types that hold a value of their own (not pages, groups, separators,
    // buttons or parametric knobs). defaultValue holds the same alternative as value.
    std::optional<KnobValueSerialization> value;
    std::optional<KnobValueSerialization> defaultValue;

    // Present when the dimension is linked to another knob.
    std::optional<KnobMasterSerialization> master;

    // Present when the dimension is in a two-way link group (Linked Nodes, Paste Link).
    std::optional<KnobLinkGroupSerialization> linkGroup;

    std::string expression;
    bool expressionHasReturnVariable;

    // Present when a driver sets the dimension from a render context variable.
    std::optional<KnobDriverSerialization> driver;

    KnobDimensionSerialization()
        : enabled(true)
        , curve()
        , value()
        , defaultValue()
        , master()
        , linkGroup()
        , expression()
        , expressionHasReturnVariable(false)
        , driver()
    {
    }

    bool operator==(const KnobDimensionSerialization&) const = default;
};

/**
 * @brief The menu entries of a choice knob and their help strings.
 **/
struct KnobChoiceExtraSerialization {
    std::vector<std::string> entries;
    std::vector<std::string> helpStrings;

    bool operator==(const KnobChoiceExtraSerialization&) const = default;
};

/**
 * @brief The range of an Int, Double or Color user knob.
 **/
struct KnobValueRangeSerialization {
    double minimum;
    double maximum;
    double displayMinimum;
    double displayMaximum;

    KnobValueRangeSerialization()
        : minimum(0.)
        , maximum(0.)
        , displayMinimum(0.)
        , displayMaximum(0.)
    {
    }

    bool operator==(const KnobValueRangeSerialization&) const = default;
};

/**
 * @brief Whether an input or output file user knob holds an image sequence.
 **/
struct KnobFileExtraSerialization {
    bool useSequences;

    KnobFileExtraSerialization()
        : useSequences(false)
    {
    }

    bool operator==(const KnobFileExtraSerialization&) const = default;
};

/**
 * @brief Whether a path user knob holds a list of paths.
 **/
struct KnobPathExtraSerialization {
    bool multiPath;

    KnobPathExtraSerialization()
        : multiPath(false)
    {
    }

    bool operator==(const KnobPathExtraSerialization&) const = default;
};

/**
 * @brief Whether a layer-select user knob shows per-channel buttons.
 **/
struct KnobLayerSelectExtraSerialization {
    bool withChannelButtons;

    KnobLayerSelectExtraSerialization()
        : withChannelButtons(false)
    {
    }

    bool operator==(const KnobLayerSelectExtraSerialization&) const = default;
};

/**
 * @brief How a String user knob displays its text.
 **/
struct KnobTextExtraSerialization {
    bool isLabel;
    bool isMultiLine;
    bool usesRichText;

    KnobTextExtraSerialization()
        : isLabel(false)
        , isMultiLine(false)
        , usesRichText(false)
    {
    }

    bool operator==(const KnobTextExtraSerialization&) const = default;
};

/**
 * @brief The curves of a Parametric user knob: one label and colour per curve, and the range of
 * the parametric axis.
 **/
struct KnobParametricExtraSerialization {
    std::vector<std::string> curveLabels;
    // Red, green and blue of each curve.
    std::vector<std::vector<double>> curveColors;
    double rangeMinimum;
    double rangeMaximum;

    KnobParametricExtraSerialization()
        : curveLabels()
        , curveColors()
        , rangeMinimum(0.)
        , rangeMaximum(1.)
    {
    }

    bool operator==(const KnobParametricExtraSerialization&) const = default;
};

/**
 * @brief The Python script a Button user knob runs when it is pressed.
 **/
struct KnobButtonExtraSerialization {
    std::string script;

    bool operator==(const KnobButtonExtraSerialization&) const = default;
};

/**
 * @brief The type-specific data of a knob. A choice knob always carries its entries; the
 * other alternatives are only filled for user knobs, the only ones whose definition is saved.
 **/
typedef std::variant<std::monostate,
                     KnobChoiceExtraSerialization,
                     KnobValueRangeSerialization,
                     KnobFileExtraSerialization,
                     KnobPathExtraSerialization,
                     KnobLayerSelectExtraSerialization,
                     KnobTextExtraSerialization,
                     KnobParametricExtraSerialization,
                     KnobButtonExtraSerialization>
    KnobExtraSerialization;

/**
 * @brief The properties of a user knob that are not part of its type-specific data and that
 * most knobs leave at their type's default. Each member holds that default unless the knob
 * differs from it.
 **/
struct KnobUserPropertiesSerialization {
    // Int and Double: the value is edited without a slider.
    bool sliderDisabled;
    // Int and Double of 4 dimensions: the value is a rectangle, x, y, width and height.
    bool isRectangle;
    // Double: the value is in canvas coordinates, scaled with the render scale.
    bool spatial;
    // Double: one ValueIsNormalizedEnum value per dimension, or none when no dimension holds a
    // normalized value.
    std::vector<int> valueIsNormalized;
    // String: how many text lines tall a multi-line field is at least, 0 to leave it to the layout.
    int preferredRows;
    // LayerSelect: whether None and All can be selected, and the name All shows, empty for "All".
    bool allowNone;
    bool allowAll;
    std::string allLabel;
    // Every type but Parametric, whose curve labels are its dimension names: one name per
    // dimension, or none when every dimension has the name its type gives it.
    std::vector<std::string> dimensionNames;
    // Int and Double: the step of each dimension, or none when every dimension steps by 1.
    std::vector<double> increments;
    // Double: the decimals each dimension shows, from 0 to maxDecimals, or none when every
    // dimension shows 2.
    std::vector<int> decimals;
    // A double holds 15 significant decimal digits.
    static constexpr int maxDecimals = 15;
    // Double: the value is shown as a grid of matrixRows x matrixColumns fields with a label beside
    // each row and over each column, or as usual when matrixRows is 0.
    int matrixRows;
    int matrixColumns;
    std::vector<std::string> matrixRowLabels;
    std::vector<std::string> matrixColumnLabels;
    // String: a KnobString::PrimPathHintEnum value, what dropping scene prims on the field puts in it.
    int primPathHint;
    // String: a multi-line field whose HTML text cannot be edited in the GUI.
    bool customHTMLText;
    // Int, Double and Color: one range per dimension when the dimensions' ranges differ, the
    // extra data holding the first one; none when every dimension has the extra data's range.
    // Parametric: one value range per curve, or none when every curve has the type's range.
    std::vector<KnobValueRangeSerialization> dimensionRanges;

    KnobUserPropertiesSerialization()
        : sliderDisabled(false)
        , isRectangle(false)
        , spatial(false)
        , valueIsNormalized()
        , preferredRows(0)
        , allowNone(false)
        , allowAll(false)
        , allLabel()
        , dimensionNames()
        , increments()
        , decimals()
        , matrixRows(0)
        , matrixColumns(0)
        , matrixRowLabels()
        , matrixColumnLabels()
        , primPathHint(0)
        , customHTMLText(false)
        , dimensionRanges()
    {
    }

    bool operator==(const KnobUserPropertiesSerialization&) const = default;
};

/**
 * @brief Plain-data equivalent of everything a project file saves for one knob.
 **/
struct KnobSerialization {
    // The knob's script name, as saved. Engine turns it into a script-friendly name when it is
    // given to a knob, see scriptFriendlyKnobName().
    std::string name;
    std::string typeName;
    int dimension;
    bool secret;

    // When set, the master of the first dimension is a knob this knob is an alias of.
    bool masterIsAlias;

    // One entry per dimension, or a single entry standing for every dimension of a
    // multi-dimensional knob whose dimensions are folded. The entry count is what the loaded
    // knob's fold state is restored from.
    std::vector<KnobDimensionSerialization> dimensions;

    // Takes precedence over the fold state implied by dimensions: a knob at its defaults saves
    // one dimension for all, yet still has to come back unfolded in rows.
    bool dimensionsInRows;

    // Present for parametric knobs only.
    std::optional<std::list<CurveSerialization>> parametricCurves;

    // Present for knobs whose string value can animate (String and InputFile knobs).
    std::optional<std::map<int, std::string>> stringAnimation;

    // Present for choice knobs: the ID of the selected entry, used to find it again when the
    // entries changed since the project was saved.
    std::optional<std::string> choiceOptionID;

    bool isUserKnob;
    std::string label;
    std::string tooltip;
    bool triggerNewLine;
    bool evaluatesOnChange;
    bool animationEnabled;
    bool isPersistent;
    KnobExtraSerialization extraData;

    // Present for two-dimensional Double user knobs only.
    std::optional<bool> useHostOverlayHandle;

    // Filled for user knobs only.
    KnobUserPropertiesSerialization userProperties;

    KnobSerialization()
        : name()
        , typeName()
        , dimension(0)
        , secret(false)
        , masterIsAlias(false)
        , dimensions()
        , dimensionsInRows(false)
        , parametricCurves()
        , stringAnimation()
        , choiceOptionID()
        , isUserKnob(false)
        , label()
        , tooltip()
        , triggerNewLine(false)
        , evaluatesOnChange(false)
        , animationEnabled(false)
        , isPersistent(false)
        , extraData()
        , useHostOverlayHandle()
        , userProperties()
    {
    }

    bool operator==(const KnobSerialization&) const = default;
};

struct GroupKnobChildSerialization;

/**
 * @brief The layout of a user page or user group knob: its definition and, in order, the user
 * knobs and nested groups it holds.
 **/
struct GroupKnobSerialization {
    std::string name;
    std::string label;
    std::string tooltip;
    bool secret;

    // Only meaningful for groups.
    bool isSetAsTab;
    bool isOpened;
    // Whether the group declares Reverse-Flow Variables, see KnobGroup::setAsRFVGroup().
    bool isRFVGroup;

    std::list<GroupKnobChildSerialization> children;

    GroupKnobSerialization();
};

/**
 * @brief One child of a user page or group: the nested group when isGroup is set, the regular
 * user knob otherwise.
 **/
struct GroupKnobChildSerialization {
    bool isGroup;
    KnobSerialization knob;
    GroupKnobSerialization group;

    GroupKnobChildSerialization()
        : isGroup(false)
        , knob()
        , group()
    {
    }
};

// Defined once GroupKnobChildSerialization is complete, which the children list needs.
inline GroupKnobSerialization::GroupKnobSerialization()
    : name()
    , label()
    , tooltip()
    , secret(false)
    , isSetAsTab(false)
    , isOpened(false)
    , isRFVGroup(false)
    , children()
{
}

inline bool operator==(const GroupKnobSerialization& a, const GroupKnobSerialization& b);

inline bool
operator==(const GroupKnobChildSerialization& a,
           const GroupKnobChildSerialization& b)
{
    return a.isGroup == b.isGroup && a.knob == b.knob && a.group == b.group;
}

inline bool
operator==(const GroupKnobSerialization& a,
           const GroupKnobSerialization& b)
{
    return a.name == b.name && a.label == b.label && a.tooltip == b.tooltip && a.secret == b.secret && a.isSetAsTab == b.isSetAsTab && a.isOpened == b.isOpened && a.isRFVGroup == b.isRFVGroup && a.children == b.children;
}

/**
 * @brief The Knob<T> value type a knob type name stands for.
 **/
enum KnobStorageTypeEnum {
    eKnobStorageTypeNone = 0,
    eKnobStorageTypeBool,
    eKnobStorageTypeInt,
    eKnobStorageTypeDouble,
    eKnobStorageTypeString
};

/**
 * @brief What loading needs to know about a knob type from its type name alone, since the
 * archive is read without any Engine knob at hand. The names are those Engine's knob classes
 * return from typeNameStatic().
 **/
struct KnobTypeTraits {
    // One of the knob types a project file can create.
    bool isKnown;

    KnobStorageTypeEnum storageType;

    // Each dimension saves a Value and Default of storageType.
    bool hasValue;

    // The string value can animate (String and InputFile knobs).
    bool hasStringAnimation;

    bool isInt;
    bool isBool;
    bool isDouble;
    bool isColor;
    bool isChoice;
    bool isString;
    bool isInputFile;
    bool isOutputFile;
    bool isPath;
    bool isParametric;
    bool isLayerSelect;

    KnobTypeTraits()
        : isKnown(false)
        , storageType(eKnobStorageTypeNone)
        , hasValue(false)
        , hasStringAnimation(false)
        , isInt(false)
        , isBool(false)
        , isDouble(false)
        , isColor(false)
        , isChoice(false)
        , isString(false)
        , isInputFile(false)
        , isOutputFile(false)
        , isPath(false)
        , isParametric(false)
        , isLayerSelect(false)
    {
    }
};

KnobTypeTraits getKnobTypeTraits(const std::string& typeName);

/**
 * @brief The name Engine gives a knob for a saved name (spaces become underscores, other
 * characters that are not alphanumeric are dropped, a leading digit and the Python keywords
 * "from" and "lambda" get a 'p' prefix).
 * Loading code that tested a knob's name after Engine renamed it needs the same conversion.
 **/
std::string scriptFriendlyKnobName(const std::string& name);

} // namespace Serialization
NATRON_NAMESPACE_EXIT

#endif // Serialization_KnobSerialization_h
