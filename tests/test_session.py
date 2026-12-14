"""Session metadata (get_image_info) and recording to disk."""

from __future__ import annotations

import json
import time
from pathlib import Path

import pytest

import uc2_cam_py
from uc2_cam_py import ImgMetaData, _resources

from conftest import BUFFER, wait_for_frames

SESSION_HEADER_BYTES = 8448
FRAME_HEADER_BYTES = 64
SOFTWARE_VERSION_FIELD = slice(8328, 8360)   # UC2_SessionHeader::softwareVersion (Docs/RingBuff_REF.md)


def test_no_session_info_before_start(camera) -> None:
    assert camera.get_image_info() is None


def test_session_info_describes_the_recording(camera) -> None:
    camera.start()
    wait_for_frames(camera, 1)
    meta = camera.get_image_info()
    assert isinstance(meta, ImgMetaData)
    assert meta.magic == "UC2RB"
    assert meta.header_bytes == SESSION_HEADER_BYTES
    assert (meta.width, meta.height) == camera.image_size
    assert meta.slot_count == BUFFER
    assert camera.serial in meta.camera_id
    assert meta.software_version == uc2_cam_py.__version__
    assert abs(meta.start_wall_ns - time.time_ns()) < 60e9

    settings = json.loads(meta.comment)
    assert settings["serial"] == camera.serial
    assert settings["binning"] == camera.binning
    assert settings["exposure_time_ms"] == camera.exposure_time_ms
    assert "temperature_c" in settings and "temperature_setpoint_c" in settings
    assert settings["temperature_setpoint_c"] == camera.temperature_setpoint_c
    assert "pixel_pitch_um" in settings
    angles = camera.polarization_angles_deg
    assert settings["polarization_angles_deg"] == (None if angles is None else list(angles))

    img = camera.get_last_image()
    assert abs(meta.wall_time_ns(img.time_ns) - time.time_ns()) < 60e9


def test_recording_writes_header_frames_and_sidecar(open_camera, recording_dir) -> None:
    cam = open_camera(store_image_data=True)
    assert cam.recording_file is None
    cam.start()
    wait_for_frames(cam, 10)
    cam.stop()

    path = Path(cam.recording_file)
    assert path.parent == recording_dir
    assert path.suffix == ".uc2rb"
    saved, _dropped, error = cam._backend.stream_stats()
    assert saved > 0 and not error
    meta = cam.get_image_info()
    assert path.stat().st_size == SESSION_HEADER_BYTES + saved * (FRAME_HEADER_BYTES + meta.frame_bytes)
    sidecar = json.loads(path.with_suffix(".json").read_text())
    assert sidecar["cameraId"] == meta.camera_id
    # Every file says which version wrote it: in its header and in the sidecar.
    with path.open("rb") as f:
        header = f.read(SESSION_HEADER_BYTES)
    assert header[SOFTWARE_VERSION_FIELD].rstrip(b"\0").decode() == uc2_cam_py.__version__
    assert sidecar["softwareVersion"] == uc2_cam_py.__version__


@pytest.fixture(params=[pytest.param(True, id="Simulated"), pytest.param(False, id="Simulated-in-process")])
def recorder(request, open_camera) -> uc2_cam_py.Camera:
    """The simulated camera recording to disk, in its own process and in this one."""
    return open_camera(store_image_data=True, separate_process=request.param)


def frames_in(path: Path, frame_bytes: int) -> int:
    return (path.stat().st_size - SESSION_HEADER_BYTES) // (FRAME_HEADER_BYTES + frame_bytes)


def test_without_write_stats_the_sidecar_has_none(recorder) -> None:
    recorder.start()
    wait_for_frames(recorder, 5)
    recorder.stop()
    sidecar = json.loads(Path(recorder.recording_file).with_suffix(".json").read_text())
    assert "writeStats" not in sidecar


def test_write_stats_time_every_saved_image(recorder) -> None:
    recorder.start(write_stats=True)
    wait_for_frames(recorder, 10)
    recorder.stop()
    path = Path(recorder.recording_file)
    ws = json.loads(path.with_suffix(".json").read_text())["writeStats"]
    assert ws["framesSaved"] == frames_in(path, recorder.get_image_info().frame_bytes)
    assert ws["framesDropped"] == 0
    assert 0 < ws["frameWriteMinNs"] <= ws["frameWriteMeanNs"] <= ws["frameWriteMaxNs"]
    assert ws["frameWriteStdNs"] >= 0 and ws["closeNs"] >= 0


def test_write_stats_also_cover_the_file_after_a_restart(recorder) -> None:
    recorder.start(write_stats=True)
    wait_for_frames(recorder, 3)
    first = recorder.recording_file
    recorder.roi = (0, 0, 200, 100)   # restart: a new session, a new file
    wait_for_frames(recorder, 3)
    second = recorder.recording_file
    recorder.stop()
    assert second != first
    for path in (first, second):
        assert "writeStats" in json.loads(Path(path).with_suffix(".json").read_text())


def test_write_stats_must_be_a_bool(recorder) -> None:
    with pytest.raises(TypeError):
        recorder.start(write_stats="yes")
    assert not recorder.is_recording


def test_wait_is_the_default_full_policy(recorder, rec_logger) -> None:
    recorder.start()
    wait_for_frames(recorder, 1)
    img = recorder.get_last_image()
    time.sleep(0.5)   # 8 slots at 100 fps: "overwrite" would recycle the slot after 80 ms
    assert img.is_valid()
    del img
    recorder.stop()
    assert rec_logger.has("INFO", "wait policy (1000 ms)")


def test_the_log_names_the_overwrite_policy(recorder, rec_logger) -> None:
    recorder.start(full_policy="overwrite")
    recorder.stop()
    assert rec_logger.has("INFO", "overwrite policy")


