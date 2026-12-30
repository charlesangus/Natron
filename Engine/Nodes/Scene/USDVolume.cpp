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

#include "USDVolume.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <map>
#include <set>
#include <string>
#include <vector>

#include <QCoreApplication>
#include <QString>
#include <QThread>
#include <QtConcurrentRun>

#include <SequenceParsing.h>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ContentHasher.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoFile.h"
#include "Engine/Nodes/IO/ReadTimeDomain.h"
#include "Engine/Nodes/Scene/RenderSettingsKnobs.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/Project.h"
#include "Serialization/KnobSerialization.h"
#include "Serialization/NodeSerialization.h"

#include <pxr/usd/usdVol/openVDBAsset.h>
#include <pxr/usd/usdVol/volume.h>

NATRON_NAMESPACE_ENTER

namespace {
std::string
escapeField(const std::string& text)
{
    std::string out;
    out.reserve(text.size());
    for (char c : text) {
        if (c == '\\') {
            out += "\\\\";
        } else if (c == '\t') {
            out += "\\t";
        } else if (c == '\n') {
            out += "\\n";
        } else {
            out += c;
        }
    }

    return out;
}

std::string
unescapeField(const std::string& text)
{
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size(); ++i) {
        if ((text[i] != '\\') || (i + 1 == text.size())) {
            out += text[i];
            continue;
        }
        const char next = text[++i];
        out += (next == 't') ? '\t' : (next == 'n') ? '\n'
                                                    : next;
    }

    return out;
}

std::vector<std::string>
splitOn(const std::string& text,
        char separator)
{
    std::vector<std::string> parts(1);
    for (char c : text) {
        if (c == separator) {
            parts.push_back(std::string());
        } else {
            parts.back() += c;
        }
    }

    return parts;
}

void
numberOccurrences(std::vector<USDVolume::GridEntry>* grids)
{
    std::map<std::string, int> seen;
    for (USDVolume::GridEntry& entry : *grids) {
        entry.occurrence = seen[entry.grid.name]++;
    }
}

std::vector<USDVolume::GridEntry>
entriesOf(const std::vector<VolumeFields::Grid>& grids)
{
    std::vector<USDVolume::GridEntry> entries;
    entries.reserve(grids.size());
    for (const VolumeFields::Grid& grid : grids) {
        USDVolume::GridEntry entry;
        entry.grid = grid;
        entries.push_back(entry);
    }
    numberOccurrences(&entries);

    return entries;
}

std::string
getDefaultFieldName(const USDVolume::GridEntry& entry)
{
    return (entry.occurrence == 0) ? entry.grid.name : entry.grid.name + std::to_string(entry.occurrence + 1);
}

// USD's fieldDataType for an OpenVDB value type; empty for one USD has no token for.
std::string
getFieldDataType(const std::string& valueType)
{
    static const std::map<std::string, std::string> kTypes = {
        { "half", "half" },
        { "float", "float" },
        { "double", "double" },
        { "int32", "int" },
        { "uint32", "uint" },
        { "int64", "int64" },
        { "vec2h", "half2" },
        { "vec2s", "float2" },
        { "vec2d", "double2" },
        { "vec2i", "int2" },
        { "vec3h", "half3" },
        { "vec3s", "float3" },
        { "vec3d", "double3" },
        { "vec3i", "int3" },
        { "mat3d", "matrix3d" },
        { "mat4d", "matrix4d" },
        { "quatd", "quatd" },
        { "bool", "bool" },
        { "mask", "mask" },
        { "string", "string" },
    };
    const std::map<std::string, std::string>::const_iterator found = kTypes.find(valueType);

    return (found == kTypes.end()) ? std::string() : found->second;
}

std::string
getFieldClass(const std::string& gridClass)
{
    if (gridClass == "level set") {
        return "levelSet";
    }
    if (gridClass == "fog volume") {
        return "fogVolume";
    }
    if (gridClass == "staggered") {
        return "staggered";
    }

    return gridClass.empty() ? std::string() : std::string("unknown");
}

// How a vector grid's values transform, as USD's role hint; empty for a grid that is not one.
std::string
getVectorDataRoleHint(const std::string& vectorType)
{
    if (vectorType.empty()) {
        return std::string();
    }
    if ((vectorType == "covariant") || (vectorType == "covariant normalize")) {
        return "Normal";
    }
    if (vectorType == "contravariant relative") {
        return "Vector";
    }
    if (vectorType == "contravariant absolute") {
        return "Point";
    }

    return "None";
}

struct FieldBinding {
    USDVolume::GridEntry entry;
    std::string relationship;
    bool indexed = false;
};

struct FrameSample {
    bool visible = false;
    std::string path;
    bool hasExtent = false;
    PXR_NS::GfVec3f extentMin;
    PXR_NS::GfVec3f extentMax;
};
} // anonymous namespace

USDVolume::USDVolume(NodePtr node)
    : NativeEffectBase(node)
{
}

USDVolume::~USDVolume()
{
}

const NodeSpec*
USDVolume::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

