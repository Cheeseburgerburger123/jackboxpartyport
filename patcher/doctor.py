"""Jackbox Doctor: brings the games already on the Wii U's SD card, and Flashplayer Emu, up to date.

look() only looks and says what could be done; fix() does what's ticked. Nearly everything can be told from the
files themselves (an .ogg with no .mp3 beside it, a setting that's off, an old build). How a game finds its sounds
can't be, so the version of the patcher that last did that is kept in the game's _patcher/version.json.
"""

import errno
import os
import re
import sys
import tempfile
from pathlib import Path

import jackbox_patcher as jp
import wuhb_brand
from patcher_version import SOUNDS_CHANGED, VERSION


class Fix:
    """One thing that can be done, and whether to do it."""

    def __init__(self, what, text, on=True):
        self.what, self.text, self.on = what, text, on


class Item:
    """Flashplayer Emu, or a game on the card: what can be done for it, or (note) why nothing can or needs to be."""

    def __init__(self, name, folder=None, loader=None):
        self.name, self.folder, self.loader = name, folder, loader
        self.fixes, self.note = [], ""
        # A copy patched by hand has no original loader kept with it, so its loader can only be patched again from
        # the game as bought. `waiting` is the fix that has to wait until that's found or chosen.
        self.original = self.waiting = None

    def title(self):
        same = self.folder is None or self.name == self.folder.name
        return self.name if same else f"{self.name} ({self.folder.name})"

    def use_original(self, game):
        """Patch this copy's loader from the original game in `game`. Stops with why if it isn't the same game."""
        jp.original_loader(self.folder, self.loader, str(game))
        self.original = str(game)
        self.fixes.append(self.waiting)
        self.waiting = None


class Report:
    def __init__(self, sd):
        self.sd, self.items = sd, []

    def fixes(self):
        return [(item, f) for item in self.items for f in item.fixes]

    def text(self):
        lines = []
        for item in self.items:
            lines.append(item.title())
            lines += [f"  [{'x' if f.on else ' '}] {f.text}" for f in item.fixes]
            if item.waiting:
                lines.append(f"  {WAITING}")
            if item.note or not (item.fixes or item.waiting):
                lines.append("  " + (item.note or "Nothing to fix."))
        return "\n".join(lines)


WAITING = "Patched by hand, so updating its sounds needs the original game (it isn't in this computer's Steam library)."


# ---------------------------------------------------------------- the original games, in Steam

JACKBOX_NAME = re.compile(r"jackbox|drawful|quiplash|fibbage", re.I)


def steam_folders():
    """The steamapps/common folders of this computer's Steam libraries."""
    home = Path.home()
    if sys.platform == "darwin":
        roots = [home / "Library/Application Support/Steam"]
    elif os.name == "nt":
        roots = [Path(os.environ.get("ProgramFiles(x86)", "C:/Program Files (x86)")) / "Steam"]
        try:
            import winreg
            with winreg.OpenKey(winreg.HKEY_CURRENT_USER, r"Software\Valve\Steam") as key:
                roots.insert(0, Path(winreg.QueryValueEx(key, "SteamPath")[0]))
        except (ImportError, OSError):
            pass
    else:
        roots = [home / ".steam/steam", home / ".local/share/Steam",
                 home / ".var/app/com.valvesoftware.Steam/.local/share/Steam"]
    libraries = list(roots)
    for root in roots:
        for listed in (root / "steamapps/libraryfolders.vdf", root / "config/libraryfolders.vdf"):
            try:
                text = listed.read_text(encoding="utf-8", errors="replace")
            except OSError:
                continue
            # "path" "/Volumes/Games/Steam", or in older versions of Steam just "1" "/Volumes/Games/Steam"
            libraries += [Path(p.replace("\\\\", "\\")) for p in
                          re.findall(r'"(?:path|\d+)"[ \t]+"([^"\n]*[/\\][^"\n]*)"', text)]
    found = {}
    for lib in libraries:
        common = lib / "steamapps/common"
        try:
            if common.is_dir():
                found.setdefault(common.resolve(), common)
        except OSError:
            pass
    return list(found)


