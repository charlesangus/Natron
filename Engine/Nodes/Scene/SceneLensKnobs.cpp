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

#include "SceneLensKnobs.h"

#include <algorithm>

#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Scene/SceneLens.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneOps.h"

NATRON_NAMESPACE_ENTER

namespace {
void
setSecretAndDisabled(const KnobIPtr& knob,
                     bool secret)
{
    if (!knob) {
        return;
    }
    knob->setSecret(secret);
    knob->setAllDimensionsEnabled(!secret);
}

std::vector<ChoiceOption>
modelOptions()
{
    const auto tr = [](const char* text) { return EffectInstance::tr(text); };
    std::vector<ChoiceOption> options;
    options.push_back(ChoiceOption(kLensDistortionModelNuke, "Radial", tr("Two-coefficient radial model with an optional anamorphic squeeze and asymmetric term.").toStdString()));
    options.push_back(ChoiceOption(kLensDistortionModelPFBarrel, "PFBarrel", tr("The PFBarrel model used in PFTrack by PixelFarm.").toStdString()));
    options.push_back(ChoiceOption(kLensDistortionModel3DEClassic, "3DE Classic", tr("Degree-2 anamorphic and degree-4 radial mixed model, used in 3DEqualizer by Science-D-Visions. Works, but it is recommended to use 3DE4 Radial Standard Degree 4 or 3DE4 Anamorphic Standard Degree 4 instead.").toStdString()));
    options.push_back(ChoiceOption(kLensDistortionModel3DEAnamorphic6, "3DE4 Anamorphic Degree 6", tr("Degree-6 anamorphic model, used in 3DEqualizer by Science-D-Visions.").toStdString()));
    options.push_back(ChoiceOption(kLensDistortionModel3DEFisheye8, "3DE4 Radial Fisheye Degree 8", tr("Radial lens distortion model with equisolid-angle fisheye projection, used in 3DEqualizer by Science-D-Visions. Rays at 90 degrees or more from the axis have no image.").toStdString()));
    options.push_back(ChoiceOption(kLensDistortionModel3DEStandard, "3DE4 Radial Standard Degree 4", tr("Radial lens distortion model, a.k.a. radial decentered cylindric degree 4, which compensates for decentered lenses (and beam splitter artefacts in stereo rigs), used in 3DEqualizer by Science-D-Visions.").toStdString()));
    options.push_back(ChoiceOption(kLensDistortionModel3DEAnamorphic4, "3DE4 Anamorphic Standard Degree 4", tr("Degree-4 anamorphic model with anamorphic lens rotation, which handles 'human-touched' mounted anamorphic lenses, used in 3DEqualizer by Science-D-Visions.").toStdString()));
    options.push_back(ChoiceOption(kLensDistortionModelPanoTools, "PanoTools", tr("The model used in PanoTools, PTGui, PTAssembler, Hugin. See http://wiki.panotools.org/Lens_correction_model").toStdString()));

    return options;
}
} // namespace