# The counterpart under "overwrite" is test_images.py::test_overwritten_slot_is_reported_invalid.
def test_under_wait_a_held_image_holds_the_camera_back(recorder) -> None:
    recorder.start(full_policy="wait", wait_timeout_ms=5000)
    wait_for_frames(recorder, 1)
    img = recorder.get_last_image()
    time.sleep(0.5)   # 8 slots at 100 fps: about six rounds of the ring
    assert img.is_valid()   # the camera waits for the held slot instead of recycling it
    newest = recorder.get_last_image().sequence
    assert newest < img.sequence + BUFFER   # it stopped right before the held slot
    del img
    # It goes on at once, also from another process (not only after the 5 s timeout).
    wait_for_frames(recorder, newest + 10, timeout=2.0)
    recorder.stop()


def test_under_wait_every_image_reaches_the_file(recorder) -> None:
    recorder.start(full_policy="wait")
    wait_for_frames(recorder, 20)
    recorder.stop()
    saved, dropped, error = recorder._backend.stream_stats()
    assert dropped == 0 and not error
    assert saved == frames_in(Path(recorder.recording_file), recorder.get_image_info().frame_bytes)


def test_the_full_policy_survives_a_restart(recorder) -> None:
    recorder.start(full_policy="wait", wait_timeout_ms=5000)
    wait_for_frames(recorder, 3)
    recorder.roi = (0, 0, 200, 100)   # restart: a new session with the same buffer settings
    wait_for_frames(recorder, 1)
    img = recorder.get_last_image()
    time.sleep(0.5)
    assert img.is_valid()
    del img
    recorder.stop()


@pytest.mark.parametrize(
    ("kwargs", "error"),
    [
        ({"full_policy": 1}, TypeError),
        ({"full_policy": "block"}, ValueError),
        ({"full_policy": "Wait"}, ValueError),
        ({"wait_timeout_ms": True}, TypeError),
        ({"wait_timeout_ms": 1.5}, TypeError),
        ({"wait_timeout_ms": 0}, ValueError),
        ({"wait_timeout_ms": 10_001}, ValueError),
    ],
)
def test_full_policy_arguments_are_checked(camera, kwargs, error) -> None:
    with pytest.raises(error):
        camera.start(**kwargs)
    assert not camera.is_recording


def test_the_binding_rejects_an_unknown_full_policy(camera) -> None:
    with pytest.raises(ValueError, match="full_policy"):
        camera._backend.set_buffer_config(BUFFER, "", "", False, "block", 1000)


def test_every_start_opens_a_new_file(open_camera) -> None:
    cam = open_camera(store_image_data=True)
    files = []
    for _ in range(2):
        cam.start()
        wait_for_frames(cam, 2)
        cam.stop()
        files.append(cam.recording_file)
    assert files[0] != files[1]
    assert all(Path(f).exists() for f in files)


def test_store_image_data_false_writes_nothing(open_camera, recording_dir) -> None:
    cam = open_camera(store_image_data=False)
    cam.start()
    wait_for_frames(cam, 3)
    cam.stop()
    assert cam.recording_file is None
    assert not recording_dir.exists() or not any(recording_dir.iterdir())


# -------------------------------------------------- switching store_image_data

def test_store_image_data_switches_while_recording(camera, recording_dir, rec_logger) -> None:
    camera.start()
    wait_for_frames(camera, 3)
    session = camera.get_image_info().start_wall_ns
    assert camera.recording_file is None

    camera.store_image_data = True
    assert camera.store_image_data
    path = Path(camera.recording_file)
    assert path.parent == recording_dir
    wait_for_frames(camera, camera.get_last_image().sequence + 6)
    camera.store_image_data = False
    assert not camera.store_image_data

    saved, _dropped, error = camera._backend.stream_stats()
    assert saved > 0 and not error
    meta = camera.get_image_info()
    assert path.stat().st_size == SESSION_HEADER_BYTES + saved * (FRAME_HEADER_BYTES + meta.frame_bytes)

    size = path.stat().st_size
    last = camera.get_last_image().sequence
    wait_for_frames(camera, last + 4)
    assert camera.is_recording
    assert camera.get_image_info().start_wall_ns == session   # the same session: no restart
    assert camera.get_last_image().sequence > last            # its sequence just went on
    assert path.stat().st_size == size                        # switched off: nothing more written
    camera.stop()
    assert rec_logger.has("INFO", "Recording to disk started")
    assert rec_logger.has("INFO", "Recording to disk stopped")


def test_store_image_data_set_while_stopped_applies_at_start(open_camera, recording_dir) -> None:
    cam = open_camera(store_image_data=False)
    cam.store_image_data = True
    assert cam.recording_file is None
    cam.start()
    wait_for_frames(cam, 3)
    cam.stop()
    assert Path(cam.recording_file).parent == recording_dir

    cam.store_image_data = False
    cam.start()
    wait_for_frames(cam, 2)
    cam.stop()
    assert cam.recording_file is None                         # the new session stayed in RAM


def test_store_image_data_needs_a_bool_and_an_open_camera(open_camera) -> None:
    cam = open_camera()
    with pytest.raises(TypeError):
        cam.store_image_data = 1
    cam.close()
    with pytest.raises(RuntimeError):
        cam.store_image_data = True


def test_switching_on_checks_the_disk(open_camera, rec_logger, monkeypatch) -> None:
    cam = open_camera(store_image_data=False)
    cam.start()
    monkeypatch.setattr(_resources, "free_disk", lambda path: 10)
    with pytest.raises(OSError):
        cam.store_image_data = True
    assert not cam.store_image_data
    assert cam.recording_file is None and cam.is_recording
    assert rec_logger.has("ERROR", "Not enough disk space")
