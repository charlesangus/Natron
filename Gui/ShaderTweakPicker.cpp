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

#include "ShaderTweakPicker.h"

#include <algorithm>
#include <set>
#include <string>
#include <vector>

#include <QDialogButtonBox>
#include <QHeaderView>
#include <QLabel>
#include <QPalette>
#include <QPointer>
#include <QPushButton>
#include <QTimer>
#include <QTreeWidget>
#include <QVBoxLayout>

#include <pxr/base/gf/vec2i.h>
#include <pxr/base/gf/vec3i.h>
#include <pxr/base/gf/vec4i.h>

#include "Engine/AppInstance.h"
#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Scene/PrimSelector.h"
#include "Engine/Nodes/Scene/SceneOps.h"
#include "Engine/Nodes/Scene/SceneStage.h"
#include "Engine/Nodes/Scene/USDShaderTweak.h"
#include "Engine/Nodes/Scene/UsdIncludes.h"
#include "Engine/TimeLine.h"
#include "Gui/Gui.h"
#include "Gui/GuiAppInstance.h"
#include "Gui/SceneNodeStageSource.h"

NATRON_NAMESPACE_ENTER

namespace {
enum ItemRoleEnum {
    eItemRoleMaterial = Qt::UserRole + 1,
    eItemRoleShader,
    eItemRoleInput,
    eItemRoleType,
    eItemRoleNumbers,
    eItemRoleText,
    eItemRoleConnected,
    eItemRoleImageFile,
    // On a material the Material Pattern does not match, and everything under it.
    eItemRoleOutside
};

enum ColumnEnum {
    eColumnName = 0,
    eColumnType,
    eColumnValue,
    eColumnCount
};

// How long to wait before reading a stage an evaluation is still writing.
const int kStageBusyRetryMs = 100;

std::vector<QPointer<ShaderTweakPicker>>&
openPickers()
{
    static std::vector<QPointer<ShaderTweakPicker>> pickers;

    return pickers;
}

template <typename T>
bool
scalarNumbers(const PXR_NS::VtValue& value,
              QVariantList* numbers)
{
    if (!value.IsHolding<T>()) {
        return false;
    }
    numbers->append((double)value.UncheckedGet<T>());

    return true;
}

template <typename V>
bool
vectorNumbers(const PXR_NS::VtValue& value,
              QVariantList* numbers)
{
    if (!value.IsHolding<V>()) {
        return false;
    }
    const V& v = value.UncheckedGet<V>();
    for (std::size_t i = 0; i < V::dimension; ++i) {
        numbers->append((double)v[i]);
    }

    return true;
}

// value as the numbers or text a row's Value knob takes.
void
describeValue(const PXR_NS::VtValue& value,
              QVariantList* numbers,
              QString* text)
{
    if (value.IsHolding<std::string>()) {
        *text = QString::fromStdString(value.UncheckedGet<std::string>());
    } else if (value.IsHolding<PXR_NS::TfToken>()) {
        *text = QString::fromStdString(value.UncheckedGet<PXR_NS::TfToken>().GetString());
    } else if (value.IsHolding<PXR_NS::SdfAssetPath>()) {
        *text = QString::fromStdString(value.UncheckedGet<PXR_NS::SdfAssetPath>().GetAssetPath());
    } else if (value.IsHolding<bool>()) {
        numbers->append(value.UncheckedGet<bool>() ? 1. : 0.);
    } else {
        (void)(scalarNumbers<int>(value, numbers) || scalarNumbers<unsigned int>(value, numbers) || scalarNumbers<float>(value, numbers) || scalarNumbers<double>(value, numbers) || scalarNumbers<PXR_NS::GfHalf>(value, numbers) || vectorNumbers<PXR_NS::GfVec2f>(value, numbers) || vectorNumbers<PXR_NS::GfVec3f>(value, numbers) || vectorNumbers<PXR_NS::GfVec4f>(value, numbers) || vectorNumbers<PXR_NS::GfVec2d>(value, numbers) || vectorNumbers<PXR_NS::GfVec3d>(value, numbers) || vectorNumbers<PXR_NS::GfVec4d>(value, numbers) || vectorNumbers<PXR_NS::GfVec2h>(value, numbers) || vectorNumbers<PXR_NS::GfVec3h>(value, numbers) || vectorNumbers<PXR_NS::GfVec4h>(value, numbers) || vectorNumbers<PXR_NS::GfVec2i>(value, numbers) || vectorNumbers<PXR_NS::GfVec3i>(value, numbers) || vectorNumbers<PXR_NS::GfVec4i>(value, numbers));
    }
}

QString
valueText(const QVariantList& numbers,
          const QString& text)
{
    if (numbers.isEmpty()) {
        return text;
    }
    QStringList parts;
    for (const QVariant& number : numbers) {
        parts << QString::number(number.toDouble(), 'g', 4);
    }

    return parts.join(QString::fromUtf8(", "));
}

void
addInputs(QTreeWidgetItem* parent,
          const std::vector<PXR_NS::UsdShadeInput>& inputs,
          const QString& material,
          const QString& shader,
          const std::string& shaderId,
          PXR_NS::UsdTimeCode time,
          int* count)
{
    for (const PXR_NS::UsdShadeInput& input : inputs) {
        const QString name = QString::fromStdString(input.GetBaseName().GetString());
        const QString type = QString::fromStdString(input.GetTypeName().GetAsToken().GetString());
        PXR_NS::UsdShadeConnectableAPI source;
        PXR_NS::TfToken sourceName;
        PXR_NS::UsdShadeAttributeType sourceType;
        PXR_NS::UsdShadeInput valueInput = input;
        QString interfaceName;
        bool connected = input.GetConnectedSource(&source, &sourceName, &sourceType);
        if (connected && !shader.isEmpty() && (sourceType == PXR_NS::UsdShadeAttributeType::Input) && (QString::fromStdString(source.GetPath().GetString()) == material)) {
            const PXR_NS::UsdShadeInput interfaceInput = source.GetInput(sourceName);
            if (interfaceInput && !PXR_NS::UsdShadeConnectableAPI::HasConnectedSource(interfaceInput)) {
                valueInput = interfaceInput;
                interfaceName = QString::fromStdString(interfaceInput.GetFullName().GetString());
                connected = false;
            }
        }
        QVariantList numbers;
        QString text;
        PXR_NS::VtValue value;
        if (valueInput.Get(&value, time)) {
            describeValue(value, &numbers, &text);
        }
        QTreeWidgetItem* item = new QTreeWidgetItem(parent);
        item->setText(eColumnName, name);
        item->setText(eColumnType, type);
        item->setText(eColumnValue, connected ? ShaderTweakPicker::tr("(connected)") : valueText(numbers, text));
        item->setData(eColumnName, eItemRoleMaterial, material);
        item->setData(eColumnName, eItemRoleShader, shader);
        item->setData(eColumnName, eItemRoleInput, name);
        item->setData(eColumnName, eItemRoleType, type);
        item->setData(eColumnName, eItemRoleNumbers, numbers);
        item->setData(eColumnName, eItemRoleText, text);
        item->setData(eColumnName, eItemRoleConnected, connected);
        item->setData(eColumnName, eItemRoleImageFile, USDShaderTweak::acceptsImageSwap(shaderId, type.toStdString(), name.toStdString()));
        if (connected) {
            item->setToolTip(eColumnName, ShaderTweakPicker::tr("Connected to another shader's output, which overrides its value."));
        } else if (!interfaceName.isEmpty()) {
            item->setToolTip(eColumnName, ShaderTweakPicker::tr("Reads the material's interface input %1, which a row on this input edits.").arg(interfaceName));
        }
        ++*count;
    }
}
// Greys item and everything under it, for a material the Material Pattern does not match.
void
markOutside(QTreeWidgetItem* item,
            const QBrush& grey,
            const QString& tip)
{
    item->setData(eColumnName, eItemRoleOutside, true);
    for (int column = 0; column < eColumnCount; ++column) {
        item->setForeground(column, grey);
        const QString own = item->toolTip(column);
        item->setToolTip(column, own.isEmpty() ? tip : own + QLatin1Char('\n') + tip);
    }
    for (int i = 0; i < item->childCount(); ++i) {
        markOutside(item->child(i), grey, tip);
    }
}
} // anonymous namespace

