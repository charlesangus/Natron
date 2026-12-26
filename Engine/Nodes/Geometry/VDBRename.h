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

#ifndef Engine_Nodes_Geometry_VDBRename_h
#define Engine_Nodes_Geometry_VDBRename_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <string>

#include "Engine/EngineFwd.h"
#include "Engine/GeoDetail.h"
#include "Engine/Nodes/Geometry/VDBSdfOps.h"
#include "Engine/Nodes/NativeEffectBase.h"

#define PLUGINID_NATRON_VDBRENAME "VDBRename"

#define kVDBRenameParamGroup "group"
#define kVDBRenameParamNewName "newName"

NATRON_NAMESPACE_ENTER

inline constexpr InputSpec kVDBRenameInputs[] = {
    InputSpec { .label = "Source", .kind = eDataKindGeometry, .role = InputRole::Source },
};

struct VDBRenameParams {
    std::string group = "*";
    std::string newName;
};

class VDBRename
    : public NativeEffectBase {
public:
    static constexpr NodeSpec kNodeSpec = {
        .id = PLUGINID_NATRON_VDBRENAME,
        .label = "VDBRename",
        .description = "Rename VDB primitives. The name is what a VDB is called downstream: a VDBWrite file "
                       "stores it, and it becomes the name of the field the VDB is on a USD volume.",
        .grouping = PLUGIN_GROUP_VDB,
        .majorVersion = 1,
        .minorVersion = 0,
        .icon = NATRON_IMAGES_PATH "NativeNodes/VDBRename.png",
        .isWriter = false,
        .outputKind = eDataKindGeometry,
        .inputs = kVDBRenameInputs,
    };

    static EffectInstance* BuildEffect(NodePtr node)
    {
        return new VDBRename(node);
    }

    explicit VDBRename(NodePtr node);

    virtual ~VDBRename();

    /**
     * @brief Names every VDB primitive of @p builder that params.group selects params.newName.
     * An empty name leaves the names as they are, with a warning in @p notes, which may be null.
     **/
    static bool apply(GeoDetailBuilder& builder,
                      const VDBRenameParams& params,
                      VDBNotes* notes,
                      std::string* error);

private:
    virtual const NodeSpec* nodeSpec() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual StatusEnum renderGeometry(const GeoRenderActionArgs& args,
                                      GeoDetailConstPtr* outputDetail,
                                      std::string* errorMessage) OVERRIDE FINAL WARN_UNUSED_RETURN;

    VDBRenameParams readParams(double time,
                               ViewSpec view) const;

    KnobStringWPtr _group;
    KnobStringWPtr _newName;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Geometry_VDBRename_h
