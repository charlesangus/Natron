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
#include "MoonRayMaterialSettings.h"

#include <map>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include <QtCore/QDebug>
#include <QtCore/QFile>
#include <QtCore/QJsonArray>
#include <QtCore/QJsonDocument>
#include <QtCore/QJsonObject>
#include <QtCore/QJsonValue>
#include <QtCore/QString>

#ifdef emit
#define NATRON_MOONRAYMATERIALSETTINGS_RESTORE_EMIT
#undef emit
#endif
#include <pxr/base/tf/token.h>
#include <pxr/base/vt/value.h>
#include <pxr/imaging/hd/materialFilteringSceneIndexBase.h>
#include <pxr/imaging/hd/materialNetworkInterface.h>
#include <pxr/imaging/hd/sceneIndexPluginRegistry.h>
#include <pxr/imaging/hd/tokens.h>
#ifdef NATRON_MOONRAYMATERIALSETTINGS_RESTORE_EMIT
#undef NATRON_MOONRAYMATERIALSETTINGS_RESTORE_EMIT
#define emit
#endif

#include "Engine/Nodes/Scene/Mtlx/MtlxMoonRayBackend.h"

PXR_NAMESPACE_USING_DIRECTIVE

NATRON_NAMESPACE_ENTER

namespace MoonRayMaterialSettings {
namespace {
    const char kConfigPrefix[] = "moonray:";
    const char kHoldoutKey[] = "holdout";
    const char kRaySwitchClass[] = "RaySwitchMaterial";

    // Above the MaterialX translation and the live texture filter, which register in the lowest.
    const int kInsertionPhase = 1;

    struct ShaderClass {
        std::set<std::string> attributes;
        std::vector<TfToken> materialInputs;
    };

    using ShaderClasses = std::map<std::string, ShaderClass>;

    QString
    stringOf(const QJsonObject& object,
             const char* key)
    {
        return object.value(QString::fromUtf8(key)).toString();
    }

    // rdl2's material interfaces are Material and the DwaBase family, whose names all start so; any
    // interface a material class outputs is one too.
    bool
    isMaterialInterface(const QString& interface,
                        const std::set<QString>& materialOutputs)
    {
        return (interface == QString::fromUtf8("Material")) || interface.startsWith(QString::fromUtf8("DwaBase")) || (materialOutputs.count(interface) != 0);
    }

    ShaderClasses
    readShaderClasses()
    {
        ShaderClasses classes;
        QFile file(QString::fromUtf8(":/Shaders/moonray.json"));
        if (!file.open(QIODevice::ReadOnly)) {
            qWarning() << "MoonRay material settings: the shader manifest is missing from the build, so layer materials keep the settings themselves.";
            return classes;
        }
        QJsonParseError error;
        const QJsonDocument document = QJsonDocument::fromJson(file.readAll(), &error);
        if (!document.isObject()) {
            qWarning() << "MoonRay material settings: the shader manifest cannot be read:" << error.errorString();
            return classes;
        }
        const QJsonArray nodes = document.object().value(QString::fromUtf8("nodes")).toArray();
        std::set<QString> materialOutputs;
        for (const QJsonValue& node : nodes) {
            const QJsonObject object = node.toObject();
            if (stringOf(object, "kind") != QString::fromUtf8("material")) {
                continue;
            }
            for (const QJsonValue& output : object.value(QString::fromUtf8("outputs")).toArray()) {
                const QString interface = stringOf(output.toObject(), "interface");
                if (!interface.isEmpty()) {
                    materialOutputs.insert(interface);
                }
            }
        }
        for (const QJsonValue& node : nodes) {
            const QJsonObject object = node.toObject();
            ShaderClass& shaderClass = classes[stringOf(object, "id").toStdString()];
            for (const QJsonValue& attribute : object.value(QString::fromUtf8("attributes")).toArray()) {
                const QJsonObject attributeObject = attribute.toObject();
                const std::string name = stringOf(attributeObject, "name").toStdString();
                shaderClass.attributes.insert(name);
                if (stringOf(attributeObject, "type").startsWith(QString::fromUtf8("SceneObject")) && isMaterialInterface(stringOf(attributeObject, "interface"), materialOutputs)) {
                    shaderClass.materialInputs.emplace_back(name);
                }
            }
        }
        return classes;
    }

    const ShaderClasses&
    shaderClasses()
    {
        static const ShaderClasses classes = readShaderClasses();
        return classes;
    }

    void
    place(HdMaterialNetworkInterface* network,
          const TfToken& node,
          const TfToken& attribute,
          const VtValue& value,
          std::set<TfToken>* visited)
    {
        if (!visited->insert(node).second) {
            return;
        }
        const ShaderClasses& classes = shaderClasses();
        const ShaderClasses::const_iterator shaderClass = classes.find(network->GetNodeType(node).GetString());
        // A class with the attribute keeps it rather than handing it down: MoonRay reads priority,
        // label and the cryptomatte flags, which every material class has, from the material bound
        // to the hit, not from the materials a layer blends.
        if ((shaderClass == classes.end()) || shaderClass->second.materialInputs.empty() || (shaderClass->second.attributes.count(attribute.GetString()) != 0)) {
            network->SetNodeParameterValue(node, attribute, value);
            return;
        }
        for (const TfToken& input : shaderClass->second.materialInputs) {
            for (const HdMaterialNetworkInterface::InputConnection& connection : network->GetNodeInputConnection(node, input)) {
                place(network, connection.upstreamNodeName, attribute, value, visited);
            }
        }
    }

