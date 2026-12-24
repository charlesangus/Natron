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

#include "KernelCodeDialog.h"

#include <algorithm>
#include <set>

#include <QGuiApplication>
#include <QPainter>
#include <QScreen>
#include <QScrollBar>
#include <QTextBlock>
#include <QVBoxLayout>
#include <QVariantList>

#include "Engine/Knob.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Nodes/Geometry/GeoKernelGraph.h"

#include "Gui/Gui.h"
#include "Gui/KernelSyntaxHighlighter.h"
#include "Gui/NodeGraph.h"
#include "Gui/NodeGui.h"

NATRON_NAMESPACE_ENTER

namespace {

const char* const kDialogObjectName = "kernelCodeDialog";

class KernelCodeGutter
    : public QWidget {
public:
    explicit KernelCodeGutter(KernelCodeView* edit)
        : QWidget(edit)
        , _edit(edit)
    {
    }

    virtual QSize sizeHint() const OVERRIDE FINAL
    {
        return QSize(_edit->gutterWidth(), 0);
    }

protected:
    virtual void paintEvent(QPaintEvent* event) OVERRIDE FINAL
    {
        _edit->paintGutter(event);
    }

private:
    KernelCodeView* _edit;
};

NodeGraph*
findInnerGraph(const NodePtr& graphNode)
{
    const NodeGroup* group = graphNode ? dynamic_cast<const NodeGroup*>(graphNode->getEffectInstance().get()) : nullptr;
    if (!group) {
        return nullptr;
    }
    if (NodeGraph* graph = dynamic_cast<NodeGraph*>(group->getNodeGraph())) {
        return graph;
    }
    NodesList inner;
    group->getActiveNodes(&inner);
    for (const NodePtr& node : inner) {
        const NodeGuiPtr gui = std::dynamic_pointer_cast<NodeGui>(node->getNodeGui());
        if (gui && gui->getDagGui()) {
            return gui->getDagGui();
        }
    }

    return nullptr;
}

} // namespace

KernelCodeView::KernelCodeView(QWidget* parent)
    : QPlainTextEdit(parent)
    , _gutter(new KernelCodeGutter(this))
{
    setReadOnly(true);
    setLineWrapMode(QPlainTextEdit::NoWrap);
    QFont mono = font();
    mono.setFamily(QString::fromUtf8("monospace"));
    mono.setStyleHint(QFont::Monospace);
    setFont(mono);
    new KernelSyntaxHighlighter(document(), "geometry");
    connect(this, &QPlainTextEdit::blockCountChanged, this, &KernelCodeView::updateGutterWidth);
    connect(this, &QPlainTextEdit::updateRequest, this, &KernelCodeView::updateGutter);
    updateGutterWidth();
}

int
KernelCodeView::gutterWidth() const
{
    int digits = 1;
    for (int n = std::max(1, blockCount()); n >= 10; n /= 10) {
        ++digits;
    }

    return 12 + fontMetrics().horizontalAdvance(QLatin1Char('9')) * digits;
}

void
KernelCodeView::updateGutterWidth()
{
    setViewportMargins(gutterWidth(), 0, 0, 0);
}

void
KernelCodeView::updateGutter(const QRect& rect,
                             int dy)
{
    if (dy) {
        _gutter->scroll(0, dy);
    } else {
        _gutter->update(0, rect.y(), _gutter->width(), rect.height());
    }
    if (rect.contains(viewport()->rect())) {
        updateGutterWidth();
    }
}

void
KernelCodeView::resizeEvent(QResizeEvent* event)
{
    QPlainTextEdit::resizeEvent(event);
    const QRect cr = contentsRect();
    _gutter->setGeometry(QRect(cr.left(), cr.top(), gutterWidth(), cr.height()));
}

void
KernelCodeView::paintGutter(QPaintEvent* event)
{
    QPainter painter(_gutter);
    painter.fillRect(event->rect(), palette().alternateBase());
    painter.setPen(palette().color(QPalette::Disabled, QPalette::Text));
    QTextBlock block = firstVisibleBlock();
    int top = qRound(blockBoundingGeometry(block).translated(contentOffset()).top());
    int bottom = top + qRound(blockBoundingRect(block).height());
    while (block.isValid() && (top <= event->rect().bottom())) {
        if (block.isVisible() && (bottom >= event->rect().top())) {
            painter.drawText(0, top, _gutter->width() - 6, fontMetrics().height(), Qt::AlignRight, QString::number(block.blockNumber() + 1));
        }
        block = block.next();
        top = bottom;
        bottom = top + qRound(blockBoundingRect(block).height());
    }
}

