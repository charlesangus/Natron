#!/usr/bin/env bash
# Renders a fog box behind 50% presence cards through hdMoonray over Arras (progressive) and in batch
# moonray, then checks the deep output: volume segments with zback > z, flatten(deep) against the
# flat beauty, batch and progressive sample counts, fog kept behind the cards, and that Natron's
# Deep Z Tolerance default keeps the overlapping cards' layers apart.
#
#   tools/moonray-deep/fog-probe.sh [--size N] [--pixel-samples N] [--count-tolerance F] [--natron-tolerance F] [--compile-only]
#
# Runs in the published dev image for this tree's Dockerfile pin (tools/ci/local/dev-image-tag.sh);
# NATRON_DEV_IMAGE names another. Results land in tools/moonray-deep/out.
set -u
here="$(cd "$(dirname "$0")" && pwd)"
root="$(cd "$here/../.." && pwd)"
image="${NATRON_DEV_IMAGE:-$("$root/tools/ci/local/dev-image-tag.sh" "$root")}"
out="$here/out"
size=128
pixel_samples=4
count_tolerance=0.05
compile_only=0
natron_tolerance=
while [ $# -gt 0 ]; do
    case "$1" in
        --size) size="$2"; shift ;;
        --pixel-samples) pixel_samples="$2"; shift ;;
        --count-tolerance) count_tolerance="$2"; shift ;;
        --natron-tolerance) natron_tolerance="$2"; shift ;;
        --compile-only) compile_only=1 ;;
        *) echo "unknown argument $1"; exit 2 ;;
    esac
    shift
done

finish() {
    echo "FOG PROBE: $1"
    exit "$2"
}

if [ -z "$natron_tolerance" ]; then
    # Fallback for runs without --natron-tolerance: the default is a float literal on the sceneVariable line.
    natron_tolerance="$(grep -m1 'sceneVariable("deep_z_tolerance"' "$root/Engine/Nodes/Scene/MoonRaySettings.cpp" \
        | grep -oE 'VtValue\( *[0-9.]+([eE][-+]?[0-9]+)?f? *\)' | grep -oE '[0-9.]+([eE][-+]?[0-9]+)?' | head -n1)"
fi
case "$natron_tolerance" in
    ''|*[!0-9.eE+-]*) finish "FAILED (no deep_z_tolerance default in MoonRaySettings.cpp; pass --natron-tolerance F)" 1 ;;
esac
tight_tolerance=0.0001
moonray_tolerance=2
tolerances=("$natron_tolerance" "$tight_tolerance" "$moonray_tolerance")
case " ${tolerances[*]} " in
    *" 0.01 "*) ;;
    *) tolerances+=(0.01) ;;
esac
echo "image $image; Natron's deep_z_tolerance $natron_tolerance"

mkdir -p "$out/wrap"
find "$out" -maxdepth 1 -type f \( -name '*.exr' -o -name '*.rdla' -o -name '*.log' -o -name '*.done' \) -delete

in_image() {
    docker run --rm --user "$(id -u):$(id -g)" -e HOME=/tmp -v "${root}:${root}" -w "$here" \
        --entrypoint bash "$image" -c "$1" 2>&1 | grep -v -E 'CUDA|NVIDIA|^$|=====|license|Container|GPU|docs.nvidia'
    return "${PIPESTATUS[0]}"
}

cxx=/opt/rh/gcc-toolset-14/root/usr/bin/g++
mr_flags="-mavx2 -D__cdecl= -DPLATFORM_UNIX -DPLATFORM_LINUX -DTBB_SUPPRESS_DEPRECATED_MESSAGES -DBOOST_DISABLE_ASSERTS"
in_image "set -e
py_inc=\$(python3 -c 'import sysconfig; print(sysconfig.get_paths()[\"include\"])')
$cxx -std=gnu++20 -O1 -w -pthread -I/usr/local/include -I\"\$py_inc\" mr_probe.cpp -o out/mr_probe \
    -L/usr/local/lib -lusd_hdx -lusd_hd -lusd_usdImaging -lusd_usdGeom -lusd_usdShade -lusd_usd -lusd_sdf \
    -lusd_pcp -lusd_cameraUtil -lusd_hf -lusd_gf -lusd_vt -lusd_tf -lusd_plug -lusd_arch -lusd_trace \
    -lusd_work -lusd_python -ltbb -lpython3.13 -lOpenImageIO -lOpenImageIO_Util
