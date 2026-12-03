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

#include "VDBRename.h"

#include <exception>
#include <string>
#include <vector>

#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoNodeKnobUtils.h"

NATRON_NAMESPACE_ENTER

bool
VDBRename::apply(GeoDetailBuilder& builder,
                 const VDBRenameParams& params,
                 VDBNotes* notes,
                 std::string* /*error*/)
{
    VDBNotes scratch;
    if (!notes) {
        notes = &scratch;
    }
    const std::vector<VDBSelected> selected = vdbSelect(builder.detail(), params.group);
    if (params.newName.empty()) {
        notes->warn("New Name is empty, so the VDBs were left with their names.");

        return true;
    }
    if (selected.empty()) {
        notes->warn("Group matches no VDB primitive, so nothing was renamed.");

        return true;
    }
    if (selected.size() > 1) {
        notes->info.push_back("Group matches " + std::to_string(selected.size()) + " VDBs, which now share the name " + params.newName + ".");
    }
    for (const VDBSelected& s : selected) {
        geoSetVDBName(builder, s.primitive, params.newName);
    }

    return true;
}

VDBRename::VDBRename(NodePtr node)
    : NativeEffectBase(node)
{
}

VDBRename::~VDBRename()
{
}

const NodeSpec*
VDBRename::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
VDBRename::initializeKnobs()
{
    const VDBRenameParams defaults;
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    _group = geoAddStringKnob(this, page, tr("Group").toStdString(), kVDBRenameParamGroup,
                              tr("The VDB primitives to rename, by name: space-separated globs, ^ in front of one to "
                                 "leave out what it matches.")
                                  .toStdString(),
                              defaults.group);
    _newName = geoAddStringKnob(this, page, tr("New Name").toStdString(), kVDBRenameParamNewName,
                                tr("The name the VDBs get. Empty leaves their names as they are.").toStdString(),
                                defaults.newName);
}

VDBRenameParams
VDBRename::readParams(double time,
                      ViewSpec view) const
{
    VDBRenameParams p;
    p.group = geoKnobValueAt<std::string>(_group, p.group, time, view);
    p.newName = geoKnobValueAt<std::string>(_newName, p.newName, time, view);

    return p;
}

StatusEnum
VDBRename::renderGeometry(const GeoRenderActionArgs& args,
                          GeoDetailConstPtr* outputDetail,
                          std::string* errorMessage)
{
    const VDBRenameParams params = readParams(args.time, args.view);
    VDBNotes notes;
    const StatusEnum status = renderGeometryFromInput(args, 0, [&](GeoDetailBuilder& detail, std::string* error) {
        try {
            return apply(detail, params, &notes, error) ? eStatusOK : eStatusFailed;
        } catch (const std::exception& e) {
            if (error) {
                *error = e.what();
            }

            return eStatusFailed;
        } }, outputDetail, errorMessage);
    if (status == eStatusOK) {
        const NodePtr node = getNode();
        if (!notes.warnings.empty()) {
            notes.warnings.insert(notes.warnings.end(), notes.info.begin(), notes.info.end());
            setPersistentMessage(eMessageTypeWarning, geoJoinNotes(notes.warnings));
        } else if (!notes.info.empty() && node) {
            node->setQuietInfoMessage(geoJoinNotes(notes.info));
        } else {
            clearPersistentMessage(false);
        }
    }

    return status;
}

NATRON_NAMESPACE_EXIT
