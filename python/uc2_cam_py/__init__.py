"""uc2_cam_py - camera interface for the UC2 ecosystem.

Open a camera with :func:`create_camera`; it returns a :class:`Camera` with a
ring buffer, optional recording to disk and zero-copy image access::

    import uc2_cam_py

    with uc2_cam_py.create_camera(vendor="HikRobot", start_on_init=True) as cam:
        img = cam.get_last_image()          # ImgData | None
        if img is not None:
            print(img.data.shape, img.time_ns)
        img = cam.wait_for_image(timeout_s=1.0, newer_than=img)   # blocks without the GIL
        cam.set_image_callback(lambda img: print(img.sequence))  # on a thread of its own

The three ways to get the newest image - polling, waiting, callback - are shown
in ``Examples/newest_image.py``.

Vendors: "HikRobot" (MVS SDK), "Daheng" (Galaxy SDK, also polarization cameras
with four channels), "ToupTek" (Toupcam SDK, also cooled cameras), "Simulated"
(synthetic images, no hardware) and "V4L2" (USB webcams, images stored raw).
The interface specification is ``Docs/UC2_cam_py_interface.md``.

Importing the package loads no camera SDK - an SDK only ever runs in the
processes of its own cameras - and starts forwarding the C++ core's log messages
to Python ``logging``.
"""

from __future__ import annotations

from . import _hik, _logging, defaults, exporter
from .camera import (
    BINNING_FACTORS,
    CONNECTION_TYPES,
    Camera,
    CameraInfo,
    create_camera,
    list_cameras,
    vendors,
)
from .daheng import DahengCamera, no_daheng_message
from .data import ImgData, ImgMetaData
from .hikrobot import HikRobotCamera, no_mvs_message
from .simulated import SimulatedCamera
from .touptek import ToupTekCamera, no_touptek_message
from .v4l2 import V4L2Camera

#: Version of the package (SemVer, from the file VERSION). Taken from the compiled
#: module, so it is the version of the C++ code actually loaded.
__version__: str = _hik.__version__

__all__ = [
    "create_camera",
    "list_cameras",
    "CameraInfo",
    "Camera",
    "ImgData",
    "ImgMetaData",
    "DahengCamera",
    "HikRobotCamera",
    "SimulatedCamera",
    "ToupTekCamera",
    "V4L2Camera",
    "vendors",
    "CONNECTION_TYPES",
    "BINNING_FACTORS",
    "defaults",
    "exporter",
    "__version__",
]


_logging.start()

if not _hik.HAVE_MVS:
    # Built without the MVS SDK: no HikRobot cameras. Without a configured
    # logging setup this ERROR still reaches stderr (logging.lastResort).
    _logging.package_logger().error(no_mvs_message())

if not _hik.HAVE_DAHENG:
    # Only INFO: an installation for HikRobot cameras alone is complete without it.
    # create_camera(vendor="Daheng") names the reason and the way out.
    _logging.package_logger().info(no_daheng_message())

if not _hik.HAVE_TOUPTEK:
    _logging.package_logger().info(no_touptek_message())   # INFO, as for Daheng
