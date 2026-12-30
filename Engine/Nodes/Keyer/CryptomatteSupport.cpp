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

#include "CryptomatteSupport.h"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>

#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>

NATRON_NAMESPACE_ENTER

namespace CryptomatteSupport {
namespace {
    std::uint32_t
    rotateLeft(std::uint32_t x,
               int r)
    {
        return (x << r) | (x >> (32 - r));
    }

    const char kKeyPrefix[] = "exr/cryptomatte/";

    bool
    hexValue(const std::string& text,
             std::uint32_t* value)
    {
        if (text.empty() || text.size() > 8) {
            return false;
        }
        std::uint32_t result = 0;
        for (const char c : text) {
            const unsigned char u = static_cast<unsigned char>(c);
            if (!std::isxdigit(u)) {
                return false;
            }
            result = (result << 4) | static_cast<std::uint32_t>(std::isdigit(u) ? u - '0' : (std::tolower(u) - 'a' + 10));
        }
        *value = result;

        return true;
    }

    bool
    readFile(const std::string& path,
             std::string* contents)
    {
        std::ifstream file(path.c_str(), std::ios::in | std::ios::binary);
        if (!file) {
            return false;
        }
        std::ostringstream text;
        text << file.rdbuf();
        *contents = text.str();

        return true;
    }
} // namespace

// Austin Appleby's public-domain MurmurHash3_x86_32, as Cryptomatte uses it.
std::uint32_t
murmurHash3(const std::string& text,
            std::uint32_t seed)
{
    const unsigned char* data = reinterpret_cast<const unsigned char*>(text.data());
    const std::size_t length = text.size();
    const std::size_t blocks = length / 4;
    const std::uint32_t c1 = 0xcc9e2d51;
    const std::uint32_t c2 = 0x1b873593;
    std::uint32_t h1 = seed;

    for (std::size_t i = 0; i < blocks; ++i) {
        std::uint32_t k1 = (std::uint32_t)data[i * 4] | ((std::uint32_t)data[i * 4 + 1] << 8) | ((std::uint32_t)data[i * 4 + 2] << 16) | ((std::uint32_t)data[i * 4 + 3] << 24);
        k1 *= c1;
        k1 = rotateLeft(k1, 15);
        k1 *= c2;
        h1 ^= k1;
        h1 = rotateLeft(h1, 13);
        h1 = h1 * 5 + 0xe6546b64;
    }
    const unsigned char* tail = data + blocks * 4;
    std::uint32_t k1 = 0;
    switch (length & 3) {
    case 3:
        k1 ^= (std::uint32_t)tail[2] << 16;
        // fall through
    case 2:
        k1 ^= (std::uint32_t)tail[1] << 8;
        // fall through
    case 1:
        k1 ^= tail[0];
        k1 *= c1;
        k1 = rotateLeft(k1, 15);
        k1 *= c2;
        h1 ^= k1;
        break;
    default:
        break;
    }
    h1 ^= (std::uint32_t)length;
    h1 ^= h1 >> 16;
    h1 *= 0x85ebca6b;
    h1 ^= h1 >> 13;
    h1 *= 0xc2b2ae35;
    h1 ^= h1 >> 16;

    return h1;
}

std::uint32_t
hashName(const std::string& name)
{
    std::uint32_t hash = murmurHash3(name, 0);
    const std::uint32_t exponent = (hash >> 23) & 255;

    if ((exponent == 0) || (exponent == 255)) {
        hash ^= 1u << 23;
    }

    return hash;
}

float
hashToFloat(std::uint32_t hash)
{
    float value;

    std::memcpy(&value, &hash, sizeof(value));

    return value;
}

std::uint32_t
floatToHash(float value)
{
    std::uint32_t hash;

    std::memcpy(&hash, &value, sizeof(hash));

    return hash;
}

std::string
formatHash(std::uint32_t hash)
{
    char text[9];

    std::snprintf(text, sizeof(text), "%08x", hash);

    return std::string(text);
}

std::string
formatHashEntry(std::uint32_t hash)
{
    return "<0x" + formatHash(hash) + ">";
}

bool
parseHashEntry(const std::string& entry,
               std::uint32_t* hash)
{
    const std::size_t first = entry.find_first_not_of(" \t");
    const std::size_t last = entry.find_last_not_of(" \t");

    if (first == std::string::npos || last - first < 4) {
        return false;
    }
    const std::string trimmed = entry.substr(first, last - first + 1);
    if (trimmed.compare(0, 3, "<0x") != 0 && trimmed.compare(0, 3, "<0X") != 0) {
        return false;
    }
    if (trimmed.back() != '>') {
        return false;
    }

    return hexValue(trimmed.substr(3, trimmed.size() - 4), hash);
}

bool
wildcardMatch(const std::string& pattern,
              const std::string& name)
{
    std::size_t p = 0;
    std::size_t n = 0;
    std::size_t star = std::string::npos;
    std::size_t resume = 0;

    while (n < name.size()) {
        if (p < pattern.size() && pattern[p] == '*') {
            star = p++;
            resume = n;
        } else if (p < pattern.size() && (pattern[p] == '?' || pattern[p] == name[n])) {
            ++p;
            ++n;
        } else if (star != std::string::npos) {
            p = star + 1;
            n = ++resume;
        } else {
            return false;
        }
    }
    while (p < pattern.size() && pattern[p] == '*') {
        ++p;
    }

    return p == pattern.size();
}

bool
parseManifest(const std::string& json,
              std::map<std::string, std::uint32_t>* names,
              std::string* error)
{
    QJsonParseError parseError;
    const QJsonDocument document = QJsonDocument::fromJson(QByteArray(json.data(), (int)json.size()), &parseError);

    if (document.isNull() || !document.isObject()) {
        *error = document.isNull() ? parseError.errorString().toStdString() : std::string("the manifest is not a JSON object");

        return false;
    }
    std::map<std::string, std::uint32_t> result;
    const QJsonObject object = document.object();
    for (QJsonObject::const_iterator it = object.begin(); it != object.end(); ++it) {
        std::uint32_t hash = 0;
        if (!it.value().isString() || !hexValue(it.value().toString().toStdString(), &hash)) {
            *error = "the hash of \"" + it.key().toStdString() + "\" is not a hex string";

            return false;
        }
        result[it.key().toStdString()] = hash;
    }
    names->swap(result);

    return true;
}

bool
LayerSet::isSupported() const
{
    return hash == "MurmurHash3_32" && conversion == "uint32_to_float32";
}

bool
LayerSet::hashOf(const std::string& entry,
                 std::uint32_t* result) const
{
    const std::map<std::string, std::uint32_t>::const_iterator it = manifest.find(entry);

    if (it == manifest.end()) {
        return false;
    }
    *result = it->second;

    return true;
}

bool
LayerSet::nameOf(std::uint32_t id,
                 std::string* result) const
{
    for (const std::pair<const std::string, std::uint32_t>& entry : manifest) {
        if (entry.second == id) {
            *result = entry.first;

            return true;
        }
    }

    return false;
}

std::vector<std::string>
LayerSet::match(const std::string& pattern) const
{
    std::vector<std::string> names;

    for (const std::pair<const std::string, std::uint32_t>& entry : manifest) {
        if (wildcardMatch(pattern, entry.first)) {
            names.push_back(entry.first);
        }
    }

    return names;
}

std::string
fileStamp(const std::string& path)
{
    const QFileInfo info(QString::fromStdString(path));

    if (!info.exists()) {
        return std::string();
    }

    return std::to_string(info.size()) + ":" + std::to_string(info.lastModified().toMSecsSinceEpoch());
}

bool
sidecarsCurrent(const std::vector<LayerSet>& sets)
{
    for (const LayerSet& set : sets) {
        if (!set.manifPath.empty() && (fileStamp(set.manifPath) != set.manifStamp)) {
            return false;
        }
    }

    return true;
}

std::vector<LayerSet>
layerSetsOf(const ImageMetadata& metadata)
{
    const std::string prefix(kKeyPrefix);
    const std::string suffix("/name");
    std::vector<LayerSet> sets;

    for (ImageMetadata::const_iterator it = metadata.begin(); it != metadata.end(); ++it) {
        const std::string& key = it->first;
        if (key.size() <= prefix.size() + suffix.size() || key.compare(0, prefix.size(), prefix) != 0 || key.compare(key.size() - suffix.size(), suffix.size(), suffix) != 0) {
            continue;
        }
        const std::string setKey = key.substr(prefix.size(), key.size() - prefix.size() - suffix.size());
        if (setKey.find('/') != std::string::npos) {
            continue;
        }
        const std::string base = prefix + setKey + "/";
        const std::optional<std::string> name = metadata.getString(key);
        if (!name) {
            continue;
        }
        LayerSet set;
        set.key = setKey;
        set.name = *name;
        set.hash = metadata.getString(base + "hash").value_or(std::string());
        set.conversion = metadata.getString(base + "conversion").value_or(std::string());
        set.manifFile = metadata.getString(base + "manif_file").value_or(std::string());

        std::string json;
        bool haveJson = false;
        if (const std::optional<std::string> inlined = metadata.getString(base + "manifest")) {
            json = *inlined;
            haveJson = true;
        } else if (!set.manifFile.empty()) {
            QString path = QString::fromStdString(set.manifFile);
            if (QFileInfo(path).isRelative()) {
                const std::string image = metadata.getString(kNatronMetadataKeyFilePath).value_or(std::string());
                const QString directory = image.empty() ? QString() : QFileInfo(QString::fromStdString(image)).absolutePath();
                path = directory.isEmpty() ? path : QDir(directory).filePath(path);
            }
            set.manifPath = path.toStdString();
            set.manifStamp = fileStamp(set.manifPath);
            if (readFile(set.manifPath, &json)) {
                haveJson = true;
            } else {
                set.manifestError = "cannot read " + path.toStdString();
            }
        } else {
            set.manifestError = "the layer set has no manifest";
        }
        if (haveJson) {
            (void)parseManifest(json, &set.manifest, &set.manifestError);
        }
        sets.push_back(set);
    }

    return sets;
}
} // namespace CryptomatteSupport

NATRON_NAMESPACE_EXIT