std::string
USDVolume::encodeGridList(const std::vector<GridEntry>& grids)
{
    std::string text;
    for (const GridEntry& entry : grids) {
        if (!text.empty()) {
            text += '\n';
        }
        text += escapeField(entry.grid.name) + '\t' + escapeField(entry.grid.valueType) + '\t' + escapeField(entry.grid.gridClass) + '\t' + escapeField(entry.grid.vectorType)
            + '\t' + std::to_string(entry.occurrence) + '\t' + (entry.present ? '1' : '0');
    }

    return text;
}

std::vector<USDVolume::GridEntry>
USDVolume::decodeGridList(const std::string& text)
{
    std::vector<GridEntry> grids;
    if (text.empty()) {
        return grids;
    }
    bool numbered = true;
    for (const std::string& line : splitOn(text, '\n')) {
        const std::vector<std::string> fields = splitOn(line, '\t');
        GridEntry entry;
        entry.grid.name = unescapeField(fields[0]);
        entry.grid.valueType = (fields.size() > 1) ? unescapeField(fields[1]) : std::string();
        entry.grid.gridClass = (fields.size() > 2) ? unescapeField(fields[2]) : std::string();
        entry.grid.vectorType = (fields.size() > 3) ? unescapeField(fields[3]) : std::string();
        if (fields.size() > 4) {
            entry.occurrence = std::max(0, std::atoi(fields[4].c_str()));
        } else {
            numbered = false;
        }
        entry.present = (fields.size() <= 5) || (fields[5] != "0");
        grids.push_back(entry);
    }
    if (!numbered) {
        numberOccurrences(&grids);
    }

    return grids;
}

std::vector<std::string>
USDVolume::getRowNames(const std::vector<GridEntry>& grids)
{
    std::vector<std::string> names;
    std::set<std::string> taken;
    names.reserve(grids.size());
    for (const GridEntry& entry : grids) {
        std::string base = RenderSettingsKnobs::camelCaseFromKey(entry.grid.name, true);
        if (base.empty() || std::isdigit((unsigned char)base[0])) {
            base = "grid" + base;
        }
        if (entry.occurrence > 0) {
            base += std::to_string(entry.occurrence + 1);
        }
        std::string name = base;
        for (int n = 2; taken.count(name); ++n) {
            name = base + "_" + std::to_string(n);
        }
        taken.insert(name);
        names.push_back(name);
    }

    return names;
}

void
USDVolume::onScriptNameChanged(const std::string& /*fullyQualifiedName*/)
{
    followSceneNodeRename(_primPath.lock(), getSceneNodeDefaultPrimPath(this, "Volume"));
}

void
USDVolume::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));

    KnobFilePtr file = createKnob<KnobFile>(tr("File"));
    file->setName(kUSDVolumeParamFile);
    file->setHintToolTip(tr("The OpenVDB file the volume reads. For a sequence, write the frame number as #### (one # per "
                            "digit) or %04d. Changing the file lists its grids again: the rows of grids it still has keep "
                            "their settings, and the rows of grids it lacks are hidden until a file with them is loaded. "
                            "For a sequence the grids are those of its first and last files."));
    file->setFileExtensions({ "vdb" });
    file->setOpensSequences();
    file->setAnimationEnabled(false);
    page->addKnob(file);
    _file = file;

    KnobButtonPtr reload = file->createReloadButton(kUSDVolumeParamReload,
                                                    tr("Reads the files again, so a volume changed on disk is what the node outputs, "
                                                       "and lists their grids again."));
    page->addKnob(reload);
    _reload = reload;

    _primPath = createScenePrimPathKnob(this, page, getSceneNodeDefaultPrimPath(this, "Volume"), tr("The path of the volume prim the node authors."));

    KnobGroupPtr grids = createKnob<KnobGroup>(tr("Grids"));
    grids->setName(kUSDVolumeParamGrids);
    grids->setHintToolTip(tr("One row per grid of the file: whether the volume binds it as a field, and the field name it is "
                             "bound under."));
    grids->setDefaultValue(true);
    page->addKnob(grids);
    _gridsGroup = grids;

    KnobStringPtr gridList = createKnob<KnobString>(tr("Grid List"));
    gridList->setName(kUSDVolumeParamGridList);
    gridList->setHintToolTip(tr("The grids of the file the rows were built from, saved so that loading the project builds them "
                                "without reading the file."));
    gridList->setAnimationEnabled(false);
    gridList->setEvaluateOnChange(false);
    gridList->setSecret(true);
    page->addKnob(gridList);
    _gridList = gridList;

    _timeDomain.create(this, page);
    _originalFrameRange = getKnobByNameAndType<KnobInt>(kReaderParamNameOriginalFrameRange);

    _transform.create(this, page);

    KnobDoublePtr pivot = createKnob<KnobDouble>(tr("Pivot"), 3);
    pivot->setName(kUSDVolumeParamPivot);
    pivot->setHintToolTip(tr("The point the rotation and scale are about, in the prim's local space."));
    for (int d = 0; d < 3; ++d) {
        pivot->setDefaultValue(0., d);
        pivot->setDisplayMinimum(-10., d);
        pivot->setDisplayMaximum(10., d);
    }
    page->addKnob(pivot);
    _pivot = pivot;
} // USDVolume::initializeKnobs

std::string
USDVolume::currentPattern() const
{
    return GeoFile::normalizeFrameTokens(SceneNodeAuthoring::getAnchoredFilePath(_file.lock()));
}

