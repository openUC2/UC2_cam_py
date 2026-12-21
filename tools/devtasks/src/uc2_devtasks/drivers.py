"""``uv run fetch_drivers``: download the camera SDKs openUC2 hosts and unpack them into ``External/``.

    uv run fetch_drivers                       every vendor, for this computer
    uv run fetch_drivers touptek hik           only these
    uv run fetch_drivers --arch x86_64         for another architecture
    uv run fetch_drivers --list                show the list, download nothing

``External/drivers.toml`` lists the packages. Each goes to ``External/<vendor>/``, unchanged, if its
SHA-256 is the listed one; then the vendor's own command unpacks it (``fetch_mvs``, ``fetch_daheng``,
``fetch_touptek``). A package that is there already is not downloaded again, so a kept folder works as
a cache. Packages put there by hand are left alone, and the newest one is unpacked, whoever put it there.

Nothing but the standard library is used, so it also runs without uv and without installing anything:
``PYTHONPATH=tools/devtasks/src python -m uc2_devtasks.drivers``.
"""

from __future__ import annotations

import argparse
import hashlib
import platform
import time
import tomllib
import urllib.error
import urllib.request
from collections.abc import Callable, Mapping
from dataclasses import dataclass
from pathlib import Path

from . import _root, daheng, mvs, touptek

#: What unpacks a vendor's package.
UNPACK: Mapping[str, Callable[[], int]] = {"hik": mvs.main, "daheng": daheng.main, "touptek": touptek.main}
ARCHS = ("aarch64", "x86_64")
#: How Python calls the architectures elsewhere than on Linux, and Docker everywhere.
ALIASES = {"arm64": "aarch64", "amd64": "x86_64"}
ATTEMPTS = 4


@dataclass(frozen=True)
class Package:
    """One entry of ``External/drivers.toml``."""

    vendor: str
    archs: tuple[str, ...]
    version: str
    url: str
    sha256: str

    @property
    def file(self) -> str:
        return self.url.rsplit("/", 1)[-1]


def load(path: Path) -> list[Package]:
    """The packages in the list ``path``; raises ``ValueError`` naming the entry that is wrong."""
    packages = []
    for i, entry in enumerate(tomllib.loads(path.read_text())["package"], start=1):
        package = Package(**{**entry, "archs": tuple(entry["archs"])})
        where = f"{path.name}, package {i} ({package.file})"
        if package.vendor not in UNPACK:
            raise ValueError(f"{where}: unknown vendor {package.vendor!r} (there are: {', '.join(UNPACK)})")
        if not package.archs or not set(package.archs) <= set(ARCHS):
            raise ValueError(f"{where}: archs must be of {', '.join(ARCHS)}")
        if not package.url.startswith("https://"):
            raise ValueError(f"{where}: the url must start with https://")
        if len(package.sha256) != 64 or not set(package.sha256) <= set("0123456789abcdef"):
            raise ValueError(f"{where}: sha256 is not a SHA-256 in lower case")
        packages.append(package)
    return packages


def _sha256(path: Path) -> str:
    with path.open("rb") as f:
        return hashlib.file_digest(f, "sha256").hexdigest()


def _download(url: str, target: Path) -> None:
    """Download ``url``; what a broken connection left behind is continued."""
    for attempt in range(1, ATTEMPTS + 1):
        have = target.stat().st_size if target.exists() else 0
        request = urllib.request.Request(url, headers={"Range": f"bytes={have}-"} if have else {})
        try:
            with urllib.request.urlopen(request, timeout=60) as response:
                # 206: the rest of the file; anything else is the file from its start.
                with target.open("ab" if response.status == 206 else "wb") as out:
                    while chunk := response.read(1 << 20):
                        out.write(chunk)
                missing = response.length    # None: the server did not tell the size
            if not missing:
                return
            error: Exception = OSError(f"{missing} bytes are missing")
        except urllib.error.HTTPError as e:
            if e.code == 416:      # the file was complete already
                return
            if e.code < 500:
                raise
            error = e
        except OSError as e:
            error = e
        if attempt == ATTEMPTS:
            raise error
        print(f"fetch_drivers: {error}, trying again", flush=True)
        time.sleep(2**attempt)


def fetch(package: Package, folder: Path) -> Path:
    """The package in ``folder``, downloaded if it is not there; raises ``OSError`` if that fails."""
    target = folder / package.file
    if target.exists():
        if _sha256(target) == package.sha256:
            print(f"fetch_drivers: {package.file} is already there")
            return target
        raise OSError(f"{target} is not the file listed in External/drivers.toml (SHA-256 differs): delete it")
    folder.mkdir(parents=True, exist_ok=True)
    part = folder / (package.file + ".part")
    print(f"fetch_drivers: downloading {package.url}", flush=True)
    _download(package.url, part)
    found = _sha256(part)
    if found != package.sha256:
        part.unlink()
        raise OSError(f"{package.url} is not the file listed in External/drivers.toml: its SHA-256 is {found}")
    part.rename(target)
    return target


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        prog="fetch_drivers", description="Download the camera SDKs openUC2 hosts and unpack them into External/.")
    parser.add_argument("vendors", nargs="*", metavar="vendor", help=f"{', '.join(UNPACK)} (default: all)")
    parser.add_argument("--arch", default=platform.machine(), help="aarch64 or x86_64 (default: this computer's)")
    parser.add_argument("--download-only", action="store_true", help="do not unpack")
    parser.add_argument("--list", action="store_true", help="show the list and download nothing")
    args = parser.parse_args(argv)
    if unknown := sorted(set(args.vendors) - set(UNPACK)):
        parser.error(f"unknown vendor {', '.join(unknown)} (there are: {', '.join(UNPACK)})")
    arch = ALIASES.get(args.arch.lower(), args.arch.lower())
    if arch not in ARCHS:
        parser.error(f"there are camera SDKs for {' and '.join(ARCHS)} only, not for {args.arch}")

    external = _root() / "External"
    packages = load(external / "drivers.toml")
    if args.list:
        for p in packages:
            print(f"{p.vendor:8} {p.version:18} {'+'.join(p.archs):15} {p.url}")
        return 0
    vendors = args.vendors or list(UNPACK)
    for vendor in dict.fromkeys(vendors):
        wanted = [p for p in packages if p.vendor == vendor and arch in p.archs]
        if not wanted:
            print(f"fetch_drivers: External/drivers.toml has no {vendor} package for {arch}")
            return 1
        try:
            for package in wanted:
                fetch(package, external / vendor)
        except OSError as e:       # URLError is one, too
            print(f"fetch_drivers: {vendor}: {e}")
            return 1
        if not args.download_only and UNPACK[vendor]() != 0:
            return 1
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