    bool
    isTrue(const VtValue& value)
    {
        if (value.IsHolding<bool>()) {
            return value.UncheckedGet<bool>();
        }
        if (value.IsHolding<int>()) {
            return value.UncheckedGet<int>() != 0;
        }

        return false;
    }

    /**
     * Wraps the surface in a RaySwitchMaterial that cuts camera rays out and sends every other ray
     * to the original surface, which MoonRay renders as a holdout: transparent to the camera while
     * it still shadows, reflects and bounces light. Returns the new surface node.
     **/
    TfToken
    wrapInHoldout(HdMaterialNetworkInterface* network,
                  const HdMaterialNetworkInterface::InputConnection& surface)
    {
        if (network->GetNodeType(surface.upstreamNodeName) == TfToken(kRaySwitchClass)) {
            network->SetNodeParameterValue(surface.upstreamNodeName, TfToken("cutout_camera_rays"), VtValue(true));

            return surface.upstreamNodeName;
        }
        // hdMoonray names its scene objects after the node names, which must be paths for that.
        const std::vector<TfToken> names = network->GetNodeNames();
        const std::set<TfToken> taken(names.begin(), names.end());
        const SdfPath materialPath = network->GetMaterialPrimPath();
        TfToken name = materialPath.AppendChild(TfToken("holdoutRaySwitch")).GetAsToken();
        for (int i = 1; taken.count(name) != 0; ++i) {
            name = materialPath.AppendChild(TfToken("holdoutRaySwitch" + std::to_string(i))).GetAsToken();
        }
        network->SetNodeType(name, TfToken(kRaySwitchClass));
        network->SetNodeParameterValue(name, TfToken("cutout_camera_rays"), VtValue(true));
        network->SetNodeInputConnection(name, TfToken("default_material"), { surface });
        network->SetTerminalConnection(HdMaterialTerminalTokens->surface, { name, TfToken("out") });

        return name;
    }

    void
    applySettings(HdMaterialNetworkInterface* network)
    {
        std::vector<std::pair<TfToken, VtValue>> settings;
        bool holdout = false;
        const std::size_t prefixLength = sizeof(kConfigPrefix) - 1;
        for (const TfToken& key : network->GetMaterialConfigKeys()) {
            const std::string& name = key.GetString();
            if ((name.size() <= prefixLength) || (name.compare(0, prefixLength, kConfigPrefix) != 0)) {
                continue;
            }
            const VtValue value = network->GetMaterialConfigValue(key);
            if (name.compare(prefixLength, std::string::npos, kHoldoutKey) == 0) {
                holdout = isTrue(value);
            } else if (!value.IsEmpty()) {
                settings.emplace_back(TfToken(name.substr(prefixLength)), value);
            }
        }
        if (settings.empty() && !holdout) {
            return;
        }
        const HdMaterialNetworkInterface::InputConnectionResult surface = network->GetTerminalConnection(HdMaterialTerminalTokens->surface);
        if (!surface.first || surface.second.upstreamNodeName.IsEmpty()) {
            qWarning() << "MoonRay material settings: the material" << QString::fromStdString(network->GetMaterialPrimPath().GetString())
                       << "has no surface shader, so its MoonRay settings and holdout are ignored.";

            return;
        }
        const TfToken surfaceNode = holdout ? wrapInHoldout(network, surface.second) : surface.second.upstreamNodeName;
        for (const std::pair<TfToken, VtValue>& setting : settings) {
            std::set<TfToken> visited;
            place(network, surfaceNode, setting.first, setting.second, &visited);
        }
    }

    class SettingsSceneIndex;
    typedef TfRefPtr<SettingsSceneIndex> SettingsSceneIndexRefPtr;

    class SettingsSceneIndex
        : public HdMaterialFilteringSceneIndexBase {
    public:
        static SettingsSceneIndexRefPtr New(const HdSceneIndexBaseRefPtr& input)
        {
            return TfCreateRefPtr(new SettingsSceneIndex(input));
        }

    protected:
        FilteringFnc _GetFilteringFunction() const override
        {
            return &applySettings;
        }

    private:
        explicit SettingsSceneIndex(const HdSceneIndexBaseRefPtr& input)
            : HdMaterialFilteringSceneIndexBase(input)
        {
            SetDisplayName("Natron: MoonRay material settings");
        }
    };
} // anonymous namespace

void
registerForMoonRay()
{
    static std::once_flag once;
    std::call_once(once, []() {
        HdSceneIndexPluginRegistry::GetInstance().RegisterSceneIndexForRenderer(
            kMtlxMoonRayRenderer,
            [](const std::string& /*renderInstanceId*/, const HdSceneIndexBaseRefPtr& input, const HdContainerDataSourceHandle& /*args*/) -> HdSceneIndexBaseRefPtr {
                return New(input);
            },
            HdContainerDataSourceHandle(),
            kInsertionPhase,
            HdSceneIndexPluginRegistry::InsertionOrderAtStart);
    });
}

HdSceneIndexBaseRefPtr
New(const HdSceneIndexBaseRefPtr& input)
{
    return SettingsSceneIndex::New(input);
}
} // namespace MoonRayMaterialSettings

NATRON_NAMESPACE_EXIT