std::set<int>
USDVolume::getFramesOnDisk(const std::string& pattern) const
{
    std::set<int> frames;
    if (pattern.empty() || !GeoFile::isFrameSequencePattern(pattern)) {
        return frames;
    }
    const std::shared_ptr<const std::vector<SequenceFile>> files = FileStampRegistry::instance().sequenceFiles(pattern);
    if (files) {
        for (const SequenceFile& file : *files) {
            if (file.identity.exists) {
                frames.insert(file.frame);
            }
        }
    }

    return frames;
}

ReadTimeDomain::Result
USDVolume::resolveFrame(const std::string& pattern,
                        double frame,
                        const std::set<int>& framesOnDisk,
                        std::string* path) const
{
    path->clear();
    USDVolume* self = const_cast<USDVolume*>(this);
    const ReadTimeDomain::Settings settings = _timeDomain.settingsAt(frame);
    if (!GeoFile::isFrameSequencePattern(pattern)) {
        ReadTimeDomain::Result result = ReadTimeDomain::resolveStill(frame, settings);
        if (result.kind == ReadTimeDomain::Result::eFile) {
            *path = pattern;
        }

        return result;
    }
    ReadTimeDomain::Result result = ReadTimeDomain::resolve(frame, settings, framesOnDisk);
    if (result.kind == ReadTimeDomain::Result::eFile) {
        *path = GeoFile::resolvePath(self, pattern, result.frame, ViewIdx(0));
    } else if (result.kind == ReadTimeDomain::Result::eError) {
        const ReadTimeDomain::RangeTime mapped = ReadTimeDomain::mapIntoRange(frame - ReadTimeDomain::effectiveTimeOffset(settings),
                                                                              settings.firstFrame, settings.lastFrame, settings.before, settings.after);
        if (mapped.kind == ReadTimeDomain::RangeTime::eWithin) {
            const std::string missing = GeoFile::resolvePath(self, pattern, (int)std::floor(mapped.time + 0.5), ViewIdx(0));
            result.message = (settings.onMissingFrame == ReadTimeDomain::eMissingError)
                ? tr("Volume file '%1' does not exist").arg(QString::fromStdString(missing)).toStdString()
                : tr("Volume file '%1' does not exist, and no frame of the sequence near it does either").arg(QString::fromStdString(missing)).toStdString();
        }
    }

    return result;
} // USDVolume::resolveFrame

bool
USDVolume::readGridsCached(const std::string& path,
                           std::vector<VolumeFields::Grid>* grids,
                           std::string* error) const
{
    const FileIdentity identity = FileStampRegistry::instance().identity(path);
    {
        std::lock_guard<std::mutex> l(_cacheLock);
        const std::map<std::string, CachedGrids>::const_iterator found = _gridCache.find(path);
        if ((found != _gridCache.end()) && (found->second.identity == identity)) {
            *grids = found->second.grids;
            *error = found->second.error;

            return found->second.ok;
        }
    }
    CachedGrids cached;
    cached.identity = identity;
    cached.ok = VolumeFields::readGrids(path, &cached.grids, &cached.error);
    *grids = cached.grids;
    *error = cached.error;
    {
        std::lock_guard<std::mutex> l(_cacheLock);
        _gridCache[path] = cached;
    }

    return cached.ok;
}

USDVolume::FileListing
USDVolume::listFiles(const std::string& pattern,
                     const std::vector<std::string>& viewNames,
                     bool listGrids)
{
    FileListing listing;
    listing.listedGrids = listGrids;
    if (pattern.empty()) {
        return listing;
    }
    // Read's rule: a single file, or a sequence with no frame on disk, is frame 1.
    listing.hasRange = true;
    std::vector<std::string> paths;
    if (GeoFile::isFrameSequencePattern(pattern)) {
        std::set<int> frames;
        const std::shared_ptr<const std::vector<SequenceFile>> files = FileStampRegistry::instance().sequenceFiles(pattern);
        if (files) {
            for (const SequenceFile& file : *files) {
                if (file.identity.exists) {
                    frames.insert(file.frame);
                }
            }
        }
        for (int frame : frames) {
            listing.files.insert(SequenceParsing::generateFileNameFromPattern(pattern, viewNames, frame, 0));
        }
        if (frames.empty()) {
            listing.ok = false;
            listing.error = tr("No file of the sequence '%1' exists").arg(QString::fromStdString(pattern)).toStdString();
        } else {
            listing.firstFrame = *frames.begin();
            listing.lastFrame = *frames.rbegin();
            paths.push_back(SequenceParsing::generateFileNameFromPattern(pattern, viewNames, listing.firstFrame, 0));
            if (listing.lastFrame != listing.firstFrame) {
                paths.push_back(SequenceParsing::generateFileNameFromPattern(pattern, viewNames, listing.lastFrame, 0));
            }
        }
    } else {
        listing.files.insert(pattern);
        paths.push_back(pattern);
    }
    if (!listGrids) {
        return listing;
    }

    std::set<std::pair<std::string, int>> listed;
    for (const std::string& path : paths) {
        CachedGrids read;
        read.identity = FileStampRegistry::instance().identity(path);
        read.ok = VolumeFields::readGrids(path, &read.grids, &read.error);
        listing.reads[path] = read;
        if (!read.ok) {
            if (listing.ok) {
                listing.ok = false;
                listing.error = read.error.empty() ? tr("Could not read the grids of '%1'").arg(QString::fromStdString(path)).toStdString() : read.error;
            }
            continue;
        }
        for (const GridEntry& entry : entriesOf(read.grids)) {
            if (listed.insert(std::make_pair(entry.grid.name, entry.occurrence)).second) {
                listing.grids.push_back(entry);
            }
        }
    }

    return listing;
} // USDVolume::listFiles

