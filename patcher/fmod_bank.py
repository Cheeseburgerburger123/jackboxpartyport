"""Reads which sounds each FMOD Studio event plays, straight from the .bank files.

A game asks FMOD for an event by name ("event:/HOST/en/Accessibility/D"). The names live in the
.strings.bank files, keyed by GUID; the event's own bank says, through GUID links, which waveforms it plays
(event -> timeline -> instruments -> waveforms), and each waveform is a numbered sound in the bank's sample
data (the same numbers vgmstream gives its subsongs, starting from 1).

Everything here is worked out from the files themselves; if a bank doesn't look as expected, the functions
return nothing and the patcher falls back to matching sound file names.
"""

import struct
from pathlib import Path

GUID = 16
# Object kinds that never lead to a sound (mixer buses, VCAs, effects, parameters).
NOT_SOUND = ("BUS", "VCA ", "BEFF", "SCEF", "PARM")


def _u24(d, o):
    return d[o] | d[o + 1] << 8 | d[o + 2] << 16


def _chunks(d, start, end, path, out):
    i = start
    while i + 8 <= end:
        cid = d[i:i + 4].decode("latin1")
        n = struct.unpack_from("<I", d, i + 4)[0]
        if cid in ("RIFF", "LIST"):
            sub = d[i + 8:i + 12].decode("latin1")
            out.append((path + (sub,), i, n, True))
            _chunks(d, i + 12, min(i + 8 + n, end), path + (sub,), out)
        else:
            out.append((path + (cid,), i, n, False))
        i += 8 + n + (n & 1)
    return out


def chunks(d):
    """Every RIFF chunk as (path tuple, offset, size, is_list)."""
    if d[:4] != b"RIFF" or d[8:12] != b"FEV ":
        return []
    return _chunks(d, 0, len(d), (), [])


def read_strings(path):
    """{event GUID (16 bytes): "event:/..."} from a .strings.bank, or {} if it can't be read."""
    try:
        d = Path(path).read_bytes()
        st = [(i, n) for p, i, n, _ in chunks(d) if p[-1] == "STDT"]
        if not st:
            return {}
        i, n = st[0]
        t = d[i + 8:i + 8 + n]
        # Nodes of a tree of name fragments, the GUIDs, the fragments, then which node ends each GUID's name
        # and each node's parent.
        o = 4
        v, esz = struct.unpack_from("<HH", t, o)
        o += 4
        n_nodes = v >> 1
        if esz != 8:
            return {}
        nodes = [(_u24(t, o + 8 * k), _u24(t, o + 8 * k + 4), t[o + 8 * k + 7]) for k in range(n_nodes)]
        o += 8 * n_nodes
        v, esz = struct.unpack_from("<HH", t, o)
        o += 4
        n_guids = v >> 1
        if esz != GUID:
            return {}
        guids = [t[o + GUID * k:o + GUID * (k + 1)] for k in range(n_guids)]
        o += GUID * n_guids
        flen = struct.unpack_from("<H", t, o)[0]
        frag = t[o + 2:o + 2 + flen]
        o += 2 + flen
        cnt = struct.unpack_from("<H", t, o)[0]
        ends = [_u24(t, o + 2 + 3 * k) for k in range(cnt)]
        o += 2 + 3 * cnt
        cnt2 = struct.unpack_from("<H", t, o)[0]
        parents = [_u24(t, o + 2 + 3 * k) for k in range(cnt2)]
        o += 2 + 3 * cnt2
        if o != len(t) or cnt != n_guids or cnt2 != n_nodes:
            return {}
    except (OSError, struct.error, IndexError):
        return {}

    def fragment(off):
        if off == 0xFFFFFF or off >= len(frag):
            return ""
        e = frag.find(b"\0", off)
        return frag[off:e if e >= 0 else len(frag)].decode("utf-8", "replace")

    out = {}
    for g, node in zip(guids, ends):
        parts, seen = [], 0
        while node != 0xFFFFFF and node < n_nodes and seen < 256:
            parts.append(fragment(nodes[node][0]))
            node = parents[node]
            seen += 1
        name = "".join(reversed(parts))
        if name.startswith("event:/"):
            out[g] = name
    return out


