# M954 - Kernel Code Editor And Highlighting

Replace the plain multi-line text box that edits kernel code (`AnimatingTextEdit`, a `QTextEdit`, `Gui/KnobGuiString.cpp` ~105-210, ~455) with a code editor: monospace, line numbers, kernel syntax highlighting driven by the catalogue from M952 - Kernel Function Catalogue, an expand button that opens the same editor in a large floating window, and live compile-error marks. It is the base that M955 - Kernel Autocompletion and M956 - Kernel Signature Help And Hover Docs extend. A member of F54 - Kernel Code Editor, so its UAT happens once, on the Feature.

## Scope

**In:**
- A knob hint `KnobString::setAsKernelCode(const std::string& contextId)` (next to `setAsMultiLine`, `Engine/KnobTypes.h` ~1154) and a `KnobGuiString` branch that builds the code editor for such knobs.
- Opting in every kernel-code knob on main at claim time: GeoWrangle's snippet (`Engine/Nodes/Geometry/GeoWrangle.cpp` ~325), VolumeWrangle's, ParticleWrangle's, the kernel graph Code node's code knob (`kKernelCodeParamCode`, `KernelStructureNodes.cpp` ~235); GeoKernelGraph's read-only generated code (`GeoKernelGraph.cpp` ~253) and the read-only View Code dialog (`Gui/KernelCodeDialog.cpp`) get the highlighter only. Find any others with `git grep -n setAsMultiLine origin/main -- Engine/Nodes` and the wrangles' docs.
- `Gui/KernelCodeEdit.{h,cpp}`: a `QPlainTextEdit` with the line-number gutter (reuse `LineNumberWidget` from `Gui/ScriptTextEdit.h` ~114 by generalising it, not copying it), tab = 4 spaces, auto-indent after `{`, and the same commit semantics as today's multi-line knob (`editingFinished` on focus-out and Ctrl+Enter, undo through the knob).
- Inline height: starts at about 8 lines, grows with the code up to about 25 lines, then scrolls; a drag handle under the editor resizes it, and the chosen height is saved per knob with the node in the project.
- Editing aids in both editors: bracket matching and auto-closing of `( [ {` and quotes, Ctrl+/ toggles `//` comments on the selected lines, Ctrl+F/Ctrl+H find and replace bar, Ctrl+wheel (and Ctrl+=/Ctrl+-) font zoom remembered in settings.
- `Gui/KernelSyntaxHighlighter.{h,cpp}`: keywords, types, builtin functions and variables of the knob's context (from the catalogue), `@` attributes with their prefixes, numbers, strings, comments (`//`, `/* */` across lines), preprocessor-free. Colours from the app's existing script-editor colour settings so themes apply.
- A pop-out: an expand button on the inline editor opens a non-modal floating window with a second `KernelCodeEdit` on the same knob, both kept in sync; window size and position remembered in settings.
- Live error marks: a debounced (~300 ms) compile off the UI thread of the current text against the node's binding, underlining the first error at its line and column, with the message in a tooltip on the mark and in a status line under the editor.

**Out:**
- Completion: M955 - Kernel Autocompletion. Signature help and hover docs: M956 - Kernel Signature Help And Hover Docs.
- Python script editors (`ScriptTextEdit`, Script Editor panel): unchanged apart from sharing `LineNumberWidget`.
- More than the first error (the parser stops at the first one, `KernelParser.h` ~66).
- Image and pyro wrangles: M484 - Image Kernel Binding And Wrangle and M890 - Pyro Field Wrangle call `setAsKernelCode` when they land (board context line).

**Edge cases:**
- Expression-driven or animated string knobs: kernel-code knobs are never animated; if the knob is read-only (linked, locked) both editors are read-only.
- Undo: one undo step per committed edit, as now; the pop-out commits through the same path, so Ctrl+Z in the panel undoes a pop-out edit.
- Closing the node's panel or deleting the node closes its pop-out.
- The diagnostic compile for a node with no cooked input compiles against an empty detail/volume, which may report unknown attributes as fine (the binding creates them); only true syntax/type errors mark.
- A diagnostic result that arrives after the text changed again is dropped (generation counter).
- Very long snippets (thousands of lines): highlighting is per block, so cost stays linear in edits.

**Assumptions:**
- The project can carry a per-knob GUI height (some node GUI state is already saved with the node); P1.T4 finds the mechanism and, if there is none for knobs, stores it as a node GUI property next to the panel/colour state rather than in the knob value.
- Each kernel node can build its binding for a compile without cooking (true for GeoWrangle and VolumeWrangle, which compile on snippet change; P2.T1 checks ParticleWrangle and the Code node).

