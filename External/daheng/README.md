# Daheng Galaxy SDK (not in git)

uc2_cam_py builds and runs against the Galaxy SDK in `External/daheng/Galaxy/`, not against an
installed one. The SDK is proprietary, so neither the packages nor the extracted files are
committed (see `.gitignore`).

The SDK is optional: without it, or with one that does not fit, the project still builds, but
without Daheng cameras. `create_camera(vendor="Daheng")` then names the reason. `-DHIK_DAHENG=ON`
turns a missing or unfit SDK into a build error instead. Setting the SDK up later and building
again (reinstalling the Python package) adds Daheng support.

To build against an SDK somewhere else, see "How do I set the path of the camera SDK?" in the
[FAQ of the main README](../../README.md#how-do-i-set-the-path-of-the-camera-sdk). `DAHENG_ROOT`
then names a folder with `inc/` and `lib/x86_64` (on a Raspberry Pi `lib/armv8`), e.g. the folder
`Galaxy_camera` that Daheng's installer creates.

## Setting it up

**`uv run fetch_drivers daheng`** downloads the package openUC2 hosts ([`drivers.toml`](../drivers.toml))
and unpacks it. By hand, or for another version:

1. Download the Linux packages from Daheng and put the zips here, unchanged, e.g.

   ```
   External/daheng/Galaxy_Linux-x86_Gige-U3_32bits-64bits_2.6.2611.9241.zip
   External/daheng/Galaxy_Linux-arm64_Gige-U3_2.4.2507.8231.zip
   ```

   One package is enough for a computer of that architecture.

   A zip of another name is taken if the folder in it has such a name. The `armhf` package with SDK 1.5 in
   the `imswitch-master` release of ImSwitchDockerInstall is too old: it lacks functions the code needs.

2. Run `uv run fetch_daheng` in the project root. It does **not** run Daheng's installer
   (`Galaxy_camera.run`, which needs root and copies libraries into `/usr/lib`), but reads the
   archive inside it and extracts what the build and the runtime need:

   ```
   Galaxy/x86_64/inc/            headers (SDK 2.6)
   Galaxy/x86_64/lib/x86_64/     runtime libraries: libgxiapi.so, its logging library, *.cti
   Galaxy/x86_64/License/        Daheng's licence notices
   Galaxy/x86_64/config/         Daheng's udev rules (see below)
   Galaxy/x86_64/scripts/        Daheng's system setup scripts (see below)
   Galaxy/x86_64/VERSION         SDK version
   Galaxy/aarch64/...            the same for ARM (SDK 2.4, lib/armv8)
   ```

   Each architecture has a tree of its own, because the packages are of different versions and
   their headers differ. Running it again replaces `Galaxy/` with the newest packages found here.

3. Build as usual (`uv sync`, `uv run c_tests`, ...). The libraries are copied into the
   installed package (`uc2_cam_py/_daheng/`), so nothing points back to this folder at runtime.

## What still needs root, once per machine

A [udev rule](../../README.md#usb-cameras-udev-rules) so that a normal user may open the camera, and
[more memory for USB transfers](../../README.md#daheng-cameras-are-not-found), both in the main
README. `Galaxy/<arch>/config` holds Daheng's own rules file,
`Galaxy/<arch>/scripts/set_usbfs_memory_size.sh` its script for the USB memory. That script changes
the GRUB configuration: read it before running it with `sudo`.

## Good to know

- The SDK writes a small file `<hash>.cache` (40 KB per camera model) next to its library, i.e.
  into `uc2_cam_py/_daheng/lib/...` of the installed package. It makes opening a camera about a
  second faster. Its place cannot be changed. In a folder that is not writable, the SDK works
  without it.
- `libgxiapi.so` needs the OpenMP runtime `libgomp.so.1`.
- In a container, pass the camera through (`--device /dev/bus/usb/<bus>/<device>`, see `lsusb`). Without
  `/dev/bus/usb`, the ARM version fails with "Galaxy SDK initialisation failed".
- The ARM package 2.4 does not load on a kernel with 16 KB pages, the default of the Raspberry Pi 5:
  see point 4 in the [main README](../../README.md#daheng-cameras-are-not-found).

The wheels of the GitHub releases contain these libraries. Daheng's licence terms for that are still to
be clarified (decision of 2026-12-19: public for now).
