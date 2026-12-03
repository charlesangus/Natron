# LensFlare

LensFlare traces the ghosts of lights through a lens prescription and renders them as emitted light with alpha 0. It is a generator with the usual extent knobs and an optional Ghost Aperture input that feeds the ghost aperture's image layer.

Its knobs are on four pages: Controls (the extent), Lens (the lens, sensor size and f-stop), Raytracing (the trace settings and the debug controls) and Ghost (the ghost aperture, distance, vignette and resolution).

The node renders black with alpha 0 until the ghost engine and the lights are added.
