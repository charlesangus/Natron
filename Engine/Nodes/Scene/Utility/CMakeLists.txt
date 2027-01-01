# The sources here compile into NatronEngine through the recursive globs in Engine/CMakeLists.txt.
# This file carries what only they need.
target_link_libraries(NatronEngine PRIVATE embree)

# Subdivision meshes refine through OpenSubdiv's Far directly, from the install the pinned USD links.
target_link_libraries(NatronEngine PRIVATE pxOsd OpenSubdiv::osdCPU)

# The kernels run on the CPU whether or not the Vulkan backend is built, so Slang is needed regardless
# of NATRON_GPU.
include(${CMAKE_SOURCE_DIR}/cmake/FetchSlang.cmake)
include(${CMAKE_SOURCE_DIR}/cmake/SlangKernels.cmake)
slang_add_kernel(utility_raygen ${CMAKE_CURRENT_SOURCE_DIR}/Kernels/RayGen.slang ENTRY utilityRayGen CPP)
slang_add_kernel(utility_raygen_uv ${CMAKE_CURRENT_SOURCE_DIR}/Kernels/RayGenUv.slang ENTRY utilityRayGenUv CPP)
slang_add_kernel(utility_shade_surface ${CMAKE_CURRENT_SOURCE_DIR}/Kernels/ShadeSurface.slang ENTRY utilityShadeSurface CPP)
slang_add_kernel(utility_shade_lights ${CMAKE_CURRENT_SOURCE_DIR}/Kernels/ShadeLights.slang ENTRY utilityShadeLights CPP)
slang_add_kernel(utility_resolve_hits ${CMAKE_CURRENT_SOURCE_DIR}/Kernels/ResolveHits.slang ENTRY utilityResolveHits CPP)
slang_add_kernel(utility_cryptomatte ${CMAKE_CURRENT_SOURCE_DIR}/Kernels/Cryptomatte.slang ENTRY utilityCryptomatte CPP)
slang_add_kernel(utility_deep_bins ${CMAKE_CURRENT_SOURCE_DIR}/Kernels/DeepBins.slang ENTRY utilityDeepBins CPP)
slang_add_kernel(utility_deep_volume_segments ${CMAKE_CURRENT_SOURCE_DIR}/Kernels/DeepBins.slang ENTRY utilityDeepVolumeSegments CPP)
slang_add_kernel(utility_point_pixels ${CMAKE_CURRENT_SOURCE_DIR}/Kernels/PointPixels.slang ENTRY utilityPointPixels CPP)
target_link_libraries(NatronEngine PRIVATE utility_raygen utility_raygen_uv utility_shade_surface utility_shade_lights utility_resolve_hits
                      utility_cryptomatte utility_deep_bins utility_deep_volume_segments utility_point_pixels)
# At -O0 every generated Slang vector op is an out-of-line call, which makes Debug renders several times
# slower. Release builds these at -O2 with no fast-math, so the output does not change.
foreach(_kernel utility_raygen utility_raygen_uv utility_shade_surface utility_shade_lights utility_resolve_hits
                utility_cryptomatte utility_deep_bins utility_deep_volume_segments utility_point_pixels)
    target_compile_options(${_kernel} PRIVATE $<$<CONFIG:Debug>:-O2>)
endforeach()

