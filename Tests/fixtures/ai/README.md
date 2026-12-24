# AI test models

Tiny ONNX models that `Tests/Ai` runs against the real OpenVINO, and ncnn networks it runs against ncnn. `tools/ai/make-test-models.py`
writes them. They are committed so that building and testing never need the `onnx` Python package.
Only regenerating them does (`pip install onnx`). The script's output is byte-identical from run to
run, and `make-test-models.py --check` reports any committed model that has drifted from it.

The ncnn networks (`*.ncnn.param` with `*.ncnn.bin`) are written as text and raw floats by
`tools/ai/ncnn_fixtures.py`, which `make-test-models.py` drives, so regenerating them needs only the standard
library; `make-test-models.py` leaves the `.onnx` files alone when `onnx` is missing.

Every ONNX model uses opset 17 and IR version 8. The image models take one NCHW float input, `image`,
shaped `[1, 3, height, width]`, and return one output, `output`.

| File | What it does |
|---|---|
| `identity.onnx` | float32 identity, any height and width |
| `identity-fp16.onnx` | float16 identity, any height and width |
| `identity-64.onnx` | float32 identity with a fixed `[1, 3, 64, 64]` input |
| `scale2.onnx` | float32 multiply by 2 |
| `scale2-fp16.onnx` | float16 multiply by 2 |
| `upscale2-nearest.onnx` | 2x nearest-neighbour `Resize`: output pixel (x, y) is input pixel (x/2, y/2) |
| `upscale4-nearest.onnx` | 4x nearest-neighbour `Resize`: output pixel (x, y) is input pixel (x/4, y/4) |
| `box-blur3.onnx` | float32 3x3 mean of each channel with zero padding, any height and width, so a tile's edge pixels darken unless the tile carries context past them |
| `upscale2-blur3.onnx`, `upscale4-blur3.onnx` | `box-blur3.onnx` then the 2x or 4x nearest `Resize`: output pixel (x, y) is the 3x3 mean around input pixel (x/2, y/2) or (x/4, y/4), with zero padding |
| `upscale2-blur3-64.onnx` | `upscale2-blur3.onnx` with a fixed 64x64 input and 128x128 output |
| `slow-chain.onnx` | 1000 chained `MatMul`s, each multiplying the running product by the `[n, n]` float `input`. On a 1024x1024 input it runs for seconds, and OpenVINO can cancel it between any two of them |
| `seg-segnext-encoder.onnx`, `seg-segnext-decoder.onnx` | a SegNext-shaped click-to-segment pair at a 64-pixel input. The "features" are the channel mean of the `[0, 1]` image. The decoder takes `image_feats`, the host's `click_maps` `[1, 2, 64, 64]` (positive, negative) and `prev_mask`, and returns `mask = sigmoid(40 (features - 0.5) + 10 (positive - negative) + 4 prev_mask)`, so a bright object on a dark ground segments as itself while a click and the fed-back mask still show in its values |
| `seg-sam-encoder.onnx`, `seg-sam-decoder.onnx` | a SAM 2.1-shaped pair at a 64-pixel input. The encoder returns `high_res_feats_0` before `image_embeddings`, which the decoder takes as `image_embed`, so the routing has to reorder them and match by substring. The decoder takes the host's `sparse_embeddings` `[1, 32, 8]` and `sparse_bias` `[1, 32]`, then `mask_input` `[1, 1, 16, 16]` and `has_mask_input`. The three logit `masks` are the inverse of the object (`-2 image_embed`), the object and nothing; the object is `2 image_embed + 0.25 p + 0.25 has_mask_input mean(mask_input)`, where `p` is the mean over its 8 values of the slots' embeddings weighted by `softmax(sparse_bias)`, so padding slots count only when their bias does not mask them. `iou_predictions` always ranks the object first. `low_res_masks` is a 4x4 max-pool of `masks` |
| `seg-sam-decoder-dynamic.onnx` | `seg-sam-decoder.onnx` with every size of `sparse_embeddings`, `sparse_bias`, `mask_input` and `low_res_masks` symbolic, which OpenVINO reports as -1, so `Segmenter` has to take the prompt shapes from its attributes and the mask grid from `input_size / 4` |
| `seg-sam-decoder-points.onnx` | the SAM decoder with the `point_coords` and `point_labels` inputs the re-exported models dropped, which `Segmenter` must refuse |
| `seg-sam-prompt-encoder.bin` | the SAM prompt-encoder weights the fake SAM decoder goes with, in the `NPEW` format at embed_dim 8, 4 frequencies, 4 labels (212 bytes) |
| `seg-prompts-golden.json` | SAM `sparse_embeddings` and `sparse_bias` for two prompt sets under `seg-sam-prompt-encoder.bin`, and the set pixels of SegNext click maps for two more, as `tools/ai/bench-inference.py`'s reference encoders compute them |
| `flow-constant.onnx` | a RAFT-shaped optical-flow stand-in: float inputs `image1` and `image2`, `[1, 3, height, width]`, and one output `flow`, `[1, 2, height, width]`, equal to dx 2.5 and dy -1.5 at every pixel whatever the images hold. Only the images' size reaches the output, so `OpticalFlow_Test` checks padding, downscale and rescaling, not quality |
| `flow-order.onnx` | the same inputs and output as `flow-constant.onnx`, with a flow equal at every pixel to (mean of `image2` - mean of `image1`) times 1/255 for dx and 2/255 for dy, so swapping the images flips its sign |
| `flow-position.onnx` | the same inputs and output, with dx the column and dy the row of each pixel of the padded input, so a crop at the wrong offset shows |
| `flow-iterations.onnx` | the same images and output plus a third input, `iterations`, float `[1]`, as the packaged SEA-RAFT model takes; the flow is dx 1 and dy 2 per iteration at every pixel, so `OpticalFlow_Test` sees the iteration count the runner feeds |
| `flow-i2.onnx`, `flow-i8.onnx` | unrolled stand-ins for the packaged SEA-RAFT variants: the images and output of `flow-constant.onnx` with no `iterations` input, and the flow `flow-iterations.onnx` returns at 2 and at 8 iterations (dx 2, dy 4 and dx 8, dy 16), so a test sees which variant a quality opened |
| `identity.dtmodel` | `identity.onnx` packed as a darktable-ai package, `test-identity`, by `tools/ai/make-test-dtmodel.py` |
| `rawdenoise.dtmodel` | `test-rawdenoise`, by `tools/ai/make-test-rawdenoise.py`: ncnn Bayer stand-ins with a static `[1, 4, 128, 128]` input that set each output 2x2 block to its block's (R, mean G, B), `model_bayer` times 1000 under `match_gain`, `model_bayer_absolute` as is under `absolute`, and `model_bayer_planes` reading neighbouring blocks, each as `.ncnn.param` and `.ncnn.bin` |
| `rawdenoise-onnx.dtmodel` | `test-rawdenoise-onnx`, by `tools/ai/make-test-rawdenoise.py`: the same three models as ONNX (`<stem>.onnx`, a convolution then `DepthToSpace`), with the same config |
| `upscale.dtmodel` | the two nearest-neighbour ncnn upscales packed as `test-upscale` (`model_x2.ncnn.*`, `model_x4.ncnn.*`, 32-pixel tiles), by `tools/ai/make-test-dtmodel.py` |
| `upscale-onnx.dtmodel` | `upscale2-nearest.onnx` and `upscale4-nearest.onnx` packed as `test-upscale-onnx` (`model_x2.onnx`, `model_x4.onnx`, 32-pixel tiles), by `tools/ai/make-test-dtmodel.py` |
| `identity.ncnn.*` | float32 identity as a 1x1 convolution with identity weights, any height and width. There is no float16 network: ncnn stores a float32 model at half precision when the session's `float16` option asks |
| `identity-64.ncnn.*` | the same with an Input layer declaring `[3, 64, 64]` |
| `scale2.ncnn.*` | the same convolution with weights 2 |
| `seg-segnext-encoder.ncnn.*`, `seg-segnext-decoder.ncnn.*` | `seg-segnext-encoder.onnx` and `seg-segnext-decoder.onnx` as ncnn networks, with the same input and output names and Input layers declaring their sizes: the channel mean as a 1x1 convolution, then the same mask from `BinaryOp`s, a 1x1 convolution over the click maps and a `Sigmoid` |
| `slow-chain.ncnn.*` | 1000 chained 3x3 max `Pooling`s at stride 1 with a 1-pixel pad, any channel count, height and width, and no weights. On a 1024x1024 input it runs for seconds, so a test can time how soon ncnn sees an abort |
| `upscale2-nearest.ncnn.*`, `upscale4-nearest.ncnn.*` | the identity convolution then an `Interp` in nearest mode: output pixel (x, y) is input pixel (x/2, y/2) or (x/4, y/4) |
| `identity-ncnn.dtmodel` | `identity.ncnn.*` packed as `test-identity-ncnn` with `backend: ncnn`, by `tools/ai/make-test-dtmodel.py` |
