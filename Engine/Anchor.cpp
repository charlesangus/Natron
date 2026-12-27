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

#include "Anchor.h"

#include <QString>
#include <QUuid>
#include <ofxImageEffect.h>

#include <regex>
#include <string>
#include <variant>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/CreateNodeArgs.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Project.h"

#include "Serialization/KnobSerialization.h"
#include "Serialization/NodeSerialization.h"

NATRON_NAMESPACE_ENTER

std::string
Anchor::defaultLabel()
{
    // No face: the title keeps the application's font.
    return std::string(kFontSizeTag) + std::to_string(kAnchorLabelFontSize) + "\">" kFontEndTag;
}

std::string
Anchor::stemFromPath(const std::string& path)
{
    std::string stem = path;
    const std::size_t slash = stem.find_last_of("/\\");

    if (slash != std::string::npos) {
        stem.erase(0, slash + 1);
    }

    static const std::regex extension("\\.[A-Za-z0-9]{1,5}$");
    // A bare number counts as a frame only after a dot: after an underscore it is usually a shot or
    // element number, as in comp_010.
    static const std::regex frame("([._]?(#+|%0?\\d*d|\\$F\\d*))$|\\.\\d+$");
    static const std::regex version("[._][vV]\\d+$");
    const std::string withoutExtension = std::regex_replace(stem, extension, "");

    // A name that is only an extension, or only a frame number, keeps what it has.
    if (!withoutExtension.empty()) {
        stem = withoutExtension;
    }
    for (const std::regex* rule : { &frame, &version }) {
        const std::string stripped = std::regex_replace(stem, *rule, "");
        if (!stripped.empty()) {
            stem = stripped;
        }
    }

    return stem;
}

namespace {

// Backdrop position is its top-left corner and the size extends right and down, as the node
// graph lays them out.
bool
backdropContainsPoint(const NodePtr& backdrop,
                      double x,
                      double y,
                      double* area)
{
    double bx, by, bw, bh;

    backdrop->getPosition(&bx, &by);
    backdrop->getSize(&bw, &bh);
    *area = bw * bh;

    return (x >= bx) && (y >= by) && (x < bx + bw) && (y < by + bh);
}

}

std::string
Anchor::suggestName(const NodePtr& source)
{
    return suggestName(source, smallestBackdropContaining(source));
}

std::string
Anchor::firstPlainLine(const std::string& richText)
{
    // A rich-text editor stores a whole document, whose head holds style sheet text no one sees.
    static const std::regex hidden("<(head|style)[^>]*>[\\s\\S]*?</\\1\\s*>", std::regex::icase);
    static const std::regex lineEnd("\\n|<br[^>]*>|</?(p|div)(\\s[^>]*)?>", std::regex::icase);
    const std::string visible = std::regex_replace(richText, hidden, "");
    const std::string lines = std::regex_replace(visible, lineEnd, "\n");
    std::size_t start = 0;

    while (start <= lines.size()) {
        std::size_t end = lines.find('\n', start);
        if (end == std::string::npos) {
            end = lines.size();
        }
        const std::string line = plainText(lines.substr(start, end - start));
        if (!line.empty()) {
            return line;
        }
        start = end + 1;
    }

    return std::string();
}

std::string
Anchor::backdropLabel(const NodePtr& backdrop)
{
    if (!backdrop) {
        return std::string();
    }
    for (const char* knobName : { "Label", kUserLabelKnobName }) {
        KnobStringPtr knob = std::dynamic_pointer_cast<KnobString>(backdrop->getKnobByName(knobName));
        const std::string line = knob ? firstPlainLine(knob->getValue()) : std::string();
        if (!line.empty()) {
            return line;
        }
    }

    return backdrop->getScriptName_mt_safe();
}

std::string
Anchor::suggestName(const NodePtr& source,
                    const NodePtr& backdrop)
{
    std::string base;
    const KnobIPtr fileKnobI = source->getKnobByName(kOfxImageEffectFileParamName);
    KnobStringBase* fileKnob = fileKnobI ? dynamic_cast<KnobStringBase*>(fileKnobI.get()) : nullptr;

    if (fileKnob) {
        base = stemFromPath(fileKnob->getValue());
    }
    if (base.empty()) {
        base = source->getLabel_mt_safe();
    }

    const NodeCollectionPtr group = source->getGroup();

    if (backdrop) {
        base = backdropLabel(backdrop) + "_" + base;
    }

    base = NATRON_PYTHON_NAMESPACE::makeNameScriptFriendly(base);
    if (base.empty()) {
        base = "Anchor";
    }
    if (!group) {
        return base;
    }

    // The anchor does not exist yet, so every node counts as taking a name. checkNodeName also refuses names that collide with a group or project parameter.
    // A base that no suffix can make acceptable would otherwise be retried forever.
    const int maxAttempts = 10000;
    for (const std::string& stem : { base, std::string("Anchor") }) {
        for (int n = 1; n <= maxAttempts; ++n) {
            const std::string candidate = (n == 1) ? stem : stem + "_" + std::to_string(n);
            std::string name;
            try {
                group->checkNodeName(nullptr, candidate, false, true, &name);
            } catch (const std::exception&) {
                continue;
            }

            return name;
        }
    }
    std::string name;
    group->initNodeName("Anchor", &name);

    return name;
}

