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

#include "LightMixerModel.h"

#include <algorithm>
#include <map>
#include <set>

#include <QApplication>
#include <QtGui/QColor>
#include <QtGui/QFont>
#include <QtGui/QPalette>

#include "Engine/AppInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Project.h"
#include "Engine/ProjectColorManagement.h"
#include "Engine/PythonUndoCommands.h"
#include "Engine/UndoRecorder.h"

NATRON_NAMESPACE_ENTER

namespace {
struct LightEntry {
    LightMixerRow row;
    bool missing = false;
};

struct Item {
    // Into the entries for a light row, -1 for a group row.
    int light = -1;
    // Into the groups for a group row, -1 for a light row.
    int group = -1;
    int parent = -1;
    int indexInParent = 0;
    std::vector<int> children;
};

USDLightMixer*
mixerOf(const KnobIPtr& knob)
{
    return knob ? dynamic_cast<USDLightMixer*>(knob->getHolder()) : nullptr;
}

bool
isBoolColumn(int column)
{
    return (column == LightMixerModel::eColumnEnable) || (column == LightMixerModel::eColumnMute) || (column == LightMixerModel::eColumnSolo) || (column == LightMixerModel::eColumnNormalize);
}

bool
isNumberColumn(int column)
{
    return (column == LightMixerModel::eColumnIntensity) || (column == LightMixerModel::eColumnExposure) || (column == LightMixerModel::eColumnColorTemperature) || (column == LightMixerModel::eColumnDiffuse) || (column == LightMixerModel::eColumnSpecular);
}

QString
columnTitle(int column)
{
    switch (column) {
    case LightMixerModel::eColumnPath:
        return LightMixerModel::tr("Path");
    case LightMixerModel::eColumnType:
        return LightMixerModel::tr("Type");
    case LightMixerModel::eColumnEnable:
        return LightMixerModel::tr("Enable");
    case LightMixerModel::eColumnMute:
        return LightMixerModel::tr("Mute");
    case LightMixerModel::eColumnSolo:
        return LightMixerModel::tr("Solo");
    case LightMixerModel::eColumnIntensity:
        return LightMixerModel::tr("Intensity");
    case LightMixerModel::eColumnExposure:
        return LightMixerModel::tr("Exposure");
    case LightMixerModel::eColumnColor:
        return LightMixerModel::tr("Color");
    case LightMixerModel::eColumnColorTemperature:
        return LightMixerModel::tr("Color Temperature");
    case LightMixerModel::eColumnDiffuse:
        return LightMixerModel::tr("Diffuse");
    case LightMixerModel::eColumnSpecular:
        return LightMixerModel::tr("Specular");
    case LightMixerModel::eColumnNormalize:
        return LightMixerModel::tr("Normalize");
    default:
        return QString();
    }
}

QString
columnToolTip(int column)
{
    switch (column) {
    case LightMixerModel::eColumnEnable:
        return LightMixerModel::tr("Whether the light is active. Off deactivates the light and every prim under it.");
    case LightMixerModel::eColumnMute:
        return LightMixerModel::tr("Hides the light from the render. A muted light stays hidden even when soloed.");
    case LightMixerModel::eColumnSolo:
        return LightMixerModel::tr("While any light is soloed, every listed light that is not soloed is hidden.");
    case LightMixerModel::eColumnIntensity:
        return LightMixerModel::tr("The light's intensity. On a group row, the master intensity its members are multiplied by.");
    case LightMixerModel::eColumnExposure:
        return LightMixerModel::tr("The light's exposure. On a group row, the master exposure added to its members'.");
    case LightMixerModel::eColumnColor:
        return LightMixerModel::tr("The light's colour, in the project working space. On a group row, the tint its members' colour is "
                                   "multiplied by. Double-click to open the colour picker.");
    case LightMixerModel::eColumnColorTemperature:
        return LightMixerModel::tr("The checkbox enables the colour temperature; the value is the blackbody temperature in kelvin.");
    case LightMixerModel::eColumnDiffuse:
        return LightMixerModel::tr("The light's multiplier on diffuse reflection.");
    case LightMixerModel::eColumnSpecular:
        return LightMixerModel::tr("The light's multiplier on specular reflection.");
    case LightMixerModel::eColumnNormalize:
        return LightMixerModel::tr("Divides the light's power by its area, so resizing it keeps its brightness.");
    default:
        return QString();
    }
}

// The override knob a light's cell edits; check picks the checkbox of the Color Temperature cell.
KnobIPtr
lightKnobOf(const LightMixerOverrides& overrides,
            int column,
            bool check)
{
    switch (column) {
    case LightMixerModel::eColumnEnable:
        return overrides.enable;
    case LightMixerModel::eColumnMute:
        return overrides.mute;
    case LightMixerModel::eColumnSolo:
        return overrides.solo;
    case LightMixerModel::eColumnIntensity:
        return overrides.intensity;
    case LightMixerModel::eColumnExposure:
        return overrides.exposure;
    case LightMixerModel::eColumnColor:
        return overrides.color;
    case LightMixerModel::eColumnColorTemperature:
        if (check) {
            return overrides.enableColorTemperature;
        }

        return overrides.colorTemperature;
    case LightMixerModel::eColumnDiffuse:
        return overrides.diffuse;
    case LightMixerModel::eColumnSpecular:
        return overrides.specular;
    case LightMixerModel::eColumnNormalize:
        return overrides.normalize;
    default:
        return KnobIPtr();
    }
}

KnobIPtr
groupKnobOf(const LightMixerGroup& group,
            int column)
{
    switch (column) {
    case LightMixerModel::eColumnIntensity:
        return group.masterIntensity;
    case LightMixerModel::eColumnExposure:
        return group.masterExposure;
    case LightMixerModel::eColumnColor:
        return group.tint;
    default:
        return KnobIPtr();
    }
}

bool
isHiddenInInput(const LightMixerValues& values)
{
    return values.visibility == "invisible";
}

bool
inputBool(const LightMixerValues& values,
          int column)
{
    switch (column) {
    case LightMixerModel::eColumnEnable:
        return values.active;
    case LightMixerModel::eColumnMute:
        return isHiddenInInput(values);
    case LightMixerModel::eColumnColorTemperature:
        return values.enableColorTemperature;
    case LightMixerModel::eColumnNormalize:
        return values.normalize;
    default:
        return false;
    }
}

double
inputDouble(const LightMixerValues& values,
            int column)
{
    switch (column) {
    case LightMixerModel::eColumnIntensity:
        return values.intensity;
    case LightMixerModel::eColumnExposure:
        return values.exposure;
    case LightMixerModel::eColumnColorTemperature:
        return values.colorTemperature;
    case LightMixerModel::eColumnDiffuse:
        return values.diffuse;
    case LightMixerModel::eColumnSpecular:
        return values.specular;
    default:
        return 0.;
    }
}

bool
findGroup(USDLightMixer* mixer,
          int groupIndex,
          LightMixerGroup* found)
{
    for (const LightMixerGroup& group : mixer->getLightGroups()) {
        if (group.index == groupIndex) {
            *found = group;

            return true;
        }
    }

    return false;
}

/**
 * The override knob of the light at path the cell edits, after recording it and its authored
 * toggle in the open undo step. The toggle is recorded first so that undoing, which replays the
 * step backwards, restores the value before the toggle, which a restored value could turn on.
 **/
KnobIPtr
prepareLightEdit(USDLightMixer* mixer,
                 const std::string& path,
                 const LightMixerValues* seed,
                 int column,
                 bool check)
{
    LightMixerOverrides overrides;

    if (!mixer->findLightOverrides(path, &overrides)) {
        if (!seed) {
            return KnobIPtr();
        }
        overrides = mixer->ensureLightOverrides(path, seed);
    }
    KnobIPtr knob = lightKnobOf(overrides, column, check);
    if (!knob) {
        return KnobIPtr();
    }
    recordKnobEdit(mixer->getAuthoredCompanion(knob));
    recordKnobEdit(knob);

    return knob;
}

std::string
editLabel(int column)
{
    return LightMixerModel::tr("Edit %1").arg(columnTitle(column)).toStdString();
}
} // anonymous namespace

