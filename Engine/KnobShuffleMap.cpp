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

#include "KnobShuffleMap.h"

#include <cctype>
#include <cstdlib>
#include <list>
#include <sstream>

#include <QtCore/QMutexLocker>

#include "Engine/ImageLayerDesc.h"
#include "Engine/KnobLayerSelect.h"

NATRON_NAMESPACE_ENTER

const std::string KnobShuffleMap::_typeNameStr("ShuffleMap");

const std::string&
KnobShuffleMap::typeNameStatic()
{
    return _typeNameStr;
}

KnobShuffleMap::KnobShuffleMap(KnobHolder* holder,
                               const std::string& description,
                               int dimension,
                               bool declaredByPlugin)
    : KnobTable(holder, description, dimension, declaredByPlugin)
    , _cacheMutex()
    , _cacheValid(false)
    , _cachedRaw()
    , _cachedRows()
{
}

KnobShuffleMap::~KnobShuffleMap()
{
}

std::string
KnobShuffleMap::getColumnLabel(int col) const
{
    switch (col) {
    case 0:
        return tr("Out").toStdString();
    case 1:
        return tr("Src").toStdString();
    default:
        return std::string();
    }
}

std::string
KnobShuffleMap::getColumnTag(int col) const
{
    switch (col) {
    case 0:
        return "Out";
    case 1:
        return "Src";
    default:
        return std::string();
    }
}

/**
 * @brief A non-negative, all-digit integer. Empty or non-digit input fails, so a cell
 * like "out1.3x" or "out1." is rejected rather than silently truncated.
 **/
static bool
parseUInt(const std::string& text,
          int* value)
{
    if (text.empty()) {
        return false;
    }
    for (std::size_t i = 0; i < text.size(); ++i) {
        if (!std::isdigit((unsigned char)text[i])) {
            return false;
        }
    }
    *value = std::atoi(text.c_str());

    return true;
}

static bool
parseOut(const std::string& text,
         int* outSlot,
         int* outIndex)
{
    if (text.compare(0, 3, "out") != 0) {
        return false;
    }
    const std::string::size_type dot = text.find('.', 3);
    if (dot == std::string::npos) {
        return false;
    }

    int slot = 0;
    int index = 0;
    if (!parseUInt(text.substr(3, dot - 3), &slot) || (slot != 1 && slot != 2)) {
        return false;
    }
    if (!parseUInt(text.substr(dot + 1), &index)) {
        return false;
    }
    *outSlot = slot;
    *outIndex = index;

    return true;
}

static bool
parseSrc(const std::string& text,
         ShuffleSource* src)
{
    if (text == "0") {
        *src = ShuffleSource::makeZero();

        return true;
    }
    if (text == "1") {
        *src = ShuffleSource::makeOne();

        return true;
    }
    if (text.compare(0, 2, "in") != 0) {
        return false;
    }
    const std::string::size_type dot = text.find('.', 2);
    if (dot == std::string::npos) {
        return false;
    }

    int slot = 0;
    int index = 0;
    if (!parseUInt(text.substr(2, dot - 2), &slot) || (slot != 1 && slot != 2)) {
        return false;
    }
    if (!parseUInt(text.substr(dot + 1), &index)) {
        return false;
    }
    *src = ShuffleSource::makeInput(slot, index);

    return true;
}

static std::string
encodeOut(int outSlot,
          int outIndex)
{
    std::ostringstream oss;

    oss << "out" << outSlot << '.' << outIndex;

    return oss.str();
}

static std::string
encodeSrc(const ShuffleSource& src)
{
    switch (src.kind) {
    case ShuffleSource::eZero:
        return "0";
    case ShuffleSource::eOne:
        return "1";
    case ShuffleSource::eInput: {
        std::ostringstream oss;
        oss << "in" << src.slot << '.' << src.index;

        return oss.str();
    }
    }

    return std::string();
}

std::string
KnobShuffleMap::encodeRows(const std::vector<ShuffleMapRow>& rows)
{
    std::list<std::vector<std::string>> table;

    for (std::size_t i = 0; i < rows.size(); ++i) {
        std::vector<std::string> cells(2);
        cells[0] = encodeOut(rows[i].outSlot, rows[i].outIndex);
        cells[1] = encodeSrc(rows[i].src);
        table.push_back(cells);
    }

    return encodeToKnobTableFormat(table);
}

std::vector<ShuffleMapRow>
KnobShuffleMap::decodeRows(const std::string& raw)
{
    std::list<std::vector<std::string>> table;

    decodeFromKnobTableFormat(raw, &table);

    std::vector<ShuffleMapRow> rows;
    for (std::list<std::vector<std::string>>::const_iterator it = table.begin(); it != table.end(); ++it) {
        ShuffleMapRow row;
        if (!parseOut((*it)[0], &row.outSlot, &row.outIndex)) {
            continue;
        }
        if (!parseSrc((*it)[1], &row.src)) {
            continue;
        }
        rows.push_back(row);
    }

    return rows;
}

