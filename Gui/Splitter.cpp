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

#include "Splitter.h"

#include <algorithm>
#include <cassert>
#include <stdexcept>

NATRON_NAMESPACE_ENTER

Splitter::Splitter(QWidget* parent)
    : QSplitter(parent)
    , _lock()
    , _sizesKept(false)
{
    setMouseTracking(true);
    QObject::connect(this, &QSplitter::splitterMoved, this, [this](int, int) {
        _sizesKept = true;
    });
}

Splitter::Splitter(Qt::Orientation orientation,
                   QWidget* parent)
    : QSplitter(orientation, parent)
    , _lock()
    , _sizesKept(false)
{
    setMouseTracking(true);
    QObject::connect(this, &QSplitter::splitterMoved, this, [this](int, int) {
        _sizesKept = true;
    });
}

void
Splitter::addWidget_mt_safe(QWidget * widget)
{
    QMutexLocker l(&_lock);

    //widget->setParent(this);
    addWidget(widget);
}

QString
Splitter::serializeNatron() const
{
    QMutexLocker l(&_lock);

    QList<int> list = sizes();
    if (list.size() == 2) {
        return QString::fromUtf8("%1 %2").arg(list[0]).arg(list[1]);
    }

    return QString();
}

void
Splitter::restoreNatron(const QString & serialization)
{
    QMutexLocker l(&_lock);
    QStringList list = serialization.split( QLatin1Char(' ') );

    assert(list.size() == 2);
    QList<int> s;
    s << list[0].toInt() << list[1].toInt();
    if ( (s[0] == 0) || (s[1] == 0) ) {
        int mean = (s[0] + s[1]) / 2;
        s[0] = s[1] = mean;
    }
    setSizes(s);
    _sizesKept = true;
}

QByteArray
Splitter::saveState_mt_safe() const
{
    QMutexLocker l(&_lock);

    return saveState();
}

void
Splitter::setSizes_mt_safe(const QList<int> & list)
{
    QMutexLocker l(&_lock);

    setSizes(list);
}

void
Splitter::setObjectName_mt_safe(const QString & str)
{
    QMutexLocker l(&_lock);

    setObjectName(str);
}

QString
Splitter::objectName_mt_safe() const
{
    QMutexLocker l(&_lock);

    return objectName();
}

void
Splitter::insertChild_mt_safe(int i,
                              QWidget* w)
{
    QMutexLocker l(&_lock);

    insertWidget(i, w);
    //w->setParent(this);
}

void
Splitter::removeChild_mt_safe(QWidget* w)
{
    QMutexLocker l(&_lock);

    w->setParent(NULL);
}

void
Splitter::getChildren_mt_safe(std::list<QWidget*> & children) const
{
    QMutexLocker l(&_lock);

    for (int i = 0; i < count(); ++i) {
        children.push_back( widget(i) );
    }
}

void
Splitter::offerRoom(QWidget* child,
                    int extra)
{
    QMutexLocker l(&_lock);

    if (_sizesKept) {
        return;
    }
    _sizesKept = true;
    const int index = indexOf(child);
    if ((index < 0) || (extra <= 0)) {
        return;
    }
    QList<int> s = sizes();
    const bool vertical = orientation() == Qt::Vertical;
    int given = 0;
    // Nearest neighbours give first, so the widgets far from child keep their sizes when they can.
    for (int distance = 1; (given < extra) && (distance < s.size()); ++distance) {
        for (int other = index - distance; other <= index + distance; other += 2 * distance) {
            if ((other < 0) || (other >= s.size()) || (given >= extra)) {
                continue;
            }
            QWidget* w = widget(other);
            if (!w || w->isHidden() || (s[other] <= 0)) {
                continue;
            }
            const QSize minimum = w->minimumSizeHint().expandedTo(w->minimumSize());
            const int spare = s[other] - (vertical ? minimum.height() : minimum.width());
            const int taken = std::min(std::max(0, spare), extra - given);
            s[other] -= taken;
            given += taken;
        }
    }
    if (given > 0) {
        s[index] += given;
        setSizes(s);
    }
}

bool
Splitter::event(QEvent* e)
{
    return QSplitter::event(e);
}

NATRON_NAMESPACE_EXIT
