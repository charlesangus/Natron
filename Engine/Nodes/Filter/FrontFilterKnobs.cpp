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

#include "FrontFilterKnobs.h"

#include <algorithm>
#include <cfloat>
#include <cmath>
#include <string>
#include <vector>

#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Filter/BokehKernel.h"
#include "Engine/Nodes/Filter/LensAberration.h"
#include "Engine/Nodes/Filter/TracedLens.h"
#include "Engine/Nodes/KnobReader.h"

NATRON_NAMESPACE_ENTER

namespace {
// The soft ring of the built-in shapes, as a fraction of their radius.
const double kShapeSoftness = 0.1;

double
finiteOr(double value,
         double fallback)
{
    return std::isfinite(value) ? value : fallback;
}

KnobDoublePtr
addNumber(KnobHolder* holder,
          const KnobGroupPtr& group,
          const char* name,
          const QString& label,
          const QString& hint,
          double minimum,
          double maximum,
          double displayMinimum,
          double displayMaximum,
          double defaultValue)
{
    KnobDoublePtr knob = AppManager::createKnob<KnobDouble>(holder, label);

    knob->setName(name);
    knob->setHintToolTip(hint.toStdString());
    knob->setMinimum(minimum);
    knob->setMaximum(maximum);
    knob->setDisplayMinimum(displayMinimum);
    knob->setDisplayMaximum(displayMaximum);
    knob->setDefaultValue(defaultValue);
    group->addKnob(knob);

    return knob;
}
} // anonymous namespace

