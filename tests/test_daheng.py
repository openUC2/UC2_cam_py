"""Daheng cameras: the vendor without a camera, where its SDK is loaded, and the camera itself.

The interface tests of every vendor run on a Daheng camera, too (fixture ``camera``, ids ``Daheng``
and ``Daheng-mosaic``). Here is what is special about this one.

    uv run pytest tests/test_daheng.py -m "not hardware"    # without a camera
    uv run pytest -m hardware -k daheng                     # everything on the camera
"""

from __future__ import annotations

import os
import shutil
import subprocess
import sys
import textwrap
import time
from pathlib import Path
from types import SimpleNamespace

import numpy as np
import pytest

import uc2_cam_py
from uc2_cam_py import _hik, _process, _sdk_env, daheng, exporter

from conftest import DAHENG_LOADS, daheng_cameras, wait_for_frames

needs_daheng = pytest.mark.skipif(not _hik.HAVE_DAHENG, reason="built without the Galaxy SDK")
runs_daheng = pytest.mark.skipif(not _hik.HAVE_DAHENG or not DAHENG_LOADS,
                                 reason="built without the Galaxy SDK" if not _hik.HAVE_DAHENG else
                                 "Daheng's libraries for ARM need a kernel with 4 KB memory pages")


@pytest.fixture
def no_camera_process(monkeypatch) -> list[tuple]:
    """``_process.open_camera`` replaced: records its arguments instead of starting a process."""
    calls: list[tuple] = []

    def record(*args):
        calls.append(args)
        raise RuntimeError("not opened")

    monkeypatch.setattr(daheng._process, "open_camera", record)
    monkeypatch.setattr(_hik, "HAVE_DAHENG", True)
    return calls


def run_python(code: str, **env: str) -> subprocess.CompletedProcess[str]:
    return subprocess.run([sys.executable, "-c", textwrap.dedent(code)], capture_output=True, text=True,
                          timeout=60, env=os.environ | env, check=False)


# ------------------------------------------------------------------ options

@pytest.mark.parametrize(
    "options, error",
    [
        (dict(polarization="raw"), ValueError),
        (dict(polarization=4), TypeError),
        (dict(pixel_format=""), ValueError),
        (dict(pixel_format=8), TypeError),
        (dict(link_throughput_mb_per_s=0), ValueError),
        (dict(link_throughput_mb_per_s=400.0), TypeError),
        (dict(link_throughput_mb_per_s=True), TypeError),
        (dict(frame_rate=10), TypeError),              # an option of other vendors
        (dict(separate_process=False), ValueError),
    ],
)
def test_wrong_options_are_refused_before_a_process_starts(no_camera_process, options, error) -> None:
    with pytest.raises(error):
        uc2_cam_py.create_camera(vendor="Daheng", store_image_data=False, **options)
    assert no_camera_process == []


def test_options_and_selection_reach_the_camera_process(no_camera_process) -> None:
    options = dict(polarization="mosaic", pixel_format="Mono10", link_throughput_mb_per_s=400)
    with pytest.raises(RuntimeError, match="not opened"):
        uc2_cam_py.create_camera(vendor="daheng", connection_type="usb3", index=1, store_image_data=False, **options)
    assert no_camera_process == [("Daheng", "USB3", None, 1, options)]


def test_list_cameras_takes_over_what_the_camera_process_found(monkeypatch) -> None:
    found = [SimpleNamespace(transport="GigE", model_name="MER2-X", serial="123", user_name="left", ip="10.0.0.7")]
    monkeypatch.setattr(_hik, "HAVE_DAHENG", True)
    monkeypatch.setattr(daheng._process, "list_devices", lambda vendor: found if vendor == "Daheng" else [])
    assert daheng_cameras() == [uc2_cam_py.CameraInfo("Daheng", "MER2-X", "123", "GigE", user_name="left",
                                                      ip="10.0.0.7")]


def test_the_channel_angles_match_the_options_documentation() -> None:
    assert _hik.POLARIZATION_ANGLES_DEG == (0, 45, 90, 135)
    assert daheng.POLARIZATION_MODES[0] == "channels"   # the default


