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

#include "ScenePrimInspector.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <condition_variable>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <QAbstractTableModel>
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QColor>
#include <QComboBox>
#include <QDialog>
#include <QDynamicPropertyChangeEvent>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QFont>
#include <QFontDatabase>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QLabel>
#include <QLocale>
#include <QPalette>
#include <QPlainTextEdit>
#include <QStringList>
#include <QTabWidget>
#include <QTextCursor>
#include <QTextDocument>
#include <QTimer>
#include <QTreeView>
#include <QVBoxLayout>

#include <pxr/usd/sdf/assetPath.h>
#include <pxr/usd/usd/stage.h>
#include <pxr/usd/usdVol/openVDBAsset.h>
#include <pxr/usd/usdVol/volume.h>

#include "Engine/Node.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneStage.h"
#include "Engine/Nodes/Scene/VolumeFields.h"
#include "Gui/GeoSpreadsheet.h"

NATRON_NAMESPACE_ENTER

namespace {

using SceneOps::SceneOpinion;
using SceneOps::ScenePrimArc;
using SceneOps::ScenePrimComposition;

const int kMaxCellLength = 200;

// A tooltip lays its whole text out on the main thread each time it shows; this much fills a
// 1080 pixel screen at most.
const int kMaxTipLength = 2000;

// A plain-text tooltip never wraps by itself, so a long value would run off a 1920 pixel screen.
const int kTipLineLength = 160;

// A text edit lays a line out whole, so one line of millions of characters stalls the main thread
// however slowly it is added.
const int kMaxShownLineLength = 4096;

const int kTextSliceMs = 8;
const int kTextChunkLength = 16 * 1024;

// Long enough that a read finishing normally does not flicker the rows.
const int kGreyAfterMs = 100;

struct InspectorCell {
    QString text;
    QString tip;
    // Formatted when asked for, past the cell's own text: it can hold millions of elements.
    PXR_NS::VtValue value;
    bool cut = false;
    NodeWPtr node;
    // Invalid for the view's own text colour.
    QColor color;
    bool bold = false;
    bool highlight = false;
    // A row USD derives, which names no property of the prim.
    bool computed = false;
    std::size_t timeSamples = 0;
};

typedef std::vector<InspectorCell> InspectorRow;

QString
wrappedForTip(const QString& text,
              const std::atomic<bool>* cancelled = nullptr)
{
    if (text.size() <= kTipLineLength) {
        return text;
    }
    QString wrapped;
    wrapped.reserve(text.size() + text.size() / kTipLineLength + 1);
    int lineLength = 0;
    for (const QChar c : text) {
        if (cancelled && *cancelled) {
            break;
        }
        wrapped += c;
        lineLength = (c == QLatin1Char('\n')) ? 0 : (lineLength + 1);
        if (lineLength == kTipLineLength) {
            wrapped += QLatin1Char('\n');
            lineLength = 0;
        }
    }

    return wrapped;
}

QString
tipOf(const InspectorCell& cell)
{
    QString text;
    bool cut = false;

    if (cell.value.IsEmpty()) {
        cut = cell.tip.size() > kMaxTipLength;
        text = cell.tip.left(kMaxTipLength);
    } else {
        text = QString::fromStdString(SceneOps::valueText(cell.value, kMaxTipLength, nullptr, &cut));
    }
    if (text.isEmpty()) {
        return QString();
    }
    QString tip = wrappedForTip(text);

    if (cut) {
        tip += QString::fromUtf8("...\n") + ScenePrimInspector::tr("Double-click to show the whole value.");
    }

    return tip;
}

InspectorCell
cellOf(const QString& full)
{
    InspectorCell cell;

    cell.cut = full.size() > kMaxCellLength;
    cell.text = cell.cut ? (full.left(kMaxCellLength) + QString::fromUtf8("...")) : full;
    // Uniform row heights would clip a value's later lines.
    cell.text.replace(QLatin1Char('\n'), QLatin1Char(' '));
    cell.tip = full;

    return cell;
}

InspectorCell
valueCell(const PXR_NS::VtValue& value)
{
    InspectorCell cell;

    cell.text = QString::fromStdString(SceneOps::valueText(value, kMaxCellLength, nullptr, &cell.cut));
    if (cell.cut) {
        cell.text += QString::fromUtf8("...");
    }
    cell.text.replace(QLatin1Char('\n'), QLatin1Char(' '));
    cell.value = value;

    return cell;
}

QString
sourceLabel(SceneOps::SceneValueSource source)
{
    switch (source) {
    case SceneOps::eSceneValueSourceFallback:
        return ScenePrimInspector::tr("Fallback");
    case SceneOps::eSceneValueSourceDefault:
        return ScenePrimInspector::tr("Default Value");
    case SceneOps::eSceneValueSourceTimeSamples:
        return ScenePrimInspector::tr("Time Samples");
    case SceneOps::eSceneValueSourceValueClips:
        return ScenePrimInspector::tr("Value Clips");
    case SceneOps::eSceneValueSourceSpline:
        return ScenePrimInspector::tr("Spline");
    case SceneOps::eSceneValueSourceComputed:
        return ScenePrimInspector::tr("Computed");
    case SceneOps::eSceneValueSourceNone:
        break;
    }

    return ScenePrimInspector::tr("No Value");
}

enum InspectorColor {
    eInspectorColorNotSet,
    eInspectorColorFallback,
    eInspectorColorSet,
    eInspectorColorTimeSampled,
    eInspectorColorValueClip,
    eInspectorColorComputed,
    eInspectorColorRelationship,
    eInspectorColorSpline,
    eInspectorColorCount
};

struct InspectorColorEntry {
    const char* label;
    QRgb rgb;
};

// Light enough to read on the dark palette's base, and apart enough in hue to tell at a glance.
const InspectorColorEntry kInspectorColors[eInspectorColorCount] = {
    { QT_TRANSLATE_NOOP("ScenePrimInspector", "Not set"), qRgb(140, 140, 140) },
    { QT_TRANSLATE_NOOP("ScenePrimInspector", "Fallback"), qRgb(232, 160, 80) },
    { QT_TRANSLATE_NOOP("ScenePrimInspector", "Set"), qRgb(108, 180, 240) },
    { QT_TRANSLATE_NOOP("ScenePrimInspector", "Time sampled"), qRgb(120, 210, 120) },
    { QT_TRANSLATE_NOOP("ScenePrimInspector", "Value clip"), qRgb(200, 144, 240) },
    { QT_TRANSLATE_NOOP("ScenePrimInspector", "Computed"), qRgb(140, 140, 255) },
    { QT_TRANSLATE_NOOP("ScenePrimInspector", "Relationship"), qRgb(240, 112, 112) },
    { QT_TRANSLATE_NOOP("ScenePrimInspector", "Spline"), qRgb(80, 208, 192) },
};

QColor
inspectorColor(InspectorColor which)
{
    return QColor(kInspectorColors[which].rgb);
}

QColor
sourceColor(SceneOps::SceneValueSource source,
            bool blocked)
{
    if (blocked) {
        return inspectorColor(eInspectorColorNotSet);
    }
    switch (source) {
    case SceneOps::eSceneValueSourceFallback:
        return inspectorColor(eInspectorColorFallback);
    case SceneOps::eSceneValueSourceDefault:
        return inspectorColor(eInspectorColorSet);
    case SceneOps::eSceneValueSourceTimeSamples:
        return inspectorColor(eInspectorColorTimeSampled);
    case SceneOps::eSceneValueSourceValueClips:
        return inspectorColor(eInspectorColorValueClip);
    case SceneOps::eSceneValueSourceSpline:
        return inspectorColor(eInspectorColorSpline);
    case SceneOps::eSceneValueSourceComputed:
        return inspectorColor(eInspectorColorComputed);
    case SceneOps::eSceneValueSourceNone:
        break;
    }

    return inspectorColor(eInspectorColorNotSet);
}

QString
legendText()
{
    QStringList entries;

    for (const InspectorColorEntry& entry : kInspectorColors) {
        entries << QString::fromUtf8("<span style=\"color:%1\">%2</span>").arg(QColor(entry.rgb).name(), ScenePrimInspector::tr(entry.label).toHtmlEscaped());
    }

    return entries.join(QString::fromUtf8(" &middot; "));
}

InspectorCell
authorCell(const NodePtr& node,
           const std::string& layerIdentifier,
           bool schemaFallback)
{
    InspectorCell cell;

    if (node) {
        cell.text = QString::fromStdString(node->getFullyQualifiedName());
    } else if (schemaFallback) {
        cell.text = ScenePrimInspector::tr("Schema Fallback");
    } else {
        cell.text = QString::fromStdString(SceneOps::layerFileOf(layerIdentifier));
    }
    cell.tip = QString::fromStdString(layerIdentifier);
    cell.node = node;

    return cell;
}

InspectorCell
authorCell(const SceneOps::SceneAuthor& author)
{
    return authorCell(author.node, author.layerIdentifier, author.schemaFallback);
}

InspectorRow
attributeRow(const QString& name,
             const SceneOps::ScenePrimAttribute& attribute)
{
    InspectorCell nameCell = cellOf(name);
    InspectorCell value = valueCell(attribute.value);
    QString source = sourceLabel(attribute.source);

    nameCell.timeSamples = attribute.numTimeSamples;
    value.color = sourceColor(attribute.source, attribute.blocked);
    if (attribute.blocked) {
        source = ScenePrimInspector::tr("No Value (blocked)");
    } else if (attribute.loadedPrimsOnly) {
        source = ScenePrimInspector::tr("Computed (loaded prims only)");
    }

    return { nameCell, cellOf(QString::fromStdString(attribute.typeName)), value, cellOf(source), authorCell(attribute.author) };
}

struct ComputedRowSpec {
    SceneOps::SceneComputedValue which;
    const char* label;
};

const ComputedRowSpec kComputedRows[] = {
    { SceneOps::eSceneComputedWorldTransform, QT_TRANSLATE_NOOP("ScenePrimInspector", "World Transform") },
    { SceneOps::eSceneComputedLocalTransform, QT_TRANSLATE_NOOP("ScenePrimInspector", "Local Transform") },
    { SceneOps::eSceneComputedWorldBound, QT_TRANSLATE_NOOP("ScenePrimInspector", "World Bound") },
    { SceneOps::eSceneComputedLocalBound, QT_TRANSLATE_NOOP("ScenePrimInspector", "Local Bound") },
    { SceneOps::eSceneComputedVisibility, QT_TRANSLATE_NOOP("ScenePrimInspector", "Computed Visibility") },
    { SceneOps::eSceneComputedPurpose, QT_TRANSLATE_NOOP("ScenePrimInspector", "Computed Purpose") },
    { SceneOps::eSceneComputedMaterialAllPurposes, QT_TRANSLATE_NOOP("ScenePrimInspector", "Bound Material (all purposes)") },
    { SceneOps::eSceneComputedMaterialPreview, QT_TRANSLATE_NOOP("ScenePrimInspector", "Bound Material (preview)") },
};

void
appendComputedRows(const QString& label,
                   const SceneOps::ScenePrimAttribute& attribute,
                   bool decompose,
                   std::vector<InspectorRow>* rows)
{
    PXR_NS::VtValue parts[3];

    if (decompose && SceneOps::decomposeTransform(attribute.value, &parts[0], &parts[1], &parts[2])) {
        const QString names[3] = { ScenePrimInspector::tr("Translate"), ScenePrimInspector::tr("Rotate"), ScenePrimInspector::tr("Scale") };
        for (int i = 0; i < 3; ++i) {
            SceneOps::ScenePrimAttribute part = attribute;
            part.typeName = "double3";
            part.value = parts[i];
            rows->push_back(attributeRow(label + QLatin1Char(' ') + names[i], part));
            rows->back()[0].computed = true;
        }

        return;
    }
    rows->push_back(attributeRow(label, attribute));
    rows->back()[0].computed = true;
}

// The lock is taken per row, and a value is turned into text outside it: an attribute can hold
// millions of points, and the main thread may be waiting for the lock. A VtValue shares its data
// by reference counts and needs no lock. A sync between two rows starts a new read anyway.
// Computed rows are read after the authored ones, each in its own call, though shown above them: a
// bound walks every prim below, so a new selection should be able to cancel it between rows.
bool
readAttributes(const ScenePrimInspectorRead& read,
               bool decompose,
               std::vector<InspectorRow>* rows)
{
    const std::string path = read.getPath().toStdString();
    std::vector<std::string> names;

    if (!read.readStage([&](const SceneStage* stage) {
            if (stage) {
                names = SceneOps::getAttributeNames(*stage, path);
            }
        })) {
        return false;
    }
    std::vector<InspectorRow> authored;
    authored.reserve(names.size());
    for (const std::string& name : names) {
        bool defined = false;
        SceneOps::ScenePrimAttribute attribute;
        if (!read.readStage([&](const SceneStage* stage) {
                defined = stage && SceneOps::readAttribute(*stage, path, name, read.getFrame(), read.getFramesPerSecond(), &attribute);
            })) {
            return false;
        }
        if (defined) {
            authored.push_back(attributeRow(QString::fromStdString(name), attribute));
        }
    }
    for (const ComputedRowSpec& spec : kComputedRows) {
        bool has = false;
        SceneOps::ScenePrimAttribute attribute;
        if (!read.readStage([&](const SceneStage* stage) {
                has = stage && SceneOps::readComputed(*stage, path, read.getFrame(), read.getFramesPerSecond(), spec.which, &attribute);
            })) {
            return false;
        }
        if (has) {
            appendComputedRows(ScenePrimInspector::tr(spec.label), attribute, decompose, rows);
        }
    }
    rows->reserve(rows->size() + authored.size());
    std::move(authored.begin(), authored.end(), std::back_inserter(*rows));

    return true;
}

bool
readRelationships(const ScenePrimInspectorRead& read,
                  std::vector<InspectorRow>* rows)
{
    const std::string path = read.getPath().toStdString();
    std::vector<std::string> names;

    if (!read.readStage([&](const SceneStage* stage) {
            if (stage) {
                names = SceneOps::getRelationshipNames(*stage, path);
            }
        })) {
        return false;
    }
    rows->reserve(names.size());
    for (const std::string& name : names) {
        bool defined = false;
        SceneOps::ScenePrimRelationship relationship;
        if (!read.readStage([&](const SceneStage* stage) {
                defined = stage && SceneOps::readRelationship(*stage, path, name, &relationship);
            })) {
            return false;
        }
        if (defined) {
            QStringList targets;
            for (const std::string& target : relationship.targets) {
                targets << QString::fromStdString(target);
            }
            InspectorCell targetsCell = cellOf(targets.join(QString::fromUtf8(", ")));
            targetsCell.color = inspectorColor(eInspectorColorRelationship);
            rows->push_back({ cellOf(QString::fromStdString(name)), targetsCell, authorCell(relationship.author) });
        }
    }

    return true;
}

// The metadata of the attribute or relationship last selected, else of the prim. header names which.
bool
readMetadata(const ScenePrimInspectorRead& read,
             std::vector<InspectorRow>* rows,
             QString* header)
{
    const std::string path = read.getPath().toStdString();
    const std::string property = read.getProperty().toStdString();
    SceneOps::ScenePrimMetadata metadata;
    bool ofProperty = false;

    if (!read.readStage([&](const SceneStage* stage) {
            if (stage) {
                ofProperty = !property.empty() && SceneOps::readPropertyMetadata(*stage, path, property, &metadata);
                if (!ofProperty) {
                    SceneOps::readMetadata(*stage, path, &metadata);
                }
            }
        })) {
        return false;
    }
    *header = ofProperty ? ScenePrimInspector::tr("Metadata of %1").arg(read.getProperty()) : ScenePrimInspector::tr("Metadata of the prim");
    rows->reserve(metadata.fields.size() + 1);
    if (metadata.isPrototype) {
        rows->push_back({ cellOf(ScenePrimInspector::tr("Prototype")), cellOf(ScenePrimInspector::tr("This prim is a prototype")), InspectorCell() });
    } else if (!metadata.prototypePath.empty()) {
        rows->push_back({ cellOf(ScenePrimInspector::tr("Prototype")), cellOf(QString::fromStdString(metadata.prototypePath)), InspectorCell() });
    }
    for (const SceneOps::ScenePrimMetadata::Field& field : metadata.fields) {
        if (read.isCancelled()) {
            return false;
        }
        rows->push_back({ cellOf(QString::fromStdString(field.key)), valueCell(field.value), authorCell(field.author) });
    }

    return true;
}

QString
layerOffsetText(const SceneOpinion& opinion)
{
    if ((opinion.layerOffset == 0.) && (opinion.layerScale == 1.)) {
        return QString();
    }

    return ScenePrimInspector::tr("Offset %1, Scale %2").arg(opinion.layerOffset).arg(opinion.layerScale);
}

InspectorCell
opinionValueCell(const SceneOpinion& opinion)
{
    if (!opinion.primDescription.empty()) {
        return cellOf(QString::fromStdString(opinion.primDescription));
    }
    if (opinion.numTimeSamples > 0) {
        return cellOf(ScenePrimInspector::tr("%n time sample(s)", nullptr, (int)opinion.numTimeSamples));
    }
    if (opinion.hasSpline) {
        return cellOf(ScenePrimInspector::tr("Spline"));
    }

    return valueCell(opinion.value);
}

InspectorRow
opinionRow(const QString& scope,
           const SceneOpinion& opinion)
{
    return { cellOf(scope),
             authorCell(opinion.owner, opinion.layerIdentifier, false),
             cellOf(QString::fromStdString(opinion.layerIdentifier)),
             opinionValueCell(opinion),
             cellOf(layerOffsetText(opinion)) };
}

bool
readOpinions(const ScenePrimInspectorRead& read,
             std::vector<InspectorRow>* rows)
{
    const std::string path = read.getPath().toStdString();
    const std::string property = read.getProperty().toStdString();
    std::vector<SceneOpinion> primOpinions;
    std::vector<SceneOpinion> propertyOpinions;

    if (!read.readStage([&](const SceneStage* stage) {
            if (!stage) {
                return;
            }
            SceneOps::getPrimOpinions(*stage, path, &primOpinions);
            if (!property.empty()) {
                propertyOpinions = SceneOps::getPropertyOpinions(*stage, path, property, read.getFrame(), read.getFramesPerSecond());
            }
        })) {
        return false;
    }
    for (SceneOpinion& opinion : propertyOpinions) {
        if (!read.readStage([&opinion](const SceneStage* stage) {
                if (stage) {
                    SceneOps::readOpinionValue(&opinion);
                }
            })) {
            return false;
        }
    }
    rows->reserve(propertyOpinions.size() + primOpinions.size());
    const QString propertyScope = ScenePrimInspector::tr("Property %1").arg(QString::fromStdString(property));
    for (const SceneOpinion& opinion : propertyOpinions) {
        rows->push_back(opinionRow(propertyScope, opinion));
    }
    for (const SceneOpinion& opinion : primOpinions) {
        rows->push_back(opinionRow(ScenePrimInspector::tr("Prim"), opinion));
    }

    return true;
}

// A field of a volume as the stage authors it at a frame.
struct VolumeFieldSpec {
    std::string field;
    std::string schema;
    std::string gridName;
    bool hasGridIndex = false;
    int gridIndex = 0;
    std::string filePath;
    std::string resolvedPath;
};

// The fields of the Volume at path, or the field it is when an asset prim; empty when neither.
std::vector<VolumeFieldSpec>
volumeFieldsOf(const SceneStage& stage,
               const std::string& path,
               double frame,
               double framesPerSecond)
{
    std::vector<VolumeFieldSpec> fields;
    const PXR_NS::UsdStageRefPtr& usdStage = stage.getStage();

    if (!usdStage || !PXR_NS::SdfPath::IsValidPathString(path)) {
        return fields;
    }
    const PXR_NS::UsdPrim prim = usdStage->GetPrimAtPath(PXR_NS::SdfPath(path));
    if (!prim) {
        return fields;
    }
    const PXR_NS::UsdTimeCode time(SceneOps::frameToTimeCode(stage.getPayload(), frame, framesPerSecond));
    const auto specOf = [&time](const std::string& field, const PXR_NS::UsdPrim& fieldPrim) {
        VolumeFieldSpec spec;
        spec.field = field;
        spec.schema = fieldPrim ? fieldPrim.GetTypeName().GetString() : std::string();
        const PXR_NS::UsdVolOpenVDBAsset asset(fieldPrim);
        if (asset) {
            PXR_NS::SdfAssetPath filePath;
            asset.GetFilePathAttr().Get(&filePath, time);
            spec.filePath = filePath.GetAssetPath();
            spec.resolvedPath = filePath.GetResolvedPath();
            PXR_NS::TfToken gridName;
            asset.GetFieldNameAttr().Get(&gridName, time);
            spec.gridName = gridName.GetString();
            const PXR_NS::UsdAttribute index = asset.GetFieldIndexAttr();
            spec.hasGridIndex = index.HasAuthoredValue() && index.Get(&spec.gridIndex, time);
        }

        return spec;
    };
    const PXR_NS::UsdVolVolume volume(prim);
    if (volume) {
        for (const std::pair<const PXR_NS::TfToken, PXR_NS::SdfPath>& field : volume.GetFieldPaths()) {
            fields.push_back(specOf(field.first.GetString(), usdStage->GetPrimAtPath(field.second)));
        }
    } else if (prim.IsA<PXR_NS::UsdVolFieldAsset>()) {
        fields.push_back(specOf(prim.GetName().GetString(), prim));
    }

    return fields;
} // volumeFieldsOf

QString
voxelSizeText(const VolumeFields::Grid& grid)
{
    if ((grid.voxelSize[0] == grid.voxelSize[1]) && (grid.voxelSize[1] == grid.voxelSize[2])) {
        return QString::number(grid.voxelSize[0], 'g', 6);
    }

    return QString::fromUtf8("%1 %2 %3").arg(QString::number(grid.voxelSize[0], 'g', 6), QString::number(grid.voxelSize[1], 'g', 6), QString::number(grid.voxelSize[2], 'g', 6));
}

// Reads the grids' metadata only, outside the stage lock: a grid of any size reads as fast, and
// a missing or unreadable file gives a row naming the failure.
bool
readVolume(const ScenePrimInspectorRead& read,
           std::vector<InspectorRow>* rows)
{
    const std::string path = read.getPath().toStdString();
    std::vector<VolumeFieldSpec> fields;

    if (!read.readStage([&](const SceneStage* stage) {
            if (stage) {
                fields = volumeFieldsOf(*stage, path, read.getFrame(), read.getFramesPerSecond());
            }
        })) {
        return false;
    }
    const QString unknown = QString::fromUtf8("-");
    for (const VolumeFieldSpec& field : fields) {
        if (read.isCancelled()) {
            return false;
        }
        InspectorCell file = cellOf(QString::fromStdString(field.filePath));
        if (!field.resolvedPath.empty()) {
            file.tip = QString::fromStdString(field.resolvedPath);
        }
        const auto noteRow = [&](const QString& note) {
            rows->push_back({ cellOf(QString::fromStdString(field.field)),
                              cellOf(QString::fromStdString(field.gridName)),
                              cellOf(unknown),
                              cellOf(unknown),
                              cellOf(unknown),
                              cellOf(unknown),
                              file,
                              cellOf(note) });
        };
        if (field.schema != "OpenVDBAsset") {
            noteRow(field.schema.empty() ? ScenePrimInspector::tr("The field's prim is missing.")
                                         : ScenePrimInspector::tr("%1 fields are not read.").arg(QString::fromStdString(field.schema)));
            continue;
        }
        if (field.filePath.empty()) {
            noteRow(ScenePrimInspector::tr("No file path is authored."));
            continue;
        }
        if (field.resolvedPath.empty()) {
            noteRow(ScenePrimInspector::tr("File not found."));
            continue;
        }
        std::vector<VolumeFields::Grid> grids;
        std::string error;
        if (!VolumeFields::readGridsCached(field.resolvedPath, &grids, &error)) {
            noteRow(QString::fromStdString(error));
            continue;
        }
        const std::vector<const VolumeFields::Grid*> shown = VolumeFields::boundGrids(grids, field.gridName, field.hasGridIndex ? field.gridIndex : -1);
        if (shown.empty()) {
            noteRow(field.hasGridIndex ? ScenePrimInspector::tr("The file has no grid %1 at index %2.").arg(QString::fromStdString(field.gridName)).arg(field.gridIndex)
                                       : ScenePrimInspector::tr("The file has no grid %1.").arg(QString::fromStdString(field.gridName)));
            continue;
        }
        for (const VolumeFields::Grid* grid : shown) {
            InspectorCell type = cellOf(QString::fromStdString(grid->valueType));
            type.tip = QString::fromStdString(grid->gridClass);
            rows->push_back({ cellOf(QString::fromStdString(field.field)),
                              cellOf(QString::fromStdString(grid->name)),
                              type,
                              cellOf(voxelSizeText(*grid)),
                              cellOf((grid->activeVoxelCount < 0) ? unknown : QLocale::c().toString((qlonglong)grid->activeVoxelCount)),
                              cellOf((grid->memoryBytes < 0) ? unknown : QLocale().formattedDataSize((qint64)grid->memoryBytes)),
                              file,
                              cellOf(QString()) });
        }
    }

    return true;
} // readVolume

QString
arcLabel(ScenePrimArc::Type type)
{
    switch (type) {
    case ScenePrimArc::eRoot:
        return ScenePrimInspector::tr("Root");
    case ScenePrimArc::eInherit:
        return ScenePrimInspector::tr("Inherit");
    case ScenePrimArc::eVariant:
        return ScenePrimInspector::tr("Variant");
    case ScenePrimArc::eRelocate:
        return ScenePrimInspector::tr("Relocate");
    case ScenePrimArc::eReference:
        return ScenePrimInspector::tr("Reference");
    case ScenePrimArc::ePayload:
        return ScenePrimInspector::tr("Payload");
    case ScenePrimArc::eSpecialize:
        return ScenePrimInspector::tr("Specialize");
    }

    return QString();
}

// A drag preview authors the stage without counting as an edit, and can go again with no sync, so a
// result read under one would outlive it. Zero for a cancelled read, whose result nobody keeps.
U64
previewGenerationOf(const ScenePrimInspectorRead& read)
{
    U64 generation = 0;

    read.readStage([&generation](const SceneStage* stage) {
        if (stage) {
            generation = stage->getPreviewGeneration();
        }
    });

    return generation;
}

// Whether a read of the same prim of the same stage at the same edit count and drag preview may reuse
// the last result. Both counts are taken before the read's locks, so a change landing during the read
// misses next time.
class InspectorReadKey {
public:
    bool matches(const ScenePrimInspectorRead& read,
                 U64 editCount,
                 U64 previewGeneration) const
    {
        const SceneGraphStageSourcePtr& source = read.getSource();

        return _valid && !_source.owner_before(source) && !source.owner_before(_source) && (_path == read.getPath()) && (_editCount == editCount) && (_previewGeneration == previewGeneration);
    }

