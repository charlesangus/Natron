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

#ifndef Gui_LightMixerModel_h
#define Gui_LightMixerModel_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <memory>
#include <string>
#include <vector>

#include <QtCore/QAbstractItemModel>
#include <QtCore/QString>

#include "Engine/EngineFwd.h"
#include "Engine/Nodes/Scene/USDLightMixer.h"

// Free of USD: KnobGuiFactory.cpp includes the knob GUI's header, which includes this one.

NATRON_NAMESPACE_ENTER

/**
 * @brief The rows of a USDLightMixer's table: its groups in creation order, each with the lights
 * it holds under it, then the lights no group holds, then the overrides whose light the input no
 * longer has. A light in several groups is listed under each. Cells read the node's override
 * knobs as they are now: an authored value shows bold, any other the input's value.
 **/
class LightMixerModel
    : public QAbstractItemModel {
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
    GCC_DIAG_SUGGEST_OVERRIDE_ON

public:
    enum ColumnEnum {
        eColumnPath = 0,
        eColumnType,
        eColumnEnable,
        eColumnMute,
        eColumnSolo,
        eColumnIntensity,
        eColumnExposure,
        eColumnColor,
        eColumnColorTemperature,
        eColumnDiffuse,
        eColumnSpecular,
        eColumnNormalize,
        eColumnCount
    };

    enum RoleEnum {
        // The light's path, a QString; empty on a group row.
        ePathRole = Qt::UserRole + 1,
        // The group's index, an int; -1 on a light row.
        eGroupIndexRole,
        // A bool: the row is an override whose light the input no longer has.
        eMissingRole,
        // A bool: the light is an instance proxy, which takes no override.
        eInstanceProxyRole,
    };

    explicit LightMixerModel(const KnobIPtr& tableKnob,
                             QObject* parent = nullptr);

    ~LightMixerModel() override;

    /**
     * @brief Resets the rows to the lights listed, with the node's groups and overrides as they
     * are now. listed is false when there is no listing, which leaves no rows at all.
     **/
    void setRows(const std::vector<LightMixerRow>& rows,
                 bool listed);

    // Rebuilds the rows from the last ones set, for a change of the node's groups or overrides.
    void rebuild();

    // Repaints every cell, for a change of the node's knob values.
    void refreshValues();

    // Shows only the lights whose path contains text, ignoring case, and the groups holding one.
    void setFilter(const QString& text);

    // Whether the node's overrides or groups changed since the rows were built.
    bool needsRebuild() const;

    QString pathOf(const QModelIndex& index) const;

    int groupIndexOf(const QModelIndex& index) const;

    bool isMissing(const QModelIndex& index) const;

    // The input's values of the light at path, or null when the listing does not have it.
    const LightMixerValues* inputValuesOf(const std::string& path) const;

    // The paths of the lights index's row stands for: its own, or a group's members. Missing rows stand for none.
    std::vector<std::string> lightPathsOf(const QModelIndex& index) const;

    // The colour index's Color cell shows, in the working space.
    bool colorAt(const QModelIndex& index,
                 double rgb[3]) const;

    /**
     * @brief Sets the Color of the light at path (groupIndex < 0) or the Tint of the group, in one
     * undo step labelled for the cell, creating the light's overrides first if needed.
     **/
    static bool applyColor(const KnobIPtr& tableKnob,
                           const std::string& path,
                           int groupIndex,
                           const LightMixerValues* seed,
                           const double rgb[3]);

    QModelIndex index(int row, int column, const QModelIndex& parent = QModelIndex()) const override;
    QModelIndex parent(const QModelIndex& child) const override;
    int rowCount(const QModelIndex& parent = QModelIndex()) const override;
    int columnCount(const QModelIndex& parent = QModelIndex()) const override;
    QVariant data(const QModelIndex& index, int role = Qt::DisplayRole) const override;
    bool setData(const QModelIndex& index, const QVariant& value, int role = Qt::EditRole) override;
    QVariant headerData(int section, Qt::Orientation orientation, int role = Qt::DisplayRole) const override;
    Qt::ItemFlags flags(const QModelIndex& index) const override;

private:
    // The Color cell's swatch, as the colour picker shows rgb.
    QVariant swatch(const double rgb[3]) const;

    struct Implementation;
    std::unique_ptr<Implementation> _imp;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_LightMixerModel_h
