"""Shared fixtures for the uc2_cam_py test suite.

Most interface tests run through the ``camera`` fixture: the simulated camera
in its own process (the default) and in this process (``separate_process=False``),
once more as a polarization camera with four channels, a HikRobot, a Daheng and a
ToupTek camera in their own process (Daheng also with the raw mosaic), and a V4L2 webcam
in both, only with a connected camera (marked ``hardware``, the webcam also
``v4l2``; skipped otherwise). The webcam is ``UC2_V4L2_DEVICE``, else the first one found. Run:

    uv run pytest -m "not hardware"          # everything without a camera
    uv run pytest -m hardware                # the same checks on a real camera
    uv run pytest -m v4l2                    # only the webcam
    UC2_DISPLAY_SECONDS=30 uv run pytest -m display    # live view, longer
"""

from __future__ import annotations

import os
import platform
import threading
import time
from collections.abc import Iterator
from pathlib import Path

import pytest

import uc2_cam_py
from uc2_cam_py import _logging
from uc2_cam_py._preview import display_available

#: Small, fast simulated camera used by most tests.
SIM_OPTIONS = dict(sensor_width=400, sensor_height=200, frame_rate=100.0)
BUFFER = 8

#: Daheng's libraries for ARM are linked for memory pages of 4 KB. The kernel of a
#: Raspberry Pi 5 uses 16 KB by default, where no process can load them
#: (Docs/ARM_Checkliste.md).
DAHENG_LOADS = platform.machine() != "aarch64" or os.sysconf("SC_PAGE_SIZE") == 4096


class RecordingLogger:
    """Logger-like object (deliberately not a logging.Logger) that records calls."""

    def __init__(self) -> None:
        self.records: list[tuple[str, str]] = []
        self._lock = threading.Lock()

    def _add(self, level: str, message: str) -> None:
        with self._lock:
            self.records.append((level, str(message)))

    def error(self, message: str) -> None:
        self._add("ERROR", message)

    def warning(self, message: str) -> None:
        self._add("WARNING", message)

    def info(self, message: str) -> None:
        self._add("INFO", message)

    def debug(self, message: str) -> None:
        self._add("DEBUG", message)

    def messages(self, level: str | None = None) -> list[str]:
        """Messages so far (C++ messages included: the forwarder is flushed first)."""
        _logging.flush()
        with self._lock:
            return [m for lv, m in self.records if level is None or lv == level]

    def has(self, level: str, text: str) -> bool:
        return any(text in m for m in self.messages(level))

    def clear(self) -> None:
        _logging.flush()
        with self._lock:
            self.records.clear()


def hik_cameras() -> list[uc2_cam_py.CameraInfo]:
    """The connected HikRobot cameras, in the order of ``create_camera(index=...)``."""
    return [c for c in uc2_cam_py.list_cameras() if c.vendor == "HikRobot"]


def hik_camera_connected() -> bool:
    return bool(hik_cameras())


def daheng_cameras() -> list[uc2_cam_py.CameraInfo]:
    """The connected Daheng cameras, in the order of ``create_camera(index=...)``."""
    return [c for c in uc2_cam_py.list_cameras() if c.vendor == "Daheng"]


def touptek_cameras() -> list[uc2_cam_py.CameraInfo]:
    """The connected ToupTek cameras, in the order of ``create_camera(index=...)``."""
    return [c for c in uc2_cam_py.list_cameras() if c.vendor == "ToupTek"]


def channels_of(camera: uc2_cam_py.Camera) -> int:
    """Samples per pixel of the camera's images: 2 for raw YUV 4:2:2, 3 for RGB/BGR, 4 for the
    channels of a polarization camera, else 1."""
    fmt = camera.pixel_format
    if fmt.startswith("PolarMono"):
        return 4
    return 2 if fmt.startswith("YUV422") else 3 if fmt in ("RGB8", "BGR8") else 1


def v4l2_test_device() -> str | None:
    """The webcam the V4L2 tests use: ``UC2_V4L2_DEVICE``, else the first one found; None without."""
    env = os.environ.get("UC2_V4L2_DEVICE")
    if env:
        return env
    found = uc2_cam_py._hik.list_v4l2_devices()
    return found[0].path if found else None


def wait_for_frames(cam: uc2_cam_py.Camera, n: int, timeout: float = 5.0) -> None:
    """Block until the current session holds at least ``n`` frames."""
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        img = cam.get_last_image()
        if img is not None and img.sequence + 1 >= n:
            return
        time.sleep(0.005)
    raise TimeoutError(f"no {n} frames within {timeout} s")


def display_ready() -> bool:
    return display_available() and bool(os.environ.get("DISPLAY") or os.environ.get("WAYLAND_DISPLAY"))