    void set(const ScenePrimInspectorRead& read,
             U64 editCount,
             U64 previewGeneration)
    {
        _valid = true;
        _source = read.getSource();
        _path = read.getPath();
        _editCount = editCount;
        _previewGeneration = previewGeneration;
    }

private:
    bool _valid = false;
    std::weak_ptr<SceneGraphStageSource> _source;
    QString _path;
    U64 _editCount = 0;
    U64 _previewGeneration = 0;
};

struct CompositionCache {
    InspectorReadKey key;
    std::vector<InspectorRow> rows;
};

// A UsdPrimCompositionQuery recomputes the arcs each time and they do not vary with the frame, so
// playback must not pay for one per frame.
bool
readComposition(const ScenePrimInspectorRead& read,
                std::vector<InspectorRow>* rows,
                CompositionCache* cache,
                std::atomic<qulonglong>* queries)
{
    const U64 editCount = read.getEditCount();
    const U64 previewGeneration = previewGenerationOf(read);

    if (cache->key.matches(read, editCount, previewGeneration)) {
        *rows = cache->rows;

        return true;
    }
    const std::string path = read.getPath().toStdString();
    ScenePrimComposition composition;

    if (!read.readStage([&](const SceneStage* stage) {
            if (stage) {
                ++*queries;
                SceneOps::getPrimComposition(*stage, path, &composition);
            }
        })) {
        return false;
    }
    if (composition.isPrototype) {
        rows->push_back({ cellOf(ScenePrimInspector::tr("Prototype")), cellOf(ScenePrimInspector::tr("This prim is a prototype")), InspectorCell(), InspectorCell(), InspectorCell() });
    } else if (composition.isInstanceProxy) {
        rows->push_back({ cellOf(ScenePrimInspector::tr("Instance Proxy")), cellOf(QString::fromStdString(composition.prototypePath)), InspectorCell(), InspectorCell(), InspectorCell() });
    }
    for (const ScenePrimArc& arc : composition.arcs) {
        QStringList notes;
        if (arc.ancestral) {
            notes << ScenePrimInspector::tr("Ancestral");
        }
        if (arc.implicit) {
            notes << ScenePrimInspector::tr("Implicit");
        }
        if (!arc.loaded) {
            notes << ScenePrimInspector::tr("Not loaded");
        }
        const QString indent(arc.depth * 2, QLatin1Char(' '));
        rows->push_back({ cellOf(indent + arcLabel(arc.type)),
                          cellOf(QString::fromStdString(arc.targetPath)),
                          authorCell(arc.targetOwner, arc.targetLayer, false),
                          authorCell(arc.introducingOwner, arc.introducingLayer, false),
                          cellOf(notes.join(QString::fromUtf8(", "))) });
        if (!arc.loaded) {
            for (InspectorCell& cell : rows->back()) {
                cell.color = inspectorColor(eInspectorColorNotSet);
            }
        }
    }
    cache->key.set(read, editCount, previewGeneration);
    cache->rows = *rows;

    return true;
}

QString
numberText(double value)
{
    return QString::number(value, 'g', 12);
}

// Enough samples per lock call to list thousands quickly, few enough that a long array value
// per sample still lets the main thread in between.
const std::size_t kTimeSampleSlice = 256;

struct TimeSamplesCache {
    InspectorReadKey key;
    QString property;
    double framesPerSecond = 0.;
    std::vector<InspectorRow> rows;
    std::vector<double> frames;
};

// The samples do not vary with the frame, which moves only the highlight, so playback lists them once.
bool
readTimeSamples(const ScenePrimInspectorRead& read,
                std::vector<InspectorRow>* rows,
                TimeSamplesCache* cache)
{
    const U64 editCount = read.getEditCount();
    const U64 previewGeneration = previewGenerationOf(read);

    if (!cache->key.matches(read, editCount, previewGeneration) || (cache->property != read.getProperty()) || (cache->framesPerSecond != read.getFramesPerSecond())) {
        const std::string path = read.getPath().toStdString();
        const std::string name = read.getProperty().toStdString();
        std::vector<double> timeCodes;
        std::vector<InspectorRow> listed;
        std::vector<double> frames;

        if (!name.empty() && !read.readStage([&](const SceneStage* stage) {
                if (stage) {
                    timeCodes = SceneOps::getTimeSampleCodes(*stage, path, name);
                }
            })) {
            return false;
        }
        listed.reserve(timeCodes.size());
        frames.reserve(timeCodes.size());
        for (std::size_t begin = 0; begin < timeCodes.size(); begin += kTimeSampleSlice) {
            const std::vector<double> slice(timeCodes.begin() + begin, timeCodes.begin() + std::min(timeCodes.size(), begin + kTimeSampleSlice));
            std::vector<SceneOps::SceneTimeSample> samples;
            if (!read.readStage([&](const SceneStage* stage) {
                    if (stage) {
                        SceneOps::readTimeSamples(*stage, path, name, slice, read.getFramesPerSecond(), &samples);
                    }
                })) {
                return false;
            }
            for (const SceneOps::SceneTimeSample& sample : samples) {
                InspectorCell value = valueCell(sample.value);
                value.color = sourceColor(sample.source, false);
                listed.push_back({ cellOf(numberText(sample.frame)), cellOf(numberText(sample.timeCode)), value });
                frames.push_back(sample.frame);
            }
        }
        cache->key.set(read, editCount, previewGeneration);
        cache->property = read.getProperty();
        cache->framesPerSecond = read.getFramesPerSecond();
        cache->rows = std::move(listed);
        cache->frames = std::move(frames);
    }
    *rows = cache->rows;
    for (std::size_t i = 0; i < rows->size(); ++i) {
        if (std::abs(cache->frames[i] - read.getFrame()) < 1e-6) {
            for (InspectorCell& cell : (*rows)[i]) {
                cell.highlight = true;
            }
        }
    }

    return true;
}

InspectorRow
layerStackRow(const SceneOps::SceneLayerStackRow& row)
{
    const QString indent(row.depth * 2, QLatin1Char(' '));
    InspectorCell offset = (row.offset != 0.) || row.isArc ? cellOf(numberText(row.offset)) : InspectorCell();
    InspectorCell scale = (row.scale != 1.) || row.isArc ? cellOf(numberText(row.scale)) : InspectorCell();

    if (row.isArc) {
        return { cellOf(indent + arcLabel(row.arcType) + QLatin1Char(' ') + QString::fromStdString(row.arcTarget)), InspectorCell(), InspectorCell(), offset, scale };
    }
    const QString file = QString::fromStdString(SceneOps::layerFileOf(row.layerIdentifier));
    InspectorCell layer = cellOf(indent + (file.isEmpty() ? ScenePrimInspector::tr("anonymous") : QFileInfo(file).fileName()));
    layer.tip = QString::fromStdString(row.layerIdentifier);
    InspectorCell node;
    if (row.owner) {
        node.text = QString::fromStdString(row.owner->getFullyQualifiedName());
        node.node = row.owner;
    }
    InspectorRow cells = { layer, cellOf(row.holdsSpec ? QString(QChar(0x25CF)) : QString()), node, offset, scale };
    if (row.holdsSpec) {
        for (InspectorCell& cell : cells) {
            cell.bold = true;
        }
    }

    return cells;
}

// One lock call per branch: the stage's layer stack, then each arc's.
bool
readLayerStack(const ScenePrimInspectorRead& read,
               std::vector<InspectorRow>* rows)
{
    const std::string path = read.getPath().toStdString();

    for (std::size_t branch = 0;; ++branch) {
        std::vector<SceneOps::SceneLayerStackRow> stackRows;
        bool listed = false;
        if (!read.readStage([&](const SceneStage* stage) {
                listed = stage && SceneOps::getLayerStackRows(*stage, path, branch, &stackRows);
            })) {
            return false;
        }
        if (!listed) {
            return true;
        }
        for (const SceneOps::SceneLayerStackRow& row : stackRows) {
            rows->push_back(layerStackRow(row));
        }
    }
}

// Adds a text of any size to a read-only text edit a slice per event loop pass, so the main thread
// keeps painting. What the loader last showed goes away with the new one all at once: a document
// can only be emptied in one call.
class SlicedTextLoader {
public:
    explicit SlicedTextLoader(QPlainTextEdit* edit)
        : _edit(edit)
    {
        _edit->document()->setUndoRedoEnabled(false);
        _edit->setProperty("natronSceneGraphTextLoading", false);
        _timer.setInterval(0);
        QObject::connect(&_timer, &QTimer::timeout, _edit, [this]() { step(); });
    }

