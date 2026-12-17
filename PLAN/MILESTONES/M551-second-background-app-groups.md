# M551 - Second Background App Groups

Found by M512 - Python importTemplate Binding (2026-11-22). Creating a Group in any background app after the first crashes, in release builds too. A second background app exists in a plain `natron -b` render whenever a Precomp node is created (`PrecompNode::initializeKnobs`, `Engine/PrecompNode.cpp` ~213, calls `appPTR->newBackgroundInstance`), and in any embedding that opens more than one project; the gtest binary reproduces it with `AppManager::newBackgroundInstance` (the `ScopedSecondApp` helper in `Tests/HashInvariants_Test.cpp` ~137).
- `AppInstance::getAppIDString()` (`Engine/AppInstance.cpp` ~2843) returns `"app"` for every background instance, and each new instance re-runs `app = app1` (`declareCurrentAppVariable_Python`, ~2679). So the second app's nodes are declared on the first app (`app.<name> = app.getNode(...)` gives `None`).
- The Group's Output child then fails `declarePythonFields()`, `createNode(Output)` returns null, and `AppInstance::createNodeInternal` (~1704, inside the initial-nodes block that starts ~1690) calls `output->setLabel("Output")` before its `assert(output)`, so it dereferences null. The Input child below it has the same unchecked-null shape.

This milestone gives every background app after the first its own Python variable (`app2`, `app3`, ...), so that its nodes, expressions and callbacks resolve in the right app, and turns a failed initial-node creation into an error the caller sees.

## Scope

**In:**
- `AppInstance::getAppIDString()` returns `"app"` for the first background instance (app ID 0) and `"app<N+1>"` for any later one, which is the variable `declareCurrentAppVariable_Python` already declares for it. Every caller of `getAppIDString()` (node and knob declarations in `Engine/Node.cpp`, `Engine/Knob.cpp`, `Engine/NodeName.cpp`, `Engine/EffectInstancePrivate.cpp`, project callbacks in `Engine/ProjectPrivate.cpp`) then names the right app without further change.
- The module-level callback scripts that rebind `app = <appID>` before calling a user callback (`Engine/AppInstance.cpp` ~2827 `execOnProjectCreatedCallback`, `Engine/ProjectPrivate.cpp` ~511 `onProjectSave`, ~593 and ~644 the two other project callbacks) restore the background alias to the first app afterwards, so running a second app's callback does not leave `app` pointing at it.
- A failed Output or Input creation in `createNodeInternal`'s group initial-nodes block ends the group's creation cleanly: the group node is destroyed, the error is written to the error log, `*status` stays `eCreateNodeStatusFailed`, and `createNodeInternal` returns a null `NodePtr` (Python `app.createNode` already returns `None` for that).
- gtests: create a Group in a second background app and reach its Output from Python; an expression on a second-app node resolves a sibling in that app; a forced initial-node failure is an error, not a crash.

**Out:**
- GUI-mode naming: the GUI already returns `app<N+1>` for every instance; unchanged.
- Removing stale `app<N>` variables when an app quits (the variable keeps naming a dead instance, as for GUI windows today).
- The `AppManager::newAppInstanceInternal` rollback path (`Engine/AppManager.cpp` ~1726), which after `++_availableID` calls `removeInstance(_imp->_availableID)` with the next ID rather than the failed instance's. Found while reading; unrelated to groups and not touched here.
- A `getInstance`-style API change or renaming the first app's `app` alias.
- Making unrelated `assert()`s non-fatal; only the null dereference of the group's initial nodes.

**Edge cases:**
- A single background app (every existing render, test and script) sees exactly the old names: the first app is still `app`.
- The first app quitting while a later one lives: the later app keeps `app<N+1>`; the `app` alias is not repointed.
- A Precomp's inner project runs in its own background instance: its group nodes are now declared on its own variable.
- Expressions: the expression compiler binds `app = <appID>` inside its generated function (`Engine/Knob.cpp` ~3162), so an expression written as `app.<node>.<param>` resolves in its own app.
- The release and debug build define NDEBUG: the null check must be a real branch, not an `assert`.
- A Group created with `kCreateNodeArgsPropNodeGroupDisableCreateInitialNodes` or loaded from a project takes the other branches and is untouched.

