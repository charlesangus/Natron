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

#ifndef Engine_Anchor_h
#define Engine_Anchor_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include "Engine/EngineFwd.h"
#include "Engine/NoOpBase.h"

#include "Serialization/SerializationFwd.h"

#define kAnchorParamAnchorId "anchorId"
#define kLinkParamAnchorName "anchorName"
#define kLocalLinkParamSourceName "sourceName"
#define kAnchorParamJumpToAnchorOnly "jumpToAnchorOnly"
#define kDotParamDotAnchor "dotAnchor"

// Point size of an Anchor's title, a little above a regular node's 11.
#define kAnchorLabelFontSize 15

NATRON_NAMESPACE_ENTER

class Anchor
    : public NoOpBase {
public:
    static EffectInstance* BuildEffect(NodePtr n)
    {
        return new Anchor(n);
    }

    Anchor(NodePtr n)
        : NoOpBase(n)
    {
    }

    virtual std::string getPluginID() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return PLUGINID_NATRON_ANCHOR;
    }

    virtual std::string getPluginLabel() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return "Anchor";
    }

    virtual std::string getPluginDescription() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual std::string getInputLabel(int /*inputNb*/) const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return "";
    }

    virtual void onEffectCreated(bool mayCreateFileDialog,
                                 const CreateNodeArgs& args) OVERRIDE FINAL;

    virtual void onScriptNameChanged(const std::string& fullyQualifiedName) OVERRIDE FINAL;

    /**
     * @brief The default of an Anchor's Node tab label: no text, in a font of kAnchorLabelFontSize
     * points, so that the anchor's title is drawn larger and the user can still change its size.
     **/
    static std::string defaultLabel() WARN_UNUSED_RETURN;

    /**
     * @brief The base name of a file path without its directory, extension, frame token
     * (####, %04d, $F4 or a trailing .0001) or trailing version (_v003, .v3).
     **/
    static std::string stemFromPath(const std::string& path) WARN_UNUSED_RETURN;

    /**
     * @brief A script name for an anchor on source: the stem of its file (or its label when it has
     * none), prefixed with the backdropLabel() of backdrop, and made unique among the nodes of its
     * group. Without a backdrop it is the smallest Backdrop that contains source.
     **/
    static std::string suggestName(const NodePtr& source) WARN_UNUSED_RETURN;
    static std::string suggestName(const NodePtr& source, const NodePtr& backdrop) WARN_UNUSED_RETURN;

    /**
     * @brief The text a user reads on backdrop: the first line of its body text, else of its Node
     * tab label, else its script name.
     **/
    static std::string backdropLabel(const NodePtr& backdrop) WARN_UNUSED_RETURN;

    /**
     * @brief The first non-empty line of richText as plainText() reads it, a line ending at a
     * newline, a line break or a paragraph.
     **/
    static std::string firstPlainLine(const std::string& richText) WARN_UNUSED_RETURN;

    /**
     * @brief The smallest activated Backdrop of source's group that contains the centre of its
     * rectangle, or null.
     **/
    static NodePtr smallestBackdropContaining(const NodePtr& source) WARN_UNUSED_RETURN;

    /**
     * @brief The smallest activated Backdrop of group, other than exclude, that contains the point
     * (x, y) in node graph coordinates, or null.
     **/
    static NodePtr smallestBackdropContainingPoint(const NodeCollectionPtr& group, double x, double y,
                                                   const NodePtr& exclude = NodePtr()) WARN_UNUSED_RETURN;

    /**
     * @brief The anchor ID saved in serialization, or empty when it holds none.
     **/
    static std::string serializedId(const Serialization::NodeSerialization& serialization) WARN_UNUSED_RETURN;

    /**
     * @brief Whether serialization is of a node Links may take as their source: an Anchor or a dot
     * anchor.
     **/
    static bool isSerializedAnchor(const Serialization::NodeSerialization& serialization) WARN_UNUSED_RETURN;

    /**
     * @brief The anchorName() of the anchor saved in serialization.
     **/
    static std::string serializedAnchorName(const Serialization::NodeSerialization& serialization) WARN_UNUSED_RETURN;

    /**
     * @brief Whether node is a Dot promoted to an anchor by labelling it.
     **/
    static bool isDotAnchor(const NodePtr& node) WARN_UNUSED_RETURN;

    /**
     * @brief Whether Links may take node as their source: an Anchor or a dot anchor.
     **/
    static bool isAnchor(const NodePtr& node) WARN_UNUSED_RETURN;

    /**
     * @brief The name Links show for anchor: an Anchor's label, or the plain text of a dot
     * anchor's label.
     **/
    static std::string anchorName(const NodePtr& anchor) WARN_UNUSED_RETURN;

    /**
     * @brief richText without its markup, entities decoded and whitespace runs collapsed.
     **/
    static std::string plainText(const std::string& richText) WARN_UNUSED_RETURN;

    /**
     * @brief Connects to anchor the orphaned Links of its group that hold its ID or its name.
     **/
    static void adoptOrphanedLinks(const NodePtr& anchor);

    /**
     * @brief Gives anchor a new ID when it has none, when fresh is set, or, outside a load, when
     * another live anchor than ignored holds its ID; then adopts its orphaned Links.
     **/
    static void settleCreatedAnchor(const NodePtr& anchor, bool fresh, const NodePtr& ignored);

protected:
    virtual void initializeKnobs() OVERRIDE FINAL;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Anchor_h