    void show(const std::shared_ptr<const QString>& text)
    {
        _edit->clear();
        _text = text;
        _next = 0;
        step();
        // The edit's own cursor moved along with the first insertion.
        _edit->moveCursor(QTextCursor::Start);
    }

    void clear()
    {
        _text.reset();
        _timer.stop();
        _edit->setProperty("natronSceneGraphTextLoading", false);
        _edit->clear();
    }

private:
    void step()
    {
        QElapsedTimer elapsed;
        QTextCursor cursor(_edit->document());

        elapsed.start();
        cursor.movePosition(QTextCursor::End);
        cursor.beginEditBlock();
        do {
            const qsizetype lineEnd = _text->indexOf(QLatin1Char('\n'), std::min(_next + kTextChunkLength, _text->size()));
            const qsizetype end = (lineEnd < 0) ? _text->size() : (lineEnd + 1);
            cursor.insertText(_text->mid(_next, end - _next));
            _next = end;
        } while ((_next < _text->size()) && (elapsed.elapsed() < kTextSliceMs));
        cursor.endEditBlock();
        const bool loading = _next < _text->size();
        _edit->setProperty("natronSceneGraphTextLoading", loading);
        if (loading) {
            _timer.start();
        } else {
            _timer.stop();
            _text.reset();
        }
    }

