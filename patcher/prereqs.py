"""What the patcher needs installed, what's missing, and (on a Mac) installing it with Homebrew.

Homebrew asks for the Mac's password and prints a lot, so the install runs in a Terminal window the person
can watch; the patcher's window only starts it. Java comes from Eclipse Adoptium's website instead (its
installer works on every Mac, where Homebrew's Java doesn't on Intel Macs).
"""

import os
import platform
import shutil
import stat
import subprocess
import sys
import tempfile
from pathlib import Path

import jackbox_patcher as jp

STATE = Path.home() / ".cache" / "jackbox-patcher" / "skip-install-offer"
HOMEBREW_INSTALL = "https://raw.githubusercontent.com/Homebrew/install/HEAD/install.sh"


def is_mac():
    return sys.platform == "darwin"


def is_intel_mac():
    """True on an Intel Mac (not an Apple silicon Mac running this Python under Rosetta)."""
    if not is_mac():
        return False
    try:
        r = subprocess.run(["sysctl", "-n", "sysctl.proc_translated"], capture_output=True, text=True)
        if r.stdout.strip() == "1":
            return False
    except OSError:
        pass
    return platform.machine() == "x86_64"


def brew():
    p = shutil.which("brew")
    if p:
        return p
    for d in jp.BREW_BINS:
        if os.access(os.path.join(d, "brew"), os.X_OK):
            return os.path.join(d, "brew")
    return None


def java_ok():
    java = jp.find_tool("java")
    if not java:
        return False
    try:
        return subprocess.run([java, "-version"], capture_output=True).returncode == 0
    except OSError:
        return False


def wannacri_ok():
    # A package pip has just installed with --user is only seen if Python knows about that folder, which it
    # doesn't when the folder didn't exist yet when the patcher started.
    import importlib
    import site
    try:
        user = site.getusersitepackages()
        if os.path.isdir(user) and user not in sys.path:
            sys.path.append(user)
    except Exception:  # noqa: BLE001
        pass
    importlib.invalidate_caches()
    try:
        import wannacri  # noqa: F401
        return True
    except ImportError:
        return False


def missing():
    """[(key, what it's for)] for everything not installed. Keys: vgmstream, ffmpeg, java, wannacri."""
    out = []
    if not jp.find_tool("vgmstream-cli", ("vgmstream_cli", "vgmstream")):
        out.append(("vgmstream", "vgmstream: reads the FMOD sound banks"))
    if not jp.find_tool("ffmpeg"):
        out.append(("ffmpeg", "ffmpeg: converts the sounds and videos"))
    if not java_ok():
        out.append(("java", "Java: runs FFDec, which patches the game's loader"))
    if not wannacri_ok():
        out.append(("wannacri", "WannaCRI (a Python package): reads the CRIWARE videos"))
    return out


def java_url():
    arch = "x64" if is_intel_mac() or platform.machine() in ("x86_64", "AMD64") else "aarch64"
    osname = "mac" if is_mac() else ("windows" if sys.platform.startswith("win") else "linux")
    return f"https://adoptium.net/temurin/releases/?os={osname}&arch={arch}&package=jdk"


def offer_declined():
    return STATE.exists()


def remember_declined(declined=True):
    try:
        if declined:
            STATE.parent.mkdir(parents=True, exist_ok=True)
            STATE.write_text("The patcher won't offer to install its tools when it opens. "
                             "Use Advanced options > Install prerequisites instead.\n")
        elif STATE.exists():
            STATE.unlink()
    except OSError:
        pass


def _q(s):
    return "'" + str(s).replace("'", "'\\''") + "'"


def mac_install_script(keys):
    """Write a .command file that installs the Homebrew tools and WannaCRI for `keys`; its path, or None."""
    formulas = [k for k in ("ffmpeg", "vgmstream") if k in keys]
    lines = ["#!/bin/bash", "clear", 'echo "Installing what the Jackbox patcher needs."', "echo"]
    if formulas:
        if is_intel_mac():
            lines += ['echo "This is an Intel Mac: Homebrew no longer has ready-made programs for Intel Macs, so it"',
                      'echo "builds them from source. That takes much longer (an hour or more is normal); leave this"',
                      'echo "window open until it says it has finished."', "echo"]
        lines += ['BREW="$(command -v brew || true)"',
                  'for d in /opt/homebrew/bin /usr/local/bin; do [ -z "$BREW" ] && [ -x "$d/brew" ] && BREW="$d/brew"; done',
                  'if [ -z "$BREW" ]; then',
                  '  echo "Installing Homebrew first (it will ask for your Mac password; nothing shows as you type it)."',
                  f'  /bin/bash -c "$(curl -fsSL {HOMEBREW_INSTALL})" || {{ echo; echo "Homebrew could not be installed."; exit 1; }}',
                  '  for d in /opt/homebrew/bin /usr/local/bin; do [ -x "$d/brew" ] && BREW="$d/brew"; done',
                  'fi',
                  f'"$BREW" install {" ".join(formulas)} || {{ echo; echo "Homebrew could not install everything (see above)."; exit 1; }}']
    if "wannacri" in keys:
        lines += ['echo "Installing WannaCRI ..."',
                  f'{_q(sys.executable)} -m pip install --user wannacri || '
                  f'{_q(sys.executable)} -m pip install --user --break-system-packages wannacri || '
                  '{ echo; echo "WannaCRI could not be installed (see above)."; exit 1; }']
    lines += ["echo", 'echo "Finished. Close this window and go back to the Jackbox patcher."']
    if len(lines) <= 6:
        return None
    d = Path(tempfile.mkdtemp(prefix="jackbox-patcher-"))
    f = d / "Install for Jackbox patcher.command"
    f.write_text("\n".join(lines) + "\n", encoding="utf-8")
    f.chmod(f.stat().st_mode | stat.S_IXUSR | stat.S_IXGRP | stat.S_IXOTH)
    return f


def start_mac_install(keys):
    """Open Terminal running the install for `keys` (Homebrew tools, WannaCRI). True if it started."""
    script = mac_install_script(keys)
    if script is None:
        return False
    return subprocess.run(["open", "-a", "Terminal", str(script)]).returncode == 0


def open_java_page():
    import webbrowser
    webbrowser.open(java_url())


def manual_steps(keys):
    """How to install `keys` by hand, for systems the patcher can't install on."""
    steps = []
    if sys.platform.startswith("win"):
        if "ffmpeg" in keys:
            steps.append("ffmpeg: in Command Prompt, winget install Gyan.FFmpeg")
        if "vgmstream" in keys:
            steps.append("vgmstream: download vgmstream-win64.zip from github.com/vgmstream/vgmstream/releases "
                         "and put its folder on your PATH")
    else:
        if "ffmpeg" in keys:
            steps.append("ffmpeg: your package manager (e.g. sudo apt install ffmpeg)")
        if "vgmstream" in keys:
            steps.append("vgmstream: vgmstream-linux-cli.zip from github.com/vgmstream/vgmstream/releases, "
                         "with vgmstream-cli put on your PATH")
    if "java" in keys:
        steps.append("Java: Eclipse Temurin from " + java_url())
    if "wannacri" in keys:
        steps.append(f"WannaCRI: {sys.executable} -m pip install --user wannacri")
    return steps
