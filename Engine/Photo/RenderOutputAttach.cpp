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

void
setChoice(const NodePtr& node,
          const char* name,
          const std::string& id)
{
    KnobChoice* knob = dynamic_cast<KnobChoice*>(node->getKnobByName(name).get());
    if (knob) {
        knob->setValueFromID(id, 0);
    }
}

// The node's value wins; the override fills what the node leaves neutral.
MergedOutputSettings
mergeSettings(const NodePtr& output,
              const RenderOutputOverrides& overrides)
{
    MergedOutputSettings s;
    const std::vector<std::string>& extensions = OiioWriteSupport::writableExtensions();
    const bool hasJpg = std::find(extensions.begin(), extensions.end(), "jpg") != extensions.end();
    s.fileType = overrides.fileType.value_or(hasJpg || extensions.empty() ? std::string("jpg") : extensions.front());
    s.resize = overrides.resize.value_or(std::string(kRenderOutputResizeNone));
    s.resizeValue = overrides.resizeValue.value_or(0);
    s.colourspace = overrides.outputColourspace.value_or(std::string());
    s.bitDepth = overrides.bitDepth.value_or(std::string(kNatronWriteBitDepthAuto));
    s.quality = overrides.quality;
    s.fileNameTemplate = overrides.fileNameTemplate.value_or(std::string(kRenderOutputDefaultFileNameTemplate));

    KnobBool* use = dynamic_cast<KnobBool*>(output->getKnobByName(kRenderOutputParamUseOutputSettings).get());
    if (!use || !use->getValue()) {
        return s;
    }

    s.fileType = choiceId(output, kRenderOutputParamFileType);
    s.fileNameTemplate = stringValue(output, kRenderOutputParamFileNameTemplate);
    KnobInt* quality = dynamic_cast<KnobInt*>(output->getKnobByName(kRenderOutputParamQuality).get());
    if (quality) {
        s.quality = quality->getValue();
    }
    const std::string resize = choiceId(output, kRenderOutputParamResize);
    if (resize != kRenderOutputResizeNone) {
        s.resize = resize;
        KnobInt* value = dynamic_cast<KnobInt*>(output->getKnobByName(kRenderOutputParamResizeValue).get());
        s.resizeValue = value ? value->getValue() : s.resizeValue;
    }
    const std::string bitDepth = choiceId(output, kRenderOutputParamBitDepth);
    if (bitDepth != kNatronWriteBitDepthAuto) {
        s.bitDepth = bitDepth;
    }
    const std::string colourspace = choiceId(output, kRenderOutputParamOutputColourspace);
    if (!colourspace.empty() && (colourspace != OcioSpaceKnobs::projectDefaultID())) {
        s.colourspace = colourspace;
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

void
replaceAll(std::string& text,
           const std::string& token,
           const std::string& value)
{
    for (std::size_t pos = text.find(token); pos != std::string::npos; pos = text.find(token, pos + value.size())) {
        text.replace(pos, token.size(), value);
    }
}

std::string
expandTemplate(const std::string& tmpl,
               const std::string& purpose,
               const RenderOutputOverrides& overrides)
{
    std::string name = tmpl;
    replaceAll(name, "{stem}", fileSafe(overrides.stem));
    replaceAll(name, "{ext}", fileSafe(overrides.sourceExtension));
    replaceAll(name, "{purpose}", fileSafe(purpose));
    replaceAll(name, "{take}", fileSafe(overrides.take));
    replaceAll(name, "{version}", fileSafe(overrides.version));
    replaceAll(name, "{date}", fileSafe(overrides.date.empty() ? QDate::currentDate().toString(QString::fromUtf8("yyyyMMdd")).toStdString() : overrides.date));

    // Empty tokens leave doubled or dangling separators.
    std::string collapsed;
    for (std::size_t i = 0; i < name.size(); ++i) {
        if ((name[i] == '_') && !collapsed.empty() && (collapsed.back() == '_')) {
            continue;
        }
        collapsed.push_back(name[i]);
    }
    const std::size_t first = collapsed.find_first_not_of('_');
    const std::size_t last = collapsed.find_last_not_of('_');
    if (first == std::string::npos) {
        return std::string();
    }

    return collapsed.substr(first, last - first + 1);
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

    if (s.resize == kRenderOutputResizePercent) {
        setChoice(reformat, kReformatParamType, kReformatParamTypeOptionScale);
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
        setChoice(reformat, kReformatParamType, kReformatParamTypeOptionToBox);
        setChoice(reformat, kReformatParamResize, mode);
        KnobInt* box = dynamic_cast<KnobInt*>(reformat->getKnobByName(kReformatParamBoxSize).get());
        if (box) {
            box->setValue(s.resizeValue, ViewSpec::all(), 0);
            box->setValue(s.resizeValue, ViewSpec::all(), 1);
        }
    }

    return reformat;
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
        c.baseName = expandTemplate(c.settings.fileNameTemplate, c.purpose, overrides);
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
        setChoice(writer, kNatronWriteParamBitDepth, s.bitDepth);
        if (!s.colourspace.empty()) {
            setChoice(writer, kNatronWriteParamColorspace, s.colourspace);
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
