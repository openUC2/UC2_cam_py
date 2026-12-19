# UC2_cam_py

A Python camera interface for UC2 projects, built on a C++ core with a ring
buffer, recording to disk and zero-copy image access.

## Scope

- **Python interface** (`uc2_cam_py`): open a camera with `create_camera()`,
  set exposure / frame rate / gain / binning / ROI, read the sensor temperature and set the
  cooling of a cooled camera, start and stop acquisition,
  read images as numpy arrays without copying, record to disk. The full
  specification is [Docs/UC2_cam_py_interface.md](Docs/UC2_cam_py_interface.md).
- **Vendors:** HikRobot cameras (GigE Vision and USB3 Vision, via the MVS SDK in
  `External/hik/MVS`), **Daheng cameras** (USB3 Vision and GigE Vision, via the Galaxy SDK in
  `External/daheng/Galaxy`), also **polarization cameras** with their four directions as
  channels, **ToupTek cameras** (USB, via the Toupcam SDK in `External/touptek/Toupcam`), also
  cooled ones, **USB webcams** through the kernel's V4L2
  interface (vendor `"V4L2"`, images stored raw, also on a Raspberry Pi) and a
  **simulated camera** for development and tests without hardware. The ToupTek part has not run with
  a real camera yet, see [Tested hardware](#tested-hardware).
- **One process per camera** (default): each camera runs in a process of its own, so several
  cameras spread over the CPU cores by themselves and a crashing camera SDK cannot take your
  application down. Images are still read zero-copy, from shared memory.
- **No camera SDK in your application:** only the processes of HikRobot cameras
  (`uc2_cam_worker_mvs`) load the MVS SDK, only those of Daheng cameras
  (`uc2_cam_worker_daheng`) the Galaxy SDK and only those of ToupTek cameras
  (`uc2_cam_worker_touptek`) the Toupcam SDK, also for the camera search. The application and the
  processes of the other cameras (`uc2_cam_worker`) never load one.
- **C++ core** (`hikcam_core`): ring buffer
  ([Docs/RingBuff_REF.md](Docs/RingBuff_REF.md)), camera abstraction, camera process and its
  protocol, logging. Free of any camera SDK; the HikRobot, Daheng and ToupTek parts are
  libraries of their own (`hikcam_mvs`, `hikcam_daheng`, `hikcam_touptek`).
- **Tools:** `uv run main` (list the cameras, live view), a ring-buffer example, profiling and
  sanitizer setups ([Docs/Tooling.md](Docs/Tooling.md)).
- **Platforms:** Linux on x86_64 and aarch64 (Raspberry Pi 5; the steps of a first run there are in
  [Docs/ARM_Checkliste.md](Docs/ARM_Checkliste.md)). See [Tested hardware](#tested-hardware).

## Project layout

```
UC2_cam_py/
├── core/                     # the C++ library
│   ├── CMakeLists.txt        #   builds hikcam_core, one library per SDK (hikcam_mvs, ..._daheng, ..._touptek), tests
│   ├── cmake/                #   finds the SDKs and checks that they fit
│   ├── include/              #   headers
│   │   ├── CameraBase.h      #     vendor-neutral camera + ring-buffer acquisition
│   │   ├── HikCamera.h       #     HikRobot implementation (MVS SDK)
│   │   ├── DahengCamera.h    #     Daheng implementation (Galaxy SDK)
│   │   ├── ToupTekCamera.h   #     ToupTek implementation (Toupcam SDK)
│   │   ├── SimCamera.h       #     simulated camera (walking Gaussian spot)
│   │   ├── V4l2Camera.h      #     V4L2 implementation (USB webcams, images raw)
│   │   ├── V4l2Device.h      #     thin V4L2 wrapper (enumerate/formats/controls/mmap)
│   │   ├── PolarMosaic.h     #     sorts a polarization camera's raw image into four channels
│   │   ├── FrameGapLog.h     #     counts and logs the frames a device dropped
│   │   ├── UC2_RingBuff.h    #     ring buffer + disk streamer (heap or shared memory)
│   │   ├── RemoteCamera.h    #     a camera in its own process, seen from the application
│   │   ├── CamWorker.h       #     the camera process (serves one camera)
│   │   ├── CamIpc.h          #     messages between the two (Unix socket, fd passing)
│   │   ├── MvsCamera.h       #     thin MVS SDK wrapper (enumerate/open/nodes)
│   │   ├── GxDevice.h        #     thin Galaxy SDK wrapper (enumerate/open/nodes)
│   │   ├── ToupcamDevice.h   #     thin Toupcam SDK wrapper (enumerate/open/options)
│   │   ├── ImageWindow.h     #     minimal X11 preview window
│   │   ├── UC2Version.h      #     hik::version(), from the file VERSION
│   │   └── hikLog.h          #     logging with a replaceable sink
│   ├── src/                  #   library sources
│   ├── worker/               #   main() of the camera processes: uc2_cam_worker, ..._mvs, ..._daheng, ..._touptek
│   └── tests/                #   C++ unit tests (Catch2)
├── Examples/                 # programs built on the core (-DHIK_BUILD_EXAMPLES, default ON)
│   ├── RingBuffExample.cpp   #   ring-buffer walkthrough with simulated frames
│   ├── export_recordings.py  #   Python: export recordings as OME-TIFF and read them back
│   ├── newest_image.py       #   Python: the newest image by polling, waiting or callback
│   ├── CharacterizePerformance.py # Python: saving (write/readout per image) and to_rgba timing
│   └── v4l2_raw_frames.py    #   Python: raw frames of a V4L2 camera (USB webcam), without the package
├── bindings/
│   └── hik_py.cpp            # pybind11 module (_hik), low level
├── python/uc2_cam_py/        # the Python package
│   ├── camera.py             #   Camera + create_camera (the interface)
│   ├── data.py               #   ImgData, ImgMetaData
│   ├── hikrobot.py           #   HikRobot vendor class (+ model table)
│   ├── daheng.py             #   Daheng vendor class (+ model table)
│   ├── touptek.py            #   ToupTek vendor class (+ model table)
│   ├── simulated.py          #   simulated vendor class
│   ├── v4l2.py               #   V4L2 vendor class (USB webcams)
│   ├── _preview.py           #   live-view window behind create_camera(debug_window=True)
│   ├── _callback.py          #   the thread behind Camera.set_image_callback()
│   ├── _process.py           #   starts the camera process, searches cameras in one
│   ├── _sdk_env.py           #   environment of the processes that load a camera SDK
│   ├── exporter.py           #   list recordings, export them as OME-TIFF
│   ├── _uc2rb.py             #   reader for the .uc2rb recording files
│   ├── defaults.py           #   default values (later from config.yaml)
│   └── __main__.py           #   `python -m uc2_cam_py`: pick a camera, live view
├── tests/                    # pytest suite (Simulated always, real cameras with -m hardware)
├── Docs/                     # interface spec, ring-buffer reference, tooling, ARM checklist
├── CMakePresets.json         # build variants debug | profile | asan | tsan
├── pyproject.toml            # Python packaging (scikit-build-core + pybind11, uv)
├── VERSION                   # the version number, the only place it is written down
├── CHANGELOG.md              # what changed in which version
└── README.md
```

## Architecture

```mermaid
flowchart TD
    U["Your Python code"] --> P
    subgraph APP["Application process"]
        subgraph P["uc2_cam_py — Python package"]
            CAM["create_camera · Camera  ·  camera.py"]
            DATA["ImgData · ImgMetaData  ·  data.py"]
            VEND["HikRobotCamera · DahengCamera · ToupTekCamera · V4L2Camera · SimulatedCamera"]
            LOG["log forwarder thread  ·  _logging.py"]
        end
        subgraph EXT["_hik — pybind11 extension  ·  bindings/hik_py.cpp"]
            RC["RemoteCamera (default) · CameraBase (separate_process=False)"]
            IH["ImageHandle (zero-copy numpy view)"]
            LQ["log queue"]
        end
        P --> EXT
    end
    subgraph WP["Camera process — one per camera: uc2_cam_worker_mvs (HikRobot), uc2_cam_worker_daheng, uc2_cam_worker_touptek or uc2_cam_worker"]
        BASE["CameraBase (start/stop, settings, deliverFrame)"]
        RB["RingBuffer in a sealed memfd + FileStreamSink (.uc2rb)"]
        DEV["HikCamera → MvsCamera  ·  DahengCamera → GxDevice  ·  ToupTekCamera → ToupcamDevice  ·  V4l2Camera  ·  SimCamera"]
    end
    RC <-- "Unix socket: settings, logs, ring fd" --> BASE
    IH -. "shared memory, read in place" .- RB
    DEV -- "uc2_cam_worker_mvs only" --> SDK["MVS SDK — libMvCameraControl  ·  uc2_cam_py/_mvs"]
    SDK --> HW([HikRobot camera])
    DEV -- "uc2_cam_worker_daheng only" --> GX["Galaxy SDK — libgxiapi  ·  uc2_cam_py/_daheng"]
    GX --> DHW([Daheng camera])
    DEV -- "uc2_cam_worker_touptek only" --> TC["Toupcam SDK — libtoupcam  ·  uc2_cam_py/_touptek"]
    TC --> THW([ToupTek camera])
```

Acquisition runs entirely in C++ and never needs the GIL: the device thread
(SDK callback or simulation thread) copies each frame once into a ring slot;
Python reads slots as read-only numpy views; a writer thread streams the slots
to disk. By default all of that happens in a **camera process** per camera
(`create_camera(..., separate_process=True)`). The ring buffer of every session
is a memfd that the camera process hands to the application, which maps it, so
reading stays zero-copy. Settings are calls over a socket. If a camera process
dies, the camera is reported lost, images already read stay valid, and the other
cameras and the application carry on. With `separate_process=False` the same
C++ code runs in the application process instead; HikRobot, Daheng and ToupTek cameras do
not offer that, because it would load their SDK there.

There is one camera program per SDK: `uc2_cam_worker` has none and serves the
simulated camera and webcams, `uc2_cam_worker_mvs` links the MVS SDK and serves
HikRobot, `uc2_cam_worker_daheng` links the Galaxy SDK and serves Daheng, and
`uc2_cam_worker_touptek` links the Toupcam SDK and serves ToupTek. Two SDKs
therefore never meet in one process, and an SDK that is missing or crashes affects
its own vendor only. `list_cameras()` starts those with an SDK for a moment to
search for their cameras.

A polarization camera sorts its image on the way into the ring slot: that takes the
place of the one `memcpy`, so four channels cost no extra copy.

```mermaid
sequenceDiagram
    participant Py as Python (Camera)
    participant RC as RemoteCamera
    participant CB as CameraBase (camera process)
    participant Dev as Device thread (SDK callback)
    participant RB as RingBuffer (memfd)
    participant W as Disk writer thread

    Py->>RC: start()  (GIL released)
    RC->>CB: Start (socket)
    CB->>RB: new ring for the current geometry, open session (.uc2rb)
    CB-->>RC: ring fd (SCM_RIGHTS), then the answer
    RC->>RB: attach (map the same pages)
    loop every frame
        Dev->>CB: deliverFrame(data)
        CB->>RB: beginWrite → memcpy (the one copy) → commitWrite
        RB-->>W: notify → writev(header, slot) to disk
    end
    Py->>RC: get_last_image()
    RC-->>Py: ImgData (numpy view onto the shared slot, keeps the mapping alive)
    Py->>RC: stop() / close()  → the camera process ends
```

## Quick install

**To use the package**, install the wheel of a [release](https://github.com/openUC2/UC2_cam_py/releases)
(4.0.1 or newer). The drivers are inside, so it needs no SDK and no compiler, only Linux with glibc 2.36
or newer (Debian 12, Raspberry Pi OS, Ubuntu 24.04), `libx11-6`, for Daheng `libgomp1`, and once per
machine the [udev rule](#usb-cameras-udev-rules):

```bash
uv pip install https://github.com/openUC2/UC2_cam_py/releases/download/v<version>/uc2_cam_py-<version>-cp313-cp313-manylinux_2_36_aarch64.whl
```

**To work on it:** on Raspberry Pi OS, Debian or Ubuntu one script installs the drivers, builds the Python package and
tests it. Run it as your normal user; it asks for the password where it needs root:

```bash
tools/install_pycam.sh                      # everything; run it again at any time
tools/install_pycam.sh --vendors touptek    # only one vendor
tools/install_pycam.sh --test-only          # only the tests, e.g. after plugging in a camera
```

It downloads the drivers of HikRobot, Daheng and ToupTek from openUC2
([`External/drivers.toml`](External/drivers.toml)). If another program is using a camera, e.g. ImSwitch, the script
installs everything, but leaves the camera alone and skips the camera tests. All options:
`tools/install_pycam.sh --help`. The sections below describe the same steps by hand.

## Requirements

The camera SDKs: `uv run fetch_drivers` downloads and unpacks all three for this computer, or only those
named (`uv run fetch_drivers touptek`). By hand, or for another version:

- **The HikRobot MVS SDK — optional, no installation needed.** Put HikRobot's Linux packages
  (`MVS-<version>_Linux_<arch>_<date>.zip`, or the `.deb` in it; x86_64 and/or aarch64) into `External/hik/`
  and run `uv run fetch_mvs` once; see [External/hik/README.md](External/hik/README.md).
  **Without it** everything still builds - CMake warns - but without HikRobot support: only
  the `"Simulated"` camera and USB webcams (`"V4L2"`) are available, importing `uc2_cam_py`
  logs an ERROR saying so and why, `vendors()` leaves `"HikRobot"` out, and
  `create_camera(vendor="HikRobot")` (the
  default vendor) raises `RuntimeError`. After `fetch_mvs`, build again / reinstall the package.
  The same holds for an SDK that is there but does not fit: CMake compiles the code that uses
  the SDK and links against its library once at configure time (`core/cmake/MvsProbe.cmake`,
  cached until SDK or code change). The CMake switch `HIK_MVS` decides: `AUTO` (default: use
  the SDK if it is there and fits), `ON` (required: missing or unfit is an error), `OFF`
  (build without it).
  The SDK is proprietary and therefore not in git. The build uses only the copy in
  `External/hik/MVS`, not an installation in `/opt/MVS`; how to point it at another SDK is in
  the [FAQ](#how-do-i-set-the-path-of-the-camera-sdk). The installed Python package carries the
  runtime libraries in `uc2_cam_py/_mvs/`.
  Still needed once per machine, with `sudo`: the [udev rule](#usb-cameras-udev-rules) and usbfs
  memory for USB3 cameras and the network settings for GigE — HikRobot's scripts for the memory and
  the network land in `External/hik/MVS/scripts/`.
- **The Daheng Galaxy SDK — optional in the same way.** Put Daheng's Linux packages
  (`Galaxy_Linux-<x86|arm64>_Gige-U3_<...>.zip`) into `External/daheng/` and run
  `uv run fetch_daheng` once; see [External/daheng/README.md](External/daheng/README.md). Daheng's
  installer (`Galaxy_camera.run`) is not needed. The switch is `HIK_DAHENG` (`AUTO`, `ON`, `OFF`),
  the path `DAHENG_ROOT` ([FAQ](#how-do-i-set-the-path-of-the-camera-sdk)), the copy in the
  package `uc2_cam_py/_daheng/`. Without the SDK, `vendors()` leaves `"Daheng"` out and
  `create_camera(vendor="Daheng")` raises a `RuntimeError` that names the reason; importing the
  package only logs that at INFO level.
  Once per machine, with `sudo`: the [udev rule](#usb-cameras-udev-rules) and
  [USB memory](#daheng-cameras-are-not-found).
- **The ToupTek Toupcam SDK — optional in the same way.** Put ToupTek's package
  (`toupcamsdk.<date>.zip`, one for all architectures) into `External/touptek/` and run
  `uv run fetch_touptek` once; see [External/touptek/README.md](External/touptek/README.md). The
  switch is `HIK_TOUPTEK` (`AUTO`, `ON`, `OFF`), the path `TOUPTEK_ROOT`
  ([FAQ](#how-do-i-set-the-path-of-the-camera-sdk)), the copy in the package
  `uc2_cam_py/_touptek/`: 68 MB on x86_64, 50 MB on aarch64. Without the SDK it is as with Daheng:
  `vendors()` leaves `"ToupTek"` out, `create_camera(vendor="ToupTek")` raises a `RuntimeError` that
  names the reason, and importing the package only logs that at INFO level.
  Once per machine, with `sudo`: the [udev rule](#usb-cameras-udev-rules).
- **USB webcams (V4L2)** need only the kernel header `linux/videodev2.h` (package
  `linux-libc-dev` on Debian/Raspberry Pi OS, `kernel-headers` on Fedora), which a compiler
  setup usually brings. The CMake switch `HIK_V4L2` works like `HIK_MVS`: `AUTO` (default),
  `ON`, `OFF`. The user needs access to `/dev/video*` (group `video`, or the seat's ACL).
- A C++17 compiler, CMake ≥ 3.25, Ninja.
- For the Python package: [uv](https://docs.astral.sh/uv/) and Python 3.12 to 3.15
  (`requires-python = ">=3.12,<3.16"`, each version tested with `uv run py_versions`).
  Development uses 3.13, which uv installs automatically from `.python-version`.
  Free-threaded builds (`3.13t` and later) are not supported: CPython turns the GIL back on
  when it imports the module. Runtime dependencies, installed with
  the package: numpy, and tifffile for the OME-TIFF export.
- **For the preview window:** the X11 development headers. If they are missing:

  ```bash
  sudo dnf install libX11-devel        # Fedora / Nobara
  # or: sudo apt install libx11-dev    # Debian / Ubuntu
  ```

  Without them everything still builds and runs **headless**.

## USB cameras: udev rules

udev is the Linux service that creates the device files for plugged-in hardware; a udev rule tells
it who may open them. **Without a rule only root may open a USB industrial camera:** `lsusb` shows
it, but `uv run main` and `list_cameras()` do not find it, and `create_camera()` fails.

The rule is needed once per computer. Webcams (group `video`), GigE cameras and the simulated
camera need none.

1. **Create the rule** for your vendor:

   ```bash
   # HikRobot
   echo 'SUBSYSTEM=="usb", ATTRS{idVendor}=="2bdf", MODE="0666"' | sudo tee /etc/udev/rules.d/99-mvs-usb.rules

   # Daheng
   echo 'SUBSYSTEM=="usb", ATTRS{idVendor}=="2ba2", MODE="0666"' | sudo tee /etc/udev/rules.d/99-daheng-usb.rules

   # ToupTek (the rules that come with its SDK)
   echo 'SUBSYSTEM=="usb", ATTRS{idVendor}=="0547", MODE="0666"
   SUBSYSTEM=="usb", ATTRS{idVendor}=="04b4", MODE="0666"
   SUBSYSTEM=="hidraw", ATTRS{idVendor}=="0547", MODE="0666"
   SUBSYSTEM=="hidraw", ATTRS{idVendor}=="04b4", MODE="0666"' | sudo tee /etc/udev/rules.d/99-toupcam.rules
   ```

2. **Load it**, then unplug the camera and plug it in again:

   ```bash
   sudo udevadm control --reload-rules && sudo udevadm trigger
   ```

3. **Check it.** `lsusb` prints e.g. `Bus 004 Device 009: ID 2ba2:4d55 Daheng Imaging ...`. The
   device file with these two numbers must be open to everyone (`crw-rw-rw-`):

   ```bash
   ls -l /dev/bus/usb/004/009
   ```

- **ToupTek:** which of the two IDs a camera has depends on the model; the MTR3CMOS09000KMA has
  `0547`. `04b4` is the ID of the USB chip maker Cypress, so the rule also opens other devices
  with such a chip.
- `MODE="0666"` lets every user of the computer use the camera.
- For a camera of another vendor, `idVendor` is the four characters before the colon in `lsusb`.

## Preparing CMake
- Initially CMake might fail, due to the absence of pybind11
- pybind11 should be installed to the .venv when running

```bash
uv sync
```

- All configure settings live in `CMakePresets.json`. The `debug` preset points
  CMake at the `.venv` interpreter and its pybind11; the other presets
  (`profile`, `asan`, `tsan`) skip the Python module and need no pybind11.
  Each preset builds into `build/<preset>`:

```bash
cmake --preset debug && cmake --build --preset debug
```

- VS Code (CMake Tools) picks the presets up automatically
  (`"cmake.useCMakePresets": "always"`); choose one in the status bar.
- Profiling (perf/hotspot, callgrind/kcachegrind) and sanitizer/valgrind runs
  are described in [Docs/Tooling.md](Docs/Tooling.md).

## Build & run — Python (uv)

```bash
uv sync                                        # creates .venv (Python 3.13), builds the extension
uv run main                                    # pick a camera, live view (= python -m uc2_cam_py)
uv run py_tests                                # pytest; extra arguments go to pytest
uv run c_tests                                 # build + CTest of the debug preset; arguments go to ctest
uv run all_tests                               # c_tests, then py_tests
uv run py_versions                             # pytest under Python 3.12 ... 3.15, one env each in build/
```

`main`, `py_tests`, `c_tests`, `all_tests` and `py_versions` come from the dev-only helper package
`tools/devtasks` (installed with the `dev` group, not part of the `uc2_cam_py` wheel).

After C++ changes reinstall the package (Python imports a *copy* of the module):
`uv pip install -e . --no-build-isolation`.

## Using the camera (Python)

```python
import logging
import uc2_cam_py
from uc2_cam_py import ImgData, ImgMetaData

logging.basicConfig(level=logging.INFO)          # the C++ core logs through Python logging

print(uc2_cam_py.list_cameras())                 # every camera that can be opened (vendor, serial, ...)

with uc2_cam_py.create_camera(
    vendor="HikRobot",          # or "Daheng", "ToupTek", "V4L2", "Simulated" (no hardware needed)
    connection_type="USB3",     # "USB3" | "GigE" | None
    serial=None, index=None,    # neither -> first camera
    buffer_size=16,             # images in the ring buffer
    image_file_path="~/UC2_recordings",
    store_image_data=True,      # stream every image to a .uc2rb file
) as cam:
    print(cam.pixel_count, cam.range_exposure_time_ms, cam.range_binning)

    cam.exposure_time_ms = 5.0          # clamped to the camera's range
    cam.frame_rate_per_sec = 30.0
    cam.gain_db = None                  # automatic gain
    cam.binning = 2
    cam.roi = (100, 100, 800, 600)      # (x, y, width, height), unbinned sensor pixels
    print(cam.temperature_c)            # sensor temperature in degC, None if not reported
    if cam.can_set_temperature:         # the camera has cooling (e.g. a TEC)
        cam.temperature_setpoint_c = -10.0   # None switches the cooling off
        print(cam.is_temperature_reached)    # False until the sensor gets there
        cam.keep_cooling_on_close = False    # the default: close() switches the cooling off

    cam.start()
    img: ImgData | None = cam.get_last_image()
    if img is not None:
        frame = img.data                # read-only numpy view (H, W, C), no copy; C = 1 for mono
        result = frame.mean()
        if img.is_valid():              # not overwritten meanwhile -> result is consistent
            print(img.sequence, img.time_ns, result)
    img = frame = None                  # let go: a held image holds the camera back (see below)
    meta: ImgMetaData = cam.get_image_info()
    cam.store_image_data = False        # stop writing to disk; the acquisition goes on
    print(cam.recording_file, meta.width, meta.height)
    cam.store_image_data = True         # ... and on again: a new .uc2rb file, no restart
    cam.stop()
```

**When the buffer is full, the camera waits** until the disk writer has saved the oldest image and
your program no longer holds it, for at most 1 s per image. So no image is missing in the file,
but an `img` (or a view of it, `img.data`) you forget about, e.g. in a notebook, slows the camera
down, with a WARNING in the log. Keep images with `img.data.copy()`, or use `cam.start(full_policy="overwrite")`: the camera
then never waits, and a slow disk loses images from the file
([interface spec §7.5](Docs/UC2_cam_py_interface.md#75-recording)).

Besides polling with `get_last_image()`, a program can wait for the next image -
`cam.wait_for_image(timeout_s=1.0, newer_than=img)`, without the GIL - or have a function
called for every new image with `cam.set_image_callback(fn)`, on a thread of its own. Both end
at once when the camera is stopped or closed
([interface spec §7.10](Docs/UC2_cam_py_interface.md#710-waiting-for-new-images-and-callbacks)).
All three ways, with the simulated camera:

```bash
uv run python Examples/newest_image.py
```

How fast a machine is with a camera is measured by `Examples/CharacterizePerformance.py`,
with the first connected HikRobot camera (or `--simulated`). It measures two things:

- **Saving.** It records with `start(write_stats=True)` and prints mean, std, min and max of the
  disk write and the readout per image
  ([interface spec §7.5](Docs/UC2_cam_py_interface.md#75-recording)).
- **Display conversion.** It times `ImgData.to_rgba()`, SIMD against scalar, on the camera's last
  image and on fixed synthetic 1920 x 1200 images ([§7.11](Docs/UC2_cam_py_interface.md#711-display-images-imgdatato_rgba)).

```bash
uv run python Examples/CharacterizePerformance.py             # 100 images to ./Examples/SampleData.uc2rb
uv run python Examples/CharacterizePerformance.py --no-rgba   # saving only, e.g. a long run with --images 3000
uv run python Examples/CharacterizePerformance.py --help      # images, buffer size, target, to_rgba runs
```

Raw frames of a V4L2 camera (a USB webcam, also on a Raspberry Pi) are saved by
`Examples/v4l2_raw_frames.py`. It talks to V4L2 directly (ioctl + mmap, no `v4l2-ctl` or
OpenCV), without the package's camera interface - a quick look at what a camera delivers.
Each frame is written unchanged (e.g. YUYV, two bytes per pixel), with `frames.json` for
format and timestamps. The first `--skip` frames (default 60) are thrown away, because a
camera regulating its exposure delivers black or white frames for about a second after
the start:

```bash
uv run python Examples/v4l2_raw_frames.py --list      # formats, sizes, frame rates, controls of the first USB camera
uv run python Examples/v4l2_raw_frames.py             # 10 frames YUYV 1920x1080 to ./Examples/V4L2Frames
uv run python Examples/v4l2_raw_frames.py --device /dev/v4l/by-id/... --size 640x480 --frames 100 --tiff
```

Live view without extra dependencies — `debug_window=True` is the only way to open a
window. It shows the newest image until the camera is closed; without X11 an error is
logged and the camera works without it:

```python
import time

with uc2_cam_py.create_camera(vendor="Simulated", start_on_init=True, store_image_data=False,
                              debug_window=True) as cam:
    time.sleep(10)                           # the window runs on a thread of its own
```

`uc2_cam_py.list_cameras()` lists every camera that can be opened, over all vendors
(`CameraInfo`: vendor, model, serial, connection type; for a webcam its stable `device` path,
for a HikRobot or Daheng camera its `user_name` and, with GigE, its `ip`); open one with
`create_camera(vendor=info.vendor, serial=info.serial)`, a ToupTek camera with `index=...`, because
its SDK tells the serial number only once the camera is open.

**Polarization cameras (vendor `"Daheng"`).** Such a camera, e.g. the MER2-502-79U3M POL, has a
polarizer on every pixel, in blocks of 2 x 2 with the directions 0, 45, 90 and 135 degrees. Its
images come with one channel per direction, so a 2448 x 2048 sensor gives `(1024, 1224, 4)`:

```python
import numpy as np

with uc2_cam_py.create_camera(vendor="Daheng", start_on_init=True, store_image_data=False,
                              link_throughput_mb_per_s=395) as cam:   # 78.8 fps; factory setting 300: 59.8
    print(cam.polarization_angles_deg)       # (0, 45, 90, 135): the angle of each channel
    img = cam.wait_for_image(timeout_s=2.0)
    i0, i45, i90, i135 = np.moveaxis(img.data.astype(np.float32), -1, 0)
    s0, s1, s2 = (i0 + i45 + i90 + i135) / 2, i0 - i90, i45 - i135
    degree = np.hypot(s1, s2) / np.maximum(s0, 1)        # degree of linear polarization
    angle = np.degrees(0.5 * np.arctan2(s2, s1)) % 180   # its angle
    grey = img.to_rgba()                     # the mean of the four; channels=2 shows the 90 degree one
```

**Frame rate of a Daheng camera.** The camera limits its own data rate, and that limits the frame
rate. From the factory it is 300 MB/s; `link_throughput_mb_per_s` (35 to 400) changes it. Measured
with the MER2-502-79U3M POL at full size on a USB3 port of a PC:

| `link_throughput_mb_per_s` | `Mono8` | `Mono10` | Lost images |
|---|---|---|---|
| 300 (factory setting) | 59.8 fps | 29.9 fps | none |
| **395 (recommended)** | **78.8 fps** | 39.4 fps | none (`Mono8`: 47,261 images in 10 minutes) |
| 400 (maximum) | 79.1 fps | 39.6 fps | `Mono8`: about one every 14 s |

- At 400 the sensor is slightly faster than USB3, so the camera drops an image now and then. The log
  says so: WARNING `DahengCamera: the camera dropped ... frame(s)`.
- Without the option the camera keeps its present limit, until it is unplugged also the one of an
  earlier program. Pass the option if the frame rate matters.
- `Mono10` halves the rate, because each pixel takes two bytes. The exposure time is a limit, too:
  78.8 fps need 12.5 ms or less.
- `cam.frame_rate_per_sec` reads the rate the camera reaches with the present settings.
- On a Raspberry Pi 5 (`Mono8`, four channels) the camera runs without losses up to 350 MB/s, at
  69.8 fps. At 395 it reaches 77.6 fps and loses about 1.2 images/s. Pass
  `link_throughput_mb_per_s=350` there.

The live view shows the mean as well. `polarization="mosaic"` gives the raw image
`(2048, 2448, 1)` instead, `pixel_format="Mono10"` 10 bits in `uint16`. The ROI is always in
sensor pixels; binning is only possible with the mosaic, because the camera adds up neighbouring
pixels and so mixes the directions.

The angles name the direction of the light that a channel passes: 0 degrees is along the image rows,
and they count counter-clockwise as seen from behind the camera. So the light of a monitor with
vertical polarization is brightest in channel 2 (90 degrees) of an upright camera. The assignment was
checked that way with the MER2-502-79U3M POL.

**Cooled cameras (vendor `"ToupTek"`).** The images are the raw ones of the sensor, by default with
the most bits it has: the MTR3CMOS09000KMA delivers `"Mono14"`, 0 to 16383 in `uint16`.
`pixel_format="Mono8"` halves the amount of data. `binning` offers 1 and 2. This example has not run
on a real camera yet:

```python
with uc2_cam_py.create_camera(vendor="ToupTek", store_image_data=False) as cam:
    cam.temperature_setpoint_c = -10.0       # switches the cooling on
    while not cam.is_temperature_reached:
        time.sleep(1)
    cam.exposure_time_ms = 2000
    cam.start()
    img = cam.wait_for_image(timeout_s=5.0)  # longer than the exposure
    cam.keep_cooling_on_close = True         # stay cold for the next program; default: off on close
```

**USB webcams (vendor `"V4L2"`).** Any webcam the kernel drives with `uvcvideo` works, on a PC
and on a Raspberry Pi, without extra libraries. Its images are stored raw, as the camera
delivers them: YUYV as `uint8 (H, W, 2)` with `pixel_format` `"YUV422_8"`; `to_rgba()` shows
them in colour. Open it by its stable name (`/dev/videoN` changes when it is plugged in again);
format, size and frame rate are chosen when opening, gain in dB, binning and ROI do not exist
(details: [interface spec §8](Docs/UC2_cam_py_interface.md#8-vendors)):

```python
cams = [c for c in uc2_cam_py.list_cameras() if c.vendor == "V4L2"]
# Largest size, fastest rate; or e.g. width=1280, height=720, frame_rate=30, pixel_format="YUYV".
with uc2_cam_py.create_camera(vendor="V4L2", device=cams[0].device,   # /dev/v4l/by-id/...
                              start_on_init=True, store_image_data=False) as cam:
    img = cam.wait_for_image(timeout_s=2.0)
    print(cam.pixel_format, img.data.shape)  # YUV422_8 (1080, 1920, 2)
    rgba = img.to_rgba(960)                  # colour, 960 wide
```

1080p60 YUYV is about 250 MB/s: on a Pi it needs a USB 3 port, and a recording at that rate
an SSD, not an SD card. The first second after the start may be black or white while the
camera's automatic exposure settles.

Interactive live view: `uv run main` (or `uv run python -m uc2_cam_py`) lists the cameras, opens the one
whose index you type and shows each new image in the debug window (nothing is written
to disk). Enter, Ctrl+C or closing the window stops it. It also ends, with exit code 1, when the
camera is lost, e.g. unplugged:

```
Index  Name                Vendor     Connection  Serial
0      MER2-502-79U3M POL  Daheng     USB3        ABC12345678
1      UC2-SIM             Simulated  -           SIM-0001
Camera index (0-1, Enter = quit):
```

That is also the quick test whether a camera works. The libraries of the camera SDKs are located
automatically; no `LD_LIBRARY_PATH` needed.

### Exporting recordings as OME-TIFF

Recordings (`store_image_data=True`) are `.uc2rb` files. `uc2_cam_py.exporter` lists them and
converts them to OME-TIFF, which Fiji/Bio-Formats, napari and tifffile open directly:

```python
from uc2_cam_py import exporter

for path in exporter.list_raw_files():               # default: ~/UC2_recordings
    with exporter.export_as_ome_tiff(path) as tif:   # writes <name>.ome.tif next to it, returns it open
        print(tif.series[0].shape)                   # (T, H, W), or (T, H, W, C) with 3 or 4 channels
```

The session header of the recording is in the OME-XML and in TIFF tag 65401 of the first page;
the frame header of every image is in its OME `Plane` and in TIFF tag 65400 of its own page
(details: [interface spec §9.1](Docs/UC2_cam_py_interface.md#91-export-of-recordings-uc2_cam_pyexporter)).
A complete example, which also runs without a camera:

```bash
uv run python Examples/export_recordings.py --demo   # record with the simulated camera, export, read back
uv run python Examples/export_recordings.py [FOLDER] # export every recording in FOLDER
```

## Tests

**Python** (pytest). Most interface tests run several times: against the simulated
camera (always, also as a polarization camera) and against a HikRobot camera, a
Daheng camera, a ToupTek camera and a webcam (marker `hardware`, skipped when none is connected).
`display` tests open a preview window and are skipped without a display.

```bash
uv run all_tests                  # C++ and Python, both always run; exit code != 0 if one fails
uv run py_tests                   # all pytest tests (hardware/display skip themselves)
uv run py_tests -m "not hardware" # everything that needs no camera
uv run py_tests -m hardware       # the same checks on a real camera
UC2_DISPLAY_SECONDS=30 uv run py_tests -m display   # live view in the debug window, longer
uv run py_versions                # pytest under every Python of requires-python (3.12 ... 3.15)
uv run py_versions 3.15 -m "not hardware"   # leading 3.N pick versions, the rest goes to pytest
```

`py_versions` sets up one environment per Python version in `build/venv-py<version>` from
`uv.lock` and builds the extension into it, the first time from scratch. Every version runs,
even after one has failed; the exit code is != 0 if one did. The C++ tests do not depend on
the Python version, so they stay in `c_tests`.

The interpreters come from uv: a system Python if there is one, else one that
`uv python install 3.N` installed. Whether uv downloads a missing one by itself depends on its
setting `python-downloads`. The RPM-packaged uv of Fedora sets it to `manual` (and prefers
system Pythons); uv then stops and names the `uv python install` that is needed.

**C++** (Catch2 via CTest — every preset builds the tests):

```bash
uv run c_tests                    # configure if needed, build and test the debug preset
uv run c_tests -R waitForFrame    # arguments go to ctest
cmake --preset debug && cmake --build --preset debug && ctest --preset debug   # the same by hand
ctest --preset asan    # same suite under ASan + UBSan + LSan (after building that preset)
ctest --preset tsan    # same suite under TSan
```

Without presets, the core alone: `cmake -S core -B build/core -DHIK_BUILD_TESTS=ON`
(off by default there).

The C++ unit tier (ring buffer, camera helpers, logging, the simulated camera
end to end, error-code mapping, headless `ImageWindow`, SDK init) needs no
camera. Everything that links an SDK is in a program of its own,
`hikcam_mvs_tests`, `hikcam_daheng_tests` and `hikcam_touptek_tests`, so `hikcam_core_tests` also
shows that the core needs no SDK.
The `[hardware]` tests (built by the presets) open a HikRobot camera
through `MvsCamera` and `HikCamera`, a Daheng camera through `DahengCamera`, a ToupTek camera
through `ToupTekCamera`, and a USB webcam through `V4l2Camera`
(`UC2_V4L2_DEVICE`, else the first one found); they SKIP themselves when none is
connected. `uv run py_tests -m v4l2` runs the Python tests on the webcam.

## Versioning

`uc2_cam_py` follows [Semantic Versioning](https://semver.org/): `MAJOR.MINOR.PATCH`.

- **MAJOR** for a change that breaks existing users: the Python interface
  (`Docs/UC2_cam_py_interface.md`) or a `.uc2rb` file layout that older readers cannot read.
- **MINOR** for new functions, options or vendors that leave existing code working.
- **PATCH** for bug fixes.

The number is written down in one place only, the file [`VERSION`](VERSION). Everything else
derives from it:

| Where | How it gets there |
|---|---|
| package metadata (`pip show`, wheel name) | `pyproject.toml` reads `VERSION` (`[tool.scikit-build.metadata.version]`) |
| C++ `hik::version()`, `_hik.__version__` | `core/cmake/UC2Version.cmake` reads `VERSION`; only `core/src/Version.cpp` sees it |
| `uc2_cam_py.__version__` | taken from `_hik`, so it is the version of the C++ code actually loaded |
| `uc2_cam_worker --version`, also `..._mvs`, `..._daheng` and `..._touptek` | the camera process; `create_camera` refuses one of another version or protocol |
| every recording | `softwareVersion` in the `.uc2rb` header and the `.json` sidecar, `ImgMetaData.software_version` |

A build picks up a changed `VERSION` by itself (CMake re-configures, uv rebuilds).

**Releasing a version:**

1. Set the new number in `VERSION`.
2. Add a section to [`CHANGELOG.md`](CHANGELOG.md) (move the "Unreleased" entries there).
3. `uv pip install -e . --no-build-isolation`, then `uv run all_tests` and
   `uv run py_versions`.
4. Commit, then tag the commit: `git tag -a vX.Y.Z -m "uc2_cam_py X.Y.Z"`, and push both. The workflow
   [`wheels`](.github/workflows/wheels.yml) builds the wheels with the drivers for ARM and x86_64, tests
   them and publishes them as release `vX.Y.Z`. The same on your own machine: `tools/wheels.sh build` and
   `tools/wheels.sh test` (Docker).

## Debugging the C++ code from VS Code

`.vscode/launch.json` has two configurations:

| Configuration | Debugger | Breakpoints that work |
|---|---|---|
| *Debug test.py* | debugpy | Python only |
| *Debug C++ (python -m uc2_cam_py)* | gdb (cppdbg) | C++ only |

The C++ one launches `.venv/bin/python -m uc2_cam_py` under gdb, so breakpoints in
`core/src/*.cpp` and `bindings/hik_py.cpp` are hit through the whole call chain
(pybind11 → `RemoteCamera`, or `CameraBase` with `separate_process=False`). A breakpoint stays "unverified" until
`import uc2_cam_py` loads the extension, then gdb resolves it — that is expected.

**Cameras run in their own process by default.** Under gdb the configuration reaches the
application side (bindings, `RemoteCamera`); `CameraBase`, `HikCamera`, the ring buffer's
producer and the disk writer run in `uc2_cam_worker`, `uc2_cam_worker_mvs`,
`uc2_cam_worker_daheng` or `uc2_cam_worker_touptek`. To debug those,
attach a second debugger to the camera process: `gdb -p <camera.process_id>`. For the simulated
camera and webcams there is a second way: open them with `separate_process=False` (or set
`uc2_cam_py.defaults.SEPARATE_PROCESS = False` first). HikRobot, Daheng and ToupTek cameras refuse
that with a `ValueError`.

**The catch: `cmake --build --preset debug` alone is not enough.** Python does not import
the `_hik*.so` from the build tree. The editable install puts a meta path finder
at `sys.meta_path[0]` that hard-maps `uc2_cam_py._hik` to a *copy* under
`.venv/lib/python3.13/site-packages/uc2_cam_py/`, so `PYTHONPATH` cannot redirect
it either. That copy is built `Release` and **stripped** — gdb finds no symbols
in it.

Rebuild it as a Debug build instead:

```bash
SKBUILD_CMAKE_BUILD_TYPE=Debug uv pip install -e . --no-build-isolation
```

This is what the `uc2_cam_py: Debug-Build (editable reinstall)` task in
`.vscode/tasks.json` runs, and the C++ configuration invokes it as a
`preLaunchTask` — so every debug session picks up your latest C++ changes.
`Debug` also disables stripping on its own (scikit-build-core only strips for
`Release`/`MinSizeRel`), so no extra flag is needed. Verify with:

```bash
file .venv/lib/python3.13/site-packages/uc2_cam_py/_hik.cpython-313-*.so
# want: "with debug_info, not stripped"
```

To go back to an optimised module, reinstall without the variable:
`uv pip install -e . --no-build-isolation`.

For problems that do not involve Python at all, debugging
a C++ program directly is simpler, e.g. `build/debug/Examples/RingBuffExample` (ring buffer
with simulated frames) or `build/debug/core/tests/hikcam_mvs_tests` (camera code) — the launch
configuration "Debug C++ (CMake launch target)" debugs whichever target is
selected in the CMake Tools status bar, in the active preset.

## Notes / troubleshooting

- **No cameras found**
  - GigE: the camera and your network card must be in the same subnet. HikRobot's
    `Ip_Configurator` (part of the full MVS package, not of `External/hik/MVS`) checks and
    assigns the camera IP.
  - USB3: 
  1. correct camera installation
      - Camera should be shown in lsusb
      - `External/hik/MVS` contains `include/` and `lib/64` (or `lib/aarch64`) — else run `uv run fetch_mvs`
  2. your user may open the camera: [USB cameras: udev rules](#usb-cameras-udev-rules)
  3. make sure the USB filesystem buffer is large enough; the SDK ships
    `sudo External/hik/MVS/scripts/set_usbfs_memory_size.sh` for that.
- **Verify against Hik's own tool**: the MVS GUI client (full MVS installation, optional)
  is handy to confirm the camera is reachable independently of this tool.
- **The MVS installer's environment** (`LD_LIBRARY_PATH=/opt/MVS/lib/...`, `MVCAM_*`,
  `ALLUSERSPROFILE` in `~/.bashrc`/`~/.profile`) is no longer needed and does not interfere:
  `uc2_cam_worker_mvs` carries a DT_RPATH to the SDK in the package and gets the SDK variables
  when it is started. The environment of your application stays as it is. Remove those lines if
  no other software uses `/opt/MVS`.
- **Which SDK is loaded?** `uc2_cam_worker_mvs --sdk-path`, likewise `uc2_cam_worker_daheng` and
  `uc2_cam_worker_touptek`, prints its directory, also without a camera; the programs are next to the `_hik` module in the installed package
  (`.venv/lib/python3.13/site-packages/uc2_cam_py/`).
- The camera runs with `TriggerMode = Off` (free-run); the `trigger` setting is a
  placeholder for now.
- **`uv run …` fails with "No such file or directory" after moving or renaming the
  project directory:** the scripts in `.venv/bin` still point to the old path. Recreate the
  venv: `rm -rf .venv && uv sync`. Build trees configured before the move need
  `cmake --preset <name> --fresh` (and removing `build/<name>/_deps/catch2-subbuild`).

### Daheng cameras are not found

`lsusb` must show the camera (`2ba2:... Daheng Imaging`). Then, once per computer:

1. **[udev rule](#usb-cameras-udev-rules)**, so that a normal user may open the camera. Without it
   the search finds nothing and logs a WARNING that names the camera.
2. **USB memory.** Linux allows 16 MB for USB transfers by default, too little for a 5 MP camera:

   ```bash
   echo 1000 | sudo tee /sys/module/usbcore/parameters/usbfs_memory_mb   # until the next reboot
   ```

   For good: the kernel parameter `usbcore.usbfs_memory_mb=1000`. Daheng's script
   `set_usbfs_memory_size.sh` in `External/daheng/Galaxy/<arch>/scripts/` writes it into the GRUB
   configuration; read it before running it.
3. **`libgomp`** (OpenMP runtime): the SDK needs it. It is on every system with a compiler, else
   install `libgomp1` (Debian, Raspberry Pi OS) or `libgomp` (Fedora).
4. **Raspberry Pi 5: the kernel with 4 KB pages.** The standard kernel of the Pi 5 uses memory pages
   of 16 KB. A library of Daheng's ARM package (`liblog4cplus_gx.so`, SDK 2.4) is laid out for 4 KB
   only, so the loader refuses it with "ELF load command address/offset not page-aligned", and no
   Daheng camera is found. Add the line `kernel=kernel8.img` to `/boot/firmware/config.txt` and
   reboot; `getconf PAGESIZE` then prints 4096. HikRobot's libraries work with both kernels.
   (Confirmed on a Pi 5; `uv run c_tests` fails the same way there.)

"In use by another program?" when opening means what it says, e.g. Daheng's GalaxyView.

# FAQ

## My camera is not found. What can I do?

1. **`lsusb` does not show the camera:** check the cable, the port and the power supply.
2. **`lsusb` shows it, but `uv run main` does not: most often the udev rule is missing.** Compare
   the numbers of bus and device in `lsusb` with the device file, e.g. `ls -l /dev/bus/usb/004/009`.
   If it does not start with `crw-rw-rw-`, create the rule:
   [USB cameras: udev rules](#usb-cameras-udev-rules). For a Daheng or ToupTek camera, a WARNING in
   the log says the same. (Webcams need no rule, but your user must be in the group `video`.)
3. **The rule is there:** `uc2_cam_py.vendors()` must name the vendor of the camera, else the
   package was built without its SDK ([Requirements](#requirements)).
4. **Still nothing:** see [Notes / troubleshooting](#notes--troubleshooting) for HikRobot and GigE
   cameras, and [Daheng cameras are not found](#daheng-cameras-are-not-found).

## How do I set the path of the camera SDK?

HikRobot cameras need the MVS SDK, Daheng cameras the Galaxy SDK, ToupTek cameras the Toupcam SDK;
webcams and the simulated camera need none. All paths are set in the same way. The text below uses
HikRobot as the example; for the others put in their names:

| | HikRobot | Daheng | ToupTek |
|---|---|---|---|
| CMake variable for the path | `MVS_ROOT` | `DAHENG_ROOT` | `TOUPTEK_ROOT` |
| the directory holds | `include/`, `lib/64` or `lib/aarch64` | `inc/`, `lib/x86_64` or `lib/armv8` | `inc/`, `linux/x64` or `linux/arm64/glibc` |
| default | `External/hik/MVS` | `External/daheng/Galaxy/x86_64` or `.../aarch64` | `External/touptek/Toupcam` |
| filled by | `uv run fetch_mvs` | `uv run fetch_daheng` | `uv run fetch_touptek` |
| copy in the package | `uc2_cam_py/_mvs/` | `uc2_cam_py/_daheng/` | `uc2_cam_py/_touptek/` |
| switch `AUTO`, `ON`, `OFF` | `HIK_MVS` | `HIK_DAHENG` | `HIK_TOUPTEK` |
| which one was built in: `grep <name> build/*/CMakeCache.txt` | `HIKCAMTEST_MVS_ROOT` | `HIKCAMTEST_DAHENG_ROOT` | `HIKCAMTEST_TOUPTEK_ROOT` |
| if it is missing | ERROR on import | INFO on import, reason in the `RuntimeError` of `create_camera` | as with Daheng |

Several at once, in any of the places below:

```toml
config-settings-package = { uc2-cam-py = { "cmake.define.MVS_ROOT" = "/opt/MVS", "cmake.define.DAHENG_ROOT" = "/opt/Galaxy" } }
```

**The path is set when `uc2_cam_py` is built, not when it runs.** The build copies the SDK's
libraries into the package (`uc2_cam_py/_mvs/`), and the program uses that copy. A new path
therefore takes effect with the next build.

**The default is `External/hik/MVS` in this project**, which `uv run fetch_mvs` fills (see
[Requirements](#requirements)). An installation in `/opt/MVS` is **not** used by itself, even if
`MVCAM_SDK_PATH` or `LD_LIBRARY_PATH` point there: HikRobot's installer sets these variables, and
`uc2_cam_py` ignores them.

To use another SDK, set the CMake variable `MVS_ROOT` to the directory that contains `include/` and
`lib/64` (on a Raspberry Pi `lib/aarch64`), e.g. `/opt/MVS`. Where to set it depends on what you build:

- **The Python package in this project** (`uv run`, `uv sync`): in the file `~/.config/uv/uv.toml`
  (create it if needed). It applies to this computer only and is not in git:

  ```toml
  config-settings-package = { uc2-cam-py = { "cmake.define.MVS_ROOT" = "/opt/MVS" } }
  ```

  The next `uv run` or `uv sync` notices the change and builds again. Delete the line to go back to
  the default. (`uv pip install -e . -C cmake.define.MVS_ROOT=/opt/MVS` does not last: the next
  `uv run` builds again with the default.)

- **Your own project that depends on `uc2_cam_py`:** in its `pyproject.toml`:

  ```toml
  [tool.uv]
  config-settings-package = { uc2-cam-py = { "cmake.define.MVS_ROOT" = "/opt/MVS" } }
  ```

- **The C++ code and its tests** (`uv run c_tests`, CMake presets): once per build tree, which
  remembers it:

  ```bash
  cmake --preset debug -DMVS_ROOT=/opt/MVS
  cmake --preset debug -UMVS_ROOT            # back to the default
  ```

**Which SDK was used?** The build trees know it (`uc2_cam_worker_mvs --sdk-path` always names the
copy in the package):

```bash
grep HIKCAMTEST_MVS_ROOT build/*/CMakeCache.txt
```

**If the path is wrong**, or the SDK does not fit, the build still succeeds, but without HikRobot
support. `import uc2_cam_py` then logs an ERROR that names the reason, e.g.
`/opt/MVS/include/MvCameraControl.h is missing`. With `HIK_MVS=ON`, set the same way as `MVS_ROOT`,
the build fails instead.

## What's the info in "lost_packets"?

lost_packets` isn't an action — it's a **read-only diagnostic counter** attached to each frame. It reports **how many transport packets were lost while that specific frame was being transferred from the camera to the host**.

It comes straight from the SDK's per-frame metadata (`MV_FRAME_OUT_INFO_EX.nLostPacket`).
The previous `Frame.lost_packets` property was removed together with the old
`Grabber` API; the new interface does not expose it yet (a candidate for the
per-frame header).

### What it means practically

A camera image is transmitted in many packets (very much a GigE Vision concept, also relevant on USB3). If some don't arrive, that count is non-zero and **the frame is likely incomplete/corrupted** (missing rows or garbled regions).

- `lost_packets == 0` → the frame arrived intact (the normal case).
- `lost_packets > 0` → a transfer problem for *that* frame. Common causes: network congestion, marginal cabling, the host not draining fast enough, or (on GigE) a too-small stream packet size / no jumbo frames. Pair it with gaps in `frame_num` to detect dropped frames.

So it's a **health/quality signal you can monitor**, not something that changes behavior. Typical use: log or check it, and if it's consistently non-zero on a GigE camera, increase the stream packet size (jumbo frames / `GevSCPSPacketSize`), improve the link, or lower the frame rate.

For your monochrome USB3 camera (MV-CA023-10UM) you'd normally expect it to stay 0; a persistently rising value would point at a USB bandwidth/cabling issue.

One caveat: it reflects packet loss the SDK is aware of at the transport layer — treat it as an indicator, not a guarantee that a 0 means bit-perfect data.

## Is the frame rate setting a native setting of the HIK Camera?

It's a **native camera setting** — real hardware/firmware frame-rate control, not client-side frame filtering.

`cam.frame_rate_per_sec = fps` writes the camera's own GenICam nodes ([HikCamera.cpp](core/src/HikCamera.cpp)):

```cpp
setBoolNode("AcquisitionFrameRateEnable", true);   // let firmware regulate the rate
setFloatNode("AcquisitionFrameRate", fps);         // target rate, timed by the sensor
```

There is **no software throttling** anywhere. The acquisition path is strictly `OneByOne` — every frame the camera produces is copied into the ring buffer; nothing is dropped or sampled to hit a rate.

### What the camera actually does
- `AcquisitionFrameRateEnable = true` switches the sensor from free-running at its maximum to **firmware-regulated timing**; it paces exposures/readouts to hit your target. With it `false`, the camera runs as fast as the current exposure/readout allow.
- `AcquisitionFrameRate` is a **target/upper bound**, hardware-timed — so it's precise and low-jitter, and it genuinely reduces the data the camera sends (less bandwidth/CPU), which software filtering could never do.

### Important caveat: it's bounded by physics
The requested rate can't exceed what **exposure time + sensor readout + ROI + interface bandwidth** allow. Example: a 50 ms exposure caps you near ~20 fps no matter what you request — ask for 30 and the camera silently regulates to what's achievable.

`cam.frame_rate_per_sec = None` removes the limit; reading `frame_rate_per_sec` then returns the read-only `ResultingFrameRate` node, i.e. what the camera *actually* delivers given the current exposure/ROI. With a limit set, it returns the configured target.

# Tested hardware

| Camera | Interface | `vendor` | Tested on |
|---|---|---|---|
| HikRobot MV-CA023-10UM (mono, 1920 × 1200) | USB3 | `"HikRobot"` | PC, Raspberry Pi 5 (1) |
| Daheng MER2-502-79U3M POL (polarization, 2448 × 2048) | USB3 | `"Daheng"` | PC, Raspberry Pi 5 (2) |
| Daheng MER2-1220-32U3M (mono, 4024 × 3036) | USB3 | `"Daheng"` | PC |
| "USB Camera3" (`0bda:5858`), YUYV 1920 × 1080 at 60 images/s | USB3 | `"V4L2"` | PC |
| SunplusIT "HD Webcam" (`04f2:b71a`, built into a laptop), colour and infrared | USB2 | `"V4L2"` | PC |

(1) The Raspberry Pi last in November 2026 with the versions 2.1 and 2.2, not since the MVS SDK runs
in a program of its own.

(2) With the kernel with 4 KB pages ([Daheng cameras are not found](#daheng-cameras-are-not-found),
point 4); without losses up to 350 MB/s.

| Computer | System |
|---|---|
| PC, AMD Ryzen 9 5900HX (x86_64) | Nobara Linux 44 (Fedora) |
| Raspberry Pi 5 (aarch64) | Raspberry Pi OS 64-bit (Trixie) |

**Not tested yet:** ToupTek cameras (vendor `"ToupTek"`, written for the MTR3CMOS09000KMA, so far only
run without a camera), GigE cameras, colour cameras of HikRobot and Daheng, several real cameras at
once, and webcams on a Raspberry Pi.
