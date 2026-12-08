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

#include "DeepCopyBBox.h"

#include <string>
#include <vector>

#include "Engine/DeepImage.h"
#include "Engine/RectD.h"

NATRON_NAMESPACE_ENTER

StatusEnum
DeepCopyBBox::getRegionOfDefinition(U64 /*hash*/,
                                    double time,
                                    const RenderScale& scale,
                                    ViewIdx view,
                                    RectD* rod)
{
    EffectInstancePtr input = getInput(kDeepCopyBBoxInputBBox);

    if (!input) {
        input = getInput(kDeepCopyBBoxInputSource);
    }
    if (!input) {
        return eStatusReplyDefault;
    }
    bool isProjectFormat = false;

    return input->getRegionOfDefinition_public(input->getRenderHash(), time, scale, view, rod, &isProjectFormat);
}

Route
DeepCopyBBox::route(double time,
                    ViewIdx /*view*/)
{
    if (!getInput(kDeepCopyBBoxInputSource) || getInput(kDeepCopyBBoxInputBBox)) {
        return Route::none();
    }

    return Route::input(kDeepCopyBBoxInputSource, time);
}

StatusEnum
DeepCopyBBox::renderDeep(const DeepRenderActionArgs& args)
{
    const DeepImagePtr input = getInput(kDeepCopyBBoxInputSource) ? args.getInputDeepImage(kDeepCopyBBoxInputSource) : DeepImagePtr();

    // An unconnected Source renders as no samples and no channels, which the output starts as.
    if (!input) {
        return eStatusOK;
    }

    return renderDeepReshapingChannels(args, input, std::vector<std::string>(), std::vector<std::string>());
}

NATRON_NAMESPACE_EXIT
