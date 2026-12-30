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

#include "ColorTrackballTarget.h"

#include <algorithm>
#include <cstddef>
#include <list>
#include <memory>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QCoreApplication>
#include <QEvent>
#include <QPointer>
#include <QScrollArea>
#include <QVariant>
#include <QWidget>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Engine/EditModeKind.h"
#include "Engine/EffectInstance.h"
#include "Engine/Knob.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Color/ColorCorrect.h"
#include "Engine/Nodes/Color/Grade.h"

#include "Gui/ColorEditModeHook.h"
#include "Gui/DockablePanel.h"
#include "Gui/EditModeController.h"
#include "Gui/EditModeTarget.h"
#include "Gui/Gui.h"
#include "Gui/KnobEditMode.h"
#include "Gui/KnobGuiColor.h"
#include "Gui/KnobGuiContainerHelper.h"
#include "Gui/KnobGuiValue.h"
#include "Gui/NodeGui.h"
#include "Gui/NodeSettingsPanel.h"
#include "Gui/TransformGroupEditModeTarget.h"
#include "Gui/ValueKnobEditModeTarget.h"

NATRON_NAMESPACE_ENTER

const char*
colorKnobTouchTagPropertyName()
{
    return "_natronColorKnobTouchTag";
}

const char*
editModeKnobTouchTagPropertyName()
{
    return "_natronEditModeKnobTouchTag";
}

namespace {
int
findKnobIndex(const std::vector<ColorKnobInfo>& knobs,
              const std::string& scriptName)
{
    for (std::size_t i = 0; i < knobs.size(); ++i) {
        if (knobs[i].scriptName == scriptName) {
            return (int)i;
        }
    }

    return -1;
}
} // namespace

int
pickTargetIndex(const std::string& pluginID,
                const std::vector<ColorKnobInfo>& knobs,
                int lastTouchedIndex)
{
    if ((lastTouchedIndex >= 0) && (lastTouchedIndex < (int)knobs.size())) {
        const ColorKnobInfo& touched = knobs[lastTouchedIndex];

        if (touched.visible && touched.enabled) {
            return lastTouchedIndex;
        }
    }

    if (pluginID == PLUGINID_NATRON_GRADE) {
        int idx = findKnobIndex(knobs, kGradeParamGain);

        if ((idx >= 0) && knobs[idx].visible && knobs[idx].enabled) {
            return idx;
        }
    } else if (pluginID == PLUGINID_NATRON_COLORCORRECT) {
        int idx = findKnobIndex(knobs, std::string(kColorCorrectGroupMaster) + kColorCorrectParamGain);

        if ((idx >= 0) && knobs[idx].visible && knobs[idx].enabled) {
            return idx;
        }
    }

    for (std::size_t i = 0; i < knobs.size(); ++i) {
        if (knobs[i].visible && knobs[i].enabled) {
            return (int)i;
        }
    }

    return -1;
} // pickTargetIndex

std::vector<KnobGuiColor*>
orderedColorKnobs(DockablePanel* panel)
{
    std::vector<KnobGuiColor*> result;

    if (!panel) {
        return result;
    }

    const KnobsGuiMapping& mapping = panel->getKnobsMapping();

    for (KnobsGuiMapping::const_iterator it = mapping.begin(); it != mapping.end(); ++it) {
        KnobGuiColor* colorGui = dynamic_cast<KnobGuiColor*>(it->second.get());

        if (!colorGui || !colorGui->hasAdjustPanel()) {
            // No adjustment panel means a simplified or viewer colour knob, which keeps the
            // old popup and is never a trackball target.
            continue;
        }
        result.push_back(colorGui);
    }

    return result;
}

NodeSettingsPanel*
topmostNodePanel(Gui* gui)
{
    if (!gui) {
        return 0;
    }

    const std::list<DockablePanel*>& panels = gui->getVisiblePanels();

    for (std::list<DockablePanel*>::const_iterator it = panels.begin(); it != panels.end(); ++it) {
        if ((*it)->isFloating()) {
            continue;
        }

        NodeSettingsPanel* nodePanel = dynamic_cast<NodeSettingsPanel*>(*it);

        if (nodePanel) {
            return nodePanel;
        }
    }

    return 0;
}

namespace {
std::vector<EditModeKnobSelection*>&
liveSelections()
{
    static std::vector<EditModeKnobSelection*> selections;

    return selections;
}
} // namespace

