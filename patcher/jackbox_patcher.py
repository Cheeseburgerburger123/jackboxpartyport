#!/usr/bin/env python3
"""Turn a Jackbox Party Starter install into a folder Flashplayer Emu can run on the Wii U.

Usage:
    python3 jackbox_patcher.py                       (opens a window)
    python3 jackbox_patcher.py <game folder or .app> [output folder]

The game folder is the one that holds the game's loader SWF: TJSPLoader.swf (Party Starter),
TJPP<n>Loader.swf or similar (Party Packs), Drawful2.swf, Quiplash.swf, Fib.swf... On a Mac the .app works
too: it is searched. The output folder (default: next to this script, named after the loader) is a new copy;
the original install is only read. Copy it to the SD card as sd:/wiiu/apps/flashplayeremu/swf/<loader>/.

What it does:
  1. copies the game, leaving out the CRIWARE .usm videos (replaced in step 6) and the .ogg sounds (step 4);
  2. patches the loader SWF with FFDec: getUrl fix, and AudioEvent plays MP3s instead of FMOD
     (loader_patch.py, audio_fallback.as);
  3. edits every jbg.config.jet (env air, .mp3/.flv, debug and logging off, ...);
  4. converts the game's loose .ogg sounds (the narrator's lines, spoken prompts, some music) to .mp3;
  5. extracts every sound from the FMOD .bank files to fmod/<bank>/<name>.mp3 and writes
     fmod/fmod-index.json, which the patched AudioEvent reads to find each sound;
  6. converts every .usm video to a 640x360 H.264 .flv the Wii U can decode;
  7. makes the gamepad/ folder for the Jackbox app's GamePad screen: fonts exported from the
     lobby SWF (Quiplash 3: StaffordPro Bold/Medium, langoPX) and the lobby video.

Games already on the SD card are brought up to date with --doctor <SD card> (doctor.py).

Needs: Python 3.8+, ffmpeg, vgmstream-cli, Java 11+, and the Python package wannacri.
On a Mac with Homebrew:
    brew install ffmpeg vgmstream openjdk
    python3 -m pip install --user wannacri
FFDec (the Flash decompiler) is downloaded into ~/.cache/jackbox-patcher the first time,
or pass --ffdec /path/to/ffdec.jar.
"""

import argparse
import concurrent.futures as cf
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import threading
import time
import urllib.request
import zipfile
import zlib
from collections import defaultdict
from pathlib import Path

HERE = Path(__file__).resolve().parent
from patcher_version import VERSION  # noqa: E402

if __name__ == "__main__":
    # The patcher's other files import jackbox_patcher: give them this copy of it, not a second one (which would
    # have its own log and its own PatcherError, that nothing here would catch).
    sys.modules.setdefault("jackbox_patcher", sys.modules["__main__"])

FFDEC_VERSION = "26.6.0"
FFDEC_URL = ("https://github.com/jindrapetrik/jpexs-decompiler/releases/download/"
             f"version{FFDEC_VERSION}/ffdec_{FFDEC_VERSION}.zip")
# A Jackbox game's loader SWF, next to its jbg.config.jet.
LOADER_NAME = re.compile(r"^(TJ\w*Loader|Drawful2|Quiplash\w*|Fib\w*)\.swf$", re.I)
PATCHED_CLASSES = ["jackboxgames.nativeoverride.AudioEvent", "jackboxgames.loader.JBGLoader"]

# Must match _normalize() in the patched AudioEvent.as.
FALLBACK_PREFIXES = ["bsfx", "q3", "tmp2", "teeko", "loader", "picker"]
# Voice lines recorded for another language end in a language tag (A_fr, theRoomCodeIs_es, W_pt-BR).
LANG_TAG = re.compile(r"[_\- ](de|fr|it|es|esxl|es-xl|xl|pt-?br)([_\- ]?\d+)?$", re.I)
FULL_LOCALE = re.compile(r"_[a-z]{2}-[A-Z]{2}$")  # e.g. TMP2_SONG_MIX4824_de-DE: the only copy, keep it
# ...except in a host (voice) bank, where a full locale is a translation (A_it-IT), as is a language in front
# (esES_D, esXL-A, frFR_B).
LANG_PREFIX = re.compile(r"^(de|fr|it|es|pt)-?(DE|FR|IT|ES|XL|BR)[_\- ]", re.I)

VIDEO_SIZE = (640, 360)

# Art for a GamePad screen, for an app that shows one (Flashplayer Emu doesn't use it): fonts exported from each game's lobby SWF,
# matched by name, and its lobby video. game folder (lower case) -> (lobby SWF, {file suffix: font name}).
GAMEPAD_ART = {
    "quiplash3": ("swf/quiplash3_lobby.swf",
                  {"font_big": "staffordprobold", "font": "staffordpromedium", "font_button": "langopx"}),
}


class PatcherError(Exception):
    pass


LOG_SINK = None  # the window's log, when there is one


def log(msg):
    if LOG_SINK:
        LOG_SINK(msg)
    else:
        print(msg, flush=True)


PROGRESS_SINK = None  # the window's progress bar: called with (fraction 0..1, text)


def _size(n):
    for unit in ("bytes", "KB", "MB", "GB"):
        if n < 1024 or unit == "GB":
            return f"{n:.0f} {unit}" if unit == "bytes" else f"{n:.1f} {unit}"
        n /= 1024


def _duration(sec):
    sec = int(sec)
    if sec < 60:
        return "less than a minute"
    if sec < 3600:
        return f"{(sec + 30) // 60} min"
    return f"{sec // 3600} h {(sec % 3600) // 60:02d} min"


class Progress:
    """How far one step has got, with a time left worked out from how fast it has gone so far.

    `total` is the work in bytes (what the time left is based on); `count` is how many things there are
    (files, banks, videos), shown when given."""

    def __init__(self, what, total, count=None, noun=""):
        self.what, self.total, self.count, self.noun = what, max(total, 1), count, noun
        self.done = self.done_count = 0
        self.t0 = time.monotonic()
        self.shown = self.printed = 0.0
        self.finished = False
        self.lock = threading.Lock()
        self.show(force=True)

    def add(self, amount, items=0):
        with self.lock:
            self.done += amount
            self.done_count += items
        self.show()

    def text(self):
        frac = min(self.done / self.total, 1.0)
        if self.count is not None:
            amount = f"{self.done_count} of {self.count} {self.noun}"
        else:
            amount = f"{_size(self.done)} of {_size(self.total)}"
        s = f"{self.what}: {amount} ({frac:.0%})"
        elapsed = time.monotonic() - self.t0
        if frac < 1 and frac >= 0.01 and elapsed >= 5:
            left = _duration(elapsed / frac * (1 - frac))
            s += f", {left} left" if left.startswith("less") else f", about {left} left"
        return frac, s

    def show(self, force=False):
        now = time.monotonic()
        finished = self.done >= self.total and not self.finished  # (100% is only said once)
        self.finished = self.finished or finished
        if not (force or finished) and now - self.shown < 0.5:
            return
        self.shown = now
        frac, s = self.text()
        if PROGRESS_SINK:
            PROGRESS_SINK(frac, s)
        elif force or finished or now - self.printed >= 15:
            self.printed = now
            print("  " + s, flush=True)


def die(msg):
    raise PatcherError(msg)


def run(cmd, **kw):
    return subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, text=True, errors="replace", **kw)


def run_ffmpeg(cmd, **kw):
    """Run ffmpeg. A full card stops everything: whatever else it made would be cut off or missing."""
    r = run(cmd, **kw)
    if "no space left" in r.stdout.lower():
        die("there's no space left on the card (or on this computer's disk). Free some, then do this again")
    return r


# ---------------------------------------------------------------- tools

# Where Homebrew puts programs (Apple silicon, Intel), for when the patcher is started without them on PATH.
BREW_BINS = ("/opt/homebrew/bin", "/usr/local/bin")


def find_tool(name, extra=()):
    for n in (name,) + tuple(extra):
        p = shutil.which(n)
        if p:
            return p
    if sys.platform == "darwin":
        for d in BREW_BINS:
            for n in (name,) + tuple(extra):
                if os.access(os.path.join(d, n), os.X_OK):
                    return os.path.join(d, n)
    return None


