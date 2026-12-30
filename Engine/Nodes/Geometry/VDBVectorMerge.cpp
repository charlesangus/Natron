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

#include "VDBVectorMerge.h"

#include <array>
#include <exception>
#include <map>
#include <string>
#include <type_traits>
#include <vector>

#include "Engine/Geo/GeoOpenVDBTools.h"

#include "Engine/Geo/GeoVDB.h"
#include "Engine/Geo/GeoVDBConvert.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoNodeKnobUtils.h"

NATRON_NAMESPACE_ENTER

namespace {

using ScalarGridTypes = openvdb::TypeList<openvdb::FloatGrid, openvdb::DoubleGrid, openvdb::Int32Grid>;

constexpr const char* kComponentSuffix[3] = { ".x", ".y", ".z" };

struct Trio {
    std::string name;
    std::array<GeoOffset, 3> primitive { GeoOffset(-1), GeoOffset(-1), GeoOffset(-1) };
};

/** The values of @p grid, active or not, as @p ScalarT in a tree of the same topology. */
template <typename ScalarT>
typename openvdb::FloatTree::template ValueConverter<ScalarT>::Type::Ptr
scalarTree(const openvdb::GridBase& grid)
{
    using TreeT = typename openvdb::FloatTree::template ValueConverter<ScalarT>::Type;
    typename TreeT::Ptr out;
    grid.apply<ScalarGridTypes>([&](const auto& g) {
        out.reset(new TreeT(g.tree(), ScalarT(g.background()), openvdb::TopologyCopy()));
        auto acc = g.getConstAccessor();
        for (auto it = out->beginValueAll(); it; ++it) {
            it.setValue(ScalarT(acc.getValue(it.getCoord())));
        }
    });

    return out;
}

template <typename ScalarT>
openvdb::GridBase::Ptr
vectorGrid(const std::array<GeoVDBGridBaseConstPtr, 3>& components,
           openvdb::VecType vectorType,
           const std::string& name)
{
    using ScalarTreeT = typename openvdb::FloatTree::template ValueConverter<ScalarT>::Type;
    using VecT = openvdb::math::Vec3<ScalarT>;
    using VecTreeT = typename openvdb::FloatTree::template ValueConverter<VecT>::Type;
    using VecGridT = openvdb::Grid<VecTreeT>;

    std::array<typename ScalarTreeT::Ptr, 3> trees;
    for (int c = 0; c < 3; ++c) {
        trees[std::size_t(c)] = scalarTree<ScalarT>(*components[std::size_t(c)]);
    }
    const VecT background(trees[0]->background(), trees[1]->background(), trees[2]->background());
    typename VecTreeT::Ptr tree(new VecTreeT(*trees[0], background, openvdb::TopologyCopy()));
    tree->topologyUnion(*trees[1]);
    tree->topologyUnion(*trees[2]);
    const openvdb::tree::ValueAccessor<const ScalarTreeT> x(*trees[0]);
    const openvdb::tree::ValueAccessor<const ScalarTreeT> y(*trees[1]);
    const openvdb::tree::ValueAccessor<const ScalarTreeT> z(*trees[2]);
    for (auto it = tree->beginValueAll(); it; ++it) {
        const openvdb::Coord c = it.getCoord();
        it.setValue(VecT(x.getValue(c), y.getValue(c), z.getValue(c)));
    }

    typename VecGridT::Ptr grid = VecGridT::create(tree);
    const openvdb::GridBase& first = *components[0];
    for (auto meta = first.beginMeta(); meta != first.endMeta(); ++meta) {
        grid->insertMeta(meta->first, *meta->second);
    }
    grid->setGridClass(openvdb::GRID_UNKNOWN);
    grid->setVectorType(vectorType);
    grid->setTransform(first.transform().copy());
    grid->setName(name);

    return grid;
}

} // anonymous namespace

