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

#ifndef Gui_GeoGroupList_h
#define Gui_GeoGroupList_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <array>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include <QFrame>
#include <QPointer>

#include "Engine/EngineFwd.h"
#include "Engine/Geo/GeoGroupSummary.h"
#include "Gui/GeoDisplay.h"
#include "Gui/GuiFwd.h"

class QTimer;
class QTreeWidget;
class QTreeWidgetItem;

NATRON_NAMESPACE_ENTER

class SceneViewport;

/**
 * @brief The groups of the geometry a 3D view shows, listed over the view's top-left corner by
 * class with their member counts. Clicking a group replaces the component selection with its
 * members, Shift adds them and Ctrl removes them, carried over to the pick mode when that is
 * another component type. Each group's swatch draws it in a colour of its own.
 *
 * While shown it checks whether the view shows another detail: the counts follow it, and the
 * list is rebuilt only when the groups themselves differ.
 **/
class GeoGroupList
    : public QFrame {
public:
    explicit GeoGroupList(SceneViewport* viewport);

    // The user asked for the list; it shows while that holds and the view shows geometry.
    void setRequested(bool requested);

    bool isRequested() const;

    void setActive(bool active);

    // In the order their swatches were turned on.
    const std::vector<GeoHighlightGroup>& highlightGroups() const;

    // Called after the user colours or uncolours a group.
    void setHighlightCallback(const std::function<void()>& callback);

    /**
     * @brief The coloured groups as "class:name" strings, class being points, edges or primitives,
     * in the order they were turned on: what a viewer saves.
     **/
    std::vector<std::string> highlightKeys() const;

    // Colours the groups keys names, as highlightKeys() gives them, and no other; no callback.
    void setHighlightKeys(const std::vector<std::string>& keys);

private:
    virtual bool eventFilter(QObject* watched, QEvent* e) OVERRIDE FINAL;

    void refreshVisibility();
    void place();
    void poll();
    static bool sameGroups(const GeoGroupSummary& a, const GeoGroupSummary& b);
    void updateCounts();
    void rebuild(bool hasDetail);
    void selectGroup(GeoComponentEnum type, const std::string& name, Qt::KeyboardModifiers modifiers);
    void setHighlighted(GeoComponentEnum type, const std::string& name, bool on);
    void refreshSwatches();
    std::array<float, 3> nextColour() const;

    QPointer<SceneViewport> _viewport;
    QTreeWidget* _tree;
    QTimer* _poll;
    std::weak_ptr<const GeoDetail> _listed;
    GeoGroupSummary _summary;
    std::vector<GeoHighlightGroup> _highlights;
    std::function<void()> _highlightCallback;
    Qt::KeyboardModifiers _clickModifiers;
    bool _requested;
    bool _active;
    // The tree lists _summary's groups, rather than saying no geometry is viewed.
    bool _listsDetail;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_GeoGroupList_h
