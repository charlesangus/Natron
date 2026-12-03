# NatronRenderer -b script: renders one USD file with one Hydra renderer to an EXR and a PNG.
#
#   SPIKE_USD       the stage to render
#   SPIKE_RENDERER  a Hydra renderer plugin id, e.g. HdCyclesPlugin, HdMoonrayRendererPlugin, HdStormRendererPlugin
#   SPIKE_OUT       output path without extension; <SPIKE_OUT>.exr and <SPIKE_OUT>.png are written
#   SPIKE_SIZE      WxH (default 640x360)
#   SPIKE_KNOBS     comma-separated name=value USDRenderSettings parameters, set where the node has them
#                   (default cyclesSamples=64,moonrayPixelSamples=4)
#
# Prints SPIKE lines describing what was set and written; exits 0 only if both images were written.
import os
import sys
import time
import traceback

from PySide6 import QtCore

CAMERA = "/World/Cam"


def log(text):
    sys.stdout.write("SPIKE " + text + "\n")
    sys.stdout.flush()


def make(plugin_id):
    node = app.createNode(plugin_id)
    if node is None:
        raise RuntimeError("cannot create " + plugin_id)
    return node


def coerce(text):
    for kind in (int, float):
        try:
            return kind(text)
        except ValueError:
            pass
    return {"true": True, "false": False}.get(text.lower(), text)


def set_knobs(settings, spec):
    for item in [s for s in spec.split(",") if s.strip()]:
        name, _, value = item.partition("=")
        param = settings.getParam(name.strip())
        if param is None:
            log("knob %s absent" % name.strip())
            continue
        try:
            param.set(coerce(value.strip()))
            log("knob %s=%s" % (name.strip(), value.strip()))
        except Exception as e:
            log("knob %s failed: %s" % (name.strip(), e))


def writer_for(path, source):
    writer = app.createWriter(path)
    if writer is None:
        raise RuntimeError("cannot create a writer for " + path)
    writer.connectInput(0, source)
    return writer


def main():
    usd = os.environ["SPIKE_USD"]
    renderer = os.environ["SPIKE_RENDERER"]
    out = os.environ["SPIKE_OUT"]
    width, height = (int(v) for v in os.environ.get("SPIKE_SIZE", "640x360").split("x"))
    log("usd=%s renderer=%s out=%s size=%dx%d" % (usd, renderer, out, width, height))

    read = make("USDRead")
    read.getParam("filename").setValue(usd)
    settings = make("USDRenderSettings")
    settings.connectInput(0, read)
    render = make("USDRender")
    render.connectInput(0, settings)

    camera = settings.getParam("camera")
    deadline = time.time() + 60.0
    # The camera menu fills from a queued refresh, which only runs while Qt events are processed.
    while time.time() < deadline and CAMERA not in [str(o) for o in camera.getOptions()]:
        QtCore.QCoreApplication.processEvents()
        time.sleep(0.05)
    if CAMERA not in [str(o) for o in camera.getOptions()]:
        log("camera %s never appeared; options %r" % (CAMERA, [str(o) for o in camera.getOptions()]))
        return 1
    camera.set(CAMERA)
    settings.getParam("defaultRenderer").set(renderer)
    settings.getParam("NatronParamFormatSize").set(width, height)
    set_knobs(settings, os.environ.get("SPIKE_KNOBS", "cyclesSamples=64,moonrayPixelSamples=4"))

    code = 0
    for ext in ("exr", "png"):
        path = out + "." + ext
        writer = writer_for(path, render)
        started = time.time()
        try:
            app.render(writer, 1, 1)
        except Exception:
            log("render %s raised:\n%s" % (path, traceback.format_exc()))
        written = os.path.exists(path)
        log("wrote %s=%s in %.1fs" % (path, written, time.time() - started))
        if not written:
            code = 1
        message = render.getPersistentMessage() if hasattr(render, "getPersistentMessage") else ""
        if message:
            log("USDRender message: %s" % message)
    return code


# A script that returns makes NatronRenderer render every Write over the project's range afterwards;
# leaving through os._exit skips that.
try:
    status = main()
except Exception:
    traceback.print_exc()
    status = 1
sys.stdout.flush()
sys.stderr.flush()
os._exit(status)
