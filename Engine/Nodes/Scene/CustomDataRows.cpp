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

#include "CustomDataRows.h"

#include <algorithm>
#include <cstdint>
#include <list>

#include <QCoreApplication>
#include <QString>

#include "Engine/KnobLayerCustomData.h"
#include "Engine/Nodes/Scene/SceneOps.h"

NATRON_NAMESPACE_ENTER

namespace CustomDataRows {
namespace {
    std::string
    rowError(const std::string& tableLabel,
             std::size_t row,
             const QString& what)
    {
        return QCoreApplication::translate("CustomDataRows", "%1 row %2: %3")
            .arg(QString::fromStdString(tableLabel))
            .arg((qulonglong)row)
            .arg(what)
            .toStdString();
    }

    // Whether ${name} in an expression parses as a reference to a variable: [A-Za-z_][A-Za-z0-9_]*.
    bool
    isExpressionVariableName(const std::string& name)
    {
        const auto startsName = [](char c) {
            return ((c >= 'A') && (c <= 'Z')) || ((c >= 'a') && (c <= 'z')) || (c == '_');
        };

        return !name.empty() && startsName(name[0]) && std::all_of(name.begin(), name.end(), [&startsName](char c) {
            return startsName(c) || ((c >= '0') && (c <= '9'));
        });
    }

    std::vector<std::string>
    splitName(const std::string& name)
    {
        std::vector<std::string> keys;
        std::size_t start = 0;

        for (;;) {
            const std::size_t colon = name.find(':', start);
            keys.push_back(name.substr(start, colon == std::string::npos ? std::string::npos : colon - start));
            if (colon == std::string::npos) {
                break;
            }
            start = colon + 1;
        }

        return keys;
    }

    // False when a key on the way holds a value, or the last key is already set.
    bool
    insertAt(PXR_NS::VtDictionary* dictionary,
             const std::vector<std::string>& keys,
             std::size_t index,
             const PXR_NS::VtValue& value)
    {
        const std::string& key = keys[index];
        PXR_NS::VtDictionary::iterator found = dictionary->find(key);

        if (index + 1 == keys.size()) {
            if (found != dictionary->end()) {
                return false;
            }
            (*dictionary)[key] = value;

            return true;
        }
        PXR_NS::VtDictionary child;
        if (found != dictionary->end()) {
            if (!found->second.IsHolding<PXR_NS::VtDictionary>()) {
                return false;
            }
            child = found->second.UncheckedGet<PXR_NS::VtDictionary>();
        }
        if (!insertAt(&child, keys, index + 1, value)) {
            return false;
        }
        (*dictionary)[key] = PXR_NS::VtValue(child);

        return true;
    }
} // anonymous namespace

bool
parseRows(const KnobLayerCustomDataPtr& table,
          const std::string& tableLabel,
          std::vector<SceneLayerCustomDatum>* data,
          std::string* error)
{
    data->clear();
    if (!table) {
        return true;
    }
    std::list<std::vector<std::string>> rows;
    table->getTable(&rows);
    std::size_t rowNumber = 0;
    for (const std::vector<std::string>& row : rows) {
        ++rowNumber;
        SceneLayerCustomDatum datum;
        std::string why;
        if (!SceneOps::parseCustomDatum(row.size() > 0 ? row[0] : std::string(), row.size() > 1 ? row[1] : std::string(),
                                        row.size() > 2 ? row[2] : std::string(), &datum, &why)) {
            *error = rowError(tableLabel, rowNumber, QString::fromStdString(why));

            return false;
        }
        for (const SceneLayerCustomDatum& before : *data) {
            if (before.name == datum.name) {
                *error = rowError(tableLabel, rowNumber,
                                  QCoreApplication::translate("CustomDataRows", "another row is already named %1.").arg(QString::fromStdString(datum.name)));

                return false;
            }
        }
        data->push_back(datum);
    }

    return true;
}

bool
toDictionary(const std::vector<SceneLayerCustomDatum>& data,
             const std::string& tableLabel,
             PXR_NS::VtDictionary* dictionary,
             std::string* error)
{
    dictionary->clear();
    for (std::size_t i = 0; i < data.size(); ++i) {
        if (!insertAt(dictionary, splitName(data[i].name), 0, data[i].value)) {
            *error = rowError(tableLabel, i + 1,
                              QCoreApplication::translate("CustomDataRows", "%1 and the name of another row nest one under the other, "
                                                                            "but a key holds either a value or a dictionary.")
                                  .arg(QString::fromStdString(data[i].name)));

            return false;
        }
    }

    return true;
}

bool
toExpressionVariables(const std::string& tableLabel,
                      std::vector<SceneLayerCustomDatum>* data,
                      std::string* error)
{
    for (std::size_t i = 0; i < data->size(); ++i) {
        SceneLayerCustomDatum& datum = (*data)[i];
        if (!isExpressionVariableName(datum.name)) {
            *error = rowError(tableLabel, i + 1,
                              QCoreApplication::translate("CustomDataRows", "an expression cannot refer to the name %1: use letters, digits and "
                                                                            "underscores, not starting with a digit.")
                                  .arg(QString::fromStdString(datum.name)));

            return false;
        }
        if (datum.value.IsHolding<int>()) {
            datum.value = PXR_NS::VtValue(static_cast<std::int64_t>(datum.value.UncheckedGet<int>()));
        } else if (datum.value.IsHolding<PXR_NS::TfToken>()) {
            datum.value = PXR_NS::VtValue(datum.value.UncheckedGet<PXR_NS::TfToken>().GetString());
        } else if (datum.value.IsHolding<PXR_NS::VtTokenArray>()) {
            PXR_NS::VtStringArray strings;
            for (const PXR_NS::TfToken& token : datum.value.UncheckedGet<PXR_NS::VtTokenArray>()) {
                strings.push_back(token.GetString());
            }
            datum.value = PXR_NS::VtValue(strings);
        } else if (!datum.value.IsHolding<std::string>() && !datum.value.IsHolding<PXR_NS::VtStringArray>() && !datum.value.IsHolding<bool>()) {
            *error = rowError(tableLabel, i + 1,
                              QCoreApplication::translate("CustomDataRows", "%1 has the type %2, which an expression cannot read: use String, "
                                                                            "String Array, Token, Token Array, Integer or Boolean.")
                                  .arg(QString::fromStdString(datum.name))
                                  .arg(QString::fromStdString(datum.type)));

            return false;
        }
    }

    return true;
}
} // namespace CustomDataRows

NATRON_NAMESPACE_EXIT
