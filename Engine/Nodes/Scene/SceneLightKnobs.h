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

#ifndef Engine_Nodes_Scene_SceneLightKnobs_h
#define Engine_Nodes_Scene_SceneLightKnobs_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>

#include <QString>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Scene/AuthoredKnobSet.h"
#include "Engine/Nodes/Scene/PrimSelector.h"
#include "Global/Enums.h"

// Free of USD, like the node headers that include it. The authoring is in SceneLightAuthoring.h.

NATRON_NAMESPACE_ENTER

/**
 * @brief The UsdLux LightAPI, ShapingAPI and ShadowAPI knobs a node that authors a light shares
 * with every other: colour, intensity, exposure, normalize, light group, colour temperature,
 * diffuse and specular, the light filters, shaping and shadow. The knobs keep the script names of
 * USDLight.h. A geometry light is a mesh or volume made to emit, so its tooltips speak of its
 * surface or volume where a light's speak of its area.
 **/
struct SceneLightKnobs {
    enum KindEnum {
        eKindLight = 0,
        eKindGeometry
    };

    explicit SceneLightKnobs(KindEnum lightKind = eKindLight)
        : kind(lightKind)
    {
    }

    SceneLightKnobs(const SceneLightKnobs&) = delete;
    SceneLightKnobs& operator=(const SceneLightKnobs&) = delete;

    const KindEnum kind;

    KnobColorWPtr color;
    KnobDoubleWPtr intensity;
    KnobDoubleWPtr exposure;
    KnobBoolWPtr normalize;
    KnobStringWPtr lightGroup;
    KnobDoubleWPtr diffuse;
    KnobDoubleWPtr specular;
    KnobBoolWPtr enableColorTemperature;
    KnobDoubleWPtr colorTemperature;
    PrimSelector filters;

    KnobGroupWPtr shapingGroup;
    KnobBoolWPtr enableShaping;
    KnobDoubleWPtr shapingConeAngle;
    KnobDoubleWPtr shapingConeSoftness;
    KnobDoubleWPtr shapingFocus;
    KnobColorWPtr shapingFocusTint;
    KnobFileWPtr shapingIESFile;
    KnobDoubleWPtr shapingIESAngleScale;
    KnobBoolWPtr shapingIESNormalize;

    KnobBoolWPtr shadowEnable;
    KnobColorWPtr shadowColor;
    KnobDoubleWPtr shadowDistance;
    KnobDoubleWPtr shadowFalloff;
    KnobDoubleWPtr shadowFalloffGamma;
    AuthoredKnobSet shadowKnobs;

    // Color, Intensity, Exposure, Normalize and Light Group, on page.
    void createInputs(KnobHolder* holder,
                      const KnobPagePtr& page);

    // The Color Temperature group, on page, holding Enable Color Temperature and Color Temperature.
    KnobGroupPtr createColorTemperature(KnobHolder* holder,
                                        const KnobPagePtr& page);

    // The closed Contribution group, on page, holding Diffuse and Specular; the node appends its own.
    KnobGroupPtr createContribution(KnobHolder* holder,
                                    const KnobPagePtr& page);

    // Filters, then the Shaping and Shadow groups, on page.
    void createShapingAndShadow(KnobHolder* holder,
                                const KnobPagePtr& page);

    /**
     * @brief For the node's knobChanged(): keeps the shadow toggles and the colour temperature's
     * visibility up to date, and returns whether k is one of these knobs that needed it.
     **/
    bool onKnobChanged(KnobI* k,
                       ValueChangedReasonEnum reason);

    // Hides Color Temperature while Enable Color Temperature is off and not animated.
    void refreshVisibility() const;

    // The IES profile the knob names, anchored (SceneNodeAuthoring::getAnchoredFilePath), empty for none.
    std::string getIESPath() const;

    static KnobDoublePtr makeScalarKnob(KnobHolder* holder,
                                        const QString& label,
                                        const char* name,
                                        const QString& toolTip,
                                        double defaultValue);

    static KnobBoolPtr makeBoolKnob(KnobHolder* holder,
                                    const QString& label,
                                    const char* name,
                                    const QString& toolTip,
                                    bool defaultValue);

    static KnobColorPtr makeColorKnob(KnobHolder* holder,
                                      const QString& label,
                                      const char* name,
                                      const QString& toolTip,
                                      double defaultValue);

    static KnobGroupPtr makeGroup(KnobHolder* holder,
                                  const KnobPagePtr& page,
                                  const QString& label,
                                  const char* name,
                                  bool opened);
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_SceneLightKnobs_h
