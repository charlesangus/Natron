# ODT GamutConvert

Tolerance:

| Node (ID) | Class | Test constant | Notes |
|---|---|---|---|
| ODT GamutConvert (ODTGamutConvert), against the DCTL | arithmetic, scaled | `kGamutTolerance` (`ParityTolerance::make(1e-6, 2e-6)`) | the DCTLs build their matrices in float, off the library's double matrices by up to 1.7e-6, so both outputs are divided by max(1, largest input magnitude) first (`Tests/Dctl/NativeODTConvertParity_Test.cpp`) |
| ODT GamutConvert, against the library | exact | `ParityTolerance::exact()` | the menu entries without a DCTL entry and Bradford, which no DCTL computes |
| ODT GamutConvert, render against the library | arithmetic | `ParityTolerance::arithmetic()` | `Tests/Native/NativeODTGamutConvert_Test.cpp` |
| ODT GamutConvert, GPU against CPU | arithmetic | `kGamutGpuTolerance` (`ParityTolerance::arithmetic().flushing()`) | `colormatrix_wrapped` sums in the CPU's order without fusing; a device may flush subnormals (`Tests/Native/NativeODTConvertGpu_Test.cpp`) |

## Source

A port of `utilities/GamutConvert.dctl` and `utilities/GamutConvertFull.dctl` from
open-display-transform by Jed Smith, <https://github.com/jedypod/open-display-transform>, at
`d6e81ea69be2bea68ad93fc08bf4b711d1460395`, GPL-3.0. The vendored copies and their record are in
`Tests/Dctl/upstream/open-display-transform/`. The matrices come from `CameraColour`
(`Engine/Nodes/Color/CameraColour.h`).

## One node for both DCTLs

- **Chromatic Adaptation** picks the DCTL. CAT02, the default, is GamutConvertFull. None is
  GamutConvert, whose fixed matrices convert through D65 XYZ: gamuts whose white is not D65 are
  CAT02-adapted to D65 there, and no further adaptation is made between the two sides.
  Bradford is in GamutConvertFull's `cat()` but not in its menu.
- **The menu is the union of both menus,** in GamutConvertFull's order, with Fujifilm F-GamutC
  from GamutConvert after Panasonic V-Gamut.
- **Appended gamuts.** Canon Cinema Gamut (`cgamut`), DJI D-Gamut (`dgamut`), GoPro Protune
  Native (`protune`), Adobe RGB, P3D60 and P3DCI follow the shared entries. GamutConvertFull
  defines their chromaticities but leaves them out of its menu. They have no DCTL entry to compare
  with, so they are checked against the library only. `bdgamut` stays out: its chromaticities
  match no published gamut.
- **Invert** is offered with every adaptation. GamutConvert's own `invert` is commented out.

## Deviations and edge cases

- **In equals Out** passes the image through, with Invert on as well, as upstream does.
- **XYZ to XYZ D65 and back** is an identity. GamutConvertFull reads an uninitialised `chr` for
  this pair (`GamutConvertFull.dctl:244-247`), so the parity tests leave it out.
- **XYZ D65 with None** is the same as XYZ: under None both XYZ entries are GamutConvert's D65 XYZ.
- **RGB only.** Alpha, and 1- and 2-channel images, pass through. The project's working space is
  ignored, as upstream ignores it.
- NaN and infinity pass through the arithmetic unchanged.

## Params to knobs

| Upstream | Param | Upstream default | Knob | Notes |
|---|---|---|---|---|
| `GamutConvert.dctl:6` | `ig` "in gamut" | i_xyz (XYZ) | `inGamut` "In Gamut", default XYZ | Chromatic Adaptation None |
| `GamutConvert.dctl:7` | `og` "out gamut" | o_xyz (XYZ) | `outGamut` "Out Gamut", default XYZ | Chromatic Adaptation None |
| `GamutConvert.dctl:8` | `invert` "invert" | off | `invert` "Invert", default off | commented out upstream; the knob is offered with every adaptation |
| `GamutConvertFull.dctl:11` | `ig` "in gamut" | i_xyz (XYZ) | `inGamut` "In Gamut", default XYZ | Chromatic Adaptation CAT02 |
| `GamutConvertFull.dctl:12` | `invert` "invert" | off | `invert` "Invert", default off | Chromatic Adaptation CAT02 |
| `GamutConvertFull.dctl:13` | `og` "out gamut" | o_xyz (XYZ) | `outGamut` "Out Gamut", default XYZ | Chromatic Adaptation CAT02 |

The new `chromaticAdaptation` "Chromatic Adaptation" knob defaults to CAT02.