def read_events(path):
    """{event GUID: [sound numbers, from 1]} for the sounds stored in this bank, or {} if it can't be read."""
    try:
        d = Path(path).read_bytes()
    except OSError:
        return {}
    objs = {}  # GUID -> (kind, start, end)
    for p, i, n, is_list in chunks(d):
        if len(p) != 4 or p[1] != "PROJ" or p[-1] == "LCNT":
            continue
        start = i + 12 + 8 if is_list else i + 8
        g = d[start:start + GUID]
        if len(g) == GUID:
            objs[g] = (p[-1], i, i + 8 + n)
    if not objs:
        return {}
    links = {}
    for g, (kind, s, e) in objs.items():
        if any(x in kind for x in NOT_SOUND):
            continue
        blob = d[s:e]
        refs = set()
        for o in range(len(blob) - GUID + 1):
            h = blob[o:o + GUID]
            if h != g and h in objs and not any(x in objs[h][0] for x in NOT_SOUND):
                refs.add(h)
        links[g] = refs

    def wave_number(g):
        s = objs[g][1] + 8 + GUID
        bank_no, sub = struct.unpack_from("<II", d, s + 2)
        return sub + 1 if bank_no == 0 else None

    out = {}
    for g, (kind, _, _) in objs.items():
        if kind != "EVNT":
            continue
        todo, seen, sounds = [g], {g}, []
        while todo:
            x = todo.pop()
            if objs[x][0] == "WAV ":
                w = wave_number(x)
                if w is not None and w not in sounds:
                    sounds.append(w)
                continue
            for y in links.get(x, ()):
                # Don't wander into other events except through an event instrument.
                if y not in seen and (objs[y][0] != "EVNT" or objs[x][0] not in ("TMLN", "EVNT")):
                    seen.add(y)
                    todo.append(y)
        if sounds:
            out[g] = sorted(sounds)
    return out


def stream_names(path):
    """The names of the sounds in a bank's sample data (FSB5), in order (sound number 1 first), or None."""
    try:
        d = Path(path).read_bytes()
    except OSError:
        return None
    snd = [(i, n) for p, i, n, _ in chunks(d) if p[-1] == "SND "]
    names = []
    for i, n in snd:
        o = d.find(b"FSB5", i + 8, i + 8 + min(n, 4096))
        if o < 0:
            return None
        try:
            version, count, headers, name_size = struct.unpack_from("<IIII", d, o + 4)
            table = o + (0x3C if version == 1 else 0x40) + headers
            if name_size == 0:
                names += [""] * count
                continue
            for k in range(count):
                off = struct.unpack_from("<I", d, table + 4 * k)[0]
                e = d.find(b"\0", table + off)
                names.append(d[table + off:e].decode("utf-8", "replace"))
        except struct.error:
            return None
    return names


RATE = 48000  # FMOD Studio timeline positions are in samples at 48 kHz


def _parse_timeline(b):
    """(instrument placements [(instrument GUID, start, length)], loop regions {GUID: (start, end)}) from a
    TLNB chunk's payload, or None if it doesn't look as expected."""
    try:
        v, size = struct.unpack_from("<HH", b, 18)
        o, places = 22, []
        if size < 24:
            return None
        for _ in range(v >> 1):
            g = b[o:o + GUID]
            start, length = struct.unpack_from("<II", b, o + GUID)
            places.append((g, start, length))
            o += size
        regions = {}
        o += 2  # an empty list (markers of another kind)
        v, size = struct.unpack_from("<HH", b, o)
        o += 4
        if size == 26:  # loop regions: GUID, start, 2 bytes, length
            for _ in range(v >> 1):
                g = b[o:o + GUID]
                start = struct.unpack_from("<I", b, o + GUID)[0]
                length = struct.unpack_from("<I", b, o + GUID + 6)[0]
                regions[g] = (start, start + length)
                o += size
        return places, regions
    except struct.error:
        return None


