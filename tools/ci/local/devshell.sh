#!/usr/bin/env bash
#
# Start -- or exec into, if already running -- a long-lived dev container
# built from the published natron-dev image (see tools/ci/local/Dockerfile and
# dev-image-tag.sh). The point of this script is that container start cost (pulling/creating the
# container, warming caches) is paid once, not on every build/test
# invocation, so this always reuses one running container per repo
# checkout rather than starting a fresh one each time.
#
# Usage:
#   tools/ci/local/devshell.sh                 # interactive shell in the container
#   tools/ci/local/devshell.sh <cmd> [args...]  # run a command, propagate its exit code
#   tools/ci/local/devshell.sh --recreate       # force-recreate the container (e.g. after
#                                                # the image changes), then continue as above
#   tools/ci/local/devshell.sh --gpu [...]      # use the GPU container instead (see below)
#
# --gpu (or NATRON_DEV_GPU=1 in the environment, which is how build.sh/test.sh
# reach it, since they re-exec through this script without flags) selects a
# separate container, "natron-dev-gpu" by default, for work that needs the
# host GPU through Vulkan: it refuses to start unless a /dev/dri render node
# is readable and writable. It is a
# separate container so the normal one keeps its environment unchanged.
#
#   NATRON_DEV_GPU=1 tools/ci/local/test.sh ctest release
#
# The container name defaults to "natron-dev" and can be overridden with
# NATRON_DEV_CONTAINER, e.g. to give a second git worktree of this repo its
# own container and caches:
#
#   NATRON_DEV_CONTAINER=natron-dev-wt2 tools/ci/local/devshell.sh
#
# NATRON_DEVSHELL_NO_BUILD=1 makes a failed image pull an error instead of a
# local `docker build` (hours for the heavy renderers); callers that must stay
# quick, like the pre-commit hook, set it:
#
#   NATRON_DEVSHELL_NO_BUILD=1 tools/ci/local/devshell.sh true
#
# To fully tear down a container and its caches (rare -- normally you just
# want --recreate, which keeps the ccache dir/home volume):
#   docker rm -f "${NATRON_DEV_CONTAINER:-natron-dev}"
#   rm -rf .ccache
#   docker volume rm "${NATRON_DEV_CONTAINER:-natron-dev}-home"
#
# An optional shared ccache remote storage is read from .local/ccache-remote in
# the main checkout (see "Remote cache" in tools/ci/local/README.md): the URL is
# url= or else docker_url=, the network is network= or else, for docker_url,
# docker_default. Without that file every build stays local-only.
#
# The container this script creates always has NATRON_IN_CONTAINER=1 set (see
# the `docker run -e NATRON_IN_CONTAINER=1 ...` below). build.sh/test.sh use
# that as the explicit, unambiguous "we are already inside the dev container,
# do not re-exec through this script again" signal -- see their comments for
# why this exists alongside (not instead of) inferring the same thing from
# CI.

set -euo pipefail

# The published image CI also runs in; dev-image-tag.sh is the one definition
# of its tag. It is pulled, or built locally when the pull fails, only when the
# container is created: a running container is never touched.
IMAGE="$("$(dirname "${BASH_SOURCE[0]}")/dev-image-tag.sh")"
# Older commands and tools/gpu-spike/run-bench.sh name the image this way, so
# whatever image the container is made from is also tagged under it.
LOCAL_IMAGE="natron-dev:2027-clang21.1"

RECREATE=0
GPU="${NATRON_DEV_GPU:-0}"
while [[ "$#" -gt 0 ]]; do
    case "$1" in
        --recreate) RECREATE=1; shift ;;
        --gpu) GPU=1; shift ;;
        *) break ;;
    esac
done
[[ "${GPU}" == "1" ]] || GPU=0

if [[ "${GPU}" == "1" ]]; then
    CONTAINER_NAME="${NATRON_DEV_CONTAINER:-natron-dev-gpu}"
