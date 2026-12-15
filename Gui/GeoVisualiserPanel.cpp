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

#include "GeoVisualiserPanel.h"

#include <algorithm>

#include <QCheckBox>
#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFormLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>

#include "Engine/AppManager.h"
#include "Gui/GuiDensity.h"

NATRON_NAMESPACE_ENTER

namespace {

enum TableColumn {
    eColumnActive = 0,
    eColumnName,
    eColumnType,
    eColumnAttribute,
    eColumnCount,
};

const int kMissingItem = -2;
const int kNoAttributeItem = -1;

QString
typeLabel(GeoVisualiserTypeEnum type)
{
    return (type == eGeoVisualiserColour) ? QObject::tr("Colour") : QObject::tr("Marker");
}

QString
classLabel(GeoVisualiserClassEnum cls)
{
    switch (cls) {
    case eGeoVisualiserClassPoint:
        return QObject::tr("Point");
    case eGeoVisualiserClassVertex:
        return QObject::tr("Vertex");
    case eGeoVisualiserClassPrimitive:
        return QObject::tr("Primitive");
    case eGeoVisualiserClassDetail:
        return QObject::tr("Detail");
    case eGeoVisualiserClassAuto:
        break;
    }

    return QObject::tr("Auto");
}

QComboBox*
makeCombo(QWidget* parent,
          const char* name,
          const QStringList& items,
          const QString& tip)
{
    QComboBox* box = new QComboBox(parent);
    box->setObjectName(QString::fromUtf8(name));
    box->addItems(items);
    box->setToolTip(tip);

    return box;
}

QDoubleSpinBox*
makeSpin(QWidget* parent,
         const char* name,
         double step,
         const QString& tip)
{
    QDoubleSpinBox* box = new QDoubleSpinBox(parent);
    box->setObjectName(QString::fromUtf8(name));
    box->setDecimals(6);
    box->setRange(-1e9, 1e9);
    box->setSingleStep(step);
    box->setKeyboardTracking(false);
    box->setToolTip(tip);
    box->setMaximumWidth(TO_DPIX(120));

    return box;
}

void
showValue(QDoubleSpinBox* box,
          double value)
{
    if (box->value() != value) {
        box->setValue(value);
    }
}

} // namespace

