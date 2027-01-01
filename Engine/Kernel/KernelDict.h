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

#ifndef Engine_Kernel_KernelDict_h
#define Engine_Kernel_KernelDict_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "Global/GlobalDefines.h"

NATRON_NAMESPACE_ENTER

class KernelDict;
typedef std::shared_ptr<const KernelDict> KernelDictPtr;

/**
 * @brief One value of a kernel dict. The alternatives cover every value a context's dicts hold,
 * including the ones the language cannot read, so a dict a kernel edits keeps its other keys
 * intact. A null nested dict is the empty dict.
 **/
using KernelDictValue = std::variant<std::int64_t,
                                     double,
                                     std::string,
                                     std::vector<std::int64_t>,
                                     std::vector<double>,
                                     std::vector<std::string>,
                                     KernelDictPtr,
                                     std::vector<KernelDictPtr>>;

/**
 * @brief An immutable map from string keys to values, sorted by key. Lanes share dicts by
 * KernelDictPtr and a null pointer is the empty dict; editing returns a new dict.
 **/
class KernelDict {
public:
    using Entry = std::pair<std::string, KernelDictValue>;

    /** @brief Sorts @p entries by key; a repeated key keeps its last value. */
    explicit KernelDict(std::vector<Entry> entries);

    const std::vector<Entry>& entries() const noexcept { return _entries; }

    /** @brief nullptr when absent. */
    const KernelDictValue* find(std::string_view key) const;

    /** @brief A copy of @p dict, which may be null, with @p key set to @p value. */
    static KernelDictPtr with(const KernelDictPtr& dict, std::string key, KernelDictValue value);

    static std::size_t size(const KernelDictPtr& dict) { return dict ? dict->_entries.size() : 0; }
    static const KernelDictValue* find(const KernelDictPtr& dict, std::string_view key)
    {
        return dict ? dict->find(key) : nullptr;
    }

private:
    std::vector<Entry> _entries;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Kernel_KernelDict_h