bool
USDVolume::isListingFiles() const
{
    return _listingGeneration.load() != _appliedListing.load();
}

void
USDVolume::startListing(bool relistGrids)
{
    if (relistGrids) {
        _relistPending.store(true);
    }
    const bool listGrids = _relistPending.load();
    const int generation = ++_listingGeneration;
    const std::string pattern = currentPattern();
    std::vector<std::string> viewNames;
    if (getApp() && getApp()->getProject()) {
        viewNames = getApp()->getProject()->getProjectViewNames();
    }
    NodeWPtr weakNode = getNode();

    // Listing a sequence's directory and opening its files can stall on a network mount.
    QtConcurrent::run([weakNode, generation, pattern, viewNames, listGrids]() {
        const FileListing listing = listFiles(pattern, viewNames, listGrids);
        if (!qApp) {
            return;
        }
        QMetaObject::invokeMethod(qApp, [weakNode, generation, listing]() {
            NodePtr node = weakNode.lock();
            USDVolume* effect = node ? dynamic_cast<USDVolume*>( node->getEffectInstance().get() ) : NULL;
            if (effect) {
                effect->applyListing(generation, listing);
            } }, Qt::QueuedConnection);
    });
} // USDVolume::startListing

void
USDVolume::applyListing(int generation,
                        const FileListing& listing)
{
    if (generation != _listingGeneration.load()) {
        return;
    }
    {
        std::lock_guard<std::mutex> l(_cacheLock);
        for (std::map<std::string, CachedGrids>::iterator it = _gridCache.begin(); it != _gridCache.end();) {
            if (listing.files.count(it->first)) {
                ++it;
            } else {
                it = _gridCache.erase(it);
            }
        }
        for (const std::pair<const std::string, CachedGrids>& read : listing.reads) {
            _gridCache[read.first] = read.second;
        }
    }

    const KnobIntPtr range = _originalFrameRange.lock();
    if (range && listing.hasRange && ((range->getValue(0) != listing.firstFrame) || (range->getValue(1) != listing.lastFrame))) {
        range->setValues(listing.firstFrame, listing.lastFrame, ViewSpec::all(), eValueChangedReasonNatronInternalEdited);
    }

    if (listing.listedGrids) {
        _relistPending.store(false);
        // A failed read keeps the rows, so a file that is briefly missing loses no settings.
        std::string previousError;
        {
            std::lock_guard<std::mutex> l(_rowsLock);
            previousError = _listingError;
            _listingError = listing.ok ? std::string() : listing.error;
        }
        if (!listing.ok) {
            setPersistentMessage(eMessageTypeError, listing.error);
        } else {
            if (!previousError.empty()) {
                clearPersistentMessage(false);
            }
            showGrids(listing.grids);
        }
    }
    _appliedListing.store(generation);
} // USDVolume::applyListing

std::vector<USDVolume::Row>
USDVolume::getRows() const
{
    std::lock_guard<std::mutex> l(_rowsLock);

    return _rows;
}

void
USDVolume::getRowValues(std::vector<GridEntry>* all,
                        std::vector<std::pair<GridEntry, std::string>>* enabled) const
{
    for (const Row& row : getRows()) {
        if (!row.entry.present) {
            continue;
        }
        all->push_back(row.entry);
        const KnobBoolPtr toggle = row.enabled.lock();
        const KnobStringPtr fieldName = row.fieldName.lock();
        if (toggle && fieldName && toggle->getValue()) {
            enabled->push_back(std::make_pair(row.entry, fieldName->getValue()));
        }
    }
}

void
USDVolume::showGrids(const std::vector<GridEntry>& grids)
{
    std::vector<GridEntry> entries;
    for (const Row& row : getRows()) {
        entries.push_back(row.entry);
        entries.back().present = false;
    }
    // Appended, never inserted, so that the row names of the existing rows stay the same.
    for (const GridEntry& grid : grids) {
        bool found = false;
        for (GridEntry& entry : entries) {
            if ((entry.grid.name == grid.grid.name) && (entry.occurrence == grid.occurrence)) {
                entry.grid = grid.grid;
                entry.present = true;
                found = true;
                break;
            }
        }
        if (!found) {
            entries.push_back(grid);
            entries.back().present = true;
        }
    }
    applyGridList(entries);
}

