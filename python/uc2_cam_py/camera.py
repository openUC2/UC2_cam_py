"""Vendor-neutral camera interface of uc2_cam_py.

:func:`create_camera` opens a camera of the requested vendor and returns a
:class:`Camera`. The full specification (units, ``None`` semantics, logging,
errors) is in ``Docs/UC2_cam_py_interface.md``.

Units: exposure in milliseconds, frame rate in frames per second, gain in dB,
temperature in degrees Celsius, ROI ``(x, y, width, height)`` in unbinned
sensor pixels.
"""

from __future__ import annotations

import errno
import json
import math
import numbers
import os
import threading
from collections.abc import Callable
from dataclasses import dataclass
from functools import partial
from pathlib import Path
from types import TracebackType
from typing import Any, ClassVar, Literal, Self

from . import _callback, _hik, _logging, _preview, _resources, defaults
from ._hik import FrameMark
from .data import ImgData, ImgMetaData

PathLike = str | os.PathLike[str]
Range = tuple[float, float]
Roi = tuple[int, int, int, int]

#: Longest wait the C++ core accepts, in ms (``uint32_t``): about 49.7 days.
MAX_WAIT_MS = 2**32 - 1

#: Connection types accepted by :func:`create_camera` (canonical spelling).
#: HikRobot and Daheng cameras are USB3 or GigE, webcams (V4L2) USB2 or USB3, ToupTek cameras
#: USB3, or USB2 at a USB2 port.
CONNECTION_TYPES: tuple[str, ...] = ("USB3", "GigE", "USB2")

#: Binning factors of the interface specification.
BINNING_FACTORS: tuple[int, ...] = (1, 2, 4)

#: What the camera does when the buffer is full, see :meth:`Camera.start`.
FULL_POLICIES: tuple[str, ...] = ("wait", "overwrite")

#: Longest ``wait_timeout_ms`` of :meth:`Camera.start`. Stopping and restarting
#: (``roi``, ``binning``) in a camera process must answer within 30 s, the
#: final ``fsync`` included, so one blocked frame may not take a large part.
MAX_FULL_WAIT_MS = 10_000

_VENDORS: dict[str, type[Camera]] = {}


def register_vendor(cls: type[Camera]) -> type[Camera]:
    """Class decorator: make ``cls`` available as ``create_camera(vendor=cls.VENDOR)``."""
    _VENDORS[cls.VENDOR.lower()] = cls
    return cls


def vendors() -> list[str]:
    """Names of the available vendors (e.g. ``["Daheng", "HikRobot", "Simulated", "ToupTek", "V4L2"]``).

    A vendor this build cannot drive is left out: without the MVS SDK, HikRobot;
    without the Galaxy SDK, Daheng; without the Toupcam SDK, ToupTek; without
    ``linux/videodev2.h`` (not Linux), V4L2.
    """
    return [c.VENDOR for c in _VENDORS.values() if c._unavailable() is None]


@dataclass(frozen=True)
class CameraInfo:
    """One camera found by :func:`list_cameras`.

    Open it with ``create_camera(vendor=info.vendor, serial=info.serial)``, a
    V4L2 camera better with ``create_camera(vendor="V4L2", device=info.device)``:
    cheap webcams often share a serial number. A ToupTek camera has no serial
    number here: ``create_camera(vendor="ToupTek", index=...)``.

    Attributes:
        vendor (str): Vendor name as accepted by :func:`create_camera`.
        model (str): Camera model name.
        serial (str): Serial number (may be empty for a V4L2 camera, always empty for a ToupTek camera:
            its SDK only tells it once the camera is open, see :attr:`Camera.serial`).
        connection_type (str): ``"USB3"``, ``"GigE"``, ``"USB2"`` (V4L2, ToupTek), or
            ``""`` for a simulated camera.
        device (str | None): V4L2 only: the stable path of the camera,
            ``/dev/v4l/by-id/...`` (addition). None for the other vendors.
        user_name (str): HikRobot and Daheng only: the name the user gave the camera (may be empty).
        ip (str): HikRobot and Daheng only: current IP address of a GigE camera, else ``""``.
    """

    vendor: str
    model: str
    serial: str
    connection_type: str
    device: str | None = None
    user_name: str = ""
    ip: str = ""


def list_cameras() -> list[CameraInfo]:
    """All cameras that can be opened, over every vendor (in the order of :func:`vendors`).

    HikRobot, Daheng and ToupTek cameras are each searched in a camera process of
    their own that ends again afterwards, so no SDK is ever loaded into this
    process. A vendor whose search fails (e.g. its SDK cannot be loaded) is
    skipped with a warning; the others are still listed.

    Returns:
        list[CameraInfo]: One entry per camera. Among the cameras of one vendor
        and connection type, the order is that of ``create_camera(index=...)``.
    """
    found: list[CameraInfo] = []
    for cls in _VENDORS.values():
        if cls._unavailable() is not None:
            continue
        try:
            found.extend(cls._discover())
        except Exception as exc:  # noqa: BLE001 - one vendor must not hide the others
            _logging.package_logger().warning(f"Searching {cls.VENDOR} cameras failed: {exc}")
    return found


def _is_real(value: Any) -> bool:
    return isinstance(value, numbers.Real) and not isinstance(value, bool)


def _is_int(value: Any) -> bool:
    return isinstance(value, numbers.Integral) and not isinstance(value, bool)


def _wait_newer(
    backend: Any, newer_than: FrameMark | None, timeout_ms: int, any_image: bool = False
) -> ImgData | None:
    """Wait without the GIL for an image newer than the one ``newer_than`` marks.

    ``newer_than=None`` means the next image completed after the call, or with
    ``any_image`` any image (also one that is already there). Shared by
    :meth:`Camera.wait_for_image`, the image callback and the debug window. They
    keep a mark (``ImgData._mark()``), not the image: a held image would hold the
    camera back under ``full_policy="wait"``. Holds the backend, not the camera.
    """
    handle = backend.wait_for_image(newer_than, int(timeout_ms), bool(any_image))
    return None if handle is None else ImgData._from_handle(handle)


def _read_latest(backend: Any) -> ImgData | None:
    handle = backend.read_latest()
    return None if handle is None else ImgData._from_handle(handle)


