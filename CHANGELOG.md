# Changelog

All notable changes to `uc2_cam_py` are recorded here. The format follows
[Keep a Changelog](https://keepachangelog.com/en/1.1.0/), and the project uses
[Semantic Versioning](https://semver.org/) (see "Versioning" in the README).

## [Unreleased]

## [4.0.1] - 2026-12-19

### Added

- **Ready-built wheels** for 64-bit ARM and x86_64, Python 3.12 and 3.13, with the drivers of HikRobot,
  Daheng and ToupTek inside: attached to each GitHub release from this one on. They need neither an SDK
  nor a compiler (README, "Quick install"). GitHub Actions build and test them (`wheels.yml`);
  `tools/wheels.sh` does the same on your own machine.
- **`uv run fetch_drivers`** downloads the SDKs of all three vendors from openUC2 and unpacks them.
  `External/drivers.toml` lists them with their SHA-256.
- **`tools/install_pycam.sh`** installs the camera drivers, builds the Python package and tests it, in
  one go. It leaves a camera alone that another program is using.
- `fetch_mvs` also takes HikRobot's `.deb`, `fetch_daheng` a zip that was renamed or packed again.

### Fixed

- **ToupTek:** opening a camera that another program has now fails with "in use by another program?".
  Until now it seemed to open, without a serial number, and failed only when started: the SDK hands out
  a handle all the same.
- What a vendor's SDK prints no longer ends up in the standard output of your program, but in its
  stderr. HikRobot's, for one, prints `XOpenDisplay Fail` on a computer without a display.
- The tests no longer fail on a kernel with 16 KB pages because of Daheng's library for ARM, nor on a
  system with its own `libtoupcam.so`. The C++ tests that start Daheng's SDK are skipped on a machine
  without a USB bus, such as the virtual machines of GitHub Actions, where it cannot start.

## [4.0.0] - 2026-12-18

**Breaks existing programs** that use one of the functions in the table. Only the processes of
HikRobot cameras load the MVS SDK now, never the application. An SDK that crashes, hangs or is
missing affects HikRobot cameras only, and its FFmpeg no longer meets that of OpenCV, PyAV or Qt
in your program.

| Until 3.0.0 | Now |
|---|---|
| `list_devices(connection_type)` | `list_cameras()`, filtered by `info.vendor` and `info.connection_type` |
| `DeviceInfo`: `transport`, `model_name`, `serial`, `user_name`, `ip` | `CameraInfo`: `connection_type`, `model`, `serial`, `user_name`, `ip` |
| `run_connection_test()`, the program `HikStandAlone` | `uv run main` (`python -m uc2_cam_py`) |
| `initialize()`, `finalize()` | not needed; the camera process does that itself |
| `create_camera(vendor="HikRobot", separate_process=False)` | raises `ValueError`; to debug: `gdb -p <camera.process_id>` |

### Added

- **Daheng cameras:** `create_camera(vendor="Daheng")`, through the same interface as HikRobot.
  They also appear in `list_cameras()` and `uv run main`.
  - Tested on x86 with two USB3 cameras, the MER2-502-79U3M POL (polarization) and the MER2-1220-32U3M
    (mono, 12 MP), and with the first one on a Raspberry Pi 5: there without losses up to 350 MB/s
    (69.8 images/s). Not tested: GigE and colour cameras. On a Raspberry Pi 5 the SDK needs the kernel
    with 4 KB pages (README, "Daheng cameras are not found").
  - An unplugged camera ends the acquisition, as with HikRobot and webcams. Daheng's SDK 2.4 for ARM
    does not report it, so the camera is asked when no image came for 1 s; the acquisition then ends
    about 2 s after the cable was pulled.
  - Options: `pixel_format="Mono8"|"Mono10"` (colour cameras: Bayer), `polarization` and
    `link_throughput_mb_per_s=35...400`. The MER2-502-79U3M POL leaves the factory limited to 300 MB/s
    (59.8 images/s); with 395 it delivers 78.8 images/s without losses. At 400 it loses an image
    about every 14 s.
  - The vendor's Galaxy SDK is not part of this repository: put the package into `External/daheng/`
    and run `uv run fetch_daheng`, or set `DAHENG_ROOT` or `HIK_DAHENG=AUTO|ON|OFF`, the
    counterparts of `MVS_ROOT` and `HIK_MVS`. `uc2_cam_worker_daheng --sdk-path` prints which SDK
    gets loaded. Nothing has to be installed system-wide, except for a udev rule (README, "Daheng
    cameras are not found").
- **Polarization cameras with four channels:** `img.data` has the shape `(1024, 1224, 4)`, one
  channel per angle, without a copy in Python. `Camera.polarization_angles_deg` names the angles,
  `(0, 45, 90, 135)`; it is `None` for all other cameras. `polarization="mosaic"` delivers the raw
  image of the sensor `(2048, 2448, 1)` instead. 0 degrees is along the image rows, counted
  counter-clockwise as seen from behind the camera.
  - New pixel formats `"PolarMono8"`, `"PolarMono10"`, `"PolarMono12"`. `create_camera(
    vendor="Simulated", pixel_format="PolarMono8")` simulates such a camera.
  - `ImgData.to_rgba()` and the live window show the mean of the four channels, `channels=` selects
    one or three. The OME-TIFF export writes four channels and the pixel size of the 2x2 blocks.
- **ToupTek cameras:** `create_camera(vendor="ToupTek")`, written for the cooled mono camera
  MTR3CMOS09000KMA. **Not tried on a camera yet**, only with the real SDK and no camera connected.
  - Images as the sensor delivers them, `pixel_format="Mono14"` (default, 0 to 16383 in `uint16`) or
    `"Mono8"`; exposure, gain, ROI, binning 1 and 2, temperature and cooling.
  - The frame rate of this model can be read, but not set. `list_cameras()` names no serial number,
    because the SDK only tells it for an open camera: open by `index`.
  - The vendor's Toupcam SDK is not part of this repository: put the package into `External/touptek/`
    and run `uv run fetch_touptek`, or set `TOUPTEK_ROOT` or `HIK_TOUPTEK=AUTO|ON|OFF`. The package
    then carries the library in `uc2_cam_py/_touptek/`, as with HikRobot and Daheng (68 MB more on
    x86_64, 50 MB on aarch64). Without the SDK everything else works; importing logs that at INFO.
- **`Camera.keep_cooling_on_close`:** whether the cooling stays on when the camera is closed. Default
  `False`, see "Changed". Also for the simulated camera.
- Pixel format `"Mono14"`, also in `ImgData.to_rgba()`.
- `pixel_pitch_um` comes from the camera's SDK if it knows it (ToupTek), else from the model table.
- `CameraInfo.user_name` and `CameraInfo.ip` (HikRobot, Daheng; `""` for other vendors).
- `uc2_cam_worker_mvs --sdk-path` prints the directory of the MVS SDK that gets loaded, also
  without a camera.

### Changed

- **One camera program per SDK:** `uc2_cam_worker_mvs` serves HikRobot cameras and searches for
  them, `uc2_cam_worker` (Simulated, V4L2) links no SDK any more. Before, the process of a
  simulated camera loaded the MVS SDK, too.
- **`close()` switches a running cooling off.** Before, it was left as it was. Until now this only
  concerns the simulated camera. `cam.keep_cooling_on_close = True` keeps it on.
- **`close()` no longer waits for an SDK that hangs while it releases the camera**, e.g. after it was
  unplugged: the camera process then ends itself after 5 s, with a WARNING. The recording is complete
  before that.
- `vendors()` and `list_cameras()` name Daheng first, then HikRobot, Simulated, ToupTek and V4L2. Programs
  that take the first entry of `list_cameras()` may get another camera; filter by `info.vendor`.
- `uv run main` (`python -m uc2_cam_py`) ends by itself, with exit code 1, when the camera is lost,
  e.g. unplugged. Before, it waited for a key.
- The warning about images that a camera dropped names two more causes: a busy system, and a camera
  that is faster than its connection.
- `import uc2_cam_py` neither loads nor initialises an SDK and leaves `os.environ` alone. It used
  to set `ALLUSERSPROFILE` and `MVCAM_*`; now only the HikRobot processes get them.
- `list_cameras()` searches HikRobot cameras in a process that ends again afterwards: 130 ms
  instead of 100 ms. A search that hangs ends after 30 s with a WARNING.
- C++: the MVS SDK is in a library of its own, `hikcam_mvs` (`MvsCamera`, `MvsError`, `HikCamera`);
  `hikcam_core` is free of it. The protocol between application and camera process is version 7.

### Removed

- The functions in the table; in `_hik` also `HikCamera` and `sdk_path()`.
- C++: `CaptureApp.h` with `runCapture()` and `hik::listDevices()`; `MvsCamera::displayFrame()` and
  `saveFrame()`, which only `HikStandAlone` used.

### Fixed

- In a debug build on aarch64 (Raspberry Pi 5) the simulated camera managed only about 11 instead
  of 100 images/s, and a C++ test failed there. The random numbers of the standard library compute
  with `long double`, which is a 128-bit type done in software on aarch64. The noise now comes from
  a generator of its own: it differs from before, but stays the same for each image number.
- A package whose MVS libraries are missing or damaged can be imported again. Before, the import
  failed with an `ImportError`, so webcams and the simulated camera did not work either.
- A camera process that speaks another protocol (a stale program from another build) is refused at
  once, with the advice to reinstall. Before, `create_camera` waited 30 s and then said "did not
  start".
- Closing a HikRobot camera no longer prints `DEBUG: HIK::Finalizing SDK.` to stderr.
- `uv run main` (`python -m uc2_cam_py`) ends after Ctrl+C or when its window is closed. Before, it
  closed the camera, but then hung until Enter was pressed.
- **An unplugged HikRobot camera ends the acquisition**, as Daheng cameras and webcams do: an ERROR
  names the camera, `wait_for_image()` and the image callback return at once, `is_recording` turns
  `False`, and `uv run main` ends with exit code 1. Before, nothing noticed it: the live window
  showed the last image until Ctrl+C. Plugged in again, the camera opens with a new
  `create_camera()`.
- `Camera.is_recording` turns `False` as soon as a camera is unplugged (V4L2, Daheng, HikRobot). Before, it stayed
  `True` until the next setting was read or written, and until then `start()` did nothing. A loop
  `while cam.is_recording: cam.wait_for_image(...)` never ended and kept a CPU core busy.
- `uv run main` (`python -m uc2_cam_py`) opens webcams that show up as several devices with the same
  serial number, e.g. colour and infrared. It now opens a webcam by its device path; before, it
  stopped with "serial number ... is not unique".

## [3.0.0] - 2026-12-14

### Changed

- **`Camera.start()` waits by default when the ring buffer is full: `full_policy="wait"` instead
  of `"overwrite"`.** This changes how existing programs behave:
  - A disk that cannot keep up no longer loses images from the file. The camera is held back for
    at most `wait_timeout_ms` (1 s) per image and drops images itself.
  - **An `ImgData` the program keeps holds the camera back** once per round of the buffer, with a
    WARNING: measured 100 -> 16 images/s with one held image and 16 slots. Keep images with
    `img.data.copy()`.
  - `start(full_policy="overwrite")` gives the old behaviour.
  - Also the default of `_hik` `set_buffer_config()` and of `CameraBase::BufferConfig::policy` in
    C++. A `RingBuffer` of its own still overwrites by default.
  - The INFO line "Acquisition started" now names the policy in both cases.
- `Examples/CharacterizePerformance.py` records with `full_policy="overwrite"`, so that a disk that
  cannot keep up still shows as dropped images.

### Added

- **A HikRobot camera that drops images is logged**, as for V4L2: the first loss at once, then at
  most every 5 s, the total at `stop()` (WARNING). The losses are gaps in the frame number of the
  SDK (`nFrameNum`); not yet confirmed on a camera. C++: `HikCamera::framesLostAtDevice()`, and the
  class `FrameGapLog`, which `V4l2Camera` uses, too.
- `_hik.FrameMark` and `ImageHandle.mark()`: a reference to an image for `wait_for_image()` that
  holds no slot. C++: `CameraBase::FrameMark`, taken by `waitForImage()`.

### Fixed

- **Under `full_policy="wait"` the image callback held the camera back for good.** Its thread kept
  the image that was the newest when the callback was set, and the last one delivered. At 100
  images/s a callback set after `start()` left 16 images/s, a removed one 12, one with
  `max_rate_hz=2` 30. It now keeps a mark only and lets go of each image when the callback returns.
  The debug window lets go of its image once it is drawn.

## [2.6.0] - 2026-12-04

### Added

- **Sensor temperature and cooling.** New on `Camera`:
  - `temperature_c`: the measured sensor temperature in °C (read-only), also on a camera
    without cooling;
  - `temperature_setpoint_c`: the setpoint of the cooling (e.g. a TEC) in °C. A value switches
    the cooling on and is clamped to `range_temperature_setpoint_c`; `None` switches it off and
    is what reading returns while it is off. `nan`/`inf` raise `ValueError`; negative values are
    valid;
  - `range_temperature_setpoint_c`: unlike the other ranges, its minimum may be negative;
  - `can_set_temperature`;
  - `is_temperature_reached`: `None` if there is no setpoint to reach.
  - The settings JSON of every session (`ImgMetaData.comment`) carries `temperature_c` and
    `temperature_setpoint_c` at the start. The init log names the temperature.
- **Per vendor:**
  - Simulated: a simulated TEC (25 °C without cooling, setpoint −20 … 30 °C, time constant
    0.3 s, reached within 0.5 °C).
  - HikRobot: the measured value from `DeviceTemperature` (selector `Sensor`, if there is one).
    Cooling is not supported yet, because the SDK documents no node names for it, so
    `can_set_temperature` stays `False`. Not yet tried on a camera.
  - V4L2: no temperature.

### Changed

- The protocol between the application and a camera process is version 5 (temperature).
  `CameraBase` has seven optional temperature hooks; they default to "not available".

## [2.5.0] - 2026-12-02

### Added

- **USB webcams: the vendor `"V4L2"` (`V4L2Camera`).** Any camera the Linux kernel drives with
  `uvcvideo` (or another single-planar V4L2 capture device), through the kernel's own interface
  `linux/videodev2.h` - no extra library, the same on x86-64 and on a Raspberry Pi.
  - **Images are stored raw**, as the camera delivers them: YUYV as `uint8 (H, W, 2)`
    (`pixel_format` `"YUV422_8"`), UYVY, GREY/Y10/Y12/Y16, RGB3/BGR3 and Bayer as the matching
    PFNC formats. Compressed formats (MJPG, H264) are not offered.
  - Selection by `device` (vendor option; best the stable `/dev/v4l/by-id/...`, else
    `/dev/v4l/by-path/...`), `serial` or `index`; `connection_type` `"USB3"`/`"USB2"` filters. A
    serial number several cameras share raises `ValueError`. Vendor options `pixel_format`,
    `width`, `height` and `frame_rate`, chosen when opening.
  - Exposure in ms and automatic; frame rate among the rates the camera offers (a running UVC
    stream is restarted for a new rate, in the same session). No gain in dB, binning, ROI or
    trigger.
  - Frames the driver marks as broken (often the first after the start) are not stored; frames
    the driver drops because the host fell behind (e.g. `full_policy="wait"`) are logged. An
    unplugged camera ends the acquisition with an ERROR; waits return at once (not yet tried by
    unplugging a camera).
  - `list_cameras()` lists the USB webcams; `CameraInfo` has the new field `device` (their path,
    `None` for the other vendors). `CONNECTION_TYPES` has `"USB2"`.
  - In both process models; the IPC protocol stays version 4 (the options travel as text).
  - C++: `V4l2Device.h` (enumeration, formats, controls, mmap streaming), `V4l2Camera.h`; CMake
    switch `HIK_V4L2` (`AUTO`/`ON`/`OFF`), `_hik.HAVE_V4L2`, `_hik.list_v4l2_devices()`.
  - Interface spec §8, README, ARM checklist §12.
- **`ImgData.to_rgba` converts YUV 4:2:2 to colour** (`YUV422_8`, `YUV422_8_UYVY`; BT.601,
  limited range); `channels=0` shows the luma. The debug window shows the luma of a two-channel
  image instead of its mean with the chroma.
- `CameraBase`: `reportDeviceLost()` (a device's thread ends the session at once) and
  `countRejected()`.

### Changed

- **YUV422 can be stored raw** (2 x uint8). A HikRobot camera with a YUV format is still switched
  to RGB8/BGR8 as before; only one that offers neither is now stored raw instead of failing.
- **The OME-TIFF export writes images that are not 1 or 3 channels as grey pages with extra
  samples**, no longer as "RGB" with the wrong number of samples (which viewers rejected).
- `Examples/CharacterizePerformance.py` also times `to_rgba` on a synthetic YUYV image.

### Fixed

- `Examples/v4l2_raw_frames.py` took `/dev/video5` as its default device, which after plugging
  the camera in again was its metadata node. Without `--device` it now takes the first USB
  camera under `/dev/v4l/by-id`.

## [2.4.0] - 2026-12-02

### Added

- `ImgData.to_rgba(scale_width=None, *, value_range=None, channels=None, pixel_format=None)`:
  a new `uint8 (H', W', 4)` RGBA image for display, optionally scaled to a width. Scaling is area
  averaging (any factor, enlarging too). The value range follows the pixel format of the session
  (e.g. 0..4095 for Mono12) or is given, or `"auto"`. Bayer formats are demosaiced bilinearly,
  BGR8 is swapped. Any channel count works, and `channels` picks what is shown. The conversion
  runs in C++ without the GIL (`core/src/ImageConvert*.cpp`): SSE4.1 kernels on x86-64, NEON
  kernels on aarch64, and a scalar fallback with bit-identical results. 1920 x 1200 Mono16 takes
  0.8 ms (x86-64). Interface spec §7.11.
- `ImageHandle.comment`, `_hik.to_rgba()` and `_hik.convert_kernels()` in the low-level module.
- `Examples/v4l2_raw_frames.py`: saves raw frames of a V4L2 camera (USB webcam, also on a
  Raspberry Pi) exactly as it delivers them, with `frames.json` for format, sequence numbers and
  timestamps; `--list` shows formats, sizes, frame rates and controls. It talks to V4L2 directly
  and is not part of the camera interface (no V4L2 vendor yet).
- **Torn records are marked in the recording.** If the camera reuses a ring slot while the disk
  writer is still writing it (overwrite policy, a writer that falls behind), the record stays in
  the `.uc2rb` file as before, but its frame header now gets the new bit `kFlagTorn` (`1 << 4`) in
  `flags`. The OME-TIFF export keeps such images and marks them (`"torn": "true"` in the frame
  annotation), with one WARNING with their number. The `writeStats` block of the sidecar has the
  new field `framesTorn`, a part of `framesDropped`. The file format stays version 1.
  `RingBuff_REF.md` §8, interface spec §9.
- **`Camera.start(full_policy="overwrite", wait_timeout_ms=1000)`: the full policy of the ring
  buffer can be chosen from Python.**
  - `"overwrite"` (as before) never waits; a writer that falls behind drops images from the file.
  - `"wait"` waits until the disk writer has saved the image and no `ImgData` holds the slot, for
    at most `wait_timeout_ms` (1 … 10000) per image, then overwrites with a WARNING. While it
    waits, the device drops images instead, so the file loses none.
  - Under `"wait"`, every `ImgData` that is kept holds the camera back once it comes round to
    that slot again.
  - The setting applies to every file of the acquisition, also after a restart for
    `roi`/`binning`.
  - In C++, `CameraBase::BufferConfig` has the new fields `policy` and `waitTimeoutMs`. The
    INFO line "Acquisition started" names the wait policy.
  - Interface spec §7.4, §7.5.
- `_hik` `set_buffer_config(..., full_policy="overwrite", wait_timeout_ms=1000)` in the
  low-level module. The IPC protocol of the camera process is now version 4: `SetBufferConfig`
  carries the policy and the timeout.

### Fixed

- **Ring buffer in `FullPolicy::Wait` with `Config::sharedMemory`: a reader in another process
  that released its pin did not wake the producer.** The release only notified the condition
  variable of its own process. The producer slept until `waitTimeoutMs` was over and then
  overwrote the slot with a "still holds unacknowledged frame" warning. It now checks the gate
  again every 2 ms while it waits. Heap rings are unchanged. Until now no camera of `uc2_cam_py`
  used `Wait`.

### Changed

- **Lost frames are summarised in the log.** Until now the disk writer logged one WARNING for
  every torn record and nothing for frames that were gone before it got to them. Now it logs
  the first lost frame of a file at once, then at most one summary every 5 s (number, of them
  torn, first and last frame), and the rest when the file is closed. The closing INFO line also
  names the torn ones.

- `Examples/MeasureSaveTime.py` is now `Examples/CharacterizePerformance.py`. Besides the saving
  (write and readout time per image, as before) it times `ImgData.to_rgba()`, SIMD against the
  scalar kernels: on the camera's last image at several widths, and on synthetic 1920 x 1200
  Mono16, RGB8 and BayerRG8 images, the same on every machine. New options: `--rgba-reps` and
  `--no-rgba`. The ARM checklist runs it in its new §11. Its file line also shows how many of
  the images in the file are torn.

## [2.2.2] - 2026-11-25

2.2.2 replaces 2.3.0 (2026-11-18), which allowed Python 3.13 only and is withdrawn. The number
2.3.0 is not used again; the next minor version is 2.4.0.

### Changed

- **Python 3.12 to 3.15**: `requires-python = ">=3.12,<3.16"`; 2.2.1 allowed 3.12 only. Each of
  the four versions is tested (`uv run py_versions`). Free-threaded builds (`3.13t` and later)
  are not supported: CPython turns the GIL back on when it imports the module, with a warning.
  Development uses Python 3.13 (`.python-version`).
- The lock file has numpy 2.5.5 instead of 2.5.1, which has no wheels for Python 3.15. The
  requirements of the package are unchanged.

### Added

- Developer command `uv run py_versions`: runs pytest under every Python version that
  `requires-python` allows, each in an environment of its own under `build/` set up from
  `uv.lock`. Leading `3.N` arguments pick versions, the rest goes to pytest.

## [2.2.1] - 2026-11-14

### Added

- **Write statistics on request.** `Camera.start(write_stats=True)` has the disk writer time
  every image it writes (the one `writev()` of frame header plus pixels) and the final
  `fsync()`. When a recording file is closed, its `.json` sidecar gets a `"writeStats"` block:
  `framesSaved`, `framesDropped`, `frameWriteMeanNs`, `frameWriteStdNs`, `frameWriteMinNs`,
  `frameWriteMaxNs`, `closeNs`. Without the switch nothing is timed and the sidecar is as
  before. C++: `RingBuffer::Config::writeStats`, `CameraBase::BufferConfig::writeStats`,
  `FileStreamSink::writeStats()`.
- `Examples/MeasureSaveTime.py`: records from the first connected HikRobot camera and prints
  mean, std, min and max of the write time and the readout time per image, the frame interval,
  the final `fsync()` and the throughput. Settings (debug window, buffer size, target file,
  number of images) at the top of the script or on the command line.

### Changed

- The sidecar is written via a temporary file and `rename()`, so an interrupted write never
  leaves half a sidecar.
- IPC protocol 3: `SetBufferConfig` carries the write-statistics flag. Camera process and
  package always come from the same build (checked at start), so nothing changes for users.

### Fixed

- `Docs/RingBuff_REF.md`: the visible line numbers of the source links had not been updated
  with their targets in 2.2.0.

## [2.2.0] - 2026-11-13

### Added

- **New images without polling.** Besides `get_last_image()`, which stays as it is, a program
  can now wait or be called:
  - `Camera.wait_for_image(timeout_s, newer_than=None)` waits without the GIL for an image
    newer than `newer_than` (`None`: the next one) and returns the newest. It returns `None`
    after the timeout, or at once when no new image can come: the camera is stopped (also
    during the wait), closed, or its camera process is lost. A restart for `roi`/`binning`
    during the wait is followed into the new session.
  - `Camera.set_image_callback(callback, max_rate_hz=None)` calls `callback(img)` for every new
    image, on a thread of its own (never on a camera thread). The newest image wins, so a slow
    callback never builds up a backlog; `max_rate_hz` limits the calls. While the camera is
    stopped the thread sleeps. One callback per camera.
  - `Examples/newest_image.py` shows all three ways with the simulated camera.
  - Semantics in the interface spec, new §7.10.
- C++: `RingBuffer::waitForFrame()` takes a `WaitScope`; with `WaitScope::Session` it gives up
  at once while recording is off. `RingBuffer::abortWaits()` ends every wait on a ring whose
  producer process died.

### Fixed

- **Waiting for a frame slept through a stop or a restart.** `stop()`, `start()` and every
  ROI/binning change end a session; a reader waiting in the old one was not woken and slept
  until its timeout. `stopRecording()` now wakes the waiters, in every process. Before the
  first `start()` the wait also slept for the full timeout; it now returns at once.
- **A frame of an older session was taken for a newer one, or the other way round.** The
  sequence starts at 0 in every session, so a reader that waited for "a frame after
  sequence n" of the old session got none until the new session passed n. Newer is now decided
  by the session (the ring) first, then by the sequence. The debug window used to work around
  this with a short timeout.

### Changed

- C++: `CameraBase::waitForFrame()` and `RemoteCamera::waitForFrame()` are replaced by
  `waitForImage(out, timeoutMs, after)`, which pins the newest image and follows restarts. The
  private Python binding `wait_for_frame` became `wait_for_image`.

## [2.1.2] - 2026-11-13

### Fixed

- **Ring buffer in `FullPolicy::Wait`: the producer could stall for up to `waitTimeoutMs`
  when a consumer registered, or streaming to disk started, while it was writing.** The
  consumer entry counted as active before its start cursor was set, so the producer could
  see a stale cursor and go to sleep with nobody left to wake it. It then overwrote the
  frame after the timeout with a "still holds unacknowledged frame" warning. The disk writer
  now also acknowledges up to where it starts reading, so a ring that fills up while
  streaming starts cannot hold the producer back either. The cameras of `uc2_cam_py` use
  `FullPolicy::Overwrite` and were not affected; only C++ users of the ring buffer with
  `FullPolicy::Wait` were.

## [2.1.1] - 2026-10-30

### Fixed

- **Ring buffer on CPUs that reorder memory accesses (aarch64, e.g. Raspberry Pi 5).** The
  seqlock that tells a reader whether a frame was overwritten while it read it lacked two
  fences. Without them an ARM CPU may let the reader's pixel reads slip past the final check,
  or make a new frame's pixels visible before the slot is marked as being written. A
  half-overwritten frame could then pass `ImgData.is_valid()` (and the disk writer's check).
  x86 orders these accesses anyway, so nothing changes there: the fences emit no instruction.

### Added

- `Docs/ARM_Checkliste.md`: step-by-step checklist for the first build and test run on a
  Raspberry Pi 5 / aarch64, with a results table. The package has not run on ARM hardware yet.

## [2.1.0] - 2026-10-29

### Added

- **OME-TIFF export of recordings: `uc2_cam_py.exporter`.**
  - `list_raw_files(folder=None)` lists the `.uc2rb` recordings of a folder (default: the
    recording folder) as absolute paths.
  - `export_as_ome_tiff(path, *, output_path=None)` writes `<name>.ome.tif` and returns it as
    an open `tifffile.TiffFile`. The session header is in the OME-XML (MapAnnotation) and in
    TIFF tag 65401 of the first page; each frame header is in its OME `Plane` (with `DeltaT`
    and a MapAnnotation) and in TIFF tag 65400 of its own page. The OME-XML follows the OME
    2016-06 schema; the images are streamed, so recordings may exceed the memory.
  - New dependency: `tifffile`.
  - Example: `Examples/export_recordings.py` (`--demo` runs without a camera).

## [2.0.0] - 2026-10-28

### Changed

- **Breaking: `ImgData.data` is always three-dimensional, `(H, W, C)`.** A single channel (mono,
  raw Bayer) now comes as `(H, W, 1)` instead of `(H, W)`; RGB/BGR stays `(H, W, 3)`. Code no
  longer has to tell mono and colour cameras apart. The view is still zero-copy and read-only.
  To port code written for 1.x, take the channel: `img.data[..., 0]` is the former `(H, W)`
  view, again without a copy - e.g. for `img.data[y, x]` as a number or for
  `matplotlib.pyplot.imshow`, which rejects `(H, W, 1)`.

## [1.0.1] - 2026-10-27

### Fixed

- **The package failed to build without the MVS SDK.** If `External/hik/MVS` is missing, it now
  builds (CMake warns) with the simulated camera only. Importing it logs an ERROR saying so;
  `vendors()` leaves HikRobot out, and `create_camera(vendor="HikRobot")` raises
  `RuntimeError`. The CMake switch `HIK_MVS` (`AUTO` | `ON` | `OFF`) decides; `_hik.HAVE_MVS`
  tells which build is loaded.
- **The same for an SDK given by `MVS_ROOT`** (e.g. by a depending package through
  `config-settings-package`) that is missing or does not fit: a configure-time check compiles
  the SDK code and links against the library. The import ERROR names the reason
  (`_hik.MVS_MISSING_REASON`). Only `HIK_MVS=ON` makes the SDK mandatory.

## [1.0.0] - 2026-10-27

First versioned release. The earlier 0.x states have no changelog; the git history covers them.

### Added

- **Camera interface** (`Docs/UC2_cam_py_interface.md`): `create_camera`, `Camera`,
  `list_cameras`, `vendors`, the data classes `ImgData` and `ImgMetaData`.
- **Vendors:**
  - "HikRobot" through the MVS SDK, which ships with the package (`uc2_cam_py/_mvs`), so no
    installation under `/opt/MVS` is needed.
  - "Simulated" without hardware: a Gaussian spot walking over the sensor, on a constant offset
    and with shot noise.
- **Ring buffer** in shared memory, with zero-copy, read-only numpy views of the images.
- **Recording** to `.uc2rb` files with a `.json` sidecar; `store_image_data` switches it on and off
  at run time.
- **Camera process:** every camera runs in a process of its own (`uc2_cam_worker`,
  `separate_process=True` by default).
- **Live view** with `create_camera(..., debug_window=True)`, and the interactive
  `python -m uc2_cam_py`.
- **Logging:** the C++ log goes to Python `logging`, each camera to its own logger.
- **Versioning:** the file `VERSION` is the only source of the version number. The version is
  available as `uc2_cam_py.__version__`, `hik::version()` and `uc2_cam_worker --version`.
  Every recording stores it (`ImgMetaData.software_version`), and a camera process of another
  version is refused.