void
USDVolume::applyGridList(const std::vector<GridEntry>& grids)
{
    const std::vector<std::string> names = getRowNames(grids);
    std::vector<Row> previous;
    {
        std::lock_guard<std::mutex> l(_rowsLock);
        previous = _rows;
    }

    std::vector<Row> rows(grids.size());
    std::vector<bool> kept(previous.size(), false);
    std::vector<bool> reused(grids.size(), false);
    bool changed = false;
    for (std::size_t i = 0; i < grids.size(); ++i) {
        for (std::size_t j = 0; j < previous.size(); ++j) {
            const Row& old = previous[j];
            if (kept[j] || (old.name != names[i]) || (old.entry.grid.name != grids[i].grid.name) || (old.entry.occurrence != grids[i].occurrence)
                || !old.enabled.lock() || !old.fieldName.lock()) {
                continue;
            }
            rows[i] = old;
            rows[i].entry = grids[i];
            changed = changed || (old.entry.present != grids[i].present);
            kept[j] = true;
            reused[i] = true;
            break;
        }
    }

    bool rebuilt = false;
    for (std::size_t j = 0; j < previous.size(); ++j) {
        if (kept[j]) {
            continue;
        }
        rebuilt = true;
        const KnobBoolPtr enabled = previous[j].enabled.lock();
        const KnobStringPtr fieldName = previous[j].fieldName.lock();
        if (enabled) {
            deleteKnob(enabled.get(), false);
        }
        if (fieldName) {
            deleteKnob(fieldName.get(), false);
        }
    }

    const KnobGroupPtr group = _gridsGroup.lock();
    for (std::size_t i = 0; i < grids.size(); ++i) {
        if (reused[i] || !group) {
            continue;
        }
        rebuilt = true;
        const GridEntry& entry = grids[i];
        const QString gridName = QString::fromStdString(entry.grid.name);
        const std::string toggleName = names[i] + kUSDVolumeGridToggleSuffix;
        const std::string fieldNameName = names[i] + kUSDVolumeGridFieldNameSuffix;

        KnobBoolPtr enabled = AppManager::createKnob<KnobBool>(this, RenderSettingsKnobs::labelFromScriptName(toggleName, std::string()));
        enabled->setName(toggleName);
        enabled->setHintToolTip(tr("Whether the volume binds the grid \"%1\" of the file as a field.").arg(gridName).toStdString());
        enabled->setDefaultValue(true);
        enabled->setAnimationEnabled(false);
        enabled->setAddNewLine(false);
        group->addKnob(enabled);

        KnobStringPtr fieldName = AppManager::createKnob<KnobString>(this, RenderSettingsKnobs::labelFromScriptName(fieldNameName, std::string()));
        fieldName->setName(fieldNameName);
        fieldName->setHintToolTip(tr("The name the volume binds the grid \"%1\" under, as its field:<name> relationship and the name of "
                                     "the field prim: renderers look fields up by it, a density field as density for instance. A name "
                                     "that is no USD identifier is made one. Empty, the grid's name.")
                                      .arg(gridName)
                                      .toStdString());
        fieldName->setDefaultValue(getDefaultFieldName(entry));
        fieldName->setAnimationEnabled(false);
        group->addKnob(fieldName);

        rows[i].entry = entry;
        rows[i].name = names[i];
        rows[i].enabled = enabled;
        rows[i].fieldName = fieldName;
    }
    for (const Row& row : rows) {
        const KnobBoolPtr enabled = row.enabled.lock();
        const KnobStringPtr fieldName = row.fieldName.lock();
        if (enabled) {
            enabled->setSecret(!row.entry.present);
        }
        if (fieldName) {
            fieldName->setSecret(!row.entry.present);
        }
    }
    {
        std::lock_guard<std::mutex> l(_rowsLock);
        _rows = rows;
    }

    const KnobStringPtr gridList = _gridList.lock();
    const std::string text = encodeGridList(grids);
    if (gridList && (gridList->getValue() != text)) {
        gridList->setValue(text, ViewSpec::all(), 0, eValueChangedReasonNatronInternalEdited);
    }
    if (!changed && !rebuilt) {
        return;
    }
    NodePtr node = getNode();
    if (node) {
        node->markHashDirty();
    }
    if (!rebuilt) {
        return;
    }

    // Deferred: the knob that triggered the rebuild may be the one whose GUI is being edited.
    if (qApp && !_guiRefreshPending.exchange(true)) {
        NodeWPtr weakNode = node;
        QMetaObject::invokeMethod(qApp, [weakNode]() {
            NodePtr refreshed = weakNode.lock();
            USDVolume* effect = refreshed ? dynamic_cast<USDVolume*>( refreshed->getEffectInstance().get() ) : NULL;
            if (!effect) {
                return;
            }
            effect->_guiRefreshPending.store(false);
            effect->recreateKnobs(true); }, Qt::QueuedConnection);
    }
} // USDVolume::applyGridList

