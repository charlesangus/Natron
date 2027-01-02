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

#include "USDWriteExportPlan.h"

#include <algorithm>
#include <functional>
#include <iterator>
#include <map>
#include <optional>
#include <set>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

#include <QDir>
#include <QFileInfo>
#include <QRegularExpression>
#include <QString>
#include <QStringList>

#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneWriteBarrier.h"
#include "Engine/Project.h"

#include <SequenceParsing.h>

#include <pxr/usd/sdf/listOp.h>
#include <pxr/usd/sdf/variableExpression.h>
#include <pxr/usd/usd/attribute.h>
#include <pxr/usd/usd/flattenUtils.h>
#include <pxr/usd/usd/resolveInfo.h>
#include <pxr/usd/usd/tokens.h>
#include <pxr/usd/usdUtils/stitch.h>

NATRON_NAMESPACE_ENTER

namespace UsdExportLayout {
std::string
takeUsdErrors(PXR_NS::TfErrorMark& mark)
{
    std::string text;

    for (PXR_NS::TfErrorMark::Iterator it = mark.GetBegin(); it != mark.GetEnd(); ++it) {
        if (!text.empty()) {
            text += "; ";
        }
        text += it->GetCommentary();
    }
    mark.Clear();

    return text;
}

QRegularExpression
sidecarNamePattern(const QFileInfo& outputInfo)
{
    return QRegularExpression(QString::fromUtf8("^") + QRegularExpression::escape(outputInfo.completeBaseName()) + QString::fromUtf8("_layer[1-9][0-9]*\\.") + QRegularExpression::escape(outputInfo.suffix()) + QString::fromUtf8("$"));
}

QString
comparisonPath(const QString& path)
{
    const QString clean = QDir::cleanPath(path);
    QString existing = clean;
    QStringList parts;
    for (;;) {
        const QString canonical = QFileInfo(existing).canonicalFilePath();
        if (!canonical.isEmpty()) {
            parts.prepend(canonical);

            return QDir::cleanPath(parts.join(QLatin1Char('/')));
        }
        const QFileInfo info(existing);
        const QString parent = info.path();
        if (parent.isEmpty() || (parent == existing)) {
            return clean;
        }
        parts.prepend(info.fileName());
        existing = parent;
    }
}

PXR_NS::SdfLayerOffset
authoredOffset(const PXR_NS::SdfLayerOffset& toRoot,
               const PXR_NS::SdfLayerRefPtr& layer,
               double rootTcps)
{
    return PXR_NS::SdfLayerOffset(toRoot.GetOffset(), toRoot.GetScale() * layer->GetTimeCodesPerSecond() / rootTcps);
}

std::vector<PXR_NS::SdfPath>
primSpecPaths(const PXR_NS::SdfLayerRefPtr& layer)
{
    std::vector<PXR_NS::SdfPath> paths;

    layer->Traverse(PXR_NS::SdfPath::AbsoluteRootPath(), [&paths](const PXR_NS::SdfPath& path) {
        if (path.IsPrimOrPrimVariantSelectionPath()) {
            paths.push_back(path);
        }
    });

    return paths;
}

void
appendSublayerClosure(const PXR_NS::SdfLayerRefPtr& layer,
                      std::set<std::string>* seen,
                      std::vector<PXR_NS::SdfLayerRefPtr>* layers)
{
    if (!layer || !seen->insert(layer->GetIdentifier()).second) {
        return;
    }
    layers->push_back(layer);
    for (const std::string& path : layer->GetSubLayerPaths()) {
        appendSublayerClosure(PXR_NS::SdfLayer::FindOrOpenRelativeToLayer(layer, path), seen, layers);
    }
}

PXR_NS::SdfPath
rerootedPath(const PXR_NS::SdfPath& path,
             const PXR_NS::SdfPath& prefix)
{
    if (!path.IsAbsolutePath() || (path == PXR_NS::SdfPath::AbsoluteRootPath())) {
        return path;
    }

    return prefix.AppendPath(path.MakeRelativePath(PXR_NS::SdfPath::AbsoluteRootPath()));
}

PXR_NS::SdfPath
inlinedStackPrefix(std::size_t stack)
{
    return PXR_NS::SdfPath("/_references").AppendChild(PXR_NS::TfToken("stack" + std::to_string(stack)));
}
} // namespace UsdExportLayout

using namespace UsdExportLayout;