def check_tools(args):
    tools = {}
    missing = []
    if not args.skip_audio:
        tools["vgmstream"] = args.vgmstream or find_tool("vgmstream-cli", ("vgmstream_cli", "vgmstream"))
        if not tools["vgmstream"]:
            missing.append("vgmstream-cli (brew install vgmstream)")
    if not (args.skip_audio and args.skip_video and args.skip_ogg):
        tools["ffmpeg"] = find_tool("ffmpeg")
        if not tools["ffmpeg"]:
            missing.append("ffmpeg (brew install ffmpeg)")
    if not args.skip_loader:
        tools["java"] = args.java or find_tool("java")
        if not tools["java"] or run([tools["java"], "-version"]).returncode != 0:
            missing.append("Java 11 or newer (brew install openjdk, then follow brew's note to link it)")
    if not args.skip_video:
        try:
            import wannacri  # noqa: F401
        except ImportError:
            missing.append("the Python package wannacri (python3 -m pip install --user wannacri)")
    if missing:
        die("missing tools:\n  - " + "\n  - ".join(missing))
    return tools


def download(url, dest):
    """url to the file dest; True if it worked."""
    try:
        # (urlretrieve has no time limit: it waited for ever on a network that answers nothing.)
        with urllib.request.urlopen(url, timeout=30) as r, open(dest, "wb") as f:
            shutil.copyfileobj(r, f)
            size = r.headers.get("Content-Length")
        if size and int(size) != os.path.getsize(dest):
            raise OSError("cut off")
        return True
    except Exception:  # noqa: BLE001
        # python.org's Python on a Mac has no certificates until "Install Certificates.command" is run;
        # the system's curl has them.
        curl = find_tool("curl")
        return bool(curl) and run([curl, "-fsSL", "--connect-timeout", "30", "--speed-limit", "1", "--speed-time",
                                   "30", "-o", str(dest), url]).returncode == 0


def get_ffdec(args):
    if args.ffdec:
        p = Path(args.ffdec).expanduser()
        if not p.is_file():
            die(f"--ffdec {p}: no such file")
        return p
    cache = Path.home() / ".cache" / "jackbox-patcher" / f"ffdec-{FFDEC_VERSION}"
    jar = cache / "ffdec.jar"
    if jar.is_file():
        return jar
    log(f"Downloading FFDec {FFDEC_VERSION} (about 25 MB, once)...")
    cache.mkdir(parents=True, exist_ok=True)
    zpath = cache / "ffdec.zip"
    if not download(FFDEC_URL, zpath):
        die(f"couldn't download FFDec. Download {FFDEC_URL} yourself, unzip it, "
            "and pass --ffdec /path/to/ffdec.jar")
    with zipfile.ZipFile(zpath) as z:
        z.extractall(cache)
    zpath.unlink()
    if not jar.is_file():
        die(f"FFDec's zip had no ffdec.jar in {cache}")
    return jar


# ---------------------------------------------------------------- 1. copy

def find_game_root(src):
    """(folder holding the loader SWF, the loader's name without .swf)."""
    if not Path(src).expanduser().exists() and "\\" in src:
        # A dragged-in path keeps its backslashes ("Application\\ Support") when also put in quotes.
        src = re.sub(r"\\(.)", r"\1", src)
    src = Path(src).expanduser().resolve()
    if not src.exists():
        die(f"{src} doesn't exist. Check the path (drag the folder into Terminal, without quotes around it).")

    def loaders_in(d):
        try:
            names = [p for p in d.iterdir() if p.is_file() and LOADER_NAME.match(p.name)]
        except OSError:
            return []
        return names if (d / "jbg.config.jet").is_file() else []

    hits = loaders_in(src)
    if not hits:
        for d in sorted((p for p in src.rglob("jbg.config.jet")), key=lambda p: len(p.parts)):
            hits = loaders_in(d.parent)
            if hits:
                break
    if not hits:
        die(f"no Jackbox game found in {src} (looked for TJSPLoader.swf, TJPP...Loader.swf, Drawful2.swf, "
            "Quiplash.swf, Fib.swf next to a jbg.config.jet). Point the patcher at the game's folder "
            "(Steam: right-click the game > Manage > Browse local files).")
    swf = sorted(hits, key=lambda p: p.name)[0]
    return swf.parent, swf.stem


def missing_quips(out):
    """[(file, where it's missing)]: Quiplash 3 looks for its safety quips under content/en/."""
    return [(f, f.parent / "en" / f.name) for f in sorted(out.glob("games/*/content/*SafetyQuips.jet"))
            if not f.name.startswith("._") and (f.parent / "en").is_dir() and not (f.parent / "en" / f.name).exists()]


def add_quips(out):
    for f, en in missing_quips(out):
        shutil.copy2(f, en)
        log(f"  copied {f.relative_to(out)} into content/en/")


def copy_game(src, out, with_ogg=False):
    # Left out: the videos and .ogg sounds (converted later), Mac Finder files, and what only runs on a computer: on
    # Windows, where the game's files sit next to its .exe, the program itself and its Adobe AIR runtime, and any Mac
    # program that comes with the game (Drawful 2's SaveConverter.app: 63 MB).
    skip_ext = (".usm", ".exe", ".dll", ".app") + (() if with_ogg else (".ogg",))

    def ignore(d, names):
        return [n for n in names if n.lower().endswith(skip_ext) or n.startswith("._") or n == ".DS_Store"
                or n.lower() in ("adobe air", "meta-inf")]
    if out.exists():
        die(f"{out} already exists. Delete it or pick another output folder.")
    log(f"Copying the game to {out} ...")
    total = files = 0
    for d, dirs, names in os.walk(src, followlinks=True):  # (as copytree does)
        skip = set(ignore(d, dirs + names))
        dirs[:] = [n for n in dirs if n not in skip]
        for n in names:
            if n not in skip:
                try:
                    total += os.path.getsize(os.path.join(d, n))
                    files += 1
                except OSError:
                    pass
    log(f"  {files} files, {_size(total)}")
    prog = Progress("Copying", total)

    def copy_file(s, d):
        with open(s, "rb") as fi, open(d, "wb") as fo:
            while True:
                b = fi.read(4 << 20)
                if not b:
                    break
                fo.write(b)
                prog.add(len(b))
        try:
            shutil.copystat(s, d)
        except OSError:
            pass  # SD cards (FAT32) can't keep every date or permission
        return d

    shutil.copytree(src, out, ignore=ignore, copy_function=copy_file)
    add_quips(out)


# ---------------------------------------------------------------- 2. loader

def patch_loader(out, loader, java, ffdec):
    """Patch the loader in out, keeping the original beside it. False if it was left as it is."""
    import loader_patch
    swf = out / (loader + ".swf")
    with tempfile.TemporaryDirectory() as tmp:
        tmp = Path(tmp)
        r = run([java, "-jar", str(ffdec), "-selectclass", ",".join(PATCHED_CLASSES),
                 "-export", "script", str(tmp / "exp"), str(swf)])
        if r.returncode != 0:
            die(f"FFDec couldn't read {swf.name}:\n" + r.stdout[-2000:])
        scripts = tmp / "exp" / "scripts"
        ae = scripts / "jackboxgames/nativeoverride/AudioEvent.as"
        jl = scripts / "jackboxgames/loader/JBGLoader.as"
        if not ae.is_file():
            log(f"  {swf.name} has no AudioEvent class: left as it is (its sounds may not play)")
            return False
        try:
            ae.write_text(loader_patch.patch_audio_event(ae.read_text(encoding="utf-8")), encoding="utf-8")
            if jl.is_file():
                jl.write_text(loader_patch.patch_jbg_loader(jl.read_text(encoding="utf-8")), encoding="utf-8")
        except loader_patch.PatchError as e:
            log(f"  couldn't patch {swf.name}: {e}. Left as it is (its sounds may not play)")
            return False
        patched = tmp / swf.name
        cmd = [java, "-jar", str(ffdec), "-replace", str(swf), str(patched)]
        for c in PATCHED_CLASSES:
            f = scripts / (c.replace(".", "/") + ".as")
            if f.is_file():
                cmd += [c, str(f)]
        r = run(cmd)
        if r.returncode != 0 or not patched.is_file():
            die(f"FFDec couldn't rebuild {swf.name}:\n" + r.stdout[-2000:])
        shutil.copy2(swf, out / (swf.name + ".orig"))
        shutil.copy2(patched, swf)
    log(f"  {swf.name} patched (the original is kept as {swf.name}.orig)")
    return True


# ---------------------------------------------------------------- 3. configs

