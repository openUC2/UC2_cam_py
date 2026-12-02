"""The "V4L2" vendor: USB webcams through the kernel's V4L2 interface, images stored raw.

The checks of the options run without a camera. The ``v4l2`` tests (also marked
``hardware``) need a webcam: ``UC2_V4L2_DEVICE``, else the first one found.
"""

from __future__ import annotations

import time
from pathlib import Path

import numpy as np
import pytest
import tifffile

import uc2_cam_py
from uc2_cam_py import exporter

from conftest import v4l2_test_device, wait_for_frames

needs_v4l2 = pytest.mark.skipif(not uc2_cam_py._hik.HAVE_V4L2, reason="built without V4L2")


# ------------------------------------------------------------- without a camera

@needs_v4l2
def test_v4l2_is_a_vendor_and_its_cameras_carry_their_device() -> None:
    assert "V4L2" in uc2_cam_py.vendors()
    webcams = [c for c in uc2_cam_py.list_cameras() if c.vendor == "V4L2"]
    assert [c.device for c in webcams] == [d.path for d in uc2_cam_py._hik.list_v4l2_devices()]
    assert all(c.device and c.connection_type in ("USB3", "USB2") for c in webcams)
    # The other vendors have no device path.
    assert all(c.device is None for c in uc2_cam_py.list_cameras() if c.vendor != "V4L2")


def test_without_v4l2_the_vendor_is_missing_and_says_why(monkeypatch, rec_logger) -> None:
    """A build without linux/videodev2.h (pretended here, so it runs in every build)."""
    monkeypatch.setattr(uc2_cam_py._hik, "HAVE_V4L2", False)
    assert "V4L2" not in uc2_cam_py.vendors()
    assert not [c for c in uc2_cam_py.list_cameras() if c.vendor == "V4L2"]
    with pytest.raises(RuntimeError, match=r"built without linux/videodev2\.h"):
        uc2_cam_py.create_camera(vendor="V4L2", store_image_data=False, logger=rec_logger)


@needs_v4l2
@pytest.mark.parametrize(("options", "error", "match"), [
    ({"exposure": 3}, TypeError, "unexpected options"),
    ({"width": True, "height": 480}, TypeError, "width must be an int"),
    ({"device": 5}, TypeError, "device must be a str or a path"),
    ({"frame_rate": "30"}, TypeError, "frame_rate must be a number"),
    ({"width": 640}, ValueError, "width and height together"),
    ({"width": 0, "height": 480}, ValueError, "width must be >= 1"),
    ({"frame_rate": 0}, ValueError, "frame_rate must be > 0"),
    ({"device": ""}, ValueError, "must not be empty"),
    ({"device": "/dev/video0", "serial": "1"}, ValueError, "not several"),
    ({"device": "/dev/video0", "index": 0}, ValueError, "not several"),
])
def test_bad_options_are_refused_before_a_camera_is_touched(options, error, match, rec_logger) -> None:
    with pytest.raises(error, match=match):
        uc2_cam_py.create_camera(vendor="V4L2", store_image_data=False, logger=rec_logger, **options)


@needs_v4l2
@pytest.mark.parametrize("separate_process", [True, False])
def test_a_file_that_is_no_video_device_is_refused(tmp_path, rec_logger, separate_process) -> None:
    fake = tmp_path / "video99"
    fake.write_bytes(b"")
    with pytest.raises(RuntimeError, match="is no V4L2 device"):
        uc2_cam_py.create_camera(vendor="V4L2", device=fake, separate_process=separate_process,
                                 store_image_data=False, logger=rec_logger)
    with pytest.raises(RuntimeError, match="cannot open"):
        uc2_cam_py.create_camera(vendor="V4L2", device=tmp_path / "missing", separate_process=separate_process,
                                 store_image_data=False, logger=rec_logger)


@needs_v4l2
def test_an_index_past_the_cameras_found_is_an_index_error(rec_logger) -> None:
    count = len(uc2_cam_py._hik.list_v4l2_devices())
    with pytest.raises(IndexError, match="out of range"):
        uc2_cam_py.create_camera(vendor="V4L2", index=count + 3, store_image_data=False, logger=rec_logger)


# ------------------------------------------------------------- with a webcam

