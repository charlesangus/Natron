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

#ifndef NATRON_TESTS_SCENE_QTWARNINGCOLLECTOR_H
#define NATRON_TESTS_SCENE_QTWARNINGCOLLECTOR_H

#include <algorithm>
#include <mutex>
#include <string>
#include <vector>

#include <QtCore/QString>
#include <QtCore/QtGlobal>

namespace QtWarningCollectorState {
inline std::mutex mutex;
inline std::vector<std::string>* warnings = nullptr;
inline QtMessageHandler previous = nullptr;

inline void
collect(QtMsgType type,
        const QMessageLogContext& context,
        const QString& message)
{
    QtMessageHandler forward = nullptr;
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (warnings && (type == QtWarningMsg)) {
            warnings->push_back(message.toStdString());
        }
        forward = previous;
    }
    if (forward) {
        forward(type, context, message);
    }
}
} // namespace QtWarningCollectorState

/**
 * @brief Keeps the text of every qWarning, from any thread, while it lives, and passes each message
 * on to the handler it replaced. One at a time.
 **/
class QtWarningCollector {
public:
    QtWarningCollector()
    {
        std::lock_guard<std::mutex> lock(QtWarningCollectorState::mutex);
        QtWarningCollectorState::warnings = &_warnings;
        QtWarningCollectorState::previous = qInstallMessageHandler(QtWarningCollectorState::collect);
    }

    ~QtWarningCollector()
    {
        std::lock_guard<std::mutex> lock(QtWarningCollectorState::mutex);
        qInstallMessageHandler(QtWarningCollectorState::previous);
        QtWarningCollectorState::previous = nullptr;
        QtWarningCollectorState::warnings = nullptr;
    }

    QtWarningCollector(const QtWarningCollector&) = delete;
    QtWarningCollector& operator=(const QtWarningCollector&) = delete;

    // Whether a warning holds both a and b.
    bool any(const std::string& a,
             const std::string& b) const
    {
        std::lock_guard<std::mutex> lock(QtWarningCollectorState::mutex);

        return std::any_of(_warnings.begin(), _warnings.end(), [&](const std::string& warning) {
            return (warning.find(a) != std::string::npos) && (warning.find(b) != std::string::npos);
        });
    }

    // How many warnings hold both a and b.
    std::size_t count(const std::string& a,
                      const std::string& b) const
    {
        std::lock_guard<std::mutex> lock(QtWarningCollectorState::mutex);

        return (std::size_t)std::count_if(_warnings.begin(), _warnings.end(), [&](const std::string& warning) {
            return (warning.find(a) != std::string::npos) && (warning.find(b) != std::string::npos);
        });
    }

    // Every warning kept, one per line, for a failure's message.
    std::string all() const
    {
        std::lock_guard<std::mutex> lock(QtWarningCollectorState::mutex);
        std::string text;

        for (const std::string& warning : _warnings) {
            text += warning + "\n";
        }

        return text;
    }

private:
    std::vector<std::string> _warnings;
};

#endif // NATRON_TESTS_SCENE_QTWARNINGCOLLECTOR_H
