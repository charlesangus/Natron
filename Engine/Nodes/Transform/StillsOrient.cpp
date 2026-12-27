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

#include "StillsOrient.h"

#include <algorithm>
#include <optional>
#include <vector>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/KnobTypes.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/IO/RawMetadata.h"
#include "Engine/Nodes/KnobReader.h"
#include "Engine/Nodes/Metadata/ImageMetadata.h"
#include "Engine/Project.h"

NATRON_NAMESPACE_ENTER

using TransformMath::Mat3;

namespace StillsOrientMath {
namespace {
    Orientation
    multiply(const Orientation& a,
             const Orientation& b)
    {
        Orientation r;

        r.xx = a.xx * b.xx + a.xy * b.yx;
        r.xy = a.xx * b.xy + a.xy * b.yy;
        r.yx = a.yx * b.xx + a.yy * b.yx;
        r.yy = a.yx * b.xy + a.yy * b.yy;

        return r;
    }

    Orientation
    make(int xx,
         int xy,
         int yx,
         int yy)
    {
        Orientation r;

        r.xx = xx;
        r.xy = xy;
        r.yx = yx;
        r.yy = yy;

        return r;
    }

    // Clockwise as seen on screen, in y-up pixel space: a quarter turn takes the right-pointing axis
    // to the down-pointing one.
    Orientation
    clockwise(int quarterTurns)
    {
        switch (((quarterTurns % 4) + 4) % 4) {
        case 1:
            return make(0, 1, -1, 0);
        case 2:
            return make(-1, 0, 0, -1);
        case 3:
            return make(0, -1, 1, 0);
        default:
            return Orientation();
        }
    }

    const Orientation kMirrorLeftRight = make(-1, 0, 0, 1);
    const Orientation kMirrorTopBottom = make(1, 0, 0, -1);
} // namespace

Orientation
fromExif(int exifOrientation)
{
    switch (exifOrientation) {
    case 2:
        return kMirrorLeftRight;
    case 3:
        return clockwise(2);
    case 4:
        return multiply(clockwise(2), kMirrorLeftRight);
    case 5:
        return multiply(clockwise(3), kMirrorLeftRight);
    case 6:
        return clockwise(1);
    case 7:
        return multiply(clockwise(1), kMirrorLeftRight);
    case 8:
        return clockwise(3);
    default:
        return Orientation();
    }
}

Orientation
fromManual(int quarterTurns,
           bool flipHorizontal,
           bool flipVertical)
{
    Orientation r = clockwise(quarterTurns);

    if (flipHorizontal) {
        r = multiply(kMirrorLeftRight, r);
    }
    if (flipVertical) {
        r = multiply(kMirrorTopBottom, r);
    }

    return r;
}

RectI
orientedFormat(const RectI& format,
               const Orientation& orientation)
{
    if (!orientation.swapsAxes()) {
        return format;
    }

    return RectI(format.x1, format.y1, format.x1 + format.height(), format.y1 + format.width());
}

double
orientedPixelAspectRatio(double par,
                         const Orientation& orientation)
{
    if ((par <= 0.) || !orientation.swapsAxes()) {
        return par;
    }

    return 1. / par;
}

Mat3
sourceToOutput(const Orientation& o,
               const RectI& format,
               double par)
{
    if (par <= 0.) {
        par = 1.;
    }
    const double w = format.width();
    const double h = format.height();
    // The offset brings the turned box [0, w] x [0, h] back to start at the origin.
    const double tx = (o.xx < 0 ? w : 0.) + (o.xy < 0 ? h : 0.);
    const double ty = (o.yx < 0 ? w : 0.) + (o.yy < 0 ? h : 0.);
    const double x1 = format.x1;
    const double y1 = format.y1;
    const double outPar = orientedPixelAspectRatio(par, o);

    const Mat3 sourceCanonicalToPixel(1. / par, 0., -x1, 0., 1., -y1, 0., 0., 1.);
    const Mat3 turn(o.xx, o.xy, tx, o.yx, o.yy, ty, 0., 0., 1.);
    const Mat3 outputPixelToCanonical(outPar, 0., x1 * outPar, 0., 1., y1, 0., 0., 1.);

    return outputPixelToCanonical * turn * sourceCanonicalToPixel;
}
} // namespace StillsOrientMath

