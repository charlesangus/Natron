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

#include "DeepAdjustBBox.h"

#include <cfloat>
#include <string>
#include <vector>

#include "Engine/DeepImage.h"
#include "Engine/KnobTypes.h"
#include "Engine/NodeMetadata.h"
#include "Engine/RectD.h"

NATRON_NAMESPACE_ENTER

void
DeepAdjustBBox::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));

    KnobDoublePtr addPixels = createKnob<KnobDouble>(tr("Add Pixels"), 2);
    addPixels->setName(kDeepAdjustBBoxParamAddPixels);
    addPixels->setHintToolTip(tr("The pixels added to the region of definition on the left and right, and below "
                                 "and above. A negative count removes pixels."));
    for (int i = 0; i < 2; ++i) {
        addPixels->setDefaultValue(0., i);
        addPixels->setMinimum(-DBL_MAX, i);
        addPixels->setMaximum(DBL_MAX, i);
        addPixels->setDisplayMinimum(-1024., i);
        addPixels->setDisplayMaximum(1024., i);
    }
    page->addKnob(addPixels);
    _addPixels = addPixels;
}

RectD
DeepAdjustBBox::adjustRegion(const RectD& rod,
                             double addX,
                             double addY)
{
    RectD result(rod.x1 - addX, rod.y1 - addY, rod.x2 + addX, rod.y2 + addY);

    if (result.x2 < result.x1) {
        result.x1 = result.x2 = (rod.x1 + rod.x2) / 2.;
    }
    if (result.y2 < result.y1) {
        result.y1 = result.y2 = (rod.y1 + rod.y2) / 2.;
    }

    return result;
}

StatusEnum
DeepAdjustBBox::getRegionOfDefinition(U64 /*hash*/,
                                      double time,
                                      const RenderScale& scale,
                                      ViewIdx view,
                                      RectD* rod)
{
    EffectInstancePtr input = getInput(0);

    if (!input) {
        return eStatusReplyDefault;
    }
    bool isProjectFormat = false;
    RectD inputRoD;
    const StatusEnum status = input->getRegionOfDefinition_public(input->getRenderHash(), time, scale, view, &inputRoD, &isProjectFormat);
    if (status == eStatusFailed) {
        return status;
    }
    KnobDoublePtr addPixels = _addPixels.lock();
    const double addX = addPixels ? addPixels->getValueAtTime(time, 0, view) : 0.;
    const double addY = addPixels ? addPixels->getValueAtTime(time, 1, view) : 0.;
    // Pixels are counted on the input's pixel grid, whose columns are par canonical units wide.
    NodeMetadataConstPtr metadata = input->getRenderMetadata(time, view);
    const double par = metadata ? metadata->getPixelAspectRatio(-1) : 1.;
    *rod = adjustRegion(inputRoD, addX * par, addY);

    return eStatusOK;
}

Route
DeepAdjustBBox::route(double time,
                      ViewIdx view)
{
    if (!getInput(0)) {
        return Route::none();
    }
    KnobDoublePtr addPixels = _addPixels.lock();
    if (addPixels && ((addPixels->getValueAtTime(time, 0, view) != 0.) || (addPixels->getValueAtTime(time, 1, view) != 0.))) {
        return Route::none();
    }

    return Route::input(0, time);
}

StatusEnum
DeepAdjustBBox::renderDeep(const DeepRenderActionArgs& args)
{
    const DeepImagePtr input = getInput(0) ? args.getInputDeepImage(0) : DeepImagePtr();

    // An unconnected Source renders as no samples and no channels, which the output starts as.
    if (!input) {
        return eStatusOK;
    }

    return renderDeepReshapingChannels(args, input, std::vector<std::string>(), std::vector<std::string>());
}

NATRON_NAMESPACE_EXIT
