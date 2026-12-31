"""Unit tests for the Natron tabtabtab adapter (Gui/Resources/TabTabTab/tabtabtab_natron.py).

PySide6, shiboken6 and NatronGui are stubbed in sys.modules, following the
stub pattern used by the vendored core's own tests
(Gui/Resources/TabTabTab/tests/test_main_window_discovery.py). The adapter
calls tabtabtab_nuke_core.launch(...) through the module object, so that
module is stubbed too and its launch attribute can be swapped in after the
adapter is loaded.
"""

import importlib.util
import os
import sys
import tempfile
import types
import unittest
from unittest.mock import MagicMock


_ADAPTER_PATH = os.path.join(
    os.path.dirname(os.path.abspath(__file__)), "..", "..",
    "Gui", "Resources", "TabTabTab", "tabtabtab_natron.py",
)

_DEFAULT_SPACE_MODE_ORDER = ["anchored_fuzzy", "non_anchored_fuzzy", "consecutive"]

_CORE_CREATE_ORDER_TESTS_PATH = os.path.join(
    os.path.dirname(os.path.abspath(__file__)), "..", "..",
    "Gui", "Resources", "TabTabTab", "tests", "test_create_order.py",
)


_CORE_NODE_MODEL_TESTS_PATH = os.path.join(
    os.path.dirname(os.path.abspath(__file__)), "..", "..",
    "Gui", "Resources", "TabTabTab", "tests", "test_node_model_diff.py",
)


def _load_core_node_model_tests():
    spec = importlib.util.spec_from_file_location(
        "tabtabtab_core_node_model_tests", _CORE_NODE_MODEL_TESTS_PATH
    )
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


def _load_core_create_order_tests():
    spec = importlib.util.spec_from_file_location(
        "tabtabtab_core_create_order_tests", _CORE_CREATE_ORDER_TESTS_PATH
    )
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


class _FakeQIcon(object):
    def __init__(self, path):
        self.path = path

    def isNull(self):
        return False


class _FakeQColor(object):
    def __init__(self, value=None):
        self.value = value


class _FakeQKeySequence(object):
    NativeText = "NativeText"


_GRADE_RESOURCE_ICON = ":/Resources/Images/NativeNodes/Grade.svg"
_FAKE_QT_RESOURCES = {_GRADE_RESOURCE_ICON}


_FAKE_APP_FONT = object()
_FAKE_FONT_HEIGHT = 11


class _FakeFontMetrics(object):
    def __init__(self, font):
        self.font = font

    def height(self):
        return _FAKE_FONT_HEIGHT


class _FakeKeySequenceValue(object):
    def __init__(self, text):
        self._text = text

    def toString(self, fmt):
        return self._text


class _FakeAction(object):
    def __init__(self, shortcut_text="", icon_obj=None, text="", properties=None,
                 menu=None, visible=True, enabled=True):
        self._shortcut_text = shortcut_text
        self._icon_obj = icon_obj
        self._text = text
        self._properties = dict(properties or {})
        self._menu = menu
        self._visible = visible
        self._enabled = enabled
        self.trigger_calls = 0

    def shortcut(self):
        return _FakeKeySequenceValue(self._shortcut_text)

    def icon(self):
        return self._icon_obj

    def text(self):
        return self._text

    def property(self, name):
        return self._properties.get(name)

    def setProperty(self, name, value):
        self._properties[name] = value

    def menu(self):
        return self._menu

    def isVisible(self):
        return self._visible

    def isEnabled(self):
        return self._enabled

    def trigger(self):
        self.trigger_calls += 1


class _FakeMenu(object):
    def __init__(self, actions=None, enabled=True):
        self._actions = list(actions or [])
        self._enabled = enabled

    def actions(self):
        return list(self._actions)

    def isEnabled(self):
        return self._enabled


class _WatchableMenu(_FakeMenu):
    def __init__(self, actions=None, enabled=True):
        super(_WatchableMenu, self).__init__(actions, enabled)
        self.filters = []

    def installEventFilter(self, event_filter):
        self.filters.append(event_filter)

    def send(self, event_type):
        event = types.SimpleNamespace(type=lambda: event_type)
        for event_filter in self.filters:
            event_filter.eventFilter(self, event)


def _submenu(title, actions, owned=True):
    properties = {"natronPluginOwned": True, "natronGrouping": title} if owned else {}
    return _FakeAction(text=title, menu=_FakeMenu(actions), properties=properties)


def _plugin_action(label, plugin_id="", major=1, color="", shortcut=""):
    return _FakeAction(text=label, properties={
        "natronPluginOwned": True,
        "natronPluginID": plugin_id,
        "natronPluginMajor": major,
        "natronCategoryColor": color,
        "natronShortcut": shortcut,
    })


class _CppMenu(object):
    """A menu built in C++, which Python reaches only through wrappers."""

    def __init__(self, actions=None):
        self.actions = list(actions or [])
        self.filters = []
        self.destroyed_slots = []

    def send(self, event_type):
        event = types.SimpleNamespace(type=lambda: event_type)
        for event_filter in list(self.filters):
            event_filter.eventFilter(_MenuWrapper(self), event)

    def destroy(self):
        for slot in list(self.destroyed_slots):
            slot(None)


class _CppAction(object):
    def __init__(self, text, menu=None, properties=None):
        self.text = text
        self.menu = menu
        self.properties = dict(properties or {})


class _MenuWrapper(object):
    """A PySide wrapper of a C++ menu: unusable once invalidated, although
    the menu lives on."""

    def __init__(self, cpp):
        self._cpp = cpp
        self._valid = True
        self.destroyed = types.SimpleNamespace(connect=cpp.destroyed_slots.append)

    def _check(self):
        if not self._valid:
            raise RuntimeError("Internal C++ object (PySide6.QtWidgets.QMenu) already deleted.")

    def actions(self):
        self._check()
        return [_ActionWrapper(action) for action in self._cpp.actions]

    def isEnabled(self):
        self._check()
        return True

    def installEventFilter(self, event_filter):
        self._check()
        if event_filter not in self._cpp.filters:
            self._cpp.filters.append(event_filter)


class _ActionWrapper(object):
    """A PySide wrapper of a C++ action. The menu wrapper menu() returns is
    its child, invalidated once this wrapper is collected."""

    def __init__(self, cpp):
        self._cpp = cpp
        self._children = []

    def __del__(self):
        for child in self._children:
            child._valid = False

    def menu(self):
        if self._cpp.menu is None:
            return None
        child = _MenuWrapper(self._cpp.menu)
        self._children.append(child)
        return child

    def text(self):
        return self._cpp.text

    def property(self, name):
        return self._cpp.properties.get(name)

    def shortcut(self):
        return _FakeKeySequenceValue("")

    def isVisible(self):
        return True

    def isEnabled(self):
        return True


def _cpp_plugin_action(label, plugin_id):
    return _CppAction(label, properties={"natronPluginOwned": True, "natronPluginID": plugin_id})


class _FakeWidget(object):
    def __init__(self, classname="", parent=None, menubar=None):
        self._classname = classname
        self._parent = parent
        self._menubar = menubar

    def metaObject(self):
        return types.SimpleNamespace(className=lambda: self._classname)

    def parentWidget(self):
        return self._parent

    def menuBar(self):
        return self._menubar


class _FakeApp(object):
    def __init__(self):
        self.triggered = []

    def triggerTabMenuAction(self, action):
        self.triggered.append(action)
        if action is not None:
            action.trigger()


class _FakeChoiceParam(object):
    def __init__(self, option_id):
        self._option_id = option_id

    def getValue(self):
        return 0

    def getOption(self, value):
        return self._option_id


class _FakeBoolParam(object):
    def __init__(self, value):
        self._value = value

    def getValue(self):
        return self._value


class _FakeSettings(object):
    def __init__(self, params):
        self._params = params

    def getParam(self, name):
        return self._params.get(name)


def _make_main_window_instance(main_window_cls, classname="", parent=None, menubar=None):
    cls = type("FakeMainWindow", (main_window_cls,), {})
    instance = cls()
    instance._classname = classname
    instance._parent = parent
    instance._menubar = menubar
    instance.metaObject = lambda: types.SimpleNamespace(className=lambda: instance._classname)
    instance.parentWidget = lambda: instance._parent
    instance.menuBar = lambda: instance._menubar
    return instance


class _FakePopup(object):
    def __init__(self, parent=None, flags="DialogFlags"):
        self._parent = parent
        self._flags = flags
        self.set_parent_calls = []
        self.event_filters = []

    def installEventFilter(self, watcher):
        self.event_filters.append(watcher)

    def parent(self):
        return self._parent

    def windowFlags(self):
        return self._flags

    def setParent(self, parent, flags):
        self.set_parent_calls.append((parent, flags))
        self._parent = parent


