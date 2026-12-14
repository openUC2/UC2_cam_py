"""Shared fixtures for the uc2_cam_py test suite.

Most interface tests run through the ``camera`` fixture: the simulated camera
in its own process (the default) and in this process (``separate_process=False``),
a HikRobot camera in its own process, and a V4L2 webcam in both, only with a
connected camera (marked ``hardware``, the webcam also ``v4l2``; skipped
otherwise). The webcam is ``UC2_V4L2_DEVICE``, else the first one found. Run:

    uv run pytest -m "not hardware"          # everything without a camera
    uv run pytest -m hardware                # the same checks on a real camera
    uv run pytest -m v4l2                    # only the webcam
    UC2_DISPLAY_SECONDS=30 uv run pytest -m display    # live view, longer
"""

from __future__ import annotations

import os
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


def channels_of(camera: uc2_cam_py.Camera) -> int:
    """Samples per pixel of the camera's images: 2 for raw YUV 4:2:2, 3 for RGB/BGR, else 1."""
    fmt = camera.pixel_format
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


@pytest.fixture
def open_camera(rec_logger: RecordingLogger, recording_dir: Path):
    """Factory ``open_camera(vendor="Simulated", **create_camera_kwargs)``; closes all at the end."""
    opened: list[uc2_cam_py.Camera] = []

    def factory(vendor: str = "Simulated", **kwargs) -> uc2_cam_py.Camera:
        if vendor == "HikRobot" and not hik_camera_connected():
            pytest.skip("no HikRobot camera connected")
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
        pytest.param(("Simulated", True), id="Simulated"),
        pytest.param(("Simulated", False), id="Simulated-in-process"),
        pytest.param(("HikRobot", True), id="HikRobot", marks=pytest.mark.hardware),
        pytest.param(("V4L2", True), id="V4L2", marks=[pytest.mark.hardware, pytest.mark.v4l2]),
        pytest.param(("V4L2", False), id="V4L2-in-process", marks=[pytest.mark.hardware, pytest.mark.v4l2]),
    ]
)
def camera(request, open_camera) -> Iterator[uc2_cam_py.Camera]:
    """The interface tests' camera: simulated (own process and this one), HikRobot, a V4L2 webcam (both)."""
    vendor, separate = request.param
    yield open_camera(vendor, separate_process=separate)