def pytest_collection_modifyitems(config: pytest.Config, items: list[pytest.Item]) -> None:
    if display_ready():
        return
    skip = pytest.mark.skip(reason="no display (DISPLAY/WAYLAND_DISPLAY) or no X11 build")
    for item in items:
        if "display" in item.keywords:
            item.add_marker(skip)


@pytest.fixture
def rec_logger() -> RecordingLogger:
    return RecordingLogger()


@pytest.fixture
def recording_dir(tmp_path: Path) -> Path:
    return tmp_path / "recordings"


def _open(vendor: str, logger: RecordingLogger, recording_dir: Path, **kwargs) -> uc2_cam_py.Camera:
    options = dict(SIM_OPTIONS) if vendor == "Simulated" else {}
    options.update(kwargs)
    options.setdefault("buffer_size", BUFFER)
    options.setdefault("store_image_data", False)
    options.setdefault("image_file_path", recording_dir)
    return uc2_cam_py.create_camera(vendor=vendor, logger=logger, **options)


def _open_daheng(logger: RecordingLogger, recording_dir: Path, start_on_init: bool = False,
                 **kwargs) -> uc2_cam_py.Camera:
    """Open a Daheng camera and give it defined settings: it keeps those of the test before."""
    found = daheng_cameras()
    if not found:
        pytest.skip("no Daheng camera connected")
    if "polarization" in kwargs and not any(c.model.endswith("POL") for c in found):
        pytest.skip("no Daheng polarization camera connected")
    return _with_defined_settings(_open("Daheng", logger, recording_dir, **kwargs), logger, start_on_init)


def _open_touptek(logger: RecordingLogger, recording_dir: Path, start_on_init: bool = False,
                  **kwargs) -> uc2_cam_py.Camera:
    if not touptek_cameras():
        pytest.skip("no ToupTek camera connected")
    return _with_defined_settings(_open("ToupTek", logger, recording_dir, **kwargs), logger, start_on_init)


def _with_defined_settings(cam: uc2_cam_py.Camera, logger: RecordingLogger, start: bool) -> uc2_cam_py.Camera:
    cam.roi = None
    if cam.can_set_binning:
        cam.binning = 1
    cam.exposure_time_ms = 5.0
    cam.gain_db = 0.0
    if cam.can_set_frame_rate:
        cam.frame_rate_per_sec = None
    logger.clear()
    if start:
        cam.start()
    return cam


@pytest.fixture
def open_camera(rec_logger: RecordingLogger, recording_dir: Path):
    """Factory ``open_camera(vendor="Simulated", **create_camera_kwargs)``; closes all at the end."""
    opened: list[uc2_cam_py.Camera] = []

    def factory(vendor: str = "Simulated", **kwargs) -> uc2_cam_py.Camera:
        if vendor == "HikRobot" and not hik_camera_connected():
            pytest.skip("no HikRobot camera connected")
        if vendor in ("Daheng", "ToupTek"):
            opener = _open_daheng if vendor == "Daheng" else _open_touptek
            cam = opener(rec_logger, recording_dir, **kwargs)
            opened.append(cam)
            return cam
        if vendor == "V4L2" and "device" not in kwargs and "serial" not in kwargs and "index" not in kwargs:
            device = v4l2_test_device()
            if device is None:
                pytest.skip("no V4L2 camera (USB webcam) connected")
            kwargs["device"] = device
        cam = _open(vendor, rec_logger, recording_dir, **kwargs)
        opened.append(cam)
        return cam

    yield factory
    for cam in opened:
        cam.close()


@pytest.fixture
def sim_camera(open_camera) -> uc2_cam_py.Camera:
    return open_camera("Simulated")


@pytest.fixture(
    params=[
        pytest.param(("Simulated", {}), id="Simulated"),
        pytest.param(("Simulated", {"separate_process": False}), id="Simulated-in-process"),
        pytest.param(("Simulated", {"pixel_format": "PolarMono8"}), id="Simulated-polarization"),
        pytest.param(("HikRobot", {}), id="HikRobot", marks=pytest.mark.hardware),
        pytest.param(("Daheng", {}), id="Daheng", marks=pytest.mark.hardware),
        pytest.param(("Daheng", {"polarization": "mosaic"}), id="Daheng-mosaic", marks=pytest.mark.hardware),
        pytest.param(("ToupTek", {}), id="ToupTek", marks=pytest.mark.hardware),
        pytest.param(("V4L2", {}), id="V4L2", marks=[pytest.mark.hardware, pytest.mark.v4l2]),
        pytest.param(("V4L2", {"separate_process": False}), id="V4L2-in-process",
                     marks=[pytest.mark.hardware, pytest.mark.v4l2]),
    ]
)
def camera(request, open_camera) -> Iterator[uc2_cam_py.Camera]:
    """The interface tests' camera, see the top of this file."""
    vendor, options = request.param
    yield open_camera(vendor, **options)
