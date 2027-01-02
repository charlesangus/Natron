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

#ifndef Engine_Nodes_Scene_USDWriteExportPlan_h
#define Engine_Nodes_Scene_USDWriteExportPlan_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <cstddef>
#include <functional>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <QFileInfo>
#include <QRegularExpression>
#include <QString>
#include <QStringList>

#include "Engine/Nodes/Scene/ScenePayloadImpl.h"
#include "Engine/Nodes/Scene/USDWrite.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/ViewIdx.h"

NATRON_NAMESPACE_ENTER

// How USDWrite lays the scene out into files: the types and helpers the plan and the write share.
namespace UsdExportLayout {
/**
 * @brief One layer of the scene's layer stack laid out flat: either the content of an anonymous
 * layer, without its sublayers, or a file layer the scene brings in as a sublayer, which layered
 * mode keeps a sublayer of what it writes. toRoot maps the layer's times to the composed stage's
 * root.
 **/
struct StackItem {
    PXR_NS::SdfLayerRefPtr layer;
    PXR_NS::SdfLayerOffset toRoot;
    bool external = false;
    // What an anonymous item's layer is a copy of.
    std::string source;
    // Of the scene's own stack: the innermost layer region of the entry the item comes from, and
    // that entry's index, strongest first.
    const SceneLayerRegion* region = nullptr;
    std::size_t entry = 0;
    // A region file sublayered in the item's place, by its index among the written stacks; it has
    // no layer.
    int file = -1;
};

/**
 * @brief A layer stack as layered mode writes it: its strongest run of anonymous layers flattened
 * into output, and output's sublayers, strongest first: the files the stack reads and the layer
 * region files written in place of their layers, and between them the runs of anonymous layers
 * weaker than one, flattened in place so the written stack composes with the strength order it had.
 **/
struct StackLayout {
    PXR_NS::SdfLayerRefPtr output;
    std::vector<StackItem> sublayers;
    // Of the scene's own stack: the entries whose layers output holds, and, by sublayer, those a
    // run holds.
    std::vector<std::size_t> outputEntries;
    std::vector<std::vector<std::size_t>> sublayerEntries;
    // The identifiers of the anonymous layers output holds and, by sublayer, those a run holds.
    std::vector<std::string> outputSources;
    std::vector<std::vector<std::string>> sublayerSources;
};

/**
 * @brief A layer stack written to files: the scene's, or, in layered mode, that of an anonymous
 * layer a written layer references, as a re-parenting node references the layer it grafts its
 * input from. Such a stack goes to a sidecar, or to the file ExportSettings::stackPaths names for
 * it, which the reference is pointed at. source is the referenced layer, null for the scene's stack. Its written layers carry time codes per second
 * tcps, and [startTime, endTime] is the range of its times the frame range reaches.
 **/
struct WrittenStack {
    PXR_NS::SdfLayerRefPtr source;
    QString path;
    // path is the file ExportSettings::stackPaths names, which arcs reach by a relative path.
    bool named = false;
    double tcps = 24.;
    StackLayout layout;
    // Where each run among layout.sublayers is written; empty for a file.
    std::vector<QString> runPaths;
    bool hasRange = false;
    double startTime = 0.;
    double endTime = 0.;
    // A layer region's file, whose items are laid out with the scene's stack.
    bool region = false;
    std::vector<StackItem> items;
    // The region metadata the written layer gets.
    SceneLayerRegionSettings settings;
};

// A spec the export writes: its written stack, and its path in that stack's own namespace.
typedef std::pair<std::size_t, PXR_NS::SdfPath> WrittenSpec;
typedef std::set<WrittenSpec> WrittenSpecs;

/**
 * @brief Where the specs of the composed scene land among the written stacks. A file is written as it
 * is, so its specs land nowhere. A referenced layer's prims sit at other paths once composed, and one
 * referenced twice holds a single spec for both, so a layered export has to be told apart by spec, not
 * by composed path. A flattened export is one stack in the composed namespace.
 **/
struct WrittenSpecLocator {
    bool flattened = false;
    std::map<std::string, std::vector<std::size_t>> stacksOfLayer;

    template <typename SPEC_HANDLES>
    void
    add(const PXR_NS::SdfPath& composedPath,
        const SPEC_HANDLES& specs,
        WrittenSpecs* into) const
    {
        if (flattened) {
            into->insert(WrittenSpec(0, composedPath));

            return;
        }
        for (const auto& spec : specs) {
            const std::map<std::string, std::vector<std::size_t>>::const_iterator found = stacksOfLayer.find(spec->GetLayer()->GetIdentifier());
            if (found != stacksOfLayer.end()) {
                for (const std::size_t stack : found->second) {
                    into->insert(WrittenSpec(stack, spec->GetPath()));
                }
            }
        }
    }

