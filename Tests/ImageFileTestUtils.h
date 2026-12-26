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

#ifndef Tests_ImageFileTestUtils_h
#define Tests_ImageFileTestUtils_h

#include <string>
#include <vector>

/// Reads one channel of a single-part, scanline, uncompressed, 32-bit float EXR (what a Write
/// with bitDepth=32f and compression=none produces); false with \p error set otherwise.
bool readExrChannel(const std::string& path,
                    const std::string& channelName,
                    std::vector<float>* outValues,
                    int* outWidth,
                    int* outHeight,
                    std::string* error);

struct ImageFileInfo {
    int width = 0;
    int height = 0;
    int channels = 0;
    int bitsPerSample = 0;
    std::string format; ///< the OIIO format name, such as "jpeg" or "tiff"
};

/// Reads the size, depth and format of any image file OpenImageIO can open.
bool readImageFileInfo(const std::string& path,
                       ImageFileInfo* info,
                       std::string* error);

#endif // Tests_ImageFileTestUtils_h
