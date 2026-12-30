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

#include "PaintThrough.h"

#include <cctype>
#include <cmath>
#include <vector>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Scene/USDTexturePaintView.h"
#include "Engine/Project.h"
#include "Engine/RectD.h"

NATRON_NAMESPACE_ENTER

namespace PaintThrough {
namespace {
    constexpr double kPi = 3.14159265358979323846;

    Matrix3
    multiply(const Matrix3& a,
             const Matrix3& b)
    {
        Matrix3 r;
        for (int i = 0; i < 3; ++i) {
            for (int j = 0; j < 3; ++j) {
                double sum = 0.;
                for (int k = 0; k < 3; ++k) {
                    sum += a[i * 3 + k] * b[k * 3 + j];
                }
                r[i * 3 + j] = sum;
            }
        }

        return r;
    }

    Matrix3
    translation(double x,
                double y)
    {
        return Matrix3 { 1., 0., x, 0., 1., y, 0., 0., 1. };
    }

    Matrix3
    scaling(double x,
            double y)
    {
        return Matrix3 { x, 0., 0., 0., y, 0., 0., 0., 1. };
    }

    Matrix3
    rotation(double degrees)
    {
        const double c = std::cos(degrees * kPi / 180.);
        const double s = std::sin(degrees * kPi / 180.);

        return Matrix3 { c, -s, 0., s, c, 0., 0., 0., 1. };
    }

    // "Bg2" names the knobs bg2, bg2Projection and so on.
    std::string
    scriptPrefix(const std::string& inputLabel)
    {
        std::string prefix = inputLabel;
        if (!prefix.empty()) {
            prefix[0] = (char)std::tolower((unsigned char)prefix[0]);
        }

        return prefix;
    }