def read_event_plans(path):
    """{event GUID: plan} for the events whose timeline can be read, where plan is
    {"parts": [(sound number, start, length, offset in the sound, volume dB)], "loop": (start, end) or None},
    all in samples at 48 kHz. Events that play their sounds some other way aren't included."""
    try:
        d = Path(path).read_bytes()
    except OSError:
        return {}
    ch = chunks(d)
    objs = {}
    for p, i, n, is_list in ch:
        if len(p) == 4 and p[1] == "PROJ" and p[-1] != "LCNT":
            start = i + 12 + 8 if is_list else i + 8
            objs[d[start:start + GUID]] = (p[-1], i, n)
    params = {g for g, (k, _, _) in objs.items() if k == "PARM"}
    timelines, transitions, instruments = {}, [], {}
    for p, i, n, _ in ch:
        b = d[i + 8:i + 8 + n]
        if p[-1] == "TLNB":
            t = _parse_timeline(b)
            if t:
                timelines[b[:GUID]] = t
        elif p[-1] == "TRNB" and len(b) >= 2 * GUID + 4:
            # A transition with no parameter condition that jumps at a region's end loops that region.
            conditional = any(b[o:o + GUID] in params for o in range(len(b) - GUID + 1))
            transitions.append((b[GUID:2 * GUID], conditional))
    # Pair each WAIT's WAIB with its INST (they're siblings in the same LIST).
    for p, i, n, is_list in ch:
        if p[-1] == "WAIT" and is_list:
            wb = d[i + 12 + 8:i + 12 + 8 + 2 * GUID]
            sub = [(q, j, m) for q, j, m, _ in ch if j > i and j < i + 8 + n and q[-1] == "INST"]
            if sub and len(wb) == 2 * GUID:
                _, j, m = sub[0]
                ib = d[j + 8:j + 8 + m]
                if len(ib) >= 118:
                    vol = struct.unpack_from("<f", ib, 16)[0]
                    offset = struct.unpack_from("<I", ib, 114)[0]
                    instruments[wb[:GUID]] = {"wave": wb[GUID:], "db": vol, "offset": offset}
    loops = {g for g, cond in transitions if not cond}

    def wave_number(g):
        if g not in objs or objs[g][0] != "WAV ":
            return None
        s = objs[g][1] + 8 + GUID
        bank_no, sub = struct.unpack_from("<II", d, s + 2)
        return sub + 1 if bank_no == 0 else None

    plans = {}
    for g, (kind, i, n) in objs.items():
        if kind != "EVNT":
            continue
        blob = d[i:i + 8 + n]
        tl = next((blob[o:o + GUID] for o in range(len(blob) - GUID + 1) if blob[o:o + GUID] in timelines), None)
        if tl is None:
            continue
        places, regions = timelines[tl]
        parts = []
        for ig, start, length in places:
            ins = instruments.get(ig)
            if ins is None:
                parts = None
                break
            num = wave_number(ins["wave"])
            if num is None:
                parts = None
                break
            db = ins["db"] if -80 < ins["db"] < 24 else 0.0
            parts.append((num, start, length, ins["offset"], db))
        if not parts:
            continue
        loop = next((regions[r] for r in regions if r in loops), None)
        plans[g] = {"parts": parts, "loop": loop}
    return plans


FSB_RATES = {1: 8000, 2: 11000, 3: 11025, 4: 16000, 5: 22050, 6: 24000, 7: 32000, 8: 44100, 9: 48000, 10: 96000}


def stream_seconds(path):
    """The length in seconds of each sound in a bank's sample data (sound number 1 first), or None."""
    try:
        d = Path(path).read_bytes()
    except OSError:
        return None
    out = []
    for p, i, n, _ in chunks(d):
        if p[-1] != "SND ":
            continue
        o = d.find(b"FSB5", i + 8, i + 8 + min(n, 4096))
        if o < 0:
            return None
        try:
            version, count = struct.unpack_from("<II", d, o + 4)
            h = o + (0x3C if version == 1 else 0x40)
            for _ in range(count):
                mode = struct.unpack_from("<Q", d, h)[0]
                h += 8
                rate = FSB_RATES.get((mode >> 1) & 0xF, 48000)
                more = mode & 1
                while more:
                    c = struct.unpack_from("<I", d, h)[0]
                    more, size, kind = c & 1, (c >> 1) & 0xFFFFFF, c >> 25
                    if kind == 2:  # the sample rate, when it isn't one of the usual ones
                        rate = struct.unpack_from("<I", d, h + 4)[0] or rate
                    h += 4 + size
                out.append((mode >> 34) / rate)
        except struct.error:
            return None
    return out
