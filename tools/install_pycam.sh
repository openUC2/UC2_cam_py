#!/usr/bin/env bash
# ---------------------------------------------------------------------------
# tools/install_pycam.sh - install the camera drivers, build uc2_cam_py, test it.
#
#   tools/install_pycam.sh [options]
#
# For Raspberry Pi OS / Debian / Ubuntu, 64-bit ARM and x86_64. Run it as your
# normal user, not with sudo: it asks for the password itself where it needs
# root. Running it again is safe and only does what is still missing.
#
# Steps
#   1. system    Debian packages, uv, udev rules, USB memory
#   2. drivers   the camera SDKs, into External/ (nothing in /opt or /usr/lib)
#   3. build     the Python package, into .venv
#   4. test      SDKs load, simulated camera, pytest, one image per camera
#
# The drivers are downloaded from openUC2: External/drivers.toml lists them. To use
# another version, put the manufacturer's package into the folder of --sdk-dir, name
# unchanged: the newest package is taken.
#
# Options
#   --vendors LIST   only these, e.g. --vendors touptek,hik (default: all)
#   --sdk-dir DIR    folder to look for other packages in (default: ~/Downloads)
#   --no-system      skip step 1, the only one that needs root
#   --no-test        skip step 4
#   --test-only      only step 4
#   --c-tests        also build and run the C++ tests (slow)
#   -h, --help       this text
#
# Exit code: 0 all good, 1 something failed, 2 wrong usage, 3 installed, but not
# tested because another program (e.g. ImSwitch) is using a camera.
# ---------------------------------------------------------------------------
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
USBFS=/sys/module/usbcore/parameters/usbfs_memory_mb
USBFS_MIN_MB=1000
ALL_VENDORS=(touptek daheng hik)

# ------------------------------------------------------------------ output

NOTES=()
step() { printf '\n=== %s\n' "$*"; }
info() { printf '    %s\n' "$*"; }
note() { printf '  ! %s\n' "$*"; NOTES+=("$*"); }      # repeated at the end
die()  { printf 'install_pycam.sh: %s\n' "$*" >&2; exit 1; }
bad_usage() { printf 'install_pycam.sh: %s (see --help)\n' "$*" >&2; exit 2; }

usage() { sed -n '3,31p' "${BASH_SOURCE[0]}" | sed 's/^# \{0,1\}//'; exit 0; }

as_root()
{
    if [[ $EUID -eq 0 ]]; then "$@"; else sudo "$@"; fi
}

# ------------------------------------------------------------------ vendors

case "$(uname -m)" in
    aarch64|arm64) ARCH=aarch64 ;;
    x86_64|amd64)  ARCH=x86_64 ;;
    *) die "unsupported architecture $(uname -m): there are camera SDKs for 64-bit ARM and x86_64 only" ;;
esac

# vendor_data <vendor>: everything that differs between the vendors
#   NAME     as in uc2_cam_py.vendors()       USB_IDS  USB vendor IDs
#   DIR      where the package goes           FETCH    what unpacks it
#   STAMP    file the unpacking writes        RULES    udev rules file to create
#   PATTERN  file names of the package, for find -regex
vendor_data()
{
    case "$1" in
        touptek)
            NAME=ToupTek USB_IDS=(0547 04b4) FETCH=fetch_touptek
            DIR="$ROOT/External/touptek" STAMP="$ROOT/External/touptek/Toupcam/VERSION"
            PATTERN='.*/toupcamsdk[^/]*\.zip' RULES=99-toupcam.rules ;;
        daheng)
            NAME=Daheng USB_IDS=(2ba2) FETCH=fetch_daheng
            DIR="$ROOT/External/daheng" STAMP="$ROOT/External/daheng/Galaxy/$ARCH/VERSION"
            RULES=99-daheng-usb.rules
            if [[ $ARCH == x86_64 ]]; then
                PATTERN='.*/Galaxy_Linux-x86_Gige-U3[^/]*\.zip'
            else
                PATTERN='.*/\(Galaxy_Linux-arm64_Gige-U3\|Galaxy\.Linux\.ARM\.SDK\)[^/]*\.zip'
            fi ;;
        hik)
            NAME=HikRobot USB_IDS=(2bdf) FETCH=fetch_mvs
            DIR="$ROOT/External/hik" STAMP="$ROOT/External/hik/MVS/VERSION"
            PATTERN=".*/MVS-[0-9.]*_\(Linux_${ARCH}_[0-9]*\.zip\|${ARCH}_[0-9]*\.deb\)" RULES=99-mvs-usb.rules ;;
    esac
}