void
StillsOrientOp::createKnobs(KnobHolder* holder,
                            const KnobPagePtr& page)
{
    KnobChoicePtr modeKnob = AppManager::createKnob<KnobChoice>(holder, EffectInstance::tr("Mode"));
    modeKnob->setName(kStillsOrientParamMode);
    modeKnob->setHintToolTip(EffectInstance::tr("Auto (from metadata) turns the picture upright from the EXIF orientation "
                                                "the camera recorded; a picture without one passes through. Manual uses "
                                                "Rotation, Flip Horizontal and Flip Vertical instead."));
    {
        std::vector<ChoiceOption> entries;
        entries.push_back(ChoiceOption("auto", EffectInstance::tr("Auto (from metadata)").toStdString(), ""));
        entries.push_back(ChoiceOption("manual", EffectInstance::tr("Manual").toStdString(), ""));
        modeKnob->populateChoices(entries);
    }
    modeKnob->setDefaultValue((int)eStillsOrientModeAuto);
    modeKnob->setIsMetadataSlave(true);
    page->addKnob(modeKnob);
    mode = modeKnob;

    KnobChoicePtr rotationKnob = AppManager::createKnob<KnobChoice>(holder, EffectInstance::tr("Rotation"));
    rotationKnob->setName(kStillsOrientParamRotation);
    rotationKnob->setHintToolTip(EffectInstance::tr("In Manual mode, the clockwise turn, in degrees. A quarter turn swaps "
                                                    "the width and height of the output format."));
    {
        std::vector<ChoiceOption> entries;
        entries.push_back(ChoiceOption("0", EffectInstance::tr("0").toStdString(), ""));
        entries.push_back(ChoiceOption("90", EffectInstance::tr("90 CW").toStdString(), ""));
        entries.push_back(ChoiceOption("180", EffectInstance::tr("180").toStdString(), ""));
        entries.push_back(ChoiceOption("270", EffectInstance::tr("270 CW").toStdString(), ""));
        rotationKnob->populateChoices(entries);
    }
    rotationKnob->setDefaultValue(0);
    rotationKnob->setIsMetadataSlave(true);
    page->addKnob(rotationKnob);
    rotation = rotationKnob;

    KnobBoolPtr flipHKnob = AppManager::createKnob<KnobBool>(holder, EffectInstance::tr("Flip Horizontal"));
    flipHKnob->setName(kStillsOrientParamFlipHorizontal);
    flipHKnob->setHintToolTip(EffectInstance::tr("In Manual mode, mirrors the turned picture left to right."));
    flipHKnob->setDefaultValue(false);
    flipHKnob->setAddNewLine(false);
    page->addKnob(flipHKnob);
    flipHorizontal = flipHKnob;

    KnobBoolPtr flipVKnob = AppManager::createKnob<KnobBool>(holder, EffectInstance::tr("Flip Vertical"));
    flipVKnob->setName(kStillsOrientParamFlipVertical);
    flipVKnob->setHintToolTip(EffectInstance::tr("In Manual mode, mirrors the turned picture top to bottom."));
    flipVKnob->setDefaultValue(false);
    page->addKnob(flipVKnob);
    flipVertical = flipVKnob;
}

StillsOrientMath::Orientation
StillsOrientOp::orientationFor(const KnobReader& reader,
                               const ImageMetadata& source) const
{
    if (reader.value(mode) == (int)eStillsOrientModeManual) {
        return StillsOrientMath::fromManual(reader.value(rotation), reader.value(flipHorizontal), reader.value(flipVertical));
    }
    if (const std::optional<int> exif = source.getInt(kExifMetadataOrientation)) {
        return StillsOrientMath::fromExif(*exif);
    }

    return StillsOrientMath::Orientation();
}

StillsOrientOp::Params
StillsOrientOp::bake(const KnobReader& reader,
                     const ImageMetadata& source) const
{
    Params p;

    p.time = reader.time();
    p.view = reader.view();
    p.orientation = orientationFor(reader, source);
    if (node) {
        node->getSourceFormat(p.time, p.view, &p.format, &p.par);
    }

    return p;
}

bool
StillsOrientOp::isIdentity(const Params& params,
                           const PassContext& /*context*/) const
{
    return params.orientation.isIdentity() || params.format.isNull();
}

ResampleSettings
StillsOrientOp::settings(const Params& params,
                         const PassContext& context) const
{
    ResampleSettings s;

    s.filter = Resampler::eFilterImpulse;
    s.clamp = false;
    s.edgeMode = context.edgeMode;
    s.invert = false;
    s.transformIsIdentity = isIdentity(params, context);

    return s;
}

bool
StillsOrientOp::transform(const Params& params,
                          const PassContext& context,
                          double /*amount*/,
                          bool invert,
                          Mat3* matrix) const
{
    *matrix = Mat3::identity();
    if (isIdentity(params, context)) {
        return true;
    }
    const Mat3 forward = StillsOrientMath::sourceToOutput(params.orientation, params.format, params.par);
    if (invert) {
        *matrix = forward;

        return true;
    }

    return forward.inverse(matrix);
}

bool
StillsOrientOp::canConcatenate() const
{
    return false;
}

StillsOrient::StillsOrient(NodePtr node)
    : ImageNode<StillsOrientOp>(node)
{
    op().node = this;
}

StillsOrient::~StillsOrient()
{
}