namespace {
// ExportSettings::sessionLayerSamples.
typedef std::map<std::string, PXR_NS::SdfLayerRefPtr> SessionSamples;

// What a copy of layer takes its content from: the layer sampling it over the written range, if any.
PXR_NS::SdfLayerHandle
sampledContent(const PXR_NS::SdfLayerHandle& layer,
               const SessionSamples& samples)
{
    const SessionSamples::const_iterator found = samples.find(layer->GetIdentifier());

    return (found != samples.end()) ? PXR_NS::SdfLayerHandle(found->second) : layer;
}

/**
 * @brief layer, or a copy of it whose sublayers, references and payloads name the sampled layers
 * in place of the geometry layers they sample, and copies of the session layers on the way to
 * them in place of those. Files are left as they are: they cannot name session layers. *copies
 * holds what each session layer seen became, by identifier.
 **/
PXR_NS::SdfLayerRefPtr
withSamples(const PXR_NS::SdfLayerRefPtr& layer,
            const SessionSamples& samples,
            std::map<std::string, PXR_NS::SdfLayerRefPtr>* copies)
{
    if (!layer || samples.empty() || !SceneOps::isSessionLayer(layer)) {
        return layer;
    }
    const std::string identifier = layer->GetIdentifier();
    const SessionSamples::const_iterator sampled = samples.find(identifier);
    if (sampled != samples.end()) {
        return sampled->second;
    }
    const std::map<std::string, PXR_NS::SdfLayerRefPtr>::const_iterator seen = copies->find(identifier);
    if (seen != copies->end()) {
        return seen->second;
    }
    // Seen as itself while its own arcs are followed, so a cycle ends.
    (*copies)[identifier] = layer;

    std::map<std::string, std::string> renamed;
    const auto follow = [&](const std::string& assetPath) {
        if (assetPath.empty() || renamed.count(assetPath) || !SceneOps::isSessionLayerIdentifier(assetPath)) {
            return;
        }
        const PXR_NS::SdfLayerRefPtr target = PXR_NS::SdfLayer::Find(assetPath);
        const SessionSamples::const_iterator direct = samples.find(assetPath);
        const PXR_NS::SdfLayerRefPtr replaced = (direct != samples.end()) ? direct->second : withSamples(target, samples, copies);
        if (replaced && (get_pointer(replaced) != get_pointer(target))) {
            renamed[assetPath] = replaced->GetIdentifier();
        }
    };
    const std::vector<std::string> sublayers = layer->GetSubLayerPaths();
    for (const std::string& path : sublayers) {
        follow(path);
    }
    const std::vector<PXR_NS::SdfPath> specs = primSpecPaths(layer);
    for (const PXR_NS::SdfPath& path : specs) {
        PXR_NS::SdfReferenceListOp references;
        if (layer->HasField(path, PXR_NS::SdfFieldKeys->References, &references)) {
            for (const PXR_NS::SdfReference& reference : references.GetAppliedItems()) {
                follow(reference.GetAssetPath());
            }
        }
        PXR_NS::SdfPayloadListOp payloads;
        if (layer->HasField(path, PXR_NS::SdfFieldKeys->Payload, &payloads)) {
            for (const PXR_NS::SdfPayload& payload : payloads.GetAppliedItems()) {
                follow(payload.GetAssetPath());
            }
        }
    }
    if (renamed.empty()) {
        return layer;
    }

    PXR_NS::SdfLayerRefPtr copy = PXR_NS::SdfLayer::CreateAnonymous("natron-usdwrite-sampled");
    copy->TransferContent(layer);
    const PXR_NS::SdfLayerOffsetVector offsets = layer->GetSubLayerOffsets();
    std::vector<std::string> paths = sublayers;
    for (std::string& path : paths) {
        const std::map<std::string, std::string>::const_iterator to = renamed.find(path);
        if (to != renamed.end()) {
            path = to->second;
        }
    }
    // Setting the paths drops their offsets.
    copy->SetSubLayerPaths(paths);
    for (std::size_t i = 0; i < offsets.size() && i < paths.size(); ++i) {
        copy->SetSubLayerOffset(offsets[i], (int)i);
    }
    const auto rename = [&renamed](const auto& arc) -> std::optional<std::decay_t<decltype(arc)>> {
        std::decay_t<decltype(arc)> renamedArc(arc);
        const std::map<std::string, std::string>::const_iterator to = renamed.find(arc.GetAssetPath());
        if (to != renamed.end()) {
            renamedArc.SetAssetPath(to->second);
        }

        return renamedArc;
    };
    for (const PXR_NS::SdfPath& path : primSpecPaths(copy)) {
        PXR_NS::SdfReferenceListOp references;
        if (copy->HasField(path, PXR_NS::SdfFieldKeys->References, &references)) {
            references.ModifyOperations(rename);
            copy->SetField(path, PXR_NS::SdfFieldKeys->References, references);
        }
        PXR_NS::SdfPayloadListOp payloads;
        if (copy->HasField(path, PXR_NS::SdfFieldKeys->Payload, &payloads)) {
            payloads.ModifyOperations(rename);
            copy->SetField(path, PXR_NS::SdfFieldKeys->Payload, payloads);
        }
    }
    (*copies)[identifier] = copy;

    return copy;
} // withSamples

/**
 * @brief Appends the layer stack of source to *items, strongest first, as composition orders it:
 * source's own content, then each sublayer's stack in turn. A file layer is one item; what it
 * sublayers in turn stays its own business. Layers that live only in the session, anonymous or
 * geometry layers, are copied without their sublayers: no file can name them.
 **/
void
appendLayerStack(const PXR_NS::SdfLayerHandle& source,
                 const PXR_NS::SdfLayerOffset& toRoot,
                 const SessionSamples& samples,
                 std::vector<StackItem>* items)
{
    PXR_NS::SdfLayerRefPtr copy = PXR_NS::SdfLayer::CreateAnonymous("natron-usdwrite-copy");

    copy->TransferContent(sampledContent(source, samples));
    copy->SetSubLayerPaths(std::vector<std::string>());
    items->push_back(StackItem { copy, toRoot, false, source->GetIdentifier() });

    const std::vector<std::string> paths = source->GetSubLayerPaths();
    const PXR_NS::SdfLayerOffsetVector offsets = source->GetSubLayerOffsets();
    const double sourceTcps = source->GetTimeCodesPerSecond();
    for (std::size_t i = 0; i < paths.size(); ++i) {
        const PXR_NS::SdfLayerRefPtr sublayer = PXR_NS::SdfLayer::FindOrOpenRelativeToLayer(source, paths[i]);
        if (!sublayer) {
            continue;
        }
        const PXR_NS::SdfLayerOffset authored = (i < offsets.size()) ? offsets[i] : PXR_NS::SdfLayerOffset();
        // What composition does: the authored offset, then the scale between the two layers' time
        // codes per second.
        const PXR_NS::SdfLayerOffset toSource(authored.GetOffset(), authored.GetScale() * sourceTcps / sampledContent(sublayer, samples)->GetTimeCodesPerSecond());
        const PXR_NS::SdfLayerOffset sublayerToRoot = toRoot * toSource;
        if (SceneOps::isSessionLayer(sublayer)) {
            appendLayerStack(sublayer, sublayerToRoot, samples, items);
        } else {
            items->push_back(StackItem { sublayer, sublayerToRoot, true, std::string() });
        }
    }
}

/**
 * @brief Composes scale after the layer offset of each of layer's references and payloads to
 * another layer. UsdUtilsFlattenLayerStack folds the offset a layer has in the stack, its time
 * codes per second against the root's included, into these arcs, while composition of the
 * flattened layer scales them again by the root's rate against the target's: scaling them by the
 * layer's rate against the root's first leaves the arc mapping the target as it did in the layer.
 **/
void
scaleArcOffsets(const PXR_NS::SdfLayerRefPtr& layer,
                double scale)
{
    const PXR_NS::SdfLayerOffset scaling(0., scale);

    for (const PXR_NS::SdfPath& path : primSpecPaths(layer)) {
        PXR_NS::SdfReferenceListOp references;
        if (layer->HasField(path, PXR_NS::SdfFieldKeys->References, &references)) {
            references.ModifyOperations([&scaling](const PXR_NS::SdfReference& reference) -> std::optional<PXR_NS::SdfReference> {
                PXR_NS::SdfReference scaled(reference);
                if (!reference.GetAssetPath().empty()) {
                    scaled.SetLayerOffset(reference.GetLayerOffset() * scaling);
                }

                return scaled;
            });
            layer->SetField(path, PXR_NS::SdfFieldKeys->References, references);
        }
        PXR_NS::SdfPayloadListOp payloads;
        if (layer->HasField(path, PXR_NS::SdfFieldKeys->Payload, &payloads)) {
            payloads.ModifyOperations([&scaling](const PXR_NS::SdfPayload& payload) -> std::optional<PXR_NS::SdfPayload> {
                PXR_NS::SdfPayload scaled(payload);
                if (!payload.GetAssetPath().empty()) {
                    scaled.SetLayerOffset(payload.GetLayerOffset() * scaling);
                }

                return scaled;
            });
            layer->SetField(path, PXR_NS::SdfFieldKeys->Payload, payloads);
        }
    }
}

/**
 * @brief A reference or payload to a layer that lives only in the session, the layer offset it maps the layer's times
 * by, the spec path holding it and the prim it names, empty for the layer's default prim.
 **/
struct AnonymousArc {
    std::string identifier;
    PXR_NS::SdfLayerOffset offset;
    PXR_NS::SdfPath holder;
    PXR_NS::SdfPath primPath;
};

// The references and payloads layer authors to layers that live only in the session, in traversal order.
std::vector<AnonymousArc>
anonymousArcs(const PXR_NS::SdfLayerRefPtr& layer)
{
    std::vector<AnonymousArc> arcs;

    for (const PXR_NS::SdfPath& path : primSpecPaths(layer)) {
        PXR_NS::SdfReferenceListOp references;
        if (layer->HasField(path, PXR_NS::SdfFieldKeys->References, &references)) {
            for (const PXR_NS::SdfReference& reference : references.GetAppliedItems()) {
                if (SceneOps::isSessionLayerIdentifier(reference.GetAssetPath())) {
                    arcs.push_back(AnonymousArc { reference.GetAssetPath(), reference.GetLayerOffset(), path, reference.GetPrimPath() });
                }
            }
        }
        PXR_NS::SdfPayloadListOp payloads;
        if (layer->HasField(path, PXR_NS::SdfFieldKeys->Payload, &payloads)) {
            for (const PXR_NS::SdfPayload& payload : payloads.GetAppliedItems()) {
                if (SceneOps::isSessionLayerIdentifier(payload.GetAssetPath())) {
                    arcs.push_back(AnonymousArc { payload.GetAssetPath(), payload.GetLayerOffset(), path, payload.GetPrimPath() });
                }
            }
        }
    }

    return arcs;
}

// Adds to *files the real paths of the files stage composes.
void
collectUsedFiles(const PXR_NS::UsdStageRefPtr& stage,
                 std::set<QString>* files)
{
    for (const PXR_NS::SdfLayerHandle& layer : stage->GetUsedLayers()) {
        const std::string realPath = layer ? layer->GetRealPath() : std::string();
        if (!realPath.empty()) {
            files->insert(QDir::cleanPath(QString::fromStdString(realPath)));
        }
    }
}

/**
 * @brief Erases from flattened, the layer stack of stage flattened into one layer, the time
 * samples the stage resolves from value clips instead. Clips anchored in a layer outrank every
 * weaker layer's time samples, but are weaker than samples in the layer they are anchored in:
 * once the template file a sequence sublayers is merged with the layer holding the clips, its
 * samples would hide every clip but the first.
 **/
void
eraseSamplesUnderClips(const PXR_NS::UsdStageRefPtr& stage,
                       const PXR_NS::SdfLayerRefPtr& flattened)
{
    std::vector<PXR_NS::SdfPath> clipPrims;

    flattened->Traverse(PXR_NS::SdfPath::AbsoluteRootPath(), [&](const PXR_NS::SdfPath& path) {
        if (path.IsPrimPath() && flattened->HasField(path, PXR_NS::UsdTokens->clips)) {
            clipPrims.push_back(path);
        }
    });
    std::set<PXR_NS::SdfPath> hidden;
    for (const PXR_NS::SdfPath& clipPrim : clipPrims) {
        flattened->Traverse(clipPrim, [&](const PXR_NS::SdfPath& path) {
            if (!path.IsPropertyPath() || (flattened->GetNumTimeSamplesForPath(path) == 0)) {
                return;
            }
            const PXR_NS::UsdAttribute attribute = stage->GetAttributeAtPath(path);
            if (attribute && (attribute.GetResolveInfo().GetSource() == PXR_NS::UsdResolveInfoSourceValueClips)) {
                hidden.insert(path);
            }
        });
    }
    for (const PXR_NS::SdfPath& path : hidden) {
        flattened->EraseField(path, PXR_NS::SdfFieldKeys->TimeSamples);
    }
}

/**
 * @brief The layers run, strongest first, flattened into one layer of time codes per second
 * rootTcps, their times mapped to the root's: the anonymous ones, and with them, in flattened
 * mode, the files the scene reads. Adds the files it composes to *usedFiles when given. Null when
 * USD cannot. The run composes with expressionVariables, but the flattened layer keeps the variable
 * expressions of its asset paths, and as variables only what the run's anonymous layers author.
 **/
PXR_NS::SdfLayerRefPtr
flattenRun(const std::vector<StackItem>& run,
           double rootTcps,
           const PXR_NS::VtDictionary& expressionVariables,
           std::set<QString>* usedFiles = nullptr)
{
    PXR_NS::SdfLayerRefPtr root = PXR_NS::SdfLayer::CreateAnonymous("natron-usdwrite-root");

    root->SetTimeCodesPerSecond(rootTcps);
    SceneOps::writeRootExpressionVariables(root, expressionVariables);
    std::vector<std::string> paths;
    PXR_NS::VtDictionary ownVariables;
    for (const StackItem& item : run) {
        if (!item.external) {
            ownVariables = PXR_NS::VtDictionaryOver(ownVariables, item.layer->GetExpressionVariables());
        }
        // The anonymous layers are copies, which are ours to edit; a file is not, and the scene's
        // nodes author no arcs in one.
        const double tcps = item.layer->GetTimeCodesPerSecond();
        if (!item.external && (tcps != rootTcps)) {
            scaleArcOffsets(item.layer, tcps / rootTcps);
        }
        paths.push_back(item.layer->GetIdentifier());
    }
    root->SetSubLayerPaths(paths);
    for (std::size_t i = 0; i < run.size(); ++i) {
        root->SetSubLayerOffset(authoredOffset(run[i].toRoot, run[i].layer, rootTcps), (int)i);
    }
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(root, PXR_NS::SdfLayerHandle(), PXR_NS::UsdStage::LoadNone);
    if (!stage) {
        return PXR_NS::SdfLayerRefPtr();
    }
    if (usedFiles) {
        collectUsedFiles(stage, usedFiles);
    }

    // The scene nodes' layers author anchored asset paths, kept as they are; a file's are resolved
    // against the file. The written layers make them relative afterwards when asked.
    // UsdUtilsFlattenLayerStack() would hand over an expression's value in place of the expression.
    const auto resolve = [](const PXR_NS::UsdFlattenResolveAssetPathContext& context) {
        if (!context.sourceLayer || SceneOps::isSessionLayer(context.sourceLayer) || PXR_NS::SdfVariableExpression::IsExpression(context.assetPath)) {
            return context.assetPath;
        }

        return PXR_NS::UsdFlattenLayerStackResolveAssetPath(context.sourceLayer, context.assetPath);
    };
    const PXR_NS::SdfLayerRefPtr flattened = PXR_NS::UsdFlattenLayerStack(stage->GetPseudoRoot().GetPrimIndex().GetRootNode().GetLayerStack(),
                                                                          PXR_NS::UsdFlattenResolveAssetPathAdvancedFn(resolve),
                                                                          "natron-usdwrite");
    if (flattened) {
        SceneOps::writeRootExpressionVariables(flattened, ownVariables);
        eraseSamplesUnderClips(stage, flattened);
    }

    return flattened;
}

/**
 * @brief Bakes into layer the content of the anonymous layers its references and payloads name,
 * as UsdStage::Flatten would, beneath layer's own opinions on the prims holding them: the scene's
 * nodes author those layers, and nothing else writes them. Arcs to files or within the scene stay
 * arcs. They compose with expressionVariables. Adds the files it composes to *usedFiles. False when
 * USD cannot compose them.
 **/
bool
bakeAnonymousArcs(const PXR_NS::SdfLayerRefPtr& layer,
                  const PXR_NS::VtDictionary& expressionVariables,
                  const SessionSamples& samples,
                  std::set<QString>* usedFiles)
{
    const auto anonymousOnly = [](bool anonymous) {
        return [anonymous](const auto& arc) -> std::optional<std::decay_t<decltype(arc)>> {
            if (SceneOps::isSessionLayerIdentifier(arc.GetAssetPath()) == anonymous) {
                return arc;
            }

            return std::nullopt;
        };
    };
    // A list op left with no operation is no opinion, while an explicit empty one still clears
    // the weaker layers' arcs, as the baked arcs it named did.
    const auto setOrErase = [&layer](const PXR_NS::SdfPath& path,
                                     const PXR_NS::TfToken& field,
                                     const auto& listOp) {
        if (!listOp.HasKeys()) {
            layer->EraseField(path, field);
        } else {
            layer->SetField(path, field, listOp);
        }
    };

    PXR_NS::SdfLayerRefPtr arcs = PXR_NS::SdfLayer::CreateAnonymous("natron-usdwrite-arcs");
    arcs->SetTimeCodesPerSecond(layer->GetTimeCodesPerSecond());
    SceneOps::writeRootExpressionVariables(arcs, expressionVariables);
    std::vector<PXR_NS::SdfPath> baked;
    for (const PXR_NS::SdfPath& path : primSpecPaths(layer)) {
        if (!path.IsPrimPath()) {
            continue;
        }
        PXR_NS::SdfReferenceListOp references;
        PXR_NS::SdfReferenceListOp anonymousReferences;
        if (layer->HasField(path, PXR_NS::SdfFieldKeys->References, &references)) {
            anonymousReferences = references;
            anonymousReferences.ModifyOperations(anonymousOnly(true));
        }
        PXR_NS::SdfPayloadListOp payloads;
        PXR_NS::SdfPayloadListOp anonymousPayloads;
        if (layer->HasField(path, PXR_NS::SdfFieldKeys->Payload, &payloads)) {
            anonymousPayloads = payloads;
            anonymousPayloads.ModifyOperations(anonymousOnly(true));
        }
        const bool bakesReferences = !anonymousReferences.GetAppliedItems().empty();
        const bool bakesPayloads = !anonymousPayloads.GetAppliedItems().empty();
        if (!bakesReferences && !bakesPayloads) {
            continue;
        }
        if (!PXR_NS::SdfCreatePrimInLayer(arcs, path)) {
            return false;
        }
        if (bakesReferences) {
            arcs->SetField(path, PXR_NS::SdfFieldKeys->References, anonymousReferences);
            references.ModifyOperations(anonymousOnly(false));
            setOrErase(path, PXR_NS::SdfFieldKeys->References, references);
        }
        if (bakesPayloads) {
            arcs->SetField(path, PXR_NS::SdfFieldKeys->Payload, anonymousPayloads);
            payloads.ModifyOperations(anonymousOnly(false));
            setOrErase(path, PXR_NS::SdfFieldKeys->Payload, payloads);
        }
        baked.push_back(path);
    }
    if (baked.empty()) {
        return true;
    }
    // The variant the written layer selects inside what an arc brings in is the one baked.
    for (const PXR_NS::SdfPath& path : primSpecPaths(layer)) {
        PXR_NS::VtValue selection;
        if (!path.IsPrimPath() || !layer->HasField(path, PXR_NS::SdfFieldKeys->VariantSelection, &selection)) {
            continue;
        }
        const bool underArc = std::any_of(baked.begin(), baked.end(), [&path](const PXR_NS::SdfPath& arc) {
            return path.HasPrefix(arc);
        });
        if (underArc && PXR_NS::SdfCreatePrimInLayer(arcs, path)) {
            arcs->SetField(path, PXR_NS::SdfFieldKeys->VariantSelection, selection);
        }
    }

    std::map<std::string, PXR_NS::SdfLayerRefPtr> copies;
    arcs = withSamples(arcs, samples, &copies);
    PXR_NS::UsdStageRefPtr stage = PXR_NS::UsdStage::Open(arcs, PXR_NS::SdfLayerHandle(), PXR_NS::UsdStage::LoadAll);
    if (!stage) {
        return false;
    }
    collectUsedFiles(stage, usedFiles);
    const PXR_NS::SdfLayerRefPtr flattened = stage->Flatten(false);
    if (!flattened) {
        return false;
    }
    // The prims holding the arcs are overs where the written layers only edit them, and are as
    // defined as what the arcs bring in.
    PXR_NS::UsdUtilsStitchLayers(layer, flattened, [](const PXR_NS::TfToken& field, const PXR_NS::SdfPath& path, const PXR_NS::SdfLayerHandle& strongLayer, bool fieldInStrongLayer, const PXR_NS::SdfLayerHandle& weakLayer, bool fieldInWeakLayer, PXR_NS::VtValue* stitchedValue) {
        if ((field == PXR_NS::SdfFieldKeys->Specifier) && fieldInStrongLayer && fieldInWeakLayer
            && (strongLayer->GetFieldAs<PXR_NS::SdfSpecifier>(path, field) == PXR_NS::SdfSpecifierOver)) {
            *stitchedValue = weakLayer->GetField(path, field);

            return PXR_NS::UsdUtilsStitchValueStatus::UseSuppliedValue;
        }

        return PXR_NS::UsdUtilsStitchValueStatus::UseDefaultValue;
    });

    return true;
} // bakeAnonymousArcs

// Lays out items, strongest first, in layers of time codes per second rootTcps, composing them with
// expressionVariables. False when USD cannot flatten a run.
bool
layOutStack(const std::vector<StackItem>& items,
            double rootTcps,
            const PXR_NS::VtDictionary& expressionVariables,
            StackLayout* layout)
{
    // A file read twice the same way is one sublayer, where it is strongest.
    std::set<std::pair<std::string, std::pair<double, double>>> seen;
    std::vector<StackItem> run;
    bool flattenedOk = true;
    auto endRun = [&]() {
        if (run.empty()) {
            return;
        }
        PXR_NS::SdfLayerRefPtr flattened = flattenRun(run, rootTcps, expressionVariables);
        std::vector<std::size_t> entries;
        std::vector<std::string> sources;
        for (const StackItem& item : run) {
            if (std::find(entries.begin(), entries.end(), item.entry) == entries.end()) {
                entries.push_back(item.entry);
            }
            if (std::find(sources.begin(), sources.end(), item.source) == sources.end()) {
                sources.push_back(item.source);
            }
        }
        run.clear();
        if (!flattened) {
            flattenedOk = false;
        } else if (!layout->output && layout->sublayers.empty()) {
            layout->output = flattened;
            layout->outputEntries = entries;
            layout->outputSources = sources;
        } else {
            layout->sublayers.push_back(StackItem { flattened, PXR_NS::SdfLayerOffset(), false, std::string() });
            layout->sublayerEntries.push_back(entries);
            layout->sublayerSources.push_back(sources);
        }
    };

    for (const StackItem& item : items) {
        if (item.file >= 0) {
            endRun();
            layout->sublayers.push_back(item);
            layout->sublayerEntries.push_back(std::vector<std::size_t>());
            layout->sublayerSources.push_back(std::vector<std::string>());
            continue;
        }
        if (!item.external) {
            run.push_back(item);
            continue;
        }
        if (!seen.insert(std::make_pair(item.layer->GetIdentifier(), std::make_pair(item.toRoot.GetOffset(), item.toRoot.GetScale()))).second) {
            continue;
        }
        endRun();
        layout->sublayers.push_back(item);
        layout->sublayerEntries.push_back(std::vector<std::size_t>());
        layout->sublayerSources.push_back(std::vector<std::string>());
    }
    endRun();
    if (!flattenedOk) {
        return false;
    }
    if (!layout->output) {
        // The strongest layer is a file: the written layer holds nothing but its sublayers.
        layout->output = PXR_NS::SdfLayer::CreateAnonymous("natron-usdwrite");
    }

    return true;
}

// A written stack's reference to another's: toFrom maps the times of stack to those of stack from.
struct StackArc {
    std::size_t from;
    std::size_t to;
    PXR_NS::SdfLayerOffset toFrom;
};

/**
 * @brief Widens each referenced stack's range to hold every time its references map the
 * referencing stacks' ranges to, until no range grows: references between written stacks follow
 * the scene's node graph, which has no cycles.
 **/
void
propagateRanges(const std::vector<StackArc>& arcs,
                std::vector<WrittenStack>* stacks)
{
    for (bool grew = true; grew;) {
        grew = false;
        for (const StackArc& arc : arcs) {
            const WrittenStack& from = (*stacks)[arc.from];
            if (!from.hasRange || !arc.toFrom.IsValid() || (arc.toFrom.GetScale() == 0.)) {
                continue;
            }
            const PXR_NS::SdfLayerOffset fromTo = arc.toFrom.GetInverse();
            const double a = fromTo * from.startTime;
            const double b = fromTo * from.endTime;
            const double start = std::min(a, b);
            const double end = std::max(a, b);
            WrittenStack& to = (*stacks)[arc.to];
            if (!to.hasRange) {
                to.hasRange = true;
                to.startTime = start;
                to.endTime = end;
                grew = true;
            } else if ((start < to.startTime) || (end > to.endTime)) {
                to.startTime = std::min(start, to.startTime);
                to.endTime = std::max(end, to.endTime);
                grew = true;
            }
        }
    }
}

// Why a layout of the layer regions into files fails, and the regions' nodes it names.
struct RegionLayoutFailure {
    enum KindEnum {
        eKindNone = 0,
        // Two regions name one Save Path and collisions are errors.
        eKindCollision,
        // A region's layers reach both inside and outside another region's.
        eKindCrossing,
        // One file would sit inside itself, or at two places of the layer stack.
        eKindNested
    };
    KindEnum kind = eKindNone;
    QString path;
    QString first;
    QString second;
};

// The file of a layer region a layered write writes: what it holds, strongest first, and the
// metadata it gets.
struct RegionFile {
    QString path;
    std::vector<StackItem> items;
    SceneLayerRegionSettings settings;
};

QString
regionNodeName(const SceneLayerRegion* region)
{
    return QString::fromStdString(region->settings.node.empty() ? region->node : region->settings.node);
}

bool
isSameRegion(const SceneLayerRegion* a,
             const SceneLayerRegion* b)
{
    return (a == b) || (a && b && (a->id == b->id));
}

/**
 * @brief Lays the scene's stack, items strongest first, out into files: the output, first, then
 * one per Save Path the regions name (savePaths, by region id), each holding its regions' items
 * and, in place of the regions nested in it, an item naming their file. fileEntries tells, by
 * entry, those that read a file.
 *
 * Layers keep their strength order. A region gathering the layers before it takes the file read
 * right below them, which a file it sublayers stays weaker than. Layers of no region or of a
 * region nested in it that lie between a region's layers, as a merge can leave them, go into its
 * file with them; a region reaching both inside and outside another region's layers cannot be
 * written that way. With merge, regions naming one Save Path are one file, where the strongest of
 * them sits, and the layers between them go into it too.
 *
 * A file's metadata is that of the regions with no Save Path whose layers it holds, then that of
 * the regions naming it, each the weaker first, so that the file's own regions win.
 **/
bool
layOutRegionFiles(std::vector<StackItem> items,
                  const std::vector<bool>& fileEntries,
                  const std::map<U64, QString>& savePaths,
                  bool merge,
                  std::vector<RegionFile>* files,
                  RegionLayoutFailure* failure)
{
    const auto isNamed = [&savePaths](const SceneLayerRegion* region) {
        return savePaths.count(region->id) != 0;
    };

    std::map<const SceneLayerRegion*, std::size_t> weakestEntry;
    for (const StackItem& item : items) {
        if (item.region && item.region->gathers) {
            std::size_t& weakest = weakestEntry[item.region];
            weakest = std::max(weakest, item.entry);
        }
    }
    for (const std::pair<const SceneLayerRegion* const, std::size_t>& gathering : weakestEntry) {
        const std::size_t below = gathering.second + 1;
        if ((below >= fileEntries.size()) || !fileEntries[below]) {
            continue;
        }
        for (StackItem& item : items) {
            if ((item.entry == below) && isSameRegion(item.region, gathering.first->parent.get())) {
                item.region = gathering.first;
            }
        }
    }

    // The named regions around each item, outermost first, as the indices of their files' groups.
    std::map<QString, std::size_t> groupOfPath;
    std::vector<QString> groupPaths;
    std::vector<std::vector<const SceneLayerRegion*>> members;
    std::vector<std::vector<std::size_t>> chains(items.size());
    for (std::size_t i = 0; i < items.size(); ++i) {
        for (const SceneLayerRegion* region = items[i].region; region; region = region->parent.get()) {
            if (!isNamed(region)) {
                continue;
            }
            const QString& path = savePaths.find(region->id)->second;
            std::map<QString, std::size_t>::const_iterator found = groupOfPath.find(path);
            std::size_t group = groupPaths.size();
            if (found == groupOfPath.end()) {
                groupOfPath[path] = group;
                groupPaths.push_back(path);
                members.push_back(std::vector<const SceneLayerRegion*>());
            } else {
                group = found->second;
            }
            std::vector<const SceneLayerRegion*>& regions = members[group];
            if (std::none_of(regions.begin(), regions.end(), [region](const SceneLayerRegion* other) {
                    return isSameRegion(other, region);
                })) {
                if (!regions.empty() && !merge) {
                    failure->kind = RegionLayoutFailure::eKindCollision;
                    failure->path = path;
                    failure->first = regionNodeName(regions.front());
                    failure->second = regionNodeName(region);

                    return false;
                }
                regions.push_back(region);
            }
            // With merge, a region inside one naming the same file is that file, not a file in it.
            if (merge && !chains[i].empty() && (chains[i].back() == group)) {
                continue;
            }
            if (std::find(chains[i].begin(), chains[i].end(), group) != chains[i].end()) {
                failure->kind = RegionLayoutFailure::eKindNested;
                failure->path = path;
                failure->first = regionNodeName(region);

                return false;
            }
            chains[i].push_back(group);
        }
        std::reverse(chains[i].begin(), chains[i].end());
    }

    files->assign(1, RegionFile());
    std::vector<int> fileOfGroup(groupPaths.size(), -1);
    std::vector<std::size_t> landing(items.size(), 0);
    const auto nested = [&](std::size_t group) {
        failure->kind = RegionLayoutFailure::eKindNested;
        failure->path = groupPaths[group];
        failure->first = regionNodeName(members[group].front());

        return false;
    };
    std::function<bool(const std::vector<std::size_t>&, std::size_t, std::size_t)> place = [&](const std::vector<std::size_t>& elements, std::size_t depth, std::size_t file) -> bool {
        const auto head = [&](std::size_t i) {
            return (chains[i].size() > depth) ? (std::ptrdiff_t)chains[i][depth] : (std::ptrdiff_t)-1;
        };
        std::map<std::size_t, std::pair<std::size_t, std::size_t>> spans;
        for (std::size_t p = 0; p < elements.size(); ++p) {
            const std::ptrdiff_t group = head(elements[p]);
            if (group < 0) {
                continue;
            }
            if (spans.count((std::size_t)group) == 0) {
                spans[(std::size_t)group] = std::make_pair(p, p);
            } else {
                spans[(std::size_t)group].second = p;
            }
        }
        std::vector<std::size_t> order;
        for (const std::pair<const std::size_t, std::pair<std::size_t, std::size_t>>& span : spans) {
            order.push_back(span.first);
        }
        std::stable_sort(order.begin(), order.end(), [&spans](std::size_t a, std::size_t b) {
            return (spans[a].second - spans[a].first) > (spans[b].second - spans[b].first);
        });
        // The widest span first, so that a region lying inside another's span is found inside it.
        std::set<std::size_t> processed;
        std::set<std::size_t> absorbed;
        for (std::size_t group : order) {
            if (absorbed.count(group) != 0) {
                continue;
            }
            const std::pair<std::size_t, std::size_t> span = spans[group];
            for (std::size_t p = span.first; p <= span.second; ++p) {
                const std::size_t i = elements[p];
                const std::ptrdiff_t other = head(i);
                if (other == (std::ptrdiff_t)group) {
                    continue;
                }
                if (other >= 0) {
                    const std::pair<std::size_t, std::size_t> otherSpan = spans[(std::size_t)other];
                    if ((processed.count((std::size_t)other) != 0) || (otherSpan.first < span.first) || (otherSpan.second > span.second)) {
                        failure->kind = RegionLayoutFailure::eKindCrossing;
                        failure->path = groupPaths[group];
                        failure->first = regionNodeName(members[group].front());
                        failure->second = regionNodeName(members[(std::size_t)other].front());

                        return false;
                    }
                    absorbed.insert((std::size_t)other);
                }
                chains[i].insert(chains[i].begin() + depth, group);
                if (std::find(chains[i].begin() + depth + 1, chains[i].end(), group) != chains[i].end()) {
                    return nested(group);
                }
            }
            processed.insert(group);
        }

        for (std::size_t p = 0; p < elements.size();) {
            const std::ptrdiff_t group = head(elements[p]);
            if (group < 0) {
                (*files)[file].items.push_back(items[elements[p]]);
                landing[elements[p]] = file;
                ++p;
                continue;
            }
            std::vector<std::size_t> inner;
            for (; (p < elements.size()) && (head(elements[p]) == group); ++p) {
                inner.push_back(elements[p]);
            }
            if (fileOfGroup[(std::size_t)group] >= 0) {
                return nested((std::size_t)group);
            }
            const std::size_t innerFile = files->size();
            fileOfGroup[(std::size_t)group] = (int)innerFile;
            files->push_back(RegionFile());
            (*files)[innerFile].path = groupPaths[(std::size_t)group];
            StackItem sublayer;
            sublayer.file = (int)innerFile;
            (*files)[file].items.push_back(sublayer);
            if (!place(inner, depth + 1, innerFile)) {
                return false;
            }
        }

        return true;
    };
    std::vector<std::size_t> all(items.size());
    for (std::size_t i = 0; i < items.size(); ++i) {
        all[i] = i;
    }
    if (!place(all, 0, 0)) {
        return false;
    }

    std::vector<std::vector<const SceneLayerRegion*>> unnamedOf(files->size());
    std::set<U64> seenUnnamed;
    for (std::size_t i = items.size(); i-- > 0;) {
        for (const SceneLayerRegion* region = items[i].region; region && !isNamed(region); region = region->parent.get()) {
            if (seenUnnamed.insert(region->id).second) {
                unnamedOf[landing[i]].push_back(region);
            }
        }
    }
    for (std::size_t file = 0; file < files->size(); ++file) {
        SceneLayerRegionSettings settings;
        for (const SceneLayerRegion* region : unnamedOf[file]) {
            settings.mergeFrom(region->settings);
        }
        for (std::size_t group = 0; group < fileOfGroup.size(); ++group) {
            if (fileOfGroup[group] == (int)file) {
                for (std::vector<const SceneLayerRegion*>::const_reverse_iterator it = members[group].rbegin(); it != members[group].rend(); ++it) {
                    settings.mergeFrom((*it)->settings);
                }
            }
        }
        (*files)[file].settings = settings;
    }

    return true;
} // layOutRegionFiles
} // anonymous namespace

