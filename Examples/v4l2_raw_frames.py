"""Raw images from a V4L2 camera (e.g. a USB webcam), exactly as the camera delivers them.

    uv run python Examples/v4l2_raw_frames.py             # the defaults below
    uv run python Examples/v4l2_raw_frames.py --list      # what the camera offers
    uv run python Examples/v4l2_raw_frames.py --help      # all options

Talks to the kernel's V4L2 interface directly (ioctl + mmap), so it needs neither
v4l2-ctl nor OpenCV, only numpy and tifffile, and runs on a Raspberry Pi as well.
Without ``--device`` it takes the first USB camera under ``/dev/v4l/by-id``: the
number of ``/dev/videoN`` changes when a camera is plugged in again, that name does
not. It streams NUM_FRAMES images in an uncompressed format and writes each one
unchanged to OUTPUT_DIR (``frame_000.yuyv``, ...), plus ``frames.json`` with the
format and the metadata of every frame. ``--tiff`` adds ``frames.tif`` to look at
the images: the brightness (Y) for YUV formats, the image itself otherwise.

A camera that regulates its exposure needs a moment after the start: the first
frames come black or white. SKIP_FRAMES of them are thrown away. Frames the
driver marks as broken (V4L2_BUF_FLAG_ERROR) are skipped as well.

Reading a YUYV frame back (two bytes per pixel: Y0 U Y1 V ...)::

    raw = np.fromfile("frame_000.yuyv", np.uint8).reshape(height, bytesperline)
    y = raw[:, 0:2 * width:2]             # brightness, full resolution
"""

from __future__ import annotations

import argparse
import ctypes as C
import errno
import fcntl
import json
import mmap
import os
import select
import sys
from itertools import pairwise
from pathlib import Path

import numpy as np
import tifffile

# ------------------------------------------------------------------ settings
# The defaults; each can be overridden on the command line (see --help).

DEVICE = None                                      # None: the first USB camera; or /dev/v4l/by-id/..., /dev/videoN
SIZE = (1920, 1080)                                # width, height; must be a size the camera offers
FOURCC = "YUYV"                                    # an uncompressed format, see RAW_FORMATS
FRAME_RATE = None                                  # images/s; None: the highest the camera offers
NUM_FRAMES = 10                                    # frames to save
SKIP_FRAMES = 60                                   # frames thrown away first (exposure settles)
OUTPUT_DIR = Path.cwd() / "Examples" / "V4L2Frames"

#: Uncompressed V4L2 formats this script saves: FourCC -> bytes per pixel.
RAW_FORMATS = {
    "YUYV": 2, "UYVY": 2,                          # YUV 4:2:2
    "GREY": 1, "Y10 ": 2, "Y12 ": 2, "Y16 ": 2,    # mono; 10/12 bit in 16-bit containers
    "RGB3": 3, "BGR3": 3,
    "BA81": 1, "GBRG": 1, "GRBG": 1, "RGGB": 1,    # Bayer 8 bit
    "BYR2": 2, "GB16": 2, "GR16": 2, "RG16": 2,    # Bayer 16 bit
}
#: Longest wait for the next frame, in seconds.
WAIT_TIMEOUT_S = 5.0
BUFFERS = 4

# ------------------------------------------------------------------ V4L2 (linux/videodev2.h)
# ctypes lays the structures out like the C compiler, so they fit x86_64 and aarch64 alike.

u8, u32, s32 = C.c_uint8, C.c_uint32, C.c_int32


class Capability(C.Structure):
    _fields_ = (("driver", C.c_char * 16), ("card", C.c_char * 32), ("bus_info", C.c_char * 32),
                ("version", u32), ("capabilities", u32), ("device_caps", u32), ("reserved", u32 * 3))


class FmtDesc(C.Structure):
    _fields_ = (("index", u32), ("type", u32), ("flags", u32), ("description", C.c_char * 32),
                ("pixelformat", u32), ("mbus_code", u32), ("reserved", u32 * 3))