def set_key(text, key, value, after="env"):
    pat = re.compile(r'("%s"\s*:\s*)"[^"]*"' % re.escape(key))
    if pat.search(text):
        return pat.sub(lambda m: m.group(1) + '"%s"' % value, text, count=1)
    anchor = re.compile(r'("%s"\s*:\s*"[^"]*")' % re.escape(after))
    if anchor.search(text):
        return anchor.sub(lambda m: m.group(1) + ',"%s":"%s"' % (key, value), text, count=1)
    return re.sub(r"\{", '{"%s":"%s",' % (key, value), text, count=1)


def config_files(out):
    return [c for c in [out / "jbg.config.jet"] + sorted(out.glob("games/*/jbg.config.jet")) if c.is_file()]


def read_config(cfg):
    """A jbg.config.jet's settings as a dict ({} if it can't be read)."""
    try:
        d = json.loads(Path(cfg).read_text(encoding="utf-8-sig"))
        return d if isinstance(d, dict) else {}
    except (OSError, ValueError):
        return {}


def fixed_config(cfg, out):
    """The text of a jbg.config.jet with what Flashplayer Emu needs set in it."""
    t = cfg.read_text(encoding="utf-8")
    t = set_key(t, "audio-extension", ".mp3")
    t = set_key(t, "video-extension", ".flv")
    t = set_key(t, "supportsFullScreen", "false")
    t = set_key(t, "env", "air")
    if cfg.parent == out:
        t = set_key(t, "videoplayer", "false")
        t = set_key(t, "debug", "false", after="videoplayer")
        t = set_key(t, "logging", "false", after="videoplayer")
    else:
        t = set_key(t, "debug", "false")
        t = set_key(t, "logging", "false")
        t = set_key(t, "swfRoot", "games/" + cfg.parent.name)
    json.loads(t.lstrip("\ufeff"))  # still valid JSON?
    return t


def patch_configs(out, configs=None):
    for cfg in config_files(out) if configs is None else configs:
        cfg.write_text(fixed_config(cfg, out), encoding="utf-8")
        log(f"  edited {cfg.relative_to(out)}")


def wrong_configs(out):
    """The jbg.config.jet files of a patched game that aren't set the way Flashplayer Emu needs."""
    def values(d):  # (letter case doesn't matter in any of them: true/True, games/Quiplash3)
        return {k: str(v).lower() for k, v in d.items()}
    wrong = []
    for cfg in config_files(out):
        now = read_config(cfg)
        if now and values(now) != values(json.loads(fixed_config(cfg, out).lstrip("\ufeff"))):
            wrong.append(cfg)
    return wrong


# ---------------------------------------------------------------- 3b. GamePad art

def game_dirs(out):
    games = out / "games"
    return {g.name.lower(): g for g in games.iterdir() if g.is_dir()} if games.is_dir() else {}


def find_ci(root, rel):
    """root/rel, matching each part's letter case loosely; None if missing."""
    p = root
    for part in Path(rel).parts:
        hit = next((c for c in p.iterdir() if c.name.lower() == part.lower()), None) if p.is_dir() else None
        if hit is None:
            return None
        p = hit
    return p


def gamepad_fonts(out, java, ffdec, art=GAMEPAD_ART):
    dirs = game_dirs(out)
    pad = out / "gamepad"
    for game, (swf_rel, fonts) in art.items():
        if game not in dirs:
            continue
        swf = find_ci(dirs[game], swf_rel)
        if swf is None:
            log(f"  {game}: no {swf_rel}, so no GamePad fonts")
            continue
        with tempfile.TemporaryDirectory() as tmp:
            run([java, "-jar", str(ffdec), "-export", "font", tmp, str(swf)])
            got = list(Path(tmp).rglob("*.ttf"))
            pad.mkdir(exist_ok=True)
            for suffix, want in fonts.items():
                # FFDec names them <id>_<class>_<font name>.ttf, e.g. 6_StaffordProBold_StaffordPro-Bold.ttf:
                # a class or font name equal to the one wanted first, else one containing it.
                def parts(f):
                    return [re.sub(r"[^a-z0-9]", "", x.lower()) for x in f.stem.split("_")[1:]]
                hits = ([f for f in got if want in parts(f)]
                        or [f for f in got if any(want in x for x in parts(f))])
                if not hits:
                    log(f"  {game}: font {want} not found in {swf.name}")
                    continue
                best = max(hits, key=lambda f: f.stat().st_size)  # the copy with the most letters
                shutil.copy2(best, pad / f"{game}_{suffix}.ttf")
                log(f"  gamepad/{game}_{suffix}.ttf from {swf.name}")


def gamepad_videos(out, art=GAMEPAD_ART):
    dirs = game_dirs(out)
    for game in art:
        if game not in dirs:
            continue
        flv = find_ci(dirs[game], f"videos/{game}_bg_lobby.flv")
        if flv is not None:
            (out / "gamepad").mkdir(exist_ok=True)
            shutil.copy2(flv, out / "gamepad" / f"{game}_video.flv")
            log(f"  gamepad/{game}_video.flv")


# ---------------------------------------------------------------- 4. the game's loose sounds

# How many sounds one ffmpeg converts: most take less time than ffmpeg takes to start (8 at a time was 1.7 times as
# fast as one by one; more than that wasn't any faster).
MP3_BATCH = 8


def _to_mp3(ffmpeg, pairs):
    """Convert [(sound file, mp3)] with one ffmpeg: None if it worked, else what it said."""
    parts = [Path(str(mp3) + ".part") for _, mp3 in pairs]
    cmd = [ffmpeg, "-y", "-v", "error", "-nostdin"]
    for sound, _ in pairs:
        cmd += ["-i", str(sound)]
    for i, part in enumerate(parts):
        cmd += ["-map", f"{i}:a:0", "-map_metadata", str(i), "-ar", "44100", "-c:a", "libmp3lame", "-q:a", "4",
                "-f", "mp3", str(part)]
    try:
        r = run_ffmpeg(cmd)
        if r.returncode == 0 and all(p.is_file() and p.stat().st_size for p in parts):
            for part, (_, mp3) in zip(parts, pairs):
                os.replace(part, mp3)
            return None
        return (r.stdout.strip() or "ffmpeg made nothing of it").splitlines()[0][:300]
    finally:
        for part in parts:
            if part.exists():
                part.unlink()


def to_mp3(ffmpeg, pairs):
    """Convert [(sound file, mp3)]. Returns {sound file: what ffmpeg said} for those that failed. An .mp3 only gets
    its name once it's whole, so stopping half-way never leaves a cut-off one that looks finished."""
    failed = {}
    for i in range(0, len(pairs), MP3_BATCH):
        batch = pairs[i:i + MP3_BATCH]
        if _to_mp3(ffmpeg, batch):  # one bad file fails its whole batch: try each by itself
            for pair in batch:
                said = _to_mp3(ffmpeg, [pair])
                if said:
                    failed[pair[0]] = said
    return failed


def loose_ogg(folder):
    """The .ogg files in a game's folder that have no .mp3 beside them. Not every sound is in the FMOD banks: the
    narrator's lines, spoken prompts and some of the music are .ogg files, which Flashplayer Emu can't play."""
    found = []
    for d, _, names in os.walk(folder):
        there = {n.lower() for n in names}
        found += [Path(d) / n for n in names if n.lower().endswith(".ogg") and not n.startswith("._")
                  and n[:-4].lower() + ".mp3" not in there]
    return sorted(found)


def convert_ogg(src, out, tools, jobs, replace=False):
    """Every loose .ogg in src becomes an .mp3 at the same place in out. With `replace` (a game already on the card:
    src is out) each .ogg is deleted once its .mp3 is there. Returns how many couldn't be converted."""
    files = loose_ogg(src)
    if not files:
        return 0
    log(f"Converting {len(files):,} loose sounds (.ogg: the narrator, prompts and some music) to MP3 ...")
    prog = Progress("Loose sounds", len(files), len(files), "files")
    failed = {}

    def one(batch):
        pairs = [(f, out / f.relative_to(src).with_suffix(".mp3")) for f in batch]
        for d in set() if replace else {mp3.parent for _, mp3 in pairs}:
            d.mkdir(parents=True, exist_ok=True)
        bad = to_mp3(tools["ffmpeg"], pairs)
        for ogg, mp3 in pairs:
            if replace and ogg not in bad:
                ogg.unlink()
            elif not replace and ogg in bad:
                shutil.copyfile(ogg, mp3.with_suffix(".ogg"))  # for Jackbox Doctor to try again
        failed.update(bad)
        prog.add(len(batch), len(batch))
    with cf.ThreadPoolExecutor(max_workers=jobs) as ex:
        list(ex.map(one, [files[i:i + MP3_BATCH] for i in range(0, len(files), MP3_BATCH)]))
    log(f"  {len(files) - len(failed):,} converted in {_duration(time.monotonic() - prog.t0)}")
    for f, why in sorted(failed.items())[:5]:
        log(f"  couldn't convert {f.relative_to(src)}: {why}")
    if len(failed) > 5:
        log(f"  ... and {len(failed) - 5:,} more")
    return len(failed)


