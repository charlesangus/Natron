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

#include "NativeKnobRepeat.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <map>
#include <set>
#include <stdexcept>
#include <type_traits>
#include <variant>

#include <QtCore/QCoreApplication>
#include <QtCore/QThread>
#include <QtCore/QTimer>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/EffectInstance.h"
#include "Engine/Knob.h"
#include "Engine/KnobLinkGroup.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/UndoCommand.h"
#include "Engine/UndoRecorder.h"
#include "Serialization/NodeSerialization.h"

NATRON_NAMESPACE_ENTER

namespace {

bool
onMainThread()
{
    return qApp && (QThread::currentThread() == qApp->thread());
}

bool
isBlockName(const std::string& name,
            const std::string& stem)
{
    if (stem.empty() || (name.size() <= stem.size()) || (name.compare(0, stem.size(), stem) != 0) || (name[stem.size()] == '0')) {
        return false;
    }

    return std::all_of(name.begin() + stem.size(), name.end(), [](char c) {
        return (c >= '0') && (c <= '9');
    });
}

std::string
capitalised(std::string s)
{
    if (!s.empty()) {
        s[0] = (char)std::toupper((unsigned char)s[0]);
    }

    return s;
}

// Whether name is groupStem, a block number from 1 without leading zeros, then an upper-case letter.
bool
isGroupKnobName(const std::string& name,
                const std::string& groupStem)
{
    if (groupStem.empty() || (name.compare(0, groupStem.size(), groupStem) != 0)) {
        return false;
    }
    std::size_t i = groupStem.size();
    const std::size_t digits = i;
    while ((i < name.size()) && (name[i] >= '0') && (name[i] <= '9')) {
        ++i;
    }

    return (i > digits) && (name[digits] != '0') && (i < name.size()) && std::isupper((unsigned char)name[i]);
}

std::string
numberedLabel(const std::string& label,
              bool showsIndex,
              int block,
              bool attachIndex = false)
{
    if (!showsIndex) {
        return label;
    }

    return label + (attachIndex ? "" : " ") + std::to_string(block);
}

double
defaultOf(const RepeatedKnobSpec& spec,
          int dimension)
{
    if (spec.defaults.empty()) {
        return 0.;
    }

    return spec.defaults[std::min(dimension, (int)spec.defaults.size() - 1)];
}

template <typename KNOB_TYPE, typename VALUE_TYPE>
void
applyNumeric(KNOB_TYPE& knob,
             const RepeatedKnobSpec& spec)
{
    for (int i = 0; i < knob.getDimension(); ++i) {
        const double value = defaultOf(spec, i);
        if constexpr (std::is_integral_v<VALUE_TYPE>) {
            knob.setDefaultValue((VALUE_TYPE)std::lround(value), i);
        } else {
            knob.setDefaultValue((VALUE_TYPE)value, i);
        }
        if (spec.minimum) {
            knob.setMinimum((VALUE_TYPE)*spec.minimum, i);
        }
        if (spec.maximum) {
            knob.setMaximum((VALUE_TYPE)*spec.maximum, i);
        }
        if (spec.displayMinimum) {
            knob.setDisplayMinimum((VALUE_TYPE)*spec.displayMinimum, i);
        }
        if (spec.displayMaximum) {
            knob.setDisplayMaximum((VALUE_TYPE)*spec.displayMaximum, i);
        }
    }
}

std::string
repeatedKnobName(const std::string& stem,
                 int block,
                 const std::string& groupName)
{
    if (groupName.empty() || stem.empty()) {
        return NativeKnobRepeat::knobName(stem, block);
    }

    return groupName + capitalised(stem);
}

KnobIPtr
createRepeatedKnob(KnobHolder* holder,
                   const RepeatedKnobSpec& spec,
                   int block,
                   const std::string& groupName)
{
    const std::string label = numberedLabel(spec.label, spec.labelShowsIndex, block);
    const std::string name = repeatedKnobName(spec.stem, block, groupName);
    const int dimension = std::max(1, spec.dimension);
    KnobIPtr knob;

    // Named before any value is set: setting one runs instanceChanged, which hashes the node, and
    // a holder telling its block knobs by name would take a knob still named by its label for
    // one of its own.
    switch (spec.type) {
    case RepeatedKnobSpec::Type::Int: {
        KnobIntPtr k = AppManager::createKnob<KnobInt>(holder, label, dimension);
        k->setName(name);
        applyNumeric<KnobInt, int>(*k, spec);
        knob = k;
        break;
    }
    case RepeatedKnobSpec::Type::Double: {
        KnobDoublePtr k = AppManager::createKnob<KnobDouble>(holder, label, dimension);
        k->setName(name);
        applyNumeric<KnobDouble, double>(*k, spec);
        knob = k;
        break;
    }
    case RepeatedKnobSpec::Type::Color: {
        KnobColorPtr k = AppManager::createKnob<KnobColor>(holder, label, (dimension == 4) ? 4 : 3);
        k->setName(name);
        applyNumeric<KnobColor, double>(*k, spec);
        knob = k;
        break;
    }
    case RepeatedKnobSpec::Type::Bool: {
        KnobBoolPtr k = AppManager::createKnob<KnobBool>(holder, label);
        k->setName(name);
        k->setDefaultValue(defaultOf(spec, 0) != 0.);
        knob = k;
        break;
    }
    case RepeatedKnobSpec::Type::Choice: {
        KnobChoicePtr k = AppManager::createKnob<KnobChoice>(holder, label);
        k->setName(name);
        k->populateChoices(spec.choices);
        k->setDefaultValue((int)std::lround(defaultOf(spec, 0)));
        knob = k;
        break;
    }
    case RepeatedKnobSpec::Type::String: {
        KnobStringPtr k = AppManager::createKnob<KnobString>(holder, label);
        k->setName(name);
        k->setDefaultValue(spec.defaultString);
        knob = k;
        break;
    }
    case RepeatedKnobSpec::Type::Button: {
        KnobButtonPtr k = AppManager::createKnob<KnobButton>(holder, label);
        k->setName(name);
        k->setHashExempt(true);
        knob = k;
        break;
    }
    case RepeatedKnobSpec::Type::Parametric: {
        KnobParametricPtr k = AppManager::createKnob<KnobParametric>(holder, label, dimension);
        k->setName(name);
        knob = k;
        break;
    }
    }

    if (!spec.hint.empty()) {
        knob->setHintToolTip(spec.hint);
    }
    if (!spec.animates) {
        knob->setAnimationEnabled(false);
    }
    knob->setAddNewLine(spec.newLine);
    if (spec.configure) {
        spec.configure(knob, block);
    }

    return knob;
} // createRepeatedKnob

std::optional<int>
savedInt(const Serialization::KnobSerialization& knob)
{
    if (knob.dimensions.empty() || !knob.dimensions[0].value) {
        return std::nullopt;
    }
    const Serialization::KnobValueSerialization& value = *knob.dimensions[0].value;
    if (const int* i = std::get_if<int>(&value)) {
        return *i;
    }
    if (const double* d = std::get_if<double>(&value)) {
        return (int)std::lround(*d);
    }

    return std::nullopt;
}

// Without a saved default, loading leaves the knob the one it was created with.
void
dropSavedDefaults(NativeKnobRepeat::BlockState& block)
{
    for (Serialization::KnobSerialization& knob : block.knobs) {
        for (Serialization::KnobDimensionSerialization& dimension : knob.dimensions) {
            dimension.defaultValue.reset();
        }
    }
}

// Whether both hold the same state, links aside: those are compared and moved on their own.
bool
sameKnobState(Serialization::KnobSerialization a,
              Serialization::KnobSerialization b)
{
    for (Serialization::KnobSerialization* knob : { &a, &b }) {
        knob->name.clear();
        knob->label.clear();
        knob->tooltip.clear();
        knob->masterIsAlias = false;
        for (Serialization::KnobDimensionSerialization& dimension : knob->dimensions) {
            dimension.defaultValue.reset();
            dimension.master.reset();
            dimension.linkGroup.reset();
        }
    }

    return a == b;
}

void
applyKnobState(const KnobIPtr& knob,
               const Serialization::KnobSerialization& saved,
               bool useDefaults)
{
    for (int i = 0; i < knob->getDimension(); ++i) {
        knob->resetToDefaultValueWithoutSecretNessAndEnabledNess(i);
    }
    if (!useDefaults) {
        knob->fromSerialization(saved);
    } else {
        KnobHelper* helper = dynamic_cast<KnobHelper*>(knob.get());
        for (int i = 0; helper && (i < knob->getDimension()); ++i) {
            if (helper->getDriver(i)) {
                helper->setDriver(i, KnobDriverPtr());
            }
        }
        if ((knob->getDimension() > 1) && (saved.dimensions.size() == 1) && knob->hasDimensionsFoldState()) {
            knob->restoreDimensionsUnfoldedInGui(false, false);
        }
    }
    // A choice does not load these two.
    knob->setSecret(saved.secret);
    for (int i = 0; (i < knob->getDimension()) && !saved.dimensions.empty(); ++i) {
        const bool enabled = saved.dimensions[std::min(i, (int)saved.dimensions.size() - 1)].enabled;
        if (knob->isEnabled(i) != enabled) {
            knob->setEnabled(i, enabled);
        }
    }
}

void
insertBlockState(NativeKnobRepeat::State& state,
                 int at,
                 const NativeKnobRepeat::BlockState& block)
{
    const auto shift = [at](NativeKnobRepeat::KnobRef& ref) {
        if (ref.block >= at) {
            ++ref.block;
        }
    };
    for (std::vector<NativeKnobRepeat::LinkMember>& group : state.linkGroups) {
        for (NativeKnobRepeat::LinkMember& member : group) {
            shift(member.knob);
        }
    }
    for (NativeKnobRepeat::AliasLink& link : state.aliases) {
        shift(link.alias);
        shift(link.master);
    }
    for (NativeKnobRepeat::OneWayLink& link : state.oneWayLinks) {
        shift(link.slave);
        shift(link.master);
    }
    state.blocks.insert(state.blocks.begin() + at, block);
    state.count = (int)state.blocks.size();
    for (std::size_t b = at; b < state.blocks.size(); ++b) {
        dropSavedDefaults(state.blocks[b]);
    }
}

void
eraseBlockState(NativeKnobRepeat::State& state,
                int at)
{
    const auto shift = [at](NativeKnobRepeat::KnobRef& ref) {
        if (ref.block > at) {
            --ref.block;
        }
    };
    for (std::vector<NativeKnobRepeat::LinkMember>& group : state.linkGroups) {
        std::erase_if(group, [at](const NativeKnobRepeat::LinkMember& member) { return member.knob.block == at; });
        for (NativeKnobRepeat::LinkMember& member : group) {
            shift(member.knob);
        }
    }
    std::erase_if(state.linkGroups, [](const std::vector<NativeKnobRepeat::LinkMember>& group) {
        return (group.size() < 2) || std::none_of(group.begin(), group.end(), [](const NativeKnobRepeat::LinkMember& member) { return member.knob.block >= 0; });
    });
    std::erase_if(state.aliases, [at](const NativeKnobRepeat::AliasLink& link) { return (link.alias.block == at) || (link.master.block == at); });
    for (NativeKnobRepeat::AliasLink& link : state.aliases) {
        shift(link.alias);
        shift(link.master);
    }
    std::erase_if(state.oneWayLinks, [at](const NativeKnobRepeat::OneWayLink& link) { return (link.slave.block == at) || (link.master.block == at); });
    for (NativeKnobRepeat::OneWayLink& link : state.oneWayLinks) {
        shift(link.slave);
        shift(link.master);
    }
    state.blocks.erase(state.blocks.begin() + at);
    state.count = (int)state.blocks.size();
    for (std::size_t b = at; b < state.blocks.size(); ++b) {
        dropSavedDefaults(state.blocks[b]);
    }
}

template <typename T>
bool
contains(const std::vector<T>& list,
         const T& value)
{
    return std::find(list.begin(), list.end(), value) != list.end();
}

} // anonymous namespace

