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

#ifndef Engine_Nodes_NativeKnobRepeat_h
#define Engine_Nodes_NativeKnobRepeat_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

#include "Engine/ChoiceOption.h"
#include "Engine/EngineFwd.h"
#include "Serialization/KnobSerialization.h"
#include "Serialization/SerializationFwd.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief One knob of a repeated block. Block n (counting from 1) holds a knob named stem
 * followed by n, labelled label, or label followed by " n" when labelShowsIndex is set.
 *
 * defaults holds one value per dimension; a missing dimension takes the last value given, or 0.
 * A Choice takes its default option index from defaults, a Bool its default from whether the
 * value is non-zero, a String its default from defaultString. dimension applies to Int, Double
 * and Color (3 or 4) knobs, and to Parametric knobs as their number of curves. A Button holds no
 * value and leaves the node's hash alone; a Parametric knob starts with no control points, which
 * configure adds. configure, when set, runs on each created knob before it is placed,
 * for settings the declaration does not cover.
 **/
struct RepeatedKnobSpec {
    enum class Type {
        Int,
        Double,
        Bool,
        Choice,
        String,
        Color,
        Button,
        Parametric,
    };

    Type type = Type::Double;
    std::string stem;
    std::string label;
    bool labelShowsIndex = false;
    std::string hint;
    int dimension = 1;
    std::vector<double> defaults;
    std::string defaultString;
    std::vector<ChoiceOption> choices;
    std::optional<double> minimum;
    std::optional<double> maximum;
    std::optional<double> displayMinimum;
    std::optional<double> displayMaximum;
    bool animates = true;
    bool newLine = true;
    std::function<void(const KnobIPtr& knob, int block)> configure;
};

/**
 * @brief The count knob and the block template of a NativeKnobRepeat. When groupStem is set,
 * block n's knobs sit in a group named groupStem followed by n, labelled groupLabel, or
 * groupLabel followed by " n" when groupLabelShowsIndex is set. With knobNamesCarryGroup the index is attached
 * to the label without a space, matching the group's script name, and each knob
 * is named after its group (groupStem, n, then the knob's stem with a capital), so its label may omit
 * the group's name.
 **/
struct RepeatedBlockSpec {
    std::string countName;
    std::string countLabel;
    std::string countHint;
    int countDefault = 1;
    int countMinimum = 0;
    int countMaximum = 64;
    std::string groupStem;
    std::string groupLabel;
    bool groupLabelShowsIndex = true;
    bool knobNamesCarryGroup = false;
    std::vector<RepeatedKnobSpec> knobs;
};

/**
 * @brief A run of numbered knob blocks a native node grows and shrinks with an integer count
 * knob, such as one block of controls per layer.
 *
 * The node creates it in initializeKnobs() with create(), which adds the count knob to a page or
 * group and the count's default number of blocks after it. The blocks are plug-in knobs, not user
 * knobs: they save and load like the node's other knobs and cannot be deleted by the user.
 *
 * The node forwards onKnobsAboutToBeLoaded(), onKnobsLoaded() and knobChanged() here. A count
 * change deletes the blocks past the new count or creates the missing ones with their defaults,
 * so lowering the count and raising it again resets the blocks in between. Loading a saved node
 * creates the saved count's blocks before the saved values are applied, so they land in them. A
 * count change made while the application records undo is recorded with every block's state
 * before and after, so undoing it brings deleted blocks back with their values, animation and
 * expressions.
 *
 * The object must live as long as its holder, as a member of the node. Block knobs are created
 * and deleted on the main thread only; getKnob() may be called from any thread.
 **/
class NativeKnobRepeat {
public:
    explicit NativeKnobRepeat(const RepeatedBlockSpec& spec);

    ~NativeKnobRepeat();

    NativeKnobRepeat(const NativeKnobRepeat&) = delete;
    NativeKnobRepeat& operator=(const NativeKnobRepeat&) = delete;