    QPlainTextEdit* _edit;
    QTimer _timer;
    std::shared_ptr<const QString> _text;
    qsizetype _next = 0;
};

// The whole of a value too long for its cell and its tooltip.
class FullValueWindow
    : public QDialog {
public:
    FullValueWindow(const std::function<QString(const std::atomic<bool>* cancelled)>& full,
                    QWidget* parent)
        : QDialog(parent)
        , _text(new QPlainTextEdit(this))
        , _loader(_text)
    {
        setAttribute(Qt::WA_DeleteOnClose);
        setObjectName(QString::fromUtf8("sceneGraphFullValue"));
        setWindowTitle(ScenePrimInspector::tr("Full Value"));
        resize(800, 600);
        _text->setObjectName(QString::fromUtf8("sceneGraphFullValueText"));
        _text->setReadOnly(true);
        _text->setLineWrapMode(QPlainTextEdit::NoWrap);
        _text->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        _text->setProperty("natronSceneGraphTextLoading", true);
        QVBoxLayout* layout = new QVBoxLayout(this);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->addWidget(_text);
        _worker = std::thread([this, full]() {
            const QString text = full(&_cancelled);
            if (_cancelled) {
                return;
            }
            const std::shared_ptr<const QString> wrapped = std::make_shared<const QString>(wrappedForTip(text, &_cancelled));
            if (_cancelled) {
                return;
            }
            QMetaObject::invokeMethod(this, [this, wrapped]() { _loader.show(wrapped); }, Qt::QueuedConnection);
        });
    }

    ~FullValueWindow() override
    {
        _cancelled = true;
        _worker.join();
    }

private:
    QPlainTextEdit* _text;
    SlicedTextLoader _loader;
    std::atomic<bool> _cancelled { false };
    std::thread _worker;
};

class InspectorTableModel
    : public QAbstractTableModel {
public:
    InspectorTableModel(const QStringList& headers,
                        QObject* parent)
        : QAbstractTableModel(parent)
        , _headers(headers)
    {
    }

    int rowCount(const QModelIndex& parent = QModelIndex()) const override
    {
        return parent.isValid() ? 0 : (int)_rows.size();
    }

    int columnCount(const QModelIndex& parent = QModelIndex()) const override
    {
        return parent.isValid() ? 0 : (int)_headers.size();
    }

    QVariant data(const QModelIndex& index,
                  int role) const override
    {
        if (!index.isValid() || (index.row() >= (int)_rows.size()) || (index.column() >= (int)_rows[index.row()].size())) {
            return QVariant();
        }
        const InspectorCell& cell = _rows[index.row()][index.column()];
        if (role == Qt::DisplayRole) {
            return cell.text;
        }
        if (role == Qt::ToolTipRole) {
            const QString tip = tipOf(cell);

            return tip.isEmpty() ? QVariant() : QVariant(tip);
        }
        if (role == Qt::ForegroundRole) {
            if (_stale) {
                return _staleColor;
            }

            return cell.color.isValid() ? QVariant(cell.color) : QVariant();
        }
        if ((role == Qt::FontRole) && (cell.bold || cell.highlight)) {
            QFont font;
            font.setBold(true);

            return font;
        }
        if ((role == Qt::BackgroundRole) && cell.highlight) {
            return QColor(255, 255, 255, 40);
        }

        return QVariant();
    }

    QVariant headerData(int section,
                        Qt::Orientation orientation,
                        int role) const override
    {
        if ((orientation == Qt::Horizontal) && (role == Qt::DisplayRole) && (section >= 0) && (section < _headers.size())) {
            return _headers[section];
        }

        return QAbstractTableModel::headerData(section, orientation, role);
    }

    const InspectorCell* cellAt(const QModelIndex& index) const
    {
        if (!index.isValid() || (index.row() >= (int)_rows.size()) || (index.column() >= (int)_rows[index.row()].size())) {
            return nullptr;
        }

        return &_rows[index.row()][index.column()];
    }

    // The same rows at another frame or after a sync keep the view's scroll position and selection.
    void setRows(std::vector<InspectorRow> rows)
    {
        bool sameRows = (rows.size() == _rows.size());

        for (std::size_t i = 0; sameRows && (i < rows.size()); ++i) {
            sameRows = rows[i][0].text == _rows[i][0].text;
        }
        if (sameRows) {
            _rows = std::move(rows);
            if (!_rows.empty()) {
                Q_EMIT dataChanged(index(0, 0), index(rowCount() - 1, columnCount() - 1));
            }

            return;
        }
        beginResetModel();
        _rows = std::move(rows);
        endResetModel();
    }

    void setStale(bool stale,
                  const QColor& color)
    {
        if (stale == _stale) {
            return;
        }
        _stale = stale;
        _staleColor = color;
        if (!_rows.empty()) {
            Q_EMIT dataChanged(index(0, 0), index(rowCount() - 1, columnCount() - 1), { Qt::ForegroundRole });
        }
    }

private:
    QStringList _headers;
    std::vector<InspectorRow> _rows;
    bool _stale = false;
    QColor _staleColor;
};

class InspectorTableTab
    : public ScenePrimInspectorTab {
public:
    typedef std::function<bool(const ScenePrimInspectorRead& read, std::vector<InspectorRow>* rows)> ReadRowsFunc;
    typedef std::function<bool(const ScenePrimInspectorRead& read, std::vector<InspectorRow>* rows, QString* header)> ReadTableFunc;

    InspectorTableTab(const QString& title,
                      const QString& objectName,
                      const QStringList& headers,
                      const ReadRowsFunc& readRows,
                      bool readsAtFrame)
        : InspectorTableTab(title, objectName, headers, [readRows](const ScenePrimInspectorRead& read, std::vector<InspectorRow>* rows, QString*) { return readRows(read, rows); }, readsAtFrame, nullptr)
    {
    }

    // headerName, when set, names a line above the table that each read sets.
    InspectorTableTab(const QString& title,
                      const QString& objectName,
                      const QStringList& headers,
                      const ReadTableFunc& readTable,
                      bool readsAtFrame,
                      const char* headerName)
        : _title(title)
        , _readTable(readTable)
        , _readsAtFrame(readsAtFrame)
        , _widget(new QWidget)
        , _layout(new QVBoxLayout(_widget))
        , _view(new QTreeView(_widget))
        , _model(new InspectorTableModel(headers, _view))
    {
        _layout->setContentsMargins(0, 0, 0, 0);
        _layout->setSpacing(2);
        if (headerName) {
            _header = new QLabel(_widget);
            _header->setObjectName(QString::fromUtf8(headerName));
            _header->setContentsMargins(4, 0, 4, 0);
            _header->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
            _layout->addWidget(_header);
        }
        _layout->addWidget(_view, 1);
        _view->setObjectName(objectName);
        _view->setModel(_model);
        _view->setRootIsDecorated(false);
        _view->setUniformRowHeights(true);
        _view->setEditTriggers(QAbstractItemView::NoEditTriggers);
        _view->setSelectionBehavior(QAbstractItemView::SelectRows);
        _view->header()->setSectionResizeMode(QHeaderView::Interactive);
        QObject::connect(_view, &QTreeView::doubleClicked, _view, [this](const QModelIndex& index) {
            const InspectorCell* cell = _model->cellAt(index);
            if (!cell) {
                return;
            }
            const NodePtr node = cell->node.lock();
            if (node) {
                if (_openNode) {
                    _openNode(node);
                }
            } else if (cell->cut) {
                openScenePrimFullValue(_view, [value = cell->value, tip = cell->tip](const std::atomic<bool>* cancelled) {
                    return value.IsEmpty() ? tip : QString::fromStdString(SceneOps::valueText(value, std::numeric_limits<std::size_t>::max(), cancelled));
                });
            }
        });
        QObject::connect(_view->selectionModel(), &QItemSelectionModel::selectionChanged, _view, [this]() {
            if (!_rowSelected) {
                return;
            }
            const QModelIndexList selected = _view->selectionModel()->selectedRows();
            _rowSelected(selected.isEmpty() ? nullptr : _model->cellAt(selected.front()));
        });
    }

    void setOpenNode(const std::function<void(const NodePtr&)>& openNode)
    {
        _openNode = openNode;
    }

    // Called with the first cell of the selected row, or null once none is selected.
    void setRowSelected(const std::function<void(const InspectorCell*)>& rowSelected)
    {
        _rowSelected = rowSelected;
    }

    void addAbove(QWidget* widget)
    {
        _layout->insertWidget(0, widget);
    }

    void addBelow(QWidget* widget)
    {
        _layout->addWidget(widget);
    }

    QTreeView* getView() const
    {
        return _view;
    }

    const InspectorTableModel* getModel() const
    {
        return _model;
    }

    void requestRead() const
    {
        if (_requestRead) {
            _requestRead();
        }
    }

    void setReadRequester(const std::function<void()>& requestRead) override
    {
        _requestRead = requestRead;
    }

    void setReadsWithoutPrim(bool readsWithoutPrim)
    {
        _readsWithoutPrim = readsWithoutPrim;
    }

    bool readsWithoutPrim(const NodePtr& /*node*/) const override
    {
        return _readsWithoutPrim;
    }

    bool readsAtFrame() const override
    {
        return _readsAtFrame;
    }

    QString getTitle() const override
    {
        return _title;
    }

    QWidget* getWidget() const override
    {
        return _widget;
    }

    std::function<void()> read(const ScenePrimInspectorRead& read) override
    {
        std::shared_ptr<std::vector<InspectorRow>> rows = std::make_shared<std::vector<InspectorRow>>();
        std::shared_ptr<QString> header = std::make_shared<QString>();

        if (!_readTable(read, rows.get(), header.get())) {
            return std::function<void()>();
        }

        return [this, rows, header]() {
            _model->setRows(std::move(*rows));
            if (_header) {
                _header->setText(*header);
            }
        };
    }

    void setStale(bool stale) override
    {
        QColor color = _view->palette().color(QPalette::Text);

        color.setAlphaF(0.4);
        _model->setStale(stale, color);
        if (_header) {
            _header->setEnabled(!stale);
        }
    }

    void clear() override
    {
        _model->setRows(std::vector<InspectorRow>());
        if (_header) {
            _header->clear();
        }
    }

    void clearSelection() override
    {
        _view->selectionModel()->clear();
    }

private:
    QString _title;
    ReadTableFunc _readTable;
    bool _readsAtFrame;
    bool _readsWithoutPrim = false;
    QWidget* _widget;
    QVBoxLayout* _layout;
    QLabel* _header = nullptr;
    QTreeView* _view;
    InspectorTableModel* _model;
    std::function<void(const NodePtr&)> _openNode;
    std::function<void(const InspectorCell*)> _rowSelected;
    std::function<void()> _requestRead;
};

enum LayerMode {
    eLayerModeNodeContribution,
    eLayerModePrimDefinition
};

QString
withLongLinesBroken(const QString& text)
{
    QString broken;
    qsizetype start = 0;

    broken.reserve(text.size() + text.size() / kMaxShownLineLength + 1);
    while (start < text.size()) {
        const qsizetype newline = text.indexOf(QLatin1Char('\n'), start);
        const qsizetype end = (newline < 0) ? text.size() : newline;
        for (qsizetype i = start; i < end; i += kMaxShownLineLength) {
            if (i > start) {
                broken += QLatin1Char('\n');
            }
            broken += QStringView(text).mid(i, std::min<qsizetype>(kMaxShownLineLength, end - i));
        }
        if (newline >= 0) {
            broken += QLatin1Char('\n');
        }
        start = end + 1;
    }

    return broken;
}

// The USDA of the shown node's layers, or of the selected prim's composed definition. The text is
// built only by read(), which the inspector calls while this tab is the one showing.
class LayerTextTab
    : public ScenePrimInspectorTab {
public:
    explicit LayerTextTab(std::atomic<qulonglong>* definitionReads)
        : _widget(new QWidget)
        , _mode(new QComboBox(_widget))
        , _text(new QPlainTextEdit(_widget))
        , _loader(_text)
        , _definitionReads(definitionReads)
    {
        _widget->setObjectName(QString::fromUtf8("sceneGraphLayer"));
        _mode->setObjectName(QString::fromUtf8("sceneGraphLayerMode"));
        _mode->addItem(ScenePrimInspector::tr("Node Contribution"), (int)eLayerModeNodeContribution);
        _mode->addItem(ScenePrimInspector::tr("Prim Composed"), (int)eLayerModePrimDefinition);
        _mode->setToolTip(ScenePrimInspector::tr("Node Contribution: the shown node's own layers as USDA. "
                                                 "Prim Composed: the selected prim's composed definition as USDA, without its descendants."));
        _text->setObjectName(QString::fromUtf8("sceneGraphLayerText"));
        _text->setReadOnly(true);
        _text->setLineWrapMode(QPlainTextEdit::NoWrap);
        _text->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        QVBoxLayout* layout = new QVBoxLayout(_widget);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(2);
        layout->addWidget(_mode);
        layout->addWidget(_text, 1);
        QObject::connect(_mode, &QComboBox::currentIndexChanged, _widget, [this]() {
            _modeValue = _mode->currentData().toInt();
            if (_requestRead) {
                _requestRead();
            }
        });
    }

    QString getTitle() const override
    {
        return ScenePrimInspector::tr("Layer");
    }

    QWidget* getWidget() const override
    {
        return _widget;
    }

    void setReadRequester(const std::function<void()>& requestRead) override
    {
        _requestRead = requestRead;
    }

    bool readsWithoutPrim(const NodePtr& /*node*/) const override
    {
        return _modeValue == eLayerModeNodeContribution;
    }

    bool readsAtFrame() const override
    {
        return false;
    }

    std::function<void()> read(const ScenePrimInspectorRead& read) override
    {
        const int mode = _modeValue;
        const std::shared_ptr<const std::string> source = (mode == eLayerModeNodeContribution) ? readNodeContribution(read) : readPrimDefinition(read);

        if (!source) {
            return std::function<void()>();
        }
        const std::shared_ptr<const QString> shown = shownTextOf(source, mode);

        if (read.isCancelled()) {
            return std::function<void()>();
        }

        return [this, shown, mode]() { show(shown, mode); };
    }

    void setStale(bool stale) override
    {
        QPalette palette = _text->palette();
        QColor color = QApplication::palette().color(QPalette::Text);

        if (stale) {
            color.setAlphaF(0.4);
        }
        palette.setColor(QPalette::Text, color);
        _text->setPalette(palette);
    }

    void clear() override
    {
        _shownMode = -1;
        _shownText.reset();
        _loader.clear();
    }

private:
    // Null when the read was cancelled.
    std::shared_ptr<const std::string> readNodeContribution(const ScenePrimInspectorRead& read)
    {
        const U64 editCount = read.getEditCount();
        ScenePayload payload;

        if (!read.readStage([&payload](const SceneStage* stage) {
                if (stage) {
                    payload = stage->getPayload();
                }
            })) {
            return std::shared_ptr<const std::string>();
        }
        const auto layers = SceneOps::getOwnedLayers(payload, read.getNode());
        const std::vector<const void*> identity = SceneOps::getLayerIdentities(layers);

        if (_cachedText && (_cachedIdentity == identity) && (_cachedEditCount == editCount)) {
            return _cachedText;
        }
        std::shared_ptr<const std::string> text = std::make_shared<const std::string>(SceneOps::exportLayersText(layers));

        if (read.isCancelled()) {
            return std::shared_ptr<const std::string>();
        }
        _cachedText = text;
        _cachedIdentity = identity;
        _cachedEditCount = editCount;

        return text;
    }

    // The lock is held per property: an attribute can hold millions of samples, and the main
    // thread may be waiting for it. A prim's definition does not vary with the frame, so playback
    // reuses it.
    std::shared_ptr<const std::string> readPrimDefinition(const ScenePrimInspectorRead& read)
    {
        const U64 editCount = read.getEditCount();
        const U64 previewGeneration = previewGenerationOf(read);

        if (_definitionKey.matches(read, editCount, previewGeneration)) {
            return _cachedDefinition;
        }
        const std::string path = read.getPath().toStdString();
        PXR_NS::UsdStageRefPtr definition;
        std::vector<std::string> names;

        if (!read.readStage([&](const SceneStage* stage) {
                if (stage) {
                    ++*_definitionReads;
                    definition = SceneOps::beginPrimDefinition(*stage, path, &names);
                }
            })) {
            return std::shared_ptr<const std::string>();
        }
        for (const std::string& name : names) {
            if (!read.readStage([&](const SceneStage* stage) {
                    if (stage) {
                        SceneOps::flattenPropertyInto(definition, *stage, path, name);
                    }
                })) {
                return std::shared_ptr<const std::string>();
            }
        }
        std::shared_ptr<const std::string> text = std::make_shared<const std::string>(SceneOps::exportDefinitionText(definition));

        if (read.isCancelled()) {
            return std::shared_ptr<const std::string>();
        }
        _definitionKey.set(read, editCount, previewGeneration);
        _cachedDefinition = text;

        return text;
    }

    // Reuses the last result's pointer for the same text, which is all show() has to compare.
    std::shared_ptr<const QString> shownTextOf(const std::shared_ptr<const std::string>& source,
                                               int mode)
    {
        if ((source == _convertedSource) && (mode == _convertedMode)) {
            return _converted;
        }
        QString text = QString::fromStdString(*source);

        if (text.isEmpty()) {
            text = (mode == eLayerModeNodeContribution) ? ScenePrimInspector::tr("# The shown node authors no layer.")
                                                        : ScenePrimInspector::tr("# The selected prim has no composed definition.");
        }
        text = withLongLinesBroken(text);
        _convertedSource = source;
        if (!_converted || (mode != _convertedMode) || (text != *_converted)) {
            _converted = std::make_shared<const QString>(std::move(text));
            _convertedMode = mode;
        }

        return _converted;
    }

    void show(const std::shared_ptr<const QString>& text,
              int mode)
    {
        if ((mode == _shownMode) && (text == _shownText)) {
            return;
        }
        _shownMode = mode;
        _shownText = text;
        _loader.show(text);
    }

    QWidget* _widget;
    QComboBox* _mode;
    QPlainTextEdit* _text;
    SlicedTextLoader _loader;
    std::atomic<qulonglong>* _definitionReads;
    std::function<void()> _requestRead;
    std::atomic<int> _modeValue { eLayerModeNodeContribution };
    int _shownMode = -1;
    std::shared_ptr<const QString> _shownText;
    // Worker only.
    std::shared_ptr<const std::string> _cachedText;
    std::vector<const void*> _cachedIdentity;
    U64 _cachedEditCount = 0;
    InspectorReadKey _definitionKey;
    std::shared_ptr<const std::string> _cachedDefinition;
    std::shared_ptr<const std::string> _convertedSource;
    std::shared_ptr<const QString> _converted;
    int _convertedMode = -1;
};

} // anon namespace

