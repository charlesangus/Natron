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

#include "Global/Macros.h"

#include <set>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#include <QJsonArray>
#include <QJsonObject>
#include <QJsonValue>

#include "Scene/ShaderManifestTestUtils.h"

#include "Engine/Nodes/Scene/Shaders/MaterialSettings.h"
#include "Engine/Nodes/Scene/Shaders/ShaderManifest.h"

NATRON_NAMESPACE_USING

namespace {

std::string
toStd(const QJsonValue& value)
{
    return value.toString().toStdString();
}

QJsonObject
findByName(const QJsonArray& entries,
           const std::string& name)
{
    for (const QJsonValue& entry : entries) {
        if (toStd(entry.toObject().value(QLatin1String("name"))) == name) {
            return entry.toObject();
        }
    }

    return QJsonObject();
}

std::string
typeName(MaterialSettingType type)
{
    switch (type) {
    case MaterialSettingType::Bool:
        return "Bool";
    case MaterialSettingType::Int:
        return "Int";
    case MaterialSettingType::Float:
        return "Float";
    case MaterialSettingType::String:
        return "String";
    case MaterialSettingType::Enum:
        return "Enum";
    }

    return std::string();
}

void
expectChoicesMatchEnum(const MaterialSetting& setting,
                       const QJsonArray& manifestEnum)
{
    ASSERT_EQ(setting.choices.size(), (std::size_t)manifestEnum.size()) << setting.key;
    for (int i = 0; i < manifestEnum.size(); ++i) {
        const QJsonObject entry = manifestEnum.at(i).toObject();
        EXPECT_EQ(setting.choices[i].name, toStd(entry.value(QLatin1String("name")))) << setting.key << " choice " << i;
        EXPECT_EQ(setting.choices[i].value, entry.value(QLatin1String("value")).toInt()) << setting.key << " choice " << i;
    }
}

// The words of a camelCase name, capitalised: a word starts at a capital after a lower case
// letter, or at the last capital of a run followed by a lower case letter, so acronyms stay whole.
std::string
readableScriptName(const std::string& scriptName)
{
    std::string ret;

    for (std::size_t i = 0; i < scriptName.size(); ++i) {
        const char c = scriptName[i];
        const bool upper = (c >= 'A') && (c <= 'Z');
        if (upper && (i > 0)) {
            const char previous = scriptName[i - 1];
            const bool previousLower = (previous >= 'a') && (previous <= 'z');
            const bool previousUpper = (previous >= 'A') && (previous <= 'Z');
            const bool nextLower = (i + 1 < scriptName.size()) && (scriptName[i + 1] >= 'a') && (scriptName[i + 1] <= 'z');
            if (previousLower || (previousUpper && nextLower)) {
                ret += ' ';
            }
        }
        ret += ((i == 0) && (c >= 'a') && (c <= 'z')) ? (char)(c - 'a' + 'A') : c;
    }

    return ret;
}

void
expectCommonFields(const MaterialSetting& setting,
                   const std::string& renderer)
{
    EXPECT_EQ(setting.renderer, renderer) << setting.key;
    EXPECT_EQ(setting.configKey, renderer + ":" + setting.key);
    EXPECT_FALSE(setting.scriptName.empty()) << setting.key;
    EXPECT_EQ(setting.label, readableScriptName(setting.scriptName)) << setting.key;
    EXPECT_FALSE(setting.hint.empty()) << setting.key;
    if (setting.type == MaterialSettingType::Enum) {
        EXPECT_TRUE(setting.defaultChoice >= 0 && setting.defaultChoice < (int)setting.choices.size()) << setting.key;
    }
}

std::vector<QJsonObject>
moonRayMaterialClasses()
{
    std::vector<QJsonObject> ret;

    for (const QJsonValue& node : shaderManifest(kShaderTargetMoonRay).value(QLatin1String("nodes")).toArray()) {
        if (toStd(node.toObject().value(QLatin1String("kind"))) == "material") {
            ret.push_back(node.toObject());
        }
    }

    return ret;
}

bool
hasAttribute(const QJsonObject& node,
             const std::string& name)
{
    return !findByName(node.value(QLatin1String("attributes")).toArray(), name).isEmpty();
}

} // namespace