    KnobIntPtr create(KnobHolder* holder,
                      const KnobPagePtr& page);

    KnobIntPtr create(KnobHolder* holder,
                      const KnobGroupPtr& group);

    const RepeatedBlockSpec& getSpec() const;

    KnobIntPtr getCountKnob() const;

    // The number of blocks that exist, which follows the count knob outside a load.
    int getBlockCount() const;

    // The knob of block (from 1) declared with stem, or null.
    KnobIPtr getKnob(int block,
                     const std::string& stem) const;

    template <typename KNOB_TYPE>
    std::shared_ptr<KNOB_TYPE> getKnob(int block,
                                       const std::string& stem) const
    {
        return std::dynamic_pointer_cast<KNOB_TYPE>(getKnob(block, stem));
    }

    // The group of block (from 1), or null without groupStem.
    KnobGroupPtr getGroup(int block) const;

    // The block (from 1) knob belongs to, as one of its knobs or its group, or 0.
    int blockOfKnob(const KnobI* knob) const;

    /**
     * @brief Whether name is the count knob's or one a block's knob or group takes, whether or not
     * that block exists. Unlike blockOfKnob(), it holds while a block's knobs are being created or
     * deleted, when they exist on the holder but not in the block list.
     **/
    bool ownsKnobName(const std::string& name) const;

    static std::string knobName(const std::string& stem,
                                int block);

    // The name of a block's knob when the spec sets knobNamesCarryGroup: the group's name, then the stem with a capital.
    static std::string groupKnobName(const std::string& groupStem,
                                     int block,
                                     const std::string& stem);

    // Creates the saved count's blocks so the values loaded next find their knobs.
    void onKnobsAboutToBeLoaded(const Serialization::NodeSerializationPtr& serialization);

    /**
     * @brief Brings the blocks in line with the count knob, for a load that set the count without
     * onKnobsAboutToBeLoaded(), as applying a preset does: blocks created then hold defaults.
     **/
    void onKnobsLoaded();

    /**
     * @brief For the node's knobChanged(): follows a change of the count knob, and returns whether
     * k is the count knob.
     **/
    bool onKnobChanged(KnobI* k);

    /**
     * @brief Whether knob is the count knob of a live repeat. The host lets a count change reach
     * knobChanged() even while it holds a PyPlug's other changes back, so a script that raises a
     * count finds the new blocks' knobs.
     **/
    static bool isCountKnob(const KnobI* knob);

    struct State {
        int count = 0;
        std::vector<Serialization::KnobSerialization> knobs;
    };

    State captureState() const;

    // Sets the count knob and the blocks to state; blocks created past it hold defaults.
    void applyState(const State& state);

private:
    struct Block {
        KnobGroupWPtr group;
        std::vector<KnobIWPtr> knobs;
    };

    KnobIntPtr createCount(KnobHolder* holder);

    void createBlock(int block);

    void deleteLastBlock();

    /**
     * @brief Creates or deletes blocks until there are count of them, clamped to the count range.
     * Outside a load, declares the change to Python and rebuilds the settings panel once the
     * event loop runs.
     **/
    void setBlockCount(int count,
                       bool loading);

    std::vector<KnobIPtr> containerChildren() const;

    void insertInContainer(int index,
                           const KnobIPtr& knob);

    int insertionIndex() const;

    void scheduleGuiRefresh();

    RepeatedBlockSpec _spec;
    KnobHolder* _holder;
    KnobPageWPtr _page;
    KnobGroupWPtr _parentGroup;
    KnobIntWPtr _count;
    const KnobI* _countKey;
    mutable std::mutex _lock;
    std::vector<Block> _blocks;
    std::atomic<bool> _guiRefreshPending;
    bool _applyingState;

    // Undo records hold this weakly: it expires with the object.
    std::shared_ptr<NativeKnobRepeat*> _self;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_NativeKnobRepeat_h
