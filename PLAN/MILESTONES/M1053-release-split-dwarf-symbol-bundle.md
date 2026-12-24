# M1053 - Release Split-DWARF Symbol Bundle

**Goal:** A release `--debug-symbols` bundle (and the nightly/release symbol artifacts) resolves crash frames to source lines again now that RelWithDebInfo builds use split DWARF (M916 - Tests Link Runner OOM).

Stub: elaborate at claim. Follow-up split out of M916 at the user's request (2026-12-24) so the OOM fix could ship.

## Context
- M916 applies `-gsplit-dwarf -ggnu-pubnames -gz` + mold `--gdb-index` to RelWithDebInfo. The line tables and skeleton units stay in the binary; the full DWARF is in `.dwo` files.
- Today `tools/release/stage-bundle.sh` makes the symbol file with `objcopy --only-keep-debug --strip-debug`, which drops the skeletons and line tables, so the bundle resolves function names via gdb but not source lines. No `.dwp` is produced: the image's llvm-dwp has no zlib, cannot read the `-gz` binary, finds no .dwo references and exits 0.
- A tested-in-design fix exists as dd874037b3 (reverted on M916's branch as dc0b58ec7a before merge, never run on CI): keep the debug sections in split binaries' symbol files, decompress .dwo copies with `objcopy --decompress-debug-sections`, run `llvm-dwp -o <build-id>.debug.dwp` without `-e`, print every failure. Start from it.
- Verify with a release `--debug-symbols` gate: package log shows `dwp:` lines per split binary; the tarball holds `.debug.dwp` files; gdb resolves a Natron frame to file:line from the bundle alone. Watch the 4 GB llvm-dwp index limit and the artifact size.

## Decisions
