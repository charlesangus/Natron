# ***** BEGIN LICENSE BLOCK *****
# This file is part of Natron <https://natrongithub.github.io/>,
# (C) 2018-2023 The Natron developers
# (C) 2013-2018 INRIA and Alexandre Gauthier-Foichat
#
# Natron is free software: you can redistribute it and/or modify
# it under the terms of the GNU General Public License as published by
# the Free Software Foundation; either version 2 of the License, or
# (at your option) any later version.
#
# Natron is distributed in the hope that it will be useful,
# but WITHOUT ANY WARRANTY; without even the implied warranty of
# MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
# GNU General Public License for more details.
#
# You should have received a copy of the GNU General Public License
# along with Natron.  If not, see <http://www.gnu.org/licenses/gpl-2.0.html>
# ***** END LICENSE BLOCK *****

include(FindPkgConfig)

pkg_check_modules(Cairo REQUIRED IMPORTED_TARGET cairo fontconfig)
# harfbuzz is found at the top-level CMakeLists.txt (see the comment there):
# find_package() imported targets are directory-scoped, and harfbuzz::harfbuzz
# is put on NatronEngine's PUBLIC link interface below, so every directory
# that links NatronEngine (Renderer, Gui, Tests, App) needs it visible too.
find_package(Freetype 2.13 REQUIRED)
# The default OCIO config Settings.cpp selects is a built-in one, and the
# "ocio-v2.5" half of its identifier is the version of the built-in registry it
# first appears in -- an older OpenColorIO builds fine but cannot resolve it.
find_package(OpenColorIO 2.5 REQUIRED)
# CONFIG mode: OpenImageIO ships its own package config and no CMake FindOpenImageIO
# module exists. Nodes/Deep/ reads and writes deep EXR through its DeepData.
find_package(OpenImageIO CONFIG REQUIRED)
# Geo/GeoFileFormat compresses geometry pages with the zstd OpenImageIO already links.
find_package(zstd CONFIG REQUIRED)

file(GLOB NatronEngine_HEADERS *.h)
file(GLOB NatronEngine_SOURCES *.cpp)