void
FrontFilterKnobs::addKnobs(KnobHolder* holder,
                           const KnobPagePtr& page)
{
    KnobGroupPtr group = AppManager::createKnob<KnobGroup>(holder, EffectInstance::tr("Front Filter"));
    group->setName(kFrontFilterGroup);
    group->setHintToolTip(EffectInstance::tr("A filter, dirt or a matte box in front of the lens. Each position's bokeh sees the filter through the patch of it that "
                                             "its own rays cross. The Image shape reads the FrontFilter input; the other shapes are built in and ignore it. "
                                             "Not used with the Image kernel type.")
                              .toStdString());
    group->setDefaultValue(false);
    page->addKnob(group);

    KnobChoicePtr shape = AppManager::createKnob<KnobChoice>(holder, EffectInstance::tr("Front Filter Shape"));
    shape->setName(kFrontFilterShape);
    shape->setHintToolTip(EffectInstance::tr("What the filter is. Off leaves the bokeh as it is. Image reads the FrontFilter input's transmission "
                                             "(the mean of its colour channels, white lets light through); without a connected input it is Off. "
                                             "Round Filter is a clear disc with a soft ring, Square Mattebox a clear square; both ignore the input.")
                              .toStdString());
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("off", EffectInstance::tr("Off").toStdString(), ""));
        options.push_back(ChoiceOption("image", EffectInstance::tr("Image").toStdString(), ""));
        options.push_back(ChoiceOption("round", EffectInstance::tr("Round Filter").toStdString(), ""));
        options.push_back(ChoiceOption("square", EffectInstance::tr("Square Mattebox").toStdString(), ""));
        shape->populateChoices(options);
    }
    shape->setDefaultValue(FrontFilterValues::eShapeOff);
    shape->setAnimationEnabled(false);
    group->addKnob(shape);
    _shape = shape;

    _size = addNumber(holder, group, kFrontFilterSize, EffectInstance::tr("Front Filter Size"),
                      EffectInstance::tr("The filter's size relative to the front element's clear diameter: 1 just covers the element, less shows its edge in the bokeh."),
                      0.01, DBL_MAX, 0.1, 4., 1.);

    KnobBoolPtr atStop = AppManager::createKnob<KnobBool>(holder, EffectInstance::tr("Front Filter At Stop"));
    atStop->setName(kFrontFilterAtStop);
    atStop->setHintToolTip(EffectInstance::tr("Puts the filter at the aperture stop instead of on the front element: every position then sees the "
                                              "same patch of it, shaped like the bokeh, and its size is relative to the iris.")
                               .toStdString());
    atStop->setDefaultValue(false);
    atStop->setAnimationEnabled(false);
    group->addKnob(atStop);
    _atStop = atStop;

    _parallax = addNumber(holder, group, kFrontFilterParallax, EffectInstance::tr("Front Filter Parallax"),
                          EffectInstance::tr("How far the filter sits in front of the front element, in front-element diameters. Each position's light reaches the lens at "
                                             "the angle of its chief ray, so further out it crosses the filter further off centre: a position on the right sees more of "
                                             "the filter's left side as the distance grows. A procedural kernel takes the angle from the Focal Length and Film Back "
                                             "Width. 0 puts the filter on the element. Front Filter At Stop ignores it."),
                          -DBL_MAX, DBL_MAX, 0., 2., 0.5);

    _shading = addNumber(holder, group, kFrontFilterShading, EffectInstance::tr("Front Filter Shading"),
                         EffectInstance::tr("How much of the filter's darkening of the field joins the lens's vignetting, in the Absolute and Relative "
                                            "Lens Vignetting Modes. 1 is the full falloff, 0 keeps the filter's shape in the bokeh only."),
                         0., 1., 0., 1., 1.);

    KnobChoicePtr mode = AppManager::createKnob<KnobChoice>(holder, EffectInstance::tr("Front Filter Mode"));
    mode->setName(kFrontFilterMode);
    mode->setHintToolTip(EffectInstance::tr("Transmission darkens the light the filter covers. Pupil Phase reads the filter as a surface that bends "
                                            "light by Phase Strength and does not darken it.")
                             .toStdString());
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("transmission", EffectInstance::tr("Transmission").toStdString(), ""));
        options.push_back(ChoiceOption("pupilPhase", EffectInstance::tr("Pupil Phase").toStdString(), ""));
        mode->populateChoices(options);
    }
    mode->setDefaultValue(FrontFilterValues::eModeTransmission);
    mode->setAnimationEnabled(false);
    group->addKnob(mode);
    _mode = mode;

    _phaseStrength = addNumber(holder, group, kFrontFilterPhaseStrength, EffectInstance::tr("Phase Strength"),
                               EffectInstance::tr("Pupil Phase only: the sensor travel, in mm, at the iris edge for a ramp from black to white across the iris. A ray "
                                                  "travels twice this times the filter's difference from its average over the iris, so a flat filter travels none. "
                                                  "The sign flips the direction."),
                               -DBL_MAX, DBL_MAX, -1., 1., 0.2);
}

FrontFilterValues
FrontFilterKnobs::read(const KnobReader& reader) const
{
    FrontFilterValues v;

    v.shape = std::clamp((int)reader.value(_shape), 0, (int)FrontFilterValues::eShapeSquare);
    v.size = std::max(0.01, finiteOr(reader.value(_size), 1.));
    v.atStop = reader.value(_atStop);
    v.parallax = finiteOr(reader.value(_parallax), 0.5);
    v.shading = std::clamp(finiteOr(reader.value(_shading), 1.), 0., 1.);
    v.mode = std::clamp((int)reader.value(_mode), 0, (int)FrontFilterValues::eModePupilPhase);
    v.phaseStrength = finiteOr(reader.value(_phaseStrength), 0.2);

    return v;
}