def steam_games():
    """[(folder, loader, build)] for the Jackbox games installed with Steam on this computer."""
    games = []
    for common in steam_folders():
        for d in sorted(common.iterdir()):
            try:
                if JACKBOX_NAME.search(d.name) and d.is_dir():
                    root, loader = jp.find_game_root(str(d))
                    games.append((root, loader, jp.game_build(root)))
            except (jp.PatcherError, OSError):
                pass  # not one the patcher knows
    return games


# ---------------------------------------------------------------- looking

def look(sd):
    """What could be done for Flashplayer Emu and each game on the card. Changes nothing."""
    jp.log(f"Jackbox Doctor (patcher {VERSION})")
    sd = Path(str(sd).strip().strip('"')).expanduser().resolve()
    if not (sd / "wiiu").is_dir():
        jp.die(f"{sd} doesn't look like a Wii U SD card (no wiiu folder at the top)")
    report, steam = Report(sd), []
    jp.log("Looking at Flashplayer Emu ...")
    report.items.append(_look_at_emulator(sd))
    for name in jp.card_games(sd):
        folder = sd / jp.APP_REL / "swf" / name
        loader = jp.folder_loader(folder)
        if loader and (folder / "jbg.config.jet").is_file():
            jp.log(f"Looking at {name} ...")
            report.items.append(_look_at_game(folder, loader, steam))
    return report


def _look_at_emulator(sd):
    item = Item("Flashplayer Emu")
    have, latest = jp.card_emulator(sd), jp.published_emulator()
    if latest is None:
        item.note = "Couldn't check for a newer one (is this computer online?)."
    elif have is None:
        item.fixes.append(Fix("emulator", f"Install it ({latest})."))
    elif jp.emulator_is_old(have, latest):
        item.fixes.append(Fix("emulator", f"Update it from {have or 'an unknown build'} to {latest}."))
    elif have == latest:
        item.note = f"Up to date ({latest})."
    else:
        item.note = f"The one on the card ({have}) is newer than the published one ({latest}), so it stays."
    return item


def _look_at_game(folder, loader, steam):
    name, _ = wuhb_brand.saved_identity(folder)
    item = Item(name or folder.name, folder, loader)
    env = str(jp.read_config(folder / "jbg.config.jet").get("env")).lower()
    if env != "air" and not jp.has_sound_code(folder / (loader + ".swf")):
        item.note = "Not patched yet: choose the original game in the patcher's window and press Start."
        return item
    configs = jp.wrong_configs(folder)
    if configs:
        item.fixes.append(Fix("configs", "Correct its settings (jbg.config.jet"
                              + (f" and {len(configs) - 1} more)." if len(configs) > 1 else ").")))
    if jp.missing_quips(folder):
        item.fixes.append(Fix("quips", "Put Quiplash 3's safety quips where it looks for them."))
    ogg = len(jp.loose_ogg(folder))
    if ogg:
        item.fixes.append(Fix("ogg", f"Convert {ogg:,} sound{'s' if ogg > 1 else ''} that can't play yet (.ogg files: "
                                     "the narrator, prompts and some music)."))

    # Which MP3 plays for each sound: a list, and the code in the loader that reads it.
    done, banks = jp.done_with(folder), jp.bank_list(folder)
    converted = bool(banks) and (folder / "fmod").is_dir()  # (without its banks, a list can't be made better)
    parts = ("sounds", "loader") if converted else ("loader",)
    old = any(done.get(p, "") < SOUNDS_CHANGED for p in parts)
    lost = converted and not ((folder / "fmod/fmod-index.json").is_file()
                              and all((folder / "fmod" / b).is_dir() for b in banks))
    if old or lost:
        ours = jp.original_loader(folder, loader) is not None
        why = ("some of it is missing" if not old else "it was patched by hand" if not ours else
               "an older patcher did it" if jp.has_sound_code(folder / (loader + ".swf")) else "it was never patched")
        fix = Fix("sounds", f"Rebuild its sound list and loader ({why}).") if converted else \
            Fix("loader", f"Patch its loader ({why}).")
        if ours:
            item.fixes.append(fix)
        else:
            item.waiting = fix
            _find_original(item, steam)
    if not converted and banks:
        item.fixes.append(Fix("fmod", "Convert its FMOD sounds too (left out when it was patched).", on=False))
    return item