class FrmSizeEnum(C.Structure):
    _fields_ = (("index", u32), ("pixel_format", u32), ("type", u32), ("u", u32 * 6), ("reserved", u32 * 2))


class FrmIvalEnum(C.Structure):
    _fields_ = (("index", u32), ("pixel_format", u32), ("width", u32), ("height", u32), ("type", u32),
                ("u", u32 * 6), ("reserved", u32 * 2))


class QueryCtrl(C.Structure):
    _fields_ = (("id", u32), ("type", u32), ("name", C.c_char * 32), ("minimum", s32), ("maximum", s32),
                ("step", s32), ("default_value", s32), ("flags", u32), ("reserved", u32 * 2))


class QueryMenu(C.Structure):
    _pack_ = 4
    _fields_ = (("id", u32), ("index", u32), ("name", C.c_char * 32), ("reserved", u32))


class Control(C.Structure):
    _fields_ = (("id", u32), ("value", s32))


class PixFormat(C.Structure):
    _fields_ = (("width", u32), ("height", u32), ("pixelformat", u32), ("field", u32), ("bytesperline", u32),
                ("sizeimage", u32), ("colorspace", u32), ("priv", u32), ("flags", u32), ("ycbcr_enc", u32),
                ("quantization", u32), ("xfer_func", u32))


class FormatUnion(C.Union):
    # The kernel union also holds pointers: their alignment places it after 'type'.
    _fields_ = (("pix", PixFormat), ("raw", u8 * 200), ("align", C.c_void_p))


class Format(C.Structure):
    _fields_ = (("type", u32), ("fmt", FormatUnion))


class Fract(C.Structure):
    _fields_ = (("numerator", u32), ("denominator", u32))


class CaptureParm(C.Structure):
    _fields_ = (("capability", u32), ("capturemode", u32), ("timeperframe", Fract), ("extendedmode", u32),
                ("readbuffers", u32), ("reserved", u32 * 4))


class ParmUnion(C.Union):
    _fields_ = (("capture", CaptureParm), ("raw", u8 * 200))


class StreamParm(C.Structure):
    _fields_ = (("type", u32), ("parm", ParmUnion))


class RequestBuffers(C.Structure):
    _fields_ = (("count", u32), ("type", u32), ("memory", u32), ("capabilities", u32), ("flags", u8),
                ("reserved", u8 * 3))


class Timeval(C.Structure):
    _fields_ = (("tv_sec", C.c_long), ("tv_usec", C.c_long))


class Timecode(C.Structure):
    _fields_ = (("type", u32), ("flags", u32), ("frames", u8), ("seconds", u8), ("minutes", u8),
                ("hours", u8), ("userbits", u8 * 4))


class BufferM(C.Union):
    _fields_ = (("offset", u32), ("userptr", C.c_ulong), ("planes", C.c_void_p), ("fd", s32))


class Buffer(C.Structure):
    _fields_ = (("index", u32), ("type", u32), ("bytesused", u32), ("flags", u32), ("field", u32),
                ("timestamp", Timeval), ("timecode", Timecode), ("sequence", u32), ("memory", u32),
                ("m", BufferM), ("length", u32), ("reserved2", u32), ("request_fd", s32))


def _ioc(direction: int, nr: int, struct: type) -> int:
    return (direction << 30) | (C.sizeof(struct) << 16) | (ord("V") << 8) | nr


QUERYCAP = _ioc(2, 0, Capability)
ENUM_FMT = _ioc(3, 2, FmtDesc)
S_FMT = _ioc(3, 5, Format)
REQBUFS = _ioc(3, 8, RequestBuffers)
QUERYBUF = _ioc(3, 9, Buffer)
QBUF = _ioc(3, 15, Buffer)
DQBUF = _ioc(3, 17, Buffer)
STREAMON = _ioc(1, 18, C.c_int)
STREAMOFF = _ioc(1, 19, C.c_int)
G_PARM = _ioc(3, 21, StreamParm)
S_PARM = _ioc(3, 22, StreamParm)
G_CTRL = _ioc(3, 27, Control)
QUERYCTRL = _ioc(3, 36, QueryCtrl)
QUERYMENU = _ioc(3, 37, QueryMenu)
ENUM_FRAMESIZES = _ioc(3, 74, FrmSizeEnum)
ENUM_FRAMEINTERVALS = _ioc(3, 75, FrmIvalEnum)

