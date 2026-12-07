## Pending

### 2026-12-07T22:30:00Z — change-request
- refs: M806
- From M773 - OpenVINO CPU Backend's review (finding 5, natron-executor-3): `Segmentation.cpp` opens the decoder with plain CPU options and no ONNX counterpart path. Once M806 publishes ncnn packages for the mask models, the encoder can fall back to ONNX/OpenVINO while the decoder runs on ncnn CPU, a mixed pair the routing table doesn't describe. When M806 adds those packages, route the Segmentation decoder through the same formatFor/forModel path as its encoder (same engine for both halves).
