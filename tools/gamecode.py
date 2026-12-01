"""Region-aware helpers for the EU/USA game-code inputs used by the build."""
import bisect
import functools
import json
import os
import re


ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def build_region(default="eu"):
    """The build's region is explicit in the environment or saved by extract_code.py."""
    region = os.environ.get("ALBW_CODE_REGION")
    if not region:
        marker = os.path.join(ROOT, "build", "rom", "region")
        try:
            region = open(marker, encoding="ascii").read().strip().lower()
        except OSError:
            code_bin = os.path.basename(os.environ.get("ALBW_CODE_BIN", "")).lower()
            region = "usa" if code_bin.startswith("usa_") else "eu" if code_bin.startswith("eu_") else default
    if region not in ("eu", "usa"):
        raise ValueError("ALBW_CODE_REGION must be 'eu' or 'usa' (got %r)" % region)
    return region


def function_symbols(region, decomp, map_path=None):
    """Map code addresses to the canonical USA function names used by this port."""
    extra_path = os.path.join(ROOT, "native", "extra_functions.json")
    extra = json.load(open(extra_path)) if os.path.isfile(extra_path) else {}
    if region == "eu":
        map_path = map_path or os.path.join(decomp, "eu_usa_map.json")
        emap = json.load(open(map_path))
        fn_of = {int(v["eu"], 16): "func_" + usa for usa, v in emap.items()}
        fn_of.update({int(eu, 16): "func_" + usa for usa, eu in extra.items()})
        return fn_of

    starts = _job_starts(os.path.abspath(decomp))
    fn_of = {addr: "func_%08X" % addr for addr in starts}
    fn_of.update({int(usa, 16): "func_" + usa for usa in extra})
    # pointers to the real USA start of a misplaced Ghidra-derived function (usa_start_fixes)
    for real, (_eu, guess) in usa_start_fixes(os.path.abspath(decomp)).items():
        fn_of.setdefault(real, "func_%08X" % guess)
    return fn_of


@functools.lru_cache(maxsize=4)
def _job_starts(decomp):
    jobs_path = os.path.join(decomp, "jobs.json")
    if os.path.isfile(jobs_path):
        jobs = json.load(open(jobs_path))
        starts = set()
        for path, addrs in jobs:
            if not addrs:
                match = re.search(r"func_([0-9A-Fa-f]{8})", path)
                addrs = [match.group(1)] if match else []
            starts.update(int(addr, 16) if isinstance(addr, str) else addr for addr in addrs)
        return frozenset(starts)
    funcs_path = os.path.join(decomp, "funcs.json")
    if not os.path.isfile(funcs_path):
        raise ValueError("USA code needs the function starts in %s/jobs.json" % decomp)
    return frozenset(json.load(open(funcs_path))["starts"])


def _usa_code():
    """The USA .code image (tools/extract_code.py), or None."""
    path = os.environ.get("ALBW_CODE_BIN") or os.path.join(ROOT, "build", "rom", "usa_code.bin")
    if not os.path.basename(path).lower().startswith("usa") or not os.path.isfile(path):
        return None
    return open(path, "rb").read()


_POOL_LABEL = re.compile(r"\b(?:[a-z]*Ram|DAT_|PTR_)([0-9a-f]{8})\b")
_HEADER = re.compile(r"// USA ([0-9A-F]{8}) <- EU ([0-9A-F]{8}) \(Ghidra, function missing from the decomp table\)")
_TEXT, _TEXT_END, _DATA_LO, _DATA_HI = 0x100000, 0x693000, 0x693000, 0x7AFE34