# ------------------------------------------------------------------ without the SDK

def test_without_the_galaxy_sdk_the_other_vendors_stay_available(monkeypatch, rec_logger, open_camera) -> None:
    """A build without the Galaxy SDK (pretended here, so it runs in every build)."""
    monkeypatch.setattr(_hik, "HAVE_DAHENG", False)
    monkeypatch.setattr(_hik, "DAHENG_MISSING_REASON", "/opt/Galaxy/inc/GxIAPI.h is missing")
    assert "Daheng" not in uc2_cam_py.vendors()
    assert daheng_cameras() == []
    with pytest.raises(RuntimeError, match="built without the Galaxy SDK") as err:
        uc2_cam_py.create_camera(vendor="Daheng", store_image_data=False, logger=rec_logger)
    assert "(/opt/Galaxy/inc/GxIAPI.h is missing)" in str(err.value)    # the build's reason
    assert "uv run fetch_daheng" in str(err.value)                      # and the way out
    assert rec_logger.has("ERROR", "Opening a Daheng camera failed: Daheng cameras are not available")
    assert open_camera("Simulated").VENDOR == "Simulated"


@pytest.mark.skipif(_hik.HAVE_DAHENG, reason="only in a build without the Galaxy SDK")
def test_a_build_without_the_sdk_mentions_it_at_info_level_only() -> None:
    """Whoever uses HikRobot cameras only must not get an error on every import."""
    quiet = run_python("import uc2_cam_py")
    assert "Daheng" not in quiet.stderr
    loud = run_python("import logging; logging.basicConfig(level=logging.INFO); import uc2_cam_py")
    assert "Daheng cameras are not available" in loud.stderr
    assert _hik.DAHENG_MISSING_REASON and _hik.DAHENG_MISSING_REASON in loud.stderr
    assert not (Path(_hik.__file__).parent / "uc2_cam_worker_daheng").exists()


# ------------------------------------------------------------------ where the SDK is loaded

@runs_daheng
def test_the_camera_process_reports_the_version_of_the_package() -> None:
    assert _hik.DAHENG_MISSING_REASON == ""
    out = subprocess.run([_process.worker_path("Daheng"), "--version"], capture_output=True, text=True,
                         check=True, timeout=10)
    assert out.stdout.strip() == f"uc2_cam_worker_daheng {uc2_cam_py.__version__}"


@runs_daheng
@pytest.mark.parametrize("library_path", ["", "/usr/lib:/opt/Galaxy/lib/x86_64"])
def test_the_sdk_comes_from_the_package(library_path: str) -> None:
    """Daheng's installer copies its libraries into /usr/lib; the copy in uc2_cam_py/_daheng wins."""
    out = subprocess.run([_process.worker_path("Daheng"), "--sdk-path"], capture_output=True, text=True,
                         check=True, timeout=10, env=dict(os.environ, LD_LIBRARY_PATH=library_path))
    root = Path(_hik.__file__).parent / "_daheng"
    assert (root / "VERSION").read_text().startswith("sdk=")
    assert Path(out.stdout.strip()).resolve() == root.resolve()


@runs_daheng
def test_every_program_loads_only_the_sdk_of_its_own_vendor() -> None:
    sdk_files = {"Daheng": ("gxiapi", "/_daheng/"), "HikRobot": ("MvCameraControl", "/_mvs/")}
    for vendor in ["Simulated", "Daheng", *(["HikRobot"] if _hik.HAVE_MVS else [])]:
        # Makes the dynamic linker print what it would load, as ldd does.
        out = subprocess.run([_process.worker_path(vendor)], capture_output=True, text=True, check=True, timeout=10,
                             env=dict(os.environ, LD_TRACE_LOADED_OBJECTS="1"))
        for owner, marks in sdk_files.items():
            assert all(mark in out.stdout for mark in marks) == (owner == vendor), (vendor, owner)
            assert any(mark in out.stdout for mark in marks) == (owner == vendor), (vendor, owner)


