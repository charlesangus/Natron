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

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Knob.h"

#include <algorithm> // min
#include <cassert>
#include <cmath>
#include <limits>
#include <list>
#include <map>
#include <optional>
#include <stdexcept>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <QDateTime>
#include <QString>

#include <ofxImageEffect.h>

#include <SequenceParsing.h>

#include "Serialization/KnobSerialization.h"
#include "Serialization/Yaml/KnobYaml.h"

#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/Curve.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobChannelSelect.h"
#include "Engine/KnobChannelSet.h"
#include "Engine/KnobColorWarpPins.h"
#include "Engine/KnobDriver.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobLayerCustomData.h"
#include "Engine/KnobLayerSelect.h"
#include "Engine/KnobLinkGroup.h"
#include "Engine/KnobShuffleMap.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Project.h"
#include "Engine/StringAnimationManager.h"
#include "Engine/TrackMarker.h"
#include "Engine/TrackerContext.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_ENTER

NATRON_NAMESPACE_ANONYMOUS_ENTER

/*
 * Loading applies a saved knob to a live one through the clone functions, which copy from
 * another knob without triggering the evaluation and instanceChanged notifications a
 * setValue() on a live knob would. So the saved data is first loaded into a knob that belongs
 * to no holder, then cloned from.
 */
KnobIPtr
createDetachedKnob(const std::string& typeName,
                   int dimension)
{
    KnobIPtr ret;

    if (typeName == KnobInt::typeNameStatic()) {
        ret = std::make_shared<KnobInt>((KnobHolder*)NULL, std::string(), dimension, false);
    } else if (typeName == KnobBool::typeNameStatic()) {
        ret = std::make_shared<KnobBool>((KnobHolder*)NULL, std::string(), dimension, false);
    } else if (typeName == KnobDouble::typeNameStatic()) {
        ret = std::make_shared<KnobDouble>((KnobHolder*)NULL, std::string(), dimension, false);
    } else if (typeName == KnobChoice::typeNameStatic()) {
        ret = std::make_shared<KnobChoice>((KnobHolder*)NULL, std::string(), dimension, false);
    } else if (typeName == KnobString::typeNameStatic()) {
        ret = std::make_shared<KnobString>((KnobHolder*)NULL, std::string(), dimension, false);
    } else if (typeName == KnobParametric::typeNameStatic()) {
        ret = std::make_shared<KnobParametric>((KnobHolder*)NULL, std::string(), dimension, false);
    } else if (typeName == KnobColor::typeNameStatic()) {
        ret = std::make_shared<KnobColor>((KnobHolder*)NULL, std::string(), dimension, false);
    } else if (typeName == KnobPath::typeNameStatic()) {
        ret = std::make_shared<KnobPath>((KnobHolder*)NULL, std::string(), dimension, false);
    } else if (typeName == KnobLayers::typeNameStatic()) {
        ret = std::make_shared<KnobLayers>((KnobHolder*)NULL, std::string(), dimension, false);
    } else if (typeName == KnobRowTable::typeNameStatic()) {
        ret = std::make_shared<KnobRowTable>((KnobHolder*)NULL, std::string(), dimension, false);
    } else if (typeName == KnobRenderVars::typeNameStatic()) {
        ret = std::make_shared<KnobRenderVars>((KnobHolder*)NULL, std::string(), dimension, false);
    } else if (typeName == KnobCoatings::typeNameStatic()) {
        ret = std::make_shared<KnobCoatings>((KnobHolder*)NULL, std::string(), dimension, false);
    } else if (typeName == KnobAttributeRules::typeNameStatic()) {
        ret = std::make_shared<KnobAttributeRules>((KnobHolder*)NULL, std::string(), dimension, false);
    } else if (typeName == KnobChannelSet::typeNameStatic()) {
        ret = std::make_shared<KnobChannelSet>((KnobHolder*)NULL, std::string(), dimension, false);
    } else if (typeName == KnobLayerSelect::typeNameStatic()) {
        ret = std::make_shared<KnobLayerSelect>((KnobHolder*)NULL, std::string(), dimension, false);
    } else if (typeName == KnobChannelSelect::typeNameStatic()) {
        ret = std::make_shared<KnobChannelSelect>((KnobHolder*)NULL, std::string(), dimension, false);
    } else if (typeName == KnobShuffleMap::typeNameStatic()) {
        ret = std::make_shared<KnobShuffleMap>((KnobHolder*)NULL, std::string(), dimension, false);
    } else if (typeName == KnobLayerCustomData::typeNameStatic()) {
        ret = std::make_shared<KnobLayerCustomData>((KnobHolder*)NULL, std::string(), dimension, false);
    } else if (typeName == KnobColorWarpPins::typeNameStatic()) {
        ret = std::make_shared<KnobColorWarpPins>((KnobHolder*)NULL, std::string(), dimension, false);
    } else if (typeName == KnobFile::typeNameStatic()) {
        ret = std::make_shared<KnobFile>((KnobHolder*)NULL, std::string(), dimension, false);
    } else if (typeName == KnobOutputFile::typeNameStatic()) {
        ret = std::make_shared<KnobOutputFile>((KnobHolder*)NULL, std::string(), dimension, false);
    } else if (typeName == KnobButton::typeNameStatic()) {
        ret = std::make_shared<KnobButton>((KnobHolder*)NULL, std::string(), dimension, false);
    } else if (typeName == KnobSeparator::typeNameStatic()) {
        ret = std::make_shared<KnobSeparator>((KnobHolder*)NULL, std::string(), dimension, false);
    } else if (typeName == KnobGroup::typeNameStatic()) {
        ret = std::make_shared<KnobGroup>((KnobHolder*)NULL, std::string(), dimension, false);
    } else if (typeName == KnobPage::typeNameStatic()) {
        ret = std::make_shared<KnobPage>((KnobHolder*)NULL, std::string(), dimension, false);
    }

    if (ret) {
        ret->populate();
    }

    return ret;
}

template <typename T>
const T*
getSerializedValue(const std::optional<Serialization::KnobValueSerialization>& value)
{
    if (!value) {
        return NULL;
    }

    return std::get_if<T>(&(*value));
}

template <typename T>
void
loadDetachedKnobValue(Knob<T>* knob,
                      const Serialization::KnobDimensionSerialization& dimensionData,
                      int dimension,
                      ViewSpec view)
{
    const T* value = getSerializedValue<T>(dimensionData.value);
    if (value) {
        knob->setValue(*value, view, dimension);
    }
    const T* defaultValue = getSerializedValue<T>(dimensionData.defaultValue);
    if (defaultValue) {
        knob->setDefaultValueWithoutApplying(*defaultValue, dimension);
    }
}