@functools.lru_cache(maxsize=4)
def usa_start_fixes(decomp):
    """Ghidra-derived functions "missing from the decomp table" got their USA address from the
    EU address plus a neighbouring delta. Where the USA build moved them further (USA 00300BE4 is
    EU 003007AC, named func_003007D0; USA 00300548 is EU 00300514, func_00300538), pointers in the
    USA data name an address no function has, and the body's literal pool is read from the wrong
    place. With the USA code at hand, the real start is the one candidate near the guess where every
    EU pool label of the body lands on a plausible pool word (a game-data pointer, a known function,
    a small constant or a float) and at least one is a pointer. {usa real start: (eu start, guess)}"""
    code = _usa_code()
    src = os.path.join(decomp, "src", "ghidra_fallback")
    if code is None or not os.path.isdir(src):
        return {}
    rd = lambda a: int.from_bytes(code[a - _TEXT:a - _TEXT + 4], "little")
    known = _job_starts(decomp)

    def kind(w):
        if _DATA_LO <= w < _DATA_HI or w in known:
            return 2
        if _arm_insn(w):
            return 0
        top = w >> 24
        if top == 0 or top in (0x3C, 0x3D, 0x3E, 0x3F, 0x40, 0x41, 0x42, 0x43, 0x44, 0x45, 0x46, 0x47,
                                  0xBC, 0xBD, 0xBE, 0xBF, 0xC0, 0xC1, 0xC2, 0xC3, 0xC4, 0xC5, 0xC6, 0xC7):
            return 1
        return 0

    def score(start, eu, labels, lenient=False):
        """number of pointer-looking pool words, -1 when one is implausible (lenient: only an
        ARM instruction is implausible; pools also hold arbitrary constants such as hashes)"""
        total = 0
        for l in labels:
            a = start + l - eu
            if not (_TEXT <= a < _TEXT_END):
                return -1
            w = rd(a)
            k = kind(w)
            if not k and (not lenient or _arm_insn(w)):
                return -1
            total += k == 2
        return total if total else -1

    found = []
    eu_starts = set()
    map_path = os.path.join(decomp, "eu_usa_map.json")
    if os.path.isfile(map_path):
        eu_starts = {int(v["eu"], 16) for v in json.load(open(map_path)).values()}
    for base, _, files in os.walk(src):
        for f in files:
            if not f.endswith(".c"):
                continue
            text = open(os.path.join(base, f), errors="replace").read()
            m = re.search(r"// USA ([0-9A-F]{8}) <- EU ([0-9A-F]{8}) \(([^)]*)\)", text[:4000])
            if not m:
                continue
            eu_starts.add(int(m.group(2), 16))
            if _HEADER.search(m.group(0)):
                found.append((int(m.group(1), 16), int(m.group(2), 16), text))
    eu_starts = sorted(eu_starts)
    fixes = {}
    for guess, eu, text in found:
            if guess % 4 or eu % 4:
                continue   # Thumb code: not checked this way
            # the body's own pool: labels up to the next known EU function start
            k = bisect.bisect_right(eu_starts, eu)
            eu_end = eu_starts[k] if k < len(eu_starts) else eu + 0x4000
            labels = sorted(l for l in {int(x, 16) for x in _POOL_LABEL.findall(text)} if eu <= l < eu_end)
            # the guess stands when its pool reads look right, unless its first word is plainly
            # not code (00167E44: 0xFFFFFFFF; a shift of 4 still reads neighbouring pool words).
            # Thumb functions start with words that are not ARM instructions: not a reason.
            w0 = rd(guess)
            not_code = w0 in (0, 0xFFFFFFFF) or _DATA_LO <= w0 < _DATA_HI
            # unshifted Thumb code (the C library at the start of .text) is in its place
            thumb = (w0 & 0xFF00) == 0xB500 or (w0 >> 24) == 0xB5
            if not labels or (thumb and guess == eu) or (not not_code and score(guess, eu, labels) >= 0):
                continue
            # candidates: ARM push prologues (the functions this applies to are ARM; the vtable and
            # pool pointers that need them point at such starts), best pool score, then nearest
            cands = sorted(((score(c, eu, labels, not_code), -abs(c - guess)), c)
                           for c in range(max(_TEXT, guess - 0x500), min(_TEXT_END, guess + 0x500), 4)
                           if (rd(c) & 0xFFFF0000) == 0xE92D0000)
            cands = [(k, c) for k, c in cands if k[0] >= 0]
            if cands:
                fixes[cands[-1][1]] = (eu, guess)
    return fixes