    QString
    labelOf(const std::string& inputLabel,
            const char* suffix)
    {
        return QString::fromStdString(inputLabel + " ") + EffectInstance::tr(suffix);
    }
} // namespace

ProjectionEnum
Knobs::getProjection() const
{
    KnobChoicePtr knob = projection.lock();

    return knob && knob->getValue() == (int)eProjectionCamera ? eProjectionCamera : eProjectionViewport;
}

FitModeEnum
Knobs::getFitMode() const
{
    KnobChoicePtr knob = fitMode.lock();
    const int value = knob ? knob->getValue() : (int)eFitModeFill;

    return value == (int)eFitModeHorizontal ? eFitModeHorizontal : (value == (int)eFitModeVertical ? eFitModeVertical : eFitModeFill);
}

Placement
Knobs::getPlacement(double time) const
{
    Placement placement;
    KnobDoublePtr translateKnob = translate.lock();
    KnobDoublePtr rotateKnob = rotate.lock();
    KnobDoublePtr scaleKnob = scale.lock();
    for (int d = 0; d < 2; ++d) {
        if (translateKnob) {
            placement.translate[d] = translateKnob->getValueAtTime(time, d);
        }
        if (scaleKnob) {
            placement.scale[d] = scaleKnob->getValueAtTime(time, d);
        }
    }
    if (rotateKnob) {
        placement.rotateDegrees = rotateKnob->getValueAtTime(time, 0);
    }

    return placement;
}

Knobs
createKnobs(KnobHolder* holder,
            const KnobPagePtr& page,
            const std::string& inputLabel)
{
    Knobs knobs;
    const std::string prefix = scriptPrefix(inputLabel);

    KnobGroupPtr group = AppManager::createKnob<KnobGroup>(holder, inputLabel);
    group->setName(prefix);
    group->setHintToolTip(EffectInstance::tr("How this input is placed on the surface it is painted through.").toStdString());
    group->setDefaultValue(false);
    page->addKnob(group);
    knobs.group = group;

    KnobChoicePtr projectionKnob = AppManager::createKnob<KnobChoice>(holder, labelOf(inputLabel, "Projection"));
    projectionKnob->setName(prefix + "Projection");
    projectionKnob->setHintToolTip(EffectInstance::tr("Viewport projects the input from the current 3D view, placed with Translate, "
                                                      "Rotate and Scale. Camera projects it from the input camera, so it stays "
                                                      "where that camera sees it on the surface.")
                                       .toStdString());
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("viewport", EffectInstance::tr("Viewport").toStdString(),
                                       EffectInstance::tr("Projected from the current 3D view.").toStdString()));
        options.push_back(ChoiceOption("camera", EffectInstance::tr("Camera").toStdString(),
                                       EffectInstance::tr("Projected from the input camera.").toStdString()));
        projectionKnob->populateChoices(options);
    }
    projectionKnob->setDefaultValue((int)eProjectionViewport);
    projectionKnob->setAnimationEnabled(false);
    group->addKnob(projectionKnob);
    knobs.projection = projectionKnob;

    // SceneCameraPathKnobs adds its knobs to a page, so they are moved into the group once made.
    const std::string cameraName = prefix + "Camera";
    const std::string cameraPathName = prefix + "CameraPath";
    knobs.camera.create(holder, page, cameraName.c_str(), cameraPathName.c_str(),
                        EffectInstance::tr("The cameras of the scene: picking one sets the camera path to it."),
                        EffectInstance::tr("The path of the camera the input is projected through. Empty, the first "
                                           "camera of the scene is used."));
    {
        KnobChoicePtr menuKnob = knobs.camera.menu.lock();
        KnobStringPtr pathKnob = knobs.camera.path.lock();
        menuKnob->setLabel(labelOf(inputLabel, "Camera"));
        pathKnob->setLabel(labelOf(inputLabel, "Camera Path"));
        page->removeKnob(menuKnob.get());
        page->removeKnob(pathKnob.get());
        group->addKnob(menuKnob);
        group->addKnob(pathKnob);
    }

    KnobChoicePtr fitKnob = AppManager::createKnob<KnobChoice>(holder, labelOf(inputLabel, "Fit Mode"));
    fitKnob->setName(prefix + "FitMode");
    fitKnob->setHintToolTip(EffectInstance::tr("How the camera's aperture is conformed to the input's format when their "
                                               "shapes differ.")
                                .toStdString());
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("fill", EffectInstance::tr("Fill").toStdString(),
                                       EffectInstance::tr("The aperture fills the format: the side that does not fit is cropped.").toStdString()));
        options.push_back(ChoiceOption("horizontal", EffectInstance::tr("Horizontal").toStdString(),
                                       EffectInstance::tr("The aperture's width fills the format's; its height is cropped or extended.").toStdString()));
        options.push_back(ChoiceOption("vertical", EffectInstance::tr("Vertical").toStdString(),
                                       EffectInstance::tr("The aperture's height fills the format's; its width is cropped or extended.").toStdString()));
        fitKnob->populateChoices(options);
    }
    fitKnob->setDefaultValue((int)eFitModeFill);
    fitKnob->setAnimationEnabled(false);
    group->addKnob(fitKnob);
    knobs.fitMode = fitKnob;

    KnobDoublePtr translateKnob = AppManager::createKnob<KnobDouble>(holder, labelOf(inputLabel, "Translate"), 2);
    translateKnob->setName(prefix + "Translate");
    translateKnob->setHintToolTip(EffectInstance::tr("The input's position from the centre of the view, in view heights.").toStdString());
    translateKnob->setDefaultValue(0., 0);
    translateKnob->setDefaultValue(0., 1);
    for (int i = 0; i < 2; ++i) {
        translateKnob->setDisplayMinimum(-1., i);
        translateKnob->setDisplayMaximum(1., i);
    }
    group->addKnob(translateKnob);
    knobs.translate = translateKnob;

    KnobDoublePtr rotateKnob = AppManager::createKnob<KnobDouble>(holder, labelOf(inputLabel, "Rotate"));
    rotateKnob->setName(prefix + "Rotate");
    rotateKnob->setHintToolTip(EffectInstance::tr("The input's rotation about its centre, in degrees, counter-clockwise.").toStdString());
    rotateKnob->setDefaultValue(0.);
    group->addKnob(rotateKnob);
    knobs.rotate = rotateKnob;

    KnobDoublePtr scaleKnob = AppManager::createKnob<KnobDouble>(holder, labelOf(inputLabel, "Scale"), 2);
    scaleKnob->setName(prefix + "Scale");
    scaleKnob->setHintToolTip(EffectInstance::tr("The input's size, as a multiple of the size that fits the view's height.").toStdString());
    scaleKnob->setDefaultValue(1., 0);
    scaleKnob->setDefaultValue(1., 1);
    for (int i = 0; i < 2; ++i) {
        scaleKnob->setDisplayMinimum(0., i);
        scaleKnob->setDisplayMaximum(4., i);
    }
    group->addKnob(scaleKnob);
    knobs.scale = scaleKnob;

    return knobs;
}

