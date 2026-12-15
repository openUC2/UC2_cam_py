"""Public data classes of uc2_cam_py: :class:`ImgData` and :class:`ImgMetaData`.

Both are plain ``@dataclass`` types, importable as
``from uc2_cam_py import ImgData, ImgMetaData`` and usable for type hints,
``isinstance`` checks and ``dataclasses.asdict``.
"""

from __future__ import annotations

import functools
import json
import math
import numbers
import re
from dataclasses import dataclass, field
from typing import Any, Literal

import numpy as np

from . import _hik, _logging

#: :meth:`ImgData.to_rgba` enlarges by at most this factor (``scale_width <= MAX_UPSCALE * width``).
MAX_UPSCALE = 8


@dataclass(eq=False)
class ImgData:
    """One image from the camera's ring buffer.

    ``data`` is a **zero-copy, read-only** numpy view onto the ring slot, always
    three-dimensional: shape ``(H, W, C)`` with C = 1 (mono, raw Bayer), 2 (raw
    YUV 4:2:2 of a V4L2 camera: Y and U/V for YUYV), 3 (RGB/BGR) or 4 (a
    polarization camera: one channel per angle, see
    ``Camera.polarization_angles_deg``), dtype ``uint8`` or ``uint16``. ``data[..., 0]`` is the 2D view of
    a single channel, again without a copy. The view keeps the buffer memory
    alive, also after the camera was closed. By default the camera does not
    recycle the slot while you hold the image, for at most ``wait_timeout_ms``
    (``start(full_policy="wait")``) - and so holds back the acquisition. Under
    ``full_policy="overwrite"``, or after that time, it may recycle the slot
    while you are still reading it: call :meth:`is_valid` *after* processing to
    know whether what you read was consistent. Use ``data.copy()`` to keep an
    image independently of the buffer, and :meth:`to_rgba` for an 8-bit RGBA display image (scaled if wanted).

    Timestamps are monotonic nanoseconds (``time.monotonic_ns()`` clock):

    Attributes:
        data: Pixel data (read-only view onto the ring slot).
        time_before_ns: When the frame reached the host (camera callback).
        time_after_ns: When the copy into the ring slot was complete.
        time_ns: Midpoint ``(time_before_ns + time_after_ns) // 2``.
        sequence: Global frame index within the recording session (0, 1, ...).
        slot: Ring-buffer slot (``sequence % buffer_size``).
    """

    data: np.ndarray
    time_before_ns: int
    time_after_ns: int
    time_ns: int
    sequence: int
    slot: int
    _handle: Any = field(default=None, repr=False, compare=False)

    def is_valid(self) -> bool:
        """Check whether the camera has not overwritten the slot since it was read.

        Returns:
            bool: True if ``data`` still holds exactly this frame. Always True
            for an ``ImgData`` that was not read from a camera.
        """
        return True if self._handle is None else bool(self._handle.still_valid())

    def _mark(self) -> Any:
        """Reference to this frame for ``wait_for_image`` that does not hold its slot."""
        return self._handle.mark()

    def to_rgba(
        self,
        scale_width: int | None = None,
        *,
        value_range: tuple[float, float] | Literal["auto"] | None = None,
        channels: int | tuple[int | None, int | None, int | None] | None = None,
        pixel_format: str | None = None,
    ) -> np.ndarray:
        """Convert the image to 8-bit RGBA for display, optionally scaled to a width.

        The conversion runs in C++ without the GIL (SSE4.1 on x86-64, NEON on
        aarch64). It reads the ring slot once and writes a new array; no other
        copy is made. Call :meth:`is_valid` afterwards, as after any processing
        of ``data``.

        Scaling is area averaging: each target pixel is the mean of the source
        area it covers, partly covered pixels by their share. This works for any
        factor and averages noise instead of dropping pixels. Enlarging repeats
        pixels; pixels on the border between two source pixels mix them. Bayer
        images are demosaiced (bilinear) first; YUV 4:2:2 images (``YUV422_8``,
        ``YUV422_8_UYVY``) are converted to colour with BT.601 (limited range).

        Args:
            scale_width: Target width in pixels, 1 .. ``MAX_UPSCALE * width``. The
                height follows the aspect ratio (rounded, at least 1). None or the
                image width: no scaling.
            value_range: ``(lo, hi)`` maps lo to 0 and hi to 255, values outside are
                clamped. ``"auto"``: the minimum and maximum of the converted
                image (over the shown channels); a flat image becomes black.
                None: the full range of the pixel format, e.g. 0..4095 for Mono12,
                0..65535 for uint16 data of unknown format.
            channels: Which source channels are shown. ``k``: grey from channel k.
                ``(r, g, b)``: channel indices for R, G, B, None for black. None:
                by the pixel format (BGR8 is swapped to RGB, YUV becomes colour,
                polarization images become grey, the mean of their four channels),
                otherwise grey from channel 0 for one or two channels and channels
                0, 1, 2 for three or more. Not allowed for Bayer formats; for YUV
                formats only ``0``: the luma Y as grey.
            pixel_format: E.g. ``"Mono12"``, ``"BayerRG8"``, ``"BGR8"``, ``"YUV422_8"``,
                ``"PolarMono8"``. None: the
                format of the camera session the image comes from; for an
                ``ImgData`` not read from a camera, it follows from dtype and
                channel count. An unknown name is logged as a warning (once) and
                treated like None.

        Returns:
            numpy.ndarray: A new, writable, C-contiguous ``uint8`` array of shape
            ``(H', W', 4)``: R, G, B and alpha 255.

        Raises:
            TypeError: ``data`` is not uint8/uint16, or an argument has the wrong type.
            ValueError: An argument is out of range, the pixel format does not
                fit ``data``, a Bayer image is smaller than 2 x 2, or a YUV image
                has an odd width.
        """
        args = self._to_rgba_args(scale_width, value_range=value_range, channels=channels, pixel_format=pixel_format)
        return _hik.to_rgba(*args)

    def _to_rgba_args(
        self,
        scale_width: int | None = None,
        *,
        value_range: tuple[float, float] | Literal["auto"] | None = None,
        channels: int | tuple[int | None, int | None, int | None] | None = None,
        pixel_format: str | None = None,
    ) -> tuple[Any, ...]:
        """The checked arguments of ``_hik.to_rgba`` for :meth:`to_rgba`.

        Separate so that ``Examples/CharacterizePerformance.py`` can convert the
        same image with ``kernels="scalar"`` too.
        """
        data = np.asarray(self.data)
        if data.dtype != np.uint8 and data.dtype != np.uint16:
            raise TypeError(f"to_rgba needs uint8 or uint16 data, got {data.dtype}")
        if data.ndim == 2:
            data = data[:, :, np.newaxis]
        if data.ndim != 3 or 0 in data.shape:
            raise ValueError(f"to_rgba needs an (H, W) or (H, W, C) image, got shape {data.shape}")
        height, width, nch = data.shape

        fmt = self._resolve_format(pixel_format, data)
        bits = fmt.bits if fmt is not None else 8 * data.itemsize
        layout, channel_map = _layout_and_map(channels, nch, fmt)
        if layout.startswith("yuv422") and width % 2:
            raise ValueError(f"a YUV 4:2:2 image needs an even width, got {width}")
        lo, hi, auto = _value_range(value_range, bits)
        out_width, out_height = _target_size(scale_width, width, height)
        return (np.ascontiguousarray(data), layout, channel_map, out_width, out_height, lo, hi, auto)

    def _resolve_format(self, pixel_format: str | None, data: np.ndarray) -> _PixelFormat | None:
        if pixel_format is not None and not isinstance(pixel_format, str):
            raise TypeError(f"pixel_format must be a str or None, got {type(pixel_format).__name__}")
        name = pixel_format
        if name is None and self._handle is not None:
            comment = getattr(self._handle, "comment", None)
            name = _format_from_comment(comment) if isinstance(comment, str) else None
        if name is None:
            return None
        fmt = _parse_pixel_format(name)
        if fmt is None:
            _warn_unknown_format(name)
            return None
        dtype = np.dtype(np.uint8 if fmt.bits == 8 else np.uint16)
        if data.dtype != dtype or data.shape[2] != fmt.channels:
            raise ValueError(
                f"pixel format {name} needs {fmt.channels} channel(s) of {dtype.name}, "
                f"got {data.shape[2]} of {data.dtype}"
            )
        return fmt

    @classmethod
    def _from_handle(cls, handle: Any) -> ImgData:
        before = int(handle.ts_before_ns)
        after = int(handle.ts_after_ns)
        return cls(
            data=handle.array,
            time_before_ns=before,
            time_after_ns=after,
            time_ns=(before + after) // 2,
            sequence=int(handle.sequence),
            slot=int(handle.slot),
            _handle=handle,
        )


