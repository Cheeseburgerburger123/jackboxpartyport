"""Give Flashplayer Emu's .wuhb the name and icon of the game it starts straight away.

A .wuhb is a RomFS-style archive (big-endian): a header, the files' data, then directory and file tables.
The Wii U Menu reads the app's name from meta/meta.ini and its icon from meta/iconTex.tga.gz (a gzipped
128x128 32-bit TGA). Only those two files are replaced; the program and the boot images stay as they are.

The icon and name come from the user's own copy of the game, on their own computer, and only go on their
own SD card: nothing of the game's is in this repository.
"""

import gzip
import re
import struct
import subprocess
import zlib
from pathlib import Path

HEADER = ">4sIQQQQQQQQQ"  # magic, header size, then (offset, size) of: dir hash, dir table, file hash, file
#                           table, and the data's offset
META = "meta"
INI, ICON = "meta.ini", "iconTex.tga.gz"
SAVED = "_patcher"  # in a game's folder on the card: icon.png and name.txt, saved when it was patched
DEFAULTS = "flashplayeremu-default"  # next to the .wuhb: its own meta.ini and icon, to put back
STATE = "flashplayeremu-branding.txt"  # which game's name and icon the .wuhb has


class WuhbError(Exception):
    pass


def read(path):
    """(header fields, tables bytes {name: bytes}, files [(dir name, file name, table offset, data)])."""
    d = Path(path).read_bytes()
    if d[:4] != b"WUHB":
        raise WuhbError(f"{path} isn't a .wuhb")
    h = struct.unpack_from(HEADER, d, 0)
    _, _, dho, dhs, dto, dts, fho, fhs, fto, fts, fdo = h
    dt, ft = d[dto:dto + dts], d[fto:fto + fts]
    files, o = [], 0
    while o + 32 <= len(ft):
        parent, _, off, size, _, nl = struct.unpack_from(">IIQQII", ft, o)
        pnl = struct.unpack_from(">I", dt, parent + 20)[0]
        dname = dt[parent + 24:parent + 24 + pnl].decode("utf-8", "replace")
        files.append((dname, ft[o + 32:o + 32 + nl].decode("utf-8", "replace"), o, d[fdo + off:fdo + off + size]))
        o += 32 + ((nl + 3) & ~3)
    tables = {"dir_hash": d[dho:dho + dhs], "dir": dt, "file_hash": d[fho:fho + fhs], "file": ft}
    return h, tables, files


def write(path, h, tables, files):
    """Write the archive back with the files' data as given (same order, 16-byte aligned, as wuhbtool)."""
    magic, hsize, *_rest, fdo = h
    ft = bytearray(tables["file"])
    data = bytearray()
    for _, _, o, blob in files:
        while len(data) % 16:
            data.append(0)
        struct.pack_into(">QQ", ft, o + 8, len(data), len(blob))
        data += blob
    pos = fdo + len(data)
    offs = []
    for name in ("dir_hash", "dir", "file_hash", "file"):
        offs += [pos, len(tables[name]) if name != "file" else len(ft)]
        pos += offs[-1]
    head = struct.pack(HEADER, magic, hsize, *offs, fdo)
    out = bytearray(head) + bytes(fdo - len(head)) + data
    out += tables["dir_hash"] + tables["dir"] + tables["file_hash"] + ft
    tmp = Path(str(path) + ".new")
    tmp.write_bytes(out)
    tmp.replace(path)


def get_meta(path):
    _, _, files = read(path)
    got = {(dn, fn): blob for dn, fn, _, blob in files}
    return got.get((META, INI)), got.get((META, ICON))


def set_meta(path, ini=None, icon_gz=None):
    h, tables, files = read(path)
    new = []
    for dn, fn, o, blob in files:
        if dn == META and fn == INI and ini is not None:
            blob = ini
        elif dn == META and fn == ICON and icon_gz is not None:
            blob = icon_gz
        new.append((dn, fn, o, blob))
    write(path, h, tables, new)


def renamed_ini(ini, name):
    text = ini.decode("utf-8", "replace")
    clean = re.sub(r"[\r\n=\[\]]", " ", name).strip()[:63]
    for key in ("longname", "shortname"):
        text = re.sub(rf"(?m)^{key}=.*$", f"{key}={clean}", text)
    return text.encode("utf-8")