void
openScenePrimFullValue(QWidget* parent,
                       const std::function<QString(const std::atomic<bool>* cancelled)>& full)
{
    (new FullValueWindow(full, parent))->show();
}

ScenePrimInspectorRead::ScenePrimInspectorRead(const SceneGraphStageSourcePtr& source,
                                               const QString& path,
                                               const QString& property,
                                               double frame,
                                               double framesPerSecond,
                                               const std::atomic<U64>& latestGeneration,
                                               U64 generation,
                                               const NodePtr& node,
                                               const ViewerInstancePtr& viewer)
    : _source(source)
    , _path(path)
    , _property(property)
    , _frame(frame)
    , _framesPerSecond(framesPerSecond)
    , _latestGeneration(latestGeneration)
    , _generation(generation)
    , _node(node)
    , _viewer(viewer)
{
}

const QString&
ScenePrimInspectorRead::getPath() const
{
    return _path;
}

const QString&
ScenePrimInspectorRead::getProperty() const
{
    return _property;
}

const NodePtr&
ScenePrimInspectorRead::getNode() const
{
    return _node;
}

const ViewerInstancePtr&
ScenePrimInspectorRead::getViewer() const
{
    return _viewer;
}

const SceneGraphStageSourcePtr&
ScenePrimInspectorRead::getSource() const
{
    return _source;
}

