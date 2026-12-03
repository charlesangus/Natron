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

#include "ZipArchive.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>
#include <span>
#include <stdexcept>
#include <string>

#include <OpenImageIO/filesystem.h>

#include "Engine/Nodes/IO/LayeredDocs/LayeredDocument.h"

NATRON_NAMESPACE_ENTER

namespace LayeredDocs {
namespace {
    const int kMaxPngSide = 300000;
    // Deflate expands a byte to at most 1032; a PNG holds at least a bit per pixel and a filter
    // byte per row, so one whose member is too small for its dimensions is refused unread.
    const std::uint64_t kMaxDeflateRatio = 1032;
    const std::uint64_t kDeflateSlack = 4096;

    bool
    readWholeFile(const std::string& path,
                  std::vector<std::byte>* bytes,
                  std::string* error)
    {
        const File file(path);

        if (!file.isOpen()) {
            *error = "Could not read " + path + ": it is missing or not a regular file";

            return false;
        }
        try {
            bytes->resize((std::size_t)file.size());
        } catch (const std::bad_alloc&) {
            *error = "Could not read " + path + ": out of memory holding its " + std::to_string(file.size()) + " bytes";

            return false;
        } catch (const std::length_error&) {
            *error = "Could not read " + path + ": out of memory holding its " + std::to_string(file.size()) + " bytes";

            return false;
        }
        if (!bytes->empty() && !file.readAt(0, bytes->data(), bytes->size())) {
            *error = "Could not read " + path;

            return false;
        }

        return true;
    }

    std::uint64_t
    be32At(std::span<const std::byte> data,
           std::size_t offset)
    {
        std::uint64_t value = 0;

        for (std::size_t i = 0; i < 4; ++i) {
            value = (value << 8) | (std::uint64_t)std::to_integer<unsigned char>(data[offset + i]);
        }

        return value;
    }

    // A PNG opens with its signature and then its IHDR chunk, whose first fields are the width
    // and the height. They are checked against the member's size before OIIO decodes anything,
    // so that the refusal is the same whatever limits OIIO applies.
    bool
    checkPngHeader(const std::string& member,
                   std::span<const std::byte> data,
                   std::string* error)
    {
        static const unsigned char signature[] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n', 0, 0, 0, 13, 'I', 'H', 'D', 'R' };

        if (data.size() < sizeof(signature) + 8 || std::memcmp(data.data(), signature, sizeof(signature)) != 0) {
            *error = "Could not decode " + member + ": it is not a PNG";

            return false;
        }
        const std::uint64_t width = be32At(data, sizeof(signature));
        const std::uint64_t height = be32At(data, sizeof(signature) + 4);
        if (width > (std::uint64_t)kMaxPngSide || height > (std::uint64_t)kMaxPngSide) {
            *error = member + " is " + std::to_string(width) + " by " + std::to_string(height) + " pixels, larger than " + std::to_string(kMaxPngSide) + " on a side";

            return false;
        }
        if (height * (width / 8 + 1) > (std::uint64_t)data.size() * kMaxDeflateRatio + kDeflateSlack) {
            *error = member + " is too small to hold the " + std::to_string(width) + " by " + std::to_string(height) + " pixels it claims";

            return false;
        }

        return true;
    }

    // Members are always decoded as PNG, whatever their names. OIIO keeps a PNG's alpha
    // associated, as when it reads a PNG file, unless asked otherwise.
    OIIO::ImageInput::unique_ptr
    openPng(const std::string& member,
            std::span<const std::byte> data,
            OIIO::Filesystem::IOMemReader* reader,
            std::string* error)
    {
        if (!checkPngHeader(member, data, error)) {
            return OIIO::ImageInput::unique_ptr();
        }
        OIIO::ImageInput::unique_ptr input = OIIO::ImageInput::create("png", false, nullptr, reader);
        OIIO::ImageSpec spec;

        if (!input || !input->set_ioproxy(reader) || !input->open(member, spec)) {
            const std::string detail = input ? input->geterror() : OIIO::geterror();
            *error = "Could not decode " + member + (detail.empty() ? std::string() : ": " + detail);

            return OIIO::ImageInput::unique_ptr();
        }

        return input;
    }
} // anonymous namespace

bool
readArchive(const std::string& path,
            Archive* archive,
            std::string* error,
            std::string* zipError)
{
    if (!readWholeFile(path, &archive->bytes, error)) {
        return false;
    }
    try {
        archive->zip = std::make_unique<Serialization::ZipReader>(std::span<const std::byte>(archive->bytes));
    } catch (const Serialization::ZipError& e) {
        *zipError = e.what();

        return false;
    } catch (const std::bad_alloc&) {
        *error = "Could not read " + path + ": out of memory indexing its members";

        return false;
    }

    return true;
}

bool
pngInfoOf(const Archive& archive,
          const std::string& member,
          PngInfo* info,
          std::string* error)
{
    try {
        const std::span<const std::byte> data = archive.zip->data(member);
        OIIO::Filesystem::IOMemReader reader(data.data(), data.size());
        OIIO::ImageInput::unique_ptr input = openPng(member, data, &reader, error);
        if (!input) {
            return false;
        }
        const OIIO::ImageSpec& spec = input->spec();
        info->width = spec.width;
        info->height = spec.height;
        info->channels = spec.channelnames;
        info->type = spec.format;
        input->close();
    } catch (const Serialization::ZipError& e) {
        *error = e.what();

        return false;
    } catch (const std::bad_alloc&) {
        *error = "Out of memory reading " + member;

        return false;
    }

    return true;
}

bool
decodePng(const Archive& archive,
          const std::string& member,
          const PngInfo& info,
          bool rgba,
          std::vector<unsigned char>* pixels,
          std::string* error)
{
    try {
        const std::span<const std::byte> data = archive.zip->data(member);
        OIIO::Filesystem::IOMemReader reader(data.data(), data.size());
        OIIO::ImageInput::unique_ptr input = openPng(member, data, &reader, error);
        if (!input) {
            return false;
        }
        const OIIO::ImageSpec& spec = input->spec();
        if (spec.width != info.width || spec.height != info.height || spec.channelnames != info.channels) {
            *error = member + " changed while it was read";

            return false;
        }
        const std::size_t count = (std::size_t)spec.width * (std::size_t)spec.height;
        std::vector<float> values(count * (std::size_t)spec.nchannels);
        if (!input->read_image(0, 0, 0, spec.nchannels, OIIO::TypeDesc::FLOAT, values.data())) {
            *error = "Could not decode " + member + ": " + input->geterror();

            return false;
        }
        input->close();

        std::vector<float> out;
        if (rgba) {
            out.resize(count * 4);
            toRgba(values.data(), count, info.channels, out.data());
        } else {
            out.swap(values);
        }
        pixels->resize(out.size() * info.type.size());
        if (!convertValues(OIIO::TypeDesc::FLOAT, out.data(), info.type, pixels->data(), out.size())) {
            *error = "Could not convert the pixels of " + member;

            return false;
        }
    } catch (const Serialization::ZipError& e) {
        *error = e.what();

        return false;
    } catch (const std::bad_alloc&) {
        *error = "Out of memory decoding " + member;

        return false;
    } catch (const std::length_error&) {
        *error = "Out of memory decoding " + member;

        return false;
    }

    return true;
}
} // namespace LayeredDocs

NATRON_NAMESPACE_EXIT