/**
 * @brief Undoes and redoes a change of the number of blocks, applying the blocks' states from before and after it.
 **/
class NativeKnobRepeatCommand
    : public UndoCommand {
public:
    NativeKnobRepeatCommand(const std::shared_ptr<NativeKnobRepeat*>& repeat,
                            const NativeKnobRepeat::State& before,
                            const NativeKnobRepeat::State& after,
                            const std::string& text)
        : UndoCommand(text)
        , _repeat(repeat)
        , _before(before)
        , _after(after)
    {
    }

    virtual void redo() OVERRIDE FINAL
    {
        apply(_after);
    }

    virtual void undo() OVERRIDE FINAL
    {
        apply(_before);
    }

private:
    void apply(const NativeKnobRepeat::State& state)
    {
        std::shared_ptr<NativeKnobRepeat*> repeat = _repeat.lock();
        if (repeat && *repeat) {
            (*repeat)->applyState(state);
        }
    }

    std::weak_ptr<NativeKnobRepeat*> _repeat;
    NativeKnobRepeat::State _before;
    NativeKnobRepeat::State _after;
};

NativeKnobRepeat::NativeKnobRepeat(const RepeatedBlockSpec& spec)
    : _spec(spec)
    , _holder(NULL)
    , _page()
    , _parentGroup()
    , _count()
    , _lock()
    , _blocks()
    , _guiRefreshPending(false)
    , _applyingState(false)
    , _self(std::make_shared<NativeKnobRepeat*>(this))
{
}