# Engine/Nodes/ holds native (non-OFX) node implementations, kept out of Engine/'s
# top-level GLOB above so that directory stays free of node implementations.
# Recursive because node implementations are grouped into per-domain subdirectories
# (Nodes/Deep/, Nodes/Scene/, ...), see Engine/Nodes/README.md.
file(GLOB_RECURSE NatronEngineNodes_HEADERS Nodes/*.h)
file(GLOB_RECURSE NatronEngineNodes_SOURCES Nodes/*.cpp)
list(APPEND NatronEngine_HEADERS ${NatronEngineNodes_HEADERS})
list(APPEND NatronEngine_SOURCES ${NatronEngineNodes_SOURCES})
# Engine/Ai/ is the inference layer the AI nodes share, behind InferenceBackend.
file(GLOB NatronEngineAi_HEADERS Ai/*.h)
file(GLOB NatronEngineAi_SOURCES Ai/*.cpp)
list(APPEND NatronEngine_HEADERS ${NatronEngineAi_HEADERS})
list(APPEND NatronEngine_SOURCES ${NatronEngineAi_SOURCES})
# Engine/LiveSession/ is the live multi-user session transport.
file(GLOB NatronEngineLiveSession_HEADERS LiveSession/*.h)
file(GLOB NatronEngineLiveSession_SOURCES LiveSession/*.cpp)
list(APPEND NatronEngine_HEADERS ${NatronEngineLiveSession_HEADERS})
list(APPEND NatronEngine_SOURCES ${NatronEngineLiveSession_SOURCES})
# Engine/Geo/ is the native geometry data model (attributes, index maps, topology); no pxr types.
file(GLOB NatronEngineGeo_HEADERS Geo/*.h)
file(GLOB NatronEngineGeo_SOURCES Geo/*.cpp)
list(APPEND NatronEngine_HEADERS ${NatronEngineGeo_HEADERS})
list(APPEND NatronEngine_SOURCES ${NatronEngineGeo_SOURCES})
# Engine/Geo/Sparse/ is the sparse tile grid the volume solvers run on.
file(GLOB NatronEngineGeoSparse_HEADERS Geo/Sparse/*.h)
file(GLOB NatronEngineGeoSparse_SOURCES Geo/Sparse/*.cpp)
list(APPEND NatronEngine_HEADERS ${NatronEngineGeoSparse_HEADERS})
list(APPEND NatronEngine_SOURCES ${NatronEngineGeoSparse_SOURCES})
# Engine/Geo/Pyro/ is the pyro library: sourcing and rasterising points into volumes.
file(GLOB NatronEngineGeoPyro_HEADERS Geo/Pyro/*.h)
file(GLOB NatronEngineGeoPyro_SOURCES Geo/Pyro/*.cpp)
list(APPEND NatronEngine_HEADERS ${NatronEngineGeoPyro_HEADERS})
list(APPEND NatronEngine_SOURCES ${NatronEngineGeoPyro_SOURCES})
# Engine/Kernel/ is the context-neutral kernel language front end and bytecode; no Geo types.
file(GLOB NatronEngineKernel_HEADERS Kernel/*.h)
file(GLOB NatronEngineKernel_SOURCES Kernel/*.cpp)
list(APPEND NatronEngine_HEADERS ${NatronEngineKernel_HEADERS})
list(APPEND NatronEngine_SOURCES ${NatronEngineKernel_SOURCES})
file(GLOB NatronEngineOptics_HEADERS Optics/*.h)
file(GLOB NatronEngineOptics_SOURCES Optics/*.cpp)
list(APPEND NatronEngine_HEADERS ${NatronEngineOptics_HEADERS})
list(APPEND NatronEngine_SOURCES ${NatronEngineOptics_SOURCES})
file(GLOB NatronEnginePhoto_HEADERS Photo/*.h)
file(GLOB NatronEnginePhoto_SOURCES Photo/*.cpp)
list(APPEND NatronEngine_HEADERS ${NatronEnginePhoto_HEADERS})
list(APPEND NatronEngine_SOURCES ${NatronEnginePhoto_SOURCES})
# Engine/Flow/ is the optical-flow library. It knows nothing of nodes, images or Qt.
file(GLOB NatronEngineFlow_HEADERS Flow/*.h)
file(GLOB NatronEngineFlow_SOURCES Flow/*.cpp)
list(APPEND NatronEngine_HEADERS ${NatronEngineFlow_HEADERS})
list(APPEND NatronEngine_SOURCES ${NatronEngineFlow_SOURCES})
# OpenUSD's headers (Nodes/Scene/UsdIncludes.h) include its Python bindings' headers, which need
# the full Python API, and libshiboken puts Py_LIMITED_API on everything that links it.
file(GLOB_RECURSE NatronEngineScene_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Scene/*.cpp)
set_source_files_properties(${NatronEngineScene_SOURCES} PROPERTIES COMPILE_OPTIONS -UPy_LIMITED_API)
# The geometry nodes translate to and from USD, so they include the same headers.
file(GLOB NatronEngineGeometry_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/*.cpp)
set_source_files_properties(${NatronEngineGeometry_SOURCES} PROPERTIES COMPILE_OPTIONS -UPy_LIMITED_API)
# Releases the Python lock only if its caller holds it, which the limited API cannot ask.
set_source_files_properties(${CMAKE_CURRENT_SOURCE_DIR}/VectorFollowTask.cpp PROPERTIES COMPILE_OPTIONS -UPy_LIMITED_API)
# The viewer reads the shader-view scene and authoring headers, which include OpenUSD's.
set_source_files_properties(${CMAKE_CURRENT_SOURCE_DIR}/ViewerInstance.cpp PROPERTIES COMPILE_OPTIONS -UPy_LIMITED_API)
# The segmentation prompt encodings must match their float32 reference bit for bit, and a fused
# multiply-add moves click-disk edges. GCC ignores #pragma STDC FP_CONTRACT and, in the gnu++
# dialect CMake picks, contracts across statements, so only the flag holds.
set_property(SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/Ai/Segmentation.cpp APPEND PROPERTY COMPILE_OPTIONS -ffp-contract=off)
# Its camera menus list the scene inputs' cameras through the USD menu helpers.
set_source_files_properties(${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Transform/CardProject25D.cpp PROPERTIES COMPILE_OPTIONS -UPy_LIMITED_API)

# Native node registration fragments (see Engine/Nodes/NativeRegistry.h), aggregated into
# NativeRegistryAll.inc. Sorted so the registration order does not depend on the filesystem.
# Each fragment is a configure dependency because the header it names is copied into the
# aggregate. Fragments may also hold NATRON_I_VARIANT lines (Engine/Nodes/IVariantRegistry.h);
# the aggregate defines either macro its includer leaves undefined as empty.
file(GLOB_RECURSE NatronEngineNodes_REGISTRATIONS CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/*.reg.inc)
list(SORT NatronEngineNodes_REGISTRATIONS)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${NatronEngineNodes_REGISTRATIONS})
get_filename_component(NATRON_SOURCE_ROOT .. ABSOLUTE BASE_DIR ${CMAKE_CURRENT_SOURCE_DIR})
set(nativeRegistryHeaders "")
set(nativeRegistryNodes "")
foreach(fragment IN LISTS NatronEngineNodes_REGISTRATIONS)
    file(READ ${fragment} fragmentText)
    string(REGEX MATCHALL "NATRON_NATIVE_NODE\\(" fragmentNodes "${fragmentText}")
    list(LENGTH fragmentNodes fragmentNodeCount)
    if(NOT fragmentNodeCount EQUAL 1
       OR NOT fragmentText MATCHES "NATRON_NATIVE_NODE\\([^\n]+,[ \t]*\"([^\"]+)\"[ \t]*\\)")
        message(FATAL_ERROR "${fragment}: a native registration fragment holds exactly one NATRON_NATIVE_NODE(Class, \"Header.h\") line")
    endif()
    get_filename_component(fragmentDir ${fragment} DIRECTORY)
    set(fragmentHeader ${fragmentDir}/${CMAKE_MATCH_1})
    if(NOT EXISTS ${fragmentHeader})
        message(FATAL_ERROR "${fragment}: names ${CMAKE_MATCH_1}, which does not exist relative to it")
    endif()
    file(RELATIVE_PATH fragmentHeader ${NATRON_SOURCE_ROOT} ${fragmentHeader})
    file(RELATIVE_PATH fragmentPath ${NATRON_SOURCE_ROOT} ${fragment})
    list(APPEND nativeRegistryHeaders "#include \"${fragmentHeader}\"\n")
    list(APPEND nativeRegistryNodes "#include \"${fragmentPath}\"\n")
endforeach()
list(REMOVE_DUPLICATES nativeRegistryHeaders)
string(JOIN "" nativeRegistryHeaders ${nativeRegistryHeaders})
string(JOIN "" nativeRegistryNodes ${nativeRegistryNodes})
# Written through configure_file() so an unchanged aggregate keeps its timestamp and does not
# rebuild AppManager.cpp.
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/NativeRegistryAll.inc.tmp
    "// Generated by Engine/CMakeLists.txt from Engine/Nodes/**/*.reg.inc. Do not edit.\n"
    "#ifdef NATRON_NATIVE_REGISTRY_HEADERS\n"
    "${nativeRegistryHeaders}"
    "#else\n"
    "#ifndef NATRON_NATIVE_NODE\n"
    "#define NATRON_NATIVE_NODE(...)\n"
    "#define NATRON_NATIVE_REGISTRY_DEFAULT_NODE\n"
    "#endif\n"
    "#ifndef NATRON_I_VARIANT\n"
    "#define NATRON_I_VARIANT(...)\n"
    "#define NATRON_NATIVE_REGISTRY_DEFAULT_I_VARIANT\n"
    "#endif\n"
    "${nativeRegistryNodes}"
    "#ifdef NATRON_NATIVE_REGISTRY_DEFAULT_NODE\n"
    "#undef NATRON_NATIVE_NODE\n"
    "#undef NATRON_NATIVE_REGISTRY_DEFAULT_NODE\n"
    "#endif\n"
    "#ifdef NATRON_NATIVE_REGISTRY_DEFAULT_I_VARIANT\n"
    "#undef NATRON_I_VARIANT\n"
    "#undef NATRON_NATIVE_REGISTRY_DEFAULT_I_VARIANT\n"
    "#endif\n"
    "#endif\n")
