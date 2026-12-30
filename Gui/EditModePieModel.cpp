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

#include "EditModePieModel.h"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <map>
#include <set>
#include <utility>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QCoreApplication>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Engine/EffectInstance.h"
#include "Engine/Knob.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"

#include "Gui/ColorEditModeHook.h"
#include "Gui/ColorTrackballTarget.h"
#include "Gui/DockablePanel.h"
#include "Gui/EditModeTarget.h"
#include "Gui/KnobGui.h"
#include "Gui/KnobGuiColor.h"

NATRON_NAMESPACE_ENTER

namespace {
const int kMaxWedges = 16;

QString
pieText(const char* text)
{
    return QCoreApplication::translate("EditModePie", text);
}

EditModeKindEnum
entryKind(KnobGui* knobGui,
          const KnobIPtr& knob)
{
    if (dynamic_cast<KnobGuiColor*>(knobGui) || dynamic_cast<ColorEditModeHookProvider*>(knobGui)) {
        return eEditModeKindColor;
    }

    return classifyEditModeKind(knob);
}

// Outermost first, stopping at the page.
std::vector<KnobGroupPtr>
parentGroups(const KnobIPtr& knob)
{
    std::vector<KnobGroupPtr> groups;

    for (KnobIPtr parent = knob ? knob->getParentKnob() : KnobIPtr(); parent; parent = parent->getParentKnob()) {
        KnobGroupPtr group = std::dynamic_pointer_cast<KnobGroup>(parent);

        if (!group) {
            break;
        }
        groups.push_back(group);
    }
    std::reverse(groups.begin(), groups.end());

    return groups;
}

// The other skew knob of knob's transform interact, when knob is one of the pair.
KnobI*
skewPartnerOf(const KnobIPtr& knob)
{
    EffectInstance* effect = knob ? dynamic_cast<EffectInstance*>(knob->getHolder()) : 0;
    NodePtr node = effect ? effect->getNode() : NodePtr();

    if (!node) {
        return 0;
    }

    const TransformInteractKnobs group = node->getTransformInteractKnobs(knob.get());

    if (!group.skewX || !group.skewY) {
        return 0;
    }
    if (group.skewX.get() == knob.get()) {
        return group.skewY.get();
    }
    if (group.skewY.get() == knob.get()) {
        return group.skewX.get();
    }

    return 0;
}

EditModePieEntry*
groupEntryFor(EditModePieEntry* parent,
              const KnobGroupPtr& group)
{
    for (std::size_t i = 0; i < parent->children.size(); ++i) {
        EditModePieEntry& child = parent->children[i];

        if ((child.type == eEditModePieEntryGroup) && (child.group.lock() == group)) {
            return &child;
        }
    }

    EditModePieEntry entry;

    entry.type = eEditModePieEntryGroup;
    entry.label = QString::fromUtf8(group->getLabel().c_str());
    entry.group = group;
    parent->children.push_back(std::move(entry));

    return &parent->children.back();
}

void
collapseSingleEntryGroups(std::vector<EditModePieEntry>* entries)
{
    for (std::size_t i = 0; i < entries->size(); ++i) {
        EditModePieEntry& entry = (*entries)[i];

        if (entry.type == eEditModePieEntryKnob) {
            continue;
        }
        collapseSingleEntryGroups(&entry.children);
        if (entry.children.size() == 1) {
            EditModePieEntry only = std::move(entry.children.front());

            entry = std::move(only);
        }
    }
}

void
limitWedges(std::vector<EditModePieEntry>* entries)
{
    for (std::size_t i = 0; i < entries->size(); ++i) {
        if ((*entries)[i].type != eEditModePieEntryKnob) {
            limitWedges(&(*entries)[i].children);
        }
    }
    if ((int)entries->size() <= kMaxWedges) {
        return;
    }

    EditModePieEntry more;

    more.type = eEditModePieEntryMore;
    more.label = pieText("More");

    const std::vector<EditModePieEntry>::iterator firstMoved = entries->begin() + (kMaxWedges - 1);

    more.children.assign(std::make_move_iterator(firstMoved), std::make_move_iterator(entries->end()));
    entries->erase(firstMoved, entries->end());
    limitWedges(&more.children);
    entries->push_back(std::move(more));
}
} // namespace

bool
EditModePieEntry::holds(const KnobGui* knobGui) const
{
    return holds(knobGui, -1);
}