def _fill_crop(ffmpeg, png, n=256):
    """(x, y, w, h) on an n x n copy of the picture that leaves out its see-through margin and rounded
    corners (macOS icons sit in a rounded square with space round it), or None to use it whole."""
    r = subprocess.run([ffmpeg, "-v", "error", "-i", str(png), "-frames:v", "1", "-vf",
                        f"scale={n}:{n}:force_original_aspect_ratio=decrease,"
                        f"pad={n}:{n}:(ow-iw)/2:(oh-ih)/2:color=black@0,format=rgba",
                        "-f", "rawvideo", "-pix_fmt", "rgba", "-"], capture_output=True)
    if r.returncode != 0 or len(r.stdout) != n * n * 4:
        return None
    a = r.stdout[3::4]

    def solid(x, y):
        return a[y * n + x] > 200

    rows = [y for y in range(n) if any(a[y * n + x] > 16 for x in range(n))]
    cols = [x for x in range(n) if any(a[y * n + x] > 16 for y in range(n))]
    if not rows or not cols:
        return None
    x0, x1, y0, y1 = cols[0], cols[-1], rows[0], rows[-1]
    # Step in from every side until all four corners are solid (the rounded corners are cut off).
    for d in range(0, min(x1 - x0, y1 - y0) // 4):
        if all(solid(x, y) for x, y in ((x0 + d, y0 + d), (x1 - d, y0 + d), (x0 + d, y1 - d), (x1 - d, y1 - d))):
            x0, y0, x1, y1 = x0 + d, y0 + d, x1 - d, y1 - d
            break
    w, h = x1 - x0 + 1, y1 - y0 + 1
    side = min(w, h)  # square, centred
    return x0 + (w - side) // 2, y0 + (h - side) // 2, side, side


def icon_tga_gz(png, ffmpeg):
    """A picture file -> the gzipped 128x128 32-bit TGA the Wii U Menu wants, or None. The picture is zoomed
    to fill the whole square (no see-through margin or rounded corners)."""
    n = 256
    crop = _fill_crop(ffmpeg, png, n)
    fit = (f"scale={n}:{n}:force_original_aspect_ratio=decrease,"
           f"pad={n}:{n}:(ow-iw)/2:(oh-ih)/2:color=black@0,format=rgba,")
    fit += (f"crop={crop[2]}:{crop[3]}:{crop[0]}:{crop[1]}," if crop else "")
    # Anything still see-through goes on black, so the icon is a solid square.
    vf = (f"{fit}scale=128:128:flags=lanczos[x];color=c=black:s=128x128[bg];"
          f"[bg][x]overlay=0:0:shortest=1,format=bgra,vflip")
    r = subprocess.run([ffmpeg, "-v", "error", "-i", str(png), "-frames:v", "1", "-filter_complex", vf,
                        "-f", "rawvideo", "-pix_fmt", "bgra", "-"], capture_output=True)
    if r.returncode != 0 or len(r.stdout) != 128 * 128 * 4:
        return None
    head = struct.pack("<BBBHHBHHHHBB", 0, 0, 2, 0, 0, 0, 0, 0, 128, 128, 32, 8)
    foot = bytes(8) + b"TRUEVISION-XFILE.\0"
    return gzip.compress(head + r.stdout + foot, mtime=0)


# ---------------------------------------------------------------- the game's own icon and name

def _app_bundle(p):
    for q in [p] + list(p.parents):
        if q.suffix.lower() == ".app":
            return q
    return None


def _icns_png(icns):
    """The biggest PNG inside a Mac .icns file, as bytes, or None."""
    try:
        d = Path(icns).read_bytes()
    except OSError:
        return None
    if d[:4] != b"icns":
        return None
    best, o = None, 8
    while o + 8 <= len(d):
        size = struct.unpack_from(">I", d, o + 4)[0]
        if size < 8:
            break
        blob = d[o + 8:o + size]
        if blob[:8] == b"\x89PNG\r\n\x1a\n" and (best is None or len(blob) > len(best)):
            best = blob
        o += size
    return best


def _air_descriptor(root):
    for f in (root / "META-INF" / "AIR" / "application.xml",):
        if f.is_file():
            return f
    return None


def find_identity(src):
    """(name or None, icon as PNG bytes or a picture file path, or None) from the original game."""
    src = Path(src)
    app = _app_bundle(src)
    roots = [src] + [p for p in list(src.parents)[:3]]
    if app:
        roots += [app / "Contents" / "Resources", app]
    name, icon = None, None
    for root in roots:
        xml = _air_descriptor(root)
        if not xml:
            continue
        text = xml.read_text(encoding="utf-8", errors="replace")
        m = re.search(r"<name>\s*(?:<text[^>]*>)?([^<]+)", text)
        if m and not name:
            name = m.group(1).strip()
        sizes = sorted(((int(a), p.strip()) for a, _, p in
                        re.findall(r"<image(\d+)x(\d+)>([^<]+)</image", text)), reverse=True)
        for _, rel in sizes:
            f = root / rel
            if f.is_file():
                icon = f
                break
        if icon:
            break
    if app:
        if not name:
            name = app.stem
        if not icon:
            for icns in sorted((app / "Contents" / "Resources").glob("*.icns"),
                               key=lambda p: -p.stat().st_size):
                png = _icns_png(icns)
                if png:
                    icon = png
                    break
    if not name:
        # Windows: the game's folder is named after it (steamapps/common/The Jackbox Party Pack 9).
        for p in [src] + list(src.parents)[:2]:
            if p.parent.name.lower() == "common":
                name = p.name
                break
    return name, icon


def save_identity(src, out, log=print):
    """Keep the game's icon and name in its patched folder (out/_patcher), for the autoboot option."""
    name, icon = find_identity(src)
    d = Path(out) / SAVED
    d.mkdir(exist_ok=True)
    if name:
        (d / "name.txt").write_text(name + "\n", encoding="utf-8")
    if isinstance(icon, (bytes, bytearray)):
        (d / "icon.png").write_bytes(icon)
    elif icon is not None:
        (d / ("icon" + Path(icon).suffix.lower())).write_bytes(Path(icon).read_bytes())
    log(f"  name for the Wii U Menu: {name or '(not found)'}; icon: {'found' if icon else 'not found'}")
    return name, icon


def saved_identity(game_dir):
    d = Path(game_dir) / SAVED
    name = (d / "name.txt").read_text(encoding="utf-8").strip() if (d / "name.txt").is_file() else None
    icons = sorted(d.glob("icon.*")) if d.is_dir() else []
    return name, (icons[0] if icons else None)


# ---------------------------------------------------------------- on the card

def find_wuhb(app_dir):
    f = Path(app_dir) / "flashplayeremu.wuhb"
    if f.is_file():
        return f
    for f in sorted(Path(app_dir).parent.glob("flashplayeremu*.wuhb")):
        return f
    return None


def build(wuhb):
    """Which build of Flashplayer Emu a .wuhb holds ("6f9eec2 run #87"), read from the program inside, or None. (The
    version file beside it only says what the patcher put there, not what somebody has put there since.)"""
    try:
        _, _, files = read(wuhb)
        rpx = next(blob for _, name, _, blob in files if name.endswith(".rpx"))
        table, = struct.unpack_from(">I", rpx, 0x20)
        size, count = struct.unpack_from(">HH", rpx, 0x2E)
        for i in range(count):
            _, kind, flags, _, start, n = struct.unpack_from(">IIIIII", rpx, table + size * i)
            if kind == 8 or not n or flags & 4:  # nothing stored, or code
                continue
            data = rpx[start:start + n]
            if flags & 0x08000000:  # compressed, after its size
                data = zlib.decompress(data[4:])
            m = re.search(rb"[0-9a-f]{7} run #\d+", data)
            if m:
                return m.group().decode("ascii")
    except (OSError, WuhbError, struct.error, zlib.error, StopIteration, UnicodeDecodeError):
        pass
    return None


def brand(app_dir, game_dir, ffmpeg, log=print):
    """Name and icon of the game in game_dir on the card's Flashplayer Emu; game_dir None puts its own back."""
    app_dir = Path(app_dir)
    wuhb = find_wuhb(app_dir)
    if wuhb is None:
        log("  no Flashplayer Emu .wuhb on the card, so its name and icon are left as they are")
        return False
    state = app_dir / STATE
    keep = app_dir / DEFAULTS
    ini, icon = get_meta(wuhb)
    if ini is None or icon is None:
        log(f"  {wuhb.name} has no meta.ini or icon; left as it is")
        return False
    if not state.exists():
        # The .wuhb still has its own name and icon (a fresh install replaces any of ours): keep them.
        keep.mkdir(exist_ok=True)
        (keep / INI).write_bytes(ini)
        (keep / ICON).write_bytes(icon)
    default_ini = (keep / INI).read_bytes() if (keep / INI).is_file() else ini
    default_icon = (keep / ICON).read_bytes() if (keep / ICON).is_file() else icon
    if game_dir is None:
        set_meta(wuhb, default_ini, default_icon)
        if state.exists():
            state.unlink()
        log("  Flashplayer Emu has its own name and icon again")
        return True
    name, pic = saved_identity(game_dir)
    new_icon = icon_tga_gz(pic, ffmpeg) if (pic and ffmpeg) else None
    set_meta(wuhb, renamed_ini(default_ini, name) if name else default_ini, new_icon or default_icon)
    state.write_text(Path(game_dir).name + "\n", encoding="utf-8")
    log(f"  Flashplayer Emu shows as {name or 'Flashplayer Emu'} on the Wii U Menu"
        + (" with the game's icon" if new_icon else " (no icon found for this game: its own icon kept)"))
    return True