def _make_qapp(active=None, top_level=None):
    return types.SimpleNamespace(
        activeWindow=lambda: active,
        topLevelWidgets=lambda: list(top_level or []),
    )


class _AdapterHarness(object):
    def __init__(self, module, qtcore, qtgui, qtwidgets, shiboken6_module,
                 natron_gui_module, natron_ns, core, scheduled, app_holder):
        self.module = module
        self.qtcore = qtcore
        self.qtgui = qtgui
        self.qtwidgets = qtwidgets
        self.shiboken6 = shiboken6_module
        self.natron_gui = natron_gui_module
        self.natron_ns = natron_ns
        self.core = core
        self.scheduled = scheduled
        self.app_holder = app_holder


class NatronAdapterTests(unittest.TestCase):
    def _load_adapter(self):
        scheduled = []

        qtcore = types.ModuleType("PySide6.QtCore")

        class _StubQTimer(object):
            @staticmethod
            def singleShot(delay_ms, callback):
                scheduled.append((delay_ms, callback))

        qtcore.QTimer = _StubQTimer
        qtcore.QObject = type("QObject", (object,), {})
        qtcore.QEvent = types.SimpleNamespace(Hide="Hide", Show="Show")

        class _StubQFile(object):
            @staticmethod
            def exists(path):
                return path in _FAKE_QT_RESOURCES or os.path.isfile(path)

        qtcore.QFile = _StubQFile

        qtgui = types.ModuleType("PySide6.QtGui")
        qtgui.QIcon = _FakeQIcon
        qtgui.QColor = _FakeQColor
        qtgui.QKeySequence = _FakeQKeySequence
        qtgui.QFontMetrics = _FakeFontMetrics

        app_holder = {"instance": _make_qapp()}

        qtwidgets = types.ModuleType("PySide6.QtWidgets")
        qtwidgets.QMainWindow = type("QMainWindow", (), {})
        qtwidgets.QWidget = type("QWidget", (), {"create": MagicMock()})

        class _StubQApplication(object):
            @staticmethod
            def instance():
                return app_holder["instance"]

            @staticmethod
            def font():
                return _FAKE_APP_FONT

        qtwidgets.QApplication = _StubQApplication

        pyside6 = types.ModuleType("PySide6")
        pyside6.QtCore = qtcore
        pyside6.QtGui = qtgui
        pyside6.QtWidgets = qtwidgets

        shiboken6_module = types.ModuleType("shiboken6")
        shiboken6_module.isValid = lambda obj: getattr(obj, "_valid", True)
        shiboken6_module.getCppPointer = lambda obj: (id(getattr(obj, "_cpp", obj)),)

        natron_ns = types.SimpleNamespace(
            getSettings=lambda: _FakeSettings({}),
            nodesMenu=lambda: None,
        )
        natron_gui_module = types.ModuleType("NatronGui")
        natron_gui_module.natron = natron_ns

        # Mirrors TabTabTabPlugin's default get_icon/get_color (the real
        # contract the adapter is written against), so NatronPlugin's
        # super() calls behave like they would against the real core.
        class _FakeTabTabTabPlugin(object):
            def get_icon(self, menuobj):
                try:
                    icon = menuobj.icon()
                    if isinstance(icon, qtgui.QIcon) and not icon.isNull():
                        return icon
                except Exception:
                    pass
                return None

            def get_color(self, menuobj):
                return (None, None)

        core = types.ModuleType("tabtabtab_nuke_core")
        core.DEFAULT_SPACE_MODE_ORDER = list(_DEFAULT_SPACE_MODE_ORDER)
        core.TabTabTabPlugin = _FakeTabTabTabPlugin
        core.find_qt_menu_items = lambda menubar: []
        core.set_main_window_finder = MagicMock()
        core.set_row_metrics = MagicMock()
        core.launch = MagicMock()
        core._tabtabtab_instance = None

        stub_modules = {
            "PySide6": pyside6,
            "PySide6.QtCore": qtcore,
            "PySide6.QtGui": qtgui,
            "PySide6.QtWidgets": qtwidgets,
            "shiboken6": shiboken6_module,
            "NatronGui": natron_gui_module,
            "tabtabtab_nuke_core": core,
        }
        previous = {name: sys.modules.get(name) for name in stub_modules}
        sys.modules.update(stub_modules)

        spec = importlib.util.spec_from_file_location(
            "tabtabtab_natron_under_test", _ADAPTER_PATH
        )
        module = importlib.util.module_from_spec(spec)
        try:
            spec.loader.exec_module(module)
        finally:
            for name in stub_modules:
                if previous[name] is None:
                    sys.modules.pop(name, None)
                else:
                    sys.modules[name] = previous[name]

        return _AdapterHarness(
            module, qtcore, qtgui, qtwidgets, shiboken6_module,
            natron_gui_module, natron_ns, core, scheduled, app_holder,
        )

    # --- node and command items ------------------------------------------

    def _set_nodes_menu(self, h, actions):
        menu = _FakeMenu(actions)
        h.natron_ns.nodesMenu = lambda: menu
        return menu

    def test_node_items_build_menupath_below_the_nodes_menu(self):
        h = self._load_adapter()
        blur = _plugin_action("Blur", "BlurOFX")
        self._set_nodes_menu(h, [_submenu("Filter", [blur])])
        plugin = h.module.NatronPlugin()

        items = plugin.get_items()

        self.assertEqual(len(items), 1)
        self.assertEqual(items[0]["menupath"], "Filter/Blur")
        self.assertIs(items[0]["menuobj"], blur)
        self.assertNotIn("shortcut", items[0])

    def test_search_aliases_property_becomes_the_items_aliases(self):
        h = self._load_adapter()
        scalar = _plugin_action("Value", "cycles_value")
        scalar.setProperty("natronSearchAliases", "float,scalar,int")
        plain = _plugin_action("Blur", "BlurOFX")
        self._set_nodes_menu(h, [_submenu("Filter", [scalar, plain])])
        plugin = h.module.NatronPlugin()

        items = {i["menupath"]: i for i in plugin.get_items()}

        self.assertEqual(items["Filter/Value"]["aliases"], ("float", "scalar", "int"))
        self.assertNotIn("aliases", items["Filter/Blur"])

    def _kernel_nodes_menu(self):
        def aliased(label, plugin_id, aliases):
            action = _plugin_action(label, plugin_id)
            action.setProperty("natronSearchAliases", aliases)
            return action

        return [
            _submenu("Filter", [
                aliased("ImageKernel", "ImageKernel", "imagewrangle,wrangle"),
                _plugin_action("Grade", "GradeOFX"),
            ]),
            _submenu("Geometry", [
                _submenu("Script", [
                    aliased("GeoKernel", "GeoKernel", "geowrangle,wrangle"),
                    aliased("Geo Kernel Graph", "GeoKernelGraph", "geovop,vop"),
                ]),
                _plugin_action("GeoPrimitive", "GeoPrimitive"),
                _submenu("VDB", [aliased("VolumeKernel", "VolumeKernel", "volumewrangle,wrangle")]),
            ]),
            _submenu("Particles", [
                aliased("ParticleKernel", "ParticleKernel", "particlewrangle,wrangle"),
                aliased("Particle Kernel Graph", "ParticleKernelGraph", "particlevop,vop"),
                _plugin_action("ParticleWind", "ParticleWind"),
            ]),
        ]

    def _filtered_rows(self, items, text):
        helpers = _load_core_node_model_tests()
        core = helpers._load_core()
        model = helpers._make_filtering_model(core, items, filtertext=text)
        model.update()
        return model._items

    def test_an_old_kernel_name_finds_the_kernel_under_its_own_name_only(self):
        h = self._load_adapter()
        self._set_nodes_menu(h, self._kernel_nodes_menu())
        items = h.module.NatronPlugin().get_items()
        cases = [
            ("GeoWrangle", "Geometry/Script/GeoKernel"),
            ("imagewrangle", "Filter/ImageKernel"),
            ("VolumeWrangle", "Geometry/VDB/VolumeKernel"),
            ("particlewrangle", "Particles/ParticleKernel"),
            ("geovop", "Geometry/Script/Geo Kernel Graph"),
            ("particlevop", "Particles/Particle Kernel Graph"),
        ]

        for typed, menupath in cases:
            rows = self._filtered_rows(items, typed)
            paths = [r["menupath"] for r in rows]
            self.assertEqual(paths[:1], [menupath], typed)
            self.assertEqual(paths.count(menupath), 1, typed)
            label = menupath.rpartition("/")[2]
            self.assertTrue(rows[0]["text"].startswith(label + " ["), (typed, rows[0]["text"]))
            self.assertFalse(any(r["text"].lower().startswith(typed.lower()) for r in rows), typed)

    def test_wrangle_and_vop_list_every_kernel_of_their_kind(self):
        h = self._load_adapter()
        self._set_nodes_menu(h, self._kernel_nodes_menu())
        items = h.module.NatronPlugin().get_items()

        wrangles = [r["menupath"] for r in self._filtered_rows(items, "wrangle")]
        vops = [r["menupath"] for r in self._filtered_rows(items, "vop")]

        self.assertEqual(sorted(wrangles), [
            "Filter/ImageKernel", "Geometry/Script/GeoKernel",
            "Geometry/VDB/VolumeKernel", "Particles/ParticleKernel",
        ])
        self.assertEqual(sorted(vops), [
            "Geometry/Script/Geo Kernel Graph", "Particles/Particle Kernel Graph",
        ])

    def test_nested_groupings_and_top_level_leaves(self):
        h = self._load_adapter()
        self._set_nodes_menu(h, [
            _submenu("Extra", [_submenu("Filter", [_plugin_action("Bloom")])]),
            _FakeAction(text="Loose"),
        ])
        plugin = h.module.NatronPlugin()

        paths = [i["menupath"] for i in plugin.get_items()]

        self.assertEqual(paths, ["Extra/Filter/Bloom", "Loose"])

    def test_slash_in_label_is_substituted_and_shortcut_property_used(self):
        h = self._load_adapter()
        self._set_nodes_menu(h, [_submenu("Merge", [_plugin_action("A/B", shortcut="M")])])
        plugin = h.module.NatronPlugin()

        items = plugin.get_items()

        self.assertEqual(items[0]["menupath"], u"Merge/A\u2215B")
        self.assertEqual(items[0]["shortcut"], "M")

    def test_menu_text_ampersands_are_unescaped(self):
        h = self._load_adapter()
        self._set_nodes_menu(h, [_submenu("R&&D", [_plugin_action("Shuffle && Copy"),
                                                   _FakeAction(text="&Mine")])])
        plugin = h.module.NatronPlugin()

        paths = [i["menupath"] for i in plugin.get_items()]

        self.assertEqual(paths, ["R&D/Shuffle & Copy", "R&D/Mine"])

    def test_older_majors_keep_their_version_encoded_labels(self):
        h = self._load_adapter()
        self._set_nodes_menu(h, [_submenu("Filter", [
            _plugin_action("Blurry", "test.Blurry", 2),
            _plugin_action("Blurry 1", "test.Blurry", 1),
        ])])
        plugin = h.module.NatronPlugin()

        paths = [i["menupath"] for i in plugin.get_items()]

        self.assertEqual(paths, ["Filter/Blurry", "Filter/Blurry 1"])

    def test_python_action_with_a_plugin_path_is_kept_and_numbered(self):
        h = self._load_adapter()
        plus = _plugin_action("Plus", "PlusOFX")
        python_plus = _FakeAction(text="Plus", shortcut_text="Alt+P")
        self._set_nodes_menu(h, [_submenu("Merge", [plus, python_plus])])
        plugin = h.module.NatronPlugin()

        items = plugin.get_items()

        self.assertEqual([i["menupath"] for i in items], ["Merge/Plus", "Merge/Plus (2)"])
        self.assertIs(items[1]["menuobj"], python_plus)
        self.assertEqual(items[1]["shortcut"], "Alt+P")

    def test_python_action_under_merge_is_listed_and_triggers(self):
        h = self._load_adapter()
        mine = _FakeAction(text="My Merge Tool")
        self._set_nodes_menu(h, [_submenu("Merge", [_plugin_action("Plus"), mine])])
        app = _FakeApp()
        plugin = h.module.NatronPlugin()
        plugin.set_app(app)

        items = [i for i in plugin.get_items() if i["menupath"] == "Merge/My Merge Tool"]
        self.assertEqual(len(items), 1)
        plugin.invoke(items[0])

        self.assertEqual(app.triggered, [mine])
        self.assertEqual(mine.trigger_calls, 1)

    def test_hidden_disabled_and_separator_actions_are_skipped(self):
        h = self._load_adapter()
        self._set_nodes_menu(h, [
            _submenu("Filter", [
                _plugin_action("Blur"),
                _FakeAction(text="Hidden", visible=False),
                _FakeAction(text="Disabled", enabled=False),
                _FakeAction(text=""),
            ]),
            _FakeAction(text="Off", menu=_FakeMenu([_FakeAction(text="X")], enabled=False)),
        ])
        plugin = h.module.NatronPlugin()

        paths = [i["menupath"] for i in plugin.get_items()]

        self.assertEqual(paths, ["Filter/Blur"])

    def test_no_nodes_menu_lists_no_node_items(self):
        h = self._load_adapter()
        h.natron_ns.nodesMenu = lambda: None
        plugin = h.module.NatronPlugin()

        self.assertEqual(plugin.get_items(), [])

    def test_duplicate_menupath_gets_suffix(self):
        h = self._load_adapter()
        self._set_nodes_menu(h, [_submenu("Filter", [_plugin_action("Blur", "BlurOFX1"),
                                                     _plugin_action("Blur", "BlurOFX2")])])
        plugin = h.module.NatronPlugin()

        items = plugin.get_items()

        self.assertEqual([i["menupath"] for i in items], ["Filter/Blur", "Filter/Blur (2)"])

    def test_command_items_appended_with_shortcut(self):
        h = self._load_adapter()
        app = _FakeApp()
        plugin = h.module.NatronPlugin()
        plugin.set_app(app)

        action = _FakeAction(shortcut_text="Ctrl+P")
        h.module.find_qt_menu_items = lambda menubar: [
            {"menuobj": action, "menupath": "Edit/Preferences"}
        ]
        window = _FakeWidget(classname="Natron::Gui", menubar=object())
        h.app_holder["instance"] = _make_qapp(active=window)

        items = plugin.get_items()

        self.assertEqual(len(items), 1)
        self.assertEqual(items[0]["menupath"], "Edit/Preferences")
        self.assertIs(items[0]["menuobj"], action)
        self.assertEqual(items[0]["shortcut"], "Ctrl+P")

    def test_command_items_without_shortcut_text_omit_key(self):
        h = self._load_adapter()
        app = _FakeApp()
        plugin = h.module.NatronPlugin()
        plugin.set_app(app)

        action = _FakeAction(shortcut_text="")
        h.module.find_qt_menu_items = lambda menubar: [
            {"menuobj": action, "menupath": "File/Open"}
        ]
        window = _FakeWidget(classname="Natron::Gui", menubar=object())
        h.app_holder["instance"] = _make_qapp(active=window)

        items = plugin.get_items()

        self.assertNotIn("shortcut", items[0])

    # --- colour hook -------------------------------------------------------

    def test_get_color_reads_the_category_colour_property(self):
        h = self._load_adapter()
        plugin = h.module.NatronPlugin()
        action = _plugin_action("Blur", color="#112233")

        left, text = plugin.get_color(action)

        self.assertIsInstance(left, h.qtgui.QColor)
        self.assertEqual(left.value, "#112233")
        self.assertIsInstance(text, h.qtgui.QColor)
        self.assertEqual(text.value, "#112233")

    def test_get_color_returns_none_for_empty_color(self):
        h = self._load_adapter()
        plugin = h.module.NatronPlugin()

        self.assertEqual(plugin.get_color(_plugin_action("Blur", color="")), (None, None))

    def test_get_color_returns_none_for_command_items(self):
        h = self._load_adapter()
        plugin = h.module.NatronPlugin()
        action = _FakeAction()

        self.assertEqual(plugin.get_color(action), (None, None))

    # --- invoke --------------------------------------------------------------

    def test_invoke_node_triggers_through_the_app_at_once(self):
        h = self._load_adapter()
        app = _FakeApp()
        plugin = h.module.NatronPlugin()
        plugin.set_app(app)
        blur = _plugin_action("Blur", "BlurOFX")

        plugin.invoke({"menuobj": blur})

        self.assertEqual(h.scheduled, [])
        self.assertEqual(app.triggered, [blur])
        self.assertEqual(blur.trigger_calls, 1)

    def test_invoke_action_triggers_at_once(self):
        h = self._load_adapter()
        plugin = h.module.NatronPlugin()
        action = _FakeAction()

        plugin.invoke({"menuobj": action})

        self.assertEqual(h.scheduled, [])
        self.assertEqual(action.trigger_calls, 1)

    def test_invoke_action_skipped_when_shiboken_invalid(self):
        h = self._load_adapter()
        h.shiboken6.isValid = lambda obj: False
        plugin = h.module.NatronPlugin()
        action = _FakeAction()

        plugin.invoke({"menuobj": action})

        self.assertEqual(action.trigger_calls, 0)

    def test_invoke_action_swallows_runtime_error_from_shiboken(self):
        h = self._load_adapter()

        def _raise(obj):
            raise RuntimeError("wrapped C++ object destroyed")

        h.shiboken6.isValid = _raise
        plugin = h.module.NatronPlugin()
        action = _FakeAction()

        plugin.invoke({"menuobj": action})

        self.assertEqual(action.trigger_calls, 0)

    # --- warm-up -------------------------------------------------------------

    def test_warm_up_prepares_the_popup_without_showing_it(self):
        h = self._load_adapter()
        window = types.SimpleNamespace(isVisible=lambda: True)
        h.module._find_natron_main_window = lambda: window
        popup = MagicMock()

        def _preload(plugin, space_mode_order=None, scroll_enabled=False):
            h.core._tabtabtab_instance = popup

        h.core.preload = _preload

        h.module._warm_up(1)

        popup.layout.return_value.activate.assert_called_once_with()
        # winId() would make every child of the main window native.
        h.module.QtWidgets.QWidget.create.assert_called_once_with(popup)
        popup.winId.assert_not_called()
        popup.create.assert_not_called()
        popup.grab.assert_called_once_with()
        popup.show.assert_not_called()
        popup.setFocus.assert_not_called()
        popup.activateWindow.assert_not_called()

    def test_warm_up_waits_for_the_main_window(self):
        h = self._load_adapter()
        h.module._find_natron_main_window = lambda: None
        h.core.preload = MagicMock()

        h.module._warm_up(2)

        h.core.preload.assert_not_called()
        self.assertEqual(len(h.scheduled), 1)

    # --- icon hook -----------------------------------------------------------

    def test_get_icon_comes_from_the_node_action(self):
        h = self._load_adapter()
        plugin = h.module.NatronPlugin()
        icon_obj = h.qtgui.QIcon(_GRADE_RESOURCE_ICON)
        grade = _FakeAction(text="Grade", icon_obj=icon_obj)

        self.assertIs(plugin.get_icon(grade), icon_obj)

    def test_get_icon_uses_the_base_for_commands(self):
        h = self._load_adapter()
        plugin = h.module.NatronPlugin()
        icon_obj = h.qtgui.QIcon("/some/path")

        action_with_icon = _FakeAction(icon_obj=icon_obj)
        action_without_icon = _FakeAction(icon_obj=None)

        self.assertIs(plugin.get_icon(action_with_icon), icon_obj)
        self.assertIsNone(plugin.get_icon(action_without_icon))

    # --- weights path --------------------------------------------------------

    def test_get_weights_file_default_path(self):
        h = self._load_adapter()

        expected = os.path.join(os.path.expanduser("~/.Natron"), "tabtabtab_weights.json")
        self.assertEqual(h.module._plugin.get_weights_file(), expected)

    def test_set_storage_dir_repoints_weights_file_and_creates_nothing(self):
        h = self._load_adapter()
        tmp_dir = tempfile.mkdtemp()
        try:
            h.module.set_storage_dir(tmp_dir)

            path = h.module._plugin.get_weights_file()

            self.assertEqual(path, os.path.join(tmp_dir, "tabtabtab_weights.json"))
            self.assertFalse(os.path.exists(path))
        finally:
            os.rmdir(tmp_dir)

    # --- anchor menu -----------------------------------------------------------

    def _anchor_window(self, h, entries):
        h.module.QtWidgets.QMenu = type("QMenu", (), {})
        actions = [_FakeAction(text=text, properties={"natronAnchorGroup": group}) for text, group in entries]
        menu = _FakeMenu(actions)
        window = types.SimpleNamespace(findChild=lambda cls, name: menu if name == "natronAnchorMenu" else None)
        return window, actions

    def _anchor_popup(self):
        popup = MagicMock()
        popup.parent.return_value = None
        return popup

    def test_anchor_items_keep_duplicate_names_apart(self):
        h = self._load_adapter()
        window, actions = self._anchor_window(h, [
            ("Twin", "Anchors"), ("Twin", "Anchors"), ("Comp", "Backdrops"), ("Comp", "Backdrops"), ("Solo", "Anchors"),
        ])

        items = h.module._anchor_items(window)

        paths = [item["menupath"] for item in items]
        self.assertEqual(len(set(paths)), len(paths))
        self.assertEqual([item["menuobj"] for item in items], actions)
        self.assertEqual(paths[0], "Anchors/Twin")
        self.assertEqual(paths[2], "Backdrops/Comp")
        self.assertEqual(paths[4], "Anchors/Solo")

    def test_anchor_menu_opens_blank_every_time(self):
        h = self._load_adapter()
        window, _ = self._anchor_window(h, [("Hero", "Anchors")])
        h.module._window_for = lambda app: window
        popup = self._anchor_popup()
        h.module._anchor_popup = popup

        for find_mode in (True, True, False, False, True):
            popup.prefill.reset_mock()
            popup.show.reset_mock()
            h.module.launch_anchors(_FakeApp(), find_mode)
            popup.prefill.assert_called_once_with("")
            popup.show.assert_called_once_with()

    def test_set_storage_dir_repoints_live_anchor_popup(self):
        h = self._load_adapter()
        popup = self._anchor_popup()
        h.module._anchor_popup = popup
        tmp_dir = tempfile.mkdtemp()
        try:
            h.module.set_storage_dir(tmp_dir)

            popup.set_weights_file.assert_called_once_with(os.path.join(tmp_dir, "tabtabtab_anchor_weights.json"))
        finally:
            os.rmdir(tmp_dir)

    # --- preferences -----------------------------------------------------------

    def test_read_preferences_valid(self):
        h = self._load_adapter()
        h.natron_ns.getSettings = lambda: _FakeSettings({
            "tabMenuSearchModes": _FakeChoiceParam("consecutive,anchored_fuzzy,non_anchored_fuzzy"),
            "tabMenuScroll": _FakeBoolParam(False),
        })

        order, scroll = h.module._read_preferences()

        self.assertEqual(order, ["consecutive", "anchored_fuzzy", "non_anchored_fuzzy"])
        self.assertFalse(scroll)

    def test_read_preferences_missing_param_falls_back(self):
        h = self._load_adapter()
        h.natron_ns.getSettings = lambda: _FakeSettings({})

        order, scroll = h.module._read_preferences()

        self.assertEqual(order, _DEFAULT_SPACE_MODE_ORDER)
        self.assertTrue(scroll)

    def test_read_preferences_non_permutation_falls_back(self):
        h = self._load_adapter()
        h.natron_ns.getSettings = lambda: _FakeSettings({
            "tabMenuSearchModes": _FakeChoiceParam("consecutive,consecutive,anchored_fuzzy"),
            "tabMenuScroll": _FakeBoolParam(True),
        })

        order, scroll = h.module._read_preferences()

        self.assertEqual(order, _DEFAULT_SPACE_MODE_ORDER)
        self.assertTrue(scroll)

    def test_read_preferences_exception_falls_back(self):
        h = self._load_adapter()

        def _raise():
            raise RuntimeError("settings unavailable")

        h.natron_ns.getSettings = _raise

        order, scroll = h.module._read_preferences()

        self.assertEqual(order, _DEFAULT_SPACE_MODE_ORDER)
        self.assertTrue(scroll)

    # --- filtered launch --------------------------------------------------------

    def _kind_menu(self, h):
        def node(label, kind, prim_knob=""):
            action = _plugin_action(label, label)
            action._properties["natronInputKind"] = kind
            action._properties["natronPrimPathKnob"] = prim_knob
            return action

        self._set_nodes_menu(h, [
            _submenu("3D", [
                _submenu("USD", [
                    node("USDEditTransform", "scene", "primPattern"),
                    node("USDPrune", "scene", "primPattern"),
                    node("USDMerge", "scene"),
                    node("USDPreviewSurface", "", "primPath"),
                    node("USDXformPrim", "scene", "primPath"),
                ]),
            ]),
            _submenu("Filter", [node("Blur", "image")]),
            _submenu("Color", [node("Grade", "image")]),
            _submenu("Other", [node("Dot", "polymorphic")]),
        ])
        h.module.find_qt_menu_items = lambda menubar: [
            {"menuobj": _FakeAction(), "menupath": "Edit/Preferences"}
        ]
        window = _FakeWidget(classname="Natron::Gui", menubar=object())
        h.app_holder["instance"] = _make_qapp(active=window)

    def _labels(self, items):
        return sorted(i["menupath"].split("/")[-1] for i in items)

    def test_scene_context_lists_scene_nodes_with_a_prim_knob_only(self):
        h = self._load_adapter()
        self._kind_menu(h)

        h.module.launch(_FakeApp(), {"inputKind": "scene", "needsPrimPathKnob": True})
        items = h.module._plugin.get_items()

        # USDPreviewSurface is a source with no scene input, so nothing can be inserted
        # after a scene node as one, prim path knob or not.
        self.assertEqual(self._labels(items), ["USDEditTransform", "USDPrune", "USDXformPrim"])

    def test_kind_context_without_knob_requirement_keeps_polymorphic_inputs(self):
        h = self._load_adapter()
        self._kind_menu(h)

        h.module.launch(_FakeApp(), {"inputKind": "image", "needsPrimPathKnob": False})
        items = h.module._plugin.get_items()

        self.assertEqual(self._labels(items), ["Blur", "Dot", "Grade"])

    def test_polymorphic_input_kind_lists_every_node_with_an_input_and_no_command(self):
        h = self._load_adapter()
        self._kind_menu(h)

        h.module.launch(_FakeApp(), {"inputKind": "polymorphic", "needsPrimPathKnob": False})
        items = h.module._plugin.get_items()

        # USDPreviewSurface is a source: the pipe would have nowhere to connect.
        self.assertEqual(self._labels(items), [
            "Blur", "Dot", "Grade", "USDEditTransform", "USDMerge", "USDPrune", "USDXformPrim",
        ])

    def test_plain_launch_after_a_filtered_one_lists_everything(self):
        h = self._load_adapter()
        self._kind_menu(h)

        h.module.launch(_FakeApp(), {"inputKind": "scene", "needsPrimPathKnob": True})
        h.module.launch(_FakeApp())
        items = h.module._plugin.get_items()

        labels = self._labels(items)
        self.assertIn("Blur", labels)
        self.assertIn("USDPreviewSurface", labels)
        self.assertIn("Preferences", labels)

    def test_filtered_choice_triggers_through_the_app(self):
        h = self._load_adapter()
        self._kind_menu(h)
        app = _FakeApp()

        h.module.launch(app, {"inputKind": "scene", "needsPrimPathKnob": True})
        items = h.module._plugin.get_items()
        prune = [i for i in items if i["menupath"].endswith("USDPrune")][0]
        h.module._plugin.invoke(prune)
        for _delay, callback in list(h.scheduled):
            callback()

        self.assertEqual(app.triggered, [prune["menuobj"]])

    def _run_scheduled(self, h):
        while h.scheduled:
            _delay, callback = h.scheduled.pop(0)
            callback()

    def test_filtered_launch_closed_without_a_choice_ends_the_launch(self):
        h = self._load_adapter()
        self._kind_menu(h)
        app = _FakeApp()

        h.module.launch(app, {"inputKind": "scene", "needsPrimPathKnob": True})
        h.module._plugin.closed()

        self.assertEqual(app.triggered, [None])

    def test_filtered_launch_closed_after_a_choice_sends_the_choice_only(self):
        h = self._load_adapter()
        self._kind_menu(h)
        app = _FakeApp()

        h.module.launch(app, {"inputKind": "scene", "needsPrimPathKnob": True})
        prune = [i for i in h.module._plugin.get_items() if i["menupath"].endswith("USDPrune")][0]
        h.module._plugin.invoke(prune)
        h.module._plugin.closed()
        self._run_scheduled(h)

        self.assertEqual(app.triggered, [prune["menuobj"]])

    def test_plain_launch_closed_without_a_choice_sends_nothing(self):
        h = self._load_adapter()
        self._kind_menu(h)
        app = _FakeApp()

        h.module.launch(app)
        h.module._plugin.closed()

        self.assertEqual(app.triggered, [])

    def test_hiding_the_popup_ends_a_filtered_launch_once(self):
        h = self._load_adapter()
        self._kind_menu(h)
        popup = _FakePopup()
        h.core._tabtabtab_instance = popup
        app = _FakeApp()

        h.module.launch(app, {"inputKind": "scene", "needsPrimPathKnob": True})
        h.module.launch(app, {"inputKind": "scene", "needsPrimPathKnob": True})
        self.assertEqual(len(popup.event_filters), 1)
        watcher = popup.event_filters[0]
        hide = types.SimpleNamespace(type=lambda: "Hide")
        self.assertFalse(watcher.eventFilter(popup, hide))
        self._run_scheduled(h)
        watcher.eventFilter(popup, hide)
        self._run_scheduled(h)

        self.assertEqual(app.triggered, [None])

    def _selected_kind_menu(self, h):
        def node(label, kinds):
            action = _plugin_action(label, label)
            action._properties["natronInputKinds"] = kinds
            action._properties["natronInputKind"] = kinds.split(",")[0]
            return action

        self._set_nodes_menu(h, [
            _submenu("Deep", [
                node("DeepFromImage", "image"),
                node("DeepMerge", "deep"),
                node("DeepToImage", "deep"),
                node("DeepHoldout", "deep,image"),
            ]),
            _submenu("3D", [
                node("USDPrune", "scene"),
                node("USDMerge", "scene"),
                node("Project3D", "image,scene"),
                node("USDCamera", ""),
            ]),
            _submenu("Filter", [node("Blur", "image")]),
            _submenu("Image", [node("Constant", "")]),
            _submenu("Other", [node("Dot", "polymorphic")]),
        ])
        h.module.find_qt_menu_items = lambda menubar: [
            {"menuobj": _FakeAction(), "menupath": "Edit/Preferences"}
        ]
        window = _FakeWidget(classname="Natron::Gui", menubar=object())
        h.app_holder["instance"] = _make_qapp(active=window)

    def test_selected_deep_node_lists_nodes_with_a_deep_input_only(self):
        h = self._load_adapter()
        self._selected_kind_menu(h)

        h.module.launch(_FakeApp(), {"selectedKind": "deep"})
        items = h.module._plugin.get_items()

        self.assertEqual(self._labels(items), ["Constant", "DeepHoldout", "DeepMerge", "DeepToImage", "Dot", "Preferences", "USDCamera"])

    def test_selected_scene_node_lists_nodes_with_a_scene_input_only(self):
        h = self._load_adapter()
        self._selected_kind_menu(h)

        h.module.launch(_FakeApp(), {"selectedKind": "scene"})
        items = h.module._plugin.get_items()

        self.assertEqual(self._labels(items), ["Constant", "Dot", "Preferences", "Project3D", "USDCamera", "USDMerge", "USDPrune"])

    def test_selected_image_node_lists_nodes_with_an_image_input_only(self):
        h = self._load_adapter()
        self._selected_kind_menu(h)

        h.module.launch(_FakeApp(), {"selectedKind": "image"})
        items = h.module._plugin.get_items()

        self.assertEqual(self._labels(items), ["Blur", "Constant", "DeepFromImage", "DeepHoldout", "Dot", "Preferences", "Project3D", "USDCamera"])

    def test_selected_kind_lists_zero_input_nodes_for_every_kind(self):
        for kind in ("image", "scene", "deep"):
            h = self._load_adapter()
            self._selected_kind_menu(h)

            h.module.launch(_FakeApp(), {"selectedKind": kind})
            labels = self._labels(h.module._plugin.get_items())

            self.assertIn("Constant", labels, kind)
            self.assertIn("USDCamera", labels, kind)

    def test_selected_network_lists_zero_input_nodes(self):
        h = self._load_adapter()
        self._selected_kind_menu(h)

        h.module.launch(_FakeApp(), {"selectedKind": "network"})
        labels = self._labels(h.module._plugin.get_items())

        self.assertIn("Constant", labels)
        self.assertIn("USDCamera", labels)

    def test_selected_kind_still_drops_a_mask_only_node_of_another_kind(self):
        h = self._load_adapter()
        self._selected_kind_menu(h)
        mask_only = _plugin_action("MaskOnly", "MaskOnly")
        mask_only._properties["natronInputKinds"] = ""
        mask_only._properties["natronInputKind"] = "scene"
        self._set_nodes_menu(h, [_submenu("Other", [mask_only, _plugin_action("Constant", "Constant")])])

        h.module.launch(_FakeApp(), {"selectedKind": "image"})
        labels = self._labels(h.module._plugin.get_items())

        self.assertNotIn("MaskOnly", labels)
        self.assertIn("Constant", labels)

    def test_input_kind_context_still_drops_zero_input_nodes_with_a_selected_kind(self):
        h = self._load_adapter()
        self._selected_kind_menu(h)

        h.module.launch(_FakeApp(), {"inputKind": "image", "selectedKind": "image"})
        labels = self._labels(h.module._plugin.get_items())

        self.assertNotIn("Constant", labels)
        self.assertNotIn("USDCamera", labels)

    def _output_kind_menu(self, h):
        def node(label, input_kind, output_kind, prim_knob=""):
            action = _plugin_action(label, label)
            action._properties["natronInputKind"] = input_kind
            action._properties["natronInputKinds"] = input_kind
            action._properties["natronOutputKind"] = output_kind
            action._properties["natronPrimPathKnob"] = prim_knob
            return action

        script = _FakeAction(text="My Script", properties={"natronPluginOwned": False})
        self._set_nodes_menu(h, [
            _submenu("Image", [node("Constant", "", "image"), node("Read", "", "image")]),
            _submenu("Filter", [node("Blur", "image", "image")]),
            _submenu("Color", [node("Grade", "image", "image")]),
            _submenu("Deep", [node("DeepMerge", "deep", "deep"), node("DeepToImage", "deep", "image")]),
            _submenu("3D", [
                node("USDRead", "", "scene"),
                node("USDPrune", "scene", "scene", "primPattern"),
                node("GeoCurve", "", "geometry"),
                node("Project3D", "image", "scene"),
            ]),
            _submenu("Other", [
                node("Dot", "polymorphic", "polymorphic"),
                node("Switch", "polymorphic", "polymorphic"),
                node("Group", "polymorphic", "polymorphic"),
            ]),
            script,
        ])
        h.module.find_qt_menu_items = lambda menubar: [
            {"menuobj": _FakeAction(), "menupath": "Edit/Preferences"}
        ]
        window = _FakeWidget(classname="Natron::Gui", menubar=object())
        h.app_holder["instance"] = _make_qapp(active=window)

    def test_output_kind_lists_node_types_feeding_that_kind_and_no_command(self):
        h = self._load_adapter()
        self._output_kind_menu(h)

        h.module.launch(_FakeApp(), {"outputKind": "image"})
        labels = self._labels(h.module._plugin.get_items())

        self.assertEqual(labels, ["Blur", "Constant", "DeepToImage", "Dot", "Grade", "Group", "Read", "Switch"])
        self.assertNotIn("USDRead", labels)
        self.assertNotIn("GeoCurve", labels)
        self.assertNotIn("Preferences", labels)

    def test_polymorphic_output_kind_lists_every_node_type_with_an_output(self):
        h = self._load_adapter()
        self._output_kind_menu(h)

        h.module.launch(_FakeApp(), {"outputKind": "polymorphic"})
        labels = self._labels(h.module._plugin.get_items())

        self.assertEqual(labels, [
            "Blur", "Constant", "DeepMerge", "DeepToImage", "Dot", "GeoCurve", "Grade", "Group",
            "Project3D", "Read", "Switch", "USDPrune", "USDRead",
        ])

    def test_output_kind_combines_with_needs_prim_path_knob(self):
        h = self._load_adapter()
        self._output_kind_menu(h)

        h.module.launch(_FakeApp(), {"outputKind": "scene", "needsPrimPathKnob": False})
        self.assertEqual(self._labels(h.module._plugin.get_items()), [
            "Dot", "Group", "Project3D", "Switch", "USDPrune", "USDRead",
        ])
        h.module.launch(_FakeApp(), {"outputKind": "scene", "needsPrimPathKnob": True})
        self.assertEqual(self._labels(h.module._plugin.get_items()), ["USDPrune"])

    def test_source_kind_drops_node_types_whose_inputs_cannot_take_the_held_source(self):
        h = self._load_adapter()
        self._output_kind_menu(h)

        h.module.launch(_FakeApp(), {"outputKind": "image", "sourceKind": "image"})
        labels = self._labels(h.module._plugin.get_items())

        self.assertEqual(labels, ["Blur", "Dot", "Grade", "Group", "Switch"])
        self.assertNotIn("DeepToImage", labels)
        self.assertNotIn("Constant", labels)

    def test_polymorphic_source_kind_keeps_every_node_type_with_an_input(self):
        h = self._load_adapter()
        self._output_kind_menu(h)

        h.module.launch(_FakeApp(), {"outputKind": "image", "sourceKind": "polymorphic"})
        self.assertEqual(self._labels(h.module._plugin.get_items()), [
            "Blur", "DeepToImage", "Dot", "Grade", "Group", "Switch",
        ])

    def test_launch_without_output_kind_lists_what_it_did_before_the_filter(self):
        h = self._load_adapter()
        self._output_kind_menu(h)

        # Without outputKind, each filter lists what it lists for these entries alone.
        h.module.launch(_FakeApp(), {"outputKind": "image"})
        h.module.launch(_FakeApp())
        self.assertEqual(self._labels(h.module._plugin.get_items()), [
            "Blur", "Constant", "DeepMerge", "DeepToImage", "Dot", "GeoCurve", "Grade", "Group",
            "My Script", "Preferences", "Project3D", "Read", "Switch", "USDPrune", "USDRead",
        ])
        h.module.launch(_FakeApp(), {"inputKind": "image"})
        self.assertEqual(self._labels(h.module._plugin.get_items()), [
            "Blur", "Dot", "Grade", "Group", "Project3D", "Switch",
        ])
        h.module.launch(_FakeApp(), {"selectedKind": "image"})
        self.assertEqual(self._labels(h.module._plugin.get_items()), [
            "Blur", "Constant", "Dot", "GeoCurve", "Grade", "Group", "My Script", "Preferences",
            "Project3D", "Read", "Switch", "USDRead",
        ])

    def _network_menu(self, h):
        def node(label, input_kinds, output_kind):
            action = _plugin_action(label, label)
            action._properties["natronInputKind"] = input_kinds[0] if input_kinds else ""
            action._properties["natronInputKinds"] = ",".join(input_kinds)
            action._properties["natronOutputKind"] = output_kind
            return action

        self._set_nodes_menu(h, [
            _submenu("Filter", [node("Blur", ["image"], "image")]),
            _submenu("Other", [node("Dot", ["polymorphic"], "polymorphic")]),
            _submenu("Pyro", [
                node("PyroDisturb", ["network"], "network"),
                node("PyroMerge", ["network"], "network"),
                node("PyroFieldForce", ["network", "geometry"], "network"),
                node("PyroSolver", ["geometry", "network"], "geometry"),
            ]),
        ])

    def test_network_nodes_are_listed_unfiltered_and_for_a_network_kind(self):
        h = self._load_adapter()
        self._network_menu(h)
        pyro = ["PyroDisturb", "PyroFieldForce", "PyroMerge", "PyroSolver"]

        h.module.launch(_FakeApp())
        self.assertEqual(self._labels(h.module._plugin.get_items()), ["Blur", "Dot"] + pyro)

        h.module.launch(_FakeApp(), {"selectedKind": "network"})
        labels = self._labels(h.module._plugin.get_items())
        for label in pyro:
            self.assertIn(label, labels)
        self.assertNotIn("Blur", labels)

        h.module.launch(_FakeApp(), {"selectedKind": "image"})
        labels = self._labels(h.module._plugin.get_items())
        self.assertIn("Blur", labels)
        for label in pyro:
            self.assertNotIn(label, labels)

    def test_a_network_node_with_a_geometry_input_is_listed_for_selected_geometry(self):
        h = self._load_adapter()
        self._network_menu(h)

        h.module.launch(_FakeApp(), {"selectedKind": "geometry"})
        labels = self._labels(h.module._plugin.get_items())

        self.assertIn("PyroFieldForce", labels)
        self.assertIn("PyroSolver", labels)
        self.assertNotIn("PyroDisturb", labels)
        self.assertNotIn("PyroMerge", labels)

    def test_a_held_network_pipe_lists_network_nodes(self):
        h = self._load_adapter()
        self._network_menu(h)

        h.module.launch(_FakeApp(), {"outputKind": "network"})
        self.assertEqual(self._labels(h.module._plugin.get_items()), ["Dot", "PyroDisturb", "PyroFieldForce", "PyroMerge"])

        h.module.launch(_FakeApp(), {"inputKind": "network"})
        self.assertEqual(self._labels(h.module._plugin.get_items()), ["Dot", "PyroDisturb", "PyroFieldForce", "PyroMerge"])

    def test_an_input_taking_any_kind_does_not_list_network_nodes(self):
        h = self._load_adapter()
        self._network_menu(h)

        h.module.launch(_FakeApp(), {"inputKind": "polymorphic"})
        labels = self._labels(h.module._plugin.get_items())

        self.assertIn("Blur", labels)
        self.assertNotIn("PyroMerge", labels)
        self.assertNotIn("PyroSolver", labels)

    def test_selected_scene_node_lists_and_runs_menu_commands(self):
        h = self._load_adapter()
        self._selected_kind_menu(h)
        app = _FakeApp()

        h.module.launch(app, {"selectedKind": "scene"})
        items = h.module._plugin.get_items()
        prefs = [i for i in items if i["menupath"] == "Edit/Preferences"]
        self.assertEqual(len(prefs), 1)
        h.module._plugin.invoke(prefs[0])
        h.module._plugin.closed()
        self._run_scheduled(h)

        self.assertEqual(app.triggered[0], prefs[0]["menuobj"])
        self.assertEqual(prefs[0]["menuobj"].trigger_calls, 1)

    def _menu_with_script_action(self, h):
        self._selected_kind_menu(h)
        blur = _plugin_action("Blur", "Blur")
        blur._properties["natronInputKinds"] = "image"
        blur._properties["natronInputKind"] = "image"
        constant = _plugin_action("Constant", "Constant")
        constant._properties["natronInputKinds"] = ""
        merge = _plugin_action("DeepMerge", "DeepMerge")
        merge._properties["natronInputKinds"] = "deep"
        merge._properties["natronInputKind"] = "deep"
        self._set_nodes_menu(h, [
            _submenu("Merge", [merge, _FakeAction(text="Script Action")]),
            _submenu("Filter", [blur]),
            _submenu("Image", [constant]),
        ])

    def test_selected_node_keeps_actions_scripts_added_to_the_nodes_menu(self):
        h = self._load_adapter()
        self._menu_with_script_action(h)
        app = _FakeApp()

        h.module.launch(app, {"selectedKind": "image"})
        items = h.module._plugin.get_items()

        self.assertEqual(self._labels(items), ["Blur", "Constant", "Preferences", "Script Action"])
        action = [i for i in items if i["menupath"] == "Merge/Script Action"][0]
        h.module._plugin.invoke(action)
        h.module._plugin.closed()
        self._run_scheduled(h)

        self.assertEqual(app.triggered, [action["menuobj"]])
        self.assertEqual(action["menuobj"].trigger_calls, 1)

    def test_input_kind_context_drops_actions_scripts_added_to_the_nodes_menu(self):
        h = self._load_adapter()
        self._menu_with_script_action(h)

        h.module.launch(_FakeApp(), {"inputKind": "image", "needsPrimPathKnob": False})
        items = h.module._plugin.get_items()

        self.assertNotIn("Script Action", self._labels(items))

    def test_scene_context_lists_no_menu_commands(self):
        h = self._load_adapter()
        self._kind_menu(h)

        h.module.launch(_FakeApp(), {"inputKind": "scene", "needsPrimPathKnob": True})
        items = h.module._plugin.get_items()

        self.assertNotIn("Preferences", self._labels(items))

    def test_empty_selection_keeps_the_full_menu(self):
        h = self._load_adapter()
        self._selected_kind_menu(h)

        h.module.launch(_FakeApp(), {"selectedKind": "deep"})
        h.module.launch(_FakeApp())
        items = h.module._plugin.get_items()

        labels = self._labels(items)
        self.assertIn("Blur", labels)
        self.assertIn("Constant", labels)
        self.assertIn("USDCamera", labels)
        self.assertIn("Preferences", labels)

    # --- cached items ---------------------------------------------------------

    def _watchable_nodes_menu(self, h, actions):
        h.qtcore.QEvent.ActionAdded = "ActionAdded"
        h.qtcore.QEvent.ActionRemoved = "ActionRemoved"
        h.qtcore.QEvent.ActionChanged = "ActionChanged"
        h.qtcore.QEvent.EnabledChange = "EnabledChange"
        menu = _WatchableMenu(actions)
        h.natron_ns.nodesMenu = lambda: menu
        return menu

    def test_items_are_the_same_list_until_a_watched_menu_changes(self):
        h = self._load_adapter()
        filter_menu = _WatchableMenu([_plugin_action("Blur", "BlurOFX")])
        nodes = self._watchable_nodes_menu(
            h, [_FakeAction(text="Filter", menu=filter_menu)])
        plugin = h.module.NatronPlugin()

        first = plugin.get_items()
        self.assertIs(plugin.get_items(), first)
        self.assertEqual(len(filter_menu.filters), 1)
        self.assertEqual(len(nodes.filters), 1)

        filter_menu._actions.append(_plugin_action("Defocus", "DefocusOFX"))
        filter_menu.send("ActionAdded")

        second = plugin.get_items()
        self.assertIsNot(second, first)
        self.assertEqual([i["menupath"] for i in second], ["Filter/Blur", "Filter/Defocus"])
        self.assertIs(plugin.get_items(), second)

    def _wrapped_nodes_menu(self, h, actions):
        h.qtcore.QEvent.ActionAdded = "ActionAdded"
        h.qtcore.QEvent.ActionRemoved = "ActionRemoved"
        h.qtcore.QEvent.ActionChanged = "ActionChanged"
        h.qtcore.QEvent.EnabledChange = "EnabledChange"
        root = _CppMenu(actions)
        wrapper = _MenuWrapper(root)
        h.natron_ns.nodesMenu = lambda: wrapper
        return root

    def test_cached_submenus_outlive_the_wrappers_of_the_first_walk(self):
        h = self._load_adapter()
        filter_menu = _CppMenu([_cpp_plugin_action("Blur", "BlurOFX")])
        self._wrapped_nodes_menu(h, [_CppAction("Filter", menu=filter_menu)])
        plugin = h.module.NatronPlugin()

        first = plugin.get_items()
        h.module.invalidate_items()
        second = plugin.get_items()

        self.assertEqual([i["menupath"] for i in first], ["Filter/Blur"])
        self.assertEqual([i["menupath"] for i in second], ["Filter/Blur"])

    def test_a_submenu_deleted_between_opens_is_walked_again(self):
        h = self._load_adapter()
        old_filter = _CppMenu([_cpp_plugin_action("Blur", "BlurOFX")])
        filter_action = _CppAction("Filter", menu=old_filter)
        root = self._wrapped_nodes_menu(h, [filter_action])
        plugin = h.module.NatronPlugin()
        self.assertEqual([i["menupath"] for i in plugin.get_items()], ["Filter/Blur"])

        # The action outlives its submenu, so the nodes menu reports nothing.
        filter_action.menu = None
        old_filter.destroy()
        self.assertEqual([i["menupath"] for i in plugin.get_items()], ["Filter"])

        new_filter = _CppMenu([_cpp_plugin_action("Defocus", "DefocusOFX")])
        root.actions = [_CppAction("Filter", menu=new_filter)]
        root.send("ActionChanged")

        self.assertEqual([i["menupath"] for i in plugin.get_items()], ["Filter/Defocus"])

    def test_a_submenu_gone_without_a_destroyed_signal_is_walked_again(self):
        h = self._load_adapter()
        filter_action = _CppAction("Filter", menu=_CppMenu([_cpp_plugin_action("Blur", "BlurOFX")]))
        color_menu = _CppMenu([_cpp_plugin_action("Grade", "GradeOFX")])
        self._wrapped_nodes_menu(h, [filter_action, _CppAction("Color", menu=color_menu)])
        plugin = h.module.NatronPlugin()
        plugin.get_items()

        # Neither the nodes menu nor the submenu reports the loss; a change
        # elsewhere starts the next walk.
        filter_action.menu = None
        color_menu.actions.append(_cpp_plugin_action("Saturation", "SaturationOFX"))
        color_menu.send("ActionAdded")

        self.assertEqual([i["menupath"] for i in plugin.get_items()],
                         ["Filter", "Color/Grade", "Color/Saturation"])

    def test_command_menus_outlive_the_wrappers_of_the_first_walk(self):
        h = self._load_adapter()

        def traverse(menu, _path=None):
            return [{"menuobj": a, "menupath": "%s/%s" % (_path, a.text())} for a in menu.actions()]

        h.core._traverse_qt_menu = traverse
        h.qtcore.QEvent.ActionAdded = "ActionAdded"
        menubar = _MenuWrapper(_CppMenu([_CppAction("File", menu=_CppMenu([_CppAction("Save")]))]))
        window = _FakeWidget(classname="Natron::Gui", menubar=menubar)
        plugin = h.module.NatronPlugin()
        plugin.set_window(window)

        first = plugin.get_items()
        h.module.invalidate_items()
        second = plugin.get_items()

        self.assertEqual([i["menupath"] for i in first], ["File/Save"])
        self.assertEqual([i["menupath"] for i in second], ["File/Save"])

    def test_invalidate_items_picks_up_a_new_shortcut_property(self):
        h = self._load_adapter()
        blur = _plugin_action("Blur", "BlurOFX")
        self._watchable_nodes_menu(h, [blur])
        plugin = h.module.NatronPlugin()

        first = plugin.get_items()
        self.assertNotIn("shortcut", first[0])
        blur.setProperty("natronShortcut", "B")
        self.assertIs(plugin.get_items(), first)

        h.module.invalidate_items()

        self.assertEqual(plugin.get_items()[0]["shortcut"], "B")

    def test_filtered_items_follow_the_context(self):
        h = self._load_adapter()
        blur = _plugin_action("Blur", "BlurOFX")
        blur.setProperty("natronInputKind", "image")
        camera = _plugin_action("Camera", "USDCamera")
        camera.setProperty("natronInputKind", "scene")
        self._watchable_nodes_menu(h, [blur, camera])
        plugin = h.module.NatronPlugin()

        plugin.set_context({"inputKind": "scene"})
        scene = plugin.get_items()
        plugin.set_context({"inputKind": "image"})
        image = plugin.get_items()

        self.assertEqual([i["menupath"] for i in scene], ["Camera"])
        self.assertEqual([i["menupath"] for i in image], ["Blur"])
        self.assertIs(plugin.get_items(), image)

    def test_duplicate_menupaths_do_not_rename_the_cached_items(self):
        h = self._load_adapter()
        self._watchable_nodes_menu(h, [_plugin_action("Plus"), _FakeAction(text="Plus")])
        plugin = h.module.NatronPlugin()

        plugin.get_items()
        plugin.set_context({"selectedKind": "image"})
        items = plugin.get_items()

        self.assertEqual([i["menupath"] for i in items], ["Plus", "Plus (2)"])

    def test_preferences_are_read_again_after_invalidate_preferences(self):
        h = self._load_adapter()
        params = {"tabMenuScroll": _FakeBoolParam(False)}
        h.natron_ns.getSettings = lambda: _FakeSettings(params)

        h.module.launch(_FakeApp())
        params["tabMenuScroll"] = _FakeBoolParam(True)
        h.module.launch(_FakeApp())
        self.assertFalse(h.core.launch.call_args[1]["scroll_enabled"])

        h.module.invalidate_preferences()
        h.module.launch(_FakeApp())

        self.assertTrue(h.core.launch.call_args[1]["scroll_enabled"])

    # --- launch ---------------------------------------------------------------

    def test_launch_passes_preferences_to_core_launch(self):
        h = self._load_adapter()
        h.natron_ns.getSettings = lambda: _FakeSettings({
            "tabMenuSearchModes": _FakeChoiceParam("consecutive,anchored_fuzzy,non_anchored_fuzzy"),
            "tabMenuScroll": _FakeBoolParam(False),
        })
        app = _FakeApp()

        h.module.launch(app)

        h.core.launch.assert_called_once()
        args, kwargs = h.core.launch.call_args
        self.assertIs(args[0], h.module._plugin)
        self.assertEqual(kwargs["space_mode_order"],
                          ["consecutive", "anchored_fuzzy", "non_anchored_fuzzy"])
        self.assertFalse(kwargs["scroll_enabled"])
        self.assertIs(h.module._plugin._app, app)

    def test_launch_falls_back_to_defaults_when_params_missing(self):
        h = self._load_adapter()
        h.natron_ns.getSettings = lambda: _FakeSettings({})
        app = _FakeApp()

        h.module.launch(app)

        _args, kwargs = h.core.launch.call_args
        self.assertEqual(kwargs["space_mode_order"], _DEFAULT_SPACE_MODE_ORDER)
        self.assertTrue(kwargs["scroll_enabled"])

    def test_launch_with_empty_initial_text_opens_an_empty_field(self):
        h = self._load_adapter()
        h.natron_ns.getSettings = lambda: _FakeSettings({})

        h.module.launch(_FakeApp())
        self.assertIsNone(h.core.launch.call_args[1]["initial_text"])
        h.module.launch(_FakeApp(), {"inputKind": "image"}, initial_text="")

        self.assertEqual(h.core.launch.call_args[1]["initial_text"], "")

    def test_empty_initial_text_clears_the_last_search_in_the_real_core(self):
        h = self._load_adapter()
        h.natron_ns.getSettings = lambda: _FakeSettings({})
        helpers = _load_core_create_order_tests()
        core = helpers._load_core()
        widget, _events = helpers._widget(core)
        widget.things_model.set_scroll_enabled = lambda enabled: None
        widget.parent = lambda: object()
        widget.under_cursor = lambda: None
        widget.raise_ = lambda: None
        widget.show = widget._refresh_before_show
        core._tabtabtab_instance = widget
        h.core.launch = core.launch

        widget.create()
        h.module.launch(_FakeApp())
        self.assertEqual(widget.input.text(), " Blur [Filter]")
        h.module.launch(_FakeApp(), {"inputKind": "image"}, initial_text="")

        self.assertEqual(widget.input.text(), "")

    def test_launch_reparents_cached_popup_to_launching_window(self):
        h = self._load_adapter()
        first_window = _FakeWidget(classname="Natron::Gui", menubar=object())
        second_window = _FakeWidget(classname="Natron::Gui", menubar=object())
        popup = _FakePopup(parent=first_window)
        h.core._tabtabtab_instance = popup
        h.app_holder["instance"] = _make_qapp(active=second_window)

        h.module.launch(_FakeApp())

        self.assertEqual(popup.set_parent_calls, [(second_window, "DialogFlags")])
        self.assertIs(popup.parent(), second_window)

    def test_launch_keeps_popup_parent_when_window_unchanged(self):
        h = self._load_adapter()
        window = _FakeWidget(classname="Natron::Gui", menubar=object())
        popup = _FakePopup(parent=window)
        h.core._tabtabtab_instance = popup
        h.app_holder["instance"] = _make_qapp(active=window)

        h.module.launch(_FakeApp())

        self.assertEqual(popup.set_parent_calls, [])

    def test_command_items_come_from_launching_window_after_focus_moves(self):
        h = self._load_adapter()
        first_menubar = object()
        second_menubar = object()
        first_window = _FakeWidget(classname="Natron::Gui", menubar=first_menubar)
        second_window = _FakeWidget(classname="Natron::Gui", menubar=second_menubar)
        first_save = _FakeAction()
        second_save = _FakeAction()
        actions = {first_menubar: first_save, second_menubar: second_save}
        h.module.find_qt_menu_items = lambda menubar: [
            {"menuobj": actions[menubar], "menupath": "File/Save"}
        ]

        h.app_holder["instance"] = _make_qapp(active=second_window)
        h.module.launch(_FakeApp())
        # Once shown, the popup is the active window, and a stale popup
        # would lead the focus walk back to the first project.
        stale_popup = _FakeWidget(classname="TabTabTabWidget", parent=first_window)
        h.app_holder["instance"] = _make_qapp(active=stale_popup)

        items = h.module._plugin.get_items()

        self.assertEqual(len(items), 1)
        self.assertIs(items[0]["menuobj"], second_save)
        self.assertIs(h.module._launch_window(), second_window)

    def test_main_window_falls_back_to_focus_when_launch_window_destroyed(self):
        h = self._load_adapter()
        gone = _FakeWidget(classname="Natron::Gui")
        current = _FakeWidget(classname="Natron::Gui")
        h.app_holder["instance"] = _make_qapp(active=gone)
        h.module.launch(_FakeApp())

        h.shiboken6.isValid = lambda obj: obj is not gone
        h.app_holder["instance"] = _make_qapp(active=current)

        self.assertIs(h.module._plugin.main_window(), current)

    def test_get_color_follows_the_current_property(self):
        h = self._load_adapter()
        blur = _plugin_action("Blur", "BlurOFX", color="#111111")
        self._set_nodes_menu(h, [_submenu("Filter", [blur])])
        plugin = h.module.NatronPlugin()
        first = plugin.get_items()[0]["menuobj"]
        self.assertEqual(plugin.get_color(first)[0].value, "#111111")

        blur.setProperty("natronCategoryColor", "#222222")

        self.assertEqual(plugin.get_color(plugin.get_items()[0]["menuobj"])[0].value, "#222222")

    # --- row metrics ---------------------------------------------------------

    def test_sets_row_metrics_from_app_font_height(self):
        h = self._load_adapter()

        h.core.set_row_metrics.assert_called_once_with(
            row_height=_FAKE_FONT_HEIGHT + h.module._ROW_HEIGHT_PADDING,
            visible_rows=h.module._VISIBLE_ROWS,
        )

    # --- main window finder -----------------------------------------------------

    def test_find_natron_main_window_prefers_ancestor_of_active_window(self):
        h = self._load_adapter()
        main_gui = _FakeWidget(classname="Natron::Gui")
        mid = _FakeWidget(classname="", parent=main_gui)
        leaf = _FakeWidget(classname="SomeDialog", parent=mid)
        h.app_holder["instance"] = _make_qapp(active=leaf, top_level=[])

        self.assertIs(h.module._find_natron_main_window(), main_gui)

    def test_find_natron_main_window_falls_back_to_top_level_scan(self):
        h = self._load_adapter()
        other_panel = _make_main_window_instance(h.qtwidgets.QMainWindow, classname="SomePanel")
        not_a_main_window = _FakeWidget(classname="Natron::Gui")
        target = _make_main_window_instance(h.qtwidgets.QMainWindow, classname="Natron::Gui")
        h.app_holder["instance"] = _make_qapp(
            active=None, top_level=[other_panel, not_a_main_window, target]
        )

        self.assertIs(h.module._find_natron_main_window(), target)

    def test_find_natron_main_window_returns_none_when_nothing_matches(self):
        h = self._load_adapter()
        leaf = _FakeWidget(classname="SomeDialog")
        other_panel = _make_main_window_instance(h.qtwidgets.QMainWindow, classname="SomePanel")
        h.app_holder["instance"] = _make_qapp(active=leaf, top_level=[other_panel])

        self.assertIsNone(h.module._find_natron_main_window())


if __name__ == "__main__":
    unittest.main()
