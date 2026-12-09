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

#include "PhotoTemplates.h"

#include <algorithm>
#include <map>

#include <QDir>
#include <QFileInfo>
#include <QString>

#include "Engine/Project.h"

NATRON_NAMESPACE_ENTER

const char* const kPhotoBuiltinTemplateId = "builtin";

std::string
photoTemplatesFolderPath()
{
    return (QDir::homePath() + QString::fromUtf8("/.") + QString::fromUtf8(NATRON_APPLICATION_NAME) + QString::fromUtf8("/PhotoTemplates")).toStdString();
}

std::string
photoTemplatesFolder()
{
    const std::string folder = photoTemplatesFolderPath();
    QDir().mkpath(QString::fromStdString(folder));

    return folder;
}

std::vector<PhotoTemplate>
listPhotoTemplates()
{
    std::vector<PhotoTemplate> templates;
    const QDir folder(QString::fromStdString(photoTemplatesFolderPath()));
    const QFileInfoList entries = folder.entryInfoList(QDir::Files | QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name);
    for (const QFileInfo& entry : entries) {
        const QString path = QDir::cleanPath(entry.absoluteFilePath());
        Project::OpenTarget target;
        QString refusal;
        // A project.yaml file stands for the folder holding it, here the templates folder itself.
        if (!Project::classifyOpenTarget(path, &target, &refusal) || (target.source != path)) {
            continue;
        }
        PhotoTemplate found;
        found.id = entry.fileName().toStdString();
        found.name = (entry.isDir() ? entry.fileName() : entry.completeBaseName()).toStdString();
        found.path = path.toStdString();
        templates.push_back(found);
    }

    std::map<std::string, int> nameCount;
    for (const PhotoTemplate& t : templates) {
        ++nameCount[t.name];
    }
    for (PhotoTemplate& t : templates) {
        if (nameCount[t.name] > 1) {
            t.name = t.id;
        }
    }
    std::sort(templates.begin(), templates.end(), [](const PhotoTemplate& a, const PhotoTemplate& b) {
        const int order = QString::fromStdString(a.name).compare(QString::fromStdString(b.name), Qt::CaseInsensitive);

        return order != 0 ? order < 0 : a.id < b.id;
    });

    return templates;
}

std::string
photoTemplatePath(const std::string& id)
{
    if (id.empty() || (id == kPhotoBuiltinTemplateId)) {
        return std::string();
    }
    for (const PhotoTemplate& t : listPhotoTemplates()) {
        if (t.id == id) {
            return t.path;
        }
    }

    return std::string();
}

NATRON_NAMESPACE_EXIT
