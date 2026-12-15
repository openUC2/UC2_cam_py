"""The environment of the camera processes that load a camera SDK.

Only those processes get these variables (see :mod:`._process`); the
application's own environment stays as it is, so another program of the same
SDK that it starts is not affected.

The MVS SDK reads ``ALLUSERSPROFILE`` (the parent of its GenICam XML cache) once,
while libMvCameraControl loads, so it has to be set before the process starts;
without it the SDK uses ``/GenICam/xml/cache``. An MVS installer exports these
variables system-wide pointing into /opt/MVS, so they are replaced: uc2_cam_py
uses the SDK copy in its own package (``_mvs/``) and keeps the cache in the
user's cache directory.

The Galaxy SDK (Daheng) finds its files next to its own library and needs no
variable for them. It also keeps its cache there (``<hash>.cache``, about 40 KB
per camera model), which cannot be moved; if the directory is not writable, it
works without one, and opening a camera takes about a second longer.

The Toupcam SDK (ToupTek) is a single library and needs nothing.
"""

from __future__ import annotations

import os
from pathlib import Path

from . import _hik


def cache_dir() -> Path:
    """Directory that holds the MVS SDK's GenICam XML cache."""
    base = os.environ.get("XDG_CACHE_HOME") or os.path.expanduser("~/.cache")
    return Path(base) / "uc2_cam_py"


def bundled_mvs() -> Path | None:
    """The MVS SDK copy installed next to the extension module, if there is one."""
    root = Path(_hik.__file__).parent / "_mvs"
    return root if root.is_dir() else None


def mvs_environment() -> dict[str, str]:
    """Variables for a process that loads the MVS SDK; creates the cache directory."""
    cache = cache_dir()
    try:
        cache.mkdir(parents=True, exist_ok=True)
    except OSError:
        pass   # the SDK then just runs without its XML cache
    env = {"ALLUSERSPROFILE": str(cache)}
    root = bundled_mvs()
    if root is not None:
        env["MVCAM_SDK_PATH"] = str(root)
        env["MVCAM_COMMON_RUNENV"] = str(root / "lib")
        env["MVCAM_GENICAM_CLPROTOCOL"] = str(root / "lib" / "CLProtocol")
    return env


def daheng_environment() -> dict[str, str]:
    """Variables for a process that loads the Galaxy SDK."""
    # Its logging library otherwise writes "log4cplus:ERROR No appenders ..." to stderr.
    return {"LOG4CPLUS_LOGLOG_QUIETMODE": "1"}


def touptek_environment() -> dict[str, str]:
    """Variables for a process that loads the Toupcam SDK: none."""
    return {}