BUF_TYPE_VIDEO_CAPTURE, MEMORY_MMAP, FIELD_NONE = 1, 1, 1
CAP_VIDEO_CAPTURE, CAP_STREAMING, CAP_DEVICE_CAPS = 0x00000001, 0x04000000, 0x80000000
FMT_FLAG_COMPRESSED = 0x0001
BUF_FLAG_ERROR, BUF_FLAG_TIMESTAMP_MASK, BUF_FLAG_TIMESTAMP_MONOTONIC = 0x0040, 0xE000, 0x2000
BUF_FLAG_TSTAMP_SRC_SOE = 0x10000
CTRL_FLAG_DISABLED, CTRL_FLAG_INACTIVE, CTRL_FLAG_NEXT_CTRL = 0x0001, 0x0010, 0x80000000
CTRL_TYPE_MENU, CTRL_TYPE_CTRL_CLASS = 3, 6


def ioctl(fd: int, request: int, arg: C.Structure | C.c_int) -> None:
    fcntl.ioctl(fd, request, arg, True)


def fourcc(code: int) -> str:
    return bytes((code >> (8 * i)) & 0xFF for i in range(4)).decode("ascii", "replace")


def fourcc_code(name: str) -> int:
    b = name.ljust(4).encode("ascii")
    return b[0] | b[1] << 8 | b[2] << 16 | b[3] << 24


# ------------------------------------------------------------------ device


class Fail(SystemExit):
    """End the script with a message on stderr and exit code 1."""

    def __init__(self, message: str) -> None:
        print(f"v4l2_raw_frames: {message}", file=sys.stderr)
        super().__init__(1)


def capture_nodes() -> list[str]:
    """The /dev/v4l/by-id names of all image (index0) nodes, as a hint."""
    by_id = Path("/dev/v4l/by-id")
    return sorted(f"{p} -> {os.path.realpath(p)}" for p in by_id.glob("*-video-index0")) if by_id.is_dir() else []


def open_device(path: str) -> tuple[int, Capability]:
    try:
        fd = os.open(path, os.O_RDWR | os.O_NONBLOCK)
    except FileNotFoundError:
        raise Fail(f"{path} does not exist. Image nodes: {capture_nodes() or 'none found'}") from None
    except PermissionError:
        raise Fail(f"no access to {path}: add the user to the group 'video' (then log in again)") from None
    cap = Capability()
    try:
        ioctl(fd, QUERYCAP, cap)
    except OSError as exc:
        os.close(fd)
        raise Fail(f"{path} is no V4L2 device ({exc.strerror})") from None
    caps = cap.device_caps if cap.capabilities & CAP_DEVICE_CAPS else cap.capabilities
    if not caps & CAP_VIDEO_CAPTURE or not caps & CAP_STREAMING:
        os.close(fd)
        raise Fail(f"{path} delivers no images (e.g. the metadata node of a UVC camera). "
                   f"Image nodes: {capture_nodes() or 'none found'}")
    return fd, cap


def first_usb_camera() -> str:
    """The image node of the first USB camera, by its stable /dev/v4l/by-id name.

    The number of /dev/videoN changes when a camera is plugged in again; the by-id name does not.
    """
    by_id = Path("/dev/v4l/by-id")
    for link in sorted(by_id.glob("usb-*-video-index0")) if by_id.is_dir() else []:
        try:
            fd = os.open(link, os.O_RDWR | os.O_NONBLOCK)
        except OSError:
            continue
        try:
            cap = Capability()
            ioctl(fd, QUERYCAP, cap)
            caps = cap.device_caps if cap.capabilities & CAP_DEVICE_CAPS else cap.capabilities
            if caps & CAP_VIDEO_CAPTURE and caps & CAP_STREAMING:
                return str(link)
        except OSError:
            pass
        finally:
            os.close(fd)
    raise Fail("no USB camera found (nothing under /dev/v4l/by-id delivers images); give one with --device")