    void
    addAttribute(const PXR_NS::UsdAttribute& attribute,
                 WrittenSpecs* into) const
    {
        if (attribute) {
            add(attribute.GetPath(), attribute.GetPropertyStack(), into);
        }
    }

    void
    addPrim(const PXR_NS::UsdPrim& prim,
            WrittenSpecs* into) const
    {
        if (prim) {
            add(prim.GetPath(), prim.GetPrimStack(), into);
        }
    }
};

// The messages of the USD errors posted since mark was set, which are cleared.
std::string takeUsdErrors(PXR_NS::TfErrorMark& mark);

// The names a layered write to outputInfo gives its sidecars: name_layerN.ext.
QRegularExpression sidecarNamePattern(const QFileInfo& outputInfo);

/**
 * @brief The path two spellings of one file, through symbolic links, share: the canonical path of
 * the deepest part of path that exists, then the rest as written. For comparing paths only; files
 * are written where their own spelling says.
 **/
QString comparisonPath(const QString& path);

/**
 * @brief The sublayer offset that, authored in a layer of time codes per second rootTcps, maps
 * layer's times as toRoot does: composition scales an authored offset by the ratio of the two
 * layers' time codes per second.
 **/
PXR_NS::SdfLayerOffset authoredOffset(const PXR_NS::SdfLayerOffset& toRoot,
                                      const PXR_NS::SdfLayerRefPtr& layer,
                                      double rootTcps);

// The paths of layer's prim specs, variant ones included.
std::vector<PXR_NS::SdfPath> primSpecPaths(const PXR_NS::SdfLayerRefPtr& layer);

// Appends layer and, recursively, the layers its sublayers bring in to *layers, each once.
void appendSublayerClosure(const PXR_NS::SdfLayerRefPtr& layer,
                           std::set<std::string>* seen,
                           std::vector<PXR_NS::SdfLayerRefPtr>* layers);

// path, absolute in a layer whose root prims are copied under prefix, as it reads there.
PXR_NS::SdfPath rerootedPath(const PXR_NS::SdfPath& path,
                             const PXR_NS::SdfPath& prefix);

/**
 * @brief Where Flatten Layers copies the referenced stack it lays out as stacks[stack] of a
 * Layout: a class prim under /_references, which the arcs to the stack point to.
 **/
PXR_NS::SdfPath inlinedStackPrefix(std::size_t stack);

/**
 * @brief The scene laid out into written stacks, in memory. stacks[0] is the output's; in layered
 * mode the region files follow it, then the stacks of the anonymous layers the written layers
 * reference, by identifier in stackOfLayer. The write edits these layers in place, so a layout is
 * written once.
 **/
struct Layout {
    // Layers above a USDLayerBreak are left out.
    bool stripContext = false;
    std::vector<WrittenStack> stacks;
    std::map<std::string, std::size_t> stackOfLayer;
    WrittenSpecLocator locator;
    // With stripContext: the layers written and those they sublayer.
    std::vector<PXR_NS::SdfLayerRefPtr> writtenLayers;
    // The files the scene still reads, which a removal of stale sidecars spares.
    std::set<QString> keep;
};
} // namespace UsdExportLayout

// Where Bake To Texture writes, given to bakeProjections() when it is on.
struct TextureBakeSettings {
    bool enabled = false;
    // Absolute, holding <UDIM>: the files of a bake that does not change over the frame range, and
    // those of each of its times, which differ by frame, for one that does.
    std::string path;
    std::vector<std::string> framePaths;
    // Whether the meshes bound to one material share its files, rather than each having its own.
    bool perMaterial = false;
    // The width and height of each UDIM tile, in texels.
    int resolution = 1024;
};

// What USDWrite reads from its knobs and the project to lay a scene out into files.
struct ExportSettings {
    // File, made absolute.
    QString outputPath;
    USDWrite::ExportModeEnum exportMode = USDWrite::eExportModeLayered;
    USDWrite::PathModeEnum pathMode = USDWrite::ePathModeRelative;
    bool stripLayerBreaks = false;
    bool exportLiveTextures = true;
    USDWrite::SaveCollisionsEnum saveCollisions = USDWrite::eSaveCollisionsError;
    int firstFrame = 1;
    int lastFrame = 1;
    ViewIdx view;
    // The project's, which Save Paths expand with, as File does.
    double fps = 24.;
    std::vector<std::string> views;
    std::map<std::string, std::string> env;
    TextureBakeSettings textureBake;
    /**
     * @brief By identifier, the anonymous layers whose stacks a layered write puts in files of
     * their own, a path relative to File's directory or absolute, in place of the name_layerN
     * sidecars. The arcs to them are relative whatever pathMode says, so a folder written this way
     * can move as a whole. A path that is the output, another stack's, or a file the scene reads is
     * an error.
     **/
    std::map<std::string, QString> stackPaths;
    /**
     * @brief Where the live textures are exported to, a path relative to File's directory or
     * absolute. Empty, the <file name>_textures folder beside the file.
     **/
    QString texturesDirectory;
    /**
     * @brief By identifier, what a session layer of the scene holding geometry holds over the
     * written range, its time samples at the scene's time codes, in place of the one frame or the
     * other range the layer holds. The write copies a layer found here instead of the layer,
     * wherever the scene reaches it.
     **/
    std::map<std::string, PXR_NS::SdfLayerRefPtr> sessionLayerSamples;
};