ExportPlan
planExport(const ScenePayload& scene,
           const ExportSettings& settings)
{
    ExportPlan plan;
    plan.exportMode = settings.exportMode;
    // The error plan.errors lists, the nodes it names once each, those of an equal error merged in.
    const auto addError = [&plan](const QString& message,
                                  const std::vector<ExportPlanNode>& nodes) {
        std::vector<ExportPlanError>::iterator found = std::find_if(plan.errors.begin(), plan.errors.end(), [&message](const ExportPlanError& error) {
            return error.message == message;
        });
        if (found == plan.errors.end()) {
            plan.errors.push_back(ExportPlanError { message, std::vector<ExportPlanNode>() });
            found = plan.errors.end() - 1;
        }
        for (const ExportPlanNode& node : nodes) {
            const bool listed = std::any_of(found->nodes.begin(), found->nodes.end(), [&node](const ExportPlanNode& other) {
                return other.name == node.name;
            });
            if (!node.name.empty() && !listed) {
                found->nodes.push_back(node);
            }
        }
    };
    // What the layout stops at: no file can be planned.
    const auto fail = [&plan, &addError](const QString& message,
                                         const std::vector<ExportPlanNode>& nodes) {
        addError(message, nodes);
        plan.files.clear();

        return plan;
    };

    const QFileInfo outputInfo(settings.outputPath);
    const QString outputPath = QDir::cleanPath(outputInfo.absoluteFilePath());
    const QString extension = outputInfo.suffix().toLower();
    if ((extension != QString::fromUtf8("usd")) && (extension != QString::fromUtf8("usda")) && (extension != QString::fromUtf8("usdc"))) {
        return fail(USDWrite::tr("%1 is not a USD file name: it must end in .usd, .usda or .usdc.").arg(outputPath), std::vector<ExportPlanNode>());
    }
    const QString outputDir = outputInfo.absolutePath();
    const USDWrite::ExportModeEnum exportMode = settings.exportMode;
    const bool mergeCollisions = (settings.saveCollisions == USDWrite::eSaveCollisionsMerge);
    const bool stripContext = settings.stripLayerBreaks && SceneOps::hasContext(scene);
    const SceneMetadata& metadata = scene.getMetadata();
    const double startTime = SceneOps::frameToTimeCode(scene, settings.firstFrame, settings.fps);
    const double endTime = SceneOps::frameToTimeCode(scene, settings.lastFrame, settings.fps);

    PXR_NS::TfErrorMark mark;
    // The scene's layers are read while they are flattened: no write may edit them meanwhile.
    SceneWriteBarrier::ReadScope read;
    std::shared_ptr<Layout> layout = std::make_shared<Layout>();
    layout->stripContext = stripContext;
    std::set<QString>& keep = layout->keep;
    // The scene's stack, strongest first, which entry indices count in.
    std::vector<SceneLayerEntry> sceneLayers = SceneOps::getLayers(scene);
    std::reverse(sceneLayers.begin(), sceneLayers.end());
    const auto authorsOf = [&sceneLayers](const std::set<std::size_t>& entries) {
        std::vector<ExportPlanNode> names;
        for (std::size_t entry : entries) {
            if (entry < sceneLayers.size()) {
                names.push_back(ExportPlanNode { sceneLayers[entry].author, sceneLayers[entry].authorName });
            }
        }

        return names;
    };
    const auto join = [](std::vector<ExportPlanNode> a,
                         const std::vector<ExportPlanNode>& b) {
        a.insert(a.end(), b.begin(), b.end());

        return a;
    };
    // Checked before anything is laid out, as they name files whatever the scene references.
    std::map<std::string, QString> stackPaths;
    if (!settings.stackPaths.empty()) {
        const QString outputKey = comparisonPath(outputPath);
        std::set<QString> stackKeys;
        std::set<QString> sceneFiles;
        const PXR_NS::UsdStageRefPtr composed = SceneOps::compose(scene);
        if (composed) {
            std::set<QString> used;
            collectUsedFiles(composed, &used);
            for (const QString& file : used) {
                sceneFiles.insert(comparisonPath(file));
            }
        }
        for (const std::pair<const std::string, QString>& named : settings.stackPaths) {
            const QString path = QDir::cleanPath(QDir(outputDir).absoluteFilePath(named.second));
            const QString key = comparisonPath(path);
            if (key == outputKey) {
                return fail(USDWrite::tr("%1 is the file this node writes the root layer to, and also that of a referenced layer stack: "
                                         "write the stack to another file.")
                                .arg(path),
                            std::vector<ExportPlanNode>());
            }
            if (!stackKeys.insert(key).second) {
                return fail(USDWrite::tr("Two referenced layer stacks would both be written to %1: give them different files.").arg(path), std::vector<ExportPlanNode>());
            }
            if (sceneFiles.count(key) != 0) {
                return fail(USDWrite::tr("%1 is read by the scene it would be overwritten with: write the referenced layer stack to another file.").arg(path),
                            std::vector<ExportPlanNode>());
            }
            stackPaths[named.first] = path;
        }
    }

    // The written stacks, the scene's first. Each anonymous layer a written layer references is
    // one stack, numbered among the sidecars in the order the written layers reference it, so the
    // same scene gets the same names.
    std::vector<WrittenStack>& stacks = layout->stacks;
    stacks.resize(1);
    // By stack, the scene's entries it holds; a referenced stack takes those of its referrers.
    std::vector<std::set<std::size_t>> stackEntries(1);
    // The files the context layers left out read, which the nodes reading them still need and
    // which the write must not replace with the edits after them, with the entries reading them,
    // and the layer stack of the layers written.
    std::map<QString, std::set<std::size_t>> contextFiles;
    if (stripContext) {
        std::set<std::string> seenWritten;
        for (std::size_t entry = 0; entry < sceneLayers.size(); ++entry) {
            const SceneLayerEntry& layer = sceneLayers[entry];
            if (!layer.context) {
                appendSublayerClosure(layer.layer, &seenWritten, &layout->writtenLayers);
                continue;
            }
            for (const PXR_NS::SdfLayerRefPtr& file : SceneOps::getFileLayerClosure(layer.layer)) {
                const std::string realPath = file->GetRealPath();
                if (!realPath.empty()) {
                    contextFiles[QDir::cleanPath(QString::fromStdString(realPath))].insert(entry);
                }
            }
        }
        for (const std::pair<const QString, std::set<std::size_t>>& file : contextFiles) {
            keep.insert(file.first);
        }
    }
    stacks[0].path = outputPath;
    stacks[0].tcps = metadata.timeCodesPerSecond;
    stacks[0].hasRange = true;
    stacks[0].startTime = startTime;
    stacks[0].endTime = endTime;
    std::map<std::string, std::size_t>& stackOfLayer = layout->stackOfLayer;
    std::vector<StackArc> arcs;
    WrittenSpecLocator& locator = layout->locator;
    locator.flattened = (exportMode == USDWrite::eExportModeFlattened);
    int sidecarIndex = 0;
    const auto nextSidecarPath = [&]() {
        return QDir(outputDir).filePath(QString::fromUtf8("%1_layer%2.%3").arg(outputInfo.completeBaseName()).arg(++sidecarIndex).arg(outputInfo.suffix()));
    };
    const auto flattenFailure = [&](std::size_t stack) {
        const std::string errors = takeUsdErrors(mark);

        return fail(USDWrite::tr("The scene could not be flattened%1").arg(errors.empty() ? QString::fromUtf8(".") : QString::fromUtf8(": ") + QString::fromStdString(errors)), authorsOf(stackEntries[stack]));
    };
    // The scene's own stack, strongest first, each item tagged with its entry and region, and by
    // entry, whether it reads a file. The entries hold the regions the items point to.
    std::vector<StackItem> sceneItems;
    std::vector<bool> fileEntries;
    // The stage configuration composes the files it mutes as if they were not there, which a
    // layer stack written as layers says by leaving them out. Its population mask and load rules
    // only a composed stage applies.
    const SceneLoadSetPtr stageConfig = SceneOps::getStageConfig(scene);
    const std::vector<std::string> mutedFiles = stageConfig ? stageConfig->getMutedLayers() : std::vector<std::string>();
    std::set<std::string> mutedFilesLeftOut;
    const auto isMuted = [&](const StackItem& item) {
        if (!item.external || !item.layer || !std::binary_search(mutedFiles.begin(), mutedFiles.end(), item.layer->GetIdentifier())) {
            return false;
        }
        mutedFilesLeftOut.insert(item.layer->GetIdentifier());

        return true;
    };
    for (std::size_t entry = 0; entry < sceneLayers.size(); ++entry) {
        const SceneLayerEntry& layer = sceneLayers[entry];
        fileEntries.push_back(SceneOps::isFileEntry(layer));
        if (stripContext && layer.context) {
            continue;
        }
        // As composition maps a sublayer of the root: by the ratio of their time codes per second.
        const PXR_NS::SdfLayerOffset toRoot(0., metadata.timeCodesPerSecond / layer.layer->GetTimeCodesPerSecond());
        std::vector<StackItem> entryItems;
        appendLayerStack(layer.layer, toRoot, settings.sessionLayerSamples, &entryItems);
        for (StackItem& item : entryItems) {
            if (isMuted(item)) {
                continue;
            }
            item.region = layer.region.get();
            item.entry = entry;
            sceneItems.push_back(item);
        }
    }
    const auto regionFailure = [&](const RegionLayoutFailure& failure) {
        const std::vector<ExportPlanNode> nodes { ExportPlanNode { NodeWPtr(), failure.first.toStdString() }, ExportPlanNode { NodeWPtr(), failure.second.toStdString() } };
        switch (failure.kind) {
        case RegionLayoutFailure::eKindCollision:
            return fail(USDWrite::tr("%1 and %2 both save their layers to %3: give them different Save Paths, or set Save Collisions "
                                     "to Merge Into One File.")
                            .arg(failure.first)
                            .arg(failure.second)
                            .arg(failure.path),
                        nodes);
        case RegionLayoutFailure::eKindCrossing:
            return fail(USDWrite::tr("The layers %1 saves to %2 and those of %3 interleave in the layer stack, so neither file can hold "
                                     "its layers without changing their strength: give them the same Save Path and set Save Collisions "
                                     "to Merge Into One File, or configure the layers before they meet.")
                            .arg(failure.first)
                            .arg(failure.path)
                            .arg(failure.second),
                        nodes);
        case RegionLayoutFailure::eKindNested:
        case RegionLayoutFailure::eKindNone:
            break;
        }

        return fail(USDWrite::tr("The layers %1 saves to %2 would be written at two places of the layer stack, one inside the other: "
                                 "give the regions different Save Paths.")
                        .arg(failure.first)
                        .arg(failure.path),
                    nodes);
    };
    // Adds to stacks, at the end, each anonymous layer that layer of stack i references and is not
    // yet written, with a sidecar path when sidecar is set, and to arcs, the references. Returns
    // the arc to a referenced layer that no longer exists, if one does, with an empty identifier
    // otherwise.
    const auto addReferencedStacks = [&](const PXR_NS::SdfLayerRefPtr& layer,
                                         std::size_t i,
                                         bool sidecar) -> AnonymousArc {
        for (const AnonymousArc& arc : anonymousArcs(layer)) {
            std::map<std::string, std::size_t>::const_iterator found = stackOfLayer.find(arc.identifier);
            std::size_t to = 0;
            if (found != stackOfLayer.end()) {
                to = found->second;
            } else {
                const PXR_NS::SdfLayerHandle referenced = PXR_NS::SdfLayer::Find(arc.identifier);
                if (!referenced) {
                    return arc;
                }
                to = stacks.size();
                stackOfLayer[arc.identifier] = to;
                WrittenStack stack;
                stack.source = PXR_NS::SdfLayerRefPtr(referenced);
                const std::map<std::string, QString>::const_iterator named = stackPaths.find(arc.identifier);
                if (sidecar && (named != stackPaths.end())) {
                    stack.path = named->second;
                    stack.named = true;
                    keep.insert(named->second);
                } else if (sidecar) {
                    stack.path = nextSidecarPath();
                }
                stack.tcps = sampledContent(referenced, settings.sessionLayerSamples)->GetTimeCodesPerSecond();
                stacks.push_back(stack);
                stackEntries.push_back(std::set<std::size_t>());
            }
            stackEntries[to].insert(stackEntries[i].begin(), stackEntries[i].end());
            // As composition maps a reference: its offset, then the scale between the two layers'
            // time codes per second.
            arcs.push_back(StackArc { i, to, arc.offset * PXR_NS::SdfLayerOffset(0., stacks[i].tcps / stacks[to].tcps) });
        }

        return AnonymousArc();
    };
    const auto missingLayer = [&](const AnonymousArc& arc,
                                  std::size_t stack) {
        return fail(USDWrite::tr("The scene refers to the layer %1 from %2, which no longer exists.")
                        .arg(QString::fromStdString(arc.identifier), QString::fromStdString(arc.holder.GetString())),
                    authorsOf(stackEntries[stack]));
    };
    const PXR_NS::VtDictionary sceneVariables = SceneOps::getExpressionVariables(SceneOps::getExplicitMetadata(scene));
    // Composition gives the referencing scene's variables priority over the referenced layer's.
    const auto variablesOf = [&sceneVariables](const WrittenStack& stack) {
        return stack.source ? PXR_NS::VtDictionaryOver(sceneVariables, stack.source->GetExpressionVariables()) : sceneVariables;
    };
    if ((exportMode == USDWrite::eExportModeFlattened) && stripContext) {
        // Composed without the context, the written layers' list ops, variant selections and arcs
        // to context prims would compose to nothing: their layer stack is flattened, which keeps
        // them as authored, and only the stacks they reference are baked in.
        std::vector<StackItem> items;
        std::set<std::pair<std::string, std::pair<double, double>>> seenFiles;
        for (std::size_t entry = 0; entry < sceneLayers.size(); ++entry) {
            const SceneLayerEntry& layer = sceneLayers[entry];
            if (layer.context) {
                continue;
            }
            stackEntries[0].insert(entry);
            const PXR_NS::SdfLayerOffset toRoot(0., metadata.timeCodesPerSecond / layer.layer->GetTimeCodesPerSecond());
            std::vector<StackItem> entryItems;
            appendLayerStack(layer.layer, toRoot, settings.sessionLayerSamples, &entryItems);
            for (const StackItem& item : entryItems) {
                if (isMuted(item)) {
                    continue;
                }
                // A file read twice the same way composes where it is strongest.
                if (item.external && !seenFiles.insert(std::make_pair(item.layer->GetIdentifier(), std::make_pair(item.toRoot.GetOffset(), item.toRoot.GetScale()))).second) {
                    continue;
                }
                items.push_back(item);
            }
        }
        std::set<QString> usedFiles;
        stacks[0].layout.output = items.empty() ? PXR_NS::SdfLayer::CreateAnonymous("natron-usdwrite") : flattenRun(items, metadata.timeCodesPerSecond, sceneVariables, &usedFiles);
        if (!stacks[0].layout.output || !bakeAnonymousArcs(stacks[0].layout.output, sceneVariables, settings.sessionLayerSamples, &usedFiles)) {
            return flattenFailure(0);
        }
        // The flattened file holds what these files author, but the nodes reading them, a USDRead
        // of one, still need them.
        keep.insert(usedFiles.begin(), usedFiles.end());
    } else if (exportMode == USDWrite::eExportModeFlattened) {
        for (std::size_t entry = 0; entry < sceneLayers.size(); ++entry) {
            stackEntries[0].insert(entry);
        }
        PXR_NS::UsdStageRefPtr stage = SceneOps::compose(scene);
        if (stage && !settings.sessionLayerSamples.empty()) {
            std::map<std::string, PXR_NS::SdfLayerRefPtr> copies;
            const PXR_NS::SdfLayerRefPtr root = stage->GetRootLayer();
            const PXR_NS::SdfLayerRefPtr sampledRoot = withSamples(root, settings.sessionLayerSamples, &copies);
            if (get_pointer(sampledRoot) != get_pointer(root)) {
                stage = SceneOps::openStage(sampledRoot);
            }
        }
        stacks[0].layout.output = stage ? stage->Flatten(false) : PXR_NS::SdfLayerRefPtr();
        if (!stacks[0].layout.output) {
            return flattenFailure(0);
        }
        // The flattened file holds what these files author, but the nodes reading them, a USDRead
        // of one, still need them.
        std::set<QString> usedFiles;
        collectUsedFiles(stage, &usedFiles);
        keep.insert(usedFiles.begin(), usedFiles.end());
    } else if (exportMode == USDWrite::eExportModeFlattenLayers) {
        for (const StackItem& item : sceneItems) {
            stackEntries[0].insert(item.entry);
        }
        // Regions are not written, but their metadata goes to the one file, as that of a region
        // with no Save Path does.
        std::vector<RegionFile> files;
        RegionLayoutFailure failure;
        if (!layOutRegionFiles(sceneItems, fileEntries, std::map<U64, QString>(), false, &files, &failure)) {
            return regionFailure(failure);
        }
        stacks[0].settings = files[0].settings;
        for (std::size_t i = 0; i < stacks.size(); ++i) {
            std::vector<StackItem> stackItems;
            if (i == 0) {
                stackItems = sceneItems;
            } else {
                appendLayerStack(stacks[i].source, PXR_NS::SdfLayerOffset(), settings.sessionLayerSamples, &stackItems);
            }
            std::vector<StackItem> items;
            std::set<std::pair<std::string, std::pair<double, double>>> seenFiles;
            std::set<std::string> seenFileLayers;
            for (const StackItem& item : stackItems) {
                if (!item.external) {
                    locator.stacksOfLayer[item.source].push_back(i);
                    items.push_back(item);
                    continue;
                }
                // A file read twice the same way composes where it is strongest.
                if (!seenFiles.insert(std::make_pair(item.layer->GetIdentifier(), std::make_pair(item.toRoot.GetOffset(), item.toRoot.GetScale()))).second) {
                    continue;
                }
                std::vector<PXR_NS::SdfLayerRefPtr> closure;
                appendSublayerClosure(item.layer, &seenFileLayers, &closure);
                for (const PXR_NS::SdfLayerRefPtr& file : closure) {
                    locator.stacksOfLayer[file->GetIdentifier()].push_back(i);
                }
                items.push_back(item);
            }
            std::set<QString> usedFiles;
            stacks[i].layout.output = items.empty() ? PXR_NS::SdfLayer::CreateAnonymous("natron-usdwrite") : flattenRun(items, stacks[i].tcps, variablesOf(stacks[i]), &usedFiles);
            if (!stacks[i].layout.output) {
                return flattenFailure(i);
            }
            // The file holds what these files author, but the nodes reading them, a USDRead of
            // one, still need them.
            keep.insert(usedFiles.begin(), usedFiles.end());
            const AnonymousArc missing = addReferencedStacks(stacks[i].layout.output, i, false);
            if (!missing.identifier.empty()) {
                return missingLayer(missing, i);
            }
        }
        propagateRanges(arcs, &stacks);
    } else {
        std::map<U64, QString> savePaths;
        // By comparison path, the spelling of the first region saving there, which aliases of it
        // share so that they are one file.
        std::map<QString, QString> savePathOfKey;
        const QString outputKey = comparisonPath(outputPath);
        const QString outputDirKey = comparisonPath(outputDir);
        const QRegularExpression sidecarName = sidecarNamePattern(outputInfo);
        std::set<QString> sceneFiles;
        bool sceneFilesKnown = false;
        for (const StackItem& item : sceneItems) {
            for (const SceneLayerRegion* region = item.region; region; region = region->parent.get()) {
                if (region->settings.savePath.empty() || (savePaths.count(region->id) != 0)) {
                    continue;
                }
                // As File is: the project's path variables, then the view and frame patterns, of
                // the first frame.
                std::string pattern = region->settings.savePath;
                Project::expandVariable(settings.env, pattern);
                const QString name = QString::fromStdString(SequenceParsing::generateFileNameFromPattern(pattern, settings.views, settings.firstFrame, (int)settings.view));
                const QString path = QDir::cleanPath(QDir(outputDir).absoluteFilePath(name));
                const QString node = regionNodeName(region);
                const std::vector<ExportPlanNode> nodes(1, ExportPlanNode { NodeWPtr(), node.toStdString() });
                const QString suffix = QFileInfo(path).suffix().toLower();
                if ((suffix != QString::fromUtf8("usd")) && (suffix != QString::fromUtf8("usda")) && (suffix != QString::fromUtf8("usdc"))) {
                    return fail(USDWrite::tr("The Save Path of %1, %2, is not a USD file name: it must end in .usd, .usda or .usdc.").arg(node).arg(path), nodes);
                }
                const QString key = comparisonPath(path);
                if (key == outputKey) {
                    return fail(USDWrite::tr("The Save Path of %1 is %2, which this node writes the root layer to: save the region to another file.").arg(node).arg(path), nodes);
                }
                // The sweep of stale sidecars would remove the file once the region is gone.
                if ((comparisonPath(QFileInfo(path).absolutePath()) == outputDirKey) && sidecarName.match(QFileInfo(path).fileName()).hasMatch()) {
                    return fail(USDWrite::tr("The Save Path of %1, %2, has the name this node gives its sidecar files: save the region to another file.").arg(node).arg(path), nodes);
                }
                if (!sceneFilesKnown) {
                    const PXR_NS::UsdStageRefPtr composed = SceneOps::compose(scene);
                    if (composed) {
                        std::set<QString> used;
                        collectUsedFiles(composed, &used);
                        for (const QString& file : used) {
                            sceneFiles.insert(comparisonPath(file));
                        }
                    }
                    sceneFilesKnown = true;
                }
                if (sceneFiles.count(key) != 0) {
                    return fail(USDWrite::tr("The Save Path of %1, %2, is read by the scene it would be overwritten with: save the region to another file.").arg(node).arg(path), nodes);
                }
                savePaths[region->id] = savePathOfKey.insert(std::make_pair(key, path)).first->second;
            }
        }
        std::vector<RegionFile> files;
        RegionLayoutFailure failure;
        if (!layOutRegionFiles(sceneItems, fileEntries, savePaths, mergeCollisions, &files, &failure)) {
            return regionFailure(failure);
        }
        stacks[0].items = files[0].items;
        stacks[0].settings = files[0].settings;
        for (std::size_t f = 1; f < files.size(); ++f) {
            WrittenStack stack;
            stack.path = files[f].path;
            stack.tcps = metadata.timeCodesPerSecond;
            stack.hasRange = true;
            stack.startTime = startTime;
            stack.endTime = endTime;
            stack.region = true;
            stack.items = files[f].items;
            stack.settings = files[f].settings;
            stacks.push_back(stack);
            stackEntries.push_back(std::set<std::size_t>());
        }
        for (std::size_t i = 0; i < stacks.size(); ++i) {
            for (const StackItem& item : stacks[i].items) {
                if (item.file < 0) {
                    stackEntries[i].insert(item.entry);
                }
            }
        }
        for (std::size_t i = 0; i < stacks.size(); ++i) {
            std::vector<StackItem> items;
            if ((i == 0) || stacks[i].region) {
                items = stacks[i].items;
            } else {
                appendLayerStack(stacks[i].source, PXR_NS::SdfLayerOffset(), settings.sessionLayerSamples, &items);
            }
            for (const StackItem& item : items) {
                if (!item.external && (item.file < 0)) {
                    locator.stacksOfLayer[item.source].push_back(i);
                }
            }
            StackLayout stackLayout;
            if (!layOutStack(items, stacks[i].tcps, variablesOf(stacks[i]), &stackLayout)) {
                return flattenFailure(i);
            }
            std::vector<PXR_NS::SdfLayerRefPtr> layers(1, stackLayout.output);
            std::vector<QString> runPaths;
            for (const StackItem& item : stackLayout.sublayers) {
                const bool run = !item.external && (item.file < 0);
                runPaths.push_back(run ? nextSidecarPath() : QString());
                if (run) {
                    layers.push_back(item.layer);
                }
            }
            stacks[i].layout = stackLayout;
            stacks[i].runPaths = runPaths;

            for (const PXR_NS::SdfLayerRefPtr& layer : layers) {
                const AnonymousArc missing = addReferencedStacks(layer, i, true);
                if (!missing.identifier.empty()) {
                    return missingLayer(missing, i);
                }
            }
        }
        propagateRanges(arcs, &stacks);
    }
    // A stack referenced from one laid out after it holds that one's entries too.
    for (bool grew = true; grew;) {
        grew = false;
        for (const StackArc& arc : arcs) {
            const std::size_t before = stackEntries[arc.to].size();
            stackEntries[arc.to].insert(stackEntries[arc.from].begin(), stackEntries[arc.from].end());
            grew = grew || (stackEntries[arc.to].size() != before);
        }
    }

    // The files in the order the write lays them out, each with the entries it holds.
    std::vector<std::set<std::size_t>> fileEntrySets;
    const auto addFile = [&](const QString& path,
                             const std::set<std::size_t>& entries,
                             const std::vector<std::string>& externalSublayers) -> ExportPlanFile& {
        ExportPlanFile file;
        file.path = path;
        for (std::size_t entry : entries) {
            file.entries.push_back(sceneLayers[entry]);
        }
        file.externalSublayers = externalSublayers;
        plan.files.push_back(file);
        fileEntrySets.push_back(entries);

        return plan.files.back();
    };
    if (exportMode == USDWrite::eExportModeFlattenLayers) {
        // Referenced stacks are copied into the one file.
        addFile(stacks[0].path, stackEntries[0], std::vector<std::string>());
    } else {
        for (std::size_t i = 0; i < stacks.size(); ++i) {
            const WrittenStack& stack = stacks[i];
            // Only the scene's stack in layered mode tracks its entries by run.
            const bool byRun = (exportMode == USDWrite::eExportModeLayered) && !stack.source;
            const auto entriesOf = [&](const std::vector<std::size_t>& run) {
                return byRun ? std::set<std::size_t>(run.begin(), run.end()) : stackEntries[i];
            };
            std::vector<std::string> externalSublayers;
            for (const StackItem& item : stack.layout.sublayers) {
                if (item.external && (item.file < 0)) {
                    externalSublayers.push_back(item.layer->GetIdentifier());
                }
            }
            ExportPlanFile& output = addFile(stack.path, entriesOf(stack.layout.outputEntries), externalSublayers);
            if (stack.source) {
                output.referenced = stack.source;
                output.referencedLayers = stack.layout.outputSources;
            }
            for (std::size_t s = 0; s < stack.layout.sublayers.size(); ++s) {
                const StackItem& item = stack.layout.sublayers[s];
                if (!item.external && (item.file < 0)) {
                    ExportPlanFile& run = addFile(stack.runPaths[s], entriesOf(stack.layout.sublayerEntries[s]), std::vector<std::string>());
                    if (stack.source) {
                        run.referenced = stack.source;
                        run.referencedLayers = stack.layout.sublayerSources[s];
                    }
                }
            }
        }
    }
    for (std::size_t i = 0; i < stacks.size(); ++i) {
        const WrittenStack& stack = stacks[i];
        for (const StackItem& item : stack.layout.sublayers) {
            if (!item.external || (item.file >= 0)) {
                continue;
            }
            const QString realPath = QDir::cleanPath(QString::fromStdString(item.layer->GetRealPath()));
            keep.insert(realPath);
            const QString realKey = comparisonPath(realPath);
            const std::vector<ExportPlanNode> readers = stack.source ? authorsOf(stackEntries[i]) : authorsOf(std::set<std::size_t> { item.entry });
            for (std::size_t f = 0; f < plan.files.size(); ++f) {
                if (realKey == comparisonPath(plan.files[f].path)) {
                    addError(USDWrite::tr("%1 is read by the scene it would be overwritten with: write to another file, or use Flattened mode.").arg(plan.files[f].path),
                             join(readers, authorsOf(fileEntrySets[f])));
                }
            }
        }
    }
    std::map<QString, std::size_t> fileOfKey;
    std::map<QString, std::set<std::size_t>> contextReaders;
    for (const std::pair<const QString, std::set<std::size_t>>& file : contextFiles) {
        contextReaders[comparisonPath(file.first)].insert(file.second.begin(), file.second.end());
    }
    for (std::size_t f = 0; f < plan.files.size(); ++f) {
        const QString& path = plan.files[f].path;
        const QString key = comparisonPath(path);
        const std::pair<std::map<QString, std::size_t>::iterator, bool> inserted = fileOfKey.insert(std::make_pair(key, f));
        if (!inserted.second) {
            addError(USDWrite::tr("%1 would be written twice by this node: give the layer regions saving to it different Save Paths.").arg(path),
                     join(authorsOf(fileEntrySets[inserted.first->second]), authorsOf(fileEntrySets[f])));
            continue;
        }
        const std::map<QString, std::set<std::size_t>>::const_iterator context = contextReaders.find(key);
        if (context != contextReaders.end()) {
            addError(USDWrite::tr("%1 is read above a USDLayerBreak, so it would be overwritten with only the edits after the break: write to another file.").arg(path),
                     join(authorsOf(context->second), authorsOf(fileEntrySets[f])));
        }
    }
    const bool composedWrite = (exportMode == USDWrite::eExportModeFlattened) && !stripContext;
    if (stageConfig && !composedWrite) {
        if (stageConfig->hasPopulationMask() || !stageConfig->getEntries().empty()) {
            plan.warnings.push_back(USDWrite::tr("The scene's stage configuration limits the prims populated or the payloads loaded, "
                                                 "which a file written as layers cannot hold: it holds every prim and payload. Write "
                                                 "Flattened to keep only what the configured stage composes."));
        }
        if (!mutedFilesLeftOut.empty()) {
            QStringList files;
            for (const std::string& file : mutedFilesLeftOut) {
                files.push_back(QString::fromStdString(file));
            }
            plan.warnings.push_back(USDWrite::tr("The stage configuration mutes %1, so the file leaves it out of its layers.").arg(files.join(QString::fromUtf8(", "))));
        }
    }
    plan.layout = layout;

    return plan;
} // planExport