# --------------------------------------------------------------- to_rgba helpers


@dataclass(frozen=True)
class _PixelFormat:
    layout: str                        #: "channels", "mean", "bayer_rg|gr|gb|bg" or "yuv422_yuyv|uyvy"
    bits: int                          #: significant bits per sample
    channels: int                      #: samples per pixel
    channel_map: tuple[int, int, int]  #: default source channel of R, G, B


_FORMAT_RE = re.compile(
    r"Mono(?P<mono>8|10|12|14|16)|Bayer(?P<bayer>RG|GR|GB|BG)(?P<bbits>8|10|12|16)|(?P<rgb>RGB|BGR)8"
    r"|(?P<yuv>YUV422_8(?P<uyvy>_UYVY)?)|PolarMono(?P<polar>8|10|12)"
)


@functools.lru_cache(maxsize=64)
def _parse_pixel_format(name: str) -> _PixelFormat | None:
    """The formats a camera can store (CameraBase pixelLayout), None for any other name."""
    m = _FORMAT_RE.fullmatch(name)
    if m is None:
        return None
    if m["mono"]:
        return _PixelFormat("channels", int(m["mono"]), 1, (0, 0, 0))
    if m["bayer"]:
        return _PixelFormat("bayer_" + m["bayer"].lower(), int(m["bbits"]), 1, (0, 0, 0))
    if m["yuv"]:
        # channel_map: where Y sits, for channels=0 (luma only).
        return _PixelFormat("yuv422_uyvy", 8, 2, (1, 1, 1)) if m["uyvy"] else _PixelFormat("yuv422_yuyv", 8, 2, (0, 0, 0))
    if m["polar"]:
        return _PixelFormat("mean", int(m["polar"]), 4, (0, 0, 0))   # grey: the mean over the angles
    return _PixelFormat("channels", 8, 3, (0, 1, 2) if m["rgb"] == "RGB" else (2, 1, 0))