NativeKnobRepeat::~NativeKnobRepeat()
{
    *_self = NULL;
}

KnobIntPtr
NativeKnobRepeat::createCount(KnobHolder* holder)
{
    _holder = holder;
    KnobIntPtr count = AppManager::createKnob<KnobInt>(holder, _spec.countLabel);
    count->setName(_spec.countName);
    if (!_spec.countHint.empty()) {
        count->setHintToolTip(_spec.countHint);
    }
    count->setAnimationEnabled(false);
    count->setMinimum(_spec.countMinimum);
    count->setMaximum(_spec.countMaximum);
    count->setDefaultValue(std::clamp(_spec.countDefault, _spec.countMinimum, _spec.countMaximum));
    _count = count;
    if (_spec.rowButtons) {
        // Linking or driving the count need not change its value, which is all onKnobChanged() hears of.
        const std::weak_ptr<NativeKnobRepeat*> self = _self;
        const auto refresh = [self]() {
            const std::shared_ptr<NativeKnobRepeat*> repeat = self.lock();
            if (repeat && *repeat && onMainThread()) {
                (*repeat)->refreshRowButtons();
            }
        };
        const KnobSignalSlotHandler* handler = count->getSignalSlotHandler().get();
        QObject::connect(handler, &KnobSignalSlotHandler::expressionChanged, holder, refresh);
        QObject::connect(handler, &KnobSignalSlotHandler::knobSlaved, holder, refresh);
        QObject::connect(handler, &KnobSignalSlotHandler::linkChanged, holder, refresh);
        QObject::connect(handler, &KnobSignalSlotHandler::driverChanged, holder, refresh);
    }

    return count;
}

KnobIntPtr
NativeKnobRepeat::create(KnobHolder* holder,
                         const KnobPagePtr& page)
{
    KnobIntPtr count = createCount(holder);
    _page = page;
    page->addKnob(count);
    setBlockCount(count->getValue(), true);

    return count;
}

KnobIntPtr
NativeKnobRepeat::create(KnobHolder* holder,
                         const KnobGroupPtr& group)
{
    KnobIntPtr count = createCount(holder);
    _parentGroup = group;
    group->addKnob(count);
    setBlockCount(count->getValue(), true);

    return count;
}

