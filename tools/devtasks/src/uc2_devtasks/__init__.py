"""Developer commands for uc2_cam_py: ``uv run py_tests | c_tests | all_tests | py_versions``.

Each command returns the exit code of the tool it runs, so ``uv run ...``
fails exactly when the tests fail. ``uv run main`` needs no code here: it is
the entry point ``uc2_cam_py.__main__:main`` (see ../../pyproject.toml).
"""

from __future__ import annotations

import os
import re
import shutil
import subprocess
import sys
import tomllib
from collections.abc import Mapping
from pathlib import Path

#: Project root. The package is installed editable, so this file stays at
#: <root>/tools/devtasks/src/uc2_devtasks/__init__.py.
ROOT = Path(__file__).resolve().parents[4]
#: CMake preset whose tree c_tests builds and tests (the default, with the Python module).
PRESET = "debug"


def _root() -> Path:
    if not (ROOT / "pyproject.toml").is_file() or not (ROOT / "CMakePresets.json").is_file():
        raise SystemExit(f"uc2_devtasks: no uc2_cam_py project at {ROOT} - install it editable from tools/devtasks")
    return ROOT


def _run(cmd: list[str], env: Mapping[str, str] | None = None) -> int:
    print("+ " + " ".join(cmd), flush=True)
    return subprocess.call(cmd, cwd=_root(), env=env)


def _cached(cache: Path, key: str, fallback: str) -> str:
    """Value of ``key`` in a CMakeCache.txt (``KEY:TYPE=value``), else ``fallback``."""
    for line in cache.read_text(errors="replace").splitlines():
        if line.startswith(key + ":"):
            return line.split("=", 1)[1]
    return fallback


def _py_tests(args: list[str]) -> int:
    return _run([sys.executable, "-m", "pytest", *args])


def _configure_command(cache: Path) -> list[str] | None:
    """The cmake call that ``c_tests`` must configure ``build/<PRESET>`` with first, ``None`` if the tree is fine.

    A tree whose cmake is gone (``uv sync`` recreated .venv, e.g. for another Python) still points
    into the old venv for cmake, Python and pybind11, so it is configured afresh.
    """
    if not cache.is_file():
        return ["cmake", "--preset", PRESET]
    configured_with = _cached(cache, "CMAKE_COMMAND", "cmake")
    if shutil.which(configured_with):
        return None
    print(f"c_tests: build/{PRESET} was configured with {configured_with}, which no longer exists"
          " - configuring it afresh", flush=True)
    return ["cmake", "--preset", PRESET, "--fresh"]


def _c_tests(args: list[str]) -> int:
    cache = _root() / "build" / PRESET / "CMakeCache.txt"
    configure = _configure_command(cache)
    if configure:
        rc = _run(configure)
        if rc:
            return rc
    # Build with the cmake that configured the tree: under `uv run` the venv's cmake
    # comes first on PATH and may be a different version.
    cmake = _cached(cache, "CMAKE_COMMAND", "cmake")
    ctest = _cached(cache, "CMAKE_CTEST_COMMAND", "ctest")
    rc = _run([cmake, "--build", "--preset", PRESET])
    if rc:
        return rc
    return _run([ctest, "--preset", PRESET, "--output-on-failure", *args])


def _supported_versions(spec: str) -> list[str]:
    """The Python versions a ``requires-python`` of the form ``>=3.A,<3.B`` allows: 3.A ... 3.(B-1)."""
    m = re.fullmatch(r">=\s*3\.(\d+)\s*,\s*<\s*3\.(\d+)", spec.strip())
    if not m or int(m[1]) >= int(m[2]):
        raise SystemExit(f"py_versions: requires-python {spec!r} is not of the form '>=3.A,<3.B'")
    return [f"3.{minor}" for minor in range(int(m[1]), int(m[2]))]


def _project_versions() -> list[str]:
    """The Python versions of the project's ``requires-python`` (pyproject.toml is the one source)."""
    with (_root() / "pyproject.toml").open("rb") as f:
        return _supported_versions(tomllib.load(f)["project"]["requires-python"])


def _split_versions(args: list[str], supported: list[str]) -> tuple[list[str], list[str]]:
    """Leading ``3.N`` arguments pick the versions (none: all of them); the rest goes to pytest."""
    count = 0
    while count < len(args) and re.fullmatch(r"3\.\d+", args[count]):
        count += 1
    picked, rest = args[:count], args[count:]
    outside = [v for v in picked if v not in supported]
    if outside:
        raise SystemExit(f"py_versions: {', '.join(outside)} not allowed by requires-python "
                         f"({', '.join(supported)})")
    return picked or list(supported), rest


def _venv(version: str) -> Path:
    """The environment py_versions keeps for one Python version (build/ is ignored by git)."""
    return _root() / "build" / f"venv-py{version}"


def _py_tests_under(version: str, args: list[str]) -> int:
    """Set up the environment of ``version`` from uv.lock, build the extension into it, run pytest."""
    venv = _venv(version)
    python = str(venv / "bin" / "python")
    env = {**os.environ, "UV_PROJECT_ENVIRONMENT": str(venv)}
    env.pop("VIRTUAL_ENV", None)        # the .venv of `uv run`, not this one
    uv = os.environ.get("UV", "uv")     # `uv run` names the uv that started it
    steps = (
        # The dependencies (with the dev group: pybind11, scikit-build-core) exactly as locked.
        # Without an interpreter for `version` uv stops here and names the `uv python install`.
        [uv, "sync", "--locked", "--inexact", "--no-install-project", "--python", version],
        # The extension, built with the locked pybind11 like `uv pip install -e .
        # --no-build-isolation` in .venv; scikit-build-core keeps one tree per version.
        [uv, "pip", "install", "--python", python, "-e", ".", "--no-build-isolation"],
        [python, "-m", "pytest", *args],
    )
    for cmd in steps:
        rc = _run(cmd, env)
        if rc:
            return rc
    return 0


def py_tests() -> int:
    """``uv run py_tests [pytest arguments]``: the pytest suite."""
    return _py_tests(sys.argv[1:])


def c_tests() -> int:
    """``uv run c_tests [ctest arguments]``: build the debug preset, then run CTest."""
    return _c_tests(sys.argv[1:])


def all_tests() -> int:
    """``uv run all_tests``: C++ and Python tests; both always run."""
    if sys.argv[1:]:
        raise SystemExit("all_tests takes no arguments - use c_tests / py_tests to pass some")
    results = {"C++": _c_tests([]), "Python": _py_tests([])}
    summary = ", ".join(f"{name} {'passed' if rc == 0 else f'FAILED (exit {rc})'}" for name, rc in results.items())
    print(f"\nall_tests: {summary}")
    return 0 if not any(results.values()) else 1


def py_versions() -> int:
    """``uv run py_versions [3.N ...] [pytest arguments]``: pytest under every supported Python.

    The versions come from ``requires-python``; leading ``3.N`` arguments pick some of them.
    Every version runs, even after one failed. The C++ tests do not depend on the Python
    version and stay in ``c_tests`` / ``all_tests``.
    """
    versions, args = _split_versions(sys.argv[1:], _project_versions())
    results = {version: _py_tests_under(version, args) for version in versions}
    summary = ", ".join(f"{v} {'passed' if rc == 0 else f'FAILED (exit {rc})'}" for v, rc in results.items())
    print(f"\npy_versions: {summary}")
    return 0 if not any(results.values()) else 1
