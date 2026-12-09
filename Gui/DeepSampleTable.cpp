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

#include "DeepSampleTable.h"

#include <functional>
#include <map>
#include <string>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QAbstractItemView>
#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QColor>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QHideEvent>
#include <QLabel>
#include <QMenu>
#include <QPointer>
#include <QShowEvent>
#include <QStringList>
#include <QTableWidget>
#include <QTableWidgetItem>
#include <QVBoxLayout>
#include <QWidget>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Engine/AppManager.h"
#include "Engine/KnobTypes.h"
#include "Engine/Nodes/Deep/DeepSample.h"
#include "Engine/Settings.h"

NATRON_NAMESPACE_ENTER

namespace {
DeepSampleNode*
deepSampleOf(const KnobIPtr& knob)
{
    return knob ? dynamic_cast<DeepSampleNode*>(knob->getHolder()) : 0;
}

// A knob's _show() and _hide() only follow the knob's own visibility, not the settings panel's,
// so opening and closing the panel are caught here: a child's show and hide events also fire when
// its window is shown or hidden.
class VisibilityNotifyingWidget
    : public QWidget {
public:
    VisibilityNotifyingWidget(QWidget* parent,
                              const std::function<void()>& onShow,
                              const std::function<void()>& onHide)
        : QWidget(parent)
        , _onShow(onShow)
        , _onHide(onHide)
    {
    }

protected:
    virtual void showEvent(QShowEvent* e) OVERRIDE
    {
        QWidget::showEvent(e);
        if (_onShow) {
            _onShow();
        }
    }

    virtual void hideEvent(QHideEvent* e) OVERRIDE
    {
        QWidget::hideEvent(e);
        if (_onHide) {
            _onHide();
        }
    }

private:
    std::function<void()> _onShow;
    std::function<void()> _onHide;
};
} // anon namespace

bool
DeepSampleTable::isTableKnob(const KnobIPtr& knob)
{
    return deepSampleOf(knob) && (knob->getName() == kDeepSampleParamSamples);
}

DeepSampleTable::DeepSampleTable(KnobIPtr knob,
                                 KnobGuiContainerI* container)
    : KnobGui(knob, container)
    , _knob(knob)
    , _container(0)
    , _status(0)
    , _table(0)
{
}

DeepSampleTable::~DeepSampleTable()
{
}

KnobIPtr
DeepSampleTable::getKnob() const
{
    return _knob.lock();
}

void
DeepSampleTable::createWidget(QHBoxLayout* layout)
{
    QPointer<DeepSampleTable> self(this);
    const std::function<void()> onShow = [self]() {
        if (self) {
            self->requestRefresh();
        }
    };
    const std::function<void()> onHide = [self]() {
        if (self) {
            self->cancelRefresh();
        }
    };
    _container = new VisibilityNotifyingWidget(layout->parentWidget(), onShow, onHide);
    _container->setObjectName(QString::fromUtf8("DeepSampleTable"));
    _container->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    QVBoxLayout* column = new QVBoxLayout(_container);
    column->setContentsMargins(0, 0, 0, 0);
    column->setSpacing(TO_DPIY(2));

    _status = new QLabel(_container);
    _status->setObjectName(QString::fromUtf8("DeepSampleStatus"));
    _status->setTextInteractionFlags(Qt::TextSelectableByMouse);
    column->addWidget(_status);

    _table = new QTableWidget(_container);
    _table->setObjectName(QString::fromUtf8("DeepSampleTableWidget"));
    _table->setToolTip(tr("Every sample at Position on the current frame, in the order the Source "
                          "stores them, or composited front to back when Accumulate is on. "
                          "Right-click to copy the selected cells or the whole table."));
    _table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    _table->setSelectionMode(QAbstractItemView::ExtendedSelection);
    _table->setSelectionBehavior(QAbstractItemView::SelectItems);
    _table->setContextMenuPolicy(Qt::CustomContextMenu);
    _table->verticalHeader()->setVisible(false);
    _table->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    _table->horizontalHeader()->setStretchLastSection(true);
    _table->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    _table->setMinimumHeight(TO_DPIY(160));
    _table->setMaximumHeight(TO_DPIY(480));
    QObject::connect(_table, SIGNAL(customContextMenuRequested(QPoint)), this, SLOT(onContextMenuRequested(QPoint)));
    column->addWidget(_table);

    layout->addWidget(_container);
    rebuild();
}

void
DeepSampleTable::removeSpecificGui()
{
    if (_container) {
        _container->deleteLater();
        _container = 0;
        _status = 0;
        _table = 0;
    }
}

void
DeepSampleTable::_hide()
{
    if (_container) {
        _container->hide();
    }
    cancelRefresh();
}

void
DeepSampleTable::_show()
{
    if (_container) {
        KnobGui::showWidget(_container);
    }
    requestRefresh();
}

