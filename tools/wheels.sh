#!/usr/bin/env bash
# ---------------------------------------------------------------------------
# tools/wheels.sh - build the uc2_cam_py wheels with the camera drivers inside, and test them.
#
#   tools/wheels.sh build [python versions]     default: 3.12 3.13   -> dist/*.whl
#   tools/wheels.sh test  [python versions]     in clean containers, as a user would install them
#
# The GitHub workflow .github/workflows/wheels.yml runs exactly this, so a wheel can be built and
# tried on a Raspberry Pi the same way. Needs Docker, and Python 3.12 or newer for the download.
#
# build  downloads the SDKs of External/drivers.toml for this computer's architecture and builds in
#        a Debian 12 container. The wheels then run on every Linux with at least its glibc (2.36):
#        Debian 12 and 13, Raspberry Pi OS, Ubuntu 24.04. Every driver must be in: a missing or
#        unfit SDK is an error.
# test   installs a wheel without SDK and compiler, checks that each driver loads, takes a simulated
#        image and runs pytest. TEST_IMAGE selects the system (default: Debian 12).
#
# An installed wheel needs two packages of the system: libx11-6 (preview window; linked, so always)
# and libgomp1 (Daheng).
# ---------------------------------------------------------------------------
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
UV_IMAGE=ghcr.io/astral-sh/uv:0.12.24       # only its program uv is used
BUILD_IMAGE=debian:12-slim
GLIBC=2_36                                  # of BUILD_IMAGE
TEST_IMAGE="${TEST_IMAGE:-$BUILD_IMAGE}"    # any Debian or Ubuntu
DIST="$ROOT/dist"

usage() { sed -n '3,23p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'; }

# get_uv: uv and uvx into the temporary folder $UV_DIR, to be mounted into the containers
get_uv()
{
    local container
    UV_DIR="$(mktemp -d)"
    trap 'rm -rf "$UV_DIR"' EXIT
    container="$(docker create "$UV_IMAGE")"
    docker cp -q "$container:/uv" "$UV_DIR/uv"
    docker cp -q "$container:/uvx" "$UV_DIR/uvx"
    docker rm "$container" >/dev/null
}

build()
{
    (cd "$ROOT" && PYTHONPATH=tools/devtasks/src python3 -m uc2_devtasks.drivers)
    mkdir -p "$DIST"
    docker run --rm -i -v "$ROOT:/src:ro" -v "$DIST:/dist" -v "$UV_DIR:/uv:ro" -e GLIBC="$GLIBC" -e OWNER="$(id -u):$(id -g)" \
        "$BUILD_IMAGE" bash -s -- "$@" <<'INSIDE'
set -euo pipefail
export DEBIAN_FRONTEND=noninteractive PATH="/uv:$PATH"
apt-get update -qq
apt-get install -y -qq --no-install-recommends ca-certificates g++ cmake ninja-build libx11-dev >/dev/null
# A copy: the build writes into the source tree, which belongs to the caller.
mkdir /work
tar -C /src --exclude=./.git --exclude=./.venv --exclude=./build --exclude=./dist \
    --exclude='./External/*/*.zip' --exclude='./External/*/*.deb' -cf - . | tar -C /work -xf -
cd /work
for python in "$@"; do
    rm -rf /wheel
    uv build --wheel --python "$python" --out-dir /wheel \
        -C cmake.define.HIK_MVS=ON -C cmake.define.HIK_DAHENG=ON -C cmake.define.HIK_TOUPTEK=ON
    # States the glibc it needs, so that an older system refuses it instead of failing at the import.
    uvx --from wheel==0.45.1 wheel tags --remove --platform-tag "manylinux_${GLIBC}_$(uname -m)" /wheel/*.whl
    chown "$OWNER" /wheel/*.whl
    cp -p /wheel/*.whl /dist/
done
INSIDE
    ls -l "$DIST"/*.whl
}

test_wheels()
{
    local python
    for python in "$@"; do
        echo "=== Python $python on $TEST_IMAGE"
        # The empty folder hides cameras of this computer: the container could see, but not open them.
        docker run --rm -i -v "$ROOT:/src:ro" -v "$DIST:/dist:ro" -v "$UV_DIR:/uv:ro" \
            --tmpfs /sys/bus/usb/devices:ro "$TEST_IMAGE" bash -s -- "$python" <<'INSIDE'
set -euo pipefail
export DEBIAN_FRONTEND=noninteractive PATH="/uv:$PATH"
apt-get update -qq
apt-get install -y -qq --no-install-recommends libx11-6 libgomp1 ca-certificates >/dev/null
uv venv -q --python "$1" /venv
export VIRTUAL_ENV=/venv
uv pip install -q /dist/uc2_cam_py-"$(cat /src/VERSION)"-cp"${1/./}"-*.whl pytest
/venv/bin/python - <<'PY'
import logging
import os
import subprocess

import uc2_cam_py
from uc2_cam_py import _process

print("uc2_cam_py", uc2_cam_py.__version__, uc2_cam_py.vendors())
missing = {"HikRobot", "Daheng", "ToupTek", "Simulated", "V4L2"} - set(uc2_cam_py.vendors())
assert not missing, f"not in this wheel: {missing}"
for vendor in ("HikRobot", "Daheng", "ToupTek"):
    run = subprocess.run([_process.worker_path(vendor), "--sdk-path"], capture_output=True, text=True)
    print(f"{vendor}: exit {run.returncode}, {(run.stdout + run.stderr).strip()}")
    if vendor == "Daheng" and os.sysconf("SC_PAGE_SIZE") != 4096:
        print("  not checked: Daheng's ARM library needs a kernel with 4 KB pages")
        continue
    assert run.returncode == 0 and "/site-packages/uc2_cam_py/" in run.stdout
with uc2_cam_py.create_camera(vendor="Simulated", store_image_data=False, start_on_init=True) as cam:
    image = cam.wait_for_image(timeout_s=10)
assert image is not None, "no simulated image"
print("simulated image", image.data.shape)
PY
# The tests of this checkout, on the installed wheel.
mkdir /work
tar -C /src --exclude=./.git --exclude=./.venv --exclude=./build --exclude=./dist --exclude=./python \
    --exclude='./External/*/*' -cf - . | tar -C /work -xf -
cd /work
uv pip install -q -e ./tools/devtasks
/venv/bin/python -m pytest -q -p no:cacheprovider
INSIDE
    done
}

command="${1:-}"
[[ $# -eq 0 ]] || shift
[[ $# -gt 0 ]] || set -- 3.12 3.13
case "$command" in
    build) get_uv; build "$@" ;;
    test)  get_uv; test_wheels "$@" ;;
    -h|--help) usage ;;
    *) usage >&2; exit 2 ;;
esac