def usb_info(path: str) -> dict[str, str]:
    """USB serial number, speed etc. of the device behind ``path`` (empty if not USB)."""
    node = Path("/sys/class/video4linux") / Path(os.path.realpath(path)).name / "device"
    usb = node.resolve().parent if node.exists() else None
    info = {}
    for key in ("manufacturer", "product", "serial", "idVendor", "idProduct", "speed"):
        f = usb / key if usb is not None else None
        if f is not None and f.is_file():
            info[key] = f.read_text().strip()
    return info


def formats(fd: int) -> list[dict]:
    """Every format with its sizes and, per size, the frame rates (images/s)."""
    out = []
    for i in range(64):
        d = FmtDesc(index=i, type=BUF_TYPE_VIDEO_CAPTURE)
        try:
            ioctl(fd, ENUM_FMT, d)
        except OSError:
            break
        sizes = {}
        for j in range(256):
            s = FrmSizeEnum(index=j, pixel_format=d.pixelformat)
            try:
                ioctl(fd, ENUM_FRAMESIZES, s)
            except OSError:
                break
            if s.type != 1:   # stepwise / continuous: not listed by this script
                continue
            w, h = s.u[0], s.u[1]
            rates = []
            for k in range(64):
                iv = FrmIvalEnum(index=k, pixel_format=d.pixelformat, width=w, height=h)
                try:
                    ioctl(fd, ENUM_FRAMEINTERVALS, iv)
                except OSError:
                    break
                if iv.type == 1 and iv.u[0]:
                    rates.append(iv.u[1] / iv.u[0])
            sizes[(w, h)] = sorted(set(sizes.get((w, h), [])) | set(rates), reverse=True)
        out.append({"fourcc": fourcc(d.pixelformat), "description": d.description.decode(),
                    "compressed": bool(d.flags & FMT_FLAG_COMPRESSED), "sizes": sizes})
    return out


def controls(fd: int) -> list[str]:
    lines = []
    qc = QueryCtrl(id=CTRL_FLAG_NEXT_CTRL)
    while True:
        try:
            ioctl(fd, QUERYCTRL, qc)
        except OSError:
            break
        if not qc.flags & CTRL_FLAG_DISABLED and qc.type != CTRL_TYPE_CTRL_CLASS:
            c = Control(id=qc.id)
            try:
                ioctl(fd, G_CTRL, c)
                value = str(c.value)
            except OSError:
                value = "?"
            menu = ""
            if qc.type == CTRL_TYPE_MENU:
                names = []
                for m in range(qc.minimum, qc.maximum + 1):
                    qm = QueryMenu(id=qc.id, index=m)
                    try:
                        ioctl(fd, QUERYMENU, qm)
                        names.append(f"{m}={qm.name.decode()}")
                    except OSError:
                        pass
                menu = "  [" + ", ".join(names) + "]"
            inactive = "  (inactive)" if qc.flags & CTRL_FLAG_INACTIVE else ""
            lines.append(f"  {qc.name.decode():<34} {value:>6}   range {qc.minimum}..{qc.maximum} step {qc.step}, "
                         f"default {qc.default_value}{menu}{inactive}")
        qc.id |= CTRL_FLAG_NEXT_CTRL
    return lines