GeoVisualiserPanel::GeoVisualiserPanel(QWidget* parent)
    : QWidget(parent)
    , _selected(-1)
    , _fixedColour { nullptr, nullptr, nullptr }
{
    setObjectName(QString::fromUtf8("visualiserPanel"));
    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(TO_DPIY(4));

    QLabel* title = new QLabel(tr("Visualisers"), this);
    title->setToolTip(tr("Colour visualisers paint the geometry's surfaces from an attribute, and Marker visualisers draw an attribute "
                         "over it as text or as vectors. Only the first active Colour visualiser paints."));
    layout->addWidget(title);

    _table = new QTableWidget(0, eColumnCount, this);
    _table->setObjectName(QString::fromUtf8("visualiserTable"));
    _table->setHorizontalHeaderLabels({ tr("Active"), tr("Name"), tr("Type"), tr("Attribute") });
    _table->verticalHeader()->hide();
    _table->setSelectionBehavior(QAbstractItemView::SelectRows);
    _table->setSelectionMode(QAbstractItemView::SingleSelection);
    _table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    _table->horizontalHeader()->setSectionResizeMode(eColumnName, QHeaderView::Stretch);
    _table->horizontalHeader()->setSectionResizeMode(eColumnAttribute, QHeaderView::Stretch);
    _table->setMinimumWidth(TO_DPIX(460));
    _table->setFixedHeight(TO_DPIY(120));
    _table->setToolTip(tr("The viewer's visualisers. Tick Active to draw one; select one to edit it below."));
    layout->addWidget(_table);

    QHBoxLayout* buttons = new QHBoxLayout;
    _add = new QPushButton(tr("Add"), this);
    _add->setObjectName(QString::fromUtf8("addVisualiser"));
    _add->setToolTip(tr("Adds a Colour visualiser."));
    _remove = new QPushButton(tr("Remove"), this);
    _remove->setObjectName(QString::fromUtf8("removeVisualiser"));
    _remove->setToolTip(tr("Removes the selected visualiser."));
    buttons->addWidget(_add);
    buttons->addWidget(_remove);
    buttons->addStretch();
    layout->addLayout(buttons);

    _editor = new QWidget(this);
    _editor->setObjectName(QString::fromUtf8("visualiserEditor"));
    _form = new QFormLayout(_editor);
    _form->setContentsMargins(0, 0, 0, 0);
    _form->setVerticalSpacing(TO_DPIY(3));

    _active = new QCheckBox(tr("Active"), _editor);
    _active->setObjectName(QString::fromUtf8("visualiserActive"));
    _active->setToolTip(tr("Whether the visualiser is drawn."));
    _form->addRow(QString(), _active);

    _name = new QLineEdit(_editor);
    _name->setObjectName(QString::fromUtf8("visualiserName"));
    _name->setToolTip(tr("The name the table lists the visualiser by."));
    _form->addRow(tr("Name"), _name);

    _type = makeCombo(_editor, "visualiserType", { tr("Colour"), tr("Marker") },
                      tr("Colour paints the geometry's surfaces. Marker draws the attribute's values as text or as vectors."));
    _form->addRow(tr("Type"), _type);

    _attribute = makeCombo(_editor, "visualiserAttribute", QStringList(), tr("The attribute of the geometry shown that the visualiser reads."));
    _attribute->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    _attribute->setMinimumContentsLength(18);
    _form->addRow(tr("Attribute"), _attribute);

    _attributeClass = makeCombo(_editor, "visualiserClass", { tr("Auto"), tr("Point"), tr("Vertex"), tr("Primitive"), tr("Detail") },
                                tr("The attribute class the attribute is read from. Auto takes the first class that has it, "
                                   "points then vertices then primitives then detail."));
    _form->addRow(tr("Attribute Class"), _attributeClass);

    _colourMode = makeCombo(_editor, "visualiserColourMode", { tr("Ramped"), tr("As Is") },
                            tr("Ramped maps the values to a colour ramp. As Is shows a 3-component attribute as colours and a "
                               "1-component one as grey."));
    _form->addRow(tr("Colour Mode"), _colourMode);

    _rangeMode = makeCombo(_editor, "visualiserRangeMode", { tr("Auto"), tr("Min Max"), tr("Center Width") },
                           tr("How the range of values the ramp covers is set. Auto takes the attribute's smallest and largest value."));
    _form->addRow(tr("Range Mode"), _rangeMode);

    _rangeInUse = new QLabel(_editor);
    _rangeInUse->setObjectName(QString::fromUtf8("visualiserRangeInUse"));
    _rangeInUse->setToolTip(tr("The range the colours were last mapped with."));
    _form->addRow(tr("Range In Use"), _rangeInUse);

    _rangeMin = makeSpin(_editor, "visualiserRangeMin", 0.1, tr("The value that takes the ramp's first colour."));
    _form->addRow(tr("Range Min"), _rangeMin);
    _rangeMax = makeSpin(_editor, "visualiserRangeMax", 0.1, tr("The value that takes the ramp's last colour."));
    _form->addRow(tr("Range Max"), _rangeMax);
    _rangeCentre = makeSpin(_editor, "visualiserRangeCentre", 0.1, tr("The value that takes the ramp's middle colour."));
    _form->addRow(tr("Range Center"), _rangeCentre);
    _rangeWidth = makeSpin(_editor, "visualiserRangeWidth", 0.1, tr("The width of the range of values the ramp covers."));
    _form->addRow(tr("Range Width"), _rangeWidth);

    _outside = makeCombo(_editor, "visualiserOutside", { tr("Clamp"), tr("Roll Cyclically"), tr("Black Out") },
                         tr("What happens to a value outside the range: it takes the nearest end of the ramp, the ramp repeats, "
                            "or it is painted black."));
    _form->addRow(tr("Outside Range"), _outside);

    _reduction = makeCombo(_editor, "visualiserReduction", { tr("Length"), tr("Component X"), tr("Component Y"), tr("Component Z"), tr("Component Sum") },
                           tr("How a vector attribute becomes the one number the ramp maps."));
    _form->addRow(tr("Vector Reduction"), _reduction);

    _ramp = makeCombo(_editor, "visualiserRamp", { tr("Infra Red"), tr("Viridis"), tr("Grey"), tr("Blue White Red") },
                      tr("The colours the range is mapped to."));
    _form->addRow(tr("Ramp"), _ramp);

    _markerStyle = makeCombo(_editor, "visualiserMarkerStyle", { tr("Text"), tr("Vector") },
                             tr("Text writes each value beside its element. Vector draws a 3-component attribute as a line from each element."));
    _form->addRow(tr("Marker Style"), _markerStyle);

    _vectorColour = makeCombo(_editor, "visualiserVectorColour", { tr("Fixed"), tr("Ramped Length") },
                              tr("Fixed draws every vector in the fixed colour. Ramped Length colours each by its length."));
    _form->addRow(tr("Vector Colour"), _vectorColour);

    _fixedColourRow = new QWidget(_editor);
    QHBoxLayout* colourLayout = new QHBoxLayout(_fixedColourRow);
    colourLayout->setContentsMargins(0, 0, 0, 0);
    const char* const colourNames[3] = { "visualiserFixedColourRed", "visualiserFixedColourGreen", "visualiserFixedColourBlue" };
    const QString colourTips[3] = { tr("The red of the fixed colour."), tr("The green of the fixed colour."), tr("The blue of the fixed colour.") };
    for (int c = 0; c < 3; ++c) {
        _fixedColour[c] = makeSpin(_fixedColourRow, colourNames[c], 0.05, colourTips[c]);
        _fixedColour[c]->setDecimals(3);
        _fixedColour[c]->setRange(0., 1.);
        colourLayout->addWidget(_fixedColour[c]);
    }
    _form->addRow(tr("Fixed Colour"), _fixedColourRow);

    _visibility = makeCombo(_editor, "visualiserVisibility", { tr("Always"), tr("Selected Only"), tr("Near Pointer") },
                            tr("Which elements the marker is drawn on: all of them, the selected ones, or those near the pointer."));
    _form->addRow(tr("Visibility"), _visibility);
    layout->addWidget(_editor);

    _message = new QLabel(this);
    _message->setObjectName(QString::fromUtf8("visualiserMessage"));
    _message->setWordWrap(true);
    layout->addWidget(_message);
    _note = new QLabel(this);
    _note->setObjectName(QString::fromUtf8("visualiserNote"));
    _note->setWordWrap(true);
    layout->addWidget(_note);
    layout->addStretch();

    QObject::connect(_add, &QPushButton::clicked, this, [this]() { addVisualiser(); });
    QObject::connect(_remove, &QPushButton::clicked, this, [this]() { removeVisualiser(); });
    QObject::connect(_table, &QTableWidget::itemSelectionChanged, this, [this]() {
        const QList<QTableWidgetItem*> items = _table->selectedItems();
        if (items.isEmpty()) {
            return;
        }
        _selected = items.first()->row();
        showSelected();
    });
    QObject::connect(_table, &QTableWidget::itemChanged, this, [this](QTableWidgetItem* item) {
        if ((item->column() != eColumnActive) || (item->row() >= int(_visualisers.size()))) {
            return;
        }
        const bool checked = (item->checkState() == Qt::Checked);
        _selected = item->row();
        edit([checked](GeoVisualiser& v) { v.active = checked; });
    });
    QObject::connect(_active, &QCheckBox::clicked, this, [this](bool checked) {
        edit([checked](GeoVisualiser& v) { v.active = checked; });
    });
    QObject::connect(_name, &QLineEdit::editingFinished, this, [this]() {
        const std::string name = _name->text().toStdString();
        if (hasSelection() && (_visualisers[std::size_t(_selected)].name != name)) {
            edit([name](GeoVisualiser& v) { v.name = name; });
        }
    });
    QObject::connect(_type, qOverload<int>(&QComboBox::activated), this, [this](int index) {
        edit([index](GeoVisualiser& v) { v.type = GeoVisualiserTypeEnum(index); });
    });
    QObject::connect(_attribute, qOverload<int>(&QComboBox::activated), this, [this](int index) {
        const int entry = _attribute->itemData(index).toInt();
        if (entry == kMissingItem) {
            return;
        }
        if (entry == kNoAttributeItem) {
            edit([](GeoVisualiser& v) { v.attribute.clear(); });

            return;
        }
        const GeoVisualiserAttributeEntry picked = _context.attributes[std::size_t(entry)];
        const bool shared = std::count_if(_context.attributes.begin(), _context.attributes.end(), [&picked](const GeoVisualiserAttributeEntry& other) {
                                return other.name == picked.name;
                            })
            > 1;
        edit([picked, shared](GeoVisualiser& v) {
            v.attribute = picked.name;
            if (shared) {
                v.attributeClass = picked.attributeClass;
            }
        });
    });
    QObject::connect(_attributeClass, qOverload<int>(&QComboBox::activated), this, [this](int index) {
        edit([index](GeoVisualiser& v) { v.attributeClass = GeoVisualiserClassEnum(index); });
    });
    QObject::connect(_colourMode, qOverload<int>(&QComboBox::activated), this, [this](int index) {
        edit([index](GeoVisualiser& v) { v.colourMode = GeoVisualiserColourModeEnum(index); });
    });
    QObject::connect(_rangeMode, qOverload<int>(&QComboBox::activated), this, [this](int index) {
        edit([index](GeoVisualiser& v) { v.rangeMode = GeoVisualiserRangeModeEnum(index); });
    });
    QObject::connect(_rangeMin, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this](double value) {
        edit([value](GeoVisualiser& v) { v.rangeMin = value; });
    });
    QObject::connect(_rangeMax, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this](double value) {
        edit([value](GeoVisualiser& v) { v.rangeMax = value; });
    });
    QObject::connect(_rangeCentre, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this](double value) {
        edit([value](GeoVisualiser& v) { v.rangeCentre = value; });
    });
    QObject::connect(_rangeWidth, qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this](double value) {
        edit([value](GeoVisualiser& v) { v.rangeWidth = value; });
    });
    QObject::connect(_outside, qOverload<int>(&QComboBox::activated), this, [this](int index) {
        edit([index](GeoVisualiser& v) { v.outside = GeoVisualiserOutsideEnum(index); });
    });
    QObject::connect(_reduction, qOverload<int>(&QComboBox::activated), this, [this](int index) {
        edit([index](GeoVisualiser& v) { v.reduction = GeoVisualiserReductionEnum(index); });
    });
    QObject::connect(_ramp, qOverload<int>(&QComboBox::activated), this, [this](int index) {
        edit([index](GeoVisualiser& v) { v.ramp = GeoVisualiserRampEnum(index); });
    });
    QObject::connect(_markerStyle, qOverload<int>(&QComboBox::activated), this, [this](int index) {
        edit([index](GeoVisualiser& v) { v.markerStyle = GeoVisualiserMarkerStyleEnum(index); });
    });
    QObject::connect(_vectorColour, qOverload<int>(&QComboBox::activated), this, [this](int index) {
        edit([index](GeoVisualiser& v) { v.vectorColour = GeoVisualiserVectorColourEnum(index); });
    });
    for (int c = 0; c < 3; ++c) {
        QObject::connect(_fixedColour[c], qOverload<double>(&QDoubleSpinBox::valueChanged), this, [this, c](double value) {
            edit([c, value](GeoVisualiser& v) { v.fixedColour[std::size_t(c)] = float(value); });
        });
    }
    QObject::connect(_visibility, qOverload<int>(&QComboBox::activated), this, [this](int index) {
        edit([index](GeoVisualiser& v) { v.visibility = ViewerMarkerVisibilityEnum(index); });
    });

    showSelected();
}

