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

#include "USDShaderTweak.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <set>
#include <sstream>
#include <string>
#include <vector>

#include <QCoreApplication>
#include <QString>
#include <QStringList>

#include <pxr/base/gf/vec2i.h>
#include <pxr/base/gf/vec3i.h>
#include <pxr/base/gf/vec4i.h>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/ChoiceOption.h"
#include "Engine/ContentHasher.h"
#include "Engine/KnobFile.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/LiveTextureStore.h"
#include "Engine/Nodes/Scene/SceneNodeAuthoring.h"
#include "Engine/Nodes/Scene/SceneQueryPool.h"
#include "Engine/Nodes/Scene/SchemaKnobMapper.h"
#include "Engine/Nodes/Scene/Shaders/ShaderAuthoring.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/Project.h"
#include "Engine/ScenePayload.h"
#include "Engine/UndoCommand.h"
#include "Serialization/KnobSerialization.h"
#include "Serialization/NodeSerialization.h"

NATRON_NAMESPACE_ENTER

namespace {
const char* const kDefaultTweakType = "float";

const char* const kSwapTweakType = "asset";

const char* const kLiveTextureLayer = "rgba";

const std::string kInputsPrefix("inputs:");

// Stands for the filter keeping only materials, so the pattern cache can tell its matches apart.
const U64 kMaterialFilterKey = 0x5348545745414bULL;

// Past this many, the warnings are summed up in one line.
const int kMaxWarnings = 12;

USDShaderTweak::PickHandler&
pickHandler()
{
    static USDShaderTweak::PickHandler handler;

    return handler;
}

std::string
rowLabel(int id,
         const char* suffix)
{
    return QString::fromUtf8("Tweak %1 %2").arg(id).arg(QString::fromUtf8(suffix)).toStdString();
}

std::string
stripInputsPrefix(const std::string& name)
{
    const std::string trimmed = QString::fromStdString(name).trimmed().toStdString();
    if (trimmed.compare(0, kInputsPrefix.size(), kInputsPrefix) == 0) {
        return trimmed.substr(kInputsPrefix.size());
    }

    return trimmed;
}

template <typename T>
T
combineScalar(const T& a,
              const T& b,
              USDShaderTweak::ModeEnum mode)
{
    return (mode == USDShaderTweak::eModeAdd) ? T(a + b) : T(a * b);
}

// Componentwise, so a colour multiplies channel by channel.
template <typename V>
V
combineVector(const V& a,
              const V& b,
              USDShaderTweak::ModeEnum mode)
{
    V result;
    for (std::size_t i = 0; i < V::dimension; ++i) {
        result[i] = (mode == USDShaderTweak::eModeAdd) ? (a[i] + b[i]) : (a[i] * b[i]);
    }

    return result;
}

template <typename T>
bool
tryScalar(const PXR_NS::VtValue& base,
          const PXR_NS::VtValue& operand,
          USDShaderTweak::ModeEnum mode,
          PXR_NS::VtValue* result)
{
    if (!base.IsHolding<T>() || !operand.IsHolding<T>()) {
        return false;
    }
    *result = PXR_NS::VtValue(combineScalar<T>(base.UncheckedGet<T>(), operand.UncheckedGet<T>(), mode));

    return true;
}

template <typename V>
bool
tryVector(const PXR_NS::VtValue& base,
          const PXR_NS::VtValue& operand,
          USDShaderTweak::ModeEnum mode,
          PXR_NS::VtValue* result)
{
    if (!base.IsHolding<V>() || !operand.IsHolding<V>()) {
        return false;
    }
    *result = PXR_NS::VtValue(combineVector<V>(base.UncheckedGet<V>(), operand.UncheckedGet<V>(), mode));

    return true;
}

// base combined with operand, both of the same type; empty for a type add and multiply do not apply to.
PXR_NS::VtValue
combine(const PXR_NS::VtValue& base,
        const PXR_NS::VtValue& operand,
        USDShaderTweak::ModeEnum mode)
{
    PXR_NS::VtValue result;

    (void)(tryScalar<int>(base, operand, mode, &result) || tryScalar<unsigned int>(base, operand, mode, &result) || tryScalar<float>(base, operand, mode, &result) || tryScalar<double>(base, operand, mode, &result) || tryScalar<PXR_NS::GfHalf>(base, operand, mode, &result) || tryVector<PXR_NS::GfVec2f>(base, operand, mode, &result) || tryVector<PXR_NS::GfVec3f>(base, operand, mode, &result) || tryVector<PXR_NS::GfVec4f>(base, operand, mode, &result) || tryVector<PXR_NS::GfVec2d>(base, operand, mode, &result) || tryVector<PXR_NS::GfVec3d>(base, operand, mode, &result) || tryVector<PXR_NS::GfVec4d>(base, operand, mode, &result) || tryVector<PXR_NS::GfVec2h>(base, operand, mode, &result) || tryVector<PXR_NS::GfVec3h>(base, operand, mode, &result) || tryVector<PXR_NS::GfVec4h>(base, operand, mode, &result) || tryVector<PXR_NS::GfVec2i>(base, operand, mode, &result) || tryVector<PXR_NS::GfVec3i>(base, operand, mode, &result) || tryVector<PXR_NS::GfVec4i>(base, operand, mode, &result));

    return result;
}

bool
isArithmetic(const PXR_NS::TfType& type)
{
    return (type == PXR_NS::TfType::Find<int>()) || (type == PXR_NS::TfType::Find<unsigned int>()) || (type == PXR_NS::TfType::Find<float>()) || (type == PXR_NS::TfType::Find<double>()) || (type == PXR_NS::TfType::Find<PXR_NS::GfHalf>()) || (type == PXR_NS::TfType::Find<PXR_NS::GfVec2f>()) || (type == PXR_NS::TfType::Find<PXR_NS::GfVec3f>()) || (type == PXR_NS::TfType::Find<PXR_NS::GfVec4f>()) || (type == PXR_NS::TfType::Find<PXR_NS::GfVec2d>()) || (type == PXR_NS::TfType::Find<PXR_NS::GfVec3d>()) || (type == PXR_NS::TfType::Find<PXR_NS::GfVec4d>()) || (type == PXR_NS::TfType::Find<PXR_NS::GfVec2h>()) || (type == PXR_NS::TfType::Find<PXR_NS::GfVec3h>()) || (type == PXR_NS::TfType::Find<PXR_NS::GfVec4h>()) || (type == PXR_NS::TfType::Find<PXR_NS::GfVec2i>()) || (type == PXR_NS::TfType::Find<PXR_NS::GfVec3i>()) || (type == PXR_NS::TfType::Find<PXR_NS::GfVec4i>());
}

// value as a value of type, or empty when USD has no cast between them.
PXR_NS::VtValue
castTo(const PXR_NS::VtValue& value,
       const PXR_NS::TfType& type)
{
    if (value.IsEmpty() || (value.GetType() == type)) {
        return value;
    }

    return PXR_NS::VtValue::CastToTypeid(value, type.GetTypeid());
}

// The instance whose proxy prim is, for naming it.
PXR_NS::SdfPath
getInstanceOf(PXR_NS::UsdPrim prim)
{
    while (prim && prim.IsInstanceProxy()) {
        prim = prim.GetParent();
    }

    return prim ? prim.GetPath() : PXR_NS::SdfPath();
}

bool
isMaterial(const PXR_NS::UsdPrim& prim)
{
    return prim.IsA<PXR_NS::UsdShadeMaterial>();
}

// One step of the tweak of an input.
struct Op {
    int rowId = 0;
    USDShaderTweak::ModeEnum mode = USDShaderTweak::eModeReplace;
    SchemaKnobMapper::AttributeKnob description;
    KnobIPtr value;
    // For a swap, the index of its Image input among the Image inputs.
    int image = -1;
};

// An input authored beside a swapped texture file so that the image is read as it is.
struct Setting {
    PXR_NS::TfToken name;
    PXR_NS::SdfValueTypeName type;
    bool uniform = false;
    PXR_NS::VtValue value;
};

// An input the node authors, with the rows on it in list order.
struct Target {
    PXR_NS::SdfPath prim;
    PXR_NS::TfToken name;
    PXR_NS::SdfValueTypeName type;
    bool uniform = false;
    PXR_NS::UsdAttribute upstream;
    // The shader input the row names. It differs from prim and name when that input reads the
    // material's interface input, whose value the node authors instead; the manifest's image
    // settings still go on the shader.
    PXR_NS::SdfPath shader;
    PXR_NS::TfToken shaderInput;
    PXR_NS::TfToken shaderId;
    std::vector<Op> ops;
    std::vector<Setting> settings;
};

// A row's knobs, read once per render.
struct RowState {
    int id = 0;
    std::string shader;
    std::string input;
    USDShaderTweak::ModeEnum mode = USDShaderTweak::eModeReplace;
    SchemaKnobMapper::AttributeKnob description;
    KnobIPtr value;
    int image = 0;
    int typeGeneration = 0;
    // Whether the row may take the type of the input it finds (USDShaderTweak::Row::typePending, or
    // a Value of the default type at its default).
    bool retypable = false;
    bool untouched = false;
};

bool
isArithmeticMode(USDShaderTweak::ModeEnum mode)
{
    return (mode == USDShaderTweak::eModeAdd) || (mode == USDShaderTweak::eModeMultiply);
}

// value as a value of type, a token and a string converting to each other.
PXR_NS::VtValue
convertSetting(const PXR_NS::VtValue& value,
               const PXR_NS::TfType& type)
{
    if (value.IsHolding<PXR_NS::TfToken>() && (type == PXR_NS::TfType::Find<std::string>())) {
        return PXR_NS::VtValue(value.UncheckedGet<PXR_NS::TfToken>().GetString());
    }
    if (value.IsHolding<std::string>() && (type == PXR_NS::TfType::Find<PXR_NS::TfToken>())) {
        return PXR_NS::VtValue(PXR_NS::TfToken(value.UncheckedGet<std::string>()));
    }

    return castTo(value, type);
}

void
setKnobValue(const KnobIPtr& knob,
             const std::vector<double>& numbers,
             const std::string& text)
{
    if (!knob || dynamic_cast<KnobChoice*>(knob.get())) {
        return;
    }
    if (Knob<bool>* isBool = dynamic_cast<Knob<bool>*>(knob.get())) {
        if (!numbers.empty()) {
            (void)isBool->setValue(numbers[0] != 0., ViewSpec::all(), 0, eValueChangedReasonNatronInternalEdited, nullptr);
        }
    } else if (Knob<int>* isInt = dynamic_cast<Knob<int>*>(knob.get())) {
        if (!numbers.empty()) {
            (void)isInt->setValue((int)std::lround(numbers[0]), ViewSpec::all(), 0, eValueChangedReasonNatronInternalEdited, nullptr);
        }
    } else if (Knob<double>* isDouble = dynamic_cast<Knob<double>*>(knob.get())) {
        const int count = std::min((int)numbers.size(), isDouble->getDimension());
        for (int i = 0; i < count; ++i) {
            (void)isDouble->setValue(numbers[i], ViewSpec::all(), i, eValueChangedReasonNatronInternalEdited, nullptr);
        }
    } else if (Knob<std::string>* isString = dynamic_cast<Knob<std::string>*>(knob.get())) {
        (void)isString->setValue(text, ViewSpec::all(), 0, eValueChangedReasonNatronInternalEdited, nullptr);
    }
}

std::atomic<bool> gRowsReadHookSet { false };
std::mutex gRowsReadHookMutex;
std::function<void()> gRowsReadHook;

void
runRowsReadHook()
{
    if (!gRowsReadHookSet.load(std::memory_order_acquire)) {
        return;
    }
    std::function<void()> hook;
    {
        const std::lock_guard<std::mutex> l(gRowsReadHookMutex);
        hook = gRowsReadHook;
    }
    if (hook) {
        hook();
    }
}
} // anonymous namespace

