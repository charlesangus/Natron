# ICC cubes and display processors with a tail

Paths are relative to `Engine/` unless stated. The design is in
[../design/icc-engine.md](../design/icc-engine.md).

## Caches

| Cache | Owner | Lifetime |
| --- | --- | --- |
| Finished cubes | `IccBakeService::State::cache`, Icc/IccBakeService.cpp | In memory, least recently used, 64 MiB (`kDefaultCacheBytes`); gone at `shutdown()` |
| Bakes in flight | `IccBakeService::State::jobs`, same file | One per key until it ends or its last waiting client leaves |
| Display processors with a tail | `ProjectColorManagement::_displayTailLru`, ProjectColorManagement.cpp | `kDisplayTailCacheCapacity` (8) entries; cleared by a config load and by `reloadFile()` |
| Files inspected for `OCIOFileTransform` | `iccInspections`, Nodes/OCIO/OCIOFileTransform.cpp | Process; cleared by the node's Reload |

## Key

| Cache | Key | Identifies the description | Identifies the content |
| --- | --- | --- | --- |
| Finished cubes, bakes in flight | `IccCube::key()`: SHA-256 of format version, content, input profile hash, grid size, and per content the profiles' hashes, intents, effective black point compensation, simulation or distance scale (Icc/IccCube.cpp) | yes | yes: profiles enter by content hash, not path |
| Display processors with a tail | plain key (source, display, view, look), the unit separator, and `DisplayTail::key()`, a SHA-256 of the input encoding and the stages' keys | yes | yes |
| Inspected files | the path OpenColorIO finds for the name, and the content hash of a file inside a config archive; for a file on disk, size and modification time are compared on a hit | path | a replaced file is read again when its size or time differs; Reload clears all |

Two things keep OpenColorIO's own caches out of these keys:

- OpenColorIO's per-config processor cache is keyed on a transform's printed text. For an in-memory
  3D table that is its size and per-channel minimum and maximum, so two cubes of one size and
  range collide. Tail processors are built on a copy of the config with `PROCESSOR_CACHE_OFF`
  (`_uncachedConfig`, made when the config loads), and the tail's content key is part of the key
  above. `getTransformProcessor` is never given a transform that holds a cube.
- OpenColorIO keeps the result of a profile file replaced at the same path, even in a newly loaded
  config, and `reloadFile()` does not clear it for a path-keyed entry. Nothing here is keyed on a
  profile's path except the node's inspection cache above.

## Known limits

- **The render hash follows the file knob's own path.** It holds the size and time of the file at
  that path. A name that only the config's search path or a context variable turns into a file is
  hashed as a missing file, so replacing the file that is found does not change the hash.
- **Pipelines of the GPU path are not evicted when a tail changes.** A processor with a tail
  gives a new shader description, which compiles to a new entry of the pipeline cache described in
  [gpu.md](gpu.md). The entries of tails no longer in use stay until the cache is cleared. They are
  keyed by source, so they cannot return a wrong result.
- **The 3D viewport takes no tail.** Only the tail overload of `getDisplayProcessor` applies one,
  and nothing in the viewers calls it yet.
- **An HDR view is not refused.** The tail limits the view's colours to 0-1 before a cube, so values
  above 1 clip without an error.