def print_list(path: str, cap: Capability, fmts: list[dict], fd: int) -> None:
    usb = usb_info(path)
    print(f"{path}: {cap.card.decode()} (driver {cap.driver.decode()}, {cap.bus_info.decode()})")
    if usb:
        print(f"  USB {usb.get('idVendor', '?')}:{usb.get('idProduct', '?')} serial {usb.get('serial', '-')}, "
              f"{usb.get('speed', '?')} Mbit/s")
    for f in fmts:
        kind = "compressed, not saved by this script" if f["compressed"] else "uncompressed"
        print(f"format {f['fourcc'].strip()}: {f['description']} ({kind})")
        for (w, h), rates in f["sizes"].items():
            print(f"  {w}x{h}: {', '.join(f'{r:g}' for r in rates)} images/s")
    print("controls:")
    print("\n".join(controls(fd)) or "  none")


# ------------------------------------------------------------------ capture


def choose(fmts: list[dict], name: str, size: tuple[int, int], rate: float | None) -> tuple[str, float]:
    """Check the request against what the camera offers; return the FourCC and the frame rate."""
    code = name.upper().ljust(4)
    offered = {f["fourcc"]: f for f in fmts}
    if code not in offered:
        raise Fail(f"the camera offers no {name}; it offers {', '.join(f.strip() for f in offered)}")
    if offered[code]["compressed"] or code not in RAW_FORMATS:
        raws = [f.strip() for f, d in offered.items() if not d["compressed"] and f in RAW_FORMATS]
        raise Fail(f"{name} is compressed or unknown, so no raw format; use one of {', '.join(raws) or 'none'}")
    sizes = offered[code]["sizes"]
    if size not in sizes:
        raise Fail(f"{name} comes in {', '.join(f'{w}x{h}' for w, h in sizes)}, not {size[0]}x{size[1]}")
    rates = sizes[size]
    if not rates:
        raise Fail(f"the camera names no frame rate for {name} {size[0]}x{size[1]}")
    if rate is None:
        return code, rates[0]
    if not any(abs(r - rate) < 1e-6 for r in rates):
        raise Fail(f"{name} {size[0]}x{size[1]} comes at {', '.join(f'{r:g}' for r in rates)} images/s, not {rate:g}")
    return code, rate


def luma(raw: np.ndarray, code: str, width: int, height: int, bpl: int) -> np.ndarray:
    """The viewable image of one frame: Y for YUV, the frame itself (RGB order) otherwise."""
    rows = raw.reshape(height, bpl)
    bpp = RAW_FORMATS[code]
    if code == "YUYV":
        return rows[:, 0:2 * width:2]
    if code == "UYVY":
        return rows[:, 1:2 * width:2]
    if bpp == 1:
        return rows[:, :width]
    if bpp == 2:
        return rows[:, :2 * width].copy().view("<u2")
    image = rows[:, :3 * width].reshape(height, width, 3)
    return image[..., ::-1] if code == "BGR3" else image


def clean(out_dir: Path) -> int:
    """Remove the files of an earlier run (only the names this script writes)."""
    old = [p for p in out_dir.glob("frame_*") if p.is_file()]
    old += [p for p in (out_dir / "frames.json", out_dir / "frames.tif") if p.is_file()]
    for p in old:
        p.unlink()
    return len(old)


