"""HikRobot (MVS SDK) cameras."""

from __future__ import annotations

from typing import Any

from . import _hik, _process
from .camera import Camera, CameraInfo, register_vendor

#: Static data per camera model, for what the firmware does not report.
#: Keys: "pixel_pitch_um" (x, y), "pixel_size_um" (x, y), "pixel_count" (x, y).
#: Intentionally empty: add a model only with values from its datasheet, e.g.
#:     MODELS["MV-CA023-10UM"] = {"pixel_pitch_um": (5.86, 5.86)}
MODELS: dict[str, dict[str, Any]] = {}


def no_mvs_message() -> str:
    """Why there are no HikRobot cameras in a build without the MVS SDK, and how to add them.

    Logged on import and raised by :func:`create_camera`. Names the reason the build found
    (``_hik.MVS_MISSING_REASON``), e.g. a missing header or an SDK that does not fit.
    """
    reason = _hik.MVS_MISSING_REASON or "reason unknown"
    return (
        f"HikRobot cameras are not available: uc2_cam_py was built without the MVS SDK ({reason}); "
        "the other vendors are not affected. To add HikRobot support, put the MVS packages "
        "into External/hik and run `uv run fetch_mvs`, or point the CMake variable MVS_ROOT at a "
        "complete SDK, then reinstall uc2_cam_py (see External/hik/README.md)."
    )


@register_vendor
class HikRobotCamera(Camera):
    """Camera of the vendor HikRobot, driven through the MVS SDK.

    Always in a camera process of its own, the only place the SDK is loaded:
    ``separate_process=False`` raises ``ValueError``.

    Firmware units are converted to the interface units (ExposureTime is in
    microseconds on the camera, milliseconds here).

    ``temperature_c`` reads the GenICam node ``DeviceTemperature`` (the sensor's,
    if the camera has a ``DeviceTemperatureSelector``). Cooling is not supported
    yet: ``can_set_temperature`` is False, because the node names of HikRobot's
    cooled models are not documented in the SDK.
    """

    VENDOR = "HikRobot"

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
        if options:
            raise TypeError(f"unexpected options for {cls.VENDOR}: {', '.join(sorted(options))}")
        if not separate_process:
            raise ValueError(
                "HikRobot cameras only run in a process of their own, so that the MVS SDK never gets into this "
                "one: leave out separate_process=False (or defaults.SEPARATE_PROCESS = False). To debug the "
                "camera code, attach to the camera process: gdb -p <camera.process_id>"
            )
        return _process.open_camera(cls.VENDOR, connection_type, serial, index, {})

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
        return None if _hik.HAVE_MVS else no_mvs_message()

    def _model_info(self) -> dict[str, Any] | None:
        return MODELS.get(self.model)