else
    CONTAINER_NAME="${NATRON_DEV_CONTAINER:-natron-dev}"
fi
HOME_VOLUME="${CONTAINER_NAME}-home"
CCACHE_MOUNT="/ccache"
HOME_MOUNT="/home/devshell"

# ccache's default max_size is 5 GiB. A cold full build of this repo alone
# produces ~550 cacheable objects that overflow that 5 GiB ceiling well
# before the build finishes, so ccache starts evicting entries mid-build
# (confirmed: 193 cleanups logged by `ccache -s` on a single cold build,
# with a resulting hit rate of 0.18%) -- i.e. it thrashes instead of
# accumulating anything reusable. The whole point of this cache is to pay
# off across branch switches (e.g. Qt6-migration branch <-> base branch),
# where the same translation units get rebuilt repeatedly, so it needs
# enough headroom to hold several full build trees at once. A full debug
# build tree is ~4.1 GB, and the Docker filesystem has 116 GB free, so 80
# GiB (roughly twenty build trees' worth) covers branch-switch churn plus
# several worktrees sharing the cache without being unbounded or eating the
# disk.
# Overridable the same way NATRON_DEV_CONTAINER is, e.g. for a smaller disk:
#   CCACHE_MAXSIZE=10G tools/ci/local/devshell.sh
CCACHE_MAXSIZE="${CCACHE_MAXSIZE:-80G}"

# Resolve repo root from this script's own location, not $PWD, so this
# works the same from any worktree.
SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" >/dev/null 2>&1 && pwd)"
REPO_ROOT="$(cd "${SCRIPT_DIR}/../../.." >/dev/null 2>&1 && pwd)"

# The remote cache config lives in the main checkout, found through the git
# common dir, so every worktree shares one file. The URL carries the cache
# password, so neither it nor the network name is ever printed, and the URL
# reaches docker exec through the environment rather than its argv.
CCACHE_REMOTE_FILE=""
if COMMON_DIR="$(git -c safe.directory='*' -C "${REPO_ROOT}" rev-parse --path-format=absolute --git-common-dir 2>/dev/null)" \
        && [[ -n "${COMMON_DIR}" && -d "$(dirname "${COMMON_DIR}")" ]]; then
    CCACHE_REMOTE_FILE="$(dirname "${COMMON_DIR}")/.local/ccache-remote"
else
    CCACHE_REMOTE_FILE="${REPO_ROOT}/.local/ccache-remote"
fi
CCACHE_REMOTE_URL=""
CCACHE_REMOTE_NETWORK=""
CCACHE_REMOTE_DOCKER_URL=""
if [[ -f "${CCACHE_REMOTE_FILE}" ]]; then
    if [[ -r "${CCACHE_REMOTE_FILE}" ]]; then
        while IFS= read -r line || [[ -n "${line}" ]]; do
            line="${line%$'\r'}"
            [[ "${line}" =~ ^[[:space:]]*(#|$) ]] && continue
            if [[ "${line}" != *=* ]]; then
                echo "devshell.sh: ignoring a line without KEY=value in .local/ccache-remote" >&2
                continue
            fi
            key="${line%%=*}"
            key="${key//[[:space:]]/}"
            value="${line#*=}"
            value="${value#"${value%%[![:space:]]*}"}"
            value="${value%"${value##*[![:space:]]}"}"
            case "${key}" in
                url) CCACHE_REMOTE_URL="${value}" ;;
                network) CCACHE_REMOTE_NETWORK="${value}" ;;
                docker_url) CCACHE_REMOTE_DOCKER_URL="${value}" ;;
                # Other consumers of the same file read these.
                user|password|host_url|wan_url) ;;
                *) echo "devshell.sh: ignoring unknown key '${key}' in .local/ccache-remote" >&2 ;;
            esac
        done <"${CCACHE_REMOTE_FILE}"
        # docker_url is only reachable from the server's docker network, so it
        # brings that network's default compose name along unless network= says
        # otherwise; an explicit url= is taken to need no network by default.
        if [[ -z "${CCACHE_REMOTE_URL}" && -n "${CCACHE_REMOTE_DOCKER_URL}" ]]; then
            CCACHE_REMOTE_URL="${CCACHE_REMOTE_DOCKER_URL}"
            [[ -n "${CCACHE_REMOTE_NETWORK}" ]] || CCACHE_REMOTE_NETWORK="docker_default"
        fi
        if [[ -z "${CCACHE_REMOTE_URL}" ]]; then
            echo "devshell.sh: .local/ccache-remote has neither url= nor docker_url=; the remote cache is off" >&2
            CCACHE_REMOTE_NETWORK=""
        fi
    else
        echo "devshell.sh: .local/ccache-remote is not readable; the remote cache is off" >&2
    fi