def capture(fd: int, path: str, cap: Capability, code: str, size: tuple[int, int], rate: float,
            frames: int, skip: int, out_dir: Path, tiff: bool) -> None:
    f = Format(type=BUF_TYPE_VIDEO_CAPTURE)
    f.fmt.pix.width, f.fmt.pix.height = size
    f.fmt.pix.pixelformat, f.fmt.pix.field = fourcc_code(code), FIELD_NONE
    try:
        ioctl(fd, S_FMT, f)
    except OSError as exc:
        raise Fail("the camera is in use by another program" if exc.errno == errno.EBUSY
                   else f"cannot set the format: {exc.strerror}") from None
    pix = f.fmt.pix
    if (pix.width, pix.height, fourcc(pix.pixelformat)) != (*size, code):
        raise Fail(f"the driver chose {pix.width}x{pix.height} {fourcc(pix.pixelformat)} instead")
    sp = StreamParm(type=BUF_TYPE_VIDEO_CAPTURE)
    sp.parm.capture.timeperframe.numerator, sp.parm.capture.timeperframe.denominator = 1000, round(rate * 1000)
    ioctl(fd, S_PARM, sp)
    ioctl(fd, G_PARM, sp)
    tpf = sp.parm.capture.timeperframe
    applied_rate = tpf.denominator / tpf.numerator if tpf.numerator else rate

    rb = RequestBuffers(count=BUFFERS, type=BUF_TYPE_VIDEO_CAPTURE, memory=MEMORY_MMAP)
    ioctl(fd, REQBUFS, rb)
    maps = []
    for n in range(rb.count):
        b = Buffer(index=n, type=BUF_TYPE_VIDEO_CAPTURE, memory=MEMORY_MMAP)
        ioctl(fd, QUERYBUF, b)
        maps.append(mmap.mmap(fd, b.length, mmap.MAP_SHARED, mmap.PROT_READ | mmap.PROT_WRITE, offset=b.m.offset))
        ioctl(fd, QBUF, b)

    out_dir.mkdir(parents=True, exist_ok=True)
    removed = clean(out_dir)
    ext = code.strip().lower()
    records, settled, broken, constant = [], 0, 0, 0
    tif = tifffile.TiffWriter(out_dir / "frames.tif") if tiff else None
    try:
        try:
            ioctl(fd, STREAMON, C.c_int(BUF_TYPE_VIDEO_CAPTURE))
        except OSError as exc:
            if exc.errno == errno.ENOSPC:
                raise Fail(f"not enough USB bandwidth for {code.strip()} {size[0]}x{size[1]} at {applied_rate:g}/s: "
                           "use a USB 3 port, a smaller size or a lower frame rate") from None
            raise Fail(f"cannot start the stream: {exc.strerror}") from None
        while len(records) < frames:
            ready, _, _ = select.select([fd], [], [], WAIT_TIMEOUT_S)
            if not ready:
                raise Fail(f"no frame within {WAIT_TIMEOUT_S:g} s")
            b = Buffer(type=BUF_TYPE_VIDEO_CAPTURE, memory=MEMORY_MMAP)
            try:
                ioctl(fd, DQBUF, b)
            except BlockingIOError:
                continue
            except OSError as exc:
                raise Fail("the camera was unplugged" if exc.errno == errno.ENODEV
                           else f"reading a frame failed: {exc.strerror}") from None
            try:
                if b.flags & BUF_FLAG_ERROR or b.bytesused != pix.sizeimage:
                    broken += 1
                    continue
                if settled < skip:
                    settled += 1
                    continue
                name = f"frame_{len(records):03d}.{ext}"
                data = maps[b.index][: b.bytesused]
                (out_dir / name).write_bytes(data)
                view = luma(np.frombuffer(data, np.uint8), code, pix.width, pix.height, pix.bytesperline)
                constant += int(view.min() == view.max())
                if tif is not None:
                    tif.write(view, contiguous=True)
                records.append({"file": name, "sequence": b.sequence, "flags": b.flags,
                                "timestamp_ns": b.timestamp.tv_sec * 1_000_000_000 + b.timestamp.tv_usec * 1000})
            finally:
                ioctl(fd, QBUF, b)
    finally:
        try:
            ioctl(fd, STREAMOFF, C.c_int(BUF_TYPE_VIDEO_CAPTURE))
        except OSError:
            pass
        if tif is not None:
            tif.close()
        for m in maps:
            m.close()

    flags = records[0]["flags"] if records else 0
    meta = {
        "device": path, "device_node": os.path.realpath(path), "card": cap.card.decode(),
        "driver": cap.driver.decode(), "bus_info": cap.bus_info.decode(), "usb": usb_info(path),
        "fourcc": code.strip(), "width": pix.width, "height": pix.height, "bytesperline": pix.bytesperline,
        "sizeimage": pix.sizeimage, "colorspace": pix.colorspace, "ycbcr_enc": pix.ycbcr_enc,
        "quantization": pix.quantization, "frame_rate": applied_rate,
        "timestamp_clock": "monotonic" if flags & BUF_FLAG_TIMESTAMP_MASK == BUF_FLAG_TIMESTAMP_MONOTONIC
        else "unknown",
        "timestamp_source": "start of exposure" if flags & BUF_FLAG_TSTAMP_SRC_SOE else "end of frame",
        "skipped_for_settling": settled, "skipped_broken": broken, "frames": records,
    }
    (out_dir / "frames.json").write_text(json.dumps(meta, indent=2) + "\n")

    seq = [r["sequence"] for r in records]
    gaps = sum(b - a - 1 for a, b in pairwise(seq))
    ts = [r["timestamp_ns"] for r in records]
    interval = (ts[-1] - ts[0]) / (len(ts) - 1) / 1e6 if len(ts) > 1 else float("nan")
    if removed:
        print(f"removed {removed} files of an earlier run from {out_dir}")
    print(f"{cap.card.decode()} at {path}: {code.strip()} {pix.width}x{pix.height}, {applied_rate:g} images/s, "
          f"{pix.sizeimage} bytes per frame")
    print(f"saved {len(records)} frames to {out_dir} (+ frames.json{', frames.tif' if tiff else ''}); "
          f"thrown away: {settled} while settling, {broken} broken; {gaps} frames lost in between; "
          f"interval {interval:.1f} ms")
    if constant:
        print(f"warning: {constant} of the saved frames are uniform - the exposure may still be settling "
              "(raise --skip) or the lens is covered", file=sys.stderr)