USDShaderTweak::USDShaderTweak(NodePtr node)
    : NativeEffectBase(node)
    , _nextId(1)
    , _applying(false)
    , _guiRefreshPending(false)
{
}

USDShaderTweak::~USDShaderTweak()
{
}

const NodeSpec*
USDShaderTweak::nodeSpec() const
{
    return staticNodeSpec<kNodeSpec>();
}

void
USDShaderTweak::setRowsReadHookForTesting(const std::function<void()>& hook)
{
    const std::lock_guard<std::mutex> l(gRowsReadHookMutex);
    gRowsReadHook = hook;
    gRowsReadHookSet.store(bool(hook), std::memory_order_release);
}

void
USDShaderTweak::setPickHandler(const PickHandler& handler)
{
    pickHandler() = handler;
}

std::string
USDShaderTweak::getRowKnobName(int id,
                               const char* suffix)
{
    return std::string(kUSDShaderTweakRowPrefix) + std::to_string(id) + suffix;
}

void
USDShaderTweak::initializeKnobs()
{
    KnobPagePtr page = createKnob<KnobPage>(tr("Controls"));

    _materialPattern.create(this, page, kUSDShaderTweakParamMaterialPattern, tr("Material Pattern"),
                            tr("The materials whose shaders the node edits. Prims the pattern matches that are not materials "
                               "are left out."));

    KnobBoolPtr ignoreMissing = createKnob<KnobBool>(tr("Ignore Missing"));
    ignoreMissing->setName(kUSDShaderTweakParamIgnoreMissing);
    ignoreMissing->setHintToolTip(tr("Leaves out without a warning the matched materials that lack a tweak's shader or "
                                     "input, for a pattern matching materials built from different shaders."));
    ignoreMissing->setDefaultValue(false);
    ignoreMissing->setAnimationEnabled(false);
    page->addKnob(ignoreMissing);
    _ignoreMissing = ignoreMissing;

    KnobGroupPtr tweaks = createKnob<KnobGroup>(tr("Tweaks"));
    tweaks->setName(kUSDShaderTweakParamTweaks);
    tweaks->setHintToolTip(tr("One row per shader input: the shader under the material, the input, how the value "
                              "combines with the input's own, and the value. Rows on the same input apply in "
                              "list order."));
    tweaks->setDefaultValue(true);
    page->addKnob(tweaks);
    _tweaksGroup = tweaks;

    KnobButtonPtr addTweak = createKnob<KnobButton>(tr("Add Tweak"));
    addTweak->setName(kUSDShaderTweakParamAddTweak);
    addTweak->setHintToolTip(tr("Adds an empty row, of a float value until its input is found on the input scene."));
    addTweak->setEvaluateOnChange(false);
    addTweak->setAddNewLine(false);
    tweaks->addKnob(addTweak);
    _addTweak = addTweak;

    KnobButtonPtr pickInput = createKnob<KnobButton>(tr("Pick Input"));
    pickInput->setName(kUSDShaderTweakParamPickInput);
    pickInput->setHintToolTip(tr("Lists the materials of the input scene, their shaders and the shaders' inputs, and "
                                 "adds a row for the input picked, of its type and set to its value."));
    pickInput->setEvaluateOnChange(false);
    tweaks->addKnob(pickInput);
    _pickInput = pickInput;

    KnobStringPtr tweakList = createKnob<KnobString>(tr("Tweak List"));
    tweakList->setName(kUSDShaderTweakParamTweakList);
    tweakList->setHintToolTip(tr("The rows, one per line as their id and value type, saved so that loading the project "
                                 "builds them before their values load."));
    tweakList->setAnimationEnabled(false);
    tweakList->setEvaluateOnChange(false);
    tweakList->setSecret(true);
    page->addKnob(tweakList);
    _tweakList = tweakList;

    SceneNodeAuthoring::createDeletedTextureSourcesKnob(this, page);
} // USDShaderTweak::initializeKnobs

std::vector<USDShaderTweak::RowSpec>
USDShaderTweak::decodeTweakList(const std::string& text)
{
    std::vector<RowSpec> rows;
    std::set<int> seen;
    std::istringstream lines(text);
    std::string line;

    while (std::getline(lines, line)) {
        const std::size_t tab = line.find('\t');
        if (tab == std::string::npos) {
            continue;
        }
        bool ok = false;
        const int id = QString::fromStdString(line.substr(0, tab)).trimmed().toInt(&ok);
        if (!ok || (id <= 0) || !seen.insert(id).second) {
            continue;
        }
        RowSpec row;
        row.id = id;
        row.typeName = QString::fromStdString(line.substr(tab + 1)).trimmed().toStdString();
        rows.push_back(row);
    }

    return rows;
}