bool
USDVolume::knobChanged(KnobI* k,
                       ValueChangedReasonEnum reason,
                       ViewSpec /*view*/,
                       double /*time*/,
                       bool /*originatedFromMainThread*/)
{
    const KnobFilePtr file = _file.lock();
    if (file && (k == file.get())) {
        if (reason == eValueChangedReasonTimeChanged) {
            return false;
        }
        // A project being loaded has its rows saved with it, and onKnobsLoaded() lists the range.
        NodePtr node = getNode();
        if (!node || !node->isRestoringKnobs()) {
            startListing(true);
        }

        return true;
    }
    if (_timeDomain.knobChanged(k, reason)) {
        return true;
    }
    const KnobButtonPtr reload = _reload.lock();
    if (!reload || (k != reload.get())) {
        return false;
    }
    // The file knob stamps the path as written, which differs from the anchored pattern for a relative one.
    const std::string pattern = currentPattern();
    if (!pattern.empty()) {
        FileStampRegistry::instance().invalidate(pattern);
    }
    if (file) {
        file->reloadFile();
        if (!pattern.empty() && (pattern != file->getResolvedPath())) {
            KnobFile::reloadNodesReadingFiles(std::vector<std::string>(1, pattern), this);
        }
    }
    NodePtr node = getNode();
    if (node) {
        node->markHashDirty();
    }
    startListing(true);

    return true;
} // USDVolume::knobChanged

// Builds the saved rows before the saved values load, so loading neither reads the file nor
// drops the values of rows the file no longer has.
void
USDVolume::onKnobsAboutToBeLoaded(const Serialization::NodeSerializationPtr& serialization)
{
    const KnobStringPtr gridList = _gridList.lock();
    if (!serialization || !gridList) {
        return;
    }
    std::string text;
    for (const Serialization::KnobSerialization& saved : serialization->knobs) {
        if (saved.name != kUSDVolumeParamGridList) {
            continue;
        }
        const Serialization::KnobSerialization knob = completeKnobSerializationForKnob(*gridList, saved);
        if (!knob.dimensions.empty() && knob.dimensions[0].value) {
            if (const std::string* value = std::get_if<std::string>(&*knob.dimensions[0].value)) {
                text = *value;
            }
        }
        break;
    }
    applyGridList(decodeGridList(text));
}

void
USDVolume::onKnobsLoaded()
{
    _timeDomain.refreshKnobState();
    const KnobStringPtr gridList = _gridList.lock();
    if (gridList) {
        applyGridList(decodeGridList(gridList->getValue()));
    }
    startListing(false);
}

void
USDVolume::onEffectCreated(bool /*mayCreateFileDialog*/,
                           const CreateNodeArgs& /*args*/)
{
    _timeDomain.refreshKnobState();
}

void
USDVolume::onFilesReloaded()
{
    startListing(true);
}

void
USDVolume::appendNodeContentHash(ContentHasher& h) const
{
    h.appendU64(GeoFile::patternStamp(currentPattern()));
    for (const Row& row : getRows()) {
        if (row.entry.present) {
            h.appendString(row.name);
        }
    }
}

bool
USDVolume::refreshFileDependencies(const std::vector<std::string>& paths)
{
    if (!GeoFile::invalidatePatternIfCovered(currentPattern(), paths)) {
        return false;
    }
    purgeCaches();
    clearActionsCache();
    clearPersistentMessage(false);
    // A sequence grown on disk may add grids on its new last frame.
    startListing(true);

    return true;
}

void
USDVolume::getFrameRange(double* first,
                         double* last)
{
    if (currentPattern().empty()) {
        *first = std::numeric_limits<int>::min();
        *last = std::numeric_limits<int>::max();

        return;
    }
    const ReadTimeDomain::FrameRange range = ReadTimeDomain::outputRange(_timeDomain.settingsAt(0.));
    *first = range.min;
    *last = range.max;
}

namespace {
// The enabled rows as fields, each under a relationship name of its own.
std::vector<FieldBinding>
getFieldBindings(const std::vector<USDVolume::GridEntry>& all,
                 const std::vector<std::pair<USDVolume::GridEntry, std::string>>& enabled,
                 std::vector<std::string>* warnings)
{
    std::map<std::string, int> nameCounts;
    for (const USDVolume::GridEntry& entry : all) {
        ++nameCounts[entry.grid.name];
    }
    std::vector<FieldBinding> bindings;
    std::set<std::string> taken;
    for (const std::pair<USDVolume::GridEntry, std::string>& row : enabled) {
        const std::string fieldName = row.second.empty() ? row.first.grid.name : row.second;
        const std::string base = PXR_NS::TfMakeValidIdentifier(fieldName);
        std::string relationship = base;
        for (int n = 2; taken.count(relationship); ++n) {
            relationship = base + "_" + std::to_string(n);
        }
        if (relationship != base) {
            warnings->push_back(QCoreApplication::translate("USDVolume", "Another grid is bound as field:%1, so the grid \"%2\" is bound as field:%3.")
                                    .arg(QString::fromStdString(base), QString::fromStdString(row.first.grid.name), QString::fromStdString(relationship))
                                    .toStdString());
        }
        taken.insert(relationship);
        FieldBinding binding;
        binding.entry = row.first;
        binding.relationship = relationship;
        binding.indexed = nameCounts[row.first.grid.name] > 1;
        bindings.push_back(binding);
    }

    return bindings;
}

template <typename T>
bool
allEqual(const std::vector<T>& values)
{
    for (std::size_t i = 1; i < values.size(); ++i) {
        if (!(values[i] == values[0])) {
            return false;
        }
    }

    return true;
}
} // anonymous namespace

