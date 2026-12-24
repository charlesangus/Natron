// ***** BEGIN PYTHON BLOCK *****
// from <https://docs.python.org/3/c-api/intro.html#include-files>:
// "Since Python may define some pre-processor definitions which affect the standard headers on some systems, you must include Python.h before any standard headers are included."
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Anchor.h"

#include <QUuid>

#include "Engine/AppManager.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/NodeGroup.h"
#include "Engine/Project.h"

NATRON_NAMESPACE_ENTER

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