std::string
USDShaderTweak::encodeTweakList(const std::vector<RowSpec>& rows)
{
    std::string text;

    for (const RowSpec& row : rows) {
        text += std::to_string(row.id) + "\t" + row.typeName + "\n";
    }

    return text;
}

KnobIPtr
USDShaderTweak::createValueKnob(int id,
                                const std::string& typeName,
                                std::string* builtType)
{
    SchemaKnobMapper::AttributeKnob description;

    if (!SchemaKnobMapper::describeValueType(typeName, &description) && !SchemaKnobMapper::describeValueType(kDefaultTweakType, &description)) {
        return KnobIPtr();
    }
    KnobIPtr value = SchemaKnobMapper::createKnob(this, description, getRowKnobName(id, kUSDShaderTweakRowValue));
    if (!value) {
        return value;
    }
    value->setLabel(rowLabel(id, kUSDShaderTweakRowValue));
    value->setHintToolTip(tr("The value, of the input's type (%1): what replaces the input's value, is added to it or "
                             "multiplies it, component by component.")
                              .arg(QString::fromStdString(description.typeName))
                              .toStdString());
    *builtType = description.typeName;

    return value;
}

USDShaderTweak::Row
USDShaderTweak::createRow(int id,
                          const std::string& typeName,
                          const KnobIPtr& before)
{
    Row row;
    row.id = id;
    KnobGroupPtr group = _tweaksGroup.lock();
    if (!group) {
        return row;
    }
    const auto place = [&group, &before](const KnobIPtr& knob) {
        int index = -1;
        if (before) {
            const std::vector<KnobIPtr> children = group->getChildren();
            for (std::size_t i = 0; i < children.size(); ++i) {
                if (children[i] == before) {
                    index = (int)i;
                    break;
                }
            }
        }
        if (index >= 0) {
            group->insertKnob(index, knob);
        } else {
            group->addKnob(knob);
        }
    };

    // One field per line: the paths and names are long, and side by side they would be cut short.
    KnobSeparatorPtr header = AppManager::createKnob<KnobSeparator>(this, tr("Tweak %1").arg(id).toStdString(), 1, false);
    header->setName(std::string(kUSDShaderTweakRowPrefix) + std::to_string(id));
    header->setIsPersistent(false);
    place(header);
    row.header = header;

    KnobStringPtr shader = AppManager::createKnob<KnobString>(this, rowLabel(id, kUSDShaderTweakRowShader));
    shader->setName(getRowKnobName(id, kUSDShaderTweakRowShader));
    shader->setHintToolTip(tr("The shader's path relative to the material (Surface, or Network/Texture), empty for the "
                              "material's own interface inputs.")
                               .toStdString());
    shader->setAnimationEnabled(false);
    place(shader);
    row.shader = shader;

    KnobStringPtr input = AppManager::createKnob<KnobString>(this, rowLabel(id, kUSDShaderTweakRowInput));
    input->setName(getRowKnobName(id, kUSDShaderTweakRowInput));
    input->setHintToolTip(tr("The input's name, with or without inputs: (roughness, diffuseColor).").toStdString());
    input->setAnimationEnabled(false);
    place(input);
    row.input = input;

    KnobChoicePtr mode = AppManager::createKnob<KnobChoice>(this, rowLabel(id, kUSDShaderTweakRowMode));
    mode->setName(getRowKnobName(id, kUSDShaderTweakRowMode));
    mode->setHintToolTip(tr("Replace sets the input to the value; Add adds the value to the input's own and Multiply "
                            "multiplies it, component by component, for number, vector and colour inputs only. Swap "
                            "Image points a texture file input at the image on the row's Image input, read as it is.")
                             .toStdString());
    {
        std::vector<ChoiceOption> options;
        options.push_back(ChoiceOption("replace", tr("Replace").toStdString(), ""));
        options.push_back(ChoiceOption("add", tr("Add").toStdString(), ""));
        options.push_back(ChoiceOption("multiply", tr("Multiply").toStdString(), ""));
        options.push_back(ChoiceOption("swapImage", tr("Swap Image").toStdString(), ""));
        mode->populateChoices(options);
    }
    mode->setDefaultValue((int)eModeReplace);
    mode->setAnimationEnabled(false);
    mode->setAddNewLine(false);
    place(mode);
    row.mode = mode;

    KnobBoolPtr enabled = AppManager::createKnob<KnobBool>(this, rowLabel(id, kUSDShaderTweakRowEnabled));
    enabled->setName(getRowKnobName(id, kUSDShaderTweakRowEnabled));
    enabled->setHintToolTip(tr("Whether the row applies.").toStdString());
    enabled->setDefaultValue(true);
    enabled->setAnimationEnabled(false);
    enabled->setAddNewLine(false);
    place(enabled);
    row.enabled = enabled;

    KnobButtonPtr remove = AppManager::createKnob<KnobButton>(this, rowLabel(id, kUSDShaderTweakRowRemove));
    remove->setName(getRowKnobName(id, kUSDShaderTweakRowRemove));
    remove->setHintToolTip(tr("Removes the row.").toStdString());
    remove->setIconLabel(NATRON_ICONS_PATH "lucide/minus.svg");
    remove->setEvaluateOnChange(false);
    place(remove);
    row.remove = remove;

    KnobIPtr value = createValueKnob(id, typeName, &row.typeName);
    if (value) {
        place(value);
    }
    row.value = value;

    KnobChoicePtr image = AppManager::createKnob<KnobChoice>(this, rowLabel(id, kUSDShaderTweakRowImage));
    image->setName(getRowKnobName(id, kUSDShaderTweakRowImage));
    image->setHintToolTip(tr("The Image input whose image the texture file input reads, live from the node connected "
                             "to it.")
                              .toStdString());
    {
        std::vector<ChoiceOption> options;
        for (int i = 1; i <= kUSDShaderTweakImageInputCount; ++i) {
            options.push_back(ChoiceOption("image" + std::to_string(i), tr("Image %1").arg(i).toStdString(), ""));
        }
        image->populateChoices(options);
    }
    image->setDefaultValue(0);
    image->setAnimationEnabled(false);
    place(image);
    row.image = image;
    refreshRowVisibility(row);

    return row;
} // USDShaderTweak::createRow

void
USDShaderTweak::deleteRow(const Row& row)
{
    const KnobIPtr knobs[] = {
        row.header.lock(),
        row.enabled.lock(),
        row.shader.lock(),
        row.input.lock(),
        row.mode.lock(),
        row.remove.lock(),
        row.value.lock(),
        row.image.lock(),
    };

    for (const KnobIPtr& knob : knobs) {
        if (knob) {
            deleteKnob(knob.get(), false);
        }
    }
}

void
USDShaderTweak::refreshRowVisibility(const Row& row)
{
    const KnobChoicePtr mode = row.mode.lock();
    const bool swap = mode && (mode->getValue() == (int)eModeSwapImage);

    if (const KnobIPtr value = row.value.lock()) {
        value->setSecret(swap);
    }
    if (const KnobChoicePtr image = row.image.lock()) {
        image->setSecret(!swap);
    }
}

