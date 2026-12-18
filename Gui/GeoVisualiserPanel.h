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

#ifndef Gui_GeoVisualiserPanel_h
#define Gui_GeoVisualiserPanel_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <functional>
#include <string>
#include <vector>

#include <QWidget>

#include "Engine/ViewerVisualisers.h"
#include "Gui/GeoDisplay.h"

class QCheckBox;
class QComboBox;
class QDoubleSpinBox;
class QFormLayout;
class QLabel;
class QLineEdit;
class QPushButton;
class QTableWidget;

NATRON_NAMESPACE_ENTER

struct GeoVisualiserAttributeEntry {
    GeoVisualiserClassEnum attributeClass = eGeoVisualiserClassPoint;
    std::string name;
};

// What the panel needs to know of the geometry shown and of the last paint.
struct GeoVisualiserContext {
    bool hasGeometry = false;
    // The attributes a visualiser can read, in class then creation order.
    std::vector<GeoVisualiserAttributeEntry> attributes;
    GeoVisualiserPaint paint;
};

/**
 * @brief The table of the viewer's visualisers with Add and Remove, and the editor of the selected
 * one, which shows every field of a GeoVisualiser. Every edit calls the edit callback with the
 * whole list; the panel shows the list it is given by setVisualisers().
 **/
class GeoVisualiserPanel
    : public QWidget {
public:
    explicit GeoVisualiserPanel(QWidget* parent);

    // Shows @p visualisers without calling the edit callback; the selection stays on its row.
    void setVisualisers(const std::vector<GeoVisualiser>& visualisers);

    // Shows the attributes the attribute menu lists, the range in use and the messages.
    void setContext(const GeoVisualiserContext& context);

    void setEditCallback(const std::function<void(const std::vector<GeoVisualiser>&)>& callback);

private:
    void rebuildTable();
    void showSelected();
    void showMessages();
    void fillAttributes();
    void edit(const std::function<void(GeoVisualiser&)>& change);
    void commit();
    void addVisualiser();
    void removeVisualiser();
    bool hasSelection() const;

    std::vector<GeoVisualiser> _visualisers;
    GeoVisualiserContext _context;
    int _selected;
    std::function<void(const std::vector<GeoVisualiser>&)> _callback;

    QTableWidget* _table;
    QPushButton* _add;
    QPushButton* _remove;
    QWidget* _editor;
    QFormLayout* _form;
    QCheckBox* _active;
    QLineEdit* _name;
    QComboBox* _type;
    QComboBox* _attribute;
    QComboBox* _attributeClass;
    QComboBox* _colourMode;
    QComboBox* _rangeMode;
    QDoubleSpinBox* _rangeMin;
    QDoubleSpinBox* _rangeMax;
    QDoubleSpinBox* _rangeCentre;
    QDoubleSpinBox* _rangeWidth;
    QComboBox* _outside;
    QComboBox* _reduction;
    QComboBox* _ramp;
    QComboBox* _markerStyle;
    QComboBox* _vectorColour;
    QDoubleSpinBox* _fixedColour[3];
    QComboBox* _visibility;
    QLabel* _rangeInUse;
    QWidget* _fixedColourRow;
    QLabel* _message;
    QLabel* _note;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_GeoVisualiserPanel_h