void
SceneLensKnobs::create(KnobHolder* holder,
                       const KnobGroupPtr& group)
{
    const auto tr = [](const char* text) { return EffectInstance::tr(text); };

    KnobChoicePtr modelKnob = AppManager::createKnob<KnobChoice>(holder, tr("Model"));
    modelKnob->setName("model");
    modelKnob->setHintToolTip(tr("Choice of the distortion model, i.e. the function that goes from distorted to undistorted image "
                                 "coordinates."));
    modelKnob->populateChoices(modelOptions());
    modelKnob->setDefaultValue((int)LensModels::eModelNuke);
    modelKnob->setAnimationEnabled(false);
    group->addKnob(modelKnob);
    model = modelKnob;

    for (const LensModelParams::ParamDef& def : LensModelParams::paramDefs()) {
        KnobDoublePtr knob = AppManager::createKnob<KnobDouble>(holder, tr(def.label), def.dimensions);
        knob->setName(def.name);
        knob->setHintToolTip(tr(def.hint));
        for (int d = 0; d < def.dimensions; ++d) {
            knob->setDefaultValue(def.defaultValue[d], d);
            knob->setDisplayMinimum(def.displayMin, d);
            knob->setDisplayMaximum(def.displayMax, d);
        }
        if (def.param == LensModelParams::eParamPFSqueeze) {
            knob->setMinimum(0.);
        }
        group->addKnob(knob);
        params[def.param] = knob;
    }

    KnobBoolPtr intrinsics = AppManager::createKnob<KnobBool>(holder, tr("Use Camera Intrinsics"));
    intrinsics->setName(kSceneLensAttrUseCameraIntrinsics);
    intrinsics->setHintToolTip(tr("Takes the focal length, filmback, lens-centre offset and focus distance a 3DE model needs from "
                                  "the camera instead of from the knobs."));
    intrinsics->setDefaultValue(false);
    intrinsics->setAnimationEnabled(false);
    group->addKnob(intrinsics);
    useCameraIntrinsics = intrinsics;

    KnobIntPtr size = AppManager::createKnob<KnobInt>(holder, tr("Reference Size"), 2);
    size->setName(kSceneLensAttrReferenceSize);
    size->setHintToolTip(tr("The size in pixels of the camera's full aperture the lens was solved for. 0 by 0 leaves it "
                            "unauthored, which skips the aspect check."));
    size->setDefaultValue(0, 0);
    size->setDefaultValue(0, 1);
    size->setMinimum(0, 0);
    size->setMinimum(0, 1);
    size->setDisplayMinimum(0, 0);
    size->setDisplayMinimum(0, 1);
    size->setDisplayMaximum(8192, 0);
    size->setDisplayMaximum(8192, 1);
    size->setAnimationEnabled(false);
    group->addKnob(size);
    referenceSize = size;

    KnobDoublePtr aspect = AppManager::createKnob<KnobDouble>(holder, tr("Pixel Aspect Ratio"));
    aspect->setName(kSceneLensAttrPixelAspectRatio);
    aspect->setHintToolTip(tr("The width over the height of a pixel of the Reference Size."));
    aspect->setDefaultValue(1.);
    aspect->setMinimum(0.001);
    aspect->setDisplayMinimum(0.5);
    aspect->setDisplayMaximum(2.);
    aspect->setAnimationEnabled(false);
    group->addKnob(aspect);
    pixelAspectRatio = aspect;

    updateVisibility();
}

void
SceneLensKnobs::updateVisibility() const
{
    KnobChoicePtr modelKnob = model.lock();
    const int type = modelKnob ? modelKnob->getValue() : 0;
    const unsigned bit = 1u << (unsigned)std::max(0, type);

    for (int i = 0; i < LensModelParams::eParamCount; ++i) {
        setSecretAndDisabled(params[i].lock(), !(LensModelParams::paramModels(i) & bit));
    }
}

bool
SceneLensKnobs::isModel(const KnobI* knob) const
{
    KnobChoicePtr modelKnob = model.lock();

    return modelKnob && (knob == modelKnob.get());
}

bool
SceneLensKnobs::fill(const SceneLayerEdit& edit,
                     SceneLens::LensValues* values,
                     std::string* error) const
{
    KnobChoicePtr modelKnob = model.lock();
    KnobBoolPtr intrinsics = useCameraIntrinsics.lock();
    KnobIntPtr size = referenceSize.lock();
    KnobDoublePtr aspect = pixelAspectRatio.lock();

    if (!modelKnob || !intrinsics || !size || !aspect) {
        *error = EffectInstance::tr("The node is being destroyed").toStdString();

        return false;
    }
    const int type = modelKnob->getValue();
    if (type < 0 || type >= LensModelParams::kModelCount) {
        *error = EffectInstance::tr("The lens model is not valid.").toStdString();

        return false;
    }
    *values = SceneLens::LensValues();
    values->model = (LensModels::ModelType)type;
    values->useCameraIntrinsics = intrinsics->getValue();
    values->referenceWidth = size->getValue(0);
    values->referenceHeight = size->getValue(1);
    values->pixelAspectRatio = aspect->getValue();

    const std::vector<double> frames = SceneNodeAuthoring::getSampleFrames(edit);
    for (const LensModelParams::ParamDef& def : LensModelParams::paramDefs()) {
        KnobDoublePtr knob = params[def.param].lock();
        if (!knob) {
            *error = EffectInstance::tr("The node is being destroyed").toStdString();

            return false;
        }
        if (!LensModelParams::paramUsedBy(def.param, values->model)) {
            continue;
        }
        SceneLens::ParamKeys& keys = values->params[def.param];
        const auto valueAt = [&](double frame) {
            return std::array<double, 2> { knob->getValueAtTime(frame, 0), def.dimensions == 2 ? knob->getValueAtTime(frame, 1) : 0. };
        };
        if (SceneNodeAuthoring::isAnimated(knob)) {
            for (double frame : frames) {
                keys.times.push_back(SceneNodeAuthoring::frameToTimeCode(edit, frame).GetValue());
                keys.values.push_back(valueAt(frame));
            }
        } else {
            keys.values.push_back(valueAt(edit.firstFrame));
        }
    }

    return true;
}

NATRON_NAMESPACE_EXIT