fi
EXEC_ENV_ARGS=(-e CCACHE_MAXSIZE="${CCACHE_MAXSIZE}")
if [[ -n "${CCACHE_REMOTE_URL}" ]]; then
    # shellcheck source=tools/ci/ccache-remote-layout.sh disable=SC1091
    source "${REPO_ROOT}/tools/ci/ccache-remote-layout.sh"
    CCACHE_REMOTE_STORAGE="$(ccache_remote_with_bazel_layout "${CCACHE_REMOTE_URL}")"
    if [[ -n "${CCACHE_REMOTE_STORAGE}" ]]; then
        export CCACHE_REMOTE_STORAGE
        EXEC_ENV_ARGS+=(-e CCACHE_REMOTE_STORAGE)
    else
        echo "devshell.sh: the .local/ccache-remote url is not an http:// or https:// URL; the remote cache is off" >&2
        CCACHE_REMOTE_NETWORK=""
    fi
fi

# Bind-mount ccache from a gitignored dir under the checked-out repo (same
# ${CCACHE_DIR: deliberately under the workspace} rationale as
# .github/workflows/ci.yml), NOT a named Docker volume: a named volume's
# lifetime is tied to `docker volume rm`/prune and to nothing else, so it
# silently survives (or silently vanishes) independent of the image/
# container it was built for. Confirmed 2026-09-19: rebuilding the
# natron-dev image after a registry outage produced a fresh container
# against an already-`docker volume create`d-but-empty ccache volume --
# `ccache -s` showed 0/380 hits on a full release rebuild. A bind mount
# under the repo has no such failure mode: it's just a directory, present
# or not, and it's trivially inspectable/removable with normal file tools.
CCACHE_DIR_HOST="${REPO_ROOT}/.ccache"
mkdir -p "${CCACHE_DIR_HOST}"

UID_GID="$(id -u):$(id -g)"

# GPU device passthrough, for direct (hardware) OpenGL rendering inside the
# container. Without this, GL apps are stuck negotiating indirect GLX over
# the forwarded X11 socket, which is unreliable-to-broken on modern
# Xorg/Mesa+DRI3 setups (confirmed: BadValue on GLXCreateNewContext against
# a real X server here) regardless of any client-side env var -- so this is
# not optional for running Natron's GUI locally, only for headless
# build/test use, which is why it's skipped when no GPU is present.
# /dev/dri only exists on hosts exposing a GPU via DRI (Mesa: Intel/AMD);
# NVIDIA hosts are handled in the --gpu block below via nvidia-container-toolkit.
DRI_DOCKER_ARGS=()
if [[ -e /dev/dri ]]; then
    DRI_DOCKER_ARGS+=(--device=/dev/dri)
    # The render/video device nodes are group-owned on the host; add those
    # GIDs as supplementary groups so the unprivileged --user below can
    # actually open them. Numeric GIDs pass straight into the container --
    # no matching /etc/group entry is needed there.
    for DRI_GROUP_NAME in render video; do
        if DRI_GROUP_GID="$(getent group "${DRI_GROUP_NAME}" | cut -d: -f3)" && [[ -n "${DRI_GROUP_GID}" ]]; then
            DRI_DOCKER_ARGS+=(--group-add "${DRI_GROUP_GID}")
        fi
    done
