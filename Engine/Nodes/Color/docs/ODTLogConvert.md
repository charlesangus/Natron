# ODT LogConvert

Tolerance:

| Node (ID) | Class | Test constant | Notes |
|---|---|---|---|
| ODT LogConvert (ODTLogConvert), against the DCTL | arithmetic | `kCurveTolerance` (`ParityTolerance::arithmetic()`) | every curve both ways, float libm on both sides; ACEScc's fixed domains are left out (`Tests/Dctl/NativeODTConvertParity_Test.cpp`) |
| ODT LogConvert, render against the library | arithmetic | `ParityTolerance::arithmetic()` | `Tests/Native/NativeODTLogConvert_Test.cpp` |
| ODT LogConvert, GPU against CPU | transcendental | `kLogGpuTolerance` (`ParityTolerance::transcendental().flushing()`) | the device's log2, exp2 and pow are within a few ulp, and log10 and exp10 are built from them; a device may flush subnormals (`Tests/Native/NativeODTConvertGpu_Test.cpp`) |
| `cameracolour` Slang module, curves against the CPU | transcendental | `kCurveGpuTolerance` (`ParityTolerance::transcendental().flushing()`) | `Tests/Native/CameraColourGpu_Test.cpp` |

## Source

A port of `utilities/LogConvert.dctl` from open-display-transform by Jed Smith,
<https://github.com/jedypod/open-display-transform>, at `d6e81ea69be2bea68ad93fc08bf4b711d1460395`, GPL-3.0. The vendored copy and its
record are in `Tests/Dctl/upstream/open-display-transform/`. The curves come from `CameraColour`
(`Engine/Nodes/Color/CameraColour.h`); each option's tooltip names its published source.

Invert off encodes linear to log; on decodes log to linear.

## Deviations and edge cases

- **ACEScc follows S-2014-003.** Upstream encodes x ≤ 0 through `_log2f(-16.0f)`, a NaN
  (`LogConvert.dctl:20`); the node returns (−16 + 9.72) / 17.52. Upstream decodes codes at
  or above (log2(65504) + 9.72) / 17.52 to the code itself; the node returns 65504. Both domains
  are checked against the specification instead of the DCTL.
- **Arri LogC4 decode** compares against `t` rather than 0 at its cut (`LogConvert.dctl:79`), as
  upstream does.
- **NaN domains,** as upstream: Nikon NLog where x + d < 0 (a cube root of a negative),
  GoPro ProTune below −1/112, and Kodak Cineon below −off / (1 − off).
- **RGB only.** Alpha, and 1- and 2-channel images, pass through. NaN and infinity pass through
  the arithmetic unchanged.

## Params to knobs

| Upstream | Param | Upstream default | Knob | Notes |
|---|---|---|---|---|
| `LogConvert.dctl:7` | `curve` "curve" | acescc (ACEScc) | `curve` "Curve", default ACEScc | |
| `LogConvert.dctl:8` | `invert` "invert" | off | `invert` "Invert", default off | off encodes, on decodes |

| Entry | Upstream label | Option (id) |
|---|---|---|
| `acescc` | ACEScc | ACEScc (`acescc`) |
| `acescct` | ACEScct | ACEScct (`acescct`) |
| `arri_logc3` | Arri LogC3 | Arri LogC3 (`arri_logc3`) |
| `arri_logc4` | Arri LogC4 | Arri LogC4 (`arri_logc4`) |
| `blackmagic_filmgen5` | Blackmagic Film Gen5 | Blackmagic Film Gen5 (`blackmagic_filmgen5`) |
| `canon_clog2` | Canon CLog2 | Canon CLog2 (`canon_clog2`) |
| `canon_clog3` | Canon CLog3 | Canon CLog3 (`canon_clog3`) |
| `dji_dlog` | DJI DLog | DJI DLog (`dji_dlog`) |
| `fujifilm_flog` | Fujifilm FLog | Fujifilm FLog (`fujifilm_flog`) |
| `fujifilm_flog2` | Fujifilm FLog2 | Fujifilm FLog2 (`fujifilm_flog2`) |
| `gopro_protune` | GoPro ProTune | GoPro ProTune (`gopro_protune`) |
| `leica_llog` | Leica LLog | Leica LLog (`leica_llog`) |
| `nikon_nlog` | Nikon NLog | Nikon NLog (`nikon_nlog`) |
| `panasonic_vlog` | Panasonic VLog | Panasonic VLog (`panasonic_vlog`) |
| `red_log3g10` | Red Log3G10 | Red Log3G10 (`red_log3g10`) |
| `sony_slog2` | Sony SLog2 | Sony SLog2 (`sony_slog2`) |
| `sony_slog3` | Sony SLog3 | Sony SLog3 (`sony_slog3`) |
| `davinci_intermediate` | DaVinci Intermediate | DaVinci Intermediate (`davinci_intermediate`) |
| `filmlight_tlog` | Filmlight TLog | Filmlight TLog (`filmlight_tlog`) |
| `kodak_cineon` | Kodak Cineon | Kodak Cineon (`kodak_cineon`) |
