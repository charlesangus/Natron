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

#ifndef Engine_Nodes_Scene_ComponentThumbnail_h
#define Engine_Nodes_Scene_ComponentThumbnail_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>

#include <QString>

#include "Engine/EngineFwd.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief The thumbnail of a USD component's folder: an 8-bit RGBA PNG with straight alpha, in the
 * colourspace the project gives 8-bit files written to its path, tagged with it.
 **/
namespace ComponentThumbnail {
// The thumbnail's file name in the component's folder.
extern const char* const kFileName;

/**
 * @brief Writes width x height RGBA pixels, 4 floats each, rows top-down, in the project's working
 * space, to path as the thumbnail: unpremultiplied when premultiplied is set, converted to
 * IoColorSpace::defaultOutputSpace(project, path, eFileColorCategory8Bit), clamped and rounded to
 * 8 bits. path is replaced whole or left as it was. Returns false, filling error, on failure.
 **/
bool writePng(const float* rgba,
              int width,
              int height,
              bool premultiplied,
              const Project& project,
              const QString& path,
              std::string* error);

// As writePng(), the pixels being in the colourspace fromSpace rather than the working space.
bool writePngFromSpace(const float* rgba,
                       int width,
                       int height,
                       bool premultiplied,
                       const std::string& fromSpace,
                       const Project& project,
                       const QString& path,
                       std::string* error);

/**
 * @brief Makes the image file source the thumbnail at path: a .png is copied byte for byte, any
 * other format OpenImageIO reads is converted from IoColorSpace::defaultInputSpace() with
 * writePngFromSpace(). Nothing is done when source is path. Returns false, filling error, on
 * failure.
 **/
bool writeFromFile(const Project& project,
                   const QString& source,
                   const QString& path,
                   std::string* error);
} // namespace ComponentThumbnail

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_ComponentThumbnail_h