const RepeatedBlockSpec&
NativeKnobRepeat::getSpec() const
{
    return _spec;
}

KnobIntPtr
NativeKnobRepeat::getCountKnob() const
{
    return _count.lock();
}

int
NativeKnobRepeat::getBlockCount() const
{
    std::lock_guard<std::mutex> l(_lock);

    return (int)_blocks.size();
}

KnobIPtr
NativeKnobRepeat::getKnob(int block,
                          const std::string& stem) const
{
    std::lock_guard<std::mutex> l(_lock);

    if ((block < 1) || (block > (int)_blocks.size())) {
        return KnobIPtr();
    }
    const Block& b = _blocks[block - 1];
    for (std::size_t i = 0; (i < _spec.knobs.size()) && (i < b.knobs.size()); ++i) {
        if (_spec.knobs[i].stem == stem) {
            return b.knobs[i].lock();
        }
    }

    return KnobIPtr();
}

KnobGroupPtr
NativeKnobRepeat::getGroup(int block) const
{
    std::lock_guard<std::mutex> l(_lock);

    if ((block < 1) || (block > (int)_blocks.size())) {
        return KnobGroupPtr();
    }

    return _blocks[block - 1].group.lock();
}

int
NativeKnobRepeat::blockOfKnob(const KnobI* knob) const
{
    if (!knob) {
        return 0;
    }
    std::lock_guard<std::mutex> l(_lock);

    for (std::size_t b = 0; b < _blocks.size(); ++b) {
        if (_blocks[b].group.lock().get() == knob) {
            return (int)b + 1;
        }
        for (const KnobIWPtr& weak : _blocks[b].knobs) {
            if (weak.lock().get() == knob) {
                return (int)b + 1;
            }
        }
        if ((_blocks[b].addAfter.lock().get() == knob) || (_blocks[b].remove.lock().get() == knob)) {
            return (int)b + 1;
        }
    }

    return 0;
}

bool
NativeKnobRepeat::ownsKnobName(const std::string& name) const
{
    if ((name == _spec.countName) || isBlockName(name, _spec.groupStem)) {
        return true;
    }
    if (_spec.knobNamesCarryGroup && isGroupKnobName(name, _spec.groupStem)) {
        return true;
    }
    for (const RepeatedKnobSpec& spec : _spec.knobs) {
        if (isBlockName(name, spec.stem)) {
            return true;
        }
    }
    if (_spec.rowButtons) {
        for (const bool addsRow : { true, false }) {
            const std::string stem = _spec.buttonStem.empty() ? std::string(addsRow ? "addAfter" : "remove") : (_spec.buttonStem + (addsRow ? "AddAfter" : "Remove"));
            if (isBlockName(name, stem)) {
                return true;
            }
        }
    }

    return false;
}

std::string
NativeKnobRepeat::groupKnobName(const std::string& groupStem,
                                int block,
                                const std::string& stem)
{
    return knobName(groupStem, block) + capitalised(stem);
}

std::string
NativeKnobRepeat::knobName(const std::string& stem,
                           int block)
{
    return stem + std::to_string(block);
}

std::vector<KnobIPtr>
NativeKnobRepeat::containerChildren() const
{
    if (KnobPagePtr page = _page.lock()) {
        return page->getChildren();
    }
    if (KnobGroupPtr group = _parentGroup.lock()) {
        return group->getChildren();
    }

    return std::vector<KnobIPtr>();
}

void
NativeKnobRepeat::insertInContainer(int index,
                                    const KnobIPtr& knob)
{
    if (KnobPagePtr page = _page.lock()) {
        page->insertKnob(index, knob);
    } else if (KnobGroupPtr group = _parentGroup.lock()) {
        group->insertKnob(index, knob);
    }
}

int
NativeKnobRepeat::insertionIndex() const
{
    const std::vector<KnobIPtr> children = containerChildren();
    KnobIPtr after;
    {
        std::lock_guard<std::mutex> l(_lock);
        if (!_blocks.empty()) {
            const Block& last = _blocks.back();
            after = last.group.lock();
            if (!after) {
                after = last.remove.lock();
            }
            if (!after && !last.knobs.empty()) {
                after = last.knobs.back().lock();
            }
        }
    }
    if (!after) {
        after = _count.lock();
    }
    for (std::size_t i = 0; i < children.size(); ++i) {
        if (children[i] == after) {
            return (int)i + 1;
        }
    }

    return (int)children.size();
}

void
NativeKnobRepeat::createBlock(int block)
{
    Block created;
    int at = insertionIndex();

    KnobGroupPtr group;
    if (!_spec.groupStem.empty()) {
        group = AppManager::createKnob<KnobGroup>(_holder, numberedLabel(_spec.groupLabel, _spec.groupLabelShowsIndex, block, _spec.knobNamesCarryGroup));
        group->setName(knobName(_spec.groupStem, block));
        group->setDefaultValue(true);
        insertInContainer(at++, group);
        created.group = group;
    }
    for (const RepeatedKnobSpec& spec : _spec.knobs) {
        KnobIPtr knob = createRepeatedKnob(_holder, spec, block, _spec.knobNamesCarryGroup && group ? knobName(_spec.groupStem, block) : std::string());
        if (group) {
            group->addKnob(knob);
        } else {
            insertInContainer(at++, knob);
        }
        created.knobs.push_back(knob);
    }
    if (_spec.rowButtons) {
        for (const bool addsRow : { true, false }) {
            KnobButtonPtr button = createRowButton(block, group, addsRow);
            if (group) {
                group->addKnob(button);
            } else {
                insertInContainer(at++, button);
            }
            (addsRow ? created.addAfter : created.remove) = button;
        }
    }

    std::lock_guard<std::mutex> l(_lock);
    _blocks.push_back(created);
}

