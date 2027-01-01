# M1029 - Monitor Profiles

Correct the viewers for the user's own monitor. Today the user picks the OCIO display that resembles the screen, and nothing reads the screen's profile. This milestone finds the profile on X11, or takes a file, and applies it as the last stage of the 2D viewer and the 3D viewport, using the display tail from M1028 - ICC Engine. It needs no F45 - Photo Library code.

*Picture* and *monitor* stay separate: the viewer's Display and View choose the picture being finished; the monitor profile only corrects how this screen shows it.

**Facts an implementer needs:**
- Qt 6.8 has no public API for a screen's profile. Its private one reads at most 32 KB and uses one profile for all screens.
- By convention the root window property `_ICC_PROFILE` holds the first monitor's profile and `_ICC_PROFILE_1`, `_ICC_PROFILE_2`... the others. Matching those numbers to RandR outputs is not reliable, so prefer colord where it answers.
- colord (system D-Bus): `GetDevicesByKind("display")` or `FindDeviceByProperty`, then the device's `Profiles`, then the profile's `Filename`; `Changed` signals. Match by the XRandR output name or EDID.
- Natron has no Wayland platform plug-in, so on a Wayland desktop it runs through XWayland, where the compositor may correct too.
- The 2D viewer converts in three places that must agree: the CPU path, the Vulkan 8-bit path (`ViewerGpuProcess`) and the GL float shader (`Gui/ViewerGLPrivate.cpp`). The 3D viewport builds its own processor (`Gui/SceneViewport.cpp`).

**From M1028 - ICC Engine (code 09609b366c):**
- `ViewerGpuProcess::_pipelines` never evicts, so every new monitor cube keeps its GPU textures. P2.T1 bounds the number of pipelines that carry a display tail.
- `Gui/SceneViewport.cpp` builds its own display pipeline and cannot take a `DisplayTail` yet. P2.T2 adds that.
- OCIO's ICC `FileTransform` maps XYZ D65 to device in the forward direction.

## Scope

**In:**
- Preferences: Monitor Profile (Automatic, Choose File, None) and Monitor Profile File.
- X11 property and colord discovery, following profile changes and the viewer moving between screens.
- Correction in the 2D viewer's three paths and the 3D viewport.
- A status in the viewer that says what is applied.

**Out:**
- Wayland colour management: X11 only (user, 2026-12-23).
- Creating profiles, measuring hardware, and loading calibration curves.
- Node previews, Library thumbnails and the rest of the interface: they stay uncorrected.
- Files: a monitor profile never changes an export or a render.
- A different chosen file per screen: Automatic is per screen; Choose File applies to every screen.

**Edge cases:**
- **No profile found:** the picture is bit-identical to today, and the viewer says "No monitor profile, assuming the screen matches" and the current display's name. Never silent.
- **Wayland session:** Automatic behaves as None and says that the desktop manages the monitor.
- **Hybrid or LUT monitor profile:** baked with lcms2, off the UI thread. The uncorrected picture stays until the cube is ready.
- **CMYK, printer-class or damaged profile:** ignored, with the reason in the status.
- **View with no known colour space (Raw, data) or an HDR display:** no correction, and the status says so.
- **Viewer gamma:** stays the last step, after the correction, as an inspection control.
- **Screen changed while rendering:** the frame is shown again through the new processor. Cached frames separate by processor, so nothing stale is shown.

**Assumptions:**
- Qt6 DBus is in the build image but not in `QT_COMPONENTS`; the bundle ships it only if the closure picks it up.
- No real monitor profile or colord session has been tested. The user's check happens at the Feature's UAT.

**Overlaps to check when claiming:** M735 - UV View Display, M739 - Look-Through Plate Background and M785 - Viewer Surface Snapping edit `Gui/SceneViewport`, M739 also `Engine/ViewerInstance`, and M785 also `Engine/Settings`. The regions look disjoint (the display transform and a new settings knob). M1017 - Viewer Process Node edits the same `ViewerInstance` display-processor and frame-key code, so don't run the two together.

## Phase 1029.1: Finding the profile

