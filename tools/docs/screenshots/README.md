# Docs screenshots

`capture.sh` captures every public screenshot from an AppImage, so they can be re-taken for each
release:

```sh
tools/docs/screenshots/capture.sh <Natron.AppImage> <outdir> [scene ...]
```

With no scene names it runs every `scenes/*.py` whose name does not start with `_`, and writes
`<outdir>/<scene>.png`. It exits nonzero if any scene fails or if any PNG is missing, a single
colour, or over 300 KB. Per-scene `natron.log` and `results.txt` go to `$DOCS_SHOTS_LOG_DIR`
(default `build/docs-shots-logs/`); `DOCS_SHOTS_TIMEOUT` sets the per-scene limit in seconds
(default 300). Each scene fails itself at three quarters of that limit, naming any modal dialog or
popup that is up in `results.txt`; a main thread that stopped running events leaves its Python
stacks in `watchdog.txt`. A scene script error goes to `results.txt` as a `FAIL scene error` line
with its traceback. Scenes cannot use `PySide6.QtTest`: the AppImage does not bundle it.

## Requirements

Linux x86-64 with `Xvfb`, `timeout` and `python3`. It runs on a plain host and in the natron-dev/CI
image (where `/etc/ld.so.preload` forces glvnd, so Xvfb and Natron get the mesa libraries
explicitly). No Docker, FUSE or GPU is needed: GL is mesa's software renderer.

## How it works

- The AppImage is extracted once into a temp directory and its `AppRun` is started with
  `LD_LIBRARY_PATH` unset, so it uses only its bundled plugins and libraries.
- One Xvfb (`-screen 0 1920x1080x24 +extension GLX`, display picked with `-displayfd`) serves all
  scenes, with `LIBGL_ALWAYS_SOFTWARE=1 __GLX_VENDOR_LIBRARY_NAME=mesa`. Plain `xvfb-run` does
  not enable GLX and Natron aborts.
- Each scene gets a fresh `HOME` whose `~/.config/INRIA/Natron.conf` holds only
  `checkForUpdates=false`, so the first-launch update question cannot block the script and no
  layout or setting carries over between scenes.
- Natron runs the scene as its startup script (`AppRun scenes/<scene>.py`), as the GUI tests do;
  scenes reuse `Tests/gui/guitest.py` to step on the Qt event loop.

## Scenes