@runs_daheng
def test_a_search_prints_nothing_and_loads_nothing_here() -> None:
    out = run_python("""
        import uc2_cam_py
        uc2_cam_py.list_cameras()
        with open("/proc/self/maps") as maps:
            print(sorted({line.split()[-1] for line in maps if "_daheng" in line or "gxiapi" in line or ".cti" in line}))
    """)
    assert out.returncode == 0, out.stderr
    assert out.stdout.strip() == "[]"
    assert "HIK::" not in out.stderr and "log4cplus" not in out.stderr


@needs_daheng
def test_a_missing_sdk_only_affects_daheng(tmp_path) -> None:
    """The package without its SDK copy: everything else works, the search for Daheng cameras warns."""
    package = tmp_path / "uc2_cam_py"
    package.mkdir()
    for source in Path(uc2_cam_py.__file__).parent.glob("*.py"):
        shutil.copy2(source, package)
    for binary in (Path(_hik.__file__), _process.worker_path("Simulated"), _process.worker_path("Daheng")):
        shutil.copy2(binary, package)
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
            uc2_cam_py.create_camera(vendor="Daheng", store_image_data=False)
        except RuntimeError as exc:
            print(exc)
    """, LD_LIBRARY_PATH="")
    assert out.returncode == 0, out.stderr
    simulated, error = out.stdout.splitlines()
    assert simulated == "True"
    assert "a shared library it needs cannot be loaded" in error
    assert "Searching Daheng cameras failed" in out.stderr
    assert "libgxiapi.so" in out.stderr                      # named by the dynamic linker


def test_the_environment_silences_the_logging_library_of_the_sdk() -> None:
    assert _sdk_env.daheng_environment() == {"LOG4CPLUS_LOGLOG_QUIETMODE": "1"}


# ------------------------------------------------------------------ on the camera

@pytest.mark.hardware
def test_by_serial_and_index(open_camera) -> None:
    cam = open_camera("Daheng", index=0)
    first = daheng_cameras()[0]      # also while the camera is open
    assert (cam.model, cam.serial, cam.connection_type) == (first.model, first.serial, first.connection_type)
    cam.close()
    assert open_camera("Daheng", serial=first.serial).serial == first.serial


@pytest.mark.hardware
def test_a_camera_in_use_cannot_be_opened_again(open_camera) -> None:
    open_camera("Daheng")
    with pytest.raises(RuntimeError, match="in use"):
        uc2_cam_py.create_camera(vendor="Daheng", store_image_data=False)


@pytest.mark.hardware
def test_a_search_does_not_disturb_a_recording(open_camera) -> None:
    cam = open_camera("Daheng", start_on_init=True, buffer_size=32)
    wait_for_frames(cam, 5)
    for _ in range(3):
        assert cam.serial in [c.serial for c in daheng_cameras()]
    before = cam.get_last_image().sequence
    wait_for_frames(cam, before + 10)
    cam.stop()
    assert cam._backend.stream_stats()[1] == 0     # nothing dropped


@pytest.mark.hardware
def test_auto_exposure_and_gain(open_camera, rec_logger) -> None:
    cam = open_camera("Daheng", start_on_init=True)
    cam.exposure_time_ms = None
    cam.gain_db = None
    assert rec_logger.has("INFO", "Exposure time: automatic")
    assert rec_logger.has("INFO", "Gain: automatic")
    cam.exposure_time_ms = 3.0                     # a value switches the automatic off
    cam.gain_db = 6.0
    time.sleep(0.2)
    assert cam.exposure_time_ms == pytest.approx(3.0, rel=0.05)
    assert cam.gain_db == pytest.approx(6.0, abs=0.2)


@pytest.mark.hardware
def test_the_frame_rate_range_is_what_the_camera_reaches(open_camera) -> None:
    cam = open_camera("Daheng")
    cam.roi = None
    cam.exposure_time_ms = 100.0
    _, hi = cam.range_frame_rate_per_sec
    assert hi == pytest.approx(10.0, rel=0.05)     # limited by the exposure
    cam.exposure_time_ms = 1.0
    assert cam.range_frame_rate_per_sec[1] > 20
    cam.frame_rate_per_sec = 12.0
    assert cam.range_frame_rate_per_sec[1] > 20    # not limited by the rate just set
    assert cam.frame_rate_per_sec == pytest.approx(12.0, rel=0.01)


@pytest.mark.hardware
def test_link_throughput_caps_the_frame_rate(open_camera) -> None:
    rates = []
    for limit in (100, 400):
        cam = open_camera("Daheng", link_throughput_mb_per_s=limit, pixel_format="Mono8")
        rates.append(cam.range_frame_rate_per_sec[1])
        cam.close()
    assert rates[0] < 0.5 * rates[1]
    with pytest.raises(ValueError, match="link_throughput_mb_per_s must be"):
        open_camera("Daheng", link_throughput_mb_per_s=100000)


@pytest.mark.hardware
def test_an_unknown_pixel_format_names_the_possible_ones(open_camera) -> None:
    with pytest.raises(ValueError, match="'Mono8'"):
        open_camera("Daheng", pixel_format="Mono9")


@pytest.mark.hardware
@pytest.mark.parametrize("pixel_format, dtype", [("Mono8", np.uint8), ("Mono10", np.uint16)])
def test_polarization_channels_and_mosaic(open_camera, pixel_format, dtype) -> None:
    cam = open_camera("Daheng", polarization="channels", pixel_format=pixel_format, start_on_init=True)
    width, height = cam.pixel_count
    assert cam.pixel_format == "Polar" + pixel_format
    assert cam.polarization_angles_deg == (0, 45, 90, 135)
    assert cam.can_set_binning is False
    wait_for_frames(cam, 1)
    img = cam.get_last_image()
    assert img.data.shape == (height // 2, width // 2, 4) and img.data.dtype == dtype
    assert img.data.max() < 2 ** int(pixel_format.removeprefix("Mono"))
    del img
    cam.close()

    cam = open_camera("Daheng", polarization="mosaic", pixel_format=pixel_format, start_on_init=True)
    assert (cam.pixel_format, cam.polarization_angles_deg) == (pixel_format, None)
    assert cam.can_set_binning is True
    wait_for_frames(cam, 1)
    assert cam.get_last_image().data.shape == (height, width, 1)


@pytest.mark.hardware
def test_channels_with_an_odd_roi_keep_whole_blocks(open_camera) -> None:
    cam = open_camera("Daheng", polarization="channels", start_on_init=True)
    cam.roi = (101, 51, 1001, 501)
    x, y, w, h = cam.roi
    assert x % 2 == y % 2 == w % 2 == h % 2 == 0
    img = cam.wait_for_image(5)
    assert img.data.shape == (h // 2, w // 2, 4)
    cam.roi = None


@pytest.mark.hardware
def test_binning_back_to_one_gives_the_full_image_again(open_camera) -> None:
    cam = open_camera("Daheng", polarization="mosaic")
    full = cam.image_size
    assert full == cam.pixel_count
    for factor in (4, 2, 1):
        cam.binning = factor
        assert cam.binning == factor
    assert cam.image_size == full                  # the camera alone would stay at 2432 columns
    cam.roi = (800, 600, 400, 200)
    for factor in (4, 1):
        cam.binning = factor
    assert cam.roi == (800, 600, 400, 200)


@pytest.mark.hardware
def test_a_recording_exports_with_every_channel(open_camera) -> None:
    cam = open_camera("Daheng", store_image_data=True)
    cam.roi = (800, 600, 640, 480)
    cam.start()
    wait_for_frames(cam, 10)
    last = cam.get_last_image().data.copy()
    cam.stop()
    assert cam._backend.stream_stats()[1] == 0
    with exporter.export_as_ome_tiff(cam.recording_file) as tif:
        assert len(tif.pages) >= 10
        assert tif.pages[0].asarray().reshape(last.shape).dtype == last.dtype
    cam.roi = None
