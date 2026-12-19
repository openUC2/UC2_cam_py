"""The developer commands ``uv run main | py_tests | c_tests | all_tests | py_versions | fetch_*`` (tools/devtasks)."""

from __future__ import annotations

import hashlib
import io
import sys
import tarfile
import threading
import zipfile
from collections.abc import Iterator
from http.server import BaseHTTPRequestHandler, HTTPServer
from importlib.metadata import entry_points
from pathlib import Path

import pytest
import uc2_devtasks
from uc2_devtasks import daheng, drivers, mvs, touptek


def test_the_commands_are_registered() -> None:
    scripts = {ep.name: ep.value for ep in entry_points(group="console_scripts")}
    assert scripts["main"] == "uc2_cam_py.__main__:main"
    for name in ("py_tests", "c_tests", "all_tests", "py_versions"):
        assert scripts[name] == f"uc2_devtasks:{name}"
    assert scripts["fetch_drivers"] == "uc2_devtasks.drivers:main"
    assert scripts["fetch_mvs"] == "uc2_devtasks.mvs:main"
    assert scripts["fetch_daheng"] == "uc2_devtasks.daheng:main"
    assert scripts["fetch_touptek"] == "uc2_devtasks.touptek:main"


def test_the_project_root_is_found() -> None:
    assert uc2_devtasks._root() == Path(__file__).resolve().parents[1]


def test_cmake_cache_entries_are_read(tmp_path) -> None:
    cache = tmp_path / "CMakeCache.txt"
    cache.write_text("// the cmake that configured the tree\nCMAKE_COMMAND:INTERNAL=/opt/cmake/bin/cmake\n")
    assert uc2_devtasks._cached(cache, "CMAKE_COMMAND", "cmake") == "/opt/cmake/bin/cmake"
    assert uc2_devtasks._cached(cache, "CMAKE_CTEST_COMMAND", "ctest") == "ctest"


def test_a_missing_tree_is_configured(tmp_path) -> None:
    assert uc2_devtasks._configure_command(tmp_path / "CMakeCache.txt") == ["cmake", "--preset", "debug"]


def test_a_tree_whose_cmake_is_gone_is_configured_afresh(tmp_path, capsys) -> None:
    gone = tmp_path / "old-venv" / "bin" / "cmake"     # e.g. the cmake of a .venv uv sync replaced
    cache = tmp_path / "CMakeCache.txt"
    cache.write_text(f"CMAKE_COMMAND:INTERNAL={gone}\n")
    assert uc2_devtasks._configure_command(cache) == ["cmake", "--preset", "debug", "--fresh"]
    assert str(gone) in capsys.readouterr().out


def test_a_tree_whose_cmake_exists_is_only_built(tmp_path) -> None:
    cache = tmp_path / "CMakeCache.txt"
    cache.write_text(f"CMAKE_COMMAND:INTERNAL={sys.executable}\n")   # any program that exists
    assert uc2_devtasks._configure_command(cache) is None


def test_the_python_versions_come_from_requires_python() -> None:
    assert uc2_devtasks._supported_versions(">=3.12,<3.16") == ["3.12", "3.13", "3.14", "3.15"]
    assert uc2_devtasks._supported_versions(" >= 3.12 , < 3.13 ") == ["3.12"]


@pytest.mark.parametrize("spec", ["==3.13.*", ">=3.12", ">=3.12,<=3.15", ">=3.14,<3.13", ">=3.12,<4"])
def test_a_requires_python_of_another_form_is_refused(spec: str) -> None:
    with pytest.raises(SystemExit, match="not of the form"):
        uc2_devtasks._supported_versions(spec)


def test_the_project_supports_3_12_to_3_15_and_develops_with_one_of_them() -> None:
    versions = uc2_devtasks._project_versions()
    assert versions == ["3.12", "3.13", "3.14", "3.15"]
    develop = (Path(__file__).resolve().parents[1] / ".python-version").read_text().strip()
    assert develop in versions