TEST(MaterialSettingsTable, EveryCyclesSettingMatchesTheManifest)
{
    const QJsonArray manifest = shaderManifest(kShaderTargetCycles).value(QLatin1String("settings")).toArray();
    ASSERT_FALSE(manifest.isEmpty()) << "no settings in the embedded Cycles manifest";

    const std::vector<MaterialSetting>& table = MaterialSettings::cycles();
    EXPECT_EQ(table.size(), (std::size_t)manifest.size()) << "every Cycles material setting needs an entry";

    std::set<std::string> keys;
    for (const MaterialSetting& setting : table) {
        EXPECT_TRUE(keys.insert(setting.key).second) << "duplicate " << setting.key;
        expectCommonFields(setting, kShaderTargetCycles);
        const QJsonObject entry = findByName(manifest, setting.key);
        ASSERT_FALSE(entry.isEmpty()) << setting.key << " is not a setting of the Cycles manifest";

        const std::string type = toStd(entry.value(QLatin1String("type")));
        const QJsonValue def = entry.value(QLatin1String("default"));
        switch (setting.type) {
        case MaterialSettingType::Bool:
            EXPECT_EQ(type, "boolean") << setting.key;
            EXPECT_EQ(setting.defaultValue != 0., def.toBool()) << setting.key;
            break;
        case MaterialSettingType::Int:
            EXPECT_EQ(type, "int") << setting.key;
            EXPECT_EQ(setting.defaultValue, def.toDouble()) << setting.key;
            break;
        case MaterialSettingType::Float:
            EXPECT_EQ(type, "float") << setting.key;
            EXPECT_DOUBLE_EQ(setting.defaultValue, def.toDouble()) << setting.key;
            break;
        case MaterialSettingType::Enum:
            EXPECT_EQ(type, "enum") << setting.key;
            expectChoicesMatchEnum(setting, entry.value(QLatin1String("enum")).toArray());
            if ((setting.defaultChoice >= 0) && (setting.defaultChoice < (int)setting.choices.size())) {
                EXPECT_EQ(setting.choices[setting.defaultChoice].name, toStd(def)) << setting.key;
            }
            break;
        case MaterialSettingType::String:
            ADD_FAILURE() << setting.key << ": Cycles has no string material setting";
            break;
        }
    }
}

TEST(MaterialSettingsTable, EveryMoonRaySettingMatchesDwaBaseMaterial)
{
    const QJsonObject base = shaderManifestNode(kShaderTargetMoonRay, "DwaBaseMaterial");
    const QJsonArray attributes = base.value(QLatin1String("attributes")).toArray();
    ASSERT_FALSE(attributes.isEmpty()) << "no DwaBaseMaterial in the embedded MoonRay manifest";

    std::set<std::string> keys;
    for (const MaterialSetting& setting : MaterialSettings::moonray()) {
        EXPECT_TRUE(keys.insert(setting.key).second) << "duplicate " << setting.key;
        expectCommonFields(setting, kShaderTargetMoonRay);
        const QJsonObject entry = findByName(attributes, setting.key);
        ASSERT_FALSE(entry.isEmpty()) << setting.key << " is not an attribute of DwaBaseMaterial";

        const std::string type = toStd(entry.value(QLatin1String("type")));
        const QJsonValue def = entry.value(QLatin1String("default"));
        const bool hasEnum = entry.contains(QLatin1String("enum"));
        EXPECT_EQ(setting.type == MaterialSettingType::Enum, hasEnum) << setting.key << " is " << typeName(setting.type);
        switch (setting.type) {
        case MaterialSettingType::Bool:
            EXPECT_EQ(type, "Bool") << setting.key;
            EXPECT_EQ(setting.defaultValue != 0., def.toBool()) << setting.key;
            break;
        case MaterialSettingType::Int:
            EXPECT_EQ(type, "Int") << setting.key;
            EXPECT_EQ(setting.defaultValue, def.toDouble()) << setting.key;
            break;
        case MaterialSettingType::Float:
            EXPECT_EQ(type, "Float") << setting.key;
            EXPECT_DOUBLE_EQ(setting.defaultValue, def.toDouble()) << setting.key;
            break;
        case MaterialSettingType::String:
            EXPECT_EQ(type, "String") << setting.key;
            EXPECT_EQ(setting.defaultText, toStd(def)) << setting.key;
            break;
        case MaterialSettingType::Enum:
            EXPECT_EQ(type, "Int") << setting.key;
            expectChoicesMatchEnum(setting, entry.value(QLatin1String("enum")).toArray());
            if ((setting.defaultChoice >= 0) && (setting.defaultChoice < (int)setting.choices.size())) {
                EXPECT_EQ(setting.choices[setting.defaultChoice].value, def.toInt()) << setting.key;
            }
            break;
        }
    }
    EXPECT_EQ(keys.size(), (std::size_t)9);
}

TEST(MaterialSettingsTable, TheBaseMoonRaySettingsAreOnEveryMaterialClass)
{
    const std::vector<QJsonObject> classes = moonRayMaterialClasses();
    ASSERT_FALSE(classes.empty()) << "no material classes in the embedded MoonRay manifest";

    const char* const base[] = { "priority", "label", "record_reflected_cryptomatte", "record_refracted_cryptomatte" };
    for (const char* key : base) {
        for (const QJsonObject& node : classes) {
            EXPECT_TRUE(hasAttribute(node, key)) << toStd(node.value(QLatin1String("id"))) << " has no " << key;
        }
    }
}

// The flag decides whether the material filter must check a class for the attribute before
// setting it, so it must match the manifest both ways.
TEST(MaterialSettingsTable, DwaBaseOnlyMatchesTheMaterialClasses)
{
    const std::vector<QJsonObject> classes = moonRayMaterialClasses();
    ASSERT_FALSE(classes.empty()) << "no material classes in the embedded MoonRay manifest";

    for (const MaterialSetting& setting : MaterialSettings::moonray()) {
        std::size_t holders = 0;
        for (const QJsonObject& node : classes) {
            if (hasAttribute(node, setting.key)) {
                ++holders;
            }
        }
        if (setting.dwaBaseOnly) {
            EXPECT_LT(holders, classes.size()) << setting.key << " is on every material class";
        } else {
            EXPECT_EQ(holders, classes.size()) << setting.key << " is missing from some material class";
        }
    }
}
