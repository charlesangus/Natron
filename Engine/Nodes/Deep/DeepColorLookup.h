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

#ifndef Engine_Nodes_Deep_DeepColorLookup_h
#define Engine_Nodes_Deep_DeepColorLookup_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Deep/DeepColorOpBase.h"

#define PLUGINID_NATRON_DEEPCOLORLOOKUP "DeepColorLookup"

#define kDeepColorLookupParamLut "lut"
#define kDeepColorLookupParamSource "source"
#define kDeepColorLookupParamTarget "target"
#define kDeepColorLookupParamSetRGB "setRGB"

NATRON_NAMESPACE_ENTER

/**
 * @brief Remaps every deep sample's colour through lookup curves: each processed channel goes
 * through the master curve and then through its own red, green or blue curve. Set RGB adds a
 * point mapping Source to Target to each of the red, green and blue curves.
 **/
class DeepColorLookup
    : public DeepColorOpBase {
public:
    enum CurveEnum {
        eCurveMaster = 0,
        eCurveRed,
        eCurveGreen,
        eCurveBlue,
        eCurveCount
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new DeepColorLookup(node);
    }

    explicit DeepColorLookup(NodePtr node);

    virtual ~DeepColorLookup();

    /**
     * @brief Adds to the red, green and blue curves a point at Source's channel whose value is
     * Target's, read at time. Pressing Set RGB calls it.
     **/
    void addSourceToTargetPoints(double time);

protected:
    virtual void initializeColorOpKnobs(const KnobPagePtr& page) OVERRIDE FINAL;

    virtual DeepColorOpPtr makeColorOp(double time, ViewIdx view) const OVERRIDE FINAL WARN_UNUSED_RETURN;

private:
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL;

    KnobColorPtr createPickedColorKnob(const KnobPagePtr& page,
                                       const char* name,
                                       const QString& label,
                                       const QString& hint);

    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_DEEPCOLORLOOKUP,
        .label = "DeepColorLookup",
        .description = "Remap the colour of every deep sample through lookup curves, unpremultiplied by its alpha "
                       "when Unpremult is on. Each channel goes through the master curve and then through its own "
                       "red, green or blue curve.\n"
                       "To match one colour to another, pick Source and Target and press Set RGB: it adds a point "
                       "mapping Source to Target to the red, green and blue curves.",
        .grouping = PLUGIN_GROUP_DEEP_COLOR,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_ICONS_PATH "natron/deep-color-lookup.svg",
        .outputKind = eDataKindDeep,
        .inputs = kDeepColorOpInputs,
    };

    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return staticNodeSpec<kNodeSpec>();
    }

    KnobParametricWPtr _lut;
    KnobColorWPtr _source;
    KnobColorWPtr _target;
    KnobButtonWPtr _setRGB;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Deep_DeepColorLookup_h