def test_leading_versions_pick_some_the_rest_goes_to_pytest() -> None:
    supported = ["3.12", "3.13", "3.14", "3.15"]
    split = uc2_devtasks._split_versions
    assert split([], supported) == (supported, [])
    assert split(["-k", "wait"], supported) == (supported, ["-k", "wait"])
    assert split(["3.15", "3.12", "-m", "not hardware"], supported) == (["3.15", "3.12"], ["-m", "not hardware"])
    # A version after a pytest argument belongs to pytest.
    assert split(["-k", "3.13"], supported) == (supported, ["-k", "3.13"])


def test_a_version_outside_requires_python_is_refused() -> None:
    with pytest.raises(SystemExit, match=r"3\.11 not allowed by requires-python"):
        uc2_devtasks._split_versions(["3.11", "-x"], ["3.12", "3.13"])


def test_each_version_gets_its_own_environment_in_build() -> None:
    root = Path(__file__).resolve().parents[1]
    assert uc2_devtasks._venv("3.14") == root / "build" / "venv-py3.14"


# ------------------------------------------------------------------ fetch_daheng

def _galaxy_package(folder: Path, name: str, files: dict[str, bytes], marker: bytes = b"__ARCHIVE_FOLLOWS__\n") -> None:
    """A package like Daheng's: a ZIP with an installer script that has a tar.gz behind its marker line."""
    archive = io.BytesIO()
    with tarfile.open(fileobj=archive, mode="w:gz") as tar:
        for path, content in files.items():
            info = tarfile.TarInfo(path)
            info.size = len(content)
            tar.addfile(info, io.BytesIO(content))
    with zipfile.ZipFile(folder / name, "w") as zf:
        zf.writestr("Galaxy/Galaxy_camera.run", b"#!/bin/sh\necho installer; exit 1\n" + marker + archive.getvalue())
        zf.writestr("Galaxy/README", b"")


def _galaxy_tree(lib_dir: str, header: bytes = b"// header") -> dict[str, bytes]:
    return {
        "Galaxy_camera/inc/GxIAPI.h": header,
        f"Galaxy_camera/lib/{lib_dir}/libgxiapi.so": b"api",
        f"Galaxy_camera/lib/{lib_dir}/GxU3VTL.cti": b"usb",
        f"Galaxy_camera/lib/{lib_dir}/libavcodec.so": b"viewer",
        "Galaxy_camera/lib/x86/libgxiapi.so": b"32 bit",
        "Galaxy_camera/License/LICENSE": b"license",
        "Galaxy_camera/bin/GalaxyView": b"viewer",
    }


@pytest.fixture
def daheng_folder(tmp_path, monkeypatch) -> Path:
    monkeypatch.setattr(daheng, "_root", lambda: tmp_path)
    folder = tmp_path / "External" / "daheng"
    folder.mkdir(parents=True)
    return folder


def test_fetch_daheng_extracts_one_tree_per_architecture(daheng_folder, capsys) -> None:
    _galaxy_package(daheng_folder, "Galaxy_Linux-x86_Gige-U3_32bits-64bits_2.5.1.1.zip", _galaxy_tree("x86_64", b"old"))
    _galaxy_package(daheng_folder, "Galaxy_Linux-x86_Gige-U3_32bits-64bits_2.10.1.1.zip", _galaxy_tree("x86_64", b"new"))
    _galaxy_package(daheng_folder, "Galaxy_Linux-arm64_Gige-U3_2.4.2.3.zip", _galaxy_tree("armv8"))
    assert daheng.main() == 0
    root = daheng_folder / "Galaxy"
    files = {str(p.relative_to(root / "x86_64")) for p in (root / "x86_64").rglob("*") if p.is_file()}
    assert files == {"inc/GxIAPI.h", "lib/x86_64/libgxiapi.so", "lib/x86_64/GxU3VTL.cti", "License/LICENSE", "VERSION"}
    assert (root / "x86_64/inc/GxIAPI.h").read_bytes() == b"new"          # 2.10 is newer than 2.5
    assert (root / "x86_64/VERSION").read_text() == "sdk=2.10.1.1\n"
    assert (root / "aarch64/lib/armv8/libgxiapi.so").is_file()
    assert not (daheng_folder / "Galaxy.partial").exists()
    assert "aarch64 2.4.2.3" in capsys.readouterr().out