KnobButtonPtr
NativeKnobRepeat::createRowButton(int block,
                                  const KnobGroupPtr& group,
                                  bool addsRow)
{
    const bool carriesGroup = _spec.knobNamesCarryGroup && group;
    const std::string label = QCoreApplication::translate("NativeKnobRepeat", addsRow ? "Add After" : "Remove").toStdString();
    KnobButtonPtr button = AppManager::createKnob<KnobButton>(_holder, numberedLabel(label, !carriesGroup, block));

    const std::string stem = _spec.buttonStem.empty() ? std::string(addsRow ? "addAfter" : "remove") : (_spec.buttonStem + (addsRow ? "AddAfter" : "Remove"));
    button->setName(repeatedKnobName(stem, block, carriesGroup ? group->getName() : std::string()));
    button->setHintToolTip(QCoreApplication::translate("NativeKnobRepeat", addsRow ? "Inserts a row with default values below this one. The rows below it move down one, with their animation, expressions and links. Does nothing while the number of rows is animated, linked or set by an expression." : "Removes this row. The rows below it move up one, with their animation, expressions and links. Does nothing while the number of rows is animated, linked or set by an expression.").toStdString());
    button->setIconLabel(addsRow ? NATRON_ICONS_PATH "lucide/plus.svg" : NATRON_ICONS_PATH "lucide/minus.svg");
    button->setEvaluateOnChange(false);
    button->setAddNewLine(!addsRow);

    return button;
}

void
NativeKnobRepeat::refreshRowButtons()
{
    if (!_spec.rowButtons) {
        return;
    }
    std::vector<Block> blocks;
    {
        std::lock_guard<std::mutex> l(_lock);
        blocks = _blocks;
    }
    const int count = (int)blocks.size();
    const bool driven = isCountDriven();
    for (const Block& block : blocks) {
        // The default follows, or a disabled button would be saved with the project.
        if (KnobButtonPtr addAfter = block.addAfter.lock()) {
            addAfter->setDefaultAllDimensionsEnabled(!driven && (count < _spec.countMaximum));
        }
        if (KnobButtonPtr remove = block.remove.lock()) {
            remove->setDefaultAllDimensionsEnabled(!driven && (count > _spec.countMinimum));
        }
    }
}

int
NativeKnobRepeat::blockOfRowButton(const KnobI* k,
                                   bool* addsRow) const
{
    if (!_spec.rowButtons) {
        return 0;
    }
    std::lock_guard<std::mutex> l(_lock);

    for (std::size_t b = 0; b < _blocks.size(); ++b) {
        *addsRow = (_blocks[b].addAfter.lock().get() == k);
        if (*addsRow || (_blocks[b].remove.lock().get() == k)) {
            return (int)b + 1;
        }
    }

    return 0;
}

bool
NativeKnobRepeat::isCountDriven() const
{
    KnobIntPtr count = _count.lock();

    if (!count || count->isAnimated(0) || !count->getExpression(0).empty() || count->isSlave(0) || count->getDriver(0)) {
        return true;
    }
    const KnobLinkGroupPtr group = count->getLinkGroup(0);
    if (!group || !group->isMemberLinked(count.get(), 0)) {
        return false;
    }
    const KnobIPtr master = count->getAliasMaster();
    for (const KnobLinkGroup::Member& member : group->getMembers()) {
        KnobIPtr knob = member.knob.lock();
        if (knob && (knob != count) && (knob != master) && member.linked && !member.alias) {
            return true;
        }
    }

    return false;
}

void
NativeKnobRepeat::deleteLastBlock()
{
    Block removed;
    {
        std::lock_guard<std::mutex> l(_lock);
        if (_blocks.empty()) {
            return;
        }
        removed = _blocks.back();
        _blocks.pop_back();
    }
    // Children go first: deleting a group deletes its remaining children with their GUI at once.
    for (const KnobButtonWPtr& weak : { removed.remove, removed.addAfter }) {
        if (KnobButtonPtr button = weak.lock()) {
            _holder->deleteKnob(button.get(), false);
        }
    }
    for (std::vector<KnobIWPtr>::reverse_iterator it = removed.knobs.rbegin(); it != removed.knobs.rend(); ++it) {
        if (KnobIPtr knob = it->lock()) {
            _holder->deleteKnob(knob.get(), false);
        }
    }
    if (KnobGroupPtr group = removed.group.lock()) {
        _holder->deleteKnob(group.get(), false);
    }
}

