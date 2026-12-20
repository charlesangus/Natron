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

#ifndef Gui_KnobGuiLightMixer_h
#define Gui_KnobGuiLightMixer_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <memory>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QObject>
#include <QtCore/QModelIndex>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Engine/EngineFwd.h"

#include "Gui/GuiFwd.h"
#include "Gui/KnobGui.h"
#include "Gui/LightMixerModel.h"

class QLabel;
class QLineEdit;
class QPushButton;
class QTimer;
class QTreeView;

NATRON_NAMESPACE_ENTER

struct LightMixerTableState;

/**
 * @brief The light table of a USDLightMixer, standing on its Mixer Table placeholder knob: a path
 * filter, a status line and a New Group button above a tree of the input's lights and the node's
 * groups. While the tree shows, it lists the lights again off the main thread whenever the input,
 * the patterns, the time or the viewer's load set change, dropping a listing a newer one
 * supersedes; the last rows stay up, marked as updating. Hidden, it lists nothing.
 *
 * The node rebuilds its panel whenever it creates or deletes knobs, which deletes this GUI; the
 * rows, filter, selection and expanded groups live with the knob and the next GUI takes them up.
 **/
class KnobGuiLightMixer
    : public KnobGui {
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
    GCC_DIAG_SUGGEST_OVERRIDE_ON

public:
    static KnobGui* BuildKnobGui(KnobIPtr knob,
                                 KnobGuiContainerI* container)
    {
        return new KnobGuiLightMixer(knob, container);
    }

    // Whether knob is a USDLightMixer's Mixer Table.
    static bool isMixerKnob(const KnobIPtr& knob);

    KnobGuiLightMixer(KnobIPtr knob,
                      KnobGuiContainerI* container);

    virtual ~KnobGuiLightMixer() OVERRIDE;

    virtual void removeSpecificGui() OVERRIDE FINAL;
    virtual KnobIPtr getKnob() const OVERRIDE FINAL;

    virtual bool shouldCreateLabel() const OVERRIDE FINAL
    {
        return false;
    }

    // Shows the rows of the listing that just finished.
    void onListingDone();

protected:
    virtual bool eventFilter(QObject* watched, QEvent* event) OVERRIDE;

private:
    virtual bool shouldAddStretch() const OVERRIDE FINAL { return false; }

    virtual void createWidget(QHBoxLayout* layout) OVERRIDE FINAL;
    virtual void _hide() OVERRIDE FINAL;
    virtual void _show() OVERRIDE FINAL;
    virtual void setEnabled() OVERRIDE FINAL
    {
    }

    virtual void setReadOnly(bool /*readOnly*/,
                             int /*dimension*/) OVERRIDE FINAL
    {
    }

    virtual void setDirty(bool /*dirty*/) OVERRIDE FINAL
    {
    }

    virtual void updateGUI(int /*dimension*/) OVERRIDE FINAL
    {
    }

    void poll();
    void startListing();
    void applyRows();
    void refreshColumns();
    void refreshStatus();
    void saveViewState();
    void restoreViewState();
    void onRowsSelected();
    void onNewGroup();
    void onDoubleClicked(const QModelIndex& index);
    void onContextMenu(const QPoint& pos);
    void onDeleteGroupTriggered();
    void openColorPicker(const QModelIndex& index);

    KnobIWPtr _knob;
    std::shared_ptr<LightMixerTableState> _state;
    QWidget* _widget;
    QLineEdit* _filter;
    QLabel* _status;
    QPushButton* _newGroup;
    QTreeView* _tree;
    QAction* _deleteGroupAction;
    LightMixerModel* _model;
    QTimer* _poll;
    U64 _nodeHash;
    // Set while the rows are rebuilt and their selection restored, which is not sent on to the viewer.
    bool _restoring;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_KnobGuiLightMixer_h
