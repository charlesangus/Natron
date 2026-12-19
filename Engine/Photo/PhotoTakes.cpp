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

#include "PhotoTakes.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include <QDateTime>
#include <QDebug>
#include <QString>
#include <QThreadPool>
#include <QUuid>

#include <ofxImageEffect.h>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CLArgs.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/EffectInstance.h"
#include "Engine/Format.h"
#include "Engine/Knob.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Filter/DenoiseProfiled.h"
#include "Engine/Nodes/IO/NativeWrite.h"
#include "Engine/Nodes/IO/OiioWriteSupport.h"
#include "Engine/Nodes/IO/RawExtensions.h"
#include "Engine/Nodes/IO/RenderOutput.h"
#include "Engine/Nodes/Merge/Switch.h"
#include "Engine/Nodes/Raw/RawDevelop.h"
#include "Engine/Nodes/Raw/RawNeuralDenoise.h"
#include "Engine/Nodes/Transform/StillsCrop.h"
#include "Engine/Photo/PhotoCatalog.h"
#include "Engine/Photo/PhotoScratchApp.h"
#include "Engine/Project.h"
#include "Engine/Settings.h"
#include "Engine/StandardPaths.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_ENTER

const char* const kPhotoTemplateImagePlaceholder = "{image}";
const char* const kPhotoBakeSuffix = ".develop.exr";

namespace {
const char kProjectExtension[] = ".ntpz";
const std::size_t kMinVersionDigits = 3;

bool
isNameChar(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-';
}

bool
allDigits(const std::string& s)
{
    return !s.empty() && std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; });
}

// Only the form TakeName::format writes: "v001" to "v999", then unpadded up to the int range, never zero.
bool
parseVersionToken(const std::string& token, int* version)
{
    if (token.size() < 1 + kMinVersionDigits || token[0] != 'v') {
        return false;
    }
    const std::string digits = token.substr(1);
    if (!allDigits(digits) || digits.size() > static_cast<std::size_t>(std::numeric_limits<int>::digits10) + 1) {
        return false;
    }
    if (digits.size() > kMinVersionDigits && digits[0] == '0') {
        return false;
    }
    const long long value = std::stoll(digits);
    if (value < 1 || value > std::numeric_limits<int>::max()) {
        return false;
    }
    *version = static_cast<int>(value);
    return true;
}

// rest is what follows "<image>.": "[take.]v001.ntpz".
bool
parseSuffix(const std::string& rest, std::string* take, int* version)
{
    const std::string ext = kProjectExtension;
    if (rest.size() <= ext.size() || rest.compare(rest.size() - ext.size(), ext.size(), ext) != 0) {
        return false;
    }
    const std::string core = rest.substr(0, rest.size() - ext.size());
    const std::size_t dot = core.rfind('.');
    if (dot == std::string::npos) {
        take->clear();
        return parseVersionToken(core, version);
    }
    const std::string name = core.substr(0, dot);
    if (!TakeName::isValidTakeName(name)) {
        return false;
    }
    if (!parseVersionToken(core.substr(dot + 1), version)) {
        return false;
    }
    *take = name;
    return true;
}
} // namespace

bool
TakeName::isValidTakeName(const std::string& name)
{
    if (name.empty() || !std::all_of(name.begin(), name.end(), isNameChar)) {
        return false;
    }
    return !(name[0] == 'v' && allDigits(name.substr(1)));
}

std::string
TakeName::format() const
{
    char number[16];
    std::snprintf(number, sizeof(number), "%0*d", static_cast<int>(kMinVersionDigits), version);
    std::string out = imagePath + ".";
    if (!take.empty()) {
        out += take + ".";
    }
    return out + "v" + number + kProjectExtension;
}

bool
TakeName::parse(const std::string& path, const std::vector<std::string>& knownImageNames, TakeName* out)
{
    const std::size_t slash = path.find_last_of("/\\");
    const std::string dir = slash == std::string::npos ? std::string() : path.substr(0, slash + 1);
    const std::string file = slash == std::string::npos ? path : path.substr(slash + 1);

    std::string take;
    int version = 0;
    if (knownImageNames.empty()) {
        const std::string ext = kProjectExtension;
        if (file.size() <= ext.size() || file.compare(file.size() - ext.size(), ext.size(), ext) != 0) {
            return false;
        }
        std::string core = file.substr(0, file.size() - ext.size());
        const std::size_t versionDot = core.rfind('.');
        if (versionDot == std::string::npos || versionDot == 0 || !parseVersionToken(core.substr(versionDot + 1), &version)) {
            return false;
        }
        core.resize(versionDot);
        const std::size_t takeDot = core.rfind('.');
        std::string image = core;
        if (takeDot != std::string::npos && takeDot > 0 && TakeName::isValidTakeName(core.substr(takeDot + 1))) {
            take = core.substr(takeDot + 1);
            image = core.substr(0, takeDot);
        }
        out->imagePath = dir + image;
        out->take = take;
        out->version = version;
        return true;
    }

    const std::string* best = nullptr;
    std::string bestTake;
    int bestVersion = 0;
    for (const std::string& name : knownImageNames) {
        if (name.empty() || file.size() <= name.size() + 1 || file.compare(0, name.size(), name) != 0 || file[name.size()] != '.') {
            continue;
        }
        if (best && best->size() >= name.size()) {
            continue;
        }
        std::string t;
        int v = 0;
        if (parseSuffix(file.substr(name.size() + 1), &t, &v)) {
            best = &name;
            bestTake = t;
            bestVersion = v;
        }
    }
    if (!best) {
        return false;
    }
    out->imagePath = dir + *best;
    out->take = bestTake;
    out->version = bestVersion;
    return true;
}