void
USDShaderTweak::applyTweakList(const std::vector<RowSpec>& specs)
{
    if (_applying) {
        return;
    }
    _applying = true;

    std::vector<Row> previous;
    {
        std::lock_guard<std::mutex> l(_rowsLock);
        previous = _rows;
    }
    std::map<int, Row> byId;
    for (const Row& row : previous) {
        byId[row.id] = row;
    }

    bool rebuilt = false;
    std::vector<Row> rows;
    std::set<int> kept;
    for (std::size_t i = 0; i < specs.size(); ++i) {
        const RowSpec& spec = specs[i];
        std::map<int, Row>::iterator found = byId.find(spec.id);
        if (found == byId.end()) {
            // Before the next row that stays, so that the panel lists the rows in list order.
            KnobIPtr before;
            for (std::size_t j = i + 1; (j < specs.size()) && !before; ++j) {
                std::map<int, Row>::const_iterator next = byId.find(specs[j].id);
                if (next != byId.end()) {
                    before = next->second.header.lock();
                }
            }
            rows.push_back(createRow(spec.id, spec.typeName, before));
            rebuilt = true;
        } else {
            rows.push_back(found->second);
            kept.insert(spec.id);
        }
        _nextId = std::max(_nextId, spec.id + 1);
    }
    for (const Row& row : previous) {
        if (!kept.count(row.id)) {
            deleteRow(row);
            rebuilt = true;
        }
    }
    {
        std::lock_guard<std::mutex> l(_rowsLock);
        _rows = rows;
    }
    _applying = false;

    // A kept row whose type changed rebuilds its Value knob in place.
    for (const RowSpec& spec : specs) {
        if (kept.count(spec.id)) {
            rebuilt = setTweakType(spec.id, spec.typeName) || rebuilt;
        }
    }

    std::vector<RowSpec> built;
    {
        std::lock_guard<std::mutex> l(_rowsLock);
        for (const Row& row : _rows) {
            RowSpec spec;
            spec.id = row.id;
            spec.typeName = row.typeName;
            built.push_back(spec);
        }
    }
    const KnobStringPtr tweakList = _tweakList.lock();
    const std::string text = encodeTweakList(built);
    if (tweakList && (tweakList->getValue() != text)) {
        _applying = true;
        (void)tweakList->setValue(text, ViewSpec::all(), 0, eValueChangedReasonNatronInternalEdited, nullptr);
        _applying = false;
    }
    if (!rebuilt) {
        return;
    }
    NodePtr node = getNode();
    if (node) {
        node->markHashDirty();
    }
    scheduleGuiRefresh();
} // USDShaderTweak::applyTweakList

bool
USDShaderTweak::setTweakType(int id,
                             const std::string& typeName)
{
    SchemaKnobMapper::AttributeKnob description;
    if (!SchemaKnobMapper::describeValueType(typeName, &description)) {
        return false;
    }
    Row row;
    {
        std::lock_guard<std::mutex> l(_rowsLock);
        std::vector<Row>::const_iterator found = std::find_if(_rows.begin(), _rows.end(), [id](const Row& r) { return r.id == id; });
        if (found == _rows.end()) {
            return false;
        }
        row = *found;
    }
    const KnobIPtr old = row.value.lock();
    if (old && (row.typeName == description.typeName)) {
        return false;
    }
    KnobGroupPtr group = _tweaksGroup.lock();
    if (!group) {
        return false;
    }
    int index = -1;
    if (old) {
        const std::vector<KnobIPtr> children = group->getChildren();
        for (std::size_t i = 0; i < children.size(); ++i) {
            if (children[i] == old) {
                index = (int)i;
                break;
            }
        }
        deleteKnob(old.get(), false);
    }
    std::string built;
    KnobIPtr value = createValueKnob(id, description.typeName, &built);
    if (!value) {
        return false;
    }
    if (index >= 0) {
        group->insertKnob(index, value);
    } else {
        group->addKnob(value);
    }
    {
        std::lock_guard<std::mutex> l(_rowsLock);
        for (Row& r : _rows) {
            if (r.id == id) {
                r.typeName = built;
                r.value = value;
                row = r;
            }
        }
    }
    refreshRowVisibility(row);
    if (!_applying) {
        const KnobStringPtr tweakList = _tweakList.lock();
        std::vector<RowSpec> specs;
        {
            std::lock_guard<std::mutex> l(_rowsLock);
            for (const Row& r : _rows) {
                RowSpec spec;
                spec.id = r.id;
                spec.typeName = r.typeName;
                specs.push_back(spec);
            }
        }
        if (tweakList) {
            _applying = true;
            (void)tweakList->setValue(encodeTweakList(specs), ViewSpec::all(), 0, eValueChangedReasonNatronInternalEdited, nullptr);
            _applying = false;
        }
        NodePtr node = getNode();
        if (node) {
            node->markHashDirty();
        }
        scheduleGuiRefresh();
    }

    return true;
} // USDShaderTweak::setTweakType

void
USDShaderTweak::scheduleGuiRefresh()
{
    // Deferred: the knob that triggered the rebuild may be the one whose GUI is being edited.
    if (!qApp || _guiRefreshPending.exchange(true)) {
        return;
    }
    NodeWPtr weakNode = getNode();
    QMetaObject::invokeMethod(qApp, [weakNode]() {
        NodePtr node = weakNode.lock();
        USDShaderTweak* effect = node ? dynamic_cast<USDShaderTweak*>(node->getEffectInstance().get()) : NULL;
        if (!effect) {
            return;
        }
        effect->_guiRefreshPending.store(false);
        effect->recreateKnobs(true); }, Qt::QueuedConnection);
}

int
USDShaderTweak::addTweak(const std::string& shader,
                         const std::string& input,
                         const std::string& typeName,
                         const std::vector<double>& numbers,
                         const std::string& text)
{
    std::vector<RowSpec> specs;
    {
        std::lock_guard<std::mutex> l(_rowsLock);
        for (const Row& r : _rows) {
            RowSpec spec;
            spec.id = r.id;
            spec.typeName = r.typeName;
            specs.push_back(spec);
        }
    }
    RowSpec added;
    added.id = _nextId;
    added.typeName = typeName.empty() ? std::string(kDefaultTweakType) : typeName;
    specs.push_back(added);
    applyTweakList(specs);

    Row row;
    {
        std::lock_guard<std::mutex> l(_rowsLock);
        std::vector<Row>::iterator found = std::find_if(_rows.begin(), _rows.end(), [&added](const Row& r) { return r.id == added.id; });
        if (found == _rows.end()) {
            return 0;
        }
        found->typePending = typeName.empty();
        row = *found;
    }
    // Not an edit of the row's input: a given type stays.
    _applying = true;
    if (KnobStringPtr shaderKnob = row.shader.lock()) {
        (void)shaderKnob->setValue(QString::fromStdString(shader).trimmed().toStdString(), ViewSpec::all(), 0, eValueChangedReasonNatronInternalEdited, nullptr);
    }
    if (KnobStringPtr inputKnob = row.input.lock()) {
        (void)inputKnob->setValue(stripInputsPrefix(input), ViewSpec::all(), 0, eValueChangedReasonNatronInternalEdited, nullptr);
    }
    setKnobValue(row.value.lock(), numbers, text);
    _applying = false;

    return added.id;
} // USDShaderTweak::addTweak

int
USDShaderTweak::addImageSwap(const std::string& shader,
                             const std::string& input,
                             int image)
{
    const int id = addTweak(shader, input, kSwapTweakType);
    Row row;
    {
        std::lock_guard<std::mutex> l(_rowsLock);
        std::vector<Row>::const_iterator found = std::find_if(_rows.begin(), _rows.end(), [id](const Row& r) { return r.id == id; });
        if (found == _rows.end()) {
            return 0;
        }
        row = *found;
    }
    _applying = true;
    if (KnobChoicePtr imageKnob = row.image.lock()) {
        (void)imageKnob->setValue(std::max(0, std::min(image - 1, kUSDShaderTweakImageInputCount - 1)), ViewSpec::all(), 0, eValueChangedReasonNatronInternalEdited, nullptr);
    }
    if (KnobChoicePtr mode = row.mode.lock()) {
        (void)mode->setValue((int)eModeSwapImage, ViewSpec::all(), 0, eValueChangedReasonNatronInternalEdited, nullptr);
    }
    _applying = false;
    refreshRowVisibility(row);

    return id;
}

bool
USDShaderTweak::acceptsImageSwap(const std::string& shaderId,
                                 const std::string& typeName,
                                 const std::string& input)
{
    const PXR_NS::TfType type = PXR_NS::SdfSchema::GetInstance().FindType(typeName).GetType();
    if (type == PXR_NS::SdfValueTypeNames->Asset.GetType()) {
        return true;
    }
    if ((type != PXR_NS::SdfValueTypeNames->String.GetType()) || shaderId.empty()) {
        return false;
    }
    std::vector<ShaderAuthoring::ImageSetting> settings;

    return ShaderAuthoring::findImageSettings(shaderId, input, &settings);
}

