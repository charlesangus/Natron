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

#ifndef NATRON_ENGINE_KNOBSHUFFLEMAP_H
#define NATRON_ENGINE_KNOBSHUFFLEMAP_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <memory>
#include <string>
#include <vector>

#include <QtCore/QCoreApplication>
#include <QtCore/QMutex>

#include "Engine/EngineFwd.h"
#include "Engine/KnobTypes.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief One output channel's source: another input's channel, or a constant 0 or 1.
 * There is no "keep" kind: an output channel with no stored row uses
 * KnobShuffleMap::defaultSource(), the identity-by-index source, instead.
 **/
struct ShuffleSource {
    enum Kind {
        eInput,
        eZero,
        eOne
    };

    Kind kind;
    int slot; // 1 or 2; meaningful only when kind == eInput
    int index; // channel index within the slot's layer; meaningful only when kind == eInput

    ShuffleSource()
        : kind(eZero)
        , slot(0)
        , index(0)
    {
    }

    static ShuffleSource makeInput(int slot, int index)
    {
        ShuffleSource src;

        src.kind = eInput;
        src.slot = slot;
        src.index = index;

        return src;
    }

    static ShuffleSource makeZero()
    {
        ShuffleSource src;

        src.kind = eZero;

        return src;
    }

    static ShuffleSource makeOne()
    {
        ShuffleSource src;

        src.kind = eOne;

        return src;
    }

    bool operator==(const ShuffleSource& other) const
    {
        if (kind != other.kind) {
            return false;
        }
        if (kind == eInput) {
            return slot == other.slot && index == other.index;
        }

        return true;
    }

    bool operator!=(const ShuffleSource& other) const
    {
        return !(*this == other);
    }
};

/**
 * @brief One row of a KnobShuffleMap: an explicit override of the source wired to output
 * slot outSlot's channel outIndex. A channel with no row uses the identity-by-index
 * default instead; see KnobShuffleMap::defaultSource().
 **/
struct ShuffleMapRow {
    int outSlot;
    int outIndex;
    ShuffleSource src;

    ShuffleMapRow()
        : outSlot(0)
        , outIndex(0)
        , src()
    {
    }

    bool operator==(const ShuffleMapRow& other) const
    {
        return outSlot == other.outSlot && outIndex == other.outIndex && src == other.src;
    }

    bool operator!=(const ShuffleMapRow& other) const
    {
        return !(*this == other);
    }
};

/**
 * @brief The in1, in2, out1, out2 and mapping knobs of a node holding a KnobShuffleMap, and the
 * slot, output and source resolution the knob, its matrix interface and the node's render all
 * read, so that every Shuffle kind resolves them the same way.
 **/
class ShuffleMapHolder {
public:
    virtual ~ShuffleMapHolder()
    {
    }

    /**
     * @brief The layer ID slot (1 or 2) reads, empty for None.
     **/
    std::string getSlotLayer(int slot) const WARN_UNUSED_RETURN;

    /**
     * @brief The layer ID output slot (1 or 2) writes, empty for None. out2 resolves to None
     * when it names the same layer as out1, or when both are colour views sharing a channel bit
     * (rgba and alpha overlap; rgb and alpha do not, and merge into the one colour plane).
     **/
    std::string getOutputLayer(int slot) const WARN_UNUSED_RETURN;

    /**
     * @brief The source outSlot's channel outIndex actually renders from. A mapping row is
     * returned as stored. Without one the source is implicit: 0 when slot K (K = outSlot) is
     * None. When outK and slot K are both colour views, it is the slot's channel on the same
     * colour bit (alpha's A reads rgba's A, xy's X reads rgba's R), or 0 when the slot's view
     * does not cover that bit. Otherwise it is inK.i (i = outIndex), even when slot K's layer
     * lacks that channel, so that the render fails on it instead of silently writing 0.
     **/
    ShuffleSource getEffectiveSource(int outSlot, int outIndex, double time, ViewIdx view) const WARN_UNUSED_RETURN;

    /**
     * @brief When outLayer and slotLayer are both colour views, sets *src to slot outSlot's
     * channel on the colour bit outIndex occupies in outLayer, or 0 when slotLayer lacks that
     * bit, and returns true. False, leaving *src untouched, otherwise.
     **/
    static bool colorViewSource(const std::string& outLayer,
                                const std::string& slotLayer,
                                int outSlot,
                                int outIndex,
                                ShuffleSource* src) WARN_UNUSED_RETURN;

protected:
    static void configureLayerSelect(const KnobLayerSelectPtr& knob,
                                     const std::string& name,
                                     bool allowNone,
                                     bool defaultNone);

    bool isSlotOrOutputKnob(const KnobI* k) const WARN_UNUSED_RETURN;

    bool isMappingKnob(const KnobI* k) const WARN_UNUSED_RETURN;

    /**
     * @brief The node-graph sub-label text (unparenthesized): for each output, the slot layers
     * some of its channels read, an arrow and the output layer. An output fed only by the slot
     * of its own layer, or by no slot at all, is left out. Node wraps and displays it, turning
     * "\n" into a line break.
     **/
    std::string buildShuffleSubLabel(double time, ViewIdx view) const WARN_UNUSED_RETURN;

