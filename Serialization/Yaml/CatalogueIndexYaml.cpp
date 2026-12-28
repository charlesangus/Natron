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

#include "Serialization/Yaml/CatalogueIndexYaml.h"

#include <algorithm>

#include "Serialization/Yaml/YamlPrivate.h"

NATRON_NAMESPACE_ENTER
namespace Serialization {

namespace {

    void
    emitEntry(YAML::Emitter& em,
              const CatalogueIndexEntry& entry)
    {
        using namespace YamlDetail;
        em << YAML::BeginMap;
        emitKey(em, "id");
        em << YAML::Value;
        emitString(em, entry.id);
        emitKey(em, "name");
        em << YAML::Value;
        emitString(em, entry.name);
        emitKey(em, "auto");
        em << YAML::Value;
        emitBool(em, entry.autoSnap);
        emitKey(em, "starred");
        em << YAML::Value;
        emitBool(em, entry.starred);
        emitKey(em, "notes");
        em << YAML::Value;
        emitString(em, entry.notes);
        emitKey(em, "created");
        em << YAML::Value;
        emitInt(em, entry.createdAt);
        emitKey(em, "source");
        em << YAML::Value << YAML::Flow << YAML::BeginMap;
        emitKey(em, "id");
        em << YAML::Value;
        emitString(em, entry.sourceNodeId);
        emitKey(em, "name");
        em << YAML::Value;
        emitString(em, entry.sourceNodeName);
        em << YAML::EndMap;
        emitKey(em, "frame");
        em << YAML::Value;
        emitDouble(em, entry.frame);
        emitKey(em, "view");
        em << YAML::Value;
        emitInt(em, entry.view);
        emitKey(em, "renderMs");
        em << YAML::Value;
        emitDouble(em, entry.renderMs);
        emitKey(em, "format");
        em << YAML::Value << YAML::Flow << YAML::BeginMap;
        emitKey(em, "width");
        em << YAML::Value;
        emitInt(em, entry.width);
        emitKey(em, "height");
        em << YAML::Value;
        emitInt(em, entry.height);
        emitKey(em, "par");
        em << YAML::Value;
        emitDouble(em, entry.pixelAspectRatio);
        em << YAML::EndMap;
        emitKey(em, "status");
        em << YAML::Value;
        emitString(em, entry.status);
        emitKey(em, "statusMessage");
        em << YAML::Value;
        emitString(em, entry.statusMessage);
        emitKey(em, "incomplete");
        em << YAML::Value;
        emitBool(em, entry.incomplete);
        emitKey(em, "image");
        em << YAML::Value;
        emitString(em, entry.imagePath);
        emitKey(em, "thumbnail");
        em << YAML::Value;
        emitString(em, entry.thumbnailPath);
        emitKey(em, "graph");
        em << YAML::Value;
        emitString(em, entry.graphPath);
        // Last and in flow style: a file cut anywhere in the entry either lacks this key or leaves
        // the list open, so a partial entry never reads back as a whole one.
        emitKey(em, "layers");
        em << YAML::Value << YAML::Flow << YAML::BeginSeq;
        for (const std::string& layer : entry.layers) {
            emitString(em, layer);
        }
        em << YAML::EndSeq;
        em << YAML::EndMap;
    }

    CatalogueIndexEntry
    readEntry(const YAML::Node& node,
              const std::string& context,
              YamlWarnings* warnings)
    {
        using namespace YamlDetail;
        if (!node.IsMap()) {
            fail(node, context, "expected a map");
        }
        MapReader reader(node, context, warnings);
        CatalogueIndexEntry entry;
        entry.id = readString(reader.get("id"), context + ".id");
        entry.name = readString(reader.get("name"), context + ".name");
        entry.autoSnap = readBool(reader.get("auto"), context + ".auto");
        entry.starred = readBool(reader.get("starred"), context + ".starred");
        entry.notes = readString(reader.get("notes"), context + ".notes");
        entry.createdAt = readInt64(reader.get("created"), context + ".created");
        {
            MapReader source(reader.get("source"), context + ".source", warnings);
            entry.sourceNodeId = readString(source.get("id"), context + ".source.id");
            entry.sourceNodeName = readString(source.get("name"), context + ".source.name");
            source.finish();
        }
        entry.frame = readDouble(reader.get("frame"), context + ".frame");
        entry.view = readInt(reader.get("view"), context + ".view");
        entry.renderMs = readDouble(reader.get("renderMs"), context + ".renderMs");
        {
            MapReader format(reader.get("format"), context + ".format", warnings);
            entry.width = readInt(format.get("width"), context + ".format.width");
            entry.height = readInt(format.get("height"), context + ".format.height");
            entry.pixelAspectRatio = readDouble(format.get("par"), context + ".format.par");
            format.finish();
        }
        entry.status = readString(reader.get("status"), context + ".status");
        entry.statusMessage = readString(reader.get("statusMessage"), context + ".statusMessage");
        entry.incomplete = readBool(reader.get("incomplete"), context + ".incomplete");
        entry.imagePath = readString(reader.get("image"), context + ".image");
        entry.thumbnailPath = readString(reader.get("thumbnail"), context + ".thumbnail");
        entry.graphPath = readString(reader.get("graph"), context + ".graph");
        entry.layers = readStringVector(reader.get("layers"), context + ".layers");
        reader.finish();
        if (entry.id.empty()) {
            fail(node, context, "the entry has no id");
        }

        return entry;
    }