# ---------------------------------------------------------------- 5. audio

def normalize(s):
    s = re.sub(r"[^a-z0-9]", "", s.lower())
    stripped = True
    while stripped:
        stripped = False
        for p in FALLBACK_PREFIXES:
            if s.startswith(p) and len(s) > len(p):
                s = s[len(p):]
                stripped = True
    s = re.sub(r"\d*lufs$", "", s)
    s = re.sub(r"pp7$", "", s)
    return re.sub(r"mix\d*$", "", s)


def is_foreign(stem, voice=False):
    if voice and (LANG_PREFIX.match(stem) or FULL_LOCALE.search(stem)):
        return True
    return bool(LANG_TAG.search(stem)) and not FULL_LOCALE.search(stem)


def bank_list(out):
    seen = {}
    for b in sorted(out.rglob("*.bank"), key=lambda p: len(p.parts)):
        n = b.stem
        if n.lower().endswith(".strings") or n.lower().startswith("master bank") or n.startswith("._"):
            continue  # ("._" files are macOS's own notes about a file, left on cards)
        seen.setdefault(n, b)  # PAUSE.bank is in several folders: once is enough
    return seen


def mp3_stems(name, streams):
    """{sound number: mp3 file name without .mp3} for [(number, stream name)], the way extract_bank names
    them (so the list can be rebuilt later from the bank alone)."""
    stems, used = {}, set()
    for number, stem in sorted(streams):
        stem = re.sub(r'[\\/:*?"<>|]', "_", stem or f"{name}_{number}")
        base, n = stem, 2
        while stem.lower() in used:
            stem, n = f"{base}_{n}", n + 1
        used.add(stem.lower())
        stems[number] = stem
    return stems


def extract_bank(name, bank, out, tools):
    dest = out / "fmod" / name
    dest.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory() as tmp:
        r = run([tools["vgmstream"], "-i", "-s", "1", "-S", "0", "-o", os.path.join(tmp, "?s_?n.wav"), str(bank)])
        # Named "<subsong number>_<stream name>.wav"; English lines in some banks have no stream name.
        wavs = [(int(m.group(1)), m.group(2).lstrip("_"), w) for w in Path(tmp).glob("*.wav")
                for m in [re.match(r"(\d+)(.*)", w.stem)] if m]
        wavs.sort()
        if not wavs:
            return name, 0, "vgmstream couldn't read it: " + r.stdout.strip()[-300:], {}
        stems = mp3_stems(name, [(number, stem) for number, stem, _ in wavs])
        failed = to_mp3(tools["ffmpeg"], [(w, dest / (stems[number] + ".mp3")) for number, _, w in wavs])
        numbered = {number: f"fmod/{name}/{stems[number]}.mp3" for number, _, w in wavs if w not in failed}
        return name, len(numbered), (f"{len(failed)} couldn't be converted" if failed else ""), numbered


def bank_prefix(names):
    names = [n for n in names if n.upper() != "PAUSE"]
    if not names:
        return None
    p = os.path.commonprefix(names)
    return p or None


MIX_DIR = "fmod/_mixed"  # events whose sounds are layered, trimmed or cut for a loop, mixed into one MP3
MAX_MIX_SECONDS = 360     # longer than this isn't mixed (the event's first sound plays instead)
MIX_TIMEOUT = 300         # seconds; no mix should take anywhere near this
LONG_INTRO = 180          # a loop that starts later than this starts at once (e.g. 20 minutes of ambience)


def _safe(s):
    return re.sub(r"[^A-Za-z0-9._-]+", "_", s).strip("_") or "event"


def _plan_entry(plan, files, lengths):
    """What the index says for one event: a plain file (with its loop) or a mix to make.
    Returns (entry, mix) where mix is None or the parts to mix: [(mp3, start s, length s, offset s, dB)]."""
    import fmod_bank
    r = fmod_bank.RATE
    parts = [(files.get(n), st / r, ln / r, off / r, db, lengths[n - 1] if lengths and n <= len(lengths) else None)
             for n, st, ln, off, db in plan["parts"]]
    if any(p[0] is None for p in parts):
        return None, None
    loop = plan["loop"]
    loop = (loop[0] / r, loop[1] / r) if loop else None
    if len(parts) == 1:
        f, st, ln, off, db, full = parts[0]
        whole = full is not None and st < 0.02 and off < 0.02 and abs(ln - full) < 0.05 and abs(db) < 0.5
        if whole and (loop is None or abs(loop[1] - full) < 0.05):
            entry = {"file": f}
            if loop:
                entry["loop"] = True
                entry["loopStart"] = round(loop[0] * 1000)
            return entry, None
    # Mix: the part of the timeline that's heard, ending at the loop's end if it loops.
    begin = 0.0
    end = loop[1] if loop else max(st + ln for _, st, ln, _, _, _ in parts)
    loop_start = loop[0] if loop else None
    if loop and loop[0] > LONG_INTRO:
        begin, loop_start = loop[0], 0.0
    if end - begin > MAX_MIX_SECONDS or end <= begin:
        return {"file": parts[0][0]}, None
    mix = []
    for f, st, ln, off, db, _ in parts:
        a, b = max(st, begin), min(st + ln, end)
        if b - a > 0.001:
            mix.append((f, a - begin, b - a, off + (a - st), db))
    entry = {"length": round(end - begin, 3)}
    if loop:
        entry["loop"] = True
        entry["loopStart"] = round(loop_start * 1000)
    return entry, mix


def _just_a_cut(parts, length):
    if len(parts) != 1:
        return False
    _, at, ln, _, db = parts[0]
    return at < 0.01 and abs(db) < 0.5 and ln >= length - 0.03


def _mix_work(parts, length):
    """Roughly how much work a mix is, for the time left: re-encoding costs far more than copying."""
    return length * (0.02 if _just_a_cut(parts, length) else len(parts))


def mix_event(out, dest, length, parts, ffmpeg):
    """Mix parts [(mp3, at s, length s, offset in the mp3 s, dB)] into dest, `length` seconds long."""
    if _just_a_cut(parts, length):
        # One sound, only cut (e.g. at its loop's end): copy that stretch of the MP3 without re-encoding.
        f, _, _, off, _ = parts[0]
        try:
            r = run_ffmpeg([ffmpeg, "-y", "-v", "error", "-ss", f"{off:.4f}", "-i", str(out / f),
                            "-t", f"{length:.4f}", "-c", "copy", str(out / dest)], timeout=MIX_TIMEOUT)
            if r.returncode == 0 and (out / dest).is_file():
                return True
        except subprocess.TimeoutExpired:
            pass
    cmd = [ffmpeg, "-y", "-v", "error"]
    chains = []
    for k, (f, at, ln, off, db) in enumerate(parts):
        cmd += ["-ss", f"{off:.4f}", "-t", f"{ln:.4f}", "-i", str(out / f)]
        ms = int(round(at * 1000))
        chains.append(f"[{k}:a]aresample=44100,aformat=channel_layouts=stereo,volume={db:.2f}dB,"
                      f"adelay={ms}|{ms}[a{k}]")
    labels = "".join(f"[a{k}]" for k in range(len(parts)))
    graph = ";".join(chains) + (f";{labels}amix=inputs={len(parts)}:normalize=0:duration=longest,"
                                f"alimiter=limit=0.97:level=false,apad=whole_dur={length:.4f},atrim=0:{length:.4f}[m]")
    # -t as well as the filters' own end: a newer ffmpeg (Homebrew's) otherwise kept padding forever.
    cmd += ["-filter_complex", graph, "-map", "[m]", "-t", f"{length:.4f}", "-ar", "44100",
            "-c:a", "libmp3lame", "-q:a", "4", str(out / dest)]
    try:
        r = run_ffmpeg(cmd, timeout=MIX_TIMEOUT)
    except subprocess.TimeoutExpired:
        log(f"  {dest}: ffmpeg took over {MIX_TIMEOUT // 60} minutes, so it was stopped")
        return False
    return r.returncode == 0 and (out / dest).is_file()