// A file the export writes.
struct ExportPlanFile {
    QString path;
    // The scene's layer-stack entries whose layers the file holds, strongest first. A sidecar
    // holding an anonymous layer the scene references has those of the files referencing it.
    std::vector<SceneLayerEntry> entries;
    // The identifiers of the files it keeps as sublayers.
    std::vector<std::string> externalSublayers;
    // For a file of the stack of an anonymous layer the scene references, that layer, and the
    // identifiers of the anonymous layers of its stack the file holds. Null for the scene's stack.
    PXR_NS::SdfLayerRefPtr referenced;
    std::vector<std::string> referencedLayers;
};

// A node an error names, and its fully qualified name when the scene was evaluated. node is null
// for a node known by name only.
struct ExportPlanNode {
    NodeWPtr node;
    std::string name;
};

// Why the export cannot be written, and the nodes involved.
struct ExportPlanError {
    QString message;
    std::vector<ExportPlanNode> nodes;
};

/**
 * @brief The files an export writes, in the order the write lays them out, and why it cannot be
 * written. layout is null when the scene could not be laid out at all; otherwise it is what the
 * write authors the files from. Valid while the scene planned is.
 **/
struct ExportPlan {
    // The mode the plan lays the scene out for.
    USDWrite::ExportModeEnum exportMode = USDWrite::eExportModeLayered;
    std::vector<ExportPlanFile> files;
    std::vector<ExportPlanError> errors;
    // What the files cannot hold of the scene, written all the same.
    QStringList warnings;
    std::shared_ptr<UsdExportLayout::Layout> layout;
};

/**
 * @brief Lays scene out into the files USDWrite writes with settings, without writing anything,
 * exporting live textures or baking projections. Holds a SceneWriteBarrier read scope meanwhile.
 **/
ExportPlan planExport(const ScenePayload& scene,
                      const ExportSettings& settings);

// What one layer-stack entry authors at a prim.
struct ExportPreviewSpec {
    NodeWPtr author;
    // The author's name when the layer was made, for a node that is gone.
    std::string authorName;
    // The files the entry's layer is written to; empty for an entry the export leaves out.
    std::vector<QString> files;
    PXR_NS::SdfSpecifier specifier = PXR_NS::SdfSpecifierOver;
};

// A prim of the composed scene, with what the entries of the layer stack author at it.
struct ExportPreviewRow {
    PXR_NS::SdfPath path;
    // Def when a written spec defines the prim; over otherwise. A prim no written spec touches
    // takes the specifier of the context specs.
    PXR_NS::SdfSpecifier specifier = PXR_NS::SdfSpecifierOver;
    // No written file holds a spec of it.
    bool contextOnly = true;
    // Strongest first.
    std::vector<ExportPreviewSpec> specs;
    // The files holding a spec of it, strongest first.
    std::vector<QString> files;
};

struct ExportPreview {
    // Sorted by path, so that a parent precedes its children.
    std::vector<ExportPreviewRow> rows;
    // The files the export reads and does not write: those the written ones keep as sublayers
    // and, in the flatten modes, those it flattens into them.
    std::vector<std::string> externalFiles;
    // The pass stopped on the cancel flag: rows holds what it had reached.
    bool cancelled = false;
};

/**
 * @brief Attributes the prim specs of every entry of scene's layer stack, written or not, to the
 * files plan writes them to, and those of each referenced stack written to its own files, under
 * their own paths, to those files. In layered mode the files the written layers read are listed,
 * not walked. The flatten modes walk and list the files they flatten in, and show the stacks of
 * the anonymous layers the written layers reference where they put them: Flattened mode at the
 * prims holding the arcs, Flatten Layers under inlinedStackPrefix(). Payloads are never loaded:
 * only layers already in memory or sublayered are walked. cancel, when given, is checked before
 * each entry.
 **/
ExportPreview describeExport(const ScenePayload& scene,
                             const ExportPlan& plan,
                             const std::atomic<bool>* cancel);

// What an export preview shows: a plan and its description, standing on their own.
struct ExportPreviewResult {
    // Why there is nothing to plan: no File, a name USDWrite cannot write, or a failing input.
    QString message;
    // The files the export writes, in the order the write lays them out: the output first.
    std::vector<QString> files;
    std::vector<ExportPlanError> errors;
    ExportPreview preview;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_Scene_USDWriteExportPlan_h