NodePtr
Anchor::smallestBackdropContaining(const NodePtr& source)
{
    double x, y, w, h;

    source->getPosition(&x, &y);
    source->getSize(&w, &h);

    return smallestBackdropContainingPoint(source->getGroup(), x + w / 2., y + h / 2., source);
}

NodePtr
Anchor::smallestBackdropContainingPoint(const NodeCollectionPtr& group,
                                        double x,
                                        double y,
                                        const NodePtr& exclude)
{
    NodePtr smallest;
    double smallestArea = 0.;

    if (group) {
        const NodesList nodes = group->getNodes();

        for (const NodePtr& candidate : nodes) {
            double area = 0.;
            if ((candidate == exclude) || !candidate->isBackdropNode() || !candidate->isActivated() || !backdropContainsPoint(candidate, x, y, &area)) {
                continue;
            }
            if (!smallest || (area < smallestArea)) {
                smallest = candidate;
                smallestArea = area;
            }
        }
    }

    return smallest;
}

std::string
Anchor::getPluginDescription() const
{
    return "Names a point in the graph. Links to this anchor carry its image elsewhere without a visible connection.";
}

void
Anchor::initializeKnobs()
{
    KnobPagePtr page = AppManager::createKnob<KnobPage>(this, std::string("Controls"));
    KnobStringPtr id = AppManager::createKnob<KnobString>(this, std::string("Anchor ID"));

    id->setName(kAnchorParamAnchorId);
    id->setAnimationEnabled(false);
    id->setEvaluateOnChange(false);
    id->setHashExempt(true);
    id->setSecretByDefault(true);
    id->setSecret(true);
    page->addKnob(id);

    KnobBoolPtr jumpOnly = AppManager::createKnob<KnobBool>(this, std::string("Jump To Anchor Only"));
    jumpOnly->setName(kAnchorParamJumpToAnchorOnly);
    jumpOnly->setHintToolTip(std::string("When checked, jumping to this anchor centres on the anchor alone. Otherwise the view fits the anchor "
                                         "together with everything upstream of it."));
    jumpOnly->setDefaultValue(false);
    jumpOnly->setAnimationEnabled(false);
    jumpOnly->setEvaluateOnChange(false);
    jumpOnly->setHashExempt(true);
    page->addKnob(jumpOnly);
}

namespace {
bool
isIdHeldByAnotherAnchor(const NodePtr& self,
                        const std::string& id,
                        const NodePtr& ignored)
{
    const AppInstancePtr app = self->getApp();
    NodesList nodes;

    if (!app || !app->getProject()) {
        return false;
    }
    app->getProject()->getActiveNodesExpandGroups(&nodes);
    for (const NodePtr& node : nodes) {
        if ((node == self) || (node == ignored) || !Anchor::isAnchor(node)) {
            continue;
        }
        KnobStringPtr other = std::dynamic_pointer_cast<KnobString>(node->getKnobByName(kAnchorParamAnchorId));
        if (other && (other->getValue() == id)) {
            return true;
        }
    }

    return false;
}
}

void
Anchor::settleCreatedAnchor(const NodePtr& anchor,
                            bool fresh,
                            const NodePtr& ignored)
{
    KnobStringPtr id = std::dynamic_pointer_cast<KnobString>(anchor->getKnobByName(kAnchorParamAnchorId));
    const AppInstancePtr app = anchor->getApp();
    const bool loading = app && app->getProject() && app->getProject()->isLoadingProject();

    if (id && (fresh || id->getValue().empty() || (!loading && isIdHeldByAnotherAnchor(anchor, id->getValue(), ignored)))) {
        id->setValue(QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString());
    }
    adoptOrphanedLinks(anchor);
}

void
Anchor::onEffectCreated(bool /*mayCreateFileDialog*/,
                        const CreateNodeArgs& args)
{
    // A load or a paste restores the saved ID before this runs. A copy asks for a new one, since
    // the anchor it was copied from may come back through an undo; any other creation keeps the
    // saved ID unless a live anchor holds it, as one does after a cut anchor was pasted once. The
    // node this one replaces is about to be deactivated, so it does not count as holding the ID.
    settleCreatedAnchor(getNode(), args.getProperty<bool>(kCreateNodeArgsPropFreshAnchorId),
                        args.getProperty<NodePtr>(kCreateNodeArgsPropReplacedNode));
}