struct ShaderTweakPicker::Implementation {
    NodeWPtr node;
    double time = 0.;
    QLabel* status = nullptr;
    QTreeWidget* tree = nullptr;
    QDialogButtonBox* buttons = nullptr;
    // One per Image input of the node, for a texture file input.
    std::vector<QPushButton*> swaps;
    std::shared_ptr<SceneNodeStageSource> source;
    bool filled = false;
    // What the status line says once the tree is filled.
    QString pickStatus;
    // The input outside the Material Pattern whose add was warned about: adding it again adds it.
    const QTreeWidgetItem* warned = nullptr;
};

ShaderTweakPicker*
ShaderTweakPicker::open(const NodePtr& node)
{
    std::vector<QPointer<ShaderTweakPicker>>& pickers = openPickers();
    pickers.erase(std::remove_if(pickers.begin(), pickers.end(), [](const QPointer<ShaderTweakPicker>& p) { return p.isNull(); }),
                  pickers.end());
    for (const QPointer<ShaderTweakPicker>& p : pickers) {
        if (p->getNode() == node) {
            p->show();
            p->raise();
            p->activateWindow();

            return p.data();
        }
    }
    QWidget* parent = nullptr;
    AppInstancePtr app = node ? node->getApp() : AppInstancePtr();
    if (GuiAppInstancePtr guiApp = std::dynamic_pointer_cast<GuiAppInstance>(app)) {
        parent = guiApp->getGui();
    }
    TimeLinePtr timeline = app ? app->getTimeLine() : TimeLinePtr();
    const double time = timeline ? timeline->currentFrame() : 0.;
    ShaderTweakPicker* picker = new ShaderTweakPicker(node, time, parent);
    picker->setAttribute(Qt::WA_DeleteOnClose);
    pickers.push_back(picker);
    picker->show();

    return picker;
}