## Decisions

- 2026-12-20 — Edits commit on focus-out and Ctrl+Enter as today, never live while typing (user, grill): no recook storms on half-written code; live error marks give instant feedback.
- 2026-12-20 — Editing aids: bracket match/auto-close, comment toggle, find/replace and font zoom are in scope (user, grill).
- 2026-12-20 — Inline editor grows with its code between ~8 and ~25 lines, with a drag handle whose height is saved per knob in the project (user, grill).
- 2026-12-24 — Catalogue context ids differ from the kernel graphs' own (`geo`→`geometry`, `particle`→`particles`, an alias in the catalogue). `kernelCatalogueContextId()` in `KernelContext.{h,cpp}` maps them, and GUI code resolves the id through `KernelCatalogue::context()`. A Code node keeps the context of the graph it was created in. `setAsKernelCode` is not exposed to Python, because `setAsMultiLine` isn't either.
- 2026-12-24 — The View Code dialog's own read-only `KernelCodeEdit` class was renamed `KernelCodeView` to free the name. The highlighter colours `v@Cd`/`v[]@Cd` as attribute tokens; a trailing `[]` after the name is not a lexer form and stays plain. Colours are read when an editor is built, with no live theme reload.
- 2026-12-24 — Explicit editor heights are stored in the node's layout (`NodeLayoutSerialization::knobHeights`, keyed by knob script name, YAML `knobHeights`), beside panel size and colour. They are GUI state, so three-way merge, snapshot diff and ApplyOps don't track them; only the ProjectMerge appearance copy carries them.
- 2026-12-24 — Typing a closer over an identical next character steps over it, whether or not it was auto-inserted. The kernel editor font size is its own QSettings value (`KernelCodeEdit/fontSize`), shared by every kernel editor and separate from the script editor's size.
- 2026-12-24 — The diagnostic API is the interface `KernelSourceDiagnoser` in `Engine/Kernel/KernelDiagnostics.h`, reached by dynamic_cast, so `EffectInstance.h` is untouched. The Code node diagnoses its own code wrapped in the scope `expandCode()` builds, not the whole generated graph, so a clash with names in the surrounding generated code is not marked. VolumeWrangle compiles against the grid layouts of its last cook. Unknown `ch` parameters are marked, as the cook reports them.
- 2026-12-24 — The pop-out closes, committing any pending edit, whenever its node's panel is hidden, including when a tab switch hides it. Deleting the node closes it without a commit. Its editor fills the window, so it has no resize handle.

## Phase 954.1: Editor widget and highlighting