void
USDShaderTweak::removeTweak(int id)
{
    std::vector<RowSpec> specs;
    {
        std::lock_guard<std::mutex> l(_rowsLock);
        for (const Row& r : _rows) {
            if (r.id == id) {
                continue;
            }
            RowSpec spec;
            spec.id = r.id;
            spec.typeName = r.typeName;
            specs.push_back(spec);
        }
    }
    applyTweakList(specs);
    // Deleting knobs evaluates nothing: without this the viewers keep the removed row's tweak.
    incrHashAndEvaluate(true, false);
}

std::vector<int>
USDShaderTweak::getTweakIds() const
{
    std::vector<int> ids;
    std::lock_guard<std::mutex> l(_rowsLock);

    for (const Row& row : _rows) {
        ids.push_back(row.id);
    }

    return ids;
}

std::string
USDShaderTweak::getTweakType(int id) const
{
    std::lock_guard<std::mutex> l(_rowsLock);

    for (const Row& row : _rows) {
        if (row.id == id) {
            return row.typeName;
        }
    }

    return std::string();
}

bool
USDShaderTweak::knobChanged(KnobI* k,
                            ValueChangedReasonEnum reason,
                            ViewSpec /*view*/,
                            double /*time*/,
                            bool /*originatedFromMainThread*/)
{
    const KnobStringPtr tweakList = _tweakList.lock();

    if (tweakList && (k == tweakList.get())) {
        if (!_applying) {
            applyTweakList(decodeTweakList(tweakList->getValue()));
        }

        return true;
    }
    if (k == _addTweak.lock().get()) {
        pushAddTweakUndo(addTweak(std::string(), std::string(), std::string()));

        return true;
    }
    if (k == _pickInput.lock().get()) {
        const PickHandler& handler = pickHandler();
        if (handler) {
            handler(getNode());
        }

        return true;
    }

    std::vector<Row> rows;
    {
        std::lock_guard<std::mutex> l(_rowsLock);
        rows = _rows;
    }
    const bool edited = (reason == eValueChangedReasonUserEdited) || (reason == eValueChangedReasonNatronGuiEdited) || (reason == eValueChangedReasonNatronInternalEdited);
    for (const Row& row : rows) {
        if (k == row.remove.lock().get()) {
            const int id = row.id;
            // Deferred: the row's own button is the knob being handled.
            if (qApp) {
                NodeWPtr weakNode = getNode();
                QMetaObject::invokeMethod(qApp, [weakNode, id]() {
                    NodePtr node = weakNode.lock();
                    USDShaderTweak* effect = node ? dynamic_cast<USDShaderTweak*>(node->getEffectInstance().get()) : NULL;
                    if (effect) {
                        effect->removeTweakWithUndo(id);
                    } }, Qt::QueuedConnection);
            } else {
                removeTweakWithUndo(id);
            }

            return true;
        }
        if (k == row.mode.lock().get()) {
            refreshRowVisibility(row);

            return true;
        }
        if (edited && !_applying && ((k == row.shader.lock().get()) || (k == row.input.lock().get()))) {
            {
                std::lock_guard<std::mutex> l(_rowsLock);
                for (Row& r : _rows) {
                    if (r.id == row.id) {
                        r.typePending = true;
                        ++r.typeGeneration;
                    }
                }
            }

            return true;
        }
    }

    return false;
} // USDShaderTweak::knobChanged

// Builds the saved rows before the saved values load, so the values land in knobs of their type.
void
USDShaderTweak::onKnobsAboutToBeLoaded(const Serialization::NodeSerializationPtr& serialization)
{
    const KnobStringPtr tweakList = _tweakList.lock();

    if (!serialization || !tweakList) {
        return;
    }
    std::string text;
    for (const Serialization::KnobSerialization& saved : serialization->knobs) {
        if (saved.name != kUSDShaderTweakParamTweakList) {
            continue;
        }
        const Serialization::KnobSerialization knob = completeKnobSerializationForKnob(*tweakList, saved);
        if (!knob.dimensions.empty() && knob.dimensions[0].value) {
            if (const std::string* value = std::get_if<std::string>(&*knob.dimensions[0].value)) {
                text = *value;
            }
        }
        break;
    }
    applyTweakList(decodeTweakList(text));
}

void
USDShaderTweak::onKnobsLoaded()
{
    const KnobStringPtr tweakList = _tweakList.lock();

    if (tweakList) {
        applyTweakList(decodeTweakList(tweakList->getValue()));
    }
    std::vector<Row> rows;
    {
        std::lock_guard<std::mutex> l(_rowsLock);
        rows = _rows;
    }
    for (const Row& row : rows) {
        refreshRowVisibility(row);
    }
}

void
USDShaderTweak::onInputChanged(int inputNo)
{
    NativeEffectBase::onInputChanged(inputNo);
    SceneNodeAuthoring::forgetDeletedTextureSourceIfConnected(*this, inputNo);
}

void
USDShaderTweak::onInputSourceDeleted(int inputNo,
                                     const std::string& sourceName)
{
    if (inputNo != kUSDShaderTweakInputScene) {
        SceneNodeAuthoring::recordDeletedTextureSource(*this, inputNo, sourceName);
    }
}

void
USDShaderTweak::postTweakType(int id,
                              int generation,
                              const std::string& typeName)
{
    if (!qApp) {
        return;
    }
    NodeWPtr weakNode = getNode();
    QMetaObject::invokeMethod(qApp, [weakNode, id, generation, typeName]() {
        NodePtr node = weakNode.lock();
        USDShaderTweak* effect = node ? dynamic_cast<USDShaderTweak*>(node->getEffectInstance().get()) : NULL;
        AppInstancePtr app = effect ? effect->getApp() : AppInstancePtr();
        // A saved type must survive the load, which connects inputs and sets every knob.
        if (!app || !app->getProject() || app->getProject()->isLoadingProject()) {
            return;
        }
        {
            std::lock_guard<std::mutex> l(effect->_rowsLock);
            std::vector<Row>::const_iterator found = std::find_if(effect->_rows.begin(), effect->_rows.end(), [id](const Row& r) { return r.id == id; });
            if ((found == effect->_rows.end()) || (found->typeGeneration != generation) || (found->typeName == typeName)) {
                return;
            }
        }
        if (!effect->setTweakType(id, typeName)) {
            return;
        }
        {
            std::lock_guard<std::mutex> l(effect->_rowsLock);
            for (Row& r : effect->_rows) {
                if (r.id == id) {
                    r.typePending = false;
                    ++r.typeGeneration;
                }
            }
        }
        effect->incrHashAndEvaluate(true, false); }, Qt::QueuedConnection);
} // USDShaderTweak::postTweakType

struct USDShaderTweak::RowSnapshot {
    int index = 0;
    RowSpec spec;
    bool typePending = false;
    std::vector<Serialization::KnobSerialization> knobs;
};

bool
USDShaderTweak::captureRow(int id,
                           RowSnapshot* snapshot)
{
    Row row;
    int index = -1;
    {
        std::lock_guard<std::mutex> l(_rowsLock);
        for (std::size_t i = 0; i < _rows.size(); ++i) {
            if (_rows[i].id == id) {
                row = _rows[i];
                index = (int)i;
                break;
            }
        }
    }
    if (index < 0) {
        return false;
    }
    snapshot->index = index;
    snapshot->spec.id = id;
    snapshot->spec.typeName = row.typeName;
    snapshot->typePending = row.typePending;
    snapshot->knobs.clear();
    const KnobIPtr knobs[] = {
        row.enabled.lock(),
        row.shader.lock(),
        row.input.lock(),
        row.mode.lock(),
        row.value.lock(),
        row.image.lock(),
    };
    for (const KnobIPtr& knob : knobs) {
        if (knob) {
            Serialization::KnobSerialization serialization;
            (void)knob->toSerialization(&serialization);
            snapshot->knobs.push_back(serialization);
        }
    }

    return true;
} // USDShaderTweak::captureRow

