"""The interactive entry point ``python -m uc2_cam_py`` (without a display)."""

from __future__ import annotations

import logging
import os
import pty
import select
import signal
import subprocess
import sys
import time
from collections.abc import Callable
from pathlib import Path

import pytest

import uc2_cam_py
from uc2_cam_py import __main__ as cli


@pytest.fixture
def answers(monkeypatch) -> list[str]:
    """Lines that input() returns one by one (then EOF); the run stays headless."""
    lines: list[str] = []

    def fake_input(prompt: str = "") -> str:
        if not lines:
            raise EOFError
        return lines.pop(0)

    monkeypatch.setattr("builtins.input", fake_input)
    monkeypatch.setattr("sys.argv", ["uc2_cam_py"])
    monkeypatch.setattr(logging, "basicConfig", lambda **kwargs: None)   # leave pytest's logging alone
    monkeypatch.delenv("DISPLAY", raising=False)
    monkeypatch.delenv("WAYLAND_DISPLAY", raising=False)
    return lines


def test_lists_the_cameras_and_quits_on_an_empty_answer(answers, capsys) -> None:
    answers.append("")
    assert cli.main() == 0
    out = capsys.readouterr().out
    assert "Index" in out and "Vendor" in out and "Connection" in out
    assert "UC2-SIM" in out and "Simulated" in out and "SIM-0001" in out


def test_opens_the_chosen_camera_live_and_stops_on_enter(answers, capsys, monkeypatch) -> None:
    index = next(i for i, c in enumerate(uc2_cam_py.list_cameras()) if c.vendor == "Simulated")
    opened = []
    create = uc2_cam_py.create_camera

    def spy(**kwargs):
        cam = create(**kwargs)
        opened.append((cam, kwargs))
        return cam

    monkeypatch.setattr(uc2_cam_py, "create_camera", spy)
    answers += ["x", "99", str(index), ""]   # two invalid answers, the choice, then Enter
    assert cli.main() == 0

    cam, kwargs = opened[0]
    assert kwargs["vendor"] == "Simulated" and kwargs["serial"] == "SIM-0001"
    assert kwargs["store_image_data"] is False
    assert kwargs["debug_window"] is True and kwargs["start_on_init"] is True
    assert cam._closed                        # closed on the way out
    assert "Please enter a number from 0 to" in capsys.readouterr().out


def test_opens_a_webcam_by_its_device_because_serial_numbers_repeat(answers, monkeypatch) -> None:
    """One webcam often shows up as two devices (colour and infrared) with the same serial number."""
    paths = ["/dev/v4l/by-id/usb-Webcam-index0", "/dev/v4l/by-path/usb-Webcam-index0"]
    found = [uc2_cam_py.CameraInfo(vendor="V4L2", model="Webcam", serial="01.00.00", connection_type="USB2",
                                   device=path) for path in paths]
    opened = []
    create = uc2_cam_py.create_camera

    def fake_create(**kwargs):
        opened.append(kwargs)
        return create(vendor="Simulated", store_image_data=False)

    monkeypatch.setattr(uc2_cam_py, "list_cameras", lambda: found)
    monkeypatch.setattr(uc2_cam_py, "create_camera", fake_create)
    answers += ["1", ""]
    assert cli.main() == 0
    assert opened[0]["vendor"] == "V4L2" and opened[0]["device"] == paths[1]
    assert opened[0].get("serial") is None    # would be ambiguous


def test_opens_a_camera_without_a_serial_number_by_its_index(answers, monkeypatch) -> None:
    """The search finds no serial numbers of ToupTek cameras; the index counts per vendor and connection."""
    def info(vendor: str, serial: str, connection_type: str = "USB3") -> uc2_cam_py.CameraInfo:
        return uc2_cam_py.CameraInfo(vendor, "Same model", serial, connection_type)

    found = [info("Daheng", "1"), info("ToupTek", "", "USB2"), info("ToupTek", ""), info("ToupTek", "")]
    opened = []
    create = uc2_cam_py.create_camera

    def fake_create(**kwargs):
        opened.append(kwargs)
        return create(vendor="Simulated", store_image_data=False)

    monkeypatch.setattr(uc2_cam_py, "list_cameras", lambda: found)
    monkeypatch.setattr(uc2_cam_py, "create_camera", fake_create)
    answers += ["3", ""]
    assert cli.main() == 0
    which = {k: opened[0].get(k) for k in ("vendor", "connection_type", "index", "serial")}
    assert which == {"vendor": "ToupTek", "connection_type": "USB3", "index": 1, "serial": None}


def _run_in_a_terminal(stop: Callable[[int, int], None]) -> tuple[int, str]:
    """Show the simulated camera with the real program, then stop(pid, terminal); (exit code, output).

    A process and a terminal of its own, because the end of the process is tested, too.
    """
    terminal, program_side = pty.openpty()
    env = {k: v for k, v in os.environ.items() if k not in ("DISPLAY", "WAYLAND_DISPLAY")}
    # In a new session, the terminal that is opened first becomes the one whose Ctrl+C counts.
    process = subprocess.Popen(["sh", "-c", 'exec "$1" -m uc2_cam_py <>"$0" >&0 2>&1',
                                os.ttyname(program_side), sys.executable], env=env, start_new_session=True)
    out, chosen, stopped = b"", False, False
    try:
        deadline = time.monotonic() + 60
        while time.monotonic() < deadline:
            ended = process.poll() is not None
            while select.select([terminal], [], [], 0.1)[0]:
                out += os.read(terminal, 4096)
            if ended:
                return process.returncode, out.decode()
            if not chosen and b"Camera index" in out:
                row = next(line for line in out.decode().splitlines() if "UC2-SIM" in line)
                os.write(terminal, row.split()[0].encode() + b"\n")
                chosen = True
            if not stopped and b"Live view running" in out:
                time.sleep(0.5)   # until the program waits for a key
                stop(process.pid, terminal)
                stopped = True
                deadline = time.monotonic() + 10
        pytest.fail("the program did not end:\n" + out.decode())
    finally:
        process.kill()
        process.wait()
        os.close(terminal)
        os.close(program_side)


@pytest.mark.parametrize("key", [b"\n", b"\x03"], ids=["Enter", "Ctrl+C"])
def test_one_key_ends_the_program(key) -> None:
    code, out = _run_in_a_terminal(lambda pid, terminal: os.write(terminal, key))
    assert code == 0
    assert "Camera closed" in out


def test_a_lost_camera_ends_the_program() -> None:
    """Nobody has to press a key for a camera that is gone. Here its process dies; unplugging ends
    the acquisition the same way."""
    if not uc2_cam_py.defaults.SEPARATE_PROCESS:
        pytest.skip("needs a camera process")

    def kill_the_camera_process(pid: int, _terminal: int) -> None:
        children = Path(f"/proc/{pid}/task/{pid}/children").read_text().split()
        assert len(children) == 1
        os.kill(int(children[0]), signal.SIGKILL)

    code, out = _run_in_a_terminal(kill_the_camera_process)
    assert code == 1
    assert "live view ended" in out
