# M1112 - Spherical Projection Convert

**Status:** stub (follow-up from M780 - Delegate Light Feature Parity, user 2026-12-26)

**Blocked on:** nothing external; waiting for a lane and an elaboration pass (projection list, filtering and the dome-panel entry point).

## Goal
A generic 2D node that converts an image between spherical projections — latlong (equirectangular), angular, mirrored ball, vertical-cross cube map and the other common layouts — with filtering and a choice of output size. Users convert a non-latlong environment map to latlong before feeding it to a dome light, since Storm and MoonRay read latlong only and Cycles adds only mirroredBall.

## Context
- M780 documents the dome texture-format limits per renderer rather than fixing them (user: in practice dome textures are latlong).
- The UsdLux `inputs:texture:format` conventions (orientation, axis) are the reference for each layout; the node must match them so a converted map lights identically to the original on a renderer that reads the original format.
- Consider whether the node should also be offered from USDLight's dome panel (convert button) — a design call for elaboration.

## Scope
- Out: automatic conversion inside the render path (the user decided against it).