class Camera:
    """A camera with a ring buffer, optional recording to disk and logging.

    Do not instantiate directly; use :func:`create_camera`. A camera is a
    context manager: ``with create_camera(...) as cam:`` closes it on exit.

    Thread safety: the methods may be called from several Python threads; the
    acquisition itself runs on a C++ thread and never needs the GIL.
    """

    #: Vendor name as accepted by :func:`create_camera`; set by subclasses.
    VENDOR: ClassVar[str] = ""

    # ------------------------------------------------------------------ setup

    def __init__(
        self,
        backend: Any,
        *,
        buffer_size: int,
        start_on_init: bool,
        image_file_path: PathLike | None,
        store_image_data: bool,
        logger: _logging.LoggerAdapter,
        debug_window: bool,
    ) -> None:
        self._backend = backend
        self._log = logger
        self._closed = False
        # A camera process tags its log messages; they go to this camera's logger.
        self._log_source = int(getattr(backend, "log_source", 0))
        if self._log_source:
            _logging.register_source(self._log_source, logger)
        self._debug_window: _preview.DebugWindow | None = None
        self._image_callback: _callback.ImageDispatcher | None = None
        self._image_callback_lock = threading.Lock()   # creates the dispatcher once
        self._buffer_size = int(buffer_size)
        self._store_image_data = bool(store_image_data)
        path = defaults.IMAGE_FILE_PATH if image_file_path is None else image_file_path
        self._image_file_path = Path(path).expanduser()
        _logging.set_active_logger(logger)

        sensor = backend.sensor_size()
        if sensor is None:
            info = self._model_info()
            sensor = None if info is None else info.get("pixel_count")
        if sensor is None:
            self._backend.close()
            self._forget_log_source()
            message = (
                f"{self.VENDOR} {backend.model}: the pixel count cannot be read from the firmware "
                f"and is not coded in the camera class - add the model to its model table"
            )
            self._log.error(message)
            raise RuntimeError(message)
        self._pixel_count = (int(sensor[0]), int(sensor[1]))
        # Read once: it never changes, and stays available after close().
        self._device_pixel_pitch_um: tuple[float, float] | None = backend.pixel_pitch_um()

        try:
            self._check_resources(log_disk_estimate=True)
        except Exception:
            self._backend.close()
            self._forget_log_source()
            raise
        self._log_init_info()
        if start_on_init:
            self.start()
        if debug_window:
            self._debug_window = _preview.DebugWindow(
                self.get_last_image,
                partial(_wait_newer, self._backend),
                f"uc2_cam_py debug - {self.VENDOR} {self.model} SN {self.serial}",
                self._log,
            )

    @classmethod
    def _create_backend(
        cls,
        connection_type: str | None,
        serial: str | None,
        index: int | None,
        *,
        separate_process: bool,
        **options: Any,
    ) -> Any:
        """Open the device: in a camera process of its own, or in this process."""
        raise NotImplementedError

    @classmethod
    def _discover(cls) -> list[CameraInfo]:
        """The cameras of this vendor that can be opened now (for :func:`list_cameras`)."""
        return []

    @classmethod
    def _unavailable(cls) -> str | None:
        """Why this build cannot drive the vendor at all, or None if it can."""
        return None

    def _model_info(self) -> dict[str, Any] | None:
        """Static model data (pixel_pitch_um, pixel_size_um, pixel_count) or None."""
        return None

    def _log_init_info(self) -> None:
        b = self._backend
        _, channels, itemsize, fmt = b.pixel_layout()
        size = b.image_size() or (0, 0)
        frame_bytes = size[0] * size[1] * channels * itemsize
        self._log.info(
            f"Camera initialised: {self.VENDOR} {b.model}, serial {b.serial}, "
            f"{b.connection_type}, index {b.index}"
        )
        temperature = b.get_temperature_c()
        self._log.info(
            f"Sensor {self._pixel_count[0]}x{self._pixel_count[1]} px, pitch "
            f"{self.pixel_pitch_um} um, image {size[0]}x{size[1]} {fmt}, binning {self.binning}"
            + ("" if temperature is None else f", temperature {temperature:.1f} degC")
        )
        self._log.info(
            f"Buffer {self._buffer_size} slots ({self._buffer_size * frame_bytes / 2**20:.1f} MiB), "
            + (f"recording to {self._image_file_path}" if self._store_image_data else "not recording to disk")
        )
        self._log.info(
            "Settable: "
            + ", ".join(
                f"{name}={getattr(self, 'can_set_' + name)}"
                for name in ("exposure", "gain", "frame_rate", "binning", "trigger", "temperature")
            )
        )

    # -------------------------------------------------------------- resources

    def _frame_bytes(self) -> int:
        _, channels, itemsize, _ = self._backend.pixel_layout()
        size = self._backend.image_size() or (0, 0)
        return int(size[0]) * int(size[1]) * int(channels) * int(itemsize)

    def _check_resources(self, log_disk_estimate: bool) -> None:
        """Check RAM for the buffer and disk space for the recording.

        Raises:
            MemoryError: The buffer does not fit into the available RAM.
            OSError: The recording directory cannot be created, or the disk has
                less free space than one full buffer.
        """
        frame_bytes = self._frame_bytes()
        total = self._buffer_size * frame_bytes
        if total > defaults.BUFFER_WARN_BYTES:
            self._log.warning(
                f"Image buffer of {total / 2**30:.2f} GiB ({self._buffer_size} slots) exceeds the "
                f"warning threshold of {defaults.BUFFER_WARN_BYTES / 2**30:.2f} GiB"
            )
        available = _resources.available_memory()
        if available is not None and total > available:
            message = (
                f"Image buffer of {total / 2**20:.0f} MiB does not fit into the available RAM "
                f"({available / 2**20:.0f} MiB) - reduce buffer_size"
            )
            self._log.error(message)
            raise MemoryError(message)
        if self._store_image_data:
            self._check_disk(log_disk_estimate)

    def _check_disk(self, log_disk_estimate: bool) -> None:
        """Check that the recording directory exists and holds one full buffer.

        Raises:
            OSError: The directory cannot be created, or the disk has less free
                space than one full buffer.
        """
        frame_bytes = self._frame_bytes()
        total = self._buffer_size * frame_bytes
        try:
            self._image_file_path.mkdir(parents=True, exist_ok=True)
        except OSError as exc:
            self._log.error(f"Cannot create the image file path {self._image_file_path}: {exc}")
            raise
        free = _resources.free_disk(self._image_file_path)
        if free is None:
            return
        if free < total:
            message = (
                f"Not enough disk space in {self._image_file_path}: {free / 2**20:.0f} MiB free, "
                f"at least one full buffer ({total / 2**20:.0f} MiB) is needed"
            )
            self._log.error(message)
            raise OSError(errno.ENOSPC, message)
        fps = self._backend.get_frame_rate()
        if log_disk_estimate and fps and frame_bytes:
            seconds = free / (frame_bytes * fps)
            self._log.info(
                f"Disk space for about {seconds / 60:.1f} min of recording at {fps:.3g} fps "
                f"({free / 2**30:.1f} GiB free)"
            )

    def _forget_log_source(self) -> None:
        if self._log_source:
            _logging.flush()   # the camera process's last messages still go to our logger
            _logging.unregister_source(self._log_source)
            self._log_source = 0

    def _require_open(self) -> None:
        if self._closed:
            raise RuntimeError("the camera has been closed")
        if getattr(self._backend, "is_lost", False):
            raise RuntimeError("the camera process has ended - the camera is no longer available (see log)")

    # ------------------------------------------------------------- properties

    @property
    def can_set_gain(self) -> bool:
        """bool: Whether the gain can be set in the firmware."""
        return bool(self._backend.can_set_gain())

    @property
    def can_set_frame_rate(self) -> bool:
        """bool: Whether the frame rate can be set in the firmware."""
        return bool(self._backend.can_set_frame_rate())

    @property
    def can_set_binning(self) -> bool:
        """bool: Whether binning can be set in the firmware."""
        return bool(self._backend.can_set_binning())

    @property
    def can_set_trigger(self) -> bool:
        """bool: Whether the camera has a configurable trigger (not used yet)."""
        return bool(self._backend.can_set_trigger())

    @property
    def can_set_exposure(self) -> bool:
        """bool: Whether the exposure time can be set in the firmware."""
        return bool(self._backend.can_set_exposure())

    @property
    def can_set_roi(self) -> bool:
        """bool: Whether a region of interest can be set (addition to the spec)."""
        return bool(self._backend.can_set_roi())

    @property
    def can_set_temperature(self) -> bool:
        """bool: Whether a temperature setpoint can be set, i.e. the camera has cooling (addition)."""
        return bool(self._backend.can_set_temperature())

    @property
    def range_exposure_time_ms(self) -> Range | None:
        """tuple[float, float] | None: (min, max) exposure time in ms; None if not settable."""
        r = self._backend.exposure_range_ms()
        return None if r is None else (max(0.0, float(r[0])), float(r[1]))

    @property
    def range_frame_rate_per_sec(self) -> Range | None:
        """tuple[float, float] | None: (min, max) frame rate in 1/s; None if not settable."""
        r = self._backend.frame_rate_range()
        return None if r is None else (max(0.0, float(r[0])), float(r[1]))

    @property
    def range_gain_db(self) -> Range | None:
        """tuple[float, float] | None: (min, max) gain in dB; None if not settable."""
        r = self._backend.gain_range_db()
        return None if r is None else (max(0.0, float(r[0])), float(r[1]))

    @property
    def range_temperature_setpoint_c(self) -> Range | None:
        """tuple[float, float] | None: (min, max) temperature setpoint in degrees Celsius;
        None if not settable (addition). Unlike the other ranges, min may be negative."""
        r = self._backend.temperature_setpoint_range_c()
        return None if r is None else (float(r[0]), float(r[1]))

    @property
    def range_binning(self) -> list[int]:
        """list[int]: Allowed symmetric binning factors (subset of 1, 2, 4); [1] if fixed."""
        if not self.can_set_binning:
            return [1]
        values = [int(b) for b in self._backend.binning_values() if int(b) in BINNING_FACTORS]
        return values or [1]

    @property
    def pixel_count(self) -> tuple[int, int]:
        """tuple[int, int]: Full (unbinned) sensor resolution (x, y) in pixels."""
        return self._pixel_count

    @property
    def pixel_pitch_um(self) -> tuple[float, float] | None:
        """tuple[float, float] | None: Centre-to-centre pixel distance (x, y) in um.

        From the camera's SDK if it knows it (ToupTek), else from the model table
        of the vendor's module; None if neither has it.
        """
        if self._device_pixel_pitch_um is not None:
            return self._device_pixel_pitch_um
        info = self._model_info()
        pitch = None if info is None else info.get("pixel_pitch_um")
        return None if pitch is None else (float(pitch[0]), float(pitch[1]))

    @property
    def pixel_size_um(self) -> tuple[float, float] | None:
        """tuple[float, float] | None: Photosensitive pixel width (x, y) in um; pitch if unknown."""
        info = self._model_info()
        size = None if info is None else info.get("pixel_size_um")
        return self.pixel_pitch_um if size is None else (float(size[0]), float(size[1]))

    @property
    def connection_type(self) -> str:
        """str: ``"USB3"`` or ``"GigE"``."""
        return str(self._backend.connection_type)

    @property
    def vendor(self) -> str:
        """str: Vendor name, e.g. ``"HikRobot"``."""
        return self.VENDOR

    @property
    def model(self) -> str:
        """str: Camera model name (addition to the spec)."""
        return str(self._backend.model)

    @property
    def serial(self) -> str:
        """str: Serial number of the opened camera."""
        return str(self._backend.serial)

    @property
    def index(self) -> int:
        """int: Index of the camera in the enumeration of its connection type."""
        return int(self._backend.index)

    @property
    def buffer_size(self) -> int:
        """int: Number of slots in the image buffer."""
        return self._buffer_size

    @property
    def process_id(self) -> int | None:
        """int | None: Process id of the camera process (``separate_process=True``), None if
        the camera runs in this process."""
        pid = getattr(self._backend, "pid", None)
        return None if pid is None else int(pid)

    @property
    def is_recording(self) -> bool:
        """bool: True while images are acquired into the buffer (and to disk if enabled)."""
        return bool(self._backend.is_running)

    @property
    def pixel_format(self) -> str:
        """str: Pixel format name, e.g. ``"Mono8"`` (addition to the spec)."""
        return str(self._backend.pixel_layout()[3])

    @property
    def polarization_angles_deg(self) -> tuple[int, ...] | None:
        """tuple[int, ...] | None: Polarizer angle in degrees of each channel of ``ImgData.data``
        (addition): ``(0, 45, 90, 135)`` for a polarization camera that delivers its four
        directions as channels, None for any other image. It is the direction of the light that
        passes: 0 along the image rows, counted counter-clockwise as seen from behind the camera."""
        return _hik.POLARIZATION_ANGLES_DEG if self.pixel_format.startswith("PolarMono") else None

    @property
    def image_size(self) -> tuple[int, int]:
        """tuple[int, int]: Current image size (width, height) after ROI and binning (addition).

        Half the ROI in each direction if the images have polarization channels.
        """
        size = self._backend.image_size() or (0, 0)
        return (int(size[0]), int(size[1]))

    @property
    def recording_file(self) -> str | None:
        """str | None: Path of the current/last ``.uc2rb`` file (addition to the spec)."""
        path = self._backend.recording_file()
        return path or None

    # --------------------------------------------------------------- settings

    def _clamp(self, name: str, value: float, rng: Range | None, unit: str) -> float:
        if rng is None:
            return value
        clamped = min(max(value, rng[0]), rng[1])
        if clamped != value:
            self._log.info(
                f"{name} {value:.6g} {unit} is outside [{rng[0]:.6g}, {rng[1]:.6g}] {unit}, "
                f"clamped to {clamped:.6g} {unit}"
            )
        return clamped

    def _report_applied(self, name: str, requested: float, applied: float | None, unit: str) -> None:
        if applied is not None and not math.isclose(requested, applied, rel_tol=1e-3, abs_tol=1e-6):
            self._log.info(f"{name}: camera applied {applied:.6g} {unit} (nearest valid value to {requested:.6g})")

    @property
    def exposure_time_ms(self) -> float | None:
        """float | None: Exposure (integration) time in ms.

        Reading returns the camera's actual value (None if not readable).
        Writing clamps to :attr:`range_exposure_time_ms`; ``None`` switches to
        automatic exposure. Not settable: warning, no change.
        """
        return self._backend.get_exposure_ms()

    @exposure_time_ms.setter
    def exposure_time_ms(self, value: float | None) -> None:
        self._require_open()
        if value is not None and not _is_real(value):
            raise TypeError(f"exposure_time_ms must be a number or None, got {type(value).__name__}")
        if value is not None and not value > 0:
            raise ValueError(f"exposure_time_ms must be > 0, got {value}")
        if not self.can_set_exposure:
            self._log.warning("exposure_time_ms cannot be set on this camera - ignored")
            return
        if value is None:
            if self._backend.set_exposure_auto():
                self._log.info("Exposure time: automatic")
            else:
                self._log.warning("Automatic exposure is not available on this camera - ignored")
            return
        v = self._clamp("exposure_time_ms", float(value), self.range_exposure_time_ms, "ms")
        if not self._backend.set_exposure_ms(v):
            raise RuntimeError("the camera refused the exposure time (see log)")
        self._report_applied("exposure_time_ms", v, self._backend.get_exposure_ms(), "ms")

    @property
    def frame_rate_per_sec(self) -> float | None:
        """float | None: Frame rate in 1/s.

        Reading returns the configured rate, or the rate the camera actually
        reaches when no limit is set. Writing clamps to
        :attr:`range_frame_rate_per_sec`; ``None`` removes the limit (free run
        at the maximum rate). Not settable: warning, no change.
        """
        return self._backend.get_frame_rate()

    @frame_rate_per_sec.setter
    def frame_rate_per_sec(self, value: float | None) -> None:
        self._require_open()
        if value is not None and not _is_real(value):
            raise TypeError(f"frame_rate_per_sec must be a number or None, got {type(value).__name__}")
        if value is not None and not value > 0:
            raise ValueError(f"frame_rate_per_sec must be > 0, got {value}")
        if not self.can_set_frame_rate:
            self._log.warning("frame_rate_per_sec cannot be set on this camera - ignored")
            return
        if value is None:
            if self._backend.disable_frame_rate_limit():
                self._log.info("Frame rate: no limit (camera runs at its maximum rate)")
            else:
                self._log.warning("The frame-rate limit cannot be switched off on this camera - ignored")
            return
        v = self._clamp("frame_rate_per_sec", float(value), self.range_frame_rate_per_sec, "1/s")
        if not self._backend.set_frame_rate(v):
            raise RuntimeError("the camera refused the frame rate (see log)")
        self._report_applied("frame_rate_per_sec", v, self._backend.get_frame_rate(), "1/s")

    @property
    def gain_db(self) -> float | None:
        """float | None: Analog gain in dB.

        Writing clamps to :attr:`range_gain_db`; ``None`` switches to automatic
        gain. Not settable: warning, no change.
        """
        return self._backend.get_gain_db()

    @gain_db.setter
    def gain_db(self, value: float | None) -> None:
        self._require_open()
        if value is not None and not _is_real(value):
            raise TypeError(f"gain_db must be a number or None, got {type(value).__name__}")
        if value is not None and value < 0:
            raise ValueError(f"gain_db must be >= 0, got {value}")
        if not self.can_set_gain:
            self._log.warning("gain_db cannot be set on this camera - ignored")
            return
        if value is None:
            if self._backend.set_gain_auto():
                self._log.info("Gain: automatic")
            else:
                self._log.warning("Automatic gain is not available on this camera - ignored")
            return
        v = self._clamp("gain_db", float(value), self.range_gain_db, "dB")
        if not self._backend.set_gain_db(v):
            raise RuntimeError("the camera refused the gain (see log)")
        self._report_applied("gain_db", v, self._backend.get_gain_db(), "dB")

    @property
    def temperature_c(self) -> float | None:
        """float | None: Measured sensor temperature in degrees Celsius (addition).

        Read-only; also available on cameras without cooling. None if the
        camera does not report it. The setpoint is :attr:`temperature_setpoint_c`.
        """
        return self._backend.get_temperature_c()

    @property
    def temperature_setpoint_c(self) -> float | None:
        """float | None: Temperature setpoint of the cooling in degrees Celsius (addition).

        Reading returns None while the cooling is off (or there is none).
        Writing clamps to :attr:`range_temperature_setpoint_c` and switches the
        cooling on; ``None`` switches it off. The sensor then takes a while to
        get there, see :attr:`temperature_c` and :attr:`is_temperature_reached`.
        Not settable: warning, no change.
        """
        return self._backend.get_temperature_setpoint_c()

    @temperature_setpoint_c.setter
    def temperature_setpoint_c(self, value: float | None) -> None:
        self._require_open()
        if value is not None and not _is_real(value):
            raise TypeError(f"temperature_setpoint_c must be a number or None, got {type(value).__name__}")
        if value is not None and not math.isfinite(value):
            raise ValueError(f"temperature_setpoint_c must be finite, got {value}")
        if not self.can_set_temperature:
            self._log.warning("temperature_setpoint_c cannot be set on this camera - ignored")
            return
        if value is None:
            if self._backend.disable_cooling():
                self._log.info("Cooling: off")
            else:
                self._log.warning("The cooling cannot be switched off on this camera - ignored")
            return
        v = self._clamp("temperature_setpoint_c", float(value), self.range_temperature_setpoint_c, "degC")
        if not self._backend.set_temperature_setpoint_c(v):
            raise RuntimeError("the camera refused the temperature setpoint (see log)")
        self._report_applied("temperature_setpoint_c", v, self._backend.get_temperature_setpoint_c(), "degC")

    @property
    def is_temperature_reached(self) -> bool | None:
        """bool | None: Whether the sensor has reached :attr:`temperature_setpoint_c` (addition).

        None if there is no setpoint to reach: the camera has no cooling, the
        cooling is off, or the camera cannot tell.
        """
        reached = self._backend.temperature_reached()
        return None if reached is None else bool(reached)

    @property
    def keep_cooling_on_close(self) -> bool | None:
        """bool | None: Whether the cooling stays on when the camera is closed (addition).

        False (default): :meth:`close` switches the cooling off before it
        releases the camera. True: it is left as it is, e.g. to open the camera
        again soon without waiting for the temperature; what the camera does
        then is up to its firmware. Also applies when the application ends
        without closing the camera, but not once the camera is lost (unplugged).
        Reading returns None on a camera without cooling, see
        :attr:`can_set_temperature`; writing there: warning, no change.
        """
        if not self.can_set_temperature:
            return None
        return bool(self._backend.keep_cooling_on_close())

    @keep_cooling_on_close.setter
    def keep_cooling_on_close(self, value: bool) -> None:
        self._require_open()
        if not isinstance(value, bool):
            raise TypeError(f"keep_cooling_on_close must be a bool, got {type(value).__name__}")
        if not self.can_set_temperature:
            self._log.warning("keep_cooling_on_close cannot be set on this camera, it has no cooling - ignored")
            return
        if not self._backend.set_keep_cooling_on_close(value):
            raise RuntimeError("the camera process refused keep_cooling_on_close (see log)")
        self._log.info(f"Cooling on close: {'stays as it is' if value else 'switched off'}")

    @property
    def binning(self) -> int:
        """int: Symmetric hardware binning factor (1, 2 or 4).

        Writing snaps to the nearest value of :attr:`range_binning`; ``None``
        means 1. A change while recording restarts the acquisition (new session
        file). Not settable: warning, no change.
        """
        b = self._backend.get_binning()
        return 1 if b is None else int(b)

    @binning.setter
    def binning(self, value: int | None) -> None:
        self._require_open()
        if value is None:
            value = 1
        if not _is_int(value):
            raise TypeError(f"binning must be an int or None, got {type(value).__name__}")
        if value < 1:
            raise ValueError(f"binning must be >= 1, got {value}")
        if not self.can_set_binning:
            if value != self.binning:
                self._log.warning("binning cannot be set on this camera - ignored")
            return
        allowed = self.range_binning
        target = min(allowed, key=lambda b: (abs(b - value), b))
        if target != value:
            self._log.info(f"binning {value} is not supported, using {target} (allowed: {allowed})")
        if not self._backend.set_binning(target):
            raise RuntimeError("the camera refused the binning (see log)")

    @property
    def trigger(self) -> None:
        """None: Placeholder; the camera always runs in free-run mode for now.

        Writing anything other than ``None`` logs an error and changes nothing.
        """
        return None

    @trigger.setter
    def trigger(self, value: Any) -> None:
        self._require_open()
        if value is not None:
            self._log.error(f"trigger={value!r} is not supported yet - the camera stays in free-run mode")

    @property
    def roi(self) -> Roi | None:
        """tuple[int, int, int, int] | None: (x, y, width, height) in unbinned sensor pixels.

        ``None`` means the complete sensor. Writing clamps the region to the
        sensor and snaps it to the camera's grid; a change while recording
        restarts the acquisition (new session file). Not settable: warning.
        """
        r = self._backend.get_roi()
        if r is None:
            return None
        roi = (int(r[0]), int(r[1]), int(r[2]), int(r[3]))
        if roi == (0, 0, self._pixel_count[0], self._pixel_count[1]):
            return None
        return roi

    @roi.setter
    def roi(self, value: Roi | None) -> None:
        self._require_open()
        rect: Roi | None = None
        if value is not None:
            if not isinstance(value, (tuple, list)) or len(value) != 4 or not all(_is_int(v) for v in value):
                raise TypeError("roi must be None or a tuple (x, y, width, height) of 4 ints")
            x, y, w, h = (int(v) for v in value)
            if x < 0 or y < 0 or w <= 0 or h <= 0:
                raise ValueError(f"roi needs x, y >= 0 and width, height > 0, got {tuple(value)}")
            rect = (x, y, w, h)
        if not self.can_set_roi:
            self._log.warning("roi cannot be set on this camera - ignored")
            return
        if rect is None:
            ok = self._backend.reset_roi()
        else:
            x, y, w, h = rect
            px, py = self._pixel_count
            cx, cy = min(x, px - 1), min(y, py - 1)
            cw, ch = min(w, px - cx), min(h, py - cy)
            if (cx, cy, cw, ch) != (x, y, w, h):
                self._log.info(f"roi {(x, y, w, h)} exceeds the {px}x{py} sensor, clamped to {(cx, cy, cw, ch)}")
            ok = self._backend.set_roi(cx, cy, cw, ch)
            applied = self._backend.get_roi()
            if ok and applied is not None and tuple(applied) != (cx, cy, cw, ch):
                self._log.info(f"roi: camera applied {tuple(int(v) for v in applied)} (its pixel grid)")
        if not ok:
            raise RuntimeError("the camera refused the ROI (see log)")

    @property
    def store_image_data(self) -> bool:
        """bool: Whether every image is also written to disk (in ``image_file_path``).

        Can be switched at any time. While recording, ``True`` opens a new
        ``.uc2rb`` file that holds the images from the next one on, and ``False``
        writes the images up to now and closes it - the acquisition, the buffer
        and the image sequence carry on without a restart. Otherwise the value
        applies from the next start(). Switching on checks the disk like the
        initialisation (OSError if it fails; the value then stays False).
        """
        return self._store_image_data

    @store_image_data.setter
    def store_image_data(self, value: bool) -> None:
        self._require_open()
        if not isinstance(value, bool):
            raise TypeError(f"store_image_data must be a bool, got {type(value).__name__}")
        if value == self._store_image_data:
            return
        recording = self.is_recording
        if not value:
            path = self.recording_file
            self._store_image_data = False
            if not recording:
                self._log.info("Recording to disk: off")
                return
            self._backend.set_storage_path("")
            saved, dropped, _ = self._backend.stream_stats()
            self._log.info(f"Recording to disk stopped: {path} ({saved} images saved, {dropped} dropped)")
            return

        self._check_disk(log_disk_estimate=True)
        if recording and not self._backend.set_storage_path(str(self._image_file_path)):
            _logging.flush()
            message = "recording to disk could not be started (see the log for the reason)"
            self._log.error(message)
            raise RuntimeError(message)
        self._store_image_data = True
        if recording:
            self._log.info(f"Recording to disk started: {self.recording_file}")
        else:
            self._log.info(f"Recording to disk: on from the next start(), in {self._image_file_path}")

    # ---------------------------------------------------------------- methods

    def get_last_image(self) -> ImgData | None:
        """Return the most recently recorded image.

        Returns:
            ImgData | None: Zero-copy image, or None if no image has been
            recorded yet.
        """
        return _read_latest(self._backend)

    def wait_for_image(self, timeout_s: float, newer_than: ImgData | None = None) -> ImgData | None:
        """Wait for an image newer than ``newer_than`` and return the newest one.

        Newer means a later image of the same session, or any image of a later
        session (``sequence`` starts at 0 in every session). The wait runs
        without the GIL. If the acquisition is restarted meanwhile (``roi``,
        ``binning``, ``start()`` from another thread), the wait goes on in the
        new session; the image then may have a different shape.

        Args:
            timeout_s: Longest wait in seconds; 0 only checks.
            newer_than: An image read from this camera, or None for the next
                image completed after the call.

        Returns:
            ImgData | None: Zero-copy image (see :meth:`ImgData.is_valid`).
            None after ``timeout_s`` - or at once when no new image can come:
            the camera is stopped (or never started), or it is stopped, closed
            or loses its camera process during the wait.

        Raises:
            RuntimeError: The camera is closed or its camera process has ended.
            TypeError: ``timeout_s`` is not a number, ``newer_than`` not an ImgData.
            ValueError: ``timeout_s`` is negative, not finite or above
                :data:`MAX_WAIT_MS`; ``newer_than`` was not read from a camera.
        """
        self._require_open()
        if not _is_real(timeout_s):
            raise TypeError(f"timeout_s must be a number, got {type(timeout_s).__name__}")
        if not math.isfinite(timeout_s) or timeout_s < 0:
            raise ValueError(f"timeout_s must be finite and >= 0, got {timeout_s}")
        timeout_ms = math.ceil(float(timeout_s) * 1000.0)
        if timeout_ms > MAX_WAIT_MS:
            raise ValueError(f"timeout_s must be at most {MAX_WAIT_MS / 1000:.0f} s, got {timeout_s}")
        if newer_than is not None:
            if not isinstance(newer_than, ImgData):
                raise TypeError(f"newer_than must be an ImgData or None, got {type(newer_than).__name__}")
            if newer_than._handle is None:
                raise ValueError("newer_than must be an image read from the camera, not a constructed ImgData")
        mark = None if newer_than is None else newer_than._mark()
        return _wait_newer(self._backend, mark, timeout_ms)

    def set_image_callback(
        self, callback: Callable[[ImgData], Any] | None, max_rate_hz: float | None = None
    ) -> None:
        """Have ``callback(img)`` called for every new image; ``None`` removes it.

        One callback per camera; setting one replaces the previous one (logged,
        INFO). The callback gets the images completed after it was set - set
        before ``start()``, the first image of the session, too. It runs on a
        thread of its own, never on a camera thread: hand
        work over to your GUI thread or event loop from there (Qt signal,
        ``loop.call_soon_threadsafe``). The newest image wins: a callback that
        is slower than the camera gets the newest image each time, gaps show in
        ``ImgData.sequence``. Under ``start(full_policy="wait")``, the default,
        the image stays protected until the callback returns: one that takes
        longer than a round of the buffer holds the camera back. The callback
        survives ``stop()``/``start()`` and restarts; while the camera is
        stopped, its thread sleeps. ``close()`` removes it.

        When this method (or ``close()``) returns, no further call of the old
        callback begins; a running call is waited for, unless this method is
        called from the callback itself. An exception in the callback is
        logged (ERROR, the first one with traceback, further ones counted) and
        does not stop the calls.

        Args:
            callback: Called with one ``ImgData``; or None.
            max_rate_hz: At most this many calls per second (e.g. for a live
                view); None: as often as images come.

        Raises:
            TypeError: ``callback`` is not callable, ``max_rate_hz`` not a number.
            ValueError: ``max_rate_hz`` is not positive and finite.
            RuntimeError: The camera is closed (only when setting a callback).
        """
        if callback is not None and not callable(callback):
            raise TypeError(f"callback must be callable or None, got {type(callback).__name__}")
        if max_rate_hz is not None:
            if not _is_real(max_rate_hz):
                raise TypeError(f"max_rate_hz must be a number or None, got {type(max_rate_hz).__name__}")
            if not math.isfinite(max_rate_hz) or max_rate_hz <= 0:
                raise ValueError(f"max_rate_hz must be positive and finite, got {max_rate_hz}")
        with self._image_callback_lock:
            if callback is None:
                dispatcher = self._image_callback
            else:
                self._require_open()
                if self._image_callback is None:
                    backend = self._backend
                    self._image_callback = _callback.ImageDispatcher(
                        partial(_wait_newer, backend), partial(_read_latest, backend),
                        lambda: bool(backend.is_running), self._log,
                    )
                dispatcher = self._image_callback
        if dispatcher is not None:
            dispatcher.set(callback, max_rate_hz)

    def get_image(self, index: int) -> ImgData:
        """Return the image held by buffer slot ``index``.

        Slots are filled cyclically (``slot = sequence % buffer_size``), so the
        slot order is not the time order - use ``ImgData.sequence`` for that.

        Args:
            index: Buffer slot, ``0 <= index < buffer_size``.

        Returns:
            ImgData: Zero-copy image of that slot.

        Raises:
            TypeError: ``index`` is not an int.
            IndexError: ``index`` is out of range.
            LookupError: The slot does not hold a completely recorded image.
        """
        if not _is_int(index):
            raise TypeError(f"index must be an int, got {type(index).__name__}")
        if not 0 <= index < self._buffer_size:
            raise IndexError(f"buffer index {index} out of range [0, {self._buffer_size})")
        handle = self._backend.read_slot(int(index))
        if handle is None:
            raise LookupError(f"buffer slot {index} holds no completely recorded image")
        return ImgData._from_handle(handle)

    def get_image_info(self) -> ImgMetaData | None:
        """Return the metadata of the current (or last) recording session.

        Returns:
            ImgMetaData | None: Session header, or None before the first start().
        """
        return ImgMetaData._from_dict(self._backend.session_header())

    def _session_comment(self) -> str:
        info = {
            "vendor": self.VENDOR,
            "model": self.model,
            "serial": self.serial,
            "connection_type": self.connection_type,
            "index": self.index,
            "pixel_format": self.pixel_format,
            "polarization_angles_deg": self.polarization_angles_deg,
            "exposure_time_ms": self.exposure_time_ms,
            "gain_db": self.gain_db,
            "frame_rate_per_sec": self.frame_rate_per_sec,
            "temperature_c": self.temperature_c,
            "temperature_setpoint_c": self.temperature_setpoint_c,
            "binning": self.binning,
            "roi": self.roi,
            "pixel_count": self._pixel_count,
            "pixel_pitch_um": self.pixel_pitch_um,
            "pixel_size_um": self.pixel_size_um,
        }
        return json.dumps(info)

    def start(
        self,
        write_stats: bool = False,
        full_policy: Literal["wait", "overwrite"] = "wait",
        wait_timeout_ms: int = 1000,
    ) -> None:
        """Start acquiring images into the buffer (and to disk if enabled).

        Each start opens a new recording session (a new ``.uc2rb`` file). Does
        nothing if already recording. All settings apply to every file of this
        acquisition, also after a restart for ``roi``/``binning`` and when
        ``store_image_data`` is switched on later.

        Args:
            write_stats: Time how long writing each image to disk takes. When a
                recording file is closed, its ``.json`` sidecar then gets a
                ``"writeStats"`` block (mean, std, min, max per image, and the
                final fsync). Without ``store_image_data`` nothing is written,
                so nothing is timed.
            full_policy: What the camera does when the buffer slot it would
                write next still holds an image that is not done with:

                - ``"wait"`` (default): wait until the disk writer has saved the
                  image and no :class:`ImgData` holds that slot any more, for at
                  most ``wait_timeout_ms``; after that it is overwritten anyway,
                  with a WARNING in the log. Images are then lost at the camera
                  (the device drops them while it waits, logged as a WARNING),
                  not from the file.
                - ``"overwrite"``: never wait; the oldest image is overwritten. A
                  disk writer that falls behind then loses images from the file,
                  and an :class:`ImgData` you still hold can become invalid
                  (:meth:`ImgData.is_valid`).

                Under ``"wait"`` every :class:`ImgData` you keep holds the camera
                back once it comes round to that slot again: one forgotten
                ``img`` variable (e.g. in a notebook) costs ``wait_timeout_ms``
                per round of the buffer. A view of it (``img.data``, a slice)
                holds the slot, too. Keep images with ``img.data.copy()``, or
                use ``"overwrite"``. The image callback holds
                its image until it returns. Without ``store_image_data`` only the
                held images are protected. ``stop()`` can take up to
                ``wait_timeout_ms`` longer.
            wait_timeout_ms: Longest wait per image under ``"wait"``, from 1 to
                10000 ms. Ignored under ``"overwrite"``.

        Raises:
            RuntimeError: The camera is closed or could not be started.
            TypeError: ``write_stats`` is not a bool, ``full_policy`` not a
                str or ``wait_timeout_ms`` not an int.
            ValueError: ``full_policy`` is neither ``"wait"`` nor
                ``"overwrite"``, or ``wait_timeout_ms`` is out of range.
            MemoryError, OSError: See the buffer and disk checks.
        """
        self._require_open()
        if not isinstance(write_stats, bool):
            raise TypeError(f"write_stats must be a bool, got {type(write_stats).__name__}")
        if not isinstance(full_policy, str):
            raise TypeError(f"full_policy must be a str, got {type(full_policy).__name__}")
        if full_policy not in FULL_POLICIES:
            raise ValueError(f"full_policy must be one of {FULL_POLICIES}, got {full_policy!r}")
        if not isinstance(wait_timeout_ms, int) or isinstance(wait_timeout_ms, bool):
            raise TypeError(f"wait_timeout_ms must be an int, got {type(wait_timeout_ms).__name__}")
        if not 1 <= wait_timeout_ms <= MAX_FULL_WAIT_MS:
            raise ValueError(f"wait_timeout_ms must be in 1..{MAX_FULL_WAIT_MS}, got {wait_timeout_ms}")
        if self.is_recording:
            self._log.debug("start(): already recording")
            return
        self._check_resources(log_disk_estimate=False)
        storage = str(self._image_file_path) if self._store_image_data else ""
        self._backend.set_buffer_config(
            self._buffer_size, storage, self._session_comment(), write_stats, full_policy, wait_timeout_ms
        )
        if not self._backend.start():
            _logging.flush()
            message = "acquisition could not be started (see the log for the reason)"
            self._log.error(message)
            raise RuntimeError(message)
        if self._image_callback is not None:
            self._image_callback.session_changed()   # its thread sleeps while the camera is stopped

    def stop(self) -> None:
        """Stop acquiring. Recorded images stay readable until the next start()."""
        if self._closed:
            return
        self._backend.stop()

    def close(self) -> None:
        """Stop and release the camera. Images already read stay valid."""
        if self._closed:
            return
        dispatcher = self._image_callback
        if dispatcher is not None:   # no new callback call from here on; a running one finishes
            dispatcher.close()
        if self._debug_window is not None:   # before the backend: the window thread reads from it
            self._debug_window.close()
            self._debug_window = None
        self._backend.close()        # also ends the dispatcher's wait for an image
        if dispatcher is not None:
            dispatcher.join()        # not from the callback itself
        self._closed = True
        _logging.flush()   # the core's shutdown messages first, then ours
        self._forget_log_source()
        self._log.info(f"Camera closed: {self.VENDOR} {self.serial}")
        if _logging.active_logger() is self._log:
            _logging.set_active_logger(None)

    def __enter__(self) -> Self:
        return self

    def __exit__(
        self, exc_type: type[BaseException] | None, exc: BaseException | None, tb: TracebackType | None
    ) -> None:
        self.close()

    def __repr__(self) -> str:
        state = "closed" if self._closed else ("recording" if self.is_recording else "idle")
        return f"<{type(self).__name__} {self.VENDOR} {self._backend.model} SN={self._backend.serial} {state}>"


