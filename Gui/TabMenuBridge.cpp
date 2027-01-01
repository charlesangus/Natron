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

#include "TabMenuBridge.h"

#include <algorithm>
#include <iostream>
#include <memory>
#include <string>
#include <unordered_set>

#include <QAction>
#include <QApplication>
#include <QCoreApplication>
#include <QCursor>
#include <QDir>
#include <QPointF>
#include <QPointer>

#include "Global/PythonUtils.h"

#include "Engine/AppInstance.h"
#include "Engine/AppManager.h"
#include "Engine/Knob.h"
#include "Engine/Node.h"
#include "Engine/NodeCreationStageLog.h"
#include "Engine/NodeGroup.h"
#include "Engine/Nodes/Network/CurveNet/CurveNetPortTypes.h"
#include "Engine/Nodes/Network/NetworkBuilder.h"
#include "Engine/Nodes/Network/NetworkNode.h"
#include "Engine/Nodes/Network/PortTypes.h"
#include "Engine/Settings.h"

#include "Gui/Gui.h"
#include "Gui/GuiAppInstance.h"
#include "Gui/GuiApplicationManager.h"
#include "Gui/NodeGraph.h"
#include "Gui/NodeGui.h"
#include "Gui/UndoHistory.h"
#include "Gui/ViewerTab.h"

NATRON_NAMESPACE_ENTER

namespace {
QPointer<NodeGraph> g_target;
QPointF g_scenePos;
// The filtered launch's context, until the menu's choice is triggered, the menu closes without
// one, or the next launch.
std::shared_ptr<TabMenuBridge::LaunchContext> g_context;
// The widget that had keyboard focus when the menu last opened, and the one handed to the action
// being triggered, which reads it through creationFocusOrigin().
QPointer<QWidget> g_focusOrigin;
QPointer<QWidget> g_triggerFocusOrigin;
// The viewer the menu was last opened over, and the one handed to the action being triggered,
// which reads it through creationViewerOrigin(); null for a menu opened over anything else.
QPointer<ViewerTab> g_viewerOrigin;
QPointer<ViewerTab> g_triggerViewerOrigin;

// Puts back the context that was set before, however the action returns, so that an action
// triggered from inside another one hands the outer action its context back; an app the action
// closed is left alone.
class NodeCreationContextScope {
public:
    NodeCreationContextScope(const AppInstancePtr& app,
                             const NodeCollectionPtr& collection,
                             const QPointF& scenePos)
        : _app(app)
        , _previous(app->getNodeCreationContext())
    {
        app->setNodeCreationContext(collection, scenePos.x(), scenePos.y());
    }

    ~NodeCreationContextScope()
    {
        if (AppInstancePtr app = _app.lock()) {
            app->restoreNodeCreationContext(_previous);
        }
    }

