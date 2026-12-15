"""Type stubs for the compiled `uc2_cam_py._hik` extension module.

Hand-maintained so editors (VS Code / Pylance) show signatures on hover; keep
them in sync with bindings/hik_py.cpp. This is the low-level layer - use
`uc2_cam_py.create_camera` instead.
"""



import numpy as np

#: Version of the compiled C++ core (the file VERSION), e.g. "1.0.0".
__version__: str

#: True if the package was built with the HikRobot MVS SDK, i.e. the camera process
#: `uc2_cam_worker_mvs` exists. This module itself never loads an SDK.
HAVE_MVS: bool

#: Why the build has no MVS SDK, e.g. "/opt/MVS/include/MvCameraControl.h is missing"
#: or "the SDK in /opt/MVS does not fit this code: ..."; "" if it has one.
MVS_MISSING_REASON: str

#: True if the package was built with the Daheng Galaxy SDK, i.e. the camera process
#: `uc2_cam_worker_daheng` exists.
HAVE_DAHENG: bool

#: Why the build has no Galaxy SDK; "" if it has one.
DAHENG_MISSING_REASON: str

#: True if the package was built with the ToupTek Toupcam SDK, i.e. the camera process
#: `uc2_cam_worker_touptek` exists.
HAVE_TOUPTEK: bool

#: Why the build has no Toupcam SDK; "" if it has one.
TOUPTEK_MISSING_REASON: str

#: Polarizer angle in degrees of the channels of a "PolarMono..." image: (0, 45, 90, 135).
POLARIZATION_ANGLES_DEG: tuple[int, ...]

#: True if the module was built with V4L2 cameras (USB webcams; Linux with
#: linux/videodev2.h). Without it there is no `V4l2Camera` and `list_v4l2_devices()` is empty.
HAVE_V4L2: bool

# --- Devices -----------------------------------------------------------------

class DeviceInfo:
    """Description of one camera found by `list_remote_devices()` (read-only)."""

    @property
    def transport(self) -> str:
        """str: Transport layer, 'GigE' or 'USB3'."""
    @property
    def model_name(self) -> str:
        """str: Camera model name."""
    @property
    def serial(self) -> str:
        """str: Serial number."""
    @property
    def user_name(self) -> str:
        """str: User-defined name (may be empty)."""
    @property
    def ip(self) -> str:
        """str: Current IP (GigE only, else empty)."""

def list_remote_devices(worker_path: str, vendor: str, environment: dict[str, str] = ...) -> list[DeviceInfo]:
    """Search for the cameras of a vendor with an SDK, in a camera process that ends again afterwards."""

class V4l2DeviceInfo:
    """Description of one V4L2 camera that can be opened (read-only)."""

    @property
    def path(self) -> str:
        """str: Stable name /dev/v4l/by-id/... if there is one, else the node."""
    @property
    def node(self) -> str:
        """str: /dev/videoN (changes on replugging)."""
    @property
    def model(self) -> str:
        """str: USB product name, else the card name."""
    @property
    def card(self) -> str:
        """str: Name the driver reports."""
    @property
    def driver(self) -> str:
        """str: Kernel driver, e.g. 'uvcvideo'."""
    @property
    def bus_info(self) -> str:
        """str: Bus position, e.g. 'usb-0000:06:00.4-2'."""
    @property
    def serial(self) -> str:
        """str: USB serial number (may be empty)."""
    @property
    def usb_id(self) -> str:
        """str: USB vendor:product, e.g. '0bda:5858'."""
    @property
    def connection_type(self) -> str:
        """str: 'USB3', 'USB2' or '' (not USB)."""

def list_v4l2_devices() -> list[V4l2DeviceInfo]:
    """Enumerate the V4L2 cameras on USB with a format that can be stored raw (empty without V4L2)."""

# --- Logging -----------------------------------------------------------------

def _set_log_forwarding(on: bool) -> None: ...
def _pop_log(timeout_ms: int = 200, max_items: int = 256) -> list[tuple[int, str, int]]:
    """(level, message, source); source is a RemoteCamera's log_source, 0 for this process."""
def _wake_log() -> None: ...
def _log_dropped() -> int: ...
def _set_log_level(level: int) -> None: ...
def _emit_log(level: int, message: str) -> None: ...
def _emit_flush_marker(text: str) -> None:
    """Queue a flush marker; never dropped, even when the queue is full."""

# --- Images ------------------------------------------------------------------

