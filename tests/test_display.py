"""Live view of camera images: ``create_camera(..., debug_window=True)``.

The ``display`` tests open the debug window and let it show the newest image for
a few seconds (``UC2_DISPLAY_SECONDS``, default 5). With the simulated camera
the Gaussian spot walks over the sensor in four rows. They are skipped without a
display. ``-m "display and hardware"`` runs the same on a real camera. The other
tests need no display.

    UC2_DISPLAY_SECONDS=30 uv run pytest -m display tests/test_display.py
"""

from __future__ import annotations

import json
import os
import time
import weakref

import numpy as np
import pytest

from uc2_cam_py import ImgData, _preview
from uc2_cam_py._preview import to_display
from uc2_cam_py.camera import _wait_newer

from conftest import hik_camera_connected, wait_for_frames

SECONDS = float(os.environ.get("UC2_DISPLAY_SECONDS", "5"))


def _live_view(cam) -> int:
    """Record for SECONDS while the debug window shows the images; return how many it drew."""
    window = cam._debug_window
    if window is None or not window.opened:
        pytest.skip("debug window could not be opened")
    cam.start()
    wait_for_frames(cam, 1)
    time.sleep(SECONDS)
    cam.stop()
    return window.frames_shown


# ------------------------------------------------------------ without display

def test_to_display_scales_and_fits() -> None:
    img = np.zeros((1200, 1920), np.uint16)
    img[600, 960] = 60000
    out = to_display(img, 960, 600)
    assert out.dtype == np.uint8
    assert out.shape == (600, 960)
    assert out.flags.c_contiguous
    assert out.max() == 255 and out.min() == 0


def test_to_display_accepts_imgdata_rgb_and_flat_images() -> None:
    rgb = np.full((10, 20, 3), 7, np.uint8)
    assert to_display(rgb, 100, 100).shape == (10, 20)
    assert not to_display(rgb, 100, 100).any()           # flat image -> black, no division by 0
    data = ImgData(np.arange(12, dtype=np.uint16).reshape(3, 4, 1), 0, 0, 0, 0, 0)
    assert to_display(data, 100, 100).max() == 255
    with pytest.raises(ValueError):
        to_display(np.zeros(5), 10, 10)


def test_to_display_shows_one_channel_like_a_2d_image() -> None:
    """ImgData.data is (H, W, 1) for mono cameras: the window must show it as before."""
    plane = (np.arange(1200 * 1920, dtype=np.uint32) % 65536).astype(np.uint16).reshape(1200, 1920)
    assert np.array_equal(to_display(plane[..., np.newaxis], 960, 600), to_display(plane, 960, 600))


def test_to_display_shows_the_mean_of_the_polarization_channels() -> None:
    plane = np.tile(np.arange(64, dtype=np.uint16) * 4, (8, 1))
    polar = np.stack([plane, plane + 100, plane, plane + 100], axis=-1)
    assert np.array_equal(to_display(polar, 100, 100), to_display(plane, 100, 100))   # stretched to 0..255


def test_to_display_shows_the_luma_of_raw_yuv() -> None:
    """Raw YUV 4:2:2 is (H, W, 2): the window shows Y, not its mean with the chroma."""
    y = np.tile((np.arange(64) * 3).astype(np.uint8), (8, 1))
    yuyv = np.stack([y, np.full_like(y, 200)], axis=-1)
    assert np.array_equal(to_display(yuyv, 100, 100), to_display(y, 100, 100))

    class Handle:   # a frame of a camera session in UYVY: Y is channel 1
        comment = json.dumps({"pixel_format": "YUV422_8_UYVY"})

    uyvy = ImgData(np.ascontiguousarray(yuyv[..., ::-1]), 0, 0, 0, 0, 0, _handle=Handle())
    assert np.array_equal(to_display(uyvy, 100, 100), to_display(y, 100, 100))


def test_no_debug_window_by_default(open_camera) -> None:
    assert open_camera()._debug_window is None


