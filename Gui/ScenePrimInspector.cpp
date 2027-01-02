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
#include <map>
#include <memory>
#include <mutex>
#include <set>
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
#include <QEvent>
#include <QFileInfo>
#include <QFont>
#include <QFontDatabase>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QItemSelectionModel>
#include <QLabel>
#include <QLineEdit>
#include <QLocale>
#include <QPainter>
#include <QPalette>
#include <QPlainTextEdit>
#include <QPointer>
#include <QProgressDialog>
#include <QStringList>
#include <QStyledItemDelegate>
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
#include "Engine/Nodes/Scene/SceneQueryPool.h"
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

// Whether a row's two sides differ, as a bool, in compare mode.
const int kDiffersRole = Qt::UserRole + 1;

// The row marking the inspector uses, for the current time sample and for a difference alike.
QColor
markedRowColor()
{
    return QColor(255, 255, 255, 40);
}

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
    // The value comes from time samples or value clips, which the Time Samples tab lists.
    bool sampled = false;
    // In compare mode, the row's two sides differ.
    bool differs = false;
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

    return ScenePrimInspector::tr("Not Set");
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

// Each reads at 4.5:1 or better on the dark palette's base, and stays apart from the others under
// a deuteranopia simulation as well as in full colour. Fallback keeps clear of the selection orange.
// The labels are the Source column's words.
const InspectorColorEntry kInspectorColors[eInspectorColorCount] = {
    { QT_TRANSLATE_NOOP("ScenePrimInspector", "Not Set"), qRgb(165, 165, 165) },
    { QT_TRANSLATE_NOOP("ScenePrimInspector", "Fallback"), qRgb(230, 200, 90) },
    { QT_TRANSLATE_NOOP("ScenePrimInspector", "Default Value"), qRgb(108, 180, 240) },
    { QT_TRANSLATE_NOOP("ScenePrimInspector", "Time Samples"), qRgb(120, 210, 120) },
    { QT_TRANSLATE_NOOP("ScenePrimInspector", "Value Clips"), qRgb(180, 130, 250) },
    { QT_TRANSLATE_NOOP("ScenePrimInspector", "Computed"), qRgb(250, 190, 230) },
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

    nameCell.sampled = (attribute.source == SceneOps::eSceneValueSourceTimeSamples) || (attribute.source == SceneOps::eSceneValueSourceValueClips);
    value.color = sourceColor(attribute.source, attribute.blocked);
    if (attribute.blocked) {
        source = ScenePrimInspector::tr("%1 (blocked)").arg(source);
    }

    return { nameCell, cellOf(QString::fromStdString(attribute.typeName)), value, cellOf(source), authorCell(attribute.author) };
}

struct ComputedRowSpec {
    SceneOps::SceneComputedValue which;
    const char* label;
    // What a decomposed transform's rows start with.
    const char* partsLabel;
};

const ComputedRowSpec kTransformRows[] = {
    { SceneOps::eSceneComputedWorldTransform, QT_TRANSLATE_NOOP("ScenePrimInspector", "World Transform"), QT_TRANSLATE_NOOP("ScenePrimInspector", "World") },
    { SceneOps::eSceneComputedLocalTransform, QT_TRANSLATE_NOOP("ScenePrimInspector", "Local Transform"), QT_TRANSLATE_NOOP("ScenePrimInspector", "Local") },
};

const ComputedRowSpec kDerivedRows[] = {
    { SceneOps::eSceneComputedVisibility, QT_TRANSLATE_NOOP("ScenePrimInspector", "Visibility (computed)"), nullptr },
    { SceneOps::eSceneComputedPurpose, QT_TRANSLATE_NOOP("ScenePrimInspector", "Purpose (computed)"), nullptr },
    { SceneOps::eSceneComputedMaterialAllPurposes, QT_TRANSLATE_NOOP("ScenePrimInspector", "Material (all purposes)"), nullptr },
    { SceneOps::eSceneComputedMaterialPreview, QT_TRANSLATE_NOOP("ScenePrimInspector", "Material (preview)"), nullptr },
};

void
appendComputedRows(const ComputedRowSpec& spec,
                   const SceneOps::ScenePrimAttribute& attribute,
                   bool decompose,
                   std::vector<InspectorRow>* rows)
{
    PXR_NS::VtValue parts[3];

    if (decompose && spec.partsLabel && SceneOps::decomposeTransform(attribute.value, &parts[0], &parts[1], &parts[2])) {
        const QString names[3] = { ScenePrimInspector::tr("Translate"), ScenePrimInspector::tr("Rotate"), ScenePrimInspector::tr("Scale") };
        for (int i = 0; i < 3; ++i) {
            SceneOps::ScenePrimAttribute part = attribute;
            part.typeName = "double3";
            part.value = parts[i];
            rows->push_back(attributeRow(ScenePrimInspector::tr(spec.partsLabel) + QLatin1Char(' ') + names[i], part));
            rows->back()[0].computed = true;
            if (parts[i].IsEmpty()) {
                rows->back()[2].text = ScenePrimInspector::tr("None (singular matrix)");
                rows->back()[2].color = inspectorColor(eInspectorColorNotSet);
            }
        }

        return;
    }
    rows->push_back(attributeRow(ScenePrimInspector::tr(spec.label), attribute));
    rows->back()[0].computed = true;
}

