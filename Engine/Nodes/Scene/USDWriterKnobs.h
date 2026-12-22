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

#ifndef Engine_Nodes_Scene_USDWriterKnobs_h
#define Engine_Nodes_Scene_USDWriterKnobs_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>

#include <QString>

#include "Engine/EngineFwd.h"

// Free of USD, as the node headers that include it must be.

NATRON_NAMESPACE_ENTER

// The controls every node that writes USD files shares: Asset Paths, Export Live Textures and the frame range.
namespace UsdWriterKnobs {
/**
 * @brief Adds to page the Asset Paths choice, Relative or Absolute (USDWrite::PathModeEnum),
 * named name, defaulting to Relative.
 **/
KnobChoicePtr createPathMode(KnobHolder* holder,
                             const KnobPagePtr& page,
                             const std::string& name,
                             const QString& toolTip);

// Adds to page the Export Live Textures toggle, named name, on by default.
KnobBoolPtr createExportLiveTextures(KnobHolder* holder,
                                     const KnobPagePtr& page,
                                     const std::string& name,
                                     const QString& toolTip);

struct FrameRangeSpec {
    std::string frameRangeName;
    std::string firstFrameName;
    std::string lastFrameName;
    QString frameRangeToolTip;
    QString firstFrameToolTip;
    QString lastFrameToolTip;
};

// The Frame Range choice (USDWrite::FrameRangeEnum) and the First Frame and Last Frame it shows when Manual.
struct FrameRangeKnobs {
    KnobChoiceWPtr frameRange;
    KnobIntWPtr firstFrame;
    KnobIntWPtr lastFrame;
};

// Adds the three knobs to page, Project by default, and hides First and Last Frame.
FrameRangeKnobs createFrameRange(KnobHolder* holder,
                                 const KnobPagePtr& page,
                                 const FrameRangeSpec& spec);

// Shows and enables First and Last Frame only when the range is Manual.
void refresh(const FrameRangeKnobs& knobs);

/**
 * @brief For a knobChanged() of k: when k is the Frame Range choice, seeds a 0 to 0 Manual range
 * from app's frame range, refreshes the knobs and returns true; otherwise returns false.
 **/
bool onKnobChanged(const FrameRangeKnobs& knobs,
                   const KnobI* k,
                   const AppInstancePtr& app);

// The Manual range, or app's frame range.
void getFrameRange(const FrameRangeKnobs& knobs,
                   const AppInstancePtr& app,
                   double* first,
                   double* last);

bool dependsOnProjectFrameRange(const FrameRangeKnobs& knobs);
} // namespace UsdWriterKnobs

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_USDWriterKnobs_h