def test_fetch_daheng_keeps_the_old_tree_if_a_package_is_unusable(daheng_folder, capsys) -> None:
    assert daheng.main() == 1                                             # no package at all
    assert "no Galaxy Linux package" in capsys.readouterr().out
    (daheng_folder / "Galaxy").mkdir()
    (daheng_folder / "Galaxy" / "keep").write_text("")
    _galaxy_package(daheng_folder, "Galaxy_Linux-arm64_Gige-U3_2.4.2.3.zip", {"Galaxy_camera/inc/GxIAPI.h": b""})
    assert daheng.main() == 1
    assert "holds no lib/armv8/libgxiapi.so" in capsys.readouterr().out
    _galaxy_package(daheng_folder, "Galaxy_Linux-arm64_Gige-U3_2.4.2.4.zip", _galaxy_tree("armv8"), marker=b"")
    assert daheng.main() == 1                                             # no archive in the installer
    assert (daheng_folder / "Galaxy" / "keep").exists()
    assert not (daheng_folder / "Galaxy.partial").exists()


def test_fetch_daheng_takes_no_path_outside_its_folder() -> None:
    for name in ("../../etc/passwd", "Galaxy_camera/inc/../../x.h", "/etc/passwd", "Galaxy_camera/inc/sub/x.h"):
        assert daheng._target(name, "x86_64") is None, name


def test_fetch_daheng_takes_a_package_of_another_name(daheng_folder, capsys) -> None:
    """As openUC2 hosts the ARM package: renamed, and the manufacturer's folder one level deeper."""
    folder = "Galaxy_Linux-arm64_Gige-U3_2.4.2507.8231"
    _galaxy_package(daheng_folder, "inner.zip", _galaxy_tree("armv8"))
    with zipfile.ZipFile(daheng_folder / "inner.zip") as inner:
        installer = inner.read("Galaxy/Galaxy_camera.run")
    (daheng_folder / "inner.zip").unlink()
    with zipfile.ZipFile(daheng_folder / "Galaxy.Linux.ARM.SDK_2.4.2507.zip", "w") as zf:
        zf.writestr(f"{folder}/{folder}/Galaxy_camera.run", installer)
        zf.writestr(f"{folder}/Galaxy_Linux_Python_2.4.2503.9202/README", b"")
    with zipfile.ZipFile(daheng_folder / "Galaxy_Linux_Python_2.0.zip", "w") as zf:
        zf.writestr("README", b"")                                        # no SDK: not taken
    (daheng_folder / "Galaxy_broken.zip").write_bytes(b"not a zip")
    assert daheng.main() == 0
    assert (daheng_folder / "Galaxy/aarch64/VERSION").read_text() == "sdk=2.4.2507.8231\n"
    assert "skipping Galaxy_broken.zip" in capsys.readouterr().out


# ------------------------------------------------------------------ fetch_mvs

def _tar(files: dict[str, bytes], mode: str) -> bytes:
    archive = io.BytesIO()
    with tarfile.open(fileobj=archive, mode=mode) as tar:
        for path, content in files.items():
            info = tarfile.TarInfo(path)
            info.size = len(content)
            tar.addfile(info, io.BytesIO(content))
    return archive.getvalue()


def _mvs_files(arch: str, header: bytes = b"// header") -> dict[str, bytes]:
    """What both packages of HikRobot hold: the scripts and MVS.tar.gz with the SDK."""
    lib = {"x86_64": "64", "aarch64": "aarch64"}[arch]
    sdk = {
        "./include/MvCameraControl.h": header,
        f"./lib/{lib}/libMvCameraControl.so.4.8.0.1": b"api",
        "./lib/32/libMvCameraControl.so.4.8.0.1": b"32 bit",
        "./bin/MVS": b"viewer",
    }
    return {"MVS.tar.gz": _tar(sdk, "w:gz"), "set_usbfs_memory_size.sh": b"script", "setup.sh": b"exit 1"}


def _mvs_zip(folder: Path, version: str, arch: str, header: bytes = b"// header") -> None:
    name = f"MVS-{version}_{arch}_20261016"
    with zipfile.ZipFile(folder / f"MVS-{version}_Linux_{arch}_20261016.zip", "w") as zf:
        zf.writestr(f"{name}.deb", b"not read")
        zf.writestr(f"{name}.tar.gz", _tar({f"{name}/{n}": c for n, c in _mvs_files(arch, header).items()}, "w:gz"))