namespace {
template <typename T>
const T*
serializedValue(const Serialization::NodeSerialization& serialization,
                const char* knobName)
{
    for (const Serialization::KnobSerialization& knob : serialization.knobs) {
        if ((knob.name != knobName) || knob.dimensions.empty() || !knob.dimensions.front().value) {
            continue;
        }

        return std::get_if<T>(&*knob.dimensions.front().value);
    }

    return nullptr;
}
}

std::string
Anchor::serializedId(const Serialization::NodeSerialization& serialization)
{
    const std::string* value = serializedValue<std::string>(serialization, kAnchorParamAnchorId);

    return value ? *value : std::string();
}

bool
Anchor::isSerializedAnchor(const Serialization::NodeSerialization& serialization)
{
    if (serialization.pluginID == PLUGINID_NATRON_ANCHOR) {
        return true;
    }
    const bool* dotAnchor = serializedValue<bool>(serialization, kDotParamDotAnchor);

    return (serialization.pluginID == PLUGINID_NATRON_DOT) && dotAnchor && *dotAnchor;
}

std::string
Anchor::serializedAnchorName(const Serialization::NodeSerialization& serialization)
{
    if (serialization.pluginID != PLUGINID_NATRON_DOT) {
        return serialization.scriptName;
    }
    const std::string* label = serializedValue<std::string>(serialization, kUserLabelKnobName);

    return label ? plainText(*label) : std::string();
}

void
Anchor::onScriptNameChanged(const std::string& /*fullyQualifiedName*/)
{
    adoptOrphanedLinks(getNode());
}

bool
Anchor::isDotAnchor(const NodePtr& node)
{
    if (!node || (node->getPluginID() != PLUGINID_NATRON_DOT)) {
        return false;
    }
    KnobBoolPtr flag = std::dynamic_pointer_cast<KnobBool>(node->getKnobByName(kDotParamDotAnchor));

    return flag && flag->getValue();
}

bool
Anchor::isAnchor(const NodePtr& node)
{
    return node && ((node->getPluginID() == PLUGINID_NATRON_ANCHOR) || isDotAnchor(node));
}

std::string
Anchor::plainText(const std::string& richText)
{
    QString text;
    const QString html = QString::fromUtf8(richText.c_str());
    bool inTag = false;

    for (const QChar c : html) {
        if (c == QLatin1Char('<')) {
            inTag = true;
            // A line break or paragraph would otherwise glue the words on either side of it.
            text += QLatin1Char(' ');
        } else if (c == QLatin1Char('>')) {
            inTag = false;
        } else if (!inTag) {
            text += c;
        }
    }
    text.replace(QString::fromUtf8("&nbsp;"), QString::fromUtf8(" "));
    text.replace(QString::fromUtf8("&lt;"), QString::fromUtf8("<"));
    text.replace(QString::fromUtf8("&gt;"), QString::fromUtf8(">"));
    text.replace(QString::fromUtf8("&quot;"), QString::fromUtf8("\""));
    text.replace(QString::fromUtf8("&#39;"), QString::fromUtf8("'"));
    text.replace(QString::fromUtf8("&amp;"), QString::fromUtf8("&"));

    return text.simplified().toStdString();
}

std::string
Anchor::anchorName(const NodePtr& anchor)
{
    if (!anchor) {
        return std::string();
    }
    if (anchor->getPluginID() == PLUGINID_NATRON_DOT) {
        return plainText(anchor->getNodeExtraLabel());
    }

    return anchor->getLabel_mt_safe();
}

void
Anchor::adoptOrphanedLinks(const NodePtr& self)
{
    const NodeCollectionPtr group = self ? self->getGroup() : NodeCollectionPtr();

    // A load restores the saved connections itself, and an orphan saved as such stays one.
    if (!group || !self->isActivated() || !isAnchor(self) || self->getApp()->getProject()->isLoadingProject()) {
        return;
    }

    const std::string name = anchorName(self);
    KnobStringPtr selfId = std::dynamic_pointer_cast<KnobString>(self->getKnobByName(kAnchorParamAnchorId));
    const std::string id = selfId ? selfId->getValue() : std::string();
    // The group is edited while it is walked, so the walk is over a copy.
    const NodesList nodes = group->getNodes();

    for (const NodePtr& candidate : nodes) {
        if ((candidate == self) || !candidate->isActivated() || (candidate->getPluginID() != PLUGINID_NATRON_LINK) || candidate->getRealInput(0)) {
            continue;
        }
        KnobStringPtr linkName = std::dynamic_pointer_cast<KnobString>(candidate->getKnobByName(kLinkParamAnchorName));
        KnobStringPtr linkId = std::dynamic_pointer_cast<KnobString>(candidate->getKnobByName(kAnchorParamAnchorId));
        // A cut anchor pasted back may land under another name, and its links know it by ID.
        const bool sameId = !id.empty() && linkId && (linkId->getValue() == id);
        if (!sameId && (name.empty() || !linkName || (linkName->getValue() != name))) {
            continue;
        }
        group->connectNodes(0, self, candidate);
    }
}

NATRON_NAMESPACE_EXIT
