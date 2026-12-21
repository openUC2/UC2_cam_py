# ToupTek Toupcam SDK (not in git)

uc2_cam_py builds and runs against the Toupcam SDK in `External/touptek/Toupcam/`, not against an
installed one. The SDK is proprietary, so neither the packages nor the extracted files are
committed (see `.gitignore`).

The SDK is optional: without it, or with one that does not fit, the project still builds, but
without ToupTek cameras. `create_camera(vendor="ToupTek")` then names the reason. `-DHIK_TOUPTEK=ON`
turns a missing or unfit SDK into a build error instead. Setting the SDK up later and building
again (reinstalling the Python package) adds ToupTek support.

To build against an SDK somewhere else, see "How do I set the path of the camera SDK?" in the
[FAQ of the main README](../../README.md#how-do-i-set-the-path-of-the-camera-sdk). `TOUPTEK_ROOT`
then names a folder with `inc/` and `linux/x64` (on a Raspberry Pi `linux/arm64/glibc`), e.g. the
unpacked `toupcamsdk` package.

## Setting it up

**`uv run fetch_drivers touptek`** downloads the package openUC2 hosts ([`drivers.toml`](../drivers.toml))
and unpacks it. By hand, or for another version:

1. Download the Toupcam SDK from ToupTek and put the zip here, unchanged, e.g.

   ```
   External/touptek/toupcamsdk.20260908.zip
   ```

   One package holds the libraries for every system. It must contain the folder `linux/`: there are
   packages without it.

2. Run `uv run fetch_touptek` in the project root. It takes the package with the newest version and
   extracts what the build and the runtime need:

   ```
   Toupcam/inc/toupcam.h                    header
   Toupcam/linux/x64/libtoupcam.so          runtime library for a PC
   Toupcam/linux/arm64/glibc/libtoupcam.so  the same for a Raspberry Pi (64-bit)
   Toupcam/linux/udev/99-toupcam.rules      ToupTek's udev rules (see below)
   Toupcam/VERSION                          SDK version
   ```

3. Build and install as usual (`uv sync` or `uv run main`). The installed package carries the library
   for its own architecture in `uc2_cam_py/_touptek/`, exactly like those of HikRobot in `_mvs/` and
   of Daheng in `_daheng/`. It takes 68 MB (x86_64) or
   50 MB (aarch64) there; compressed, in the wheel, 18 MB or 10 MB.

The installers of ToupTek's program ToupLite (`ToupTekToupLite.*.sh`) are not needed: do not run them
for uc2_cam_py.

## What still needs root, once per machine

A [udev rule](../../README.md#usb-cameras-udev-rules) so that a normal user may open the camera.
`Toupcam/linux/udev/99-toupcam.rules` is ToupTek's own rules file.

## Good to know

- Only the camera process `uc2_cam_worker_touptek` loads the library. `uc2_cam_worker_touptek --sdk-path`
  prints which one, also without a camera.
- The library needs nothing but the C library, and loads with pages of 4 KB and 16 KB (Raspberry Pi 5).
  The latter follows from the layout of the file.
- The SDK tells the serial number of a camera only once it is open, so `list_cameras()` leaves it empty.

The wheels of the GitHub releases contain this library. ToupTek's licence terms for that are still to be
clarified (decision of 2026-12-19: public for now).