bool
EditModePieEntry::holds(const KnobGui* knobGui,
                        int part) const
{
    if (!knobGui) {
        return false;
    }
    if ((knob.lock().get() == knobGui) || (partner.lock().get() == knobGui)) {
        return (this->part < 0) || (part < 0) || (this->part == part);
    }
    for (std::size_t i = 0; i < children.size(); ++i) {
        if (children[i].holds(knobGui, part)) {
            return true;
        }
    }

    return false;
}

int
editModePieMaxWedges()
{
    return kMaxWedges;
}

EditModePieEntry
buildEditModePieTree(const std::vector<KnobGui*>& knobs)
{
    EditModePieEntry root;

    root.type = eEditModePieEntryGroup;

    std::map<const KnobI*, KnobGui*> guiOfKnob;

    for (std::size_t i = 0; i < knobs.size(); ++i) {
        KnobIPtr knob = knobs[i] ? knobs[i]->getKnob() : KnobIPtr();

        if (knob) {
            guiOfKnob[knob.get()] = knobs[i];
        }
    }

    std::set<const KnobI*> mergedAway;

    for (std::size_t i = 0; i < knobs.size(); ++i) {
        KnobGui* knobGui = knobs[i];
        KnobIPtr knob = knobGui ? knobGui->getKnob() : KnobIPtr();
        KnobGuiPtr owner = knobGui ? knobGui->weak_from_this().lock() : KnobGuiPtr();

        if (!knob || !owner || mergedAway.count(knob.get())) {
            continue;
        }

        EditModePieEntry entry;

        entry.type = eEditModePieEntryKnob;
        entry.label = QString::fromUtf8(knob->getLabel().c_str());
        entry.editKind = entryKind(knobGui, knob);
        entry.knob = owner;

        const KnobI* partner = skewPartnerOf(knob);
        std::map<const KnobI*, KnobGui*>::const_iterator partnerGui = partner ? guiOfKnob.find(partner) : guiOfKnob.end();

        if (partnerGui != guiOfKnob.end()) {
            entry.label = pieText("Skew");
            entry.editKind = eEditModeKindSkew;
            entry.partner = partnerGui->second->weak_from_this();
            mergedAway.insert(partner);
        }

        EditModePieEntry* parent = &root;
        const std::vector<KnobGroupPtr> groups = parentGroups(knob);

        for (std::size_t g = 0; g < groups.size(); ++g) {
            parent = groupEntryFor(parent, groups[g]);
        }

        const int parts = entry.partner.lock() ? 0 : editModeKnobPartCount(knobGui);

        if ((parts > 0) && !dynamic_cast<EditModePartsProvider*>(knobGui)) {
            for (int d = 0; d < parts; ++d) {
                if (!isEditModeKnobPartAvailable(knobGui, d)) {
                    continue;
                }

                EditModePieEntry dimension = entry;

                dimension.part = d;
                dimension.label = entry.label + QChar::fromLatin1(' ') + QString::fromUtf8(knob->getDimensionName(d).c_str()).toUpper();
                parent->children.push_back(std::move(dimension));
            }
            continue;
        }
        parent->children.push_back(std::move(entry));
    }

    collapseSingleEntryGroups(&root.children);
    // A page whose knobs all sit in one group would otherwise open on a grid of one entry.
    while ((root.children.size() == 1) && root.children.front().hasChildren()) {
        std::vector<EditModePieEntry> children = std::move(root.children.front().children);

        root.children = std::move(children);
    }
    limitWedges(&root.children);

    return root;
} // buildEditModePieTree

std::vector<KnobGui*>
editModePieKnobsOnPage(DockablePanel* panel,
                       const KnobPagePtr& page)
{
    std::vector<KnobGui*> result;

    if (!panel || !page) {
        return result;
    }

    // Folded groups still count, so the entries do not move when a group is opened or closed.
    const KnobsGuiMapping& mapping = panel->getKnobsMapping();

    for (KnobsGuiMapping::const_iterator it = mapping.begin(); it != mapping.end(); ++it) {
        KnobGui* knobGui = it->second.get();
        KnobIPtr knob = knobGui ? knobGui->getKnob() : KnobIPtr();

        if (knob && (knob->getTopLevelPage() == page) && isEditModeKnobIgnoringFolds(knobGui)) {
            result.push_back(knobGui);
        }
    }

    return result;
}

EditModePieEntry
buildEditModePie(DockablePanel* panel,
                 const KnobPagePtr& page)
{
    EditModePieEntry root = buildEditModePieTree(editModePieKnobsOnPage(panel, page));

    if (page) {
        root.label = QString::fromUtf8(page->getLabel().c_str());
    }

    return root;
}

NATRON_NAMESPACE_EXIT
