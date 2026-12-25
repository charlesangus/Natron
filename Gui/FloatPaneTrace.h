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

#ifndef FLOATPANETRACE_H
#define FLOATPANETRACE_H

#include <atomic>
#include <cstdio>

#include <QByteArray>
#include <QElapsedTimer>
#include <QString>

// Opt-in timing trace of floating a pane, on with NATRON_FLOAT_PANE_TRACE=1.
namespace FloatPaneTrace {

// Looked up until it is seen set: a GUI test's script sets it after the first paints have asked.
inline bool
enabled()
{
    static std::atomic<bool> on { false };

    if (on.load(std::memory_order_relaxed)) {
        return true;
    }
    if (qgetenv("NATRON_FLOAT_PANE_TRACE") != "1") {
        return false;
    }
    on.store(true, std::memory_order_relaxed);

    return true;
}

// lap() reports the time since the previous lap; the lines also accumulate in summary().
class Laps {
public:
    Laps()
    {
        if (enabled()) {
            _timer.start();
            _total.start();
        }
    }

    void lap(const char* step)
    {
        if (enabled()) {
            emitLine(step, _timer.nsecsElapsed() / 1.0e6);
            _timer.restart();
        }
    }

    void total(const char* step)
    {
        if (enabled()) {
            emitLine(step, _total.nsecsElapsed() / 1.0e6);
        }
    }

    const QString& summary() const { return _summary; }

private:
    void emitLine(const char* step, double ms)
    {
        std::fprintf(stderr, "[float-trace] %s %.2f\n", step, ms);
        _summary += QString::fromLatin1("%1=%2ms ").arg(QString::fromLatin1(step)).arg(ms, 0, 'f', 1);
    }

    QElapsedTimer _timer;
    QElapsedTimer _total;
    QString _summary;
};

// Reports the lifetime of the enclosing scope.
class Scope {
public:
    explicit Scope(const char* step)
        : _step(step)
    {
        if (enabled()) {
            _timer.start();
        }
    }

    ~Scope()
    {
        if (enabled()) {
            std::fprintf(stderr, "[float-trace] %s %.2f\n", _step, _timer.nsecsElapsed() / 1.0e6);
        }
    }

private:
    const char* _step;
    QElapsedTimer _timer;
};

} // namespace FloatPaneTrace

#endif // FLOATPANETRACE_H