namespace {
// Appends layer, when it lives only in the session, and the session layers its sublayers bring in
// to *layers, each once. A file layer is read, not written, so neither it nor what it sublayers is walked.
void
appendAnonymousClosure(const PXR_NS::SdfLayerRefPtr& layer,
                       std::set<std::string>* seen,
                       std::vector<PXR_NS::SdfLayerRefPtr>* layers)
{
    if (!SceneOps::isSessionLayer(layer) || !seen->insert(layer->GetIdentifier()).second) {
        return;
    }
    layers->push_back(layer);
    for (const std::string& path : layer->GetSubLayerPaths()) {
        if (SceneOps::isSessionLayerIdentifier(path)) {
            appendAnonymousClosure(PXR_NS::SdfLayer::Find(path), seen, layers);
        }
    }
}

std::vector<PXR_NS::SdfLayerRefPtr>
anonymousClosure(const PXR_NS::SdfLayerRefPtr& layer)
{
    std::vector<PXR_NS::SdfLayerRefPtr> layers;
    std::set<std::string> seen;
    appendAnonymousClosure(layer, &seen, &layers);

    return layers;
}

// layer and every layer its sublayers bring in, read files included, each once.
std::vector<PXR_NS::SdfLayerRefPtr>
sublayerClosure(const PXR_NS::SdfLayerRefPtr& layer)
{
    std::vector<PXR_NS::SdfLayerRefPtr> layers;
    std::set<std::string> seen;
    UsdExportLayout::appendSublayerClosure(layer, &seen, &layers);

    return layers;
}

/**
 * @brief The layers whose prims an entry's row specs come from: a written entry's own when the
 * files it reads stay external sublayers; all it brings in, read files included, when the export
 * flattens them in (flattensFiles) or the entry is context, nothing of it written and its prims
 * greyed.
 **/
std::vector<PXR_NS::SdfLayerRefPtr>
describedClosure(const PXR_NS::SdfLayerRefPtr& layer,
                 bool written,
                 bool flattensFiles)
{
    if (written && !flattensFiles) {
        return anonymousClosure(layer);
    }

    return sublayerClosure(layer);
}

// Where a spec path of a described layer lands in the written file; empty for one written nowhere.
typedef std::function<PXR_NS::SdfPath(const PXR_NS::SdfPath&)> SpecPlacement;

/**
 * @brief Maps the identifier of each stack layer the dependencies of entries hold, and of those
 * of the payloads such layers sublayer, to that payload: the stack a written layer referencing
 * the stack layer brings in. A dependency's layers and stacks pair up by index.
 **/
void
collectReferencedPayloads(const std::vector<SceneLayerEntry>& entries,
                          std::map<std::string, ScenePayload>* payloads)
{
    for (const SceneLayerEntry& entry : entries) {
        if (!entry.dependencies) {
            continue;
        }
        const SceneLayerDependencies& dependencies = *entry.dependencies;
        for (std::size_t i = 0; (i < dependencies.layers.size()) && (i < dependencies.stacks.size()); ++i) {
            if (dependencies.layers[i] && payloads->insert(std::make_pair(dependencies.layers[i]->GetIdentifier(), dependencies.stacks[i])).second) {
                collectReferencedPayloads(SceneOps::getLayers(dependencies.stacks[i]), payloads);
            }
        }
    }
}

/**
 * @brief Adds to *rows what layers author, by author, written to files, each prim at the path
 * place gives it, or its own without one.
 **/
void
describeLayers(const std::vector<PXR_NS::SdfLayerRefPtr>& layers,
               const NodeWPtr& author,
               const std::string& authorName,
               const std::vector<QString>& files,
               std::map<PXR_NS::SdfPath, ExportPreviewRow>* rows,
               const SpecPlacement& place = SpecPlacement())
{
    // A prim's specifier in these layers: def when any of its specs defines it.
    std::map<PXR_NS::SdfPath, PXR_NS::SdfSpecifier> specifiers;
    for (const PXR_NS::SdfLayerRefPtr& layer : layers) {
        for (const PXR_NS::SdfPath& specPath : primSpecPaths(layer)) {
            const PXR_NS::SdfPrimSpecHandle spec = layer->GetPrimAtPath(specPath);
            if (!spec) {
                continue;
            }
            const PXR_NS::SdfPath path = place ? place(specPath.StripAllVariantSelections()) : specPath.StripAllVariantSelections();
            if (path.IsEmpty()) {
                continue;
            }
            const std::pair<std::map<PXR_NS::SdfPath, PXR_NS::SdfSpecifier>::iterator, bool> inserted = specifiers.insert(std::make_pair(path, spec->GetSpecifier()));
            if (!inserted.second && (spec->GetSpecifier() == PXR_NS::SdfSpecifierDef)) {
                inserted.first->second = PXR_NS::SdfSpecifierDef;
            }
        }
    }
    for (const std::pair<const PXR_NS::SdfPath, PXR_NS::SdfSpecifier>& authored : specifiers) {
        if (authored.first.IsAbsoluteRootPath()) {
            continue;
        }
        ExportPreviewRow& row = (*rows)[authored.first];
        row.path = authored.first;
        ExportPreviewSpec spec;
        spec.author = author;
        spec.authorName = authorName;
        spec.files = files;
        spec.specifier = authored.second;
        row.specs.push_back(spec);
    }
}

// What the flatten modes add to a description: the files they flatten in, and the rows.
struct FlattenedDescription {
    // The output file, which holds every written spec.
    std::vector<QString> files;
    // The stacks of anonymous layers the dependencies name, by the identifier of the layer.
    const std::map<std::string, ScenePayload>* payloads = nullptr;
    std::map<PXR_NS::SdfPath, ExportPreviewRow>* rows = nullptr;
    std::set<std::string>* seenFiles = nullptr;
    std::vector<std::string>* flattenedFiles = nullptr;
    const std::function<bool()>* cancelled = nullptr;

