# GUI benchmark

Times node graph interaction and edit operations on generated large graphs inside the Natron
GUI, and records main-thread stalls while they run. A second driver times roto and paint
interaction: pen-to-pixel latency of brush strokes and the cost of shape edits (see
[Roto driver](#roto-driver)).

| File | Role |
|---|---|
| `gen_graph.py` | Builds a seeded graph (`chain`, `wide`, `comp`, `mixed`) of N processing nodes with groups, backdrops, labels and about 20% expression-driven knobs. `test_gen_graph.py` checks it under `NatronRenderer -t`. |
| `gui_bench.py` | The node graph driver. Runs inside the GUI and writes one JSON line per op. |
| `roto_bench.py` | The roto driver (`run.sh --driver roto`). Same record format, roto and paint ops. |
| `run.sh` | Launches a driver under Xvfb in the container, or from an AppImage on your own display. |
| `compare.py` | Compares two runs, or fits how each op scales with N. |
| `merge.py` | Merges repeated runs into a median-of-runs baseline and prints each op's run-to-run spread. |
| `baselines/` | Committed reference runs. |

## Presets and when to run them

`run.sh --preset gate` (the default) is the milestone gate: `comp` at 300 and 3000 nodes, adaptive
reps (`--reps auto`), graphs from the cache, per-rep timeouts of 2–30 s, and no restarts after a
wedge (`--restarts 0`). It takes a few minutes on a healthy build, and stays in minutes on one whose
ops wedge. `--preset full` covers `chain`, `wide`, `comp` and `mixed` at 300, 1000 and 3000 with the
same settings but restarts Natron after every wedge (`--restarts unlimited`), in about 15 minutes on
a healthy build. `--sizes`, `--topologies`, `--reps` and `--restarts` override a preset's choice.
`--preset create` is not a matrix of the standing ops: it runs only the node-creation ops (see
[Node-creation latency](#node-creation-latency)).

The bench rule: run the gate at every milestone gate of a GUI- or Engine-touching milestone,
against the committed gate baseline (`--baseline` sets the timeouts from it, and `compare.py`
judges the result). Run the full preset periodically, or when a `--scaling` slope from the gate's
two sizes looks suspect.

Generated graphs are kept in `build/bench/gui/graph-cache` (`--graph-cache DIR`), keyed by
topology, n, seed, `gen_graph.py`'s hash and the build (the AppImage's sha256, else Natron's version
and the binary's size and mtime), so a repeat run on the same build opens them instead of generating
them. A project saved by one build need not load the same in another, and the sidecar's load times
belong to the build that measured them, so each new build generates its graphs once: about 2 minutes
at 3000 nodes on the GPU host and about 6 on the N100. Comparing two builds therefore generates once
per build. Entries for builds no longer in use are safe to delete. `--fresh-graphs` uses an empty cache in the run's own directory, so every graph is generated
again; use it when generation's own scaling is what is being measured.

`--rerun OPS` re-runs only those ops, with `--reps 5` unless `--reps` is given, to confirm a
suspected regression; `compare.py` prints the exact line when it wants one. With a fixed rep count an
op that goes over budget still runs every rep, so a re-run gathers 5 samples of it; with `--reps auto`
it stops at the first rep that goes over. A cycle step that goes over still ends its rep's cycle,
since the steps after it depend on it, but the next rep starts the cycle again.

## Node-creation latency

`run.sh --preset create` runs four ops on `mixed` at 0, 300 and 3000 nodes (the empty graph is
the generator's single `Source`) and nothing else:

```
tools/bench/gui/run.sh --xvfb --preset create [--stages] [--appimage PATH]
```

The ops run only when named, by the preset or by `--ops`; the `gate` and `full` presets do not
include them.

| Op | What it does |
|---|---|
| `create_by_shortcut` | With a node selected, sends Blur's plugin shortcut (`B`) to the graph. |
| `tab_menu_open` | Sends Tab to the graph with a node selected and waits for the menu to be painted with items in its list. |
| `tab_menu_create` | With the menu open and `blur` typed (setup, untimed), sends Enter on the Blur row. |
| `create_then_key` | Sends `B` as `create_by_shortcut` does, then Tab as soon as the new node has painted, and waits for the menu's paint. The sample runs from the `B` to the menu's paint, so the work creation defers past the node's first paint (the properties panel's build), which the next key waits on, is counted. |

Each rep brings the project's tab forward, activates the window, focuses the graph and puts the
pointer over its viewport, because the graph only takes the create-node key when it has focus or
the pointer (`NodeGraph::isNodeCreationShortcutTarget`). The sample runs from just before the key
event is posted to the first `QEvent::Paint` that shows the result, caught by an event filter: on
the graph viewport for the creating ops, once the new node is selected or exists, and on the tab
menu's popup, its input, list and list viewport for `tab_menu_open` and the Tab of
`create_then_key`, while its list holds rows. The filter sits on the whole application only for a
Tab that comes before the popup is built. The sample then runs on to the next idle: it ends at the
end of the event-loop pass that delivered the last paint to those widgets before 150 ms went by
without one, so a repaint a creation queues behind its first paint (the whole-widget one about
60 ms later) counts in `create_by_shortcut` as it does in `tab_menu_create`. Settling stops 1 s
after the first paint. The `B` of `create_then_key` does not settle: its Tab follows the node's
first paint, as a person's next key does, and the Tab's sample settles instead. A pass can include
other queued events, so the figure is an upper bound on the last paint's own end. A paint taken
inside the key call does not count, and no first paint within 2 s fails the run.

A creating rep checks that exactly one new Blur appeared, then undoes it through the Edit menu and
checks the root is as it was. The undo history keeps an undone entry until the next push and
destroys its node then, which would put the node's teardown (its properties panel among it) inside
the next rep's sample. So the rep then pushes a label edit on the selected node as an undo step of
its own ("Bench Drain"), which drops the undone creation, and undoes that edit through the Edit
menu, checking that the label is back. The undone label edit is what the next creation drops, at
the cost of one knob-value command. Before each key, and after each creating rep's undo, the bench
drains what is left queued: posted events, deferred deletes and due timers, until the loop has
been idle for 20 ms and nothing in the application has painted for 150 ms, 2 s at most.
`create_then_key` does not drain between its two keys.

The records are in the usual format, with 20 reps each and `median_ms`, `p95_ms`, `min_ms` and
`max_ms` taken from the latencies (the key-to-paint time, not the rep's wall time), plus
`headline: "latency"`, `budget_ms` (50, 33, 50 and 50), `latency_ms` (every sample) and
`latency_reps`. `create_then_key` adds `node_paint_ms`, the median and max of its `B`-to-node-paint
part. `--reps` does not apply. The session's first-ever Tab is a sample of its own:
`tab_menu_open` runs one extra rep when it is the process's first Tab, keeps it out of the 20 and
records it as `first_open_ms`; `tab_menu_create` records it the same way when it is the one that
opened the menu first, and `create_then_key`, when its Tab is the first, runs one extra rep and records that rep's whole
span as `first_open_ms`. The run opens a Natron process per size, so each size has its own first
open.

### The stage split

`--stages` (or `NATRON_NODE_CREATION_STAGE_LOG=FILE` for a run by hand) makes Natron append one
line per stage span to FILE, and adds three fields to each record: `latency_stages_ms`, the median
and max over reps of each stage's time between the key and the paint, `deferred_stages_ms`, the
same for stages that started in that span and ended after the paint (for `create_then_key`, the
span runs to the menu's paint, so `panelBuild` lands in `latency_stages_ms`), and `first_open_stages_ms`
(`tab_menu_open`, first open only). A stage a rep never ran counts as 0 in that rep. Stages nest, so
their times overlap and do not add up to the latency.

```
{"stage": "createNodeGui", "start_ms": ..., "end_ms": ...}
```

The stamps are milliseconds on `steady_clock`, the clock of the stall log and of Python's
`time.monotonic()`. Without the variable each stage site costs one relaxed atomic load.

| Stage | Span |
|---|---|
| `engineCreateNode` | `Node::load`, in `AppInstance::createNodeInternal`; includes `pythonCallbacks`. |
| `createNodeGui` | `GuiAppInstance::createNodeGui`, which holds the stages up to `positioning`. |
| `panelBuild` | `NodeGui::ensurePanelCreated`, the properties panel. A node made from the nodes menu, a plug-in shortcut or the tab menu builds it after the graph's first paint, so it lands in `deferred_stages_ms`. |
| `nameAndEdges` | Laying out the new node's name and edges, which creation collects and runs once before `positioning`. |
| `preview` | `computePreviewImage` for the new node. |
| `autosave` | `triggerAutoSave` for the new node. |
| `positioning` | Placing the node: auto-connect and `moveNodesForIdealPosition`. |
| `pythonCallbacks` | The `onNodeCreated` callbacks and the node's Python variable declaration. |
| `tabMenuLaunch` | `tabtabtab_natron.launch`, the whole Python side of Tab. |
| `tabMenuShow` | The popup's `show()`. |
| `tabMenuGetItems` | `get_items()`, wherever it is called from (inside `tabMenuRefresh`). |
| `tabMenuRefresh` | The popup's refresh of its items, inside `tabMenuShow`. |

The `tabMenu*` stages are timed by wrapping the Python functions from the bench itself, so they
need no Natron support and only exist while the op's setup has run. `launch`'s time does not
include the C++ side of `TabMenuBridge::launch`: building the context and calling it.

## Panel build

```
tools/bench/gui/run.sh --xvfb --preset create --ops open_panel --sizes 0 --stages [--appimage PATH]
tools/bench/gui/run.sh --host --appimage PATH --preset create --ops open_panel --sizes 0 --stages
```

`open_panel` runs only when named. For each plug-in of `GUI_BENCH_PANEL_PLUGINS` (default Blur,
Merge, Grade, Roto, Transform, USDCamera and USDRenderSettings, the last holding the Cycles
delegate's settings), `GUI_BENCH_PANEL_REPS` times (default 10), a rep creates the node through
Python, which builds no panel (untimed, checked), closes every panel and selects the node. It then
invokes `showSelectedNodeSettingsPanel` on the graph and waits for a paint inside the shown
`NodeSettingsPanel`, settling as the creation ops do. The rep destroys the node afterwards, so every
open builds a new panel. A plug-in that is not registered is listed in `missing_plugins`.

The record's `panels` holds per plug-in `build_ms` (the open call itself, median and max),
`paint_ms` (from the open to the settled paint, the figure `budget_ms`, 16, applies to), and with
`--stages` `stages_ms` (each stage in that span) and `knob_types` (per knob type: rows in the
panel, the median total over reps and the median per row). `knob_types_ms` pools every row of
every panel per knob type with its per-row median and 90th percentile. The run's log prints the
same, each panel's stages and knob types sorted by cost. The record's own `median_ms` mixes the
plug-ins and is not the figure to read.

| Stage | Span |
|---|---|
| `panelBuildKnobs` | Every knob row and the pages' enabledness and current page, in `initializeKnobs`. |
| `panelKnob:<type>` | One knob row of that type (`KnobDouble`, `KnobChoice`, ...), without a group's children. |
| `panelKnobInit` | Creating the row's `KnobGui`, inside `panelKnob:<type>`. |
| `panelKnobLabel` | The row's label. |
| `panelKnobWidgets` | The row's widgets, `KnobGui::createGUI`. |
| `panelKnobLayout` | Putting the row in its page's layout. |
| `panelKnobSecret` | Hiding a secret row. |
| `panelKnobsInitialized` | `onKnobsInitialized`: the panels and interfaces set up after the rows. |
| `panelInitRoto` | The Roto panel, inside `panelKnobsInitialized`. |
| `panelInitTracker` | The Tracker panel. |
| `panelInitExtra` | The multi-instance interface. |
| `panelInitPyPlug` | Disabling the interface of a node inside an unedited PyPlug. |
| `knobToolTip` | Building one row's tooltip text, wherever it is asked for. |
| `panelDock` | Adding the complete panel to the properties bin and showing it. |
| `panelDockInsert` | Putting the panel in the properties bin's layout, inside `panelDock`. |
| `panelDockPolish` | Resolving the style of every widget of the panel before it is shown, inside `panelDock`. |
| `panelDockShow` | Showing the panel and its rows, inside `panelDock`. |
| `panelLayout` | One layout pass of the panel. |
| `panelFirstPaint` | The panel's first paint, from its paint event until the event loop is back: every widget of that frame plus the flush. |
| `panelBuildTail` | What the panel build runs after the rows and the dock: the viewer interface, curve and dope sheet editors. |

## Panel floor

```
Natron tools/bench/gui/panel_floor.py
```

`panel_floor.py` runs without the harness, on a real display or under Xvfb. For each plug-in of
`PANEL_FLOOR_PLUGINS` (default Blur, Grade, Merge, Transform) it opens the real panel
`PANEL_FLOOR_REPS` times (default 10), then copies the panel's widget tree into plain Qt widgets
(each Natron widget as the first standard class it derives from, with its texts, sizes, size
policies, layouts, dynamic properties and object name) and builds, shows and paints the copy in the
panel's place, first under the app stylesheet and then with none. It prints the medians, 90th
percentiles and maxima of each, with the widget counts, and writes them to `PANEL_FLOOR_OUT`
(default `~/natron-panel-floor.txt`). Natron quits afterwards unless `PANEL_FLOOR_EXIT=0`. The copy
is made from Python, so its times bound from above what Qt alone needs.

## The two modes

**`--xvfb`: regressions only.** This runs `build/release/App/Natron`, or `--appimage PATH`, in the
natron-dev container under Xvfb with software GL (llvmpipe). Paint costs there are nothing like a
real GPU's, and the container shares the machine with whatever else is running. So the numbers
mean something only next to another `--xvfb` run from the same machine. Use it to catch a change
that makes an op slower or makes it stall, not to judge whether the GUI feels fast.

```
tools/bench/gui/run.sh --xvfb --preset gate --baseline tools/bench/gui/baselines/xvfb.jsonl
```

It starts detached and prints the result path. When it finishes, the exit code is written to
`<result>.done`. Wait on that file; don't poll for the process. Only one `--xvfb` run happens at
a time: a second one waits on `build/bench/gui/.xvfb.lock`. Add `--wait` to run in the
foreground. The AppImage path must be visible inside the container (for example under `build/`).

**`--host`: budgets.** This runs a packaged AppImage (`tools/ci/local/package.sh`) directly on
`$DISPLAY`, with no container, so it measures a real machine with its own GPU and window manager.
These are the numbers to hold against interaction budgets. It needs no Docker and no PySide6 on
the host.

```
tools/bench/gui/run.sh --host --appimage Natron-x86_64.AppImage --preset gate
```

Natron takes over the screen while it runs. Leave the mouse and keyboard alone. The terminal
prints the result path first, then each result line as it lands; a run that writes no results
ends with the tail of `natron.log`. On a session whose screen X clients cannot read back
(XWayland), the run notes it and carries on; the bench itself reads no pixels.

Both modes run Natron under a throwaway HOME seeded with `checkForUpdates=false`, so your settings
are neither read nor changed. The HOME also carries current `appearanceVersion` and
`NATRON_SHORTCUTS_DEFAULT_VERSION`, which matter only to AppImages built before commit 9a757f381:
those ask on every restart whether to take a new default appearance or new shortcuts, and the
seeds stop them asking. Later builds never ask. Each run writes:

- `build/bench/gui/<UTC>-<host>-<mode>.jsonl`, the results;
- `build/bench/gui/<UTC>-<host>-<mode>/<topology>-<n>/`, holding `natron.log`, `results.txt` and
  `stalls.jsonl`.

The node graph driver runs each topology and size in its own Natron process, so no size runs on a
project another size reset. An op slower than its timeout is recorded as `over_budget` and the run
goes on; one that hangs Natron is recorded as a wedged `over_budget` and Natron restarts or the run
moves to the next size (see below). Results already written stay in the one `.jsonl`, and the exit
code is the last non-zero one.

Ops run in an order that keeps the most signal when one wedges: the read-only interactions first
(`fit_all`, `zoom_step`, `pan`, `hover`, `click_select`, `select_all`, `rubber_band`,
`drag_move_1`, `drag_move_50`), then the cheap edits (`create_one`, `connect`, `edit_label`,
`set_expression`, `knob_change_fanout`, `frame_step`, `idle`), then the heavy edits cheapest first
(`duplicate_100`, `paste_100`, the `delete_1000`/`undo`/`redo` cycle, `paste_1000`).

Opening the cached graph is timed as the `load` op, but it is the setup every other op needs, so its
wedge guard is the largest of 60 s, 3 times the slowest load the cache's sidecar records and the
generation time it records, not an op's guard. A load past the op timeout is still
recorded as `over_budget`; the record carries `guard_s`.

The other options are `--ops` (a subset of ops), `--out` and `--self-check`. Under `--xvfb`,
`--baseline`, `--graph-cache` and `--out` must be inside the checkout, the only directory the
container mounts; `run.sh` refuses any other path.
`--self-check` adds an op that blocks the main thread for 300 ms. It fails unless exactly one
stall is attributed to it, which checks the stall monitor and the attribution end to end.
`GUI_BENCH_OP_TIMEOUT_S` (default 30) caps every per-rep timeout and is the timeout of an op with
neither a budget nor a baseline. `GUI_BENCH_TIMEOUT` (default 6 h) caps the whole run.
`GUI_BENCH_GRAPH_CACHE`, `GUI_BENCH_BASELINE` and `GUI_BENCH_REPS` set the cache, the baseline and
the reps when the matching option is not given; both modes pass them to the driver.

## What a record holds

The first line is a `host` record: CPU, cores, Qt platform, git SHA, build type and the AppImage.
The git SHA is the harness checkout, not the build: an AppImage carries no commit, so the record
names it by file name, size, mtime and sha256 (`appimage_*`), and `compare.py` prints those.
Each graph then gets a `graph` record (its counts and content hash) followed by one `op` record
per op. An `op` record holds:

- `median_ms`, `p95_ms`, `min_ms`, `max_ms` of the per-rep wall time;
- `per_event_max_ms`, the longest single event;
- `step_wall_median_ms`/`step_wall_max_ms`, `step_cpu_median_ms`/`step_cpu_max_ms` and
  `loop_pass_median_ms`/`loop_pass_max_ms`, over every event of every rep (see below);
- `step_wall_p50`/`step_wall_p90`/`step_wall_p95`, the per-event percentiles, and `samples_ms`, the
  per-event times themselves (0.1 ms, at most 200, thinned evenly; `samples_total` when thinned);
- `stalls`: the count, max and total of the stalls whose midpoint falls inside a timed rep;
- `status`: `ok`, `over_budget`, `not_run` or `error` (`timeout` in older results), with
  `timeout_s`, the rep's timeout (see below), and for `over_budget` `censored_ms` and `over_reps`.
- `dialogs`, when a modal dialog came up during the op: each one's title, text, the answer the
  bench gave and the op step it came up in.

An op runs its events one at a time on the Qt event loop, so timers and deferred paints land
between events, as they would for a user. Interaction events force a synchronous viewport
repaint. Setup and restore steps are not timed.

The per-rep wall time folds three things together, so each event is also timed in parts:

- `step_wall_*`: wall time of the event's own step, including its forced repaint;
- `step_cpu_*`: main-thread CPU time of the same step (`time.thread_time()`); a gap to
  `step_wall_*` is waiting, not work;
- `loop_pass_*`: wall time from the step returning to the next step starting, which is the Qt
  event-loop pass (`singleShot(0)`) that runs deferred paints and timers. Only gaps between two
  consecutive plain events count; deliberate sleeps and waits are excluded.

The split fields are absent from older results. `compare.py` prints them under an op only when
both sides have them.

`--no-forced-repaint` (`GUI_BENCH_FORCED_REPAINT=0`) swaps the forced `viewport().repaint()` after
each interaction event for `QApplication.processEvents()` inside the step. Paints then happen as
Qt schedules them (coalesced), which is closer to what a user sees; the host record carries
`forced_repaint`. Do not compare a run made with it against one made without.

## Profiling one op

`profile_ops.sh` does all of this for a list of ops, in the container or with `--host` on an
AppImage (sampling with `eu-stack`, or `sample_stacks_gdb.sh` when only gdb is installed), and
prints why the sampler could not attach (missing tool, `kernel.yama.ptrace_scope`) before the first
op. It prints `== profile <op> start|end` around each op. Run it with `--help` for its options. Each
rep is still cut at its per-rep timeout, so a long op is sampled only up to that point. The steps
below are the manual path.

`perf` is not available in the container, so profile with wall-clock stack samples. Use an Xvfb
run of a release build on the `comp` topology at N=3000, one rep, one op:

```
tools/bench/gui/run.sh --xvfb --sizes 3000 --reps 1 --ops pan --out build/bench/profile
```

That prints the result path and detaches. While the op runs, find the Natron PID and sample it
from inside the container as root (ptrace needs `-u root --privileged`):

```
docker exec -u root --privileged natron-dev tools/bench/sample_stacks.sh PID 200 0.25 build/bench/profile/pan.stacks
```

`sample_stacks.sh PID COUNT INTERVAL OUT` runs `eu-stack` on every thread COUNT times, INTERVAL
seconds apart, and stops when the process exits. Sample only the op: size COUNT x INTERVAL to the
op's duration from an earlier run's `median_ms`, and start sampling once the log says the op has
begun (the graph is generated and loaded first). Summarise the top frames with
`tools/bench/analyze_stacks.py`. Read `step_cpu_*` against `step_wall_*` first: a step that is
mostly wall time is waiting, not computing.

`GUI_BENCH_HOLD_FILE=PATH` makes each op report `BEGIN op topology n` after its setup and wait (up to
`GUI_BENCH_HOLD_S`, default 120 s) until PATH exists, so a sampler can attach before a short op
starts. On a host with `kernel.yama.ptrace_scope` 1, only an ancestor may attach to Natron;
`GUI_BENCH_PTRACER_ANY=1` makes the bench allow any process of the same user to attach. The samplers
exit non-zero with the attach error and the remedy when their first sample gets no stacks.

A stall is any stretch where the main thread doesn't service a 10 ms heartbeat timer for over
50 ms (`NATRON_STALL_THRESHOLD_MS`). The stall monitor runs only when `NATRON_STALL_LOG` names a
file (`stderr` writes to stderr), and `run.sh` sets it. `NATRON_STALL_STACKS=main` also samples
the main thread's native stack every `NATRON_STALL_STACKS_INTERVAL_MS` (default 20) during a stall,
and `all` adds every thread's stack at a stall's first sample. The samples go to stderr as
`StallMonitor:` lines, each distinct stack printed once under a number. `NATRON_STALL_STACKS=line`
prints nothing to stderr and puts the main thread's stack on the stall's own line instead (see
"Attributing a stall").

Each rep has its own timeout: 5 times the larger of the op's budget (16 ms per event for
interaction ops, 100 ms for edits, `OP_BUDGET_MS`) and its baseline median, clamped to 2–30 s. It is
checked before each event and once the last event returns. A rep past it is abandoned, and the op is
recorded as `over_budget` with `censored_ms`, how far the rep got (the smallest such value when
several reps went over), and `over_reps`, how many did: the value is censored, a lower bound rather
than a time.
Under Xvfb, events cost 100–150 ms each, so without a baseline most interaction ops go over budget;
the gate baseline is what makes Xvfb timeouts meaningful.

A single step that doesn't return within its timeout plus 10 s (untimed setup and cleanup get at
least 60 s) wedges Natron: the bench writes an `over_budget` record with `wedged` and exits 3. With
no stalls logged over that time, the step is waiting in a nested event loop, not computing.

With restarts left (`--restarts N`, the full preset's default is unlimited), `run.sh` then restarts
Natron for that topology and size (logs under `<topology>-<n>-restart<k>/`) with
`GUI_BENCH_RESUME=1`, which skips the ops already in the result file and opens the graph from the
cache. With none left (the gate's default), the wedge also records every op not yet run at that size
as `not_run` with the reason `Natron wedged on <op>`, and the run goes on to the next size: a
restart reopens the graph, which on a slow build costs more than the ops it saves. An op that
wedged is recorded as a not-run `over_budget` (with `wedged_at_n`) at every larger size of the
topology instead of being run again, except the cached `load`, which every size needs; set
`GUI_BENCH_SKIP_WEDGED=0` to run them anyway. `run.sh` still exits 3 when anything wedged.

`delete_1000`, `undo` and `redo` run as one cycle per rep, each step timed and recorded under its own
name. When one is not ok, the ones after it are recorded as `not_run` with a `reason` naming it.

The bench answers any modal dialog within 100 ms (every 1 ms around a delete): Yes, OK or Continue
when the dialog offers one, otherwise it rejects it. Each answer is printed as a `NOTE dialog`
line and kept in the op's `dialogs` field, so a dialog cannot hold up a run unseen.

Ops whose count is larger than the graph are capped at N/2: at N=300, `paste_1000` and
`delete_1000` move 150 nodes. The record's `count` field gives the real figure.

## Roto driver

```
tools/bench/gui/run.sh --xvfb --driver roto --reps 5
tools/bench/gui/run.sh --host --driver roto --appimage Natron-x86_64.AppImage
```

The stroke ops build the 300-node upstream comp once per size and reuse it for every format, brush and
`pen_up`. Each op's record is written when the op finishes. The result also carries `stage` records
(`main_window`, `comp_build`, `roto_create`, `first_render`, `calibrate`, each `op` and the `reset` after the stroke ops, a start record
before the stage and an end record with `ms` after it), so a run shows where its time goes; a stage with a
start and no end is where it hung. `first_render` waits for the viewed comp's first finished frame, at most
`ROTO_BENCH_SETTLE_MAX_MS` (default 30000; its end record says whether it `settled`), and the same bound
applies to each wait for a stroke's renders to land (the op record's `settle_ms` is their total and
`op_wall_ms` the op's whole time). The driver stops starting work shortly before `GUI_BENCH_TIMEOUT` (10%,
at most 20 s): each op not run gets a record with status `capped`, and a `capped` record names the stage
that was running. `GUI_BENCH_OP_TIMEOUT_S` bounds each rep's events, as in `gui_bench.py` (status `timeout`);
the waits around them have their own bounds. A format and upstream size whose setup fails gets an `error`
record for each of its ops not yet run, and the next one still runs.

The project reset after the stroke ops discards the strokes' unsaved changes, so it never stops on the
"Save changes?" prompt. Any other modal dialog that stays open `ROTO_BENCH_MODAL_GRACE_S` (default 10 s),
or is open when the cap is reached, is rejected from a Qt timer, which still runs inside the dialog's
event loop, and leaves a `dialog` record with its title, text and the stage it opened in.

The default roto run does everything (strokes over a 300-node graph, 200-key shapes, then the overlay
ops) and takes hours on the N100 host. For the overlay draw bench use the overlay preset:

```
tools/bench/gui/run.sh --xvfb --preset overlay --appimage PATH
```

It implies `--driver roto`, runs only `overlay_draw` (1, 30 and 100 shapes, then the 50-track
Tracker) and `overlay_draw_all` (30 shapes, all selected) in one Natron with the shapes grown in place from one count to the next, 3 reps per case
(43 overlay passes a rep, so about 130 per case for the p95), 300 s per op and a 30 minute cap on the
whole run. Expect 10 to 15 minutes on the N100 host: the shape cases took about 7 minutes there
(building the 100 shapes about 80 s, a rep at 100 shapes about 55 s), and the Tracker case is not yet
measured; `overlay_draw_all` adds a 30-shape case, about a minute more. The cap is there so a run that never starts ends in 30 minutes, not 6 hours. `--reps` and
`GUI_BENCH_TIMEOUT` still override it. Without `--reps`, `--driver roto` runs 5 reps per op.

Larger counts are not in the preset, since building the shapes slows down with every shape added:
going from 100 to 300 shapes took about 23 minutes on the N100 host. Ask for them explicitly, with room
for the build and for reps several times slower than at 100 shapes, for example
`--overlay-shapes 1,30,100,300` with `GUI_BENCH_TIMEOUT=5400 GUI_BENCH_OP_TIMEOUT_S=900`.

#### Overlays through warps (`--preset overlay-warp`)

```
tools/bench/gui/run.sh --host --preset overlay-warp --appimage PATH
tools/bench/gui/run.sh --host --preset overlay-warp --overlay-warp none,all --overlay-warp-shapes 30,500 --appimage PATH
```

Implies `--driver roto` and runs only `overlay_warp`: one Roto node with every shape and point
selected, viewed through each chain of `--overlay-warp` (`ROTO_BENCH_OVERLAY_WARP`, default
`none,lens,spline,stmap,all`) at each count of `--overlay-warp-shapes`
(`ROTO_BENCH_OVERLAY_WARP_SHAPES`, default `30,100,500`), 3 reps per case, a 2 hour cap on the run and
600 s per op. The shapes are grown in place from one count to the next and the chain is rebuilt for each
case. The chains sit between the Roto and the viewed node with their panels closed, so only the Roto
draws an overlay:

| Chain | Nodes |
| --- | --- |
| `none` | Roto only: the matrix-only baseline |
| `lens` | Roto, LensDistortion (k1 0.3) |
| `spline` | Roto, SplineWarp (one source and one destination curve, a corner pushed in) |
| `stmap` | Roto, STMap whose UV input is a LensDistortion in STMap output mode over a Constant |
| `all` | Roto, LensDistortion, SplineWarp, STMap (UV from its own lens map) |

`overlay_draw` is not run through warps: its drag grabs the point where the unwarped shape is, which a
warp has moved. `overlay_warp` hovers and redraws instead. It is opt-in: it runs only when named in
`--ops`/`GUI_BENCH_OPS` or by the preset (`--ops overlay` does not select it). `--overlay-warp` given
with `--preset overlay` adds it to that preset's ops; the preset's own cases are unchanged.

Each rep sweeps the mouse across the viewer (`ROTO_BENCH_DRAG_EVENTS + 1` forced repaints), then times
`ROTO_BENCH_OVERLAY_REDRAWS` (default 20) repaints with nothing changed. Before the first rep it
repaints until a pass reports every mapping landed (up to `ROTO_BENCH_OVERLAY_LAND_TIMEOUT_S`, default 60),
so the cached redraws never include mapping in flight. After the last rep it changes one knob of the
chain (k1 of the LensDistortion, the SplineWarp's amount, k1 of the STMap's UV lens), repaints until the
mapping lands again and puts it back. `none` has no remap step. The reps only note when their sweeps
and redraws began and ended; the probe log, which grows to megabytes, is read once after the last rep,
after a heartbeat, so the GUI thread's time reading it is neither in a rep's window nor a stall
attributed to one.

The record has `warp` and `shapes`, and `median_ms`/`p95_ms` are the GUI-thread mapping time per frame
over the hover and unchanged passes (`headline` is `values`). Fields, each with `_passes`, `_p50_ms`,
`_p95_ms` and `_max_ms`:

| Field prefix | Measures |
| --- | --- |
| `overlay_warp_map_hover` | GUI-thread time in the overlay mappers per frame while hovering |
| `overlay_warp_map_cached` | the same over unchanged redraws after the mapping landed |
| `overlay_warp_cached_frame` | wall time of an unchanged `repaint()` (the whole frame, image and overlays) |
| `overlay_warp_cached_overlay` | the overlay pass alone over the same redraws, as `overlay_draw` reports it |
| `overlay_warp_cached_renderer` | the part of each of those passes spent drawing draw lists (the probe's `renderer_ms`) |
| `overlay_warp_cached_setup` | the part of `renderer` before the draw calls: state saves, projection read, upload, buffer binds (the probe's `setup_ms`) |
| `overlay_warp_cached_walk` | the roto interact's own draw: signatures, `getOverlayPolygons`, `getCurvesByRenderOrder`, list rebuilds, without the renderer draws (the probe's `walk_ms`) |
| `overlay_warp_cached_bbox` | `computeSelectedCpsBBOX()` in the roto interact's overlay draw (the probe's `bbox_ms`) |
| `overlay_warp_cached_tools` | the rest of the roto interact's overlay draw, the tools overlay and paint-tool preview, without `bbox` and the renderer draws (the probe's `tools_ms`) |
| `overlay_warp_cached_host` | the host overlay draw, without the renderer draws (the probe's `host_ms`) |
| `overlay_warp_cached_walk_select`, `_walk_sig`, `_walk_dispatch`, `_walk_key`, `_walk_extras` | parts of `walk`: the selection read, the signature loops, the draw-list dispatch in `drawOverlayDrawList` outside the renderer and the mapper, the selected-points box key, and the extras list (the probe's `walk_select_ms` and the like); the rest of `walk` is list rebuilds and loops |
| `overlay_warp_cached_walk_order`, `_walk_state`, `_walk_restart`, `_walk_batch_end` | more parts of `walk`: the `getCurvesByRenderOrder()` read, the host's overlay draw state, the run caches' restart and trim, and the draw-list batch's end without the renderer draws (the probe's `walk_order_ms` and the like) |
| `overlay_warp_cached_ctx_wait`, `_ctx_wait_count` | the main thread's waits on a roto context's mutex inside the viewer paint, per pass, and how many there were over the section (the probe's `ctx_wait_ms` and `ctx_wait_count`); absent for logs from before the probe had them |
| `overlay_warp_cached_gpu_lists`, `_gpu_other` | GPU time between timestamp queries: around the roto curve lists, and the rest of the pass; the fields are absent where the context lacks GL 3.3 queries (the probe's `gpu_lists_ms`, `gpu_other_ms`) |
| `overlay_warp_cached_samples_p50`, `_samples_max` | fragments the roto curve lists passed (`GL_SAMPLES_PASSED`) |
| `overlay_warp_cached_vertices_p50`, `_vertices_max`, `_draw_calls_p50`, `_draw_calls_max` | vertices and `glDrawArrays` calls the renderers submitted per pass, shadow and colour passes both |
| `overlay_warp_cached_finish` | the `glFinish` that ends the pass, the wait for the GPU (the probe's `finish_ms`) |
| `overlay_warp_cached_other` | the rest of each pass: `duration_ms` minus `renderer`, `walk`, `bbox`, `tools`, `host` and `finish` (the other interacts, mapping, raw GL, the viewer's own loop over nodes) |
| `overlay_warp_remap_map` | per-frame mapping time on the GUI thread while a knob change is remapped |

Also `overlay_warp_land_ms` (first mapping, from the select-all until a pass reports it landed),
`overlay_warp_remap_land_ms` (knob change until landed), `overlay_warp_remap_landed`,
`overlay_warp_remap_saw_incomplete` (false means the knob change never reached the mapper, so the remap
figures are not a remap) and `overlay_warp_cached_incomplete` (unchanged passes that still lacked a
mapping; should be 0). Over the same passes, `overlay_warp_cached_lists_p50` and `_lists_max` count the
draw lists drawn per pass, and `overlay_warp_cached_uploads` and `_uploads_max` the vertex uploads in total
and per pass (0 once the lists are built). `none` runs the matrix path, which has no mapper (unless the viewer reports otherwise), so its mapping time is 0 and its
cached frame and overlay times are the baseline to compare the chains with. Compare `none` with the
`overlay_draw_all` figures of the same shape count to check the matrix path against the `overlay` preset.

Building 500 shapes is slow (see above); raise `GUI_BENCH_TIMEOUT` and `GUI_BENCH_OP_TIMEOUT_S` for
more shapes or more chains per run.

The result is `<UTC>-<host>-<mode>-roto.jsonl`; its directory also holds `latency.jsonl`, the
latency probe's log, and `overlay-draw.jsonl`, the overlay draw probe's. `run.sh` sets
`NATRON_ROTO_LATENCY_LOG` and `NATRON_OVERLAY_DRAW_LOG` for this driver only, and passes
every `ROTO_BENCH_*` variable into the container. `--sizes`, `--topologies` and `--self-check`
don't apply.

| Op | Topology, n | What it does |
|---|---|---|
| `stroke_<B>px` | `roto-2k`/`roto-4k`, upstream nodes | A paced brush stroke on a RotoPaint node of brush size B (5, 50, 300 image pixels), with no input or with a 300-node `comp` graph upstream. |
| `pen_up` | as above | A short 50 px stroke; times the release, which waits for the stroke's final render on the main thread. |
| `drag_point`, `drag_tangent`, `drag_feather`, `transform_box` | `roto-shapes`, shapes | Drags the top point, its right tangent, its feather bar or the top-left handle of the transform box of one shape on a Roto node holding 1, 30 or 100 shapes of 24 points keyed on 200 frames. Each drag is undone through the Edit menu and checked. |
| `hover` | `roto-shapes`, shapes | The cursor crosses the viewer over every shape with no button down. |
| `overlay_draw_all` | `roto-overlay-all`, shapes | `overlay_draw` on the same shapes with every shape and every point selected (Ctrl+A twice), so the hover lights feather bars on any shape and the 40 px drag moves them all. Each drag is undone and checked. |
| `overlay_draw` | `roto-overlay`, shapes; `tracker-tracks`, tracks | A hover pass across the viewer, then a 40 px drag of the selected shape's top point, on a Roto node holding 1, 30, 100 or 500 feathered shapes of 24 points on one key; then a hover pass and a 25 px drag of the middle track's centre on a Tracker holding 50 tracks over a CheckerBoard. Shape drags are undone and checked; the track centre is set back and checked. |

`median_ms` and `p95_ms` hold the op's headline cost, which is what `compare.py` diffs; the
record's `headline` field names it:

- `latency` (stroke ops): pen-to-pixel time, from the input event to the end of the viewer paint
  that first showed the point, over every stroke point of every rep;
- `values` (`pen_up`): the release;
- `values` (`overlay_draw`, `overlay_draw_all`): the viewer's overlay pass alone, from the overlay draw probe, over
  every hover and drag event of every rep;
- `rep` (shape ops, and stroke ops without the probe): the per-rep wall time. Each event forces a
  synchronous viewer repaint, so overlay cost lands in the event that caused it.

Every record also carries `rep_median_ms`, `latency_p50_ms`/`latency_p95_ms`, `latency_points`,
`latency_stages_ms` (the median time between successive probe stages), and
`overlay_p50_ms`/`overlay_p95_ms` (timed synchronous viewer repaints: during the drag for shape
ops, over the finished stroke for stroke ops). Shape drags add no stroke points, so their latency
fields are empty. `setup` records give the time to build the upstream graph and the shapes.
`overlay_draw` and `overlay_draw_all` records also carry `overlay_draw_hover_p50_ms`/`_p95_ms` and
`overlay_draw_drag_p50_ms`/`_p95_ms`, with the pass counts behind them.

Strokes are paced at `ROTO_BENCH_PEN_INTERVAL_MS` (default 8 ms, a 125 Hz tablet). After each
stroke the driver waits until the latency log stops growing, then deletes the stroke. Other
knobs: `ROTO_BENCH_BRUSHES`, `ROTO_BENCH_FORMATS`, `ROTO_BENCH_UPSTREAM`, `ROTO_BENCH_SHAPES`,
`ROTO_BENCH_POINTS`, `ROTO_BENCH_KEYS`, `ROTO_BENCH_STROKE_EVENTS`, `ROTO_BENCH_DRAG_EVENTS`,
`ROTO_BENCH_OVERLAY_SHAPES` (default 1,30,100; `--overlay-shapes` sets it), `ROTO_BENCH_OVERLAY_ALL_SHAPES`
(default 30; `--overlay-all-shapes` sets it), `ROTO_BENCH_OVERLAY_KEYS` (default 1) and
`ROTO_BENCH_OVERLAY_TRACKS` (default 50). `--ops overlay_draw` runs only the one-shape-selected overlay
passes, `--ops overlay_draw_all` only the select-all ones, `--ops overlay` both.
`--ops stroke` selects every stroke op.

### The latency probe

When `NATRON_ROTO_LATENCY_LOG` names a file, Natron appends one line per stroke point once a
viewer paint has shown it:

```
{"seq": 12, "event_ms": ..., "append_ms": ..., "request_ms": ..., "render_start_ms": ...,
 "render_end_ms": ..., "upload_ms": ..., "paint_ms": ...}
```

The stamps are milliseconds on `steady_clock`, the clock of the stall log and of Python's
`time.monotonic()`: the mouse or tablet event, the point joining the stroke, the viewer render
being requested, starting and finishing, the frame's texture upload, and the end of the viewer's
`paintGL`. A render covers every point added before it was requested. A stage a point never went
through is `null`. Without the variable the probe costs one branch per stage.

### The overlay draw probe

When `NATRON_OVERLAY_DRAW_LOG` names a file, every viewer paint appends one line for its overlay
pass, the interacts of every node drawn over the image:

```
{"start_ms": ..., "end_ms": ..., "duration_ms": ..., "paint_ms": ..., "image_ms": ..., "overlays": [...]}
```

A pass that drew overlays through a warp chain (the mapped copy of the draw list) also carries
`map_ms`, the time the pass spent in the overlay mappers on the GUI thread (mapping itself runs on pool
threads), and `map_incomplete`, 1 when a mapped copy still lacked a mapping at the end of the pass:

```
{"start_ms": ..., "end_ms": ..., "duration_ms": ..., "map_ms": ..., "map_incomplete": 0}
```

Passes that mapped no overlay (the matrix path) have neither field. The stamps are on `steady_clock` too. The GL queue is finished on both sides of the pass, so the
duration includes the GPU work the overlays queued, not just the time to issue it; that wait is
only paid while the variable is set.

Every pass also carries the paint split, the draw-list split and one entry per overlay node the viewer considered:

- `paint_ms`: the viewer's `paintGL` from its start to the end of the pass; `image_ms`: its start to the
  start of the pass (the image textures, the wipe and ROI drawing, and the GL queue draining), so
  `paint_ms - image_ms` is the overlay pass itself.
- `lists`: the draw lists the viewer drew in the pass (plain and mapped copies alike); `renderer_ms`: the
  wall time spent issuing them, vertex uploads included, but not the mapping; `setup_ms`: the part of
  `renderer_ms` before the draw calls (state saves, projection read, upload, buffer binds); `uploads`: the
  vertex uploads among them. `walk_ms`: the roto interact's draw outside the renderers (signatures,
  polygons, render-order walk, list rebuilds); `bbox_ms`: the selected-points box in the roto interact's overlay draw;
  `tools_ms`: the rest of that draw without the renderers; `host_ms`: the host overlay draw without the
  renderers; `finish_ms`: the `glFinish` that ends the pass, which is
  where the GPU's queued work is waited for. `duration_ms` minus `renderer_ms`, `walk_ms`, `bbox_ms`,
  `tools_ms`, `host_ms` and `finish_ms` is what is left.
- `vertices` and `draw_calls`: what the renderers submitted to GL in the pass. `walk_select_ms`,
  `walk_sig_ms`, `walk_dispatch_ms`, `walk_key_ms`, `walk_extras_ms`, `walk_order_ms`, `walk_state_ms`,
  `walk_restart_ms` and `walk_batch_end_ms`: parts of `walk_ms` (the selection read, the signature
  loops, the draw-list dispatch outside the renderer and the mapper, the selected-points box key,
  the extras list, the render-order read, the host's overlay draw state, the run caches' restart
  and trim, the draw-list batch's end). `ctx_wait_count`, `ctx_wait_ms` and `ctx_wait_max_ms`: the
  main thread's waits on a roto context's mutex inside a viewer paint since the previous pass
  record; a lock that did not have to wait is not counted. `gpu_lists_ms`, `gpu_other_ms` and `samples`: GPU time
  between `GL_TIMESTAMP` queries around the roto curve lists and over the rest of the pass, and the
  fragments those lists passed (`GL_SAMPLES_PASSED`), read after the closing `glFinish`; absent when
  the context has no GL 3.3 query entry points.
- A pen motion writes its own line, with `pen: 1`, `start_ms`, `end_ms`, `pen_ms` (all of
  `ViewerTab::notifyOverlaysPenMotion`), `roto_hover_ms` (the part in Roto nodes' pen motion
  handlers), `box_lookups` (how many shape overlay lookups its hit tests made: one per shape per
  hover when nothing repeats a lookup), and `ctx_wait_count`, `ctx_wait_ms` and `ctx_wait_max_ms`
  (the main thread's waits on a roto context's mutex during the motion, outside any viewer paint,
  which the pass records count instead). It has no `duration_ms`. An op record whose window holds pen
  motions gets `pen` and `pen_roto_hover` spreads, `pen_box_lookups_p50`, `_p95` and `_max`, a
  `pen_ctx_wait` spread with `pen_ctx_wait_count` and `pen_ctx_wait_max` (absent for logs from
  before the pen records had them), and `stall_pen`: each stall with the `pen_ms`, `roto_hover_ms`
  and `ctx_wait_ms` of the pen motions it overlaps.
- `NATRON_OVERLAY_PROBE_GL=noshadow|nosmooth|nodash`, read when the probe starts: the renderer then
  skips the shadow pass, draws without line and point smoothing, or draws dashed lines solid, to time
  what each costs the GPU. Without the probe the variable does nothing.
- `overlays[]`, in draw order, each with `node` (script name), `relation` (`downstream`, `upstream`,
  `sibling` or `unrelated`, as the overlay path resolved), `visible` (0 when the overlay cannot be placed
  at this frame, and then it is not drawn), `path` (`matrix` when every leg composes to a matrix, `chain`
  when a leg is non-linear, `failed` when the overlay is not visible), `legs` (legs in the chain, 0 for
  `matrix`), `legs_gone` (legs whose node no longer exists), `mapper` (`draw_list` or `texture` for the
  mapper that drew it, `none` when none ran for it, as for a chain-less overlay or one skipped by an
  early return), `pending` (1 when a mapper reported a leg still pending) and `complete` (0 when the
  mapped copy or grid lacks a mapping). A `chain` overlay with `mapper` `none` was never drawn through a
  mapper.

The bench also records, per op, `viewer_stale_start`, `viewer_stale_end` (the viewer's stale flag: a render
is queued or running for what it shows, a failed render counting as shown) and
`viewer_stale_transitions_start`, `viewer_stale_transitions_end`, from the `natronViewerStale` and
`natronViewerStaleTransitions` properties of the visible viewer. Landing of the first mapping and of a
remap is decided from every probe record written since the wait began, not only those of the bench's own
`repaint()` calls; the land time is the start of the first such pass reporting `map_incomplete` 0.
`overlay_warp_remap_probe_passes` counts the records scanned, up to and including the landing pass, and
`overlay_warp_remap_unmapped_passes` those with no `map_ms`. Over the jobs those passes logged,
`overlay_warp_remap_first_job_ms` and `overlay_warp_remap_jobs_end_ms` are when the first started and the
last ended, `overlay_warp_remap_drawn_ms` is when the landing pass ended, and
`overlay_warp_remap_after_jobs_ms` is the drawn time less the jobs' end: a pass logs the jobs that ended
while it drew, so the land time can precede the last job's end.
The same passes carry `queue_wait` records, how long thread pool jobs waited between `start()` and a thread picking them up, which the probe
turns on with itself; `overlay_warp_remap_<class>_queue_wait_count`, `_max_ms` and `_mean_ms` summarise them for the
classes `overlay` (Mapper prepare and remap jobs, not the queue drainers that dispatch them), `render_task` (viewer render tasks), `parallel_for` and `handoff`,
e.g. `overlay_warp_remap_overlay_queue_wait_max_ms`.

### Attributing a stall

A stall in a roto op's timed window can be Natron's, the machine's or the bench's own: the driver
runs in Natron's Python on the main thread, and a cloud VM can stop every process at once. Only the
stalls whose midpoint falls in one of an op's timed reps are the op's; the stall log covers the
whole process, so startup, shape building and the work between reps are in it too, and no op
reports those. Each op record splits its `stalls` count into `stalls_product`, `stalls_vm`,
`stalls_bench` and `stalls_unattributed`, and `stall_summary` prints them as the op's `PASS` or
`FAIL` line in the driver's output ends:

```
overlay_draw_all mixed n=30: ok, stalls: 2 (product 0, vm 1, bench 1, unattributed 0)
```

`stall_classes` lists every stall in the window with its `start_ms`, `stall_ms` and `class`. The
classes only split the count: the 50 ms threshold is the same and every stall stays in `stalls`.

A stall takes the first class that fits (`tools/bench/gui/stall_classify.py`):

1. `bench`: the driver's busy intervals and Python's garbage collections cover at least half of it.
   The driver marks its own work on the main thread (log reads, shape building, selection and
   shape checks, its per-event bookkeeping, and its own Python inside each event step, told apart
   from the calls it makes into Qt and Natron by a profile hook), and a `gc.callbacks` hook stamps
   each collection, both on the stall log's clock; intervals under 1 ms are not kept, and a call
   into Qt or Natron under 0.1 ms does not split the driver's interval around it.
2. `vm`: the canary's gaps cover at least half of it, or the steal time of the canary's per-second
   samples that overlap it adds up to at least half its length. A short canary blip beside a long
   stall does not explain it.
3. `unattributed`: no canary record overlaps it, so the canary was not running then and the machine
   stopping cannot be ruled out. `--xvfb` runs have no canary, so every stall they do not put down
   to the bench is `unattributed`.
4. `product`: anything else. The entry carries the stall log's `stacks` when it has them, the pen
   motions it overlaps (`pen_ms`, `roto_hover_ms`, `ctx_wait_ms`, as in `stall_pen`) and the last overlay pass of
   `overlay-draw.jsonl` that overlaps it (`overlay_pass`), as an `unattributed` one does.

The driver writes `stall-context.jsonl` beside `stalls.jsonl`: a `logs` line naming the stall,
canary and draw logs, then per op its timed windows and the busy intervals and collections that
overlap them. `stall_classify.py --run DIR` re-classifies a finished run from it offline, printing
each op's summary as above and, under it, each `product` or `unattributed` stall's class, length,
start and first frames; `--json` prints each op's `stall_classes` instead. A log it names that has
moved is looked for by name in `DIR` and then in its parent, as `run.sh` lays a run out.

The canary (`tools/bench/gui/jitter_canary.py`) is a process of its own that `run.sh` starts beside
Natron for every `--host` run of the roto driver and stops with it. It sleeps 5 ms at a time on
`time.monotonic()` and writes `canary.jsonl` beside `stalls.jsonl`: a `{"start_ms", "duration_ms"}`
line for each wake-up more than 20 ms after the one before, and each second a `{"steal_ms", "t_ms"}`
line with the steal time of `/proc/stat`'s `cpu` line since the previous one, summed over every CPU.
It is pinned to no core and runs at normal priority, so it is scheduled as Natron is; a gap in it
that overlaps a Natron stall means the machine stopped. It stops by itself if `run.sh` goes away.
`--xvfb` runs have no canary, so none of their stalls is `vm`.

`run.sh` sets `NATRON_STALL_STACKS=line` for the roto driver, so each stall line carries
`"stacks": [[{"module", "offset"}, ...], ...]`: up to three snapshots of the main thread's native
stack, taken when the monitor sees the stall (50 ms in) and 25 and 50 ms after that while it lasts,
each up to 48 frames from the innermost out. `module` is the shared object or executable path
`dladdr` gives and `offset` the hex return address less that module's load base, so the frames
symbolise offline with `addr2line -f -C -e <module> <offset>` against a `--debug-symbols` build of
the same commit (a return address points just after its call). A snapshot the main thread does not
answer within 100 ms is left out; without the variable, or with `main` or `all`, the line keeps
only `start_ms` and `duration_ms`.

`jitter_canary.py --self-test` and `stall_classify.py --self-test` check both with synthetic clocks
and logs (ctest `JitterCanarySelfTest`, `StallClassifySelfTest`).

## Utility driver

```
tools/bench/gui/run.sh --host --driver utility --appimage Natron-x86_64.AppImage
UTILITY_BENCH_EDITS=5 tools/bench/gui/run.sh --xvfb --driver utility    # checks the driver, times nothing useful
```

Times Natron Utility in Raster mode as the viewer sees it: a USDRender of an emissive projected
card at 1920x1080, Raster Samples 1 and 16, into Viewer1 with Full Frame on, so every frame is the
whole image at full resolution. Each edit moves the camera through a USDEditTransform to a position it
has never held, and is timed from the knob change to the first and the last viewer frame it brings.
The result is `<UTC>-<host>-<mode>-utility.jsonl`; its directory also holds
`utility-profile.jsonl` (`NATRON_UTILITY_PROFILE`, whose `viewer_frame` and `hydra_profile`
records the driver reads back) and `render-profile.jsonl.<pid>` (`NATRON_RENDER_PROFILE`, for the
USDRender's placement), and `nvidia_smi.csv` when the host has `nvidia-smi` (the GPU's graphics and
memory clocks and power state every 100 ms). `run.sh` passes every `UTILITY_BENCH_*` variable, `NATRON_GPU` and
`NATRON_VIEWER_HANDOFF` into the container.

Under Xvfb the viewer has no device hand-off and the device is lavapipe, so the target only means
something on a hardware GPU with a real X server. Run it on a cloud VM:

```
V=~/.claude/skills/cloud-gpu/vast.sh
$V run --upload Natron-x86_64.AppImage --upload tools/bench=tools/bench --upload Tests/gui=Tests/gui -- \
    'bash tools/bench/gui/run.sh --host --driver utility --appimage "$PWD/Natron-x86_64.AppImage" --out "$PWD/out"'
```

One `frame` record per timed edit, one `summary` record per pass count. A summary's `headline`
names what its `median_ms` and `p95_ms` are of: `first_ms` past one pass, the edit to the first
pass an interactive edit waits for, else `last_ms`, the edit to the frame the viewer settles on;
`last_median_ms` and `last_p95_ms` always hold `last_ms`'s. `meets_target` and `meets_stretch`
compare the median with 50 ms and 33 ms. It also carries `first_median_ms`,
`hydra_median_ms` and `hydra_mean_ms` (per HydraRender call kind and stage, `render.raster`, `device_window.map_aov` and so
on), `rungs` (the viewer's hand-off rungs), `device_color_edits` (edits whose last frame reached
the viewer as a device root), `fallback_edits` (a device root drawn from a download instead),
`downloads` and `pick_readbacks` (counted by the renderer over the timed edits), and `placement`
(USDRender tasks on the gpu and the cpu), and `segment_median_ms`: from the profile's `stamp` and
`span` records, each step of an edit (`to_viewer_request`, `to_task_graph_build`, `to_prepare_render`,
`to_hydra`, `to_viewer_frame`, `to_viewer_paint` and so on, each from the step before) and each span's
total (`prepare_render_ms`, `task_graph_build_ms`, `settings_summary_ms`, `rod_lookup_ms`,
`request_pass_ms`, `setup_read_ms`, `setup_camera_ms`, ...), and `segment_spans`: per step, the
innermost span its end falls inside (`"inside viewer_prepare"`) or `"outside any span"`, which says
where a step's time went when its name only says where it ended. With `nvidia-smi`, each `frame`
record has `pstate` (the GPU's power state at the edit's last frame), `pstates` and `gpu_mhz` over
the edit, and the summary counts the edits per power state in `pstates`.

With `UTILITY_BENCH_DRAG_MS` set (33 for 30 fps), each pass count then drags: an edit every
`UTILITY_BENCH_DRAG_MS` whatever the viewer shows, `UTILITY_BENCH_DRAG_EDITS` (90) of them, the first
`UTILITY_BENCH_DRAG_WARMUPS` (15) untimed. A frame is taken to show the last edit made before the
latest `task_graph_build` span that ended before it, and an edit's `latency_ms` runs to the first
frame showing it or a later edit. Each timed edit has a `drag_edit` record; the drag's summary
(`op` ending in `_drag`) has `median_ms` and `p95_ms` of the latency, `fps` (frames a second that
showed a newer edit), `frame_rate` (every viewer frame) and `unshown_edits`. `UTILITY_BENCH_EDITS=0`
runs the drag alone.

The run ends with one `NOTE utility raster ...` line per pass count, and one per drag, in
`results.txt`. Knobs: `UTILITY_BENCH_MODE` (`raster`, or `ray` to sweep Pixel Samples instead of Raster Samples; records carry
`render_mode` and Ray ops are named `utility_ray_<n>p`), `UTILITY_BENCH_PASSES`, `UTILITY_BENCH_EDITS` (30),
`UTILITY_BENCH_WARMUPS` (3), `UTILITY_BENCH_QUIET_MS` (400), `UTILITY_BENCH_NUDGE` (`camera` or
`seed`), `UTILITY_BENCH_SIZE`, `UTILITY_BENCH_DEVICE`, `UTILITY_BENCH_TARGET_MS`,
`UTILITY_BENCH_STRETCH_MS`, `UTILITY_BENCH_DRAG_MS` (0), `UTILITY_BENCH_DRAG_EDITS`,
`UTILITY_BENCH_DRAG_WARMUPS`. An edit that brings no viewer frame, a drag none of whose timed edits
brings one, or a Raster render that falls back to Ray, fails the run.

## Comparing

```
tools/bench/gui/compare.py tools/bench/gui/baselines/xvfb.jsonl build/bench/gui/<run>.jsonl
tools/bench/gui/compare.py --scaling build/bench/gui/<run>.jsonl
tools/bench/gui/compare.py --budgets build/bench/gui/<host run>.jsonl
```

Baselines recorded before the gate preset (the per-rep timeouts, the graph cache and the delete
cycle) are censored at 120 s timeouts and come from builds before the gate preset; they move to
`baselines/archive/` and are re-recorded in gate mode, so do not gate on them. `compare.py` warns on stderr whenever a graph
that both files generated for the same topology, n and seed has a different hash, because the rows
for that size then time different graphs.

Comparison flags an op when any of the following holds, and then exits 1:

- its per-event p50, per-event p95 or rep median grew by more than `--tol` and by more than
  `--min-ms` (default 5 ms); the p95 is judged only with 20 or more events on both sides, since
  below that it is the slowest event, and the rep median only with 3 or more reps on both sides or
  more than one event per rep, since a single-event op's median of one or two reps is a draw or two
  and its per-event p50 already judges the same event;
- its status fell from `ok` (over budget, wedged or an error), or from `over_budget` to an error;
- it is missing from the run, or `not_run` for a reason of its own;
- it stalled for more than `--long-stall-ms` (default 250 ms) where the baseline did not; of a roto
  op's classified stalls only `product` and `unattributed` ones count, and a longer `vm` or `bench`
  stall is listed at the end of the op's row as `not counted: vm 400 ms` (see "Attributing a stall");
- it was `over_budget` on both sides and the run wedged Natron where the baseline did not and had got
  less than half way to the 12 s wedge guard; a baseline already past half way is the same op on the
  other side of a timing edge.

The defaults depend on the `mode` in the host records: when either file is an `xvfb` run, `--tol` is 3.0,
`--min-ms` 200 and `--long-stall-ms` 3000, otherwise 0.2, 5 and 250. Three recordings of one build under
Xvfb on the 4-core dev host differ by several times, in both directions, in wall time and in per-event
main-thread CPU alike (`BASELINE.md` has the table), so an Xvfb gate only catches an op that got more
than four times slower and 200 ms slower, or that stalls for seconds. Passing any of the three flags
overrides its default in either mode.

`over_budget` (and `timeout`) values are censored. Over on both sides prints as `still over`, with
each side's `censored_ms`, and is judged neither way unless the run newly wedged Natron, which is a
regression; over in the baseline only is an improvement. An error in the baseline leaves nothing to
judge the run by, and prints as such.
An op `not_run` because the cycle step before it failed prints its reason and is not counted; the
step that failed is. An op `not_run` because another op wedged Natron (`Natron wedged on <op>`) is
`not measured` when the baseline has no `ok` record of it either, and `REGRESSED: missing after
wedge` when it does. When the graph at a size was never set up, the run carries a `note` record with
`setup_failed`: the bench writes one when opening the cached graph wedges Natron, and `run.sh` writes
one when a Natron process for a size exits non-zero without recording any op (it died or hung
generating or loading the graph, or the run's cap ended it). `compare.py` prints the note in the
header and reports that size's ops as `setup wedged` rather than `missing`.

A slowdown that rests on fewer than 5 samples on either side (per-event samples, else reps) is
`CONFIRM`, not a regression, and does not fail the comparison. A fall from `ok` to `over_budget`
without a wedge is judged on the baseline's samples only, since the run's value is a lower bound: it
is a regression when the baseline has 5 or more, and otherwise `CONFIRM` until a re-run goes over on
5 reps with `censored_ms` past the baseline median by more than `--tol` and `--min-ms`. The output ends with the `run.sh --rerun <ops> --reps 5 ...` line that re-runs those
ops against the same baseline; `--appimage PATH` puts the AppImage's path in it, otherwise it names
the run's AppImage file.

`--budgets` judges a host run: each budgeted op at the largest n of each topology, on its
per-event p50, against 16 ms (interaction) or 100 ms (edit). Over budget, censored or not run
fails, and it exits 1 on any failure. Xvfb runs are for regressions only, never budgets.

`--scaling` fits the log-log slope of the median against N for each (op, topology) and ranks them
steepest first. A slope above 1.2 is marked superlinear: that op's cost grows faster than the
graph does.

When the two files name the same AppImage, `compare.py` warns; `merge.py` warns when
the files it merges come from different builds.

`compare.py --self-test` runs as ctest `GuiBenchCompareSelfTest`.

## Re-baselining

Re-baseline after a deliberate performance change lands, or when the container image or CI
machine changes. Don't re-baseline to make a regression go away.

1. Build release at the commit to be the baseline, and leave the machine otherwise idle.
2. Run the gate preset with `--xvfb --wait` and no `--baseline`.
3. Check the run against itself is clean, and against a second gate run at the chosen tolerance;
   the spread between them sets the tolerance (at least twice the worst spread for that kind of
   op). `merge.py --spread` prints the spread table.
4. Commit the result as `baselines/xvfb.jsonl`, moving the old one to `baselines/archive/`. Record
   the spread, the tolerance and the `--scaling` table in `BASELINE.md`.

Host baselines are per machine: `baselines/host-<hostname>.jsonl`. Compare them only against
runs from the same machine.
