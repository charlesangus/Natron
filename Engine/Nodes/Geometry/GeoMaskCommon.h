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

#ifndef Engine_Nodes_Geometry_GeoMaskCommon_h
#define Engine_Nodes_Geometry_GeoMaskCommon_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include <QString>

#include "Engine/ChoiceOption.h"
#include "Engine/EngineFwd.h"
#include "Engine/Geo/GeoOpUtils.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/GeoAttribOpsCommon.h"
#include "Engine/Nodes/Geometry/GeoGroupKnobs.h"
#include "Engine/ViewIdx.h"

#define kGeoMaskParamGroup "group"
#define kGeoMaskParamGroupType "groupType"
#define kGeoMaskParamAttribute "attribute"
#define kGeoMaskParamEnableRemap "enableRemap"
#define kGeoMaskParamRemap "remap"
#define kGeoMaskParamOperation "operation"
#define kGeoMaskParamBlend "blend"
#define kGeoMaskParamClamp "clamp"

#define kGeoMaskDefaultAttribute "mask"

NATRON_NAMESPACE_ENTER

/** @brief How a new mask value combines with the value the attribute already holds. */
enum GeoMaskOperationEnum {
    eGeoMaskOperationSet = 0,
    eGeoMaskOperationAdd,
    eGeoMaskOperationSubtract,
    eGeoMaskOperationMultiply,
    eGeoMaskOperationDivide,
    eGeoMaskOperationMaximum,
    eGeoMaskOperationMinimum,
};

/**
 * @brief @p existing combined with @p value by @p op. Dividing by zero leaves @p existing, so a
 * mask with holes never turns into infinities.
 **/
double geoMaskCombine(GeoMaskOperationEnum op,
                      double existing,
                      double value);

/** @brief The Operation menu's entries, in GeoMaskOperationEnum order. */
std::vector<ChoiceOption> geoMaskOperationOptions();

/** @brief The menu index @p index as an operation, Set when out of range. */
GeoMaskOperationEnum geoMaskOperationFromIndex(int index);

/**
 * @brief The linear 0 to 1 ramp every remap starts as: a parametric knob over 0..1 with keys at
 * (0, 0) and (1, 1).
 **/
void geoMaskSetupRamp(const KnobParametricPtr& ramp);

/**
 * @brief A copy of the ramp's curve as a function that holds its end keys' values past them, or an
 * empty function without the knob or any key.
 **/
std::function<double(double)> geoMaskRampOf(const KnobParametricWPtr& ramp);

/** @brief The settings of the output stage the mask nodes share. */
struct GeoMaskOutputParams {
    std::string attribute = kGeoMaskDefaultAttribute;
    bool enableRemap = false;
    // Empty is the identity.
    std::function<double(double)> remap;
    GeoMaskOperationEnum operation = eGeoMaskOperationSet;
    double blend = 1.;
    // Clamps the result to 0..1.
    bool clamp = true;
};

/**
 * @brief The float point attribute @p name for writing, created as one float at 0 when missing.
 * Fails, with *error set, for an empty name or an existing text, dict or array attribute.
 **/
GeoAttribute* geoMaskWritableAttribute(GeoDetailBuilder& builder,
                                       const std::string& name,
                                       std::string* error);

/**
 * @brief The output stage for one point: remap(value), when enabled, combined with @p existing by
 * the operation, blended with @p existing by blend, then clamped.
 **/
double geoMaskOutputValue(const GeoMaskOutputParams& params,
                          double existing,
                          double value);

/**
 * @brief Writes the output stage over the selected points. @p points and @p values are indexed
 * by point offset; unselected points keep their values. Only the first component of a wider
 * existing attribute is written.
 **/
bool geoMaskApply(GeoDetailBuilder& builder,
                  const GeoElementMask& points,
                  const std::vector<double>& values,
                  const GeoMaskOutputParams& params,
                  std::string* error);

/**
 * @brief The points the Group selects, read in its Group Type and converted to points, as a
 * mask indexed by point offset.
 **/
bool geoMaskSelectPoints(const GeoGroupKnobs& group,
                         const GeoDetail& detail,
                         double time,
                         ViewSpec view,
                         GeoElementMask* points,
                         std::string* error);

