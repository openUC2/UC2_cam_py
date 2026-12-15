"""``uv run fetch_touptek``: extract the ToupTek Toupcam SDK from its package.

The package ``External/touptek/toupcamsdk*.zip`` holds the SDK for every platform ToupTek supports
(about 280 MB). Only what the build and the runtime need on Linux goes into
``External/touptek/Toupcam``, in the layout of the package: the header, the library for x86_64
(``linux/x64``) and for 64-bit ARM with glibc (``linux/arm64/glibc``), and ToupTek's udev rule. The
version comes from the header (``/* Version: 60.32549.20260908 */``), not from the file name, so a
download that kept ToupTek's name ``toupcamsdk.zip`` works as well. The package is a third-party
download: only the members named below are read, each written to a fixed path; nothing in it is run.
"""

from __future__ import annotations

import re
import shutil
import zipfile
from collections.abc import Mapping
from pathlib import Path

from . import _root

HEADER = "inc/toupcam.h"
#: The libraries, by the architecture they are for.
LIBS: Mapping[str, str] = {"x86_64": "linux/x64/libtoupcam.so", "aarch64": "linux/arm64/glibc/libtoupcam.so"}
UDEV = "linux/udev/99-toupcam.rules"
VERSION = re.compile(rb"/\*\s*Version:\s*(?P<version>\d+(?:\.\d+)+)\s*\*/")
#: A member larger than this is not the file it claims to be (the libraries are 50-70 MB).
MAX_MEMBER_BYTES = 512 << 20


def _members(zf: zipfile.ZipFile) -> dict[str, zipfile.ZipInfo]:
    """The members needed, by their path in the extracted tree.

    The package has inc/ and linux/ at its top; a zip that was packed again may have them one
    folder deeper. Samples elsewhere in the package carry copies of the header: they do not count.
    """
    names = {info.filename: info for info in zf.infolist() if not info.is_dir()}
    prefixes = sorted((n.removesuffix(HEADER) for n in names if n.endswith(HEADER)), key=len)
    prefix = next((p for p in prefixes if re.fullmatch(r"(?:\./)?(?:[^/.][^/]*/)?", p)), None)
    if prefix is None:
        return {}
    wanted = (HEADER, *LIBS.values(), UDEV)
    return {name: names[prefix + name] for name in wanted if prefix + name in names}


def _version(zf: zipfile.ZipFile, header: zipfile.ZipInfo) -> str:
    with zf.open(header) as f:
        found = VERSION.search(f.read(4096))
    return found["version"].decode() if found else ""


def _key(version: str) -> tuple[int, ...]:
    return tuple(int(p) for p in version.split(".")) if version else ()


def _newest_package(folder: Path) -> tuple[Path, str] | None:
    """The package with the newest SDK version, and that version."""
    best: tuple[tuple[int, ...], Path, str] | None = None
    for path in sorted(folder.glob("toupcamsdk*.zip")):
        try:
            with zipfile.ZipFile(path) as zf:
                members = _members(zf)
                version = _version(zf, members[HEADER]) if HEADER in members else ""
        except (OSError, zipfile.BadZipFile) as e:
            print(f"fetch_touptek: skipping {path.name}: {e}")
            continue
        if best is None or _key(version) > best[0]:
            best = (_key(version), path, version)
    return (best[1], best[2]) if best else None


def _extract(package: Path, dest: Path) -> list[str]:
    """Extract the needed members into ``dest``; return their paths there."""
    files = []
    with zipfile.ZipFile(package) as zf:
        for target, info in _members(zf).items():
            if info.file_size > MAX_MEMBER_BYTES:
                continue
            out = dest / target
            out.parent.mkdir(parents=True, exist_ok=True)
            with zf.open(info) as src, out.open("wb") as dst:
                shutil.copyfileobj(src, dst, 1 << 20)
            out.chmod(0o755 if target.endswith(".so") else 0o644)
            files.append(target)
    return files


def main() -> int:
    folder = _root() / "External" / "touptek"
    found = _newest_package(folder) if folder.is_dir() else None
    if found is None:
        print(f"fetch_touptek: no Toupcam SDK package (toupcamsdk*.zip) in {folder} - see its README.md")
        return 1
    package, version = found
    print(f"fetch_touptek: {package.name} -> External/touptek/Toupcam", flush=True)

    staging = folder / "Toupcam.partial"
    shutil.rmtree(staging, ignore_errors=True)
    files = _extract(package, staging)
    archs = [arch for arch, lib in LIBS.items() if lib in files]
    problem = ""
    if HEADER not in files:
        problem = f"holds no {HEADER}"
    elif not version:
        problem = f"has no version line in its {HEADER}"
    elif not archs:
        problem = f"holds no {' or '.join(LIBS.values())}"
    if problem:
        print(f"fetch_touptek: {package.name} {problem}")
        shutil.rmtree(staging, ignore_errors=True)
        return 1
    (staging / "VERSION").write_text(f"sdk={version}\n")

    target = folder / "Toupcam"
    shutil.rmtree(target, ignore_errors=True)
    staging.rename(target)
    size = sum(f.stat().st_size for f in target.rglob("*") if f.is_file())
    print(f"fetch_touptek: Toupcam SDK {version} ({', '.join(archs)}), {size / 2**20:.0f} MiB in {target}")
    return 0
