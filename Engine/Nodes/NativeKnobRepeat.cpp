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
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/UndoCommand.h"
#include "Engine/UndoRecorder.h"
#include "Serialization/NodeSerialization.h"

NATRON_NAMESPACE_ENTER

namespace {

std::mutex&
countKnobsLock()
{
    static std::mutex lock;

    return lock;
}

std::set<const KnobI*>&
countKnobs()
{
    static std::set<const KnobI*> knobs;

    return knobs;
}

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

KnobIPtr
createRepeatedKnob(KnobHolder* holder,
                   const RepeatedKnobSpec& spec,
                   int block,
                   const std::string& groupName)
{
    const std::string label = numberedLabel(spec.label, spec.labelShowsIndex, block);
    std::string name;
    if (groupName.empty() || spec.stem.empty()) {
        name = NativeKnobRepeat::knobName(spec.stem, block);
    } else {
        name = groupName + capitalised(spec.stem);
    }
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

} // anonymous namespace

/**
 * @brief Undoes and redoes a count change, applying the blocks' states from before and after it.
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
    , _countKey(NULL)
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
    if (_countKey) {
        std::lock_guard<std::mutex> l(countKnobsLock());
        countKnobs().erase(_countKey);
    }
}

bool
NativeKnobRepeat::isCountKnob(const KnobI* knob)
{
    if (!knob) {
        return false;
    }
    std::lock_guard<std::mutex> l(countKnobsLock());

    return countKnobs().count(knob) > 0;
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
    {
        std::lock_guard<std::mutex> l(countKnobsLock());
        if (_countKey) {
            countKnobs().erase(_countKey);
        }
        _countKey = count.get();
        countKnobs().insert(_countKey);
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

    std::lock_guard<std::mutex> l(_lock);
    _blocks.push_back(created);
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

    if (!k || !count || (k != count.get())) {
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
        for (const KnobIWPtr& weak : block.knobs) {
            KnobIPtr knob = weak.lock();
            if (!knob) {
                continue;
            }
            Serialization::KnobSerialization serialization;
            knob->toSerialization(&serialization);
            state.knobs.push_back(serialization);
        }
    }

    return state;
}

void
NativeKnobRepeat::applyState(const State& state)
{
    KnobIntPtr count = _count.lock();

    if (!_holder || !count || !onMainThread()) {
        return;
    }
    const bool wasApplying = _applyingState;
    _applyingState = true;
    setBlockCount(state.count, false);
    if (count->getValue() != state.count) {
        count->setValue(state.count);
    }
    for (const Serialization::KnobSerialization& saved : state.knobs) {
        KnobIPtr knob = _holder->getKnobByName(saved.name);
        if (!knob || (blockOfKnob(knob.get()) == 0)) {
            continue;
        }
        knob->beginChanges();
        for (int i = 0; i < knob->getDimension(); ++i) {
            knob->clearExpression(i, true);
            knob->resetToDefaultValueWithoutSecretNessAndEnabledNess(i);
        }
        knob->fromSerialization(saved);
        knob->restoreExpressionsFromSerialization(saved, std::map<std::string, std::string>());
        knob->endChanges();
    }
    _applyingState = wasApplying;
}

NATRON_NAMESPACE_EXIT