def create_camera(
    vendor: str | None = None,
    connection_type: str | None = None,
    serial: str | None = None,
    index: int | None = None,
    buffer_size: int | None = None,
    start_on_init: bool = False,
    image_file_path: PathLike | None = None,
    store_image_data: bool = True,
    logger: Any = None,
    debug_window: bool = False,
    separate_process: bool | None = None,
    **vendor_options: Any,
) -> Camera:
    """Open a camera and return it as a :class:`Camera`.

    Args:
        vendor: ``"Daheng"``, ``"HikRobot"``, ``"Simulated"``, ``"ToupTek"`` or ``"V4L2"``
            (USB webcam; case-insensitive); None -> ``defaults.VENDOR``.
        connection_type: ``"USB3"``, ``"GigE"``, ``"USB2"`` (V4L2, ToupTek) or None (any).
        serial: Serial number of the camera to open. Not together with ``index``.
        index: Index among the cameras of ``connection_type``. Without serial and
            index the first available camera is opened.
        buffer_size: Number of images in the ring buffer (>= 2);
            None -> ``defaults.BUFFER_SIZE``.
        start_on_init: Start recording right away.
        image_file_path: Directory for the ``.uc2rb`` files;
            None -> ``defaults.IMAGE_FILE_PATH``.
        store_image_data: Write every image to disk (in ``image_file_path``);
            switchable later, also while recording (:attr:`Camera.store_image_data`).
        logger: Object with ``error``, ``warning``, ``info``, ``debug``
            methods; None -> ``logging.getLogger("uc2_cam_py")``.
        debug_window: Show the newest image in a window until the camera is
            closed - the only way to open one. Without X11 an error is logged
            and the camera works without the window.
        separate_process: Run the camera - device, acquisition and recording
            to disk - in a process of its own (Linux), so several cameras are
            spread over the CPU cores without further ado and a crashing camera
            SDK cannot take this process down. Images are still read zero-copy
            (shared memory). False runs it in this process (e.g. for a debugger),
            which HikRobot, Daheng and ToupTek refuse with a ValueError: their SDKs
            are never loaded here. None -> ``defaults.SEPARATE_PROCESS`` (True).
        **vendor_options: Vendor-specific extras (Daheng: ``polarization``,
            ``pixel_format``, ``link_throughput_mb_per_s``; ToupTek: ``pixel_format``;
            Simulated: ``pixel_format``,
            ``sensor_width``, ``sensor_height``, ``frame_rate``; V4L2: ``device``,
            ``pixel_format``, ``width``, ``height``, ``frame_rate``).

    Returns:
        Camera: The opened camera.

    Raises:
        TypeError, ValueError: Invalid arguments.
        IndexError: ``index`` beyond the connected cameras.
        RuntimeError: No matching camera, or it cannot be opened.
        MemoryError, OSError: Buffer or disk checks failed.
    """
    vendor = defaults.VENDOR if vendor is None else vendor
    if not isinstance(vendor, str):
        raise TypeError("vendor must be a str")
    cls = _VENDORS.get(vendor.lower())
    if cls is None:
        raise ValueError(f"unknown vendor {vendor!r}; available: {', '.join(vendors())}")

    if connection_type is not None:
        if not isinstance(connection_type, str):
            raise TypeError("connection_type must be a str or None")
        canonical = {c.lower(): c for c in CONNECTION_TYPES}.get(connection_type.lower())
        if canonical is None:
            raise ValueError(f"connection_type must be one of {CONNECTION_TYPES} or None, got {connection_type!r}")
        connection_type = canonical

    if serial is not None and (not isinstance(serial, str) or not serial):
        raise ValueError("serial must be a non-empty str or None")
    if index is not None:
        if not _is_int(index):
            raise TypeError("index must be an int or None")
        if index < 0:
            raise ValueError(f"index must be >= 0, got {index}")
    if serial is not None and index is not None:
        raise ValueError("give either serial or index, not both")

    buffer_size = defaults.BUFFER_SIZE if buffer_size is None else buffer_size
    separate_process = defaults.SEPARATE_PROCESS if separate_process is None else separate_process
    if not _is_int(buffer_size):
        raise TypeError("buffer_size must be an int")
    if buffer_size < 2:
        raise ValueError(f"buffer_size must be >= 2, got {buffer_size}")
    for name, flag in (
        ("start_on_init", start_on_init),
        ("store_image_data", store_image_data),
        ("debug_window", debug_window),
        ("separate_process", separate_process),
    ):
        if not isinstance(flag, bool):
            raise TypeError(f"{name} must be a bool")
    if image_file_path is not None and not isinstance(image_file_path, (str, os.PathLike)):
        raise TypeError("image_file_path must be a str, a path or None")

    adapter = _logging.package_logger() if logger is None else _logging.LoggerAdapter(logger)
    _logging.set_active_logger(adapter)
    try:
        backend = cls._create_backend(
            connection_type, serial, index, separate_process=separate_process, **vendor_options
        )
    except Exception as exc:
        _logging.flush()
        adapter.error(f"Opening a {cls.VENDOR} camera failed: {exc}")
        raise
    return cls(
        backend,
        buffer_size=int(buffer_size),
        start_on_init=start_on_init,
        image_file_path=image_file_path,
        store_image_data=store_image_data,
        logger=adapter,
        debug_window=debug_window,
    )
