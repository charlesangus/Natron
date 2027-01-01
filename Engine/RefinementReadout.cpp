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

#include "Engine/RefinementReadout.h"

#include <QChar>
#include <QCoreApplication>

NATRON_NAMESPACE_ENTER

QString
refinementMemoryText(std::int64_t memoryBytes)
{
    const double kMiB = 1024. * 1024.;
    const double kGiB = 1024. * kMiB;
    const double bytes = (double)memoryBytes;
    if (bytes >= kGiB) {
        return QCoreApplication::translate("RefinementReadout", "%1 GB").arg(bytes / kGiB, 0, 'f', 1);
    }

    return QCoreApplication::translate("RefinementReadout", "%1 MB").arg((qlonglong)(bytes / kMiB));
}

QString
refinementReadout(int samples,
                  int targetSamples,
                  bool paused,
                  const QString& status,
                  std::int64_t memoryBytes,
                  bool uncounted)
{
    const auto counted = [targetSamples](const QString& count) {
        return (targetSamples > 0) ? QCoreApplication::translate("RefinementReadout", "%1 / %2 samples").arg(count).arg(targetSamples) : QCoreApplication::translate("RefinementReadout", "%1 samples").arg(count);
    };
    QString text;
    if (samples >= 0) {
        text = counted(QString::number(samples));
    } else if (status.isEmpty() && uncounted) {
        text = counted(QString::fromUtf8("-"));
    } else {
        text = status;
    }
    if (text.isEmpty()) {
        return text;
    }
    if (paused) {
        text += QCoreApplication::translate("RefinementReadout", " (paused)");
    }
    if (memoryBytes >= 0) {
        text += QString::fromUtf8(" ") + QChar(0x00B7) + QString::fromUtf8(" ") + refinementMemoryText(memoryBytes);
    }

    return text;
}

NATRON_NAMESPACE_EXIT
