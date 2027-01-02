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

#include "Serialization/ProjectReservedNames.h"

NATRON_NAMESPACE_ENTER
namespace Serialization {

const std::set<std::string>&
projectReservedNames()
{
    static const std::set<std::string> names = {
        "Settings",
        "Views",
        "Layers",
        "Color",
        "Info",
        "Python",
        "projectPaths",
        "outputFormat",
        "newFormat",
        "formatEdited",
        "autoPreviews",
        "frameRange",
        "lockRange",
        "frameRangeEdited",
        "frameRate",
        "upAxis",
        "metersPerUnit",
        "materialsScope",
        "viewsList",
        "setupForStereo",
        "defaultLayers",
        "ocioConfig",
        "ocioConfigFile",
        "workingSpace",
        "colorSpace8Bit",
        "colorSpace16Bit",
        "colorSpaceLog",
        "colorSpaceFloat",
        "viewerDisplay",
        "viewerView",
        "viewerProcess",
        "projectName",
        "projectPath",
        "softwareVersion",
        "originalAuthor",
        "lastAuthor",
        "creationDate",
        "lastSaveDate",
        "comments",
        "afterProjectLoad",
        "beforeProjectSave",
        "beforeProjectClose",
        "afterNodeCreated",
        "beforeNodeRemoval",
    };

    return names;
}

bool
isProjectReservedName(const std::string& name)
{
    return projectReservedNames().count(name) != 0;
}

} // namespace Serialization
NATRON_NAMESPACE_EXIT
