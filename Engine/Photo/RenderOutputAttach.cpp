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

#include "RenderOutputAttach.h"

#include <algorithm>
#include <cstring>
#include <iterator>
#include <map>
#include <set>

#include <QDate>
#include <QString>

#include "Engine/AppInstance.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/IO/NativeWrite.h"
#include "Engine/Nodes/IO/OcioSpaceKnobs.h"
#include "Engine/Nodes/IO/OiioWriteSupport.h"
#include "Engine/Nodes/IO/RenderOutput.h"
#include "Engine/Nodes/Transform/Reformat.h"
#include "Engine/Project.h"

NATRON_NAMESPACE_ENTER

namespace {
struct MergedOutputSettings {
    std::string fileType;
    std::string resize = kRenderOutputResizeNone;
    int resizeValue = 0;
    std::string colourspace; // empty leaves the Write's default
    std::string bitDepth = kNatronWriteBitDepthAuto;
    std::optional<int> quality;
    std::string fileNameTemplate = kRenderOutputDefaultFileNameTemplate;
    std::string contextKeys[4];
    std::string contextValues[4];
};

struct Candidate {
    NodePtr output;
    std::string purpose;
    MergedOutputSettings settings;
    std::string baseName;
    std::string path;
};

std::string
stringValue(const NodePtr& node,
            const char* name)
{
    KnobString* knob = dynamic_cast<KnobString*>(node->getKnobByName(name).get());

    return knob ? knob->getValue() : std::string();
}

std::string
choiceId(const NodePtr& node,
         const char* name)
{
    KnobChoice* knob = dynamic_cast<KnobChoice*>(node->getKnobByName(name).get());

    return knob ? knob->getActiveEntry().id : std::string();
}

// False when the menu has no such entry, which leaves the previous one active.
bool
setChoice(const NodePtr& node,
          const char* name,
          const std::string& id)
{
    KnobChoice* knob = dynamic_cast<KnobChoice*>(node->getKnobByName(name).get());
    if (!knob) {
        return false;
    }
    knob->setValueFromID(id, 0);

    return knob->getActiveEntry().id == id;
}

// A field the overrides set wins; the node fills the fields they leave unset, when it has Use Output
// Settings on and the field is not at its neutral value.
MergedOutputSettings
mergeSettings(const NodePtr& output,
              const RenderOutputOverrides& overrides)
{
    MergedOutputSettings s;
    KnobBool* use = dynamic_cast<KnobBool*>(output->getKnobByName(kRenderOutputParamUseOutputSettings).get());
    const bool useNode = use && use->getValue();

    const std::vector<std::string>& extensions = OiioWriteSupport::writableExtensions();
    const bool hasJpg = std::find(extensions.begin(), extensions.end(), "jpg") != extensions.end();
    s.fileType = hasJpg || extensions.empty() ? std::string("jpg") : extensions.front();
    s.quality = overrides.quality;
    if (useNode) {
        s.fileType = choiceId(output, kRenderOutputParamFileType);
        s.fileNameTemplate = stringValue(output, kRenderOutputParamFileNameTemplate);
        KnobInt* quality = dynamic_cast<KnobInt*>(output->getKnobByName(kRenderOutputParamQuality).get());
        if (quality && !s.quality) {
            s.quality = quality->getValue();
        }
    }
    if (overrides.fileType) {
        s.fileType = *overrides.fileType;
    }
    if (overrides.fileNameTemplate) {
        s.fileNameTemplate = *overrides.fileNameTemplate;
    }

    if (useNode) {
        const std::string resize = choiceId(output, kRenderOutputParamResize);
        if (resize != kRenderOutputResizeNone) {
            s.resize = resize;
            KnobInt* value = dynamic_cast<KnobInt*>(output->getKnobByName(kRenderOutputParamResizeValue).get());
            s.resizeValue = value ? value->getValue() : 0;
        }
        const std::string bitDepth = choiceId(output, kRenderOutputParamBitDepth);
        if (bitDepth != kNatronWriteBitDepthAuto) {
            s.bitDepth = bitDepth;
        }
        const std::string colourspace = choiceId(output, kRenderOutputParamOutputColourspace);
        if (!colourspace.empty() && (colourspace != OcioSpaceKnobs::projectDefaultID())) {
            s.colourspace = colourspace;
        }
    }
    if (overrides.resize) {
        s.resize = *overrides.resize;
    }
    if (overrides.resizeValue) {
        s.resizeValue = *overrides.resizeValue;
    }
    if (overrides.bitDepth) {
        s.bitDepth = *overrides.bitDepth;
    }
    if (overrides.outputColourspace) {
        s.colourspace = *overrides.outputColourspace;
    }
    if (!useNode) {
        return s;
    }
    for (int i = 0; i < 4; ++i) {
        const std::string n = std::to_string(i + 1);
        s.contextKeys[i] = stringValue(output, ("contextKey" + n).c_str());
        s.contextValues[i] = stringValue(output, ("contextValue" + n).c_str());
    }

    return s;
}

std::string
fileSafe(const std::string& value)
{
    std::string out = value;
    for (std::size_t i = 0; i < out.size(); ++i) {
        const char c = out[i];
        if ((c == '/') || (c == '\\') || (c == ':') || (c == '*') || (c == '?') || (c == '"') || (c == '<') || (c == '>') || (c == '|')) {
            out[i] = '_';
        }
    }

    return out;
}

// Tokens expand literally, never re-scanned. An empty token removes one adjacent literal underscore only
// when it would otherwise leave two underscores touching, or a leading or trailing underscore on the name;
// every other character of the template stays. Judged after the whole name is built, because whether an
// underscore ends up at the end depends on what follows it.
// False when the literal template text holds a path separator, which would leave the folder.
bool
expandTemplate(const std::string& tmpl,
               const std::string& purpose,
               const RenderOutputOverrides& overrides,
               std::string* name)
{
    const std::string date = overrides.date.empty() ? QDate::currentDate().toString(QString::fromUtf8("yyyyMMdd")).toStdString() : overrides.date;
    const char* const tokens[] = { "{stem}", "{ext}", "{purpose}", "{take}", "{version}", "{date}" };
    const std::string* const values[] = { &overrides.stem, &overrides.sourceExtension, &purpose, &overrides.take, &overrides.version, &date };

    name->clear();
    std::vector<bool> literal;
    std::vector<std::size_t> emptyAt;
    for (std::size_t i = 0; i < tmpl.size();) {
        bool matched = false;
        for (std::size_t t = 0; t < sizeof(tokens) / sizeof(tokens[0]); ++t) {
            const std::size_t length = std::strlen(tokens[t]);
            if (tmpl.compare(i, length, tokens[t]) != 0) {
                continue;
            }
            const std::string value = fileSafe(*values[t]);
            if (value.empty()) {
                emptyAt.push_back(name->size());
            } else {
                *name += value;
                literal.resize(name->size(), false);
            }
            i += length;
            matched = true;
            break;
        }
        if (matched) {
            continue;
        }
        const char c = tmpl[i++];
        if ((c == '/') || (c == '\\') || (c == '\0')) {
            return false;
        }
        name->push_back(c);
        literal.push_back(true);
    }

    for (std::size_t e = 0; e < emptyAt.size(); ++e) {
        const std::size_t p = emptyAt[e];
        const bool before = (p > 0) && literal[p - 1] && ((*name)[p - 1] == '_');
        const bool after = (p < name->size()) && literal[p] && ((*name)[p] == '_');
        std::size_t erased = name->size();
        if (before && after) {
            erased = p - 1;
        } else if (after && (p == 0)) {
            erased = p;
        } else if (before && (p == name->size())) {
            erased = p - 1;
        }
        if (erased == name->size()) {
            continue;
        }
        name->erase(erased, 1);
        literal.erase(literal.begin() + erased);
        for (std::size_t k = e; k < emptyAt.size(); ++k) {
            if (emptyAt[k] > erased) {
                --emptyAt[k];
            }
        }
    }

    return true;
}

// Everything that can be refused without a node, so a refusal leaves the project untouched.
std::string
validateSettings(const NodePtr& output,
                 const MergedOutputSettings& s)
{
    const std::string name = output->getFullyQualifiedName();
    const char* const resizes[] = { kRenderOutputResizeNone, kRenderOutputResizeLongEdge, kRenderOutputResizeShortEdge, kRenderOutputResizeWidth, kRenderOutputResizeHeight, kRenderOutputResizePercent };
    if (std::find(std::begin(resizes), std::end(resizes), s.resize) == std::end(resizes)) {
        return name + ": '" + s.resize + "' is not a resize mode";
    }
    if ((s.resize != kRenderOutputResizeNone) && (s.resizeValue < 1)) {
        return name + ": resize '" + s.resize + "' needs a resize value of at least 1";
    }
    if (s.bitDepth != kNatronWriteBitDepthAuto) {
        OiioWriteSupport::DataType type;
        const std::vector<OiioWriteSupport::DataType>& valid = OiioWriteSupport::validDataTypes(OiioWriteSupport::formatNameForWritableExtension(s.fileType));
        if (!OiioWriteSupport::dataTypeFromId(s.bitDepth, &type) || (std::find(valid.begin(), valid.end(), type) == valid.end())) {
            return name + ": bit depth '" + s.bitDepth + "' is not available for " + s.fileType + " files";
        }
    }
    if (!s.colourspace.empty()) {
        // The Write offers the same colourspaces as the RenderOutput's menu, both read from the project's config.
        KnobChoice* menu = dynamic_cast<KnobChoice*>(output->getKnobByName(kRenderOutputParamOutputColourspace).get());
        bool found = false;
        if (menu) {
            const std::vector<ChoiceOption> entries = menu->getEntries_mt_safe();
            for (std::size_t i = 0; i < entries.size(); ++i) {
                found = found || (entries[i].id == s.colourspace);
            }
        }
        if (!found) {
            return name + ": colourspace '" + s.colourspace + "' is not available";
        }
    }

    return std::string();
}

NodePtr
createIn(const NodeCollectionPtr& group,
         const char* pluginID)
{
    CreateNodeArgs args(pluginID, group);

    return group->getApplication()->createNode(args);
}

NodePtr
attachReformat(const NodePtr& output,
               const MergedOutputSettings& s)
{
    NodePtr reformat = createIn(output->getGroup(), PLUGINID_NATRON_REFORMAT);
    if (!reformat) {
        return reformat;
    }

    bool chosen = true;
    if (s.resize == kRenderOutputResizePercent) {
        chosen = setChoice(reformat, kReformatParamType, kReformatParamTypeOptionScale);
        KnobDouble* scale = dynamic_cast<KnobDouble*>(reformat->getKnobByName(kReformatParamScale).get());
        KnobBool* uniform = dynamic_cast<KnobBool*>(reformat->getKnobByName(kReformatParamScaleUniform).get());
        if (uniform) {
            uniform->setValue(true);
        }
        if (scale) {
            scale->setValue(s.resizeValue / 100., ViewSpec::all(), 0);
        }
    } else {
        // The box is square for the edge modes, so Fit (the box's long side wins) keeps the long
        // edge at the value and Fill keeps the short one; Width and Height ignore the other side.
        const char* mode = kReformatParamResizeOptionFit;
        if (s.resize == kRenderOutputResizeShortEdge) {
            mode = kReformatParamResizeOptionFill;
        } else if (s.resize == kRenderOutputResizeWidth) {
            mode = kReformatParamResizeOptionWidth;
        } else if (s.resize == kRenderOutputResizeHeight) {
            mode = kReformatParamResizeOptionHeight;
        }
        chosen = setChoice(reformat, kReformatParamType, kReformatParamTypeOptionToBox);
        chosen = setChoice(reformat, kReformatParamResize, mode) && chosen;
        KnobInt* box = dynamic_cast<KnobInt*>(reformat->getKnobByName(kReformatParamBoxSize).get());
        if (box) {
            box->setValue(s.resizeValue, ViewSpec::all(), 0);
            box->setValue(s.resizeValue, ViewSpec::all(), 1);
        }
    }

    return chosen ? reformat : NodePtr();
}
} // anonymous namespace

