"""Pytest suite for the uc2_cam_py Python bindings.

The unit tests here need no camera. Most of them are about where the MVS SDK is
loaded: only in the camera process ``uc2_cam_worker_mvs``, never in this one.

Run the unit tests with:      uv run pytest
Run the camera test too with:  uv run pytest -m hardware   # needs a camera

The module also stays runnable as a manual smoke script:
    uv run python tests/test_hik.py
"""

from __future__ import annotations

import logging
import os
import shutil
import subprocess
import sys
import textwrap
from pathlib import Path

import pytest

import uc2_cam_py
from uc2_cam_py import _hik, _process

#: Tests of the bundled MVS SDK; a build without it has none.
needs_mvs = pytest.mark.skipif(not uc2_cam_py._hik.HAVE_MVS, reason="built without the MVS SDK")


def test_import_and_version() -> None:
    """The package imports and exposes the expected public API; one version everywhere."""
    import importlib.metadata
    import re

    version = (Path(__file__).parents[1] / "VERSION").read_text().strip()
    assert re.fullmatch(r"\d+\.\d+\.\d+", version)              # SemVer MAJOR.MINOR.PATCH
    assert uc2_cam_py.__version__ == version
    assert _hik.__version__ == version                            # compiled into the C++ core
    assert importlib.metadata.version("uc2_cam_py") == version    # package metadata
    assert uc2_cam_py.__file__  # loaded from an installed location


@pytest.mark.parametrize("vendor", ["Simulated", pytest.param("HikRobot", marks=needs_mvs)])
def test_every_camera_process_reports_the_same_version(vendor: str) -> None:
    """``uc2_cam_worker --version`` names the version of the package it was installed with."""
    path = _process.worker_path(vendor)
    out = subprocess.run([path, "--version"], capture_output=True, text=True, check=True, timeout=10)
    assert out.stdout.strip() == f"{path.name} {uc2_cam_py.__version__}"


@pytest.mark.skipif(_hik.HAVE_MVS, reason="only in a build without the MVS SDK")
def test_a_build_without_the_sdk_says_so_and_offers_the_other_vendors() -> None:
    """No MVS SDK at build time: importing logs why HikRobot is missing."""
    out = subprocess.run([sys.executable, "-c", "import uc2_cam_py"], capture_output=True, text=True,
                         check=True, timeout=60)
    assert "HikRobot cameras are not available" in out.stderr     # logging.lastResort -> stderr
    assert _hik.MVS_MISSING_REASON                                # why the build has no SDK ...
    assert _hik.MVS_MISSING_REASON in out.stderr                  # ... is part of the message
    assert "uv run fetch_mvs" in out.stderr                       # and how to add them
    assert "HikRobot" not in uc2_cam_py.vendors()
    assert "Simulated" in uc2_cam_py.vendors()
    assert not _process.worker_path("Simulated").with_name("uc2_cam_worker_mvs").exists()


@needs_mvs
def test_a_build_with_the_sdk_has_no_missing_reason() -> None:
    assert _hik.MVS_MISSING_REASON == ""


# ------------------------------------------------------------------ where the SDK is loaded

def run_python(code: str, **env: str) -> subprocess.CompletedProcess[str]:
    """Run ``code`` in a fresh interpreter; an environment variable given as "" is removed."""
    environ = {k: v for k, v in (os.environ | env).items() if k not in env or v}
    return subprocess.run([sys.executable, "-c", textwrap.dedent(code)], capture_output=True, text=True,
                          timeout=60, env=environ, check=False)


@needs_mvs
def test_a_camera_search_prints_nothing() -> None:
    """The camera process shares the application's stderr; its debug messages must not end up there."""
    out = run_python("import uc2_cam_py; uc2_cam_py.list_cameras()")
    assert out.returncode == 0, out.stderr
    assert "HIK::" not in out.stderr


@needs_mvs
def test_the_application_and_other_vendors_never_load_the_sdk() -> None:
    """Import, search and a simulated camera: no library of the MVS SDK in either process."""
    out = run_python("""
        import uc2_cam_py

        def mapped(pid):
            with open(f"/proc/{pid}/maps") as maps:
                return {line.split()[-1] for line in maps if "/" in line}

        def sdk(files):
            return sorted(f for f in files if "/_mvs/" in f or "/MVS/" in f or "MvCameraControl" in f)

        uc2_cam_py.list_cameras()               # searches HikRobot, too
        with uc2_cam_py.create_camera(vendor="Simulated", store_image_data=False) as cam:
            print("camera process:", sdk(mapped(cam.process_id)))
        print("application:", sdk(mapped("self")))
    """)
    assert out.returncode == 0, out.stderr
    assert out.stdout.splitlines() == ["camera process: []", "application: []"]


def test_importing_leaves_the_environment_alone() -> None:
    out = run_python("""
        import os
        before = dict(os.environ)
        import uc2_cam_py
        uc2_cam_py.list_cameras()
        assert dict(os.environ) == before
    """)
    assert out.returncode == 0, out.stderr


@needs_mvs
@pytest.mark.parametrize("library_path", ["", "/opt/MVS/lib/64:/opt/MVS/lib/aarch64"])
def test_the_sdk_comes_from_the_package_not_from_an_installation(library_path: str) -> None:
    """The camera process uses the SDK copy in uc2_cam_py/_mvs, whatever an MVS installer exported."""
    env = dict(os.environ, LD_LIBRARY_PATH=library_path)
    out = subprocess.run([_process.worker_path("HikRobot"), "--sdk-path"], capture_output=True, text=True,
                         check=True, timeout=10, env=env)
    root = Path(_hik.__file__).parent / "_mvs"
    assert (root / "VERSION").is_file()
    assert Path(out.stdout.strip()).resolve() == root.resolve()   # a venv may reach it through lib64/


