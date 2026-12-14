"""Daheng (Galaxy SDK) cameras, also polarization cameras with four channels.

A polarization camera has a polarizer on every pixel, in blocks of 2 x 2 pixels
with four directions. By default the camera process sorts them into channels
while it copies the image into the ring buffer: ``ImgData.data`` has the shape
``(H / 2, W / 2, 4)``, and the angles of the channels are
``Camera.polarization_angles_deg``, ``(0, 45, 90, 135)``. With
``polarization="mosaic"`` the images are the raw ones, ``(H, W, 1)``.
"""

from __future__ import annotations

from typing import Any

from . import _hik, _process
from .camera import Camera, CameraInfo, register_vendor

#: Vendor options and the types they accept.
_OPTION_TYPES: dict[str, type] = {
    "polarization": str,
    "pixel_format": str,
    "link_throughput_mb_per_s": int,
}
_OPTION_NAMES = {
    "polarization": "a str",
    "pixel_format": "a str",
    "link_throughput_mb_per_s": "an int",
}

#: What a polarization camera can deliver: option ``polarization``, the default first.
POLARIZATION_MODES: tuple[str, ...] = ("channels", "mosaic")

#: Static data per camera model, for what the firmware does not report (see hikrobot.MODELS).
MODELS: dict[str, dict[str, Any]] = {
    # Datasheet MER2-502-79U3M POL, V23.12.22: Sony IMX250 MZR.
    "MER2-502-79U3M POL": {"pixel_pitch_um": (3.45, 3.45)},
    # Datasheet MER2-1220-32U3M/C(-L), V25.02.24: Sony IMX226.
    "MER2-1220-32U3M": {"pixel_pitch_um": (1.85, 1.85)},
}


def no_daheng_message() -> str:
    """Why there are no Daheng cameras in a build without the Galaxy SDK, and how to add them.

    Logged on import and raised by :func:`create_camera`. Names the reason the build found
    (``_hik.DAHENG_MISSING_REASON``), e.g. a missing header or an SDK that does not fit.
    """
    reason = _hik.DAHENG_MISSING_REASON or "reason unknown"
    return (
        f"Daheng cameras are not available: uc2_cam_py was built without the Galaxy SDK ({reason}); "
        "the other vendors are not affected. To add Daheng support, put the Galaxy SDK packages "
        "into External/daheng and run `uv run fetch_daheng`, or point the CMake variable DAHENG_ROOT at an "
        "SDK folder, then reinstall uc2_cam_py (see External/daheng/README.md)."
    )


@register_vendor
class DahengCamera(Camera):
    """Camera of the vendor Daheng, driven through the Galaxy SDK.

    Always in a camera process of its own, the only place the SDK is loaded:
    ``separate_process=False`` raises ``ValueError``.

    Vendor options of :func:`uc2_cam_py.create_camera`:
        polarization: Polarization cameras only (``ValueError`` for any other).
            ``"channels"`` (default): four channels with the angles
            :attr:`Camera.polarization_angles_deg`, each image pixel from 2 x 2
            sensor pixels. ``"mosaic"``: the raw image, one channel.
        pixel_format: One of the camera's own formats, e.g. ``"Mono8"`` or
            ``"Mono10"``. Default: the one the camera has now.
        link_throughput_mb_per_s: Limit of the data rate in MB/s. It caps the
            frame rate: a 5 MP camera reaches 59.8 fps with the factory setting
            of 300 and 78.8 fps with 395. The maximum of 400 is more than USB3
            carries: the camera then loses about one image in 1000 (logged as a
            WARNING). Default: the limit the camera has now.

    With ``polarization="channels"``, :attr:`Camera.pixel_format` is e.g.
    ``"PolarMono8"``, and binning cannot be set: the camera adds up neighbouring
    pixels, which have different angles. :attr:`Camera.roi` stays in sensor
    pixels, so the image is half as wide and high as the region.

    Firmware units are converted to the interface units (ExposureTime is in
    microseconds on the camera, milliseconds here). ``frame_rate_per_sec`` reads
    the rate the camera reaches, and the upper end of
    ``range_frame_rate_per_sec`` is the highest one possible with the present
    exposure, ROI and data rate. ``temperature_c`` is the sensor's; there is no
    cooling to set.
    """

    VENDOR = "Daheng"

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
            # Checked here: the camera process receives the options as text.
            if isinstance(value, bool) or not isinstance(value, _OPTION_TYPES[name]):
                raise TypeError(f"{name} must be {_OPTION_NAMES[name]}, got {type(value).__name__}")
        if options.get("polarization", "channels") not in POLARIZATION_MODES:
            raise ValueError(f"polarization must be one of {POLARIZATION_MODES}, got {options['polarization']!r}")
        if options.get("pixel_format") == "":
            raise ValueError("pixel_format must not be empty")
        if options.get("link_throughput_mb_per_s", 1) < 1:
            raise ValueError(
                f"link_throughput_mb_per_s must be >= 1, got {options['link_throughput_mb_per_s']}"
            )
        if not separate_process:
            raise ValueError(
                "Daheng cameras only run in a process of their own, so that the Galaxy SDK never gets into this "
                "one: leave out separate_process=False (or defaults.SEPARATE_PROCESS = False). To debug the "
                "camera code, attach to the camera process: gdb -p <camera.process_id>"
            )
        return _process.open_camera(cls.VENDOR, connection_type, serial, index, options)

    @classmethod
    def _discover(cls) -> list[CameraInfo]:
        if cls._unavailable() is not None:
            return []
        return [
            CameraInfo(vendor=cls.VENDOR, model=d.model_name, serial=d.serial, connection_type=d.transport,
                       user_name=d.user_name, ip=d.ip)
            for d in _process.list_devices(cls.VENDOR)
        ]

    @classmethod
    def _unavailable(cls) -> str | None:
        return None if _hik.HAVE_DAHENG else no_daheng_message()

    def _model_info(self) -> dict[str, Any] | None:
        return MODELS.get(self.model)