bool
USDVolume::authorLayer(const SceneLayerEdit& edit,
                       std::vector<std::string>* warnings,
                       std::string* errorMessage) const
{
    PXR_NS::SdfPath path;
    if (!SceneNodeAuthoring::getPrimPath(_primPath.lock(), &path, errorMessage)) {
        return false;
    }
    PXR_NS::UsdStageRefPtr stage = SceneNodeAuthoring::openLayerStage(edit, errorMessage);
    if (!stage) {
        return false;
    }
    const KnobDoublePtr pivot = _pivot.lock();
    if (!pivot) {
        *errorMessage = tr("The node is being destroyed").toStdString();

        return false;
    }
    const QString pathString = QString::fromStdString(path.GetString());
    PXR_NS::UsdVolVolume volume = PXR_NS::UsdVolVolume::Define(stage, path);
    if (!volume) {
        *errorMessage = tr("USD could not define a volume at %1.").arg(pathString).toStdString();

        return false;
    }

    std::vector<GridEntry> all;
    std::vector<std::pair<GridEntry, std::string>> enabled;
    getRowValues(&all, &enabled);
    const std::vector<FieldBinding> bindings = getFieldBindings(all, enabled, warnings);

    const std::string pattern = currentPattern();
    const std::set<int> framesOnDisk = getFramesOnDisk(pattern);
    const std::vector<double> frames = SceneNodeAuthoring::getSampleFrames(edit);
    std::vector<FrameSample> samples(frames.size());
    for (std::size_t f = 0; f < frames.size(); ++f) {
        FrameSample& sample = samples[f];
        if (pattern.empty()) {
            continue;
        }
        std::string file;
        const ReadTimeDomain::Result result = resolveFrame(pattern, frames[f], framesOnDisk, &file);
        if (result.kind != ReadTimeDomain::Result::eFile) {
            continue;
        }
        sample.visible = true;
        sample.path = file;
        std::vector<VolumeFields::Grid> grids;
        std::string error;
        if (!readGridsCached(file, &grids, &error)) {
            continue;
        }
        const std::vector<GridEntry> entries = entriesOf(grids);
        PXR_NS::GfRange3d bounds;
        for (const FieldBinding& binding : bindings) {
            for (const GridEntry& entry : entries) {
                if ((entry.grid.name != binding.entry.grid.name) || (entry.occurrence != binding.entry.occurrence) || !entry.grid.hasBounds) {
                    continue;
                }
                bounds.UnionWith(PXR_NS::GfRange3d(PXR_NS::GfVec3d(entry.grid.boundsMin[0], entry.grid.boundsMin[1], entry.grid.boundsMin[2]),
                                                   PXR_NS::GfVec3d(entry.grid.boundsMax[0], entry.grid.boundsMax[1], entry.grid.boundsMax[2])));
            }
        }
        if (!bounds.IsEmpty()) {
            sample.hasExtent = true;
            sample.extentMin = PXR_NS::GfVec3f(bounds.GetMin());
            sample.extentMax = PXR_NS::GfVec3f(bounds.GetMax());
        }
    }

    std::vector<std::string> paths;
    std::vector<PXR_NS::VtVec3fArray> extents;
    std::vector<bool> visibilities;
    std::vector<double> pathFrames;
    std::vector<double> extentFrames;
    for (std::size_t f = 0; f < frames.size(); ++f) {
        visibilities.push_back(samples[f].visible);
        if (samples[f].visible) {
            paths.push_back(samples[f].path);
            pathFrames.push_back(frames[f]);
        }
        if (samples[f].hasExtent) {
            PXR_NS::VtVec3fArray extent(2);
            extent[0] = samples[f].extentMin;
            extent[1] = samples[f].extentMax;
            extents.push_back(extent);
            extentFrames.push_back(frames[f]);
        }
    }

    bool authored = true;
    const auto authorSamples = [&edit](const PXR_NS::UsdAttribute& attr, const std::vector<double>& at, const auto& values, const auto& toValue) {
        if (values.empty()) {
            return true;
        }
        if (allEqual(values)) {
            return attr.Set(toValue(values[0]));
        }
        for (std::size_t i = 0; i < values.size(); ++i) {
            if (!attr.Set(toValue(values[i]), SceneNodeAuthoring::frameToTimeCode(edit, at[i]))) {
                return false;
            }
        }

        return true;
    };

    for (const FieldBinding& binding : bindings) {
        const PXR_NS::SdfPath assetPath = path.AppendChild(PXR_NS::TfToken(binding.relationship));
        PXR_NS::UsdVolOpenVDBAsset asset = PXR_NS::UsdVolOpenVDBAsset::Define(stage, assetPath);
        if (!asset) {
            authored = false;
            break;
        }
        const VolumeFields::Grid& grid = binding.entry.grid;
        authored = asset.CreateFieldNameAttr().Set(PXR_NS::TfToken(grid.name));
        if (authored && binding.indexed) {
            authored = asset.CreateFieldIndexAttr().Set(binding.entry.occurrence);
        }
        const std::string dataType = getFieldDataType(grid.valueType);
        if (authored && !dataType.empty()) {
            authored = asset.CreateFieldDataTypeAttr().Set(PXR_NS::TfToken(dataType));
        }
        const std::string roleHint = getVectorDataRoleHint(grid.vectorType);
        if (authored && !roleHint.empty()) {
            authored = asset.CreateVectorDataRoleHintAttr().Set(PXR_NS::TfToken(roleHint));
        }
        const std::string fieldClass = getFieldClass(grid.gridClass);
        if (authored && !fieldClass.empty()) {
            authored = asset.CreateFieldClassAttr().Set(PXR_NS::TfToken(fieldClass));
        }
        authored = authored && authorSamples(asset.CreateFilePathAttr(), pathFrames, paths, [](const std::string& value) {
                       return PXR_NS::SdfAssetPath(value);
                   });
        authored = authored && volume.CreateFieldRelationship(PXR_NS::TfToken(binding.relationship), assetPath);
        if (!authored) {
            break;
        }
    }

    authored = authored && authorSamples(volume.CreateExtentAttr(), extentFrames, extents, [](const PXR_NS::VtVec3fArray& value) {
                   return value;
               });
    // Black frames make the volume invisible; one never black authors no visibility.
    const bool alwaysVisible = std::find(visibilities.begin(), visibilities.end(), false) == visibilities.end();
    if (authored && !pattern.empty() && !alwaysVisible) {
        authored = authorSamples(volume.CreateVisibilityAttr(), frames, visibilities, [](bool visible) {
            return visible ? PXR_NS::UsdGeomTokens->inherited : PXR_NS::UsdGeomTokens->invisible;
        });
    }
    if (!authored) {
        *errorMessage = tr("USD could not author the volume at %1.").arg(pathString).toStdString();

        return false;
    }

    const PXR_NS::UsdGeomXformOp op = volume.AddTransformOp();
    const bool animated = SceneNodeAuthoring::isTransformAnimated(_transform, pivot);
    const auto transformAt = [this, &pivot](double frame) {
        return SceneNodeAuthoring::getTransformMatrixAt(_transform, pivot, frame);
    };
    if (!op || !SceneNodeAuthoring::authorValue(op.GetAttr(), edit, animated, transformAt)) {
        *errorMessage = tr("USD could not author the transform of %1.").arg(pathString).toStdString();

        return false;
    }

    return true;
} // USDVolume::authorLayer

