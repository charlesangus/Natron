# M1233 - Core Profile GL Refusal Works

**Goal:** the GUI refuses an OpenGL core-profile context at startup with its explanatory message, the same way it already refuses an old compatibility context.

**Context:** `Tests/gui/run-gl-refusal-test.sh` with `GL_REFUSAL_PROFILE=core` (it sets `NATRON_GUI_GL_REQUEST_PROFILE=core`) fails on the F60 - 3D Viewer Performance Follow-ups base (checked 2027-01-02 on an AppImage from that base under Xvfb/llvmpipe): Natron exits 1 without the refusal message and a startup script runs, so the check in `Gui/GuiGLRequirements.cpp` lets the core context through or the exit comes from somewhere else. The default case (2.1 via `MESA_GL_VERSION_OVERRIDE`) refuses correctly. Found while gating M1225 - Viewer Survives Oversized Storm Draws. Note also that the remote gate's `--gui` runs every script through `run-gui-test.sh`, so `gl_context_refusal.py` can only be checked through its wrapper; making the wrapper reachable from a gate is part of this.

Stub: elaborate before starting.