def event_sounds(out, banks, numbered, ffmpeg=None, jobs=4):
    """{event name without "event:/", lowercased: entry} read from the banks themselves, where entry is
    {"file": mp3, "loop": bool, "loopStart": ms} or, for events whose timeline couldn't be read, [mp3s].
    Layered and trimmed events are mixed into one MP3 under fmod/_mixed (needs ffmpeg)."""
    import fmod_bank
    names = {}
    for sb in out.rglob("*.strings.bank"):
        if not sb.name.startswith("._"):
            names.update(fmod_bank.read_strings(sb))
    events, mixes = {}, []
    if (out / MIX_DIR).is_dir():
        shutil.rmtree(out / MIX_DIR)
    for name, bank in banks.items():
        files = numbered.get(name, {})
        # Each game in a pack has its own events of the same names (HOST/en/Accessibility/D), so a game's
        # banks are keyed "<game folder>|<event>", as the loader asks for them.
        rel = bank.relative_to(out).parts
        game = rel[1].lower() + "|" if len(rel) >= 3 and rel[0].lower() == "games" else ""
        plans = fmod_bank.read_event_plans(bank)
        lengths = fmod_bank.stream_seconds(bank)
        for guid, sounds in fmod_bank.read_events(bank).items():
            ev = names.get(guid)
            if not ev:
                continue
            key = game + ev[len("event:/"):].lower()
            if key in events:
                continue
            entry, mix = _plan_entry(plans[guid], files, lengths) if guid in plans else (None, None)
            if mix is not None:
                if ffmpeg is None:
                    entry = None
                else:
                    dest = f"{MIX_DIR}/{_safe(name)}/{_safe(ev[len('event:/'):])}.mp3"
                    entry["file"] = dest
                    mixes.append((key, dest, entry.pop("length"), mix))
            if entry is None:
                mp3s = [files[n] for n in sounds if n in files]
                if not mp3s:
                    continue
                entry = mp3s
            events[key] = entry
    if mixes:
        log(f"  mixing {len(mixes)} layered or trimmed sounds into fmod/_mixed ...")
        prog = Progress("Mixing", sum(_mix_work(m[3], m[2]) for m in mixes), len(mixes), "sounds")

        def one(m):
            key, dest, length, parts = m
            (out / dest).parent.mkdir(parents=True, exist_ok=True)
            ok = mix_event(out, dest, length, parts, ffmpeg)
            prog.add(_mix_work(parts, length), 1)
            return key, ok, parts
        with cf.ThreadPoolExecutor(max_workers=jobs) as ex:
            for key, ok, parts in ex.map(one, mixes):
                if not ok:
                    log(f"  couldn't mix {key}: using its first sound")
                    events[key] = {"file": parts[0][0]}
    return events


def build_index(out, events=None):
    fmod = out / "fmod"
    keys = defaultdict(list)
    for f in sorted(fmod.glob("*/*.mp3")):
        if is_foreign(f.stem, voice="host" in f.parent.name.lower()):
            continue
        k = normalize(f.stem)
        if k:
            keys[k].append(f.relative_to(out).as_posix())
    game_banks = {}
    loader_banks = [b.stem for b in out.glob("*.bank")]
    lp = bank_prefix([n for n in loader_banks if not n.lower().startswith("master")])
    if lp:
        game_banks[""] = [lp]
    games = sorted(p for p in (out / "games").iterdir() if p.is_dir()) if (out / "games").is_dir() else []
    for g in games:
        names = [b.stem for b in g.glob("*.bank")
                 if not b.stem.lower().endswith(".strings") and not b.stem.lower().startswith("master")]
        p = bank_prefix(names)
        if p:
            game_banks[g.name.lower()] = [p]
    extra = json.loads((HERE / "fmod-overrides.json").read_text(encoding="utf-8"))
    overrides = {k: v for k, v in extra["overrides"].items() if (out / v["file"]).is_file()}
    index = {"keys": dict(keys), "gameBanks": game_banks, "overrides": overrides, "volumes": extra["volumes"],
             "events": events or {}}
    (fmod / "fmod-index.json").write_text(json.dumps(index, separators=(",", ":")), encoding="utf-8")
    log(f"  fmod/fmod-index.json: {len(events or {})} events matched exactly from the banks, "
        f"{len(keys)} sound names for the rest, {len(overrides)} fixed events")


DONE_FILE = "_patcher/version.json"


def done_with(out):
    """{part: the version of the patcher that last did it} for a patched game: "sounds" (its sound list) and "loader"
    (its sound code). Empty for one done by hand, or before this was kept."""
    d = read_config(out / DONE_FILE)
    return {k: v for k, v in d.items() if isinstance(v, str)}


def note_done(out, version, *parts):
    """Keep that `version` did `parts` ("sounds", "loader"). None forgets who did, while they're being redone."""
    d = done_with(out)
    for p in parts:
        d.pop(p, None)
        if version:
            d[p] = version
    f = out / DONE_FILE
    f.parent.mkdir(exist_ok=True)
    f.write_text(json.dumps(d, sort_keys=True) + "\n", encoding="utf-8")


def convert_audio(out, tools, jobs):
    note_done(out, None, "sounds")
    banks = bank_list(out)
    log(f"Extracting sounds from {len(banks)} FMOD banks ...")
    prog = Progress("Sounds", sum(b.stat().st_size for b in banks.values()), len(banks), "banks")

    def one(kv):
        r = extract_bank(kv[0], kv[1], out, tools)
        prog.add(kv[1].stat().st_size, 1)
        return r
    numbered = {}
    with cf.ThreadPoolExecutor(max_workers=jobs) as ex:
        for name, n, problem, files in ex.map(one, banks.items()):
            numbered[name] = files
            log(f"  {name}: {n} sounds" + (f" ({problem})" if problem else ""))
    try:
        events = event_sounds(out, banks, numbered, tools.get("ffmpeg"), jobs)
    except PatcherError:
        raise  # (the card is full)
    except Exception as e:  # noqa: BLE001 - never lose the whole run over this
        log(f"  couldn't read the events from the banks ({e!r}); matching by sound names only")
        events = {}
    build_index(out, events)
    note_done(out, VERSION, "sounds")


# ---------------------------------------------------------------- 6. video

def convert_one_video(usm, dst, tools):
    from wannacri.usm import Usm
    with tempfile.TemporaryDirectory() as tmp:
        try:
            videos, audios = Usm.open(str(usm), encoding="shift-jis").demux(
                path=tmp, save_video=True, save_audio=True, save_alpha=False, folder_name="x")
        except Exception as e:  # noqa: BLE001
            return f"{usm.name}: WannaCRI couldn't read it ({e})"
        if not videos:
            return f"{usm.name}: no video inside"
        w, h = VIDEO_SIZE
        cmd = [tools["ffmpeg"], "-y", "-v", "error", "-i", videos[0]]
        if audios:
            cmd += ["-i", audios[0]]
        cmd += ["-map", "0:v:0"] + (["-map", "1:a:0"] if audios else [])
        cmd += ["-vf", f"scale={w}:{h}:force_original_aspect_ratio=decrease,"
                       f"pad={w}:{h}:(ow-iw)/2:(oh-ih)/2,fps=30,format=yuv420p",
                "-c:v", "libx264", "-profile:v", "main", "-level", "3.0", "-bf", "0",
                "-g", "30", "-crf", "23", "-preset", "medium"]
        cmd += (["-c:a", "libmp3lame", "-ar", "44100", "-b:a", "128k"] if audios else ["-an"])
        cmd += ["-f", "flv", str(dst)]
        r = run_ffmpeg(cmd)
        if r.returncode != 0:
            return f"{usm.name}: ffmpeg failed: {r.stdout.strip()[-300:]}"
    return None