- [x] M1029.P1.T1 — Read the X11 profile property per screen
  - files: new Gui/MonitorProfileX11.{h,cpp}, Gui/CMakeLists.txt; new Tests/MonitorProfileX11_Test.cpp
  - approach:
    - Read the whole property through xcb in chunks until `bytes_after` is 0. Never cut it.
    - Watch the root window's `PropertyNotify` with a `QAbstractNativeEventFilter`, adding to the event mask Qt already set.
    - Map screens to property numbers by RandR monitor order. Put the mapping in a pure function.
    - Do the round trip outside paint events, and cache the bytes until a notification.
  - verify: ctest: the mapping function handles one, two and rearranged screens; under Xvfb, a property of 200 KB set on the root window is read back whole, and changing it notifies.
  - size: L

- [x] M1029.P1.T2 — Ask colord for a screen's profile
  - files: CMakeLists.txt (`DBus` in `QT_COMPONENTS`), Gui/CMakeLists.txt, new Gui/MonitorProfileColord.{h,cpp}, new Tests/MonitorProfileColord_Test.cpp
  - approach: Asynchronous QtDBus calls to the system bus only; no blocking call on the UI thread and a short timeout. Match a device by its XRandR name, then by EDID. Follow `Changed`. Without a bus, a service or a match, report "none" once and do not log repeatedly. Keep the matching a pure function over the returned properties.
  - verify: ctest: matching picks the right device from recorded property maps; with no system bus the query finishes with "none" and does not block; the packaged bundle contains `libQt6DBus` and passes `check-relocatable.sh`.
  - size: M

- [x] M1029.P1.T3 — Preferences and the resolved monitor profile
  - files: Engine/Settings.{h,cpp} (`initializeKnobsColorManagement` ~832), new Gui/MonitorProfileManager.{h,cpp}, Tests (a settings case in the suite that covers Settings knobs)
  - approach:
    - Knobs on the Color Management page: `monitorProfile` ("Monitor Profile": Automatic, Choose File, None; default Automatic) and `monitorProfileFile` ("Monitor Profile File", enabled by Choose File).
    - The manager resolves, for a screen: the chosen file, else colord, else the X11 property, else none. It returns an `IccProfile` and a status text, and emits a signal per screen when either changes.
    - Watch a chosen file only through an explicit reload or a restart, as elsewhere in the application. Key by content.
    - Matrix profiles become an OCIO `FileTransform` on a copy in the cache folder named by its hash, so OCIO's path-based caches cannot go stale. LUT and hybrid ones go to `IccBakeService`.
  - verify: ctest: each mode resolves as listed, including the Wayland and no-profile cases; replacing the chosen file's content and reloading changes the resulting tail key.
  - size: M

## Phase 1029.2: Applying it

- [x] M1029.P2.T1 — Correct the 2D viewer in all three paths
  - files: Engine/ViewerInstance.{h,cpp} (`getDisplayProcessor` ~8199, `setupMinimalUpdateViewerParams` ~4029), Gui/ViewerGLPrivate.cpp (`getDisplayProcessor` ~973), Gui/ViewerGL.cpp (the shader precompile key ~2095), Gui/ViewerTab.cpp; Tests/ViewerDisplayTransform_Test.cpp, Tests/Native/ViewerGpuProcess_Test.cpp
  - approach:
    - `ViewerInstance` holds the current `DisplayTail`, set from the GUI and read under `viewerParamsMutex`. All three paths take the processor from that one function. `ViewerGL`'s copy of the code goes away.
    - The precompile key includes the tail's key.
    - `ViewerGL` follows its window's `screenChanged` and the manager's signal, then sets the tail: a redraw for float textures, a re-render of the viewer process for 8-bit ones, and never a re-render of the graph.
    - The picker, pixel info and exports keep reading the names from `getResolvedDisplayTransform`, not the tail.
  - verify: ctest: with a synthetic monitor profile the CPU and Vulkan 8-bit results agree within one code value and match a direct lcms2 calculation within the cube tolerance; the frame key changes with the profile's content; with no profile the pixels are bit-identical to before.
  - size: L

- [x] M1029.P2.T2 — Correct the 3D viewport
  - files: Gui/SceneViewport.{h,cpp} (`displayProcessor` ~475, `setDisplayTransform` ~8763), Gui/ViewerTab.cpp (where it fills the transform), Tests/SceneViewport_Test.cpp
  - approach: `DisplayTransform` carries the ready `DisplayProcessorPtr` from `ProjectColorManagement`. Delete the viewport's own pipeline builder. The viewport background goes through the same processor. Keep gain and gamma as uniforms.
  - verify: ctest SceneViewport_Test: the existing display cases are unchanged with no profile; with a synthetic profile the drawn colour equals the 2D viewer's for the same scene value within the existing tolerance.
  - size: M