void
loadDetachedKnob(const Serialization::KnobSerialization& serialization,
                 const KnobIPtr& knob)
{
    knob->setName(serialization.name);
    knob->setSecret(serialization.secret);

    KnobIntBase* isInt = dynamic_cast<KnobIntBase*>(knob.get());
    KnobBoolBase* isBool = dynamic_cast<KnobBoolBase*>(knob.get());
    KnobDoubleBase* isDouble = dynamic_cast<KnobDoubleBase*>(knob.get());
    KnobChoice* isChoice = dynamic_cast<KnobChoice*>(knob.get());
    KnobStringBase* isString = dynamic_cast<KnobStringBase*>(knob.get());
    KnobFile* isFile = dynamic_cast<KnobFile*>(knob.get());
    KnobParametric* isParametric = dynamic_cast<KnobParametric*>(knob.get());
    KnobPage* isPage = dynamic_cast<KnobPage*>(knob.get());
    KnobGroup* isGroup = dynamic_cast<KnobGroup*>(knob.get());
    KnobSeparator* isSeparator = dynamic_cast<KnobSeparator*>(knob.get());
    KnobButton* isButton = dynamic_cast<KnobButton*>(knob.get());
    AnimatingKnobStringHelper* isStringAnimated = dynamic_cast<AnimatingKnobStringHelper*>(knob.get());
    KnobLayerSelect* isLayerSelect = dynamic_cast<KnobLayerSelect*>(knob.get());

    // Input image files no longer hold keyframes: the Reader's file parameter (whose script name
    // is kOfxImageEffectFileParamName, see kOfxImageEffectContextReader) turns the frame of its
    // last saved keyframe back into a sequence pattern instead.
    const bool isReaderFileParam = isFile && (isFile->getName() == kOfxImageEffectFileParamName);

    const int savedDimensionCount = (int)serialization.dimensions.size();
    const bool oneDimensionForAll = (savedDimensionCount == 1) && (knob->getDimension() > 1);
    const int dimensionCount = oneDimensionForAll ? knob->getDimension() : std::min(knob->getDimension(), savedDimensionCount);
    for (int i = 0; i < dimensionCount; ++i) {
        const Serialization::KnobDimensionSerialization& dimensionData = serialization.dimensions[oneDimensionForAll ? 0 : i];

        knob->setEnabled(i, dimensionData.enabled);

        bool convertOldFileKeyframesToPattern = false;
        if (dimensionData.curve) {
            Curve curve;
            curve.fromSerialization(*dimensionData.curve);
            convertOldFileKeyframesToPattern = isReaderFileParam;
            if (!convertOldFileKeyframesToPattern) {
                CurvePtr knobCurve = knob->getCurve(ViewIdx(0), i);
                if (knobCurve) {
                    knobCurve->clone(curve);
                }
            }
        }

        if (isInt && !isChoice) {
            loadDetachedKnobValue<int>(isInt, dimensionData, i, ViewSpec::all());
        } else if (isBool && !isGroup && !isPage && !isSeparator && !isButton) {
            loadDetachedKnobValue<bool>(isBool, dimensionData, i, ViewSpec::all());
        } else if (isDouble && !isParametric) {
            loadDetachedKnobValue<double>(isDouble, dimensionData, i, ViewSpec::all());
        } else if (isChoice) {
            loadDetachedKnobValue<int>(isChoice, dimensionData, i, ViewIdx(0));
        } else if (isString && !isFile) {
            loadDetachedKnobValue<std::string>(isString, dimensionData, i, ViewIdx(0));
        } else if (isFile) {
            const std::string* savedValue = getSerializedValue<std::string>(dimensionData.value);
            if (savedValue) {
                std::string value = *savedValue;
                if (convertOldFileKeyframesToPattern) {
                    SequenceParsing::FileNameContent content(value);
                    content.generatePatternWithFrameNumberAtIndex(content.getPotentialFrameNumbersCount() - 1,
                                                                  content.getLeadingZeroes() + 1,
                                                                  &value);
                }
                isFile->setValue(value, ViewIdx(0), i);
            }
            const std::string* defaultValue = getSerializedValue<std::string>(dimensionData.defaultValue);
            if (defaultValue) {
                isFile->setDefaultValueWithoutApplying(*defaultValue, i);
            }
        }
    }

    if (isParametric) {
        if (serialization.parametricCurves) {
            std::list<Curve> curves;
            for (std::list<Serialization::CurveSerialization>::const_iterator it = serialization.parametricCurves->begin(); it != serialization.parametricCurves->end(); ++it) {
                Curve curve;
                curve.fromSerialization(*it);
                curves.push_back(curve);
            }
            isParametric->loadParametricCurves(curves);
        }
    } else if (isStringAnimated) {
        if (serialization.stringAnimation && !isReaderFileParam) {
            isStringAnimated->loadAnimation(*serialization.stringAnimation);
        }
    }

    if (serialization.isUserKnob && isLayerSelect) {
        const Serialization::KnobLayerSelectExtraSerialization* layerSelectData = std::get_if<Serialization::KnobLayerSelectExtraSerialization>(&serialization.extraData);
        isLayerSelect->setWithChannelButtons(layerSelectData ? layerSelectData->withChannelButtons : false);
    }
} // loadDetachedKnob

void
restoreChoiceFromDetachedKnob(KnobChoice* knob,
                              const KnobIPtr& serializedKnob,
                              const Serialization::KnobSerialization& serialization)
{
    KnobChoice* choiceSerialized = dynamic_cast<KnobChoice*>(serializedKnob.get());
    if (!choiceSerialized || !serialization.choiceOptionID) {
        return;
    }
    const std::string& optionID = *serialization.choiceOptionID;
    int id = knob->choiceRestorationId(choiceSerialized, optionID);
    knob->choiceRestoration(choiceSerialized, optionID, id);
}

void
fillMasterSerialization(const std::pair<int, KnobIPtr>& master,
                        Serialization::KnobMasterSerialization* masterData)
{
    masterData->masterDimension = master.first;
    NamedKnobHolder* holder = dynamic_cast<NamedKnobHolder*>(master.second->getHolder());
    assert(holder);

    TrackMarker* isMarker = dynamic_cast<TrackMarker*>(holder);
    if (isMarker) {
        masterData->masterTrackName = isMarker->getScriptName_mt_safe();
        masterData->masterNodeNameFull = isMarker->getContext()->getNode()->getFullyQualifiedName();
        masterData->masterNodeName = isMarker->getContext()->getNode()->getScriptName_mt_safe();
    } else {
        masterData->masterNodeNameFull = holder ? holder->getFullyQualifiedName() : "";
        masterData->masterNodeName = holder ? holder->getScriptName_mt_safe() : "";
    }
    masterData->masterKnobName = master.second->getName();
}

/*
 * The id a link group is saved under. With a member on the project it is the lowest
 * "@project.knob.dimension" among those: a project knob is never copied or renamed by a paste, so a
 * pasted copy finds the group again through it. Otherwise it is the lowest "node.knob.dimension" or
 * "node/track.knob.dimension" among its members on active nodes and their tracks. Every member saved
 * at the same time gets the same id, and two groups never share one, since a knob dimension is in one
 * group at most, project knob names and active node names are unique, as are the script names of a
 * tracker's tracks, and no node name is the project owner.
 */
std::string
linkGroupSerializationId(const KnobLinkGroup& group)
{
    std::string id;
    std::string projectId;
    std::vector<KnobLinkGroup::Member> members = group.getMembers();

    for (std::vector<KnobLinkGroup::Member>::const_iterator it = members.begin(); it != members.end(); ++it) {
        KnobIPtr knob = it->knob.lock();
        KnobHolder* holder = knob ? knob->getHolder() : 0;
        if (dynamic_cast<Project*>(holder)) {
            const std::string name = std::string(kKnobLinkGroupProjectOwner) + '.' + knob->getName() + '.' + std::to_string(it->dimension);
            if (projectId.empty() || (name < projectId)) {
                projectId = name;
            }
            continue;
        }
        NodePtr node;
        std::string track;
        if (EffectInstance* effect = dynamic_cast<EffectInstance*>(holder)) {
            node = effect->getNode();
        } else if (TrackMarker* marker = dynamic_cast<TrackMarker*>(holder)) {
            // The tracker saves its tracks under its own lock, so the track is not looked up in it here.
            TrackerContextPtr context = marker->getContext();
            if (context) {
                node = context->getNode();
                track = marker->getScriptName_mt_safe();
            }
        }
        if (!node || !node->isActivated()) {
            continue;
        }
        // '/' is never part of a script name, so a track's id cannot be taken for a node's.
        const std::string owner = track.empty() ? node->getFullyQualifiedName() : node->getFullyQualifiedName() + '/' + track;
        const std::string name = owner + '.' + knob->getName() + '.' + std::to_string(it->dimension);
        if (id.empty() || (name < id)) {
            id = name;
        }
    }

    return projectId.empty() ? id : projectId;
}

bool
canFoldDimensions(const KnobI* knob)
{
    if (knob->getDimension() < 2) {
        return false;
    }
    if (dynamic_cast<const KnobChoice*>(knob) || dynamic_cast<const KnobParametric*>(knob)) {
        return false;
    }

    return dynamic_cast<const KnobIntBase*>(knob) || dynamic_cast<const KnobDoubleBase*>(knob);
}

// The start state KnobGuiValue::createWidget gives a knob no GUI, user or project has set the
// fold state of yet, when every dimension holds the same value and curve.
bool
areDimensionsFoldedByDefault(const KnobI* knob)
{
    if (dynamic_cast<const KnobColor*>(knob)) {
        return true;
    }
    const KnobDouble* isDouble = dynamic_cast<const KnobDouble*>(knob);

    return isDouble && isDouble->isAutoFoldDimensionsEnabled();
}

bool
areDimensionsFolded(const KnobI* knob)
{
    if (knob->hasDimensionsFoldState() && !DefaultFoldStateSerializationScope::isActive()) {
        return !knob->getDimensionsUnfoldedInGui();
    }

    return areDimensionsFoldedByDefault(knob);
}

