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

#ifndef Engine_Photo_PhotoTemplates_h
#define Engine_Photo_PhotoTemplates_h

#include "Global/Macros.h"

#include <string>
#include <vector>

NATRON_NAMESPACE_ENTER

/// The id of the built-in take a photo take starts from when no template is chosen.
extern const char* const kPhotoBuiltinTemplateId;

/// A project in photoTemplatesFolder() that a new take can start from.
struct PhotoTemplate {
    std::string id; ///< the file or folder name, extension included
    std::string name; ///< id without its extension; the whole id when another template has the same name
    std::string path; ///< absolute
};

/// "<home>/.Natron/PhotoTemplates", the folder the user saves photo templates into. Created when
/// missing, so the user can find it; call this where the folder is shown, not to list it.
std::string photoTemplatesFolder();

/// The same path as photoTemplatesFolder(), without creating the folder.
std::string photoTemplatesFolderPath();

/// The projects directly in photoTemplatesFolder() that Project::classifyOpenTarget accepts:
/// bundle files and bundle folders, sorted by name, case-insensitively. Reads the folder on
/// every call.
std::vector<PhotoTemplate> listPhotoTemplates();

/// The absolute path of the listed template id; empty for kPhotoBuiltinTemplateId, an empty id or
/// an id no longer listed.
std::string photoTemplatePath(const std::string& id);

NATRON_NAMESPACE_EXIT

#endif // Engine_Photo_PhotoTemplates_h