def test_the_backend_waits_for_new_frames(open_camera) -> None:
    """The call the debug window and the image callback block on until a new frame is in the ring."""
    cam = open_camera()
    backend = cam._backend
    started = time.monotonic()
    assert backend.wait_for_image(None, 5000) is None    # no ring before the first start: at once
    assert time.monotonic() - started < 1.0
    cam.start()
    first = backend.wait_for_image(None, 2000)
    assert first is not None
    following = backend.wait_for_image(first, 2000)      # 100 fps: the next one
    assert following is not None and following.sequence > first.sequence
    cam.stop()
    started = time.monotonic()
    assert backend.wait_for_image(cam.get_last_image()._handle, 5000) is None   # stopped: at once
    assert time.monotonic() - started < 1.0


def test_the_debug_window_lets_go_of_an_image_once_it_is_drawn(open_camera, monkeypatch) -> None:
    """While its thread waits for the next image it holds none: under "wait" that would hold the camera back."""
    drawn = []      # weak references to the images shown
    held = []       # per wait: is the last one still alive?

    class FakeWindow:
        is_valid = True

        def __init__(self, *_args, **_kwargs) -> None: ...

        def show(self, image) -> bool:
            if image is not None:
                drawn.append(weakref.ref(image))
            return True

    monkeypatch.setattr(_preview, "PreviewWindow", FakeWindow)
    monkeypatch.setattr(_preview, "display_available", lambda: True)
    cam = open_camera()
    cam.start()
    wait_for_frames(cam, 1)

    def wait(newer_than, timeout_ms):
        held.append(drawn[-1]() is not None)
        return _wait_newer(cam._backend, newer_than, timeout_ms)

    window = _preview.DebugWindow(cam.get_last_image, wait, "test", cam._log)
    try:
        end = time.monotonic() + 3.0
        while time.monotonic() < end and len(held) < 5:
            time.sleep(0.005)
    finally:
        window.close()
    assert len(held) >= 5
    assert not any(held)


def test_debug_window_without_display_logs_an_error(open_camera, rec_logger, monkeypatch) -> None:
    monkeypatch.delenv("DISPLAY", raising=False)
    monkeypatch.delenv("WAYLAND_DISPLAY", raising=False)
    cam = open_camera(debug_window=True)                  # must not raise
    assert not cam._debug_window.opened
    assert rec_logger.has("ERROR", "debug_window=True")
    cam.start()
    wait_for_frames(cam, 5)                               # the camera works without the window


# ---------------------------------------------------------------- with display

@pytest.mark.display
def test_debug_window_shows_the_simulated_camera(open_camera) -> None:
    cam = open_camera(sensor_width=1920, sensor_height=1200, frame_rate=10.0, debug_window=True)
    window = cam._debug_window
    shown = _live_view(cam)
    assert shown >= min(10, int(SECONDS * 10 * 0.5))
    assert shown >= cam.get_last_image().sequence - 1    # 10 fps is below the draw limit: each frame is drawn
    cam.close()
    assert cam._debug_window is None
    assert not window._thread.is_alive()                 # close() ends the window thread


@pytest.mark.display
def test_debug_window_with_roi_and_binning(open_camera) -> None:
    cam = open_camera(sensor_width=1920, sensor_height=1200, frame_rate=10.0, debug_window=True)
    cam.roi = (192, 150, 1536, 900)
    cam.binning = 2
    assert _live_view(cam) >= min(10, int(SECONDS * 10 * 0.5))
    assert cam.get_last_image().data.shape == (450, 768, 1)


@pytest.mark.display
@pytest.mark.hardware
def test_debug_window_shows_the_hikrobot_camera(open_camera) -> None:
    if not hik_camera_connected():
        pytest.skip("no HikRobot camera connected")
    cam = open_camera("HikRobot", debug_window=True)
    assert _live_view(cam) >= 3


@pytest.mark.display
@pytest.mark.hardware
def test_debug_window_shows_the_daheng_camera(open_camera) -> None:
    cam = open_camera("Daheng", debug_window=True)
    assert _live_view(cam) >= 3


@pytest.mark.display
@pytest.mark.hardware
@pytest.mark.v4l2
def test_debug_window_shows_the_v4l2_webcam(open_camera) -> None:
    cam = open_camera("V4L2", debug_window=True)   # UC2_V4L2_DEVICE, else the first webcam
    assert _live_view(cam) >= 3