void
NativeKnobRepeat::setBlockCount(int count,
                                bool loading)
{
    if (!_holder || !onMainThread()) {
        return;
    }
    const int wanted = std::clamp(count, _spec.countMinimum, _spec.countMaximum);
    const int before = getBlockCount();
    for (int b = before; b < wanted; ++b) {
        createBlock(b + 1);
    }
    for (int b = before; b > wanted; --b) {
        deleteLastBlock();
    }
    refreshRowButtons();
    if (loading || (before == wanted)) {
        return;
    }
    EffectInstance* effect = dynamic_cast<EffectInstance*>(_holder);
    NodePtr node = effect ? effect->getNode() : NodePtr();
    if (node && node->isNodeCreated()) {
        try {
            node->declarePythonFields();
        } catch (const std::logic_error&) {
            // The node is not in Python yet: adding it there declares every knob.
        }
    }
    scheduleGuiRefresh();
}

void
NativeKnobRepeat::scheduleGuiRefresh()
{
    if (_guiRefreshPending.exchange(true)) {
        return;
    }
    // Deferred: the count's own widget, which may be the one being edited, is rebuilt too.
    QTimer::singleShot(0, _holder, [this]() {
        _guiRefreshPending.store(false);
        _holder->recreateKnobs(true);
    });
}

void
NativeKnobRepeat::onKnobsAboutToBeLoaded(const Serialization::NodeSerializationPtr& serialization)
{
    if (!serialization) {
        return;
    }
    int count = _spec.countDefault;
    for (const Serialization::KnobSerialization& knob : serialization->knobs) {
        if (knob.name == _spec.countName) {
            if (std::optional<int> saved = savedInt(knob)) {
                count = *saved;
            }
            break;
        }
    }
    setBlockCount(count, true);
}

void
NativeKnobRepeat::onKnobsLoaded()
{
    KnobIntPtr count = _count.lock();

    if (count) {
        setBlockCount(count->getValue(), false);
    }
}

bool
NativeKnobRepeat::onKnobChanged(KnobI* k)
{
    KnobIntPtr count = _count.lock();

    if (!k || !count) {
        return false;
    }
    if (k != count.get()) {
        bool addsRow = false;
        const int block = blockOfRowButton(k, &addsRow);
        if ((block > 0) && onMainThread()) {
            onRowButtonPressed(block, addsRow, k->getLabel());
        }

        return false;
    }
    if (!onMainThread()) {
        return true;
    }
    EffectInstance* effect = dynamic_cast<EffectInstance*>(_holder);
    NodePtr node = effect ? effect->getNode() : NodePtr();
    if (node && node->isRestoringKnobs()) {
        setBlockCount(count->getValue(), true);

        return true;
    }
    AppInstancePtr app = _holder->getApp();
    const UndoRecorderPtr recorder = (app && !_applyingState) ? app->getRecordingUndoRecorder() : UndoRecorderPtr();
    State before;
    if (recorder) {
        before = captureState();
    }
    setBlockCount(count->getValue(), false);
    if (!recorder || !node || (before.count == getBlockCount())) {
        return true;
    }
    // The blocks' knobs are not touched: the record deletes and recreates them.
    UndoTouched touched;
    touched.nodes.push_back(node);
    recorder->record(std::make_shared<NativeKnobRepeatCommand>(_self, before, captureState(), count->getLabel()), touched);

    return true;
}

void
NativeKnobRepeat::onRowButtonPressed(int block,
                                     bool addsRow,
                                     const std::string& text)
{
    EffectInstance* effect = dynamic_cast<EffectInstance*>(_holder);
    NodePtr node = effect ? effect->getNode() : NodePtr();
    const int count = getBlockCount();

    if (_applyingState || !node || node->isRestoringKnobs() || isCountDriven() || (addsRow ? (count >= _spec.countMaximum) : (count <= _spec.countMinimum))) {
        return;
    }
    AppInstancePtr app = _holder->getApp();
    const UndoRecorderPtr recorder = app ? app->getRecordingUndoRecorder() : UndoRecorderPtr();
    const State before = captureState();
    State after = before;

    _holder->beginChanges();
    if (addsRow) {
        setBlockCount(count + 1, false);
        BlockState created = captureState().blocks.back();
        created.useDefaults = true;
        insertBlockState(after, block, created);
    } else {
        eraseBlockState(after, block - 1);
    }
    applyState(after);
    _holder->endChanges();

    if (!recorder) {
        return;
    }
    UndoTouched touched;
    touched.nodes.push_back(node);
    recorder->record(std::make_shared<NativeKnobRepeatCommand>(_self, before, captureState(), text), touched);
}

bool
NativeKnobRepeat::isMovingBlocks() const
{
    return _applyingState;
}

bool
NativeKnobRepeat::KnobRef::operator==(const KnobRef& ref) const
{
    return (block == ref.block) && (knob == ref.knob) && ((block >= 0) || (other.lock() == ref.other.lock()));
}

KnobIPtr
NativeKnobRepeat::resolve(const KnobRef& ref) const
{
    if (ref.block < 0) {
        return ref.other.lock();
    }
    std::lock_guard<std::mutex> l(_lock);

    if ((ref.block >= (int)_blocks.size()) || (ref.knob < 0) || (ref.knob >= (int)_blocks[ref.block].knobs.size())) {
        return KnobIPtr();
    }

    return _blocks[ref.block].knobs[ref.knob].lock();
}