$cxx -std=gnu++20 -O1 -w -fPIC -shared $mr_flags -I/opt/moonray/include -I/usr/local/include mr_shim.cpp \
    -o out/mr_shim.so -L/opt/moonray/lib64 -Wl,-rpath,/opt/moonray/lib64 -lrendering_rndr -lrendering_pbr -lscene_rdl2 -ldl
python3 -I $here/fog_probe.py scene $out/fog_scene.usda" > "$out/compile.log" \
    || { tail -30 "$out/compile.log"; finish "FAILED (compile or scene, see out/compile.log)" 1; }
[ "$compile_only" = 1 ] && finish "COMPILED" 0

# Arras spawns execComp from PATH, so a wrapper first on PATH puts the shim into mcrt only.
cat > "$out/wrap/execComp" <<EOF
#!/bin/sh
LD_PRELOAD="$out/mr_shim.so\${LD_PRELOAD:+:\$LD_PRELOAD}" exec /opt/moonray/bin/execComp "\$@"
EOF
chmod +x "$out/wrap/execComp"

moonray_env="export RDL2_DSO_PATH=/opt/moonray/rdl2dso ARRAS_SESSION_PATH=/opt/moonray/sessions \
ARRAS_OS_DISTRIBUTION=linux ARRAS_OS_VERSION=unknown PATH=$out/wrap:/opt/moonray/bin:\$PATH \
PXR_PLUGINPATH_NAME=/opt/moonray/plugin/pxr"

echo "== Arras progressive, deep RenderOutput on beauty"
in_image "$moonray_env MOONRAY_DEEP_SHIM_LOG=$out/progressive.shim.log MOONRAY_DEEP_SHIM_DONE=$out/progressive.shim.done
timeout 1200 ./out/mr_probe --scene $out/fog_scene.usda --out $out --tag progressive --size $size \
    --pixel-samples $pixel_samples --shim-done $out/progressive.shim.done \
    --scene-var deep_z_tolerance=$natron_tolerance" > "$out/progressive.log"
rc=$?
grep -E '^render |^  (aov|rmse|mcrt|TF_ERROR|TF_FATAL)' "$out/progressive.log"
[ -f "$out/progressive.shim.log" ] && sed 's/^/  shim: /' "$out/progressive.shim.log"
[ "$rc" = 0 ] && [ -f "$out/progressive.shim.done" ] \
    || finish "FAILED (progressive render, see out/progressive.log)" 1
grep -q '\["deep_z_tolerance"\]' "$out/progressive_scene.rdla" \
    || finish "FAILED (deep_z_tolerance did not reach hdMoonray's scene variables)" 1

# Docker seccomp rejects the mbind() that batch auto-affinity issues.
script="set -e
$moonray_env
"
for tol in "${tolerances[@]}"; do
    cat > "$out/batch_$tol.rdla" <<EOF
SceneVariables { ["deep_z_tolerance"] = $tol }
RenderOutput("/_outputs/beauty") { ["file_name"] = "$out/batch_${tol}_deep.exr" }
RenderOutput("/_outputs/alpha") { ["file_name"] = "$out/batch_${tol}_alpha.exr" }
EOF
    script+="timeout 1200 moonray -in $out/progressive_scene.rdla -in $out/batch_$tol.rdla \
-out $out/batch_${tol}_main.exr -exec_mode auto -threads \$(nproc) -auto_affinity off -mem_affinity off \
> $out/batch_$tol.log 2>&1 || { tail -20 $out/batch_$tol.log; exit 1; }
"
done
echo "== batch moonray on the same RDL at deep_z_tolerance ${tolerances[*]}"
in_image "$script" || finish "FAILED (batch render, see out/batch_*.log)" 1

echo "== checks"
in_image "python3 -I $here/fog_probe.py check $out $natron_tolerance $tight_tolerance $moonray_tolerance \
    --count-tolerance $count_tolerance" | tee "$out/check.log"
[ "${PIPESTATUS[0]}" = 0 ] || finish "FAILED (see out/check.log)" 1
finish "OK" 0
