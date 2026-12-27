# M956 - Kernel Signature Help And Hover Docs

When you type a function call in the kernel code editor — `removepoint(` — a popup shows its signature(s) with parameter names and types, highlights the parameter the cursor is in, and shows the function's and that parameter's descriptions from M952 - Kernel Function Catalogue. Hovering any function, builtin variable, keyword or attribute shows the same documentation as a tooltip. Builds on M954 - Kernel Code Editor And Highlighting and M955 - Kernel Autocompletion; a member of F54 - Kernel Code Editor.

## Scope

**In:**
- Signature popup opened by typing `(` after a known function (or accepting a function in completion), updated as the cursor moves between arguments (counting commas at depth 0, skipping strings and nested parens), closed by `)` at the call's depth, Esc, or moving the cursor out of the call. Ctrl+Shift+Space reopens it inside a call.
- Overloads: all shown, the one matching the typed argument count first; Up/Down cycles the highlighted overload when several match.
- Content: `result name(type name, type name, …)` with the current parameter bold, then the function summary and the current parameter's description; output parameters marked; variadic shown as `...`.
- Hover tooltip on identifiers: functions (first overload, summary, link-style hint "see Help for all overloads"), builtin variables and standard attributes (type and meaning), keywords and types (one line), input attributes (type and class, from M955's query).
- Both editors (inline and pop-out).

**Out:**
- User-defined functions declared in the snippet: no signature help (no partial parse); a later milestone if wanted.
- Clickable links into the Help page.

**Edge cases:**
- A call spanning several lines: the backward scan crosses newlines.
- Nested calls `clamp(fit(x, |`: help shows `fit`, returning to `clamp` after its `)`.
- An unknown function name: no popup.
- Hover over a word inside a comment or string: no tooltip.
- The popup must not steal focus or swallow keys other than Esc and overload cycling.

**Assumptions:**
- Qt's tooltip/popup machinery suffices for a non-focus-stealing popup positioned above the cursor line (as in the expression dialog); if not, a frameless `QFrame` child of the editor's viewport is used.

## Phase 956.1: Call-site analysis

- [x] M956.P1.T1 — Call-site analysis for signature help (db000c5828)
  - files: `Gui/KernelCompletion.h`, `Gui/KernelCompletion.cpp`
  - approach: add a pure `KernelCallSite findCallSite(text, cursor)` returning the innermost enclosing call's function name, argument index and argument count so far (string- and comment-aware, depth-counted, crossing newlines), and `rankOverloads(function, argCount)`; plus `hoverTarget(text, position)` classifying the word under a position (function, variable, attribute with prefix, keyword, type, none).
  - verify: gtest table: `removepoint(|` → (removepoint, 0); `removepoint(0, |` → index 1; `clamp(fit(x, |` → (fit, 1); `clamp(fit(x, 0, 1, 2, 3), |` → (clamp, 1); `f("a,b", |` → index 1; multi-line call → correct index; `// removepoint(|` → none.
  - size: M

## Phase 956.2: Popups

- [x] M956.P2.T1 — Signature help popup (10da83d0d5)
  - files: `Gui/KernelCodeEdit.h`, `Gui/KernelCodeEdit.cpp`, new `Gui/KernelSignaturePopup.{h,cpp}`
  - approach: a non-focus widget positioned above (or below near the top edge) the call's opening paren, rendering the ranked overloads from the catalogue as rich text with the current parameter bold, the summary and the parameter description; opened/updated/closed per Scope In; coexists with the completion popup (completion takes keys while open).
  - verify: `Tests/gui/m956_kernel_signature.py` (new): type `removepoint(` in a GeoWrangle and check the popup text contains its signature with the first parameter bold; type `0, ` and check the second parameter is bold and its description shown; type `)` and check it closes; check a multi-overload function lists all overloads. Screenshot.
  - size: M

- [x] M956.P2.T2 — Hover documentation tooltips (10da83d0d5)
  - files: `Gui/KernelCodeEdit.cpp`
  - approach: on `QEvent::ToolTip` in the viewport, use `hoverTarget` and show the catalogue text (or input attribute info) via `QToolTip::showText`; an error mark's tooltip (M954.P2.T2) takes precedence over the word's doc on the marked span.
  - verify: GUI script case: hover `removepoint`, `@P`, `Frame` and `vector` and check tooltip text for each; hover inside a comment shows none. Screenshot of one tooltip.
  - size: M

**Verification gate:**
- A remote `build.sh fast --tests --gui Tests/gui/m956_kernel_signature.py` gate passes, including `ctest -R 'KernelCompletion|Kernel'`.
- Screenshots (signature popup, a tooltip) shared with the user, one file each; UAT is collected on F54 - Kernel Code Editor.

## Decisions
- 2026-12-25 — P2.T1 and P2.T2 were done by one implementer as one unit (10da83d0d5), because both edit KernelCodeEdit.cpp. The syntax-check script can't reconfigure in the running natron-dev container (no glslang), so TUs were checked with direct -fsyntax-only compiles.
- 2026-12-25 (natron-executor-2, gate1 fixes c3faa7a182): hover positions are the character under the mouse, so `@P|;` hovers the `;` and resolves to nothing (matches `removepoint|(1);`); the test expectation was wrong, not the code. Built-ins (`builtinTable()`: ptnum, Frame, Time, ...) are valid only as `@name` on input 0, so completion offers them only after `@` and a bare built-in has no hover; the GUI script hovers `@Frame`. Not changed: KernelSyntaxHighlighter still colours a bare built-in as a variable (cosmetic).
- 2026-12-26 (natron-executor-2): gate3 green on 3ea14f1511 (ctest 1721/1721; m956_kernel_signature 49/49) after re-running jobs that hung in Fetch test assets; popup and hover screenshots sent; PR #836 ready, final PR CI running.
- 2026-12-27 (user, F54 UAT on the first ship AppImage): fix three things, then merge with no further UAT. (1) The pop-out editor must fill its window and keep the same layout from the start; today it jumps to the top on the first error, and the error panel takes half the window. (2) Show that the bottom of the inline editor can be dragged to enlarge it. (3) Find next/previous: Ctrl+G / F3 (Shift for previous) and the usual keys.
