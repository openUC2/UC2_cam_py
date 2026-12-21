"""ToupTek cameras: the vendor without a camera, where its SDK is loaded, and the camera itself.

The interface tests of every vendor run on a ToupTek camera, too (fixture ``camera``, id ``ToupTek``).
Here is what is special about this one.

    uv run pytest tests/test_touptek.py -m "not hardware"    # without a camera
    uv run pytest -m hardware -k touptek                     # everything on the camera
"""

from __future__ import annotations

import ctypes
import os
import shutil
import subprocess
import sys
import textwrap
from pathlib import Path
from types import SimpleNamespace

import numpy as np
import pytest

import uc2_cam_py
from uc2_cam_py import _hik, _process, _sdk_env, touptek

from conftest import DAHENG_LOADS, touptek_cameras, wait_for_frames

needs_touptek = pytest.mark.skipif(not _hik.HAVE_TOUPTEK, reason="built without the Toupcam SDK")


@pytest.fixture
def no_camera_process(monkeypatch) -> list[tuple]:
    """``_process.open_camera`` replaced: records its arguments instead of starting a process."""
    calls: list[tuple] = []

    def record(*args):
        calls.append(args)
        raise RuntimeError("not opened")

    monkeypatch.setattr(touptek._process, "open_camera", record)
    monkeypatch.setattr(_hik, "HAVE_TOUPTEK", True)
    return calls


def run_python(code: str, **env: str) -> subprocess.CompletedProcess[str]:
    return subprocess.run([sys.executable, "-c", textwrap.dedent(code)], capture_output=True, text=True,
                          timeout=60, env=os.environ | env, check=False)


# ------------------------------------------------------------------ options

@pytest.mark.parametrize(
    "options, error",
    [
        (dict(pixel_format=""), ValueError),
        (dict(pixel_format=14), TypeError),
        (dict(pixel_format=None), TypeError),
        (dict(polarization="mosaic"), TypeError),      # an option of another vendor
        (dict(separate_process=False), ValueError),
    ],
)
def test_wrong_options_are_refused_before_a_process_starts(no_camera_process, options, error) -> None:
    with pytest.raises(error):
        uc2_cam_py.create_camera(vendor="ToupTek", store_image_data=False, **options)
    assert no_camera_process == []


def test_options_and_selection_reach_the_camera_process(no_camera_process) -> None:
    with pytest.raises(RuntimeError, match="not opened"):
        uc2_cam_py.create_camera(vendor="touptek", connection_type="usb3", index=1, store_image_data=False,
                                 pixel_format="Mono8")
    assert no_camera_process == [("ToupTek", "USB3", None, 1, {"pixel_format": "Mono8"})]


def test_list_cameras_takes_over_what_the_camera_process_found(monkeypatch) -> None:
    found = [SimpleNamespace(transport="USB3", model_name="MTR3CMOS09000KMA", serial="", user_name="", ip="")]
    monkeypatch.setattr(_hik, "HAVE_TOUPTEK", True)
    monkeypatch.setattr(touptek._process, "list_devices", lambda vendor: found if vendor == "ToupTek" else [])
    assert touptek_cameras() == [uc2_cam_py.CameraInfo("ToupTek", "MTR3CMOS09000KMA", "", "USB3")]


# ------------------------------------------------------------------ without the SDK

def test_without_the_toupcam_sdk_the_other_vendors_stay_available(monkeypatch, rec_logger, open_camera) -> None:
    """A build without the Toupcam SDK (pretended here, so it runs in every build)."""
    monkeypatch.setattr(_hik, "HAVE_TOUPTEK", False)
    monkeypatch.setattr(_hik, "TOUPTEK_MISSING_REASON", "/opt/toupcam/inc/toupcam.h is missing")
    assert "ToupTek" not in uc2_cam_py.vendors()
    assert touptek_cameras() == []
    with pytest.raises(RuntimeError, match="built without the Toupcam SDK") as err:
        uc2_cam_py.create_camera(vendor="ToupTek", store_image_data=False, logger=rec_logger)
    assert "(/opt/toupcam/inc/toupcam.h is missing)" in str(err.value)    # the build's reason
    assert "uv run fetch_touptek" in str(err.value)                       # and the way out
    assert rec_logger.has("ERROR", "Opening a ToupTek camera failed: ToupTek cameras are not available")
    assert open_camera("Simulated").VENDOR == "Simulated"