    bool
    isDocumentSeparator(std::string_view line)
    {
        if (!line.empty() && (line.back() == '\r')) {
            line.remove_suffix(1);
        }

        return (line == "---") || (line.substr(0, 4) == "--- ");
    }

    std::vector<std::string_view>
    splitDocuments(std::string_view text)
    {
        std::vector<std::string_view> documents;
        std::size_t start = 0;
        std::size_t lineStart = 0;
        bool first = true;
        while (lineStart <= text.size()) {
            std::size_t lineEnd = text.find('\n', lineStart);
            if (lineEnd == std::string_view::npos) {
                lineEnd = text.size();
            }
            const std::string_view line = text.substr(lineStart, lineEnd - lineStart);
            if (isDocumentSeparator(line)) {
                if (!first || (lineStart > start)) {
                    documents.push_back(text.substr(start, lineStart - start));
                }
                start = std::min(lineEnd + 1, text.size());
            }
            first = false;
            if (lineEnd >= text.size()) {
                break;
            }
            lineStart = lineEnd + 1;
        }
        documents.push_back(text.substr(start));

        return documents;
    }

    bool
    isBlank(std::string_view text)
    {
        for (char c : text) {
            if ((c != ' ') && (c != '\t') && (c != '\n') && (c != '\r')) {
                return false;
            }
        }

        return true;
    }

} // anon namespace

std::string
encodeCatalogueIndexYaml(const CatalogueIndex& index)
{
    using namespace YamlDetail;
    std::string text;
    {
        YAML::Emitter em;
        em << YAML::BeginMap;
        emitDocumentFormat(em, kCatalogueIndexYamlFormat, kCatalogueIndexFormatVersion);
        emitKey(em, "auto");
        em << YAML::Value << YAML::Flow << YAML::BeginMap;
        emitKey(em, "enabled");
        em << YAML::Value;
        emitBool(em, index.autoOptions.enabled);
        emitKey(em, "limit");
        em << YAML::Value;
        emitDouble(em, index.autoOptions.limitSeconds);
        emitKey(em, "wait");
        em << YAML::Value;
        emitDouble(em, index.autoOptions.waitSeconds);
        em << YAML::EndMap;
        emitKey(em, "entries");
        em << YAML::Value;
        emitInt(em, (long long)index.entries.size());
        em << YAML::EndMap;
        text = documentText(em);
    }
    if (text.empty() || (text.back() != '\n')) {
        text += '\n';
    }
    for (const CatalogueIndexEntry& entry : index.entries) {
        YAML::Emitter em;
        emitEntry(em, entry);
        text += "---\n";
        text += documentText(em);
        if (text.back() != '\n') {
            text += '\n';
        }
    }

    return text;
}

CatalogueIndex
decodeCatalogueIndexYaml(std::string_view text,
                         YamlWarnings* warnings)
{
    using namespace YamlDetail;
    const std::vector<std::string_view> documents = splitDocuments(text);
    CatalogueIndex index;
    std::size_t first = 0;
    while ((first < documents.size()) && isBlank(documents[first])) {
        ++first;
    }
    if (first >= documents.size()) {
        throw YamlError("index.yaml is empty");
    }
    long long expectedEntries = -1;
    {
        YAML::Node header = loadDocument(documents[first], "index.yaml");
        if (!header.IsMap()) {
            throw YamlError("index.yaml is not a Natron render catalogue index: it is not a YAML map");
        }
        MapReader reader(header, "index", warnings);
        checkDocumentFormat(reader, kCatalogueIndexYamlFormat, kCatalogueIndexFormatVersion, "a Natron render catalogue index");
        index.formatVersion = readInt(reader.get("formatVersion"), "index.formatVersion");
        if (YAML::Node options = reader.get("auto")) {
            MapReader optionReader(options, "index.auto", warnings);
            if (YAML::Node enabled = optionReader.get("enabled")) {
                index.autoOptions.enabled = readBool(enabled, "index.auto.enabled");
            }
            if (YAML::Node limit = optionReader.get("limit")) {
                index.autoOptions.limitSeconds = readDouble(limit, "index.auto.limit");
            }
            if (YAML::Node wait = optionReader.get("wait")) {
                index.autoOptions.waitSeconds = readDouble(wait, "index.auto.wait");
            }
            optionReader.finish();
        }
        if (YAML::Node entries = reader.get("entries")) {
            expectedEntries = readInt64(entries, "index.entries");
        }
        reader.finish();
    }
    for (std::size_t i = first + 1; i < documents.size(); ++i) {
        if (isBlank(documents[i])) {
            continue;
        }
        const std::string context = "index.yaml entry " + std::to_string(i - first);
        try {
            index.entries.push_back(readEntry(loadDocument(documents[i], context), context, warnings));
        } catch (const YamlError& e) {
            warn(warnings, std::string("skipped an unreadable catalogue entry: ") + e.what());
        } catch (const YAML::Exception& e) {
            warn(warnings, "skipped an unreadable catalogue entry: " + context + ": " + e.what());
        }
    }
    // A cut at an entry boundary leaves every remaining document whole: only the count tells.
    if ((expectedEntries >= 0) && ((long long)index.entries.size() < expectedEntries) && (documents.size() - first - 1 < (std::size_t)expectedEntries)) {
        warn(warnings, "index.yaml lists " + std::to_string(expectedEntries) + " entries but holds " + std::to_string(documents.size() - first - 1) + ": it was cut short");
    }

    return index;
}

} // namespace Serialization
NATRON_NAMESPACE_EXIT