void
StillsOrient::addAcceptedComponents(int inputNb,
                                    std::list<ImageLayerDesc>* comps)
{
    ImageNode<StillsOrientOp>::addAcceptedComponents(inputNb, comps);
    comps->push_back(ImageLayerDesc::getXYComponents());
}

bool
StillsOrient::getInputsHoldingTransform(std::list<int>* /*inputs*/) const
{
    return false;
}

void
StillsOrient::getSourceFormat(double time,
                              ViewIdx view,
                              RectI* format,
                              double* par) const
{
    NodeMetadataConstPtr metadata = getInput(0) ? getInputMetadataAt(0, time, view) : NodeMetadataConstPtr();

    if (metadata) {
        *format = metadata->getOutputFormat();
        *par = metadata->getPixelAspectRatio(-1);
    } else {
        Format f;
        getApp()->getProject()->getProjectDefaultFormat(&f);
        *format = RectI(f.x1, f.y1, f.x2, f.y2);
        *par = f.getPixelAspectRatio();
    }
    if (*par <= 0.) {
        *par = 1.;
    }
}

StillsOrientMath::Orientation
StillsOrient::getOrientation(double time,
                             ViewIdx view) const
{
    KnobReader reader(time, view);

    return op().orientationFor(reader, getSourceMetadata(time, view));
}

StatusEnum
StillsOrient::getRegionOfDefinition(U64 hash,
                                    double time,
                                    const RenderScale& scale,
                                    ViewIdx view,
                                    RectD* rod)
{
    EffectInstancePtr input = getInput(0);

    if (!input) {
        return ImageNode<StillsOrientOp>::getRegionOfDefinition(hash, time, scale, view, rod);
    }
    const RenderScale inputScale = input->supportsRenderScale() ? scale : RenderScale::identity;
    bool isProjectFormat = false;
    RectD srcRoD;
    if (input->getRegionOfDefinition_public(input->getRenderHash(), time, inputScale, view, &srcRoD, &isProjectFormat) == eStatusFailed) {
        return eStatusFailed;
    }
    const StillsOrientMath::Orientation orientation = getOrientation(time, view);
    if (orientation.isIdentity() || srcRoD.isNull() || srcRoD.isInfinite()) {
        *rod = srcRoD;

        return eStatusOK;
    }
    RectI format;
    double par = 1.;
    getSourceFormat(time, view, &format, &par);
    const Mat3 forward = StillsOrientMath::sourceToOutput(orientation, format, par);
    const TransformMath::Point3 corners[4] = {
        TransformMath::Point3(srcRoD.x1, srcRoD.y1, 1.),
        TransformMath::Point3(srcRoD.x2, srcRoD.y1, 1.),
        TransformMath::Point3(srcRoD.x1, srcRoD.y2, 1.),
        TransformMath::Point3(srcRoD.x2, srcRoD.y2, 1.),
    };
    for (int i = 0; i < 4; ++i) {
        const TransformMath::Point3 p = forward * corners[i];
        if (i == 0) {
            rod->x1 = rod->x2 = p.x;
            rod->y1 = rod->y2 = p.y;
        } else {
            rod->x1 = std::min(rod->x1, p.x);
            rod->x2 = std::max(rod->x2, p.x);
            rod->y1 = std::min(rod->y1, p.y);
            rod->y2 = std::max(rod->y2, p.y);
        }
    }

    return eStatusOK;
}

StatusEnum
StillsOrient::getPreferredMetadataAt(double time,
                                     ViewIdx view,
                                     NodeMetadata& metadata)
{
    if (const StatusEnum status = ImageNode<StillsOrientOp>::getPreferredMetadataAt(time, view, metadata); status != eStatusOK) {
        return status;
    }
    const StillsOrientMath::Orientation orientation = getOrientation(time, view);
    if (!orientation.swapsAxes()) {
        return eStatusOK;
    }
    // The metadata being computed hold the source's format and pixel aspect ratio.
    const double par = metadata.getPixelAspectRatio(0);
    metadata.setDerivedOutputFormat(StillsOrientMath::orientedFormat(metadata.getOutputFormat(), orientation));
    if (par > 0.) {
        metadata.setPixelAspectRatio(-1, StillsOrientMath::orientedPixelAspectRatio(par, orientation));
    }

    return eStatusOK;
}

ImageMetadata
StillsOrient::deriveOutputMetadata(double time,
                                   ViewIdx view)
{
    ImageMetadata metadata = ImageNode<StillsOrientOp>::deriveOutputMetadata(time, view);

    // From here on the pixels stand the way this node turned them, whichever mode turned them.
    if (metadata.find(kExifMetadataOrientation)) {
        metadata.setInt(kExifMetadataOrientation, 1);
    }

    return metadata;
}

NATRON_NAMESPACE_EXIT