**Assumptions:**
- `createNode(Output)` fails by returning null after `declarePythonFields()` throws; P2.T1 confirms this with its forced-failure test before relying on it.
- Python variable `app<N+1>` exists for every instance by the time a node of that app is created, because `AppInstance::load` declares it first (`Engine/AppInstance.cpp` ~846).

## Decisions

- 2026-12-04 — The first background app keeps the name `app`; only later ones get `app<N+1>`: no script that works today sees a changed name (second-app groups could not be created at all), and the callback and expression code that already special-cases `appID != "app"` (`Engine/Knob.cpp` ~3162, `Engine/ProjectPrivate.cpp` ~511) keeps working unchanged for the first app. The stub asked to decide with the user whether visible naming changes; it does not for any script that ran before, and a script that targets a second app uses its `app2` variable. Flag to the user at review.
- 2026-12-04 — Module-level callbacks restore `app = app1` after running in a background second app rather than skipping the rebinding: a user callback may read the global `app`, and the first app's own node declarations run `app.<name>` and must keep resolving in app 1.

## Phase 551.1: Own Python variable per background app

- [x] M551.P1.T1 — Name later background apps by their own variable, with the gtest that proves it
  - files: `Engine/AppInstance.cpp` (`getAppIDString` ~2843), new `Tests/SecondBackgroundApp_Test.cpp`, `Tests/CMakeLists.txt` (test list near `HashInvariants_Test.cpp` ~171)
  - approach: in `getAppIDString()`, for the background case return `"app"` when `getAppID() == 0` and `"app" + std::to_string(getAppID() + 1)` otherwise; the GUI branch stays. The new test derives from `BaseTest` (see `Tests/PythonUndo_Test.cpp` ~120 for the fixture shape) and holds its own copy of the `ScopedSecondApp` pattern from `Tests/HashInvariants_Test.cpp` ~137 (create with `appPTR->newBackgroundInstance(CLArgs(), true)`, restore the first app as top-level with `appPTR->setAsTopLevelInstance`, `appPTR->quitNow` in the destructor). Cases: (1) `getAppIDString()` is `"app"` for the test's own app and `"app<id+1>"` for the second; (2) create a Group in the second app (`createNode` with the group plugin ID, `args` collection = the second app's project) and assert the node and its `Output` child exist; run Python `<appVar>.getNode('<group>')` and `.getNode('Output1')`-style lookups (use the real child script names from `getChildren()`) and assert they return the nodes, and that `app1.getNode(<group>)` returns `None` (the group is not on the first app); (3) set an expression on a second-app node's parameter that reads a sibling's parameter and assert the value evaluates from the second app's sibling. Bundled gtest is old: `INSTANTIATE_TEST_CASE_P` only, no `GTEST_SKIP`, no `ASSERT_TRUE(ptr)` (compare against nullptr). Assert behaviour, never rely on `assert()` since NDEBUG is defined.
  - verify: `ctest -R '^SecondBackgroundApp'` (use the suite name the test file registers; ctest entries are whole suites) passes. Cases 2 and 3 are written so that they fail on the old `getAppIDString()` (the group's declarations land on app 1 and the Output creation fails); the task result states whether that was observed.
  - size: L

- [x] M551.P1.T2 — Restore the first app as `app` after second-app callbacks
  - files: `Engine/AppInstance.cpp` (~2825-2835, `execOnProjectCreatedCallback`), `Engine/AppInstance.h`, `Engine/ProjectPrivate.cpp` (~509-515, ~591-597, ~642-648), `Tests/SecondBackgroundApp_Test.cpp`
  - approach: add one small helper (for example `AppInstance::appAliasRestoreScript()`) returning `"app = app1\n"` in a background session when `getAppIDString() != "app"`, and `""` otherwise (GUI included). Append it to the script text of the four callback runners, after the callback call and before interpreting, so a second app's callback leaves the module global `app` naming the first app. The callback is still called with its own app variable as argument. Do not add the helper to expression compilation (`Engine/Knob.cpp` ~3162): there `app` is a function local.
  - verify: in `SecondBackgroundApp_Test`, register a callback function through Python (`def cb(app): ...` recording its argument's `getAppID()` into a main-module variable), point the second app's project-created or save callback at it using the setting the runner reads (see each runner's lookup, e.g. `onProjectSave` in `Engine/ProjectPrivate.cpp` ~504), trigger it, then assert the recorded id is the second app's, and that Python `app is app1` is True afterwards. The first app's own callback run changes nothing: `app is app1` before and after.
  - size: M

## Phase 551.2: Failed initial nodes are an error

- [x] M551.P2.T1 — Null-safe Group initial nodes
  - files: `Engine/AppInstance.cpp` (`createNodeInternal`, the Group initial-nodes block ~1690-1735), `Tests/SecondBackgroundApp_Test.cpp`
  - approach: after each of the Output and Input `createNode(args)` calls, test the result as a real branch: on null, write a line to the error log (`appPTR->writeToErrorLog_mt_safe`, as `createNodeOrMissingPluginPlaceholder` does ~1818), destroy the half-built group (`node->destroyNode(true, false)`, as the createNodeGui failure above does ~1676), leave `*status == eCreateNodeStatusFailed` and return `NodePtr()`. Move `output->setLabel("Output")` after the check (it is already in a try/catch for exceptions, not for null) and remove the `assert(output)` / `assert(input)` the branches replace. Nothing else in the block changes. The forced-failure test: after the second app's Python variable exists, run `<appVar> = None` in the main module (the declaration `<appVar>.<name> = ...` then raises), create a Group in that app, and assert that `createNode` returns null, the project holds no node of that group's name, a new `createNode` of a Blur still works once `<appVar>` is restored (re-run `<appVar> = NatronEngine.natron.getInstance(<id>)`), and the process did not crash. If `createNode(Output)` turns out not to fail this way, pick another deterministic failure (for example a main-module `<appVar>` replaced by an object whose attribute set raises) and say so in the task result.
  - verify: `ctest -R '^SecondBackgroundApp'` passes including the new case; P1's cases still pass; the test fails (crash or a surviving half-built group) if the null checks are removed.
  - size: M

**Verification gate:** build; the full ctest suite is green (`tools/ci/remote/build.sh release --tests`, no `--ctest-regex` on the final gate, no `--appimage`, no `--gui`); `SecondBackgroundApp_Test`, `PythonUndo_Test`, `PyPlugExport_Test`, `HashInvariants_Test` and `TabMenuBridge_Test` (users of `getAppIDString()` and of second instances) are among the passing entries. Runner cost: the release gate is two jobs against the 20-job cap (the build job and one ctest job, 4 ctest workers inside it; packaging is skipped without `--appimage`), and the smoke step runs in the ctest job. Intermediate fix builds use `--ctest-regex '^(SecondBackgroundApp|PythonUndo|HashInvariants)'` and the same two jobs; no GUI run is needed since nothing in this milestone is visible in the GUI (GUI mode's naming is unchanged). Run no second gate on the same SHA, and run P1.T1, P1.T2 and P2.T1 as one dispatch unit so there is a single build.
- 2026-12-17 — All three tasks are implemented in 180bd73c9b, in a single dispatch.
  - P2.T1 departs from the plan on the forcing mechanism. The planned `app2 = None` would fail the Group's own declaration first, so the initial-nodes block would never run. The test instead replaces `app2` with a proxy that stores None for the group attribute, reproducing the real bug's state. The milestone's assumption, that `createNode(Output)` returns null, holds for the real bug.
  - Known gaps, all following the spec: `root` is not restored after a second app's callback, the restore line doesn't run if the callback raises, and the Input-null branch is untested.
  - The release --tests gate is running.
- 2026-12-17 — Gate green on 180bd73c9b (release run 50017856445): ctest 1417/1417 with no retries. SecondBackgroundApp, PythonUndo, PyPlugExport, HashInvariants and TabMenuBridge all passed.
- 2026-12-17 — Review round 1 (Claude opus): 1 major, 4 minor and 4 nit, all fixed. On the major one, the PM overrode the recorded gap: callbacks now run inside a try/finally that restores both app and root, so a raising callback no longer leaves the first app broken. Targeted release ctest passed 6/6 (run 50039531356), and the replies are posted. The fixes were contained, so there was no second round. Main is merged in, and the PR is ready with PR CI running.
- 2026-12-17 — Shipped. PR CI 50059365683 was green (release and debug builds, tests). Squash-merged as f21fba5266 (PR #696).