    /**
     * @brief The number of channels output layer layerID has at (time, view), -1 when unknown.
     **/
    virtual int outputChannelCount(const std::string& layerID, double time, ViewIdx view) const WARN_UNUSED_RETURN = 0;

    KnobLayerSelectWPtr _in1;
    KnobLayerSelectWPtr _in2;
    KnobLayerSelectWPtr _out1;
    KnobLayerSelectWPtr _out2;
    std::weak_ptr<KnobShuffleMap> _mapping;
};

/**
 * @brief A table mapping Shuffle output channels to their sources.
 *
 * Rows are persisted as one KnobTable string with the columns Out/Src, e.g.
 * "<Out>out1.3</Out><Src>in2.0</Src>": Out is "out<K>.<channelIndex>" with K in {1,2},
 * Src is "in<J>.<index>" with J in {1,2}, or "0", or "1". A row is an override; an
 * output channel with no row reads defaultSource(outSlot, outIndex), the identity-by-index
 * source, so an empty table is a true identity mapping.
 *
 * The knob stores overrides only; it has no notion of which layers or channels are
 * actually present at render time; readability of a stored source is resolved by the
 * node that reads the knob, not by this class.
 **/
class KnobShuffleMap
    : public KnobTable {
    Q_DECLARE_TR_FUNCTIONS(KnobShuffleMap)

public:
    static KnobHelper* BuildKnob(KnobHolder* holder,
                                 const std::string& label,
                                 int dimension,
                                 bool declaredByPlugin = true)
    {
        return new KnobShuffleMap(holder, label, dimension, declaredByPlugin);
    }

    KnobShuffleMap(KnobHolder* holder,
                   const std::string& description,
                   int dimension,
                   bool declaredByPlugin);

    virtual ~KnobShuffleMap();

    virtual int getColumnsCount() const OVERRIDE FINAL
    {
        return 2;
    }

    virtual std::string getColumnLabel(int col) const OVERRIDE FINAL;

    virtual std::string getColumnTag(int col) const OVERRIDE FINAL;

    virtual bool isCellEnabled(int /*row*/,
                               int /*col*/,
                               const QStringList& /*values*/) const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return true;
    }

    virtual bool isColumnEditable(int /*col*/) OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return false;
    }

    virtual bool useEditButton() const OVERRIDE FINAL
    {
        return false;
    }

    std::vector<ShuffleMapRow> getRows() const;

    /**
     * @brief The identity-by-index default for output slot outSlot's channel outIndex:
     * makeInput(outSlot, outIndex), i.e. the same slot number and channel index on the
     * input side.
     **/
    static ShuffleSource defaultSource(int outSlot, int outIndex) WARN_UNUSED_RETURN;

    /**
     * @brief The stored row for (outSlot, outIndex), or defaultSource(outSlot, outIndex)
     * when there is none.
     **/
    ShuffleSource getSource(int outSlot, int outIndex) const;

    /**
     * @brief Whether (outSlot, outIndex) has a stored row, as opposed to falling back to
     * defaultSource().
     **/
    bool hasExplicitSource(int outSlot, int outIndex) const WARN_UNUSED_RETURN;

    /**
     * @brief (outSlot, outIndex)'s implicit source absent any stored row: defaultSource()
     * ordinarily, but when this knob's holder is a ShuffleMapHolder whose outSlot output and
     * slot are both colour views (rgba, rgb, alpha, xy), ShuffleMapHolder::colorViewSource() --
     * the same bit wiring ShuffleMapHolder::getEffectiveSource() falls back to when there is no
     * explicit row, so the two always agree on which value is redundant. setSource() uses this, not defaultSource(),
     * to decide whether a row is worth storing.
     **/
    ShuffleSource implicitDefault(int outSlot, int outIndex) const WARN_UNUSED_RETURN;

    /**
     * @brief Setting src == implicitDefault(outSlot, outIndex) removes the row for
     * (outSlot, outIndex), if any; any other value adds or replaces it. Always exactly
     * one setValue() call, hence one undo step.
     **/
    void setSource(int outSlot, int outIndex, const ShuffleSource& src);

    /**
     * @brief Removes the row for (outSlot, outIndex), if any.
     **/
    void clear(int outSlot, int outIndex);

    /**
     * @brief Restores the knob's default value (e.g. empty for a new Shuffle, or a node
     * kind's non-empty default such as ShuffleCopy's).
     **/
    void reset();

    std::string encodeRows(const std::vector<ShuffleMapRow>& rows);
    std::vector<ShuffleMapRow> decodeRows(const std::string& raw);

    static const std::string& typeNameStatic() WARN_UNUSED_RETURN;

private:
    virtual const std::string& typeName() const OVERRIDE FINAL
    {
        return typeNameStatic();
    }

    static const std::string _typeNameStr;

    mutable QMutex _cacheMutex;
    mutable bool _cacheValid;
    mutable std::string _cachedRaw;
    mutable std::vector<ShuffleMapRow> _cachedRows;
};

NATRON_NAMESPACE_EXIT

#endif // NATRON_ENGINE_KNOBSHUFFLEMAP_H