fi

GPU_DOCKER_ARGS=()
NVIDIA_RUNTIME=0
if [[ "${GPU}" == "1" ]]; then
    RENDER_NODE_OK=0
    for node in /dev/dri/renderD*; do
        if [[ -r "${node}" && -w "${node}" ]]; then
            RENDER_NODE_OK=1
            break
        fi
    done
    if [[ "${RENDER_NODE_OK}" != "1" ]]; then
        echo "devshell.sh: --gpu needs a readable and writable /dev/dri/renderD* node;" >&2
        echo "    found: $(find /dev/dri -maxdepth 1 -name "renderD*" -ls 2>&1 | tr "\n" " ")" >&2
        echo "    see 'GPU container' in tools/ci/local/README.md for the host udev rule." >&2
        exit 1
    fi
    GPU_DOCKER_ARGS+=(-e NATRON_DEV_GPU=1)
    # nvidia-container-toolkit injects the driver libraries and the Vulkan/EGL
    # vendor files at container start, but only for containers created with
    # the nvidia runtime, so an existing container needs --recreate.
    runtimes="$(docker info --format '{{json .Runtimes}}' 2>/dev/null || true)"
    if [[ -e /dev/nvidiactl && "${runtimes}" == *'"nvidia"'* ]]; then
        NVIDIA_RUNTIME=1
        GPU_DOCKER_ARGS+=(--runtime=nvidia
            -e NVIDIA_VISIBLE_DEVICES=all
            -e "NVIDIA_DRIVER_CAPABILITIES=compute,graphics,utility,display")
    fi
fi

# Memory cap, sized per host by memcap.sh (75% of the Docker daemon's memory,
# at least 4 GiB kept back; NATRON_DEV_MEMORY overrides, "0" turns it off).
# Swap is capped at the same value, so a runaway build or test is OOM-killed
# inside the container instead of swapping the host until it falls over.
MEM_CAP_MIB="$("${SCRIPT_DIR}/memcap.sh" --mib --docker)" || exit 1
MEM_DOCKER_ARGS=()
MEM_CAP_BYTES=0
if (( MEM_CAP_MIB > 0 )); then
    MEM_DOCKER_ARGS=("--memory=${MEM_CAP_MIB}m" "--memory-swap=${MEM_CAP_MIB}m")
    MEM_CAP_BYTES=$(( MEM_CAP_MIB * 1048576 ))
fi

# --- optional forced recreate -----------------------------------------------
if [[ "${RECREATE}" == "1" ]]; then
    echo "devshell.sh: recreating container '${CONTAINER_NAME}' (caches are kept)..." >&2
    docker rm -f "${CONTAINER_NAME}" >/dev/null 2>&1 || true
fi

container_state() {
    # Echoes "running", "stopped", or "missing".
    local running
    if ! running="$(docker container inspect -f '{{.State.Running}}' "${CONTAINER_NAME}" 2>/dev/null)"; then
        echo "missing"
    elif [[ "${running}" == "true" ]]; then
        echo "running"
    else
        echo "stopped"
    fi
}

STATE="$(container_state)"