Matrix3
placementToPaintSpace(const Placement& placement,
                      double inputAspect,
                      double sessionAspect)
{
    const RectD bounds = USDTexturePaintView::paintSpaceBounds(sessionAspect);
    const double viewHeight = bounds.height();
    const double centreX = (bounds.x1 + bounds.x2) / 2.;
    const double centreY = (bounds.y1 + bounds.y2) / 2.;

    Matrix3 m = translation(-0.5, -0.5);
    m = multiply(scaling(inputAspect * viewHeight, viewHeight), m);
    m = multiply(scaling(placement.scale[0], placement.scale[1]), m);
    m = multiply(rotation(placement.rotateDegrees), m);
    m = multiply(translation(centreX + placement.translate[0] * viewHeight,
                             centreY + placement.translate[1] * viewHeight),
                 m);

    return m;
}

void
applyMatrix(const Matrix3& matrix,
            double u,
            double v,
            double* x,
            double* y)
{
    *x = matrix[0] * u + matrix[1] * v + matrix[2];
    *y = matrix[3] * u + matrix[4] * v + matrix[5];
}

bool
invertAffine(const Matrix3& matrix,
             Matrix3* inverse)
{
    const Matrix3& m = matrix;
    const double det = m[0] * m[4] - m[1] * m[3];

    if (!std::isfinite(det) || (det == 0.)) {
        return false;
    }
    Matrix3 inv = { m[4] / det, -m[1] / det, 0., -m[3] / det, m[0] / det, 0., 0., 0., 1. };
    inv[2] = -(inv[0] * m[2] + inv[1] * m[5]);
    inv[5] = -(inv[3] * m[2] + inv[4] * m[5]);
    *inverse = inv;

    return true;
}

namespace {
    RectD
    projectFormatRegion(const EffectInstancePtr& effect)
    {
        const AppInstancePtr app = effect ? effect->getApp() : AppInstancePtr();
        Format format;

        if (app && app->getProject()) {
            app->getProject()->getProjectDefaultFormat(&format);
        }

        return format.toCanonicalFormat();
    }
} // anon namespace

bool
inputRegion(const EffectInstancePtr& input,
            double time,
            ViewIdx view,
            RectD* region,
            bool* infiniteWithoutFormat)
{
    bool isProjectFormat = false;

    if (infiniteWithoutFormat) {
        *infiniteWithoutFormat = false;
    }
    if (!input || (input->getRegionOfDefinition_public(input->getRenderHash(), time, RenderScale::identity, view, region, &isProjectFormat) == eStatusFailed)) {
        return false;
    }
    if (region->isInfinite()) {
        *region = projectFormatRegion(input);
        if (region->isNull() && infiniteWithoutFormat) {
            *infiniteWithoutFormat = true;
        }
    }

    return true;
}

double
projectFormatAspect(const EffectInstancePtr& effect)
{
    const RectD region = projectFormatRegion(effect);

    return (region.isNull() || !(region.height() > 0.)) ? 0. : region.width() / region.height();
}

double
inputAspect(const EffectInstancePtr& input,
            double time,
            ViewIdx view)
{
    RectD region;

    if (!inputRegion(input, time, view, &region) || region.isNull() || !(region.height() > 0.)) {
        return 0.;
    }

    return region.width() / region.height();
}
} // namespace PaintThrough

NATRON_NAMESPACE_EXIT