- [x] M1029.P2.T3 — Say what the monitor correction is doing
  - files: Gui/ViewerTab*.cpp (the display menu's tooltip and the info row), Gui/InfoViewerWidget.{h,cpp}; new Tests/gui/monitor_profile.py
  - approach:
    - Show a short monitor status in the info row, with the profile's name, its source and any warning in the tooltip. The row must still fit 1920x1080 at scale 1 with two inputs shown.
    - The GUI script sets `_ICC_PROFILE` on the Xvfb root window with Python's `ctypes` and libX11, because the test image has no `xprop`. It builds the profile bytes through a small test-only binding or a file written by a ctest helper.
  - verify: Tests/gui/monitor_profile.py: with no property the status says no profile; setting it changes the drawn pixel and the status in the 2D viewer and the 3D viewport without a restart; choosing None restores the first pixel exactly; the UI thread never stalls over 100 ms while a LUT profile bakes.
  - size: M

- [x] M1029.P2.T4 — User documentation
  - files: new docs/user/content/colour-management.md; docs/cache-invalidation/viewer-and-timeline.md
  - approach: Explain picture against monitor, the three modes, how to check for a profile with `xprop -root _ICC_PROFILE | head -c 200`, what to do on a monitor calibrated in its own hardware (None, and pick that display), and the Wayland limit. Name no other application.
  - verify: the page matches the knob labels; the doc checkers pass.
  - size: M

**Verification gate:** full ctest green, including the new monitor-profile tests, ViewerDisplayTransform_Test, ViewerGpuProcess_Test and SceneViewport_Test; remote GUI gate with `--gui "Tests/gui/monitor_profile.py Tests/gui/scene_viewer_display.py Tests/gui/m511_viewer_toolbar_fit.py"`. Screenshots and the check on the user's real monitor are collected for the F64 - Display Rendering And Print UAT.

## Decisions

- 2026-12-23 — X11 only for now; Automatic, Choose File or None (user; `DECISIONS/2026-12-23-photo-print-colour-management-report.md`).
- 2026-12-23 — The no-profile message names the current display instead of saying sRGB: with no profile, Natron assumes the screen matches the chosen OCIO display, whichever it is (planner).
- 2026-12-24 — **The user's own monitor doesn't matter (user):** design for the general case; don't ask for their profile or calibration target.
- 2026-12-31 — Phase 1029.1 done (3137c6bfa7, milestone/m1029-monitor-profiles): Gui sources are globbed, so no source-list entry; the settings case sits in MonitorProfileManager_Test (GuiTests); the X11 test opens its own connection to the ctest Xvfb display because GuiTests runs offscreen. libQt6DBus is already bundled through libQt6Gui.
- 2026-12-31 — Phase 1029.2 done (1e60efffe3): a Display Encoded viewer process output counts as encoded for the viewer's own Display and View and gets only the monitor tail (`ProjectColorManagement::getDisplayEncodedProcessor`); when the tail can't apply (data, unknown, HDR view) the status reads "Monitor: not applied". The HDR refusal sits in the shared `appendViewToXyzD65`, so print-proof tails refuse HDR views too. docs/user/content/ was created.
- 2026-12-31 — Review round 1 (Claude opus, PR #920): 13 findings, 11 fixed in 98421ae3a7, 2 declined (Display Encoded refuses the same way in 2D and 3D; the remaining UI-thread work is small and once per profile). The X11 suite now fails without a display (`NATRON_TEST_REQUIRE_X11`).
- 2026-12-31 — Gate 2 fixes (ed9c37fe3a): the viewer builds the monitor tail's processors (CPU and GPU) in the background and hands the tail over once they are cached, keeping the previous picture until then; the status label sizes to its text up to "Monitor: not applied", so only profile names are elided. m511's script failure was stale since F51's toolbar rework, not M1029; the HDR test now resolves shared views' `<USE_DISPLAY_NAME>` as the code does (PM).
- 2027-01-01 — Gate 3: ctest green, UI-stall fix confirmed (36 ms). The None check now compares a 129x65 block mean: the 8-bit viewer's per-row random dither makes a single pixel flip a code value between renders (e0ba98d9cf, script only) (PM).
- 2027-01-01 — Merged into the F64 branch: PR #920 as 80dfe38c5d (PR CI 53170970629 green).