    NodeCreationContextScope(const NodeCreationContextScope&) = delete;
    NodeCreationContextScope& operator=(const NodeCreationContextScope&) = delete;

private:
    AppInstanceWPtr _app;
    AppInstance::NodeCreationContext _previous;
};

std::string
pythonStringLiteral(const QString& s)
{
    std::string escaped;

    for (char c : s.toStdString()) {
        if ((c == '\\') || (c == '\'')) {
            escaped.push_back('\\');
        }
        escaped.push_back(c);
    }

    return "'" + escaped + "'";
}

// The adapter module bootstrap() imported, held for the life of the process.
PyObject* g_adapter = nullptr;

// Reads and empties one of the stream catchers the GUI session puts on sys.stdout and sys.stderr.
std::string
takeCaught(const char* catcher)
{
    std::string text;
    PyObject* stream = PyObject_GetAttrString(NATRON_PYTHON_NAMESPACE::getMainModule(), catcher);

    if (!stream) {
        PyErr_Clear();

        return text;
    }
    PyObject* value = PyObject_GetAttrString(stream, "value");
    if (value) {
        text = NATRON_PYTHON_NAMESPACE::PyStringToStdString(value);
        Py_DECREF(value);
        PyObject* empty = PyUnicode_FromString("");
        PyObject_SetAttrString(stream, "value", empty);
        Py_DECREF(empty);
    } else {
        PyErr_Clear();
    }
    Py_DECREF(stream);

    return text;
}

// Hands what a call into the adapter printed, and its exception if it raised one, to the Script
// Editor of app when there is one, and the exception to stderr. The GIL must be held.
void
reportAdapterCall(const char* function,
                  bool failed,
                  const GuiAppInstancePtr& app)
{
    if (failed) {
        PyErr_Print();
    }
    const std::string err = takeCaught("catchErr");
    const std::string output = takeCaught("catchOut");
    if (app && !output.empty()) {
        app->appendToScriptEditor(output);
    }
    // Text on stderr without an exception, such as a warning, may predate the call: it is passed on
    // as is, not as a failure.
    if (failed || !err.empty()) {
        const std::string message = failed ? std::string("tabtabtab_natron.") + function + "() failed:\n" + err : err;
        if (app) {
            app->appendToScriptEditor(message);
        }
        std::cerr << "Tab menu: " << message << std::endl;
    }
}

// Calls the adapter's function with args and kwargs, new references or null for none, which it
// releases, and returns whether the call returned. The function is looked up per call so that a
// script may replace it. The GIL must be held.
bool
callAdapter(const char* function,
            PyObject* args,
            const GuiAppInstancePtr& app,
            PyObject* kwargs = nullptr)
{
    if (!g_adapter) {
        Py_XDECREF(args);
        Py_XDECREF(kwargs);

        return false;
    }
    PyObject* callable = PyObject_GetAttrString(g_adapter, function);
    PyObject* result = nullptr;
    if (callable) {
        PyObject* positional = args ? args : PyTuple_New(0);
        result = PyObject_Call(callable, positional, kwargs);
        if (!args) {
            Py_DECREF(positional);
        }
    }
    Py_XDECREF(callable);
    Py_XDECREF(args);
    Py_XDECREF(kwargs);
    const bool returned = (result != nullptr);
    Py_XDECREF(result);
    reportAdapterCall(function, !returned, app);

    return returned;
}

// The menu's filter, as the adapter's launch() takes it; see tabtabtab_natron.launch().
struct MenuFilter {
    // "selectedKind" or "inputKind"; null for no such filter.
    const char* kindKey = nullptr;
    DataKindEnum kind = eDataKindImage;
    // Sent as "outputKind" and "sourceKind" when set.
    std::optional<DataKindEnum> outputKind;
    std::optional<DataKindEnum> sourceKind;
    // Whether the filter says needsPrimPathKnob, true or false.
    bool withPrimPathKnob = false;
    bool needsPrimPathKnob = false;
    // Replaces the kind filter.
    const TabMenuBridge::NetworkFilter* network = nullptr;
};

// A new tuple of Python strings; null when one cannot be made.
PyObject*
stringTuple(const std::vector<std::string>& strings)
{
    PyObject* tuple = PyTuple_New((Py_ssize_t)strings.size());

    if (!tuple) {
        return nullptr;
    }
    for (std::size_t i = 0; i < strings.size(); ++i) {
        PyObject* item = PyUnicode_FromString(strings[i].c_str());
        if (!item) {
            Py_DECREF(tuple);

            return nullptr;
        }
        PyTuple_SetItem(tuple, (Py_ssize_t)i, item);
    }

    return tuple;
}

// Sets context[key] to the strings, as a tuple: a list would make the context unhashable.
void
setStrings(PyObject* context,
           const char* key,
           const std::vector<std::string>& strings)
{
    PyObject* tuple = stringTuple(strings);

    if (!tuple) {
        PyErr_Clear();

        return;
    }
    PyDict_SetItemString(context, key, tuple);
    Py_DECREF(tuple);
}

// The adapter's network context; see tabtabtab_natron.launch().
PyObject*
networkContext(const TabMenuBridge::NetworkFilter& network)
{
    PyObject* context = PyDict_New();
    std::vector<std::string> labels;

    for (const std::string& target : network.targets) {
        labels.push_back(networkTargetLabel(target));
    }
    setStrings(context, "networkTargets", network.targets);
    setStrings(context, "networkTargetLabels", labels);
    PyObject* key = PyUnicode_FromString(network.key.c_str());
    if (key) {
        PyDict_SetItemString(context, "networkKey", key);
        Py_DECREF(key);
    } else {
        PyErr_Clear();
    }
    if (network.pluginIds) {
        setStrings(context, "networkPluginIds", *network.pluginIds);
    }
    PyDict_SetItemString(context, "networkUtilityNodes", network.withUtilityNodes ? Py_True : Py_False);
    PyDict_SetItemString(context, "networkInputNode", network.withInputNode ? Py_True : Py_False);

    return context;
}

bool
openMenu(NodeGraph* graph,
         const MenuFilter& filter,
         const std::optional<std::string>& initialText = std::nullopt)
{
    Gui* gui = graph->getGui();
    GuiAppInstancePtr app = gui ? gui->getApp() : GuiAppInstancePtr();
    if (!app) {
        return false;
    }

    PythonGILLocker pgl;
    if (!g_adapter) {
        return false;
    }
    PyObject* appObject = PyObject_GetAttrString(NATRON_PYTHON_NAMESPACE::getMainModule(), app->getAppIDString().c_str());
    if (!appObject) {
        reportAdapterCall("launch", true, app);

        return false;
    }
    PyObject* args;
    if (filter.network) {
        PyObject* context = networkContext(*filter.network);
        args = PyTuple_Pack(2, appObject, context);
        Py_DECREF(context);
    } else if (filter.kindKey || filter.outputKind) {
        PyObject* context = PyDict_New();
        if (filter.kindKey) {
            PyObject* kind = PyUnicode_FromString(TabMenuBridge::dataKindKey(filter.kind).toStdString().c_str());
            PyDict_SetItemString(context, filter.kindKey, kind);
            Py_DECREF(kind);
        }
        if (filter.outputKind) {
            PyObject* kind = PyUnicode_FromString(TabMenuBridge::dataKindKey(*filter.outputKind).toStdString().c_str());
            PyDict_SetItemString(context, "outputKind", kind);
            Py_DECREF(kind);
        }
        if (filter.sourceKind) {
            PyObject* kind = PyUnicode_FromString(TabMenuBridge::dataKindKey(*filter.sourceKind).toStdString().c_str());
            PyDict_SetItemString(context, "sourceKind", kind);
            Py_DECREF(kind);
        }
        if (filter.withPrimPathKnob) {
            PyDict_SetItemString(context, "needsPrimPathKnob", filter.needsPrimPathKnob ? Py_True : Py_False);
        }
        args = PyTuple_Pack(2, appObject, context);
        Py_DECREF(context);
    } else {
        args = PyTuple_Pack(1, appObject);
    }
    Py_DECREF(appObject);
    PyObject* kwargs = nullptr;
    if (initialText) {
        kwargs = PyDict_New();
        PyObject* text = PyUnicode_FromStringAndSize(initialText->data(), (Py_ssize_t)initialText->size());
        if (text) {
            PyDict_SetItemString(kwargs, "initial_text", text);
            Py_DECREF(text);
        } else {
            PyErr_Clear();
        }
    }

    return callAdapter("launch", args, app, kwargs);
}

// Where in graph's scene a node created now lands: at the cursor, or at the middle of the view
// when the cursor is elsewhere, as it is for a launch from a viewer.
QPointF
launchScenePos(NodeGraph* graph)
{
    const QWidget* vp = graph->viewport();
    const QPoint local = vp ? vp->mapFromGlobal(QCursor::pos()) : QPoint();
    if (vp && !vp->rect().contains(local)) {
        return graph->mapToScene(vp->rect().center());
    }

    return graph->mapToScene(graph->mapFromGlobal(QCursor::pos()));
}

// The kind every selected node outputs, false when the selection is empty, mixed, or holds a node
// whose output kind is polymorphic or not yet resolved.
bool
selectedOutputKind(NodeGraph* graph,
                   DataKindEnum* kind)
{
    bool found = false;

    for (const NodeGuiPtr& nodeGui : graph->getSelectedNodes()) {
        NodePtr node = nodeGui ? nodeGui->getNode() : NodePtr();
        if (!node) {
            continue;
        }
        bool ambiguous = false;
        const DataKindEnum nodeKind = node->getEffectiveOutputDataKind(&ambiguous);
        if (ambiguous || (nodeKind == eDataKindPolymorphic) || (found && (nodeKind != *kind))) {
            return false;
        }
        *kind = nodeKind;
        found = true;
    }

    return found;
}

// Puts back the nodes menu's previous args decorator however the action returns.
class NodesMenuArgsDecoratorScope {
public:
    explicit NodesMenuArgsDecoratorScope(const GuiApplicationManager::NodesMenuArgsDecorator& decorator)
        : _previous(appPTR->swapNodesMenuArgsDecorator(decorator))
    {
    }