U64
ScenePrimInspectorRead::getEditCount() const
{
    return _source->getEditCount();
}

double
ScenePrimInspectorRead::getFrame() const
{
    return _frame;
}

double
ScenePrimInspectorRead::getFramesPerSecond() const
{
    return _framesPerSecond;
}

bool
ScenePrimInspectorRead::isCancelled() const
{
    return _latestGeneration != _generation;
}

bool
ScenePrimInspectorRead::readStage(const std::function<void(const SceneStage* stage)>& read) const
{
    if (isCancelled()) {
        return false;
    }
    bool ran = false;
    _source->readStage([&](const SceneStage* stage) {
        if (!isCancelled()) {
            ran = true;
            read(stage);
        }
    });

    return ran;
}

struct ScenePrimInspector::Implementation {
    struct Request {
        SceneGraphStageSourcePtr source;
        QString path;
        QString property;
        double frame = 0.;
        double framesPerSecond = 24.;
        NodePtr node;
        ViewerInstancePtr viewer;
        ScenePrimInspectorTab* tab = nullptr;
        U64 generation = 0;
    };

    ScenePrimInspector* inspector;
    QLabel* primLabel = nullptr;
    QTabWidget* tabWidget = nullptr;
    std::vector<std::unique_ptr<ScenePrimInspectorTab>> tabs;
    QTimer greyTimer;