EditModeKnobSelection::EditModeKnobSelection(QObject* parent)
    : QObject(parent)
    , _selected()
    , _connections()
{
    liveSelections().push_back(this);
}

EditModeKnobSelection::~EditModeKnobSelection()
{
    std::vector<EditModeKnobSelection*>& selections = liveSelections();

    selections.erase(std::remove(selections.begin(), selections.end(), this), selections.end());
    disconnectSelected();
}

bool
EditModeKnobSelection::canSelect(KnobGui* knobGui)
{
    if (!knobGui || knobGui->isViewerUIKnob() || !isEditModeKnobIgnoringFolds(knobGui)) {
        return false;
    }

    KnobGuiContainerI* container = knobGui->getContainer();

    if (!container) {
        return false;
    }

    QWidget* widget = container->getContainerWidget();

    if (widget && widget->isHidden()) {
        return false;
    }

    // Preferences and project settings build the same rows, but Edit Mode never targets them.
    if (dynamic_cast<KnobGuiContainerHelper*>(container) && !dynamic_cast<NodeSettingsPanel*>(container)) {
        return false;
    }

    DockablePanel* panel = dynamic_cast<DockablePanel*>(container);

    return !panel || !panel->isClosed();
}

void
EditModeKnobSelection::disconnectSelected()
{
    for (std::size_t i = 0; i < _connections.size(); ++i) {
        QObject::disconnect(_connections[i]);
    }
    _connections.clear();
}

bool
EditModeKnobSelection::selectKnob(KnobGui* knobGui)
{
    if (!canSelect(knobGui)) {
        return false;
    }

    KnobGuiPtr owner = knobGui->weak_from_this().lock();

    if (!owner) {
        return false;
    }
    if (_selected.lock() == owner) {
        return true;
    }
    if (KnobGuiPtr previous = _selected.lock()) {
        previous->setEditModeSelected(false);
    }
    disconnectSelected();
    _selected = owner;
    owner->setEditModeSelected(true);

    _connections.push_back(QObject::connect(knobGui, &QObject::destroyed, this, [this]() {
        clear();
    }));

    KnobIPtr knob = knobGui->getKnob();
    KnobSignalSlotHandlerPtr handler = knob ? knob->getSignalSlotHandler() : KnobSignalSlotHandlerPtr();

    if (handler) {
        _connections.push_back(QObject::connect(handler.get(), &KnobSignalSlotHandler::secretChanged, this, [this]() {
            revalidate();
        }));
        _connections.push_back(QObject::connect(handler.get(), &KnobSignalSlotHandler::enabledChanged, this, [this]() {
            revalidate();
        }));
    }
    if (DockablePanel* panel = dynamic_cast<DockablePanel*>(knobGui->getContainer())) {
        _connections.push_back(QObject::connect(panel, &DockablePanel::closeChanged, this, [this](bool) {
            revalidate();
        }));
    }
    Q_EMIT selectionChanged();

    return true;
} // EditModeKnobSelection::selectKnob

void
EditModeKnobSelection::clear()
{
    const bool had = !_selected.expired() || !_connections.empty();

    if (KnobGuiPtr previous = _selected.lock()) {
        previous->setEditModeSelected(false);
    }
    disconnectSelected();
    _selected.reset();
    if (had) {
        Q_EMIT selectionChanged();
    }
}

void
EditModeKnobSelection::revalidate()
{
    KnobGuiPtr selected = _selected.lock();

    if (!selected || !canSelect(selected.get())) {
        clear();
    }
}

KnobGui*
EditModeKnobSelection::selectedKnob()
{
    revalidate();

    return _selected.lock().get();
}

bool
EditModeKnobSelection::handleLabelClick(KnobGui* knobGui,
                                        bool panelInKnobEditMode,
                                        bool keepSelected)
{
    if (panelInKnobEditMode) {
        return false;
    }

    KnobGuiPtr selected = _selected.lock();

    if (!keepSelected && knobGui && selected && (selected.get() == knobGui)) {
        clear();

        return false;
    }

    return selectKnob(knobGui);
}

void
EditModeKnobSelection::handleFieldEdit(KnobGui* knobGui,
                                       bool panelInKnobEditMode)
{
    if (!knobGui || panelInKnobEditMode) {
        return;
    }

    KnobGuiPtr selected = _selected.lock();

    if (selected && (selected->getKnob() != knobGui->getKnob()) && isEditModeKnobIgnoringFolds(knobGui)) {
        clear();
    }
}

