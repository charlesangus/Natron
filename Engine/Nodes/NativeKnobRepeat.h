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
#include "Engine/UndoKnobRef.h"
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
 *
 * rowButtons gives each block an Add After and a Remove button after its knobs, named from the stems
 * addAfter and remove as any other knob of the block is, so no knob may use those stems. A node with
 * two repeats gives one of them a buttonStem, which makes them <buttonStem>AddAfter and
 * <buttonStem>Remove.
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
    bool rowButtons = false;
    std::string buttonStem;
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
 * With RepeatedBlockSpec::rowButtons, Add After inserts a block of defaults below its own and Remove
 * deletes its own, one undo step each. The blocks below keep their knobs: what moves from one
 * numbered knob to the next is its value, animation, expressions, driver, enabled and secret state,
 * two-way links, aliases and one-way links, and the group's open state. A knob's own defaults stay
 * with its number. For the user:
 *  - The text of an expression never changes. After an insertion above row 3, an expression reading
 *    amount3, in the row or elsewhere, reads what was row 2; one reading a row that is gone is invalid
 *    until that row exists again.
 *  - A parameter linked to a row, or exposing it on a group, follows the row to its new number.
 *  - Add After is disabled at the count's maximum and Remove at its minimum. A minimum of 0 lets the
 *    last row be removed, and the count knob then brings rows back.
 *  - Both do nothing while the count is animated, has an expression or a driver, follows another
 *    parameter one-way, or shares its value with a parameter other than an alias. Something else then
 *    decides the count, or, for linked nodes, the other node would resize without moving its rows.
 *
 * A press reaches the node as one change of the count knob, sent once the blocks are in place. The
 * knobs written on the way there still report their own changes: a node that reacts to those with
 * work the count change repeats can skip them while isMovingBlocks().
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
     * k is the count knob. Also handles a press of a row button, for which it returns false: the
     * node has then already been told through the count knob.
     **/
    bool onKnobChanged(KnobI* k);

    // Whether blocks are being written by a button press, an undo or a redo.
    bool isMovingBlocks() const;

    // A knob of a block, by position so that it moves with the block, or any other knob.
    struct KnobRef {
        int block = -1;
        int knob = -1;
        UndoKnobRef other;

        bool operator==(const KnobRef& ref) const;
    };

    struct BlockState {
        // By position in the spec; an entry without a type name stands for a knob that was gone.
        std::vector<Serialization::KnobSerialization> knobs;
        bool groupOpen = true;
        bool groupSecret = false;
        bool groupEnabled = true;

        // The knobs take their own defaults instead of the values held here.
        bool useDefaults = false;
    };

    struct LinkMember {
        KnobRef knob;
        int dimension = 0;
        bool linked = true;
        bool nodeLink = false;

        bool operator==(const LinkMember&) const = default;
    };

    struct AliasLink {
        KnobRef alias;
        KnobRef master;

        bool operator==(const AliasLink&) const = default;
    };

    struct OneWayLink {
        KnobRef slave;
        int dimension = 0;
        KnobRef master;
        int masterDimension = 0;
        bool persistenceIgnored = false;

        bool operator==(const OneWayLink&) const = default;
    };

    struct State {
        int count = 0;
        std::vector<BlockState> blocks;

        // Two-way link groups, without their aliases.
        std::vector<std::vector<LinkMember>> linkGroups;
        std::vector<AliasLink> aliases;
        std::vector<OneWayLink> oneWayLinks;
    };

    State captureState() const;

    // Sets the blocks to state, then the count knob.
    void applyState(const State& state);

private:
    struct Block {
        KnobGroupWPtr group;
        std::vector<KnobIWPtr> knobs;
        KnobButtonWPtr addAfter;
        KnobButtonWPtr remove;
    };

    KnobIntPtr createCount(KnobHolder* holder);

    void createBlock(int block);

    KnobButtonPtr createRowButton(int block,
                                  const KnobGroupPtr& group,
                                  bool addsRow);

    void refreshRowButtons();

    // The block (from 1) whose button k is, or 0.
    int blockOfRowButton(const KnobI* k,
                         bool* addsRow) const;

    // Whether something other than the user's own edits decides the count.
    bool isCountDriven() const;

    void onRowButtonPressed(int block,
                            bool addsRow,
                            const std::string& text);

    KnobIPtr resolve(const KnobRef& ref) const;

    void captureLinks(State* state) const;

    void dropLinks(const State& current,
                   const State& wanted) const;

    void restoreLinks(const State& current,
                      const State& wanted) const;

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
    mutable std::mutex _lock;
    std::vector<Block> _blocks;
    std::atomic<bool> _guiRefreshPending;
    bool _applyingState;

    // Undo records hold this weakly: it expires with the object.
    std::shared_ptr<NativeKnobRepeat*> _self;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Nodes_NativeKnobRepeat_h
