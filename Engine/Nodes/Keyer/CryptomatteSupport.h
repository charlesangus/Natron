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
#ifndef Engine_Nodes_Keyer_CryptomatteSupport_h
#define Engine_Nodes_Keyer_CryptomatteSupport_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstdint>
#include <map>
#include <string>
#include <vector>

#include "Engine/Nodes/Metadata/ImageMetadata.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Cryptomatte (Psyop v1.2) ids, manifests and the metadata that describes them. Free of
 * USD, so the renderers that write ids and the keyer that reads them share one implementation.
 **/
namespace CryptomatteSupport {
/**
 * @brief MurmurHash3_x86_32 of the UTF-8 bytes of text.
 **/
std::uint32_t murmurHash3(const std::string& text,
                          std::uint32_t seed) WARN_UNUSED_RETURN;

/**
 * @brief The Cryptomatte id of a name: its MurmurHash3_x86_32 with seed 0, with bit 23 flipped
 * when the float exponent would be 0 or 255, so the bits are never a denormal, infinity or NaN.
 **/
std::uint32_t hashName(const std::string& name) WARN_UNUSED_RETURN;

/**
 * @brief The uint32_to_float32 conversion: the id's bits read as a float, and back.
 **/
float hashToFloat(std::uint32_t hash) WARN_UNUSED_RETURN;
std::uint32_t floatToHash(float value) WARN_UNUSED_RETURN;

/**
 * @brief A hash as eight lowercase hex digits, as a manifest stores it.
 **/
std::string formatHash(std::uint32_t hash) WARN_UNUSED_RETURN;

/**
 * @brief A hash as a selection entry, "<0x" and the eight lowercase hex digits and ">".
 **/
std::string formatHashEntry(std::uint32_t hash) WARN_UNUSED_RETURN;

/**
 * @brief Reads "<0xHEX>" (one to eight hex digits, either case, surrounding spaces ignored) into
 * *hash; false, with *hash left alone, for anything else.
 **/
bool parseHashEntry(const std::string& entry,
                    std::uint32_t* hash) WARN_UNUSED_RETURN;

/**
 * @brief Whether name matches pattern, where '*' stands for any run of characters (possibly none)
 * and '?' for exactly one byte. Case sensitive.
 **/
bool wildcardMatch(const std::string& pattern,
                   const std::string& name) WARN_UNUSED_RETURN;

/**
 * @brief Reads a manifest, a JSON object mapping names to hash strings of hex digits, into *names.
 * False with *error set when it is not that.
 **/
bool parseManifest(const std::string& json,
                   std::map<std::string, std::uint32_t>* names,
                   std::string* error) WARN_UNUSED_RETURN;

/**
 * @brief One Cryptomatte layer set of an image: the metadata under "exr/cryptomatte/<key>/".
 **/
struct LayerSet {
    std::string key; // The 7 hex digits that start its channel names
    std::string name; // Its "name", e.g. "CryptoObject"
    std::string hash; // "hash", e.g. "MurmurHash3_32"
    std::string conversion; // "conversion", e.g. "uint32_to_float32"
    std::string manifFile; // "manif_file" as written, empty when the manifest is inline
    std::string manifPath; // The sidecar file read for manifFile, resolved; empty when the manifest is inline
    std::string manifStamp; // fileStamp() of manifPath before it was read
    std::map<std::string, std::uint32_t> manifest; // Name to hash
    std::string manifestError; // Why the manifest could not be read; empty when it was

    /**
     * @brief Whether ids are MurmurHash3_32 converted with uint32_to_float32, the only scheme there is.
     **/
    bool isSupported() const WARN_UNUSED_RETURN;

    bool hashOf(const std::string& name,
                std::uint32_t* hash) const WARN_UNUSED_RETURN;

    /**
     * @brief The manifest name of a hash; false when it has none. Of several names that share a hash, the first in name order.
     **/
    bool nameOf(std::uint32_t hash,
                std::string* name) const WARN_UNUSED_RETURN;

    /**
     * @brief The manifest names matching pattern, in name order.
     **/
    std::vector<std::string> match(const std::string& pattern) const WARN_UNUSED_RETURN;
};

/**
 * @brief The size and modification time of the file at path, as text that differs when either
 * does; empty when there is no such file.
 **/
std::string fileStamp(const std::string& path) WARN_UNUSED_RETURN;

/**
 * @brief Whether every sidecar manifest that sets were read from still has the fileStamp() it had
 * then, so a memo of sets stays valid; a sidecar edited, removed or newly made makes it false.
 **/
bool sidecarsCurrent(const std::vector<LayerSet>& sets) WARN_UNUSED_RETURN;

/**
 * @brief The layer sets that metadata describes, in key order. A relative "manif_file" is read
 * from the directory of "natron/filepath" (the working directory when there is none); a set with
 * both "manifest" and "manif_file" uses the manifest. A set with no "name" is not one.
 **/
std::vector<LayerSet> layerSetsOf(const ImageMetadata& metadata) WARN_UNUSED_RETURN;
} // namespace CryptomatteSupport

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Keyer_CryptomatteSupport_h
