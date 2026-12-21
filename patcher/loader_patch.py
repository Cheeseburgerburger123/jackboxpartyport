"""Adds the MP3 fallback to a Jackbox loader's AudioEvent class and fixes JBGLoader.getUrl.

Works on the decompiled ActionScript method by method (found by name, using the game's own parameter
names), so it fits each game's copy of these classes even when the names inside them differ
(Drawful 2's are stripped to param1, param2...). The fallback's own members are in audio_fallback.as.
"""

import re
from pathlib import Path

HERE = Path(__file__).resolve().parent

IMPORTS = ["flash.events.Event", "flash.events.IOErrorEvent", "flash.media.Sound", "flash.media.SoundChannel",
           "flash.media.SoundTransform", "flash.net.URLLoader", "flash.net.URLRequest",
           "jackboxgames.loader.JBGLoader", "jackboxgames.logger.Logger"]

# Code put at the start of each method, for when there is no native FMOD. {p0} is the method's first parameter.
AUDIO_EVENT_STARTS = {
    "dispose": """this._fallbackStopChannel();
this._fallbackSound = null;
this._fallbackPausedAt = -1;""",
    "load": """if(this.loadNative == null)
{
   this._fallbackLoad({p0});
   return;
}""",
    "unload": """if(this.unloadNative == null)
{
   var _fbHad:Boolean = this._fallbackSound != null;
   this._fallbackStopChannel();
   this._fallbackSound = null;
   this._fallbackPausedAt = -1;
   {p0}(_fbHad);
   return;
}""",
    "play": """if(this.playNative == null && this._fallbackSound != null)
{
   this._fallbackStart(0);
   return;
}""",
    "stop": """if(this.stopNative == null)
{
   this._fallbackStopChannel();
   this._fallbackPausedAt = -1;
}""",
    "set paused": """if(this.setPausedNative == null)
{
   if({p0} && this._fallbackChannel != null)
   {
      this._fallbackPausedAt = this._fallbackChannel.position;
      this._fallbackStopChannel();
   }
   else if(!{p0} && this._fallbackPausedAt >= 0 && this._fallbackSound != null)
   {
      this._fallbackStart(this._fallbackPausedAt);
   }
   return;
}""",
    "get paused": """if(this.getPausedNative == null)
{
   return this._fallbackPausedAt >= 0;
}""",
    "set volume": """if(this.setVolumeNative == null)
{
   this._fallbackVolume = {p0};
   if(this._fallbackChannel != null)
   {
      this._fallbackChannel.soundTransform = new SoundTransform(this._fallbackBaseVolume * this._fallbackVolume);
   }
   return;
}""",
    "get volume": """if(this.getVolumeNative == null)
{
   return this._fallbackVolume;
}""",
    "get position": """if(this.getPositionNative == null)
{
   return this._fallbackChannel != null ? int(this._fallbackChannel.position) : 0;
}""",
    "get length": """if(this.getLengthNative == null)
{
   return this._fallbackSound != null ? int(this._fallbackSound.length) : 0;
}""",
    "get playbackState": """if(this.getPlaybackStateNative == null)
{
   if(this._fallbackChannel != null)
   {
      return PLAYBACK_STATE_PLAYING;
   }
   return this._fallbackSound != null ? PLAYBACK_STATE_STOPPED : PLAYBACK_STATE_INVALID;
}""",
}
# Must be there for the fallback to work at all.
REQUIRED = ["load", "play", "stop", "unload"]


class PatchError(Exception):
    pass


def _method(src, name):
    """(start of body after '{', [param names]) for 'name' ('load', 'get volume', ...); None if absent."""
    kind, _, fn = name.rpartition(" ")
    pat = (r"public\s+function\s+" + (re.escape(kind) + r"\s+" if kind else "") + re.escape(fn) +
           r"\s*\(([^)]*)\)\s*(?::\s*[\w.*]+)?\s*\{")
    m = re.search(pat, src)
    if not m:
        return None
    params = [p.split(":")[0].strip() for p in m.group(1).split(",") if p.strip()]
    return m.end(), params


def _body_end(src, start):
    """Index of the '}' closing the body that starts at 'start' (just after its '{')."""
    depth = 1
    i = start
    while i < len(src):
        c = src[i]
        if c in "\"'":
            q = c
            i += 1
            while i < len(src) and src[i] != q:
                i += 2 if src[i] == "\\" else 1
        elif c == "{":
            depth += 1
        elif c == "}":
            depth -= 1
            if depth == 0:
                return i
        i += 1
    raise PatchError("unbalanced braces")


def _indent(code, n):
    return "\n".join((" " * n + l) if l else l for l in code.split("\n"))


def patch_audio_event(src):
    if "_fallbackLoad" in src:
        raise PatchError("AudioEvent is already patched (was this loader patched before?)")
    for name in REQUIRED:
        if _method(src, name) is None:
            raise PatchError(f"AudioEvent has no {name}(): a loader this patcher doesn't know")
    # Method starts, from the end backwards so earlier positions stay right.
    edits = []
    for name, code in AUDIO_EVENT_STARTS.items():
        found = _method(src, name)
        if found is None:
            continue
        pos, params = found
        if "{p0}" in code and not params:
            continue
        if name == "get length" and "getLengthNative" not in src:
            continue
        edits.append((pos, "\n" + _indent(code.replace("{p0}", params[0] if params else ""), 9)))
    for pos, text in sorted(edits, reverse=True):
        src = src[:pos] + text + src[pos:]
    # The fallback's own fields and functions, before the constructor.
    m = re.search(r"\n(\s*)public\s+function\s+AudioEvent\s*\(", src)
    if not m:
        raise PatchError("AudioEvent has no constructor")
    members = (HERE / "audio_fallback.as").read_text(encoding="utf-8").split("\n", 1)[1]
    src = src[:m.start()] + "\n" + members.rstrip("\n") + "\n" + src[m.start():]
    # Imports, after the package line.
    m = re.search(r"package\s+[\w.]+\s*\{\n", src)
    have = set(re.findall(r"import\s+([\w.*]+)\s*;", src))
    add = "".join(f"   import {i};\n" for i in IMPORTS if i not in have)
    return src[:m.end()] + add + src[m.end():]


def patch_jbg_loader(src):
    """getUrl must return getMediaUrl's answer (the original works it out, then returns the URL unchanged)."""
    found = _method(src, "getUrl")
    if found is None:
        return src  # nothing to fix in this loader
    start, params = found
    if len(params) < 2:
        return src
    end = _body_end(src, start)
    body = f"\n         return this.getMediaUrl({params[0]},{params[1]});\n      "
    return src[:start] + body + src[end:]