void
USDShaderTweak::restoreRow(const RowSnapshot& snapshot)
{
    std::vector<RowSpec> specs;
    {
        std::lock_guard<std::mutex> l(_rowsLock);
        for (const Row& r : _rows) {
            if (r.id == snapshot.spec.id) {
                return;
            }
            RowSpec spec;
            spec.id = r.id;
            spec.typeName = r.typeName;
            specs.push_back(spec);
        }
    }
    specs.insert(specs.begin() + std::max(0, std::min(snapshot.index, (int)specs.size())), snapshot.spec);
    applyTweakList(specs);

    Row row;
    {
        std::lock_guard<std::mutex> l(_rowsLock);
        std::vector<Row>::iterator found = std::find_if(_rows.begin(), _rows.end(), [&snapshot](const Row& r) { return r.id == snapshot.spec.id; });
        if (found == _rows.end()) {
            return;
        }
        found->typePending = snapshot.typePending;
        row = *found;
    }
    _applying = true;
    for (const Serialization::KnobSerialization& serialization : snapshot.knobs) {
        const KnobIPtr knob = getKnobByName(serialization.name);
        if (!knob) {
            continue;
        }
        (void)knob->fromSerialization(serialization);
        if (KnobHelper* helper = dynamic_cast<KnobHelper*>(knob.get())) {
            helper->restoreExpressionsFromSerialization(serialization, std::map<std::string, std::string>());
        }
    }
    _applying = false;
    refreshRowVisibility(row);
    NodePtr node = getNode();
    if (node) {
        node->markHashDirty();
    }
    incrHashAndEvaluate(true, false);
} // USDShaderTweak::restoreRow

// One row added or removed: undo removes the added row or brings the removed one back, values and
// animation included.
class USDShaderTweakRowCommand
    : public UndoCommand {
public:
    USDShaderTweakRowCommand(const NodePtr& node,
                             bool added,
                             const USDShaderTweak::RowSnapshot& snapshot)
        : UndoCommand((added ? QCoreApplication::translate("USDShaderTweak", "Add Tweak %1") : QCoreApplication::translate("USDShaderTweak", "Remove Tweak %1")).arg(snapshot.spec.id).toStdString())
        , _node(node)
        , _added(added)
        , _snapshot(snapshot)
        , _firstRedo(true)
    {
    }

    virtual void redo() OVERRIDE FINAL
    {
        // The first redo is the push: the row was already added or removed.
        if (_firstRedo) {
            _firstRedo = false;

            return;
        }
        USDShaderTweak* effect = getEffect();
        if (!effect) {
            return;
        }
        if (_added) {
            effect->restoreRow(_snapshot);
        } else {
            effect->removeTweak(_snapshot.spec.id);
        }
    }

    virtual void undo() OVERRIDE FINAL
    {
        USDShaderTweak* effect = getEffect();
        if (!effect) {
            return;
        }
        if (_added) {
            // The edits made since the add come back on redo.
            (void)effect->captureRow(_snapshot.spec.id, &_snapshot);
            effect->removeTweak(_snapshot.spec.id);
        } else {
            effect->restoreRow(_snapshot);
        }
    }

private:
    USDShaderTweak* getEffect() const
    {
        NodePtr node = _node.lock();

        return node ? dynamic_cast<USDShaderTweak*>(node->getEffectInstance().get()) : NULL;
    }

    NodeWPtr _node;
    bool _added;
    USDShaderTweak::RowSnapshot _snapshot;
    bool _firstRedo;
};

void
USDShaderTweak::pushAddTweakUndo(int id)
{
    RowSnapshot snapshot;

    if (captureRow(id, &snapshot)) {
        pushUndoCommand(new USDShaderTweakRowCommand(getNode(), true, snapshot));
    }
}

void
USDShaderTweak::removeTweakWithUndo(int id)
{
    RowSnapshot snapshot;

    if (!captureRow(id, &snapshot)) {
        return;
    }
    removeTweak(id);
    pushUndoCommand(new USDShaderTweakRowCommand(getNode(), false, snapshot));
}