void
DeepSampleTable::updateGUI(int /*dimension*/)
{
    rebuild();
}

void
DeepSampleTable::requestRefresh()
{
    DeepSampleNode* node = deepSampleOf(getKnob());

    if (node) {
        node->requestRefresh();
    }
}

void
DeepSampleTable::cancelRefresh()
{
    DeepSampleNode* node = deepSampleOf(getKnob());

    if (node) {
        node->cancelRefresh();
    }
}

void
DeepSampleTable::rebuild()
{
    if (!_table || !_status) {
        return;
    }
    // Cell and header text follow the application text colour setting, like knob labels.
    double textR, textG, textB;
    appPTR->getCurrentSettings()->getTextColor(&textR, &textG, &textB);
    QColor textColor;
    textColor.setRgbF(qBound(0., textR, 1.), qBound(0., textG, 1.), qBound(0., textB, 1.));
    const QString sheet = QString::fromUtf8("QTableWidget { color: %1; } QHeaderView::section { color: %1; }")
                              .arg(textColor.name());
    if (_table->styleSheet() != sheet) {
        _table->setStyleSheet(sheet);
    }

    KnobStringPtr knob = std::dynamic_pointer_cast<KnobString>(getKnob());
    const QString text = knob ? QString::fromUtf8(knob->getValue().c_str()) : QString();
    const QStringList lines = text.split(QLatin1Char('\n'));

    _status->setText(lines.isEmpty() ? QString() : lines.front());

    const QStringList header = (lines.size() > 1) ? lines[1].split(QLatin1Char('\t')) : QStringList();
    _table->clear();
    _table->setColumnCount(header.size());
    _table->setHorizontalHeaderLabels(header);
    _table->setRowCount((lines.size() > 2) ? (lines.size() - 2) : 0);
    for (int r = 2; r < lines.size(); ++r) {
        const QStringList cells = lines[r].split(QLatin1Char('\t'));
        for (int c = 0; (c < cells.size()) && (c < header.size()); ++c) {
            QTableWidgetItem* item = new QTableWidgetItem(cells[c]);
            item->setTextAlignment(Qt::AlignRight | Qt::AlignVCenter);
            _table->setItem(r - 2, c, item);
        }
    }
}

QString
DeepSampleTable::selectedCellsText() const
{
    if (!_table) {
        return QString();
    }
    // Rows and columns in table order, whatever order the cells were selected in.
    std::map<int, std::map<int, QString>> cells;
    const QList<QTableWidgetItem*> selected = _table->selectedItems();
    for (int i = 0; i < selected.size(); ++i) {
        cells[selected[i]->row()][selected[i]->column()] = selected[i]->text();
    }

    QStringList lines;
    for (std::map<int, std::map<int, QString>>::const_iterator row = cells.begin(); row != cells.end(); ++row) {
        QStringList values;
        for (std::map<int, QString>::const_iterator cell = row->second.begin(); cell != row->second.end(); ++cell) {
            values.push_back(cell->second);
        }
        lines.push_back(values.join(QLatin1Char('\t')));
    }

    return lines.join(QLatin1Char('\n'));
}

QString
DeepSampleTable::allCellsText() const
{
    if (!_table) {
        return QString();
    }
    QStringList lines;
    QStringList header;
    for (int c = 0; c < _table->columnCount(); ++c) {
        const QTableWidgetItem* item = _table->horizontalHeaderItem(c);
        header.push_back(item ? item->text() : QString());
    }
    if (!header.isEmpty()) {
        lines.push_back(header.join(QLatin1Char('\t')));
    }
    for (int r = 0; r < _table->rowCount(); ++r) {
        QStringList values;
        for (int c = 0; c < _table->columnCount(); ++c) {
            const QTableWidgetItem* item = _table->item(r, c);
            values.push_back(item ? item->text() : QString());
        }
        lines.push_back(values.join(QLatin1Char('\t')));
    }

    return lines.join(QLatin1Char('\n'));
}

void
DeepSampleTable::copySelected()
{
    QApplication::clipboard()->setText(selectedCellsText());
}

void
DeepSampleTable::copyAll()
{
    QApplication::clipboard()->setText(allCellsText());
}

void
DeepSampleTable::onContextMenuRequested(const QPoint& pos)
{
    if (!_table) {
        return;
    }
    QMenu menu(_table);
    QAction* copy = menu.addAction(tr("Copy"));
    copy->setEnabled(!_table->selectedItems().isEmpty());
    QObject::connect(copy, SIGNAL(triggered()), this, SLOT(copySelected()));
    QAction* copyAllAction = menu.addAction(tr("Copy All"));
    copyAllAction->setEnabled(_table->rowCount() > 0);
    QObject::connect(copyAllAction, SIGNAL(triggered()), this, SLOT(copyAll()));
    menu.exec(_table->viewport()->mapToGlobal(pos));
}

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_DeepSampleTable.cpp"
