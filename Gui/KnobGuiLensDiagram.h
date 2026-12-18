/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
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

#ifndef Gui_KnobGuiLensDiagram_h
#define Gui_KnobGuiLensDiagram_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <optional>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QPointer>
#include <QtCore/QFutureWatcher>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Engine/EngineFwd.h"
#include "Engine/KnobTypes.h"
#include "Engine/Optics/LensDiagramData.h"

#include "Gui/GuiFwd.h"
#include "Gui/KnobGui.h"
#include "Gui/LensDiagramWidget.h"

class QCheckBox;
class QToolButton;

NATRON_NAMESPACE_ENTER

/**
 * @brief The GUI of a KnobLensDiagram: a header with a collapse arrow, and for an anamorphic lens a
 * toggle to the x-z plane, above a full-width LensDiagramWidget. Each refresh reads the holder's
 * data on the main thread and traces it on the global thread pool; while a trace runs, later
 * refreshes collapse into one that starts when it ends, and only the latest request is drawn. The
 * whole row hides while the data is invalid.
 **/
class KnobGuiLensDiagram
    : public KnobGui {
public:
    static KnobGui* BuildKnobGui(KnobIPtr knob,
                                 KnobGuiContainerI* container)
    {
        return new KnobGuiLensDiagram(knob, container);
    }

    KnobGuiLensDiagram(KnobIPtr knob,
                       KnobGuiContainerI* container);

    virtual ~KnobGuiLensDiagram() OVERRIDE;

    virtual void removeSpecificGui() OVERRIDE FINAL;
    virtual KnobIPtr getKnob() const OVERRIDE FINAL;
    virtual QWidget* getFullWidthRowWidget() const OVERRIDE FINAL;

    virtual bool shouldCreateLabel() const OVERRIDE FINAL
    {
        return false;
    }

    // The diagram's height, unscaled.
    static constexpr int kDiagramHeight = 240;

    static LensDiagramInputs inputsFromData(const Optics::LensDiagramData& data,
                                            Optics::Meridian meridian);

    LensDiagramWidget* getDiagramWidget() const;
    QToolButton* getCollapseButton() const;
    QCheckBox* getMeridianToggle() const;

    // Whether the last data read was valid.
    bool isDataValid() const;

    // Whether a trace is running or waiting to.
    bool isComputing() const;

    bool isExpanded() const;
    void setExpanded(bool expanded);

    // Reads the holder's data now and retraces it if the diagram is expanded, or when it next is.
    void refresh();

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

    void applyVisibility();
    void startTrace(const LensDiagramInputs& inputs);
    void onTraceFinished();
    void stopListening();

    KnobLensDiagramWPtr _knob;
    QPointer<QWidget> _header;
    QPointer<QToolButton> _collapse;
    QPointer<QCheckBox> _meridianToggle;
    QPointer<LensDiagramWidget> _diagram;
    QFutureWatcher<LensDiagramGeometry>* _watcher;
    std::optional<LensDiagramInputs> _queued;
    // Bumped by each request; a trace started for an older one is dropped when it ends.
    int _generation;
    int _runningGeneration;
    bool _running;
    int _listener;
    bool _valid;
    bool _anamorphic;
    bool _expanded;
    // The diagram was not retraced for the latest data because it was collapsed.
    bool _stale;
    bool _hiddenByHolder;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_KnobGuiLensDiagram_h