struct LightMixerModel::Implementation {
    KnobIWPtr tableKnob;
    std::vector<LightMixerRow> rows;
    bool listed = false;
    QString filter;
    std::vector<LightEntry> entries;
    std::map<std::string, int> entryOfPath;
    std::map<std::string, LightMixerOverrides> overrides;
    std::vector<LightMixerGroup> groups;
    std::vector<Item> items;
    std::vector<int> roots;
    std::vector<std::string> builtKey;

    USDLightMixer* mixer() const
    {
        return mixerOf(tableKnob.lock());
    }

    void loadKnobs()
    {
        overrides.clear();
        groups.clear();
        USDLightMixer* node = mixer();
        if (!node) {
            return;
        }
        for (const LightMixerOverrides& set : node->getLightOverrides()) {
            overrides[set.path] = set;
        }
        groups = node->getLightGroups();
    }

    // The overrides' paths and the groups' indices, which the rows are built from besides the listing.
    std::vector<std::string> structureKey() const
    {
        std::vector<std::string> key;
        USDLightMixer* node = mixer();

        if (!node) {
            return key;
        }
        for (const LightMixerOverrides& set : node->getLightOverrides()) {
            key.push_back(set.path);
        }
        std::sort(key.begin(), key.end());
        for (const LightMixerGroup& group : node->getLightGroups()) {
            key.push_back(std::string("\n") + std::to_string(group.index));
        }

        return key;
    }

