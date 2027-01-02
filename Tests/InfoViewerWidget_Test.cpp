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

#include "Global/Macros.h"

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QEvent>
#include <QObject>
#include <QPoint>
#include <QWidget>

#include "Engine/ImageLayerDesc.h"

#include "Gui/InfoViewerWidget.h"

NATRON_NAMESPACE_USING

namespace {

// Counts the layout requests delivered to a widget or anything inside or around it: each one lays
// out the bar and, through its row, the viewer pane holding it.
class LayoutRequestCounter
    : public QObject {
public:
    explicit LayoutRequestCounter(QWidget* watched)
        : count(0)
        , _watched(watched)
    {
    }

    virtual bool eventFilter(QObject* receiver,
                             QEvent* event) OVERRIDE FINAL
    {
        if ((event->type() == QEvent::LayoutRequest) && receiver->isWidgetType()) {
            QWidget* widget = static_cast<QWidget*>(receiver);
            if ((widget == _watched) || _watched->isAncestorOf(widget) || widget->isAncestorOf(_watched)) {
                ++count;
            }
        }

        return false;
    }

    int count;

private:
    QWidget* _watched;
};

// One processEvents() pass only delivers the events posted before it started, and a delivered
// layout request posts the next one up the parent chain, so this passes until a pass lays nothing
// out.
void
settle(QWidget* watched)
{
    for (int pass = 0; pass < 100; ++pass) {
        LayoutRequestCounter counter(watched);
        qApp->installEventFilter(&counter);
        QCoreApplication::processEvents();
        qApp->removeEventFilter(&counter);
        if (counter.count == 0) {
            return;
        }
    }
}

void
hover(InfoViewerWidget& bar,
      int i)
{
    bar.setMousePos(QPoint(i * 37 % 4096, i * 53 % 2160));
    bar.setColorValid(i % 7 != 0);
    bar.setColorApproximated(i % 5 == 0);
    bar.setColorSource(i % 3 == 0, i % 11 == 0);
    bar.setColor(i * 0.013f, 1.f - i * 0.007f, i * 0.0031f, 1.f);
}

} // namespace

TEST(InfoViewerWidget, PointerMovesLayNothingOut)
{
    QWidget pane;
    InfoViewerWidget* bar = new InfoViewerWidget(QString::fromUtf8("A"), &pane);
    bar->setImageFormat(ImageLayerDesc::getRGBAComponents(), eImageBitDepthFloat);
    pane.resize(1920, 40);
    bar->resize(1920, bar->height());
    pane.show();
    bar->showColorInfo();
    bar->showMouseInfo();

    // The labels grow to the widest text they have shown, and which hover text is widest depends on
    // the font's glyph widths, so a first pass of the same moves grows them before counting.
    for (int i = 1; i <= 200; ++i) {
        hover(*bar, i);
    }
    settle(bar);

    LayoutRequestCounter counter(bar);
    qApp->installEventFilter(&counter);
    for (int i = 1; i <= 200; ++i) {
        hover(*bar, i);
        QCoreApplication::processEvents();
    }
    settle(bar);
    qApp->removeEventFilter(&counter);

    EXPECT_EQ(0, counter.count);
}

TEST(InfoViewerWidget, WiderTextStillGrowsItsLabel)
{
    QWidget pane;
    InfoViewerWidget* bar = new InfoViewerWidget(QString::fromUtf8("A"), &pane);
    bar->setImageFormat(ImageLayerDesc::getRGBAComponents(), eImageBitDepthFloat);
    pane.resize(1920, 40);
    pane.show();
    bar->showMouseInfo();
    bar->setMousePos(QPoint(1, 1));
    settle(bar);

    LayoutRequestCounter counter(bar);
    qApp->installEventFilter(&counter);
    bar->setMousePos(QPoint(-1234567, -1234567));
    QCoreApplication::processEvents();
    qApp->removeEventFilter(&counter);

    EXPECT_LT(0, counter.count);
}
