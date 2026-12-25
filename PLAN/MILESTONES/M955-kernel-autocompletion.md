# M955 - Kernel Autocompletion

Completion in the kernel code editor from M954 - Kernel Code Editor And Highlighting: as you type an identifier, a popup lists matching functions, keywords, types and builtin variables of the knob's context (from M952 - Kernel Function Catalogue); after `@` it lists the standard attributes and the attributes actually present on the node's cooked input; inside a `ch("…")`-family string it lists the node's parameter names. A member of F54 - Kernel Code Editor.

## Scope

**In:**
- A `QCompleter`-style popup owned by `KernelCodeEdit` (inline and pop-out), triggered after 2 typed identifier characters, after `@` (and after a type prefix such as `v@`), after `@opinput1_`, and inside the first string argument of `ch`, `chf`, `chi`, `chv`, `chs`, `chramp`; Ctrl+Space opens it anywhere.
- Each row shows the name, a kind icon or tag (function, keyword, type, variable, attribute, parameter) and a short detail (a function's first signature, an attribute's type and class); Tab/Enter accepts, Esc closes, typing filters (prefix first, then substring matches).
- Accepting a function inserts `name(` (the signature popup of M956 takes over from there); accepting an attribute inserts its name, keeping any typed prefix.
- Input attributes: names, types and classes (point/prim/vertex/detail) of the node's last cooked input(s), via a thread-safe engine query, refreshed when the popup opens.
- Parameter names: the node's user/spare parameters (the ones Create Parameters makes), by script name.

**Out:**
- Signature help and hover docs: M956 - Kernel Signature Help And Hover Docs.
- Completing user-defined function and local variable names declared in the snippet: a later milestone if wanted (needs a partial parse).
- Cooking the input to get attributes: completion only reads the last cook's result and never triggers a cook.

**Edge cases:**
- No cooked input yet: only standard attributes are offered, with no error.
- Attributes on `@opinput1_` come from the second input.
- Run Over class: attributes of every class are offered, with the class shown, since a snippet may read other classes through functions.
- Volume context: input "attributes" are the volume grids by name.
- Kernel graph Code node: offers its declared inputs and outputs (from its Inputs/Outputs knobs) as variables instead of input attributes.
- Inside comments and ordinary strings, no automatic popup (Ctrl+Space still works).

**Assumptions:**
- The wrangles keep their last cooked input detail reachable (or can cheaply record its attribute table at cook time); P1.T1 decides which and records the attribute table, not the geometry, if holding the detail would pin memory.

## Phase 955.1: Data sources

- [x] M955.P1.T1 — Input attribute and parameter queries on kernel nodes (32c3a6bc3b)
  - files: the interface added in M954.P2.T1 (`Engine/Kernel/KernelDiagnostics.h` or `EffectInstance.h`), GeoWrangle, VolumeWrangle, ParticleWrangle and KernelCodeNode effect classes
  - approach: add `std::vector<KernelInputAttribute> kernelInputAttributes(int input) const` (name, kernel type, class) filled from a small table each node records under a mutex at the end of its cook (record names/types only, not the detail), and `std::vector<std::string> kernelParameterNames() const` listing user-parameter script names. The Code node returns its declared inputs/outputs as `variable` entries instead.
  - verify: gtest: cook a GeoWrangle on a detail with a point `Cd`, prim `name` and detail `count` attribute, then check the query returns all three with types and classes; before any cook it returns empty; after Create Parameters on `ch("amp")` the parameter list contains `amp`.
  - size: M

## Phase 955.2: Completion popup

- [x] M955.P2.T1 — Completion engine (a0ff0d523b)
  - files: new `Gui/KernelCompletion.h`, `Gui/KernelCompletion.cpp`, `Gui/CMakeLists.txt`
  - approach: a pure function (no widgets) that takes the text, the cursor position, the context's catalogue data, the input attributes and parameter names, and returns the completion prefix span and a ranked candidate list (name, kind, detail). It classifies the cursor site with a small backward scan (identifier, `@`/prefixed attribute, `@opinput1_`, first string argument of a `ch*` call, inside comment/string).
  - verify: gtest table of (text with cursor marker, expected kind of site, expected first candidates): `rem|` → `removepoint`; `v@C|` → `Cd`; `ch("a|` → `amp`; `// rem|` → none; `@opinput1_|` → second-input attributes.
  - size: M

- [x] M955.P2.T2 — Completion popup in KernelCodeEdit (74d07be596)
  - files: `Gui/KernelCodeEdit.h`, `Gui/KernelCodeEdit.cpp`
  - approach: a `QCompleter` over a model fed by `KernelCompletion`, popup styled like the expression dialog's completer (`Gui/EditExpressionDialog.cpp`), auto-trigger rules from Scope In, Ctrl+Space, Tab/Enter accept with the insert rules, Esc close; works identically in the pop-out window.
  - verify: `Tests/gui/m955_kernel_completion.py` (new): in a GeoWrangle on cooked input with `Cd`, type `rem`, check the popup's first row and accept it (text becomes `removepoint(`); type `v@` and check `Cd` is offered; type `ch("` after creating parameter `amp` and check `amp`. Screenshot of each popup.
  - size: M

**Verification gate:**
- A remote `build.sh fast --tests --gui Tests/gui/m955_kernel_completion.py` gate passes, including `ctest -R 'KernelCompletion|Kernel|GeoWrangle'`.
- Screenshots of the three popups shared with the user, one file each; UAT is collected on F54 - Kernel Code Editor.

## Decisions

- 2026-12-24 — Claim-time overlap: P1.T1 takes the `Engine/Kernel/KernelDiagnostics.h` option, not `Engine/EffectInstance.h`, because M492 - Image-Driven Warp Providers is editing `EffectInstance.h`. `Gui/CMakeLists.txt` globs its sources, so it needs no edit. The VolumeWrangle overlap with M825 - Icons For Remaining Native Nodes is a single `.icon` line.
- 2026-12-24 — P1.T1: both queries are virtuals on `KernelSourceDiagnoser`, the pointer `KernelCodeEdit` already holds. GeoWrangle and ParticleWrangle record inputs 0 and 1 across all four classes, even when the compile fails. VolumeWrangle input 0 is the union of the last cook's grids, and input 1 the default selection's grids. The Code node reports its declared inputs then outputs on input 0.
- 2026-12-24 — P2.T2: the popup is a non-focusing tool-tip `QTreeWidget` (`kernelCompletionPopup`), modelled on `CompleterLineEdit`. The expression dialog includes `QCompleter` but never uses it. Each editor, inline and pop-out, owns its own popup. Ctrl+Space and the popup keys are claimed through `ShortcutOverride`. An accepted function inserts `name(` without a closing paren, ready for M956 signature help.
- 2026-12-25 — Gate1 green (ctest 1713, GUI 37/37), and draft PR #817 opened against F54. Claude review round 1 found 3 minor findings and 5 nits, all fixed in dbdafe9fdd: parameter names are cached per keystroke, the GPU path records input 0's attribute table, and `@opinput1_` also offers the standard attributes. Gate2 is dispatched.
- 2026-12-25 — Gate2 green on dbdafe9fdd (GUI 37/37) apart from the known GeoDisplayMarkers flake. The user approved the popup screenshots.
- 2026-12-25 — PR CI green; PR #817 squash-merged into F54, and main merged into F54.