    const Item* itemOf(const QModelIndex& index) const
    {
        if (!index.isValid()) {
            return nullptr;
        }
        const std::size_t id = std::size_t(index.internalId());

        return (id < items.size()) ? &items[id] : nullptr;
    }

    const LightEntry* entryOf(const QModelIndex& index) const
    {
        const Item* item = itemOf(index);

        return (item && (item->light >= 0)) ? &entries[item->light] : nullptr;
    }

    const LightMixerGroup* groupOf(const QModelIndex& index) const
    {
        const Item* item = itemOf(index);

        return (item && (item->group >= 0)) ? &groups[item->group] : nullptr;
    }

    const LightMixerOverrides* overridesOf(const std::string& path) const
    {
        std::map<std::string, LightMixerOverrides>::const_iterator found = overrides.find(path);

        return (found != overrides.end()) ? &found->second : nullptr;
    }

    // Whether the cell shows its override knob rather than the input's value.
    bool showsKnob(const LightEntry& entry,
                   const KnobIPtr& knob) const
    {
        if (!knob) {
            return false;
        }
        if (entry.missing) {
            return true;
        }
        USDLightMixer* node = mixer();
        KnobBoolPtr authored = node ? node->getAuthoredCompanion(knob) : KnobBoolPtr();

        return authored && authored->getValue();
    }

    bool lightBool(const LightEntry& entry,
                   int column) const
    {
        const LightMixerOverrides* set = overridesOf(entry.row.path);
        KnobBoolPtr knob = set ? std::dynamic_pointer_cast<KnobBool>(lightKnobOf(*set, column, true)) : KnobBoolPtr();

        // Unmuting authors no visibility, so a light the input hides stays hidden whatever Mute holds.
        if ((column == eColumnMute) && !entry.missing && isHiddenInInput(entry.row.values)) {
            return true;
        }
        if (showsKnob(entry, knob)) {
            return knob->getValue();
        }

        return inputBool(entry.row.values, column);
    }

