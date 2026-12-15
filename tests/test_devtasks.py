"""The developer commands ``uv run main | py_tests | c_tests | all_tests | py_versions | fetch_*`` (tools/devtasks)."""

from __future__ import annotations

import io
import sys
import tarfile
import zipfile
from importlib.metadata import entry_points
from pathlib import Path

import pytest
import uc2_devtasks
from uc2_devtasks import daheng, touptek


def test_the_commands_are_registered() -> None:
    scripts = {ep.name: ep.value for ep in entry_points(group="console_scripts")}
    assert scripts["main"] == "uc2_cam_py.__main__:main"
    for name in ("py_tests", "c_tests", "all_tests", "py_versions"):
        assert scripts[name] == f"uc2_devtasks:{name}"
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