bool
GeoVisualiserPanel::hasSelection() const
{
    return (_selected >= 0) && (_selected < int(_visualisers.size()));
}

void
GeoVisualiserPanel::setVisualisers(const std::vector<GeoVisualiser>& visualisers)
{
    _visualisers = visualisers;
    if (_visualisers.empty()) {
        _selected = -1;
    } else {
        _selected = std::clamp(_selected, 0, int(_visualisers.size()) - 1);
    }
    rebuildTable();
    showSelected();
}

void
GeoVisualiserPanel::setContext(const GeoVisualiserContext& context)
{
    _context = context;
    showSelected();
}

void
GeoVisualiserPanel::setEditCallback(const std::function<void(const std::vector<GeoVisualiser>&)>& callback)
{
    _callback = callback;
}

void
GeoVisualiserPanel::rebuildTable()
{
    const bool wasBlocked = _table->blockSignals(true);
    _table->setRowCount(int(_visualisers.size()));
    for (int row = 0; row < int(_visualisers.size()); ++row) {
        const GeoVisualiser& v = _visualisers[std::size_t(row)];
        const QString texts[] = { QString(), QString::fromStdString(v.name), typeLabel(v.type), QString::fromStdString(v.attribute) };
        for (int column = 0; column < eColumnCount; ++column) {
            QTableWidgetItem* item = _table->item(row, column);
            if (!item) {
                item = new QTableWidgetItem;
                item->setFlags((column == eColumnActive) ? (Qt::ItemIsUserCheckable | Qt::ItemIsEnabled | Qt::ItemIsSelectable)
                                                         : (Qt::ItemIsEnabled | Qt::ItemIsSelectable));
                _table->setItem(row, column, item);
            }
            if (column == eColumnActive) {
                item->setCheckState(v.active ? Qt::Checked : Qt::Unchecked);
            } else {
                item->setText(texts[column]);
            }
        }
    }
    if (hasSelection()) {
        _table->selectRow(_selected);
    } else {
        _table->clearSelection();
    }
    _table->blockSignals(wasBlocked);
}