| Scene | Shows |
|---|---|
| `first-comp-1` | A ColorWheel, standing in for a Read, in the Viewer, its panel open. |
| `first-comp-2` | A Grade added after it, its Gain warmed, its panel open. |
| `first-comp-edit-mode` | The first-comp-2 graph with the Viewer zoomed out and Edit Mode on the Grade's Gain in T, mid-stroke from a press beside the wheel, the disc and hint block at the press point. |
| `first-comp-3` | A Merge putting the graded wheel over a CheckerBoard, its panel open. |
| `first-comp-4` | A Write after the Merge, its panel open. |
| `ui-tour-flow-style` | A CheckerBoard, Grade and Blur chain in the Classic style beside a USD chain in the Flow style, the USD scene in the 3D view. |
| `ui-tour-kiss` | A Blur dragged under a Constant with Ctrl held, the kiss's pipe previewed and not yet made. |
| `ui-tour-tab-menu` | The Tab menu open over an enlarged Node Graph with a Grade selected and "blur" typed into its field. |
| `ui-tour-anchors` | A CheckerBoard into a Dot labelled Plate as an anchor, and a Link to it feeding a Grade and the Viewer. |
| `ui-tour-edit-mode` | Edit Mode on a Grade's Gain in C over a grey Ramp, mid-stroke over the Viewer, the trackball disc and hint block at the press point. |
| `ui-tour-3d-view` | A GeoPrimitive cube through a GeoTransform in the Viewer's 3D view, the GeoTransform's tool options in the top bar. |
| `ui-tour-gpu` | A chain split by a TimeBlur into two GPU regions in an enlarged Node Graph, with device badges and the CheckerBoard faded after the Blur below it is edited. |
| `ui-tour-knob-edit` | A Blur panel in Knob Edit Mode with a Float and a Color user parameter added, the Color's properties shown, cropped to the panel. |
| `ui-tour-scene-hierarchy` | A USDCube and a USDSphere each under a USDXformPrim into a USDMerge, the two shapes apart in the 3D view. |
| `ui-tour-scene-graph` | The same stage with the Scene Graph panel docked beside the 3D view, the Ball row selected and its path in the breadcrumb bar. |
| `ui-tour-prim-picker` | A USDEditTransform's Pick Prims window open over the 3D view, the Box checked. |
| `ui-tour-live-texture` | A graded ColorWheel through a USDEmissiveMaterial onto a USDCard in the 3D view, the Grade panel open. |
| `ui-tour-diff` | A project compared with its saved copy: an added Glow, changed nodes with badges, a ghost of the deleted Sharpen and the Blur's change popover. |
| `ui-tour-port-nodes` | A USDMaterialBuilder's graph tab with an image texture wired into a principled BSDF's base_color, and a math node. |
| `ui-tour-kernel-graph` | A Geo Kernel Graph's network (Input0, Noise, Multiply by a promoted Parameter, Output) in its graph tab, displacing a grid in the 3D view. |
| `ui-tour-geometry` | A GeoPrimitive sphere through a GeoMountain in the 3D view, the Geometry Spreadsheet docked beside it listing the points. |
| `ui-tour-particles` | A particle fountain from a ParticleSolver block, solved to frame 24 and drawn in the 3D view. |
| `ui-tour-pyro` | The Fire toolset's network solved on the CPU to frame 16, its plume drawn in the 3D view. |
| `landing-graph` | A 20-node keying comp (ChromaKeyer, despill, sky, background blur, title, Glow, Write) in an enlarged Node Graph, the keyer panel open. |
| `landing-viewer` | Glowing highlights over a colour wheel, zoomed in to fill an enlarged Viewer under the ACES 2.0 SDR view. |
| `landing-3d` | A USD floor, sphere, cube and cylinder with preview surfaces and key, fill and dome lights, drawn by Storm in the Viewer's 3D view. |
| `landing-deep` | Three DeepConstant layers deep-merged, a DeepSample probe in the Viewer and its sample table in the panel. |
| `landing-gpu` | GPU-capable native nodes with the GPU region overlay on in the Node Graph. |

`landing-gpu` and `ui-tour-gpu` only show regions when GPU compute starts. On a host without a hardware Vulkan
device, run capture.sh with `NATRON_GPU=force NATRON_GPU_DEVICE=llvmpipe` to use lavapipe;
otherwise the scenes fail. Set `DOCS_SHOTS_ALLOW_NO_GPU=1` to keep the shot without regions
instead, with `results.txt` noting why.

The first-comp steps share `scenes/_firstcomp.py` and the ui-tour scenes `scenes/_uitour.py`; every scene uses `scenes/_docshot.py`.

## Writing a scene

A scene builds its graph from synthetic sources only (Constant, CheckerBoard, ColorWheel, Text and
in-app nodes), never from files, then calls `_docshot.run(app, build, region)`:

- `build(app)` is a generator: it creates nodes with `_docshot.create`, may `yield` guitest steps,
  and should `yield from _docshot.wait_for_viewer()` when the Viewer is in the picture.
- `region` returns the global rectangle to keep (for example `_docshot.panel_region`), or is
  omitted for the whole window.

The main window is sized to the 1920x1080 screen and activated before `build` runs, and every
node panel is closed; create the one node whose panel should show with `panel=True`. The picture
is taken from a root-window grab, because a widget grab of the GL viewer can come out blank under
llvmpipe, once two grabs a second apart agree.

The PNG is saved in full colour if that fits in 300 KB, else reduced in-process to a 256-colour
palette of the most-covered colours (Qt only, no `pngquant` or Pillow needed). A scene fails if
the grab is one flat colour or the PNG is still over 300 KB.

Mind the PySide wrapper lifetimes: never call `parentItem()`, keep a parent's wrapper alive
while using its children (see `menu_of` in `Tests/gui/guitest.py`), and keep the main window
active.
