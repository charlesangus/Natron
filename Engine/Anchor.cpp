// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Anchor.h"

#include <QUuid>
#include <ofxImageEffect.h>

#include <regex>

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Project.h"

NATRON_NAMESPACE_ENTER

std::string
Anchor::stemFromPath(const std::string& path)
{
    std::string stem = path;
    const std::size_t slash = stem.find_last_of("/\\");

    if (slash != std::string::npos) {
        stem.erase(0, slash + 1);
    }

    static const std::regex extension("\\.[A-Za-z0-9]{1,5}$");
    static const std::regex frame("([._]?(#+|%0?\\d*d|\\$F\\d*))$|[._]\\d+$");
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
// graph lays them out; a node is inside when its whole rectangle is.
bool
backdropContains(const NodePtr& backdrop,
                 const NodePtr& node,
                 double* area)
{
    double bx, by, bw, bh, nx, ny, nw, nh;

    backdrop->getPosition(&bx, &by);
    backdrop->getSize(&bw, &bh);
    node->getPosition(&nx, &ny);
    node->getSize(&nw, &nh);
    *area = bw * bh;

    return (nx >= bx) && (ny >= by) && (nx + nw <= bx + bw) && (ny + nh <= by + bh);
}

}

std::string
Anchor::suggestName(const NodePtr& source)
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
    const NodePtr smallest = smallestBackdropContaining(source);

    if (smallest) {
        base = smallest->getLabel_mt_safe() + "_" + base;
    }

    base = NATRON_PYTHON_NAMESPACE::makeNameScriptFriendly(base);
    if (base.empty()) {
        base = "Anchor";
    }
    if (!group) {
        return base;
    }

    // The anchor does not exist yet, so every node counts as taking a name. checkNodeName also refuses names that collide with a group or project parameter.
    for (int n = 1;; ++n) {
        const std::string candidate = (n == 1) ? base : base + "_" + std::to_string(n);
        std::string name;
        try {
            group->checkNodeName(nullptr, candidate, false, true, &name);
        } catch (const std::exception&) {
            continue;
        }

        return name;
    }
}

NodePtr
Anchor::smallestBackdropContaining(const NodePtr& source)
{
    const NodeCollectionPtr group = source->getGroup();
    NodePtr smallest;
    double smallestArea = 0.;

    if (group) {
        const NodesList nodes = group->getNodes();

        for (const NodePtr& candidate : nodes) {
            double area = 0.;
            if ((candidate == source) || !candidate->isBackdropNode() || !candidate->isActivated() || !backdropContains(candidate, source, &area)) {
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
}

void
Anchor::onEffectCreated(bool /*mayCreateFileDialog*/,
                        const CreateNodeArgs& /*args*/)
{
    // Loading and undoing a delete restore the saved value before this runs, so only an anchor
    // that never had an ID gets one.
    KnobStringPtr id = getKnobByNameAndType<KnobString>(kAnchorParamAnchorId);

    if (id && id->getValue().empty()) {
        id->setValue(QUuid::createUuid().toString(QUuid::WithoutBraces).toStdString());
    }
    adoptOrphanedLinks();
}

void
Anchor::onScriptNameChanged(const std::string& /*fullyQualifiedName*/)
{
    adoptOrphanedLinks();
}

void
Anchor::adoptOrphanedLinks()
{
    const NodePtr self = getNode();
    const NodeCollectionPtr group = self->getGroup();

    // A load restores the saved connections itself, and an orphan saved as such stays one.
    if (!group || !self->isActivated() || self->getApp()->getProject()->isLoadingProject()) {
        return;
    }

    const std::string name = self->getLabel_mt_safe();
    // The group is edited while it is walked, so the walk is over a copy.
    const NodesList nodes = group->getNodes();

    for (const NodePtr& candidate : nodes) {
        if ((candidate == self) || !candidate->isActivated() || (candidate->getPluginID() != PLUGINID_NATRON_LINK) || candidate->getRealInput(0)) {
            continue;
        }
        KnobStringPtr linkName = std::dynamic_pointer_cast<KnobString>(candidate->getKnobByName(kLinkParamAnchorName));
        if (!linkName || (linkName->getValue() != name)) {
            continue;
        }
        group->connectNodes(0, self, candidate);
    }
}

NATRON_NAMESPACE_EXIT