def _mvs_deb(folder: Path, version: str, arch: str, header: bytes = b"// header", compression: str = "xz") -> None:
    """A Debian package: an ar archive of three members, each padded to an even length."""
    files = {f"./opt/MVClient_Install_Temp/{n}": c for n, c in _mvs_files(arch, header).items()}
    members = {"debian-binary": b"2.0\n", "control.tar.gz": b"odd", f"data.tar.{compression}": _tar(files, f"w:{compression}")}
    deb = b"!<arch>\n"
    for name, content in members.items():
        deb += f"{name:<16}{0:<12}{0:<6}{0:<6}{100644:<8}{len(content):<10}`\n".encode() + content
        deb += b"\n" * (len(content) % 2)
    (folder / f"MVS-{version}_{arch}_20261016.deb").write_bytes(deb)


@pytest.fixture
def hik_folder(tmp_path, monkeypatch) -> Path:
    monkeypatch.setattr(mvs, "_root", lambda: tmp_path)
    folder = tmp_path / "External" / "hik"
    folder.mkdir(parents=True)
    return folder


@pytest.mark.parametrize("package", [_mvs_zip, _mvs_deb, lambda *a, **k: _mvs_deb(*a, **k, compression="gz")],
                         ids=["zip", "deb", "deb-gz"])
def test_fetch_mvs_extracts_the_sdk_from_both_kinds_of_package(hik_folder, capsys, package) -> None:
    package(hik_folder, "5.1.1", "aarch64")
    package(hik_folder, "5.1.1", "x86_64")
    assert mvs.main() == 0
    root = hik_folder / "MVS"
    files = {str(p.relative_to(root)) for p in root.rglob("*") if p.is_file()}
    assert files == {"include/MvCameraControl.h", "lib/64/libMvCameraControl.so.4.8.0.1",
                     "lib/aarch64/libMvCameraControl.so.4.8.0.1", "scripts/set_usbfs_memory_size.sh", "VERSION"}
    assert (root / "VERSION").read_text() == "package=5.1.1_20261016\nsdk=4.8.0.1\narchitectures=aarch64 x86_64\n"
    assert not (hik_folder / "MVS.partial").exists()
    assert "MVS 5.1.1" in capsys.readouterr().out


def test_fetch_mvs_takes_the_newest_of_zip_and_deb(hik_folder, capsys) -> None:
    _mvs_zip(hik_folder, "5.1.1", "aarch64", b"old")
    _mvs_deb(hik_folder, "5.10.0", "aarch64", b"new")
    assert mvs.main() == 0
    assert (hik_folder / "MVS/include/MvCameraControl.h").read_bytes() == b"new"
    _mvs_deb(hik_folder, "5.1.1", "x86_64")
    assert mvs.main() == 1
    assert "different versions (5.1.1, 5.10.0)" in capsys.readouterr().out


# ------------------------------------------------------------------ fetch_drivers

def test_the_driver_list_is_valid_and_covers_every_vendor_and_architecture() -> None:
    packages = drivers.load(Path(__file__).resolve().parents[1] / "External" / "drivers.toml")
    for vendor in drivers.UNPACK:
        archs = [arch for p in packages if p.vendor == vendor for arch in p.archs]
        assert sorted(archs) == ["aarch64", "x86_64"], vendor
    for p in packages:
        assert p.version.startswith(("5.", "2.", "60.")) and p.file.endswith((".zip", ".deb"))


class _Server(BaseHTTPRequestHandler):
    """Serves ``content``; the first answer breaks off after ``cut`` bytes (0: it does not)."""

    content = b""
    cut = 0
    requests: list[str | None]

    def do_GET(self) -> None:
        start = int(range_[len("bytes="):-1]) if (range_ := self.headers["Range"]) else 0
        self.requests.append(range_)
        self.send_response(206 if range_ else 200)
        self.send_header("Content-Length", str(len(self.content) - start))
        self.end_headers()
        cut, type(self).cut = self.cut, 0
        self.wfile.write(self.content[start:cut or None])

    def log_message(self, *args) -> None:
        pass