    double lightDouble(const LightEntry& entry,
                       int column) const
    {
        const LightMixerOverrides* set = overridesOf(entry.row.path);
        KnobDoublePtr knob = set ? std::dynamic_pointer_cast<KnobDouble>(lightKnobOf(*set, column, false)) : KnobDoublePtr();

        if (showsKnob(entry, knob)) {
            return knob->getValue();
        }

        return inputDouble(entry.row.values, column);
    }

    bool isAuthored(const LightEntry& entry,
                    int column) const
    {
        const LightMixerOverrides* set = overridesOf(entry.row.path);
        USDLightMixer* node = mixer();

        if (!set || !node) {
            return false;
        }
        const bool checkable = (column == eColumnColorTemperature);
        for (int pass = 0; pass < (checkable ? 2 : 1); ++pass) {
            KnobBoolPtr authored = node->getAuthoredCompanion(lightKnobOf(*set, column, pass == 1));
            if (authored && authored->getValue()) {
                return true;
            }
        }

        return false;
    }

    bool passesFilter(const std::string& path) const
    {
        return filter.isEmpty() || QString::fromStdString(path).contains(filter, Qt::CaseInsensitive);
    }

    int addItem(const Item& item,
                int parent)
    {
        const int id = int(items.size());
        items.push_back(item);
        items.back().parent = parent;
        if (parent < 0) {
            items.back().indexInParent = int(roots.size());
            roots.push_back(id);
        } else {
            items.back().indexInParent = int(items[parent].children.size());
            items[parent].children.push_back(id);
        }

        return id;
    }

    void build()
    {
        loadKnobs();
        builtKey = structureKey();
        entries.clear();
        entryOfPath.clear();
        items.clear();
        roots.clear();
        if (!listed) {
            return;
        }
        for (const LightMixerRow& row : rows) {
            LightEntry entry;
            entry.row = row;
            entryOfPath[row.path] = int(entries.size());
            entries.push_back(entry);
        }
        for (const std::pair<const std::string, LightMixerOverrides>& set : overrides) {
            if (entryOfPath.count(set.first)) {
                continue;
            }
            LightEntry entry;
            entry.row.path = set.first;
            entry.missing = true;
            entryOfPath[set.first] = int(entries.size());
            entries.push_back(entry);
        }

        std::set<int> liveGroups;
        for (const LightMixerGroup& group : groups) {
            liveGroups.insert(group.index);
        }
        for (std::size_t g = 0; g < groups.size(); ++g) {
            std::vector<int> members;
            for (std::size_t e = 0; e < entries.size(); ++e) {
                const LightEntry& entry = entries[e];
                if (!entry.missing && entry.row.matched && passesFilter(entry.row.path)
                    && (std::find(entry.row.groups.begin(), entry.row.groups.end(), groups[g].index) != entry.row.groups.end())) {
                    members.push_back(int(e));
                }
            }
            const QString name = groups[g].groupName ? QString::fromStdString(groups[g].groupName->getValue()) : QString();
            if (members.empty() && !filter.isEmpty() && !name.contains(filter, Qt::CaseInsensitive)) {
                continue;
            }
            Item groupItem;
            groupItem.group = int(g);
            const int parent = addItem(groupItem, -1);
            for (int member : members) {
                Item lightItem;
                lightItem.light = member;
                addItem(lightItem, parent);
            }
        }
        for (std::size_t e = 0; e < entries.size(); ++e) {
            const LightEntry& entry = entries[e];
            // An override outside Light Pattern still authors; it is neither listed nor missing.
            if (!entry.row.matched || !passesFilter(entry.row.path)) {
                continue;
            }
            bool grouped = false;
            for (int group : entry.row.groups) {
                grouped = grouped || liveGroups.count(group);
            }
            if (!grouped || entry.missing) {
                Item lightItem;
                lightItem.light = int(e);
                addItem(lightItem, -1);
            }
        }
    }
};

