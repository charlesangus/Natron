# Times one AI node on the CPU: builds a small graph, sets AI Device = CPU, renders once untimed
# (loads the model and warms the engine), then BENCH_REPS timed renders, and appends a JSON line to
# BENCH_OUT. Run inside NatronRenderer by ai-cpu-ab.sh:
#
#   BENCH_CASE=denoise BENCH_MODEL=denoise-nind BENCH_LABEL=after NatronRenderer tools/bench/ai/ai_cpu_bench.py
#
# Environment:
#   BENCH_CASE         denoise, upscale4, upscale2, raw or flow
#   BENCH_MODEL        the model id the node is set to
#   BENCH_LABEL        free text stored with the record (before or after)
#   BENCH_REPS         timed renders (default 3)
#   BENCH_OUT          JSON-lines file the record is appended to
#   BENCH_RENDER_DIR   absolute existing directory for the EXRs (default /tmp)
#   BENCH_RAW_FILE     the raw file of the raw case
#   BENCH_DENOISE_SIZE, BENCH_UPSCALE_SIZE, BENCH_FLOW_SIZE  input sizes as WxH
#   BENCH_AI_THREADS   the AI Threads setting (default 0, every core)

import glob
import json
import os
import statistics
import sys
import time

import NatronEngine

CASE = os.environ["BENCH_CASE"]
MODEL = os.environ["BENCH_MODEL"]
LABEL = os.environ.get("BENCH_LABEL", "")
REPS = int(os.environ.get("BENCH_REPS", "3"))
OUT = os.environ.get("BENCH_OUT", "")
RENDER_DIR = os.environ.get("BENCH_RENDER_DIR", "/tmp")
RAW = os.environ.get("BENCH_RAW_FILE", "")
THREADS = int(os.environ.get("BENCH_AI_THREADS", "0"))

SIZES = {
    "denoise": os.environ.get("BENCH_DENOISE_SIZE", "256x256"),
    "upscale4": os.environ.get("BENCH_UPSCALE_SIZE", "96x96"),
    "upscale2": os.environ.get("BENCH_UPSCALE_SIZE", "96x96"),
    "flow": os.environ.get("BENCH_FLOW_SIZE", "384x256"),
}
NODES = {
    "denoise": "NeuralDenoise",
    "upscale4": "NeuralUpscale",
    "upscale2": "NeuralUpscale",
    "raw": "RawNeuralDenoise",
    "flow": "VectorGenerator",
}
FLOW_FRAMES = 3
FLOW_PAN = 4
FLOW_RENDER_FRAME = 2


def log(msg):
    print("[ai-cpu] " + msg)
    sys.stdout.flush()


def param(node, name):
    p = node.getParam(name)
    if p is None:
        raise RuntimeError("%s has no parameter %r" % (node.getScriptName(), name))
    return p


def create(plugin_id):
    node = app.createNode(plugin_id)
    if node is None:
        raise RuntimeError("could not create " + plugin_id)
    return node


def connect(node, source, input_nb=0):
    if not node.connectInput(input_nb, source):
        raise RuntimeError("cannot connect %s to %s" % (source.getScriptName(), node.getScriptName()))


def pick(node, name, option_id):
    choice = param(node, name)
    ids = [str(o) for o in choice.getOptions()]
    if option_id not in ids:
        raise RuntimeError("%s's %s menu has no %s (%r)" % (node.getScriptName(), name, option_id, ids))
    choice.setValue(ids.index(option_id))
    if ids[choice.getValue()] != option_id:
        raise RuntimeError("%s's %s did not take %s" % (node.getScriptName(), name, option_id))


def configure_ai():
    settings = NatronEngine.natron.getSettings()
    param(settings, "aiEnabled").setValue(True)
    pick(settings, "aiDevice", "cpu")
    param(settings, "aiThreads").setValue(THREADS)
    providers = settings.getParam("aiDetectedProviders")
    return {
        "ai_device": "cpu",
        "ai_threads": THREADS,
        "ai_providers": str(providers.getValue()) if providers is not None else "",
    }


def parse_size(text):
    w, h = text.lower().split("x")
    return int(w), int(h)