// Null bounds for rows still being computed.
void
appendBoundRows(const SceneOps::SceneComputedBounds* bounds,
                std::vector<InspectorRow>* rows)
{
    if (bounds && bounds->local.IsEmpty()) {
        return;
    }
    const QString labels[2] = { ScenePrimInspector::tr("World Bound"), ScenePrimInspector::tr("Local Bound") };
    for (int i = 0; i < 2; ++i) {
        InspectorCell name = cellOf(labels[i]);
        name.computed = true;
        InspectorCell value;
        if (bounds) {
            value = valueCell(PXR_NS::VtValue((i == 0) ? bounds->world : bounds->local));
            value.color = inspectorColor(eInspectorColorComputed);
        } else {
            value.text = ScenePrimInspector::tr("Computing%1").arg(QChar(0x2026));
            value.color = inspectorColor(eInspectorColorNotSet);
        }
        const QString source = (bounds && bounds->loadedPrimsOnly) ? ScenePrimInspector::tr("Computed (loaded prims only)") : sourceLabel(SceneOps::eSceneValueSourceComputed);
        rows->push_back({ name, cellOf(QString::fromUtf8("range3d")), value, cellOf(source), InspectorCell() });
    }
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

// Bounds do not change with the selection's other rows, so playback past a prim, or a return to
// it, reuses the last one. The counts are taken before the bound's lease, so a change landing
// during it misses next time.
struct BoundsCache {
    InspectorReadKey key;
    double timeCode = 0.;
    U64 loadEditCount = 0;
    SceneOps::SceneComputedBounds bounds;
};

// Holds both stages' locks, as a diff needs. The compared stage's lock is the outer one: the main
// thread may wait on the shown stage's, which is then held only while both reads run.
bool
readBothStages(const ScenePrimInspectorRead& read,
               const std::function<void(const SceneStage* a, const SceneStage* b)>& both)
{
    bool ran = false;

    if (!read.readCompareStage([&](const SceneStage* b) {
            ran = read.readStage([&](const SceneStage* a) { both(a, b); });
        })) {
        return false;
    }

    return ran;
}

/**
 * @brief What the inspector knows of how the compared prim differs from the shown one.
 **/
struct ComparedDiff {
    SceneOps::ScenePrimDiff diff;
    // False while a side has no stage, as before its node's first evaluation composes or after
    // one that failed: nothing is marked then, and that side's columns stay blank.
    bool stagesRead = false;
    bool stageReadA = false;
    bool stageReadB = false;
};

/**
 * @brief diffPrim() of the shown prim and the compared one, under both stages' locks. Attribute
 * values are left out: whole arrays would be compared while the main thread may wait for the
 * shown stage's lock, so the rows compare the values each side reads at the frame, outside it.
 **/
void
diffComparedPrims(const ScenePrimInspectorRead& read,
                  const SceneStage* a,
                  const SceneStage* b,
                  ComparedDiff* compared)
{
    compared->stageReadA = (a != nullptr);
    compared->stageReadB = (b != nullptr);
    compared->stagesRead = a && b;
    compared->diff = SceneOps::ScenePrimDiff();
    if (!compared->stagesRead) {
        return;
    }
    if (!SceneOps::diffPrim(a->getStage(), read.getPath().toStdString(), b->getStage(), read.getCompare().path.toStdString(), SceneOps::SceneDiffTimes(), &compared->diff, false)) {
        // A Compare Path that names no prim compares with nothing.
        compared->diff.presentA = true;
        compared->diff.presentB = false;
    }
}

// What diff finds different in the property name, or in the prim itself for an empty name: one
// word per field, of the given metadata key only when key is set.
QStringList
differingFields(const SceneOps::ScenePrimDiff& diff,
                const std::string& name,
                const std::string* key)
{
    QStringList fields;

    for (const SceneOps::ScenePrimDiff::Entry& entry : diff.entries) {
        if ((entry.name != name) || (key && !entry.field.empty() && (entry.field != *key))) {
            continue;
        }
        if (entry.kind == SceneOps::ScenePrimDiff::eAdded) {
            fields << ScenePrimInspector::tr("only in B");
        } else if (entry.kind == SceneOps::ScenePrimDiff::eRemoved) {
            fields << ScenePrimInspector::tr("only in A");
        } else if (entry.field == "timeSamples") {
            fields << ScenePrimInspector::tr("time samples (from time code %1)").arg(entry.timeCode);
        } else {
            fields << QString::fromStdString(entry.field);
        }
    }

    return fields;
}

// Marks every cell of row as differing, the first one's tooltip saying in what.
void
markDiffering(const QStringList& fields,
              InspectorRow* row)
{
    for (InspectorCell& cell : *row) {
        cell.differs = true;
    }
    if (!row->empty() && !fields.isEmpty()) {
        InspectorCell& first = row->front();
        first.tip += QLatin1Char('\n') + ScenePrimInspector::tr("Differs: %1").arg(fields.join(QString::fromUtf8(", ")));
    }
}

// The value cell of a side that has no prim at all.
InspectorCell
noPrimCell()
{
    InspectorCell cell = cellOf(ScenePrimInspector::tr("no prim"));

    cell.color = inspectorColor(eInspectorColorNotSet);

    return cell;
}

/**
 * @brief Marks a compared row: every row when a side lacks the prim, a row with a value on one
 * side only, and a row diff finds different. fields are diff's for the row.
 **/
void
markComparedRow(const ComparedDiff& compared,
                bool onA,
                bool onB,
                QStringList fields,
                InspectorRow* row)
{
    if (!compared.stagesRead) {
        return;
    }
    const SceneOps::ScenePrimDiff& diff = compared.diff;
    if (!diff.presentA || !diff.presentB) {
        markDiffering(QStringList() << (diff.presentA ? ScenePrimInspector::tr("B has no prim") : ScenePrimInspector::tr("A has no prim")), row);

        return;
    }
    if (fields.isEmpty() && (onA != onB)) {
        fields << (onA ? ScenePrimInspector::tr("only in A") : ScenePrimInspector::tr("only in B"));
    }
    if (!fields.isEmpty()) {
        markDiffering(fields, row);
    }
}

// The names of both sides, each once, in order.
std::vector<std::string>
unionOf(const std::vector<std::string>& a,
        const std::vector<std::string>& b)
{
    std::set<std::string> all(a.begin(), a.end());

    all.insert(b.begin(), b.end());

    return std::vector<std::string>(all.begin(), all.end());
}

// One side's value and author: blank with no stage or without the property, "no prim" when the side has none.
void
appendComparedSide(const ComparedDiff& compared,
                   bool sideB,
                   bool defined,
                   const InspectorCell& value,
                   const InspectorCell& author,
                   InspectorRow* row)
{
    const bool stageRead = sideB ? compared.stageReadB : compared.stageReadA;
    const bool primMissing = compared.stagesRead && !(sideB ? compared.diff.presentB : compared.diff.presentA);

    if (primMissing) {
        row->push_back(noPrimCell());
        row->push_back(InspectorCell());
    } else if (!stageRead || !defined) {
        row->push_back(InspectorCell());
        row->push_back(InspectorCell());
    } else {
        row->push_back(value);
        row->push_back(author);
    }
}

InspectorCell
comparedValueCell(const SceneOps::ScenePrimAttribute& attribute)
{
    InspectorCell value = valueCell(attribute.value);

    value.color = sourceColor(attribute.source, attribute.blocked);

    return value;
}

/**
 * @brief The Attributes tab in compare mode: the authored and schema attributes of either prim,
 * each side's value and author, one lock call per row per side. The values each side reads at
 * the frame, through its own time codes, are compared outside the locks. The computed rows name
 * no property, so no diff covers them, and are left out.
 **/
bool
readComparedAttributes(const ScenePrimInspectorRead& read,
                       std::vector<InspectorRow>* rows)
{
    const std::string path = read.getPath().toStdString();
    const std::string pathB = read.getCompare().path.toStdString();
    std::vector<std::string> namesA;
    std::vector<std::string> namesB;
    ComparedDiff diff;

    if (!readBothStages(read, [&](const SceneStage* a, const SceneStage* b) {
            if (a) {
                namesA = SceneOps::getAttributeNames(*a, path);
            }
            if (b) {
                namesB = SceneOps::getAttributeNames(*b, pathB);
            }
            diffComparedPrims(read, a, b, &diff);
        })) {
        return false;
    }
    const std::vector<std::string> names = unionOf(namesA, namesB);
    rows->reserve(names.size());
    for (const std::string& name : names) {
        bool definedA = false;
        bool definedB = false;
        SceneOps::ScenePrimAttribute attributeA;
        SceneOps::ScenePrimAttribute attributeB;
        if (!read.readStage([&](const SceneStage* stage) {
                definedA = stage && SceneOps::readAttribute(*stage, path, name, read.getFrame(), read.getFramesPerSecond(), &attributeA);
            })) {
            return false;
        }
        if (!read.readCompareStage([&](const SceneStage* stage) {
                definedB = stage && SceneOps::readAttribute(*stage, pathB, name, read.getFrame(), read.getFramesPerSecond(), &attributeB);
            })) {
            return false;
        }
        InspectorCell nameCell = cellOf(QString::fromStdString(name));
        nameCell.sampled = definedA && ((attributeA.source == SceneOps::eSceneValueSourceTimeSamples) || (attributeA.source == SceneOps::eSceneValueSourceValueClips));
        QString type = QString::fromStdString(definedA ? attributeA.typeName : attributeB.typeName);
        if (definedA && definedB && (attributeA.typeName != attributeB.typeName)) {
            type = QString::fromStdString(attributeA.typeName + " / " + attributeB.typeName);
        }
        InspectorRow row { nameCell, cellOf(type) };
        appendComparedSide(diff, false, definedA, comparedValueCell(attributeA), authorCell(attributeA.author), &row);
        appendComparedSide(diff, true, definedB, comparedValueCell(attributeB), authorCell(attributeB.author), &row);
        QStringList fields = differingFields(diff.diff, name, nullptr);
        if (definedA && definedB && (attributeA.value != attributeB.value)) {
            fields << ScenePrimInspector::tr("value");
        }
        markComparedRow(diff, definedA, definedB, fields, &row);
        rows->push_back(std::move(row));
    }

    return true;
}

// The lock is taken per row, and a value is turned into text outside it: an attribute can hold
// millions of points, and the main thread may be waiting for the lock. A VtValue shares its data
// by reference counts and needs no lock. A sync between two rows starts a new read anyway. A bound
// walks every prim below, so it is computed last, on a query stage rather than under the viewer's
// lock, after the other rows have shown: a slow one delays only its own rows, and a new selection
// or a later frame during playback cancels it.
bool
readAttributes(const ScenePrimInspectorRead& read,
               bool decompose,
               BoundsCache* cache,
               const std::function<bool(std::vector<InspectorRow> rows)>& showFirst,
               std::vector<InspectorRow>* rows)
{
    if (read.isComparing()) {
        return readComparedAttributes(read, rows);
    }
    const std::string path = read.getPath().toStdString();
    std::vector<std::string> names;
    bool boundable = false;
    double timeCode = 0.;
    U64 editCount = 0;
    U64 previewGeneration = 0;
    U64 loadEditCount = 0;

    if (!read.readStage([&](const SceneStage* stage) {
            if (stage) {
                names = SceneOps::getAttributeNames(*stage, path);
                boundable = SceneOps::mayHaveBounds(*stage, path);
                timeCode = SceneOps::frameToTimeCode(stage->getPayload(), read.getFrame(), read.getFramesPerSecond());
                editCount = stage->getEditCount();
                previewGeneration = stage->getPreviewGeneration();
                loadEditCount = stage->getLoadEditCount();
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
    std::vector<InspectorRow> transforms;
    std::vector<InspectorRow> derived;
    const auto readComputedRows = [&](const ComputedRowSpec* begin,
                                      const ComputedRowSpec* end,
                                      std::vector<InspectorRow>* computed) {
        for (const ComputedRowSpec* spec = begin; spec != end; ++spec) {
            bool has = false;
            SceneOps::ScenePrimAttribute attribute;
            if (!read.readStage([&](const SceneStage* stage) {
                    has = stage && SceneOps::readComputed(*stage, path, read.getFrame(), read.getFramesPerSecond(), spec->which, &attribute);
                })) {
                return false;
            }
            if (has) {
                appendComputedRows(*spec, attribute, decompose, computed);
            }
        }

        return true;
    };
    if (!readComputedRows(std::begin(kTransformRows), std::end(kTransformRows), &transforms) || !readComputedRows(std::begin(kDerivedRows), std::end(kDerivedRows), &derived)) {
        return false;
    }
    const auto assemble = [&](const SceneOps::SceneComputedBounds* bounds) {
        std::vector<InspectorRow> all;
        all.reserve(transforms.size() + 2 + derived.size() + authored.size());
        all.insert(all.end(), transforms.begin(), transforms.end());
        if (boundable) {
            appendBoundRows(bounds, &all);
        }
        all.insert(all.end(), derived.begin(), derived.end());
        all.insert(all.end(), authored.begin(), authored.end());

        return all;
    };
    if (!boundable) {
        *rows = assemble(nullptr);

        return true;
    }
    if (cache->key.matches(read, editCount, previewGeneration) && (cache->timeCode == timeCode) && (cache->loadEditCount == loadEditCount)) {
        *rows = assemble(&cache->bounds);

        return true;
    }
    if (!showFirst(assemble(nullptr))) {
        return false;
    }
    if (read.isOutdated()) {
        *rows = assemble(nullptr);

        return !read.isCancelled();
    }
    ScenePayload payload;
    SceneLoadSetPtr loadSet;
    if (!read.readStage([&](const SceneStage* stage) {
            if (stage) {
                payload = stage->getPayload();
                loadSet = stage->getLoadSet();
            }
        })) {
        return false;
    }
    SceneOps::SceneComputedBounds bounds;
    bool computed = true;
    {
        std::string error;
        SceneQueryPool::Lease lease = SceneQueryPool::instance().borrow(payload, loadSet, &error);
        if (lease.isValid()) {
            computed = SceneOps::computeBounds(lease.getStage(), path, timeCode, [&read]() { return read.isOutdated(); }, &bounds);
        }
    }
    if (read.isCancelled()) {
        return false;
    }
    if (!computed) {
        *rows = assemble(nullptr);

        return true;
    }
    cache->key.set(read, editCount, previewGeneration);
    cache->timeCode = timeCode;
    cache->loadEditCount = loadEditCount;
    cache->bounds = bounds;
    *rows = assemble(&bounds);

    return true;
}

InspectorCell
targetsCell(const SceneOps::ScenePrimRelationship& relationship)
{
    QStringList targets;

    for (const std::string& target : relationship.targets) {
        targets << QString::fromStdString(target);
    }
    InspectorCell cell = cellOf(targets.join(QString::fromUtf8(", ")));
    cell.color = inspectorColor(eInspectorColorRelationship);

    return cell;
}

bool
readComparedRelationships(const ScenePrimInspectorRead& read,
                          std::vector<InspectorRow>* rows)
{
    const std::string path = read.getPath().toStdString();
    const std::string pathB = read.getCompare().path.toStdString();
    std::vector<std::string> namesA;
    std::vector<std::string> namesB;
    ComparedDiff diff;

    if (!readBothStages(read, [&](const SceneStage* a, const SceneStage* b) {
            if (a) {
                namesA = SceneOps::getRelationshipNames(*a, path);
            }
            if (b) {
                namesB = SceneOps::getRelationshipNames(*b, pathB);
            }
            diffComparedPrims(read, a, b, &diff);
        })) {
        return false;
    }
    const std::vector<std::string> names = unionOf(namesA, namesB);
    rows->reserve(names.size());
    for (const std::string& name : names) {
        bool definedA = false;
        bool definedB = false;
        SceneOps::ScenePrimRelationship relationshipA;
        SceneOps::ScenePrimRelationship relationshipB;
        if (!read.readStage([&](const SceneStage* stage) {
                definedA = stage && SceneOps::readRelationship(*stage, path, name, &relationshipA);
            })) {
            return false;
        }
        if (!read.readCompareStage([&](const SceneStage* stage) {
                definedB = stage && SceneOps::readRelationship(*stage, pathB, name, &relationshipB);
            })) {
            return false;
        }
        InspectorRow row { cellOf(QString::fromStdString(name)) };
        appendComparedSide(diff, false, definedA, targetsCell(relationshipA), authorCell(relationshipA.author), &row);
        appendComparedSide(diff, true, definedB, targetsCell(relationshipB), authorCell(relationshipB.author), &row);
        markComparedRow(diff, definedA, definedB, differingFields(diff.diff, name, nullptr), &row);
        rows->push_back(std::move(row));
    }

    return true;
}

bool
readRelationships(const ScenePrimInspectorRead& read,
                  std::vector<InspectorRow>* rows)
{
    if (read.isComparing()) {
        return readComparedRelationships(read, rows);
    }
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
            rows->push_back({ cellOf(QString::fromStdString(name)), targetsCell(relationship), authorCell(relationship.author) });
        }
    }

    return true;
}

// The Prototype row's text, empty for a prim that is neither an instance nor a prototype.
QString
prototypeText(const SceneOps::ScenePrimMetadata& metadata)
{
    if (metadata.isPrototype) {
        return ScenePrimInspector::tr("This prim is a prototype");
    }

    return QString::fromStdString(metadata.prototypePath);
}

/**
 * @brief The Metadata tab in compare mode: the fields of the selected property when either side
 * has it, otherwise of the prim, each side's value and author. Metadata is read whole, in the one
 * call that takes both locks.
 **/
bool
readComparedMetadata(const ScenePrimInspectorRead& read,
                     std::vector<InspectorRow>* rows,
                     QString* header)
{
    const std::string path = read.getPath().toStdString();
    const std::string pathB = read.getCompare().path.toStdString();
    const std::string property = read.getProperty().toStdString();
    SceneOps::ScenePrimMetadata metadataA;
    SceneOps::ScenePrimMetadata metadataB;
    bool ofProperty = false;
    ComparedDiff diff;

    if (!readBothStages(read, [&](const SceneStage* a, const SceneStage* b) {
            if (!property.empty()) {
                const bool onA = a && SceneOps::readPropertyMetadata(*a, path, property, &metadataA);
                const bool onB = b && SceneOps::readPropertyMetadata(*b, pathB, property, &metadataB);
                ofProperty = onA || onB;
            }
            if (!ofProperty) {
                if (a) {
                    SceneOps::readMetadata(*a, path, &metadataA);
                }
                if (b) {
                    SceneOps::readMetadata(*b, pathB, &metadataB);
                }
            }
            diffComparedPrims(read, a, b, &diff);
        })) {
        return false;
    }
    *header = ofProperty ? ScenePrimInspector::tr("Metadata of %1").arg(read.getProperty()) : ScenePrimInspector::tr("Metadata of the prim");
    const std::string diffName = ofProperty ? property : std::string();
    const QString prototypeA = prototypeText(metadataA);
    const QString prototypeB = prototypeText(metadataB);
    if (!prototypeA.isEmpty() || !prototypeB.isEmpty()) {
        InspectorRow row { cellOf(ScenePrimInspector::tr("Prototype")) };
        appendComparedSide(diff, false, !prototypeA.isEmpty(), cellOf(prototypeA), InspectorCell(), &row);
        appendComparedSide(diff, true, !prototypeB.isEmpty(), cellOf(prototypeB), InspectorCell(), &row);
        // Prototype paths are names each stage makes up, so only an instance against a prototype differs.
        const bool kindsDiffer = !prototypeA.isEmpty() && !prototypeB.isEmpty() && (metadataA.isPrototype != metadataB.isPrototype);
        markComparedRow(diff, !prototypeA.isEmpty(), !prototypeB.isEmpty(), kindsDiffer ? (QStringList() << ScenePrimInspector::tr("Prototype")) : QStringList(), &row);
        rows->push_back(std::move(row));
    }
    std::map<std::string, const SceneOps::ScenePrimMetadata::Field*> fieldsA;
    std::map<std::string, const SceneOps::ScenePrimMetadata::Field*> fieldsB;
    std::vector<std::string> keysA;
    std::vector<std::string> keysB;
    for (const SceneOps::ScenePrimMetadata::Field& field : metadataA.fields) {
        fieldsA[field.key] = &field;
        keysA.push_back(field.key);
    }
    for (const SceneOps::ScenePrimMetadata::Field& field : metadataB.fields) {
        fieldsB[field.key] = &field;
        keysB.push_back(field.key);
    }
    const std::vector<std::string> keys = unionOf(keysA, keysB);
    rows->reserve(rows->size() + keys.size());
    for (const std::string& key : keys) {
        if (read.isCancelled()) {
            return false;
        }
        const auto a = fieldsA.find(key);
        const auto b = fieldsB.find(key);
        const bool onA = a != fieldsA.end();
        const bool onB = b != fieldsB.end();
        InspectorRow row { cellOf(QString::fromStdString(key)) };
        appendComparedSide(diff, false, onA, onA ? valueCell(a->second->value) : InspectorCell(), onA ? authorCell(a->second->author) : InspectorCell(), &row);
        appendComparedSide(diff, true, onB, onB ? valueCell(b->second->value) : InspectorCell(), onB ? authorCell(b->second->author) : InspectorCell(), &row);
        markComparedRow(diff, onA, onB, differingFields(diff.diff, diffName, &key), &row);
        rows->push_back(std::move(row));
    }

    return true;
}

bool
readMetadata(const ScenePrimInspectorRead& read,
             std::vector<InspectorRow>* rows,
             QString* header)
{
    if (read.isComparing()) {
        return readComparedMetadata(read, rows, header);
    }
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

bool
readLayerStack(const ScenePrimInspectorRead& read,
               std::vector<InspectorRow>* rows)
{
    const std::string path = read.getPath().toStdString();
    std::vector<SceneOps::SceneLayerStackRow> stackRows;

    if (!read.readStage([&](const SceneStage* stage) {
            if (stage) {
                SceneOps::getStageLayerStackRows(*stage, path, &stackRows);
            }
        })) {
        return false;
    }
    if (!read.readStage([&](const SceneStage* stage) {
            if (stage) {
                SceneOps::getArcLayerStackRows(*stage, path, &stackRows);
            }
        })) {
        return false;
    }
    rows->reserve(stackRows.size());
    for (const SceneOps::SceneLayerStackRow& row : stackRows) {
        rows->push_back(layerStackRow(row));
    }

    return true;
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
        return parent.isValid() ? 0 : shownCount();
    }

    int columnCount(const QModelIndex& parent = QModelIndex()) const override
    {
        return parent.isValid() ? 0 : (int)_headers.size();
    }

    QVariant data(const QModelIndex& index,
                  int role) const override
    {
        const InspectorCell* found = cellAt(index);
        if (!found) {
            return QVariant();
        }
        const InspectorCell& cell = *found;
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
        if ((role == Qt::BackgroundRole) && (cell.highlight || cell.differs)) {
            return markedRowColor();
        }
        if (role == kDiffersRole) {
            return cell.differs;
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
        if (!index.isValid() || (index.row() < 0) || (index.row() >= shownCount())) {
            return nullptr;
        }
        const InspectorRow& row = _rows[rowOf(index.row())];
        if (index.column() >= (int)row.size()) {
            return nullptr;
        }

        return &row[index.column()];
    }

    /**
     * @brief The same rows at another frame or after a sync keep the view's scroll position and
     * selection. compared rows, read in compare mode, are left out when they differ in nothing and
     * only differences are shown; headers name their columns.
     **/
    void setRows(std::vector<InspectorRow> rows,
                 const QStringList& headers,
                 bool compared)
    {
        const std::vector<int> shown = shownRowsOf(rows, compared);
        bool sameRows = (headers == _headers) && (rows.size() == _rows.size()) && (shown == _shown);

        for (std::size_t i = 0; sameRows && (i < rows.size()); ++i) {
            sameRows = rows[i][0].text == _rows[i][0].text;
        }
        if (sameRows) {
            _rows = std::move(rows);
            _compared = compared;
            if (shownCount() > 0) {
                Q_EMIT dataChanged(index(0, 0), index(rowCount() - 1, columnCount() - 1));
            }

            return;
        }
        beginResetModel();
        _headers = headers;
        _rows = std::move(rows);
        _compared = compared;
        _shown = shown;
        endResetModel();
    }

    void setDifferencesOnly(bool differencesOnly)
    {
        if (differencesOnly == _differencesOnly) {
            return;
        }
        beginResetModel();
        _differencesOnly = differencesOnly;
        _shown = shownRowsOf(_rows, _compared);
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
        if (shownCount() > 0) {
            Q_EMIT dataChanged(index(0, 0), index(rowCount() - 1, columnCount() - 1), { Qt::ForegroundRole });
        }
    }

    bool isCompared() const
    {
        return _compared;
    }

private:
    bool isFiltered(bool compared) const
    {
        return compared && _differencesOnly;
    }

    // The rows of rows shown when filtered, in order.
    std::vector<int> shownRowsOf(const std::vector<InspectorRow>& rows,
                                 bool compared) const
    {
        std::vector<int> shown;

        if (!isFiltered(compared)) {
            return shown;
        }
        for (std::size_t i = 0; i < rows.size(); ++i) {
            if (!rows[i].empty() && rows[i][0].differs) {
                shown.push_back((int)i);
            }
        }

        return shown;
    }

    int shownCount() const
    {
        return isFiltered(_compared) ? (int)_shown.size() : (int)_rows.size();
    }

    std::size_t rowOf(int shownRow) const
    {
        return isFiltered(_compared) ? (std::size_t)_shown[shownRow] : (std::size_t)shownRow;
    }

    QStringList _headers;
    std::vector<InspectorRow> _rows;
    bool _compared = false;
    bool _differencesOnly = false;
    std::vector<int> _shown;
    bool _stale = false;
    QColor _staleColor;
};

// Paints a bar at the left edge of the first cell of a row whose two sides differ.
class DifferenceBarDelegate
    : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;

    void paint(QPainter* painter,
               const QStyleOptionViewItem& option,
               const QModelIndex& index) const override
    {
        QStyledItemDelegate::paint(painter, option, index);
        if (!index.data(kDiffersRole).toBool()) {
            return;
        }
        const int kBarWidth = 3;
        painter->fillRect(QRect(option.rect.left(), option.rect.top(), kBarWidth, option.rect.height()), option.palette.color(QPalette::Text));
    }
};

// A compared value starts with what tells the sides apart, so its end is the part to drop.
class ElideRightDelegate
    : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;

protected:
    void initStyleOption(QStyleOptionViewItem* option,
                         const QModelIndex& index) const override
    {
        QStyledItemDelegate::initStyleOption(option, index);
        option->textElideMode = Qt::ElideRight;
    }
};

class ResizeWatcher
    : public QObject {
public:
    ResizeWatcher(QWidget* watched,
                  const std::function<void()>& resized)
        : QObject(watched)
        , _resized(resized)
    {
        watched->installEventFilter(this);
    }

    bool eventFilter(QObject* watched,
                     QEvent* event) override
    {
        if (event->type() == QEvent::Resize) {
            _resized();
        }

        return QObject::eventFilter(watched, event);
    }

private:
    std::function<void()> _resized;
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
        , _headers(headers)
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
        _view->setItemDelegateForColumn(0, new DifferenceBarDelegate(_view));
        _view->setRootIsDecorated(false);
        _view->setUniformRowHeights(true);
        _view->setEditTriggers(QAbstractItemView::NoEditTriggers);
        _view->setSelectionBehavior(QAbstractItemView::SelectRows);
        _view->header()->setSectionResizeMode(QHeaderView::Interactive);
        _valueDelegate = new ElideRightDelegate(_view);
        QObject::connect(_model, &QAbstractItemModel::modelReset, _view, [this]() {
            _userSized = false;
            fitComparedColumns();
        });
        QObject::connect(_view->header(), &QHeaderView::sectionResized, _view, [this](int logicalIndex, int, int) {
            const QHeaderView* header = _view->header();
            const bool stretched = header->stretchLastSection() && (header->visualIndex(logicalIndex) == header->count() - 1);
            if (!_fitting && !stretched && _model->isCompared()) {
                _userSized = true;
            }
        });
        new ResizeWatcher(_view->viewport(), [this]() {
            if (!_userSized) {
                fitComparedColumns();
            }
        });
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

    /**
     * @brief The columns of the rows read in compare mode; with none, the tab reads only the shown
     * prim. valueColumns are those holding either side's value, authorColumns either side's author.
     **/
    void setCompareHeaders(const QStringList& headers,
                           const std::vector<int>& valueColumns,
                           const std::vector<int>& authorColumns)
    {
        _compareHeaders = headers;
        _compareValueColumns = valueColumns;
        _compareAuthorColumns = authorColumns;
    }

    bool compares() const
    {
        return !_compareHeaders.isEmpty();
    }

    // Keeps the selected row selected when it stays shown.
    void setDifferencesOnly(bool differencesOnly)
    {
        bool hadSelection = false;
        const QString selectedName = selectedFirstText(&hadSelection);

        _model->setDifferencesOnly(differencesOnly);
        if (hadSelection) {
            reselect(selectedName);
        }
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

        return showRows(std::move(*rows), *header, compares() && read.isComparing());
    }

    // What shows rows read on the worker thread, to run on the main thread. compared rows have
    // the compare mode's columns.
    std::function<void()> showRows(std::vector<InspectorRow> rows,
                                   const QString& header,
                                   bool compared)
    {
        std::shared_ptr<std::vector<InspectorRow>> shown = std::make_shared<std::vector<InspectorRow>>(std::move(rows));

        return [this, shown, header, compared]() { applyRows(std::move(*shown), header, compared); };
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
        _model->setRows(std::vector<InspectorRow>(), _headers, false);
        if (_header) {
            _header->clear();
        }
    }

    void clearSelection() override
    {
        _view->selectionModel()->clear();
    }

private:
    // A reset drops the selection without a signal, and the same rows keep it without one, yet the
    // selected row's cells may have changed: a property keyed since tells the Time Samples tab only
    // through _rowSelected.
    void applyRows(std::vector<InspectorRow> rows,
                   const QString& header,
                   bool compared)
    {
        bool hadSelection = false;
        const QString selectedName = selectedFirstText(&hadSelection);

        _model->setRows(std::move(rows), compared ? _compareHeaders : _headers, compared);
        if (_header) {
            _header->setText(header);
        }
        if (hadSelection) {
            reselect(selectedName);
        }
    }

    /**
     * @brief In compare mode, sizes the columns so both sides show side by side in the viewport:
     * one array value fitted to its text would push the other side out of view. The value columns
     * share what the other columns, each capped at a share of the viewport, leave.
     **/
    void fitComparedColumns()
    {
        const bool compared = _model->isCompared();
        for (const int column : _compareValueColumns) {
            _view->setItemDelegateForColumn(column, compared ? _valueDelegate : nullptr);
        }
        if (!compared || _compareValueColumns.empty()) {
            return;
        }
        QHeaderView* header = _view->header();
        const int available = _view->viewport()->width();
        const int columns = header->count();
        const int kMinValueWidth = 80;
        const int kPadding = 12;
        std::vector<int> widths(columns, 0);
        int used = 0;

        for (int column = 0; column < columns; ++column) {
            if (std::find(_compareValueColumns.begin(), _compareValueColumns.end(), column) != _compareValueColumns.end()) {
                continue;
            }
            const bool author = std::find(_compareAuthorColumns.begin(), _compareAuthorColumns.end(), column) != _compareAuthorColumns.end();
            const int cap = available / (author ? 8 : 5);
            const int wanted = std::max(header->sectionSizeHint(column), static_cast<const QAbstractItemView*>(_view)->sizeHintForColumn(column)) + kPadding;
            widths[column] = std::max(header->sectionSizeHint(column), std::min(wanted, cap));
            used += widths[column];
        }
        const int valueWidth = std::max(kMinValueWidth, (available - used) / (int)_compareValueColumns.size());
        for (const int column : _compareValueColumns) {
            if (column < columns) {
                widths[column] = valueWidth;
            }
        }
        _fitting = true;
        for (int column = 0; column < columns; ++column) {
            header->resizeSection(column, widths[column]);
        }
        _fitting = false;
    }

    // The first cell's text of the selected row; *selected says whether one is.
    QString selectedFirstText(bool* selected) const
    {
        const QModelIndexList rows = _view->selectionModel()->selectedRows();
        const InspectorCell* cell = rows.isEmpty() ? nullptr : _model->cellAt(rows.front());

        *selected = (cell != nullptr);

        return cell ? cell->text : QString();
    }

    void reselect(const QString& selectedName)
    {
        if (!_rowSelected) {
            return;
        }
        const QModelIndexList after = _view->selectionModel()->selectedRows();
        if (!after.isEmpty()) {
            _rowSelected(_model->cellAt(after.front()));

            return;
        }
        for (int row = 0; row < _model->rowCount(); ++row) {
            const QModelIndex index = _model->index(row, 0);
            const InspectorCell* cell = _model->cellAt(index);
            if (cell && (cell->text == selectedName)) {
                _view->selectionModel()->setCurrentIndex(index, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);

                return;
            }
        }
        _rowSelected(nullptr);
    }

    QString _title;
    QStringList _headers;
    QStringList _compareHeaders;
    std::vector<int> _compareValueColumns;
    std::vector<int> _compareAuthorColumns;
    QStyledItemDelegate* _valueDelegate = nullptr;
    // Set while fitComparedColumns() sizes the columns, which is not the user resizing them.
    bool _fitting = false;
    // The user sized a compared column since the last reset; fitting again would undo it.
    bool _userSized = false;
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
        // Sized to its longest item, the combo would hold the whole panel wider than a narrow pane.
        _mode->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        _mode->setMinimumContentsLength(6);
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

struct CsvField {
    QString text;
    PXR_NS::VtValue value;
};

QString
csvOf(const std::vector<std::vector<CsvField>>& rows,
      const std::atomic<bool>* cancelled)
{
    QStringList lines;

    lines << QString::fromUtf8("frame,timeCode,value");
    for (const std::vector<CsvField>& row : rows) {
        QStringList fields;
        for (const CsvField& cell : row) {
            if (cancelled && *cancelled) {
                return QString();
            }
            QString field = cell.value.IsEmpty() ? cell.text : QString::fromStdString(SceneOps::valueText(cell.value, std::numeric_limits<std::size_t>::max(), cancelled));
            if (field.contains(QLatin1Char(',')) || field.contains(QLatin1Char('"')) || field.contains(QLatin1Char('\n'))) {
                field.replace(QLatin1Char('"'), QString::fromUtf8("\"\""));
                field = QString::fromUtf8("\"") + field + QString::fromUtf8("\"");
            }
            fields << field;
        }
        lines << fields.join(QLatin1Char(','));
    }

    return lines.join(QLatin1Char('\n')) + QString::fromUtf8("\n");
}

// Values too long for their cells can be millions of elements each, so their text is made on a
// worker, behind a dialog that can cancel it. The clipboard is only set by a copy that finished.
class CsvCopy
    : public QObject {
public:
    CsvCopy(std::vector<std::vector<CsvField>> rows,
            QWidget* parent)
        : QObject(parent)
        , _progress(new QProgressDialog(ScenePrimInspector::tr("Copying samples%1").arg(QChar(0x2026)), ScenePrimInspector::tr("Cancel"), 0, 0, parent))
    {
        _progress->setObjectName(QString::fromUtf8("sceneGraphTimeSamplesCopying"));
        _progress->setWindowModality(Qt::NonModal);
        _progress->setMinimumDuration(500);
        _progress->setValue(0);
        QObject::connect(_progress.data(), &QProgressDialog::canceled, this, [this]() {
            _cancelled = true;
            deleteLater();
        });
        std::shared_ptr<const std::vector<std::vector<CsvField>>> shared = std::make_shared<const std::vector<std::vector<CsvField>>>(std::move(rows));
        _worker = std::thread([this, shared]() {
            const QString csv = csvOf(*shared, &_cancelled);
            if (_cancelled) {
                return;
            }
            QMetaObject::invokeMethod(this, [this, csv]() { finish(csv); }, Qt::QueuedConnection);
        });
    }

    ~CsvCopy() override
    {
        _cancelled = true;
        _worker.join();
        if (_progress) {
            _progress->deleteLater();
        }
    }

private:
    void finish(const QString& csv)
    {
        QApplication::clipboard()->setText(csv);
        deleteLater();
    }

    QPointer<QProgressDialog> _progress;
    std::atomic<bool> _cancelled { false };
    std::thread _worker;
};

// Compare To: None, then the nodes it may compare with, listed afresh each time the list opens.
class CompareNodeChooser
    : public QComboBox {
public:
    explicit CompareNodeChooser(QWidget* parent)
        : QComboBox(parent)
    {
        addItem(ScenePrimInspector::tr("None"), QString());
    }

    std::function<QStringList()> candidates;

    // Lists None and the candidates, keeping the current node, without announcing a change.
    void populate()
    {
        const QString current = currentData().toString();
        const bool blocked = blockSignals(true);

        clear();
        addItem(ScenePrimInspector::tr("None"), QString());
        QStringList names = candidates ? candidates() : QStringList();
        if (!current.isEmpty() && !names.contains(current)) {
            names << current;
        }
        names.sort();
        for (const QString& name : names) {
            addItem(name, name);
        }
        setCurrentIndex(std::max(0, findData(current)));
        blockSignals(blocked);
    }

    void showPopup() override
    {
        populate();
        QComboBox::showPopup();
    }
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
                                               const ViewerInstancePtr& viewer,
                                               const std::atomic<bool>& rereadOwed,
                                               const std::function<bool(const std::function<void()>& show)>& showFirst,
                                               const ScenePrimInspectorCompare& compare)
    : _source(source)
    , _path(path)
    , _property(property)
    , _frame(frame)
    , _framesPerSecond(framesPerSecond)
    , _latestGeneration(latestGeneration)
    , _generation(generation)
    , _node(node)
    , _viewer(viewer)
    , _rereadOwed(rereadOwed)
    , _showFirst(showFirst)
    , _compare(compare)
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
ScenePrimInspectorRead::isOutdated() const
{
    return isCancelled() || _rereadOwed;
}

bool
ScenePrimInspectorRead::showFirst(const std::function<void()>& show) const
{
    if (isCancelled()) {
        return false;
    }

    return !_showFirst || _showFirst(show);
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

bool
ScenePrimInspectorRead::isComparing() const
{
    return (bool)_compare.source;
}

const ScenePrimInspectorCompare&
ScenePrimInspectorRead::getCompare() const
{
    return _compare;
}

bool
ScenePrimInspectorRead::readCompareStage(const std::function<void(const SceneStage* stage)>& read) const
{
    if (!_compare.source || isCancelled()) {
        return false;
    }
    bool ran = false;
    _compare.source->readStage([&](const SceneStage* stage) {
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
        ScenePrimInspectorCompare compare;
    };

    ScenePrimInspector* inspector;
    QLabel* primLabel = nullptr;
    CompareNodeChooser* compareChooser = nullptr;
    QLineEdit* comparePathEdit = nullptr;
    QLabel* compareStatus = nullptr;
    QCheckBox* differencesOnly = nullptr;
    QLabel* compareNote = nullptr;
    // The tabs that show both sides in compare mode.
    std::vector<InspectorTableTab*> comparedTabs;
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
    // The compared stage and node; its path is the Compare Path field's, read at each read.
    ScenePrimInspectorCompare compare;
    std::function<void(const QString&)> compareChosen;
    // What the read under way was asked for, with no tab when none is under way.
    Request running;
    U64 runningEditCount = 0;
    U64 runningCompareEditCount = 0;
    bool rereadWhenDone = false;
    // rereadWhenDone for the worker.
    std::atomic<bool> rereadOwed { false };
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
    QWidget* attributesPage = nullptr;

    std::atomic<U64> generation { 0 };
    bool holdReads = false;
    bool holdComputed = false;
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
        inspector->setProperty("natronSceneGraphInspectorCompareNode", compareChooser ? compareChooser->currentData().toString() : QString());
        inspector->setProperty("natronSceneGraphInspectorComparePath", compare.source ? comparePath() : QString());
        inspector->setProperty("natronSceneGraphInspectorCompareStatus", compareStatus ? compareStatus->text() : QString());
        inspector->setProperty("natronSceneGraphInspectorDifferencesOnly", differencesOnly && differencesOnly->isChecked());
    }

    // Enables Differences Only while comparing, and says when the tab shown compares nothing.
    void updateCompareControls()
    {
        const bool comparing = (bool)compare.source;
        bool tabCompares = false;
        QWidget* shown = tabWidget ? tabWidget->currentWidget() : nullptr;

        for (const InspectorTableTab* tab : comparedTabs) {
            tabCompares = tabCompares || (tab->getWidget() == shown);
        }
        if (differencesOnly) {
            differencesOnly->setEnabled(comparing);
        }
        if (compareNote) {
            compareNote->setVisible(comparing && shown && !tabCompares);
        }
    }

    // The prim compared: the Compare Path field's, or the shown prim's when it is empty.
    QString comparePath() const
    {
        const QString typed = comparePathEdit ? comparePathEdit->text().trimmed() : QString();

        return typed.isEmpty() ? path : typed;
    }

    void setCompareStatus(const QString& message)
    {
        compareStatus->setText(message);
        compareStatus->setToolTip(message);
        compareStatus->setVisible(!message.isEmpty());
        publishState();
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
            // Left to itself, the tab bar would move on to whichever tab follows.
            if (!enabled && (tabWidget->currentIndex() == index)) {
                tabWidget->setCurrentWidget(attributesPage);
            }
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
        rereadOwed = false;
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

    void setHoldComputed(bool hold)
    {
        {
            std::lock_guard<std::mutex> lock(queueMutex);
            holdComputed = hold;
        }
        queueChanged.notify_all();
    }

    bool readUnderWayIsFor(const ScenePrimInspectorTab* tab) const
    {
        if (!running.tab || (running.tab != tab) || (running.source != source) || (running.path != path) || (running.property != property) || (running.node != node) || (running.viewer != viewer.lock()) || (runningEditCount != source->getEditCount())) {
            return false;
        }
        if (running.compare.source != compare.source) {
            return false;
        }

        return !compare.source || ((running.compare.node == compare.node) && (running.compare.path == comparePath()) && (runningCompareEditCount == compare.source->getEditCount()));
    }

    void startRead()
    {
        const int shownTab = tabWidget->currentIndex();

        // Caches fill only when a read completes, so a slow read replaced on every frame of playback
        // would never show anything.
        if (inspector->isVisible() && (shownTab >= 0) && readUnderWayIsFor(tabs[shownTab].get())) {
            rereadWhenDone = tabs[shownTab]->readsAtFrame() && ((running.frame != frame) || (running.framesPerSecond != framesPerSecond));
            rereadOwed = rereadWhenDone;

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
            request.compare = compare;
            if (compare.source) {
                request.compare.path = comparePath();
            }
            hasRequest = true;
            running = request;
        }
        runningEditCount = source->getEditCount();
        runningCompareEditCount = compare.source ? compare.source->getEditCount() : 0;
        queueChanged.notify_one();
        publishState();
    }

    void onReadEnded(U64 readGeneration,
                     const QString& readPath,
                     const std::function<void()>& show)
    {
        if (readGeneration == generation) {
            running = Request();
            rereadOwed = false;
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

    // The rows stay busy, as the read goes on.
    void onReadShownFirst(U64 readGeneration,
                          const QString& readPath,
                          const std::function<void()>& show)
    {
        if (readGeneration != generation) {
            return;
        }
        show();
        greyTimer.stop();
        setShownPath(readPath);
        setStale(false);
    }

    // Worker only.
    bool showFirst(U64 readGeneration,
                   const QString& readPath,
                   const std::function<void()>& show)
    {
        if (readGeneration != generation) {
            return false;
        }
        QMetaObject::invokeMethod(inspector, [this, readGeneration, readPath, show]() { onReadShownFirst(readGeneration, readPath, show); }, Qt::QueuedConnection);
        std::unique_lock<std::mutex> lock(queueMutex);
        queueChanged.wait(lock, [this, readGeneration]() { return quit || !holdComputed || (readGeneration != generation); });

        return !quit && (readGeneration == generation);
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
                const U64 readGeneration = next.generation;
                const QString readPath = next.path;
                const std::function<bool(const std::function<void()>& show)> showRowsFirst = [this, readGeneration, readPath](const std::function<void()>& show) { return showFirst(readGeneration, readPath, show); };
                const ScenePrimInspectorRead read(next.source, next.path, next.property, next.frame, next.framesPerSecond, generation, next.generation, next.node, next.viewer, rereadOwed, showRowsFirst, next.compare);
                show = next.tab->read(read);
            }
            next.source.reset();
            next.node.reset();
            next.viewer.reset();
            next.compare = ScenePrimInspectorCompare();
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

    QHBoxLayout* compareRow = new QHBoxLayout;
    compareRow->setContentsMargins(4, 0, 4, 0);
    compareRow->setSpacing(4);
    QLabel* compareLabel = new QLabel(tr("Compare To"), this);
    compareRow->addWidget(compareLabel);
    _imp->compareChooser = new CompareNodeChooser(this);
    _imp->compareChooser->setObjectName(QString::fromUtf8("sceneGraphInspectorCompareNode"));
    _imp->compareChooser->setToolTip(tr("The node whose scene the prim is compared with, at the same frame: B, beside the shown node's A. None compares nothing."));
    // Long node names must not set the panel's minimum width.
    _imp->compareChooser->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    _imp->compareChooser->setMinimumContentsLength(10);
    compareLabel->setBuddy(_imp->compareChooser);
    compareRow->addWidget(_imp->compareChooser, 1);
    QLabel* comparePathLabel = new QLabel(tr("Compare Path"), this);
    compareRow->addWidget(comparePathLabel);
    _imp->comparePathEdit = new QLineEdit(this);
    _imp->comparePathEdit->setObjectName(QString::fromUtf8("sceneGraphInspectorComparePath"));
    _imp->comparePathEdit->setPlaceholderText(tr("Selected prim"));
    _imp->comparePathEdit->setToolTip(tr("The prim of the compared scene. Empty compares the prim of the same path as the selected one."));
    _imp->comparePathEdit->setClearButtonEnabled(true);
    comparePathLabel->setBuddy(_imp->comparePathEdit);
    compareRow->addWidget(_imp->comparePathEdit, 1);
    _imp->differencesOnly = new QCheckBox(tr("Differences Only"), this);
    _imp->differencesOnly->setObjectName(QString::fromUtf8("sceneGraphInspectorDifferencesOnly"));
    _imp->differencesOnly->setToolTip(tr("Hides the rows of Attributes, Relationships and Metadata whose two sides are the same."));
    _imp->differencesOnly->setEnabled(false);
    compareRow->addWidget(_imp->differencesOnly);
    layout->addLayout(compareRow);
    _imp->compareStatus = new QLabel(this);
    _imp->compareStatus->setObjectName(QString::fromUtf8("sceneGraphInspectorCompareStatus"));
    _imp->compareStatus->setContentsMargins(4, 0, 4, 0);
    _imp->compareStatus->setWordWrap(true);
    _imp->compareStatus->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    _imp->compareStatus->setVisible(false);
    layout->addWidget(_imp->compareStatus);
    _imp->compareNote = new QLabel(tr("This tab shows A only: it does not compare."), this);
    _imp->compareNote->setObjectName(QString::fromUtf8("sceneGraphInspectorCompareNote"));
    _imp->compareNote->setContentsMargins(4, 0, 4, 0);
    _imp->compareNote->setWordWrap(true);
    _imp->compareNote->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    _imp->compareNote->setVisible(false);
    layout->addWidget(_imp->compareNote);
    QObject::connect(_imp->compareChooser, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int index) {
        const QString name = _imp->compareChooser->itemData(index).toString();
        _imp->publishState();
        if (_imp->compareChosen) {
            _imp->compareChosen(name);
        }
    });
    QObject::connect(_imp->comparePathEdit, &QLineEdit::editingFinished, this, [this]() {
        if (_imp->compare.source) {
            _imp->startRead();
        }
        _imp->publishState();
    });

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
    QObject::connect(_imp->tabWidget, &QTabWidget::currentChanged, this, [this]() {
        _imp->updateCompareControls();
        _imp->startRead();
    });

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
    const std::shared_ptr<BoundsCache> boundsCache = std::make_shared<BoundsCache>();
    // Set once the tab exists, before the worker starts.
    const std::shared_ptr<InspectorTableTab*> attributesTab = std::make_shared<InspectorTableTab*>(nullptr);
    const auto readAttributeRows = [decompose, boundsCache, attributesTab](const ScenePrimInspectorRead& read, std::vector<InspectorRow>* rows) {
        const auto showFirst = [&read, attributesTab](std::vector<InspectorRow> first) { return read.showFirst((*attributesTab)->showRows(std::move(first), QString(), false)); };

        return readAttributes(read, *decompose, boundsCache.get(), showFirst, rows);
    };
    InspectorTableTab* attributes = addTableTab(new InspectorTableTab(tr("Attributes"), QString::fromUtf8("sceneGraphAttributes"), QStringList() << tr("Attribute") << tr("Type") << tr("Value") << tr("Source") << tr("Authored By"), readAttributeRows, true));
    attributes->setCompareHeaders(QStringList() << tr("Attribute") << tr("Type") << tr("Value A") << tr("Authored By A") << tr("Value B") << tr("Authored By B"), { 2, 4 }, { 3, 5 });
    *attributesTab = attributes;
    _imp->attributesPage = attributes->getWidget();
    // Long computed names keep both ends, which tell them apart.
    attributes->getView()->setTextElideMode(Qt::ElideMiddle);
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
    relationships->setCompareHeaders(QStringList() << tr("Relationship") << tr("Targets A") << tr("Authored By A") << tr("Targets B") << tr("Authored By B"), { 1, 3 }, { 2, 4 });
    const std::shared_ptr<TimeSamplesCache> timeSamplesCache = std::make_shared<TimeSamplesCache>();
    InspectorTableTab* timeSamples = addTableTab(new InspectorTableTab(tr("Time Samples"), QString::fromUtf8("sceneGraphTimeSamples"), QStringList() << tr("Frame") << tr("Time Code") << tr("Value"), [timeSamplesCache](const ScenePrimInspectorRead& read, std::vector<InspectorRow>* rows) { return readTimeSamples(read, rows, timeSamplesCache.get()); }, true));
    QTreeView* samplesView = timeSamples->getView();
    samplesView->setSelectionMode(QAbstractItemView::ExtendedSelection);
    samplesView->setContextMenuPolicy(Qt::ActionsContextMenu);
    QAction* copyCsv = new QAction(tr("Copy CSV"), samplesView);
    copyCsv->setObjectName(QString::fromUtf8("sceneGraphTimeSamplesCopyCsv"));
    samplesView->addAction(copyCsv);
    QObject::connect(copyCsv, &QAction::triggered, samplesView, [timeSamples, samplesView]() {
        const InspectorTableModel* model = timeSamples->getModel();
        QModelIndexList selected = timeSamples->getView()->selectionModel()->selectedRows();
        std::sort(selected.begin(), selected.end(), [](const QModelIndex& a, const QModelIndex& b) { return a.row() < b.row(); });
        std::vector<std::vector<CsvField>> rows;
        bool anyCut = false;
        rows.reserve(selected.size());
        for (const QModelIndex& index : selected) {
            std::vector<CsvField> fields;
            for (int column = 0; column < 3; ++column) {
                const InspectorCell* cell = model->cellAt(model->index(index.row(), column));
                fields.push_back(cell ? CsvField { cell->text, cell->value } : CsvField());
                anyCut = anyCut || (cell && cell->cut);
            }
            rows.push_back(std::move(fields));
        }
        if (!anyCut) {
            QApplication::clipboard()->setText(csvOf(rows, nullptr));

            return;
        }
        new CsvCopy(std::move(rows), samplesView);
    });
    _imp->timeSamplesPage = timeSamples->getWidget();

    InspectorTableTab* metadata = addTableTab(new InspectorTableTab(tr("Metadata"), QString::fromUtf8("sceneGraphMetadata"), QStringList() << tr("Field") << tr("Value") << tr("Authored By"),
                                                                    readMetadata, false, "sceneGraphMetadataHeader"));
    metadata->setCompareHeaders(QStringList() << tr("Field") << tr("Value A") << tr("Authored By A") << tr("Value B") << tr("Authored By B"), { 1, 3 }, { 2, 4 });
    _imp->comparedTabs = { attributes, relationships, metadata };
    QObject::connect(_imp->differencesOnly, &QCheckBox::toggled, this, [this](bool on) {
        for (InspectorTableTab* tab : _imp->comparedTabs) {
            tab->setDifferencesOnly(on);
        }
        _imp->publishState();
    });
    const std::shared_ptr<CompositionCache> compositionCache = std::make_shared<CompositionCache>();
    addTableTab(new InspectorTableTab(tr("Composition"), QString::fromUtf8("sceneGraphComposition"), QStringList() << tr("Arc") << tr("Target Prim") << tr("Target Layer") << tr("Introduced By") << tr("Notes"), [this, compositionCache](const ScenePrimInspectorRead& read, std::vector<InspectorRow>* rows) { return readComposition(read, rows, compositionCache.get(), &_imp->compositionQueries); }, false));
    InspectorTableTab* layerStack = addTableTab(new InspectorTableTab(tr("Layer Stack"), QString::fromUtf8("sceneGraphLayerStack"),
                                                                      QStringList() << tr("Layer") << tr("Spec") << tr("Node") << tr("Offset") << tr("Scale"), readLayerStack, false));
    layerStack->setReadsWithoutPrim(true);
    layerStack->getView()->setToolTip(tr("The stage's layers, strongest first, then the layers each arc of the prim brings in. "
                                         "A marked, bold layer holds a spec for the prim. Double-click a node to open its panel."));

    addTableTab(new InspectorTableTab(tr("Opinions"), QString::fromUtf8("sceneGraphOpinions"),
                                      QStringList() << tr("Opinion") << tr("Authored By") << tr("Layer") << tr("Value") << tr("Layer Offset"), readOpinions, true));
    addTab(std::make_unique<LayerTextTab>(&_imp->definitionReads));

    attributes->setRowSelected([this](const InspectorCell* cell) {
        _imp->property = (cell && !cell->computed) ? cell->text : QString();
        _imp->setTimeSamplesEnabled(cell && !cell->computed && cell->sampled);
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
ScenePrimInspector::setCompareCandidates(const std::function<QStringList()>& candidates)
{
    _imp->compareChooser->candidates = candidates;
}

void
ScenePrimInspector::setCompareChosen(const std::function<void(const QString& name)>& chosen)
{
    _imp->compareChosen = chosen;
}

void
ScenePrimInspector::setCompare(const SceneGraphStageSourcePtr& source,
                               const NodePtr& node)
{
    _imp->compare.source = source;
    _imp->compare.node = source ? node : NodePtr();
    _imp->updateCompareControls();
    _imp->publishState();
}

void
ScenePrimInspector::endCompare(const QString& message)
{
    const bool blocked = _imp->compareChooser->blockSignals(true);

    _imp->compareChooser->setCurrentIndex(0);
    _imp->compareChooser->blockSignals(blocked);
    const bool compared = (bool)_imp->compare.source;
    _imp->compare = ScenePrimInspectorCompare();
    _imp->updateCompareControls();
    _imp->setCompareStatus(message);
    if (compared) {
        _imp->startRead();
    }
}

void
ScenePrimInspector::setCompareStatus(const QString& message)
{
    _imp->setCompareStatus(message);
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
    const bool newPrim = path != _imp->path;

    // Set first: leaving the Time Samples tab below reads the tab it moves to.
    _imp->source = source;
    _imp->path = path;
    _imp->frame = frame;
    _imp->framesPerSecond = framesPerSecond;
    if (newPrim) {
        _imp->property.clear();
        _imp->setTimeSamplesEnabled(false);
        for (const std::unique_ptr<ScenePrimInspectorTab>& tab : _imp->tabs) {
            tab->clearSelection();
        }
    }
    _imp->startRead();
}

bool
ScenePrimInspector::event(QEvent* e)
{
    if (e->type() == QEvent::DynamicPropertyChange) {
        QDynamicPropertyChangeEvent* change = static_cast<QDynamicPropertyChangeEvent*>(e);
        if (change->propertyName() == "natronSceneGraphInspectorHoldReads") {
            _imp->setHoldReads(property("natronSceneGraphInspectorHoldReads").toBool());
        } else if (change->propertyName() == "natronSceneGraphInspectorHoldComputed") {
            _imp->setHoldComputed(property("natronSceneGraphInspectorHoldComputed").toBool());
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
