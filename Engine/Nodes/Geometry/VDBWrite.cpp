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

#include "VDBWrite.h"

#include <cmath>
#include <memory>
#include <string>
#include <vector>

#include "Engine/Geo/GeoOpenVDB.h"

#include "Engine/AppInstance.h"
#include "Engine/FileStampRegistry.h"
#include "Engine/Geo/GeoGroupOps.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoFile.h"
#include "Engine/Nodes/Geometry/GeoFileCache.h"
#include "Engine/Nodes/Geometry/GeoNodeKnobUtils.h"
#include "Engine/OutputSchedulerThread.h"

NATRON_NAMESPACE_ENTER

namespace {
// In the order of the Group Type options.
constexpr GeoGroupTypeEnum kGroupTypes[] = { eGeoGroupTypePoints, eGeoGroupTypePrimitives, eGeoGroupTypeGuess };

void
setSecretAndDisabled(const KnobIPtr& knob,
                     bool secret)
{
    if (!knob) {
        return;
    }
    knob->setSecret(secret);
    knob->setAllDimensionsEnabled(!secret);
}

bool
isBlank(const std::string& value)
{
    return value.find_first_not_of(" \t\r\n") == std::string::npos;
}

// The primitives @p group selects; *everything is set instead for a blank group.
bool
selectPrimitives(const GeoDetail& detail,
                 const std::string& group,
                 GeoGroupTypeEnum groupType,
                 bool* everything,
                 GeoElementMask* primitives,
                 std::string* error)
{
    *everything = isBlank(group);
    if (*everything) {
        return true;
    }
    if (groupType == eGeoGroupTypeGuess) {
        const GeoGroupTypeEnum allowed[] = { eGeoGroupTypePoints, eGeoGroupTypePrimitives };
        if (!geoGuessGroupType(detail, group, allowed, eGeoGroupTypePrimitives, &groupType, error)) {
            return false;
        }
    }
    if (groupType == eGeoGroupTypePoints) {
        GeoElementMask points(detail.elementOffsetSize(eGeoAttribClassPoint), 0);
        if (!geoSelectElements(detail, eGeoAttribClassPoint, group, &points, error)) {
            return false;
        }
        *primitives = geoPromotePointsToPrimitives(detail, points, true);

        return true;
    }
    primitives->assign(detail.elementOffsetSize(eGeoAttribClassPrimitive), 0);

    return geoSelectElements(detail, eGeoAttribClassPrimitive, group, primitives, error);
}
} // anonymous namespace

bool
VDBWrite::writeFile(const GeoDetail& detail,
                    const VDBWriteParams& params,
                    const std::string& path,
                    std::string* error,
                    const GeoVDBAbortFunc& aborted)
{
    const auto fail = [error](const QString& message) {
        if (error) {
            *error = message.toStdString();
        }

        return false;
    };

    if (path.empty()) {
        return fail(tr("No file to write to."));
    }
    bool everything = false;
    GeoElementMask selected;
    if (!selectPrimitives(detail, params.group, params.groupType, &everything, &selected, error)) {
        return false;
    }
    bool anyVDB = false;
    std::vector<GeoVDBNamedGrid> grids;
    detail.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        if (detail.primitiveType(prim) != eGeoPrimitiveVDB) {
            return;
        }
        anyVDB = true;
        if (!everything && ((std::size_t(prim) >= selected.size()) || !selected[std::size_t(prim)])) {
            return;
        }
        grids.push_back(GeoVDBNamedGrid { geoVDBGrid(detail, prim).get(), std::string(geoVDBName(detail, prim)) });
    });
    if (!anyVDB) {
        return fail(tr("The input has no VDB primitive to write."));
    }
    if (grids.empty()) {
        return fail(tr("The group selects no VDB primitive to write."));
    }

    GeoVDBWriteOptions options;
    options.saveFloatAsHalf = params.saveFloatAsHalf;
    switch (params.compression) {
    case eVDBWriteCompressionNone:
        options.compression = openvdb::io::COMPRESS_ACTIVE_MASK;
        break;
    case eVDBWriteCompressionZip:
        if (!openvdb::io::Archive::hasZLibCompression()) {
            return fail(tr("This build of OpenVDB cannot write Zip compression."));
        }
        options.compression = openvdb::io::COMPRESS_ZIP | openvdb::io::COMPRESS_ACTIVE_MASK;
        break;
    case eVDBWriteCompressionBlosc:
        if (!openvdb::io::Archive::hasBloscCompression()) {
            return fail(tr("This build of OpenVDB cannot write Blosc compression."));
        }
        options.compression = openvdb::io::COMPRESS_BLOSC | openvdb::io::COMPRESS_ACTIVE_MASK;
        break;
    }

    return geoWriteVDBFile(grids, path, options, error, aborted);
} // VDBWrite::writeFile