configure_file(${CMAKE_CURRENT_BINARY_DIR}/NativeRegistryAll.inc.tmp ${CMAKE_CURRENT_BINARY_DIR}/NativeRegistryAll.inc COPYONLY)

set(PYENGINE_OUT ${CMAKE_CURRENT_BINARY_DIR}/Qt${QT_VERSION_MAJOR})
set(PYENGINE_INCLUDE_DIRS ${PYSIDE_INCLUDE_DIRS} ${PYSIDE_INCLUDE_DIRS}/QtCore)
list(APPEND PYENGINE_INCLUDE_DIRS ${QTCORE_INCLUDE_DIRS} ${Python3_INCLUDE_DIRS} ${Boost_INCLUDE_DIRS})
list(TRANSFORM PYENGINE_INCLUDE_DIRS PREPEND "-I" OUTPUT_VARIABLE PYENGINE_INCS)
set(PYENGINE_HEADER PySide${PYSIDE_VERSION_MAJOR}_Engine_Python.h)

set(shiboken_args
    "-std=c++17" "--enable-parent-ctor-heuristic" "--use-isnull-as-nb_nonzero"
    "--avoid-protected-hack" "--enable-pyside-extensions"
    "-I." "-I.." "-I../Global" "-I../libs/OpenFX/include" ${PYENGINE_INCS}
    "-T${PYSIDE_TYPESYSTEMS}" "--output-directory=${PYENGINE_OUT}"
    "${PYENGINE_HEADER}" "typesystem_engine.xml")

execute_process(COMMAND ${Python3_EXECUTABLE} ../tools/utils/sourceList.py typesystem_engine.xml ${PYENGINE_OUT}
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR}
    OUTPUT_VARIABLE PyEngine_SOURCES)
set_property(SOURCE ${PyEngine_SOURCES} PROPERTY SKIP_AUTOGEN ON)
add_custom_command(OUTPUT ${PyEngine_SOURCES}
    COMMAND $<TARGET_FILE:${SHIBOKEN_EXE}> ${shiboken_args}
    COMMAND ${Python3_EXECUTABLE} ../tools/utils/sourceCleanup.py typesystem_engine.xml ${PYENGINE_OUT}
    DEPENDS ${SHIBOKEN_EXE} ${PYENGINE_HEADER} ${NatronEngine_HEADERS} ../tools/utils/sourceCleanup.py typesystem_engine.xml
    WORKING_DIRECTORY ${CMAKE_CURRENT_SOURCE_DIR})

if(UNIX AND NOT APPLE)
    set(XDG_LIBS ${X11_LIBRARIES})
endif()


list(APPEND NatronEngine_SOURCES
    ${NatronEngine_SOURCES}
    ${PyEngine_SOURCES}
    ../Global/glad_source.c
    ../Global/FStreamsSupport.cpp
    ../Global/ProcInfo.cpp
    ../Global/PythonUtils.cpp
    ../Global/StrUtils.cpp
    ../libs/SequenceParsing/SequenceParsing.cpp
)
if(NATRON_GPU)
    add_subdirectory(Gpu)
