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

#include "FloatingWidget.h"

#include <cassert>
#include <algorithm> // min, max
#include <stdexcept>

#include <QSize>
#include <QHBoxLayout>
#include <QApplication> // qApp

#include <QScreen>
#include <QWindow>

#include "Engine/Project.h"
#include "Gui/FloatPaneTrace.h"
#include "Gui/Gui.h"
#include "Gui/GuiAppInstance.h"
#include "Gui/Splitter.h"
#include "Gui/TabWidget.h"
#include <QScrollArea>

NATRON_NAMESPACE_ENTER

FloatingWidget::FloatingWidget(Gui* gui,
                               QWidget* parent)
    : QWidget(parent, Qt::Tool) // use Qt::Tool instead of Qt::Window to get a minimal titlebar
    , SerializableWindow()
    , _embeddedWidget(0)
    , _scrollArea(0)
    , _layout(0)
    , _gui(gui)
{
    setAttribute(Qt::WA_DeleteOnClose, true);
    if (gui) {
        ProjectPtr project = gui->getApp()->getProject();
        QObject::connect( project.get(), SIGNAL(projectNameChanged(QString,bool)), this, SLOT(onProjectNameChanged(QString,bool)) );
        onProjectNameChanged(project->getProjectPath(), false);
    }
    _layout = new QVBoxLayout(this);
    _layout->setContentsMargins(0, 0, 0, 0);
    _scrollArea = new QScrollArea(this);
    _layout->addWidget(_scrollArea);
    _scrollArea->setWidgetResizable(true);
}

void
FloatingWidget::onProjectNameChanged(const QString& filePath,
                                     bool modified)
{
    // handles window title and appearance formatting
    // http://doc.qt.io/qt-4.8/qwidget.html#windowModified-prop
    setWindowModified(modified);
    // http://doc.qt.io/qt-4.8/qwidget.html#windowFilePath-prop
    setWindowFilePath(filePath);
}

static void
closeWidgetRecursively(QWidget* w)
{
    Splitter* isSplitter = dynamic_cast<Splitter*>(w);
    TabWidget* isTab = dynamic_cast<TabWidget*>(w);

    if (!isSplitter && !isTab) {
        return;
    }

    if (isTab) {
        isTab->closePane();
    } else {
        assert(isSplitter);
        for (int i = 0; i < isSplitter->count(); ++i) {
            closeWidgetRecursively( isSplitter->widget(i) );
        }
    }
}

FloatingWidget::~FloatingWidget()
{
    if (_embeddedWidget) {
        closeWidgetRecursively(_embeddedWidget);
    }
}

void
FloatingWidget::setWidget(QWidget* w, const QSize& minSize)
{
    assert(w);
    if (_embeddedWidget) {
        return;
    }
    // Read before the reparent: the resizable scroll area may resize w to its viewport.
    const QSize widgetSize = w->size().expandedTo(minSize);
    embedWidget(w);
    showEmbeddedWidget(widgetSize);
}

void
FloatingWidget::embedWidget(QWidget* w)
{
    assert(w);
    if (_embeddedWidget) {
        return;
    }
    _embeddedWidget = w;
    FloatPaneTrace::Laps trace;
    _scrollArea->setWidget(w);
    trace.lap("FloatingWidget-reparent");
}

void
FloatingWidget::showEmbeddedWidget(const QSize& requestedSize)
{
    QWidget* w = _embeddedWidget;
    assert(w);
    if (!w) {
        return;
    }
    QSize widgetSize = requestedSize;
    FloatPaneTrace::Laps trace;
    w->setVisible(true);
    w->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);

    QScreen* screen = QGuiApplication::screenAt(w->mapToGlobal(w->rect().center()));
    if (!screen && parentWidget() && parentWidget()->window()->windowHandle()) {
        screen = parentWidget()->window()->windowHandle()->screen();
    }
    if (!screen) {
        screen = QGuiApplication::primaryScreen();
    }
    assert(screen != nullptr);
    const QRect geom = screen->availableGeometry();

    // availableGeometry() bounds the window frame, not the client area. Borrow the frame
    // thickness from the main window, since this one has no frame until it is shown.
    int frameW = 0;
    int frameH = 40;
    if (parentWidget() && parentWidget()->isWindow() && parentWidget()->isVisible()) {
        const QRect fg = parentWidget()->frameGeometry();
        const QRect cg = parentWidget()->geometry();
        frameW = std::max(0, fg.width() - cg.width());
        frameH = std::max(0, fg.height() - cg.height());
    }

    widgetSize.setWidth(std::min(widgetSize.width(), geom.width() - frameW));
    widgetSize.setHeight(std::min(widgetSize.height(), geom.height() - frameH));
    resize(widgetSize);

    // Keep the whole frame, title bar included, on that screen.
    const QSize outer(widgetSize.width() + frameW, widgetSize.height() + frameH);
    QPoint topLeft = pos();
    if (!geom.contains(topLeft) || topLeft.x() + outer.width() > geom.right() + 1
        || topLeft.y() + outer.height() > geom.bottom() + 1) {
        topLeft.setX(std::max(geom.left(), std::min(topLeft.x(), geom.right() + 1 - outer.width())));
        topLeft.setY(std::max(geom.top() + frameH, std::min(topLeft.y(), geom.bottom() + 1 - outer.height() + frameH)));
        move(topLeft);
    }
    trace.lap("FloatingWidget-geometry");
    show();
    trace.lap("FloatingWidget-show");
}

void
FloatingWidget::removeEmbeddedWidget()
{
    if (!_embeddedWidget) {
        return;
    }
    _scrollArea->takeWidget();
    _embeddedWidget = 0;
    // _embeddedWidget->setVisible(false);
    hide();
}

void
FloatingWidget::moveEvent(QMoveEvent* e)
{
    QWidget::moveEvent(e);
    QPoint p = pos();

    setMtSafePosition( p.x(), p.y() );
}

void
FloatingWidget::resizeEvent(QResizeEvent* e)
{
    QWidget::resizeEvent(e);

    setMtSafeWindowSize( width(), height() );
}

void
FloatingWidget::closeEvent(QCloseEvent* e)
{
    Q_EMIT closed();

    closeWidgetRecursively(_embeddedWidget);
    removeEmbeddedWidget();
    _gui->unregisterFloatingWindow(this);
    QWidget::closeEvent(e);
}

NATRON_NAMESPACE_EXIT

NATRON_NAMESPACE_USING
#include "moc_FloatingWidget.cpp"
