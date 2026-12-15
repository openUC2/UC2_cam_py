"""Read-only properties: types, units and consistency (both vendors)."""

from __future__ import annotations

import pytest

import uc2_cam_py
from uc2_cam_py import BINNING_FACTORS, CONNECTION_TYPES

from conftest import BUFFER, wait_for_frames


def _check_range(rng, settable: bool) -> None:
    if not settable:
        assert rng is None
        return
    assert isinstance(rng, tuple) and len(rng) == 2
    lo, hi = rng
    assert isinstance(lo, float) and isinstance(hi, float)
    assert 0.0 <= lo < hi


def test_capabilities_are_bools(camera) -> None:
    for name in ("can_set_gain", "can_set_frame_rate", "can_set_binning", "can_set_trigger",
                 "can_set_exposure", "can_set_roi", "can_set_temperature"):
        assert isinstance(getattr(camera, name), bool), name


def test_ranges_follow_the_capabilities(camera) -> None:
    _check_range(camera.range_exposure_time_ms, camera.can_set_exposure)
    _check_range(camera.range_frame_rate_per_sec, camera.can_set_frame_rate)
    _check_range(camera.range_gain_db, camera.can_set_gain)


def test_temperature_properties_follow_the_capability(camera) -> None:
    rng = camera.range_temperature_setpoint_c
    temperature = camera.temperature_c
    assert temperature is None or isinstance(temperature, float)
    if not camera.can_set_temperature:
        assert rng is None
        assert camera.temperature_setpoint_c is None
        assert camera.is_temperature_reached is None
        assert camera.keep_cooling_on_close is None
        return
    assert camera.keep_cooling_on_close is False      # the default
    # Not _check_range: a setpoint range may well start below 0 degC.
    assert isinstance(rng, tuple) and len(rng) == 2
    lo, hi = rng
    assert isinstance(lo, float) and isinstance(hi, float)
    assert lo < hi


def test_range_binning(camera) -> None:
    values = camera.range_binning
    assert isinstance(values, list) and values
    assert all(isinstance(b, int) and b in BINNING_FACTORS for b in values)
    if not camera.can_set_binning:
        assert values == [1]


def test_pixel_geometry(camera) -> None:
    px = camera.pixel_count
    assert isinstance(px, tuple) and len(px) == 2
    assert all(isinstance(v, int) and v > 0 for v in px)

    pitch = camera.pixel_pitch_um
    size = camera.pixel_size_um
    if pitch is None:
        assert size is None
    else:
        assert all(v > 0 for v in pitch)
        assert size is not None and all(0 < s <= p for s, p in zip(size, pitch))


def test_identity_properties(camera) -> None:
    assert camera.connection_type in CONNECTION_TYPES
    assert camera.vendor in ("Simulated", "HikRobot", "Daheng", "ToupTek", "V4L2")
    assert isinstance(camera.serial, str) and camera.serial
    assert isinstance(camera.index, int) and camera.index >= 0
    assert camera.buffer_size == BUFFER


def test_polarization_angles_follow_the_pixel_format(camera) -> None:
    angles = camera.polarization_angles_deg
    if camera.pixel_format.startswith("PolarMono"):
        assert angles == (0, 45, 90, 135)
        assert camera.can_set_binning is False          # it would mix the angles
    else:
        assert angles is None


def test_is_recording_follows_start_and_stop(camera) -> None:
    assert camera.is_recording is False
    camera.start()
    assert camera.is_recording is True
    wait_for_frames(camera, 1)
    camera.stop()
    assert camera.is_recording is False


def test_simulated_values(sim_camera) -> None:
    assert sim_camera.pixel_count == (400, 200)
    assert sim_camera.pixel_pitch_um == (5.86, 5.86)
    assert sim_camera.pixel_size_um == (5.86, 5.86)       # no size -> pitch
    assert sim_camera.range_exposure_time_ms == (0.01, 1000.0)
    assert sim_camera.range_gain_db == (0.0, 24.0)
    assert sim_camera.range_binning == [1, 2, 4]
    assert sim_camera.range_temperature_setpoint_c == (-20.0, 30.0)
    assert sim_camera.can_set_temperature is True
    assert sim_camera.temperature_c == pytest.approx(25.0)   # ambient, cooling off
    assert sim_camera.temperature_setpoint_c is None
    assert sim_camera.is_temperature_reached is None
    assert sim_camera.can_set_trigger is False
    assert sim_camera.model == "UC2-SIM"
    assert sim_camera.pixel_format == "Mono16"
    assert sim_camera.image_size == (400, 200)


def test_the_pixel_pitch_of_the_device_wins_over_the_table(monkeypatch, open_camera) -> None:
    """An SDK that knows the pitch (ToupTek) needs no table; it stays readable after close()."""
    monkeypatch.setattr(uc2_cam_py._hik.RemoteCamera, "pixel_pitch_um", lambda self: (3.76, 3.8))
    cam = open_camera()
    assert cam.pixel_pitch_um == (3.76, 3.8)
    cam.close()
    assert cam.pixel_pitch_um == (3.76, 3.8)


@pytest.mark.hardware
def test_hikrobot_pixel_pitch_is_none_without_model_entry(open_camera) -> None:
    from uc2_cam_py import hikrobot

    cam = open_camera("HikRobot")
    if cam.model in hikrobot.MODELS:
        pytest.skip("model has a table entry")
    assert cam.pixel_pitch_um is None
    assert cam.pixel_size_um is None