NativeKnobRepeat::State
NativeKnobRepeat::captureState() const
{
    std::vector<Block> blocks;
    {
        std::lock_guard<std::mutex> l(_lock);
        blocks = _blocks;
    }
    State state;
    state.count = (int)blocks.size();
    for (const Block& block : blocks) {
        BlockState blockState;
        if (KnobGroupPtr group = block.group.lock()) {
            blockState.groupOpen = group->getValue();
            blockState.groupSecret = group->getIsSecret();
            blockState.groupEnabled = group->isEnabled(0);
        }
        for (const KnobIWPtr& weak : block.knobs) {
            Serialization::KnobSerialization serialization;
            if (KnobIPtr knob = weak.lock()) {
                knob->toSerialization(&serialization);
            }
            blockState.knobs.push_back(serialization);
        }
        state.blocks.push_back(blockState);
    }
    captureLinks(&state);

    return state;
}

void
NativeKnobRepeat::captureLinks(State* state) const
{
    std::vector<std::pair<KnobIPtr, KnobRef>> knobs;
    std::map<const KnobI*, KnobRef> refs;
    {
        std::lock_guard<std::mutex> l(_lock);
        for (std::size_t b = 0; b < _blocks.size(); ++b) {
            for (std::size_t i = 0; i < _blocks[b].knobs.size(); ++i) {
                if (KnobIPtr knob = _blocks[b].knobs[i].lock()) {
                    KnobRef ref;
                    ref.block = (int)b;
                    ref.knob = (int)i;
                    refs[knob.get()] = ref;
                    knobs.push_back(std::make_pair(knob, ref));
                }
            }
        }
    }
    const auto refOf = [&refs](const KnobIPtr& knob) {
        const std::map<const KnobI*, KnobRef>::const_iterator found = refs.find(knob.get());
        if (found != refs.end()) {
            return found->second;
        }
        KnobRef ref;
        ref.other = UndoKnobRef(knob);

        return ref;
    };

    std::set<KnobLinkGroupPtr> seen;
    for (const std::pair<KnobIPtr, KnobRef>& entry : knobs) {
        const KnobIPtr& knob = entry.first;
        for (int d = 0; d < knob->getDimension(); ++d) {
            const std::pair<int, KnobIPtr> master = knob->getMaster(d);
            if (master.second) {
                state->oneWayLinks.push_back({ entry.second, d, refOf(master.second), master.first, knob->isMastersPersistenceIgnored() });
            }
            const KnobLinkGroupPtr group = knob->getLinkGroup(d);
            if (!group || !seen.insert(group).second) {
                continue;
            }
            // Restoring a group takes the state of its first linked member, which must be a row's.
            std::vector<LinkMember> rows;
            std::vector<LinkMember> others;
            for (const KnobLinkGroup::Member& member : group->getMembers()) {
                KnobIPtr memberKnob = member.knob.lock();
                if (!memberKnob || member.alias) {
                    continue;
                }
                const KnobRef ref = refOf(memberKnob);
                ((ref.block >= 0) ? rows : others).push_back({ ref, member.dimension, member.linked, member.nodeLink });
            }
            if (!rows.empty() && (rows.size() + others.size() > 1)) {
                rows.insert(rows.end(), others.begin(), others.end());
                state->linkGroups.push_back(rows);
            }
        }
        if (KnobIPtr master = knob->getAliasMaster()) {
            state->aliases.push_back({ entry.second, refOf(master) });
        }
        for (const KnobIPtr& alias : knob->getAliasesOfThis()) {
            const KnobRef ref = refOf(alias);
            if (ref.block < 0) {
                state->aliases.push_back({ ref, entry.second });
            }
        }
        KnobI::ListenerDimsMap listeners;
        knob->getListeners(listeners);
        for (const KnobI::ListenerDimsMap::value_type& listener : listeners) {
            KnobIPtr slave = listener.first.lock();
            // A slave in a row is listed from its own side.
            if (!slave || refs.count(slave.get())) {
                continue;
            }
            for (int d = 0; d < slave->getDimension(); ++d) {
                const std::pair<int, KnobIPtr> master = slave->getMaster(d);
                if (master.second == knob) {
                    state->oneWayLinks.push_back({ refOf(slave), d, entry.second, master.first, slave->isMastersPersistenceIgnored() });
                }
            }
        }
    }
} // NativeKnobRepeat::captureLinks

void
NativeKnobRepeat::dropLinks(const State& current,
                            const State& wanted) const
{
    for (const AliasLink& link : current.aliases) {
        KnobIPtr alias = resolve(link.alias);
        KnobIPtr master = resolve(link.master);
        if (alias && master && !contains(wanted.aliases, link)) {
            alias->setKnobAsAliasOfThis(master, false);
        }
    }
    for (const OneWayLink& link : current.oneWayLinks) {
        KnobIPtr slave = resolve(link.slave);
        if (slave && slave->isSlave(link.dimension) && !contains(wanted.oneWayLinks, link)) {
            slave->unSlave(link.dimension, false);
        }
    }
    for (const std::vector<LinkMember>& group : current.linkGroups) {
        if (contains(wanted.linkGroups, group)) {
            continue;
        }
        for (const LinkMember& member : group) {
            KnobIPtr knob = (member.knob.block >= 0) ? resolve(member.knob) : KnobIPtr();
            if (knob) {
                knob->leaveLinkGroups(member.dimension);
            }
        }
    }
}