std::map<std::string, std::vector<TakeVersions>>
groupTakeFiles(const std::vector<std::string>& fileNames, const std::vector<std::string>& imageNames)
{
    const std::set<std::string> images(imageNames.begin(), imageNames.end());
    struct Found {
        std::vector<int> versions;
        std::string latestFile;
        int latestVersion = 0;
    };
    std::map<std::string, std::map<std::string, Found>> byImage;
    for (const std::string& file : fileNames) {
        // Longest image name first, as TakeName::parse prefers; only a '.' can end an image name.
        for (std::size_t dot = file.rfind('.'); dot != std::string::npos && dot > 0; dot = file.rfind('.', dot - 1)) {
            const std::string image = file.substr(0, dot);
            if (!images.count(image)) {
                continue;
            }
            TakeName parsed;
            if (TakeName::parse(file, std::vector<std::string>(1, image), &parsed)) {
                Found& found = byImage[image][parsed.take];
                found.versions.push_back(parsed.version);
                if (parsed.version > found.latestVersion) {
                    found.latestVersion = parsed.version;
                    found.latestFile = file;
                }
                break;
            }
        }
    }
    std::map<std::string, std::vector<TakeVersions>> result;
    for (std::map<std::string, std::map<std::string, Found>>::iterator img = byImage.begin(); img != byImage.end(); ++img) {
        std::vector<TakeVersions>& takes = result[img->first];
        for (std::map<std::string, Found>::iterator it = img->second.begin(); it != img->second.end(); ++it) {
            std::sort(it->second.versions.begin(), it->second.versions.end());
            it->second.versions.erase(std::unique(it->second.versions.begin(), it->second.versions.end()), it->second.versions.end());
            TakeVersions tv;
            tv.take = it->first;
            tv.versions = it->second.versions;
            tv.latestFile = it->second.latestFile;
            takes.push_back(tv);
        }
    }
    return result;
}

std::vector<TakeVersions>
listTakes(const std::string& imagePath)
{
    namespace fs = std::filesystem;
    const fs::path image(imagePath);
    const std::string imageName = image.filename().string();
    if (imageName.empty()) {
        return std::vector<TakeVersions>();
    }
    fs::path dir = image.parent_path();
    if (dir.empty()) {
        dir = ".";
    }
    std::vector<std::string> files;
    std::error_code ec;
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code fec;
        if (it->is_regular_file(fec)) {
            files.push_back(it->path().filename().string());
        }
    }
    return groupTakeFiles(files, std::vector<std::string>(1, imageName))[imageName];
}

std::string
bakeFileFor(const TakeName& take)
{
    std::string file = take.format();
    file.resize(file.size() - (sizeof(kProjectExtension) - 1));

    return file + kPhotoBakeSuffix;
}

std::string
repointedBakeFile(const std::string& currentFile, const TakeName& take)
{
    const std::string suffix = kPhotoBakeSuffix;
    const std::string bake = bakeFileFor(take);
    if (currentFile.size() < suffix.size() || currentFile.compare(currentFile.size() - suffix.size(), suffix.size(), suffix) != 0) {
        return bake;
    }
    const std::size_t slash = currentFile.rfind('/');
    const std::size_t start = slash == std::string::npos ? 0 : slash + 1;
    const std::string name = currentFile.substr(start, currentFile.size() - suffix.size() - start);
    std::string tag = name;
    for (std::size_t begin = 0; begin <= name.size();) {
        std::size_t end = name.find('.', begin);
        if (end == std::string::npos) {
            end = name.size();
        }
        int version = 0;
        if (parseVersionToken(name.substr(begin, end - begin), &version)) {
            tag = end < name.size() ? name.substr(end + 1) : std::string();
        }
        begin = end + 1;
    }
    if (tag.empty()) {
        return bake;
    }

    return bake.substr(0, bake.size() - suffix.size()) + "." + tag + suffix;
}

bool
isBakeWrite(const NodePtr& node)
{
    if (!node || node->getPluginID() != PLUGINID_NATRON_WRITE) {
        return false;
    }
    KnobOutputFile* file = dynamic_cast<KnobOutputFile*>(node->getKnobByName(kOfxImageEffectFileParamName).get());
    if (!file) {
        return false;
    }
    const std::string value = file->getValue();
    const std::string suffix = kPhotoBakeSuffix;

    return value.size() > suffix.size() && value.compare(value.size() - suffix.size(), suffix.size(), suffix) == 0;
}

void
repointBakeWrites(const ProjectPtr& project, const TakeName& take)
{
    if (!project) {
        return;
    }
    NodesList nodes;
    project->getNodes_recursive(nodes, true);
    for (const NodePtr& node : nodes) {
        if (isBakeWrite(node)) {
            KnobOutputFile* file = dynamic_cast<KnobOutputFile*>(node->getKnobByName(kOfxImageEffectFileParamName).get());
            node->setOutputFilesForWriter(repointedBakeFile(file->getValue(), take));
        }
    }
}