KernelCodeDialog::KernelCodeDialog(const NodePtr& graphNode,
                                   Gui* gui)
    : QDialog(gui)
    , _graphNode(graphNode)
    , _graph(findInnerGraph(graphNode))
    , _edit(new KernelCodeView(this))
{
    setObjectName(QString::fromUtf8(kDialogObjectName));
    setWindowTitle(tr("Generated Code - %1").arg(QString::fromUtf8(graphNode->getLabel_mt_safe().c_str())));
    setAttribute(Qt::WA_DeleteOnClose);
    setModal(false);

    QVBoxLayout* layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(_edit);

    // Leaves room on a 1920x1080 screen for the graph and the panels beside it.
    QSize size(900, 700);
    if (const QScreen* screen = QGuiApplication::primaryScreen()) {
        const QSize available = screen->availableGeometry().size();
        size = QSize(std::min(size.width(), available.width() * 2 / 3), std::min(size.height(), available.height() * 3 / 4));
    }
    resize(size);

    // Through the Gui, which every graph forwards to, so that a graph made after the dialog opened
    // is followed too.
    connect(gui, &Gui::nodeSelectionChanged, this, &KernelCodeDialog::refresh);
    connect(gui, &Gui::nodeGraphTopologyChanged, this, &KernelCodeDialog::refresh);
    for (const char* name : { kGeoKernelGraphParamGeneratedCode, kGeoKernelGraphParamCodeErrorLine }) {
        const KnobIPtr knob = graphNode->getKnobByName(name);
        if (knob) {
            connect(knob->getSignalSlotHandler().get(), &KnobSignalSlotHandler::valueChanged, this, [this](ViewSpec, int, int) { refresh(); });
        }
    }
    refresh();
}

KernelCodeDialog::~KernelCodeDialog()
{
}

void
KernelCodeDialog::showFor(Gui* gui,
                          const NodePtr& graphNode)
{
    if (!gui || !graphNode) {
        return;
    }
    for (KernelCodeDialog* open : gui->findChildren<KernelCodeDialog*>(QString::fromUtf8(kDialogObjectName))) {
        if (open->_graphNode.lock() == graphNode) {
            open->raise();
            open->activateWindow();

            return;
        }
    }
    KernelCodeDialog* dialog = new KernelCodeDialog(graphNode, gui);
    dialog->show();
}

void
KernelCodeDialog::refresh()
{
    const NodePtr node = _graphNode.lock();
    const GeoKernelGraph* graph = node ? dynamic_cast<const GeoKernelGraph*>(node->getEffectInstance().get()) : nullptr;
    if (!graph) {
        return;
    }
    const GeoKernelGraph::CodeSnapshot snapshot = graph->getCodeSnapshot();
    const QString code = QString::fromStdString(snapshot.source);
    if (code != _shownCode) {
        const int scroll = _edit->verticalScrollBar()->value();
        _edit->setPlainText(code);
        _edit->verticalScrollBar()->setValue(scroll);
        _shownCode = code;
    }

    std::set<int> lines;
    if (!_graph) {
        _graph = findInnerGraph(node);
    }
    if (_graph) {
        for (const NodeGuiPtr& selected : _graph->getSelectedNodes()) {
            const NodePtr selectedNode = selected ? selected->getNode() : NodePtr();
            const std::map<NodePtr, std::vector<int>>::const_iterator found = snapshot.nodeLines.find(selectedNode);
            if (found != snapshot.nodeLines.end()) {
                lines.insert(found->second.begin(), found->second.end());
            }
        }
    }

    QList<QTextEdit::ExtraSelection> selections;
    const auto addLine = [this, &selections](int line, const QColor& color) {
        const QTextBlock block = _edit->document()->findBlockByNumber(line - 1);
        if (!block.isValid()) {
            return;
        }
        QTextEdit::ExtraSelection selection;
        selection.format.setBackground(color);
        selection.format.setProperty(QTextFormat::FullWidthSelection, true);
        selection.cursor = QTextCursor(block);
        selections.append(selection);
    };
    QVariantList highlighted;
    for (const int line : lines) {
        addLine(line, QColor(70, 130, 200, 90));
        highlighted.append(line);
    }
    if (snapshot.errorLine > 0) {
        addLine(snapshot.errorLine, QColor(210, 60, 60, 130));
    }
    _edit->setExtraSelections(selections);

    setProperty("highlightedLines", highlighted);
    setProperty("errorLine", snapshot.errorLine);
    setProperty("lineCount", _edit->document()->blockCount());
}

NATRON_NAMESPACE_EXIT

#include "moc_KernelCodeDialog.cpp"