void
EditModeKnobSelection::handleUserEdit(KnobGui* knobGui)
{
    if (!knobGui || knobGui->isViewerUIKnob()) {
        return;
    }

    Gui* gui = knobGui->getGui();
    EditModeController* controller = EditModeController::existingFor(gui);

    if (controller && controller->isEngaged()) {
        return;
    }

    const bool panelInKnobEditMode = isKnobPanelInKnobEditMode(knobGui);
    const std::vector<EditModeKnobSelection*>& selections = liveSelections();

    for (std::size_t i = 0; i < selections.size(); ++i) {
        KnobGuiPtr selected = selections[i]->_selected.lock();

        if (selected && (selected->getGui() == gui)) {
            selections[i]->handleFieldEdit(knobGui, panelInKnobEditMode);
        }
    }
}

void
EditModeKnobSelection::handlePanelOpened(KnobGuiContainerI* opened)
{
    KnobGuiPtr selected = _selected.lock();

    if (selected && (selected->getContainer() != opened)) {
        clear();
    }
}

void
EditModeKnobSelection::handlePanelOpened(Gui* gui,
                                         DockablePanel* opened)
{
    NodeSettingsPanel* nodePanel = dynamic_cast<NodeSettingsPanel*>(opened);

    if (!gui || !nodePanel) {
        return;
    }

    const std::vector<EditModeKnobSelection*> selections = liveSelections();

    for (std::size_t i = 0; i < selections.size(); ++i) {
        KnobGuiPtr selected = selections[i]->_selected.lock();

        if (selected && (selected->getGui() == gui)) {
            selections[i]->handlePanelOpened(nodePanel);
        }
    }
}

bool
isKnobPanelInKnobEditMode(KnobGui* knobGui)
{
    DockablePanel* panel = knobGui ? dynamic_cast<DockablePanel*>(knobGui->getContainer()) : 0;
    KnobEditMode* editor = panel ? panel->getKnobEditMode() : 0;

    return editor && editor->isActive();
}

ColorKnobTouchTracker::ColorKnobTouchTracker(Gui* gui)
    : QObject(0)
    , _gui(gui)
    , _selection()
    , _lastTouched()
{
    QCoreApplication* app = QCoreApplication::instance();

    if (app) {
        app->installEventFilter(this);
    }
}

ColorKnobTouchTracker::~ColorKnobTouchTracker()
{
    QCoreApplication* app = QCoreApplication::instance();

    if (app) {
        app->removeEventFilter(this);
    }
}

namespace {
std::map<Gui*, ColorKnobTouchTracker*>&
colorKnobTouchTrackers()
{
    static std::map<Gui*, ColorKnobTouchTracker*> trackers;

    return trackers;
}
} // namespace

ColorKnobTouchTracker*
ColorKnobTouchTracker::instanceFor(Gui* gui)
{
    if (!gui) {
        return 0;
    }

    std::map<Gui*, ColorKnobTouchTracker*>& trackers = colorKnobTouchTrackers();
    std::map<Gui*, ColorKnobTouchTracker*>::iterator it = trackers.find(gui);

    if (it != trackers.end()) {
        return it->second;
    }

    ColorKnobTouchTracker* tracker = new ColorKnobTouchTracker(gui);

    trackers[gui] = tracker;
    // The map is keyed on the Gui's address, so the entry must go when that address can be
    // reused; connecting to its own destroyed() signal needs no change to Gui itself.
    QObject::connect(gui, &QObject::destroyed, [gui]() {
        std::map<Gui*, ColorKnobTouchTracker*>& trackers = colorKnobTouchTrackers();
        std::map<Gui*, ColorKnobTouchTracker*>::iterator it = trackers.find(gui);

        if (it != trackers.end()) {
            delete it->second;
            trackers.erase(it);
        }
    });

    return tracker;
}