@pytest.fixture
def server(monkeypatch) -> Iterator[tuple[type[_Server], str]]:
    handler = type("Handler", (_Server,), {"requests": []})
    monkeypatch.setattr(drivers.time, "sleep", lambda s: None)
    with HTTPServer(("127.0.0.1", 0), handler) as httpd:
        threading.Thread(target=httpd.serve_forever, daemon=True).start()
        yield handler, f"http://127.0.0.1:{httpd.server_port}/package.zip"
        httpd.shutdown()


def _package(url: str, content: bytes) -> drivers.Package:
    return drivers.Package("hik", ("aarch64",), "1.0", url, hashlib.sha256(content).hexdigest())


def test_a_package_is_downloaded_once_and_a_broken_download_continued(server, tmp_path) -> None:
    handler, url = server
    handler.content, handler.cut = b"0123456789", 4
    package = _package(url, handler.content)
    assert drivers.fetch(package, tmp_path / "hik").read_bytes() == handler.content
    assert handler.requests == [None, "bytes=4-"]
    assert drivers.fetch(package, tmp_path / "hik").name == "package.zip"
    assert len(handler.requests) == 2                                     # already there


def test_a_package_that_is_not_the_listed_one_is_refused(server, tmp_path) -> None:
    handler, url = server
    handler.content = b"something else"
    package = _package(url, b"0123456789")
    with pytest.raises(OSError, match="its SHA-256 is"):
        drivers.fetch(package, tmp_path)
    assert list(tmp_path.iterdir()) == []
    (tmp_path / "package.zip").write_bytes(b"put there by hand")
    with pytest.raises(OSError, match="SHA-256 differs"):
        drivers.fetch(package, tmp_path)
    assert (tmp_path / "package.zip").exists()


@pytest.mark.parametrize("change, message", [
    ({"vendor": "acme"}, "unknown vendor 'acme'"), ({"archs": ["armhf"]}, "archs must be of"),
    ({"url": "http://example.org/a.zip"}, "must start with https://"), ({"sha256": "ABC"}, "not a SHA-256"),
])
def test_a_wrong_entry_in_the_list_is_named(tmp_path, change, message) -> None:
    entry = {"vendor": "hik", "archs": ["aarch64"], "version": "1", "url": "https://example.org/a.zip",
             "sha256": "0" * 64, **change}
    (tmp_path / "drivers.toml").write_text(
        "[[package]]\n" + "\n".join(f"{k} = {v!r}" for k, v in entry.items()))
    with pytest.raises(ValueError, match=message):
        drivers.load(tmp_path / "drivers.toml")


def test_fetch_drivers_picks_vendor_and_architecture_and_unpacks(tmp_path, monkeypatch, capsys) -> None:
    (tmp_path / "External").mkdir()
    listed = Path(__file__).resolve().parents[1] / "External" / "drivers.toml"
    (tmp_path / "External" / "drivers.toml").write_text(listed.read_text())
    fetched, unpacked = [], []
    monkeypatch.setattr(drivers, "_root", lambda: tmp_path)
    monkeypatch.setattr(drivers, "fetch", lambda package, folder: fetched.append((package.file, folder.name)))
    monkeypatch.setattr(drivers, "UNPACK", {v: lambda v=v: unpacked.append(v) or 0 for v in drivers.UNPACK})
    assert drivers.main(["touptek", "hik", "--arch", "arm64"]) == 0
    assert fetched == [("toupcamsdk.20260808.zip", "touptek"), ("MVS-5.1.1_aarch64_20261016.deb", "hik")]
    assert unpacked == ["touptek", "hik"]
    assert drivers.main(["--arch", "x86_64", "--download-only"]) == 0
    assert len(fetched) == 5 and len(unpacked) == 2
    assert drivers.main(["--list"]) == 0
    assert "MVS-5.1.1_x86_64" in capsys.readouterr().out
    with pytest.raises(SystemExit):
        drivers.main(["acme"])
    with pytest.raises(SystemExit):
        drivers.main(["--arch", "armv7l"])


# ------------------------------------------------------------------ fetch_touptek