@pytest.mark.skipif(_hik.HAVE_TOUPTEK, reason="only in a build without the Toupcam SDK")
def test_a_build_without_the_sdk_mentions_it_at_info_level_only() -> None:
    """Whoever uses other cameras only must not get an error on every import."""
    quiet = run_python("import uc2_cam_py")
    assert "ToupTek" not in quiet.stderr
    loud = run_python("import logging; logging.basicConfig(level=logging.INFO); import uc2_cam_py")
    assert "ToupTek cameras are not available" in loud.stderr
    assert _hik.TOUPTEK_MISSING_REASON and _hik.TOUPTEK_MISSING_REASON in loud.stderr
    assert not (Path(_hik.__file__).parent / "uc2_cam_worker_touptek").exists()


# ------------------------------------------------------------------ without a camera

@needs_touptek
def test_without_a_camera_the_error_says_so(rec_logger) -> None:
    if touptek_cameras():
        pytest.skip("a ToupTek camera is connected")
    for which in ({}, {"index": 0}, {"connection_type": "USB3"}, {"serial": "no-such-serial"}):
        rec_logger.clear()
        with pytest.raises(RuntimeError, match="no ToupTek camera found"):
            uc2_cam_py.create_camera(vendor="ToupTek", store_image_data=False, logger=rec_logger, **which)
        assert rec_logger.has("ERROR", "Opening a ToupTek camera failed")


@needs_touptek
def test_a_search_is_silent_and_loads_nothing_here() -> None:
    out = run_python("""
        import logging
        logging.basicConfig(level=logging.WARNING)
        import uc2_cam_py
        uc2_cam_py.list_cameras()
        with open("/proc/self/maps") as maps:
            print(sorted({line.split()[-1] for line in maps if "/_touptek/" in line or "libtoupcam" in line}))
    """)
    assert out.returncode == 0, out.stderr
    assert out.stdout.strip() == "[]"
    assert "toup" not in out.stderr.lower()


# ------------------------------------------------------------------ where the SDK is loaded

@needs_touptek
def test_the_camera_process_reports_the_version_of_the_package() -> None:
    assert _hik.TOUPTEK_MISSING_REASON == ""
    out = subprocess.run([_process.worker_path("ToupTek"), "--version"], capture_output=True, text=True,
                         check=True, timeout=10)
    assert out.stdout.strip() == f"uc2_cam_worker_touptek {uc2_cam_py.__version__}"


@needs_touptek
def test_the_sdk_comes_from_the_package(tmp_path) -> None:
    """Also if LD_LIBRARY_PATH names another directory with a libtoupcam.so, e.g. that of ToupLite."""
    root = Path(_hik.__file__).parent / "_touptek"
    assert (root / "VERSION").read_text().startswith("sdk=")
    other = tmp_path / "libtoupcam.so"
    shutil.copy2(next(root.rglob("libtoupcam.so")), other)
    for library_path in ("", str(tmp_path)):
        out = subprocess.run([_process.worker_path("ToupTek"), "--sdk-path"], capture_output=True, text=True,
                             check=True, timeout=10, env=dict(os.environ, LD_LIBRARY_PATH=library_path))
        assert Path(out.stdout.strip()).resolve() == root.resolve()


@needs_touptek
def test_every_program_loads_only_the_sdk_of_its_own_vendor() -> None:
    sdk_files = {"ToupTek": ("libtoupcam", "/_touptek/"), "Daheng": ("gxiapi", "/_daheng/"),
                 "HikRobot": ("MvCameraControl", "/_mvs/")}
    for vendor in ["Simulated", "ToupTek", *(["Daheng"] if _hik.HAVE_DAHENG and DAHENG_LOADS else []),
                   *(["HikRobot"] if _hik.HAVE_MVS else [])]:
        # Makes the dynamic linker print what it would load, as ldd does.
        out = subprocess.run([_process.worker_path(vendor)], capture_output=True, text=True, check=True, timeout=10,
                             env=dict(os.environ, LD_TRACE_LOADED_OBJECTS="1"))
        for owner, marks in sdk_files.items():
            assert all(mark in out.stdout for mark in marks) == (owner == vendor), (vendor, owner)
            assert any(mark in out.stdout for mark in marks) == (owner == vendor), (vendor, owner)


def system_has_the_sdk() -> bool:
    """Whether the dynamic linker finds a libtoupcam.so by itself, as on openUC2 OS (installed for ImSwitch)."""
    try:
        ctypes.CDLL("libtoupcam.so")
    except OSError:
        return False
    return True