def _device() -> str:
    device = v4l2_test_device()
    if device is None:
        pytest.skip("no V4L2 camera (USB webcam) connected")
    return device


@pytest.mark.hardware
@pytest.mark.v4l2
@pytest.mark.parametrize("separate_process", [True, False])
def test_raw_images_of_the_webcam(open_camera, separate_process) -> None:
    cam = open_camera("V4L2", device=_device(), separate_process=separate_process)
    assert cam.vendor == "V4L2"
    assert cam.can_set_gain is False and cam.can_set_roi is False and cam.can_set_binning is False
    width, height = cam.image_size
    cam.start()
    wait_for_frames(cam, 5)
    img = cam.get_last_image()
    if cam.pixel_format.startswith("YUV422"):
        assert img.data.shape == (height, width, 2)
        rgba = img.to_rgba(width // 4)
        assert rgba.shape == (round(height / 4), width // 4, 4)
        y = img.data[..., 1 if cam.pixel_format.endswith("UYVY") else 0]
        luma = img.to_rgba(channels=0)
        assert np.array_equal(luma[..., 0], y)
    assert img.data.dtype in (np.uint8, np.uint16)


@pytest.mark.hardware
@pytest.mark.v4l2
def test_the_webcam_opens_by_index_and_by_its_stable_name(open_camera) -> None:
    found = uc2_cam_py._hik.list_v4l2_devices()
    if not found:
        pytest.skip("no V4L2 camera (USB webcam) connected")
    first = found[0]
    by_index = open_camera("V4L2", index=0)
    assert (by_index.model, by_index.index) == (first.model, 0)
    by_index.close()
    by_name = open_camera("V4L2", device=first.path)
    assert by_name.index == 0 and by_name.connection_type == first.connection_type


@pytest.mark.hardware
@pytest.mark.v4l2
def test_a_format_or_size_the_webcam_does_not_offer_is_a_value_error(open_camera) -> None:
    device = _device()
    with pytest.raises(ValueError, match=r"offers no|compressed"):
        open_camera("V4L2", device=device, pixel_format="MJPG")
    with pytest.raises(ValueError, match="not 7x5"):
        open_camera("V4L2", device=device, width=7, height=5)


@pytest.mark.hardware
@pytest.mark.v4l2
def test_the_webcam_exposure_goes_manual_and_back_to_auto(open_camera, rec_logger) -> None:
    cam = open_camera("V4L2", device=_device())
    if not cam.can_set_exposure:
        pytest.skip("the webcam has no exposure control")
    lo, hi = cam.range_exposure_time_ms
    want = min(max(10.0, lo), hi)
    cam.exposure_time_ms = want
    assert cam.exposure_time_ms == pytest.approx(want, abs=0.5)
    cam.exposure_time_ms = None                          # the camera regulates it again
    assert rec_logger.has("INFO", "Exposure time: automatic")


@pytest.mark.hardware
@pytest.mark.v4l2
def test_a_webcam_recording_exports_with_two_channels(open_camera, recording_dir) -> None:
    cam = open_camera("V4L2", device=_device(), store_image_data=True)
    if not cam.pixel_format.startswith("YUV422"):
        pytest.skip(f"the webcam delivers {cam.pixel_format}, not YUV")
    cam.start()
    wait_for_frames(cam, 5)
    cam.stop()
    path = Path(cam.recording_file)
    with exporter.export_as_ome_tiff(path) as tif:
        assert tif.pages[0].shape == (cam.image_size[1], cam.image_size[0], 2)
        assert tif.pages[0].photometric == tifffile.PHOTOMETRIC.MINISBLACK


@pytest.mark.hardware
@pytest.mark.v4l2
def test_under_the_wait_policy_the_webcam_drops_frames_and_says_so(open_camera, rec_logger) -> None:
    """A held image holds the ring back; the webcam's driver then drops frames, which is logged."""
    cam = open_camera("V4L2", device=_device(), buffer_size=4)
    cam.start(full_policy="wait", wait_timeout_ms=300)
    held = cam.wait_for_image(timeout_s=3.0)
    assert held is not None
    time.sleep(1.5)
    del held
    cam.stop()
    assert rec_logger.has("WARNING", "the camera dropped")
