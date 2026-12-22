# Layered documents with a composite saved by their application

`NativeReadLayeredDocs_Test.cpp` reads every `.psd` and `.psb` in this directory twice: once
with its stored composite, and once from `stripped/`, the same file with the composite marked
absent, so that the reader flattens the layers. The two must agree within 1/255 per channel.

To add a file, drop it here and run

    python3 Tests/fixtures/layered/app-saved/make-stripped-fixtures.py

The test picks it up without any other change. A file must be at most 256 pixels on a side, hold
only raster layers in the Normal mode, and be saved with the composite (maximised compatibility).
The script only clears the version info resource's "has real merged data" byte; it never
computes a composite.

| File | Source | Licence | What it covers |
|---|---|---|---|
| `clip-run.psd` | psd-tools, `tests/psd_files/clipping-order/clipping-independent-no-shapes-flag1.psd`, commit 10e6a5c9e69ce7844c3fa486ec61be6fbd50f913 (https://github.com/psd-tools/psd-tools) | MIT, Copyright (c) 2019 Kota Yamaguchi | 32x32 RGB 8-bit: bg, base and one clipped layer |
| `pass-through-group.psd` | KDE Krita, `plugins/impex/psd/tests/data/group_layers.psd`, commit 008350bc241ddb82d2b19ae4797fddc864782265 (https://github.com/KDE/krita) | GPL, as the Krita repository (GPL-3.0 COPYING) | 100x100 RGBA 8-bit: a pass-through group of two layers over Background |
| `nested-groups.psd` | ag-psd, `test/read/nested/src.psd`, commit 634ab454f12157beac609ecd81c549a6d89b2c6f (https://github.com/Agamnentzar/ag-psd) | MIT, Copyright (c) 2016 Agamnentzar | 1x1 RGB 8-bit: ten nested isolated groups |

The MIT licence of psd-tools and ag-psd:

> Permission is hereby granted, free of charge, to any person obtaining a copy of this software
> and associated documentation files (the "Software"), to deal in the Software without
> restriction, including without limitation the rights to use, copy, modify, merge, publish,
> distribute, sublicense, and/or sell copies of the Software, and to permit persons to whom the
> Software is furnished to do so, subject to the following conditions:
>
> The above copyright notice and this permission notice shall be included in all copies or
> substantial portions of the Software.
>
> THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING
> BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND
> NONINFRINGEMENT. IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM,
> DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
> OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.