ShaderTweakPicker::ShaderTweakPicker(const NodePtr& node,
                                     double time,
                                     QWidget* parent)
    : QDialog(parent)
    , _imp(new Implementation)
{
    _imp->node = node;
    _imp->time = time;
    const NodePtr sceneNode = node ? node->getInput(0) : NodePtr();

    setObjectName(QString::fromUtf8("shaderTweakPicker"));
    setWindowTitle(tr("Pick Shader Input"));
    setProperty("natronPickerSynced", false);
    setProperty("natronPickerInputCount", 0);
    resize(640, 480);

    QVBoxLayout* layout = new QVBoxLayout(this);
    _imp->status = new QLabel(this);
    _imp->status->setObjectName(QString::fromUtf8("shaderTweakPickerStatus"));
    _imp->status->setWordWrap(true);
    layout->addWidget(_imp->status);

    _imp->tree = new QTreeWidget(this);
    _imp->tree->setObjectName(QString::fromUtf8("shaderTweakPickerTree"));
    _imp->tree->setColumnCount(eColumnCount);
    _imp->tree->setHeaderLabels(QStringList() << tr("Name") << tr("Type") << tr("Value"));
    _imp->tree->setSelectionMode(QAbstractItemView::SingleSelection);
    _imp->tree->header()->setSectionResizeMode(eColumnName, QHeaderView::Stretch);
    layout->addWidget(_imp->tree);

    _imp->buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, this);
    _imp->buttons->setObjectName(QString::fromUtf8("shaderTweakPickerButtons"));
    _imp->buttons->button(QDialogButtonBox::Ok)->setText(tr("Add Tweak"));
    for (int image = 1; image <= kUSDShaderTweakImageInputCount; ++image) {
        QPushButton* swap = _imp->buttons->addButton(tr("Swap With Image %1").arg(image), QDialogButtonBox::ActionRole);
        swap->setObjectName(QString::fromUtf8("shaderTweakPickerSwap%1").arg(image));
        const NodePtr source = node ? node->getInput(kUSDShaderTweakInputScene + image) : NodePtr();
        swap->setToolTip(source ? tr("Adds a row that points the texture file at the image of %1, on Image %2.").arg(QString::fromStdString(source->getLabel())).arg(image)
                                : tr("Adds a row that points the texture file at the image on Image %1, which nothing is connected to yet.").arg(image));
        QObject::connect(swap, &QPushButton::clicked, this, [this, image]() { onSwap(image); });
        _imp->swaps.push_back(swap);
    }
    layout->addWidget(_imp->buttons);

    QObject::connect(_imp->buttons, &QDialogButtonBox::accepted, this, [this]() { onAccepted(); });
    QObject::connect(_imp->buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
    QObject::connect(_imp->tree, &QTreeWidget::itemSelectionChanged, this, [this]() {
        if (_imp->warned) {
            _imp->warned = nullptr;
            _imp->status->setText(_imp->pickStatus);
        }
        updateButtons();
    });
    QObject::connect(_imp->tree, &QTreeWidget::itemDoubleClicked, this, [this](QTreeWidgetItem* item, int) {
        if (item && item->data(eColumnName, eItemRoleInput).isValid()) {
            onAccepted();
        }
    });

    if (sceneNode) {
        _imp->status->setText(tr("Reading the scene of %1...").arg(QString::fromStdString(sceneNode->getLabel())));
        QPointer<ShaderTweakPicker> self(this);
        _imp->source = std::make_shared<SceneNodeStageSource>(sceneNode, this, [self](bool ok, const QString& error) {
            if (self) {
                self->onSynced(ok, error);
            } }, false);
        _imp->source->request(time);
    } else {
        _imp->status->setText(tr("The node's input is not connected, so there are no materials to pick from."));
    }
    updateButtons();
}