namespace {
std::string
readFileName(const NodePtr& node, KnobFile** knob)
{
    KnobIPtr k = node->getKnobByName(kOfxImageEffectFileParamName);
    *knob = dynamic_cast<KnobFile*>(k.get());
    return *knob ? (*knob)->getValue() : std::string();
}

// Nodes created before their graph widget exists report no size or a smaller one than they
// are drawn at, so the layout never assumes less than this.
const double kMinNodeWidth = 120.;
const double kMinNodeHeight = 40.;
const double kBranchGap = 60.;
const double kRowGap = 40.;

void
logTakeProblem(const std::string& message)
{
    appPTR->writeToErrorLog_mt_safe(QString::fromUtf8("Photo take"), QDateTime::currentDateTime(), QString::fromStdString(message));
}

NodePtr
createGraphNode(const AppInstancePtr& app, const char* pluginID, const std::string& name = std::string())
{
    CreateNodeArgs args(pluginID, app->getProject());
    args.setProperty<bool>(kCreateNodeArgsPropSilent, true);
    args.setProperty<bool>(kCreateNodeArgsPropAddUndoRedoCommand, false);
    args.setProperty<bool>(kCreateNodeArgsPropAutoConnect, false);
    args.setProperty<bool>(kCreateNodeArgsPropSettingsOpened, false);
    if (!name.empty()) {
        args.setProperty<std::string>(kCreateNodeArgsPropNodeInitialName, name);
    }

    return app->createNode(args);
}

RawDevelop::NodeSize
layoutSize(const NodePtr& node)
{
    RawDevelop::NodeSize size;
    node->getSize(&size.width, &size.height);
    size.width = std::max(size.width, kMinNodeWidth);
    size.height = std::max(size.height, kMinNodeHeight);

    return size;
}

bool
setChoiceByID(const NodePtr& node, const char* name, const std::string& id)
{
    KnobChoice* knob = dynamic_cast<KnobChoice*>(node->getKnobByName(name).get());
    if (!knob) {
        return false;
    }
    knob->setValueFromID(id, 0);

    return knob->getActiveEntry().id == id;
}

struct RawTakeNodes {
    RawDevelop::Chain chain;
    NodePtr profiled;
    NodePtr neural; // null when it could not be created
    NodePtr denoise;
    NodePtr bake;
};

std::string
buildRawDevelop(const AppInstancePtr& app, const NodePtr& read, const std::string& imagePath, RawTakeNodes* nodes)
{
    nodes->chain = RawDevelop::buildHeadlessChain(read, false, false);
    const RawDevelop::Chain& chain = nodes->chain;
    if (!chain.hasDevelopNodes()) {
        return "Cannot build the raw development of " + imagePath;
    }

    nodes->profiled = createGraphNode(app, PLUGINID_NATRON_DENOISEPROFILED);
    nodes->denoise = createGraphNode(app, PLUGINID_NATRON_SWITCH);
    if (!nodes->profiled || !nodes->denoise) {
        return "Cannot create the denoise nodes of the take";
    }
    if (!NodeCollection::connectNodes(0, chain.demosaic, nodes->profiled) || !NodeCollection::connectNodes(0, chain.demosaic, nodes->denoise) || !NodeCollection::connectNodes(1, nodes->profiled, nodes->denoise) || !chain.inputColor->replaceInput(nodes->denoise, 0)) {
        return "Cannot connect the denoise nodes of the take";
    }
    KnobInt* which = dynamic_cast<KnobInt*>(nodes->denoise->getKnobByName(kSwitchParamWhich).get());
    if (!which) {
        return "The denoise Switch has no which parameter";
    }
    which->setValue(0, ViewSpec::all(), 0);

    // RawNeuralDenoise replaces the demosaic, so it takes the Bayer data before RawDemosaic.
    nodes->neural = createGraphNode(app, PLUGINID_NATRON_RAWNEURALDENOISE);
    if (!nodes->neural) {
        logTakeProblem("RawNeuralDenoise cannot be created; input 2 of the denoise Switch is left unconnected.");
    } else if (!NodeCollection::connectNodes(0, chain.highlights, nodes->neural) || !NodeCollection::connectNodes(2, nodes->neural, nodes->denoise)) {
        logTakeProblem("RawNeuralDenoise cannot be connected; input 2 of the denoise Switch is left unconnected.");
        nodes->neural->destroyNode(false, false);
        nodes->neural.reset();
    }

    nodes->bake = createGraphNode(app, PLUGINID_NATRON_WRITE);
    if (!nodes->bake || !NodeCollection::connectNodes(0, chain.colorCalibration, nodes->bake)) {
        return "Cannot create the develop bake Write of the take";
    }
    TakeName mainTake;
    mainTake.imagePath = imagePath;
    mainTake.version = 1;
    // The file type comes from the extension and refreshes the bit depth and compression menus.
    nodes->bake->setOutputFilesForWriter(bakeFileFor(mainTake));
    const std::string workingSpace = app->getProject()->getWorkingColorSpace();
    if (!setChoiceByID(nodes->bake, kNatronWriteParamBitDepth, OiioWriteSupport::dataTypeId(OiioWriteSupport::DataType::Half)) || !setChoiceByID(nodes->bake, kNatronWriteParamCompression, "zip") || !setChoiceByID(nodes->bake, kNatronWriteParamColorspace, workingSpace)) {
        return "Cannot set the develop bake Write to a half float ZIP EXR in the working space " + workingSpace;
    }
    KnobBool* readBack = dynamic_cast<KnobBool*>(nodes->bake->getKnobByName(kNatronWriteParamReadBack).get());
    if (!readBack) {
        return "The develop bake Write has no Read Back parameter";
    }
    readBack->setValue(true);

    return std::string();
}

void
layoutTakeGraph(const NodePtr& read, const std::vector<NodePtr>& column, const RawTakeNodes* raw)
{
    read->setPosition(0., 0.);
    const RawDevelop::NodeSize readSize = layoutSize(read);

    // A null slot is the row the denoise branches sit in: DenoiseProfiled and RawNeuralDenoise to
    // either side of the column, so the Switch's three inputs are apart and the edge from
    // RawDemosaic to the Switch runs straight down between them.
    std::vector<NodePtr> slots;
    std::vector<RawDevelop::NodeSize> sizes;
    RawDevelop::NodeSize branchRow;
    if (raw) {
        for (const NodePtr& branch : { raw->profiled, raw->neural }) {
            if (branch) {
                const RawDevelop::NodeSize size = layoutSize(branch);
                branchRow.width = std::max(branchRow.width, size.width);
                branchRow.height = std::max(branchRow.height, size.height);
            }
        }
    }
    for (const NodePtr& node : column) {
        slots.push_back(node);
        RawDevelop::NodeSize size = layoutSize(node);
        size.height += kRowGap;
        sizes.push_back(size);
        if (raw && node == raw->chain.demosaic) {
            slots.push_back(NodePtr());
            sizes.push_back({ branchRow.width, branchRow.height + kRowGap });
        }
    }
    const RawDevelop::ChainLayout layout = RawDevelop::layoutChain(0., 0., readSize.width, readSize.height, sizes);
    for (std::size_t i = 0; i < slots.size(); ++i) {
        if (slots[i]) {
            slots[i]->setPosition(layout.nodes[i].x, layout.nodes[i].y);
        }
    }
    if (!raw) {
        return;
    }
    const std::vector<NodePtr>::const_iterator row = std::find(slots.begin(), slots.end(), NodePtr());
    if (row == slots.end()) {
        return;
    }
    const RawDevelop::GraphRect& spacer = layout.nodes[(std::size_t)(row - slots.begin())];
    const RawDevelop::NodeSize anchor = layoutSize(raw->chain.demosaic);
    double anchorX = 0.;
    double anchorY = 0.;
    raw->chain.demosaic->getPosition(&anchorX, &anchorY);
    const double centre = anchorX + anchor.width / 2.;
    if (raw->profiled) {
        const RawDevelop::NodeSize size = layoutSize(raw->profiled);
        raw->profiled->setPosition(centre - kBranchGap - size.width, spacer.y);
    }
    if (raw->neural) {
        raw->neural->setPosition(centre + kBranchGap, spacer.y);
    }
}

void setProjectFormatFrom(const ProjectPtr& project, const NodePtr& formatSource);

void
setTakeProjectSettings(const ProjectPtr& project, const NodePtr& formatSource)
{
    KnobInt* range = dynamic_cast<KnobInt*>(project->getKnobByName("frameRange").get());
    KnobBool* lock = dynamic_cast<KnobBool*>(project->getKnobByName("lockRange").get());
    if (range) {
        range->setValue(1, ViewSpec::all(), 0);
        range->setValue(1, ViewSpec::all(), 1);
    }
    if (lock) {
        lock->setValue(true);
    }
    setProjectFormatFrom(project, formatSource);
}

void
setProjectFormatFrom(const ProjectPtr& project, const NodePtr& formatSource)
{
    const EffectInstancePtr effect = formatSource->getEffectInstance();
    const NodeMetadataConstPtr metadata = effect ? effect->getMetadata(1., ViewIdx(0)) : NodeMetadataConstPtr();
    const Format format = metadata ? Format(metadata->getOutputFormat(), metadata->getPixelAspectRatio(-1)) : Format();
    if (metadata && metadata->isOutputFormatFromProject()) {
        return;
    }
    if (format.isNull()) {
        logTakeProblem("The take keeps the default project format: " + formatSource->getScriptName_mt_safe() + " gives no output format.");

        return;
    }
    // setOrAddProjectFormat only replaces the project format while automatic setting is on, and
    // creating the Read may have turned it off.
    project->setAutoSetProjectFormatEnabled(true);
    project->setOrAddProjectFormat(format);
}

std::string
buildDefaultGraph(const AppInstancePtr& app, const std::string& imagePath)
{
    const ProjectPtr project = app->getProject();
    CreateNodeArgs readArgs(PLUGINID_NATRON_READ, project);
    NodePtr read = app->createReader(imagePath, readArgs);
    if (!read) {
        return "Cannot create the default take graph";
    }

    const bool raw = RawExtensions::isRawPath(imagePath);
    RawTakeNodes rawNodes;
    if (raw) {
        const std::string error = buildRawDevelop(app, read, imagePath, &rawNodes);
        if (!error.empty()) {
            return error;
        }
    }

    const NodePtr crop = createGraphNode(app, PLUGINID_NATRON_STILLSCROP);
    if (!crop || !crop->connectInput(raw ? rawNodes.bake : read, 0)) {
        return "Cannot create the crop of the take";
    }

    CreateNodeArgs outArgs(PLUGINID_NATRON_RENDEROUTPUT, project);
    NodePtr output = app->createNode(outArgs);
    CreateNodeArgs viewerArgs(PLUGINID_NATRON_VIEWER, project);
    NodePtr viewer = app->createNode(viewerArgs);
    if (!output || !viewer) {
        return "Cannot create the default take graph";
    }
    if (!output->connectInput(crop, 0) || !viewer->connectInput(output, 0)) {
        return "Cannot connect the default take graph";
    }

    std::vector<NodePtr> column;
    if (raw) {
        const RawDevelop::Chain& chain = rawNodes.chain;
        column = { chain.prepare, chain.temperature, chain.highlights, chain.demosaic, rawNodes.denoise, chain.inputColor, chain.colorCalibration, rawNodes.bake };
    }
    column.push_back(crop);
    column.push_back(output);
    column.push_back(viewer);
    layoutTakeGraph(read, column, raw ? &rawNodes : nullptr);

    // The crop is the last step, so the format the user works on is the prepared size before it.
    setTakeProjectSettings(project, raw ? rawNodes.denoise : read);

    return std::string();
}

// The prepared size before the crop: the denoise Switch of a raw develop, else the Read.
NodePtr
formatSourceOf(const NodePtr& crop)
{
    NodePtr node = crop->getInput(0);
    NodePtr first = node;
    for (int depth = 0; node && depth < 64; ++depth) {
        const EffectInstancePtr effect = node->getEffectInstance();
        if (node->getPluginID() == PLUGINID_NATRON_SWITCH || (effect && effect->isReader())) {
            return node;
        }
        node = node->getInput(0);
    }

    return first;
}

} // namespace