    ~NodesMenuArgsDecoratorScope()
    {
        appPTR->swapNodesMenuArgsDecorator(_previous);
    }

    NodesMenuArgsDecoratorScope(const NodesMenuArgsDecoratorScope&) = delete;
    NodesMenuArgsDecoratorScope& operator=(const NodesMenuArgsDecoratorScope&) = delete;

private:
    GuiApplicationManager::NodesMenuArgsDecorator _previous;
};

// Closes the undo step it opened however the action returns.
class UndoStepScope {
public:
    UndoStepScope(UndoHistory* history,
                  const QString& name)
        : _history(history)
    {
        if (_history) {
            _history->openStep(name);
        }
    }

    ~UndoStepScope()
    {
        if (_history) {
            _history->closeStep();
        }
    }

    UndoStepScope(const UndoStepScope&) = delete;
    UndoStepScope& operator=(const UndoStepScope&) = delete;

private:
    UndoHistory* _history;
};

// The first node of after that is not in before, where after is a later copy of the same
// collection's list. A collection only appends, so the new nodes follow before's last one unless
// the action removed it.
NodePtr
firstAddedNode(const NodesList& before,
               const NodesList& after)
{
    if (before.empty()) {
        return after.empty() ? NodePtr() : after.front();
    }
    const NodePtr& last = before.back();
    for (NodesList::const_reverse_iterator it = after.rbegin(); it != after.rend(); ++it) {
        if (*it == last) {
            NodesList::const_iterator next = it.base();

            return (next == after.end()) ? NodePtr() : *next;
        }
    }
    std::unordered_set<const Node*> existing;
    existing.reserve(before.size());
    for (const NodePtr& node : before) {
        existing.insert(node.get());
    }
    for (const NodePtr& node : after) {
        if (existing.find(node.get()) == existing.end()) {
            return node;
        }
    }

    return NodePtr();
}

// Triggers action on graph as context says; see TabMenuBridge::launch(NodeGraph*, const LaunchContext&).
// Without a graph, or once its app or group is gone, the action is triggered as is.
void
triggerInContext(QAction* action,
                 const TabMenuBridge::LaunchContext& context,
                 NodeGraph* graph,
                 const QPointF& scenePos)
{
    Gui* gui = graph ? graph->getGui() : nullptr;
    GuiAppInstancePtr app = gui ? gui->getApp() : GuiAppInstancePtr();
    NodeCollectionPtr collection = graph ? graph->getGroup() : NodeCollectionPtr();
    if (!app || !collection) {
        action->trigger();

        return;
    }

    QString text = action->text();
    text.remove(QLatin1Char('&'));
    NodePtr created;
    {
        UndoStepScope step(gui->getUndoHistory(), QCoreApplication::translate("TabMenuBridge", "Create %1").arg(text));

        graph->clearSelection();
        const NodesList before = collection->getNodes();
        {
            NodeCreationContextScope scope(app, collection, scenePos);
            NodesMenuArgsDecoratorScope decorator(context.decorateArgs);
            action->trigger();
        }
        created = firstAddedNode(before, collection->getNodes());
        if (created && context.created) {
            context.created(created);
        }
    }
    if (created && context.stepClosed) {
        context.stepClosed(created);
    }
}
} // anonymous namespace

