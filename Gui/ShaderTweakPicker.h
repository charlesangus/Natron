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

#ifndef Gui_ShaderTweakPicker_h
#define Gui_ShaderTweakPicker_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <memory>
#include <string>

#include <QCoreApplication>
#include <QDialog>
#include <QtCore/QString>

#include "Engine/EngineFwd.h"
#include "Gui/GuiFwd.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Picks a shader input for a USDShaderTweak row: the materials of the node's input scene,
 * unloaded, each with its own interface inputs and its shaders, each shader with its inputs, their
 * types and values. Confirming adds a row for the input, of its type and set to its value, and
 * sets the Material Pattern to the input's material when the pattern is blank. A texture file
 * input can instead be swapped for the image on one of the node's Image inputs. Materials outside
 * a non-blank pattern are greyed, and adding one of their inputs warns once before it adds.
 * Each add is one undo step. Non-modal.
 **/
class ShaderTweakPicker
    : public QDialog {
    Q_DECLARE_TR_FUNCTIONS(ShaderTweakPicker)

public:
    // Opens the picker for node, or raises the one already open for it.
    static ShaderTweakPicker* open(const NodePtr& node);

    ShaderTweakPicker(const NodePtr& node,
                      double time,
                      QWidget* parent);

    ~ShaderTweakPicker() override;

    NodePtr getNode() const;

private:
    void onSynced(bool ok,
                  const QString& error);

    // Fills the tree from the stage once the stage is free to read.
    void fill();

    void updateButtons();

    void onAccepted();

    // Adds a row swapping the picked texture file for the image on Image input image.
    void onSwap(int image);

    void setPatternIfBlank(const QTreeWidgetItem* item);

    // The node's Material Pattern.
    std::string getPattern() const;

    /**
     * @brief Whether item can be added now: true unless it lies outside a non-blank Material
     * Pattern and was not warned about yet, in which case the status line warns.
     **/
    bool confirmOutside(const QTreeWidgetItem* item);

    struct Implementation;
    std::unique_ptr<Implementation> _imp;
};

NATRON_NAMESPACE_EXIT

#endif // Gui_ShaderTweakPicker_h