@functools.lru_cache(maxsize=4)
def _eu_usa_starts(map_path):
    emap = json.load(open(map_path))
    pairs = {int(v["eu"], 16): int(usa, 16) for usa, v in emap.items()}
    # + the corrected starts of misplaced Ghidra-derived functions: their pool labels follow them
    for real, (eu, _guess) in usa_start_fixes(os.path.dirname(map_path)).items():
        pairs.setdefault(eu, real)
    starts = tuple(sorted(pairs.items()))
    return tuple(item[0] for item in starts), starts


def _arm_insn(w):
    """An ARM instruction word (condition AL, data-processing / load-store / branch class):
    never what a literal-pool word holds (data addresses, constants, floats)."""
    return (w >> 28) == 0xE and ((w >> 25) & 7) in (0, 1, 2, 4, 5)


def eu_code_address_to_usa(addr, map_path, rd=None, eu_labels=None):
    """Translate an EU Ghidra label inside .text to its USA location.

    The snapshot's Ghidra literals retain EU addresses, while the USA .code image can move
    functions. The shared map gives corresponding function starts; a literal within a function
    follows that function's start delta. Refuse gaps that would cross the next mapped function.

    rd (reads a USA code word): for a function whose size differs between the builds (edited,
    map "SIZE-DIFFERS"), armcc's literal pool sits at the function's END, so the start delta
    lands on instructions (00297C44, EU 0x118 / USA 0x1E4 bytes: its SafeString vtable word read
    an ARM `str` and the first string copy jumped through it). There, the end delta is used when
    it reaches a word that is not an instruction and the start delta does not. When strings
    follow the pool and their length differs too (00297AD8: the EU build lists more languages),
    the function's lowest EU label (eu_labels: every EU .text label the sources use, sorted) is
    aligned with the start of the USA function's trailing data block.
    """
    eu_starts, starts = _eu_usa_starts(os.path.abspath(map_path))
    i = bisect.bisect_right(eu_starts, addr) - 1
    if i < 0:
        raise ValueError("EU code address %08X precedes the first mapped function" % addr)
    eu_start, usa_start = starts[i]
    usa_addr = usa_start + addr - eu_start
    if i + 1 < len(starts):
        eu_next, usa_next = starts[i + 1]
        crossed = (usa_start <= usa_next and usa_addr >= usa_next) or (usa_start > usa_next and usa_addr < usa_next)
        if crossed:
            # If the previous function shrank/grew between the builds, an EU literal in the gap
            # maps from the next function's displacement. Keep it in the address interval bounded
            # by the adjacent mapped starts; otherwise this address needs a reviewed map fix.
            rebased = usa_next + addr - eu_next
            lo, hi = sorted((usa_start, usa_next))
            if not lo <= rebased < hi:
                raise ValueError("EU code address %08X falls outside adjacent USA function starts" % addr)
            usa_addr = rebased
        if rd is not None and eu_next - eu_start != usa_next - usa_start and usa_start < usa_next:
            from_end = usa_next - (eu_next - addr)
            if _arm_insn(rd(usa_addr)):
                if usa_start <= from_end < usa_next and not _arm_insn(rd(from_end)):
                    usa_addr = from_end
                elif eu_labels:
                    k = bisect.bisect_left(eu_labels, eu_start)
                    first = eu_labels[k] if k < len(eu_labels) and eu_labels[k] < eu_next else None
                    tail = usa_next
                    while tail - 4 > usa_start and not _arm_insn(rd(tail - 4)):
                        tail -= 4
                    cand = tail + addr - first if first is not None else -1
                    if tail <= cand < usa_next and not _arm_insn(rd(cand)):
                        usa_addr = cand
    return usa_addr
