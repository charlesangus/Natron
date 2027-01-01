# M1218 - Shader View Cancel And Readout

Blocked on: elaboration into tasks.

## Goal

Give the shader view's interactive renders the same controls as USDRender's viewer renders. Esc should cancel them, the status and memory readout should show next to the sample count, and Pause should hold them.

## Context

M810 - MoonRay Startup Stall Bound removed the stall and no-progress timeouts from interactive renders, because the user can cancel them with Esc. Its Esc cancel, live readout (`USDRender::liveRenderStatus`, `Engine/RefinementReadout`) and refine hold only cover USDRender. `ShaderViewRender` (`Engine/Nodes/Scene/Shaders/ShaderView.cpp`, from F67 - Material Editing) also makes interactive Cycles and MoonRay requests. So a stalled interactive MoonRay session in the shader view has no timeout and can't be cancelled with Esc; only an edit or an abort ends it.

Found while merging main into feature/f55-moonray-fixes after M810 merged, 2027-01-01.