RenderOutputAttachResult
attachOutputs(const ProjectPtr& project,
              const std::vector<std::string>& purposes,
              const RenderOutputOverrides& overrides)
{
    RenderOutputAttachResult result;

    if (!project) {
        result.error = "no project";

        return result;
    }
    if (overrides.folder.empty()) {
        result.error = "no destination folder";

        return result;
    }

    NodesList nodes;
    project->getNodes_recursive(nodes, true);

    std::vector<Candidate> candidates;
    for (NodesList::const_iterator it = nodes.begin(); it != nodes.end(); ++it) {
        if (!*it || ((*it)->getPluginID() != PLUGINID_NATRON_RENDEROUTPUT)) {
            continue;
        }
        Candidate c;
        c.output = *it;
        c.purpose = stringValue(c.output, kRenderOutputParamPurpose);
        if (!purposes.empty() && (std::find(purposes.begin(), purposes.end(), c.purpose) == purposes.end())) {
            continue;
        }
        candidates.push_back(c);
    }
    if (candidates.empty()) {
        result.error = "no RenderOutput matches the requested purposes";

        return result;
    }

    // The nodes' list order is not stable, the file names must be.
    std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) {
        return a.output->getFullyQualifiedName() < b.output->getFullyQualifiedName();
    });

    std::map<std::string, int> uses;
    for (std::size_t i = 0; i < candidates.size(); ++i) {
        Candidate& c = candidates[i];
        c.settings = mergeSettings(c.output, overrides);
        const std::string& type = c.settings.fileType;
        const std::vector<std::string>& writable = OiioWriteSupport::writableExtensions();
        if (type.empty() || (type.find_first_of("/\\") != std::string::npos) || (!writable.empty() && (std::find(writable.begin(), writable.end(), type) == writable.end()))) {
            result.error = c.output->getFullyQualifiedName() + ": '" + type + "' is not a writable file type";

            return result;
        }
        const std::string failure = validateSettings(c.output, c.settings);
        if (!failure.empty()) {
            result.error = failure;

            return result;
        }
        if (!expandTemplate(c.settings.fileNameTemplate, c.purpose, overrides, &c.baseName)) {
            result.error = c.output->getFullyQualifiedName() + ": the file name template '" + c.settings.fileNameTemplate + "' contains a path separator";

            return result;
        }
        if (c.baseName.empty()) {
            c.baseName = c.output->getScriptName_mt_safe();
        }
        ++uses[c.baseName + "." + c.settings.fileType];
    }

    std::set<std::string> taken;
    std::string folder = overrides.folder;
    while ((folder.size() > 1) && (folder.back() == '/')) {
        folder.pop_back();
    }
    for (std::size_t i = 0; i < candidates.size(); ++i) {
        Candidate& c = candidates[i];
        std::string name = c.baseName;
        if (uses[name + "." + c.settings.fileType] > 1) {
            name += "_" + fileSafe(c.output->getScriptName_mt_safe());
        }
        std::string unique = name;
        for (int n = 2; taken.count(unique + "." + c.settings.fileType) > 0; ++n) {
            unique = name + "_" + std::to_string(n);
        }
        taken.insert(unique + "." + c.settings.fileType);
        c.path = folder + "/" + unique + "." + c.settings.fileType;
    }

    for (std::size_t i = 0; i < candidates.size(); ++i) {
        const Candidate& c = candidates[i];
        const MergedOutputSettings& s = c.settings;

        NodePtr upstream = c.output;
        if (s.resize != kRenderOutputResizeNone) {
            NodePtr reformat = attachReformat(c.output, s);
            if (!reformat || !NodeCollection::connectNodes(0, c.output, reformat)) {
                result.writers.clear();
                result.files.clear();
                result.error = "cannot attach a Reformat after " + c.output->getScriptName_mt_safe();

                return result;
            }
            upstream = reformat;
        }

        NodePtr writer = createIn(c.output->getGroup(), PLUGINID_NATRON_WRITE);
        if (!writer || !NodeCollection::connectNodes(0, upstream, writer)) {
            result.writers.clear();
            result.files.clear();
            result.error = "cannot attach a Write after " + c.output->getScriptName_mt_safe();

            return result;
        }

        // The file type comes from the extension and refreshes the bit depth menu, so the path goes first.
        writer->setOutputFilesForWriter(c.path);
        const std::string name = c.output->getFullyQualifiedName();
        std::string failure;
        if (!setChoice(writer, kNatronWriteParamBitDepth, s.bitDepth)) {
            failure = name + ": bit depth '" + s.bitDepth + "' is not available for " + s.fileType + " files";
        } else if (!s.colourspace.empty() && !setChoice(writer, kNatronWriteParamColorspace, s.colourspace)) {
            failure = name + ": colourspace '" + s.colourspace + "' is not available";
        }
        if (!failure.empty()) {
            result.writers.clear();
            result.files.clear();
            result.error = failure;

            return result;
        }
        for (int k = 0; k < 4; ++k) {
            const std::string n = std::to_string(k + 1);
            KnobString* key = dynamic_cast<KnobString*>(writer->getKnobByName("contextKey" + n).get());
            KnobString* value = dynamic_cast<KnobString*>(writer->getKnobByName("contextValue" + n).get());
            if (key && value && !s.contextKeys[k].empty()) {
                key->setValue(s.contextKeys[k]);
                value->setValue(s.contextValues[k]);
            }
        }
        KnobInt* quality = dynamic_cast<KnobInt*>(writer->getKnobByName(kNatronWriteParamQuality).get());
        if (quality && s.quality) {
            quality->setValue(*s.quality);
        }

        result.writers.push_back(writer);
        result.files.push_back(c.path);
    }

    return result;
}

NATRON_NAMESPACE_EXIT