LightMixerModel::LightMixerModel(const KnobIPtr& tableKnob,
                                 QObject* parent)
    : QAbstractItemModel(parent)
    , _imp(new Implementation)
{
    _imp->tableKnob = tableKnob;
}

LightMixerModel::~LightMixerModel()
{
}

void
LightMixerModel::setRows(const std::vector<LightMixerRow>& rows,
                         bool listed)
{
    _imp->rows = rows;
    _imp->listed = listed;
    rebuild();
}

void
LightMixerModel::rebuild()
{
    beginResetModel();
    _imp->build();
    endResetModel();
}

void
LightMixerModel::refreshValues()
{
    _imp->loadKnobs();
    if (!_imp->roots.empty()) {
        Q_EMIT dataChanged(index(0, 0), index(int(_imp->roots.size()) - 1, eColumnCount - 1));
    }
    for (int root : _imp->roots) {
        const Item& item = _imp->items[root];
        if (item.children.empty()) {
            continue;
        }
        const QModelIndex parent = createIndex(item.indexInParent, 0, quintptr(root));
        Q_EMIT dataChanged(index(0, 0, parent), index(int(item.children.size()) - 1, eColumnCount - 1, parent));
    }
}

void
LightMixerModel::setFilter(const QString& text)
{
    const QString filter = text.trimmed();

    if (filter == _imp->filter) {
        return;
    }
    _imp->filter = filter;
    rebuild();
}

bool
LightMixerModel::needsRebuild() const
{
    return _imp->structureKey() != _imp->builtKey;
}

QString
LightMixerModel::pathOf(const QModelIndex& index) const
{
    const LightEntry* entry = _imp->entryOf(index);

    return entry ? QString::fromStdString(entry->row.path) : QString();
}

int
LightMixerModel::groupIndexOf(const QModelIndex& index) const
{
    const LightMixerGroup* group = _imp->groupOf(index);

    return group ? group->index : -1;
}

bool
LightMixerModel::isMissing(const QModelIndex& index) const
{
    const LightEntry* entry = _imp->entryOf(index);

    return entry && entry->missing;
}

const LightMixerValues*
LightMixerModel::inputValuesOf(const std::string& path) const
{
    std::map<std::string, int>::const_iterator found = _imp->entryOfPath.find(path);

    if ((found == _imp->entryOfPath.end()) || _imp->entries[found->second].missing) {
        return nullptr;
    }

    return &_imp->entries[found->second].row.values;
}

std::vector<std::string>
LightMixerModel::lightPathsOf(const QModelIndex& index) const
{
    std::vector<std::string> paths;

    if (const LightEntry* entry = _imp->entryOf(index)) {
        if (!entry->missing) {
            paths.push_back(entry->row.path);
        }
    } else if (const LightMixerGroup* group = _imp->groupOf(index)) {
        for (const LightEntry& member : _imp->entries) {
            if (!member.missing && (std::find(member.row.groups.begin(), member.row.groups.end(), group->index) != member.row.groups.end())) {
                paths.push_back(member.row.path);
            }
        }
    }

    return paths;
}

bool
LightMixerModel::colorAt(const QModelIndex& index,
                         double rgb[3]) const
{
    if (const LightMixerGroup* group = _imp->groupOf(index)) {
        if (!group->tint) {
            return false;
        }
        for (int d = 0; d < 3; ++d) {
            rgb[d] = group->tint->getValue(d);
        }

        return true;
    }
    const LightEntry* entry = _imp->entryOf(index);
    if (!entry) {
        return false;
    }
    const LightMixerOverrides* set = _imp->overridesOf(entry->row.path);
    if (set && _imp->showsKnob(*entry, set->color)) {
        for (int d = 0; d < 3; ++d) {
            rgb[d] = set->color->getValue(d);
        }

        return true;
    }
    for (int d = 0; d < 3; ++d) {
        rgb[d] = entry->row.values.color[d];
    }

    return true;
}

