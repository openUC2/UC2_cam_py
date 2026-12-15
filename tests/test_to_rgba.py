"""ImgData.to_rgba(): 8-bit RGBA display image, scaled by area averaging (C++, SIMD)."""

from __future__ import annotations

import json

import numpy as np
import pytest

from uc2_cam_py import ImgData, _hik, _logging
from uc2_cam_py.data import MAX_UPSCALE, _warn_unknown_format

from conftest import wait_for_frames


def _img(data: np.ndarray, handle: object = None) -> ImgData:
    return ImgData(data=data, time_before_ns=0, time_after_ns=0, time_ns=0, sequence=0, slot=0, _handle=handle)


class _FakeHandle:
    """Stands in for an ImageHandle: only the session comment is used."""

    def __init__(self, pixel_format: str) -> None:
        self.comment = json.dumps({"vendor": "Simulated", "pixel_format": pixel_format})

    def still_valid(self) -> bool:
        return True


def _area_weights(n: int, m: int) -> np.ndarray:
    """(m, n) matrix of the area weights, in exact rational arithmetic as float64."""
    w = np.zeros((m, n))
    for j in range(m):
        lo, hi = j * n, (j + 1) * n
        for i in range(lo // m, -(-hi // m)):
            w[j, i] = (min(hi, (i + 1) * m) - max(lo, i * m)) / n
    return w


def _reference(data: np.ndarray, out_w: int, out_h: int, lo: float, hi: float,
               channel_map: tuple[int, int, int]) -> np.ndarray:
    """numpy model of the conversion for interleaved channels."""
    h, w, nch = data.shape
    wy, wx = _area_weights(h, out_h), _area_weights(w, out_w)
    planes = data.astype(np.float64)
    scaled = np.stack([wy @ planes[..., c] @ wx.T for c in range(nch)], axis=-1)
    mapped = np.floor(np.clip((scaled - lo) * (255.0 / (hi - lo)) + 0.5, 0, 255)).astype(np.uint8)
    out = np.zeros((out_h, out_w, 4), np.uint8)
    for c, src in enumerate(channel_map):
        if src >= 0:
            out[..., c] = mapped[..., src]
    out[..., 3] = 255
    return out


def _assert_close(got: np.ndarray, expected: np.ndarray) -> None:
    """float32 in C++ against float64 here: at most 1 apart, alpha exact."""
    assert got.shape == expected.shape
    assert np.abs(got.astype(int) - expected.astype(int)).max() <= 1
    assert (got[..., 3] == 255).all()


def _mosaic(pattern: str, w: int, h: int, rgb: tuple[int, int, int], dtype) -> np.ndarray:
    """A one-coloured scene as Bayer mosaic; pattern e.g. "RG" = first row R G, second G B."""
    sites = {"RG": "RGGB", "GR": "GRBG", "GB": "GBRG", "BG": "BGGR"}[pattern]
    value = {"R": rgb[0], "G": rgb[1], "B": rgb[2]}
    m = np.empty((h, w), dtype)
    for y in range(h):
        for x in range(w):
            m[y, x] = value[sites[2 * (y % 2) + (x % 2)]]
    return m


# --------------------------------------------------------------- camera images


@pytest.mark.parametrize("separate_process", [True, False], ids=["process", "in-process"])
@pytest.mark.parametrize("pixel_format, maximum", [("Mono8", 255), ("Mono16", 65535)])
def test_camera_image_converts_to_a_new_grey_rgba_array(open_camera, separate_process, pixel_format, maximum) -> None:
    cam = open_camera(start_on_init=True, pixel_format=pixel_format, separate_process=separate_process)
    wait_for_frames(cam, 2)
    cam.stop()   # the slot keeps its frame until the next start
    img = cam.get_last_image()
    out = img.to_rgba()
    h, w, _ = img.data.shape
    assert out.shape == (h, w, 4)
    assert out.dtype == np.uint8
    assert out.flags.c_contiguous and out.flags.writeable
    assert not np.shares_memory(out, img.data)
    assert (out[..., 0] == out[..., 1]).all() and (out[..., 1] == out[..., 2]).all()
    _assert_close(out, _reference(img.data, w, h, 0, maximum, (0, 0, 0)))
    assert img.is_valid()


def test_camera_image_scaled_to_a_width(sim_camera) -> None:
    sim_camera.start()
    wait_for_frames(sim_camera, 2)
    sim_camera.stop()
    img = sim_camera.get_last_image()
    h, w, _ = img.data.shape   # 200 x 400
    for width in (200, 100, 130, 800):
        out = img.to_rgba(width)
        expected_h = max(1, (2 * h * width + w) // (2 * w))
        _assert_close(out, _reference(img.data, width, expected_h, 0, 65535, (0, 0, 0)))


def test_works_with_every_camera(camera) -> None:
    """Also on the HikRobot camera (marker hardware): its format comes from the session."""
    camera.start()
    wait_for_frames(camera, 2)
    camera.stop()
    img = camera.get_last_image()
    h, w, _ = img.data.shape
    out = img.to_rgba(min(320, w))
    assert out.shape == (max(1, (2 * h * min(320, w) + w) // (2 * w)), min(320, w), 4)
    assert out.dtype == np.uint8 and (out[..., 3] == 255).all()


# --------------------------------------------------------------- scaling


@pytest.mark.parametrize("width", [53, 26, 13, 20, 7, 1, 106, 61])
def test_area_averaging_matches_the_numpy_model(width) -> None:
    rng = np.random.default_rng(width)
    data = rng.integers(0, 4096, size=(37, 53, 1), dtype=np.uint16)
    out = _img(data).to_rgba(width, pixel_format="Mono12")
    height = max(1, (2 * 37 * width + 53) // (2 * 53))
    _assert_close(out, _reference(data, width, height, 0, 4095, (0, 0, 0)))


def test_height_follows_the_aspect_ratio_rounded_and_at_least_one() -> None:
    data = np.zeros((200, 400, 1), np.uint8)
    assert _img(data).to_rgba(100).shape == (50, 100, 4)
    assert _img(data).to_rgba(1).shape == (1, 1, 4)       # 0.5 rounds up
    assert _img(data).to_rgba(400).shape == (200, 400, 4)  # the width itself: no scaling
    assert _img(np.zeros((3, 400), np.uint8)).to_rgba(100).shape == (1, 100, 4)   # 0.75
    assert _img(np.zeros((5, 4), np.uint8)).to_rgba(4 * MAX_UPSCALE).shape == (40, 32, 4)


def test_two_dimensional_data_counts_as_one_channel() -> None:
    data = np.arange(12, dtype=np.uint8).reshape(3, 4)
    out = _img(data).to_rgba()
    assert (out[..., 0] == data).all()


# --------------------------------------------------------------- formats and channels


@pytest.mark.parametrize("pixel_format, maximum", [("Mono10", 1023), ("Mono12", 4095), ("Mono14", 16383)])
def test_the_highest_value_of_a_format_is_white(pixel_format, maximum) -> None:
    data = np.full((4, 4, 1), maximum, np.uint16)
    assert (_img(data, _FakeHandle(pixel_format)).to_rgba()[..., 0] == 255).all()
    assert (_img(data // 2, _FakeHandle(pixel_format)).to_rgba()[..., 0] == 127).all()


def test_pixel_format_of_the_session_sets_the_range() -> None:
    data = np.full((4, 4, 1), 4095, np.uint16)
    assert (_img(data, _FakeHandle("Mono12")).to_rgba()[..., 0] == 255).all()
    assert (_img(data).to_rgba()[..., 0] == 16).all()               # without a format: 0..65535
    assert (_img(data).to_rgba(pixel_format="Mono12")[..., 0] == 255).all()
    assert (_img(data, _FakeHandle("Mono12")).to_rgba(pixel_format="Mono16")[..., 0] == 16).all()


def test_bgr_is_swapped_and_channels_pick_and_blank() -> None:
    data = np.zeros((3, 5, 3), np.uint8)
    data[...] = (10, 20, 30)
    assert tuple(_img(data).to_rgba()[0, 0]) == (10, 20, 30, 255)
    assert tuple(_img(data).to_rgba(pixel_format="BGR8")[0, 0]) == (30, 20, 10, 255)
    assert tuple(_img(data, _FakeHandle("BGR8")).to_rgba()[0, 0]) == (30, 20, 10, 255)
    assert tuple(_img(data).to_rgba(channels=1)[0, 0]) == (20, 20, 20, 255)
    assert tuple(_img(data).to_rgba(channels=(None, 2, 0))[0, 0]) == (0, 30, 10, 255)


@pytest.mark.parametrize("nch, channels, expected", [
    (2, None, (50, 50, 50)),             # grey from channel 0 (YUYV: the luma)
    (2, (0, 1, None), (50, 60, 0)),
    (4, None, (50, 60, 70)),             # the first three
    (5, None, (50, 60, 70)),
    (5, (4, None, 0), (90, 0, 50)),
    (5, 3, (80, 80, 80)),
])
def test_any_channel_count(nch, channels, expected) -> None:
    data = np.zeros((4, 21, nch), np.uint16)
    data[...] = np.arange(nch) * 10 + 50
    out = _img(data).to_rgba(channels=channels, value_range=(0, 255))
    assert (out[..., :3] == expected).all()
    assert (out[..., 3] == 255).all()


@pytest.mark.parametrize("pattern", ["RG", "GR", "GB", "BG"])
def test_bayer_mosaic_is_demosaiced_to_colour(pattern) -> None:
    rgb = (200, 100, 50)
    data = _mosaic(pattern, 41, 9, rgb, np.uint8)
    out = _img(data).to_rgba(pixel_format=f"Bayer{pattern}8")
    assert (out[..., :3] == rgb).all()                                  # also at the borders
    # 12 bit from the session format, shrunk to half the width.
    data12 = _mosaic(pattern, 40, 10, (3200, 1600, 800), np.uint16)
    half = _img(data12, _FakeHandle(f"Bayer{pattern}12")).to_rgba(20)
    expected = np.floor(np.array([3200, 1600, 800]) * 255 / 4095 + 0.5)
    assert np.abs(half[..., :3].astype(int) - expected).max() <= 1


def _yuv_reference(data: np.ndarray, uyvy: bool) -> np.ndarray:
    """numpy model of YUV 4:2:2 -> RGB (BT.601, limited range); a pixel pair shares U and V."""
    y = data[..., 1 if uyvy else 0].astype(np.float64)
    c = data[..., 0 if uyvy else 1].astype(np.float64)        # U, V, U, V, ... along a row
    u, v = np.repeat(c[:, 0::2], 2, axis=1), np.repeat(c[:, 1::2], 2, axis=1)
    yy, cb, cr = (y - 16) * 1.164383, u - 128, v - 128
    rgb = np.stack([yy + 1.596027 * cr, yy - 0.391762 * cb - 0.812968 * cr, yy + 2.017232 * cb], axis=-1)
    out = np.full((*data.shape[:2], 4), 255, np.uint8)
    out[..., :3] = np.floor(np.clip(rgb + 0.5, 0, 255))
    return out


@pytest.mark.parametrize("pixel_format", ["YUV422_8", "YUV422_8_UYVY"])
def test_yuv422_is_converted_to_colour_and_channel_0_shows_the_luma(pixel_format) -> None:
    data = np.random.default_rng(3).integers(16, 240, (6, 10, 2), dtype=np.uint8)
    uyvy = pixel_format.endswith("UYVY")
    _assert_close(_img(data).to_rgba(pixel_format=pixel_format), _yuv_reference(data, uyvy))
    # The format of the camera session, and the luma alone (YUYV: channel 0, UYVY: channel 1).
    from_session = _img(data, _FakeHandle(pixel_format))
    _assert_close(from_session.to_rgba(), _yuv_reference(data, uyvy))
    luma = from_session.to_rgba(channels=0)
    y = data[..., 1 if uyvy else 0]
    assert all((luma[..., c] == y).all() for c in range(3))


def test_yuv422_takes_no_other_channels_an_even_width_and_two_channels() -> None:
    with pytest.raises(ValueError, match="channels must be None"):
        _img(np.zeros((2, 4, 2), np.uint8)).to_rgba(pixel_format="YUV422_8", channels=1)
    with pytest.raises(ValueError, match="even width"):
        _img(np.zeros((2, 5, 2), np.uint8)).to_rgba(pixel_format="YUV422_8")
    with pytest.raises(ValueError, match="needs 2 channel"):
        _img(np.zeros((2, 4, 1), np.uint8)).to_rgba(pixel_format="YUV422_8")


@pytest.mark.parametrize("pixel_format, dtype, maximum",
                         [("PolarMono8", np.uint8, 255), ("PolarMono10", np.uint16, 1023),
                          ("PolarMono12", np.uint16, 4095)])
def test_polarization_images_show_the_mean_of_their_channels(pixel_format, dtype, maximum) -> None:
    rng = np.random.default_rng(3)
    data = rng.integers(0, maximum + 1, size=(20, 30, 4), dtype=dtype)
    mean = data.astype(np.float64).mean(axis=2, keepdims=True)
    img = _img(data, _FakeHandle(pixel_format))
    for width, height in ((30, 20), (13, 9)):
        _assert_close(img.to_rgba(width), _reference(mean, width, height, 0, maximum, (0, 0, 0)))
    # One angle as grey, or three of them as colours.
    _assert_close(img.to_rgba(channels=2), _reference(data, 30, 20, 0, maximum, (2, 2, 2)))
    _assert_close(img.to_rgba(channels=(0, None, 3)), _reference(data, 30, 20, 0, maximum, (0, -1, 3)))
    with pytest.raises(ValueError):
        img.to_rgba(channels=4)
    with pytest.raises(ValueError, match="needs 4 channel"):
        _img(data[..., :3]).to_rgba(pixel_format=pixel_format)


def test_value_range_tuple_and_auto() -> None:
    data = np.arange(1000, 1101, dtype=np.uint16).reshape(1, 101)
    tup = _img(data).to_rgba(value_range=(1000, 1100))
    auto = _img(data).to_rgba(value_range="auto")
    assert tup[0, 0, 0] == 0 and tup[0, 100, 0] == 255
    assert (auto == tup).all()
    assert _img(data).to_rgba(value_range=[1050, 1100])[0, 40, 0] == 0    # clamped below lo
    assert (_img(np.full((5, 5), 7, np.uint8)).to_rgba(value_range="auto")[..., :3] == 0).all()   # flat


def test_unknown_pixel_format_is_logged_once_and_ignored(rec_logger) -> None:
    _warn_unknown_format.cache_clear()
    _logging.set_active_logger(_logging.LoggerAdapter(rec_logger))
    try:
        data = np.full((2, 2, 1), 255, np.uint8)
        for _ in range(3):
            out = _img(data).to_rgba(pixel_format="Fancy10p")
            assert (out[..., 0] == 255).all()   # by dtype: 0..255
    finally:
        _logging.set_active_logger(None)
    warnings = [m for m in rec_logger.messages("WARNING") if "Fancy10p" in m]
    assert len(warnings) == 1


# --------------------------------------------------------------- errors


@pytest.mark.parametrize("kwargs, error", [
    (dict(scale_width=True), TypeError),
    (dict(scale_width=1.5), TypeError),
    (dict(scale_width="10"), TypeError),
    (dict(scale_width=0), ValueError),
    (dict(scale_width=-3), ValueError),
    (dict(scale_width=10 * MAX_UPSCALE + 1), ValueError),
    (dict(value_range=(5, 5)), ValueError),
    (dict(value_range=(0, float("inf"))), ValueError),
    (dict(value_range="max"), ValueError),
    (dict(value_range=3), TypeError),
    (dict(value_range=(1, 2, 3)), TypeError),
    (dict(value_range=(True, 2)), TypeError),
    (dict(channels=1), ValueError),
    (dict(channels=(0, 0)), TypeError),
    (dict(channels=1.0), TypeError),
    (dict(channels=(0, 3, 0)), ValueError),
    (dict(pixel_format=12), TypeError),
    (dict(pixel_format="Mono12"), ValueError),     # uint8 data
    (dict(pixel_format="RGB8"), ValueError),       # one channel
    (dict(pixel_format="BayerRG8", channels=0), ValueError),
])
def test_invalid_arguments_are_rejected(kwargs, error) -> None:
    with pytest.raises(error):
        _img(np.zeros((4, 10, 1), np.uint8)).to_rgba(**kwargs)


@pytest.mark.parametrize("data, error", [
    (np.zeros((4, 4), np.float64), TypeError),
    (np.zeros((4, 4), np.int16), TypeError),
    (np.zeros((4, 4), ">u2"), TypeError),               # not native byte order
    (np.zeros((4,), np.uint8), ValueError),
    (np.zeros((0, 4, 1), np.uint8), ValueError),
    (np.zeros((4, 4, 0), np.uint8), ValueError),
])
def test_unsupported_data_is_rejected(data, error) -> None:
    with pytest.raises(error):
        _img(data).to_rgba()


def test_bayer_needs_two_by_two_pixels() -> None:
    with pytest.raises(ValueError, match="2 x 2"):
        _img(np.zeros((1, 6), np.uint8)).to_rgba(pixel_format="BayerRG8")


def test_non_contiguous_data_is_converted_too() -> None:
    data = np.arange(60, dtype=np.uint8).reshape(6, 10)[:, ::2]
    assert (_img(data).to_rgba()[..., 0] == data).all()


# --------------------------------------------------------------- SIMD kernels


@pytest.mark.parametrize("layout, nch, channel_map", [
    ("channels", 1, (0, 0, 0)),
    ("channels", 3, (2, 1, 0)),
    ("channels", 5, (4, -1, 1)),
    ("bayer_rg", 1, (0, 0, 0)),
    ("bayer_bg", 1, (0, 0, 0)),
])
@pytest.mark.parametrize("size", [(37, 53), (64, 48), (106, 61)])
def test_simd_and_scalar_kernels_give_the_same_image(layout, nch, channel_map, size) -> None:
    rng = np.random.default_rng(nch)
    src = rng.integers(0, 4096, size=(47, 53, nch), dtype=np.uint16)
    for auto in (False, True):
        args = (src, layout, channel_map, size[0], size[1], 10.0, 4000.0, auto)
        assert (_hik.to_rgba(*args) == _hik.to_rgba(*args, kernels="scalar")).all()
    assert _hik.convert_kernels() in ("sse4.1", "neon", "scalar")
