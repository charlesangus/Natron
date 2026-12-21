# M975 - Render Settings Camera Re-Render

> Stub — elaborate into phases/tasks before starting (PLAN-FORMAT.md §5).

A camera choice on USDRenderSettings, explicit or automatic, must invalidate the downstream render. Found in M628 - Texture Budget For Small Devices (`Tests/gui/m628_textured_viewer.py`).

Reproduction: USDCard + USDCamera + USDLight → USDMerge → USDRenderSettings → USDRender → Viewer. The first render runs before the stage offers a camera and shows "The render settings prim at /Render/rendersettings names no camera to render through." The Camera menu then fills and the node selects /Cam, but no render is triggered, so the viewer keeps the stale error until something upstream changes. Setting the camera explicitly by option string behaves the same.

Blocked on: nothing known; the invalidation path from the Camera knob has not been investigated.

Acceptance sketch:
- An automatic camera selection re-renders the viewer with no further edit.
- An explicit camera choice does too.
- The camera-translate nudge is gone from `Tests/gui/m628_textured_viewer.py`, and the script passes.
