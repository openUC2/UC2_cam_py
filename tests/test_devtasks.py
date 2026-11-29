"""The developer commands ``uv run main | py_tests | c_tests | all_tests | py_versions`` (tools/devtasks)."""

from __future__ import annotations

import sys
from importlib.metadata import entry_points
from pathlib import Path

import pytest
import uc2_devtasks


def test_the_commands_are_registered() -> None:
    scripts = {ep.name: ep.value for ep in entry_points(group="console_scripts")}
    assert scripts["main"] == "uc2_cam_py.__main__:main"
    for name in ("py_tests", "c_tests", "all_tests", "py_versions"):
        assert scripts[name] == f"uc2_devtasks:{name}"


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