namespace {
void
recordTouch(std::map<KnobGuiContainerI*, KnobGuiWPtr>* touched,
            KnobGuiContainerI* panel,
            const KnobGuiPtr& owner)
{
    // An entry whose knob is gone belongs to a closed panel, whose address a new one may reuse.
    for (std::map<KnobGuiContainerI*, KnobGuiWPtr>::iterator it = touched->begin(); it != touched->end();) {
        if (it->second.expired()) {
            it = touched->erase(it);
        } else {
            ++it;
        }
    }
    (*touched)[panel] = owner;
}

KnobGui*
recalledTouch(std::map<KnobGuiContainerI*, KnobGuiWPtr>* touched,
              KnobGuiContainerI* panel)
{
    std::map<KnobGuiContainerI*, KnobGuiWPtr>::iterator it = touched->find(panel);

    if (it == touched->end()) {
        return 0;
    }

    KnobGuiPtr locked = it->second.lock();

    if (!locked) {
        touched->erase(it);

        return 0;
    }

    return locked.get();
}
} // namespace

void
ColorKnobTouchTracker::touch(KnobGui* knobGui)
{
    if (!knobGui) {
        return;
    }

    KnobGuiContainerI* panel = knobGui->getContainer();
    // Empty while the knob's GUI is being torn down, which a late event can still land in.
    KnobGuiPtr owner = knobGui->weak_from_this().lock();

    if (!panel || !owner) {
        return;
    }
    recordTouch(&_lastTouchedAnyKind, panel, owner);
    if (dynamic_cast<KnobGuiColor*>(knobGui)) {
        recordTouch(&_lastTouched, panel, owner);
    }
}

KnobGui*
ColorKnobTouchTracker::lastTouched(KnobGuiContainerI* panel)
{
    return recalledTouch(&_lastTouched, panel);
}

KnobGui*
ColorKnobTouchTracker::lastTouchedAnyKind(KnobGuiContainerI* panel)
{
    return recalledTouch(&_lastTouchedAnyKind, panel);
}

bool
ColorKnobTouchTracker::eventFilter(QObject* watched,
                                   QEvent* event)
{
    QEvent::Type t = event->type();

    if ((t == QEvent::MouseButtonPress) || (t == QEvent::Wheel) || (t == QEvent::FocusIn)) {
        if (KnobGui* owner = editModeKnobAt(qobject_cast<QWidget*>(watched))) {
            touch(owner);
        }
    }

    return QObject::eventFilter(watched, event);
}

KnobGuiColor*
resolveColorTrackballTarget(Gui* gui)
{
    NodeSettingsPanel* panel = topmostNodePanel(gui);

    if (!panel) {
        return 0;
    }

    std::vector<KnobGuiColor*> knobGuis = orderedColorKnobs(panel);

    if (knobGuis.empty()) {
        return 0;
    }

    std::vector<ColorKnobInfo> infos;

    infos.reserve(knobGuis.size());
    for (std::size_t i = 0; i < knobGuis.size(); ++i) {
        KnobIPtr knob = knobGuis[i]->getKnob();
        ColorKnobInfo info;

        info.scriptName = knob ? knob->getName() : std::string();
        info.enabled = knob && knob->isEnabled(0);
        info.visible = knobGuis[i] && !knobGuis[i]->isSecretRecursive();
        infos.push_back(info);
    }

    int lastTouchedIndex = -1;
    ColorKnobTouchTracker* tracker = ColorKnobTouchTracker::instanceFor(gui);

    if (tracker) {
        KnobGui* touched = tracker->lastTouched(panel);

        for (std::size_t i = 0; i < knobGuis.size(); ++i) {
            if (static_cast<KnobGui*>(knobGuis[i]) == touched) {
                lastTouchedIndex = (int)i;
                break;
            }
        }
    }

    std::string pluginID;
    NodeGuiPtr nodeGui = panel->getNode();
    NodePtr node = nodeGui ? nodeGui->getNode() : NodePtr();

    if (node) {
        pluginID = node->getPluginID();
    }

    int idx = pickTargetIndex(pluginID, infos, lastTouchedIndex);

    return (idx >= 0) ? knobGuis[idx] : 0;
} // resolveColorTrackballTarget