# ------------------------------------------------------------------ options

VENDORS=()
SDK_DIR="$HOME/Downloads"
DO_SYSTEM=1 DO_INSTALL=1 DO_TEST=1 C_TESTS=0 SDK_DIR_GIVEN=0

while [[ $# -gt 0 ]]; do
    case "$1" in
        --vendors)
            [[ $# -ge 2 ]] || bad_usage "--vendors needs a list"
            IFS=', ' read -r -a VENDORS <<< "$2"; shift ;;
        --sdk-dir)
            [[ $# -ge 2 ]] || bad_usage "--sdk-dir needs a folder"
            SDK_DIR="$2" SDK_DIR_GIVEN=1; shift ;;
        --no-system) DO_SYSTEM=0 ;;
        --no-test)   DO_TEST=0 ;;
        --test-only) DO_SYSTEM=0 DO_INSTALL=0 ;;
        --c-tests)   C_TESTS=1 ;;
        -h|--help)   usage ;;
        *) bad_usage "unknown option '$1'" ;;
    esac
    shift
done

for v in "${VENDORS[@]}"; do
    [[ " ${ALL_VENDORS[*]} " == *" $v "* ]] || bad_usage "unknown vendor '$v' (there are: ${ALL_VENDORS[*]})"
done
[[ ${#VENDORS[@]} -gt 0 ]] || VENDORS=("${ALL_VENDORS[@]}")
[[ $DO_INSTALL -eq 1 || $DO_TEST -eq 1 ]] || bad_usage "--test-only and --no-test leave nothing to do"
[[ $SDK_DIR_GIVEN -eq 0 || -d $SDK_DIR ]] || bad_usage "--sdk-dir: there is no folder $SDK_DIR"
if [[ $EUID -eq 0 && -n ${SUDO_USER:-} ]]; then
    die "run it without sudo, as $SUDO_USER: .venv and External/ would belong to root otherwise"
fi

cd "$ROOT"
export PATH="$HOME/.local/bin:$PATH"     # where uv's installer puts uv

# ------------------------------------------------------------------ 1. system

install_packages()
{
    local wanted=(build-essential cmake ninja-build git curl ca-certificates libx11-dev python3-dev libgomp1)
    local missing=() p
    command -v apt-get >/dev/null ||
        die "no apt-get here. Install by hand what the README lists under Requirements, then use --no-system"
    for p in "${wanted[@]}"; do
        [[ "$(dpkg-query -W -f='${db:Status-Status}' "$p" 2>/dev/null || true)" == installed ]] || missing+=("$p")
    done
    if [[ ${#missing[@]} -eq 0 ]]; then
        info "Debian packages: all there"
        return
    fi
    info "Debian packages: installing ${missing[*]}"
    as_root apt-get update
    as_root apt-get install -y "${missing[@]}"
}

# udev_rule_exists <usb vendor id>: some rules file names it (os-rpi and the SDK installers bring their own)
udev_rule_exists()
{
    # grep alone, no pipe: not every folder exists, and -q still succeeds then if there is a match.
    grep -qsE "^[^#]*ATTRS?\{idVendor\}==\"$1\"" \
        /etc/udev/rules.d/*.rules /run/udev/rules.d/*.rules /usr/lib/udev/rules.d/*.rules /lib/udev/rules.d/*.rules
}

install_udev_rules()
{
    local v id text new_ids=()
    for v in "${VENDORS[@]}"; do
        vendor_data "$v"
        text=""
        for id in "${USB_IDS[@]}"; do
            udev_rule_exists "$id" && continue
            text+="SUBSYSTEM==\"usb\", ATTRS{idVendor}==\"$id\", MODE=\"0666\""$'\n'
            [[ $v != touptek ]] || text+="SUBSYSTEM==\"hidraw\", ATTRS{idVendor}==\"$id\", MODE=\"0666\""$'\n'
            new_ids+=("$id")
        done
        if [[ -z $text ]]; then
            info "udev rule for $NAME: already there"
        elif [[ -e /etc/udev/rules.d/$RULES ]]; then
            note "/etc/udev/rules.d/$RULES exists, but not for USB vendor ${USB_IDS[*]}. Left as it is, please check it."
        else
            info "udev rule for $NAME: /etc/udev/rules.d/$RULES"
            as_root mkdir -p /etc/udev/rules.d
            printf '%s' "$text" | as_root tee "/etc/udev/rules.d/$RULES" >/dev/null
        fi
    done
    [[ ${#new_ids[@]} -gt 0 ]] || return 0
    # Only the cameras are triggered, no other USB device.
    if as_root udevadm control --reload-rules 2>/dev/null; then
        for id in "${new_ids[@]}"; do
            as_root udevadm trigger --subsystem-match=usb --attr-match=idVendor="$id" || true
        done
    else
        note "udev did not reload its rules: reboot, or unplug the camera and plug it in again"
    fi
}

# Linux allows 16 MB for USB transfers by default, less than one image of the larger cameras.
raise_usb_memory()
{
    local now conf=/etc/tmpfiles.d/uc2-usbfs-memory.conf
    now="$(cat "$USBFS" 2>/dev/null || echo "")"
    if [[ -z $now ]]; then
        note "$USBFS does not exist: the memory for USB transfers was not checked"
    elif [[ $now -ge $USBFS_MIN_MB ]]; then
        info "USB memory: $now MB"
    else
        info "USB memory: $now -> $USBFS_MIN_MB MB, also after a reboot ($conf)"
        as_root mkdir -p /etc/tmpfiles.d
        echo "w $USBFS - - - - $USBFS_MIN_MB" | as_root tee "$conf" >/dev/null
        echo "$USBFS_MIN_MB" | as_root tee "$USBFS" >/dev/null 2>&1 ||
            note "the USB memory is still $now MB: reboot"
    fi
}

install_uv()
{
    if ! command -v uv >/dev/null; then
        info "uv: installing into ~/.local/bin"
        curl -LsSf https://astral.sh/uv/install.sh | sh
        hash -r
    fi
    info "$(uv --version)"
}

# ------------------------------------------------------------------ 2. drivers

# The packages of the current vendor in $DIR. Those that were there when the driver was unpacked are
# noted in $DIR/.unpacked. (Not told by the file dates: wget keeps that of the server.)
packages_now() { find "$DIR" -maxdepth 1 -regex "$PATTERN" -printf '%f %s\n' | sort; }
packages_changed() { [[ "$(packages_now)" != "$(cat "$DIR/.unpacked" 2>/dev/null || true)" ]]; }

# --no-project: else uv would first build uc2_cam_py, without this driver.
devtask() { uv run --no-project --with-editable ./tools/devtasks "$@"; }

install_driver()
{
    vendor_data "$1"
    local f
    if [[ -d $SDK_DIR ]]; then
        while IFS= read -r f; do
            [[ -e $DIR/${f##*/} ]] && continue
            info "$NAME: taking $f"
            cp "$f" "$DIR/"
        done < <(find "$SDK_DIR" -maxdepth 1 -type f -regex "$PATTERN")
    fi
    if [[ -z "$(packages_now)" && ! -e $STAMP ]]; then
        devtask fetch_drivers "$1" --download-only || die "$NAME: no driver, see above. Run the script again to continue"
    fi
    if [[ -n "$(packages_now)" ]] && { [[ ! -e $STAMP ]] || packages_changed; }; then
        devtask "$FETCH"
        packages_now > "$DIR/.unpacked"
    else
        info "$NAME: already unpacked ($(grep -m1 '^sdk=' "$STAMP" || true))"
    fi
}

# ------------------------------------------------------------------ 4. test

# usb_cameras: "<sysfs name> <vendor> <device file>" per connected industrial camera
usb_cameras()
{
    local v id d
    for d in /sys/bus/usb/devices/*; do
        [[ -r $d/idVendor && -r $d/busnum && -r $d/devnum ]] || continue
        id="$(<"$d/idVendor")"
        for v in "${ALL_VENDORS[@]}"; do
            vendor_data "$v"
            [[ " ${USB_IDS[*]} " == *" $id "* ]] || continue
            printf '%s %s /dev/bus/usb/%03d/%03d\n' "${d##*/}" "$v" \
                "$((10#$(<"$d/busnum")))" "$((10#$(<"$d/devnum")))"
        done
    done
}

# in_use <sysfs name>: a program has the USB device open and claimed. The kernel then shows the
# driver "usbfs" at its interface; this needs neither root nor touching the camera.
in_use()
{
    local i
    for i in "/sys/bus/usb/devices/$1/$1":*; do
        [[ "$(basename "$(readlink "$i/driver" 2>/dev/null || true)")" != usbfs ]] || return 0
    done
    return 1
}

# Sets BUSY if a camera is in use, BLOCKED if this user may not open one.
BUSY=0 BLOCKED=0
check_cameras()
{
    local name v node
    while read -r name v node; do
        vendor_data "$v"
        if in_use "$name"; then
            note "the $NAME camera ($node) is in use by another program"
            BUSY=1
        elif [[ ! -w $node ]]; then
            note "$(id -un) may not open the $NAME camera ($node): unplug it and plug it in again, else see 'udev rules' in the README"
            BLOCKED=1
        elif [[ ! -e $STAMP ]]; then
            note "a $NAME camera ($node) is connected, but its driver is not installed: it is not tested"
        else
            info "$NAME camera ($node): connected and free"
        fi
    done < <(usb_cameras)
}

# The SDKs that were unpacked must be built in and must load; needs no camera.
check_build()
{
    local built=() v
    for v in "${ALL_VENDORS[@]}"; do
        vendor_data "$v"
        [[ ! -e $STAMP ]] || built+=("$NAME")
    done
    uv run --no-sync python - "${built[@]}" <<'EOF'
import logging
import os
import subprocess
import sys

logging.disable(logging.CRITICAL)   # import logs an ERROR without HikRobot's SDK; told below
import uc2_cam_py
from uc2_cam_py import _hik, _process

print(f"    uc2_cam_py {uc2_cam_py.__version__}, vendors: {', '.join(uc2_cam_py.vendors())}")
reasons = {"HikRobot": _hik.MVS_MISSING_REASON, "Daheng": _hik.DAHENG_MISSING_REASON,
           "ToupTek": _hik.TOUPTEK_MISSING_REASON}
failed = False
for vendor in sys.argv[1:]:
    if vendor not in uc2_cam_py.vendors():
        print(f"  ! {vendor}: the driver is in External/, but not in the package: {reasons[vendor]}")
        failed = True
        continue
    run = subprocess.run([_process.worker_path(vendor), "--sdk-path"], capture_output=True, text=True)
    if run.returncode == 0:
        print(f"    {vendor}: driver loads")
        continue
    if vendor == "Daheng" and os.sysconf("SC_PAGE_SIZE") != 4096:
        print("  ! Daheng: cannot be used with this kernel, its ARM library needs the one with 4 KB pages. For Daheng\n"
              "    cameras, add the line kernel=kernel8.img under [all] in /boot/firmware/config.txt and reboot.")
        continue
    failed = True
    print(f"  ! {vendor}: the driver does not load: {(run.stderr or run.stdout).strip()}")

with uc2_cam_py.create_camera(vendor="Simulated", store_image_data=False, start_on_init=True) as cam:
    image = cam.wait_for_image(timeout_s=10)
if image is None:
    print("  ! simulated camera: no image within 10 s")
    failed = True
else:
    print(f"    simulated camera: image {image.data.shape}")
raise SystemExit(failed)
EOF
}

# One image from every connected camera. Webcams are only listed. Exit code 4: there is no camera.
take_images()
{
    uv run --no-sync python - <<'EOF'
import logging

logging.disable(logging.CRITICAL)   # as in check_build
import uc2_cam_py

logging.disable(logging.NOTSET)
logging.basicConfig(level=logging.WARNING, format="  ! %(levelname)s %(message)s")
cameras = [c for c in uc2_cam_py.list_cameras() if c.vendor != "Simulated"]
if not cameras:
    print("    no camera found")
    raise SystemExit(4)
failed = False
seen = {}
for info in cameras:
    index = seen[info.vendor, info.connection_type] = seen.get((info.vendor, info.connection_type), -1) + 1
    name = f"{info.vendor} {info.model} {info.serial}".strip()
    if info.vendor == "V4L2":
        print(f"    {name}: found")
        continue
    which = {"serial": info.serial} if info.serial else {"connection_type": info.connection_type, "index": index}
    try:
        with uc2_cam_py.create_camera(vendor=info.vendor, **which, store_image_data=False) as cam:
            cam.exposure_time_ms = 10
            cam.start()
            image = cam.wait_for_image(timeout_s=15)
            if image is None:
                raise RuntimeError("no image within 15 s")
            d = image.data
            print(f"    {name}: image {d.shape} {d.dtype}, min {d.min()}, mean {d.mean():.0f}, max {d.max()}")
    except Exception as exc:
        failed = True
        print(f"  ! {name}: {exc}")
raise SystemExit(failed)
EOF
}

run_tests()
{
    local failed=0 rc=0
    [[ -x .venv/bin/python ]] || die "there is no .venv yet: run this without --test-only first"
    check_build || { failed=1; note "the check of the build failed, see above"; }

    check_cameras
    if [[ $BUSY -eq 1 ]]; then
        # The other tests search for cameras, which also addresses the one in use.
        note "the camera tests were skipped. Close the program that uses the camera, then: tools/install_pycam.sh --test-only"
        if command -v docker >/dev/null; then
            local c
            c="$(docker ps --format '{{.Names}}' 2>/dev/null | grep -m1 -E '^imswitch-server' || true)"
            [[ -z $c ]] || note "ImSwitch is running in the container $c and may be that program"
        fi
        [[ $failed -eq 0 ]] || return 1
        return 3
    fi
    [[ $BLOCKED -eq 0 ]] || failed=1

    step "Test: one image per camera"
    take_images || rc=$?
    case "$rc" in
        0) ;;
        4) note "no camera was found, so only the simulated one was tested. With a camera: tools/install_pycam.sh --test-only" ;;
        *) failed=1; note "a camera delivered no image, see above" ;;
    esac
    step "Test: pytest"
    uv run --no-sync py_tests || { failed=1; note "pytest reported failures, see above"; }
    if [[ $C_TESTS -eq 1 ]]; then
        step "Test: C++"
        uv run --no-sync c_tests || { failed=1; note "the C++ tests failed, see above"; }
    fi
    return "$failed"
}

# ------------------------------------------------------------------ main

if [[ $DO_SYSTEM -eq 1 ]]; then
    step "System ($ARCH)"
    install_packages
    install_udev_rules
    raise_usb_memory
fi
if [[ $DO_INSTALL -eq 1 ]]; then
    install_uv
    step "Camera drivers"
    for v in "${VENDORS[@]}"; do install_driver "$v"; done
    step "Build the Python package (a few minutes the first time)"
    uv sync --locked
fi

rc=0
if [[ $DO_TEST -eq 1 ]]; then
    command -v uv >/dev/null || die "uv is missing: run this without --test-only first"
    step "Test: build and drivers"
    run_tests || rc=$?
fi

step "Result"
for n in "${NOTES[@]}"; do info "- $n"; done
case "$rc" in
    0) if [[ $DO_TEST -eq 1 ]]; then info "All tests that could run passed."; else info "Installed, not tested."; fi
       info "Live view: uv run main" ;;
    3) info "Installed. The camera tests are still to be done." ;;
    *) info "Something failed." ;;
esac
exit "$rc"
