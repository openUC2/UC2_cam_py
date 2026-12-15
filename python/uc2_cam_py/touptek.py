"""ToupTek (Toupcam SDK) cameras, also cooled ones.

The images are the raw ones of the sensor, without any processing by the SDK
except for the correction of defective pixels, which is on. A cooled camera has
:attr:`Camera.temperature_setpoint_c`, and :attr:`Camera.keep_cooling_on_close`
says whether the cooling stays on when the camera is closed.
"""

from __future__ import annotations

from typing import Any

from . import _hik, _process
from .camera import Camera, CameraInfo, register_vendor

#: Vendor options and the types they accept.
_OPTION_TYPES: dict[str, type] = {"pixel_format": str}

#: Static data per camera model, for what the SDK does not report (see hikrobot.MODELS).
#: The SDK knows the pixel pitch of its cameras, so this is only the fallback.
MODELS: dict[str, dict[str, Any]] = {
    # Model table of the Toupcam SDK 60.32549 (USB 0547:141e).
    "MTR3CMOS09000KMA": {"pixel_pitch_um": (3.76, 3.76)},
}


def no_touptek_message() -> str:
    """Why there are no ToupTek cameras in a build without the Toupcam SDK, and how to add them.

    Logged on import and raised by :func:`create_camera`. Names the reason the build found
    (``_hik.TOUPTEK_MISSING_REASON``), e.g. a missing header or an SDK that does not fit.
    """
    reason = _hik.TOUPTEK_MISSING_REASON or "reason unknown"
    return (
        f"ToupTek cameras are not available: uc2_cam_py was built without the Toupcam SDK ({reason}); "
        "the other vendors are not affected. To add ToupTek support, put the Toupcam SDK package "
        "into External/touptek and run `uv run fetch_touptek`, or point the CMake variable TOUPTEK_ROOT at an "
        "SDK folder, then reinstall uc2_cam_py (see External/touptek/README.md)."
    )


@register_vendor
class ToupTekCamera(Camera):
    """Camera of the vendor ToupTek, driven through the Toupcam SDK.

    Always in a camera process of its own, the only place the SDK is loaded:
    ``separate_process=False`` raises ``ValueError``.

    Vendor options of :func:`uc2_cam_py.create_camera`:
        pixel_format: One of the camera's raw formats, ``"Mono8"`` or e.g.
            ``"Mono14"`` (stored as ``uint16``, right-aligned). Default: the one
            with the most bits. 8 bits allow higher frame rates.

    The SDK's units are converted to the interface units (exposure in
    microseconds, gain in percent, temperatures in 0.1 degrees there). The SDK
    starts every camera with its own default values, not with those of the last
    use.

    :attr:`Camera.binning` offers the factors for which the sensor has a smaller
    readout of its own. ``frame_rate_per_sec`` reads the measured rate while images
    are acquired; it can only be set on cameras with a precise frame rate control.

    Automatic exposure (``exposure_time_ms = None``) never changes the gain.

    :func:`uc2_cam_py.list_cameras` gives no serial number (``""``): the SDK
    only tells it for an open camera. Open by ``index``, or by ``serial`` if
    :attr:`Camera.serial` is known from an earlier use.
    """

    VENDOR = "ToupTek"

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
            if not isinstance(value, _OPTION_TYPES[name]):
                raise TypeError(f"{name} must be a str, got {type(value).__name__}")
        if options.get("pixel_format") == "":
            raise ValueError("pixel_format must not be empty")
        if not separate_process:
            raise ValueError(
                "ToupTek cameras only run in a process of their own, so that the Toupcam SDK never gets into this "
                "one: leave out separate_process=False (or defaults.SEPARATE_PROCESS = False). To debug the "
                "camera code, attach to the camera process: gdb -p <camera.process_id>"
            )
        return _process.open_camera(cls.VENDOR, connection_type, serial, index, options)

    @classmethod
    def _discover(cls) -> list[CameraInfo]:
        if cls._unavailable() is not None:
            return []
        return [
            CameraInfo(vendor=cls.VENDOR, model=d.model_name, serial=d.serial, connection_type=d.transport)
            for d in _process.list_devices(cls.VENDOR)
        ]

    @classmethod
    def _unavailable(cls) -> str | None:
        return None if _hik.HAVE_TOUPTEK else no_touptek_message()

    def _model_info(self) -> dict[str, Any] | None:
        return MODELS.get(self.model)
