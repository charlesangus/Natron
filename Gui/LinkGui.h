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

#ifndef NATRON_GUI_LINKGUI_H
#define NATRON_GUI_LINKGUI_H

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include "Gui/GuiFwd.h"
#include "Gui/NodeGui.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief The tile of a Link or Local Link: a normal-height pill in the node's colour with a chain
 * glyph in its left end, showing only the link's text, which the node keeps in its label. A Local
 * Link's outline is dotted. It is greyed while its source is missing.
 **/
class LinkGui
    : public NodeGui {
public:
    explicit LinkGui(QGraphicsItem* parent = 0);

private:
    virtual void createGui() OVERRIDE FINAL;

    virtual bool canMakePreview() OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return false;
    }

    virtual bool wantsLabelWrap() const OVERRIDE FINAL { return false; }
    virtual bool widensToUnwrappedLabel() const OVERRIDE FINAL { return true; }
    virtual bool drawsUserColorAsBody() const OVERRIDE FINAL { return true; }
    // The script name would only repeat the arrow and the source's name.
    virtual QString tileName(const QString& /*scriptName*/) const OVERRIDE FINAL { return QString(); }
    virtual bool roundsBodyEnds() const OVERRIDE FINAL { return true; }
    virtual NodeGuiTileGlyph::GlyphEnum tileGlyph() const OVERRIDE FINAL { return NodeGuiTileGlyph::eGlyphLink; }
    virtual bool dotsTileOutline() const OVERRIDE FINAL;
    virtual void applyBrush(const QBrush& brush) OVERRIDE FINAL;

    bool isSourceMissing() const;
    void refreshMissingLook();

    bool _missing;
};

NATRON_NAMESPACE_EXIT

#endif // NATRON_GUI_LINKGUI_H