endif()

add_library(NatronEngine STATIC ${NatronEngine_HEADERS} ${NatronEngine_SOURCES})
add_subdirectory(Nodes/Scene/Utility)
# The pinned darktable-ai model manifest Ai/ModelRegistry reads, as :/Ai/ai_models.json.
# tools/ai/update-manifest.py regenerates it.
qt_add_resources(NatronEngine AiModelManifest
    PREFIX "/Ai"
    BASE "${CMAKE_CURRENT_SOURCE_DIR}/Ai/data"
    FILES "${CMAKE_CURRENT_SOURCE_DIR}/Ai/data/ai_models.json"
)
# The renderers' shader manifests and page layouts Nodes/Scene/Shaders/ShaderManifest reads, as
# :/Shaders/<renderer>.json and :/Shaders/<renderer>_layout.json, and the table
# Nodes/Scene/Shaders/PreviewTranslation reads, as :/Shaders/preview_map.json.
set(NatronEngine_SHADER_MANIFEST_DIR "${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Scene/Shaders/manifest")
qt_add_resources(NatronEngine ShaderManifest
    PREFIX "/Shaders"
    BASE "${NatronEngine_SHADER_MANIFEST_DIR}"
    FILES
        "${NatronEngine_SHADER_MANIFEST_DIR}/cycles.json"
        "${NatronEngine_SHADER_MANIFEST_DIR}/cycles_layout.json"
        "${NatronEngine_SHADER_MANIFEST_DIR}/moonray.json"
        "${NatronEngine_SHADER_MANIFEST_DIR}/moonray_layout.json"
        "${NatronEngine_SHADER_MANIFEST_DIR}/preview.json"
        "${NatronEngine_SHADER_MANIFEST_DIR}/preview_layout.json"
        "${NatronEngine_SHADER_MANIFEST_DIR}/preview_map.json"
)
# The kernel node manifest and page layout Nodes/Network/Kernel/KernelNodeLibrary reads, as
# :/Kernel/kernel.json and :/Kernel/kernel_layout.json.
set(NatronEngine_KERNEL_MANIFEST_DIR "${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Network/Kernel/manifest")
qt_add_resources(NatronEngine KernelManifest
    PREFIX "/Kernel"
    BASE "${NatronEngine_KERNEL_MANIFEST_DIR}"
    FILES
        "${NatronEngine_KERNEL_MANIFEST_DIR}/kernel.json"
        "${NatronEngine_KERNEL_MANIFEST_DIR}/kernel_layout.json"
)
qt_add_resources(NatronEngine KernelCatalogue
    PREFIX "/Kernel"
    BASE "${CMAKE_CURRENT_SOURCE_DIR}/Kernel"
    FILES
        "${CMAKE_CURRENT_SOURCE_DIR}/Kernel/KernelCatalogue.json"
)
# GeoMaskBuilder's bundled noise presets, read as :/GeoMask/GeoMaskBuilderPresets.json.
qt_add_resources(NatronEngine GeoMaskBuilderPresets
    PREFIX "/GeoMask"
    BASE "${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry"
    FILES "${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/GeoMaskBuilderPresets.json"
)
# The nodes whose docs/<PluginID>.md is a user-facing reference rather than a developer note
# are bundled as :/Docs/Nodes/<PluginID>.md; Node::makeDocumentation appends it to the node's
# Help page.
set(NatronEngine_NODE_DOCS
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Network/CurveNet/docs/CurveNetwork.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Network/CurveNet/docs/CurveNetConstant.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Network/CurveNet/docs/CurveNetWave.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Network/CurveNet/docs/CurveNetNoise.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Network/CurveNet/docs/CurveNetFetch.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Network/CurveNet/docs/CurveNetImageSample.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Network/CurveNet/docs/CurveNetShape.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Network/CurveNet/docs/CurveNetTrack.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Network/CurveNet/docs/CurveNetCamera.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Network/CurveNet/docs/CurveNetGeometry.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Network/CurveNet/docs/CurveNetProject.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Network/CurveNet/docs/CurveNetExport.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Network/CurveNet/docs/CurveNetLimit.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Network/CurveNet/docs/CurveNetSlope.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Network/CurveNet/docs/CurveNetArea.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Network/CurveNet/docs/CurveNetFilter.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Network/CurveNet/docs/CurveNetLag.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Network/CurveNet/docs/CurveNetSpring.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Network/CurveNet/docs/CurveNetShift.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Network/CurveNet/docs/CurveNetTrim.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Network/CurveNet/docs/CurveNetStretch.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Network/CurveNet/docs/CurveNetResample.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Network/CurveNet/docs/CurveNetCycle.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Network/CurveNet/docs/CurveNetRename.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Network/CurveNet/docs/CurveNetDelete.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Network/CurveNet/docs/CurveNetSwitch.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Network/CurveNet/docs/CurveNetViewer.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Network/CurveNet/docs/CurveNetMerge.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Network/CurveNet/docs/CurveNetMath.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Network/CurveNet/docs/CurveNetBlend.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Network/CurveNet/docs/CurveNetKeyed.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Network/CurveNet/docs/CurveNetLayerMix.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Network/CurveNet/docs/CurveNetKernel.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Network/CurveNet/docs/CurveNetExpression.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Network/CurveNet/docs/CurveKernelGraph.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoGroup.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoAttribCreate.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoAttribDelete.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoAttribPromote.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoFuse.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoPolyExtrude.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoBoolean.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoKernel.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Filter/docs/ImageKernel.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/VolumeKernel.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/VDBSmoothSDF.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/VDBReshapeSDF.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/VDBCombine.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/VDBAnalysis.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/VDBActivate.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/VDBRename.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/VDBVectorMerge.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/VDBVectorSplit.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/VDBWrite.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/VolumeVisualize.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/VolumeBlur.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/VolumeSharpen.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoPython.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoEdit.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoAttribPaint.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoToUSD.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoUVFlatten.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoUVLayout.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoUVEdit.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoTexturePaint.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoTransform.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoPin.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoUVProject.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoPrimitive.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoAttribTransfer.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoRay.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoAttribNoise.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoBend.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoMountain.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoLattice.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoPointDeform.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoAttribBlur.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoAttribFromMap.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoAttribRandomize.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoMaskBuilder.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoMaskByCurve.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoMaskByFeature.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoMaskByGeometry.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoMeasure.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoConnectivity.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoSort.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoConvert.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoCurve.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoFrustumCull.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoCurvePoints.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoTrail.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoPolyBevel.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoPolyReduce.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoRemesh.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoClean.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoResample.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoCarve.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoSweep.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoRevolve.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoDivide.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoTriangulate.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoSmooth.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoPeak.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoCopyToPoints.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoScatter.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoScatterAlign.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoCluster.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoPointTransform.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoPrototypes.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoPrune.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoPaintSurface.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoAttribInterpolate.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/GeoPointsFromVolume.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/docs/Scattering.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Particles/docs/ParticleKernelGraph.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Pyro/docs/PyroBuoyancy.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Pyro/docs/PyroDiffuse.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Pyro/docs/PyroDissipate.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Pyro/docs/PyroDisturb.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Pyro/docs/PyroFieldForce.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Pyro/docs/PyroFieldKernel.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Pyro/docs/PyroMerge.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Pyro/docs/PyroSharpen.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Pyro/docs/PyroShred.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Pyro/docs/PyroSolver.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Pyro/docs/PyroSource.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Pyro/docs/PyroSpeedLimit.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Pyro/docs/PyroTurbulence.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Pyro/docs/PyroVortexConfine.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Pyro/docs/PyroWind.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Pyro/docs/VolumeRasterizeAttributes.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Scene/docs/USDOpenPBR.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Scene/docs/ShaderParameter.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Scene/docs/USDFrustumCull.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Scene/docs/USDScatterInstances.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Scene/docs/ShaderGroup.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Scene/docs/USDLensDistortion.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Scene/docs/USDMaterialBuilder.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Scene/docs/USDEditMaterial.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Scene/docs/USDShaderTweak.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Scene/docs/USDMaterialSettings.md
    ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Scene/docs/USDRenderGeometrySettings.md
)
# tools/shaders/audit_shader_nodes.py names each shader's page after its plug-in ID.
file(GLOB NatronEngine_SHADER_NODE_DOCS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Scene/docs/shaders/*/*.md")
list(SORT NatronEngine_SHADER_NODE_DOCS)
list(APPEND NatronEngine_NODE_DOCS ${NatronEngine_SHADER_NODE_DOCS})
foreach(nodeDoc IN LISTS NatronEngine_NODE_DOCS)
    get_filename_component(nodeDocName ${nodeDoc} NAME)
    set_source_files_properties(${nodeDoc} PROPERTIES QT_RESOURCE_ALIAS ${nodeDocName})
endforeach()
# The help page looks a doc up by plug-in ID, which the curve nodes' IDs do not match to their file names.
set(nodeDocDir "${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Network/CurveNet/docs")
set_source_files_properties("${nodeDocDir}/CurveNetConstant.md" PROPERTIES QT_RESOURCE_ALIAS curve_Constant.md)
set_source_files_properties("${nodeDocDir}/CurveNetWave.md" PROPERTIES QT_RESOURCE_ALIAS curve_Wave.md)
set_source_files_properties("${nodeDocDir}/CurveNetNoise.md" PROPERTIES QT_RESOURCE_ALIAS curve_Noise.md)
set_source_files_properties("${nodeDocDir}/CurveNetFetch.md" PROPERTIES QT_RESOURCE_ALIAS curve_Fetch.md)
set_source_files_properties("${nodeDocDir}/CurveNetImageSample.md" PROPERTIES QT_RESOURCE_ALIAS curve_ImageSample.md)
set_source_files_properties("${nodeDocDir}/CurveNetShape.md" PROPERTIES QT_RESOURCE_ALIAS curve_Shape.md)
set_source_files_properties("${nodeDocDir}/CurveNetTrack.md" PROPERTIES QT_RESOURCE_ALIAS curve_Track.md)
set_source_files_properties("${nodeDocDir}/CurveNetCamera.md" PROPERTIES QT_RESOURCE_ALIAS curve_Camera.md)
set_source_files_properties("${nodeDocDir}/CurveNetGeometry.md" PROPERTIES QT_RESOURCE_ALIAS curve_Geometry.md)
set_source_files_properties("${nodeDocDir}/CurveNetProject.md" PROPERTIES QT_RESOURCE_ALIAS curve_Project.md)
set_source_files_properties("${nodeDocDir}/CurveNetExport.md" PROPERTIES QT_RESOURCE_ALIAS curve_Export.md)
set_source_files_properties("${nodeDocDir}/CurveNetLimit.md" PROPERTIES QT_RESOURCE_ALIAS curve_Limit.md)
set_source_files_properties("${nodeDocDir}/CurveNetSlope.md" PROPERTIES QT_RESOURCE_ALIAS curve_Slope.md)
set_source_files_properties("${nodeDocDir}/CurveNetArea.md" PROPERTIES QT_RESOURCE_ALIAS curve_Area.md)
set_source_files_properties("${nodeDocDir}/CurveNetFilter.md" PROPERTIES QT_RESOURCE_ALIAS curve_Filter.md)
set_source_files_properties("${nodeDocDir}/CurveNetLag.md" PROPERTIES QT_RESOURCE_ALIAS curve_Lag.md)
set_source_files_properties("${nodeDocDir}/CurveNetSpring.md" PROPERTIES QT_RESOURCE_ALIAS curve_Spring.md)
set_source_files_properties("${nodeDocDir}/CurveNetShift.md" PROPERTIES QT_RESOURCE_ALIAS curve_Shift.md)
set_source_files_properties("${nodeDocDir}/CurveNetTrim.md" PROPERTIES QT_RESOURCE_ALIAS curve_Trim.md)
set_source_files_properties("${nodeDocDir}/CurveNetStretch.md" PROPERTIES QT_RESOURCE_ALIAS curve_Stretch.md)
set_source_files_properties("${nodeDocDir}/CurveNetResample.md" PROPERTIES QT_RESOURCE_ALIAS curve_Resample.md)
set_source_files_properties("${nodeDocDir}/CurveNetCycle.md" PROPERTIES QT_RESOURCE_ALIAS curve_Cycle.md)
set_source_files_properties("${nodeDocDir}/CurveNetRename.md" PROPERTIES QT_RESOURCE_ALIAS curve_Rename.md)
set_source_files_properties("${nodeDocDir}/CurveNetDelete.md" PROPERTIES QT_RESOURCE_ALIAS curve_Delete.md)
set_source_files_properties("${nodeDocDir}/CurveNetSwitch.md" PROPERTIES QT_RESOURCE_ALIAS curve_Switch.md)
set_source_files_properties("${nodeDocDir}/CurveNetViewer.md" PROPERTIES QT_RESOURCE_ALIAS curve_Viewer.md)
set_source_files_properties("${nodeDocDir}/CurveNetMerge.md" PROPERTIES QT_RESOURCE_ALIAS curve_Merge.md)
set_source_files_properties("${nodeDocDir}/CurveNetMath.md" PROPERTIES QT_RESOURCE_ALIAS curve_Math.md)
set_source_files_properties("${nodeDocDir}/CurveNetBlend.md" PROPERTIES QT_RESOURCE_ALIAS curve_Blend.md)
set_source_files_properties("${nodeDocDir}/CurveNetKeyed.md" PROPERTIES QT_RESOURCE_ALIAS curve_Keyed.md)
set_source_files_properties("${nodeDocDir}/CurveNetLayerMix.md" PROPERTIES QT_RESOURCE_ALIAS curve_LayerMix.md)
set_source_files_properties("${nodeDocDir}/CurveNetKernel.md" PROPERTIES QT_RESOURCE_ALIAS curve_Kernel.md)
set_source_files_properties("${nodeDocDir}/CurveNetExpression.md" PROPERTIES QT_RESOURCE_ALIAS curve_Expression.md)
set_source_files_properties("${nodeDocDir}/CurveKernelGraph.md" PROPERTIES QT_RESOURCE_ALIAS curve_KernelGraph.md)
qt_add_resources(NatronEngine NodeDocs
    PREFIX "/Docs/Nodes"
    FILES ${NatronEngine_NODE_DOCS}
)
# GeoSubdivide refines through OpenSubdiv's Far library, the one USD's own subdivision uses;
# pxr's package config usually brings the target in already.
if(NOT TARGET OpenSubdiv::osdCPU)
    find_package(OpenSubdiv CONFIG REQUIRED)
endif()

target_link_libraries(NatronEngine
    PUBLIC
        HostSupport
        NatronSerialization
        Boost::headers
        Boost::serialization
        PkgConfig::Cairo
        harfbuzz::harfbuzz
        Freetype::Freetype
        OpenColorIO::OpenColorIO
        $<$<BOOL:${NATRON_GPU}>:NatronGpu>
        CDT
        predicates
        # Public: Geo/GeoVDB.h names openvdb's types, and the tests and the GUI include it.
        OpenVDB::openvdb
    PRIVATE
        ${SHIBOKEN_LIB}
        ncnn
        openvino::runtime
        ${PYSIDE_LIB}
        OpenImageIO::OpenImageIO
        Qt::Core
        Qt::Gui
        Qt::Concurrent
        Qt::Network
        Python3::Module
        ${XDG_LIBS}
        ceres
        hoedown
        mikktspace
        nanovdb
        mv
        openMVG
        tess
        rawspeed::rawspeed
        lensfun::lensfun
        Exiv2::exiv2lib
        SQLite::SQLite3
        ZLIB::ZLIB
        ${CMAKE_DL_LIBS}
        ${NATRON_USD_ENGINE_LIBRARIES}
        usdVol
        # Nodes/Scene/VolumeFields reads VDB grid metadata; the same library USD's hioOpenVDB loads.
        OpenVDB::openvdb
        OpenSubdiv::osdCPU
        zstd::libzstd_shared
)

# rawspeed's camera database, read at run time from <bin>/../Resources/rawspeed beside every
# executable: copied there in the build tree, which the ctest jobs receive whole, and installed
# there in the bundle.
configure_file(${rawspeed_CAMERAS_XML} ${CMAKE_BINARY_DIR}/Resources/rawspeed/cameras.xml COPYONLY)
install(FILES ${rawspeed_CAMERAS_XML} DESTINATION Resources/rawspeed)

# lensfun's lens database, read at run time from <bin>/../Resources/lensfun the same way.
file(GLOB NatronEngine_LENSFUN_DATABASE CONFIGURE_DEPENDS ${lensfun_DATABASE_DIR}/*.xml)
file(REMOVE_RECURSE ${CMAKE_BINARY_DIR}/Resources/lensfun)
file(COPY ${NatronEngine_LENSFUN_DATABASE} DESTINATION ${CMAKE_BINARY_DIR}/Resources/lensfun)
install(FILES ${NatronEngine_LENSFUN_DATABASE} DESTINATION Resources/lensfun)

# darktable's white balance presets, read at run time by RawTemperature from
# <bin>/../Resources/darktable, the same way.
set(NatronEngine_WB_PRESETS_JSON ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Raw/data/wb_presets.json)
configure_file(${NatronEngine_WB_PRESETS_JSON} ${CMAKE_BINARY_DIR}/Resources/darktable/wb_presets.json COPYONLY)
install(FILES ${NatronEngine_WB_PRESETS_JSON} DESTINATION Resources/darktable)

# The plugInfo.json declaring the natron:// live-texture resolver and image reader to OpenUSD,
# registered at startup from <bin>/../Resources/usd/natronLiveTexture (SceneCaches::registerLiveTextures).
set(NatronEngine_LIVE_TEXTURE_PLUGINFO ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Scene/plugInfo.json)
configure_file(${NatronEngine_LIVE_TEXTURE_PLUGINFO} ${CMAKE_BINARY_DIR}/Resources/usd/natronLiveTexture/plugInfo.json COPYONLY)
install(FILES ${NatronEngine_LIVE_TEXTURE_PLUGINFO} DESTINATION Resources/usd/natronLiveTexture)
# USDProject3D's Storm surface, found through that plug-in's resources (USDProject3D::getShaderPath).
set(NatronEngine_PROJECT3D_GLSLFX ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Scene/shaders/natronProject3D.glslfx)
configure_file(${NatronEngine_PROJECT3D_GLSLFX} ${CMAKE_BINARY_DIR}/Resources/usd/natronLiveTexture/natronProject3D.glslfx COPYONLY)
install(FILES ${NatronEngine_PROJECT3D_GLSLFX} DESTINATION Resources/usd/natronLiveTexture)
# The layered UsdPreviewSurface Storm renders painted materials with, found the same way.
set(NatronEngine_LAYERED_PREVIEW_GLSLFX ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Scene/shaders/natronLayeredPreviewSurface.glslfx)
configure_file(${NatronEngine_LAYERED_PREVIEW_GLSLFX} ${CMAKE_BINARY_DIR}/Resources/usd/natronLiveTexture/natronLayeredPreviewSurface.glslfx COPYONLY)
install(FILES ${NatronEngine_LAYERED_PREVIEW_GLSLFX} DESTINATION Resources/usd/natronLiveTexture)
# USDVolumeMaterial's Storm volume shader, found the same way (USDVolumeMaterial::getShaderPath).
set(NatronEngine_VOLUME_GLSLFX ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Scene/shaders/natronVolume.glslfx)
configure_file(${NatronEngine_VOLUME_GLSLFX} ${CMAKE_BINARY_DIR}/Resources/usd/natronLiveTexture/natronVolume.glslfx COPYONLY)
install(FILES ${NatronEngine_VOLUME_GLSLFX} DESTINATION Resources/usd/natronLiveTexture)
# The natrongeo: layer resolver and file format, registered at startup by GeoLayers::registerPlugin.
set(NatronEngine_GEO_LAYER_PLUGINFO ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Geometry/plugInfo.json)
configure_file(${NatronEngine_GEO_LAYER_PLUGINFO} ${CMAKE_BINARY_DIR}/Resources/usd/natronGeo/plugInfo.json COPYONLY)
install(FILES ${NatronEngine_GEO_LAYER_PLUGINFO} DESTINATION Resources/usd/natronGeo)
set(NatronEngine_LENS_PLUGINFO ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Scene/lens/plugInfo.json)
set(NatronEngine_LENS_SCHEMA ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Scene/lens/generatedSchema.usda)
configure_file(${NatronEngine_LENS_PLUGINFO} ${CMAKE_BINARY_DIR}/Resources/usd/natronLens/plugInfo.json COPYONLY)
configure_file(${NatronEngine_LENS_SCHEMA} ${CMAKE_BINARY_DIR}/Resources/usd/natronLens/generatedSchema.usda COPYONLY)
install(FILES ${NatronEngine_LENS_PLUGINFO} ${NatronEngine_LENS_SCHEMA} DESTINATION Resources/usd/natronLens)

# Serves live textures to OIIO in the Cycles delegate and in MoonRay's execComp, found at run time from
# <bin>/../lib/oiio (SceneCaches::registerLiveTextures). A separate library as execComp loads it too.
# Not named "natron": OIIO's EXR writer drops metadata prefixed with a format's name, natron:outputHash
# included.
add_library(NatronLiveTextureOiio MODULE Nodes/Scene/LiveTextureOiio/natronimageio.cpp)
set_target_properties(NatronLiveTextureOiio PROPERTIES
    PREFIX ""
    OUTPUT_NAME natronlive.imageio
    LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib/oiio)
target_link_libraries(NatronLiveTextureOiio PRIVATE OpenImageIO::OpenImageIO)
add_dependencies(NatronEngine NatronLiveTextureOiio)
install(TARGETS NatronLiveTextureOiio LIBRARY DESTINATION lib/oiio)

# darktable's noise profiles, read at run time by DenoiseProfiled from the same directory.
set(NatronEngine_NOISE_PROFILES_JSON ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Filter/data/noiseprofiles.json)
configure_file(${NatronEngine_NOISE_PROFILES_JSON} ${CMAKE_BINARY_DIR}/Resources/darktable/noiseprofiles.json COPYONLY)
install(FILES ${NatronEngine_NOISE_PROFILES_JSON} DESTINATION Resources/darktable)

# The Shader View's shader ball, built by tools/shaders/make_shader_ball.py and referenced at run
# time from <bin>/../Resources/shaderball.
set(NatronEngine_SHADER_BALL_USDC ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Scene/Shaders/data/standard_shader_ball.usdc)
configure_file(${NatronEngine_SHADER_BALL_USDC} ${CMAKE_BINARY_DIR}/Resources/shaderball/standard_shader_ball.usdc COPYONLY)
install(FILES ${NatronEngine_SHADER_BALL_USDC} DESTINATION Resources/shaderball)

# Some Linux dependencies (notably Qt) can expose the distribution FreeType
# before this static library's transitive link interface is expanded.  The
# ASWF image also provides HarfBuzz and a newer, ABI-compatible FreeType under
# /usr/local; loading the distribution library first wins by SONAME and leaves
# HarfBuzz's newer FT_* references unresolved.  Promote this ordered pair to
# direct dependencies of every final NatronEngine consumer so the matching
# /usr/local FreeType is selected before any indirect system copy.
if(UNIX AND NOT APPLE AND CMAKE_VERSION VERSION_GREATER_EQUAL 3.24)
    set_property(TARGET NatronEngine APPEND PROPERTY
        INTERFACE_LINK_LIBRARIES_DIRECT
        harfbuzz::harfbuzz
        Freetype::Freetype
    )
endif()

if(WIN32)
    #System library is required on windows to map network share names from drive letters
    target_link_libraries(NatronEngine PRIVATE mpr)
endif()

target_include_directories(NatronEngine
    PUBLIC
        ../Global/glad$<IF:$<CONFIG:Debug>,Deb,Rel>/include
    PRIVATE
        ${PYSIDE_INCLUDE_DIRS}/QtCore
        ${CMAKE_CURRENT_BINARY_DIR}
        .
        ..
        ../Global
        ../libs/Eigen3
        ../libs/SequenceParsing
        ../libs/xxhash
        ${X11_INCLUDE_DIR}
        # ncnn's exported target only adds include/ncnn, and the sources include <ncnn/...>.
        ${NATRON_NCNN_ROOT}/include
)
if(NATRON_GPU)
    target_compile_definitions(NatronEngine PUBLIC NATRON_HAVE_GPU=1)
endif()
if(NATRON_MOONRAY_PREFIX)
    set_property(SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Scene/MoonRayRuntime.cpp APPEND PROPERTY COMPILE_DEFINITIONS
        NATRON_MOONRAY_PREFIX="${NATRON_MOONRAY_PREFIX}")
    # MoonRay logs through log4cplus; linking the copy it loads lets a render take its log.
    find_package(log4cplus CONFIG REQUIRED)
    target_link_libraries(NatronEngine PRIVATE log4cplus::log4cplus)
    set_property(SOURCE ${CMAKE_CURRENT_SOURCE_DIR}/Nodes/Scene/MoonRayAovs.cpp APPEND PROPERTY COMPILE_DEFINITIONS
        NATRON_HAVE_LOG4CPLUS=1)
endif()
target_compile_definitions(NatronEngine
    PRIVATE
        NATRON_CUSTOM_BUILD_USER_TOKEN="${BUILD_USER_NAME}"
        NATRON_BUILD_NUMBER=0
        NATRON_RAWSPEED_VERSION="${rawspeed_REF}"
        NATRON_LENSFUN_VERSION="${lensfun_REF}"
        QT_NO_KEYWORDS
)