ShaderTweakPicker::~ShaderTweakPicker()
{
    if (_imp->source) {
        _imp->source->stop();
    }
}

NodePtr
ShaderTweakPicker::getNode() const
{
    return _imp->node.lock();
}

void
ShaderTweakPicker::onSynced(bool ok,
                            const QString& error)
{
    if (!ok) {
        _imp->status->setText(error);
        setProperty("natronPickerSynced", true);
        updateButtons();

        return;
    }
    fill();
}

void
ShaderTweakPicker::fill()
{
    if (!_imp->source) {
        return;
    }
    int materials = 0;
    int inputs = 0;
    int outside = 0;
    const PXR_NS::UsdTimeCode time(_imp->time);
    _imp->tree->clear();
    _imp->warned = nullptr;
    const std::string pattern = getPattern();
    const QBrush grey = palette().brush(QPalette::Disabled, QPalette::Text);
    const QString outsideTip = tr("Outside the Material Pattern: a row for it does not reach it.");
    const bool read = _imp->source->tryReadStage([&](const SceneStage* stage) {
        const PXR_NS::UsdStageRefPtr usdStage = stage ? stage->getStage() : PXR_NS::UsdStageRefPtr();
        if (!usdStage) {
            return;
        }
        // Left unmarked when the pattern is blank, as picking then fills it, or does not parse.
        std::set<PXR_NS::SdfPath> matched;
        std::vector<PXR_NS::SdfPath> matchedPaths;
        std::string patternError;
        const bool marking = !PrimSelector::isBlank(pattern) && SceneOps::selectPrims(usdStage, pattern, &matchedPaths, &patternError, true);
        matched.insert(matchedPaths.begin(), matchedPaths.end());
        for (const PXR_NS::UsdPrim& prim : usdStage->Traverse()) {
            if (!prim.IsA<PXR_NS::UsdShadeMaterial>()) {
                continue;
            }
            const QString material = QString::fromStdString(prim.GetPath().GetString());
            QTreeWidgetItem* materialItem = new QTreeWidgetItem(_imp->tree);
            materialItem->setText(eColumnName, material);
            materialItem->setText(eColumnType, tr("Material"));
            materialItem->setFlags(materialItem->flags() & ~Qt::ItemIsSelectable);
            ++materials;
            addInputs(materialItem, PXR_NS::UsdShadeMaterial(prim).GetInputs(), material, QString(), std::string(), time, &inputs);

            const PXR_NS::UsdPrimRange range(prim);
            for (PXR_NS::UsdPrimRange::const_iterator it = range.begin(); it != range.end(); ++it) {
                if (*it == prim) {
                    continue;
                }
                // A material inside this one is listed on its own.
                if (it->IsA<PXR_NS::UsdShadeMaterial>()) {
                    it.PruneChildren();
                    continue;
                }
                if (!it->IsA<PXR_NS::UsdShadeShader>()) {
                    continue;
                }
                const QString shader = QString::fromStdString(it->GetPath().MakeRelativePath(prim.GetPath()).GetString());
                QTreeWidgetItem* shaderItem = new QTreeWidgetItem(materialItem);
                shaderItem->setText(eColumnName, shader);
                PXR_NS::TfToken shaderId;
                (void)PXR_NS::UsdShadeShader(*it).GetShaderId(&shaderId);
                shaderItem->setText(eColumnType, shaderId.IsEmpty() ? tr("Shader") : QString::fromStdString(shaderId.GetString()));
                shaderItem->setFlags(shaderItem->flags() & ~Qt::ItemIsSelectable);
                addInputs(shaderItem, PXR_NS::UsdShadeShader(*it).GetInputs(), material, shader, shaderId.GetString(), time, &inputs);
            }
            if (marking && !matched.count(prim.GetPath())) {
                markOutside(materialItem, grey, outsideTip);
                ++outside;
            }
        }
    });
    if (!read) {
        QPointer<ShaderTweakPicker> self(this);
        QTimer::singleShot(kStageBusyRetryMs, this, [self]() {
            if (self) {
                self->fill();
            }
        });

        return;
    }
    _imp->tree->expandAll();
    for (int i = 0; i < eColumnCount; ++i) {
        _imp->tree->resizeColumnToContents(i);
    }
    if (materials == 0) {
        _imp->pickStatus = tr("The input scene has no materials outside unloaded payloads.");
    } else if (outside == 0) {
        _imp->pickStatus = tr("Pick the input to tweak: %1 materials, %2 inputs.").arg(materials).arg(inputs);
    } else {
        _imp->pickStatus = tr("Pick the input to tweak: %1 materials, %2 inputs. %3 of the materials, greyed, are outside "
                              "the Material Pattern.")
                               .arg(materials)
                               .arg(inputs)
                               .arg(outside);
    }
    _imp->status->setText(_imp->pickStatus);
    setProperty("natronPickerOutsideCount", outside);
    _imp->filled = true;
    setProperty("natronPickerInputCount", inputs);
    setProperty("natronPickerSynced", true);
    updateButtons();
} // ShaderTweakPicker::fill

