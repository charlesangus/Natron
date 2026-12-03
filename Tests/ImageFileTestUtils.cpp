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

#include "ImageFileTestUtils.h"

#include <cstdint>
#include <cstring>
#include <fstream>

#include <OpenImageIO/imageio.h>

namespace {
struct ExrChannelInfo {
    std::string name;
    int32_t pixelType;
};

bool
readExrCString(std::ifstream& in,
               std::string* out)
{
    out->clear();
    char c;
    while (in.get(c)) {
        if (c == '\0') {
            return true;
        }
        out->push_back(c);
    }

    return false;
}

template <typename T>
bool
readExrPod(std::ifstream& in,
           T* out)
{
    in.read(reinterpret_cast<char*>(out), sizeof(T));

    return bool(in);
}
} // namespace

// Same rationale as RenderRange_Test.cpp's readExrFirstPixelRed, generalized to the whole
// image instead of a single pixel: the Write is configured below with bitDepth=32f and
// compression=none, giving a single-part, scanline, uncompressed, 32-bit float layout that
// a small hand-rolled reader can parse exactly, rather than linking OpenImageIO/OpenEXR into
// the Tests binary. This is what lets the "renders identically" test below compare every
// pixel of the two renders instead of only their first one.
bool
readExrChannel(const std::string& path,
               const std::string& channelName,
               std::vector<float>* outValues,
               int* outWidth,
               int* outHeight,
               std::string* error)
{
    std::ifstream in(path, std::ios::binary);

    if (!in) {
        *error = "cannot open file";

        return false;
    }

    char magic[4];
    in.read(magic, 4);
    static const char kMagic[4] = { 0x76, 0x2f, 0x31, 0x01 };
    if (!in || (std::memcmp(magic, kMagic, 4) != 0)) {
        *error = "bad magic number";

        return false;
    }

    int32_t version = 0;
    if (!readExrPod(in, &version)) {
        *error = "cannot read version field";

        return false;
    }
    if (version & 0x200) {
        *error = "tiled EXR files are not supported by this test's parser";

        return false;
    }
    if (version & 0x1000) {
        *error = "deep EXR files are not supported by this test's parser";

        return false;
    }
    if (version & 0x2000) {
        *error = "multipart EXR files are not supported by this test's parser";

        return false;
    }

    std::vector<ExrChannelInfo> channels;
    int32_t dataWindow[4] = { 0, 0, 0, 0 };
    bool haveDataWindow = false;
    int compression = -1;

    for (;;) {
        std::string name;
        if (!readExrCString(in, &name)) {
            *error = "truncated header (attribute name)";

            return false;
        }
        if (name.empty()) {
            break;
        }
        std::string type;
        if (!readExrCString(in, &type)) {
            *error = "truncated header (attribute type)";

            return false;
        }
        int32_t size = 0;
        if (!readExrPod(in, &size) || (size < 0)) {
            *error = "truncated header (attribute size)";

            return false;
        }
        std::vector<char> data(size);
        if ((size > 0) && !in.read(data.data(), size)) {
            *error = "truncated attribute data for " + name;

            return false;
        }

        if (name == "channels") {
            size_t pos = 0;
            while (pos < data.size()) {
                std::string cname;
                while ((pos < data.size()) && (data[pos] != '\0')) {
                    cname.push_back(data[pos]);
                    ++pos;
                }
                if (pos >= data.size()) {
                    break;
                }
                ++pos; // the channel name's null terminator
                if (cname.empty()) {
                    break; // empty name terminates the channel list
                }
                if (pos + 16 > data.size()) {
                    *error = "malformed channel list entry for " + cname;

                    return false;
                }
                int32_t pixelType = 0;
                std::memcpy(&pixelType, &data[pos], 4);
                pos += 16; // pixelType(4) + pLinear/reserved(4) + xSampling(4) + ySampling(4)
                channels.push_back(ExrChannelInfo { cname, pixelType });
            }
        } else if ((name == "compression") && (size >= 1)) {
            compression = static_cast<unsigned char>(data[0]);
        } else if ((name == "dataWindow") && (size >= 16)) {
            std::memcpy(dataWindow, data.data(), 16);
            haveDataWindow = true;
        }
    }

    if (!haveDataWindow) {
        *error = "no dataWindow attribute found";

        return false;
    }
    if (compression != 0) {
        *error = "expected NO_COMPRESSION, found compression id " + std::to_string(compression);

        return false;
    }

    int channelIndex = -1;
    std::string foundNames;
    for (size_t i = 0; i < channels.size(); ++i) {
        if (!foundNames.empty()) {
            foundNames += ",";
        }
        foundNames += channels[i].name;
        if ((channelIndex < 0) && (channels[i].name == channelName)) {
            channelIndex = static_cast<int>(i);
        }
    }
    if (channelIndex < 0) {
        *error = "no " + channelName + " channel found, channels were: " + foundNames;

        return false;
    }
    if (channels[channelIndex].pixelType != 2 /* FLOAT, per the OpenEXR spec */) {
        *error = channelName + " channel is not 32-bit float";

        return false;
    }

    const int width = dataWindow[2] - dataWindow[0] + 1;
    const int height = dataWindow[3] - dataWindow[1] + 1;

    *outWidth = width;
    *outHeight = height;
    outValues->assign(static_cast<size_t>(width) * static_cast<size_t>(height), 0.f);

    size_t byteOffset = 0;
    for (int i = 0; i < channelIndex; ++i) {
        const int bytesPerSample = (channels[i].pixelType == 1 /* HALF */) ? 2 : 4;
        byteOffset += static_cast<size_t>(width) * bytesPerSample;
    }

    for (int row = 0; row < height; ++row) {
        int64_t offset = 0;
        if (!readExrPod(in, &offset)) {
            *error = "cannot read the scanline offset table";

            return false;
        }

        const std::streampos afterOffsetEntry = in.tellg();

        in.seekg(offset, std::ios::beg);
        int32_t y = 0;
        int32_t chunkDataSize = 0;
        if (!readExrPod(in, &y) || !readExrPod(in, &chunkDataSize) || (chunkDataSize < 0)) {
            *error = "cannot read the scanline chunk header";

            return false;
        }

        std::vector<char> chunk(chunkDataSize);
        if (!in.read(chunk.data(), chunkDataSize)) {
            *error = "truncated scanline pixel data";

            return false;
        }
        if (byteOffset + static_cast<size_t>(width) * 4 > chunk.size()) {
            *error = "scanline data too small to hold the requested channel";

            return false;
        }

        const int rowIndex = y - dataWindow[1];
        if ((rowIndex < 0) || (rowIndex >= height)) {
            *error = "scanline y is outside dataWindow";

            return false;
        }
        std::memcpy(&(*outValues)[static_cast<size_t>(rowIndex) * width], &chunk[byteOffset], static_cast<size_t>(width) * 4);

        in.seekg(afterOffsetEntry);
    }

    return true;
} // readExrChannel

bool
readImageFileInfo(const std::string& path,
                  ImageFileInfo* info,
                  std::string* error)
{
    OIIO::ImageInput::unique_ptr input = OIIO::ImageInput::open(path);
    if (!input) {
        *error = "cannot open " + path + ": " + OIIO::geterror();

        return false;
    }
    const OIIO::ImageSpec& spec = input->spec();
    info->width = spec.width;
    info->height = spec.height;
    info->channels = spec.nchannels;
    info->bitsPerSample = static_cast<int>(spec.format.size() * 8);
    info->format = input->format_name();
    input->close();

    return true;
}