# Ray queries have no CPU target, so these kernels are SPIR-V only. Slang would add the capability on its own,
# with a warning that the profile was upgraded.
if(NATRON_GPU)
    slang_add_kernel(utility_intersect ${CMAKE_CURRENT_SOURCE_DIR}/Kernels/Intersect.slang ENTRY utilityIntersect
                     FLAGS -capability spvRayQueryKHR)
    slang_add_kernel(utility_occluded ${CMAKE_CURRENT_SOURCE_DIR}/Kernels/Intersect.slang ENTRY utilityOccluded
                     FLAGS -capability spvRayQueryKHR)
    slang_add_kernel(utility_accumulate_points ${CMAKE_CURRENT_SOURCE_DIR}/Kernels/AccumulatePoints.slang ENTRY utilityAccumulatePoints
                     FLAGS -capability spvRayQueryKHR)
    slang_add_kernel(utility_intersect_points ${CMAKE_CURRENT_SOURCE_DIR}/Kernels/IntersectPoints.slang ENTRY utilityIntersectPoints
                     FLAGS -capability spvRayQueryKHR)
    target_link_libraries(NatronEngine PRIVATE utility_intersect utility_occluded utility_accumulate_points utility_intersect_points)
    # The film of a GPU frame stays on the device; these run only there.
    slang_add_kernel(utility_film_clear ${CMAKE_CURRENT_SOURCE_DIR}/Kernels/FilmClear.slang ENTRY utilityFilmClear)
    slang_add_kernel(utility_film_scatter ${CMAKE_CURRENT_SOURCE_DIR}/Kernels/FilmScatter.slang ENTRY utilityFilmScatter)
    slang_add_kernel(utility_film_pack ${CMAKE_CURRENT_SOURCE_DIR}/Kernels/FilmPack.slang ENTRY utilityFilmPack)
    slang_add_kernel(utility_film_pick ${CMAKE_CURRENT_SOURCE_DIR}/Kernels/FilmPick.slang ENTRY utilityFilmPick)
    slang_add_kernel(utility_film_ids ${CMAKE_CURRENT_SOURCE_DIR}/Kernels/FilmIds.slang ENTRY utilityFilmIds)
    slang_add_kernel(utility_film_aov_pack ${CMAKE_CURRENT_SOURCE_DIR}/Kernels/FilmAovPack.slang ENTRY utilityFilmAovPack)
    target_link_libraries(NatronEngine PRIVATE utility_film_clear utility_film_scatter utility_film_pack utility_film_pick
                          utility_film_ids utility_film_aov_pack)
    # The visibility buffer of Raster mode: GpuTracer registers it with the registry it is given.
    slang_add_raster(utility_raster_visibility ${CMAKE_CURRENT_SOURCE_DIR}/Kernels/RasterVisibility.slang
                     VERTEX visibilityVertex FRAGMENT visibilityFragment)
    target_link_libraries(NatronEngine PRIVATE utility_raster_visibility)
    # The same, leaving undrawn the texels where a surface has a hole, for frames that trace nothing.
    slang_add_raster(utility_raster_cutout ${CMAKE_CURRENT_SOURCE_DIR}/Kernels/RasterCutout.slang
                     VERTEX cutoutVertex FRAGMENT cutoutFragment)
    target_link_libraries(NatronEngine PRIVATE utility_raster_cutout)
    # Disc and Pixel points, into the visibility buffer or, when they add up, into a colour of their own.
    slang_add_raster(utility_raster_points ${CMAKE_CURRENT_SOURCE_DIR}/Kernels/RasterPoints.slang
                     VERTEX rasterPointsVertex FRAGMENT rasterPointsFragment)
    slang_add_raster(utility_raster_points_additive ${CMAKE_CURRENT_SOURCE_DIR}/Kernels/RasterPointsAdditive.slang
                     VERTEX additivePointsVertex FRAGMENT additivePointsFragment)
    target_link_libraries(NatronEngine PRIVATE utility_raster_points utility_raster_points_additive)
    # Rebuilds a raster pass's hits from its visibility buffer; device addresses keep it off the CPU.
    slang_add_kernel(utility_raster_hits ${CMAKE_CURRENT_SOURCE_DIR}/Kernels/RasterHits.slang ENTRY utilityRasterHits)
    target_link_libraries(NatronEngine PRIVATE utility_raster_hits)
    # Shades an unlit raster pass's visibility buffer straight into the film, with no hits or colours in between.
    slang_add_kernel(utility_raster_shade_accumulate ${CMAKE_CURRENT_SOURCE_DIR}/Kernels/RasterShadeAccumulate.slang
                     ENTRY utilityRasterShadeAccumulate)
    target_link_libraries(NatronEngine PRIVATE utility_raster_shade_accumulate)
    # Builds the texel table's mips on the device from the full-size levels uploaded, sparing the host the work.
    slang_add_kernel(utility_texture_mip ${CMAKE_CURRENT_SOURCE_DIR}/Kernels/TextureMip.slang ENTRY utilityTextureMip)
    target_link_libraries(NatronEngine PRIVATE utility_texture_mip)
    # -fp-mode precise keeps slangc from fusing a * b + c, which would part the fog noise from FogNoise.h's C++.
    slang_add_kernel(utility_volume_march ${CMAKE_CURRENT_SOURCE_DIR}/Kernels/Volume.slang ENTRY utilityVolumeMarch
                     FLAGS -fp-mode precise -I ${CMAKE_SOURCE_DIR}/Engine/Gpu/Kernels)
    # Raster mode's march: absorption and emission only, with no light code for the device to carry.
    slang_add_kernel(utility_volume_march_unlit ${CMAKE_CURRENT_SOURCE_DIR}/Kernels/Volume.slang ENTRY utilityVolumeMarchUnlit
                     FLAGS -fp-mode precise -I ${CMAKE_SOURCE_DIR}/Engine/Gpu/Kernels)
    slang_add_kernel(utility_volume_composite ${CMAKE_CURRENT_SOURCE_DIR}/Kernels/VolumeComposite.slang
                     ENTRY utilityVolumeComposite FLAGS -fp-mode precise)
    slang_add_kernel(utility_volume_shadow ${CMAKE_CURRENT_SOURCE_DIR}/Kernels/VolumeShadow.slang
                     ENTRY utilityVolumeShadowBuild FLAGS -fp-mode precise -I ${CMAKE_SOURCE_DIR}/Engine/Gpu/Kernels)
    target_link_libraries(NatronEngine PRIVATE utility_volume_march utility_volume_march_unlit utility_volume_composite utility_volume_shadow)
endif()