/** @brief The Group and Group Type knobs every mask node declares first. */
void geoMaskDeclareGroup(GeoGroupKnobs* group,
                         KnobHolder* holder,
                         const KnobPagePtr& page);

/** @brief The Attribute knob every mask node declares after its group. */
KnobStringPtr geoMaskDeclareAttribute(KnobHolder* holder,
                                      const GeoAttribOps::GeoOpsKnobParent& parent);

/** @brief The knobs of the output stage, declared together so every mask node lays them out alike. */
class GeoMaskOutputKnobs {
public:
    /**
     * @brief Declares Attribute, then Enable Remap, Remap, Operation, Blend and Clamp in a group
     * titled Output.
     **/
    void declare(KnobHolder* holder,
                 const KnobPagePtr& page);

    GeoMaskOutputParams read(double time,
                             ViewSpec view) const;

    // Enables the ramp only while Enable Remap is on.
    void updateEnabled();

    // Whether k is Enable Remap, whose change needs updateEnabled().
    bool isToggle(const KnobI* k) const;

    KnobStringPtr attributeKnob() const
    {
        return _attribute.lock();
    }

private:
    KnobStringWPtr _attribute;
    KnobBoolWPtr _enableRemap;
    KnobParametricWPtr _remap;
    KnobChoiceWPtr _operation;
    KnobDoubleWPtr _blend;
    KnobBoolWPtr _clamp;
};

/**
 * @brief @p output with point Cd showing the float point attribute @p attribute as a false-colour
 * ramp over 0..1. Vertex and primitive Cd are dropped. @p output itself when it lacks the
 * attribute or it is not numeric.
 **/
GeoDetailConstPtr geoMaskFalseColour(const GeoDetailConstPtr& output,
                                     const std::string& attribute);

/**
 * @brief Implemented by nodes whose mask the viewer shows while their settings panel is open.
 * The GUI turns the display on when the panel opens and off when it closes.
 **/
class GeoMaskDisplayNode {
public:
    virtual ~GeoMaskDisplayNode();

    // Main thread.
    virtual void setMaskDisplayActive(bool active) = 0;

    virtual bool isMaskDisplayActive() const = 0;
};

/**
 * @brief The state behind a mask node's getViewerDisplayDetail() and getViewerDisplayRevision():
 * whether the display is on, and the false-colour detail made for the last output and attribute.
 **/
class GeoMaskDisplayState {
public:
    // True when the state changed, for the caller to re-render the viewers.
    bool setActive(bool active);

    bool isActive() const
    {
        return _active.load();
    }

    U64 revision() const;

    GeoDetailConstPtr displayDetail(const GeoDetailConstPtr& output,
                                    const std::string& attribute) const;

private:
    std::atomic<bool> _active { false };
    std::atomic<U64> _revision { 1 };
    mutable std::mutex _lock;
    mutable GeoDetailConstPtr _source;
    mutable std::string _attribute;
    mutable GeoDetailConstPtr _result;
};

/**
 * @brief A guide drawn over a mask node's output in the viewer while its Show toggle is on: the
 * mask node's other input, merged into the displayed detail.
 **/
class GeoMaskGuideState {
public:
    void setShown(bool shown);

    bool isShown() const
    {
        return _shown.load();
    }

    // Called from render with the guide geometry, or null when there is none.
    void setGuide(const GeoDetailConstPtr& guide);

    // 0 while hidden.
    U64 revision() const;

    // @p display with the guide appended while shown, else @p display itself.
    GeoDetailConstPtr compose(const GeoDetailConstPtr& display) const;

private:
    std::atomic<bool> _shown { false };
    std::atomic<U64> _revision { 1 };
    mutable std::mutex _lock;
    GeoDetailConstPtr _guide;
    mutable GeoDetailConstPtr _source;
    mutable GeoDetailConstPtr _composedGuide;
    mutable GeoDetailConstPtr _result;
};

/** @brief The display revision of a node with both a mask display and a guide. */
U64 geoMaskDisplayRevision(const GeoMaskDisplayState& display,
                           const GeoMaskGuideState& guide);

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_GeoMaskCommon_h