void
GeoVisualiserPanel::fillAttributes()
{
    _attribute->clear();
    _attribute->addItem(tr("(none)"), kNoAttributeItem);
    for (std::size_t i = 0; i < _context.attributes.size(); ++i) {
        const GeoVisualiserAttributeEntry& entry = _context.attributes[i];
        _attribute->addItem(QString::fromStdString(entry.name) + QString::fromUtf8(" (") + classLabel(entry.attributeClass) + QString::fromUtf8(")"), int(i));
    }
    if (!hasSelection()) {
        return;
    }
    const GeoVisualiser& v = _visualisers[std::size_t(_selected)];
    if (v.attribute.empty()) {
        _attribute->setCurrentIndex(0);

        return;
    }
    for (std::size_t i = 0; i < _context.attributes.size(); ++i) {
        const GeoVisualiserAttributeEntry& entry = _context.attributes[i];
        if ((entry.name == v.attribute) && ((v.attributeClass == eGeoVisualiserClassAuto) || (v.attributeClass == entry.attributeClass))) {
            _attribute->setCurrentIndex(int(i) + 1);

            return;
        }
    }
    _attribute->addItem(QString::fromStdString(v.attribute) + tr(" (missing)"), kMissingItem);
    _attribute->setCurrentIndex(_attribute->count() - 1);
}