VDBWrite::VDBWrite(NodePtr node)
    : NativeEffectBase(node)
{
}

VDBWrite::~VDBWrite()
{
}

const NodeSpec*
VDBWrite::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
VDBWrite::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    KnobOutputFilePtr file = createKnob<KnobOutputFile>(tr("Filename").toStdString());
    file->setName(kVDBWriteParamFile);
    file->setHintToolTip(tr("The OpenVDB files to write, one per frame. Write the frame number as #### (one # per digit), "
                            "%04d, $F (unpadded) or $F4 (padded to 4 digits). Missing directories are created when the "
                            "files are written.")
                             .toStdString());
    file->setFileExtensions({ "vdb" });
    file->setAnimationEnabled(false);
    page->addKnob(file);
    _file = file;

    KnobStringPtr group = createKnob<KnobString>(tr("Group").toStdString());
    group->setName(kVDBWriteParamGroup);
    group->setHintToolTip(tr("The VDB primitives to write: element numbers and ranges (0-10, 0-20:2), group names or "
                             "globs, * for everything, @attribute comparisons (@name==density), and the prefixes ! "
                             "(everything the term does not select) and ^ (remove the term's elements). Blank writes "
                             "every VDB primitive.")
                              .toStdString());
    group->setAnimationEnabled(false);
    page->addKnob(group);
    _group = group;

    KnobChoicePtr groupType = createKnob<KnobChoice>(tr("Group Type").toStdString());
    groupType->setName(kVDBWriteParamGroupType);
    groupType->setHintToolTip(tr("Whether the group pattern selects points or primitives.").toStdString());
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("points", tr("Points").toStdString(),
                                       tr("The VDB primitives on the selected points.").toStdString()));
        options.push_back(ChoiceOption("primitives", tr("Primitives").toStdString(),
                                       tr("The selected VDB primitives.").toStdString()));
        options.push_back(ChoiceOption("guess", tr("Guess from Group").toStdString(),
                                       tr("The class the group pattern names: a group name means the class that has it, "
                                          "and plain numbers mean primitives.")
                                           .toStdString()));
        groupType->populateChoices(options);
    }
    groupType->setDefaultValue(2);
    groupType->setAnimationEnabled(false);
    page->addKnob(groupType);
    _groupType = groupType;

    KnobBoolPtr saveFloatAsHalf = createKnob<KnobBool>(tr("Save Float As Half").toStdString());
    saveFloatAsHalf->setName(kVDBWriteParamSaveFloatAsHalf);
    saveFloatAsHalf->setHintToolTip(tr("Stores the values of float and vector grids as 16-bit half floats, for files about "
                                       "half the size at reduced precision. Off, a grid keeps the half-float flag it was "
                                       "read with.")
                                        .toStdString());
    saveFloatAsHalf->setDefaultValue(false);
    saveFloatAsHalf->setAnimationEnabled(false);
    page->addKnob(saveFloatAsHalf);
    _saveFloatAsHalf = saveFloatAsHalf;

    KnobChoicePtr compression = createKnob<KnobChoice>(tr("Compression").toStdString());
    compression->setName(kVDBWriteParamCompression);
    compression->setHintToolTip(tr("How the voxel data is compressed in the file. Every option leaves out the inactive "
                                   "voxels that equal the background.")
                                    .toStdString());
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("none", tr("None").toStdString(),
                                       tr("No compression: the fastest to write and read, and the largest.").toStdString()));
        options.push_back(ChoiceOption("zip", tr("Zip").toStdString(),
                                       tr("Zlib compression: small files that every OpenVDB reader can open.").toStdString()));
        options.push_back(ChoiceOption("blosc", tr("Blosc").toStdString(),
                                       tr("Blosc compression: faster than Zip at a similar size, but only readers built "
                                          "with Blosc can open the files.")
                                           .toStdString()));
        compression->populateChoices(options);
    }
    compression->setDefaultValue((int)eVDBWriteCompressionZip);
    compression->setAnimationEnabled(false);
    page->addKnob(compression);
    _compression = compression;

    KnobChoicePtr frameRange = createKnob<KnobChoice>(tr("Frame Range").toStdString());
    frameRange->setName(kVDBWriteParamFrameRange);
    frameRange->setHintToolTip(tr("The frames rendering the node writes.").toStdString());
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("union", tr("Input").toStdString(),
                                       tr("The frame range of the input.").toStdString()));
        options.push_back(ChoiceOption("project", tr("Project").toStdString(),
                                       tr("The project's frame range.").toStdString()));
        options.push_back(ChoiceOption("manual", tr("Manual").toStdString(),
                                       tr("First Frame to Last Frame.").toStdString()));
        frameRange->populateChoices(options);
    }
    frameRange->setDefaultValue((int)eFrameRangeProject);
    frameRange->setAnimationEnabled(false);
    page->addKnob(frameRange);
    _frameRange = frameRange;

    KnobIntPtr firstFrame = createKnob<KnobInt>(tr("First Frame").toStdString());
    firstFrame->setName(kVDBWriteParamFirstFrame);
    firstFrame->setHintToolTip(tr("The first frame to write, when the Frame Range is Manual.").toStdString());
    firstFrame->setDefaultValue(0);
    firstFrame->setAnimationEnabled(false);
    firstFrame->disableSlider();
    firstFrame->setAddNewLine(false);
    page->addKnob(firstFrame);
    _firstFrame = firstFrame;

    KnobIntPtr lastFrame = createKnob<KnobInt>(tr("Last Frame").toStdString());
    lastFrame->setName(kVDBWriteParamLastFrame);
    lastFrame->setHintToolTip(tr("The last frame to write, when the Frame Range is Manual.").toStdString());
    lastFrame->setDefaultValue(0);
    lastFrame->setAnimationEnabled(false);
    lastFrame->disableSlider();
    page->addKnob(lastFrame);
    _lastFrame = lastFrame;

    refreshKnobVisibility();

    // The node scopes the connection, so the slot runs on the main thread and never after the node
    // is gone; a render may keep this effect alive past its node, hence the check that the node
    // still holds it.
    NodePtr node = getNode();
    RenderEnginePtr engine = getRenderEngine();
    if (engine && node) {
        NodeWPtr weakNode = node;
        QObject::connect(engine.get(), &RenderEngine::renderFinished, node.get(), [this, weakNode](int retCode) {
            NodePtr aliveNode = weakNode.lock();
            EffectInstancePtr alive = aliveNode ? aliveNode->getEffectInstance() : EffectInstancePtr();
            if (alive.get() == this) {
                onRenderFinished(retCode);
            }
        });
    }
} // VDBWrite::initializeKnobs