void
revealKnobInPanel(DockablePanel* panel,
                  const KnobIPtr& knob)
{
    if (!panel || !knob) {
        return;
    }

    KnobPagePtr page = knob->getTopLevelPage();
    KnobPageGuiPtr currentPage = panel->getCurrentPage();

    if (page && (!currentPage || (currentPage->pageKnob.lock() != page))) {
        panel->setPageActiveIndex(page);
    }
    for (KnobIPtr parent = knob->getParentKnob(); parent; parent = parent->getParentKnob()) {
        KnobGroupPtr group = std::dynamic_pointer_cast<KnobGroup>(parent);

        if (!group || group->isTab() || group->getValue()) {
            continue;
        }
        // Not UserEdited: that reason is the one change KnobGui does not mirror back into the
        // group's own widget, which is what actually lays the children out.
        group->setValue(true, ViewSpec::all(), 0, eValueChangedReasonNatronGuiEdited, 0);
    }
    if (KnobGuiPtr knobGui = panel->getKnobGui(knob)) {
        knobGui->ensureRowBuilt();
    }
} // revealKnobInPanel

void
scrollWidgetIntoView(QWidget* widget)
{
    if (!widget) {
        return;
    }
    for (QWidget* w = widget->parentWidget(); w; w = w->parentWidget()) {
        if (QScrollArea* scrollArea = qobject_cast<QScrollArea*>(w)) {
            scrollArea->ensureWidgetVisible(widget);
            break;
        }
    }
}

namespace {
bool
isEditModeKnobOfEligibleKind(KnobGui* knobGui)
{
    KnobIPtr knob = knobGui->getKnob();

    if (ColorEditModeHookProvider* provider = dynamic_cast<ColorEditModeHookProvider*>(knobGui)) {
        return knob && knob->isEnabled(0) && bool(provider->makeColorEditModeHook());
    }
    if (!isEditModeKnobEditable(knob)) {
        return false;
    }
    if (KnobGuiColor* color = dynamic_cast<KnobGuiColor*>(knobGui)) {
        return color->hasAdjustPanel();
    }
    if (!dynamic_cast<KnobGuiValue*>(knobGui)) {
        return false;
    }

    const EditModeKindEnum kind = classifyEditModeKind(knob);

    return (kind != eEditModeKindIneligible) && (kind != eEditModeKindColor);
}
} // namespace

bool
isEditModeKnob(KnobGui* knobGui)
{
    return knobGui && !knobGui->isSecretRecursive() && isEditModeKnobOfEligibleKind(knobGui);
}

bool
isEditModeKnobIgnoringFolds(KnobGui* knobGui)
{
    KnobIPtr knob = knobGui ? knobGui->getKnob() : KnobIPtr();

    return knob && !knob->getIsSecretRecursive() && isEditModeKnobOfEligibleKind(knobGui);
}

std::vector<KnobGui*>
restrictToPageOf(const std::vector<KnobGui*>& knobs,
                 KnobGui* reference)
{
    KnobIPtr referenceKnob = reference ? reference->getKnob() : KnobIPtr();
    KnobPagePtr referencePage = referenceKnob ? referenceKnob->getTopLevelPage() : KnobPagePtr();
    std::vector<KnobGui*> result;

    for (std::size_t i = 0; i < knobs.size(); ++i) {
        KnobIPtr knob = knobs[i]->getKnob();
        KnobPagePtr page = knob ? knob->getTopLevelPage() : KnobPagePtr();

        if (page == referencePage) {
            result.push_back(knobs[i]);
        }
    }

    return result;
}

std::vector<KnobGui*>
orderedEditModeKnobs(DockablePanel* panel,
                     KnobGui* samePageAs)
{
    std::vector<KnobGui*> result;

    if (!panel) {
        return result;
    }

    const KnobsGuiMapping& mapping = panel->getKnobsMapping();

    for (KnobsGuiMapping::const_iterator it = mapping.begin(); it != mapping.end(); ++it) {
        KnobGui* knobGui = it->second.get();

        if (isEditModeKnob(knobGui)) {
            result.push_back(knobGui);
        }
    }

    return samePageAs ? restrictToPageOf(result, samePageAs) : result;
}