@functools.lru_cache(maxsize=16)
def _format_from_comment(comment: str) -> str | None:
    """``pixel_format`` of a session comment (JSON of ``Camera._session_comment``): parsed once per session."""
    try:
        info = json.loads(comment)
    except ValueError:
        return None
    name = info.get("pixel_format") if isinstance(info, dict) else None
    return name if isinstance(name, str) else None


@functools.lru_cache(maxsize=64)
def _warn_unknown_format(name: str) -> None:
    """Warn once per name, not for every frame of a live view."""
    _logging.active_logger().warning(
        f"ImgData.to_rgba: unknown pixel format {name!r} - shown by its dtype and channel count"
    )


def _is_int(value: Any) -> bool:
    return isinstance(value, numbers.Integral) and not isinstance(value, bool)


def _is_real(value: Any) -> bool:
    return isinstance(value, numbers.Real) and not isinstance(value, bool)


def _channel(value: Any, nch: int) -> int:
    if not _is_int(value):
        raise TypeError(f"a channel index must be an int or None, got {type(value).__name__}")
    if not 0 <= value < nch:
        raise ValueError(f"channel index {value} out of range for an image with {nch} channel(s)")
    return int(value)


def _layout_and_map(channels: Any, nch: int, fmt: _PixelFormat | None) -> tuple[str, tuple[int, int, int]]:
    """The colour layout and the source channel shown as R, G, B (-1 = black)."""
    if fmt is not None and fmt.layout.startswith("yuv422"):
        if channels is None:
            return fmt.layout, (0, 0, 0)    # converted to colour; the map is not used
        if _is_int(channels) and channels == 0:
            return "channels", fmt.channel_map   # luma only: grey from the Y channel
        raise ValueError("for a YUV 4:2:2 format, channels must be None (colour) or 0 (luma)")
    if fmt is not None and fmt.layout == "mean":
        if channels is None:
            return "mean", (0, 0, 0)        # the map is not used
        return "channels", _channel_map(channels, nch, None)
    return (fmt.layout if fmt is not None else "channels"), _channel_map(channels, nch, fmt)