void
VDBWrite::onKnobsLoaded()
{
    refreshKnobVisibility();
}

void
VDBWrite::refreshKnobVisibility()
{
    const KnobChoicePtr frameRange = _frameRange.lock();
    const bool manual = frameRange && (frameRange->getValue() == (int)eFrameRangeManual);

    setSecretAndDisabled(_firstFrame.lock(), !manual);
    setSecretAndDisabled(_lastFrame.lock(), !manual);
}

bool
VDBWrite::knobChanged(KnobI* k,
                      ValueChangedReasonEnum reason,
                      ViewSpec /*view*/,
                      double /*time*/,
                      bool /*originatedFromMainThread*/)
{
    if (reason == eValueChangedReasonTimeChanged) {
        return false;
    }
    const KnobChoicePtr frameRange = _frameRange.lock();
    if (!frameRange || (k != frameRange.get())) {
        return false;
    }
    const KnobIntPtr firstFrame = _firstFrame.lock();
    const KnobIntPtr lastFrame = _lastFrame.lock();
    // Switching to Manual starts from the project's range rather than from 0 to 0.
    if ((frameRange->getValue() == (int)eFrameRangeManual) && firstFrame && lastFrame && (firstFrame->getValue() == 0) && (lastFrame->getValue() == 0)) {
        double first = 0.;
        double last = 0.;
        getApp()->getFrameRange(&first, &last);
        firstFrame->setValue((int)std::floor(first));
        lastFrame->setValue((int)std::floor(last));
    }
    refreshKnobVisibility();

    return true;
}

void
VDBWrite::getFrameRange(double* first,
                        double* last)
{
    const KnobChoicePtr frameRange = _frameRange.lock();
    const KnobIntPtr firstFrame = _firstFrame.lock();
    const KnobIntPtr lastFrame = _lastFrame.lock();
    const int choice = frameRange ? frameRange->getValue() : (int)eFrameRangeProject;

    if ((choice == (int)eFrameRangeManual) && firstFrame && lastFrame) {
        *first = firstFrame->getValue();
        *last = lastFrame->getValue();
    } else if (choice == (int)eFrameRangeInput) {
        EffectInstance::getFrameRange(first, last);
    } else {
        getApp()->getFrameRange(first, last);
    }
}