void
GeoVisualiserPanel::showSelected()
{
    const QList<QWidget*> children = _editor->findChildren<QWidget*>();
    for (QWidget* child : children) {
        child->blockSignals(true);
    }
    const bool selected = hasSelection();
    _editor->setEnabled(selected);
    _remove->setEnabled(selected);
    fillAttributes();
    if (selected) {
        const GeoVisualiser& v = _visualisers[std::size_t(_selected)];
        _active->setChecked(v.active);
        if (_name->text().toStdString() != v.name) {
            _name->setText(QString::fromStdString(v.name));
        }
        _type->setCurrentIndex(int(v.type));
        _attributeClass->setCurrentIndex(int(v.attributeClass));
        _colourMode->setCurrentIndex(int(v.colourMode));
        _rangeMode->setCurrentIndex(int(v.rangeMode));
        showValue(_rangeMin, v.rangeMin);
        showValue(_rangeMax, v.rangeMax);
        showValue(_rangeCentre, v.rangeCentre);
        showValue(_rangeWidth, v.rangeWidth);
        _outside->setCurrentIndex(int(v.outside));
        _reduction->setCurrentIndex(int(v.reduction));
        _ramp->setCurrentIndex(int(v.ramp));
        _markerStyle->setCurrentIndex(int(v.markerStyle));
        _vectorColour->setCurrentIndex(int(v.vectorColour));
        for (int c = 0; c < 3; ++c) {
            showValue(_fixedColour[c], double(v.fixedColour[std::size_t(c)]));
        }
        _visibility->setCurrentIndex(int(v.visibility));
    }
    for (QWidget* child : children) {
        child->blockSignals(false);
    }

    const bool colour = selected && (_visualisers[std::size_t(_selected)].type == eGeoVisualiserColour);
    const bool marker = selected && !colour;
    const GeoVisualiser current = selected ? _visualisers[std::size_t(_selected)] : GeoVisualiser();
    const bool ramped = colour && (current.colourMode == eGeoVisualiserColourRamped);
    const bool vector = marker && (current.markerStyle == eGeoVisualiserMarkerVector);
    _form->setRowVisible(_colourMode, colour);
    _form->setRowVisible(_rangeMode, ramped);
    _form->setRowVisible(_rangeInUse, ramped && (current.rangeMode == eGeoVisualiserRangeAuto));
    _form->setRowVisible(_rangeMin, ramped && (current.rangeMode == eGeoVisualiserRangeMinMax));
    _form->setRowVisible(_rangeMax, ramped && (current.rangeMode == eGeoVisualiserRangeMinMax));
    _form->setRowVisible(_rangeCentre, ramped && (current.rangeMode == eGeoVisualiserRangeCenterWidth));
    _form->setRowVisible(_rangeWidth, ramped && (current.rangeMode == eGeoVisualiserRangeCenterWidth));
    _form->setRowVisible(_outside, ramped);
    _form->setRowVisible(_reduction, ramped);
    _form->setRowVisible(_ramp, ramped);
    _form->setRowVisible(_markerStyle, marker);
    _form->setRowVisible(_vectorColour, vector);
    _form->setRowVisible(_fixedColourRow, marker && (!vector || (current.vectorColour == eGeoVisualiserVectorColourFixed)));
    _form->setRowVisible(_visibility, marker);
    showMessages();
}

