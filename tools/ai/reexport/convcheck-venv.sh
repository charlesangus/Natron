# Sourced by the VM scripts. setup_convcheck_venv makes $CHECK_WORK/venv with the converter's and
# the bench's pins and writes its pip freeze to $OUT/pip-freeze-convcheck.txt; the caller sets UV, PY
# ($CHECK_WORK/venv/bin/python), CHECK_WORK and OUT.
setup_convcheck_venv() {
    mkdir -p "$CHECK_WORK"
    if [ ! -x "$PY" ]; then
        "$UV" venv -q --clear --python 3.12 "$CHECK_WORK/venv" || return 1
    fi
    "$UV" pip install -q --python "$PY" --index-url https://download.pytorch.org/whl/cpu torch==2.6.0 &&
        "$UV" pip install -q --python "$PY" pnnx==20261020 onnx==1.23.2 onnxruntime==1.32.0 ncnn==1.0.20261020 \
            openvino==2026.5.0 numpy pillow tqdm &&
        "$UV" pip freeze --python "$PY" >"$OUT/pip-freeze-convcheck.txt"
}