std::shared_ptr<EditModeTarget>
makeEditModeTarget(KnobGui* knobGui)
{
    KnobGuiPtr owner = knobGui ? knobGui->weak_from_this().lock() : KnobGuiPtr();

    if (!owner) {
        return std::shared_ptr<EditModeTarget>();
    }
    if (ColorEditModeHookProvider* provider = dynamic_cast<ColorEditModeHookProvider*>(owner.get())) {
        std::shared_ptr<ColorEditModeHook> hook = provider->makeColorEditModeHook();

        return hook ? std::make_shared<ColorEditModeTarget>(hook) : std::shared_ptr<EditModeTarget>();
    }
    if (KnobGuiColorPtr color = std::dynamic_pointer_cast<KnobGuiColor>(owner)) {
        if (!color->hasAdjustPanel()) {
            return std::shared_ptr<EditModeTarget>();
        }

        return std::make_shared<ColorEditModeTarget>(color);
    }

    KnobIPtr knob = owner->getKnob();

    if (!knob || !dynamic_cast<KnobGuiValue*>(knobGui)) {
        return std::shared_ptr<EditModeTarget>();
    }

    const EditModeKindEnum kind = classifyEditModeKind(knob);

    if ((kind == eEditModeKindIneligible) || (kind == eEditModeKindColor)) {
        return std::shared_ptr<EditModeTarget>();
    }

    EffectInstance* effect = dynamic_cast<EffectInstance*>(knob->getHolder());
    NodePtr node = effect ? effect->getNode() : NodePtr();

    if (node) {
        const TransformInteractKnobs group = node->getTransformInteractKnobs(knob.get());
        EditModeGroupMemberEnum member = eEditModeGroupMemberTranslate;

        if (TransformGroupEditModeTarget::memberOf(group, knob.get(), &member)) {
            return std::make_shared<TransformGroupEditModeTarget>(knobGui->getContainer(), group, member, knob.get());
        }
    }

    return std::make_shared<ValueKnobEditModeTarget>(owner);
} // makeEditModeTarget

bool
isEditModeKnobBroken(KnobGui* knobGui)
{
    if (!knobGui || dynamic_cast<ColorEditModeHookProvider*>(knobGui) || dynamic_cast<KnobGuiColor*>(knobGui) || dynamic_cast<EditModePartsProvider*>(knobGui)) {
        return false;
    }

    KnobGuiValue* value = dynamic_cast<KnobGuiValue*>(knobGui);
    KnobIPtr knob = knobGui->getKnob();

    if (!value || !knob || (knob->getDimension() < 2)) {
        return false;
    }
    if (knobGui->isRowDeferred()) {
        knobGui->ensureRowBuilt();
    }

    return value->areDimensionsBroken();
}

bool
linkEditModeKnobDimensions(KnobGui* knobGui)
{
    if (!isEditModeKnobBroken(knobGui)) {
        return false;
    }

    // Linking can rebuild the knob's row, so the GUI is kept alive through the call and the
    // outcome is read off the knob, which outlives any rebuild.
    KnobGuiPtr keepAlive = knobGui->weak_from_this().lock();
    KnobIPtr knob = knobGui->getKnob();

    dynamic_cast<KnobGuiValue*>(knobGui)->onDimensionSwitchClicked(false);

    return knob && !knob->getDimensionsUnfoldedInGui();
}

int
editModeKnobPartCount(KnobGui* knobGui)
{
    if (EditModePartsProvider* parts = dynamic_cast<EditModePartsProvider*>(knobGui)) {
        return parts->getEditModePartCount();
    }
    if (!isEditModeKnobBroken(knobGui)) {
        return 0;
    }

    KnobIPtr knob = knobGui->getKnob();

    return knob ? knob->getDimension() : 0;
}

std::shared_ptr<EditModeTarget>
makeEditModePartTarget(KnobGui* knobGui,
                       int part)
{
    if (EditModePartsProvider* parts = dynamic_cast<EditModePartsProvider*>(knobGui)) {
        return parts->makeEditModePartTarget(part);
    }
    if (!isEditModeKnobPartAvailable(knobGui, part)) {
        return std::shared_ptr<EditModeTarget>();
    }

    std::shared_ptr<EditModeTarget> target = makeEditModeTarget(knobGui);

    if (!target || !target->pinEditModePart(part)) {
        return std::shared_ptr<EditModeTarget>();
    }

    return target;
}

bool
isEditModeKnobPartAvailable(KnobGui* knobGui,
                            int part)
{
    if ((part < 0) || (part >= editModeKnobPartCount(knobGui))) {
        return false;
    }
    if (dynamic_cast<EditModePartsProvider*>(knobGui)) {
        return true;
    }

    return isEditModeDimensionWritable(knobGui->getKnob(), part);
}

int
nextAvailableEditModeKnobPart(KnobGui* knobGui,
                              int from,
                              int direction)
{
    const int step = (direction < 0) ? -1 : 1;
    const int count = editModeKnobPartCount(knobGui);

    for (int part = from; (part >= 0) && (part < count); part += step) {
        if (isEditModeKnobPartAvailable(knobGui, part)) {
            return part;
        }
    }

    return -1;
}