// Gives project the format of what its crops read, whose images have just changed.
void
syncTakeProjectFormat(const ProjectPtr& project)
{
    NodesList nodes;
    project->getNodes_recursive(nodes, true);
    for (const NodePtr& node : nodes) {
        if (node && node->getPluginID() == PLUGINID_NATRON_STILLSCROP) {
            const NodePtr source = formatSourceOf(node);
            if (source) {
                setProjectFormatFrom(project, source);

                return;
            }
        }
    }
}

namespace {
std::string
repointTemplateReads(const AppInstancePtr& app, const std::string& imagePath)
{
    NodesList nodes;
    app->getProject()->getNodes_recursive(nodes, true);
    std::vector<KnobFile*> placeholders;
    std::vector<KnobFile*> all;
    for (const NodePtr& node : nodes) {
        if (!node || !node->getEffectInstance() || !node->getEffectInstance()->isReader()) {
            continue;
        }
        KnobFile* knob = nullptr;
        const std::string value = readFileName(node, &knob);
        if (!knob) {
            continue;
        }
        all.push_back(knob);
        if (value.empty() || value == kPhotoTemplateImagePlaceholder) {
            placeholders.push_back(knob);
        }
    }
    if (all.empty()) {
        return "The photo default template has no Read node";
    }
    if (placeholders.empty() && all.size() == 1) {
        placeholders = all;
    }
    if (placeholders.empty()) {
        return std::string("The photo default template has several Read nodes and none with an empty file or ") + kPhotoTemplateImagePlaceholder;
    }
    for (KnobFile* knob : placeholders) {
        knob->setValue(imagePath);
    }
    return std::string();
}
} // namespace

std::string
buildTakeGraph(const AppInstancePtr& app, const std::string& imagePath, const std::string& templatePath)
{
    if (templatePath.empty()) {
        return buildDefaultGraph(app, imagePath);
    }
    Project::OpenTarget open;
    QString refusal;
    if (!Project::classifyOpenTarget(QString::fromStdString(templatePath), &open, &refusal)) {
        return refusal.toStdString();
    }
    if (!app->getProject()->loadProject(QString(), open.source)) {
        return "Cannot load the photo default template " + templatePath;
    }
    const std::string error = repointTemplateReads(app, imagePath);
    if (!error.empty()) {
        return error;
    }
    TakeName mainTake;
    mainTake.imagePath = imagePath;
    mainTake.version = 1;
    repointBakeWrites(app->getProject(), mainTake);
    syncTakeProjectFormat(app->getProject());
    return std::string();
}