// Loading gives the one saved dimension to every dimension, so it may only stand for them when
// that loses nothing: defaults included, since loading clones those too, and with no link, link
// group or expression, which are restored per dimension.
bool
canSaveOneDimensionForAll(const KnobI* knob,
                          const Serialization::KnobSerialization& serialization,
                          bool folded)
{
    if (!folded || !canFoldDimensions(knob) || serialization.masterIsAlias || ((int)serialization.dimensions.size() != knob->getDimension())) {
        return false;
    }
    const Serialization::KnobDimensionSerialization& first = serialization.dimensions.front();
    if (first.master || first.linkGroup || !first.expression.empty() || first.driver) {
        return false;
    }
    for (std::size_t i = 1; i < serialization.dimensions.size(); ++i) {
        if (!(serialization.dimensions[i] == first)) {
            return false;
        }
    }

    return true;
}

bool
hasSavedDefaultValues(const Serialization::KnobSerialization& serialization)
{
    for (std::size_t i = 0; i < serialization.dimensions.size(); ++i) {
        if (serialization.dimensions[i].defaultValue) {
            return true;
        }
    }

    return false;
}

void
restoreDimensionsFoldState(KnobI* knob,
                           const Serialization::KnobSerialization& serialization)
{
    if (!canFoldDimensions(knob)) {
        return;
    }
    // Rows are saved as a flag of their own, which a knob left at its defaults may carry alone.
    if (serialization.dimensionsInRows) {
        knob->restoreDimensionsUnfoldedInGui(true, true);

        return;
    }
    if ((serialization.dimension < 2) || serialization.dimensions.empty()) {
        return;
    }
    knob->restoreDimensionsUnfoldedInGui(serialization.dimensions.size() > 1, false);
}

template <class K>
std::shared_ptr<K>
createOrReuseUserKnob(KnobHolder* holder,
                      const Serialization::KnobSerialization& serialization,
                      const KnobIPtr& existingKnob)
{
    if (existingKnob) {
        return std::dynamic_pointer_cast<K>(existingKnob);
    }

    return AppManager::createKnob<K>(holder, serialization.label, serialization.dimension, false);
}

// Out-of-range doubles cast to int are undefined behaviour.
int
clampToInt(double value)
{
    return (int)std::max((double)std::numeric_limits<int>::min(), std::min((double)std::numeric_limits<int>::max(), value));
}

template <typename T>
T
rangeValue(double value)
{
    if constexpr (std::is_same<T, int>::value) {
        return clampToInt(value);
    } else {
        return static_cast<T>(value);
    }
}

template <typename T, class K>
void
applyUserKnobRange(K* knob,
                   const Serialization::KnobSerialization& serialization)
{
    const Serialization::KnobValueRangeSerialization* range = std::get_if<Serialization::KnobValueRangeSerialization>(&serialization.extraData);
    const std::vector<Serialization::KnobValueRangeSerialization>& ranges = serialization.userProperties.dimensionRanges;
    if (!range && ranges.empty()) {
        return;
    }
    std::vector<T> minimums, maximums, displayMinimums, displayMaximums;
    for (int i = 0; i < knob->getDimension(); ++i) {
        const Serialization::KnobValueRangeSerialization* dimensionRange = (i < (int)ranges.size()) ? &ranges[i] : range;
        if (dimensionRange) {
            minimums.push_back(rangeValue<T>(dimensionRange->minimum));
            maximums.push_back(rangeValue<T>(dimensionRange->maximum));
            displayMinimums.push_back(rangeValue<T>(dimensionRange->displayMinimum));
            displayMaximums.push_back(rangeValue<T>(dimensionRange->displayMaximum));
        } else {
            minimums.push_back(knob->getMinimum(i));
            maximums.push_back(knob->getMaximum(i));
            displayMinimums.push_back(knob->getDisplayMinimum(i));
            displayMaximums.push_back(knob->getDisplayMaximum(i));
        }
    }
    knob->setMinimumsAndMaximums(minimums, maximums);
    knob->setDisplayMinimumsAndMaximums(displayMinimums, displayMaximums);
}

template <typename T>
Serialization::KnobValueRangeSerialization
userKnobRangeOf(const Knob<T>& knob,
                int dimension)
{
    Serialization::KnobValueRangeSerialization range;
    range.minimum = knob.getMinimum(dimension);
    range.maximum = knob.getMaximum(dimension);
    range.displayMinimum = knob.getDisplayMinimum(dimension);
    range.displayMaximum = knob.getDisplayMaximum(dimension);

    return range;
}

template <typename T>
std::vector<Serialization::KnobValueRangeSerialization>
userKnobRangesOf(const Knob<T>& knob)
{
    std::vector<Serialization::KnobValueRangeSerialization> ranges;
    for (int i = 0; i < knob.getDimension(); ++i) {
        ranges.push_back(userKnobRangeOf(knob, i));
    }

    return ranges;
}

bool
rangesDiffer(const std::vector<Serialization::KnobValueRangeSerialization>& ranges,
             const Serialization::KnobValueRangeSerialization& reference)
{
    for (const Serialization::KnobValueRangeSerialization& range : ranges) {
        if (!(range == reference)) {
            return true;
        }
    }

    return false;
}

template <typename T>
std::vector<double>
nonDefaultIncrements(const std::vector<T>& increments)
{
    for (T increment : increments) {
        if (increment != T(1)) {
            return std::vector<double>(increments.begin(), increments.end());
        }
    }

    return std::vector<double>();
}

