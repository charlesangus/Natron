/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
 *
 * Natron is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 3 of the License, or
 * (at your option) any later version.
 *
 * Natron is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with Natron.  If not, see <http://www.gnu.org/licenses/gpl-3.0.html>
 * ***** END LICENSE BLOCK ***** */

#ifndef Gui_RenderCataloguePanel_h
#define Gui_RenderCataloguePanel_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <memory>

#include <QWidget>

#include "Engine/EngineFwd.h"
#include "Gui/GuiFwd.h"
#include "Gui/PanelWidget.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief The strip of render catalogue snapshots: Snap, auto snapshots, live render-job entries and
 * the per-entry actions. Its state is published as natronRenderCatalogue* dynamic properties for
 * scripts.
 **/
class RenderCataloguePanel
    : public QWidget,
      public PanelWidget {
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
    GCC_DIAG_SUGGEST_OVERRIDE_ON

public:
    explicit RenderCataloguePanel(Gui* gui);

    ~RenderCataloguePanel() override;

    // Snapshots the active viewer's A side, as the Snap button does; false with why when it cannot.
    Q_INVOKABLE bool snap();

    // Shows the entry as the active viewer's A side, as double-clicking it does.
    Q_INVOKABLE bool viewEntry(const QString& entryId);

    /**
     * @brief Switches tab's A side between its live input and a snapshot: the current selected
     * entry, else the newest one. The active viewer when tab is null.
     **/
    void toggleViewer(ViewerTab* tab = nullptr);
    Q_INVOKABLE void toggleViewerSnapshot();

protected:
    void enterEvent(QEnterEvent* e) override;
    void leaveEvent(QEvent* e) override;
    void keyPressEvent(QKeyEvent* e) override;
    void keyReleaseEvent(QKeyEvent* e) override;
    void mousePressEvent(QMouseEvent* e) override;
    void showEvent(QShowEvent* e) override;
    void hideEvent(QHideEvent* e) override;
    bool eventFilter(QObject* watched, QEvent* e) override;

private:
    struct Implementation;
    std::unique_ptr<Implementation> _imp;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_RenderCataloguePanel_h