bool
FrontFilterKnobs::apply(const FrontFilterValues& values,
                        bool connected,
                        double cornerSlope,
                        BokehShapeParams* shape,
                        LensAberrationParams* lens,
                        TracedLensSettings* traced)
{
    traced->pupilPhase = false;
    if ((shape->shape == BokehShape::Image) || (values.shape == FrontFilterValues::eShapeOff) || ((values.shape == FrontFilterValues::eShapeImage) && !connected)) {
        return false;
    }
    if (values.mode == FrontFilterValues::eModePupilPhase) {
        // Only a traced lens has a pupil to bend, and only an image has values to bend it by.
        if (!traced->enabled || (values.shape != FrontFilterValues::eShapeImage)) {
            return false;
        }
        traced->pupilPhase = true;
        traced->table.terms.phase = Optics::PupilPhase();
        traced->table.terms.phase.strength = values.phaseStrength;
        traced->table.terms.phase.size = values.size;

        return true;
    }
    BokehFrontFilter filter;
    filter.size = values.size;
    filter.atStop = values.atStop;
    filter.parallax = values.parallax;
    filter.cornerSlope = traced->enabled ? 0. : cornerSlope;
    switch (values.shape) {
    case FrontFilterValues::eShapeImage:
        filter.shape = BokehFrontFilter::Shape::Image;
        break;
    case FrontFilterValues::eShapeRound:
        filter.shape = BokehFrontFilter::Shape::Round;
        filter.softness = kShapeSoftness;
        break;
    default:
        filter.shape = BokehFrontFilter::Shape::Square;
        filter.softness = kShapeSoftness;
        break;
    }
    if (traced->enabled) {
        traced->frontFilter = filter;
        traced->stages.frontFilter = filter;
        traced->stages.frontFilterShading = values.shading;
        if (!filter.atStop) {
            traced->table.frontFootprint = true;
        }
    } else {
        shape->frontFilter = filter;
        lens->perCell = true;
    }

    return filter.shape == BokehFrontFilter::Shape::Image;
}

double
FrontFilterKnobs::thinLensCornerSlope(double focalLengthMm,
                                      double filmBackWidthMm,
                                      double diagonal)
{
    if (!(focalLengthMm > 0.) || !(filmBackWidthMm > 0.)) {
        return 0.;
    }
    const double slope = 0.5 * filmBackWidthMm * std::max(1., diagonal) / focalLengthMm;

    return std::isfinite(slope) ? slope : 0.;
}

void
FrontFilterKnobs::setImage(const BokehFrontFilter& filter,
                           BokehShapeParams* shape,
                           TracedLensSettings* traced)
{
    if (traced->pupilPhase) {
        traced->table.terms.phase.setImage(filter.image, filter.imageWidth, filter.imageHeight, filter.imageHash ^ ((uint64_t)filter.imageWidth << 32) ^ (uint64_t)filter.imageHeight);

        return;
    }
    const auto copy = [&filter](BokehFrontFilter* to) {
        to->image = filter.image;
        to->imageWidth = filter.imageWidth;
        to->imageHeight = filter.imageHeight;
        to->imageHash = filter.imageHash;
    };
    if (traced->enabled) {
        copy(&traced->frontFilter);
        copy(&traced->stages.frontFilter);
    } else {
        copy(&shape->frontFilter);
    }
}

void
FrontFilterKnobs::refresh(KnobHolder* holder,
                          bool imageKernel,
                          bool tracedLens) const
{
    for (const char* name : { kFrontFilterShape, kFrontFilterSize, kFrontFilterAtStop, kFrontFilterParallax, kFrontFilterShading }) {
        KnobIPtr knob = holder->getKnobByName(name);
        if (knob) {
            knob->setAllDimensionsEnabled(!imageKernel);
        }
    }
    KnobChoicePtr mode = _mode.lock();
    if (mode) {
        mode->setAllDimensionsEnabled(!imageKernel && tracedLens);
    }
    KnobIPtr strength = holder->getKnobByName(kFrontFilterPhaseStrength);
    if (strength) {
        strength->setAllDimensionsEnabled(!imageKernel && tracedLens && mode && (mode->getValue() == FrontFilterValues::eModePupilPhase));
    }
}

bool
FrontFilterKnobs::knobChanged(KnobI* k) const
{
    KnobChoicePtr mode = _mode.lock();

    return mode && (k == mode.get());
}

NATRON_NAMESPACE_EXIT