    SceneGraphStageSourcePtr source;
    QString path;
    NodePtr node;
    ViewerInstanceWPtr viewer;
    // The property the Opinions tab lists the specs of, besides the prim's.
    QString property;
    std::function<void(const NodePtr&)> openNode;
    double frame = 0.;
    double framesPerSecond = 24.;
    // What the read under way was asked for, with no tab when none is under way.
    Request running;
    U64 runningEditCount = 0;
    bool rereadWhenDone = false;
    bool readOwed = false;
    bool busy = false;
    bool stale = false;
    QString shownPath;
    qulonglong readsStarted = 0;
    qulonglong readsFinished = 0;
    qulonglong readsCancelled = 0;
    std::atomic<qulonglong> compositionQueries { 0 };
    std::atomic<qulonglong> definitionReads { 0 };
    QWidget* timeSamplesPage = nullptr;

    std::atomic<U64> generation { 0 };
    bool holdReads = false;
    std::mutex queueMutex;
    std::condition_variable queueChanged;
    bool hasRequest = false;
    bool quit = false;
    Request request;
    std::thread worker;

    explicit Implementation(ScenePrimInspector* inspector)
        : inspector(inspector)
    {
    }

    void publishState()
    {
        inspector->setProperty("natronSceneGraphInspectorPath", shownPath);
        inspector->setProperty("natronSceneGraphInspectorBusy", busy);
        inspector->setProperty("natronSceneGraphInspectorStale", stale);
        inspector->setProperty("natronSceneGraphInspectorReadsStarted", readsStarted);
        inspector->setProperty("natronSceneGraphInspectorReadsFinished", readsFinished);
        inspector->setProperty("natronSceneGraphInspectorReadsCancelled", readsCancelled);
        inspector->setProperty("natronSceneGraphInspectorCompositionQueries", compositionQueries.load());
        inspector->setProperty("natronSceneGraphInspectorDefinitionReads", definitionReads.load());
    }

    void setStale(bool newStale)
    {
        stale = newStale;
        primLabel->setEnabled(!newStale);
        for (const std::unique_ptr<ScenePrimInspectorTab>& tab : tabs) {
            tab->setStale(newStale);
        }
        publishState();
    }

    void setTimeSamplesEnabled(bool enabled)
    {
        const int index = tabWidget->indexOf(timeSamplesPage);

        if (index >= 0) {
            tabWidget->setTabEnabled(index, enabled);
            tabWidget->setTabToolTip(index, enabled ? QString() : ScenePrimInspector::tr("Select an attribute with time samples in Attributes."));
        }
    }

    void setShownPath(const QString& newPath)
    {
        shownPath = newPath;
        primLabel->setText(newPath);
        primLabel->setToolTip(newPath);
    }

    void cancelRead()
    {
        ++generation;
        running = Request();
        rereadWhenDone = false;
        {
            std::lock_guard<std::mutex> lock(queueMutex);
            hasRequest = false;
            request = Request();
        }
        queueChanged.notify_all();
    }

    void setHoldReads(bool hold)
    {
        {
            std::lock_guard<std::mutex> lock(queueMutex);
            holdReads = hold;
        }
        queueChanged.notify_all();
    }

    bool readUnderWayIsFor(const ScenePrimInspectorTab* tab) const
    {
        return running.tab && (running.tab == tab) && (running.source == source) && (running.path == path) && (running.property == property) && (running.node == node) && (running.viewer == viewer.lock()) && (runningEditCount == source->getEditCount());
    }

    void startRead()
    {
        const int shownTab = tabWidget->currentIndex();

        // Caches fill only when a read completes, so a slow read replaced on every frame of playback
        // would never show anything.
        if (inspector->isVisible() && (shownTab >= 0) && readUnderWayIsFor(tabs[shownTab].get())) {
            rereadWhenDone = tabs[shownTab]->readsAtFrame() && ((running.frame != frame) || (running.framesPerSecond != framesPerSecond));

            return;
        }
        cancelRead();
        if (!inspector->isVisible()) {
            readOwed = true;
            busy = false;
            greyTimer.stop();
            publishState();

            return;
        }
        readOwed = false;
        const int current = tabWidget->currentIndex();
        if (!source || (current < 0) || (path.isEmpty() && !tabs[current]->readsWithoutPrim(node))) {
            busy = false;
            greyTimer.stop();
            for (const std::unique_ptr<ScenePrimInspectorTab>& tab : tabs) {
                tab->clear();
            }
            setShownPath(QString());
            setStale(false);

            return;
        }
        busy = true;
        ++readsStarted;
        // Not restarted, or reads replacing each other during playback would never grey the rows.
        if (!stale && !greyTimer.isActive()) {
            greyTimer.start();
        }
        {
            std::lock_guard<std::mutex> lock(queueMutex);
            request.source = source;
            request.path = path;
            request.node = node;
            request.viewer = viewer.lock();
            request.property = property;
            request.frame = frame;
            request.framesPerSecond = framesPerSecond;
            request.tab = tabs[current].get();
            request.generation = generation;
            hasRequest = true;
            running = request;
        }
        runningEditCount = source->getEditCount();
        queueChanged.notify_one();
        publishState();
    }

    void onReadEnded(U64 readGeneration,
                     const QString& readPath,
                     const std::function<void()>& show)
    {
        if (readGeneration == generation) {
            running = Request();
        }
        if (!show || (readGeneration != generation)) {
            ++readsCancelled;
            publishState();

            return;
        }
        show();
        ++readsFinished;
        busy = false;
        greyTimer.stop();
        setShownPath(readPath);
        setStale(false);
        if (rereadWhenDone) {
            rereadWhenDone = false;
            startRead();
        }
    }

    void run()
    {
        for (;;) {
            Request next;
            {
                std::unique_lock<std::mutex> lock(queueMutex);
                queueChanged.wait(lock, [this]() { return quit || hasRequest; });
                if (quit) {
                    return;
                }
                next = std::move(request);
                request = Request();
                hasRequest = false;
                queueChanged.wait(lock, [this, &next]() { return quit || !holdReads || (next.generation != generation); });
                if (quit) {
                    return;
                }
            }
            std::function<void()> show;
            if (next.generation == generation) {
                const ScenePrimInspectorRead read(next.source, next.path, next.property, next.frame, next.framesPerSecond, generation, next.generation, next.node, next.viewer);
                show = next.tab->read(read);
            }
            next.source.reset();
            next.node.reset();
            next.viewer.reset();
            const U64 readGeneration = next.generation;
            const QString readPath = next.path;
            QMetaObject::invokeMethod(inspector, [this, readGeneration, readPath, show]() { onReadEnded(readGeneration, readPath, show); }, Qt::QueuedConnection);
        }
    }
};

