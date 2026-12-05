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

#ifndef Gui_PhotoFilterBar_h
#define Gui_PhotoFilterBar_h

#include "Global/Macros.h"

#include <memory>
#include <string>
#include <vector>

#include <QtCore/QString>
#include <QtWidgets/QWidget>

#include "Engine/Photo/PhotoCatalog.h"
#include "Engine/Photo/PhotoFilter.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief The Library's filter bar: a header row, always shown, with the free-text search, a
 * summary, Clear and Save as Smart Collection; and a collapsible body with a control for every
 * other PhotoFilter field. The camera, lens and keyword pickers list what setChoices() was last
 * given, plus whatever the filter names that the list lacks.
 *
 * filterChanged() follows each edit; typing in the text and date fields is coalesced so a
 * catalog query does not run per keystroke. A date field that does not hold a whole date prefix
 * ("2024", "2024-03", "2024-03-05", ...) counts as empty.
 **/
class PhotoFilterBar : public QWidget {
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
    GCC_DIAG_SUGGEST_OVERRIDE_ON

public:
    static constexpr int kTypingDelayMs = 300;

    explicit PhotoFilterBar(QWidget* parent = nullptr);
    ~PhotoFilterBar() override;

    PhotoFilter filter() const;

    /// Shows filter in the controls; emits filterChanged() once when it differs from filter().
    void setFilter(const PhotoFilter& filter);

    void setChoices(const std::vector<std::string>& cameras, const std::vector<std::string>& lenses,
                    const std::vector<PhotoCatalog::KeywordRow>& keywords);

    bool isExpanded() const;
    void setExpanded(bool expanded);

    /// A line shown under the header, such as keywords the catalog no longer has; empty hides it.
    void setWarning(const QString& text);

Q_SIGNALS:
    void filterChanged();
    void expandedChanged(bool expanded);

    /// A picker is about to open: the owner may call setChoices() with fresh lists.
    void choicesWanted();

    void saveAsSmartCollectionRequested();

private:
    struct Implementation;
    std::unique_ptr<Implementation> _imp;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_PhotoFilterBar_h
