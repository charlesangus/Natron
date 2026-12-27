# M1134 - Faster Stills Thumbnails

**Status:** stub (follow-up from M1130 - Stills Thumbnail Job Load And Lifetime)

**Goal:** Stills thumbnails render quickly and with little memory.

**Context:** the worker renders each take's whole graph at full resolution and downscales after the output (`Engine/Photo/RenderOutputAttach.cpp` ~428-463), so raw nodes never take their render-scale path (`Engine/Nodes/Raw/RawDemosaic.cpp` ~276-283). Render the writer at the largest mipmap level whose long edge still covers the thumbnail size, with zoomed-out demosaic set to Fast in the child (needs a check that writers can render at a mipmap level). Also: `onPreempt` kills the child, so each preemption pays a full Natron boot again; keeping the background render running needs a policy call on whether a visible request must take over at once (a cancel message to the child).