std::vector<ShuffleMapRow>
KnobShuffleMap::getRows() const
{
    // Knob<T>::getValue is not const although reading is guarded by the value mutex.
    KnobShuffleMap* self = const_cast<KnobShuffleMap*>(this);
    const std::string raw = self->getValue();
    QMutexLocker locker(&_cacheMutex);

    // Keyed on the raw string rather than on a value-changed hook: Knob::clone(), the
    // project-load path, never calls onInternalValueChanged.
    if (!_cacheValid || _cachedRaw != raw) {
        _cachedRows = self->decodeRows(raw);
        _cachedRaw = raw;
        _cacheValid = true;
    }

    return _cachedRows;
}

ShuffleSource
KnobShuffleMap::defaultSource(int outSlot,
                              int outIndex)
{
    return ShuffleSource::makeInput(outSlot, outIndex);
}

ShuffleSource
KnobShuffleMap::getSource(int outSlot,
                          int outIndex) const
{
    std::vector<ShuffleMapRow> rows = getRows();

    for (std::size_t i = 0; i < rows.size(); ++i) {
        if (rows[i].outSlot == outSlot && rows[i].outIndex == outIndex) {
            return rows[i].src;
        }
    }

    return defaultSource(outSlot, outIndex);
}

bool
KnobShuffleMap::hasExplicitSource(int outSlot,
                                  int outIndex) const
{
    std::vector<ShuffleMapRow> rows = getRows();

    for (std::size_t i = 0; i < rows.size(); ++i) {
        if (rows[i].outSlot == outSlot && rows[i].outIndex == outIndex) {
            return true;
        }
    }

    return false;
}

ShuffleSource
KnobShuffleMap::implicitDefault(int outSlot,
                                int outIndex) const
{
    const ShuffleMapHolder* shuffle = dynamic_cast<const ShuffleMapHolder*>(getHolder());
    ShuffleSource src;

    if (shuffle && ShuffleMapHolder::colorViewSource(shuffle->getOutputLayer(outSlot), shuffle->getSlotLayer(outSlot), outSlot, outIndex, &src)) {
        return src;
    }

    return defaultSource(outSlot, outIndex);
}

void
KnobShuffleMap::setSource(int outSlot,
                          int outIndex,
                          const ShuffleSource& src)
{
    std::vector<ShuffleMapRow> rows = getRows();
    const bool isDefault = (src == implicitDefault(outSlot, outIndex));
    bool found = false;

    for (std::size_t i = 0; i < rows.size(); ++i) {
        if (rows[i].outSlot != outSlot || rows[i].outIndex != outIndex) {
            continue;
        }
        if (isDefault) {
            rows.erase(rows.begin() + i);
        } else {
            rows[i].src = src;
        }
        found = true;
        break;
    }
    if (!found && !isDefault) {
        ShuffleMapRow row;
        row.outSlot = outSlot;
        row.outIndex = outIndex;
        row.src = src;
        rows.push_back(row);
    }

    setValue(encodeRows(rows), ViewSpec::all(), 0, eValueChangedReasonNatronInternalEdited, 0);
}

void
KnobShuffleMap::clear(int outSlot,
                      int outIndex)
{
    std::vector<ShuffleMapRow> rows = getRows();

    for (std::size_t i = 0; i < rows.size(); ++i) {
        if (rows[i].outSlot == outSlot && rows[i].outIndex == outIndex) {
            rows.erase(rows.begin() + i);
            break;
        }
    }

    setValue(encodeRows(rows), ViewSpec::all(), 0, eValueChangedReasonNatronInternalEdited, 0);
}

void
KnobShuffleMap::reset()
{
    resetToDefaultValue(0);
}

std::string
ShuffleMapHolder::getSlotLayer(int slot) const
{
    KnobLayerSelectPtr knob = (slot == 1) ? _in1.lock() : _in2.lock();

    return knob ? knob->getLayer() : std::string();
}

std::string
ShuffleMapHolder::getOutputLayer(int slot) const
{
    KnobLayerSelectPtr out1 = _out1.lock();
    const std::string out1Layer = out1 ? out1->getLayer() : std::string();

    if (slot == 1) {
        return out1Layer;
    }

    KnobLayerSelectPtr out2 = _out2.lock();
    const std::string out2Layer = out2 ? out2->getLayer() : std::string();
    if (out2Layer.empty() || out2Layer == out1Layer) {
        return std::string();
    }
    // Both views write the same colour channels, so a shared bit would have two sources.
    if (ImageLayerDesc::isColorViewID(out1Layer) && ImageLayerDesc::isColorViewID(out2Layer) && (ImageLayerDesc::colorViewMask(out1Layer) & ImageLayerDesc::colorViewMask(out2Layer)).any()) {
        return std::string();
    }

    return out2Layer;
}

