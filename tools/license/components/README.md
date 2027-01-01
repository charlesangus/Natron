Natron binaries include components from the following libraries:

# Main components

* Python (Modified BSD) https://www.python.org/download/releases/2.7/license/
* PySide (LGPL 2.1) https://wiki.qt.io/About_PySide
* libshiboken (LGPL 2.1) https://github.com/qtproject/pyside-shiboken
* Qt (LGPL 2.1 with Qt LGPL Exception) http://doc.qt.io/qt-4.8/lgpl.html
* Boost (Boost Software License) http://www.boost.org/users/license.html
* Cairo (LGPL 2.1) http://cairographics.org/
* GLAD (MIT) http://glad.dav1d.de/
* GLFW (libpng/zlib license) http://www.glfw.org/
* Lucide icons (ISC; Feather-derived glyphs MIT) https://github.com/lucide-icons/lucide
* openfx (Modified BSD) https://github.com/ofxa/openfx
* openfx-io (GPLv2) https://github.com/NatronGitHub/openfx-io
* openfx-misc (GPLv2) https://github.com/NatronGitHub/openfx-misc
* openfx-arena (GPLv2) https://github.com/NatronGitHub/openfx-arena
* openfx-gmic (CeCILL-C, LGPL-like) https://github.com/NatronGitHub/openfx-gmic
* Eigen 3 (MPL 2.0) http://eigen.tuxfamily.org/
* Ceres Solver (New BSD) http://ceres-solver.org/
* gflags (New BSD) http://gflags.github.io/gflags/
* glog (New BSD) https://github.com/google/glog
* libmv (BSD) https://developer.blender.org/project/profile/59/
* openMVG (MPL 2.0) http://imagine.enpc.fr/~moulonp/openMVG/
* qhttpserver (BSD) https://github.com/nikhilm/qhttpserver
* hoedown (BSD) https://github.com/hoedown/hoedown
* libtess (SGI Free Software License B, X11-like) ftp://ftp.freedesktop.org/pub/mesa/glu/
* MikkTSpace (zlib) https://github.com/mmikk/MikkTSpace -- the tangent space the texture bake's normal maps are encoded in, compiled unchanged from libs/mikktspace at commit 3e895b49d05ea07e4c2133156cfa94369e19e409 (LICENSE-mikktspace.txt)
* rawspeed (LGPL 2.1) https://github.com/darktable-org/rawspeed -- the camera raw decoder, linked statically into Natron at commit c835b05aecfacb7343f7c424abd620aa12116c3f (the revision darktable release-5.6.2 pins); its camera database, cameras.xml, ships under Resources/rawspeed
* pugixml (MIT) https://pugixml.org (used by Natron via rawspeed, to read cameras.xml)
* lensfun (LGPL 3.0) https://lensfun.github.io -- the lens correction library, linked statically into Natron at commit 052c3ec6380aaa172caa6d7ea3a5eaafe0b052da of its master branch (LICENSE-LGPL-3.0.txt, which supplements LICENSE-GPL-3.0.txt)
* lensfun lens database (CC BY-SA 3.0) https://github.com/lensfun/lensfun/tree/052c3ec6380aaa172caa6d7ea3a5eaafe0b052da/data/db -- data/db of the same lensfun commit, copied unchanged and shipped under Resources/lensfun; the lens profiles LensCorrect reads (LICENSE-CC-BY-SA-3.0.txt)
* ASWF Standard Shader Ball (CC BY 4.0; geometry and textures Chris Rydalch, specification and validation André Mazzone, original scene Thomas Anagnostou) https://github.com/usd-wg/assets/tree/main/full_assets/StandardShaderBall -- version 1.2, trimmed to the ball, its meshes refined and rescaled, materials replaced by a neutral grey and converted to binary USD by tools/shaders/make_shader_ball.py; shipped under Resources/shaderball as the Shader View's Shader Ball (LICENSE-ASWF-Standard-Shader-Ball.txt)
* darktable (GPL 3.0 or later) https://www.darktable.org -- the raw processing nodes are ported from darktable release-5.6.2 (commit 20891f6c6fa7be995e5bf9dff9d1ee5062051773) and keep darktable's copyright headers
* darktable white balance presets (GPL 3.0 or later; values originally from UFRaw, Copyright 2004-2013 Udi Fuchs, GPL 2.0 or later) https://github.com/darktable-org/darktable/blob/release-5.6.2/data/wb_presets.json -- data/wb_presets.json of darktable release-5.6.2, copied unchanged to Engine/Nodes/Raw/data/wb_presets.json and shipped under Resources/darktable; RawTemperature's camera presets
* darktable noise profiles (GPL 3.0 or later) https://github.com/darktable-org/darktable/blob/release-5.6.2/data/noiseprofiles.json -- data/noiseprofiles.json of darktable release-5.6.2, copied unchanged to Engine/Nodes/Filter/data/noiseprofiles.json and shipped under Resources/darktable; DenoiseProfiled's camera noise profiles
* houdini-meadow mask presets (GPL 3.0) https://github.com/beatreichenbach/houdini-meadow/blob/729d02c4c5630ee1e3834e5794c81ab98a76f646/node/presets.json -- node/presets.json at commit 729d02c4c5630ee1e3834e5794c81ab98a76f646, copied to Engine/Nodes/Geometry/GeoMaskBuilderPresets.json and compiled in as a Qt resource, with the ramp keys of streaks_1, scales_1, patches_0, spread_0 and spread_1 retuned to Natron's noise value spread; GeoMaskBuilder's built-in noise presets
* darktable rotate and perspective (GPL 3.0 or later) https://github.com/darktable-org/darktable/blob/release-5.6.2/src/iop/ashift.c -- AutoStraighten's homography, crop, line construction and fit (Engine/Nodes/Transform/AshiftFit.*, AshiftLines.*, AutoStraighten.*) are ported from src/iop/ashift.c of darktable release-5.6.2; its guide lines are drawn by the user, and darktable's line segment detector (ashift_lsd.c, AGPL) is not used
* nmsimplex (MIT, Copyright Michael F. Hutt) https://github.com/darktable-org/darktable/blob/release-5.6.2/src/iop/ashift_nmsimplex.c -- the Nelder-Mead simplex in Engine/Nodes/Transform/AshiftFit.cpp, ported from darktable's copy
* yaml-cpp (MIT) https://github.com/jbeder/yaml-cpp
* ncnn (BSD-3-Clause) https://github.com/Tencent/ncnn -- the neural network inference engine behind the Vulkan AI models, linked statically into Natron; its licence text ships as lib/ncnn/LICENSE.txt (LICENSE-ncnn.txt)
* OpenVINO (Apache-2.0) https://github.com/openvinotoolkit/openvino -- the CPU inference runtime for the ONNX AI models, shipped as shared libraries with its plugins; its licence texts ship under lib/openvino (LICENSE-Apache-2.0.txt)
* FastNoise2 (MIT) https://github.com/Auburn/FastNoise2 -- the noise generators in libs/noise (CPU) and Engine/Gpu/Kernels/noisecore.slang (GPU) are ported from FastNoise2 at commit 721400f9560831be2fc9790be9b72c44bee7d33f
* LZF stream format (liblzf, BSD-2-Clause or GPL-2.0-or-later, Copyright Marc Alexander Lehmann) http://oldhome.schmorp.de/marc/liblzf.html -- Engine/Nodes/IO/LayeredDocs/Lzf.* is an independent implementation written from the liblzf stream format, to read Krita's compressed tiles; no liblzf code is copied
* OpenRaster (specification, https://www.openraster.org), Adobe Photoshop File Format Specification, and GIMP's XCF specification (devel-docs/xcf.txt) -- the ORA, PSD/PSB and XCF readers in Engine/Nodes/IO/LayeredDocs are written from these format descriptions; no code from GIMP, Krita or Photoshop-related libraries is used

Natron itself is GPL 2.0 or later. Because the raw nodes ported from darktable are GPL 3.0 or
later, the Natron binaries as a whole are distributed under the terms of the GPL 3.0
(LICENSE-GPL-3.0.txt); rawspeed's LGPL 2.1, lensfun's LGPL 3.0 and pugixml's MIT licence are all compatible
with that. The lensfun database is data, not code, and keeps its own CC BY-SA 3.0 licence; the shader ball likewise keeps its CC BY 4.0 licence.

# Additional dependencies

## openfx-misc

* Mesa (MIT) http://www.mesa3d.org
* TinyThread++ (libpng/zlib License) http://tinythreadpp.bitsnbites.eu/
* CImg (CeCILL-C, LGPL-like) http://cimg.eu/

## openfx-io

* OpenImageIO (Modified BSD) https://openimageio.org
* OpenColorIO (Modified BSD) http://opencolorio.org/License.html
* FFmpeg (LGPL 2.1) https://www.ffmpeg.org/legal.html
* SeExpr (modified Apache 2.0) http://www.disneyanimation.com/technology/seexpr.html
* pstream (Boost Software License) http://pstreams.sourceforge.net

### Video codecs and formats

* x264 (GPLv2) http://www.videolan.org/developers/x264.html (used by openfx-io via FFmpeg) 
* x265 (GPLv2) http://x265.org/ (used by openfx-io via FFmpeg) 
* libogg (3-clause BSD) https://xiph.org/ogg/ (used by openfx-io via FFmpeg)
* libvorbis (3-clause BSD) https://xiph.org/vorbis/ (used by openfx-io via FFmpeg)
* libtheora (3-clause BSD) http://www.theora.org/ (used by openfx-io via FFmpeg)
* libspeex (3-clause BSD) http://www.speex.org/ (used by openfx-io via FFmpeg)
* libopus (3-clause BSD) http://opus-codec.org/ (used by openfx-io via FFmpeg)
* libmodplug (Public Domain) http://modplug-xmms.sourceforge.net/ (used by openfx-io via FFmpeg) 
* libmp3lame (LGPL 2.1) http://lame.sourceforge.net/ (used by openfx-io via FFmpeg) 
* openh264 (BSD) http://www.openh264.org/ (used by openfx-io via FFmpeg)
* orc (BSD) http://code.entropywave.com/orc/ (used by openfx-io via FFmpeg and schroedinger) 
* Snappy (3-clause BSD) http://diracvideo.org/ (used by openfx-io via FFmpeg) 

### Image formats

* OpenEXR & IlmBase (Modified BSD)  http://www.openexr.com/license.html (used by openfx-io via OpenImageIO) 
* libtiff (Modified BSD) http://www.remotesensing.org/libtiff (used by openfx-io via OpenImageIO) 
* libpng (libpng/zlib License) http://www.libpng.org (used by openfx-io via OpenImageIO and openfx-arena via ImageMagick)
* libjpeg (Modified BSD) http://ijg.org (used by openfx-io via OpenImageIO, and by Natron via rawspeed for lossy DNG) 
* openjpeg (2-clauses BSD) http://www.openjpeg.org (used by openfx-io via OpenImageIO) 
* webp (Modified BSD) https://developers.google.com/speed/webp (used by openfx-io via OpenImageIO) 
* HDF5 (Modified BSD) https://www.hdfgroup.org/HDF5 (used by openfx-io via OpenImageIO) 
* Field3D (Modified BSD) https://github.com/imageworks/Field3D (used by openfx-io via OpenImageIO) 
* GIFLIB (X Consortium-like licence) http://giflib.sourceforge.net (used by openfx-io via OpenImageIO) 
* LibRaw (LGPL 2.1 or CDDL 1.0 license) http://www.libraw.org (used by openfx-io via OpenImageIO) 
* JasPer (MIT) http://www.ece.uvic.ca/~frodo/jasper/ (used by openfx-io via LibRaw) 

## openfx-arena

* ImageMagick (Apache 2.0 with attribution clause) http://www.imagemagick.org/script/license.php
* fontconfig (Modified BSD) http://www.freedesktop.org/wiki/Software/fontconfig/
* Pango (LGPL 2.1) http://www.pango.org/
* Little CMS (MIT) http://www.littlecms.com/
* libzip (BSD) http://www.nih.at/libzip/
* lodepng (zlib) http://lodev.org/lodepng/
* Cairo (LGPL 2.1) http://cairographics.org/
* libxml (MIT) http://www.xmlsoft.org/

The SVG, PDF and CorelDRAW readers are built off, so the bundle links none
of librsvg (LGPL 2.1), poppler (GPL 2.0), librevenge (MPL 2.0) or libcdr
(MPL 2.0). Poppler in particular is excluded deliberately, not incidentally:
linking it would make Arena.ofx GPL-2.0 outright. Re-enabling any of those
readers means restoring its entry here.

## openfx-gmic

* G'MIC (CeCILL-C, LGPL-like) http://gmic.eu/
* CImg (CeCILL-C, LGPL-like) http://cimg.eu/
* FFTW (GPLv2) http://www.fftw.org/

## Indirect dependencies

* TinyXML (libpng/zlib license) http://www.sourceforge.net/projects/tinyxml (used by openfx-io via OpenColorIO and openfx-arena via OpenColorIO)
* FreeType (Modified BSD) http://git.savannah.gnu.org/cgit/freetype/freetype2.git/plain/docs/FTL.TXT (used by Natron, openfx-io and openfx-arena via Cairo, ImageMagick and OpenImageIO) 
* Expat (MITX) http://expat.sourceforge.net/ (used by openfx) 
* Pixman (MIT) http://www.pixman.org/ (used by Natron and openfx-arena via Cairo)
* libmng (libpng/zlib License) http://www.libpng.org/pub/mng/ (used by Qt)
* OpenSSL (Apache 1.0 or 4-clause BSD) http://www.openssl.org (used by Qt and Python)
* gdk_pixbuf (LGPL 2.1) https://developer.gnome.org/gdk-pixbuf/stable/ (used by openfx-arena via librsvg)
* Little CMS (MIT) http://www.littlecms.com/ (used by Qt and openfx-io via libmng and LibRaw)
* libcroco (LGPL 2.1) https://github.com/GNOME/libcroco (used by openfx-arena via librsvg)
* GLib (LGPL 2.1) http://www.gtk.org (used by Qt and openfx-arena via libcroco, harfbuzz, Pango, librsvg)
* HarfBuzz (MIT) http://www.freedesktop.org/wiki/Software/HarfBuzz/ (used by Qt and openfx-arena via Pango)
* libffi (MIT) https://sourceware.org/libffi/ (used Python and openfx-arena via GLib)
* ICU (MIT) http://www.icu-project.org/ (used by Boost and openfx-arena via libcdr)
* Graphite (LGPL 2.1) http://graphite.sil.org (used by openfx-arena via HarfBuzz)
* libedit (BSD) http://thrysoee.dk/editline/ (used by Python) 
* Berkeley DB (AGPLv3) http://www.oracle.com/us/products/database/berkeley-db (used by Python) 
* SQLite (Public Domain) https://www.sqlite.org/ (used by Python)
* bzip2 (Modified BSD) http://www.bzip.org (used by Natron, openfx-io and openfx-arena via FreeType and FFmpeg) 
* liblzma (Public Domain) http://tukaani.org/xz/ (used by openfx-io and openfx-arena via FFmpeg and libxml) 
* zlib (libpng/zlib License) http://www.zlib.net/ (used by Natron via rawspeed for deflate DNG, among others)
* libiconv (LGPL 2.1) https://www.gnu.org/software/libiconv/
* libintl (LGPL 2.1) https://www.gnu.org/software/gettext/
* ncurses (LGPL 2.1) https://www.gnu.org/software/ncurses/

