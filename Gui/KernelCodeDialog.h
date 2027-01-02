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

#ifndef KERNELCODEDIALOG_H
#define KERNELCODEDIALOG_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <QDialog>
#include <QPlainTextEdit>
#include <QPointer>
#include <QTextEdit>

#include <string>

#include "Engine/EngineFwd.h"
#include "Gui/GuiFwd.h"
#include "Gui/ScriptTextEdit.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief A read-only code view with a line-number gutter, highlighted for one kernel catalogue
 * context.
 **/
class KernelCodeView
    : public LineNumberedPlainTextEdit {
    Q_OBJECT

public:
    KernelCodeView(const std::string& contextId,
                   QWidget* parent);

    /** @brief Sets the line marks the view keeps across cursor moves. */
    void setLineMarks(const QList<QTextEdit::ExtraSelection>& marks);

private:
    QList<QTextEdit::ExtraSelection> _marks;
};

/**
 * @brief Shows the code a geometry kernel graph generates, with the lines of the nodes selected in
 * its graph and the line that failed to compile highlighted. Not modal; it follows the graph.
 *
 * Scripts find it by objectName() and read the dynamic properties "highlightedLines" (the
 * 1-based lines of the selected nodes, ascending, as a list of ints), "errorLine" (the 1-based
 * line that failed to compile, or 0) and "lineCount".
 **/
class KernelCodeDialog
    : public QDialog {
    Q_OBJECT

public:
    /** @brief Shows the dialog of graphNode, a KernelCodeSource, or raises the one already open. */
    static void showFor(Gui* gui, const NodePtr& graphNode);

    virtual ~KernelCodeDialog();

private Q_SLOTS:

    void refresh();

private:
    KernelCodeDialog(const NodePtr& graphNode, Gui* gui);

    NodeWPtr _graphNode;
    QPointer<NodeGraph> _graph;
    KernelCodeView* _edit;
    QString _shownCode;
};

NATRON_NAMESPACE_EXIT

#endif // KERNELCODEDIALOG_H
