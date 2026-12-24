slang_add_raster(paint_view Kernels/paint_view.slang VERTEX paintViewVertex FRAGMENT paintViewFragment REGISTRY NatronGpu FLAGS -fp-mode precise)
slang_add_kernel(paint_view_probe Kernels/paint_view_probe.slang ENTRY paint_view_probe REGISTRY NatronGpu FLAGS -fp-mode precise)
