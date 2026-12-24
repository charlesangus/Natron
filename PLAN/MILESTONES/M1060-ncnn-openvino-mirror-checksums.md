# M1060 - ncnn And OpenVINO Mirror Checksums

> Stub — elaborate at claim time.

**Goal:** the ncnn and OpenVINO asset pins in `tools/ci/local/deps/pins-assets.json` carry sha256 checksums and mirrored copies, so their downloads are verified and mirror-only gates can fetch them.

**Context:** F49 - ncnn Inference Switch's main merge moved the asset fetch to the pin-and-stamp system. The ncnn and OpenVINO git pins were added without checksums, so they always clone from GitHub and a mirror-only run refuses them (deferred F49 review finding, PR #649). It needs `mirror.py upload ncnn openvino` run by someone with mirror credentials, then the checksums filled in. OpenVINO's build has only been tried from a git checkout; check that it builds from the mirrored archive, which has no `.git` directory.

**Blocked on:** F49 - ncnn Inference Switch landing.