def convert_videos(src, out, tools, jobs):
    usms = sorted(src.rglob("*.usm"))
    usms = [u for u in usms if not u.name.startswith("._")]
    sizes = {u: u.stat().st_size for u in usms}
    log(f"Converting {len(usms)} videos ({_size(sum(sizes.values()))}) to .flv (the slow part) ...")
    prog = Progress("Videos", sum(sizes.values()), len(usms), "videos")

    def one(u):
        dst = out / u.relative_to(src).with_suffix(".flv")
        dst.parent.mkdir(parents=True, exist_ok=True)
        try:
            return convert_one_video(u, dst, tools)
        finally:
            prog.add(sizes[u], 1)
    problems = []
    with cf.ThreadPoolExecutor(max_workers=max(1, jobs // 2)) as ex:
        for p in ex.map(one, usms):
            if p:
                problems.append(p)
    log(f"  {len(usms)} videos done in {_duration(time.monotonic() - prog.t0)}")
    for p in problems:
        log("  problem: " + p)


# ---------------------------------------------------------------- SD card

APP_REL = Path("wiiu/apps/flashplayeremu")
RELEASE = "https://github.com/Cheeseburgerburger123/jackboxpartyport/releases/download/flashplayeremu-latest/"
EMULATOR_VERSION = "flashplayeremu-version.txt"  # beside the .wuhb: the build the patcher put there
# Game folders under swf/ that are Jackbox games (for autostart.txt): the loader's name.
JACKBOX_FOLDER = re.compile(r"^(TJ\w*Loader|Drawful2|Quiplash\w*|Fib\w*)$", re.I)


def find_sd_cards():
    """Mounted drives that look like a Wii U SD card (a wiiu folder at the top)."""
    roots = []
    if sys.platform == "darwin":
        roots = [p for p in Path("/Volumes").iterdir()] if Path("/Volumes").is_dir() else []
    elif os.name == "nt":
        roots = [Path(f"{c}:/") for c in "DEFGHIJKLMNOPQRSTUVWXYZ" if Path(f"{c}:/").exists()]
    else:
        for base in (Path("/media"), Path("/run/media"), Path("/mnt")):
            if base.is_dir():
                for p in base.iterdir():
                    roots += [p] + ([q for q in p.iterdir() if q.is_dir()] if p.is_dir() else [])
    out = []
    for r in roots:
        try:
            if (r / "wiiu").is_dir():
                out.append(r)
        except OSError:
            pass
    return out


def published_emulator():
    """The published build of Flashplayer Emu ("6f9eec2 run #87"), or None if that can't be checked."""
    with tempfile.TemporaryDirectory() as tmp:
        ver = Path(tmp) / "version.txt"
        if not download(RELEASE + "version.txt", ver):
            return None
        build = ver.read_text(encoding="ascii", errors="replace").strip()
        # (Some networks answer everything with a page of their own.)
        return build if re.fullmatch(r"[0-9a-f]{7,40} run #\d+", build) else None


def card_emulator(sd):
    """The build of Flashplayer Emu on the card, "" if nothing says which, or None if there's none."""
    import wuhb_brand
    app = Path(sd) / APP_REL
    wuhb, noted = wuhb_brand.find_wuhb(app), app / EMULATOR_VERSION
    if wuhb is None:
        return None
    return wuhb_brand.build(wuhb) or (noted.read_text(encoding="ascii", errors="replace").strip()
                                      if noted.is_file() else "")


def emulator_is_old(have, latest):
    """Whether to replace the card's build with the published one. Not if it's a newer one (a test build from the
    repository's Actions tab), going by the run numbers."""
    def number(build):
        m = re.search(r"#(\d+)", build or "")
        return int(m.group(1)) if m else 0
    return have != latest and number(have) <= number(latest)


def install_emulator(sd):
    """Put the latest published Flashplayer Emu on the card, unless it's already there. True if the card has the
    latest (or a newer one)."""
    app = sd / APP_REL
    app.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory() as tmp:
        latest = published_emulator()
        if latest is None:
            log("  couldn't check for Flashplayer Emu online (no internet, or no published build yet); "
                "leaving the card's as it is")
            return False
        have = card_emulator(sd)
        if have is not None and not emulator_is_old(have, latest):
            log(f"  Flashplayer Emu is up to date ({latest})" if have == latest else
                f"  the card's Flashplayer Emu ({have}) is newer than the published one ({latest}): left as it is")
            return True
        wuhb = Path(tmp) / "flashplayeremu.wuhb"
        log(f"  downloading Flashplayer Emu ({latest}) ...")
        if not download(RELEASE + "flashplayeremu.wuhb", wuhb) or wuhb.stat().st_size < 1_000_000 \
                or wuhb.read_bytes()[:4] != b"WUHB":
            log("  couldn't download Flashplayer Emu; leaving the card's as it is")
            return False
        # Another copy straight in wiiu/apps would show up as a second icon: set it aside.
        for old in (sd / "wiiu" / "apps").glob("flashplayeremu*.wuhb"):
            old.rename(old.with_name(old.name + ".old"))
            log(f"  set aside the other copy: {old.name} -> {old.name}.old")
        shutil.copyfile(wuhb, app / "flashplayeremu.wuhb")
        (app / EMULATOR_VERSION).write_text(latest, encoding="ascii")
        log(f"  Flashplayer Emu {latest} put in {APP_REL.as_posix()}/" + (f" (was {have})" if have else ""))
        return True


def folder_loader(folder):
    """The loader's name (e.g. TJPPLoader) if `folder` holds a Jackbox game, else None."""
    try:
        for f in sorted(Path(folder).iterdir()):
            if f.is_file() and LOADER_NAME.match(f.name):
                return f.stem
    except OSError:
        pass
    return None


def folder_from_name(name):
    """"The Jackbox Party Pack 9" -> "JackboxPartyPack9" (letters and digits only, so it's safe everywhere)."""
    words = re.findall(r"[A-Za-z0-9]+", name or "")
    if words and words[0].lower() == "the":
        words = words[1:]
    return "".join(w[:1].upper() + w[1:] for w in words)[:48]


def game_folder_name(game, loader):
    """The folder a game gets in swf/: its own name without spaces (e.g. JackboxPartyPack9), so games that
    share a loader (every Party Pack's is TJPPLoader.swf; Quiplash and Quiplash 2 both use Quiplash.swf) get
    a folder each. The loader's name if the game's name can't be found."""
    try:
        import wuhb_brand
        name, _ = wuhb_brand.find_identity(Path(str(game).strip().strip('"')).expanduser())
    except Exception:  # noqa: BLE001
        name = None
    return folder_from_name(name) or loader


def older_copy(sd, loader, folder):
    """A copy of this game on the card from before games got their own folder names (swf/<loader>), or None.
    Only when it's the same game, or can't be told apart (no saved name)."""
    old = Path(sd) / APP_REL / "swf" / loader
    if folder == loader or not old.is_dir() or folder_loader(old) is None:
        return None
    name_file = old / "_patcher" / "name.txt"
    if name_file.is_file() and \
            folder_from_name(name_file.read_text(encoding="utf-8", errors="replace")) != folder:
        return None
    return old


def set_autostart(sd, want=True, game=None):
    """autostart.txt: start `game` (the folder just patched) straight away. Without one, the card's only
    Jackbox game, if there's just one."""
    swf = sd / APP_REL / "swf"
    target = sd / APP_REL / "autostart.txt"
    if not want:
        return
    if game is None:
        games = sorted(p.name for p in swf.iterdir() if p.is_dir() and folder_loader(p)) if swf.is_dir() else []
        if len(games) != 1:
            log(f"  not starting a game straight away: {len(games)} Jackbox games on the card "
                "(Advanced options > Pick game to autoboot chooses one)")
            return
        game = games[0]
    target.write_text(game + "\n", encoding="utf-8")
    log(f"  Flashplayer Emu will start {game} straight away (hold B while it opens for the menu; "
        "Advanced options > Pick game to autoboot changes it)")


def card_games(sd):
    """The game folders in the card's swf folder."""
    swf = Path(sd) / APP_REL / "swf"
    return sorted((p.name for p in swf.iterdir() if p.is_dir() and not p.name.startswith((".", "_"))),
                  key=str.lower) if swf.is_dir() else []


def autostart_game(sd):
    """The game autostart.txt names, or None."""
    f = Path(sd) / APP_REL / "autostart.txt"
    try:
        name = f.read_text(encoding="utf-8", errors="replace").strip() if f.is_file() else ""
    except OSError:
        name = ""
    return name or None


def brand_for_autostart(sd):
    """Give Flashplayer Emu the autoboot game's name and icon on the Wii U Menu (or its own back)."""
    import wuhb_brand
    app = Path(sd) / APP_REL
    game = autostart_game(sd)
    game_dir = app / "swf" / game if game and (app / "swf" / game).is_dir() else None
    if game_dir is None and not (app / wuhb_brand.STATE).exists():
        return  # nothing to put back
    try:
        wuhb_brand.brand(app, game_dir, find_tool("ffmpeg"), log)
    except Exception as e:  # the game is patched either way; this is only the Wii U Menu look
        log(f"  couldn't change Flashplayer Emu's name and icon: {e}")


def set_autoboot(sd, game, original=None):
    """Start `game` (a folder in swf/) straight away, or show the menu if game is None. `original` is the
    game as bought (folder or .app), to take its name and icon from if they weren't saved when it was patched."""
    import wuhb_brand
    sd = Path(str(sd).strip().strip('"')).expanduser()
    app = sd / APP_REL
    if not (app / "swf").is_dir():
        die(f"{sd} has no {APP_REL.as_posix()}/swf folder: is this the Wii U SD card?")
    target = app / "autostart.txt"
    if game:
        if not (app / "swf" / game).is_dir():
            die(f"{game} isn't in {APP_REL.as_posix()}/swf on the card")
        if original:
            wuhb_brand.save_identity(Path(str(original).strip().strip('"')).expanduser(), app / "swf" / game, log)
        target.write_text(game + "\n", encoding="utf-8")
        log(f"Flashplayer Emu will start {game} straight away (hold B while it opens for the menu)")
    else:
        if target.exists():
            target.unlink()
        log("Flashplayer Emu will show its menu of games")
    brand_for_autostart(sd)
    log("The Wii U Menu shows the new name and icon after the console restarts.")


# ---------------------------------------------------------------- main

def run_patcher(args):
    log(f"Jackbox patcher {VERSION}")
    tools = check_tools(args)
    src, loader = find_game_root(args.game)
    sd = Path(args.sd).expanduser().resolve() if args.sd else None
    if sd:
        if not (sd / "wiiu").is_dir():
            die(f"{sd} doesn't look like a Wii U SD card (no wiiu folder at the top)")
        folder = game_folder_name(args.game, loader)
        out = sd / APP_REL / "swf" / folder
        if out.exists():
            if not args.replace:
                die(f"{out} is already on the card. Tick 'replace' (or pass --replace) to write a new one.")
            log(f"Deleting the old {out.name} on the card ...")
            shutil.rmtree(out)
        old = older_copy(sd, loader, folder)
        if old is not None:
            if args.replace if getattr(args, "remove_older", None) is None else args.remove_older:
                log(f"Deleting the older copy of this game on the card ({old.name}) ...")
                shutil.rmtree(old)
            else:
                log(f"Note: {old.name} on the card may be an older copy of this game (before games got their own "
                    "folder names). Delete it if so, to free the space.")
        out.parent.mkdir(parents=True, exist_ok=True)
    else:
        out = Path(args.output or (HERE / game_folder_name(args.game, loader))).expanduser().resolve()
    log(f"Game: {loader} in {src}")
    copy_game(src, out, with_ogg=args.skip_ogg)
    try:
        import wuhb_brand
        wuhb_brand.save_identity(Path(str(args.game).strip().strip('"')).expanduser(), out, log)
    except Exception as e:
        log(f"  couldn't find the game's name and icon: {e}")
    if not args.skip_loader:
        log("Patching the loader ...")
        patch_loader(out, loader, tools["java"], get_ffdec(args))
        note_done(out, VERSION, "loader")
    log("Editing the configs ...")
    patch_configs(out)
    if not args.skip_loader:
        log("GamePad fonts ...")
        gamepad_fonts(out, tools["java"], get_ffdec(args))
    if args.skip_ogg:
        log("Loose .ogg sounds: skipped (the narrator will be silent)")
    else:
        convert_ogg(src, out, tools, args.jobs)
    if args.skip_audio:
        log("Sounds: skipped (most of the game will be silent)")
    else:
        convert_audio(out, tools, args.jobs)
    if args.skip_video:
        log("Videos: skipped (backgrounds and animations that are videos will be black or missing)")
    else:
        convert_videos(src, out, tools, args.jobs)
        gamepad_videos(out)
    if sd:
        log("SD card ...")
        if args.install_emulator:
            install_emulator(sd)
        set_autostart(sd, args.autostart, out.name)
        brand_for_autostart(sd)
        log(f"\nDone. {out.name} is on the SD card. Eject the card before taking it out.")
    else:
        log(f"\nDone. Copy {out} to the SD card as sd:/wiiu/apps/flashplayeremu/swf/{out.name}/")
    return out


# ---------------------------------------------------------------- advanced: redo one part

def find_patched(folder):
    """(folder, loader name) for a game folder this patcher made (on the SD card or anywhere)."""
    out = Path(str(folder).strip().strip('"').replace("\\ ", " ")).expanduser().resolve()
    if not (out / "jbg.config.jet").is_file():
        die(f"{out} isn't a patched game folder (no jbg.config.jet in it). Choose the folder that holds the "
            "game's loader, e.g. .../flashplayeremu/swf/TJPPLoader")
    for f in sorted(out.iterdir()):
        if f.is_file() and LOADER_NAME.match(f.name):
            return out, f.stem
    die(f"no loader SWF (TJSPLoader.swf, TJPPLoader.swf, Drawful2.swf ...) in {out}")


def game_build(folder):
    """(name, build number, build date) from a game's main config: the same in a patched copy and its original."""
    d = read_config(Path(folder) / "jbg.config.jet")
    return tuple(str(d.get(k) or "") for k in ("gameName", "buildVersion", "buildTimeStamp"))


def has_sound_code(swf):
    """Whether a loader has been given the MP3 sound code, by this patcher or by hand."""
    try:
        d = Path(swf).read_bytes()
        return b"fmod-index.json" in (zlib.decompress(d[8:]) if d[:3] == b"CWS" else d)
    except (OSError, zlib.error):
        return False


def original_loader(out, loader, game=None):
    """The loader as the game came, to patch again: the one kept beside the patched one, the one that's there if it was
    never patched, or (a copy patched by hand has neither) the original game's. None if there's none of those."""
    swf = out / (loader + ".swf")
    orig = out / (loader + ".swf.orig")
    if orig.is_file():
        return orig
    if not has_sound_code(swf):
        return swf
    if not game:
        return None
    src, src_loader = find_game_root(game)
    if src_loader.lower() != loader.lower():
        die(f"the original game is {src_loader}, but the patched folder is {loader}: choose the same game")
    if src.resolve() == out.resolve() or has_sound_code(src / (src_loader + ".swf")):
        die(f"{src} is a patched copy itself: choose the original game (in Steam: right-click the game > "
            "Manage > Browse local files)")
    (name, *build), (its_name, *its_build) = game_build(out), game_build(src)
    if name and its_name and name != its_name:
        die(f"that's another game with the same loader ({its_name}, not {name}): choose the same game")
    if all(build + its_build) and build != its_build:
        die(f"that's another version of the game (build {its_build[0]} of {its_build[1]}, but {out.name} is build "
            f"{build[0]} of {build[1]}). Patch the whole game again from it instead")
    return src / (src_loader + ".swf")


def repatch_loader(out, loader, args, tools):
    """Patch the loader again from its original, so it has this version's sound code. False if it was left as it is
    (the log says why)."""
    swf, orig = out / (loader + ".swf"), original_loader(out, loader, args.game)
    if orig is None:
        log(f"  {swf.name} is NOT updated: there's no {swf.name}.orig beside it, so it was patched by hand or with "
            "something else.\n  Its old sound code can't read the new sound list. Do this again with the original "
            "game chosen as well.")
        return False
    by_hand = out / (loader + ".swf.byhand")
    if orig.parent != out and not by_hand.exists():
        shutil.copyfile(swf, by_hand)  # somebody's own work: keep it
        log(f"  the loader patched by hand is kept as {by_hand.name}")
    with tempfile.TemporaryDirectory() as tmp:
        before, done = Path(tmp) / swf.name, False
        shutil.copy2(swf, before)
        try:
            if orig != swf:
                shutil.copy2(orig, swf)
            done = patch_loader(out, loader, tools["java"], get_ffdec(args))
        finally:
            if not done:
                shutil.copy2(before, swf)  # an unpatched loader would be worse than the one that was there
    note_done(out, VERSION, "loader")
    return done


def rebuild_sound_list(out, tools, jobs):
    """Rebuild fmod/fmod-index.json from the sounds already converted. With vgmstream in `tools`, banks that some
    sounds are missing from are converted again first."""
    import fmod_bank
    banks = bank_list(out)
    note_done(out, None, "sounds")
    log(f"Reading {len(banks)} FMOD banks ...")
    numbered, missing, again = {}, 0, []
    for name, bank in banks.items():
        streams = fmod_bank.stream_names(bank)
        if streams is None:
            log(f"  {name}: couldn't read its sound names")
        files = {}
        for number, stem in mp3_stems(name, list(enumerate(streams or [], 1))).items():
            rel = f"fmod/{name}/{stem}.mp3"
            if (out / rel).is_file():
                files[number] = rel
        lost = len(streams or []) - len(files)
        if tools.get("vgmstream") and (lost or not (out / "fmod" / name).is_dir()):
            again.append((name, bank, lost))
        else:
            missing += lost
        numbered[name] = files
    if again:
        log(f"Converting {len(again)} FMOD banks again: {sum(n for _, _, n in again)} of their sounds have no MP3 ...")
        prog = Progress("Sounds", sum(b.stat().st_size for _, b, _ in again), len(again), "banks")

        def one(kv):
            r = extract_bank(kv[0], kv[1], out, tools)
            prog.add(kv[1].stat().st_size, 1)
            return r
        with cf.ThreadPoolExecutor(max_workers=jobs) as ex:
            for name, n, problem, files in ex.map(one, again):
                numbered[name] = files or numbered[name]
                log(f"  {name}: {n} sounds" + (f" ({problem})" if problem else ""))
    if missing:
        log(f"  {missing} sounds named in the banks have no MP3 (they'll be matched by name, if at all)")
    build_index(out, event_sounds(out, banks, numbered, tools.get("ffmpeg"), jobs))
    note_done(out, VERSION, "sounds")


def regenerate_index(args):
    """Rebuild fmod/fmod-index.json from the sounds already converted (quick: nothing is converted)."""
    out, loader = find_patched(args.patched)
    original_loader(out, loader, args.game)  # the wrong game chosen: say so before doing anything
    tools = check_tools(default_args(skip_audio=True, skip_video=True, skip_ogg=True, java=args.java))
    log(f"Game: {loader} in {out}")
    if not (out / "fmod").is_dir():
        die(f"{out} has no fmod folder: its sounds were never converted. Use 'Patch FMOD only' instead.")
    rebuild_sound_list(out, dict(tools, ffmpeg=find_tool("ffmpeg")), args.jobs)
    log("Patching the loader again (the sound code that reads the index lives in it) ...")
    repatch_loader(out, loader, args, tools)
    log(f"\nDone. {out.name}'s sound list is up to date.")
    return out


def redo_audio(args):
    """Convert the FMOD banks again (deleting the old MP3s) and rebuild the index."""
    out, loader = find_patched(args.patched)
    original_loader(out, loader, args.game)  # the wrong game chosen: say so before doing anything
    tools = check_tools(default_args(skip_video=True, skip_ogg=True, vgmstream=args.vgmstream, java=args.java))
    log(f"Game: {loader} in {out}")
    if (out / "fmod").is_dir():
        log("Deleting the old fmod folder ...")
        shutil.rmtree(out / "fmod")
    convert_audio(out, tools, args.jobs)
    log("Patching the loader again ...")
    repatch_loader(out, loader, args, tools)
    log(f"\nDone. {out.name}'s sounds are converted again.")
    return out


def redo_video(args):
    """Convert the CRIWARE videos again, from the original game into the patched folder."""
    out, loader = find_patched(args.patched)
    src, src_loader = find_game_root(args.game)
    if src_loader.lower() != loader.lower():
        die(f"the original game is {src_loader}, but the patched folder is {loader}: choose the same game")
    tools = check_tools(default_args(skip_audio=True, skip_loader=True, skip_ogg=True))
    log(f"Game: {loader}, videos from {src} into {out}")
    convert_videos(src, out, tools, args.jobs)
    gamepad_videos(out)
    log(f"\nDone. {out.name}'s videos are converted again.")
    return out


def default_args(**kw):
    a = argparse.Namespace(game=None, output=None, ffdec=None, patched=None,
                           vgmstream=None, java=None, jobs=os.cpu_count() or 2,
                           skip_loader=False, skip_audio=False, skip_video=False, skip_ogg=False,
                           sd=None, replace=False, remove_older=None, install_emulator=True, autostart=True)
    for k, v in kw.items():
        setattr(a, k, v)
    return a


def main():
    if len(sys.argv) == 1:
        import jackbox_patcher_gui
        jackbox_patcher_gui.main()
        return
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--version", action="version", version=f"Jackbox patcher {VERSION}")
    ap.add_argument("game", nargs="?", help="the game folder (holding its loader SWF), or the .app on a Mac")
    ap.add_argument("output", nargs="?", default=None,
                    help="new folder to write (default: next to this script, named after the loader)")
    ap.add_argument("--ffdec", help="path to ffdec.jar (default: download it)")
    ap.add_argument("--vgmstream", help="path to vgmstream-cli")
    ap.add_argument("--java", help="path to the java program, e.g. an unzipped JDK's .../Contents/Home/bin/java")
    ap.add_argument("--jobs", type=int, default=os.cpu_count() or 2, help="conversions run at once")
    ap.add_argument("--skip-loader", action="store_true", help="don't patch the loader")
    ap.add_argument("--skip-ogg", action="store_true",
                    help="don't convert the loose .ogg sounds (the narrator's lines will be silent)")
    ap.add_argument("--skip-audio", action="store_true", help="don't convert the FMOD banks")
    ap.add_argument("--skip-video", action="store_true", help="don't convert the CRIWARE videos")
    ap.add_argument("--sd", help="write straight to this SD card (its top folder, e.g. /Volumes/WIIU) "
                                 "instead of the output folder")
    ap.add_argument("--replace", action="store_true", help="with --sd: replace the game already on the card")
    ap.add_argument("--no-emulator", dest="install_emulator", action="store_false",
                    help="with --sd: don't install or update Flashplayer Emu on the card")
    ap.add_argument("--no-autostart", dest="autostart", action="store_false",
                    help="with --sd: don't make Flashplayer Emu start the game straight away")
    doc = ap.add_argument_group("bring the games already on the SD card, and Flashplayer Emu, up to date")
    doc.add_argument("--doctor", metavar="SD",
                     help="check everything on this SD card and fix what's out of date or missing (for a game patched "
                          "by hand that isn't in this computer's Steam library, give the original game folder as well)")
    doc.add_argument("--check", action="store_true", help="with --doctor: only say what it would fix")
    redo = ap.add_argument_group("redo one part of a game patched before (PATCHED is its folder, e.g. on the "
                                 "SD card: .../flashplayeremu/swf/TJPPLoader)")
    redo.add_argument("--regenerate-sounds", metavar="PATCHED",
                      help="rebuild the sound list (fmod-index.json) and the loader's sound code; converts nothing "
                           "(for a copy patched by hand, give the original game folder as well)")
    redo.add_argument("--sounds-only", metavar="PATCHED", help="convert the FMOD banks again")
    redo.add_argument("--videos-only", metavar="PATCHED",
                      help="convert the CRIWARE videos again (give the original game folder as well)")
    redo.add_argument("--autoboot", nargs=2, metavar=("SD", "GAME"),
                      help="start GAME (a folder in the card's swf folder, or 'none' for the menu) straight away, "
                           "and give Flashplayer Emu its name and icon on the Wii U Menu")
    redo.add_argument("--list-games", metavar="SD", help="list the games on the SD card")
    args = ap.parse_args()
    try:
        if args.doctor:
            import doctor
            doctor.run(args)
        elif args.list_games:
            now = autostart_game(args.list_games)
            for g in card_games(args.list_games):
                print(g + ("   (starts straight away)" if g == now else ""))
        elif args.autoboot:
            sd, game = args.autoboot
            set_autoboot(sd, None if game.lower() == "none" else game, args.game)
        elif args.regenerate_sounds:
            args.patched = args.regenerate_sounds
            regenerate_index(args)
        elif args.sounds_only:
            args.patched = args.sounds_only
            redo_audio(args)
        elif args.videos_only:
            if not args.game:
                ap.error("--videos-only needs the original game folder too")
            args.patched = args.videos_only
            redo_video(args)
        else:
            if not args.game:
                ap.error("give the game folder")
            run_patcher(args)
    except PatcherError as e:
        print("ERROR: " + str(e), file=sys.stderr)
        sys.exit(1)


if __name__ == "__main__":
    main()
