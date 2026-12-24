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

#include "VDBRead.h"

#include <exception>
#include <memory>
#include <string>
#include <vector>

#include "Engine/Geo/GeoOpenVDB.h"

#include "Engine/ContentHasher.h"
#include "Engine/Geo/GeoVDB.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/NodeMetadata.h"
#include "Engine/Nodes/Geometry/GeoFile.h"

NATRON_NAMESPACE_ENTER

bool
VDBRead::readFile(const std::string& path,
                  std::string_view grids,
                  GeoDetailBuilder& builder,
                  std::string* error,
                  const GeoVDBAbortFunc& aborted)
{
    if (path.empty()) {
        return true;
    }
    std::vector<GeoVDBGridBaseConstPtr> read;
    if (!geoReadVDBFile(path, grids, &read, error, aborted)) {
        return false;
    }
    for (const GeoVDBGridBaseConstPtr& grid : read) {
        // An exported layer may reference a served volume's cache file, which holds MoonRay's
        // helper grid beside the volume's own.
        if (grid->getName() != kGeoVDBOnesGridName) {
            geoAppendVDB(builder, grid, grid->getName());
        }
    }

    return true;
}

VDBRead::VDBRead(NodePtr node)
    : NativeEffectBase(node)
{
}

VDBRead::~VDBRead()
{
}

const NodeSpec*
VDBRead::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
VDBRead::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    KnobFilePtr file = createKnob<KnobFile>(tr("File").toStdString());
    file->setName(kVDBReadParamFile);
    file->setHintToolTip(tr("The OpenVDB file to read. For a sequence, write the frame number as #### (one # per "
                            "digit), %04d, $F (unpadded) or $F4 (padded to 4 digits). A file that exists but cannot "
                            "be read is an error; an empty name gives empty geometry.")
                             .toStdString());
    file->setFileExtensions({ "vdb" });
    file->setOpensSequences();
    file->setAnimationEnabled(false);
    page->addKnob(file);
    _file = file;

    KnobButtonPtr reload = file->createReloadButton(kVDBReadParamReload,
                                                    tr("Reads the files again, so volumes changed on disk are what the node outputs."));
    page->addKnob(reload);
    _reload = reload;

    _timeDomain.create(this, page);
    _originalFrameRange = getKnobByNameAndType<KnobInt>(kReaderParamNameOriginalFrameRange);

    KnobStringPtr grids = createKnob<KnobString>(tr("Grids").toStdString());
    grids->setName(kVDBReadParamGrids);
    grids->setHintToolTip(tr("The grids to read, by name: space-separated globs, ^ in front of one to leave "
                             "out what it matches. * reads every grid.")
                              .toStdString());
    grids->setDefaultValue("*");
    grids->setAnimationEnabled(false);
    page->addKnob(grids);
    _grids = grids;
}

std::string
VDBRead::currentPattern() const
{
    const KnobFilePtr file = _file.lock();

    // getValue() is not const; it only reads the stored value.
    return file ? GeoFile::expandPattern(const_cast<VDBRead*>(this), file->getValue()) : std::string();
}

std::string
VDBRead::patternAt(double time,
                   ViewIdx view) const
{
    const KnobFilePtr file = _file.lock();

    // getValue() is not const; it only reads the stored value.
    return file ? GeoFile::expandPatternFor(const_cast<VDBRead*>(this), file.get(), file->getValue(), time, view) : std::string();
}

void
VDBRead::refreshOriginalFrameRange()
{
    GeoFile::refreshOriginalFrameRange(_originalFrameRange.lock(), currentPattern());
}

void
VDBRead::onEffectCreated(bool /*mayCreateFileDialog*/,
                         const CreateNodeArgs& /*args*/)
{
    _timeDomain.refreshKnobState();
}

void
VDBRead::onKnobsLoaded()
{
    _timeDomain.refreshKnobState();
    refreshOriginalFrameRange();
}

void
VDBRead::onFilesReloaded()
{
    refreshOriginalFrameRange();
}

void
VDBRead::getFrameRange(double* first,
                       double* last)
{
    GeoFile::frameRange(currentPattern(), _timeDomain.settingsAt(0.), first, last);
}

bool
VDBRead::knobChanged(KnobI* k,
                     ValueChangedReasonEnum reason,
                     ViewSpec /*view*/,
                     double /*time*/,
                     bool /*originatedFromMainThread*/)
{
    const KnobFilePtr fileKnob = _file.lock();
    if (fileKnob && (k == fileKnob.get())) {
        if (reason != eValueChangedReasonTimeChanged) {
            refreshOriginalFrameRange();
        }

        return false;
    }
    if (_timeDomain.knobChanged(k, reason)) {
        return true;
    }
    const KnobButtonPtr reload = _reload.lock();
    if (!reload || (k != reload.get())) {
        return false;
    }
    GeoFile::reloadPattern(this, fileKnob, currentPattern());
    refreshOriginalFrameRange();

    return true;
}

void
VDBRead::appendNodeContentHash(ContentHasher& h) const
{
    h.appendU64(GeoFile::patternStamp(currentPattern()));
}

bool
VDBRead::refreshFileDependencies(const std::vector<std::string>& paths)
{
    if (!GeoFile::invalidatePatternIfCovered(currentPattern(), paths)) {
        return false;
    }
    purgeCaches();
    clearActionsCache();
    clearPersistentMessage(false);
    refreshOriginalFrameRange();

    return true;
}

StatusEnum
VDBRead::getPreferredMetadataAt(double time,
                                ViewIdx view,
                                NodeMetadata& metadata)
{
    metadata.setIsFrameVarying(GeoFile::isFrameVarying(patternAt(time, view), _timeDomain.settingsAt(time)));

    return eStatusOK;
}

StatusEnum
VDBRead::renderGeometry(const GeoRenderActionArgs& args,
                        GeoDetailConstPtr* outputDetail,
                        std::string* errorMessage)
{
    std::string grids = "*";
    if (const KnobStringPtr knob = _grids.lock()) {
        grids = knob->getValue();
    }
    const GeoFile::ReadFunc read = [this, &grids](const std::string& path, GeoDetailConstPtr* detail, std::string* error) {
        GeoDetailBuilder builder;
        try {
            if (!readFile(path, grids, builder, error, [this]() { return aborted(); })) {
                if (error && aborted()) {
                    *error = "aborted";
                }

                return false;
            }
        } catch (const std::exception& e) {
            if (error) {
                *error = e.what();
            }

            return false;
        }
        *detail = std::make_shared<const GeoDetail>(builder.finish());

        return true;
    };
    std::string error;
    if (!GeoFile::readFrameAt(this, patternAt(args.time, args.view), _timeDomain.settingsAt(args.time), args.time, args.view, read, outputDetail, &error)) {
        if (errorMessage) {
            *errorMessage = error;
        }

        return eStatusFailed;
    }

    return eStatusOK;
}

NATRON_NAMESPACE_EXIT
