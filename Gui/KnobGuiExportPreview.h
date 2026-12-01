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

#ifndef Gui_KnobGuiExportPreview_h
#define Gui_KnobGuiExportPreview_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <atomic>
#include <memory>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QObject>
#include <QtCore/QFutureWatcher>
#include <QtCore/QString>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Engine/EngineFwd.h"
#include "Engine/KnobExportPreview.h"

#include "Gui/ExportPreviewModel.h"
#include "Gui/GuiFwd.h"
#include "Gui/KnobGui.h"

class QComboBox;
class QLabel;
class QTreeView;

NATRON_NAMESPACE_ENTER

/**
 * @brief The GUI of a KnobExportPreview: a file filter and a status line above a tree of the
 * prims the export writes. While the tree shows, every change the holder reports reruns the
 * preview off the main thread, cancelling a run it supersedes; the last tree stays up, marked as
 * updating, until the new one is ready. Hidden, it computes nothing and catches up when shown.
 **/
class KnobGuiExportPreview
    : public KnobGui {
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
    GCC_DIAG_SUGGEST_OVERRIDE_ON

public:
    static KnobGui* BuildKnobGui(KnobIPtr knob,
                                 KnobGuiContainerI* container)
    {
        return new KnobGuiExportPreview(knob, container);
    }

    KnobGuiExportPreview(KnobIPtr knob,
                         KnobGuiContainerI* container);

    virtual ~KnobGuiExportPreview() OVERRIDE;

    virtual void removeSpecificGui() OVERRIDE FINAL;
    virtual KnobIPtr getKnob() const OVERRIDE FINAL;

    virtual bool shouldCreateLabel() const OVERRIDE FINAL
    {
        return false;
    }

    QTreeView* getTreeView() const;
    ExportPreviewModel* getModel() const;
    QComboBox* getFileFilter() const;

    // Whether a preview run or a tree build is under way.
    bool isUpdating() const;

    // Reruns the preview now if the tree shows, or when it next does.
    void refresh();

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

    bool isTreeShown() const;
    void startRun();
    void cancelRun();
    void onRunFinished();
    void startTreeBuild();
    void onTreeBuilt();
    void onFileFilterChosen(int index);
    void onCellClicked(const QModelIndex& index);
    void onRowsSelected();
    void revealNode(const NodePtr& node);
    void refreshFileFilter();
    void refreshStatus();
    void stopListening();

    KnobExportPreviewWPtr _knob;
    QWidget* _widget;
    QComboBox* _fileFilter;
    QLabel* _status;
    QTreeView* _tree;
    ExportPreviewModel* _model;
    QFutureWatcher<ExportPreviewResultPtr>* _runWatcher;
    QFutureWatcher<ExportPreviewTreePtr>* _treeWatcher;
    std::shared_ptr<std::atomic<bool>> _cancel;
    ExportPreviewResultPtr _result;
    // Empty for all files.
    QString _filterPath;
    int _listener;
    // Something changed while the tree was hidden, or a run was cut short by hiding it.
    bool _stale;
    bool _running;
    bool _building;
    // Set while the model is replaced, so that the selection the reset drops is not sent on to the viewer.
    bool _resettingModel;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_KnobGuiExportPreview_h