if [[ "${STATE}" == "missing" ]]; then
    if ! docker image inspect "${IMAGE}" >/dev/null 2>&1; then
        echo "devshell.sh: pulling ${IMAGE}..." >&2
        if ! docker pull "${IMAGE}" >&2; then
            if [[ "${NATRON_DEVSHELL_NO_BUILD:-0}" == "1" ]]; then
                echo "devshell.sh: pull of ${IMAGE} failed and NATRON_DEVSHELL_NO_BUILD=1 forbids a local build" >&2
                exit 1
            fi
            echo "devshell.sh: pull failed; building ${IMAGE} locally..." >&2
            DOCKER_BUILDKIT=1 docker build \
                --build-arg BUILDKIT_INLINE_CACHE=1 \
                --cache-from "${IMAGE%:*}:latest" \
                -f "${SCRIPT_DIR}/Dockerfile" -t "${IMAGE}" "${SCRIPT_DIR}" >&2
        fi
    fi
    docker tag "${IMAGE}" "${LOCAL_IMAGE}"

    echo "devshell.sh: creating container '${CONTAINER_NAME}' from ${IMAGE}..." >&2

    # Named volume for the persistent home dir. Created fresh it is
    # root-owned, so a one-time chown (as root, against the same volume)
    # is needed before the unprivileged container below can write to it.
    # This is idempotent: docker volume create is a no-op if the volume
    # already exists, and re-chowning an already-chowned volume is harmless.
    # ccache is a host bind mount (see CCACHE_DIR_HOST above), already
    # owned by the host user, so it needs no such chown.
    docker volume create "${HOME_VOLUME}" >/dev/null

    docker run --rm --user 0:0 \
        -v "${HOME_VOLUME}:${HOME_MOUNT}" \
        "${IMAGE}" \
        chown -R "${UID_GID}" "${HOME_MOUNT}" >/dev/null

    # The repo is bind-mounted at the SAME absolute path it has outside the
    # container, and that path is also the container's working directory,
    # so paths printed by tools inside the container match paths outside it.
    #
    # --cap-add=SYS_PTRACE and --security-opt seccomp=unconfined are
    # required (not optional) for gdb to work inside this container.
    docker run -d \
        --name "${CONTAINER_NAME}" \
        --user "${UID_GID}" \
        --cap-add=SYS_PTRACE \
        --security-opt seccomp=unconfined \
        "${DRI_DOCKER_ARGS[@]+"${DRI_DOCKER_ARGS[@]}"}" \
        "${GPU_DOCKER_ARGS[@]+"${GPU_DOCKER_ARGS[@]}"}" \
        "${MEM_DOCKER_ARGS[@]+"${MEM_DOCKER_ARGS[@]}"}" \
        -v "${REPO_ROOT}:${REPO_ROOT}" \
        -v "${CCACHE_DIR_HOST}:${CCACHE_MOUNT}" \
        -v "${HOME_VOLUME}:${HOME_MOUNT}" \
        -v /tmp/.X11-unix:/tmp/.X11-unix \
        -w "${REPO_ROOT}" \
        -e CI=True \
        -e NATRON_IN_CONTAINER=1 \
        -e NATRON_DEV_IMAGE="${IMAGE}" \
        -e PYTHON_VERSION=3.13 \
        -e OCIO_CONFIG_VERSION=2.5 \
        -e HOME="${HOME_MOUNT}" \
        -e CCACHE_DIR="${CCACHE_MOUNT}" \
        -e CCACHE_MAXSIZE="${CCACHE_MAXSIZE}" \
        -e CCACHE_COMPILERCHECK=content \
        -e DISPLAY \
        "${IMAGE}" \
        sleep infinity >/dev/null

    # ccache persists settings it's told about (via `ccache -M`/env at time
    # of use) into ${CCACHE_MOUNT}/ccache.conf inside the bind mount, and
    # that file takes precedence over CCACHE_MAXSIZE on later runs -- so if
    # an older ccache.conf with the old 5 GiB default is already sitting in
    # ${CCACHE_DIR_HOST}, just setting the env var above would be silently
    # overridden by it. Clear any max_size/compiler_check line so our env
    # vars win; this is idempotent and harmless if the file doesn't exist
    # yet. It's a host bind mount now, so this is a plain host-side edit,
    # no docker run needed.
    #
    # CCACHE_COMPILERCHECK=content: ccache's default is "mtime", which
    # folds the compiler binary's mtime+size into every cache key. That
    # means rebuilding the natron-dev image (same toolset, same version,
    # freshly-installed files with new mtimes) silently invalidates the
    # entire cache even when the cache directory itself survived --
    # exactly the "0/380 hits on a full rebuild" symptom above, from a
    # second angle. Hashing the compiler's contents instead costs a few ms
    # per invocation (ccache memoises it per compiler mtime anyway) and
    # makes the cache survive image rebuilds.
    sed -i '/^max_size/d; /^compiler_check/d' "${CCACHE_DIR_HOST}/ccache.conf" 2>/dev/null || true