KnobGui*
editModeKnobAt(QWidget* widget)
{
    for (QWidget* w = widget; w; w = w->parentWidget()) {
        QVariant colorTag = w->property(colorKnobTouchTagPropertyName());

        if (colorTag.isValid()) {
            return colorTag.value<QPointer<KnobGuiColor>>().data();
        }

        QVariant valueTag = w->property(editModeKnobTouchTagPropertyName());

        if (valueTag.isValid()) {
            return valueTag.value<QPointer<KnobGui>>().data();
        }
    }

    return 0;
}

void
touchEditModeKnob(KnobGui* knobGui)
{
    Gui* gui = knobGui ? knobGui->getGui() : 0;
    ColorKnobTouchTracker* tracker = gui ? ColorKnobTouchTracker::instanceFor(gui) : 0;

    if (tracker) {
        tracker->touch(knobGui);
    }
}

EditModeKnobSelection*
editModeKnobSelectionFor(KnobGui* knobGui)
{
    Gui* gui = knobGui ? knobGui->getGui() : 0;
    ColorKnobTouchTracker* tracker = gui ? ColorKnobTouchTracker::instanceFor(gui) : 0;

    return tracker ? tracker->getSelection() : 0;
}

void
selectEditModeKnobFromLabel(KnobGui* knobGui,
                            bool finishesDoubleClick)
{
    EditModeKnobSelection* selection = editModeKnobSelectionFor(knobGui);

    if (!selection || !selection->handleLabelClick(knobGui, isKnobPanelInKnobEditMode(knobGui), finishesDoubleClick)) {
        return;
    }

    if (EditModeController* mode = EditModeController::instanceFor(knobGui->getGui())) {
        mode->moveToLabelKnob(knobGui);
    }
}

bool
engageEditModeOn(Gui* gui,
                 KnobGui* target)
{
    if (!target) {
        return false;
    }
    if (KnobGuiColor* color = dynamic_cast<KnobGuiColor*>(target)) {
        color->engageEditMode();

        return true;
    }

    EditModeController* mode = gui ? EditModeController::instanceFor(gui) : 0;

    return mode && mode->engage(makeEditModeTarget(target));
}

void
engageEditModeFromLabel(KnobGui* knobGui)
{
    if (!knobGui || isKnobPanelInKnobEditMode(knobGui) || !EditModeKnobSelection::canSelect(knobGui)) {
        return;
    }
    if (EditModeKnobSelection* selection = editModeKnobSelectionFor(knobGui)) {
        selection->selectKnob(knobGui);
    }
    engageEditModeOn(knobGui->getGui(), knobGui);
}

KnobGui*
rankEditModeKnobs(KnobGui* selected,
                  KnobGui* hovered,
                  KnobGui* lastTouched)
{
    if (selected) {
        return selected;
    }
    if (isEditModeKnob(hovered)) {
        return hovered;
    }
    if (isEditModeKnob(lastTouched)) {
        return lastTouched;
    }

    return 0;
}

KnobGui*
resolveEditModeKnob(Gui* gui,
                    QWidget* hovered)
{
    KnobGui* underPointer = editModeKnobAt(hovered);

    if (underPointer && !dynamic_cast<NodeSettingsPanel*>(underPointer->getContainer())) {
        underPointer = 0;
    }

    ColorKnobTouchTracker* tracker = ColorKnobTouchTracker::instanceFor(gui);
    KnobGui* selected = tracker ? tracker->getSelection()->selectedKnob() : 0;
    NodeSettingsPanel* panel = topmostNodePanel(gui);
    KnobGui* touched = (tracker && panel) ? tracker->lastTouchedAnyKind(panel) : 0;

    if (KnobGui* ranked = rankEditModeKnobs(selected, underPointer, touched)) {
        return ranked;
    }
    if (!panel) {
        return 0;
    }
    if (KnobGuiColor* color = resolveColorTrackballTarget(gui)) {
        return color;
    }

    const std::vector<KnobGui*> knobs = orderedEditModeKnobs(panel);

    return knobs.empty() ? 0 : knobs.front();
} // resolveEditModeKnob

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_ColorTrackballTarget.cpp"