void
GeoVisualiserPanel::showMessages()
{
    _message->clear();
    _note->clear();
    _rangeInUse->clear();
    if (!hasSelection()) {
        return;
    }
    const GeoVisualiser& v = _visualisers[std::size_t(_selected)];
    const std::optional<GeoVisualiser> painter = firstActiveColourVisualiser(_visualisers);
    const bool paints = (v.type == eGeoVisualiserColour) && painter && (*painter == v);

    if ((v.type == eGeoVisualiserColour) && v.active && painter && !paints) {
        _note->setText(tr("not painting: another Colour visualiser is active"));
    }
    if (paints && _context.paint.visualiser && (*_context.paint.visualiser == v)) {
        if (_context.paint.hasRange) {
            _rangeInUse->setText(tr("%1 to %2").arg(_context.paint.rangeMin, 0, 'g', 6).arg(_context.paint.rangeMax, 0, 'g', 6));
        }
        if (!_context.paint.error.empty()) {
            _message->setText(QString::fromStdString(_context.paint.error));

            return;
        }
    }
    if (_rangeInUse->text().isEmpty()) {
        _rangeInUse->setText(tr("not painted yet"));
    }
    if (v.attribute.empty()) {
        _message->setText(tr("Pick an attribute."));
    } else if (!_context.hasGeometry) {
        _message->setText(tr("No geometry is shown."));
    } else {
        const bool found = std::any_of(_context.attributes.begin(), _context.attributes.end(), [&v](const GeoVisualiserAttributeEntry& entry) {
            return (entry.name == v.attribute) && ((v.attributeClass == eGeoVisualiserClassAuto) || (v.attributeClass == entry.attributeClass));
        });
        if (!found) {
            _message->setText(tr("The attribute \"%1\" is not on the geometry shown.").arg(QString::fromStdString(v.attribute)));
        }
    }
}

void
GeoVisualiserPanel::edit(const std::function<void(GeoVisualiser&)>& change)
{
    if (!hasSelection()) {
        return;
    }
    change(_visualisers[std::size_t(_selected)]);
    rebuildTable();
    showSelected();
    commit();
}

void
GeoVisualiserPanel::commit()
{
    if (_callback) {
        _callback(_visualisers);
    }
}

void
GeoVisualiserPanel::addVisualiser()
{
    GeoVisualiser added;
    int number = int(_visualisers.size()) + 1;
    const auto taken = [this](const std::string& name) {
        return std::any_of(_visualisers.begin(), _visualisers.end(), [&name](const GeoVisualiser& v) { return v.name == name; });
    };
    while (taken("Visualiser " + std::to_string(number))) {
        ++number;
    }
    added.name = "Visualiser " + std::to_string(number);
    _visualisers.push_back(added);
    _selected = int(_visualisers.size()) - 1;
    rebuildTable();
    showSelected();
    commit();
}

void
GeoVisualiserPanel::removeVisualiser()
{
    if (!hasSelection()) {
        return;
    }
    _visualisers.erase(_visualisers.begin() + _selected);
    _selected = std::min(_selected, int(_visualisers.size()) - 1);
    rebuildTable();
    showSelected();
    commit();
}

NATRON_NAMESPACE_EXIT
