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

#include <atomic>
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
 * data and traces it on the global thread pool; while one runs, later refreshes collapse into one
 * that starts when it ends, and only the latest request is drawn. The whole row hides while the
 * data is invalid. Off screen, hidden or collapsed, the diagram is only marked stale and is brought
 * up to date when it shows again.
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

    // Whether a refresh is posted, or a read or trace is running or waiting to.
    bool isComputing() const;

    bool isExpanded() const;
    void setExpanded(bool expanded);

    // Starts reading the holder's data, and tracing it if the diagram is expanded. Off screen or
    // hidden it only marks the diagram stale.
    void refresh();

    // Any thread: refreshes on the main thread, once for all the calls made before it runs.
    void postRefresh();

protected:
    virtual bool eventFilter(QObject* watched, QEvent* event) OVERRIDE;

private:
    struct Request {
        double time = 0.;
        Optics::Meridian meridian = Optics::Meridian::YZ;
        // False reads the data only: the diagram is collapsed, and only whether to show the header
        // is wanted.
        bool trace = true;
    };

    struct Result {
        bool valid = false;
        bool anamorphic = false;
        std::optional<LensDiagramGeometry> geometry;
    };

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
    bool isOnScreen() const;
    void startJob(const Request& request);
    void onJobFinished();
    void stopListening();

    KnobLensDiagramWPtr _knob;
    QPointer<QWidget> _header;
    QPointer<QToolButton> _collapse;
    QPointer<QCheckBox> _meridianToggle;
    QPointer<LensDiagramWidget> _diagram;
    QFutureWatcher<Result>* _watcher;
    std::optional<Request> _queued;
    std::atomic<bool> _refreshPosted;
    // Bumped by each request; a trace started for an older one is dropped when it ends.
    int _generation;
    int _runningGeneration;
    bool _running;
    int _listener;
    bool _valid;
    bool _anamorphic;
    bool _expanded;
    // What is shown may not be the holder's data at the current time.
    bool _stale;
    bool _hiddenByHolder;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_KnobGuiLensDiagram_h
