#!/usr/bin/env bash
# Builds the user docs from docs/user/ with MkDocs Material.
#
# Usage: tools/docs/build.sh [--in-app] [--binary <NatronRenderer>] --out <dir>
#
#   --in-app    Build the offline copy shipped with the app: plain .html URLs,
#               no search and nothing loaded from the web.
#   --binary    Renderer used to generate the node and Python references.
#               Without it, each generated section gets a placeholder page.
#   --out       Directory the built site is written to.
set -euo pipefail

usage() {
    sed -n '2,10s/^# \{0,1\}//p' "$0" >&2
    exit 2
}

in_app=0
binary=""
out=""
while [ $# -gt 0 ]; do
    case "$1" in
        --in-app) in_app=1; shift ;;
        --binary) [ $# -ge 2 ] || usage; binary="$2"; shift 2 ;;
        --out) [ $# -ge 2 ] || usage; out="$2"; shift 2 ;;
        -h|--help) usage ;;
        *) echo "build.sh: unknown argument: $1" >&2; usage ;;
    esac
done
[ -n "$out" ] || usage

if [ -n "$binary" ] && [ ! -x "$binary" ]; then
    echo "build.sh: --binary is not an executable file: $binary" >&2
    exit 2
fi

repo_root="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
docs_root="${repo_root}/docs/user"
work_dir="${repo_root}/build/docs"
src_dir="${work_dir}/src"
venv_dir="${work_dir}/venv"

mkdir -p "$(dirname "$out")"
out="$(cd "$(dirname "$out")" && pwd)/$(basename "$out")"

ensure_venv() {
    local stamp="${venv_dir}/.requirements"
    if [ -x "${venv_dir}/bin/mkdocs" ] && cmp -s "${docs_root}/requirements.txt" "$stamp"; then
        return
    fi
    echo "Installing docs toolchain into ${venv_dir}"
    local pip=("${venv_dir}/bin/python" -m pip)
    if ! python3 -m venv --clear "$venv_dir" >/dev/null 2>&1; then
        # Debian without python3-venv has no ensurepip; the host pip can
        # still install into a bare venv through --python.
        python3 -m venv --clear --without-pip "$venv_dir"
        pip=(python3 -m pip --python "${venv_dir}/bin/python")
    fi
    "${pip[@]}" install --disable-pip-version-check --quiet \
        -r "${docs_root}/requirements.txt"
    cp "${docs_root}/requirements.txt" "$stamp"
}

write_placeholder() {
    local slot="$1" text="$2"
    mkdir -p "$slot"
    printf '%s\n' "$text" > "${slot}/index.md"
}

# Arguments: <renderer> <slot dir>.
generate_node_reference() {
    write_placeholder "$2" "# Nodes"$'\n\n'"The node reference is not generated yet."
}

# Arguments: <renderer> <slot dir>.
generate_python_reference() {
    write_placeholder "$2" "# Python"$'\n\n'"The Python API reference is not generated yet."
}

fill_generated_slots() {
    local nodes_slot="${src_dir}/content/reference/nodes"
    local python_slot="${src_dir}/content/python"
    if [ -n "$binary" ]; then
        generate_node_reference "$binary" "$nodes_slot"
        generate_python_reference "$binary" "$python_slot"
    else
        write_placeholder "$nodes_slot" "# Nodes"$'\n\n'"The node reference is generated from a Natron build; this copy was built without one."
        write_placeholder "$python_slot" "# Python"$'\n\n'"The Python API reference is generated from a Natron build; this copy was built without one."
    fi
}

write_config() {
    local config="${src_dir}/mkdocs.yml"
    {
        printf 'INHERIT: %s\n' "${docs_root}/mkdocs.yml"
        printf 'docs_dir: content\n'
        printf 'site_dir: %s\n' "$out"
        if [ "$in_app" -eq 1 ]; then
            # Search is off because its worker cannot load from file://, and
            # Material's offline plugin, which works around that, injects a
            # script from unpkg.com. An empty site_url keeps canonical links
            # and the sitemap from pointing at the web.
            printf 'site_url: ""\n'
            printf 'use_directory_urls: false\n'
            printf 'theme:\n  font: false\n'
            printf 'plugins:\n  search:\n    enabled: false\n'
        fi
    } > "$config"
}

ensure_venv

rm -rf -- "$src_dir"
mkdir -p "$src_dir"
cp -R "${docs_root}/content" "${src_dir}/content"
fill_generated_slots
write_config

NO_MKDOCS_2_WARNING=1 "${venv_dir}/bin/mkdocs" build --strict --clean -f "${src_dir}/mkdocs.yml"
echo "Docs written to ${out}"
