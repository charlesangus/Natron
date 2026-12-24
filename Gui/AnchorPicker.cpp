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

#include "AnchorPicker.h"

#include <string>
#include <vector>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QColor>
#include <QEvent>
#include <QIcon>
#include <QKeyEvent>
#include <QListWidget>
#include <QPainter>
#include <QPixmap>
#include <QStringList>
#include <QTextDocument>
#include <QVBoxLayout>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"

#include "Gui/AnchorPickerMatch.h"
#include "Gui/LineEdit.h"
#include "Gui/NodeGraph.h"
#include "Gui/NodeGui.h"

NATRON_NAMESPACE_ENTER

namespace {
const int kSwatchSize = 12;
const QColor kDefaultAnchorColor(0x6f, 0x33, 0x99);

// Both Backdrop texts are rich-text knobs that the graph renders as HTML with newlines as breaks,
// so the plain text a user sees comes from rendering it the same way.
QString
firstDisplayedLine(const Node& node,
                   const char* knobName)
{
    KnobString* knob = dynamic_cast<KnobString*>(node.getKnobByName(knobName).get());
    if (!knob) {
        return QString();
    }
    QString html = QString::fromUtf8(knob->getValue().c_str());
    html.replace(QString::fromUtf8("\n"), QString::fromUtf8("<br>"));
    QTextDocument document;
    document.setHtml(html);
    const QStringList lines = document.toPlainText().split(QLatin1Char('\n'));
    for (const QString& line : lines) {
        const QString trimmed = line.trimmed();
        if (!trimmed.isEmpty()) {
            return trimmed;
        }
    }

    return QString();
}

QIcon
swatchIcon(const QColor& color)
{
    QPixmap pixmap(kSwatchSize, kSwatchSize);

    pixmap.fill(color);

    return QIcon(pixmap);
}

QIcon
frameIcon()
{
    QPixmap pixmap(kSwatchSize, kSwatchSize);

    pixmap.fill(Qt::transparent);
    QPainter painter(&pixmap);
    painter.setPen(QPen(QColor(0xb0, 0xb0, 0xb0), 1, Qt::DashLine));
    painter.drawRect(0, 0, kSwatchSize - 1, kSwatchSize - 1);

    return QIcon(pixmap);
}

QColor
anchorColor(const NodePtr& node)
{
    double r, g, b;

    if (node->getColor(&r, &g, &b)) {
        return QColor::fromRgbF(qBound(0., r, 1.), qBound(0., g, 1.), qBound(0., b, 1.));
    }

    return kDefaultAnchorColor;
}

struct Entry {
    NodeGuiWPtr node;
    QString label;
    bool isAnchor;
};
} // anonymous namespace

struct AnchorPicker::Implementation {
    NodeGraph* graph;
    AnchorPicker::Mode mode;
    QPointF scenePos;
    LineEdit* filter;
    QListWidget* list;
    std::vector<Entry> entries;
    std::vector<std::string> labels;

    Implementation(NodeGraph* graph,
                   AnchorPicker::Mode mode,
                   const QPointF& scenePos)
        : graph(graph)
        , mode(mode)
        , scenePos(scenePos)
        , filter(nullptr)
        , list(nullptr)
    {
    }
};

