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

#ifndef Gui_SceneLoadMasksPopup_h
#define Gui_SceneLoadMasksPopup_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>
#include <memory>

#include <QtCore/QStringList>
#include <QtWidgets/QWidget>

#include "Gui/GuiFwd.h"

NATRON_NAMESPACE_ENTER

class SceneViewport;

/**
 * @brief A viewer's load masks and payload rules, edited in a tool window beside the Scene Graph
 * panel. Population: Populate All, the populated paths, typed, pasted or taken from the selected
 * rows. Payloads: Load All Payloads and the stage's load rules, each set to All, Only or None, or
 * taken off the list. Muted Layers: the file layers the stage composes and those muted, each with
 * a mute box and the node that brought it. Variant Fallbacks: rows of a variant set name and the
 * selections to try, each with an enable box. Reset All Load Masks empties the four lists and
 * leaves both toggles as they are. Create USDConfigureStage From Load Masks makes them into a node
 * that renders and writes honour (SceneSelectionActions::createConfigureStageFromMasks()).
 *
 * Every edit goes to the viewer at once (SceneViewport::requestLoadMasks(), requestLoad() and
 * requestUnload()), which applies it on its load thread. What the stage composes, its layers,
 * variant sets and which listed paths name a prim, is read on a thread of the popup's own when it
 * opens and after each commit, never on the main thread and never waiting for the stage.
 *
 * Scripts find its widgets by object name: sceneGraphLoadMasksPopup, sceneGraphLoadMaskPopulateAll,
 * sceneGraphLoadMaskPopulationList, sceneGraphLoadMaskPopulationEntry, sceneGraphLoadMaskPopulationAdd,
 * sceneGraphLoadMaskPopulationPaste, sceneGraphLoadMaskPopulationAddSelected, sceneGraphLoadMaskPopulationRemove,
 * sceneGraphLoadMaskPopulationRemoveWithChildren, sceneGraphLoadMaskPopulationMessage, sceneGraphLoadMaskLoadAll,
 * sceneGraphLoadMaskRules, sceneGraphLoadMaskRuleEntry, sceneGraphLoadMaskRuleAddSelected,
 * sceneGraphLoadMaskRule_all, sceneGraphLoadMaskRule_only, sceneGraphLoadMaskRule_none,
 * sceneGraphLoadMaskRuleRemove, sceneGraphLoadMaskLayers, sceneGraphLoadMaskFallbacks,
 * sceneGraphLoadMaskFallbackAdd, sceneGraphLoadMaskFallbackRemove, sceneGraphLoadMaskReset and
 * sceneGraphLoadMaskCreateNode. It
 * mirrors its state into these properties of the panel it opens from: natronSceneGraphLoadMaskOpen,
 * natronSceneGraphLoadMaskLoadAll, natronSceneGraphLoadMaskRules ("path=rule"),
 * natronSceneGraphLoadMaskMissing (listed paths that name no prim), natronSceneGraphLoadMaskLayers
 * (the layers listed), natronSceneGraphLoadMaskOwners (each one's node), natronSceneGraphLoadMaskVariantSets
 * and natronSceneGraphLoadMaskSourcesBusy (whether a read of the stage is under way or wanted).
 **/
class SceneLoadMasksPopup : public QWidget {
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
    GCC_DIAG_SUGGEST_OVERRIDE_ON

public:
    /**
     * @brief Edits viewport's masks. selection gives the prim paths Add Selected takes; mirror is
     * the object the natronSceneGraphLoadMask* properties go on, parent if null.
     * createConfigureStage runs when Create USDConfigureStage From Load Masks is clicked.
     **/
    SceneLoadMasksPopup(SceneViewport* viewport,
                        const std::function<QStringList()>& selection,
                        const std::function<void()>& createConfigureStage,
                        QObject* mirror,
                        QWidget* parent);

    ~SceneLoadMasksPopup() override;

    SceneViewport* getViewport() const;

    // Reads the masks, the rules and what the stage composes again.
    void refresh();

protected:
    void showEvent(QShowEvent* e) override;
    void hideEvent(QHideEvent* e) override;

private:
    struct Implementation;
    std::unique_ptr<Implementation> _imp;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_SceneLoadMasksPopup_h
