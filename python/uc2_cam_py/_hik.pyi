"""Type stubs for the compiled `uc2_cam_py._hik` extension module.

Hand-maintained so editors (VS Code / Pylance) show signatures on hover; keep
them in sync with bindings/hik_py.cpp. This is the low-level layer - use
`uc2_cam_py.create_camera` instead.
"""



import numpy as np

#: Version of the compiled C++ core (the file VERSION), e.g. "1.0.0".
__version__: str

#: True if the module was built with the HikRobot MVS SDK. Without it there is no
#: `HikCamera`, `list_devices()` is empty and only the simulated camera works.
HAVE_MVS: bool

#: Why the build has no MVS SDK, e.g. "/opt/MVS/include/MvCameraControl.h is missing"
#: or "the SDK in /opt/MVS does not fit this code: ..."; "" if it has one.
MVS_MISSING_REASON: str

# --- Devices -----------------------------------------------------------------

class DeviceInfo:
    """Description of one enumerated HikRobot camera (read-only)."""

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

def list_devices(connection_type: str = "") -> list[DeviceInfo]:
    """Enumerate the connected HikRobot cameras ('USB3', 'GigE' or '' for both)."""

def initialize() -> bool:
    """Initialise the MVS SDK (done automatically on import)."""

def finalize() -> None:
    """Release the explicit SDK reference taken by initialize()."""

def sdk_path() -> str:
    """Root of the MVS SDK this process loaded (diagnostics)."""

def run_connection_test(index: int = -1, frames: int = 0, snapshot: str = "", display: bool = True) -> int:
    """Quick connection test of a HikRobot camera; 0 ok, 2 no camera, 1 error."""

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
        """Read-only zero-copy view, (H, W) or (H, W, 3)."""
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
    def still_valid(self) -> bool: ...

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

    Runs without the GIL. layout: ``"channels"`` or ``"bayer_rg|gr|gb|bg"``; channel_map:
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

    def set_buffer_config(
        self,
        slot_count: int,
        storage_path: str,
        comment: str,
        write_stats: bool = False,
        full_policy: str = "overwrite",
        wait_timeout_ms: int = 1000,
    ) -> None:
        """Buffer settings for the next start(); write_stats: time every frame write to disk;
        full_policy 'overwrite' or 'wait' (wait up to wait_timeout_ms per frame)."""
    def set_storage_path(self, path: str) -> bool:
        """Store to disk in `path` from now on ('' = off); while running without a restart."""
    def start(self) -> bool: ...
    def stop(self) -> None: ...
    def close(self) -> None: ...

    def read_latest(self) -> ImageHandle | None: ...
    def wait_for_image(
        self, after: ImageHandle | None, timeout_ms: int, any_frame: bool = False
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

class HikCamera(CameraBase):
    """HikRobot (MVS) camera. Missing in a build without the MVS SDK (``HAVE_MVS`` False)."""

    def __init__(self, connection_type: str = "", serial: str = "", index: int = -1) -> None: ...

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

class RemoteCamera(_CameraApi):
    """Camera in its own process (uc2_cam_worker); frames are read from shared memory.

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
