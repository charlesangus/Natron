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

#ifndef Engine_Link_h
#define Engine_Link_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include <list>
#include <string>
#include <utility>

#include <QMetaObject>

#include "Global/Macros.h"

#include "Engine/EngineFwd.h"
#include "Engine/NoOpBase.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief A pass-through whose input only an Anchor can feed. It records the anchor's ID and name
 * so that it can find the anchor again when the connection is lost.
 **/
class Link
    : public NoOpBase {
public:
    static EffectInstance* BuildEffect(NodePtr n)
    {
        return new Link(n, false);
    }

    Link(NodePtr n,
         bool local)
        : NoOpBase(n)
        , _local(local)
        , _warned(false)
    {
    }

    virtual std::string getPluginID() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return _local ? PLUGINID_NATRON_LOCALLINK : PLUGINID_NATRON_LINK;
    }

    virtual std::string getPluginLabel() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return _local ? "Local Link" : "Link";
    }

    virtual std::string getPluginDescription() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual std::string getInputLabel(int /*inputNb*/) const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return "";
    }

    bool isLocal() const
    {
        return _local;
    }

    // Called while a project or node tree loads too, so a loaded or pasted link follows its source.
    virtual void onInputConnectionChanged(int inputNo) OVERRIDE FINAL;
    virtual void onInputSourceDeleted(int inputNo, const std::string& sourceName) OVERRIDE FINAL;
    virtual void onEffectCreated(bool mayCreateFileDialog, const CreateNodeArgs& args) OVERRIDE FINAL;

    /**
     * @brief What a disconnected Link records of the anchor it lost, and its colour, so that an
     * undo can make it that orphan again after an anchor adopted it.
     **/
    struct OrphanState {
        std::string anchorId;
        std::string anchorName;
        bool hasColor = false;
        double r = 0., g = 0., b = 0.;
    };

    OrphanState getOrphanState() const WARN_UNUSED_RETURN;

    /**
     * @brief Disconnects the link and gives it back state, warning that its anchor no longer exists.
     * Does nothing on a Local Link.
     **/
    void restoreOrphan(const OrphanState& state);

    /**
     * @brief Connects a disconnected Link to the live Anchor of its group holding its anchor ID, else
     * to the live Anchor there named after its anchor name. Returns false, changing nothing, when
     * link is not such a Link or neither anchor exists.
     **/
    static bool reconnectToAnchor(const NodePtr& link);

    /**
     * @brief Connects a disconnected Local Link to the live node of its group named sourceName.
     * Returns false, changing nothing, when localLink is not such a Local Link or there is no such node.
     **/
    static bool reconnectToSource(const NodePtr& localLink, const std::string& sourceName);

    /**
     * @brief Records sourceName as the source of a disconnected Local Link and warns that it no
     * longer exists. Does nothing on a connected link, or on a Link, which warns from its stored
     * anchor name.
     **/
    void warnSourceMissing(const std::string& sourceName);

protected:
    virtual void initializeKnobs() OVERRIDE FINAL;

private:
    void followSource(const NodePtr& source);
    void warnLostSource(const std::string& message);
    void setTileLabel(const std::string& text);
    void syncColor(const Node& source);
    void dropListeners();
    std::string sourceKind() const;

    bool _local;
    NodeWPtr _source;
    std::string _sourceName;
    bool _warned;
    QMetaObject::Connection _renamed;
    QMetaObject::Connection _recoloured;
    QMetaObject::Connection _sourceDeleted;
};

/**
 * @brief The orphaned Links that a rename of an anchor adopted, so that undoing the rename makes
 * them orphans again instead of leaving them connected under the old name.
 **/
class LinkAdoptions {
public:
    /**
     * @brief Records the disconnected Links of anchor's group, before anchor is renamed.
     **/
    void recordOrphans(const NodePtr& anchor);

    /**
     * @brief Keeps, of the recorded Links, those that anchor now feeds.
     **/
    void keepAdoptedBy(const NodePtr& anchor);

    /**
     * @brief Makes the kept Links orphans again and forgets them.
     **/
    void restoreOrphans();

    bool empty() const
    {
        return _links.empty();
    }

private:
    std::list<std::pair<NodeWPtr, Link::OrphanState>> _links;
};

class LocalLink
    : public Link {
public:
    static EffectInstance* BuildEffect(NodePtr n)
    {
        return new LocalLink(n);
    }

    LocalLink(NodePtr n)
        : Link(n, true)
    {
    }
};

NATRON_NAMESPACE_EXIT

#endif // Engine_Link_h
