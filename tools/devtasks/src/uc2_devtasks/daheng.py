"""``uv run fetch_daheng``: extract the Daheng Galaxy SDK from its Linux packages.

A package ``External/daheng/Galaxy_Linux-<arch>_Gige-U3_<...>_<version>.zip`` holds
``Galaxy_camera.run``: a shell script with a tar.gz appended after the line
``__ARCHIVE_FOLLOWS__``. That script is an installer (it wants root and copies libraries into
/usr/lib), so it is never run: only the archive behind it is read. Only the parts the build and
the runtime need go into ``External/daheng/Galaxy/<x86_64|aarch64>``, one complete tree per
architecture, because the packages are of different versions with different headers. The archives
are third-party downloads, so every member passes tarfile's "data" filter (no absolute paths, no
"..", no device files).

A zip of another name, packed again or renamed, is taken if a folder in it has the package's name
(openUC2 hosts ``Galaxy.Linux.ARM.SDK_2.4.2507.zip``, which holds ``Galaxy_Linux-arm64_Gige-U3_2.4.2507.8231/``).
"""

from __future__ import annotations

import re
import shutil
import tarfile
import zipfile
from collections.abc import Mapping
from pathlib import Path
from typing import IO

from . import _root

#: Per architecture: the name in the package's file name and the library directory of its tree.
ARCHS: Mapping[str, tuple[str, str]] = {"x86_64": ("x86", "x86_64"), "aarch64": ("arm64", "armv8")}
#: The files the runtime needs; the rest of lib/ is the viewer, frame grabbers and FFmpeg. A package
#: has the logging library of its version only: libgxlogutil (x86 2.6) or liblog4cplus_gx (ARM 2.4).
RUNTIME = ("libgxiapi.so", "libgxlogutil.so", "liblog4cplus_gx.so", "GxU3VTL.cti", "GxGVTL.cti")
#: Without these there is no camera.
REQUIRED = ("libgxiapi.so", "GxU3VTL.cti")
#: Daheng's system setup scripts.
SCRIPTS = ("set_usbfs_memory_size.sh", "SetSocketBufferSize.sh")
PACKAGE = re.compile(r"Galaxy_Linux-(?P<arch>x86|arm64)_Gige-U3(?:_32bits-64bits)?_(?P<version>\d+(?:\.\d+)+)")
MARKER = b"__ARCHIVE_FOLLOWS__"
#: The installer script in front of the archive is a few kB; give up looking for its end after this.
MAX_SCRIPT_BYTES = 1 << 20


def _target(name: str, lib_dir: str) -> str | None:
    """Where the archive member ``name`` goes in the extracted tree, None: it is not needed."""
    name = name.removeprefix("./").removeprefix("Galaxy_camera/")
    base = name.rsplit("/", 1)[-1]
    if re.fullmatch(r"inc/[^/]+\.h|License/[^/]+|config/[^/]+\.rules", name):
        return name
    if name in {f"lib/{lib_dir}/{f}" for f in RUNTIME}:
        return name
    if name in SCRIPTS:
        return f"scripts/{base}"
    return None


def _skip_script(stream: IO[bytes]) -> bool:
    """Read up to the end of the marker line; False if there is none."""
    read = 0
    while read < MAX_SCRIPT_BYTES:
        line = stream.readline(MAX_SCRIPT_BYTES)
        if not line:
            return False
        if line.strip() == MARKER:
            return True
        read += len(line)
    return False


def _extract(package: Path, lib_dir: str, dest: Path) -> list[str]:
    """Extract one package into ``dest``; return the extracted files (relative paths)."""
    files = []
    with zipfile.ZipFile(package) as zf:
        installer = next((n for n in zf.namelist() if n.endswith("/Galaxy_camera.run")), None)
        if installer is None:
            return []
        with zf.open(installer) as raw:
            if not _skip_script(raw):
                return []
            with tarfile.open(fileobj=raw, mode="r|gz") as tar:
                for member in tar:
                    target = _target(member.name, lib_dir) if member.isfile() else None
                    if target is not None:
                        member.name = target
                        tar.extract(member, dest, filter="data")
                        files.append(target)
    return files


def _identify(path: Path) -> re.Match[str] | None:
    """Architecture and version of a package: from its name, else from the folder the installer is in."""
    match = PACKAGE.fullmatch(path.stem)
    if match is not None:
        return match
    try:
        with zipfile.ZipFile(path) as zf:
            installer = next((n for n in zf.namelist() if n.endswith("/Galaxy_camera.run")), "")
    except (OSError, zipfile.BadZipFile) as e:
        print(f"fetch_daheng: skipping {path.name}: {e}")
        return None
    return next((m for part in reversed(installer.split("/")) if (m := PACKAGE.fullmatch(part))), None)


def _newest_packages(folder: Path) -> dict[str, tuple[Path, str]]:
    """Per architecture the newest package and its version."""
    best: dict[str, tuple[tuple[int, ...], Path, str]] = {}
    arch_of = {name: arch for arch, (name, _) in ARCHS.items()}
    for path in sorted(folder.glob("Galaxy*.zip")):
        match = _identify(path)
        if match is None:
            continue
        arch = arch_of[match["arch"]]
        key = tuple(int(p) for p in match["version"].split("."))
        if arch not in best or key > best[arch][0]:
            best[arch] = (key, path, match["version"])
    return {arch: (path, version) for arch, (_, path, version) in best.items()}


def main() -> int:
    folder = _root() / "External" / "daheng"
    packages = _newest_packages(folder)
    if not packages:
        print(f"fetch_daheng: no Galaxy Linux package (Galaxy_Linux-<x86|arm64>_Gige-U3_*.zip) in {folder}"
              " - see its README.md")
        return 1

    staging = folder / "Galaxy.partial"
    shutil.rmtree(staging, ignore_errors=True)
    for arch, (path, version) in sorted(packages.items()):
        print(f"fetch_daheng: {path.name} -> External/daheng/Galaxy/{arch}", flush=True)
        lib_dir = ARCHS[arch][1]
        files = _extract(path, lib_dir, staging / arch)
        missing = [f for f in ("inc/GxIAPI.h", *(f"lib/{lib_dir}/{r}" for r in REQUIRED)) if f not in files]
        if missing:
            print(f"fetch_daheng: {path.name} holds no {', '.join(missing)}")
            shutil.rmtree(staging, ignore_errors=True)
            return 1
        (staging / arch / "VERSION").write_text(f"sdk={version}\n")

    target = folder / "Galaxy"
    shutil.rmtree(target, ignore_errors=True)
    staging.rename(target)
    size = sum(f.stat().st_size for f in target.rglob("*") if f.is_file())
    print(f"fetch_daheng: Galaxy SDK ({', '.join(f'{a} {v}' for a, (_, v) in sorted(packages.items()))}), "
          f"{size / 2**20:.0f} MiB in {target}")
    return 0