StatusEnum
USDShaderTweak::renderScene(const SceneRenderActionArgs& args,
                            ScenePayload* outputScene,
                            std::string* errorMessage)
{
    const ScenePayload upstream = args.getInputScene(0);

    // Taken before any knob is read, so that an edit landing during the reads (a row's mode
    // switched while another thread evaluates) moves the key emitSceneLayer() takes past this one
    // and the values read are not memoized under the edited key.
    SceneLayerMemo::Key layerKey;
    if (!getSceneLayerKey(SceneLayerReads(), &layerKey, errorMessage)) {
        return eStatusFailed;
    }

    const std::string pattern = _materialPattern.getExpression();
    const KnobBoolPtr ignoreKnob = _ignoreMissing.lock();
    const bool ignoreMissing = ignoreKnob && ignoreKnob->getValue();

    std::vector<RowState> rows;
    {
        std::vector<Row> snapshot;
        {
            std::lock_guard<std::mutex> l(_rowsLock);
            snapshot = _rows;
        }
        for (const Row& row : snapshot) {
            const KnobBoolPtr enabled = row.enabled.lock();
            const KnobStringPtr shader = row.shader.lock();
            const KnobStringPtr input = row.input.lock();
            const KnobChoicePtr mode = row.mode.lock();
            RowState state;
            state.value = row.value.lock();
            if (!enabled || !shader || !input || !mode || !state.value || !enabled->getValue()) {
                continue;
            }
            if (!SchemaKnobMapper::describeValueType(row.typeName, &state.description)) {
                continue;
            }
            state.id = row.id;
            state.shader = QString::fromStdString(shader->getValue()).trimmed().toStdString();
            state.input = stripInputsPrefix(input->getValue());
            const int modeIndex = mode->getValue();
            state.mode = ((modeIndex >= (int)eModeReplace) && (modeIndex <= (int)eModeSwapImage)) ? (ModeEnum)modeIndex : eModeReplace;
            const KnobChoicePtr image = row.image.lock();
            state.image = image ? std::max(0, std::min(image->getValue(), kUSDShaderTweakImageInputCount - 1)) : 0;
            state.typeGeneration = row.typeGeneration;
            state.untouched = !state.value->differsFromDefault();
            state.retypable = (state.mode != eModeSwapImage) && (row.typePending || ((row.typeName == kDefaultTweakType) && state.untouched));
            if (state.input.empty()) {
                continue;
            }
            rows.push_back(state);
        }
    }
    runRowsReadHook();

    if (!PrimSelector::validate(pattern, errorMessage)) {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    if (upstream.isEmpty() || PrimSelector::isBlank(pattern) || rows.empty()) {
        *outputScene = upstream;
        clearPersistentMessage(false);

        return eStatusOK;
    }

    QStringList warnings;
    std::vector<Target> targets;
    SceneNodeAuthoring::PatternMatches found;
    SceneQueryPool::Lease lease;
    if (!SceneNodeAuthoring::matchPattern(&_matches, upstream, pattern, args.context, kMaterialFilterKey, isMaterial, &lease, &found, errorMessage, true)) {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    if (found.paths.empty()) {
        *outputScene = upstream;
        setPersistentMessage(eMessageTypeWarning,
                             SceneNodeAuthoring::describeNoMaterialMatch(this, upstream, args.context, &lease, pattern, found,
                                                                         tr("no material matched, so the scene is passed through unchanged").toStdString()));

        return eStatusOK;
    }
    if (!found.warnings.empty()) {
        warnings += QString::fromStdString(SceneNodeAuthoring::describeReferenceWarnings(found));
    }
    if (!lease.isValid()) {
        lease = SceneQueryPool::instance().borrow(upstream, args.context.loadSet, errorMessage);
    }
    // Held until the layer is emitted: the author reads the input values add and multiply start from.
    const PXR_NS::UsdStageRefPtr stage = lease.getStage();
    if (!stage) {
        if (errorMessage->empty()) {
            *errorMessage = tr("USD could not compose the input scene.").toStdString();
        }
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }

    // Read once per Image input a swap row names: 1 when something is connected, -1 when not.
    std::vector<LiveTextureSource> images(kUSDShaderTweakImageInputCount);
    std::vector<int> imageConnected(kUSDShaderTweakImageInputCount, 0);
    std::vector<bool> imageUsed(kUSDShaderTweakImageInputCount, false);
    std::map<PXR_NS::SdfPath, std::size_t> targetIndex;
    for (const RowState& row : rows) {
        const QString rowName = tr("Tweak %1").arg(row.id);
        const QString inputText = QString::fromStdString(kInputsPrefix + row.input);
        if (!row.shader.empty() && ((row.shader[0] == '/') || !PXR_NS::SdfPath::IsValidPathString(row.shader))) {
            warnings += tr("%1: \"%2\" is not a shader path relative to the material (Surface, Network/Texture).")
                            .arg(rowName)
                            .arg(QString::fromStdString(row.shader));
            continue;
        }
        if (!PXR_NS::SdfPath::IsValidNamespacedIdentifier(kInputsPrefix + row.input)) {
            warnings += tr("%1: \"%2\" is not an input name.").arg(rowName).arg(QString::fromStdString(row.input));
            continue;
        }
        if (row.mode == eModeSwapImage) {
            int& connected = imageConnected[row.image];
            if (connected == 0) {
                connected = SceneNodeAuthoring::getLiveTextureSource(*this, kUSDShaderTweakInputScene + 1 + row.image, kLiveTextureLayer, &images[row.image]) ? 1 : -1;
            }
            if (connected < 0) {
                warnings += tr("%1: nothing is connected to Image %2, so the row is skipped.").arg(rowName).arg(row.image + 1);
                continue;
            }
        }
        const PXR_NS::TfToken name(kInputsPrefix + row.input);
        const PXR_NS::SdfValueTypeName rowType = SchemaKnobMapper::getValueTypeName(row.description);
        for (const PXR_NS::SdfPath& material : found.paths) {
            const PXR_NS::SdfPath shaderPath = row.shader.empty() ? material : material.AppendPath(PXR_NS::SdfPath(row.shader));
            const QString shaderText = QString::fromStdString(shaderPath.GetString());
            const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(shaderPath);
            if (!prim) {
                if (!ignoreMissing) {
                    warnings += tr("%1: %2 has no shader %3.").arg(rowName).arg(QString::fromStdString(material.GetString())).arg(QString::fromStdString(row.shader));
                }
                continue;
            }
            if (prim.IsInstanceProxy()) {
                warnings += tr("%1: %2 is inside the instance %3, whose prims cannot be edited; it is left as it is.")
                                .arg(rowName)
                                .arg(shaderText)
                                .arg(QString::fromStdString(getInstanceOf(prim).GetString()));
                continue;
            }
            const PXR_NS::UsdAttribute attribute = prim.GetAttribute(name);
            if (!attribute) {
                if (!ignoreMissing) {
                    warnings += tr("%1: %2 has no input %3.").arg(rowName).arg(shaderText).arg(inputText);
                }
                continue;
            }
            // A row whose type follows its input takes the input's type, from the scene the render
            // reads (no lookup may load payloads on its own); the retype renders again.
            if (row.retypable) {
                const PXR_NS::SdfValueTypeName foundType = attribute.GetTypeName();
                SchemaKnobMapper::AttributeKnob foundDescription;
                if (!foundType.IsArray() && SchemaKnobMapper::describeValueType(foundType.GetAsToken().GetString(), &foundDescription) && (foundDescription.typeName != row.description.typeName) && (row.untouched || castTo(SchemaKnobMapper::getValue(row.description, row.value, args.time), foundType.GetType()).IsEmpty())) {
                    postTweakType(row.id, row.typeGeneration, foundDescription.typeName);
                    break;
                }
            }
            PXR_NS::UsdAttribute valueAttribute = attribute;
            PXR_NS::SdfPath valuePath = shaderPath;
            PXR_NS::UsdShadeConnectableAPI source;
            PXR_NS::TfToken sourceName;
            PXR_NS::UsdShadeAttributeType sourceType;
            if (PXR_NS::UsdShadeInput(attribute).GetConnectedSource(&source, &sourceName, &sourceType)) {
                const bool fromInterface = (shaderPath != material) && (source.GetPath() == material) && (sourceType == PXR_NS::UsdShadeAttributeType::Input);
                if (!fromInterface) {
                    warnings += tr("%1: %2.%3 is connected to another shader's output, which overrides its value; it is left "
                                   "as it is.")
                                    .arg(rowName)
                                    .arg(shaderText)
                                    .arg(inputText);
                    continue;
                }
                const PXR_NS::UsdShadeInput interfaceInput = source.GetInput(sourceName);
                if (!interfaceInput || PXR_NS::UsdShadeConnectableAPI::HasConnectedSource(interfaceInput)) {
                    warnings += tr("%1: %2.%3 reads the material's interface input %4, which is connected elsewhere; it is "
                                   "left as it is.")
                                    .arg(rowName)
                                    .arg(shaderText)
                                    .arg(inputText)
                                    .arg(QString::fromStdString(kInputsPrefix + sourceName.GetString()));
                    continue;
                }
                valueAttribute = interfaceInput.GetAttr();
                valuePath = material;
            }
            const PXR_NS::SdfValueTypeName inputType = valueAttribute.GetTypeName();
            const QString inputTypeText = QString::fromStdString(inputType.GetAsToken().GetString());
            if (inputType.IsArray()) {
                warnings += tr("%1: %2.%3 is an array (%4), which the node does not edit.").arg(rowName).arg(shaderText).arg(inputText).arg(inputTypeText);
                continue;
            }
            if (isArithmeticMode(row.mode) && !isArithmetic(inputType.GetType())) {
                warnings += tr("%1: %2.%3 is a %4 input, which can only be replaced, not added to or multiplied.")
                                .arg(rowName)
                                .arg(shaderText)
                                .arg(inputText)
                                .arg(inputTypeText);
                continue;
            }
            if (row.mode == eModeSwapImage) {
                PXR_NS::TfToken shaderId;
                (void)PXR_NS::UsdShadeShader(prim).GetShaderId(&shaderId);
                if (!acceptsImageSwap(shaderId.GetString(), inputType.GetAsToken().GetString(), row.input)) {
                    warnings += tr("%1: %2.%3 is a %4 input, not a texture file, so no image can be swapped in.")
                                    .arg(rowName)
                                    .arg(shaderText)
                                    .arg(inputText)
                                    .arg(inputTypeText);
                    continue;
                }
            } else if ((rowType.GetType() != inputType.GetType()) && castTo(SchemaKnobMapper::getValue(row.description, row.value, args.time), inputType.GetType()).IsEmpty()) {
                warnings += tr("%1: %2.%3 is a %4 input, which a %5 value cannot set.")
                                .arg(rowName)
                                .arg(shaderText)
                                .arg(inputText)
                                .arg(inputTypeText)
                                .arg(QString::fromStdString(rowType.GetAsToken().GetString()));
                continue;
            }
            if (isArithmeticMode(row.mode) && !valueAttribute.HasValue()) {
                warnings += tr("%1: %2.%3 has no value to add to or multiply.").arg(rowName).arg(shaderText).arg(inputText);
                continue;
            }
            const PXR_NS::SdfPath attributePath = valuePath.AppendProperty(valueAttribute.GetName());
            std::map<PXR_NS::SdfPath, std::size_t>::const_iterator known = targetIndex.find(attributePath);
            std::size_t index;
            if (known == targetIndex.end()) {
                Target target;
                target.prim = valuePath;
                target.name = valueAttribute.GetName();
                target.type = inputType;
                target.uniform = (valueAttribute.GetVariability() == PXR_NS::SdfVariabilityUniform);
                target.upstream = valueAttribute;
                target.shader = shaderPath;
                target.shaderInput = name;
                (void)PXR_NS::UsdShadeShader(prim).GetShaderId(&target.shaderId);
                index = targets.size();
                targets.push_back(target);
                targetIndex[attributePath] = index;
            } else {
                index = known->second;
            }
            Op op;
            op.rowId = row.id;
            op.mode = row.mode;
            op.description = row.description;
            op.value = row.value;
            if (row.mode == eModeSwapImage) {
                op.image = row.image;
                imageUsed[row.image] = true;
            }
            targets[index].ops.push_back(op);
        }
    }
    // A texture file whose last row swaps an image in reads the image as it is, where the manifest
    // of its shader says how.
    for (Target& target : targets) {
        std::vector<ShaderAuthoring::ImageSetting> settings;
        if ((target.ops.back().mode != eModeSwapImage) || !ShaderAuthoring::findImageSettings(target.shaderId.GetString(), target.shaderInput.GetString().substr(kInputsPrefix.size()), &settings)) {
            continue;
        }
        const PXR_NS::UsdPrim prim = stage->GetPrimAtPath(target.shader);
        for (const ShaderAuthoring::ImageSetting& setting : settings) {
            if (!PXR_NS::SdfPath::IsValidNamespacedIdentifier(kInputsPrefix + setting.input)) {
                continue;
            }
            Setting authored;
            authored.name = PXR_NS::TfToken(kInputsPrefix + setting.input);
            const PXR_NS::UsdAttribute existing = prim ? prim.GetAttribute(authored.name) : PXR_NS::UsdAttribute();
            authored.type = existing ? existing.GetTypeName() : setting.type;
            authored.uniform = existing && (existing.GetVariability() == PXR_NS::SdfVariabilityUniform);
            authored.value = convertSetting(setting.value, authored.type.GetType());
            if (authored.value.IsEmpty()) {
                warnings += tr("%1.%2 is a %3 input, which cannot be set to read the swapped image as it is.")
                                .arg(QString::fromStdString(target.shader.GetString()))
                                .arg(QString::fromStdString(authored.name.GetString()))
                                .arg(QString::fromStdString(authored.type.GetAsToken().GetString()));
                continue;
            }
            target.settings.push_back(authored);
        }
    }
    if (warnings.size() > kMaxWarnings) {
        const int more = warnings.size() - kMaxWarnings;
        warnings = warnings.mid(0, kMaxWarnings);
        warnings += tr("%1 more warnings.").arg(more);
    }

    if (targets.empty()) {
        *outputScene = upstream;
        if (warnings.isEmpty()) {
            clearPersistentMessage(false);
        } else {
            setPersistentMessage(eMessageTypeWarning, warnings.join(QLatin1Char('\n')).toStdString());
        }

        return eStatusOK;
    }

    std::vector<bool> animated(targets.size(), false);
    bool anyAnimated = false;
    // Add and multiply read the input's values, anywhere in the stack, so the whole stack keys the
    // layer along with the Image inputs' images, which are not in it.
    ContentHasher facts;
    facts.appendU64(upstream.getContentHash());
    facts.appendU64(targets.size());
    for (std::size_t i = 0; i < targets.size(); ++i) {
        const Target& target = targets[i];
        bool readsUpstream = false;
        for (const Op& op : target.ops) {
            const bool varies = (op.mode == eModeSwapImage) ? images[op.image].varying : SceneNodeAuthoring::isAnimated(op.value);
            animated[i] = animated[i] || varies;
            readsUpstream = readsUpstream || isArithmeticMode(op.mode);
        }
        if (readsUpstream && target.upstream.ValueMightBeTimeVarying()) {
            animated[i] = true;
        }
        if (target.uniform) {
            animated[i] = false;
        }
        anyAnimated = anyAnimated || animated[i];
        facts.appendString(target.prim.GetString());
        facts.appendString(target.name.GetString());
        facts.appendString(target.shader.GetString());
        facts.appendU64(target.ops.size());
        for (const Op& op : target.ops) {
            facts.appendU64((U64)op.rowId);
        }
    }
    for (int i = 0; i < kUSDShaderTweakImageInputCount; ++i) {
        facts.appendBool(imageUsed[i]);
        if (imageUsed[i]) {
            SceneNodeAuthoring::appendLiveTextureSource(images[i], &facts);
        }
    }

    SceneLayerMemo::AuthorFunc author = [&targets, &animated, &images, &imageUsed](const SceneLayerEdit& edit,
                                                                                   std::string* error) {
        PXR_NS::UsdStageRefPtr layerStage = SceneNodeAuthoring::openLayerStage(edit, error);
        if (!layerStage) {
            if (error->empty()) {
                *error = tr("USD could not open the node's layer.").toStdString();
            }

            return false;
        }
        // Recorded in the edit so that the viewer and renderers render the images before a frame.
        std::vector<LiveTextureSource> recorded(images.size());
        for (std::size_t i = 0; i < images.size(); ++i) {
            if (imageUsed[i]) {
                recorded[i] = SceneNodeAuthoring::recordLiveTexture(edit, images[i]);
            }
        }
        // Before the rows' values, so that a row on a setting input wins over the setting.
        for (const Target& target : targets) {
            for (const Setting& setting : target.settings) {
                const PXR_NS::UsdPrim prim = layerStage->OverridePrim(target.shader);
                const PXR_NS::UsdAttribute attribute = prim ? prim.CreateAttribute(setting.name, setting.type, false,
                                                                                   setting.uniform ? PXR_NS::SdfVariabilityUniform : PXR_NS::SdfVariabilityVarying)
                                                            : PXR_NS::UsdAttribute();
                if (!attribute || !attribute.Set(setting.value)) {
                    *error = tr("USD could not author %1 on %2.")
                                 .arg(QString::fromStdString(setting.name.GetString()))
                                 .arg(QString::fromStdString(target.shader.GetString()))
                                 .toStdString();

                    return false;
                }
            }
        }
        for (std::size_t i = 0; i < targets.size(); ++i) {
            const Target& target = targets[i];
            const PXR_NS::TfType type = target.type.GetType();
            const auto valueAt = [&target, &edit, &type, &recorded](double frame) {
                PXR_NS::VtValue current;
                bool read = false;
                for (const Op& op : target.ops) {
                    if (op.mode == eModeSwapImage) {
                        const std::string uri = recorded[op.image].getUri(frame);
                        current = (type == PXR_NS::SdfValueTypeNames->String.GetType()) ? PXR_NS::VtValue(uri) : PXR_NS::VtValue(PXR_NS::SdfAssetPath(uri));
                        read = true;
                        continue;
                    }
                    const PXR_NS::VtValue operand = castTo(SchemaKnobMapper::getValue(op.description, op.value, frame), type);
                    if (op.mode == eModeReplace) {
                        current = operand;
                        read = true;
                        continue;
                    }
                    if (!read) {
                        (void)target.upstream.Get(&current, SceneNodeAuthoring::frameToTimeCode(edit, frame));
                        current = castTo(current, type);
                        read = true;
                    }
                    const PXR_NS::VtValue combined = combine(current, operand, op.mode);
                    if (!combined.IsEmpty()) {
                        current = combined;
                    }
                }

                return current;
            };
            const PXR_NS::UsdPrim prim = layerStage->OverridePrim(target.prim);
            const PXR_NS::UsdAttribute attribute = prim ? prim.CreateAttribute(target.name, target.type, false,
                                                                               target.uniform ? PXR_NS::SdfVariabilityUniform : PXR_NS::SdfVariabilityVarying)
                                                        : PXR_NS::UsdAttribute();
            if (!SceneNodeAuthoring::authorValue(attribute, edit, animated[i], valueAt)) {
                *error = tr("USD could not author %1 on %2.")
                             .arg(QString::fromStdString(target.name.GetString()))
                             .arg(QString::fromStdString(target.prim.GetString()))
                             .toStdString();

                return false;
            }
        }

        return true;
    };

    SceneLayerReads reads;
    reads.upstream = SceneLayerMemo::Key::eUpstreamReadFacts;
    reads.factsDigest = facts.finalize();
    reads.frameRange = anyAnimated;
    reads.valuesRead = true;
    reads.valuesReadUnder = layerKey;
    if (!emitSceneLayer(upstream, reads, author, outputScene, errorMessage)) {
        setPersistentMessage(eMessageTypeError, *errorMessage);

        return eStatusFailed;
    }
    // Checked on every evaluation: a live texture can fail to render while the layer stays the same.
    for (int i = 0; i < kUSDShaderTweakImageInputCount; ++i) {
        const std::string failure = imageUsed[i] ? SceneNodeAuthoring::getLiveTextureFailure(images[i], args.time) : std::string();
        if (!failure.empty()) {
            warnings += tr("Image %1: the live texture %2 shows magenta, the missing-texture colour: %3.")
                            .arg(i + 1)
                            .arg(QString::fromStdString(images[i].getUri(args.time)))
                            .arg(QString::fromStdString(failure));
        }
    }
    if (warnings.isEmpty()) {
        clearPersistentMessage(false);
    } else {
        setPersistentMessage(eMessageTypeWarning, warnings.join(QLatin1Char('\n')).toStdString());
    }

    return eStatusOK;
} // USDShaderTweak::renderScene

NATRON_NAMESPACE_EXIT