# ------------------------------------------------------------------ main


def parse_args() -> argparse.Namespace:
    def size(text: str) -> tuple[int, int]:
        w, _, h = text.lower().partition("x")
        try:
            return int(w), int(h)
        except ValueError:
            raise argparse.ArgumentTypeError(f"expected WIDTHxHEIGHT, got {text!r}") from None

    p = argparse.ArgumentParser(description="Save raw frames of a V4L2 camera exactly as it delivers them.")
    p.add_argument("--device", default=DEVICE,
                   help="V4L2 device, e.g. /dev/v4l/by-id/...-video-index0 (default: the first USB camera)")
    p.add_argument("--size", type=size, default=SIZE, help=f"WIDTHxHEIGHT (default {SIZE[0]}x{SIZE[1]})")
    p.add_argument("--format", default=FOURCC, help=f"uncompressed FourCC (default {FOURCC})")
    p.add_argument("--frame-rate", type=float, default=FRAME_RATE, help="images/s (default: the highest offered)")
    p.add_argument("--frames", type=int, default=NUM_FRAMES, help=f"frames to save (default {NUM_FRAMES})")
    p.add_argument("--skip", type=int, default=SKIP_FRAMES,
                   help=f"frames thrown away first while the exposure settles (default {SKIP_FRAMES})")
    p.add_argument("--output", type=Path, default=OUTPUT_DIR, help=f"folder for the frames (default {OUTPUT_DIR})")
    p.add_argument("--tiff", action="store_true", help="also write frames.tif to look at the images")
    p.add_argument("--list", action="store_true", help="only list formats, sizes, frame rates and controls")
    args = p.parse_args()
    if args.frames < 1 or args.skip < 0:
        p.error("--frames must be >= 1 and --skip >= 0")
    return args


def main() -> int:
    args = parse_args()
    if args.device is None:
        args.device = first_usb_camera()
        print(f"camera: {args.device} -> {os.path.realpath(args.device)}")
    fd, cap = open_device(args.device)
    try:
        fmts = formats(fd)
        if args.list:
            print_list(args.device, cap, fmts, fd)
            return 0
        code, rate = choose(fmts, args.format, args.size, args.frame_rate)
        capture(fd, args.device, cap, code, args.size, rate, args.frames, args.skip, args.output, args.tiff)
        return 0
    finally:
        os.close(fd)


if __name__ == "__main__":
    sys.exit(main())