std::string
writeDefaultDevelop(const std::string& imagePath, const std::string& templatePath, std::string* outPath)
{
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path image = fs::absolute(fs::path(imagePath), ec);
    if (ec || !fs::is_regular_file(image, ec)) {
        return "The image " + imagePath + " does not exist";
    }
    if (!templatePath.empty()) {
        Project::OpenTarget open;
        QString refusal;
        if (!Project::classifyOpenTarget(QString::fromStdString(templatePath), &open, &refusal)) {
            return refusal.toStdString();
        }
    }

    PhotoScratchApp scratch;
    if (!scratch.app()) {
        return "Cannot create a project for the develop";
    }
    const std::string error = buildTakeGraph(scratch.app(), image.string(), templatePath);
    if (!error.empty()) {
        return error;
    }

    const std::string dir = StandardPaths::writableLocation(StandardPaths::eStandardLocationTemp).toStdString();
    const std::string name = std::string("NatronDevelop-") + QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString() + kProjectExtension;
    const fs::path file = fs::path(dir) / name;
    QString savedPath;
    bool exists = false;
    if (dir.empty() || !scratch.app()->getProject()->saveNewProject(QString::fromStdString(dir + "/"), QString::fromStdString(name), &savedPath, &exists) || !fs::exists(file, ec)) {
        return "Cannot save " + file.string();
    }
    *outPath = file.string();
    return std::string();
}

std::string
createTake(const std::string& imagePath, const std::string& takeName, const std::string& templatePath, TakeName* created)
{
    namespace fs = std::filesystem;
    if (!takeName.empty() && !TakeName::isValidTakeName(takeName)) {
        return "\"" + takeName + "\" is not a take name: use letters, digits, _ and -, and not v followed by digits";
    }
    std::error_code ec;
    const fs::path image = fs::absolute(fs::path(imagePath), ec);
    if (ec || !fs::is_regular_file(image, ec)) {
        return "The image " + imagePath + " does not exist";
    }
    TakeName name;
    name.imagePath = image.string();
    name.take = takeName;
    name.version = 1;
    for (const TakeVersions& tv : listTakes(name.imagePath)) {
        if (tv.take == takeName) {
            return std::string(takeName.empty() ? "The image" : "The take") + " already has a project: " + name.format();
        }
    }

    if (!templatePath.empty()) {
        Project::OpenTarget open;
        QString refusal;
        if (!Project::classifyOpenTarget(QString::fromStdString(templatePath), &open, &refusal)) {
            return refusal.toStdString();
        }
    }

    PhotoScratchApp scratch;
    if (!scratch.app()) {
        return "Cannot create a project for the take";
    }
    const ProjectPtr project = scratch.app()->getProject();
    std::string error = buildTakeGraph(scratch.app(), name.imagePath, templatePath);
    if (!error.empty()) {
        return error;
    }
    repointBakeWrites(project, name);

    const std::string file = name.format();
    const fs::path filePath(file);
    QString savedPath;
    const QString dir = QString::fromStdString(filePath.parent_path().string() + "/");
    bool exists = false;
    if (!project->saveNewProject(dir, QString::fromStdString(filePath.filename().string()), &savedPath, &exists) || !fs::exists(filePath, ec)) {
        return exists ? std::string(takeName.empty() ? "The image" : "The take") + " already has a project: " + file : "Cannot save " + file;
    }
    if (created) {
        *created = name;
    }
    return std::string();
}

std::string
createTake(PhotoCatalog& catalog, std::int64_t imageId, const std::string& takeName, const std::string& templatePath, TakeName* created)
{
    std::string imagePath;
    std::string error = catalog.imagePath(imageId, &imagePath);
    if (!error.empty()) {
        return error;
    }
    error = createTake(imagePath, takeName, templatePath, created);
    if (!error.empty()) {
        return error;
    }
    return catalog.setTakeLatestVersion(imageId, takeName, 1);
}

bool
parseTakeProjectFile(const std::string& path, TakeName* take)
{
    namespace fs = std::filesystem;
    TakeName shape;
    if (!TakeName::parse(path, std::vector<std::string>(), &shape)) {
        return false;
    }
    const fs::path dir = fs::path(path).parent_path();
    std::vector<std::string> names;
    std::error_code ec;
    for (fs::directory_iterator it(dir.empty() ? fs::path(".") : dir, ec), end; !ec && it != end; it.increment(ec)) {
        std::error_code fec;
        const std::string name = it->path().filename().string();
        if (it->is_regular_file(fec) && (name.size() < 5 || name.compare(name.size() - 5, 5, kProjectExtension) != 0)) {
            names.push_back(name);
        }
    }
    if (names.empty()) {
        return false;
    }
    return TakeName::parse(path, names, take);
}

namespace {
std::string
recordedPathOf(const std::string& imagePath)
{
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path image(imagePath);
    const fs::path dir = fs::weakly_canonical(image.parent_path(), ec);
    return ec ? imagePath : (dir / image.filename()).string();
}

int
latestOnDisk(const TakeName& take)
{
    int latest = take.version;
    for (const TakeVersions& tv : listTakes(take.imagePath)) {
        if (tv.take == take.take && !tv.versions.empty()) {
            latest = std::max(latest, tv.versions.back());
        }
    }
    return latest;
}

// A new version or take is published without replacing: *exists reports a file that was already there, or appeared
// during the save, so the caller can pick another number or refuse. *written reports that the file was saved and made
// the current take, which stays true when only the catalog record then fails.
std::string
writeTake(const AppInstancePtr& app, const TakeName& name, bool* exists = nullptr, bool* written = nullptr)
{
    if (written) {
        *written = false;
    }
    namespace fs = std::filesystem;
    const fs::path file(name.format());
    const std::string dir = file.parent_path().string() + "/";
    QString savedPath;
    std::error_code ec;
    bool taken = false;
    const QString qdir = QString::fromStdString(dir);
    const QString qname = QString::fromStdString(file.filename().string());
    const bool saved = exists ? app->getProject()->saveNewProject(qdir, qname, &savedPath, &taken) : app->getProject()->saveProject(qdir, qname, &savedPath);
    if (exists) {
        *exists = taken;
    }
    if (taken) {
        return "Cannot save " + file.string() + ": it already exists";
    }
    if (!saved || !fs::exists(file, ec)) {
        return "Cannot save " + file.string();
    }
    app->setCurrentTake(name);
    if (written) {
        *written = true;
    }

    return recordTakeSaved(app, name);
}

QThreadPool&
takeRecordPool()
{
    static QThreadPool* pool = []() {
        QThreadPool* created = new QThreadPool;
        // One thread keeps queued records in save order and leaves the global pool, which a
        // running Library job may itself need, free while they wait for the catalog.
        created->setMaxThreadCount(1);
        created->setExpiryTimeout(-1);
        return created;
    }();

    return *pool;
}

std::mutex&
takeSavedObserverMutex()
{
    static std::mutex mutex;

    return mutex;
}

std::function<void(const TakeName&)>&
takeSavedObserver()
{
    static std::function<void(const TakeName&)> observer;

    return observer;
}

void
notifyTakeSaved(const TakeName& take)
{
    std::lock_guard<std::mutex> lock(takeSavedObserverMutex());
    if (takeSavedObserver()) {
        takeSavedObserver()(take);
    }
}
} // namespace

