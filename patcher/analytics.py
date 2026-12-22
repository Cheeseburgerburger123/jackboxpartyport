"""Anonymous usage stats, only for people who said yes (asked on the patcher window's first launch; changed in
Advanced options). Nothing is sent from Terminal, or with JACKBOX_PATCHER_NO_ANALYTICS set.

What's sent, to Google Analytics (GA4 Measurement Protocol): a random ID made on this computer when you say
yes, Mac or Windows, Intel or Apple Silicon, the patcher's version, which game loader (e.g. TJPPLoader), which
options were ticked, which Advanced option was used, how long it took, and whether it worked or the kind of
problem (e.g. "ffmpeg missing"). Never file or folder names, your name, or anything from the game or SD card.

The API secret below has to be in the code for this to work at all, so it isn't really secret: anyone could
send made-up events with it. It would only affect the usage data I get in Google Analytics tho, so I guess it wouldn't be the end of the world.
Stil, as tempting and funny as this would be for a quick laugh, please don't do that :).
"""

import json
import os
import platform
import re
import sys
import threading
import time
import urllib.request
import uuid
from pathlib import Path

from patcher_version import VERSION
MEASUREMENT_ID = "G-ZDG68Y43DC"
API_SECRET = "yO8aqXvrTE6qtLRfY1YXJQ"
URL = f"https://www.google-analytics.com/mp/collect?measurement_id={MEASUREMENT_ID}&api_secret={API_SECRET}"
CONFIG = Path.home() / ".cache" / "jackbox-patcher" / "analytics.json"
SESSION = str(int(time.time()))


def _load():
    try:
        return json.loads(CONFIG.read_text(encoding="utf-8"))
    except (OSError, ValueError):
        return {}


def _save(cfg):
    try:
        CONFIG.parent.mkdir(parents=True, exist_ok=True)
        CONFIG.write_text(json.dumps(cfg), encoding="utf-8")
    except OSError:
        pass


def asked():
    """Whether the person has answered the question yet."""
    return "enabled" in _load()


def enabled():
    return bool(_load().get("enabled")) and not os.environ.get("JACKBOX_PATCHER_NO_ANALYTICS")


def set_enabled(on):
    cfg = _load()
    cfg["enabled"] = bool(on)
    if on and not cfg.get("client_id"):
        cfg["client_id"] = str(uuid.uuid4())
    if not on:
        cfg.pop("client_id", None)  # saying yes again later starts a new ID
    _save(cfg)


def _system():
    if sys.platform == "darwin":
        os_name = "mac"
    elif os.name == "nt":
        os_name = "windows"
    else:
        os_name = "linux"
    arch = platform.machine().lower()
    if os_name == "mac":
        try:  # Python under Rosetta reports x86_64 on Apple Silicon
            import prereqs
            arch = "intel" if prereqs.is_intel_mac() else "apple_silicon"
        except Exception:  # noqa: BLE001
            pass
    return os_name, arch


# The kind of problem, from the error message, without any paths or names in it.
PROBLEMS = [
    ("ffmpeg", "ffmpeg_missing_or_failed"), ("vgmstream", "vgmstream_missing_or_failed"),
    ("java", "java_missing"), ("wannacri", "wannacri_missing"), ("ffdec", "ffdec_failed"),
    ("loader", "no_loader_found"), ("already on the card", "already_on_card"),
    ("doesn't look like a wii u sd card", "not_an_sd_card"), ("no space", "disk_full"),
    ("permission", "permission_denied"), ("patched", "not_a_patched_folder"),
]


def problem_kind(msg):
    low = str(msg).lower()
    for needle, kind in PROBLEMS:
        if needle in low:
            return kind
    m = re.match(r"Something went wrong: (\w+)", str(msg))
    return ("error_" + m.group(1))[:40] if m else "other"


def event(name, **params):
    """Send one event in the background, if the person said yes. Never fails or waits."""
    cfg = _load()
    if not cfg.get("enabled") or not cfg.get("client_id") or os.environ.get("JACKBOX_PATCHER_NO_ANALYTICS"):
        return
    os_name, arch = _system()
    params = {k: (v if isinstance(v, (int, float)) else str(v)[:100]) for k, v in params.items() if v is not None}
    params.update(os=os_name, arch=arch, patcher_version=VERSION, session_id=SESSION, engagement_time_msec=1)
    body = json.dumps({"client_id": cfg["client_id"], "events": [{"name": name, "params": params}]}).encode()

    def send():
        try:
            req = urllib.request.Request(URL, data=body, headers={"Content-Type": "application/json"})
            urllib.request.urlopen(req, timeout=10).read()
        except Exception:  # noqa: BLE001  (no internet, blocked: stats just don't arrive)
            pass

    threading.Thread(target=send, daemon=True).start()