- [x] M954.P1.T1 — Kernel-code knob hint (fe07c7d1f6)
  - files: `Engine/KnobTypes.h`, `Engine/KnobTypes.cpp`, `Engine/Nodes/Geometry/GeoWrangle.cpp`, `Engine/Nodes/Geometry/VolumeWrangle.cpp`, `Engine/Nodes/Particles/ParticleWrangle.cpp`, `Engine/Nodes/Network/Kernel/KernelStructureNodes.cpp` (or wherever the Code node's knob is created from its layout), `Engine/Nodes/Geometry/GeoKernelGraph.cpp`
  - approach: `setAsKernelCode(contextId)` implies multi-line and stores the context id (`isKernelCode()`, `getKernelContext()`); call it on every kernel-code knob listed in Scope In, with the Code node's context taken from its graph's target. Expose it to Python only if `setAsMultiLine` is exposed (check the typesystem) for symmetry.
  - verify: gtest creates each node and checks the knob reports `isKernelCode()` with the right context.
  - size: M

- [x] M954.P1.T2 — KernelCodeEdit widget in the panel (4161368523)
  - files: new `Gui/KernelCodeEdit.h`, `Gui/KernelCodeEdit.cpp`, `Gui/ScriptTextEdit.h`, `Gui/ScriptTextEdit.cpp` (generalise `LineNumberWidget` to any `QPlainTextEdit` host), `Gui/KnobGuiString.cpp`, `Gui/KnobGuiString.h`, `Gui/CMakeLists.txt`
  - approach: `KernelCodeEdit : QPlainTextEdit` with the gutter, monospace font from the script-editor settings, 4-space tabs, auto-indent, and the dirty/animation/read-only behaviour `AnimatingTextEdit` has today. `KnobGuiString` builds it when `isKernelCode()`, connecting the same commit signal and value-refresh path; non-kernel multi-line knobs keep `AnimatingTextEdit`.
  - verify: GUI script `Tests/gui/m954_kernel_editor.py` (new) creates a GeoWrangle, types a snippet into the editor, presses Ctrl+Enter, and checks the knob value and that the node cooks; undo restores the previous value. One Xvfb screenshot.
  - size: M

- [x] M954.P1.T3 — Kernel syntax highlighter (9a4ee331f6)
  - files: new `Gui/KernelSyntaxHighlighter.h`, `Gui/KernelSyntaxHighlighter.cpp`, `Gui/KernelCodeEdit.cpp`, `Gui/KernelCodeDialog.cpp`, `Gui/CMakeLists.txt`
  - approach: `QSyntaxHighlighter` with a small hand-written scanner mirroring `KernelLexer`'s token rules (not regex soup): comments with block state for `/* */`, strings with escapes, numbers, `@` attributes with type prefixes and `[]`, identifiers classified via the catalogue for the context (keyword, type, function, builtin variable). Formats read from the script editor's colour settings (find them via `PySyntaxHighlighter`, `Gui/ScriptTextEdit.cpp` ~262). Install on `KernelCodeEdit` and on the View Code dialog's text view.
  - verify: gtest on a `QTextDocument` (no window needed; follow an existing Gui-linked test) checks the format at sample positions for each token class, including a `/* */` comment spanning three lines and `v@Cd[]`. The GUI script from P1.T2 takes a screenshot showing highlighting.
  - size: M

- [x] M954.P1.T4 — Auto-height, resize handle and saved height (ee1573cce8)
  - files: `Gui/KernelCodeEdit.h`, `Gui/KernelCodeEdit.cpp`, `Gui/KnobGuiString.cpp`, the node GUI serialization the height is stored in (find it from where panel/colour GUI state is saved, e.g. `Gui/NodeGui*.cpp`, `Serialization/`)
  - approach: size hint follows the document's line count between ~8 and ~25 lines (font-metric based), then scrolls; a small drag handle under the editor sets an explicit height that overrides the automatic one; the explicit height is saved with the node per knob script name and restored on load. No backward-compat handling (the fork keeps none).
  - verify: GUI script case in `Tests/gui/m954_kernel_editor.py`: paste 40 lines and check the editor height stops at the cap; drag the handle (or set the height via the test hook), save, reload, check the height is restored.
  - size: M

- [x] M954.P1.T5 — Bracket matching, auto-close, comment toggle and font zoom (565f369f54)
  - files: `Gui/KernelCodeEdit.h`, `Gui/KernelCodeEdit.cpp`
  - approach: highlight the bracket matching the one at the cursor (string/comment aware, using the highlighter's block state); typing `( [ {` or `"` inserts the closer, typing the closer over an auto-inserted one steps over it, Backspace between an empty pair removes both; Ctrl+/ toggles `// ` on every selected line (comment all if any line is uncommented); Ctrl+wheel and Ctrl+=/Ctrl+- change the font size, stored in settings and shared by all kernel editors.
  - verify: gtest on a `KernelCodeEdit` instance driven with `QTest::keyClicks` (offscreen platform as other Gui tests do) covering auto-close, step-over, pair-delete, comment toggle on a mixed selection and the matched-bracket position.
  - size: M

## Phase 954.2: Pop-out and live errors

- [x] M954.P2.T1 — Diagnostic compile API on kernel nodes (ece4f26203)
  - files: `Engine/EffectInstance.h` (or a small `Engine/Kernel/KernelDiagnostics.h` interface), the four kernel nodes' effect classes
  - approach: a thread-safe `bool diagnoseKernelSource(const std::string& source, KernelCompileError& error) const` that builds the node's binding against its last cooked input (or an empty one) and calls `kernelCompile`, never touching render state or caches. Default returns true (no diagnosis).
  - verify: gtest: GeoWrangle diagnoses `@P += ;` with line 1 and the parser's column, `@P.y += 1;` as clean; VolumeWrangle and ParticleWrangle likewise; calling it from a second thread while the node cooks is safe (run under the test's concurrent cook helper if one exists, else a cook in a std::thread).
  - size: M

- [x] M954.P2.T2 — Live error marks in the editor (2b9a660ff8)
  - files: `Gui/KernelCodeEdit.h`, `Gui/KernelCodeEdit.cpp`
  - approach: on text change restart a 300 ms timer; on timeout bump a generation counter and run `diagnoseKernelSource` via `QtConcurrent::run`; on result (same generation only) set an `ExtraSelection` wavy underline from the error column to the token's end, a gutter marker on the line, a tooltip on hover and a one-line status label under the editor. Clear when clean. Read-only editors don't diagnose.
  - verify: `Tests/gui/m954_kernel_editor.py` gains a case: type a broken snippet, wait 1 s, check the status label text names line and column; fix it, check the label clears. Screenshot of the mark.
  - size: M

- [x] M954.P2.T3 — Pop-out editor window (618aed81aa)
  - files: `Gui/KernelCodeEdit.h`, `Gui/KernelCodeEdit.cpp`, `Gui/KnobGuiString.cpp`, new `Gui/KernelCodeWindow.{h,cpp}`
  - approach: an expand tool button in the inline editor's corner opens a non-modal `KernelCodeWindow` (title "<node name>: <knob label>") holding a second `KernelCodeEdit` with the same context, highlighter and diagnostics, initial size 1000x700 or the last saved geometry (QSettings). Typing in either editor updates the other's text without committing; commit (focus-out, Ctrl+Enter, window close) goes through the knob's normal path once. One window per knob; pressing expand again raises it. The window closes with the node's panel or the node.
  - verify: GUI script case: open the pop-out, type, Ctrl+Enter, check the knob value and the inline editor text; close the panel, check the window is gone. Screenshot of the window at 1920x1080.
  - size: M

- [x] M954.P2.T4 — Find and replace bar (1e1c9cd010)
  - files: `Gui/KernelCodeEdit.h`, `Gui/KernelCodeEdit.cpp`, new `Gui/KernelFindBar.{h,cpp}`
  - approach: Ctrl+F shows a slim bar under the editor (find field, case toggle, next/previous, match count); Ctrl+H adds a replace field with Replace and Replace All (one undoable edit, committed like any other edit); Esc hides it. Present in both the inline editor and the pop-out.
  - verify: gtest drives the bar: find counts three matches of `@P`, next cycles them, Replace All with `@N` changes all three as one undo step.
  - size: M

**Verification gate:**
- A remote `build.sh fast --tests --gui Tests/gui/m954_kernel_editor.py` gate passes, including `ctest -R 'Kernel|GeoWrangle|VolumeWrangle|ParticleWrangle|KnobString'`.
- Screenshots (inline editor with highlighting, an error mark, the pop-out) shared with the user, one file each; UAT is collected on F54 - Kernel Code Editor.
- 2026-12-24 — Gate 5 fix (f667e5b164): GeoWrangle now records the hash each error was posted under. When the node hash moves, it drops a runtime error and re-checks a compile error on the main thread, mirroring ImageWrangle. Before this, undo to a cached good snippet left the old error on the node.
- 2026-12-24 — PR #806 review round 1 (Claude, opus; Codex quota spent): 18 findings (4 major, 11 minor, 3 nit). 17 fixed in ab7f3e683f. The fixes: stale diagnoses are dropped by generation; Tab inserts 4 spaces; find-bar replacements commit through the knob; the wrangle stale-error re-check runs on a worker thread and applies only if the hash is unchanged; GeoWrangle and VolumeWrangle share `GeoWrangleCookError`. Finding 9 (ImageWrangle editor) is deferred to follow-up row M1062 - ImageWrangle Code Editor. A second review round runs because the fixes are large.
- 2026-12-24 — PR #806 review round 2 (Claude, opus): 6 findings, all fixed in 59847af1d9. The blocker: inline and pop-out editors echoed diagnoses through each other without end. Editors now share marks through a one-way `diagnosisComputed` signal, emitted only for an editor's own check of its current text. Copying never cancels the receiver's pending check. The wrangle compile-error re-check reads its inputs on the main thread, runs one per node (latest wins), and holds the node weakly. New tests: `Tests/KernelCodeEditSync_Test.cpp`, plus undo cases in the GeoWrangle and VolumeWrangle tests. Review rounds are exhausted, so the gate is the bar.
- 2026-12-27 (natron-executor-2): gate3 caught two cases where half-written code reached the knob early: opening find moved focus into the find bar, and moving the mouse away without a click after typing dropped focus. Moving into the editor's own find bar no longer counts as leaving the editor; focus leaving the editor-plus-find-bar commits. Mouse-leave no longer drops focus while there are uncommitted edits.