void
ShaderTweakPicker::updateButtons()
{
    const QList<QTreeWidgetItem*> selected = _imp->tree->selectedItems();
    const bool picked = !selected.isEmpty() && selected.front()->data(eColumnName, eItemRoleInput).isValid();
    const bool textureFile = picked && selected.front()->data(eColumnName, eItemRoleImageFile).toBool();

    _imp->buttons->button(QDialogButtonBox::Ok)->setEnabled(picked);
    for (QPushButton* swap : _imp->swaps) {
        swap->setEnabled(textureFile);
    }
}

void
ShaderTweakPicker::onSwap(int image)
{
    const QList<QTreeWidgetItem*> selected = _imp->tree->selectedItems();
    if (selected.isEmpty() || !selected.front()->data(eColumnName, eItemRoleImageFile).toBool()) {
        return;
    }
    const QTreeWidgetItem* item = selected.front();
    if (!confirmOutside(item)) {
        return;
    }
    NodePtr node = _imp->node.lock();
    std::shared_ptr<USDShaderTweak> effect = node ? std::dynamic_pointer_cast<USDShaderTweak>(node->getEffectInstance()) : std::shared_ptr<USDShaderTweak>();
    if (!effect) {
        reject();

        return;
    }
    const int id = effect->addImageSwap(item->data(eColumnName, eItemRoleShader).toString().toStdString(),
                                        item->data(eColumnName, eItemRoleInput).toString().toStdString(),
                                        image);
    effect->pushAddTweakUndo(id);
    setPatternIfBlank(item);
    setProperty("natronPickerAddedRow", id);
    accept();
}