class ImageHandle:
    """One pinned ring-buffer slot; keeps the ring memory alive."""

    @property
    def array(self) -> np.ndarray:
        """Read-only zero-copy view, (H, W, C)."""
    @property
    def sequence(self) -> int: ...
    @property
    def slot(self) -> int: ...
    @property
    def ts_before_ns(self) -> int: ...
    @property
    def ts_after_ns(self) -> int: ...
    @property
    def nbytes(self) -> int: ...
    @property
    def address(self) -> int: ...
    @property
    def comment(self) -> str:
        """Comment of the frame's session: JSON with the camera settings (``pixel_format``, ...)."""
    def mark(self) -> FrameMark:
        """Reference to this frame for `wait_for_image` that does not hold the slot."""
    def still_valid(self) -> bool: ...

class FrameMark:
    """Remembers which frame an ImageHandle held, for `wait_for_image`. Holds no slot."""

    def __init__(self, image: ImageHandle) -> None: ...

# --- Display conversion ----------------------------------------------------------

def to_rgba(
    src: np.ndarray,
    layout: str,
    channel_map: tuple[int, int, int],
    out_width: int,
    out_height: int,
    lo: float,
    hi: float,
    auto_range: bool,
    kernels: str = "auto",
) -> np.ndarray:
    """(out_height, out_width, 4) uint8 RGBA image of the C-contiguous (H, W, C) uint8/uint16 `src`.

    Runs without the GIL. layout: ``"channels"``, ``"mean"`` (grey from the mean of all
    channels), ``"bayer_rg|gr|gb|bg"`` or ``"yuv422_yuyv|uyvy"`` (two uint8 channels, even width); channel_map:
    source channel shown as R, G, B (-1 = black); lo/hi are mapped to 0/255 unless
    auto_range; kernels="scalar" forces the scalar kernels (tests, timing). Use
    :meth:`uc2_cam_py.ImgData.to_rgba`. Raises TypeError (dtype) or ValueError.
    """

def convert_kernels() -> str:
    """Kernel set of :func:`to_rgba` on this machine: ``"sse4.1"``, ``"neon"`` or ``"scalar"``."""

# --- Cameras -----------------------------------------------------------------

class _CameraApi:
    """The calls CameraBase and RemoteCamera share (exists in this stub only)."""

    @property
    def vendor(self) -> str: ...
    @property
    def model(self) -> str: ...
    @property
    def serial(self) -> str: ...
    @property
    def connection_type(self) -> str: ...
    @property
    def index(self) -> int: ...
    @property
    def is_running(self) -> bool: ...

    def can_set_exposure(self) -> bool: ...
    def can_set_gain(self) -> bool: ...
    def can_set_frame_rate(self) -> bool: ...
    def can_set_binning(self) -> bool: ...
    def can_set_trigger(self) -> bool: ...
    def can_set_roi(self) -> bool: ...

    def exposure_range_ms(self) -> tuple[float, float] | None: ...
    def frame_rate_range(self) -> tuple[float, float] | None: ...
    def gain_range_db(self) -> tuple[float, float] | None: ...
    def binning_values(self) -> list[int]: ...

    def get_exposure_ms(self) -> float | None: ...
    def get_frame_rate(self) -> float | None: ...
    def get_gain_db(self) -> float | None: ...
    def get_binning(self) -> int | None: ...
    def get_roi(self) -> tuple[int, int, int, int] | None: ...
    def sensor_size(self) -> tuple[int, int] | None: ...
    def image_size(self) -> tuple[int, int] | None: ...
    def pixel_format(self) -> int: ...
    def pixel_layout(self) -> tuple[bool, int, int, str]: ...

    def set_exposure_ms(self, ms: float) -> bool: ...
    def set_exposure_auto(self) -> bool: ...
    def set_frame_rate(self, fps: float) -> bool: ...
    def disable_frame_rate_limit(self) -> bool: ...
    def set_gain_db(self, db: float) -> bool: ...
    def set_gain_auto(self) -> bool: ...
    def set_binning(self, factor: int) -> bool: ...
    def set_roi(self, x: int, y: int, width: int, height: int) -> bool: ...
    def reset_roi(self) -> bool: ...
    def last_change_restarted(self) -> bool: ...

    def can_set_temperature(self) -> bool: ...
    def temperature_setpoint_range_c(self) -> tuple[float, float] | None: ...
    def get_temperature_c(self) -> float | None: ...
    def get_temperature_setpoint_c(self) -> float | None: ...
    def set_temperature_setpoint_c(self, celsius: float) -> bool: ...
    def disable_cooling(self) -> bool: ...
    def temperature_reached(self) -> bool | None: ...
    def keep_cooling_on_close(self) -> bool: ...
    def set_keep_cooling_on_close(self, keep: bool) -> bool: ...
    def pixel_pitch_um(self) -> tuple[float, float] | None: ...

    def set_buffer_config(
        self,
        slot_count: int,
        storage_path: str,
        comment: str,
        write_stats: bool = False,
        full_policy: str = "wait",
        wait_timeout_ms: int = 1000,
    ) -> None:
        """Buffer settings for the next start(); write_stats: time every frame write to disk;
        full_policy 'wait' (up to wait_timeout_ms per frame) or 'overwrite'."""
    def set_storage_path(self, path: str) -> bool:
        """Store to disk in `path` from now on ('' = off); while running without a restart."""
    def start(self) -> bool: ...
    def stop(self) -> None: ...
    def close(self) -> None: ...

    def read_latest(self) -> ImageHandle | None: ...
    def wait_for_image(
        self, after: ImageHandle | FrameMark | None, timeout_ms: int, any_frame: bool = False
    ) -> ImageHandle | None:
        """Wait (without the GIL) for a frame newer than `after` (None: the next one; with
        `any_frame` any frame, also one that is already there).

        Follows a restart into the new session; None after `timeout_ms`, or at once
        when no frame can come (not started, stopped, closed, lost)."""
    def read_slot(self, slot: int) -> ImageHandle | None: ...
    def slot_count(self) -> int: ...
    def session_header(self) -> dict | None: ...
    def recording_file(self) -> str: ...
    def frames_written(self) -> int: ...
    def frames_rejected(self) -> int: ...
    def stream_stats(self) -> tuple[int, int, bool]: ...