else
    # Unlike the runtime and mounts, the memory cap can change on an existing
    # container, so containers made before the cap existed, or on a host
    # whose memory changed, pick it up without --recreate.
    if [[ "${MEM_CAP_BYTES}" -gt 0 ]] \
        && [[ "$(docker container inspect -f '{{.HostConfig.Memory}}' "${CONTAINER_NAME}")" != "${MEM_CAP_BYTES}" ]]; then
        echo "devshell.sh: capping '${CONTAINER_NAME}' at $(( MEM_CAP_BYTES / 1048576 )) MiB (NATRON_DEV_MEMORY overrides)" >&2
        if ! docker update "${MEM_DOCKER_ARGS[@]}" "${CONTAINER_NAME}" >/dev/null; then
            echo "devshell.sh: could not apply the memory cap to '${CONTAINER_NAME}'; continuing uncapped" >&2
        fi
    fi
    if [[ "${GPU}" == "1" && "${NVIDIA_RUNTIME}" == "1" ]] \
        && [[ "$(docker container inspect -f '{{.HostConfig.Runtime}}' "${CONTAINER_NAME}")" != "nvidia" ]]; then
        echo "devshell.sh: '${CONTAINER_NAME}' was not created with the nvidia runtime; use --recreate for the NVIDIA GPU" >&2
    fi
    if [[ "${STATE}" == "stopped" ]]; then
        echo "devshell.sh: starting existing (stopped) container '${CONTAINER_NAME}'..." >&2
        docker start "${CONTAINER_NAME}" >/dev/null
    fi
fi

# The default bridge network cannot reach a cache server that is only
# published on the host's LAN, so the container joins the server's own
# network. Attaching is live, and a failure only costs the remote cache:
# ccache falls back to local-only when the server is unreachable.
if [[ -n "${CCACHE_REMOTE_NETWORK}" ]]; then
    attached="$(docker container inspect -f '{{range $name, $net := .NetworkSettings.Networks}}{{$name}}{{"\n"}}{{end}}' "${CONTAINER_NAME}" 2>/dev/null || true)"
    if ! grep -qxF -- "${CCACHE_REMOTE_NETWORK}" <<<"${attached}"; then
        if docker network connect "${CCACHE_REMOTE_NETWORK}" "${CONTAINER_NAME}" >/dev/null 2>&1; then
            echo "devshell.sh: attached '${CONTAINER_NAME}' to the remote cache network" >&2
        else
            echo "devshell.sh: could not attach '${CONTAINER_NAME}' to the remote cache network; ccache may run local-only" >&2
        fi
    fi
fi

# --- run the requested command ----------------------------------------------
# Note: the base image's entrypoint prints a large NVIDIA/CUDA banner, but
# that only runs once, at container creation/start above (it lands in
# `docker logs <container>`, not here). `docker exec` never re-invokes the
# entrypoint, so it never pollutes the output below -- this is also why we
# don't need a TTY for the non-interactive path.
# The container's env is fixed at creation, so the current cache size and
# remote storage are passed on every exec.
if [[ "$#" -eq 0 ]]; then
    exec docker exec -it "${EXEC_ENV_ARGS[@]}" "${CONTAINER_NAME}" bash -l
else
    exec docker exec -i "${EXEC_ENV_ARGS[@]}" "${CONTAINER_NAME}" "$@"
fi
