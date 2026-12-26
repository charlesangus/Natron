"""GUI test: a model picker's Download Model button is enabled exactly while the selected model is
not installed, and follows the selection.

Nothing is downloaded. A model is made present by writing the files the model registry looks for
into the models folder under a temporary XDG_DATA_HOME, then the picker is moved to read the state
again.

Usage, in the natron-dev container:
    Tests/gui/run-gui-test.sh Tests/gui/m880_download_button_state.py <Natron.AppImage or release binary>
"""
import json
import os
import sys

sys.path.insert(0, os.path.join(os.environ.get("NATRON_GUI_TEST_ROOT", os.getcwd()), "Tests", "gui"))

STARTUP_TIMEOUT_S = 60.0

PRESENT_MODEL = "upscale-realplksr-x2"
ABSENT_MODEL = "upscale-bsrgan-x2"

try:
    import guitest as gt

    DATA_HOME = os.path.join(gt.OUT, "m880-ai", "data")
    os.makedirs(DATA_HOME, exist_ok=True)
    # The model registry reads the data location when it is first built, after this script starts.
    os.environ["XDG_DATA_HOME"] = DATA_HOME
    os.environ.pop("NATRON_AI_MANIFEST", None)

    from PySide6.QtCore import QStandardPaths
    from PySide6.QtWidgets import QApplication

    import NatronEngine
    from guitest import check, report, require

    with open(os.path.join(gt.ROOT, "Engine", "Ai", "data", "ai_models.json")) as f:
        MANIFEST = {e["id"]: e for e in json.load(f)["models"]}

    app = NatronEngine.natron.getActiveInstance()

    def models_dir():
        return os.path.join(QStandardPaths.writableLocation(QStandardPaths.AppLocalDataLocation), "models")

    def make_present(model_id):
        for package in MANIFEST[model_id]["packages"].values():
            directory = os.path.join(models_dir(), package["package"])
            os.makedirs(directory, exist_ok=True)
            for name in ["config.json"] + package["files"]:
                with open(os.path.join(directory, name), "w") as f:
                    f.write("{}")
            with open(os.path.join(directory, ".installed"), "w") as f:
                f.write(package["sha256"] + "\n")

    def pick(choice, option_id):
        ids = [str(o) for o in choice.getOptions()]
        require(option_id in ids, "the Model menu has %s (%r)" % (option_id, ids))
        choice.setValue(ids.index(option_id))
        QApplication.processEvents()
        require(ids[choice.getValue()] == option_id, "the Model menu is on " + option_id)

    def steps():
        gt.section("download-button")
        ok = yield ("until", lambda: app is not None, STARTUP_TIMEOUT_S)
        require(ok, "an application instance is up")
        require(not os.path.exists(models_dir()) or not os.listdir(models_dir()),
                "the models folder starts empty (%s)" % models_dir())

        node = app.createNode("NeuralUpscale")
        require(node is not None, "create NeuralUpscale", gt.plugin_problem("NeuralUpscale"))
        model = node.getParam("model")
        button = node.getParam("downloadModel")
        require(model is not None and button is not None, "NeuralUpscale has model and downloadModel parameters")
        QApplication.processEvents()

        pick(model, ABSENT_MODEL)
        check(button.getIsEnabled(), "an absent model is selected: Download Model is enabled")

        make_present(PRESENT_MODEL)
        pick(model, PRESENT_MODEL)
        check(not button.getIsEnabled(), "the present model is selected: Download Model is disabled")

        pick(model, ABSENT_MODEL)
        check(button.getIsEnabled(), "switching to an absent model enables Download Model")

        pick(model, PRESENT_MODEL)
        check(not button.getIsEnabled(), "switching back to the present model disables Download Model")

        report("NOTE models folder " + models_dir())

    gt.run(steps())
except Exception:
    import traceback
    with open(os.path.join(os.environ.get("NATRON_GUI_TEST_OUT", "."), "results.txt"), "a") as f:
        f.write("FAIL script error: " + traceback.format_exc() + "\n")
    os._exit(1)