    // Describes layers, which the output holds, and lists the files among them.
    void describe(const std::vector<PXR_NS::SdfLayerRefPtr>& layers,
                  const NodeWPtr& author,
                  const std::string& authorName,
                  const SpecPlacement& place) const
    {
        for (const PXR_NS::SdfLayerRefPtr& layer : layers) {
            if (layer && !SceneOps::isSessionLayer(layer) && seenFiles->insert(layer->GetIdentifier()).second) {
                flattenedFiles->push_back(layer->GetIdentifier());
            }
        }
        describeLayers(layers, author, authorName, files, rows, place);
    }
};

/**
 * @brief Describes the stack of each anonymous layer that layers, placed by place, reference or
 * load as a payload, where Flattened mode bakes it: the prim the arc names, or the stack's default
 * prim, and what lies under it, at the prim holding the arc. The stack's own layers stand as its
 * authors when a dependency names it, the referrer, author, otherwise. Those layers' own arcs are
 * baked in turn; chain holds the stacks being baked, which an arc back to one skips.
 **/
void
describeBakedArcs(const std::vector<PXR_NS::SdfLayerRefPtr>& layers,
                  const SpecPlacement& place,
                  const NodeWPtr& author,
                  const std::string& authorName,
                  const FlattenedDescription& description,
                  std::vector<std::string>* chain)
{
    for (const PXR_NS::SdfLayerRefPtr& layer : layers) {
        for (const AnonymousArc& arc : anonymousArcs(layer)) {
            if ((*description.cancelled)() || (std::find(chain->begin(), chain->end(), arc.identifier) != chain->end())) {
                continue;
            }
            const PXR_NS::SdfLayerHandle referenced = PXR_NS::SdfLayer::Find(arc.identifier);
            if (!referenced) {
                continue;
            }
            const PXR_NS::SdfPath target = !arc.primPath.IsEmpty() ? arc.primPath
                                                                   : (referenced->HasDefaultPrim() ? PXR_NS::SdfPath::AbsoluteRootPath().AppendChild(referenced->GetDefaultPrim()) : PXR_NS::SdfPath());
            const PXR_NS::SdfPath holder = place ? place(arc.holder.StripAllVariantSelections()) : arc.holder.StripAllVariantSelections();
            if (target.IsEmpty() || holder.IsEmpty()) {
                continue;
            }
            const SpecPlacement baked = [target, holder](const PXR_NS::SdfPath& path) {
                return path.HasPrefix(target) ? path.ReplacePrefix(target, holder) : PXR_NS::SdfPath();
            };
            chain->push_back(arc.identifier);
            const std::map<std::string, ScenePayload>::const_iterator payload = description.payloads->find(arc.identifier);
            if (payload == description.payloads->end()) {
                const std::vector<PXR_NS::SdfLayerRefPtr> stack = sublayerClosure(PXR_NS::SdfLayerRefPtr(referenced));
                description.describe(stack, author, authorName, baked);
                describeBakedArcs(stack, baked, author, authorName, description, chain);
            } else {
                std::vector<SceneLayerEntry> entries = SceneOps::getLayers(payload->second);
                std::reverse(entries.begin(), entries.end());
                for (const SceneLayerEntry& entry : entries) {
                    const std::vector<PXR_NS::SdfLayerRefPtr> stack = sublayerClosure(entry.layer);
                    description.describe(stack, entry.author, entry.authorName, baked);
                    describeBakedArcs(stack, baked, entry.author, entry.authorName, description, chain);
                }
            }
            chain->pop_back();
        }
    }
} // describeBakedArcs
} // anonymous namespace