bool
LightMixerModel::applyColor(const KnobIPtr& tableKnob,
                            const std::string& path,
                            int groupIndex,
                            const LightMixerValues* seed,
                            const double rgb[3])
{
    USDLightMixer* mixer = mixerOf(tableKnob);

    if (!mixer) {
        return false;
    }
    UndoStepGuard step(mixer->getApp(), editLabel(eColumnColor));
    KnobColorPtr color;
    if (groupIndex >= 0) {
        LightMixerGroup group;
        if (!findGroup(mixer, groupIndex, &group) || !group.tint) {
            return false;
        }
        color = group.tint;
        recordKnobEdit(color);
    } else {
        color = std::dynamic_pointer_cast<KnobColor>(prepareLightEdit(mixer, path, seed, eColumnColor, false));
    }
    if (!color) {
        return false;
    }
    color->setValues(rgb[0], rgb[1], rgb[2], ViewSpec::all(), eValueChangedReasonNatronInternalEdited);

    return true;
}

QModelIndex
LightMixerModel::index(int row,
                       int column,
                       const QModelIndex& parent) const
{
    if ((row < 0) || (column < 0) || (column >= eColumnCount)) {
        return QModelIndex();
    }
    if (!parent.isValid()) {
        if (row >= int(_imp->roots.size())) {
            return QModelIndex();
        }

        return createIndex(row, column, quintptr(_imp->roots[row]));
    }
    const Item* item = _imp->itemOf(parent);
    if (!item || (row >= int(item->children.size()))) {
        return QModelIndex();
    }

    return createIndex(row, column, quintptr(item->children[row]));
}

QModelIndex
LightMixerModel::parent(const QModelIndex& child) const
{
    const Item* item = _imp->itemOf(child);

    if (!item || (item->parent < 0)) {
        return QModelIndex();
    }

    return createIndex(_imp->items[item->parent].indexInParent, 0, quintptr(item->parent));
}

int
LightMixerModel::rowCount(const QModelIndex& parent) const
{
    if (!parent.isValid()) {
        return int(_imp->roots.size());
    }
    if (parent.column() != 0) {
        return 0;
    }
    const Item* item = _imp->itemOf(parent);

    return item ? int(item->children.size()) : 0;
}

int
LightMixerModel::columnCount(const QModelIndex& /*parent*/) const
{
    return eColumnCount;
}