void
NativeKnobRepeat::restoreLinks(const State& current,
                               const State& wanted) const
{
    KnobsVec members;
    std::map<KnobIPtr, Serialization::KnobSerialization> stored;
    int id = 0;
    for (const std::vector<LinkMember>& group : wanted.linkGroups) {
        if (contains(current.linkGroups, group)) {
            continue;
        }
        const std::string groupId = std::to_string(id++);
        for (const LinkMember& member : group) {
            KnobIPtr knob = resolve(member.knob);
            if (!knob || (member.dimension >= knob->getDimension())) {
                continue;
            }
            Serialization::KnobSerialization& links = stored[knob];
            if (links.dimensions.empty()) {
                links.dimensions.resize(knob->getDimension());
                members.push_back(knob);
            }
            std::optional<Serialization::KnobLinkGroupSerialization>& link = links.dimensions[member.dimension].linkGroup;
            link.emplace();
            link->id = groupId;
            link->linked = member.linked;
            link->nodeLink = member.nodeLink;
        }
    }
    for (const std::pair<const KnobIPtr, Serialization::KnobSerialization>& entry : stored) {
        entry.first->storeLinkGroupsFromSerialization(entry.second);
    }
    if (!members.empty()) {
        KnobHelper::restoreLinkGroups(NodesList(), false, members);
    }
    for (const AliasLink& link : wanted.aliases) {
        KnobIPtr alias = resolve(link.alias);
        KnobIPtr master = resolve(link.master);
        if (alias && master && !contains(current.aliases, link)) {
            alias->setKnobAsAliasOfThis(master, true);
        }
    }
    for (const OneWayLink& link : wanted.oneWayLinks) {
        KnobIPtr slave = resolve(link.slave);
        KnobIPtr master = resolve(link.master);
        if (slave && master && !contains(current.oneWayLinks, link)) {
            slave->slaveTo(link.dimension, master, link.masterDimension, link.persistenceIgnored);
        }
    }
} // NativeKnobRepeat::restoreLinks

void
NativeKnobRepeat::applyState(const State& state)
{
    KnobIntPtr count = _count.lock();

    if (!_holder || !count || !onMainThread()) {
        return;
    }
    const bool wasApplying = _applyingState;
    _applyingState = true;
    _holder->beginChanges();

    // Blocks are deleted last, once what the rest of the project links to in them has moved.
    const int blocksBefore = std::min(getBlockCount(), count->getValue());
    setBlockCount(std::max(getBlockCount(), state.count), false);
    const State current = captureState();
    dropLinks(current, state);

    struct ChangedKnob {
        KnobIPtr knob;
        const Serialization::KnobSerialization* saved;
        bool useDefaults;
    };
    std::vector<ChangedKnob> changed;
    for (std::size_t b = 0; (b < state.blocks.size()) && (b < current.blocks.size()); ++b) {
        const BlockState& block = state.blocks[b];
        for (std::size_t i = 0; (i < block.knobs.size()) && (i < current.blocks[b].knobs.size()); ++i) {
            KnobRef ref;
            ref.block = (int)b;
            ref.knob = (int)i;
            KnobIPtr knob = resolve(ref);
            if (knob && !block.knobs[i].typeName.empty() && (block.useDefaults || !sameKnobState(current.blocks[b].knobs[i], block.knobs[i]))) {
                changed.push_back({ knob, &block.knobs[i], block.useDefaults });
            }
        }
        if (KnobGroupPtr group = getGroup((int)b + 1)) {
            if (group->getValue() != block.groupOpen) {
                group->setValue(block.groupOpen);
            }
            group->setSecret(block.groupSecret);
            if (group->isEnabled(0) != block.groupEnabled) {
                group->setEnabled(0, block.groupEnabled);
            }
        }
    }
    // Before any value moves: an expression still in place would be evaluated against half-moved rows.
    for (const ChangedKnob& change : changed) {
        for (int i = 0; i < change.knob->getDimension(); ++i) {
            change.knob->clearExpression(i, true);
        }
    }
    for (const ChangedKnob& change : changed) {
        applyKnobState(change.knob, *change.saved, change.useDefaults);
    }
    for (const ChangedKnob& change : changed) {
        if (!change.useDefaults) {
            change.knob->restoreExpressionsFromSerialization(*change.saved, std::map<std::string, std::string>());
        }
    }
    restoreLinks(current, state);

    AppInstancePtr app = _holder->getApp();
    if (app && (state.count > blocksBefore)) {
        // Expressions elsewhere that read a block while it was gone are invalid until rechecked.
        std::set<std::string> names;
        for (int b = blocksBefore; b < getBlockCount(); ++b) {
            for (std::size_t i = 0; i < _spec.knobs.size(); ++i) {
                KnobRef ref;
                ref.block = b;
                ref.knob = (int)i;
                if (KnobIPtr knob = resolve(ref)) {
                    names.insert(knob->getName());
                }
            }
        }
        app->recheckInvalidExpressionsReferencing(names);
    }

    setBlockCount(state.count, false);
    if (count->getValue() != state.count) {
        count->setValue(state.count);
    }
    _holder->endChanges();
    _applyingState = wasApplying;
} // NativeKnobRepeat::applyState

NATRON_NAMESPACE_EXIT
