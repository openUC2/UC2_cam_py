# UC2_cam_py — Camera Interface

Specification of the Python camera interface of `uc2_cam_py` (version 4.0.0). It is the
consolidated form of the original interface draft: names are consistently `snake_case`,
contradictions and gaps of the draft are resolved (see [§10](#10-changes-against-the-draft)),
and everything marked *addition* goes beyond the draft.

```python
import uc2_cam_py
from uc2_cam_py import ImgData, ImgMetaData

with uc2_cam_py.create_camera(vendor="HikRobot", connection_type="USB3",
                              start_on_init=True) as cam:
    cam.exposure_time_ms = 5.0
    img: ImgData | None = cam.get_last_image()
    if img is not None:
        print(img.data.shape, img.data.dtype, img.time_ns, img.is_valid())
    meta: ImgMetaData | None = cam.get_image_info()
```

## Contents

1. [Concepts](#1-concepts)
2. [Initialisation: `create_camera`](#2-initialisation-create_camera)
3. [Properties (read-only)](#3-properties-read-only)
4. [Settings (read/write)](#4-settings-readwrite)
5. [Methods](#5-methods)
6. [Data classes](#6-data-classes)
7. [Behaviour in detail](#7-behaviour-in-detail)
8. [Vendors](#8-vendors)
9. [Helpers](#9-helpers)
   - [9.1 Export of recordings: `uc2_cam_py.exporter`](#91-export-of-recordings-uc2_cam_pyexporter)
10. [Changes against the draft](#10-changes-against-the-draft)
11. [Known limitations](#11-known-limitations)

---

## 1. Concepts

- **Vendor-neutral.** `create_camera(vendor=...)` returns a `Camera`. Vendor-specific details
  (firmware units, node names, model data) live in the vendor classes, e.g. `HikRobotCamera`,
  `DahengCamera` and `ToupTekCamera`.
- **Ring buffer.** Images are acquired into a ring buffer of `buffer_size` slots
  (C++ `UC2_RingBuff`). The camera thread copies each image once into a slot; nothing is
  copied on the way out.
- **Zero-copy access.** `ImgData.data` is a read-only numpy view onto the slot.
- **Recording.** With `store_image_data=True` every image is also streamed to a `.uc2rb`
  file (plus a `.json` sidecar) in `image_file_path`, by a writer thread that never blocks the
  camera. `store_image_data` can be switched at any time, also while recording (§4).
- **One process per camera.** By default (`separate_process=True`) each camera runs in a
  process of its own: device, acquisition thread, disk writer and all SDK threads. A camera SDK
  is only ever loaded there, never into the application. The kernel spreads these processes over the CPU cores, and a crashing camera SDK
  ends only its own process. Settings travel over a socket; images do not - the ring buffer
  lives in shared memory and is read zero-copy as before (§7.9).
- **Units at the interface:** exposure in **ms**, frame rate in **1/s**, gain in **dB**,
  temperature in **°C**, pixel pitch/size in **µm**, ROI and pixel count in **unbinned sensor pixels**, timestamps in
  **ns** (monotonic clock). Vendors convert from their firmware units.

## 2. Initialisation: `create_camera`

```python
create_camera(vendor=None, connection_type=None, serial=None, index=None, buffer_size=None,
              start_on_init=False, image_file_path=None, store_image_data=True, logger=None,
              debug_window=False, separate_process=None, **vendor_options) -> Camera
```

| Parameter | Type | Default | Description |
|---|---|---|---|
| `vendor` | `str \| None` | `None` → `defaults.VENDOR` (`"HikRobot"`) | `"HikRobot"`, `"Daheng"`, `"ToupTek"` (*additions*, 4.0.0, §8), `"Simulated"` or `"V4L2"` (USB webcam, *addition*, §8), case-insensitive. |
| `connection_type` | `str \| None` | `None` (any) | `"USB3"` or `"GigE"` (GigE Vision), case-insensitive; `"USB2"` for V4L2 webcams and ToupTek cameras on USB 2. Restricts the device search. |
| `serial` | `str \| None` | `None` | Serial number of the camera to open. |
| `index` | `int ≥ 0 \| None` | `None` | Index among the cameras of `connection_type` (order of `list_cameras()`). |
| `buffer_size` | `int ≥ 2 \| None` | `None` → `defaults.BUFFER_SIZE` (16) | Number of images (slots) in the ring buffer. |
| `start_on_init` | `bool` | `False` | Start acquisition immediately after initialisation. |
| `image_file_path` | `str \| PathLike \| None` | `None` → `defaults.IMAGE_FILE_PATH` (`~/UC2_recordings`) | Directory for the recorded data; created if missing. |
| `store_image_data` | `bool` | `True` | Write every image to disk (in `image_file_path`). Can be switched later with the setting of the same name ([§4](#4-settings-readwrite)). |
| `logger` | logger-like `\| None` | `None` → `logging.getLogger("uc2_cam_py")` | Object with `error`, `warning` (or `warn`), `info`, `debug` methods. |
| `debug_window` | `bool` | `False` | *Addition.* Show the newest image in a window until `close()` (X11, 8-bit grey view, contrast stretched). The **only** way to open a window. Without X11: ERROR, no exception, the camera works without the window. |
| `separate_process` | `bool \| None` | `None` → `defaults.SEPARATE_PROCESS` (`True`) | *Addition.* Run the camera in a process of its own (Linux), see [§7.9](#79-camera-process). `False` keeps it in this process, e.g. for a debugger; HikRobot, Daheng and ToupTek cameras refuse that (`ValueError`). |
| `**vendor_options` | | | *Addition.* Vendor-specific extras, see [§8](#8-vendors). |

**Camera selection:**
- `serial` given: that camera.
- `index` given: that camera.
- Neither given: the first available camera.
- Both given: `ValueError`.

**Initialisation does not change camera settings.** Exposure, gain, frame rate, binning and ROI
keep their current values (a ToupTek camera starts with the default values of its SDK, §8). The
camera is put into free-run mode (no trigger).

**Logged at INFO on success:**
- vendor, model, serial, connection type and index,
- sensor size, pixel pitch, image size, pixel format and binning,
- buffer size in slots and MiB, recording path,
- which settings the firmware allows.

**Resource checks** (at init and at every `start()`):

| Condition | Result |
|---|---|
| Buffer (`buffer_size` × image bytes) > `defaults.BUFFER_WARN_BYTES` (2 GiB) | WARNING |
| Buffer > available RAM | ERROR + `MemoryError` |
| `store_image_data` and `image_file_path` cannot be created | ERROR + `OSError` |
| `store_image_data` and free disk space < one full buffer | ERROR + `OSError(ENOSPC)` |
| `store_image_data` (otherwise) | INFO with the estimated recording time until the disk is full |
| `debug_window` and no X11 (build without X11, no `DISPLAY`) | ERROR, **no exception**; the camera works without the window |

**Errors:**

| Exception | Raised for |
|---|---|
| `TypeError` | an argument of the wrong type (vendor options included), or a logger without the required methods |
| `ValueError` | an unknown vendor or connection type, `serial` and `index` together, `buffer_size < 2`, `index < 0` |
| `IndexError` | an `index` beyond the connected cameras |
| `RuntimeError` | no matching camera, a camera that cannot be opened (e.g. in use), an unknown pixel count, or a camera process that cannot be started |
| `MemoryError` / `OSError` | failed resource checks (see above) |

## 3. Properties (read-only)

| Property | Type | Description |
|---|---|---|
| `can_set_gain` | `bool` | Gain can be set in the firmware. |
| `can_set_frame_rate` | `bool` | Frame rate can be set in the firmware. |
| `can_set_binning` | `bool` | Binning can be set in the firmware. |
| `can_set_trigger` | `bool` | The camera has a configurable trigger (not used yet, see `trigger`). |
| `can_set_exposure` | `bool` | Exposure time can be set in the firmware. |
| `can_set_roi` | `bool` | *Addition.* A region of interest can be set. |
| `can_set_temperature` | `bool` | *Addition*, 2.6.0. A temperature setpoint can be set: the camera has cooling (e.g. a TEC). |
| `range_exposure_time_ms` | `(float ≥ 0, float > 0) \| None` | (min, max) exposure time in ms. `None` if not settable or no range is given. |
| `range_frame_rate_per_sec` | `(float ≥ 0, float > 0) \| None` | (min, max) frame rate in 1/s. `None` if not settable. |
| `range_gain_db` | `(float ≥ 0, float > 0) \| None` | (min, max) gain in dB. `None` if not settable. |
| `range_binning` | `list[int]` | Allowed symmetric binning factors, a subset of `[1, 2, 4]`. `[1]` if binning is not possible. |
| `range_temperature_setpoint_c` | `(float, float) \| None` | *Addition*, 2.6.0. (min, max) temperature setpoint in °C; unlike the other ranges, **min may be negative**. `None` if not settable. |
| `pixel_count` | `(int > 0, int > 0)` | Full **unbinned** sensor resolution (x, y). Read from the firmware, otherwise taken from the vendor's model table; if neither knows it, initialisation fails with `RuntimeError`. |
| `pixel_pitch_um` | `(float > 0, float > 0) \| None` | Centre-to-centre pixel distance (x, y) in µm. From the camera's SDK (ToupTek), else from the vendor's model table; `None` if neither provides it. |
| `pixel_size_um` | `(float > 0, float > 0) \| None` | Photosensitive width per pixel (x, y) in µm. Falls back to `pixel_pitch_um` if unknown. |
| `connection_type` | `str` | `"USB3"` or `"GigE"` of the opened camera; `"USB2"` for a V4L2 webcam or ToupTek camera on USB 2. |
| `vendor` | `str` | `"HikRobot"`, `"Daheng"`, `"ToupTek"`, `"Simulated"` or `"V4L2"`. |
| `serial` | `str` | Serial number of the opened camera. |
| `index` | `int ≥ 0` | Index of the opened camera among the cameras of its connection type. |
| `buffer_size` | `int` | Number of slots in the image buffer. |
| `is_recording` | `bool` | `True` while images are acquired into the buffer (and to disk if enabled), i.e. between `start()` and `stop()`. Turns `False` by itself when the camera is lost (§7.9) or unplugged (§8). |
| `model` | `str` | *Addition.* Camera model. |
| `pixel_format` | `str` | *Addition.* E.g. `"Mono8"`, `"Mono12"`, `"Mono14"`, `"BayerRG8"`, `"RGB8"`, `"PolarMono8"`. |
| `polarization_angles_deg` | `(int, ...) \| None` | *Addition*, 4.0.0. Polarizer angle in degrees of each channel of `ImgData.data`: `(0, 45, 90, 135)` for a polarization camera that delivers its four directions as channels (Daheng, §8), `None` for any other image. |
| `image_size` | `(int, int)` | *Addition.* Current image (width, height) after ROI and binning; with polarization channels half the ROI in each direction. |
| `recording_file` | `str \| None` | *Addition.* Path of the current or last `.uc2rb` file. |
| `process_id` | `int \| None` | *Addition.* Process id of the camera process; `None` with `separate_process=False`. |
| `temperature_c` | `float \| None` | *Addition*, 2.6.0. Measured sensor temperature in °C, also on a camera without cooling. `None` if the camera does not report it. |
| `is_temperature_reached` | `bool \| None` | *Addition*, 2.6.0. The sensor has reached `temperature_setpoint_c`. `None` if there is no setpoint to reach: no cooling, cooling off, or the camera cannot tell. |

Capabilities and ranges are evaluated **live**. Exposure, gain and frame rate count as settable
even while the firmware's auto mode is active, because writing a value switches auto off.

## 4. Settings (read/write)

| Setting | Type | Default | Description | If not settable |
|---|---|---|---|---|
| `exposure_time_ms` | `float > 0 \| None` | camera's value | Integration time in ms. Writing `None` switches to automatic exposure. | WARNING |
| `frame_rate_per_sec` | `float > 0 \| None` | camera's value | Frame rate in 1/s. Writing `None` removes the limit, so the camera runs at its maximum rate. | WARNING |
| `gain_db` | `float ≥ 0 \| None` | camera's value | Analog gain in dB. Writing `None` switches to automatic gain. | WARNING |
| `binning` | `1 \| 2 \| 4` | camera's value (usually 1) | Symmetric hardware binning. `None` means 1. | WARNING |
| `trigger` | `None` | `None` | Placeholder; the camera always runs in free-run mode. Writing anything else changes nothing. | ERROR |
| `roi` | `(x, y, width, height) \| None` | `None` | Region of interest in **unbinned sensor pixels**, x, y ≥ 0, width, height > 0. `None` is the complete sensor. | WARNING |
| `temperature_setpoint_c` | finite `float \| None` | camera's value | *Addition*, 2.6.0. Setpoint of the cooling in °C; writing a value switches the cooling on, writing `None` switches it off. The sensor takes a while to get there: watch `temperature_c` and `is_temperature_reached`. | WARNING |
| `keep_cooling_on_close` | `bool` (read: `None` without cooling) | `False` | *Addition*, 4.0.0. What happens to the cooling when the camera is closed, see below. | WARNING |
| `store_image_data` | `bool` | from `create_camera` | *Addition.* Write every image to disk (in `image_file_path`), see below. | — (always settable) |

**`store_image_data` while recording** switches without a restart: the acquisition, the buffer,
`get_last_image()` and the image sequence carry on. `True` opens a **new** `.uc2rb` file holding
the images from the next one on; `False` writes the images up to now, closes the file and logs
how many were saved. When not recording, the value applies from the next `start()`. Switching on
checks the disk like the initialisation (ERROR + `OSError` if the directory cannot be created or
holds less than one full buffer; the value then stays `False`). A non-`bool` → `TypeError`.

**`keep_cooling_on_close`.** `False` (the default): `close()` switches the cooling off before it
releases the camera, so no camera keeps cooling unnoticed. `True`: the cooling is left as it is, e.g.
to open the camera again soon without waiting for the temperature; what the camera does after that
is up to its firmware.
- It belongs to the open camera, not to the device: the next `create_camera()` starts with `False`.
- It also applies when the application ends or crashes without `close()` (§7.9), but not once the
  camera is lost (unplugged) or if the camera process itself is killed.
- Reading returns `None` on a camera without cooling (`can_set_temperature` is `False`). A
  non-`bool` → `TypeError`.

**Reading** returns the camera's actual value; `None` only if it cannot be read. For example,
`exposure_time_ms` returns the current value even in auto mode. `frame_rate_per_sec` without a
limit returns the rate the camera actually reaches. `roi` returns `None` when the complete
sensor is read out. `temperature_setpoint_c` returns `None` while the cooling is off; the measured
temperature is the read-only `temperature_c`.

**Clamping** (discrete or bounded values):
- Floats are clamped to their range, logged at INFO. The firmware may round further; the
  applied value is read back and logged at INFO if it differs.
- Binning snaps to the nearest value of `range_binning`; a tie goes to the smaller value.
- The ROI is clamped to the sensor and snapped to the nearest point of the camera's pixel grid.

**Invalid values** raise exceptions:
- the wrong type (e.g. a `str`, or `bool` for a number) → `TypeError`,
- values violating the type constraint (`exposure ≤ 0`, `gain < 0`, `binning < 1`, ROI
  width ≤ 0, a temperature setpoint that is `nan` or infinite) → `ValueError`. A negative
  temperature setpoint is valid.

**A refused write.** If the camera rejects a write although it reports the setting as settable,
`RuntimeError` is raised and the reason is logged.

## 5. Methods

| Method | Parameters | Returns | Description |
|---|---|---|---|
| `get_last_image()` | – | `ImgData \| None` | The most recently recorded image; `None` if no image has been recorded yet. Returns at once (polling). |
| `wait_for_image(timeout_s, newer_than=None)` | `float` ≥ 0; `ImgData \| None` | `ImgData \| None` | *Addition.* Waits (without the GIL) for an image newer than `newer_than` (`None`: the next one) and returns the newest. `None` after `timeout_s`, or at once when no new image can come. Details: [§7.10](#710-waiting-for-new-images-and-callbacks). |
| `set_image_callback(callback, max_rate_hz=None)` | callable `(ImgData) -> Any` or `None`; `float > 0` or `None` | `None` | *Addition.* Calls `callback(img)` for every new image, on a thread of its own; `None` removes it. One callback per camera. Details: [§7.10](#710-waiting-for-new-images-and-callbacks). |
| `get_image(index)` | `int`, `0 ≤ index < buffer_size` | `ImgData` | The image in buffer slot `index`. `TypeError` for a non-int, `IndexError` if out of range, `LookupError` if the slot holds no completely recorded image. |
| `get_image_info()` | – | `ImgMetaData \| None` | Metadata of the current or last recording **session** (the `UC2_SessionHeader`); `None` before the first `start()`. |
| `start(write_stats=False, full_policy="wait", wait_timeout_ms=1000)` | `bool`; `"wait"` \| `"overwrite"`; `int`, 1 … 10000 | `None` | Start acquisition: allocates a new buffer for the current geometry and opens a new session (a new `.uc2rb` file if storing). Does nothing if already recording. Raises `RuntimeError` on failure, plus `MemoryError`/`OSError` from the resource checks. *Addition:* `write_stats=True` times every image written to disk; `full_policy="wait"` (default) waits for the writer and for held images, for at most `wait_timeout_ms` per image; `"overwrite"` never waits (both [§7.5](#75-recording)). `TypeError` for a wrong type, `ValueError` for an unknown policy or a timeout out of range. |
| `stop()` | – | `None` | Stop acquisition. Recorded images stay readable until the next `start()`. |
| `close()` | – | `None` | *Addition.* Stop and release the camera. Images already read stay valid. Afterwards `start()` raises `RuntimeError`. |
| `with ... as cam` | – | – | *Addition.* `__enter__`/`__exit__`; `__exit__` calls `close()`. |

**Slot order.** Slots are filled cyclically, `slot = sequence % buffer_size`, so the slot order is
not the time order. `ImgData.sequence` gives the order.

## 6. Data classes

Both are public `@dataclass`es (`from uc2_cam_py import ImgData, ImgMetaData`).

### `ImgData`

| Field | Type | Description |
|---|---|---|
| `data` | `numpy.ndarray` | Read-only zero-copy view onto the ring slot, always `(H, W, C)`: `(H, W, 1)` for mono/raw Bayer, `(H, W, 2)` for raw YUV 4:2:2 of a V4L2 webcam (`YUV422_8`: Y and alternately U/V), `(H, W, 3)` for RGB/BGR, `(H, W, 4)` for a polarization camera (one channel per angle, `polarization_angles_deg`); `uint8` or `uint16`. `data[..., 0]` is the 2D view of one channel (no copy). Until 1.0.1 a single channel came as `(H, W)`. |
| `time_before_ns` | `int` | Monotonic ns when the image reached the host (camera callback). |
| `time_after_ns` | `int` | Monotonic ns when the copy into the slot was complete. |
| `time_ns` | `int` | Midpoint `(time_before_ns + time_after_ns) // 2`. |
| `sequence` | `int` | *Addition.* Frame index within the session (0, 1, 2, ...). |
| `slot` | `int` | *Addition.* Buffer slot (`sequence % buffer_size`). |

| Method | Description |
|---|---|
| `is_valid() -> bool` | *Addition.* `False` if the camera has overwritten the slot since it was read (see [§7.4](#74-zero-copy-access-and-validity)). Always `True` for user-constructed objects. |
| `to_rgba(scale_width=None, *, value_range=None, channels=None, pixel_format=None) -> numpy.ndarray` | *Addition.* New `uint8 (H', W', 4)` RGBA image for display, optionally scaled to `scale_width` pixels (area averaging). Details: [§7.11](#711-display-images-imgdatato_rgba). |

### `ImgMetaData` (frozen)

All fields of `UC2_SessionHeader`; the same header starts every `.uc2rb` file.

| Field | Type | Description |
|---|---|---|
| `magic` | `str` | `"UC2RB"` |
| `format_version` | `int` | Container format version |
| `header_bytes` | `int` | Size of the session header (8448) |
| `width`, `height` | `int` | Image size after ROI and binning |
| `channels` | `int` | 1 (mono, raw Bayer), 2 (raw YUV 4:2:2), 3 (RGB/BGR) or 4 (polarization) |
| `depth` | `int` | Bytes per sample: 1 = `uint8`, 2 = `uint16` |
| `frame_bytes` | `int` | Bytes per image |
| `slot_count` | `int` | Number of buffer slots |
| `layout_version` | `int` | Shared-memory layout version |
| `start_wall_ns` | `int` | UTC epoch ns at the session start |
| `start_mono_ns` | `int` | Monotonic ns at the same instant |
| `slot_stride` | `int` | Bytes between slot payloads |
| `camera_id` | `str` | `"<model>-<serial>"` |
| `comment` | `str` | JSON with the camera settings at the session start (vendor, model, serial, exposure, gain, frame rate, binning, ROI, pixel pitch, ...) |
| `software_version` | `str` | Version of `uc2_cam_py` that wrote the session, e.g. `"1.0.0"` (`""` in files written before 1.0.0) |

| Member | Description |
|---|---|
| `dtype` (property) | numpy dtype name of the samples. |
| `wall_time_ns(monotonic_ns)` | UTC epoch ns of a monotonic timestamp of this session, e.g. `meta.wall_time_ns(img.time_ns)`. |

## 7. Behaviour in detail

### 7.1 `None` semantics
- **At initialisation:** nothing is written to the camera.
- **Reading a setting:** returns `None` only when the value cannot be read (or for `roi`, when
  the complete sensor is used, and for `temperature_setpoint_c`, while the cooling is off).
- **Writing `None`:** means "let the camera decide":
  - exposure and gain: automatic mode,
  - frame rate: no limit,
  - ROI: complete sensor,
  - binning: 1,
  - trigger: free-run,
  - temperature setpoint: cooling off.

### 7.2 ROI and binning
- **Coordinates.** The ROI is always given in unbinned sensor pixels, relative to `pixel_count`.
  The vendor converts to its firmware coordinates; HikRobot, Daheng and ToupTek count binned pixels.
- **Restart while recording.** ROI and binning change the image size, and the ring buffer cannot
  change its geometry. A change **while recording** therefore stops the acquisition, applies the
  change and starts again. The new geometry gets a new buffer and a new session (a new `.uc2rb`
  file). This is logged at INFO.
- **While stopped,** the change applies from the next `start()`.

### 7.3 Timestamps
- **Clock.** All times are monotonic ns (`time.monotonic_ns()`, `steady_clock`): immune to
  NTP and daylight-saving jumps.
- **Absolute time.** `ImgMetaData.wall_time_ns()` converts to UTC via the session anchors
  `start_wall_ns`/`start_mono_ns`.
- **What the two times mean.** `time_before_ns` marks the arrival of the image at the host,
  **not** the start of the exposure. `time_after_ns` marks the end of the copy into the slot.

### 7.4 Zero-copy access and validity
- **No copy.** `ImgData.data` aliases the ring slot.
- **Lifetime.** The view keeps the buffer memory alive, even after `close()` or after the
  camera object is gone, so reading it can never crash.
- **Read-only.** Writing into the view raises `ValueError`, because the slot also feeds the disk
  stream.
- **Held images.** By default (`full_policy="wait"`, §7.5) the camera does not overwrite a slot
  while an `ImgData` holds it, for at most `wait_timeout_ms`. The price: a held image **holds the
  camera back** once it comes round to that slot again.
  - Let go of images you are done with (`del img`, or assign the next one), and of views of them:
    `img.data` and every slice of it hold the slot, too. One forgotten image, e.g. in a notebook, costs `wait_timeout_ms` per round of the buffer: a camera with 100
    images/s and 16 slots drops to about 16 images/s, with a WARNING per round.
  - If you need the image for longer, take `img.data.copy()` and let go of `img`.
  - Alternatively, use a `buffer_size` large enough for the processing time.
- **Overwriting.** After `wait_timeout_ms`, or always with `full_policy="overwrite"`, a slot can be
  overwritten while Python still reads it. To know whether a result is consistent, process the
  image, then call `is_valid()`. `True` guarantees the data was consistent.

### 7.5 Recording
- **Files.** Each session — and each switch-on of `store_image_data` during a session — is one
  append-only file `<image_file_path>/uc2_<camera_id>_<YYYYmmdd_HHMMSS>[_NNN].uc2rb` (time the
  file was opened), laid out as `[session header 8448 B]` followed by `[frame header 64 B][payload]`
  per image, plus a `.json` sidecar with the metadata. A file opened during a session starts
  with a sequence > 0; its header is the session's, so the timestamps keep their time base.
- **Writer.** A writer thread reads the images from the buffer and writes them with `writev()`.
  The camera thread never touches the file system.
- **Dropped frames.** With the default `full_policy="wait"`: if the disk cannot keep up, the
  camera is held back and drops frames itself; the file gets every image that reached the buffer.
  - Such a loss is **not a gap in `sequence`**, which counts the images in the buffer. It shows as a
    jump in `time_before_ns`, and in the log as a WARNING "the camera dropped ..." (HikRobot, Daheng and
    V4L2; from the frame counter of the device: the first loss at once, then at most every 5 s,
    the total at `stop()`).
  - The simulated camera drops nothing; it delivers its images later.
  - With `"overwrite"` it is the other way round: frames are dropped from the file (counted, a gap
    in `sequence`), never from the camera.
- **Full policy** (*addition*, 2.4.0; the default is `"wait"`, up to 2.6.0 it was
  `"overwrite"`). `start(full_policy=..., wait_timeout_ms=1000)` sets
  what the camera does when the buffer slot it would write next still holds an image that is
  not done with:

  | `full_policy` | Behaviour |
  |---|---|
  | `"overwrite"` | Never wait; the oldest image is overwritten. A writer that falls behind drops images from the file, and a held `ImgData` can become invalid (`is_valid()`). |
  | `"wait"` (default) | Wait until the writer has saved the image and no `ImgData` holds the slot any more, for at most `wait_timeout_ms` (1 … 10000); then overwrite anyway, with a WARNING. While it waits, the device drops images instead, so the file loses none. |

  Under `"wait"`, every `ImgData` that is kept holds the camera back once it comes round to that
  slot again (§7.4). The image callback holds its image until it returns, `debug_window` only
  while it draws. To keep images, copy them (`img.data.copy()`). Without `store_image_data` only the held images are protected.
  `stop()` can take up to `wait_timeout_ms` longer. The upper limit of 10 s leaves room within
  the 30 s in which a camera process must answer a stop or a restart. The setting applies to
  every file of the acquisition, like `write_stats`. In a camera process of its own
  (`separate_process`) the camera notices a released image within about 2 ms
  ([RingBuff_REF.md](RingBuff_REF.md), `FullPolicy`).
- **Write statistics** (*addition*, 2.2.1). With `start(write_stats=True)` the writer times
  every image it writes, and when a file is closed its `.json` sidecar gets a `"writeStats"`
  block; without it the block is missing. All times are in ns:

  | Field | Meaning |
  |---|---|
  | `framesSaved`, `framesDropped` | images written to the file, and dropped from it |
  | `frameWriteMeanNs`, `frameWriteStdNs`, `frameWriteMinNs`, `frameWriteMaxNs` | duration of the one `writev()` per image (frame header + pixels): mean, standard deviation, min, max |
  | `closeNs` | the `fsync()` and `close()` at the end |

  A `writev()` lands in the page cache; when the disk falls behind, the kernel holds it up. The
  times therefore show whether the writer keeps up, not the bare disk latency. The setting
  applies to every file of the acquisition, also after a restart for `roi`/`binning` and when
  `store_image_data` is switched on later. Without `store_image_data` nothing is written, so
  nothing is timed. [`Examples/CharacterizePerformance.py`](../Examples/CharacterizePerformance.py)
  prints these values for a camera (and times `to_rgba`, §7.11).
- Format details: [RingBuff_REF.md](RingBuff_REF.md) §8.

### 7.6 Logging
- **Which logger.** Python-side messages of a camera go to its `logger`. The C++ messages of a
  camera process (SDK, ring buffer, disk writer) carry that camera's tag and go to **its**
  `logger`, also with several cameras. Messages of the C++ core in this process
  (`separate_process=False`, the camera search) are forwarded to the logger of the most recently
  created camera, or to `logging.getLogger("uc2_cam_py")`.
- **Levels.** C++ levels map to `error` / `warning` / `info` / `debug`.
- **GIL.** C++ threads never wait for the GIL. They put messages into a queue, and a Python
  daemon thread delivers them with the GIL held. A busy Python thread therefore cannot stall the
  camera, and no deadlock between the GIL and C++ locks is possible.
- **Delay.** Forwarded messages arrive asynchronously, within a few ms.

### 7.7 Threading
- **Callers.** Camera methods may be called from several Python threads.
- **GIL release.** `start`, `stop`, `close` and ROI/binning changes release the GIL while they
  wait.
- **Acquisition.** The image copy runs on a C++ thread without the GIL.
- **Waiting.** `wait_for_image()` waits without the GIL. C++ threads never call Python: the
  image callback runs on a Python daemon thread of its own (`uc2_cam_py-image-callback`), which
  holds the GIL only while the callback runs ([§7.10](#710-waiting-for-new-images-and-callbacks)).
- **Debug window.** With `debug_window=True` a Python daemon thread owns the window (Xlib is not
  thread-safe here). It waits without the GIL until a new image is complete in the ring buffer
  and draws it at once — at most 60 times per second; with a faster camera it shows the newest
  image. It holds the GIL only for the conversion to 8-bit. Closing the window by hand stops
  only the window; `close()` of the camera ends the thread.

### 7.8 Error policy

| Situation | Reaction |
|---|---|
| A wrong argument type | `TypeError` |
| A value outside the type constraint | `ValueError` |
| An index out of range | `IndexError` |
| An empty buffer slot | `LookupError` |
| A wrong state (closed camera, lost camera process, start failed) | `RuntimeError` |
| The setting is not supported by the camera | **no exception**, log entry per [§4](#4-settings-readwrite) |
| A value outside the camera's range | clamped, INFO |

### 7.9 Camera process

With `separate_process=True` (the default) `create_camera` starts a program of its own
(installed next to the extension module) and opens the camera in it. Linux only.

| Program | Serves | Camera SDK |
|---|---|---|
| `uc2_cam_worker` | Simulated, V4L2 | none |
| `uc2_cam_worker_mvs` | HikRobot (opening and searching) | MVS |
| `uc2_cam_worker_daheng` | Daheng (opening and searching) | Galaxy |
| `uc2_cam_worker_touptek` | ToupTek (opening and searching) | Toupcam |

- **Visible.** `process_id` is its pid; in `ps`/`top`/`htop` it is called `uc2cam-<serial>`.
- **Same version.** The camera process reports its version when it starts. If it differs from
  the package's (a stale program from another build), `create_camera` raises `RuntimeError`
  naming both versions; the same holds for a program that speaks another protocol.
  `uc2_cam_worker --version` prints the version by hand.
- **Images.** Every session's ring buffer is a sealed memfd that the camera process hands over;
  this process maps it and reads it zero-copy. `ImgData` keeps its mapping alive - also after
  `close()` and also after the camera process has died. Nothing the camera process does can
  make reading an image fault.
- **Settings and states** are calls over a socket (answer within 5 s, 30 s for open, start,
  stop, ROI/binning), so they cost a round trip of some 10 µs.
- **Lost camera.** If the camera process dies or does not answer in time (it is then killed),
  one ERROR names the reason (exit code or signal). From then on `is_recording` is `False`,
  every setting and `start()` raise `RuntimeError`, `get_last_image()` still returns the last
  images of the session, and `close()` returns at once.
- **End.** `close()` ends the camera process and collects it. The recording is complete first, then
  the camera is released: cooling off (§4), device closed, SDK shut down. If the SDK hangs there, e.g.
  after the camera was unplugged, the process ends itself after 5 s with a WARNING in the log, and
  `close()` returns. If it already hangs while the acquisition is stopped, the process is killed
  after the 30 s above.
  If the application dies without `close()`, the camera process notices that its socket has
  closed, closes the camera properly - a recording file is complete - and ends. SIGINT
  (Ctrl+C) is ignored by the camera process; closing is the application's business.
- **SDK.** Only `uc2_cam_worker_mvs` loads the MVS SDK, only `uc2_cam_worker_daheng` the Galaxy SDK
  and only `uc2_cam_worker_touptek` the Toupcam SDK, from the copy in the package (`uc2_cam_py/_mvs`,
  `uc2_cam_py/_daheng`, `uc2_cam_py/_touptek`). The variables an SDK
  needs are set for its process only; the application's `os.environ` stays as it is. An SDK that
  crashes, hangs or is missing therefore affects its own vendor only. With `--sdk-path` these
  programs print the directory of the SDK they loaded.
- **Search.** `list_cameras()` starts `uc2_cam_worker_mvs` for a moment to search for HikRobot
  cameras (about 130 ms), `uc2_cam_worker_daheng` for Daheng cameras (about 330 ms) and
  `uc2_cam_worker_touptek` for ToupTek cameras (about 15 ms). If one
  fails or does not answer within 30 s, that is a WARNING, and the cameras of the other vendors are
  listed all the same.
- **`separate_process=False`** exists for the simulated camera and V4L2. For HikRobot, Daheng and
  ToupTek it raises `ValueError`, because it would load the SDK into the application. To debug the camera code,
  attach to the camera process: `gdb -p <camera.process_id>`.

### 7.10 Waiting for new images and callbacks

There are three ways to get the newest image. All return the same zero-copy `ImgData` (§7.4),
and all work the same with `separate_process=True` and `False`.

| Way | Call | Good for |
|---|---|---|
| Polling | `get_last_image()` | a program that is busy anyway and only now and then wants the current image; returns at once |
| Waiting | `wait_for_image(timeout_s, newer_than)` | a loop that processes image after image |
| Callback | `set_image_callback(callback)` | a program that is mostly idle and wants to be told |

A complete example with the simulated camera: [`Examples/newest_image.py`](../Examples/newest_image.py).

**Which image is newer.** An image is newer than `newer_than` if it is a later image of the same
session, or **any** image of a later session. `sequence` starts at 0 in every session (each
`start()` and each restart for `roi`/`binning`), so it alone cannot tell; the camera knows which
session an `ImgData` came from. `newer_than` must be an image read from this camera
(`get_last_image()`, `get_image()`, `wait_for_image()`, the callback); a constructed `ImgData`
raises `ValueError`.

**`wait_for_image(timeout_s, newer_than=None)`**
- **Returns** the *newest* image that is newer than `newer_than` - at once if there already is
  one. `newer_than=None` waits for the next image completed after the call.
- **Restart during the wait** (`roi`, `binning`, or `start()` from another thread): the wait goes
  on in the new session and returns its newest image (usually its first). Its shape may differ
  from the previous one.
- **`None` after `timeout_s`**, or **at once** when no new image can come:
  - the camera is stopped or has never been started,
  - it is stopped or closed during the wait,
  - its camera process is lost during the wait (§7.9).

  The wait never runs into its timeout because of one of these events.
- **Errors.** `RuntimeError` if the camera is already closed or lost when called; `TypeError`
  if `timeout_s` is not a number or `newer_than` not an `ImgData`; `ValueError` if `timeout_s`
  is negative, not finite or above `uc2_cam_py.camera.MAX_WAIT_MS` (2³²−1 ms, about 49 days),
  or `newer_than` is a constructed `ImgData`. `timeout_s=0` only checks.
- **GIL.** Released while waiting; other Python threads run on.

```python
img = cam.get_last_image()
while cam.is_recording:
    new = cam.wait_for_image(timeout_s=1.0, newer_than=img)
    if new is None:
        continue                    # no image within 1 s, or the camera was stopped
    img = new
    process(img.data)
    if not img.is_valid():          # overwritten while processing (§7.4)
        ...
```

**`set_image_callback(callback, max_rate_hz=None)`**
- **One callback per camera.** Setting one replaces the previous one (logged, INFO); `None`
  removes it. `close()` removes it, too.
- **Which images.** The callback gets the images completed after it was set. Set before
  `start()`, it also gets the first image of the session.
- **Thread.** The callback runs on a Python daemon thread of its own,
  `uc2_cam_py-image-callback`, started with the first callback, ended by `close()`. Never on a
  camera thread. Hand work over to your own thread from there: in Qt emit a signal (a queued
  connection), in asyncio use `loop.call_soon_threadsafe(...)`.
- **The newest image wins.** A callback slower than the camera gets the newest image each time,
  never a backlog; skipped images show as gaps in `ImgData.sequence`.
- **A slow callback.** Under the default `full_policy="wait"` (§7.5) its image stays protected until
  it returns, so a callback that takes longer than a round of the buffer holds the camera back. With
  `"overwrite"` the camera never waits for the callback. Between two calls, also with
  `max_rate_hz`, no image is held.
- **`max_rate_hz`** limits the calls per second (e.g. 30 for a live view of a fast camera);
  `None`: as often as images come.
- **Idle.** While the camera is stopped or no callback is set, the thread sleeps without a
  timeout; `start()`, `set_image_callback()` and `close()` wake it. While the camera runs but
  delivers no image, it wakes at most once per second. Stops, starts and restarts do not remove
  the callback.
- **Guarantee.** When `set_image_callback()` or `close()` returns, no further call of the old
  callback begins. A call that is running is waited for, unless `set_image_callback()` or
  `close()` is called from the callback itself - that is allowed and does not deadlock.
- **Exceptions** in the callback do not stop the calls. The first one is logged as ERROR with
  its traceback; further ones are counted and reported in one ERROR when the callback is
  replaced or removed, or the camera is closed.
- **Errors.** `TypeError` if `callback` is not callable or `max_rate_hz` not a number;
  `ValueError` if `max_rate_hz` is not positive and finite; `RuntimeError` when setting a
  callback on a closed camera or one whose camera process has ended (removing is allowed).
- **Zero-copy.** As everywhere (§7.4): process, then check `img.is_valid()`, or take
  `img.data.copy()`.

```python
def on_image(img: ImgData) -> None:     # on the callback thread
    window.new_image.emit(img.data.copy())   # Qt: queued to the GUI thread

cam.set_image_callback(on_image, max_rate_hz=30)
cam.start()
...
cam.set_image_callback(None)
```

### 7.11 Display images: `ImgData.to_rgba`

`img.to_rgba(scale_width)` turns an image into an 8-bit RGBA array for a screen (Qt, a web page,
matplotlib). It reads the ring slot once and writes a new, writable, C-contiguous array of shape
`(H', W', 4)` - R, G, B and alpha 255. No other copy is made. The work runs in C++ without the GIL,
with SSE4.1 on x86-64 and NEON on aarch64 (a scalar fallback gives bit-identical results). For a
1920 x 1200 Mono16 image it takes about 0.8 ms in full size and 0.5 ms at half the width
(x86-64, Ryzen 9 5900HX). Check `is_valid()` afterwards, as after any processing of `data` (§7.4).

| Argument | Meaning |
|---|---|
| `scale_width` | Target width, `1 .. 8 * W`. The height keeps the aspect ratio (rounded, at least 1). `None` or `W`: no scaling. |
| `value_range` | `(lo, hi)`: lo → 0, hi → 255, clamped outside. `"auto"`: minimum..maximum of the converted image (a flat image becomes black). `None`: the full range of the pixel format, e.g. 0..4095 for Mono12. |
| `channels` | `k`: grey from channel k. `(r, g, b)`: source channel for R, G, B, `None` = black. `None`: by the format (BGR8 is swapped, YUV becomes colour, polarization images become grey: the mean of their four channels), otherwise grey from channel 0 for 1 or 2 channels and channels 0, 1, 2 for 3 or more. For a YUV format only `0`: the luma Y as grey (channel 1 of UYVY). |
| `pixel_format` | E.g. `"Mono12"`, `"BayerRG8"`, `"BGR8"`, `"YUV422_8"`, `"PolarMono8"`. `None`: the format of the session the image comes from (the `pixel_format` in the session comment). An `ImgData` built by hand has none; then dtype and channel count decide. An unknown name is logged once as a WARNING and ignored. |

- **Scaling is area averaging** (as OpenCV `INTER_AREA`): a target pixel is the mean of the source
  area it covers, partly covered pixels by their share. It works for every factor, averages the
  noise and does not alias. Enlarging repeats pixels; a target pixel on the border between two
  source pixels mixes them.
- **Bayer formats** are demosaiced bilinearly (borders mirrored), then scaled.
- **YUV 4:2:2** (`YUV422_8` = YUYV, `YUV422_8_UYVY`; V4L2 webcams) is converted to colour with
  BT.601 in the limited range (Y 16..235), a pixel pair sharing U and V, then scaled. The YUV
  rows are converted by the same code for every kernel set; 1920 x 1200 takes about 2.7 ms.
- **Any channel count** is accepted (`C >= 1`); `channels` picks what is shown.
- **Errors:** `TypeError` for data other than uint8/uint16 or wrong argument types, `ValueError`
  for values out of range, a pixel format that does not fit the data, a Bayer image smaller than
  2 x 2, or a YUV image of odd width.

```python
img = cam.get_last_image()
rgba = img.to_rgba(960)                          # 960 x 600 for a 1920 x 1200 sensor
rgba = img.to_rgba(value_range="auto")           # contrast stretched, full size
rgba = img.to_rgba(640, channels=(0, 1, None))   # two channels as red/green
```

## 8. Vendors

### HikRobot (`HikRobotCamera`, MVS SDK)
- **Availability.** Needs a build with the MVS SDK (`External/hik/MVS`, see the README). Without
  it the package still works, with the other vendors:
  - importing `uc2_cam_py` logs one ERROR that says so and how to add the SDK,
  - `vendors()` and `list_cameras()` leave HikRobot out,
  - `create_camera(vendor="HikRobot")` - also as the default vendor - raises `RuntimeError`
    (and logs it); it does not fall back to the simulated camera.
- **Always in a process of its own** (`uc2_cam_worker_mvs`, §7.9): `separate_process=False`
  raises `ValueError`.
- **Firmware nodes and units:**
  - `ExposureTime` in µs, converted to ms,
  - `Gain` in dB,
  - `AcquisitionFrameRate` / `AcquisitionFrameRateEnable` in 1/s,
  - `BinningHorizontal`/`BinningVertical`,
  - `Width`/`Height`/`OffsetX`/`OffsetY` in binned pixels,
  - `SensorWidth`/`SensorHeight`, else `WidthMax`/`HeightMax` × binning,
  - `DeviceTemperature` in °C (GenICam SFNC) for `temperature_c`; with a
    `DeviceTemperatureSelector` its entry `Sensor` is selected when the camera is opened.
- **Cooling** is not supported yet: `can_set_temperature` is `False` and
  `temperature_setpoint_c` cannot be set, also on a cooled model. The SDK documents no node
  names for HikRobot's cooling, and no cooled camera was available to find them (§11).
- **Pixel formats:**

  | Format | Stored as |
  |---|---|
  | Mono8, Bayer\*8 | `uint8 (H, W, 1)` |
  | Mono10/12/14/16, Bayer\*10/12/16 (unpacked) | `uint16 (H, W, 1)`, values not rescaled |
  | RGB8/BGR8 | `uint8 (H, W, 3)` |
  | Packed formats (Mono12Packed, Bayer\*Packed) | switched to the unpacked equivalent at initialisation (INFO); `RuntimeError` if the camera has none |
  | YUV422 | switched to RGB8/BGR8 at initialisation (INFO); if the camera offers neither, stored raw as `uint8 (H, W, 2)` (since 2.5.0; before: `RuntimeError`) |

- **Model table.** `uc2_cam_py.hikrobot.MODELS` holds pixel pitch, size and count per model,
  for what the firmware does not report. It is **empty** for now: add models only with values
  from their datasheet.
- **Device list.** `uc2_cam_py.list_cameras()` lists the connected cameras, e.g. to find serial
  numbers; for HikRobot `CameraInfo` also has the `user_name` and, with GigE, the `ip`.
- **Unplugged.** The SDK reports the broken connection at once; the acquisition ends as with an
  unplugged webcam (below). Plugged in again, the camera can be opened with a new
  `create_camera()`. Tried with a USB3 camera, not with GigE.

### Daheng (`DahengCamera`, Galaxy SDK) - *addition*, 4.0.0
- **Availability.** Needs a build with the Galaxy SDK (`External/daheng/Galaxy`, see the README).
  Without it `vendors()` leaves Daheng out and `create_camera(vendor="Daheng")` raises
  `RuntimeError` with the reason. Importing the package logs that at INFO only.
- **Always in a process of its own** (`uc2_cam_worker_daheng`, §7.9): `separate_process=False`
  raises `ValueError`.
- **Polarization cameras** (model name with `POL`, e.g. MER2-502-79U3M POL). Every pixel has a
  polarizer, in blocks of 2 × 2 with the directions 0°, 45°, 90° and 135°.
  - **Four channels** (default, `polarization="channels"`): `ImgData.data` is `(H/2, W/2, 4)`, the
    channels in the order of `polarization_angles_deg`, `(0, 45, 90, 135)`. `pixel_format` is
    `"PolarMono8"` or `"PolarMono10"`. The camera process sorts the pixels while it writes the
    image into the ring slot, in place of the plain copy; reading stays zero-copy.
  - **Raw image** (`polarization="mosaic"`): `(H, W, 1)`, `pixel_format` `"Mono8"` or `"Mono10"`.
  - **ROI** stays in sensor pixels in both modes, always in whole blocks. `pixel_pitch_um` is that
    of the sensor, so a pixel of a four-channel image covers twice that; the OME-TIFF export
    writes the doubled value.
  - **Binning** cannot be set with four channels (`can_set_binning` is `False`): the camera adds
    up neighbouring pixels and so mixes the directions. Opening the camera switches a binning,
    decimation or mirroring off that another program left behind. With the raw image binning is
    possible, but mixes the directions all the same.
  - **Angles:** the direction of the light that passes. 0 is along the image rows, counted
    counter-clockwise as seen from behind the camera. Checked with the MER2-502-79U3M POL on the
    polarized light of an LCD monitor.
- **Vendor options** (all chosen when opening):
  - `polarization`: `"channels"` or `"mosaic"`, polarization cameras only (`ValueError` for others),
  - `pixel_format`: one of the camera's own names, e.g. `"Mono8"`, `"Mono10"`; default: the one the
    camera has now,
  - `link_throughput_mb_per_s`: limit of the data rate in MB/s; default: the one the camera has
    now. It caps the frame rate: with the factory setting of 300 the MER2-502-79U3M reaches
    59.8 fps in 8 bit, with 395 it reaches 78.8 fps. **Not 400**, the maximum: the sensor then makes
    79.18 fps, USB3 carries 79.10, and the camera loses about one image in 1000 (WARNING). A frame
    rate limit of 79 has the same effect as 395. Measured on x86-64, 60 s each.
- **Firmware nodes and units:** `ExposureTime` in µs, converted to ms; `Gain` in dB;
  `AcquisitionFrameRate` / `AcquisitionFrameRateMode`; `BinningHorizontal`/`BinningVertical`;
  `Width`/`Height`/`OffsetX`/`OffsetY` in binned pixels; `SensorWidth`/`SensorHeight`;
  `DeviceTemperature` in °C for `temperature_c` (no cooling). Not every camera has all of them: the
  tested MER2-1220-32U3M (firmware of 2019) has neither binning nor a temperature, so
  `can_set_binning` is `False` and `temperature_c` is `None`.
- **Frame rate.** `frame_rate_per_sec` reads the rate the camera reaches
  (`CurrentAcquisitionFrameRate`). The upper end of `range_frame_rate_per_sec` is the highest rate
  possible with the present exposure, ROI and data rate, not the 10 000 fps of the camera's node.
- **Settings stay in the camera** until it loses power, also after `close()` and for other
  programs. So the first image after opening may come with an exposure set earlier.
- **Unplugged.** The SDK reports a broken connection; the acquisition ends as with an unplugged
  webcam (below). Daheng's SDK 2.4 for ARM does not report it: then the camera is asked when no
  image came for 1 s, and the acquisition ends about 2 s after the cable was pulled. Plugged in
  again, it can be opened with a new `create_camera()`.
- **Pixel formats:** as for HikRobot; packed formats are switched to the unpacked equivalent.
- **Model table.** `uc2_cam_py.daheng.MODELS` holds the pixel pitch of the MER2-502-79U3M POL
  (3.45 µm) and the MER2-1220-32U3M (1.85 µm), both from the data sheets. It is `None` for other
  models.

### ToupTek (`ToupTekCamera`, Toupcam SDK) - *addition*, 4.0.0
Written for the cooled mono camera **MTR3CMOS09000KMA** and **not tried on a camera yet** (§11). What
is said about this model comes from the model table of the SDK 60.32549.
- **Availability.** Needs a build with the Toupcam SDK (`External/touptek/Toupcam`, see the README).
  Without it `vendors()` leaves ToupTek out and `create_camera(vendor="ToupTek")` raises
  `RuntimeError` with the reason. Importing the package logs that at INFO only.
- **Always in a process of its own** (`uc2_cam_worker_touptek`, §7.9): `separate_process=False`
  raises `ValueError`.
- **Opening.** The SDK tells the serial number only once a camera is open: `list_cameras()` leaves it
  empty, so open by `index`. `serial` works, too, if `Camera.serial` is known from before.
- **Images** are the raw ones of the sensor, without white balance, gamma or the like. The correction
  of defective pixels is on.
- **Vendor option** `pixel_format`: one of the camera's raw formats; default: the one with the most
  bits. The MTR3CMOS09000KMA has `"Mono14"` (0 … 16383 in `uint16`) and `"Mono8"`.
- **Defaults of the SDK.** Every opening starts with the SDK's own values for exposure, gain and so
  on, not with those of the last use.
- **Exposure and gain.** The SDK counts µs and percent (100 % = 0 dB). Writing `None` to
  `exposure_time_ms` switches automatic exposure on; it never changes the gain. Whether it is already
  on after opening is not known yet, so set the exposure time. There is no automatic gain.
- **Binning** uses the smaller readouts the sensor has itself, as far as they are a factor of
  `[1, 2, 4]`: 1 and 2 for the MTR3CMOS09000KMA (2992 × 3000 and 1488 × 1500). Its 3 × 3 readout is
  not offered.
- **ROI** in even sensor pixels, at least 8 × 8 pixels of the image.
- **Frame rate.** `frame_rate_per_sec` reads the rate the SDK measures while images are acquired, else
  `None`. It can only be set on models
  with a precise frame rate control; the MTR3CMOS09000KMA has none, so `can_set_frame_rate` is
  `False`.
- **Cooling** (models with a TEC that can be switched): `can_set_temperature` is `True`,
  `range_temperature_setpoint_c` comes from the camera, `is_temperature_reached` is `True` within
  0.5 °C. `keep_cooling_on_close` decides about the cooling at the end (§4). `uc2_cam_py` leaves the
  cooling alone when it opens the camera; whether the SDK switches it on by itself is not known yet.
- **Unplugged.** The SDK reports the loss; the acquisition ends as with an unplugged webcam (below).
- **Pixel pitch** comes from the SDK, for the MTR3CMOS09000KMA 3.76 µm.

### Simulated (`SimulatedCamera`)
- **Purpose.** A camera without hardware, for tests and development, running through the same
  buffer path.
- **Image.** A Gaussian spot walks row by row over a 5 × 4 grid of the sensor.
  `cam.spot_position(sequence)` returns its exact centre for every image.
  - Spot height 54 000 (Mono16) or 180 (Mono8), on a constant offset of 10 % of that height.
  - Shot noise: every pixel follows the Poisson statistics (variance = mean) in their normal
    approximation. The noise is seeded with the image number of the session, so a session
    always produces the same images.
- **Settable:** exposure, gain, frame rate, binning {1, 2, 4}, ROI and the temperature setpoint.
  **Not settable:** trigger. Exposure and gain do not change the image.
- **Cooling (simulated TEC):** the sensor starts at 25 °C with the cooling off. The setpoint range
  is −20 … 30 °C. `temperature_c` approaches the setpoint (or 25 °C with the cooling off)
  exponentially with a time constant of 0.3 s, so 25 → −10 °C takes about 1.3 s;
  `is_temperature_reached` is `True` within 0.5 °C. The temperature does not change the image.
  `keep_cooling_on_close` works as on a real camera.
- **Fixed values:** pixel pitch 5.86 µm, serial `SIM-0001` (or the given serial), index 0.
- **Vendor options:**
  - `pixel_format` (`"Mono16"` default, `"Mono8"`, or `"PolarMono8"`, `"PolarMono12"`: a
    polarization camera with four channels; its light has the angle 30° and the degree 0.5, and
    binning cannot be set),
  - `sensor_width`, `sensor_height` (1920 × 1200),
  - `frame_rate` (10).

### V4L2 (`V4L2Camera`, USB webcams) - *addition*, 2.5.0
- **What.** A USB webcam (kernel driver `uvcvideo`) or another V4L2 capture device, through the
  kernel's own interface (`linux/videodev2.h`): no extra library, the same on x86-64 and a
  Raspberry Pi. CSI cameras of a Pi (libcamera) are not covered.
- **Availability.** Every Linux build with `linux/videodev2.h` (CMake `HIK_V4L2`, default
  `AUTO`). Without it `vendors()` leaves V4L2 out and `create_camera(vendor="V4L2")` raises
  `RuntimeError`.
- **Selection.** `device` (vendor option), `serial` or `index`:
  - `device` is a path, best the stable `/dev/v4l/by-id/...-video-index0` (`CameraInfo.device`).
    `/dev/videoN` works too, but N changes when the camera is plugged in again.
  - `serial` and `index` choose among the USB cameras `list_cameras()` lists, `connection_type`
    (`"USB3"`, `"USB2"`) filters them. A serial number several cameras share (cheap webcams often
    do) raises `ValueError`: use `device`.
  - Without any, the first USB camera is opened - on a laptop usually its built-in webcam.
- **Images: raw, as the camera delivers them.** Nothing is converted on the way into the buffer:

  | V4L2 format | `pixel_format` | Stored as |
  |---|---|---|
  | YUYV, UYVY | `YUV422_8`, `YUV422_8_UYVY` | `uint8 (H, W, 2)` |
  | GREY / Y10, Y12, Y16 | `Mono8` / `Mono10`, `Mono12`, `Mono16` | `uint8` / `uint16 (H, W, 1)` |
  | RGB3, BGR3 | `RGB8`, `BGR8` | `uint8 (H, W, 3)` |
  | Bayer 8/10/12/16 bit (unpacked) | `Bayer*8` … `Bayer*16` | `uint8` / `uint16 (H, W, 1)` |
  | MJPG, H264 and other compressed or packed formats | - | not offered (`ValueError`) |

  `to_rgba()` shows YUV in colour (§7.11), the debug window its luma.
- **Vendor options** (all chosen when opening; to change them, open the camera again):
  - `device` (above),
  - `pixel_format`: FourCC, e.g. `"YUYV"`, `"GREY"`; default: the first raw format offered,
  - `width`, `height`: a size the camera offers, both or none; default: the largest,
  - `frame_rate`: the initial rate in 1/s; the nearest offered is taken. Default: the fastest.
- **Settings:**
  - exposure: `V4L2_CID_EXPOSURE_ABSOLUTE` (100 µs units), converted to ms; `None` switches to
    the camera's automatic (aperture priority, else auto), a value to manual;
  - frame rate: only the rates the camera offers for the size (e.g. 30 and 60); a request takes
    the nearest. Settable only with two or more. A UVC camera accepts a new rate only while not
    streaming, so a running acquisition restarts the device stream (same session, a short gap);
  - **not available:** gain in dB (a webcam's gain has no unit), binning, ROI, trigger,
    temperature (UVC has no control for it).
- **Times.** `time_before_ns` is the moment the frame reached the host, as for every camera; the
  driver's own start-of-exposure timestamp is not recorded (§11).
- **Frames the camera drops.** The first frame after a start is often marked broken by the driver
  and is not stored (`frames_rejected`). If the host does not take the frames in time (e.g. under
  the default `full_policy="wait"` with a held image), the camera's driver drops frames; that shows as a gap
  in its frame counter and is logged as a WARNING (the first at once, then at most every 5 s, the
  rest at `stop()`).
- **Unplugged.** A camera that is unplugged ends the acquisition: an ERROR is logged, waits and
  the image callback end at once (`wait_for_image()` returns `None`), and `is_recording` turns
  False.
- **Raspberry Pi.** A USB webcam works as on a PC (group `video`). 1080p60 YUYV is about
  250 MB/s: that needs a USB 3 port; on USB 2 the start fails with a hint on the bandwidth. A
  recording at that rate needs an NVMe or USB SSD, not an SD card.

## 9. Helpers

| Name | Description |
|---|---|
| `uc2_cam_py.list_cameras()` | Every camera that can be opened, over all vendors: `list[CameraInfo]` (`vendor`, `model`, `serial`, `connection_type` — `""` for the simulated camera —, `device`, the stable path of a V4L2 webcam, else `None`, and for HikRobot and Daheng `user_name` and `ip`, else `""`), in the order of `vendors()`. A vendor whose search fails is skipped with a WARNING. Open one with `create_camera(vendor=info.vendor, serial=info.serial)`, a V4L2 webcam with `create_camera(vendor="V4L2", device=info.device)`, a ToupTek camera (`serial` is `""`) with `create_camera(vendor="ToupTek", index=...)`. |
| `python -m uc2_cam_py` | Interactive: lists the cameras (index, name, vendor, connection, serial), opens the one whose index is typed with `debug_window=True` and `store_image_data=False`, and runs until Enter, Ctrl+C or the window is closed. |
| `uc2_cam_py.defaults` | Default values (vendor, buffer size, warning threshold, recording path); to be overridden by `config.yaml` later. |
| `uc2_cam_py.vendors()` | Available vendor names. A vendor this build cannot drive is left out: without the MVS SDK, `"HikRobot"`; without the Galaxy SDK, `"Daheng"`; without the Toupcam SDK, `"ToupTek"`; without `linux/videodev2.h`, `"V4L2"`. |

`uc2_cam_py._hik` is the compiled low-level module and is not part of this interface.

### 9.1 Export of recordings: `uc2_cam_py.exporter`

*Addition.* Recordings (`store_image_data=True`) are `.uc2rb` files, a format only this package
reads. The module `uc2_cam_py.exporter` turns them into OME-TIFF for Fiji/Bio-Formats, napari,
tifffile and other tools. It needs `tifffile`, a dependency of the package.

```python
from uc2_cam_py import exporter

for path in exporter.list_raw_files():                 # the default recording folder
    with exporter.export_as_ome_tiff(path) as tif:     # writes <name>.ome.tif, returns it open
        images = tif.series[0].asarray()               # (T, H, W), or (T, H, W, 3) for RGB/BGR
```

| Function | Description |
|---|---|
| `exporter.list_raw_files(folder=None) -> list[str]` | The recordings (`*.uc2rb`) directly in `folder` (not in subfolders), as absolute paths sorted by name - which is the order they were made in, as the names carry the UTC start time. `None`: the default recording folder `defaults.IMAGE_FILE_PATH`; `[]` while it does not exist. A given folder that does not exist raises `FileNotFoundError`, a file `NotADirectoryError`, another type `TypeError`. |
| `exporter.export_as_ome_tiff(path, *, output_path=None) -> tifffile.TiffFile` | Writes `<name>.ome.tif` next to the recording (or to `output_path`), replacing an existing file, and returns it as an **open** `tifffile.TiffFile` - close it, best with `with`. The images are copied one by one, so a recording may be larger than the memory; above ~4 GB the file is a BigTIFF. Raises `FileNotFoundError` (no such file), `ValueError` (not a `.uc2rb`, an unknown layout, no images), `TypeError`. |

**What the OME-TIFF holds:**

- **Images.** One page per frame, in the order of the recording; one image (`Image:0`) with
  `SizeT` = number of frames, `SizeC` = channels (RGB/BGR as 3 interleaved samples; any other
  count, 2 for raw YUV or 4 for polarization, as grey pages with interleaved extra samples), the pixel
  type of the recording (`uint8`, `uint16`, `double`). `PhysicalSizeX/Y` (µm) = pixel pitch ×
  binning, if the session comment has both; × 2 for polarization channels.
- **Session header** - the header of the whole file:
  - in the OME-XML of page 0, as a `MapAnnotation` of the image (namespace
    `openuc2.org/uc2_cam_py/session`) with every `ImgMetaData` field plus `source_file` and
    `exporter`; `AcquisitionDate` is the session start;
  - as JSON in the private TIFF tag **65401** (`exporter.SESSION_HEADER_TAG`) of
    page 0.
- **Frame header** - the header of every image:
  - in the OME-XML as the image's `Plane` (`TheT` = position in the file, `DeltaT` = seconds
    since the session start, middle of the frame's two timestamps) with a `MapAnnotation`
    (namespace `openuc2.org/uc2_cam_py/frame`: `sequence`, `time_before_ns`, `time_after_ns`,
    `time_ns`, `slot`, `flags`, `torn` = `"true"`/`"false"`);
  - as JSON in the private TIFF tag **65400** (`exporter.FRAME_HEADER_TAG`) of the image's own
    page: every field of the frame header. With tifffile, read it with
    `tif.pages.get(i, aspage=True).tags[exporter.FRAME_HEADER_TAG].value`.
- The OME-XML follows the OME 2016-06 schema.

**Limits:**

- Frames the disk writer lost (`full_policy="overwrite"`) show as gaps in `sequence`. Frames the
  camera dropped while it was held back (`"wait"`, the default) do not: only the times jump (§7.5).
  `TheT` counts on without gaps in both cases.
- A frame that was torn while it was written (with `full_policy="overwrite"`, or after
  `wait_timeout_ms`: the camera reused its ring slot, so the pixels may mix two frames) is kept in the export and marked: `torn` =
  `"true"` in its frame annotation and bit 4 (`1 << 4`) in `flags`. The export logs one WARNING
  with their number. Recordings made before 2.4.0 do not mark such frames.
- A cut-off last frame (an interrupted recording, or one still being written) is left out with
  a WARNING.
- Long recordings make a large OME-XML, about 0.3 KB per frame.
- Only the current `.uc2rb` layout (8448-byte session header, format version 1) is read.

`Examples/export_recordings.py` shows the whole round trip (`--demo` records with the simulated
camera first).

## 10. Changes against the draft

**Names (draft → Python):**

| Draft | Python |
|---|---|
| `canSetGain`, `canSetFrameRate`, `canSetBinning`, `canSetTrigger`, `canSetExposure` | `can_set_gain`, `can_set_frame_rate`, `can_set_binning`, `can_set_trigger`, `can_set_exposure` |
| `rangeExposure`, `rangeFrameRate`, `rangeGain`, `rangeBinning` | `range_exposure_time_ms`, `range_frame_rate_per_sec`, `range_gain_db`, `range_binning` |
| `pixelcount`, `pixelpitch_um`, `pixelsize_um` | `pixel_count`, `pixel_pitch_um`, `pixel_size_um` |
| `bufferSize`, `isRecording` | `buffer_size`, `is_recording` |
| `framerate_per_sec`, `ROI` | `frame_rate_per_sec`, `roi` |
| init `startOnInit`, `ImageFilePath`, `storeImageData`, Image BufferSize | `start_on_init`, `image_file_path`, `store_image_data`, `buffer_size` |
| `imgData`: `data`, `timeBefore`, `timeAfter`, `time` | `ImgData`: `data`, `time_before_ns`, `time_after_ns`, `time_ns` |
| `imgMetaData` | `ImgMetaData` |

**Corrections:**
- `time` was `(after − before)/2`, i.e. half the duration; it is now the midpoint `(before + after) // 2`.
- Timestamps are `int` nanoseconds. A float loses ns precision after about 104 days of uptime.
- The ROI has offsets: `(x, y, width, height)`, not only a size.
- `frame_rate_per_sec` depends on `can_set_frame_rate` (the draft said `canSetExposure`).
- The gain unit is dB (the draft said Hz).
- `range_gain_db` is `None` if the gain is not settable (the draft said "exposure time").
- `buffer_size` counts slots (images).
- The buffer size check is against RAM, the disk check against one full buffer.
- `exposure_time_ms` and `frame_rate_per_sec` log a WARNING when not settable (the draft left the
  level open).

**Additions:**
- `close()` and the context manager,
- `ImgData.sequence`, `ImgData.slot`, `ImgData.is_valid()`,
- `ImgData.to_rgba()` (8-bit RGBA display image, optionally scaled, §7.11),
- `ImgMetaData.dtype`, `ImgMetaData.wall_time_ns()`,
- `can_set_roi`, `model`, `pixel_format`, `image_size`, `recording_file`,
- `vendor_options`, `list_cameras` / `CameraInfo`, `debug_window`,
- `separate_process` and `process_id` (one process per camera),
- `wait_for_image()` and `set_image_callback()` (new images without polling, §7.10),
- `start(write_stats=True)` and the write statistics in the sidecar (§7.5),
- `start(full_policy=..., wait_timeout_ms=...)`: wait (default) or overwrite when the buffer is
  full (§7.5),
- `store_image_data` as a setting, switchable while recording,
- the settings JSON in the session comment (with `temperature_c` and `temperature_setpoint_c`
  since 2.6.0),
- the sensor temperature and the cooling: `temperature_c`, `temperature_setpoint_c`,
  `range_temperature_setpoint_c`, `can_set_temperature`, `is_temperature_reached` (2.6.0), `keep_cooling_on_close`.

## 11. Known limitations

- **Daheng.**
  - Tested with two USB3 cameras, the MER2-502-79U3M POL and the MER2-1220-32U3M, on x86-64, and
    the first one on a Raspberry Pi 5, which needs the kernel with 4 KB pages for it. GigE cameras
    and colour cameras are untested. Unplugged on the Pi, the acquisition ends about 1.5 s after
    the last image; closing then takes about 4.5 s, as the SDK needs that long to stop. The cable was pulled during a live view, not during a
    recording to disk.
- **ToupTek.** Not tried on a camera yet. Checked without one, with the real SDK: search, error
  messages, the data of the MTR3CMOS09000KMA from the SDK's model table, and the conversion of the
  units. Open until then: images, losses, cooling, binning and ROI, unplugging, and how long `stop()`
  and `close()` take during a long exposure. No other model is known to work, colour cameras and
  GigE are not supported.
- **Trigger.** Only a placeholder; the camera always runs in free-run mode.
- **Frames a HikRobot camera drops** (§7.5) are read from the frame number of the SDK
  (`nFrameNum`). Confirmed with a USB3 camera. On GigE the number is 16 bits wide: frames dropped
  just when it wraps from 65535 to 0 are not counted.
- **Exposure timestamp.** The camera's device timestamp (start of exposure) is not recorded
  yet; `time_before_ns` is the arrival at the host. A V4L2 driver has such a timestamp too; it
  would need a field in the frame header.
- **Logging with several cameras in this process.** With `separate_process=False`, C++ messages
  have no camera reference; with several cameras they go to the most recently created camera's
  logger. (In camera processes each camera's messages reach its own logger.)
- **CPU affinity.** The camera processes are not bound to cores yet; the kernel distributes them.
- **Unplugged GigE cameras.** An unplugged camera ends the acquisition at once (§8); for HikRobot
  and Daheng this is tried with USB3 cameras only, not with GigE.
- **V4L2.** Compressed formats (MJPG, H264) are not offered: the buffer's slots have a fixed
  size. No ROI, binning, trigger or gain in dB. A camera regulating its exposure delivers black or
  white images for about a second after the start. The YUV conversion of `to_rgba` has no SIMD
  kernels yet.
- **Temperature.**
  - HikRobot: only the measured value; the cooling of HikRobot's cooled models is not
    supported (§8).
  - The temperature is recorded once per session, at the start (session comment), not per
    image.
- **Pixel pitch.** The HikRobot model table is empty, so `pixel_pitch_um` is `None` until
  entries are added.
- **Untested on hardware.** No HikRobot camera was available during development. Verify these
  with `pytest -m hardware` on a real camera:
  - node names and units,
  - binning enumeration values (assumed to equal the factor),
  - `SensorWidth`/`SensorHeight`,
  - the pixel-format switch,
  - serial selection,
  - `DeviceTemperature` and its selector entry `Sensor`.
