"""``uv run fetch_mvs``: extract the HikRobot MVS SDK from its Linux packages.

A package ``External/hik/MVS-<version>_Linux_<arch>_<date>.zip`` nests three archives:
the zip holds ``MVS-<version>_<arch>_<date>.tar.gz``, which holds ``MVS.tar.gz``, whose
tree is what an installation puts into /opt/MVS. The Debian package in that zip,
``MVS-<version>_<arch>_<date>.deb``, holds the same ``MVS.tar.gz`` and is taken as well; it is not
installed, so its setup script does not run. Only the parts the build and the runtime
need go into ``External/hik/MVS``. The archives are third-party downloads, so every member
passes tarfile's "data" filter (no absolute paths, no "..", no device files).
"""

from __future__ import annotations

import io
import re
import shutil
import tarfile
import zipfile
from collections.abc import Iterator
from contextlib import contextmanager
from pathlib import Path
from typing import IO

from . import _root

#: Directories of the SDK tree taken over per package architecture.
ARCH_DIRS = {
    "x86_64": ("lib/64/", "lib/CLProtocol/Linux64_x64/"),
    "aarch64": ("lib/aarch64/", "lib/CLProtocol/Linux64_aarch64/"),
}
#: HikRobot's system setup scripts, next to MVS.tar.gz in the outer archive.
SCRIPTS = ("set_usb_priority.sh", "set_usbfs_memory_size.sh", "set_rp_filter.sh", "set_socket_buffer_size.sh")
PACKAGE = re.compile(r"MVS-(?P<version>[\d.]+)_(?:Linux_(?P<zip>x86_64|aarch64)_(?P<zip_date>\d+)\.zip"
                     r"|(?P<deb>x86_64|aarch64)_(?P<deb_date>\d+)\.deb)")


def _wanted(name: str, arch: str) -> bool:
    return name.startswith(("include/", "license/", *ARCH_DIRS[arch]))


def _deb_data(deb: IO[bytes]) -> str:
    """Move ``deb`` to the start of the files it would install; return how they are compressed.

    A .deb is an ar archive: per member a 60-byte header (name, ..., size in bytes 48-57) and the
    content, padded to an even length. The last member is ``data.tar.<compression>``.
    """
    if deb.read(8) != b"!<arch>\n":
        raise ValueError("not a Debian package")
    while len(header := deb.read(60)) == 60:
        name = header[:16].decode("ascii", "replace").strip().rstrip("/")
        if name.startswith("data.tar."):
            return name.removeprefix("data.tar.")
        size = int(header[48:58])
        deb.seek(size + size % 2, io.SEEK_CUR)
    raise ValueError("no data.tar in the Debian package")


@contextmanager
def _outer_archive(package: Path) -> Iterator[tarfile.TarFile]:
    """The archive in ``package`` that holds ``MVS.tar.gz`` and the scripts."""
    if package.suffix == ".deb":
        with package.open("rb") as deb:
            compression = _deb_data(deb)
            with tarfile.open(fileobj=deb, mode=f"r|{compression}") as outer:
                yield outer
        return
    with zipfile.ZipFile(package) as zf:
        outer_name = next(n for n in zf.namelist() if n.endswith(".tar.gz"))
        with zf.open(outer_name) as raw, tarfile.open(fileobj=raw, mode="r|gz") as outer:
            yield outer


def _extract(package: Path, arch: str, dest: Path) -> str:
    """Extract one package into ``dest``; return the SDK version of its libMvCameraControl."""
    sdk_version = ""
    with _outer_archive(package) as outer:
        for member in outer:
            base = member.name.rsplit("/", 1)[-1]
            if member.isfile() and base in SCRIPTS:
                member.name = f"scripts/{base}"
                outer.extract(member, dest, filter="data")
            elif member.isfile() and base == "MVS.tar.gz":
                with tarfile.open(fileobj=outer.extractfile(member), mode="r|gz") as inner:
                    for m in inner:
                        name = m.name.removeprefix("./")
                        if not _wanted(name, arch):
                            continue
                        m.name = name
                        inner.extract(m, dest, filter="data")
                        found = re.fullmatch(r"lib/[^/]+/libMvCameraControl\.so\.([\d.]+)", name)
                        if found:
                            sdk_version = found.group(1)
    return sdk_version


def _newest_packages(hik: Path) -> dict[str, tuple[Path, str, str]]:
    """Per architecture the newest package, its version and its date."""
    best: dict[str, tuple[tuple, Path, str, str]] = {}
    for path in sorted(hik.glob("MVS-*")):
        match = PACKAGE.fullmatch(path.name)
        if match is None:
            continue
        arch, date = match["zip"] or match["deb"], match["zip_date"] or match["deb_date"]
        key = (tuple(int(p) for p in match["version"].split(".")), date)
        if arch not in best or key > best[arch][0]:
            best[arch] = (key, path, match["version"], date)
    return {arch: (path, version, date) for arch, (_, path, version, date) in best.items()}


def main() -> int:
    hik = _root() / "External" / "hik"
    packages = _newest_packages(hik)
    if not packages:
        print(f"fetch_mvs: no MVS Linux package (MVS-*_Linux_<arch>_*.zip or MVS-*_<arch>_*.deb) in {hik}"
              " - see its README.md")
        return 1
    versions = {version for _, version, _ in packages.values()}
    if len(versions) > 1:
        print(f"fetch_mvs: the packages are of different versions ({', '.join(sorted(versions))}) - keep one")
        return 1

    staging = hik / "MVS.partial"
    shutil.rmtree(staging, ignore_errors=True)
    sdk: dict[str, str] = {}
    for arch, (path, _, _) in sorted(packages.items()):
        print(f"fetch_mvs: {path.name} -> External/hik/MVS ({arch})", flush=True)
        sdk[arch] = _extract(path, arch, staging)
        if not sdk[arch]:
            print(f"fetch_mvs: {path.name} holds no libMvCameraControl for {arch}")
            shutil.rmtree(staging, ignore_errors=True)
            return 1

    _, version, date = next(iter(packages.values()))
    (staging / "VERSION").write_text(
        f"package={version}_{date}\n"
        f"sdk={max(sdk.values())}\n"
        f"architectures={' '.join(sorted(sdk))}\n"
    )
    target = hik / "MVS"
    shutil.rmtree(target, ignore_errors=True)
    staging.rename(target)
    size = sum(f.stat().st_size for f in target.rglob("*") if f.is_file() and not f.is_symlink())
    print(f"fetch_mvs: MVS {version} (SDK {', '.join(f'{a} {v}' for a, v in sorted(sdk.items()))}), "
          f"{size / 2**20:.0f} MiB in {target}")
    return 0