void
setTakeSavedObserver(std::function<void(const TakeName&)> observer)
{
    std::lock_guard<std::mutex> lock(takeSavedObserverMutex());
    takeSavedObserver() = std::move(observer);
}

std::string
recordTakeSaved(const AppInstancePtr& app, const TakeName& take)
{
    const std::shared_ptr<PhotoCatalog> catalog = app->getPhotoCatalog();
    if (!catalog || !catalog->isOpen()) {
        return std::string();
    }
    const std::string imagePath = recordedPathOf(take.imagePath);
    PhotoCatalog* target = catalog.get();
    // The version is read from disk when the record lands, not when the save happened, so a
    // record that waited behind a job never sets an older version than a later save left.
    TakeName recorded = take;
    recorded.imagePath = imagePath;
    const std::function<std::string()> record = [target, imagePath, take, recorded]() {
        std::int64_t imageId = 0;
        const std::string error = target->imageIdForPath(imagePath, &imageId);
        if (!error.empty() || imageId == 0) {
            return error;
        }
        const std::string recordError = target->setTakeLatestVersion(imageId, take.take, latestOnDisk(take), nullptr, true);
        if (recordError.empty()) {
            notifyTakeSaved(recorded);
        }
        return recordError;
    };
    const std::string error = record();
    if (error != PhotoCatalog::busyError()) {
        return error;
    }
    // An import or sidecar job can hold the catalog for minutes; the save has succeeded, so its
    // record waits for the job on a worker instead of failing or blocking the GUI.
    const std::weak_ptr<PhotoCatalog> queuedFor = catalog;
    takeRecordPool().start([queuedFor, record]() {
        const std::shared_ptr<PhotoCatalog> still = queuedFor.lock();
        if (!still) {
            return;
        }
        const std::string queued = still->runQueuedWrite(record);
        if (!queued.empty()) {
            qWarning().noquote() << QString::fromStdString("Cannot record a take save in the photo catalog: " + queued);
        }
    });

    return std::string();
}

bool
waitForTakeRecords(int msecs)
{
    return takeRecordPool().waitForDone(msecs);
}

bool
catalogTakeName(const std::string& imagePath, const std::string& takeName, int latestVersion, TakeName* out)
{
    if (latestVersion < 1) {
        return false;
    }
    out->imagePath = imagePath;
    out->take = takeName;
    out->version = latestVersion;

    return true;
}

std::string
openTake(const AppInstancePtr& app, const TakeName& take, AppInstancePtr* opened)
{
    namespace fs = std::filesystem;
    if (opened) {
        opened->reset();
    }
    std::error_code ec;
    TakeName name = take;
    name.imagePath = fs::absolute(fs::path(take.imagePath), ec).string();
    if (name.version < 1 || !fs::is_regular_file(fs::path(name.format()), ec)) {
        return "The take's project is missing: " + name.format();
    }
    // Closing first keeps the take in this window: the GUI loadProject opens another window for a non-empty project,
    // and the reset is where a modified project asks to be saved and can be cancelled. The layout stays, as the
    // take is opened from the Library pane, which a return to the default layout would close.
    if (!app->resetProjectKeepingLayout()) {
        return openTakeCancelled();
    }
    const AppInstancePtr result = app->loadProject(name.format());
    if (!result) {
        return "Cannot open " + name.format();
    }
    result->setCurrentTake(name);
    if (result != app) {
        result->setPhotoCatalog(app->getPhotoCatalog());
    }
    if (opened) {
        *opened = result;
    }
    return std::string();
}

const std::string&
openTakeCancelled()
{
    static const std::string error("Opening the take was cancelled");
    return error;
}

std::string
saveTake(const AppInstancePtr& app)
{
    TakeName name;
    if (!app->getCurrentTake(&name)) {
        return "The open project is not a photo take";
    }
    return writeTake(app, name);
}

std::string
versionUpTake(const AppInstancePtr& app, TakeName* saved)
{
    namespace fs = std::filesystem;
    TakeName name;
    if (!app->getCurrentTake(&name)) {
        return "The open project is not a photo take";
    }
    const TakeName current = name;
    name.version = latestOnDisk(name);
    for (;;) {
        if (name.version == std::numeric_limits<int>::max()) {
            repointBakeWrites(app->getProject(), current);
            return "No version number is left after v" + std::to_string(name.version);
        }
        ++name.version;
        repointBakeWrites(app->getProject(), name);
        bool exists = false;
        bool written = false;
        const std::string error = writeTake(app, name, &exists, &written);
        if (exists) {
            continue;
        }
        if (!written) {
            repointBakeWrites(app->getProject(), current);
        } else if (error.empty() && saved) {
            *saved = name;
        }
        return error;
    }
}

std::string
saveAsTake(const AppInstancePtr& app, const std::string& takeName, TakeName* saved)
{
    TakeName name;
    if (!app->getCurrentTake(&name)) {
        return "The open project is not a photo take";
    }
    if (!TakeName::isValidTakeName(takeName)) {
        return "\"" + takeName + "\" is not a take name: use letters, digits, _ and -, and not v followed by digits";
    }
    for (const TakeVersions& tv : listTakes(name.imagePath)) {
        if (tv.take == takeName) {
            return "The take \"" + takeName + "\" already exists";
        }
    }
    const TakeName current = name;
    name.take = takeName;
    name.version = 1;
    repointBakeWrites(app->getProject(), name);
    bool exists = false;
    bool written = false;
    std::string error = writeTake(app, name, &exists, &written);
    if (exists) {
        error = "The take \"" + takeName + "\" already exists";
    }
    if (!written) {
        repointBakeWrites(app->getProject(), current);
    } else if (error.empty() && saved) {
        *saved = name;
    }
    return error;
}