bool
VDBWrite::dependsOnProjectFrameRange() const
{
    const KnobChoicePtr frameRange = _frameRange.lock();

    return !frameRange || (frameRange->getValue() == (int)eFrameRangeProject);
}

std::string
VDBWrite::currentPattern() const
{
    const KnobOutputFilePtr file = _file.lock();
    if (!file) {
        return std::string();
    }

    // getValue() is not const; it only reads the stored value.
    return GeoFile::expandPattern(const_cast<VDBWrite*>(this), file->getValue());
}

std::string
VDBWrite::outputFilePattern()
{
    return currentPattern();
}

bool
VDBWrite::rendersFramesInOrder() const
{
    return GeoFileCache::inputsNeedOrderedFrames(getNode());
}

VDBWriteParams
VDBWrite::paramsAt(double time,
                   ViewIdx view) const
{
    VDBWriteParams p;
    p.group = geoKnobValueAt<std::string>(_group, p.group, time, view);
    const int groupType = geoKnobValueAt<int>(_groupType, 2, time, view);
    if ((groupType >= 0) && (groupType < (int)(sizeof(kGroupTypes) / sizeof(kGroupTypes[0])))) {
        p.groupType = kGroupTypes[groupType];
    }
    p.saveFloatAsHalf = geoKnobValueAt<bool>(_saveFloatAsHalf, p.saveFloatAsHalf, time, view);
    const int compression = geoKnobValueAt<int>(_compression, (int)p.compression, time, view);
    if ((compression >= (int)eVDBWriteCompressionNone) && (compression <= (int)eVDBWriteCompressionBlosc)) {
        p.compression = (VDBWriteCompressionEnum)compression;
    }

    return p;
}

StatusEnum
VDBWrite::renderGeometry(const GeoRenderActionArgs& args,
                         GeoDetailConstPtr* outputDetail,
                         std::string* /*errorMessage*/)
{
    GeoDetailConstPtr input = args.getInputDetail(0);
    *outputDetail = input ? input : std::make_shared<const GeoDetail>(GeoDetailBuilder().finish());

    return eStatusOK;
}

StatusEnum
VDBWrite::writeGeometryFrame(double time,
                             ViewIdx view,
                             const GeoDetailConstPtr& detail,
                             std::string* error)
{
    // Also a persistent message, so the node shows why its render failed.
    const auto fail = [this, error](const std::string& message) {
        if (error) {
            *error = message;
        }
        setPersistentMessage(eMessageTypeError, message);

        return eStatusFailed;
    };

    const std::string pattern = currentPattern();
    if (pattern.empty()) {
        return fail(tr("No file to write to.").toStdString());
    }
    int firstFrame = 0;
    int lastFrame = 0;
    if (getRunningRenderRequestedRange(&firstFrame, &lastFrame) && (lastFrame > firstFrame) && !GeoFile::isFrameSequencePattern(pattern)) {
        return fail(tr("The Filename has no frame number, so every frame from %1 to %2 would overwrite the same file. "
                       "Write the frame number in it as #### or $F4.")
                        .arg(firstFrame)
                        .arg(lastFrame)
                        .toStdString());
    }
    const int frame = (int)std::floor(time + 0.5);
    if (!detail) {
        return fail(tr("Nothing to write at frame %1.").arg(frame).toStdString());
    }
    const std::string path = GeoFile::resolvePath(this, pattern, frame, view);
    std::string message;
    if (!writeFile(*detail, paramsAt(time, view), path, &message, [this]() { return aborted(); })) {
        return fail(message);
    }
    {
        std::lock_guard<std::mutex> lock(_writtenPathsMutex);
        _writtenPaths.push_back(path);
    }

    return eStatusOK;
}

void
VDBWrite::onRenderFinished(int retCode)
{
    std::vector<std::string> written;
    {
        std::lock_guard<std::mutex> lock(_writtenPathsMutex);
        written.swap(_writtenPaths);
    }
    if (retCode == 0) {
        clearPersistentMessage(false);
    }
    if (written.empty()) {
        return;
    }
    FileStampRegistry& registry = FileStampRegistry::instance();
    for (const std::string& path : written) {
        registry.invalidate(path);
    }
    KnobFile::reloadNodesReadingFiles(written, this);
}

NATRON_NAMESPACE_EXIT
