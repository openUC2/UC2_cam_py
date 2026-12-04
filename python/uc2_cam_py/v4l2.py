"""V4L2 cameras: USB webcams (Linux kernel driver ``uvcvideo``), also on a Raspberry Pi.

Images are stored raw, exactly as the camera delivers them. A webcam usually
offers YUYV, two bytes per pixel: ``ImgData.data`` then has the shape
``(H, W, 2)`` (Y and alternately U/V) and ``Camera.pixel_format`` is
``"YUV422_8"``. :meth:`~uc2_cam_py.ImgData.to_rgba` shows it in colour.
Compressed formats (MJPG, H264) are not offered.

Pixel format, size and frame rate are chosen when the camera is opened. Gain
in dB, binning, ROI, trigger and temperature are not available: a webcam's gain
has no unit, and UVC has no control for a temperature.
A camera that regulates its exposure delivers black or white images for about
a second after the start.
"""

from __future__ import annotations

import os
from typing import Any

from . import _hik, _process
from .camera import Camera, CameraInfo, register_vendor

#: Vendor options and the types they accept.
_OPTION_TYPES: dict[str, type | tuple[type, ...]] = {
    "device": (str, os.PathLike),
    "pixel_format": str,
    "width": int,
    "height": int,
    "frame_rate": (int, float),
}
_OPTION_NAMES = {
    "device": "a str or a path",
    "pixel_format": "a str",
    "width": "an int",
    "height": "an int",
    "frame_rate": "a number",
}

#: Static data per camera model, for what the device does not report (see hikrobot.MODELS).
MODELS: dict[str, dict[str, Any]] = {}


def no_v4l2_message() -> str:
    """Why there are no V4L2 cameras in this build."""
    return "V4L2 cameras are not available: uc2_cam_py was built without linux/videodev2.h (Linux only)"


@register_vendor
class V4L2Camera(Camera):
    """Camera of the vendor "V4L2": a USB webcam or another V4L2 capture device.

    Vendor options of :func:`uc2_cam_py.create_camera`:
        device: Path of the camera, best its stable name
            ``/dev/v4l/by-id/...-video-index0`` (``CameraInfo.device`` of
            :func:`uc2_cam_py.list_cameras`). ``/dev/videoN`` works as well, but N
            changes when the camera is plugged in again. Instead of ``serial``
            or ``index``.
        pixel_format: FourCC of an uncompressed format the camera offers, e.g.
            ``"YUYV"``, ``"GREY"``; default: the first one it offers.
        width, height: A size the camera offers, both or none; default: the largest.
        frame_rate: Initial frame rate in 1/s; the nearest offered is taken.
            Default: the fastest.

    ``serial`` and ``index`` select among the USB cameras found. A serial number
    that several cameras share (cheap webcams often do) raises ``ValueError``:
    open such a camera by ``device``.
    """

    VENDOR = "V4L2"

    @classmethod
    def _create_backend(
        cls,
        connection_type: str | None,
        serial: str | None,
        index: int | None,
        *,
        separate_process: bool,
        **options: Any,
    ) -> Any:
        reason = cls._unavailable()
        if reason is not None:
            raise RuntimeError(reason)
        unknown = set(options) - set(_OPTION_TYPES)
        if unknown:
            raise TypeError(f"unexpected options for {cls.VENDOR}: {', '.join(sorted(unknown))}")
        for name, value in options.items():
            # Checked here for both paths: the camera process receives the options as text.
            if isinstance(value, bool) or not isinstance(value, _OPTION_TYPES[name]):
                raise TypeError(f"{name} must be {_OPTION_NAMES[name]}, got {type(value).__name__}")
        if "device" in options:
            if serial is not None or index is not None:
                raise ValueError("give device, serial or index, not several")
            options["device"] = os.fspath(options["device"])
            if not options["device"]:
                raise ValueError("device must not be empty")
        if ("width" in options) != ("height" in options):
            raise ValueError("give width and height together")
        for name in ("width", "height"):
            if name in options and options[name] < 1:
                raise ValueError(f"{name} must be >= 1, got {options[name]}")
        if "frame_rate" in options and not options["frame_rate"] > 0:
            raise ValueError(f"frame_rate must be > 0, got {options['frame_rate']}")
        if separate_process:
            return _process.open_camera(cls.VENDOR, connection_type, serial, index, options)
        return _hik.V4l2Camera(
            device=options.get("device", ""),
            connection_type=connection_type or "",
            serial=serial or "",
            index=-1 if index is None else index,
            pixel_format=options.get("pixel_format", ""),
            width=options.get("width", 0),
            height=options.get("height", 0),
            frame_rate=float(options.get("frame_rate", 0.0)),
        )

    @classmethod
    def _discover(cls) -> list[CameraInfo]:
        if cls._unavailable() is not None:
            return []
        return [
            CameraInfo(vendor=cls.VENDOR, model=d.model, serial=d.serial, connection_type=d.connection_type,
                       device=d.path)
            for d in _hik.list_v4l2_devices()
        ]

    @classmethod
    def _unavailable(cls) -> str | None:
        return None if _hik.HAVE_V4L2 else no_v4l2_message()

    def _model_info(self) -> dict[str, Any] | None:
        return MODELS.get(self.model)