class CameraBase(_CameraApi):
    """Vendor-neutral camera core. Units: ms, fps, dB, unbinned sensor pixels."""

class SimCamera(CameraBase):
    """Simulated camera producing a walking Gaussian spot."""

    def __init__(
        self,
        serial: str = "SIM-0001",
        connection_type: str = "USB3",
        pixel_format: str = "Mono16",
        sensor_width: int = 1920,
        sensor_height: int = 1200,
        frame_rate: float = 10.0,
    ) -> None: ...
    def spot_position(self, sequence: int) -> tuple[float, float]: ...
    def exposure_auto(self) -> bool: ...
    def gain_auto(self) -> bool: ...

class V4l2Camera(CameraBase):
    """V4L2 camera (USB webcam), images stored raw. Missing without V4L2 (``HAVE_V4L2`` False)."""

    def __init__(
        self,
        device: str = "",
        connection_type: str = "",
        serial: str = "",
        index: int = -1,
        pixel_format: str = "",
        width: int = 0,
        height: int = 0,
        frame_rate: float = 0.0,
    ) -> None: ...
    @property
    def device_path(self) -> str:
        """str: The path the camera was opened by."""
    def frames_lost_at_device(self) -> int:
        """Frames the device dropped since the last start (gaps in its sequence counter)."""

class RemoteCamera(_CameraApi):
    """Camera in its own process (uc2_cam_worker, uc2_cam_worker_mvs); frames are read from shared memory.

    Not a CameraBase at runtime, but it offers the same calls.
    """

    def __init__(
        self,
        worker_path: str,
        vendor: str,
        connection_type: str = "",
        serial: str = "",
        index: int = -1,
        options: dict[str, str] = ...,
        environment: dict[str, str] = ...,
    ) -> None: ...
    @property
    def pid(self) -> int:
        """Process id of the camera process."""
    @property
    def is_lost(self) -> bool:
        """True once the camera process died or stopped answering."""
    @property
    def log_source(self) -> int:
        """Source tag of this camera's log messages."""
    def spot_position(self, sequence: int) -> tuple[float, float] | None:
        """Expected spot centre of frame `sequence` (Simulated only)."""
    def exposure_auto(self) -> bool: ...
    def gain_auto(self) -> bool: ...

# --- Preview window ------------------------------------------------------------

class ImageWindow:
    """Minimal X11 window showing 8-bit grey images."""

    def __init__(self, width: int, height: int, title: str) -> None: ...
    @property
    def is_valid(self) -> bool: ...
    @property
    def close_requested(self) -> bool: ...
    def pump_events(self) -> bool: ...
    def show_gray8(self, image: np.ndarray) -> bool: ...
    @staticmethod
    def display_supported() -> bool: ...
