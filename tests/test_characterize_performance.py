"""Examples/CharacterizePerformance.py: saving (write and readout time per image) and to_rgba."""

from __future__ import annotations

import json
import subprocess
import sys
from pathlib import Path

import pytest

from conftest import hik_camera_connected

ROOT = Path(__file__).resolve().parent.parent
SCRIPT = ROOT / "Examples" / "CharacterizePerformance.py"
#: Faster than the simulated camera's default 10 images/s, and few to_rgba runs.
SIM = ("--simulated", "--frame-rate", "50", "--rgba-reps", "2")
#: Lines of part A and of part B.
SAVING = ("A. Saving images", "write per image", "readout per image", "frame interval", "close (fsync)",
          "disk throughput", "camera data rate")
RGBA = ("B. Converting for display: to_rgba (kernel set:", "camera image:", "synthetic 1920 x 1200",
        "Mono16, full size", "RGB8, 1/2 width", "BayerRG8, full size", "memory copy of")


def run(*args: str, cwd: Path | None = None) -> subprocess.CompletedProcess[str]:
    return subprocess.run(
        [sys.executable, str(SCRIPT), *args],
        check=False, capture_output=True, text=True, timeout=180, cwd=cwd,
    )


def check_report(result: subprocess.CompletedProcess[str], output: Path, images: int, rgba: bool = True) -> None:
    assert result.returncode == 0, result.stderr
    for line in SAVING:
        assert line in result.stdout
    for line in RGBA:
        assert (line in result.stdout) == rgba, line
    if rgba:
        assert "skipped" not in result.stdout       # every to_rgba case ran
    assert output.exists()
    sidecar = json.loads(output.with_suffix(".json").read_text())
    assert sidecar["container"] == output.name             # renamed along with the file
    assert sidecar["writeStats"]["framesSaved"] >= images
    assert not list(output.parent.glob(".measure_*"))      # the work folder is gone


def test_the_script_measures_with_the_simulated_camera(tmp_path: Path) -> None:
    output = tmp_path / "data" / "Sample.uc2rb"
    check_report(run(*SIM, "--images", "20", "--output", str(output)), output, 20)


def test_the_default_target_is_examples_in_the_working_directory(tmp_path: Path) -> None:
    result = run(*SIM, "--images", "5", cwd=tmp_path)
    check_report(result, tmp_path / "Examples" / "SampleData.uc2rb", 5)


def test_a_second_run_replaces_the_recording(tmp_path: Path) -> None:
    output = tmp_path / "SampleData.uc2rb"
    check_report(run(*SIM, "--images", "5", "--output", str(output)), output, 5)
    second = run(*SIM, "--images", "8", "--output", str(output))
    check_report(second, output, 8)
    assert "replaced the previous SampleData.uc2rb" in second.stdout
    assert sorted(p.name for p in tmp_path.iterdir()) == ["SampleData.json", "SampleData.uc2rb"]


def test_no_rgba_measures_only_the_saving(tmp_path: Path) -> None:
    output = tmp_path / "SampleData.uc2rb"
    check_report(run(*SIM, "--images", "5", "--no-rgba", "--output", str(output)), output, 5, rgba=False)


def test_the_kernel_set_of_this_machine_is_named(tmp_path: Path) -> None:
    result = run(*SIM, "--images", "5", "--output", str(tmp_path / "x.uc2rb"))
    assert result.returncode == 0, result.stderr
    from uc2_cam_py import _hik
    assert f"(kernel set: {_hik.convert_kernels()}, median of 2 runs)" in result.stdout


@pytest.mark.parametrize("args, message", [
    (("--images", "1"), "at least 2"),
    (("--rgba-reps", "0"), "--rgba-reps must be at least 1"),
])
def test_bad_arguments_are_refused(tmp_path: Path, args, message) -> None:
    result = run(*SIM, *args, "--output", str(tmp_path / "x.uc2rb"))
    assert result.returncode == 2   # argparse
    assert message in result.stderr


def test_without_a_camera_the_script_says_so(tmp_path: Path) -> None:
    if hik_camera_connected():
        pytest.skip("a HikRobot camera is connected")
    result = run("--images", "5", "--output", str(tmp_path / "x.uc2rb"))
    assert result.returncode == 1
    assert "No HikRobot camera found" in result.stderr


@pytest.mark.hardware
def test_the_script_measures_with_the_hikrobot_camera(tmp_path: Path) -> None:
    if not hik_camera_connected():
        pytest.skip("no HikRobot camera connected")
    output = tmp_path / "SampleData.uc2rb"
    check_report(run("--images", "20", "--rgba-reps", "2", "--output", str(output)), output, 20)