bool
VDBVectorMerge::apply(GeoDetailBuilder& builder,
                      const VDBVectorMergeParams& params,
                      VDBNotes* notes,
                      std::string* /*error*/)
{
    VDBNotes scratch;
    if (!notes) {
        notes = &scratch;
    }
    const GeoDetail& d = builder.detail();
    std::vector<Trio> trios;
    std::map<std::string, std::size_t> trioOf;
    d.primitiveMap().forEachLive([&](GeoIndex /*index*/, GeoOffset prim) {
        if (d.primitiveType(prim) != eGeoPrimitiveVDB) {
            return;
        }
        const std::string full(geoVDBName(d, prim));
        for (int c = 0; c < 3; ++c) {
            const std::string suffix(kComponentSuffix[c]);
            if ((full.size() <= suffix.size()) || (full.compare(full.size() - suffix.size(), suffix.size(), suffix) != 0)) {
                continue;
            }
            const std::string name = full.substr(0, full.size() - suffix.size());
            if (!geoNameMatchesPattern(params.group, name)) {
                continue;
            }
            const auto found = trioOf.emplace(name, trios.size());
            if (found.second) {
                trios.push_back(Trio { name, {} });
                trios.back().primitive.fill(GeoOffset(-1));
            }
            GeoOffset& slot = trios[found.first->second].primitive[std::size_t(c)];
            if (slot < 0) {
                slot = prim;
            } else {
                notes->info.push_back(full + " was ignored: " + name + kComponentSuffix[c] + " is already taken by an earlier VDB.");
            }
        }
    });

    std::vector<GeoOffset> merged;
    for (const Trio& trio : trios) {
        std::string missing;
        for (int c = 0; c < 3; ++c) {
            if (trio.primitive[std::size_t(c)] < 0) {
                missing += (missing.empty() ? "" : ", ") + trio.name + kComponentSuffix[c];
            }
        }
        if (!missing.empty()) {
            notes->skipped(params.group, trio.name, trio.name + " was not merged: there is no " + missing + ".");
            continue;
        }
        std::array<GeoVDBGridBaseConstPtr, 3> components;
        bool anyDouble = false;
        bool allInt = true;
        std::string unsupported;
        for (int c = 0; c < 3; ++c) {
            const GeoVDBGridBaseConstPtr& grid = geoVDBGrid(d, trio.primitive[std::size_t(c)]);
            if (!grid || !grid->apply<ScalarGridTypes>([](const auto&) { })) {
                unsupported = trio.name + kComponentSuffix[c] + " holds " + (grid ? grid->valueType() : std::string("no"))
                    + " values";
                break;
            }
            anyDouble = anyDouble || grid->isType<openvdb::DoubleGrid>();
            allInt = allInt && grid->isType<openvdb::Int32Grid>();
            components[std::size_t(c)] = grid;
        }
        if (!unsupported.empty()) {
            notes->skipped(params.group, trio.name, trio.name + " was not merged: " + unsupported + ", not float, "
                                                                                                    "double or int32 ones.");
            continue;
        }
        const openvdb::math::Transform& target = components[0]->transform();
        bool resampleFailed = false;
        for (int c = 1; c < 3; ++c) {
            if (components[std::size_t(c)]->transform() == target) {
                continue;
            }
            GeoVDBResampleParams resample;
            resample.rebuildSdf = false;
            std::string reason;
            const GeoVDBGridBaseConstPtr resampled = geoResampleVDB(*components[std::size_t(c)], target, resample, &reason);
            if (!resampled) {
                notes->warn(trio.name + " was not merged: " + trio.name + kComponentSuffix[c] + " could not be resampled into "
                            + trio.name + ".x's voxels: " + reason);
                resampleFailed = true;
                break;
            }
            notes->info.push_back(trio.name + kComponentSuffix[c] + " was resampled into " + trio.name + ".x's voxels.");
            components[std::size_t(c)] = resampled;
        }
        if (resampleFailed) {
            continue;
        }
        const openvdb::VecType vectorType = openvdb::VecType(int(params.vectorType));
        const openvdb::GridBase::Ptr vector = anyDouble ? vectorGrid<double>(components, vectorType, trio.name)
            : allInt                                    ? vectorGrid<openvdb::Int32>(components, vectorType, trio.name)
                                                        : vectorGrid<float>(components, vectorType, trio.name);
        geoReplaceVDBGrid(builder, trio.primitive[0], vector);
        geoSetVDBName(builder, trio.primitive[0], trio.name);
        if (!params.keepComponents) {
            merged.push_back(trio.primitive[1]);
            merged.push_back(trio.primitive[2]);
        }
    }
    if (!merged.empty()) {
        builder.deletePrimitives(merged, true);
    }

    return true;
} // VDBVectorMerge::apply