QVariant
LightMixerModel::data(const QModelIndex& index,
                      int role) const
{
    const int column = index.column();

    if (const LightMixerGroup* group = _imp->groupOf(index)) {
        const KnobIPtr knob = groupKnobOf(*group, column);
        switch (role) {
        case Qt::DisplayRole:
            if (column == eColumnPath) {
                return group->groupName ? QString::fromStdString(group->groupName->getValue()) : QString();
            }
            if (column == eColumnType) {
                return tr("Group");
            }
            if (column == eColumnColor) {
                double rgb[3];
                if (colorAt(index, rgb)) {
                    return QString::fromUtf8("%1  %2  %3").arg(rgb[0], 0, 'f', 3).arg(rgb[1], 0, 'f', 3).arg(rgb[2], 0, 'f', 3);
                }
            } else if (KnobDoublePtr value = std::dynamic_pointer_cast<KnobDouble>(knob)) {
                return QString::number(value->getValue(), 'f', 3);
            }
            break;
        case Qt::EditRole:
            if (KnobDoublePtr value = std::dynamic_pointer_cast<KnobDouble>(knob)) {
                return value->getValue();
            }
            break;
        case Qt::FontRole:
            if (knob && knob->hasModifications()) {
                QFont font;
                font.setBold(true);

                return font;
            }
            break;
        case eGroupIndexRole:
            return group->index;
        case ePathRole:
            return QString();
        default:
            break;
        }
        if ((role == Qt::DecorationRole) && (column == eColumnColor)) {
            double rgb[3];
            if (colorAt(index, rgb)) {
                return swatch(rgb);
            }
        }

        return QVariant();
    }

    const LightEntry* entry = _imp->entryOf(index);
    if (!entry) {
        return QVariant();
    }
    switch (role) {
    case Qt::DisplayRole:
        if (column == eColumnPath) {
            return QString::fromStdString(entry->row.path);
        }
        if (column == eColumnType) {
            return entry->missing ? tr("Missing") : QString::fromStdString(entry->row.typeName);
        }
        if (column == eColumnColor) {
            double rgb[3];
            if (colorAt(index, rgb)) {
                return QString::fromUtf8("%1  %2  %3").arg(rgb[0], 0, 'f', 3).arg(rgb[1], 0, 'f', 3).arg(rgb[2], 0, 'f', 3);
            }
        } else if (isNumberColumn(column)) {
            return QString::number(_imp->lightDouble(*entry, column), 'f', (column == eColumnColorTemperature) ? 0 : 3);
        }
        break;
    case Qt::EditRole:
        if (isNumberColumn(column)) {
            return _imp->lightDouble(*entry, column);
        }
        if (isBoolColumn(column)) {
            return _imp->lightBool(*entry, column);
        }
        break;
    case Qt::CheckStateRole:
        if (isBoolColumn(column) || (column == eColumnColorTemperature)) {
            return int(_imp->lightBool(*entry, column) ? Qt::Checked : Qt::Unchecked);
        }
        break;
    case Qt::DecorationRole:
        if (column == eColumnColor) {
            double rgb[3];
            if (colorAt(index, rgb)) {
                return swatch(rgb);
            }
        }
        break;
    case Qt::FontRole:
        if (_imp->isAuthored(*entry, column)) {
            QFont font;
            font.setBold(true);

            return font;
        }
        break;
    case Qt::ForegroundRole:
        if (entry->missing) {
            return QApplication::palette().color(QPalette::Disabled, QPalette::Text);
        }
        break;
    case Qt::ToolTipRole:
        if (entry->missing) {
            return tr("The input scene no longer has this light. Its overrides are kept until removed with Remove Override.");
        }
        if (entry->row.instanceProxy) {
            return tr("This light is inside an instance, which cannot take overrides.");
        }
        if ((column == eColumnMute) && isHiddenInInput(entry->row.values)) {
            return tr("The input scene already hides this light. Mute only hides lights, so it cannot show this one.");
        }
        if (column == eColumnPath) {
            return QString::fromStdString(entry->row.path);
        }
        break;
    case ePathRole:
        return QString::fromStdString(entry->row.path);
    case eGroupIndexRole:
        return -1;
    case eMissingRole:
        return entry->missing;
    case eInstanceProxyRole:
        return entry->row.instanceProxy;
    default:
        break;
    }

    return QVariant();
} // LightMixerModel::data

QVariant
LightMixerModel::swatch(const double rgb[3]) const
{
    float r = float(rgb[0]);
    float g = float(rgb[1]);
    float b = float(rgb[2]);
    USDLightMixer* mixer = _imp->mixer();
    AppInstancePtr app = mixer ? mixer->getApp() : AppInstancePtr();
    ProjectPtr project = app ? app->getProject() : ProjectPtr();
    ProjectColorManagementPtr colorManagement = project ? project->getColorManagement() : ProjectColorManagementPtr();

    if (colorManagement) {
        colorManagement->workingToColorPicking(&r, &g, &b);
    }

    return QColor::fromRgbF(std::clamp(r, 0.f, 1.f), std::clamp(g, 0.f, 1.f), std::clamp(b, 0.f, 1.f));
}

