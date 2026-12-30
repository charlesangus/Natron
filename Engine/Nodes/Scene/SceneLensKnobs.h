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

#ifndef Engine_Nodes_Scene_SceneLensKnobs_h
#define Engine_Nodes_Scene_SceneLensKnobs_h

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
#include "Engine/Nodes/Transform/LensModelParams.h"

// Free of USD, like the node headers that include it.

NATRON_NAMESPACE_ENTER

struct SceneLayerEdit;

namespace SceneLens {
struct LensValues;
}

/**
 * @brief The knobs that describe a lens for SceneLens::authorLens: the model, one knob per row of
 * the shared LensModelParams table (the script names, labels and defaults of LensDistortion's),
 * Use Camera Intrinsics, Reference Size and Pixel Aspect Ratio. None of them is animatable but the
 * table's.
 **/
struct SceneLensKnobs {
    KnobChoiceWPtr model;
    std::array<KnobDoubleWPtr, LensModelParams::eParamCount> params;
    KnobBoolWPtr useCameraIntrinsics;
    KnobIntWPtr referenceSize;
    KnobDoubleWPtr pixelAspectRatio;
    // Whether Model offers None, after the models, for a lens that only has maps.
    bool offersNone = false;

    /**
     * @brief Creates the knobs in @p group and shows those of the chosen model. With @p withNone,
     * Model ends with None (id kSceneLensModelNone), which authors no model.
     **/
    void create(KnobHolder* holder,
                const KnobGroupPtr& group,
                bool withNone = false);

    /// True when Model is None.
    bool isNone() const;

    /// Hides and disables the parameter knobs the chosen model does not use.
    void updateVisibility() const;

    /// True when @p knob is the model choice, whose change calls for updateVisibility().
    bool isModel(const KnobI* knob) const;

    /**
     * @brief Reads the knobs into @p values for SceneLens::authorLens. A parameter of the chosen
     * model with an animated knob (keyframes or an expression) gets a key at every whole frame of
     * the project range, at its layer time code; any other keeps one default value, read at
     * edit.firstFrame. None fills no model and no parameters. Returns false, with *error set,
     * when the knobs are gone.
     **/
    bool fill(const SceneLayerEdit& edit,
              SceneLens::LensValues* values,
              std::string* error) const WARN_UNUSED_RETURN;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_SceneLensKnobs_h
