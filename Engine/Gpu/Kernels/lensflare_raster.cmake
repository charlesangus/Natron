slang_add_raster(lensflare_raster Kernels/lensflare_raster.slang VERTEX lensflareGhostVertex FRAGMENT lensflareGhostFragment REGISTRY NatronGpu FLAGS -fp-mode precise)
slang_add_raster(lensflare_wireframe Kernels/lensflare_raster.slang VERTEX lensflareWireVertex FRAGMENT lensflareGhostFragment REGISTRY NatronGpu FLAGS -fp-mode precise)
slang_add_kernel(lensflare_downsample Kernels/lensflare_downsample.slang ENTRY lensflare_downsample REGISTRY NatronGpu FLAGS -fp-mode precise)