def make_source(size, moving):
    # A cropped checkerboard: the models see a real image of the requested size, and the Grade after it
    # gives each render a different input hash so none is served from the cache.
    last = create("CheckerBoard")
    if moving:
        shift = create("Transform")
        connect(shift, last)
        translate = param(shift, "translate")
        for frame in range(1, FLOW_FRAMES + 1):
            translate.setValueAtTime(FLOW_PAN * frame, frame, 0)
            translate.setValueAtTime(0, frame, 1)
        last = shift
    crop = create("Crop")
    connect(crop, last)
    extent = param(crop, "extent")
    ids = [str(o) for o in extent.getOptions()]
    extent.setValue(ids.index("size"))
    param(crop, "reformat").setValue(False)
    param(crop, "size").set(size[0], size[1])
    param(crop, "bottomLeft").set(0, 0)
    grade = create("Grade")
    connect(grade, crop)
    return grade


def make_writer(source):
    writer = app.createWriter(os.path.join(RENDER_DIR, "ai_cpu_####.exr"))
    if writer is None:
        raise RuntimeError("could not create a Write")
    connect(writer, source)
    param(writer, "colorspace").set(param(writer, "ocioWorkingSpace").get())
    compression = writer.getParam("compression")
    if compression is not None:
        compression.set("none")
    return writer


def build():
    """Returns (writer, ai node, function that changes the input before render k)."""
    if CASE == "raw":
        if not os.path.isfile(RAW):
            raise RuntimeError("no raw file " + RAW)
        read = app.createReader(RAW)
        if read is None:
            raise RuntimeError("could not create a reader for " + RAW)
        prepare = create("RawPrepare")
        connect(prepare, read)
        temperature = create("RawTemperature")
        connect(temperature, prepare)
        param(temperature, "mode").set("Custom")
        node = create(NODES[CASE])
        connect(node, temperature)
        pick(node, "model", MODEL)
        writer = make_writer(node)

        def nudge(k):
            param(temperature, "red").set(1.0 + 0.001 * k)

        return writer, node, nudge, RAW

    size = parse_size(SIZES[CASE])
    grade = make_source(size, CASE == "flow")
    node = create(NODES[CASE])
    connect(node, grade)
    if CASE == "upscale4":
        pick(node, "scale", "4x")
    elif CASE == "upscale2":
        pick(node, "scale", "2x")
    elif CASE == "flow":
        pick(node, "method", "neural")
    pick(node, "model", MODEL)
    end = node
    if CASE == "flow":
        end = create("Shuffle")
        connect(end, node)
        in1 = param(end, "in1")
        in1.setLayer("forward")
        param(end, "out1").setLayer("rgba")
        mapping = param(end, "mapping")
        for c in range(2):
            mapping.connect("in1.#%d" % c, "out1.#%d" % c)
        mapping.connect("0", "out1.#2")
        mapping.connect("1", "out1.#3")
    writer = make_writer(end)

    def nudge(k):
        param(grade, "offset").set(0.001 * k, 0.001 * k, 0.001 * k, 0.0)

    return writer, node, nudge, "%dx%d" % size


def render(writer, node, frame):
    for path in glob.glob(os.path.join(RENDER_DIR, "ai_cpu_*.exr")):
        os.remove(path)
    t0 = time.perf_counter()
    app.render(writer, frame, frame)
    elapsed = time.perf_counter() - t0
    produced = glob.glob(os.path.join(RENDER_DIR, "ai_cpu_*.exr"))
    message = node.getPersistentMessage()
    for path in produced:
        os.remove(path)
    if message:
        raise RuntimeError("%s reports: %s" % (node.getScriptName(), message))
    if not produced:
        raise RuntimeError("the render wrote no file")
    return elapsed


def main():
    if not os.path.isabs(RENDER_DIR) or not os.path.isdir(RENDER_DIR):
        raise RuntimeError("BENCH_RENDER_DIR must be an absolute existing directory, got %r" % RENDER_DIR)
    record = {"label": LABEL, "case": CASE, "node": NODES[CASE], "model": MODEL, "ok": False}
    try:
        record.update(configure_ai())
        writer, node, nudge, input_desc = build()
        record["input"] = input_desc
        frame = FLOW_RENDER_FRAME if CASE == "flow" else 1
        record["warmup_s"] = round(render(writer, node, frame), 4)
        log("%s %s warm-up %.3fs" % (LABEL, CASE, record["warmup_s"]))
        times = []
        for k in range(1, REPS + 1):
            nudge(k)
            times.append(render(writer, node, frame))
            log("%s %s render %d %.3fs" % (LABEL, CASE, k, times[-1]))
        record["times_s"] = [round(t, 4) for t in times]
        record["median_s"] = round(statistics.median(times), 4)
        record["ok"] = True
    except Exception as e:
        record["error"] = "%s: %s" % (type(e).__name__, e)
        log("failed: " + record["error"])
    if OUT:
        with open(OUT, "a") as f:
            f.write(json.dumps(record) + "\n")


main()