def _channel_map(channels: Any, nch: int, fmt: _PixelFormat | None) -> tuple[int, int, int]:
    """Source channel shown as R, G, B; -1 = black."""
    if fmt is not None and fmt.layout != "channels":
        if channels is not None:
            raise ValueError("channels cannot be chosen for a Bayer format (it has one channel)")
        return (0, 0, 0)
    if channels is None:
        if fmt is not None:
            return fmt.channel_map
        return (0, 0, 0) if nch < 3 else (0, 1, 2)
    if _is_int(channels):
        k = _channel(channels, nch)
        return (k, k, k)
    if isinstance(channels, (tuple, list)) and len(channels) == 3:
        r, g, b = (-1 if c is None else _channel(c, nch) for c in channels)
        return (r, g, b)
    raise TypeError("channels must be an int, a tuple (r, g, b) of int or None, or None")


def _value_range(value_range: Any, bits: int) -> tuple[float, float, bool]:
    """(lo, hi, auto) for the C++ conversion."""
    if value_range is None:
        return 0.0, float(2**bits - 1), False
    if isinstance(value_range, str):
        if value_range == "auto":
            return 0.0, 1.0, True
        raise ValueError(f"value_range must be (lo, hi), 'auto' or None, got {value_range!r}")
    if isinstance(value_range, (tuple, list)) and len(value_range) == 2 and all(_is_real(v) for v in value_range):
        lo, hi = float(value_range[0]), float(value_range[1])
        if not (math.isfinite(lo) and math.isfinite(hi)) or hi <= lo:
            raise ValueError(f"value_range needs finite lo < hi, got {value_range!r}")
        return lo, hi, False
    raise TypeError(f"value_range must be (lo, hi), 'auto' or None, got {type(value_range).__name__}")


def _target_size(scale_width: Any, width: int, height: int) -> tuple[int, int]:
    """(width, height) of the result; the height keeps the aspect ratio, rounded half up."""
    if scale_width is None:
        return width, height
    if not _is_int(scale_width):
        raise TypeError(f"scale_width must be an int or None, got {type(scale_width).__name__}")
    target = int(scale_width)
    if not 1 <= target <= MAX_UPSCALE * width:
        raise ValueError(f"scale_width must be 1..{MAX_UPSCALE * width} for a width of {width}, got {target}")
    if target == width:
        return width, height
    return target, max(1, (2 * height * target + width) // (2 * width))


_DTYPE_BY_DEPTH = {1: "uint8", 2: "uint16", 8: "float64"}


@dataclass(frozen=True)
class ImgMetaData:
    """Metadata of a recording session: all fields of ``UC2_SessionHeader``.

    The same header starts every ``.uc2rb`` file on disk.

    Attributes:
        magic: File magic, ``"UC2RB"``.
        format_version: Version of the container format.
        header_bytes: Size of the session header in bytes.
        width: Image width in pixels (after ROI and binning).
        height: Image height in pixels.
        channels: Channels per pixel (1, 2, 3 or 4, see :class:`ImgData`).
        depth: Bytes per sample (1 = uint8, 2 = uint16).
        frame_bytes: Bytes of one image (width * height * channels * depth).
        slot_count: Number of ring-buffer slots.
        layout_version: Version of the shared-memory layout.
        start_wall_ns: UTC epoch nanoseconds at the session start.
        start_mono_ns: Monotonic nanoseconds at the same instant (anchor for
            converting ``ImgData`` times to absolute time).
        slot_stride: Payload stride between slots in bytes.
        camera_id: ``"<model>-<serial>"``.
        comment: JSON with the camera settings at the session start.
        software_version: Version of uc2_cam_py that wrote the session (``""`` in
            files written before 1.0.0).
    """

    magic: str
    format_version: int
    header_bytes: int
    width: int
    height: int
    channels: int
    depth: int
    frame_bytes: int
    slot_count: int
    layout_version: int
    start_wall_ns: int
    start_mono_ns: int
    slot_stride: int
    camera_id: str
    comment: str
    software_version: str

    @property
    def dtype(self) -> str:
        """str: numpy dtype name of the samples (``"uint8"``, ``"uint16"``)."""
        return _DTYPE_BY_DEPTH.get(self.depth, "uint8")

    def wall_time_ns(self, monotonic_ns: int) -> int:
        """Convert a monotonic timestamp of this session to UTC epoch nanoseconds.

        Args:
            monotonic_ns: e.g. ``ImgData.time_ns``.

        Returns:
            int: UTC nanoseconds since the Unix epoch.
        """
        return self.start_wall_ns + (monotonic_ns - self.start_mono_ns)

    @classmethod
    def _from_dict(cls, d: dict[str, Any] | None) -> ImgMetaData | None:
        return None if d is None else cls(**d)