namespace TabMenuBridge {
QString
dataKindKey(DataKindEnum kind)
{
    switch (kind) {
    case eDataKindImage:
        return QString::fromUtf8("image");
    case eDataKindDeep:
        return QString::fromUtf8("deep");
    case eDataKindScene:
        return QString::fromUtf8("scene");
    case eDataKindPolymorphic:
        return QString::fromUtf8("polymorphic");
    case eDataKindRaw:
        return QString::fromUtf8("raw");
    case eDataKindGeometry:
        return QString::fromUtf8("geometry");
    case eDataKindNetwork:
        return QString::fromUtf8("network");
    }

    return QString();
}

void
triggerActionInGraph(QAction* action,
                     NodeGraph* graph,
                     const QPointF& scenePos)
{
    if (!action) {
        return;
    }
    Gui* gui = graph ? graph->getGui() : 0;
    GuiAppInstancePtr app = gui ? gui->getApp() : GuiAppInstancePtr();
    NodeCollectionPtr collection = graph ? graph->getGroup() : NodeCollectionPtr();
    if (!app || !collection) {
        action->trigger();

        return;
    }
    NodeCreationContextScope scope(app, collection, scenePos);
    action->trigger();
}

void
triggerAction(QAction* action)
{
    NodeCreationStageLog::Scope stage("tabMenuTrigger");
    // One choice per launch, and a nested trigger from inside the action is a plain one.
    std::shared_ptr<LaunchContext> context;
    context.swap(g_context);
    QPointer<QWidget> origin;
    origin.swap(g_focusOrigin);
    QPointer<ViewerTab> viewerOrigin;
    viewerOrigin.swap(g_viewerOrigin);
    if (!action) {
        return;
    }
    QPointer<QWidget> outerOrigin = g_triggerFocusOrigin;
    QPointer<ViewerTab> outerViewerOrigin = g_triggerViewerOrigin;
    g_triggerFocusOrigin = origin;
    g_triggerViewerOrigin = viewerOrigin;
    struct OriginRestore {
        QPointer<QWidget> outer;
        QPointer<ViewerTab> outerViewer;
        ~OriginRestore()
        {
            g_triggerFocusOrigin = outer;
            g_triggerViewerOrigin = outerViewer;
        }
    } restoreOrigin { outerOrigin, outerViewerOrigin };
    if (context) {
        triggerInContext(action, *context, g_target.data(), g_scenePos);

        return;
    }
    const QPointer<NodeGraph> graph = g_target;
    if (graph) {
        graph->armTabCreationCycle();
    }
    triggerActionInGraph(action, graph.data(), g_scenePos);
    if (graph) {
        graph->beginTabCreationCycle();
    }
}

QWidget*
creationFocusOrigin()
{
    return g_triggerFocusOrigin.data();
}

ViewerTab*
creationViewerOrigin()
{
    return g_triggerViewerOrigin.data();
}

void
launch(NodeGraph* graph,
       ViewerTab* viewer)
{
    if (!graph) {
        return;
    }
    Gui* gui = graph->getGui();
    if (!gui) {
        return;
    }
    GuiAppInstancePtr app = gui->getApp();
    if (!app) {
        return;
    }

    g_target = graph;
    g_scenePos = launchScenePos(graph);
    g_context.reset();
    g_focusOrigin = QApplication::focusWidget();
    g_viewerOrigin = viewer;
    MenuFilter filter;
    const std::optional<NetworkFilter> network = networkFilterOf(graph);
    if (network) {
        filter.network = &*network;
    } else if (selectedOutputKind(graph, &filter.kind)) {
        filter.kindKey = "selectedKind";
    }
    openMenu(graph, filter);
}

bool
launch(NodeGraph* graph,
       const LaunchContext& context)
{
    if (!graph || !graph->getGui() || !graph->getGui()->getApp()) {
        return false;
    }

    g_target = graph;
    g_scenePos = launchScenePos(graph);
    g_context = std::make_shared<LaunchContext>(context);
    g_focusOrigin = QApplication::focusWidget();
    g_viewerOrigin.clear();
    MenuFilter filter;
    if (g_context->network) {
        filter.network = &*g_context->network;
    } else {
        if (context.outputKind) {
            filter.outputKind = context.outputKind;
            filter.sourceKind = context.sourceKind;
        } else {
            filter.kindKey = "inputKind";
            filter.kind = context.inputKind;
        }
        filter.withPrimPathKnob = true;
        filter.needsPrimPathKnob = context.needsPrimPathKnob;
    }
    if (!openMenu(graph, filter, context.initialText)) {
        g_context.reset();

        return false;
    }

    return true;
}

bool
launchAnchors(NodeGraph* graph,
              bool findMode)
{
    Gui* gui = graph ? graph->getGui() : nullptr;
    GuiAppInstancePtr app = gui ? gui->getApp() : GuiAppInstancePtr();
    if (!app) {
        return false;
    }

    PythonGILLocker pgl;
    if (!g_adapter) {
        return false;
    }
    PyObject* appObject = PyObject_GetAttrString(NATRON_PYTHON_NAMESPACE::getMainModule(), app->getAppIDString().c_str());
    if (!appObject) {
        reportAdapterCall("launch_anchors", true, app);

        return false;
    }
    PyObject* args = PyTuple_Pack(2, appObject, findMode ? Py_True : Py_False);
    Py_DECREF(appObject);

    return callAdapter("launch_anchors", args, app);
}

std::optional<NetworkFilter>
networkFilterOf(NodeGraph* graph)
{
    NodeCollectionPtr group = graph ? graph->getGroup() : NodeCollectionPtr();
    NetworkBuilder* builder = dynamic_cast<NetworkBuilder*>(group.get());

    if (!builder) {
        return std::nullopt;
    }
    NetworkFilter filter;
    filter.targets = builder->getTargets();
    NodePtr node = builder->getNode();
    filter.key = node ? node->getFullyQualifiedName() : std::string();
    std::vector<std::string> creatable;
    bool anyRefused = false;
    for (const std::pair<std::string, std::vector<std::string>>& registered : NetworkBuilder::networkMenuPlugins()) {
        if (builder->refusesNewNode(registered.first, nullptr)) {
            anyRefused = true;
        } else {
            creatable.push_back(registered.first);
        }
    }
    if (anyRefused) {
        filter.pluginIds = creatable;
    }
    filter.withInputNode = !(builder->supportsTarget(kCurveNetTarget) && builder->refusesNewNode(PLUGINID_NATRON_INPUT, nullptr));

    return filter;
}

void
bootstrap()
{
    const QString wanted = QCoreApplication::applicationDirPath() + QString::fromUtf8("/../Resources/tabtabtab");
    const QString dir = QDir(wanted).canonicalPath();

    if (dir.isEmpty()) {
        std::cerr << "Tab menu: the tabtabtab folder is missing: " << QDir::cleanPath(wanted).toStdString() << std::endl;

        return;
    }

    const std::string path = pythonStringLiteral(dir);
    std::string script = "import sys\n";
    script += "if " + path + " not in sys.path:\n";
    script += "    sys.path.insert(0, " + path + ")\n";
    script += "import tabtabtab_natron\n";
    std::string err;
    if (!NATRON_PYTHON_NAMESPACE::interpretPythonScript(script, &err, 0)) {
        std::cerr << "Tab menu: could not import tabtabtab_natron from " << dir.toStdString() << ":\n"
                  << err << std::endl;

        return;
    }
    {
        PythonGILLocker pgl;
        if (g_adapter) {
            return;
        }
        g_adapter = PyImport_ImportModule("tabtabtab_natron");
        if (!g_adapter) {
            reportAdapterCall("import", true, GuiAppInstancePtr());

            return;
        }
        callAdapter("schedule_warm_up", nullptr, GuiAppInstancePtr());
    }

    QObject::connect(appPTR->getCurrentSettings().get(), &Settings::settingChanged, appPTR, [](KnobI* knob) {
        if (!knob) {
            return;
        }
        const std::string& name = knob->getName();
        if ((name == "tabMenuSearchModes") || (name == "tabMenuScroll")) {
            PythonGILLocker pgl;
            callAdapter("invalidate_preferences", nullptr, GuiAppInstancePtr());
        }
    });
    QObject::connect(appPTR, &GuiApplicationManager::nodesMenuRebuilt, appPTR, []() {
        invalidateItems();
    });
}

void
invalidateItems()
{
    if (!g_adapter) {
        return;
    }
    PythonGILLocker pgl;
    callAdapter("invalidate_items", nullptr, GuiAppInstancePtr());
}
} // namespace TabMenuBridge

NATRON_NAMESPACE_EXIT
