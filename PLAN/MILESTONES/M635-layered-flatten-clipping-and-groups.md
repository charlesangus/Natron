# M635 - Layered Flatten Clipping And Groups

When a PSD or KRA has no stored composite, the flattened composite that M79 - Layered Document Readers synthesizes (`Engine/Nodes/IO/LayeredDocs/LayeredDocument.cpp:381`, `flatten()` :562) ignores clipping masks and group isolation. It multiplies `opacity * groupOpacity` and checks `groupVisible` per layer, which is pass-through for every group. It never reads `clipping`, which only `KraInput.cpp:757` sets. Only Normal-over is documented. PSD and Krita clip differently, so this starts with a design task.

## Scope

**In:**
- Clipping masks and group isolation (isolated vs pass-through) in the synthesized flatten, for PSD and KRA, each following its own application's rules.

**Out:**
- Blend modes beyond those M79 already supports.
- Layer effects (PSD lfx, Krita layer styles).

**Edge cases:**
- **Clipped layer whose base is hidden:** follows each app's rule (in Photoshop the clipped layer hides too).
- **Clipping inside an isolated group:** the base is the lowest layer of the run inside that group.
- **Stored composite present:** still used as-is; this only changes the synthesized path.

## Phase 635.1: Design

- [x] M635.P1.T1 — Specify PSD and Krita clipping and group isolation rules
  - files: read-only: `Engine/Nodes/IO/LayeredDocs/LayeredDocument.cpp`, `PsdInput.cpp`, `KraInput.cpp`; Krita and PSD format references online; design to `build/m635/flatten-design.md`
  - approach: write the composite algorithm for each format: how a clipping run composites onto its base, which group blend mode means isolated (PSD: any non-pass-through group; Krita: its passthrough flag), and how opacity applies inside versus outside an isolated group. Note where PSD and Krita differ. Read which flags the readers already parse, and which they would need to.
  - verify: the design gives the algorithm, the per-format differences, and the reader fields needed, and the PM confirms it with the user before P2
  - size: L

## Phase 635.2: Implement

- [x] M635.P2.T1 — Parse clipping and group pass-through flags in both readers
  - files: `Engine/Nodes/IO/LayeredDocs/PsdInput.cpp`, `KraInput.cpp`, `LayeredDocument.h` (layer model); `Tests/Native/NativeReadLayeredDocs_Test.cpp`, `NativeReadKra_Test.cpp`
  - approach: per the design, read PSD's clipping byte and group blend mode, and Krita's clipping and passthrough flags, into the layer model.
  - verify: reader tests assert the flags on new small fixtures in `Tests/fixtures/layered/` (≤256 px, one clipping run and one isolated group per format)
  - size: M
- [x] M635.P2.T2 — Composite clipping runs and isolated groups in flatten
  - files: `Engine/Nodes/IO/LayeredDocs/LayeredDocument.cpp` (`flatten` :562, the synthesis at :381); `Tests/Native/NativeReadLayeredDocs_Test.cpp`, `LayeredDocsSeam_Test.cpp`
  - approach: implement the design as a recursive flatten: an isolated group composites into its own buffer before blending onto its parent; a clipping run composites onto its base's alpha. Compare against each fixture's stored composite (saved by the app, then stripped for the synthesized test).
  - verify: flatten of each fixture matches its app-saved composite within 1/255 per channel
  - size: L

**Verification gate:** full build and ctest green; the fixtures' flattened results match the app composites; Xvfb screenshot of a ReadPSD flatten next to the stored composite sent to the user.
- 2026-12-21 — Design (consultant, opus; `.local/tmp/m635/flatten-design.md`): the PSD reader already reads the clipping flag and the flatten ignores it; the flatten draws every layer as plain over, so only Normal is supported and a PSD pass-through group equals an isolated one except for the per-child `opacity * groupOpacity`, which is wrong for overlapping children (and is Krita's pass-through rule exactly). The ORA and XCF readers share the flatten and keep today's behaviour. PSD group blend key comes from `lsct`/`lsdk` bytes 8-11; Krita needs `passthrough`, `channelflags` and `compositeop` on `grouplayer`. Fixtures available now: psd-tools `clipping-independent-no-shapes-flag1.psd` (MIT), Krita test data `group_layers.psd` (GPL), ag-psd `nested/src.psd` (MIT). Not covered by any corpus: P4 (PSD edge cases) and K1/K2 (inherit alpha, pass-through). P2 waits for the user's answers.
- 2026-12-21 — (user) Photoshop is the ground truth for PSD blending (P4). When a clipping group's base layer is hidden or skipped, the layers it clips are left out too. The Krita references (K1/K2) are open: Krita's GitHub source is reachable from here, no binary is.
- 2026-12-21 — (user) Krita references dropped for now; Photoshop is the only reference. Krita clipping and passthrough rules are still implemented from the design and covered by unit tests; reference renders from Krita are filed as a follow-up.
- 2026-12-21 — P2 in 0c05d33a68: group tree with per-format flatten rules, P1 to P3 app-saved fixtures with stripped copies (P2, group_layers.psd, looks Krita-written, so P4 is the real Photoshop check for pass-through), groups.kra, ten in-memory rule tests. Gate 1 (run in .local/tmp/cat-pm-M635-gate1.log) green: 1513 of 1513.
- 2026-12-22 — Review round 1 (Codex, PR #759): 7 fixed in 8ebcf6c42a, including dropping the ag-psd nested-groups fixture (its MIT licence excludes image files). GUI check fixed (2e9e24460f: the side-by-side Merge needed black edges and an unclipped viewer, per the approved edge policy). Gate 5 GUI m635_layered_flatten 101, m52_layer_stack 138; gate 6 (91643330d0) ctest 1513 of 1513.
- 2026-12-22 — User approved the side-by-side screenshots and asked to merge now; the Photoshop P4 fixture follows separately (the app-saved test picks up any PSD added to Tests/fixtures/layered/app-saved).
- 2026-12-23 — Merged to main as 78ba30274d (PR #759) after PR CI run 51052470469.