namespace {
std::string
canonicalPath(const std::string& path)
{
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path absolute = fs::absolute(fs::path(path), ec);
    if (ec) {
        return path;
    }
    const fs::path canonical = fs::weakly_canonical(absolute, ec);
    return ec ? absolute.string() : canonical.string();
}

bool
namesImage(KnobFile* knob, const std::string& canonicalImage)
{
    const std::string value = knob->getValue();
    if (value.empty()) {
        return false;
    }
    if (std::filesystem::path(value).is_absolute() && canonicalPath(value) == canonicalImage) {
        return true;
    }
    const std::string resolved = knob->getSingleFilePath();
    return !resolved.empty() && canonicalPath(resolved) == canonicalImage;
}

std::string
takeLabel(const std::string& fileName, const std::string& take)
{
    return take.empty() ? fileName : fileName + " (" + take + ")";
}

int
highestOnDisk(TakeName take)
{
    take.version = 0;
    return latestOnDisk(take);
}
bool
sameCatalog(const PhotoCatalog& catalog, const PasteDevelopBatch& batch)
{
    return canonicalPath(batch.catalogPath) == canonicalPath(catalog.path());
}

std::string
otherCatalogError(const PasteDevelopBatch& batch)
{
    return "The pasted develop was made in another catalog, " + batch.catalogPath;
}

// A value whose file moves with the project folder: bare relative, or spelled through [Project]
// or through a variable that is itself relative. Other variables stay as written, as they name
// places that do not depend on where the take is saved.
bool
followsProjectFolder(const std::string& value, const std::map<std::string, std::string>& env)
{
    if (value.empty() || !Project::isRelative(value)) {
        return false;
    }
    if (value[0] != '[') {
        return true;
    }
    const std::string::size_type close = value.find(']');
    if (close == std::string::npos) {
        return true;
    }
    const std::string name = value.substr(1, close - 1);
    if (name == NATRON_PROJECT_ENV_VAR_NAME) {
        return true;
    }
    const std::map<std::string, std::string>::const_iterator found = env.find(name);

    return found != env.end() && Project::isRelative(found->second);
}
} // namespace

struct PhotoDevelopPaste::Implementation {
    PhotoCatalog* catalog = nullptr;
    std::string error;
    PasteDevelopBatch batch;
    std::vector<PasteDevelopTarget> targets;
    std::size_t next = 0;
    std::set<std::pair<std::string, std::string>> openTakes;
    std::pair<std::string, std::string> sourceKey;
    std::set<std::pair<std::int64_t, std::string>> seen;
    std::unique_ptr<PhotoScratchApp> scratch;
    std::vector<KnobFilePtr> sourceReads;

    std::string resolve(const PasteDevelopTarget& target, PasteDevelopBatch::Version* version, bool* paste);
    std::string load(const std::string& sourceTakeFile, const std::string& sourceImage);
    void write(PasteDevelopBatch::Version version);
};

std::string
PhotoDevelopPaste::Implementation::resolve(const PasteDevelopTarget& target, PasteDevelopBatch::Version* version, bool* paste)
{
    namespace fs = std::filesystem;
    *paste = false;
    std::int64_t imageId = target.imageId;
    const PhotoCatalog::TakeRow* take = nullptr;
    std::vector<PhotoCatalog::TakeRow> takes;
    std::string error;
    if (target.takeId != 0) {
        error = catalog->takeRows(std::vector<std::int64_t>(1, target.takeId), &takes);
        if (!error.empty()) {
            return error;
        }
        if (takes.empty()) {
            batch.skipped.push_back("A take is no longer in the catalog");
            return std::string();
        }
        take = &takes.front();
        imageId = take->imageId;
    }
    PhotoCatalog::ImageRow row;
    bool found = false;
    error = catalog->imageRow(imageId, &row, &found);
    if (!error.empty()) {
        return error;
    }
    if (!found) {
        batch.skipped.push_back("An image is no longer in the catalog");
        return std::string();
    }
    if (target.takeId == 0) {
        error = catalog->takesOfImage(imageId, &takes);
        if (!error.empty()) {
            return error;
        }
        take = PhotoCatalog::defaultTake(takes);
    }

    version->imageId = imageId;
    version->take.imagePath = row.folder + "/" + row.filename;
    version->take.take = take ? take->name : std::string();
    version->hadRow = take != nullptr;
    version->previousLatest = take ? take->latestVersion : 0;
    version->label = takeLabel(row.filename, version->take.take);
    if (!seen.insert(std::make_pair(imageId, version->take.take)).second) {
        return std::string();
    }
    std::error_code ec;
    if (row.missing || !fs::is_regular_file(fs::path(version->take.imagePath), ec)) {
        batch.skipped.push_back(version->label + ": the image file is missing");
        return std::string();
    }
    const std::pair<std::string, std::string> key(canonicalPath(version->take.imagePath), version->take.take);
    if (key == sourceKey) {
        batch.skipped.push_back(version->label + ": the develop was copied from it");
        return std::string();
    }
    version->open = openTakes.count(key) > 0;
    *paste = true;

    return std::string();
}

std::string
PhotoDevelopPaste::Implementation::load(const std::string& sourceTakeFile, const std::string& sourceImage)
{
    Project::OpenTarget open;
    QString refusal;
    if (!Project::classifyOpenTarget(QString::fromStdString(sourceTakeFile), &open, &refusal)) {
        return refusal.toStdString();
    }
    scratch.reset(new PhotoScratchApp);
    const AppInstancePtr app = scratch->app();
    if (!app) {
        return "Cannot create a project for the paste";
    }
    const ProjectPtr project = app->getProject();
    const bool loaded = project->loadProject(QString(), open.source);
    scratch->restoreTopLevel();
    if (!loaded) {
        return "Cannot load " + sourceTakeFile;
    }
    const std::string image = canonicalPath(sourceImage);
    NodesList nodes;
    project->getNodes_recursive(nodes, true);
    for (const NodePtr& node : nodes) {
        if (!node || !node->getEffectInstance() || !node->getEffectInstance()->isReader()) {
            continue;
        }
        const KnobFilePtr knob = std::dynamic_pointer_cast<KnobFile>(node->getKnobByName(kOfxImageEffectFileParamName));
        if (knob && namesImage(knob.get(), image)) {
            sourceReads.push_back(knob);
        }
    }
    if (sourceReads.empty()) {
        return "The copied develop has no Read of " + std::filesystem::path(sourceImage).filename().string() + ", so the pasted versions could not read their own images";
    }

    // Saving into the target's folder moves [Project] there, and only values spelled through
    // [Project] are rewritten to follow, and only while the auto-fix preference is on.
    std::map<std::string, std::string> env;
    project->getEnvironmentVariables(env);
    for (const NodePtr& node : nodes) {
        if (!node) {
            continue;
        }
        const std::vector<KnobIPtr>& knobs = node->getKnobs();
        for (const KnobIPtr& knob : knobs) {
            const KnobFilePtr file = std::dynamic_pointer_cast<KnobFile>(knob);
            if (!file || file->isAnimated(0) || std::find(sourceReads.begin(), sourceReads.end(), file) != sourceReads.end()) {
                continue;
            }
            const std::string value = file->getValue();
            if (!followsProjectFolder(value, env)) {
                continue;
            }
            std::string resolved = value;
            project->canonicalizePath(resolved);
            if (resolved != value && !Project::isRelative(resolved)) {
                file->setValue(resolved);
            }
        }
    }

    return std::string();
}