@needs_mvs
def test_the_environment_for_the_sdk_points_into_the_package(tmp_path, monkeypatch) -> None:
    from uc2_cam_py import _sdk_env

    monkeypatch.setenv("XDG_CACHE_HOME", str(tmp_path))
    env = _sdk_env.mvs_environment()
    assert env["ALLUSERSPROFILE"] == str(tmp_path / "uc2_cam_py")   # GenICam cache not in /opt/MVS
    assert (tmp_path / "uc2_cam_py").is_dir()
    for name in ("MVCAM_SDK_PATH", "MVCAM_COMMON_RUNENV", "MVCAM_GENICAM_CLPROTOCOL"):
        assert env[name].startswith(str(Path(_hik.__file__).parent / "_mvs")), name


@needs_mvs
def test_a_missing_sdk_only_affects_hikrobot(tmp_path) -> None:
    """The package without its SDK copy: everything else works, the search for HikRobot cameras warns."""
    package = tmp_path / "uc2_cam_py"
    package.mkdir()
    for source in Path(uc2_cam_py.__file__).parent.glob("*.py"):
        shutil.copy2(source, package)
    for binary in (Path(_hik.__file__), _process.worker_path("Simulated"), _process.worker_path("HikRobot")):
        shutil.copy2(binary, package)

    out = run_python(f"""
        import sys
        # Before site-packages and in front of the finder of an editable installation.
        sys.meta_path[:] = [f for f in sys.meta_path if "ScikitBuild" not in type(f).__name__]
        sys.path.insert(0, {str(tmp_path)!r})
        import logging
        logging.basicConfig(level=logging.WARNING)
        import uc2_cam_py
        assert uc2_cam_py.__file__.startswith({str(tmp_path)!r}), uc2_cam_py.__file__
        print([c.vendor for c in uc2_cam_py.list_cameras() if c.vendor != "V4L2"])
        with uc2_cam_py.create_camera(vendor="Simulated", start_on_init=True, store_image_data=False) as cam:
            print(cam.wait_for_image(timeout_s=5) is not None)
        try:
            uc2_cam_py.create_camera(vendor="HikRobot", store_image_data=False)
        except RuntimeError as exc:
            print(exc)
    """, LD_LIBRARY_PATH="")
    assert out.returncode == 0, out.stderr
    vendors, image, error = out.stdout.splitlines()
    assert vendors == "['Simulated']"
    assert image == "True"
    assert "a shared library it needs cannot be loaded" in error
    assert "Searching HikRobot cameras failed" in out.stderr
    assert "libMvCameraControl.so" in out.stderr                     # named by the dynamic linker


@needs_mvs
@pytest.mark.parametrize("by_default", [False, True])
def test_hikrobot_refuses_to_run_in_this_process(monkeypatch, by_default: bool) -> None:
    monkeypatch.setattr(uc2_cam_py.defaults, "SEPARATE_PROCESS", False)
    with pytest.raises(ValueError, match="process of their own"):
        if by_default:
            uc2_cam_py.create_camera(vendor="HikRobot", store_image_data=False)
        else:
            uc2_cam_py.create_camera(vendor="HikRobot", store_image_data=False, separate_process=False)


def main() -> int:
    """Manual smoke run: list the HikRobot cameras and, if any, grab a few frames."""
    log.info(f"uc2_cam_py {uc2_cam_py.__version__}")
    
    log.info(f"Got file from {uc2_cam_py.__file__}")
    cameras = [c for c in uc2_cam_py.list_cameras() if c.vendor == "HikRobot"]
    log.info(f"Found {len(cameras)} HikRobot camera(s):")
    for i, cam_info in enumerate(cameras):
        log.info(f"  [{i}] {cam_info!r}")

    if not cameras:
        log.info("No cameras connected - nothing to start.")
        return 0

    # Grab a few frames.
    with uc2_cam_py.create_camera(vendor="HikRobot", index=0, start_on_init=True, store_image_data=False) as cam:
        img = None
        for _ in range(50):
            img = cam.wait_for_image(timeout_s=2.0, newer_than=img)
            if img is None:
                log.error("No image within 2 s")
                return 1
        log.info(f"50 images, the last one: {img.data.shape} {img.data.dtype}")
    return 0

def setLogger() -> None:
    """Set up logging for the smoke test.
        This function should just be copied as it is for preparing the logging configuration for later.
    
    """

    import logging.config
    import os
    LOG_DIR = os.path.join(os.path.dirname(__file__), "logs")
    if not os.path.exists(LOG_DIR):
        os.makedirs(LOG_DIR)

    logging.config.dictConfig({
        "version": 1,
        "disable_existing_loggers": False,
        "formatters": {"std": {"format": "%(asctime)s %(levelname)-8s %(name)s: %(message)s"}},
        "handlers": {
            "console": {"class": "logging.StreamHandler", "formatter": "std"},
            "file": {"class": "logging.handlers.RotatingFileHandler", 
                     "formatter": "std",
                     "filename": os.path.join(LOG_DIR, "app.log"), 
                     "maxBytes": 10_000_000, 
                     "backupCount": 5},
        },
        "root": {"level": "DEBUG", "handlers": ["console", "file"]},
    })
    

if __name__ == "__main__":
    setLogger()
    log = logging.getLogger(__name__)
    log.info("Starting uc2_cam_py smoke test...")
    raise SystemExit(main())