bool
LightMixerModel::setData(const QModelIndex& index,
                         const QVariant& value,
                         int role)
{
    const int column = index.column();
    USDLightMixer* mixer = _imp->mixer();

    if (!mixer) {
        return false;
    }

    if ((column == eColumnColor) && (role == Qt::EditRole)) {
        const QVariantList list = value.toList();
        if (list.size() != 3) {
            return false;
        }
        double rgb[3];
        for (int d = 0; d < 3; ++d) {
            rgb[d] = list[d].toDouble();
        }
        const LightEntry* entry = _imp->entryOf(index);
        if (entry && entry->row.instanceProxy) {
            return false;
        }
        const std::string path = entry ? entry->row.path : std::string();
        if (!applyColor(_imp->tableKnob.lock(), path, groupIndexOf(index), inputValuesOf(path), rgb)) {
            return false;
        }
        refreshValues();

        return true;
    }

    if (const LightMixerGroup* group = _imp->groupOf(index)) {
        KnobDoublePtr knob = std::dynamic_pointer_cast<KnobDouble>(groupKnobOf(*group, column));
        bool ok = false;
        const double number = value.toDouble(&ok);
        if ((role != Qt::EditRole) || !knob || !ok) {
            return false;
        }
        UndoStepGuard step(mixer->getApp(), editLabel(column));
        recordKnobEdit(knob);
        knob->setValue(number);
        refreshValues();

        return true;
    }

    const LightEntry* entry = _imp->entryOf(index);
    if (!entry || entry->row.instanceProxy) {
        return false;
    }
    const std::string path = entry->row.path;
    const LightMixerValues* seed = inputValuesOf(path);
    if ((role == Qt::CheckStateRole) && (isBoolColumn(column) || (column == eColumnColorTemperature))) {
        const bool checked = (value.toInt() == int(Qt::Checked));
        UndoStepGuard step(mixer->getApp(), editLabel(column));
        KnobBoolPtr knob = std::dynamic_pointer_cast<KnobBool>(prepareLightEdit(mixer, path, seed, column, true));
        if (!knob) {
            return false;
        }
        knob->setValue(checked);
    } else if ((role == Qt::EditRole) && isNumberColumn(column)) {
        bool ok = false;
        const double number = value.toDouble(&ok);
        if (!ok) {
            return false;
        }
        UndoStepGuard step(mixer->getApp(), editLabel(column));
        KnobDoublePtr knob = std::dynamic_pointer_cast<KnobDouble>(prepareLightEdit(mixer, path, seed, column, false));
        if (!knob) {
            return false;
        }
        knob->setValue(number);
    } else {
        return false;
    }
    refreshValues();

    return true;
} // LightMixerModel::setData

QVariant
LightMixerModel::headerData(int section,
                            Qt::Orientation orientation,
                            int role) const
{
    if (orientation != Qt::Horizontal) {
        return QVariant();
    }
    if (role == Qt::DisplayRole) {
        return columnTitle(section);
    }
    if (role == Qt::ToolTipRole) {
        const QString toolTip = columnToolTip(section);

        return toolTip.isEmpty() ? QVariant() : QVariant(toolTip);
    }

    return QVariant();
}

Qt::ItemFlags
LightMixerModel::flags(const QModelIndex& index) const
{
    if (!index.isValid()) {
        return Qt::NoItemFlags;
    }
    Qt::ItemFlags flags = Qt::ItemIsEnabled | Qt::ItemIsSelectable;
    const int column = index.column();
    if (_imp->groupOf(index)) {
        if ((column == eColumnIntensity) || (column == eColumnExposure)) {
            flags |= Qt::ItemIsEditable;
        }

        return flags;
    }
    const LightEntry* entry = _imp->entryOf(index);
    if (!entry || entry->row.instanceProxy) {
        return flags;
    }
    const bool fixedMute = (column == eColumnMute) && !entry->missing && isHiddenInInput(entry->row.values);
    if ((isBoolColumn(column) || (column == eColumnColorTemperature)) && !fixedMute) {
        flags |= Qt::ItemIsUserCheckable;
    }
    if (isNumberColumn(column)) {
        flags |= Qt::ItemIsEditable;
    }

    return flags;
}

NATRON_NAMESPACE_EXIT

#include "moc_LightMixerModel.cpp"
