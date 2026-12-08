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

#ifndef Engine_TemplateNode_h
#define Engine_TemplateNode_h

// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "Engine/EngineFwd.h"
#include "Engine/NoOpBase.h"
#include "Engine/ProjectMerge.h"

NATRON_NAMESPACE_ENTER

struct TemplateNodePrivate;

/**
 * @brief The node that stands for a template import in the graph: it shows the import's
 * template identity and versions and runs its template actions. It has no inputs, no output and
 * never renders. Its templateKey knob names the import's entry in the project; the knobs follow
 * that entry, and edits of the name and publish folder go to it.
 **/
class TemplateNode
    : public NoOpBase {
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
    GCC_DIAG_SUGGEST_OVERRIDE_ON

public:
    static EffectInstance* BuildEffect(NodePtr n)
    {
        return new TemplateNode(n);
    }

    TemplateNode(NodePtr node);

    virtual ~TemplateNode();

    virtual std::string getPluginID() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return PLUGINID_NATRON_TEMPLATE;
    }

    virtual std::string getPluginLabel() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return "Template";
    }

    virtual std::string getPluginDescription() const OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual std::string getInputLabel(int /*inputNb*/) const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return "";
    }

    virtual int getNInputs() const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return 0;
    }

    std::string getTemplateKey() const;

    /**
     * @brief Sets the newer-version indicator: the path of a newer published version, or empty
     * when the import is current.
     **/
    void setNewerVersion(const std::string& text);

    /**
     * @brief Lists the versions in the publish folder, off the main thread, and sets the
     * newer-version indicator and the Target Version entries from what it finds. Calls made in
     * quick succession make one scan, and only the result of the last scan started is shown. Does
     * nothing without a GUI. Runs when the node first gets its template, from Refresh, and after
     * a publish or update of the template; editing the publish folder or name does not rescan.
     **/
    void checkForNewerVersion();

    /**
     * @brief The published versions the last scan found, the newest first, and whether a scan has
     * finished.
     **/
    std::vector<ProjectMerge::TemplateVersion> getPublishedVersions() const;
    bool hasScannedVersions() const;

    /**
     * @brief The version Target Version picks, the latest unless another was picked; none when the
     * scan found no version.
     **/
    std::optional<ProjectMerge::TemplateVersion> getTargetVersion() const;

    /**
     * @brief Picks a published version as the target by number. False when the last scan did not
     * find it.
     **/
    bool setTargetVersion(int version);

    /**
     * @brief How a version reads in a picker: its number, then the date and author when recorded.
     **/
    static QString versionLabel(const ProjectMerge::TemplateVersion& version);

    /**
     * @brief The newer published version the last scan found, or an empty string when it found
     * none or no scan finished yet.
     **/
    std::string getNewerVersion() const;

    /**
     * @brief Called by Node::deactivate() once the node is inactive, however it was removed. When
     * no other active template node stands for its import, the import is detached as Detach does:
     * the members' origins are cleared and the entry and its saved conflicts are removed. What was
     * removed is kept with the node so that onNodeActivated() puts it back when the removal is
     * undone. Does nothing while the project loads or closes.
     **/
    void onNodeDeactivated();
    void onNodeActivated();

    /**
     * @brief Puts back the entry the last deactivation removed when the project has no entry for
     * the key, so that a template node cut and pasted keeps its template. The saved conflicts stay
     * out: they name the removed nodes, which the pasted copies are not. False when there is
     * nothing to put back.
     **/
    bool restoreDetachedEntry();

public Q_SLOTS:

    /**
     * @brief Sets the knobs from the project's entry for the template key; nothing changes when
     * the project has no such entry.
     **/
    void refreshFromEntry();

private:
    virtual bool knobChanged(KnobI* k,
                             ValueChangedReasonEnum reason,
                             ViewSpec view,
                             double time,
                             bool originatedFromMainThread) OVERRIDE FINAL;
    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual void onKnobsLoaded() OVERRIDE FINAL;
    void updateNewerVersion();
    void writeThrough();
    void setPublishedVersions(const std::vector<ProjectMerge::TemplateVersion>& versions);
    std::unique_ptr<TemplateNodePrivate> _imp;
};

NATRON_NAMESPACE_EXIT

#endif // Engine_TemplateNode_h
