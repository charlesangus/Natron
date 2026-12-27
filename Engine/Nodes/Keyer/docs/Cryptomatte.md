# Cryptomatte

Cryptomatte keys objects out of the Cryptomatte ID layers of its Source. The
Source's metadata describes each layer set under
`exr/cryptomatte/<key>/{name,hash,conversion,manifest,manif_file}`. The set
named `CryptoObject` is read from the layers `CryptoObject00`,
`CryptoObject01` and so on. Each layer holds two ranks, as ID and coverage
pairs (`id0`, `cov0`, `id1`, `cov1`).

- Inputs: Source, and Mask (the host mask, optional).
- Layer chooses among the sets that the Source's metadata lists. The menu
  follows the Source as it changes. Switching sets keeps the Matte List text.
- Matte List takes comma-separated entries. An entry can be a manifest name,
  a pattern over the manifest names (`*` for any run of characters, `?` for
  one character, case sensitive), or an ID written `<0x...>`.
- Pick and Remove are viewer pickers. Picking an object adds its manifest name,
  or its `<0x...>` ID if the manifest does not name it, and removing deletes
  the entries that name it. Single Selection makes a pick replace the list.
  Patterns are never removed by a pick.
- The matte is the sum of the coverages of the pixel's ranks whose ID is
  listed. It is not clamped, so overlapping coverage can exceed 1.
- Output Channel chooses the channel the matte is written to (alpha by default).
  The other channels are the Source's. Matte Only writes the matte to red,
  green and blue as well.
- Preview Mode colours every rank by its ID's standard colour (from the
  mantissa of the ID's float), weighted by its coverage. It adds the matte
  to red and green, so the keyed objects show yellow. The matte is still
  written to Output To.
- Mask and Mix blend the result against the Source.
- The ID layers are never rendered at a reduced scale: a filtered ID names no
  object.

Messages:

- No layer set in the Source's metadata is an error: no Cryptomatte layers
  found. So is a set whose hash or conversion is not MurmurHash3_32 with
  uint32_to_float32, and a set whose rank layers are missing.
- A set without a manifest is a warning. Names and patterns key nothing, while
  `<0x...>` entries still key.

Tolerance:

| Node (ID) | Class | Test constant | Notes |
|---|---|---|---|
| Cryptomatte | arithmetic | `ParityTolerance::arithmetic()` | the matte is a sum of coverages, the preview a coverage-weighted sum |

The GPU holds the CPU's class, arithmetic, with and without the preview and
with Matte Only. The device compares the IDs bit for bit against the same
sorted list, and it sums the ranks in the same order. The preview colour is
built from the ID's bits rather than with `frexp`, so both sides compute it
exactly. Only the order of rounding in the products and sums can differ.

The GPU takes up to four rank layers and up to 16352 listed IDs (the 64 KiB
parameter block). A set with more falls back to the CPU.