VDBVectorMerge::VDBVectorMerge(NodePtr node)
    : NativeEffectBase(node)
{
}

VDBVectorMerge::~VDBVectorMerge()
{
}

const NodeSpec*
VDBVectorMerge::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
VDBVectorMerge::initializeKnobs()
{
    const VDBVectorMergeParams defaults;
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls").toStdString());

    _group = geoAddStringKnob(this, page, tr("Group").toStdString(), kVDBVectorMergeParamGroup,
                              tr("The vectors to make, by name without .x, .y or .z: space-separated globs, ^ in "
                                 "front of one to leave out what it matches.")
                                  .toStdString(),
                              defaults.group);
    {
        std::vector<ChoiceOption> types;
        types.push_back(ChoiceOption("invariant", tr("Invariant").toStdString(),
                                     tr("The vectors do not change when the grid is transformed, such as colours.")
                                         .toStdString()));
        types.push_back(ChoiceOption("covariant", tr("Covariant").toStdString(),
                                     tr("Gradients, transformed by the inverse transpose of the transform.").toStdString()));
        types.push_back(ChoiceOption("covariantNormalize", tr("Covariant Normalize").toStdString(),
                                     tr("Normals, transformed like gradients and normalized again.").toStdString()));
        types.push_back(ChoiceOption("contravariantRelative", tr("Contravariant Relative").toStdString(),
                                     tr("Directions and velocities, transformed without the translation.").toStdString()));
        types.push_back(ChoiceOption("contravariantAbsolute", tr("Contravariant Absolute").toStdString(),
                                     tr("Positions, transformed with the translation.").toStdString()));
        _vectorType = geoAddChoiceKnob(this, page, tr("Vector Type").toStdString(), kVDBVectorMergeParamVectorType,
                                       tr("How tools that transform the vector VDB treat its values.").toStdString(),
                                       types, int(defaults.vectorType));
    }
    _keepComponents = geoAddBoolKnob(this, page, tr("Keep Components").toStdString(), kVDBVectorMergeParamKeepComponents,
                                     tr("Keep the .y and .z VDBs beside the vector instead of removing them; the .x "
                                        "primitive always becomes the vector.")
                                         .toStdString(),
                                     defaults.keepComponents);
}

VDBVectorMergeParams
VDBVectorMerge::readParams(double time,
                           ViewSpec view) const
{
    VDBVectorMergeParams p;
    p.group = geoKnobValueAt<std::string>(_group, p.group, time, view);
    const int type = geoKnobValueAt<int>(_vectorType, int(p.vectorType), time, view);
    if ((type >= eVDBVectorMergeVectorTypeInvariant) && (type <= eVDBVectorMergeVectorTypeContravariantAbsolute)) {
        p.vectorType = VDBVectorMergeVectorTypeEnum(type);
    }
    p.keepComponents = geoKnobValueAt<bool>(_keepComponents, p.keepComponents, time, view);

    return p;
}

StatusEnum
VDBVectorMerge::renderGeometry(const GeoRenderActionArgs& args,
                               GeoDetailConstPtr* outputDetail,
                               std::string* errorMessage)
{
    const VDBVectorMergeParams params = readParams(args.time, args.view);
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