ScenePrimInspector::ScenePrimInspector(QWidget* parent)
    : QWidget(parent)
    , _imp(new Implementation(this))
{
    setObjectName(QString::fromUtf8("sceneGraphInspector"));
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(2);

    _imp->primLabel = new QLabel(this);
    _imp->primLabel->setObjectName(QString::fromUtf8("sceneGraphInspectorPrim"));
    _imp->primLabel->setContentsMargins(4, 0, 4, 0);
    // A long prim path must not set the panel's minimum width.
    _imp->primLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    layout->addWidget(_imp->primLabel);

    _imp->tabWidget = new QTabWidget(this);
    _imp->tabWidget->setObjectName(QString::fromUtf8("sceneGraphInspectorTabs"));
    // The application's style turns scroll buttons off, and the tabs side by side would then hold
    // the panel, and a viewer docked beside it, nearly 900 px wide.
    _imp->tabWidget->setUsesScrollButtons(true);
    layout->addWidget(_imp->tabWidget, 1);

    _imp->greyTimer.setSingleShot(true);
    _imp->greyTimer.setInterval(kGreyAfterMs);
    QObject::connect(&_imp->greyTimer, &QTimer::timeout, this, [this]() {
        if (_imp->busy) {
            _imp->setStale(true);
        }
    });
    QObject::connect(_imp->tabWidget, &QTabWidget::currentChanged, this, [this]() { _imp->startRead(); });

    const auto addTableTab = [this](InspectorTableTab* tab) {
        tab->setOpenNode([this](const NodePtr& node) {
            if (_imp->openNode) {
                _imp->openNode(node);
            }
        });
        addTab(std::unique_ptr<ScenePrimInspectorTab>(tab));

        return tab;
    };
    const std::shared_ptr<std::atomic<bool>> decompose = std::make_shared<std::atomic<bool>>(false);
    InspectorTableTab* attributes = addTableTab(new InspectorTableTab(tr("Attributes"), QString::fromUtf8("sceneGraphAttributes"), QStringList() << tr("Attribute") << tr("Type") << tr("Value") << tr("Source") << tr("Authored By"), [decompose](const ScenePrimInspectorRead& read, std::vector<InspectorRow>* rows) { return readAttributes(read, *decompose, rows); }, true));
    QCheckBox* decomposeBox = new QCheckBox(tr("Decompose Transforms"));
    decomposeBox->setObjectName(QString::fromUtf8("sceneGraphInspectorDecompose"));
    decomposeBox->setToolTip(tr("Shows each computed transform as its translate, rotate (XYZ, in degrees) and scale."));
    attributes->addAbove(decomposeBox);
    QObject::connect(decomposeBox, &QCheckBox::toggled, decomposeBox, [attributes, decompose](bool on) {
        *decompose = on;
        attributes->requestRead();
    });
    QLabel* legend = new QLabel(legendText());
    legend->setObjectName(QString::fromUtf8("sceneGraphInspectorLegend"));
    legend->setTextFormat(Qt::RichText);
    legend->setWordWrap(true);
    legend->setContentsMargins(4, 0, 4, 0);
    legend->setToolTip(tr("What each value colour says the value comes from."));
    attributes->addBelow(legend);

    InspectorTableTab* relationships = addTableTab(new InspectorTableTab(tr("Relationships"), QString::fromUtf8("sceneGraphRelationships"),
                                                                         QStringList() << tr("Relationship") << tr("Targets") << tr("Authored By"), readRelationships, false));
    addTableTab(new InspectorTableTab(tr("Metadata"), QString::fromUtf8("sceneGraphMetadata"), QStringList() << tr("Field") << tr("Value") << tr("Authored By"),
                                      readMetadata, false, "sceneGraphMetadataHeader"));
    const std::shared_ptr<CompositionCache> compositionCache = std::make_shared<CompositionCache>();
    addTableTab(new InspectorTableTab(tr("Composition"), QString::fromUtf8("sceneGraphComposition"), QStringList() << tr("Arc") << tr("Target Prim") << tr("Target Layer") << tr("Introduced By") << tr("Notes"), [this, compositionCache](const ScenePrimInspectorRead& read, std::vector<InspectorRow>* rows) { return readComposition(read, rows, compositionCache.get(), &_imp->compositionQueries); }, false));
    addTableTab(new InspectorTableTab(tr("Opinions"), QString::fromUtf8("sceneGraphOpinions"),
                                      QStringList() << tr("Opinion") << tr("Authored By") << tr("Layer") << tr("Value") << tr("Layer Offset"), readOpinions, true));
    addTab(std::make_unique<LayerTextTab>(&_imp->definitionReads));

    const std::shared_ptr<TimeSamplesCache> timeSamplesCache = std::make_shared<TimeSamplesCache>();
    InspectorTableTab* timeSamples = addTableTab(new InspectorTableTab(tr("Time Samples"), QString::fromUtf8("sceneGraphTimeSamples"), QStringList() << tr("Frame") << tr("Time Code") << tr("Value"), [timeSamplesCache](const ScenePrimInspectorRead& read, std::vector<InspectorRow>* rows) { return readTimeSamples(read, rows, timeSamplesCache.get()); }, true));
    QTreeView* samplesView = timeSamples->getView();
    samplesView->setSelectionMode(QAbstractItemView::ExtendedSelection);
    samplesView->setContextMenuPolicy(Qt::ActionsContextMenu);
    QAction* copyCsv = new QAction(tr("Copy CSV"), samplesView);
    copyCsv->setObjectName(QString::fromUtf8("sceneGraphTimeSamplesCopyCsv"));
    copyCsv->setToolTip(tr("Copies the selected samples as frame,timeCode,value lines, after a header line."));
    samplesView->addAction(copyCsv);
    QObject::connect(copyCsv, &QAction::triggered, samplesView, [timeSamples]() {
        const InspectorTableModel* model = timeSamples->getModel();
        QModelIndexList selected = timeSamples->getView()->selectionModel()->selectedRows();
        std::sort(selected.begin(), selected.end(), [](const QModelIndex& a, const QModelIndex& b) { return a.row() < b.row(); });
        QStringList lines;
        lines << QString::fromUtf8("frame,timeCode,value");
        for (const QModelIndex& index : selected) {
            QStringList fields;
            for (int column = 0; column < 3; ++column) {
                const InspectorCell* cell = model->cellAt(model->index(index.row(), column));
                QString field = !cell ? QString() : (cell->value.IsEmpty() ? cell->text : QString::fromStdString(SceneOps::valueText(cell->value)));
                if (field.contains(QLatin1Char(',')) || field.contains(QLatin1Char('"')) || field.contains(QLatin1Char('\n'))) {
                    field.replace(QLatin1Char('"'), QString::fromUtf8("\"\""));
                    field = QString::fromUtf8("\"") + field + QString::fromUtf8("\"");
                }
                fields << field;
            }
            lines << fields.join(QLatin1Char(','));
        }
        QApplication::clipboard()->setText(lines.join(QLatin1Char('\n')) + QString::fromUtf8("\n"));
    });
    _imp->timeSamplesPage = timeSamples->getWidget();

    InspectorTableTab* layerStack = addTableTab(new InspectorTableTab(tr("Layer Stack"), QString::fromUtf8("sceneGraphLayerStack"),
                                                                      QStringList() << tr("Layer") << tr("Spec") << tr("Node") << tr("Offset") << tr("Scale"), readLayerStack, false));
    layerStack->setReadsWithoutPrim(true);
    layerStack->getView()->setToolTip(tr("The stage's layers, strongest first, then the layers each arc of the prim brings in. "
                                         "A marked, bold layer holds a spec for the prim. Double-click a node to open its panel."));

    attributes->setRowSelected([this](const InspectorCell* cell) {
        _imp->property = (cell && !cell->computed) ? cell->text : QString();
        _imp->setTimeSamplesEnabled(cell && !cell->computed && (cell->timeSamples > 0));
    });
    relationships->setRowSelected([this](const InspectorCell* cell) {
        _imp->property = cell ? cell->text : QString();
        _imp->setTimeSamplesEnabled(false);
    });
    _imp->setTimeSamplesEnabled(false);

    addTab(createScenePrimSpreadsheetTab());
    addTableTab(new InspectorTableTab(tr("Volume"), QString::fromUtf8("sceneGraphVolume"),
                                      QStringList() << tr("Field") << tr("Grid") << tr("Type") << tr("Voxel Size") << tr("Active Voxels") << tr("Memory") << tr("File") << tr("Notes"), readVolume, true));
    _imp->publishState();
    _imp->worker = std::thread([this]() { _imp->run(); });
}

ScenePrimInspector::~ScenePrimInspector()
{
    stop();
}

void
ScenePrimInspector::stop()
{
    ++_imp->generation;
    {
        std::lock_guard<std::mutex> lock(_imp->queueMutex);
        _imp->quit = true;
    }
    _imp->queueChanged.notify_all();
    if (_imp->worker.joinable()) {
        _imp->worker.join();
    }
}

void
ScenePrimInspector::setNodeOpener(const std::function<void(const NodePtr& node)>& openNode)
{
    _imp->openNode = openNode;
}

void
ScenePrimInspector::setNode(const NodePtr& node,
                            const ViewerInstancePtr& viewer)
{
    _imp->node = node;
    _imp->viewer = viewer;
}

void
ScenePrimInspector::addTab(std::unique_ptr<ScenePrimInspectorTab> tab)
{
    ScenePrimInspectorTab* added = tab.get();

    // Before the tab widget knows it: adding the first tab changes the current tab at once.
    _imp->tabs.push_back(std::move(tab));
    added->setReadRequester([this]() {
        _imp->cancelRead();
        _imp->startRead();
    });
    _imp->tabWidget->addTab(added->getWidget(), added->getTitle());
}

void
ScenePrimInspector::setPrim(const SceneGraphStageSourcePtr& source,
                            const QString& path,
                            double frame,
                            double framesPerSecond)
{
    _imp->source = source;
    if (path != _imp->path) {
        _imp->property.clear();
        _imp->setTimeSamplesEnabled(false);
        for (const std::unique_ptr<ScenePrimInspectorTab>& tab : _imp->tabs) {
            tab->clearSelection();
        }
    }
    _imp->path = path;
    _imp->frame = frame;
    _imp->framesPerSecond = framesPerSecond;
    _imp->startRead();
}

bool
ScenePrimInspector::event(QEvent* e)
{
    if (e->type() == QEvent::DynamicPropertyChange) {
        QDynamicPropertyChangeEvent* change = static_cast<QDynamicPropertyChangeEvent*>(e);
        if (change->propertyName() == "natronSceneGraphInspectorHoldReads") {
            _imp->setHoldReads(property("natronSceneGraphInspectorHoldReads").toBool());
        }
    }

    return QWidget::event(e);
}

void
ScenePrimInspector::showEvent(QShowEvent* e)
{
    QWidget::showEvent(e);
    if (_imp->readOwed) {
        _imp->startRead();
    }
}

void
ScenePrimInspector::hideEvent(QHideEvent* e)
{
    QWidget::hideEvent(e);
    if (_imp->busy) {
        _imp->cancelRead();
        _imp->busy = false;
        _imp->readOwed = true;
        _imp->greyTimer.stop();
        _imp->publishState();
    }
}

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_ScenePrimInspector.cpp"