void
applyUserProperties(KnobI* knob,
                    const Serialization::KnobUserPropertiesSerialization& properties)
{
    if (KnobInt* isInt = dynamic_cast<KnobInt*>(knob)) {
        if (properties.isRectangle) {
            isInt->setAsRectangle();
        }
        if (properties.sliderDisabled) {
            isInt->disableSlider();
        }
        for (int i = 0; i < isInt->getDimension(); ++i) {
            isInt->setIncrement((i < (int)properties.increments.size()) ? clampToInt(std::round(properties.increments[i])) : 1, i);
        }
    } else if (KnobDouble* isDouble = dynamic_cast<KnobDouble*>(knob)) {
        if (properties.isRectangle) {
            isDouble->setAsRectangle();
        }
        if (properties.sliderDisabled) {
            isDouble->disableSlider();
        }
        isDouble->setSpatial(properties.spatial);
        for (int i = 0; i < isDouble->getDimension(); ++i) {
            const int state = (i < (int)properties.valueIsNormalized.size()) ? properties.valueIsNormalized[i] : (int)eValueIsNormalizedNone;
            const bool known = (state == (int)eValueIsNormalizedX) || (state == (int)eValueIsNormalizedY);
            isDouble->setValueIsNormalized(i, known ? (ValueIsNormalizedEnum)state : eValueIsNormalizedNone);
        }
        for (int i = 0; i < isDouble->getDimension(); ++i) {
            isDouble->setIncrement((i < (int)properties.increments.size()) ? properties.increments[i] : 1., i);
            isDouble->setDecimals((i < (int)properties.decimals.size()) ? properties.decimals[i] : 2, i);
        }
        if (properties.matrixRows > 0) {
            isDouble->setMatrixDisplay(properties.matrixRows, properties.matrixColumns, properties.matrixRowLabels, properties.matrixColumnLabels);
        }
    } else if (KnobString* isString = dynamic_cast<KnobString*>(knob)) {
        isString->setPreferredRows(properties.preferredRows);
        const int hint = properties.primPathHint;
        const bool knownHint = (hint == (int)KnobString::ePrimPathHintPath) || (hint == (int)KnobString::ePrimPathHintPattern);
        isString->setPrimPathHint(knownHint ? (KnobString::PrimPathHintEnum)hint : KnobString::ePrimPathHintNone);
        isString->setAsCustomHTMLText(properties.customHTMLText);
    } else if (KnobLayerSelect* isLayerSelect = dynamic_cast<KnobLayerSelect*>(knob)) {
        isLayerSelect->setAllowNone(properties.allowNone);
        isLayerSelect->setAllowAll(properties.allowAll);
        isLayerSelect->setAllLabel(properties.allLabel);
    }
    if (!dynamic_cast<KnobParametric*>(knob)) {
        for (int i = 0; (i < knob->getDimension()) && (i < (int)properties.dimensionNames.size()); ++i) {
            knob->setDimensionName(i, properties.dimensionNames[i]);
        }
    }
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

void
userKnobExtraToSerialization(KnobI& knob,
                             Serialization::KnobSerialization* serialization)
{
    KnobString* isString = dynamic_cast<KnobString*>(&knob);
    KnobDouble* isDouble = dynamic_cast<KnobDouble*>(&knob);
    KnobInt* isIntKnob = dynamic_cast<KnobInt*>(&knob);
    KnobColor* isColor = dynamic_cast<KnobColor*>(&knob);
    KnobFile* isFile = dynamic_cast<KnobFile*>(&knob);
    KnobOutputFile* isOutputFile = dynamic_cast<KnobOutputFile*>(&knob);
    KnobPath* isPath = dynamic_cast<KnobPath*>(&knob);
    KnobLayerSelect* isLayerSelect = dynamic_cast<KnobLayerSelect*>(&knob);
    KnobChannelSet* isChannelSet = dynamic_cast<KnobChannelSet*>(&knob);
    KnobParametric* isParametricKnob = dynamic_cast<KnobParametric*>(&knob);
    KnobButton* isButton = dynamic_cast<KnobButton*>(&knob);

    if (isString) {
        Serialization::KnobTextExtraSerialization textData;
        textData.isLabel = isString->isLabel();
        textData.isMultiLine = isString->isMultiLine();
        textData.usesRichText = isString->usesRichText();
        serialization->extraData = textData;
    } else if (isDouble || isIntKnob || isColor) {
        Serialization::KnobValueRangeSerialization rangeData;
        if (isDouble) {
            rangeData.minimum = isDouble->getMinimum();
            rangeData.maximum = isDouble->getMaximum();
            rangeData.displayMinimum = isDouble->getDisplayMinimum();
            rangeData.displayMaximum = isDouble->getDisplayMaximum();
        } else if (isIntKnob) {
            rangeData.minimum = isIntKnob->getMinimum();
            rangeData.maximum = isIntKnob->getMaximum();
            rangeData.displayMinimum = isIntKnob->getDisplayMinimum();
            rangeData.displayMaximum = isIntKnob->getDisplayMaximum();
        } else {
            rangeData.minimum = isColor->getMinimum();
            rangeData.maximum = isColor->getMaximum();
            rangeData.displayMinimum = isColor->getDisplayMinimum();
            rangeData.displayMaximum = isColor->getDisplayMaximum();
        }
        serialization->extraData = rangeData;
    } else if (isFile || isOutputFile) {
        Serialization::KnobFileExtraSerialization fileData;
        fileData.useSequences = isFile ? isFile->isInputImageFile() : isOutputFile->isOutputImageFile();
        serialization->extraData = fileData;
    } else if (isPath) {
        Serialization::KnobPathExtraSerialization pathData;
        pathData.multiPath = isPath->isMultiPath();
        serialization->extraData = pathData;
    } else if (isLayerSelect) {
        Serialization::KnobLayerSelectExtraSerialization layerSelectData;
        layerSelectData.withChannelButtons = isLayerSelect->getWithChannelButtons();
        serialization->extraData = layerSelectData;
    } else if (isChannelSet) {
        Serialization::KnobLayerSelectExtraSerialization channelButtonsData;
        channelButtonsData.withChannelButtons = isChannelSet->getWithChannelButtons();
        serialization->extraData = channelButtonsData;
    } else if (isParametricKnob) {
        Serialization::KnobParametricExtraSerialization parametricData;
        for (int i = 0; i < knob.getDimension(); ++i) {
            parametricData.curveLabels.push_back(knob.getDimensionName(i));
            std::vector<double> color(3);
            isParametricKnob->getCurveColor(i, &color[0], &color[1], &color[2]);
            parametricData.curveColors.push_back(color);
        }
        const std::pair<double, double> range = isParametricKnob->getParametricRange();
        parametricData.rangeMinimum = range.first;
        parametricData.rangeMaximum = range.second;
        serialization->extraData = parametricData;
    } else if (isButton) {
        Serialization::KnobButtonExtraSerialization buttonData;
        buttonData.script = isButton->getScript();
        serialization->extraData = buttonData;
    }

    if (isDouble && (knob.getDimension() == 2)) {
        serialization->useHostOverlayHandle = isDouble->getHasHostOverlayHandle();
    }

    Serialization::KnobUserPropertiesSerialization& properties = serialization->userProperties;
    properties = Serialization::KnobUserPropertiesSerialization();
    std::vector<Serialization::KnobValueRangeSerialization> ranges;
    if (isIntKnob) {
        ranges = userKnobRangesOf(*isIntKnob);
    } else if (isDouble) {
        ranges = userKnobRangesOf(*isDouble);
    } else if (isColor) {
        ranges = userKnobRangesOf(*isColor);
    }
    if (!ranges.empty() && rangesDiffer(ranges, ranges.front())) {
        properties.dimensionRanges = ranges;
    }
    if (isParametricKnob) {
        Serialization::KnobValueRangeSerialization unbounded;
        unbounded.minimum = std::numeric_limits<double>::lowest();
        unbounded.maximum = std::numeric_limits<double>::max();
        unbounded.displayMinimum = std::numeric_limits<double>::lowest();
        unbounded.displayMaximum = std::numeric_limits<double>::max();
        const std::vector<Serialization::KnobValueRangeSerialization> curveRanges = userKnobRangesOf(*isParametricKnob);
        if (rangesDiffer(curveRanges, unbounded)) {
            properties.dimensionRanges = curveRanges;
        }
    }
    if (isIntKnob) {
        properties.isRectangle = isIntKnob->isRectangle();
        properties.sliderDisabled = isIntKnob->isSliderDisabled() && !properties.isRectangle;
        properties.increments = nonDefaultIncrements(isIntKnob->getIncrements());
    } else if (isDouble) {
        properties.isRectangle = isDouble->isRectangle();
        properties.sliderDisabled = isDouble->isSliderDisabled();
        properties.spatial = isDouble->getIsSpatial();
        bool hasNormalized = false;
        for (int i = 0; i < knob.getDimension(); ++i) {
            hasNormalized = hasNormalized || (isDouble->getValueIsNormalized(i) != eValueIsNormalizedNone);
        }
        if (hasNormalized) {
            for (int i = 0; i < knob.getDimension(); ++i) {
                properties.valueIsNormalized.push_back((int)isDouble->getValueIsNormalized(i));
            }
        }
        properties.increments = nonDefaultIncrements(isDouble->getIncrements());
        const std::vector<int>& decimals = isDouble->getDecimals();
        for (int decimal : decimals) {
            if (decimal != 2) {
                // setDecimals() takes any count, and the reader rejects one it cannot show.
                for (int shown : decimals) {
                    properties.decimals.push_back(std::max(0, std::min(Serialization::KnobUserPropertiesSerialization::maxDecimals, shown)));
                }
                break;
            }
        }
        if (isDouble->isMatrixDisplay()) {
            properties.matrixRows = isDouble->getMatrixRows();
            properties.matrixColumns = isDouble->getMatrixColumns();
            properties.matrixRowLabels = isDouble->getMatrixRowLabels();
            properties.matrixColumnLabels = isDouble->getMatrixColumnLabels();
        }
    } else if (isString) {
        properties.preferredRows = isString->getPreferredRows();
        properties.primPathHint = (int)isString->getPrimPathHint();
        properties.customHTMLText = isString->isCustomHTMLText();
    } else if (isLayerSelect) {
        properties.allowNone = isLayerSelect->getAllowNone();
        properties.allowAll = isLayerSelect->getAllowAll();
        const std::string allLabel = isLayerSelect->getAllLabel();
        if (allLabel != "All") {
            properties.allLabel = allLabel;
        }
    }
    if (!isParametricKnob) {
        bool hasNamedDimension = false;
        for (int i = 0; i < knob.getDimension(); ++i) {
            hasNamedDimension = hasNamedDimension || (knob.getDimensionName(i) != defaultKnobDimensionName(isColor != NULL, i));
        }
        if (hasNamedDimension) {
            for (int i = 0; i < knob.getDimension(); ++i) {
                properties.dimensionNames.push_back(knob.getDimensionName(i));
            }
        }
    }
}

namespace {
// The value resetting the dimension gives: a normalized default is saved denormalized, as the
// value it compares against is.
double
savedDoubleDefault(KnobDoubleBase* knob,
                   int dimension)
{
    double value = knob->getDefaultValue(dimension);
    KnobDouble* isDouble = dynamic_cast<KnobDouble*>(knob);
    if (!isDouble) {
        return value;
    }
    const bool valueNormalized = isDouble->getValueIsNormalized(dimension) != eValueIsNormalizedNone;
    if (isDouble->getDefaultValuesAreNormalized() && !valueNormalized) {
        return isDouble->denormalize(dimension, isDouble->getCurrentTime(), value);
    }
    if (!isDouble->getDefaultValuesAreNormalized() && valueNormalized) {
        return isDouble->normalize(dimension, isDouble->getCurrentTime(), value);
    }

    return value;
}
} // anonymous namespace

bool
KnobHelper::toSerialization(Serialization::KnobSerialization* serialization)
{
    assert(serialization);
    *serialization = Serialization::KnobSerialization();

    KnobIntBase* isInt = dynamic_cast<KnobIntBase*>(this);
    KnobBoolBase* isBool = dynamic_cast<KnobBoolBase*>(this);
    KnobDoubleBase* isDoubleBase = dynamic_cast<KnobDoubleBase*>(this);
    KnobChoice* isChoice = dynamic_cast<KnobChoice*>(this);
    KnobStringBase* isStringBase = dynamic_cast<KnobStringBase*>(this);
    KnobParametric* isParametric = dynamic_cast<KnobParametric*>(this);
    KnobPage* isPage = dynamic_cast<KnobPage*>(this);
    KnobGroup* isGroup = dynamic_cast<KnobGroup*>(this);
    KnobSeparator* isSeparator = dynamic_cast<KnobSeparator*>(this);
    KnobButton* isButton = dynamic_cast<KnobButton*>(this);
    AnimatingKnobStringHelper* isStringAnimated = dynamic_cast<AnimatingKnobStringHelper*>(this);

    const int dimension = getDimension();

    serialization->name = getName();
    serialization->typeName = typeName();
    serialization->dimension = dimension;
    serialization->secret = getIsSecret();
    const KnobIPtr aliasMaster = getAliasMaster();
    serialization->masterIsAlias = bool(aliasMaster);
    serialization->dimensions.resize(dimension);

    bool hasExpressionOrLink = false;
    for (int i = 0; i < dimension; ++i) {
        Serialization::KnobDimensionSerialization& dimensionData = serialization->dimensions[i];

        dimensionData.enabled = isEnabled(i);

        if (isAnimated(i)) {
            CurvePtr curve = getCurve(ViewIdx(0), i, true);
            if (curve) {
                dimensionData.curve.emplace();
                curve->toSerialization(&(*dimensionData.curve));
            }
        }

        if (isInt && !isChoice) {
            dimensionData.value = Serialization::KnobValueSerialization(std::in_place_type<int>, isInt->getValue(i));
            dimensionData.defaultValue = Serialization::KnobValueSerialization(std::in_place_type<int>, isInt->getDefaultValue(i));
        } else if (isBool && !isPage && !isGroup && !isSeparator && !isButton) {
            dimensionData.value = Serialization::KnobValueSerialization(std::in_place_type<bool>, isBool->getValue(i));
            dimensionData.defaultValue = Serialization::KnobValueSerialization(std::in_place_type<bool>, isBool->getDefaultValue(i));
        } else if (isDoubleBase && !isParametric) {
            dimensionData.value = Serialization::KnobValueSerialization(std::in_place_type<double>, isDoubleBase->getValue(i));
            dimensionData.defaultValue = Serialization::KnobValueSerialization(std::in_place_type<double>, savedDoubleDefault(isDoubleBase, i));
        } else if (isChoice) {
            dimensionData.value = Serialization::KnobValueSerialization(std::in_place_type<int>, isChoice->getValue(i));
            dimensionData.defaultValue = Serialization::KnobValueSerialization(std::in_place_type<int>, isChoice->getDefaultValue(i));
        } else if (isStringBase) {
            dimensionData.value = Serialization::KnobValueSerialization(std::in_place_type<std::string>, isStringBase->getValue(i));
            dimensionData.defaultValue = Serialization::KnobValueSerialization(std::in_place_type<std::string>, isStringBase->getDefaultValue(i));
        }

        // An alias is a link group member, not a slave: its master is saved the way a slave's is. A
        // one-way link is saved only when it is one loading makes again; any other is made again by
        // whatever made it.
        std::pair<int, KnobIPtr> master = aliasMaster ? std::make_pair(i, aliasMaster) : getMaster(i);
        const bool persistenceIgnored = isMastersPersistenceIgnored();
        const bool savesMaster = master.second && !persistenceIgnored && (aliasMaster || isSavedOneWayLinkMaster(master.second));
        const bool writesMaster = aliasMaster || (isSlave(i) && (savesMaster || persistenceIgnored));
        if (writesMaster) {
            Serialization::KnobMasterSerialization masterData;
            if (savesMaster) {
                fillMasterSerialization(master, &masterData);
            }
            dimensionData.master = masterData;
        }

        // A two-way link group is saved as an id its members saved alongside share. An alias member is
        // saved through its alias master above instead, and loading joins the other members of its
        // group to the group that alias forms again.
        KnobLinkGroupPtr group = getLinkGroup(i);
        if (group && !group->isMemberAlias(this, i)) {
            const std::string id = linkGroupSerializationId(*group);
            if (!id.empty()) {
                dimensionData.linkGroup.emplace();
                dimensionData.linkGroup->id = id;
                dimensionData.linkGroup->linked = group->isMemberLinked(this, i);
                dimensionData.linkGroup->nodeLink = group->isMemberNodeLink(this, i);
                hasExpressionOrLink = true;
            }
        }

        dimensionData.expression = getExpression(i);
        dimensionData.expressionHasReturnVariable = isExpressionUsingRetVariable(i);

        if (!dimensionData.expression.empty() || (writesMaster && master.second)) {
            hasExpressionOrLink = true;
        }

        const KnobDriverPtr driver = getDriver(i);
        if (driver) {
            dimensionData.driver.emplace();
            driver->toSerialization(&(*dimensionData.driver));
            hasExpressionOrLink = true;
        }
    }

    const bool savesOneDimensionForAll = canSaveOneDimensionForAll(this, *serialization, areDimensionsFolded(this));
    const bool foldStateDiffersFromDefault = savesOneDimensionForAll != canSaveOneDimensionForAll(this, *serialization, areDimensionsFoldedByDefault(this));
    if (savesOneDimensionForAll) {
        serialization->dimensions.resize(1);
    }
    serialization->dimensionsInRows = canFoldDimensions(this) && !savesOneDimensionForAll && getDimensionsInRowsInGui() && !DefaultFoldStateSerializationScope::isActive();

    if (isParametric) {
        std::list<Curve> curves;
        isParametric->saveParametricCurves(&curves);
        serialization->parametricCurves.emplace();
        for (std::list<Curve>::const_iterator it = curves.begin(); it != curves.end(); ++it) {
            Serialization::CurveSerialization curveData;
            it->toSerialization(&curveData);
            serialization->parametricCurves->push_back(curveData);
        }
    } else if (isStringAnimated) {
        serialization->stringAnimation.emplace();
        isStringAnimated->getAnimation().save(&(*serialization->stringAnimation));
    }

    serialization->isUserKnob = isUserKnob();
    serialization->label = getLabel();
    serialization->tooltip = getHintToolTip();
    serialization->triggerNewLine = isNewLineActivated();
    serialization->evaluatesOnChange = getEvaluateOnChange();
    serialization->animationEnabled = isAnimationEnabled();
    serialization->isPersistent = getIsPersistent();

    if (isChoice) {
        Serialization::KnobChoiceExtraSerialization choiceData;
        std::vector<ChoiceOption> options = isChoice->getEntries_mt_safe();
        choiceData.entries.resize(options.size());
        choiceData.helpStrings.resize(options.size());
        for (std::size_t i = 0; i < options.size(); ++i) {
            choiceData.entries[i] = options[i].id;
            choiceData.helpStrings[i] = options[i].tooltip;
        }
        int index = isChoice->getValue();
        std::string optionID;
        if ((index >= 0) && (index < (int)choiceData.entries.size())) {
            optionID = choiceData.entries[index];
        }
        // An entry the menu lacks, such as a colourspace of another OCIO config, is kept by name
        // so that a menu which has it again restores it. An entry that loading would match to one of
        // the menu's, such as one cloned from a sibling menu whose ids differ only in case, saves the index.
        if (isChoice->isActiveEntryUnmatchedByEntries()) {
            optionID = isChoice->getActiveEntry().id;
        }
        serialization->choiceOptionID = optionID;
        serialization->extraData = choiceData;
    }

    if (serialization->isUserKnob) {
        userKnobExtraToSerialization(*this, serialization);
    }

    // KnobChannelSet::hasModificationsForSerialization() always returns true: its default
    // differs per node, so a value left out would be read back as whatever the default is then.
    // A knob left at its defaults is not saved, which would also lose a fold state other than
    // the one a new GUI starts with.
    const bool holdsValue = serialization->parametricCurves || (!serialization->dimensions.empty() && serialization->dimensions.front().value);
    const bool savedAtDefault = holdsValue && AllKnobValuesSerializationScope::isActive();

    return hasExpressionOrLink || (getIsPersistent() && (savedAtDefault || foldStateDiffersFromDefault || serialization->dimensionsInRows || hasModificationsForSerialization()));
} // KnobHelper::toSerialization

namespace {

// As with the values, one saved dimension stands for all of them, and a saved knob with fewer
// dimensions has its last one replicated.
void
restoreDrivers(KnobHelper* knob,
               const Serialization::KnobSerialization& serialization)
{
    const int savedCount = (int)serialization.dimensions.size();

    for (int i = 0; i < knob->getDimension(); ++i) {
        KnobDriverPtr driver;
        if (savedCount > 0) {
            const std::optional<Serialization::KnobDriverSerialization>& saved = serialization.dimensions[std::min(i, savedCount - 1)].driver;
            if (saved) {
                driver = KnobDriver::fromSerialization(*saved);
            }
        }
        if (driver || knob->getDriver(i)) {
            knob->setDriver(i, driver);
        }
    }
}
} // anonymous namespace

bool
KnobHelper::fromSerialization(const Serialization::KnobSerialization& savedSerialization)
{
    const Serialization::KnobSerialization serialization = completeKnobSerializationForKnob(*this, savedSerialization);

    if (typeName() != serialization.typeName) {
        return false;
    }
    KnobIPtr serializedKnob = createDetachedKnob(serialization.typeName, serialization.dimension);
    if (!serializedKnob) {
        return false;
    }
    // Derivatives are recomputed as the curves load, which a periodic curve computes across its
    // wrap-around.
    KnobParametric* isParametric = dynamic_cast<KnobParametric*>(this);
    KnobParametric* serializedParametric = dynamic_cast<KnobParametric*>(serializedKnob.get());
    if (isParametric && serializedParametric && (isParametric->getDimension() > 0)) {
        CurvePtr curve = isParametric->getParametricCurve(0);
        serializedParametric->setPeriodic(curve && curve->isCurvePeriodic());
    }
    loadDetachedKnob(serialization, serializedKnob);

    // A plug-in knob's defaults belong to the plug-in and are not saved, so the live ones stay.
    // Normalized defaults are saved as the values a reset gives, which are not normalized.
    const KnobDouble* isNormalizedDouble = dynamic_cast<const KnobDouble*>(this);
    if (hasSavedDefaultValues(serialization) && !(isNormalizedDouble && isNormalizedDouble->getDefaultValuesAreNormalized())) {
        cloneDefaultValues(serializedKnob.get());
    }

    KnobChoice* isChoice = dynamic_cast<KnobChoice*>(this);
    if (isChoice) {
        restoreChoiceFromDetachedKnob(isChoice, serializedKnob, serialization);

        return true;
    }

    // A saved knob with fewer dimensions than this one (e.g. a parameter that became 2D) has
    // its last dimension replicated rather than only its first ones loaded, so the result
    // looks the same as before.
    const int serializedDimension = serializedKnob->getDimension();
    if ((serializedDimension > 0) && (serializedDimension < getDimension())) {
        for (int i = 0; i < serializedDimension; ++i) {
            cloneAndUpdateGui(serializedKnob.get(), i);
        }
        for (int i = serializedDimension; i < getDimension(); ++i) {
            cloneAndUpdateGui(serializedKnob.get(), i, serializedDimension - 1);
        }
    } else {
        cloneAndUpdateGui(serializedKnob.get());
    }
    setSecret(serializedKnob->getIsSecret());
    if (getDimension() == serializedDimension) {
        for (int i = 0; i < getDimension(); ++i) {
            setEnabled(i, serializedKnob->isEnabled(i));
        }
    }
    restoreDimensionsFoldState(this, serialization);
    restoreDrivers(this, serialization);

    return true;
} // KnobHelper::fromSerialization

void
KnobI::storeLinkGroupsFromSerialization(const Serialization::KnobSerialization& serialization)
{
    _storedLinkGroups.clear();
    for (std::size_t i = 0; (i < serialization.dimensions.size()) && ((int)i < getDimension()); ++i) {
        const std::optional<Serialization::KnobLinkGroupSerialization>& group = serialization.dimensions[i].linkGroup;
        if (group && !group->id.empty()) {
            StoredLinkGroup stored;
            stored.dimension = (int)i;
            stored.id = group->id;
            stored.linked = group->linked;
            stored.nodeLink = group->nodeLink;
            _storedLinkGroups.push_back(stored);
        }
    }
}

void
KnobI::storeLinksFromSerialization(const Serialization::KnobSerialization& serialization)
{
    storeLinkGroupsFromSerialization(serialization);

    if (serialization.masterIsAlias) {
        if (serialization.dimensions.empty()) {
            return;
        }
        const std::optional<Serialization::KnobMasterSerialization>& savedMaster = serialization.dimensions.front().master;
        const Serialization::KnobMasterSerialization aliasMaster = savedMaster ? *savedMaster : Serialization::KnobMasterSerialization();
        storeLink(-1, aliasMaster.masterNodeNameFull, aliasMaster.masterNodeName, aliasMaster.masterTrackName, aliasMaster.masterKnobName, -1);

        return;
    }

    for (std::size_t i = 0; i < serialization.dimensions.size(); ++i) {
        const std::optional<Serialization::KnobMasterSerialization>& master = serialization.dimensions[i].master;
        if (master && (master->masterDimension != -1)) {
            storeLink((int)i, master->masterNodeNameFull, master->masterNodeName, master->masterTrackName, master->masterKnobName, master->masterDimension);
        }
    }
}

void
KnobI::restoreExpressionsFromSerialization(const Serialization::KnobSerialization& serialization,
                                           const std::map<std::string, std::string>& oldNewScriptNamesMapping)
{
    const int dimensionCount = std::min(getDimension(), (int)serialization.dimensions.size());

    try {
        for (int i = 0; i < dimensionCount; ++i) {
            const Serialization::KnobDimensionSerialization& dimensionData = serialization.dimensions[i];
            if (dimensionData.expression.empty()) {
                continue;
            }
            QString expression = QString::fromUtf8(dimensionData.expression.c_str());
            for (std::map<std::string, std::string>::const_iterator it = oldNewScriptNamesMapping.begin();
                 it != oldNewScriptNamesMapping.end(); ++it) {
                expression.replace(QString::fromUtf8(it->first.c_str()), QString::fromUtf8(it->second.c_str()));
            }
            restoreExpression(i, expression.toStdString(), dimensionData.expressionHasReturnVariable);
        }
    } catch (const std::exception& e) {
        QString error = QString::fromUtf8("Failed to restore expression: %1").arg(QString::fromUtf8(e.what()));
        appPTR->writeToErrorLog_mt_safe(QString::fromUtf8(getName().c_str()), QDateTime::currentDateTime(), error);
    }
    // Every node a read dependency source may read exists by now, as for expressions.
    KnobHelper* helper = dynamic_cast<KnobHelper*>(this);
    if (helper) {
        helper->refreshReadDependencies();
    }
}

Serialization::KnobSerialization
completeKnobSerializationForKnob(const KnobI& liveKnob,
                                 const Serialization::KnobSerialization& serialization)
{
    Serialization::KnobSerialization completed = serialization;
    if (!completed.typeName.empty()) {
        return completed;
    }
    const KnobChoice* isChoice = dynamic_cast<const KnobChoice*>(&liveKnob);
    std::vector<std::string> entries;
    if (isChoice) {
        std::vector<ChoiceOption> options = isChoice->getEntries_mt_safe();
        entries.reserve(options.size());
        for (std::size_t i = 0; i < options.size(); ++i) {
            entries.push_back(options[i].id);
        }
    }
    Serialization::completeKnobSerialization(&completed, liveKnob.typeName(), liveKnob.getDimension(), isChoice ? &entries : NULL);

    return completed;
}

namespace {
thread_local int defaultFoldStateSerializationDepth = 0;
} // anonymous namespace

DefaultFoldStateSerializationScope::DefaultFoldStateSerializationScope()
{
    ++defaultFoldStateSerializationDepth;
}

DefaultFoldStateSerializationScope::~DefaultFoldStateSerializationScope()
{
    --defaultFoldStateSerializationDepth;
}

bool
DefaultFoldStateSerializationScope::isActive()
{
    return defaultFoldStateSerializationDepth > 0;
}

namespace {
thread_local int allKnobValuesSerializationDepth = 0;
} // anonymous namespace

AllKnobValuesSerializationScope::AllKnobValuesSerializationScope()
{
    ++allKnobValuesSerializationDepth;
}

AllKnobValuesSerializationScope::~AllKnobValuesSerializationScope()
{
    --allKnobValuesSerializationDepth;
}

bool
AllKnobValuesSerializationScope::isActive()
{
    return allKnobValuesSerializationDepth > 0;
}

void
restoreDefaultDimensionsFoldState(KnobI* knob)
{
    if (knob->hasDimensionsFoldState() && canFoldDimensions(knob)) {
        knob->restoreDimensionsUnfoldedInGui(!areDimensionsFoldedByDefault(knob), false);
    }
}

KnobIPtr
createDetachedKnobFromSerialization(const Serialization::KnobSerialization& serialization)
{
    KnobIPtr serializedKnob = createDetachedKnob(serialization.typeName, serialization.dimension);
    if (serializedKnob) {
        loadDetachedKnob(serialization, serializedKnob);
    }

    return serializedKnob;
}

KnobIPtr
createUserKnobFromSerialization(KnobHolder* holder,
                                const Serialization::KnobSerialization& serialization,
                                const KnobIPtr& existingKnob)
{
    KnobIPtr serializedKnob = createDetachedKnobFromSerialization(serialization);
    if (!serializedKnob) {
        return KnobIPtr();
    }

    const std::string& typeName = serialization.typeName;
    KnobIPtr knob;
    if (typeName == KnobInt::typeNameStatic()) {
        KnobIntPtr k = createOrReuseUserKnob<KnobInt>(holder, serialization, existingKnob);
        if (!k) {
            return KnobIPtr();
        }
        applyUserKnobRange<int>(k.get(), serialization);
        knob = k;
    } else if (typeName == KnobDouble::typeNameStatic()) {
        KnobDoublePtr k = createOrReuseUserKnob<KnobDouble>(holder, serialization, existingKnob);
        if (!k) {
            return KnobIPtr();
        }
        applyUserKnobRange<double>(k.get(), serialization);
        if (serialization.useHostOverlayHandle && *serialization.useHostOverlayHandle) {
            k->setHasHostOverlayHandle(true);
        }
        knob = k;
    } else if (typeName == KnobBool::typeNameStatic()) {
        knob = createOrReuseUserKnob<KnobBool>(holder, serialization, existingKnob);
    } else if (typeName == KnobChoice::typeNameStatic()) {
        KnobChoicePtr k = createOrReuseUserKnob<KnobChoice>(holder, serialization, existingKnob);
        if (!k) {
            return KnobIPtr();
        }
        const Serialization::KnobChoiceExtraSerialization* choiceData = std::get_if<Serialization::KnobChoiceExtraSerialization>(&serialization.extraData);
        if (choiceData) {
            std::vector<ChoiceOption> options(choiceData->entries.size());
            for (std::size_t i = 0; i < options.size(); ++i) {
                options[i].id = choiceData->entries[i];
                if (i < choiceData->helpStrings.size()) {
                    options[i].tooltip = choiceData->helpStrings[i];
                }
            }
            k->populateChoices(options);
        }
        knob = k;
    } else if (typeName == KnobColor::typeNameStatic()) {
        KnobColorPtr k = createOrReuseUserKnob<KnobColor>(holder, serialization, existingKnob);
        if (!k) {
            return KnobIPtr();
        }
        applyUserKnobRange<double>(k.get(), serialization);
        knob = k;
    } else if (typeName == KnobString::typeNameStatic()) {
        KnobStringPtr k = createOrReuseUserKnob<KnobString>(holder, serialization, existingKnob);
        if (!k) {
            return KnobIPtr();
        }
        const Serialization::KnobTextExtraSerialization* textData = std::get_if<Serialization::KnobTextExtraSerialization>(&serialization.extraData);
        if (textData) {
            if (textData->isLabel) {
                k->setAsLabel();
            } else if (textData->isMultiLine) {
                k->setAsMultiLine();
                if (textData->usesRichText) {
                    k->setUsesRichText(true);
                }
            }
        }
        knob = k;
    } else if (typeName == KnobFile::typeNameStatic()) {
        KnobFilePtr k = createOrReuseUserKnob<KnobFile>(holder, serialization, existingKnob);
        if (!k) {
            return KnobIPtr();
        }
        const Serialization::KnobFileExtraSerialization* fileData = std::get_if<Serialization::KnobFileExtraSerialization>(&serialization.extraData);
        if (fileData && fileData->useSequences) {
            k->setAsInputImage();
        }
        knob = k;
    } else if (typeName == KnobOutputFile::typeNameStatic()) {
        KnobOutputFilePtr k = createOrReuseUserKnob<KnobOutputFile>(holder, serialization, existingKnob);
        if (!k) {
            return KnobIPtr();
        }
        const Serialization::KnobFileExtraSerialization* fileData = std::get_if<Serialization::KnobFileExtraSerialization>(&serialization.extraData);
        if (fileData && fileData->useSequences) {
            k->setAsOutputImageFile();
        }
        knob = k;
    } else if (typeName == KnobPath::typeNameStatic()) {
        KnobPathPtr k = createOrReuseUserKnob<KnobPath>(holder, serialization, existingKnob);
        if (!k) {
            return KnobIPtr();
        }
        const Serialization::KnobPathExtraSerialization* pathData = std::get_if<Serialization::KnobPathExtraSerialization>(&serialization.extraData);
        if (pathData && pathData->multiPath) {
            k->setMultiPath(true);
        }
        knob = k;
    } else if (typeName == KnobButton::typeNameStatic()) {
        KnobButtonPtr k = createOrReuseUserKnob<KnobButton>(holder, serialization, existingKnob);
        if (!k) {
            return KnobIPtr();
        }
        const Serialization::KnobButtonExtraSerialization* buttonData = std::get_if<Serialization::KnobButtonExtraSerialization>(&serialization.extraData);
        k->setScript(buttonData ? buttonData->script : std::string());
        knob = k;
    } else if (typeName == KnobSeparator::typeNameStatic()) {
        knob = createOrReuseUserKnob<KnobSeparator>(holder, serialization, existingKnob);
    } else if (typeName == KnobParametric::typeNameStatic()) {
        KnobParametricPtr k = createOrReuseUserKnob<KnobParametric>(holder, serialization, existingKnob);
        if (!k) {
            return KnobIPtr();
        }
        applyUserKnobRange<double>(k.get(), serialization);
        knob = k;
    } else if (typeName == KnobChannelSet::typeNameStatic()) {
        KnobChannelSetPtr k = createOrReuseUserKnob<KnobChannelSet>(holder, serialization, existingKnob);
        if (!k) {
            return KnobIPtr();
        }
        const Serialization::KnobLayerSelectExtraSerialization* channelButtonsData = std::get_if<Serialization::KnobLayerSelectExtraSerialization>(&serialization.extraData);
        if (channelButtonsData) {
            k->setWithChannelButtons(channelButtonsData->withChannelButtons);
        }
        knob = k;
    } else if (typeName == KnobLayerSelect::typeNameStatic()) {
        KnobLayerSelectPtr k = createOrReuseUserKnob<KnobLayerSelect>(holder, serialization, existingKnob);
        if (!k) {
            return KnobIPtr();
        }
        if (!existingKnob) {
            KnobLayerSelect* layerSelectSerialized = dynamic_cast<KnobLayerSelect*>(serializedKnob.get());
            if (layerSelectSerialized) {
                k->setWithChannelButtons(layerSelectSerialized->getWithChannelButtons());
            }
        }
        knob = k;
    } else if (typeName == KnobChannelSelect::typeNameStatic()) {
        knob = createOrReuseUserKnob<KnobChannelSelect>(holder, serialization, existingKnob);
    } else if (typeName == KnobShuffleMap::typeNameStatic()) {
        knob = createOrReuseUserKnob<KnobShuffleMap>(holder, serialization, existingKnob);
    } else if (typeName == KnobLayerCustomData::typeNameStatic()) {
        knob = createOrReuseUserKnob<KnobLayerCustomData>(holder, serialization, existingKnob);
    } else if (typeName == KnobColorWarpPins::typeNameStatic()) {
        knob = createOrReuseUserKnob<KnobColorWarpPins>(holder, serialization, existingKnob);
    }

    if (!knob) {
        return KnobIPtr();
    }

    knob->cloneDefaultValues(serializedKnob.get());
    KnobChoice* isChoice = dynamic_cast<KnobChoice*>(knob.get());
    if (isChoice) {
        restoreChoiceFromDetachedKnob(isChoice, serializedKnob, serialization);
    } else {
        knob->clone(serializedKnob.get());
    }
    restoreDimensionsFoldState(knob.get(), serialization);
    // After the clone, which gives the curves the detached knob's range.
    KnobParametric* isParametric = dynamic_cast<KnobParametric*>(knob.get());
    const Serialization::KnobParametricExtraSerialization* parametricData = std::get_if<Serialization::KnobParametricExtraSerialization>(&serialization.extraData);
    if (isParametric && parametricData) {
        for (int i = 0; i < isParametric->getDimension(); ++i) {
            if (i < (int)parametricData->curveLabels.size()) {
                isParametric->setDimensionName(i, parametricData->curveLabels[i]);
            }
            if ((i < (int)parametricData->curveColors.size()) && (parametricData->curveColors[i].size() == 3)) {
                const std::vector<double>& color = parametricData->curveColors[i];
                isParametric->setCurveColor(i, color[0], color[1], color[2]);
            }
        }
        isParametric->setParametricRange(parametricData->rangeMinimum, parametricData->rangeMaximum);
    }
    applyUserProperties(knob.get(), serialization.userProperties);
    knob->setAsUserKnob(true);
    knob->setIsPersistent(serialization.isPersistent);
    knob->setAnimationEnabled(serialization.animationEnabled);
    knob->setEvaluateOnChange(serialization.evaluatesOnChange);
    knob->setName(serialization.name);
    knob->setHintToolTip(serialization.tooltip);
    knob->setSecret(serialization.secret);
    if (!serialization.triggerNewLine) {
        knob->setAddNewLine(false);
    }

    return knob;
} // createUserKnobFromSerialization

void
userKnobLayoutToSerialization(const KnobIPtr& knob,
                              Serialization::GroupKnobSerialization* layout)
{
    KnobGroup* isGroup = dynamic_cast<KnobGroup*>(knob.get());
    KnobPage* isPage = dynamic_cast<KnobPage*>(knob.get());

    assert(isGroup || isPage);

    layout->name = knob->getName();
    layout->label = knob->getLabel();
    layout->tooltip = knob->getHintToolTip();
    layout->secret = knob->getIsSecret();

    KnobsVec children;
    if (isGroup) {
        layout->isSetAsTab = isGroup->isTab();
        layout->isOpened = isGroup->getValue();
        layout->isRFVGroup = isGroup->isRFVGroup();
        children = isGroup->getChildren();
    } else if (isPage) {
        children = isPage->getChildren();
    }

    for (std::size_t i = 0; i < children.size(); ++i) {
        // A page lists every knob below it; a knob inside a sub-group is saved by that group.
        if (isPage && (children[i]->getParentKnob().get() != isPage)) {
            continue;
        }
        // A plug-in's own knob placed on a user page is saved, if at all, with the plug-in's
        // knobs; in the layout it would come back as a user knob.
        if (!children[i]->isUserKnob()) {
            continue;
        }
        layout->children.push_back(Serialization::GroupKnobChildSerialization());
        Serialization::GroupKnobChildSerialization& child = layout->children.back();
        KnobGroupPtr isChildGroup = std::dynamic_pointer_cast<KnobGroup>(children[i]);
        if (isChildGroup) {
            child.isGroup = true;
            userKnobLayoutToSerialization(isChildGroup, &child.group);
        } else {
            children[i]->toSerialization(&child.knob);
        }
    }
}

void
userKnobPagesToSerialization(const KnobHolder& holder,
                             std::list<Serialization::GroupKnobSerialization>* userPages)
{
    const std::vector<KnobIPtr> knobs = holder.getKnobs_mt_safe();
    for (std::size_t i = 0; i < knobs.size(); ++i) {
        if (knobs[i]->isUserKnob() && dynamic_cast<KnobPage*>(knobs[i].get())) {
            userPages->push_back(Serialization::GroupKnobSerialization());
            userKnobLayoutToSerialization(knobs[i], &userPages->back());
        }
    }
}

std::list<std::string>
getKnobPagesOrder(const KnobHolder& holder)
{
    const KnobsVec knobs = holder.getKnobs_mt_safe();
    std::list<std::string> ret;

    for (KnobsVec::const_iterator it = knobs.begin(); it != knobs.end(); ++it) {
        if (dynamic_cast<KnobPage*>(it->get())) {
            ret.push_back((*it)->getName());
        }
    }

    return ret;
}

void
setKnobPagesOrder(KnobHolder& holder,
                  const std::list<std::string>& pagesOrder)
{
    std::list<KnobIPtr> pagesOrdered;

    for (std::list<std::string>::const_iterator it = pagesOrder.begin(); it != pagesOrder.end(); ++it) {
        const KnobsVec& knobs = holder.getKnobs();
        for (KnobsVec::const_iterator it2 = knobs.begin(); it2 != knobs.end(); ++it2) {
            if ((*it2)->getName() == *it) {
                pagesOrdered.push_back(*it2);
                holder.removeKnobFromList(it2->get());
                break;
            }
        }
    }
    int index = 0;
    for (std::list<KnobIPtr>::iterator it = pagesOrdered.begin(); it != pagesOrdered.end(); ++it, ++index) {
        holder.insertKnob(index, *it);
    }
}

NATRON_NAMESPACE_ANONYMOUS_ENTER

void
restoreUserKnobsRecursive(KnobHolder& holder,
                          const std::list<Serialization::GroupKnobChildSerialization>& knobs,
                          const KnobGroupPtr& group,
                          const KnobPagePtr& page,
                          const std::function<void(const std::string&)>& refusedKnob)
{
    for (std::list<Serialization::GroupKnobChildSerialization>::const_iterator it = knobs.begin(); it != knobs.end(); ++it) {
        if (it->isGroup) {
            const Serialization::GroupKnobSerialization& groupSerialization = it->group;
            KnobIPtr found = holder.getKnobByName(groupSerialization.name);
            KnobGroupPtr grp;
            if (!found) {
                grp = AppManager::createKnob<KnobGroup>(&holder, groupSerialization.label, 1, false);
            } else {
                grp = std::dynamic_pointer_cast<KnobGroup>(found);
                if (!grp) {
                    continue;
                }
            }
            grp->setAsUserKnob(true);
            grp->setName(groupSerialization.name);
            grp->setHintToolTip(groupSerialization.tooltip);
            grp->setSecret(groupSerialization.secret);
            if (groupSerialization.isSetAsTab) {
                grp->setAsTab();
            }
            if (groupSerialization.isRFVGroup) {
                grp->setAsRFVGroup(true);
            }
            page->addKnob(grp);
            if (group) {
                if (!group->addKnob(grp)) {
                    if (refusedKnob) {
                        refusedKnob(grp->getName());
                    }
                    if (!found) {
                        holder.deleteKnob(grp.get(), false);
                    }
                    continue;
                }
            }
            grp->setValue(groupSerialization.isOpened);
            restoreUserKnobsRecursive(holder, groupSerialization.children, grp, page, refusedKnob);
        } else {
            const Serialization::KnobSerialization& knobSerialization = it->knob;
            assert(knobSerialization.isUserKnob);

            KnobIPtr found = holder.getKnobByName(NATRON_PYTHON_NAMESPACE::makeNameScriptFriendly(knobSerialization.name));
            KnobIPtr knob = createUserKnobFromSerialization(&holder, knobSerialization, found);
            if (!knob) {
                continue;
            }
            if (group) {
                if (!group->addKnob(knob)) {
                    if (refusedKnob) {
                        refusedKnob(knob->getName());
                    }
                    if (!found) {
                        holder.deleteKnob(knob.get(), false);
                    }
                    continue;
                }
            } else if (page) {
                page->addKnob(knob);
            }
        }
    }
}

NATRON_NAMESPACE_ANONYMOUS_EXIT

void
restoreUserKnobPages(KnobHolder& holder,
                     const std::list<Serialization::GroupKnobSerialization>& userPages,
                     const std::list<std::string>& pagesOrder,
                     const std::function<void(const std::string&)>& refusedKnob)
{
    for (std::list<Serialization::GroupKnobSerialization>::const_iterator it = userPages.begin(); it != userPages.end(); ++it) {
        KnobIPtr found = holder.getKnobByName(it->name);
        KnobPagePtr page;
        if (!found) {
            page = AppManager::createKnob<KnobPage>(&holder, it->label, 1, false);
            page->setAsUserKnob(true);
            page->setName(it->name);
        } else {
            page = std::dynamic_pointer_cast<KnobPage>(found);
        }
        if (page) {
            page->setHintToolTip(it->tooltip);
            page->setSecret(it->secret);
            restoreUserKnobsRecursive(holder, it->children, KnobGroupPtr(), page, refusedKnob);
        }
    }
    setKnobPagesOrder(holder, pagesOrder);
    holder.onUserKnobsChanged();
}

NATRON_NAMESPACE_EXIT