void
PhotoDevelopPaste::Implementation::write(PasteDevelopBatch::Version version)
{
    namespace fs = std::filesystem;
    for (const KnobFilePtr& knob : sourceReads) {
        knob->setValue(version.take.imagePath);
    }
    const ProjectPtr project = scratch->app()->getProject();
    version.take.version = version.previousLatest;
    version.take.version = latestOnDisk(version.take);
    for (;;) {
        ++version.take.version;
        repointBakeWrites(project, version.take);
        syncTakeProjectFormat(project);
        const fs::path file(version.take.format());
        QString savedPath;
        bool exists = false;
        const bool saved = project->saveNewProject(QString::fromStdString(file.parent_path().string() + "/"), QString::fromStdString(file.filename().string()), &savedPath, &exists);
        if (exists) {
            continue;
        }
        std::error_code ec;
        if (!saved || !fs::exists(file, ec)) {
            batch.skipped.push_back(version.label + ": cannot save " + file.string());
            return;
        }
        version.mtime = PhotoCatalog::modificationTime(file.string());
        batch.versions.push_back(version);
        return;
    }
}

PhotoDevelopPaste::PhotoDevelopPaste(PhotoCatalog& catalog, const std::string& sourceTakeFile, const std::vector<PasteDevelopTarget>& targets,
                                     const std::string& sourceImage)
    : _imp(new Implementation)
{
    _imp->catalog = &catalog;
    _imp->batch.sourceTakeFile = sourceTakeFile;
    _imp->batch.catalogPath = catalog.path();
    _imp->targets = targets;
    TakeName source;
    std::error_code ec;
    if (!std::filesystem::is_regular_file(std::filesystem::path(sourceTakeFile), ec)) {
        _imp->error = "The develop to paste, " + sourceTakeFile + ", no longer exists";
        return;
    }
    if (!sourceImage.empty()) {
        source.imagePath = sourceImage;
    } else if (!parseTakeProjectFile(sourceTakeFile, &source)) {
        _imp->error = sourceTakeFile + " is not a take of an image beside it";
        return;
    }
    if (targets.empty()) {
        return;
    }
    for (const AppInstancePtr& app : appPTR->getAppInstances()) {
        TakeName current;
        if (app && app->getCurrentTake(&current)) {
            _imp->openTakes.insert(std::make_pair(canonicalPath(current.imagePath), current.take));
        }
    }
    if (sourceImage.empty()) {
        _imp->sourceKey = std::make_pair(canonicalPath(source.imagePath), source.take);
    }
    _imp->error = _imp->load(sourceTakeFile, source.imagePath);
}

PhotoDevelopPaste::~PhotoDevelopPaste() = default;

const std::string&
PhotoDevelopPaste::error() const
{
    return _imp->error;
}

int
PhotoDevelopPaste::count() const
{
    return static_cast<int>(_imp->targets.size());
}

int
PhotoDevelopPaste::done() const
{
    return static_cast<int>(_imp->next);
}

bool
PhotoDevelopPaste::step()
{
    if (!_imp->error.empty() || _imp->next >= _imp->targets.size()) {
        return false;
    }
    PasteDevelopBatch::Version version;
    bool paste = false;
    _imp->error = _imp->resolve(_imp->targets[_imp->next], &version, &paste);
    if (!_imp->error.empty()) {
        return false;
    }
    if (paste) {
        _imp->write(version);
    }
    ++_imp->next;

    return true;
}

const PasteDevelopBatch&
PhotoDevelopPaste::batch() const
{
    return _imp->batch;
}

std::string
recordPaste(PhotoCatalog& catalog, const PasteDevelopBatch& batch)
{
    if (!sameCatalog(catalog, batch)) {
        return otherCatalogError(batch);
    }
    std::string first;
    for (const PasteDevelopBatch::Version& version : batch.versions) {
        const int latest = latestOnDisk(version.take);
        const std::string error = catalog.runQueuedWrite([&catalog, &version, latest]() {
            return catalog.setTakeLatestVersion(version.imageId, version.take.take, latest, nullptr, true);
        });
        if (first.empty() && !error.empty()) {
            first = error;
        }
    }
    return first;
}

std::string
pasteDevelop(PhotoCatalog& catalog, const std::string& sourceTakeFile, const std::vector<PasteDevelopTarget>& targets, PasteDevelopBatch* batch,
             const std::string& sourceImage)
{
    std::string error;
    {
        PhotoDevelopPaste paste(catalog, sourceTakeFile, targets, sourceImage);
        while (paste.step()) {
        }
        error = paste.error();
        *batch = paste.batch();
    }
    const std::string recorded = recordPaste(catalog, *batch);

    return error.empty() ? recorded : error;
}

std::string
undoPaste(PhotoCatalog& catalog, const PasteDevelopBatch& batch, std::vector<std::string>* problems)
{
    namespace fs = std::filesystem;
    if (!sameCatalog(catalog, batch)) {
        return otherCatalogError(batch);
    }
    std::string first;
    for (const PasteDevelopBatch::Version& version : batch.versions) {
        const std::string file = version.take.format();
        std::error_code ec;
        if (fs::exists(fs::path(file), ec)) {
            if (PhotoCatalog::modificationTime(file) != version.mtime) {
                if (problems) {
                    problems->push_back(version.label + ": " + file + " was changed after the paste and is kept");
                }
                continue;
            }
            if (!fs::remove(fs::path(file), ec) && ec) {
                if (problems) {
                    problems->push_back(version.label + ": cannot delete " + file + ": " + ec.message());
                }
                continue;
            }
        }
        const int left = highestOnDisk(version.take);
        std::string error;
        if (left > 0) {
            error = catalog.runQueuedWrite([&catalog, &version, left]() {
                return catalog.setTakeLatestVersion(version.imageId, version.take.take, left, nullptr, true);
            });
        } else if (version.hadRow) {
            error = catalog.runQueuedWrite([&catalog, &version]() {
                return catalog.setTakeLatestVersion(version.imageId, version.take.take, version.previousLatest, nullptr, true);
            });
        } else {
            error = catalog.runQueuedWrite([&catalog, &version]() { return catalog.removeTake(version.imageId, version.take.take); });
        }
        if (first.empty() && !error.empty()) {
            first = error;
        }
    }
    return first;
}

NATRON_NAMESPACE_EXIT