def _find_original(item, steam):
    """Look for a hand-patched copy's original in Steam. `steam` holds what's there, once that has been looked at."""
    if not steam:
        jp.log("  patched by hand: looking for the original in this computer's Steam library ...")
        steam.append(steam_games())
    for root, loader, build in steam[0]:
        if loader.lower() == item.loader.lower() and build == jp.game_build(item.folder):
            try:
                item.use_original(root)
                jp.log(f"  found: {root}")
                return
            except jp.PatcherError:
                pass  # (that's a patched one too)


# ---------------------------------------------------------------- fixing

def _emulator(report, item, tools, jobs):
    if not jp.install_emulator(report.sd):
        jp.die("couldn't be downloaded")
    jp.brand_for_autostart(report.sd)  # the new one has its own name and icon: give it the game's again


def _configs(report, item, tools, jobs):
    jp.patch_configs(item.folder, jp.wrong_configs(item.folder))


def _quips(report, item, tools, jobs):
    jp.add_quips(item.folder)


def _ogg(report, item, tools, jobs):
    failed = jp.convert_ogg(item.folder, item.folder, tools, jobs, replace=True)
    if failed:
        jp.die(f"{failed:,} of its sounds couldn't be converted (the log says why)")


def _loader(report, item, tools, jobs):
    jp.log("Patching the loader ...")
    if not jp.repatch_loader(item.folder, item.loader, jp.default_args(game=item.original), tools):
        jp.die("its loader was left as it was (the log says why)")


def _sounds(report, item, tools, jobs):
    # The loader first: with new code and an old list the game still finds most sounds, the other way round few.
    _loader(report, item, tools, jobs)
    jp.rebuild_sound_list(item.folder, tools, jobs)


def _fmod(report, item, tools, jobs):
    jp.convert_audio(item.folder, tools, jobs)


FIXES = {"emulator": _emulator, "configs": _configs, "quips": _quips, "ogg": _ogg, "loader": _loader,
         "sounds": _sounds, "fmod": _fmod}


def _why(e):
    if isinstance(e, OSError):
        if e.errno == errno.ENOSPC:
            return "there's no space left on the card. Free some, then do this again"
        if e.errno in (errno.EROFS, errno.EACCES, errno.EPERM):
            return "the card can't be written to (is the lock switch on its side on?)"
    return str(e)


def fix(report, jobs=None):
    """Do everything that's ticked, and say how it went. One thing going wrong doesn't stop the rest."""
    jp.log(f"Jackbox Doctor (patcher {VERSION})")
    todo = [(item, f) for item, f in report.fixes() if f.on]
    kinds = {f.what for _, f in todo}
    tools = jp.check_tools(jp.default_args(
        skip_video=True, skip_ogg="ogg" not in kinds, skip_audio=not kinds & {"sounds", "fmod"},
        skip_loader=not kinds & {"sounds", "loader"}))
    try:
        with tempfile.TemporaryFile(dir=report.sd / "wiiu"):
            pass
    except OSError as e:
        jp.die(f"{report.sd}: {_why(e)}")
    problems = []
    for item, f in todo:
        jp.log(f"\n{item.name}: {f.text}")
        try:
            FIXES[f.what](report, item, tools, jobs or os.cpu_count() or 2)
        except (jp.PatcherError, OSError) as e:
            if not (report.sd / "wiiu").is_dir():
                jp.die("The card was taken out before everything was done. Put it back in and run Jackbox Doctor "
                       "again: it carries on with what's left.")
            problems.append(f"{item.name}: {_why(e)}.")
            jp.log("  PROBLEM: " + _why(e))
    if problems:
        jp.die("Not everything could be fixed:\n\n" + "\n".join(problems)
               + "\n\nRunning Jackbox Doctor again carries on with what's left.")
    things = "1 thing" if len(todo) == 1 else f"{len(todo)} things"
    return f"Done: {things} fixed. Eject the card before taking it out."


def run(args):
    """--doctor, from a terminal."""
    report = look(args.doctor)
    for item in report.items:
        if item.waiting and args.game:
            try:
                item.use_original(args.game)
            except jp.PatcherError as e:
                jp.log(f"{item.name}: {e}")
    jp.log("\n" + report.text())
    if any(item.waiting for item in report.items):
        jp.log("\nTo update a game patched by hand, add its original's folder to the end of the command.")
    if args.check:
        return
    if any(f.on for _, f in report.fixes()):
        jp.log("\n" + fix(report, args.jobs))
    else:
        jp.log("\nNothing was changed.")