@needs_touptek
@pytest.mark.parametrize("sdk", ["missing", "damaged"])
def test_a_missing_sdk_only_affects_touptek(tmp_path, sdk) -> None:
    """The package without a usable SDK copy: everything else works, the search for ToupTek cameras warns."""
    if sdk == "missing" and system_has_the_sdk():
        pytest.skip("this system has a libtoupcam.so of its own, which then stands in")
    package = tmp_path / "uc2_cam_py"
    package.mkdir()
    for source in Path(uc2_cam_py.__file__).parent.glob("*.py"):
        shutil.copy2(source, package)
    for binary in (Path(_hik.__file__), _process.worker_path("Simulated"), _process.worker_path("ToupTek")):
        shutil.copy2(binary, package)
    if sdk == "damaged":
        for folder in ("linux/x64", "linux/arm64/glibc"):
            (package / "_touptek" / folder).mkdir(parents=True)
            (package / "_touptek" / folder / "libtoupcam.so").write_bytes(b"")
    out = run_python(f"""
        import sys
        sys.meta_path[:] = [f for f in sys.meta_path if "ScikitBuild" not in type(f).__name__]
        sys.path.insert(0, {str(tmp_path)!r})
        import logging
        logging.basicConfig(level=logging.WARNING)
        import uc2_cam_py
        assert uc2_cam_py.__file__.startswith({str(tmp_path)!r}), uc2_cam_py.__file__
        print("Simulated" in [c.vendor for c in uc2_cam_py.list_cameras()])
        try:
            uc2_cam_py.create_camera(vendor="ToupTek", store_image_data=False)
        except RuntimeError as exc:
            print(exc)
    """, LD_LIBRARY_PATH="")
    assert out.returncode == 0, out.stderr
    simulated, error = out.stdout.splitlines()
    assert simulated == "True"
    assert "a shared library it needs cannot be loaded" in error
    assert "Searching ToupTek cameras failed" in out.stderr
    assert "libtoupcam.so" in out.stderr                     # named by the dynamic linker


def test_the_sdk_needs_no_environment() -> None:
    assert _sdk_env.touptek_environment() == {}


# ------------------------------------------------------------------ on the camera

@pytest.mark.hardware
def test_by_index_and_by_the_serial_it_then_tells(open_camera) -> None:
    cam = open_camera("ToupTek", index=0)
    first = touptek_cameras()[0]      # also while the camera is open
    assert (cam.model, cam.connection_type) == (first.model, first.connection_type)
    assert cam.serial and first.serial == ""
    serial = cam.serial
    cam.close()
    assert open_camera("ToupTek", serial=serial).serial == serial


@pytest.mark.hardware
def test_a_camera_in_use_cannot_be_opened_again(open_camera) -> None:
    open_camera("ToupTek")
    with pytest.raises(RuntimeError, match="in use"):
        uc2_cam_py.create_camera(vendor="ToupTek", store_image_data=False)


@pytest.mark.hardware
def test_a_search_does_not_disturb_a_recording(open_camera) -> None:
    cam = open_camera("ToupTek", start_on_init=True, buffer_size=16)
    wait_for_frames(cam, 5)
    for _ in range(3):
        assert touptek_cameras()
    before = cam.get_last_image().sequence
    wait_for_frames(cam, before + 10)
    cam.stop()
    assert cam._backend.stream_stats()[1] == 0     # nothing dropped


@pytest.mark.hardware
@pytest.mark.parametrize("pixel_format, dtype, maximum", [("Mono8", np.uint8, 255), ("Mono14", np.uint16, 16383)])
def test_pixel_formats(open_camera, pixel_format, dtype, maximum) -> None:
    cam = open_camera("ToupTek", pixel_format=pixel_format)
    assert cam.pixel_format == pixel_format
    cam.start()
    image = cam.wait_for_image(timeout_s=10.0)
    assert image is not None and image.data.dtype == dtype
    assert image.data.max() <= maximum                # right-aligned
    assert image.data.shape == (cam.image_size[1], cam.image_size[0], 1)


@pytest.mark.hardware
def test_close_switches_the_cooling_off_unless_told_otherwise(open_camera, rec_logger) -> None:
    for keep in (True, False):          # False last: the cooling is off after the test
        cam = open_camera("ToupTek")
        if not cam.can_set_temperature:
            pytest.skip("a camera without cooling")
        cam.keep_cooling_on_close = keep
        cam.temperature_setpoint_c = 10.0
        rec_logger.clear()
        cam.close()
        assert rec_logger.has("INFO", "switched off on close") is not keep