| DCTL menu | Entry | Upstream label | Option (id) |
|---|---|---|---|
| `GamutConvert.dctl` `ig` | `i_xyz` | XYZ | XYZ (`xyz`) |
| `GamutConvert.dctl` `ig` | `i_ap0` | ACES 2065-1 | ACES 2065-1 (`ap0`) |
| `GamutConvert.dctl` `ig` | `i_ap1` | ACEScg | ACEScg (`ap1`) |
| `GamutConvert.dctl` `ig` | `i_p3d65` | P3D65 | P3D65 (`p3d65`) |
| `GamutConvert.dctl` `ig` | `i_rec2020` | Rec.2020 | Rec.2020 (`rec2020`) |
| `GamutConvert.dctl` `ig` | `i_rec709` | Rec.709 | Rec.709 (`rec709`) |
| `GamutConvert.dctl` `ig` | `i_awg3` | Arri Wide Gamut 3 | Arri Wide Gamut 3 (`awg3`) |
| `GamutConvert.dctl` `ig` | `i_awg4` | Arri Wide Gamut 4 | Arri Wide Gamut 4 (`awg4`) |
| `GamutConvert.dctl` `ig` | `i_rwg` | Red Wide Gamut RGB | Red Wide Gamut RGB (`rwg`) |
| `GamutConvert.dctl` `ig` | `i_sgamut3` | Sony SGamut3 | Sony SGamut3 (`sgamut3`) |
| `GamutConvert.dctl` `ig` | `i_sgamut3cine` | Sony SGamut3Cine | Sony SGamut3Cine (`sgamut3cine`) |
| `GamutConvert.dctl` `ig` | `i_vgamut` | Panasonic V-Gamut | Panasonic V-Gamut (`vgamut`) |
| `GamutConvert.dctl` `ig` | `i_fgamutc` | Fujifilm F-GamutC | Fujifilm F-GamutC (`fgamutc`) |
| `GamutConvert.dctl` `ig` | `i_bmdwg` | Blackmagic Wide Gamut | Blackmagic Wide Gamut (`bmdwg`) |
| `GamutConvert.dctl` `ig` | `i_egamut` | Filmlight E-Gamut | Filmlight E-Gamut (`egamut`) |
| `GamutConvert.dctl` `ig` | `i_egamut2` | Filmlight E-Gamut2 | Filmlight E-Gamut2 (`egamut2`) |
| `GamutConvert.dctl` `ig` | `i_davinciwg` | DaVinci Wide Gamut | DaVinci Wide Gamut (`davinciwg`) |
| `GamutConvert.dctl` `og` | `o_xyz` | XYZ | XYZ (`xyz`) |
| `GamutConvert.dctl` `og` | `o_ap0` | ACES 2065-1 | ACES 2065-1 (`ap0`) |
| `GamutConvert.dctl` `og` | `o_ap1` | ACEScg | ACEScg (`ap1`) |
| `GamutConvert.dctl` `og` | `o_p3d65` | P3D65 | P3D65 (`p3d65`) |
| `GamutConvert.dctl` `og` | `o_rec2020` | Rec.2020 | Rec.2020 (`rec2020`) |
| `GamutConvert.dctl` `og` | `o_rec709` | Rec.709 | Rec.709 (`rec709`) |
| `GamutConvert.dctl` `og` | `o_awg3` | Arri Wide Gamut 3 | Arri Wide Gamut 3 (`awg3`) |
| `GamutConvert.dctl` `og` | `o_awg4` | Arri Wide Gamut 4 | Arri Wide Gamut 4 (`awg4`) |
| `GamutConvert.dctl` `og` | `o_rwg` | Red Wide Gamut RGB | Red Wide Gamut RGB (`rwg`) |
| `GamutConvert.dctl` `og` | `o_sgamut3` | Sony SGamut3 | Sony SGamut3 (`sgamut3`) |
| `GamutConvert.dctl` `og` | `o_sgamut3cine` | SGamut3Cine | Sony SGamut3Cine (`sgamut3cine`) |
| `GamutConvert.dctl` `og` | `o_vgamut` | Panasonic V-Gamut | Panasonic V-Gamut (`vgamut`) |
| `GamutConvert.dctl` `og` | `o_fgamutc` | Fujifilm F-GamutC | Fujifilm F-GamutC (`fgamutc`) |
| `GamutConvert.dctl` `og` | `o_bmdwg` | Blackmagic Wide Gamut | Blackmagic Wide Gamut (`bmdwg`) |
| `GamutConvert.dctl` `og` | `o_egamut` | Filmlight E-Gamut | Filmlight E-Gamut (`egamut`) |
| `GamutConvert.dctl` `og` | `o_egamut2` | Filmlight E-Gamut2 | Filmlight E-Gamut2 (`egamut2`) |
| `GamutConvert.dctl` `og` | `o_davinciwg` | DaVinci Wide Gamut | DaVinci Wide Gamut (`davinciwg`) |
| `GamutConvertFull.dctl` `ig` | `i_xyz` | XYZ | XYZ (`xyz`) |
| `GamutConvertFull.dctl` `ig` | `i_xyz_d65` | XYZ D65 | XYZ D65 (`xyz_d65`) |
| `GamutConvertFull.dctl` `ig` | `i_ap0` | ACES 2065-1 | ACES 2065-1 (`ap0`) |
| `GamutConvertFull.dctl` `ig` | `i_ap1` | ACEScg | ACEScg (`ap1`) |
| `GamutConvertFull.dctl` `ig` | `i_p3d65` | P3D65 | P3D65 (`p3d65`) |
| `GamutConvertFull.dctl` `ig` | `i_rec2020` | Rec.2020 | Rec.2020 (`rec2020`) |
| `GamutConvertFull.dctl` `ig` | `i_rec709` | Rec.709 | Rec.709 (`rec709`) |
| `GamutConvertFull.dctl` `ig` | `i_awg3` | Arri Wide Gamut 3 | Arri Wide Gamut 3 (`awg3`) |
| `GamutConvertFull.dctl` `ig` | `i_awg4` | Arri Wide Gamut 4 | Arri Wide Gamut 4 (`awg4`) |
| `GamutConvertFull.dctl` `ig` | `i_rwg` | Red Wide Gamut RGB | Red Wide Gamut RGB (`rwg`) |
| `GamutConvertFull.dctl` `ig` | `i_sgamut3` | Sony SGamut3 | Sony SGamut3 (`sgamut3`) |
| `GamutConvertFull.dctl` `ig` | `i_sgamut3cine` | Sony SGamut3Cine | Sony SGamut3Cine (`sgamut3cine`) |
| `GamutConvertFull.dctl` `ig` | `i_vgamut` | Panasonic V-Gamut | Panasonic V-Gamut (`vgamut`) |
| `GamutConvertFull.dctl` `ig` | `i_bmdwg` | Blackmagic Wide Gamut | Blackmagic Wide Gamut (`bmdwg`) |
| `GamutConvertFull.dctl` `ig` | `i_egamut` | Filmlight E-Gamut | Filmlight E-Gamut (`egamut`) |
| `GamutConvertFull.dctl` `ig` | `i_egamut2` | Filmlight E-Gamut2 | Filmlight E-Gamut2 (`egamut2`) |
| `GamutConvertFull.dctl` `ig` | `i_davinciwg` | DaVinci Wide Gamut | DaVinci Wide Gamut (`davinciwg`) |
| `GamutConvertFull.dctl` `og` | `o_xyz` | XYZ | XYZ (`xyz`) |
| `GamutConvertFull.dctl` `og` | `o_xyz_d65` | XYZ D65 | XYZ D65 (`xyz_d65`) |
| `GamutConvertFull.dctl` `og` | `o_ap0` | ACES 2065-1 | ACES 2065-1 (`ap0`) |
| `GamutConvertFull.dctl` `og` | `o_ap1` | ACEScg | ACEScg (`ap1`) |
| `GamutConvertFull.dctl` `og` | `o_p3d65` | P3D65 | P3D65 (`p3d65`) |
| `GamutConvertFull.dctl` `og` | `o_rec2020` | Rec.2020 | Rec.2020 (`rec2020`) |
| `GamutConvertFull.dctl` `og` | `o_rec709` | Rec.709 | Rec.709 (`rec709`) |
| `GamutConvertFull.dctl` `og` | `o_awg3` | Arri Wide Gamut 3 | Arri Wide Gamut 3 (`awg3`) |
| `GamutConvertFull.dctl` `og` | `o_awg4` | Arri Wide Gamut 4 | Arri Wide Gamut 4 (`awg4`) |
| `GamutConvertFull.dctl` `og` | `o_rwg` | Red Wide Gamut RGB | Red Wide Gamut RGB (`rwg`) |
| `GamutConvertFull.dctl` `og` | `o_sgamut3` | Sony SGamut3 | Sony SGamut3 (`sgamut3`) |
| `GamutConvertFull.dctl` `og` | `o_sgamut3cine` | SGamut3Cine | Sony SGamut3Cine (`sgamut3cine`) |
| `GamutConvertFull.dctl` `og` | `o_vgamut` | Panasonic V-Gamut | Panasonic V-Gamut (`vgamut`) |
| `GamutConvertFull.dctl` `og` | `o_bmdwg` | Blackmagic Wide Gamut | Blackmagic Wide Gamut (`bmdwg`) |
| `GamutConvertFull.dctl` `og` | `o_egamut` | Filmlight E-Gamut | Filmlight E-Gamut (`egamut`) |
| `GamutConvertFull.dctl` `og` | `o_egamut2` | Filmlight E-Gamut2 | Filmlight E-Gamut2 (`egamut2`) |
| `GamutConvertFull.dctl` `og` | `o_davinciwg` | DaVinci Wide Gamut | DaVinci Wide Gamut (`davinciwg`) |