def _toupcam_package(path: Path, version: str = "60.32549.20260908", prefix: str = "", **extra: bytes) -> None:
    """A package like ToupTek's: every platform side by side, samples with copies of the header."""
    header = f"#ifndef __toupcam_h__\n/* Version: {version} */\n".encode() if version else b"// no version"
    files = {
        "inc/toupcam.h": header,
        "linux/x64/libtoupcam.so": b"x64",
        "linux/arm64/glibc/libtoupcam.so": b"arm64",
        "linux/arm64/musl/libtoupcam.so": b"musl",
        "linux/armhf/libtoupcam.so": b"armhf",
        "linux/udev/99-toupcam.rules": b"rules",
        "win/x64/toupcam.dll": b"dll",
        "doc/en.html": b"doc",
        **extra,
    }
    with zipfile.ZipFile(path, "w") as zf:
        zf.writestr("win/samples/demo/inc/toupcam.h", b"/* Version: 99.0.0 */")   # a sample's copy
        for name, content in files.items():
            zf.writestr(prefix + name, content)


@pytest.fixture
def touptek_folder(tmp_path, monkeypatch) -> Path:
    monkeypatch.setattr(touptek, "_root", lambda: tmp_path)
    folder = tmp_path / "External" / "touptek"
    folder.mkdir(parents=True)
    return folder


def test_fetch_touptek_extracts_header_libraries_and_udev_rule(touptek_folder, capsys) -> None:
    _toupcam_package(touptek_folder / "toupcamsdk.zip", "60.32549.20260908")
    _toupcam_package(touptek_folder / "toupcamsdk.20250101.zip", "57.27000.20250101")
    assert touptek.main() == 0
    root = touptek_folder / "Toupcam"
    files = {str(p.relative_to(root)) for p in root.rglob("*") if p.is_file()}
    assert files == {"inc/toupcam.h", "linux/x64/libtoupcam.so", "linux/arm64/glibc/libtoupcam.so",
                     "linux/udev/99-toupcam.rules", "VERSION"}
    assert (root / "VERSION").read_text() == "sdk=60.32549.20260908\n"     # newest by header, not by name
    assert (root / "linux/x64/libtoupcam.so").read_bytes() == b"x64"
    assert not (touptek_folder / "Toupcam.partial").exists()
    assert "x86_64, aarch64" in capsys.readouterr().out


def test_fetch_touptek_takes_a_package_packed_again_into_a_folder(touptek_folder) -> None:
    _toupcam_package(touptek_folder / "toupcamsdk.zip", prefix="toupcamsdk/")
    assert touptek.main() == 0
    assert (touptek_folder / "Toupcam/linux/arm64/glibc/libtoupcam.so").read_bytes() == b"arm64"


def test_fetch_touptek_keeps_the_old_tree_if_the_package_is_unusable(touptek_folder, capsys) -> None:
    assert touptek.main() == 1                                            # no package at all
    assert "no Toupcam SDK package" in capsys.readouterr().out
    (touptek_folder / "Toupcam").mkdir()
    (touptek_folder / "Toupcam" / "keep").write_text("")
    with zipfile.ZipFile(touptek_folder / "toupcamsdk.zip", "w") as zf:
        zf.writestr("inc/toupcam.h", b"/* Version: 1.2.3 */")
    assert touptek.main() == 1
    assert "holds no linux/x64/libtoupcam.so or linux/arm64/glibc/libtoupcam.so" in capsys.readouterr().out
    _toupcam_package(touptek_folder / "toupcamsdk.zip", version="")
    assert touptek.main() == 1
    assert "no version line" in capsys.readouterr().out
    (touptek_folder / "toupcamsdk.zip").write_bytes(b"not a zip")
    assert touptek.main() == 1
    assert "skipping toupcamsdk.zip" in capsys.readouterr().out
    assert (touptek_folder / "Toupcam" / "keep").exists()
    assert not (touptek_folder / "Toupcam.partial").exists()


def test_fetch_touptek_takes_no_path_outside_its_folder(touptek_folder) -> None:
    with zipfile.ZipFile(touptek_folder / "toupcamsdk.zip", "w") as zf:
        zf.writestr("../inc/toupcam.h", b"/* Version: 1.0 */")
        zf.writestr("/abs/inc/toupcam.h", b"/* Version: 1.0 */")
        zf.writestr("a/b/inc/toupcam.h", b"/* Version: 1.0 */")
        zf.writestr("../linux/x64/libtoupcam.so", b"x64")
    assert touptek.main() == 1
    assert not any(touptek_folder.parent.rglob("libtoupcam.so"))
