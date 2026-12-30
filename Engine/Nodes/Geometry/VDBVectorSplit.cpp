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

#include "VDBVectorSplit.h"

#include <exception>
#include <string>
#include <type_traits>
#include <vector>

#include "Engine/Geo/GeoOpenVDBTools.h"

#include "Engine/Geo/GeoVDB.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoNodeKnobUtils.h"

NATRON_NAMESPACE_ENTER

namespace {

using VectorGridTypes = openvdb::TypeList<openvdb::Vec3SGrid, openvdb::Vec3DGrid, openvdb::Vec3IGrid>;

constexpr const char* kComponentSuffix[3] = { ".x", ".y", ".z" };

/** Component @p c of every value of @p vector, active or not, in a grid of the same topology. */
template <typename VecGridT>
openvdb::GridBase::Ptr
componentGrid(const VecGridT& vector,
              int c,
              const std::string& name)
{
    using ScalarT = typename VecGridT::ValueType::value_type;
    using ScalarTreeT = typename VecGridT::TreeType::template ValueConverter<ScalarT>::Type;
    using ScalarGridT = openvdb::Grid<ScalarTreeT>;

    typename ScalarTreeT::Ptr tree(new ScalarTreeT(vector.tree(), vector.background()[c], openvdb::TopologyCopy()));
    typename VecGridT::ConstAccessor acc = vector.getConstAccessor();
    for (auto it = tree->beginValueAll(); it; ++it) {
        it.setValue(acc.getValue(it.getCoord())[c]);
    }
    typename ScalarGridT::Ptr grid = ScalarGridT::create(tree);
    for (auto meta = vector.beginMeta(); meta != vector.endMeta(); ++meta) {
        grid->insertMeta(meta->first, *meta->second);
    }
    grid->removeMeta(openvdb::GridBase::META_VECTOR_TYPE);
    grid->setGridClass(openvdb::GRID_UNKNOWN);
    grid->setTransform(vector.transform().copy());
    grid->setName(name);

    return grid;
}

} // anonymous namespace

bool
VDBVectorSplit::apply(GeoDetailBuilder& builder,
                      const VDBVectorSplitParams& params,
                      VDBNotes* notes,
                      std::string* /*error*/)
{
    VDBNotes scratch;
    if (!notes) {
        notes = &scratch;
    }
    std::vector<GeoOffset> replaced;
    for (const VDBSelected& s : vdbSelect(builder.detail(), params.group)) {
        std::vector<openvdb::GridBase::Ptr> components;
        const bool isVector = s.grid->apply<VectorGridTypes>([&](const auto& g) {
            for (int c = 0; c < 3; ++c) {
                components.push_back(componentGrid(g, c, s.name + kComponentSuffix[c]));
            }
        });
        if (!isVector) {
            notes->skipped(params.group, s.name, s.name + " holds " + s.grid->valueType() + " values, not vectors, so it "
                                                                                            "was left as it is.");
            continue;
        }
        const GeoDetail& d = builder.detail();
        const GeoOffset point = d.vertexPoint(d.primitiveVertices(s.primitive).start);
        for (int c = 0; c < 3; ++c) {
            geoAppendVDB(builder, point, components[std::size_t(c)], s.name + kComponentSuffix[c]);
        }
        if (!params.keepVector) {
            replaced.push_back(s.primitive);
        }
    }
    if (!replaced.empty()) {
        builder.deletePrimitives(replaced, false);
    }

    return true;
}

VDBVectorSplit::VDBVectorSplit(NodePtr node)
    : NativeEffectBase(node)
{
}

VDBVectorSplit::~VDBVectorSplit()
{
}

const NodeSpec*
VDBVectorSplit::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
VDBVectorSplit::initializeKnobs()
{
    const VDBVectorSplitParams defaults;
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    _group = geoAddStringKnob(this, page, tr("Group").toStdString(), kVDBVectorSplitParamGroup,
                              tr("The vector VDB primitives to split, by name: space-separated globs, ^ in front of "
                                 "one to leave out what it matches.")
                                  .toStdString(),
                              defaults.group);
    _keepVector = geoAddBoolKnob(this, page, tr("Keep Vector").toStdString(), kVDBVectorSplitParamKeepVector,
                                 tr("Keep each vector VDB beside its three components instead of replacing it.")
                                     .toStdString(),
                                 defaults.keepVector);
}

VDBVectorSplitParams
VDBVectorSplit::readParams(double time,
                           ViewSpec view) const
{
    VDBVectorSplitParams p;
    p.group = geoKnobValueAt<std::string>(_group, p.group, time, view);
    p.keepVector = geoKnobValueAt<bool>(_keepVector, p.keepVector, time, view);

    return p;
}

StatusEnum
VDBVectorSplit::renderGeometry(const GeoRenderActionArgs& args,
                               GeoDetailConstPtr* outputDetail,
                               std::string* errorMessage)
{
    const VDBVectorSplitParams params = readParams(args.time, args.view);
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