AnchorPicker::AnchorPicker(NodeGraph* graph,
                           Mode mode,
                           const QPointF& scenePos,
                           QWidget* parent)
    : QDialog(parent)
    , _imp(new Implementation(graph, mode, scenePos))
{
    setObjectName(QString::fromUtf8("anchorPicker"));
    setWindowFlags(Qt::Popup);
    setAttribute(Qt::WA_DeleteOnClose);

    const NodesGuiList nodes = graph->getAllActiveNodes_mt_safe();
    for (const NodeGuiPtr& gui : nodes) {
        const NodePtr node = gui->getNode();

        if (node->getPluginID() == PLUGINID_NATRON_ANCHOR) {
            Entry entry = { gui, QString::fromUtf8(node->getLabel_mt_safe().c_str()), true };
            _imp->entries.push_back(entry);
        } else if ((mode == eModeFind) && node->isBackdropNode()) {
            // A Backdrop paints two texts: its body "Label" and, beside its name, the Node tab's
            // "Name label". Either one is what a user reads on the frame.
            QString first = firstDisplayedLine(*node, "Label");
            if (first.isEmpty()) {
                first = firstDisplayedLine(*node, kUserLabelKnobName);
            }
            if (!first.isEmpty()) {
                Entry entry = { gui, first, false };
                _imp->entries.push_back(entry);
            }
        }
    }
    for (const Entry& entry : _imp->entries) {
        _imp->labels.push_back(entry.label.toUtf8().toStdString());
    }

    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(4, 4, 4, 4);

    _imp->filter = new LineEdit(this);
    _imp->filter->setObjectName(QString::fromUtf8("anchorPickerFilter"));
    _imp->filter->setPlaceholderText(mode == eModeFind ? tr("Find anchor") : tr("Link to anchor"));
    _imp->filter->setToolTip(tr("Type some of the letters of a name. Contiguous matches come first."));
    _imp->filter->installEventFilter(this);
    layout->addWidget(_imp->filter);

    _imp->list = new QListWidget(this);
    _imp->list->setObjectName(QString::fromUtf8("anchorPickerList"));
    _imp->list->setSelectionMode(QAbstractItemView::SingleSelection);
    _imp->list->setFocusPolicy(Qt::NoFocus);
    _imp->list->setMinimumSize(280, 200);
    layout->addWidget(_imp->list);

    QObject::connect(_imp->filter, SIGNAL(textChanged(QString)), this, SLOT(onFilterChanged(QString)));
    QObject::connect(_imp->filter, SIGNAL(returnPressed()), this, SLOT(acceptCurrent()));
    QObject::connect(_imp->list, SIGNAL(itemActivated(QListWidgetItem*)), this, SLOT(acceptCurrent()));

    onFilterChanged(QString());
    _imp->filter->setFocus();
}

AnchorPicker::~AnchorPicker()
{
}

// A deleted node is only deactivated and stays alive in the undo stack, so a live weak pointer is not enough.
static NodeGuiPtr
liveNode(const Entry& entry,
         NodeGraph* graph)
{
    const NodeGuiPtr gui = entry.node.lock();
    const NodePtr node = gui ? gui->getNode() : NodePtr();

    if (!node || !node->isActivated() || (node->getGroup() != graph->getGroup())) {
        return NodeGuiPtr();
    }

    return gui;
}

void
AnchorPicker::onFilterChanged(const QString& filter)
{
    const std::vector<std::size_t> order = anchorPickerRank(filter.toUtf8().toStdString(), _imp->labels);
    const QIcon frame = frameIcon();

    _imp->list->clear();
    for (std::size_t index : order) {
        const Entry& entry = _imp->entries[index];
        const NodeGuiPtr gui = liveNode(entry, _imp->graph);
        if (!gui) {
            continue;
        }
        QListWidgetItem* item = new QListWidgetItem(entry.isAnchor ? swatchIcon(anchorColor(gui->getNode())) : frame,
                                                    entry.label, _imp->list);

        item->setData(Qt::UserRole, static_cast<int>(index));
    }
    if (_imp->list->count() > 0) {
        _imp->list->setCurrentRow(0);
    }
}

void
AnchorPicker::acceptCurrent()
{
    const QListWidgetItem* item = _imp->list->currentItem();

    if (!item) {
        return;
    }
    const NodeGuiPtr node = liveNode(_imp->entries[item->data(Qt::UserRole).toInt()], _imp->graph);

    if (!node) {
        // Deleted or moved out of this level while the picker was open: keep it open on the live entries.
        onFilterChanged(_imp->filter->text());

        return;
    }
    NodeGraph* graph = _imp->graph;
    const AnchorPicker::Mode mode = _imp->mode;
    const QPointF scenePos = _imp->scenePos;

    close();
    if (mode == eModeFind) {
        graph->jumpToNode(node);
    } else {
        graph->createLinkToAnchor(node, scenePos);
    }
}

bool
AnchorPicker::eventFilter(QObject* watched,
                          QEvent* event)
{
    if ((watched == _imp->filter) && (event->type() == QEvent::KeyPress)) {
        const int key = static_cast<QKeyEvent*>(event)->key();
        const int count = _imp->list->count();

        if (key == Qt::Key_Escape) {
            close();

            return true;
        }
        if (((key == Qt::Key_Up) || (key == Qt::Key_Down)) && (count > 0)) {
            const int step = (key == Qt::Key_Up) ? -1 : 1;

            _imp->list->setCurrentRow(qBound(0, _imp->list->currentRow() + step, count - 1));

            return true;
        }
    }

    return QDialog::eventFilter(watched, event);
}

NATRON_NAMESPACE_EXIT

#include "moc_AnchorPicker.cpp"