StatusEnum
USDVolume::renderScene(const SceneRenderActionArgs& args,
                       ScenePayload* outputScene,
                       std::string* errorMessage)
{
    const auto fail = [this, errorMessage](const std::string& message) {
        *errorMessage = message;
        setPersistentMessage(eMessageTypeError, message);

        return eStatusFailed;
    };

    std::vector<std::string> warnings;
    const std::string pattern = currentPattern();
    std::vector<GridEntry> frameGrids;
    bool hasFrameGrids = false;
    std::string frameFile;
    if (!pattern.empty()) {
        const ReadTimeDomain::Result result = resolveFrame(pattern, args.time, getFramesOnDisk(pattern), &frameFile);
        if (result.kind == ReadTimeDomain::Result::eError) {
            return fail(result.message);
        }
        if (result.kind == ReadTimeDomain::Result::eFile) {
            std::vector<VolumeFields::Grid> grids;
            std::string error;
            if (!readGridsCached(frameFile, &grids, &error)) {
                return fail(error);
            }
            frameGrids = entriesOf(grids);
            hasFrameGrids = true;
        }
    }

    SceneLayerReads reads;
    reads.upstream = SceneLayerMemo::Key::eUpstreamReadNothing;
    if (!emitSceneLayer(ScenePayload(), reads, [this, &warnings](const SceneLayerEdit& edit, std::string* error) { return authorLayer(edit, &warnings, error); }, outputScene, errorMessage)) {
        return fail(*errorMessage);
    }

    // The layer may be memoized, so the warnings are worked out again rather than taken from authoring.
    warnings.clear();
    {
        std::vector<GridEntry> all;
        std::vector<std::pair<GridEntry, std::string>> enabled;
        getRowValues(&all, &enabled);
        (void)getFieldBindings(all, enabled, &warnings);
        // A grid missing at one frame of a sequence leaves its field bound to that frame's file, as a
        // warning rather than a node error; the renderer warns about the field as well.
        for (const std::pair<GridEntry, std::string>& row : enabled) {
            if (!hasFrameGrids) {
                break;
            }
            bool found = false;
            for (const GridEntry& entry : frameGrids) {
                if ((entry.grid.name == row.first.grid.name) && (entry.occurrence == row.first.occurrence)) {
                    found = true;
                    break;
                }
            }
            if (!found) {
                warnings.push_back(tr("The file '%1' has no grid \"%2\", so the field bound to it is missing at this frame.")
                                       .arg(QString::fromStdString(frameFile), QString::fromStdString(row.first.grid.name))
                                       .toStdString());
            }
        }
    }
    std::string listingError;
    {
        std::lock_guard<std::mutex> l(_rowsLock);
        listingError = _listingError;
    }
    std::string text = listingError;
    for (const std::string& warning : warnings) {
        text += (text.empty() ? std::string() : std::string("\n")) + warning;
    }
    if (!listingError.empty()) {
        setPersistentMessage(eMessageTypeError, text);
    } else if (!warnings.empty()) {
        setPersistentMessage(eMessageTypeWarning, text);
    } else {
        clearPersistentMessage(false);
    }

    return eStatusOK;
} // USDVolume::renderScene

NATRON_NAMESPACE_EXIT