bool
ShuffleMapHolder::colorViewSource(const std::string& outLayer,
                                  const std::string& slotLayer,
                                  int outSlot,
                                  int outIndex,
                                  ShuffleSource* src)
{
    if (!ImageLayerDesc::isColorViewID(outLayer) || !ImageLayerDesc::isColorViewID(slotLayer)) {
        return false;
    }
    // Colour views alias one set of colour channels by bit, so wiring by bit is what lets alpha
    // read rgba's A and xy's X read rgba's R.
    const int bit = ImageLayerDesc::colorViewChannelBit(outLayer, outIndex);
    const int slotIndex = (bit < 0) ? -1 : ImageLayerDesc::colorViewChannelIndex(slotLayer, bit);
    *src = (slotIndex < 0) ? ShuffleSource::makeZero() : ShuffleSource::makeInput(outSlot, slotIndex);

    return true;
}

ShuffleSource
ShuffleMapHolder::getEffectiveSource(int outSlot,
                                     int outIndex,
                                     double /*time*/,
                                     ViewIdx /*view*/) const
{
    std::shared_ptr<KnobShuffleMap> mapping = _mapping.lock();

    if (mapping && mapping->hasExplicitSource(outSlot, outIndex)) {
        return mapping->getSource(outSlot, outIndex);
    }

    const std::string slotLayer = getSlotLayer(outSlot);
    if (slotLayer.empty()) {
        return ShuffleSource::makeZero();
    }

    ShuffleSource src;
    if (colorViewSource(getOutputLayer(outSlot), slotLayer, outSlot, outIndex, &src)) {
        return src;
    }

    return ShuffleSource::makeInput(outSlot, outIndex);
}

void
ShuffleMapHolder::configureLayerSelect(const KnobLayerSelectPtr& knob,
                                       const std::string& name,
                                       bool allowNone,
                                       bool defaultNone)
{
    knob->setName(name);
    knob->setWithChannelButtons(false);
    knob->setAllowNone(allowNone);
    knob->setAnimationEnabled(false);
    knob->setIsMetadataSlave(true);
    knob->setSecretByDefault(true);
    if (defaultNone) {
        knob->setDefaultValue(knob->encode(std::string(), std::vector<std::string>()));
    }
}

bool
ShuffleMapHolder::isSlotOrOutputKnob(const KnobI* k) const
{
    const KnobLayerSelectPtr knobs[4] = { _in1.lock(), _in2.lock(), _out1.lock(), _out2.lock() };

    for (int i = 0; i < 4; ++i) {
        if (knobs[i] && (k == knobs[i].get())) {
            return true;
        }
    }

    return false;
}

bool
ShuffleMapHolder::isMappingKnob(const KnobI* k) const
{
    std::shared_ptr<KnobShuffleMap> mapping = _mapping.lock();

    return mapping && (k == mapping.get());
}

std::string
ShuffleMapHolder::buildShuffleSubLabel(double time,
                                       ViewIdx view) const
{
    // Escaped rather than a literal glyph so the meaning survives regardless of this file's editor encoding.
    static const char* const kArrow = " \xE2\x86\x92 ";

    std::string result;
    for (int outSlot = 1; outSlot <= 2; ++outSlot) {
        const std::string outLayer = getOutputLayer(outSlot);
        if (outLayer.empty()) {
            continue;
        }

        // Only the slots some produced channel reads are named, so a slot the mapping never
        // reads, or overrides with 0 or 1 throughout, is left out.
        bool usesSlot1 = false;
        bool usesSlot2 = false;
        const int nChannels = outputChannelCount(outLayer, time, view);
        for (int c = 0, n = (nChannels < 0) ? 4 : nChannels; c < n; ++c) {
            const ShuffleSource src = getEffectiveSource(outSlot, c, time, view);
            if (src.kind != ShuffleSource::eInput) {
                continue;
            }
            if (src.slot == 1) {
                usesSlot1 = true;
            } else if (src.slot == 2) {
                usesSlot2 = true;
            }
        }

        std::vector<std::string> feedingLabels;
        if (usesSlot1) {
            feedingLabels.push_back(getSlotLayer(1));
        }
        if (usesSlot2) {
            const std::string label2 = getSlotLayer(2);
            if (feedingLabels.empty() || feedingLabels.front() != label2) {
                feedingLabels.push_back(label2);
            }
        }

        const bool isIdentity = (feedingLabels.size() == 1) && (feedingLabels.front() == outLayer);
        if (feedingLabels.empty() || isIdentity) {
            continue;
        }

        std::string block;
        for (std::size_t i = 0; i < feedingLabels.size(); ++i) {
            if (i > 0) {
                block += ", ";
            }
            block += feedingLabels[i];
        }
        block += kArrow;
        block += outLayer;

        // A plain "\n" (not "<br>") is correct here: Node::replaceCustomDataInlabel wraps
        // this whole string in one pair of parentheses and NodeGui::refreshNodeText later
        // turns embedded "\n" into "<br />" before handing the result to the HTML label item.
        if (!result.empty()) {
            result += "\n";
        }
        result += block;
    }

    return result;
} // ShuffleMapHolder::buildShuffleSubLabel

NATRON_NAMESPACE_EXIT
