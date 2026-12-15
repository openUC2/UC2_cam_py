"""Cameras in their own process - the default of ``create_camera(..., separate_process=True)``.

Each camera then runs in a process of its own (a program installed next to the
extension module): device, acquisition thread and disk writer, all SDK threads
included. There is one program per camera SDK, so an SDK is only ever loaded by
the processes of its own cameras: ``uc2_cam_worker`` serves the vendors without
an SDK, ``uc2_cam_worker_mvs`` HikRobot, ``uc2_cam_worker_daheng`` Daheng and
``uc2_cam_worker_touptek`` ToupTek.
This process only sends settings over a socket; the images are read zero-copy
from the ring buffer in shared memory, as with a camera in this process. The
kernel spreads the camera processes over the CPU cores, and a crash of a
camera's SDK ends only its own process.
"""

from __future__ import annotations

import sys
from collections.abc import Callable
from pathlib import Path
from typing import Any

from . import _hik, _sdk_env

#: File name of the camera process program for the vendors without an SDK.
WORKER_NAME = "uc2_cam_worker"

#: Vendors with an SDK: their camera process program and its extra environment.
SDK_WORKERS: dict[str, tuple[str, Callable[[], dict[str, str]]]] = {
    "HikRobot": ("uc2_cam_worker_mvs", _sdk_env.mvs_environment),
    "Daheng": ("uc2_cam_worker_daheng", _sdk_env.daheng_environment),
    "ToupTek": ("uc2_cam_worker_touptek", _sdk_env.touptek_environment),
}


def worker_path(vendor: str | None = None) -> Path:
    """The camera process program for ``vendor``, installed next to the extension module.

    Args:
        vendor: Vendor name; None or a vendor without an SDK: ``uc2_cam_worker``.

    Raises:
        RuntimeError: Not on Linux, or the program is missing.
    """
    if not sys.platform.startswith("linux"):
        raise RuntimeError("separate_process=True is only available on Linux; use separate_process=False")
    name = SDK_WORKERS[vendor][0] if vendor in SDK_WORKERS else WORKER_NAME
    path = Path(_hik.__file__).parent / name
    if not path.is_file():
        alternative = "" if vendor in SDK_WORKERS else ", or use separate_process=False"
        raise RuntimeError(f"the camera process program {path} is missing - reinstall uc2_cam_py{alternative}")
    return path


def _environment(vendor: str) -> dict[str, str]:
    return SDK_WORKERS[vendor][1]() if vendor in SDK_WORKERS else {}


def _text(value: Any) -> str:
    # repr() keeps every digit of a float; C++ reads it back with strtod.
    return repr(value) if isinstance(value, float) else str(value)


def open_camera(
    vendor: str, connection_type: str | None, serial: str | None, index: int | None, options: dict[str, Any]
) -> Any:
    """Start a camera process and open the camera in it.

    Raises:
        ValueError, IndexError, RuntimeError: As the in-process backends do.
    """
    return _hik.RemoteCamera(
        str(worker_path(vendor)),
        vendor,
        connection_type or "",
        serial or "",
        -1 if index is None else index,
        {key: _text(value) for key, value in options.items()},
        _environment(vendor),
    )


def list_devices(vendor: str) -> list[_hik.DeviceInfo]:
    """Search for the cameras of a vendor with an SDK, in a camera process that ends again afterwards.

    Returns:
        list[DeviceInfo]: One entry per camera, in the SDK's order (= ``index``).

    Raises:
        RuntimeError: The process cannot be started, does not answer within 30 s or the search fails.
    """
    return _hik.list_remote_devices(str(worker_path(vendor)), vendor, _environment(vendor))