std::string
ShaderTweakPicker::getPattern() const
{
    NodePtr node = _imp->node.lock();
    KnobStringPtr pattern = node ? std::dynamic_pointer_cast<KnobString>(node->getKnobByName(kUSDShaderTweakParamMaterialPattern)) : KnobStringPtr();

    return pattern ? pattern->getValue() : std::string();
}

bool
ShaderTweakPicker::confirmOutside(const QTreeWidgetItem* item)
{
    if (!item->data(eColumnName, eItemRoleOutside).toBool() || PrimSelector::isBlank(getPattern()) || (_imp->warned == item)) {
        return true;
    }
    _imp->warned = item;
    _imp->status->setText(tr("%1 is outside the Material Pattern, so a row for it would not reach it. Widen the pattern, or "
                             "add the row again to add it anyway.")
                              .arg(item->data(eColumnName, eItemRoleMaterial).toString()));
    setProperty("natronPickerOutsideWarned", true);

    return false;
}

void
ShaderTweakPicker::setPatternIfBlank(const QTreeWidgetItem* item)
{
    NodePtr node = _imp->node.lock();
    KnobStringPtr pattern = node ? std::dynamic_pointer_cast<KnobString>(node->getKnobByName(kUSDShaderTweakParamMaterialPattern)) : KnobStringPtr();
    if (pattern && PrimSelector::isBlank(pattern->getValue())) {
        pattern->setValue(item->data(eColumnName, eItemRoleMaterial).toString().toStdString());
    }
}

void
ShaderTweakPicker::onAccepted()
{
    const QList<QTreeWidgetItem*> selected = _imp->tree->selectedItems();
    if (selected.isEmpty() || !selected.front()->data(eColumnName, eItemRoleInput).isValid()) {
        return;
    }
    const QTreeWidgetItem* item = selected.front();
    if (!confirmOutside(item)) {
        return;
    }
    NodePtr node = _imp->node.lock();
    std::shared_ptr<USDShaderTweak> effect = node ? std::dynamic_pointer_cast<USDShaderTweak>(node->getEffectInstance()) : std::shared_ptr<USDShaderTweak>();
    if (!effect) {
        reject();

        return;
    }
    std::vector<double> numbers;
    for (const QVariant& number : item->data(eColumnName, eItemRoleNumbers).toList()) {
        numbers.push_back(number.toDouble());
    }
    const int id = effect->addTweak(item->data(eColumnName, eItemRoleShader).toString().toStdString(),
                                    item->data(eColumnName, eItemRoleInput).toString().toStdString(),
                                    item->data(eColumnName, eItemRoleType).toString().toStdString(),
                                    numbers,
                                    item->data(eColumnName, eItemRoleText).toString().toStdString());
    effect->pushAddTweakUndo(id);
    setPatternIfBlank(item);
    setProperty("natronPickerAddedRow", id);
    accept();
}

NATRON_NAMESPACE_EXIT
