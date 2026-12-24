# Runs the bundled Gui/Resources/PyPlugs/initGui.py, which a build-tree Natron does not find (only
# a staged bundle has it under Plugins/PyPlugs). The script adds each preset once, so a bundle that
# also runs its own copy still gets one set.
import os as _material_builder_mtlx_presets_os

_material_builder_mtlx_presets_init_gui = _material_builder_mtlx_presets_os.path.join(
    _material_builder_mtlx_presets_os.environ.get("NATRON_GUI_TEST_ROOT", _material_builder_mtlx_presets_os.getcwd()),
    "Gui", "Resources", "PyPlugs", "initGui.py")
with open(_material_builder_mtlx_presets_init_gui) as _material_builder_mtlx_presets_file:
    exec(compile(_material_builder_mtlx_presets_file.read(), _material_builder_mtlx_presets_init_gui, "exec"))