ExportPreview
describeExport(const ScenePayload& scene,
               const ExportPlan& plan,
               const std::atomic<bool>* cancel)
{
    ExportPreview preview;
    std::set<std::string> seenExternal;
    for (const ExportPlanFile& file : plan.files) {
        for (const std::string& external : file.externalSublayers) {
            if (seenExternal.insert(external).second) {
                preview.externalFiles.push_back(external);
            }
        }
    }
    const auto cancelled = [&preview, cancel]() {
        preview.cancelled = preview.cancelled || (cancel && cancel->load());

        return preview.cancelled;
    };

    SceneWriteBarrier::ReadScope read;
    std::vector<SceneLayerEntry> entries = SceneOps::getLayers(scene);
    std::reverse(entries.begin(), entries.end());
    std::map<PXR_NS::SdfPath, ExportPreviewRow> rows;
    const bool flattened = (plan.exportMode == USDWrite::eExportModeFlattened);
    const bool flattenLayers = (plan.exportMode == USDWrite::eExportModeFlattenLayers);
    std::map<std::string, ScenePayload> referencedPayloads;
    if (flattened || flattenLayers) {
        collectReferencedPayloads(entries, &referencedPayloads);
    }
    const std::function<bool()> cancelledFunc = cancelled;
    FlattenedDescription flattenedDescription;
    if (!plan.files.empty()) {
        flattenedDescription.files.push_back(plan.files.front().path);
    }
    flattenedDescription.payloads = &referencedPayloads;
    flattenedDescription.rows = &rows;
    flattenedDescription.seenFiles = &seenExternal;
    flattenedDescription.flattenedFiles = &preview.externalFiles;
    flattenedDescription.cancelled = &cancelledFunc;
    for (const SceneLayerEntry& entry : entries) {
        if (cancelled()) {
            break;
        }
        std::vector<QString> files;
        for (const ExportPlanFile& file : plan.files) {
            // A referenced stack's files hold what its own layers author, not its referrers'.
            if (file.referenced) {
                continue;
            }
            const bool holds = std::any_of(file.entries.begin(), file.entries.end(), [&entry](const SceneLayerEntry& held) {
                return held.layer == entry.layer;
            });
            if (holds) {
                files.push_back(file.path);
            }
        }
        const bool written = !files.empty();
        const std::vector<PXR_NS::SdfLayerRefPtr> layers = describedClosure(entry.layer, written, flattened || flattenLayers);
        if (written && (flattened || flattenLayers)) {
            flattenedDescription.describe(layers, entry.author, entry.authorName, SpecPlacement());
        } else {
            describeLayers(layers, entry.author, entry.authorName, files, &rows);
        }
        if (written && flattened) {
            std::vector<std::string> chain;
            describeBakedArcs(layers, SpecPlacement(), entry.author, entry.authorName, flattenedDescription, &chain);
        }
    }

    // Flatten Layers copies each referenced stack, flattened with the files it reads, under its
    // class in the one file.
    if (flattenLayers && plan.layout) {
        for (const std::pair<const std::string, std::size_t>& stack : plan.layout->stackOfLayer) {
            if (cancelled()) {
                break;
            }
            const PXR_NS::SdfLayerRefPtr source = (stack.second < plan.layout->stacks.size()) ? plan.layout->stacks[stack.second].source : PXR_NS::SdfLayerRefPtr();
            if (!source) {
                continue;
            }
            const PXR_NS::SdfPath prefix = inlinedStackPrefix(stack.second);
            const SpecPlacement inlined = [prefix](const PXR_NS::SdfPath& path) {
                return rerootedPath(path, prefix);
            };
            const std::map<std::string, ScenePayload>::const_iterator payload = referencedPayloads.find(stack.first);
            if (payload == referencedPayloads.end()) {
                // A stack no dependency names: no node stands as its author.
                flattenedDescription.describe(sublayerClosure(source), NodeWPtr(), std::string(), inlined);
                continue;
            }
            std::vector<SceneLayerEntry> stackEntries = SceneOps::getLayers(payload->second);
            std::reverse(stackEntries.begin(), stackEntries.end());
            for (const SceneLayerEntry& entry : stackEntries) {
                flattenedDescription.describe(sublayerClosure(entry.layer), entry.author, entry.authorName, inlined);
            }
        }
    }

    // The referenced stacks written to files of their own, in the order the write lays them out.
    std::vector<std::string> referencedOrder;
    std::map<std::string, std::vector<const ExportPlanFile*>> filesOfReferenced;
    for (const ExportPlanFile& file : plan.files) {
        if (!file.referenced) {
            continue;
        }
        std::vector<const ExportPlanFile*>& files = filesOfReferenced[file.referenced->GetIdentifier()];
        if (files.empty()) {
            referencedOrder.push_back(file.referenced->GetIdentifier());
        }
        files.push_back(&file);
    }
    if (!referencedOrder.empty() && referencedPayloads.empty()) {
        collectReferencedPayloads(entries, &referencedPayloads);
    }
    for (const std::string& referenced : referencedOrder) {
        if (cancelled()) {
            break;
        }
        const std::vector<const ExportPlanFile*>& stackFiles = filesOfReferenced[referenced];
        const auto filesHolding = [&stackFiles](const std::vector<PXR_NS::SdfLayerRefPtr>& layers) {
            std::vector<QString> files;
            for (const ExportPlanFile* file : stackFiles) {
                const bool holds = std::any_of(layers.begin(), layers.end(), [file](const PXR_NS::SdfLayerRefPtr& layer) {
                    return std::find(file->referencedLayers.begin(), file->referencedLayers.end(), layer->GetIdentifier()) != file->referencedLayers.end();
                });
                if (holds) {
                    files.push_back(file->path);
                }
            }

            return files;
        };
        const std::map<std::string, ScenePayload>::const_iterator payload = referencedPayloads.find(referenced);
        if (payload == referencedPayloads.end()) {
            // A stack no dependency names: its referrers stand as its authors.
            const std::vector<PXR_NS::SdfLayerRefPtr> layers = anonymousClosure(stackFiles.front()->referenced);
            const std::vector<QString> files = filesHolding(layers);
            for (const SceneLayerEntry& referrer : stackFiles.front()->entries) {
                describeLayers(layers, referrer.author, referrer.authorName, files, &rows);
            }
            if (stackFiles.front()->entries.empty()) {
                describeLayers(layers, NodeWPtr(), std::string(), files, &rows);
            }
            continue;
        }
        std::vector<SceneLayerEntry> stackEntries = SceneOps::getLayers(payload->second);
        std::reverse(stackEntries.begin(), stackEntries.end());
        for (const SceneLayerEntry& entry : stackEntries) {
            if (cancelled()) {
                break;
            }
            const std::vector<PXR_NS::SdfLayerRefPtr> layers = anonymousClosure(entry.layer);
            describeLayers(layers, entry.author, entry.authorName, filesHolding(layers), &rows);
        }
    }

    for (std::pair<const PXR_NS::SdfPath, ExportPreviewRow>& item : rows) {
        ExportPreviewRow& row = item.second;
        bool written = false;
        bool writtenDef = false;
        bool anyDef = false;
        for (const ExportPreviewSpec& spec : row.specs) {
            const bool def = (spec.specifier == PXR_NS::SdfSpecifierDef);
            anyDef = anyDef || def;
            if (spec.files.empty()) {
                continue;
            }
            written = true;
            writtenDef = writtenDef || def;
            for (const QString& file : spec.files) {
                if (std::find(row.files.begin(), row.files.end(), file) == row.files.end()) {
                    row.files.push_back(file);
                }
            }
        }
        row.contextOnly = !written;
        row.specifier = (written ? writtenDef : anyDef) ? PXR_NS::SdfSpecifierDef : PXR_NS::SdfSpecifierOver;
        preview.rows.push_back(row);
    }

    return preview;
} // describeExport

NATRON_NAMESPACE_EXIT
