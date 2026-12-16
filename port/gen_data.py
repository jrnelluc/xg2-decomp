"""port/gen_data.py: lay out the game's global data for the PC port (docs/PLAN.md Phase 4, data).

No game data goes into the build: players supply their own ROM, and the executable fills the data in from
it at start-up (port/src/romdata.cpp). This script only describes WHERE each value goes and HOW to convert it,
from the decomp's knowledge (the C declarations and the memory map); it never reads the ROM.

On the N64 every global the game C refers to as D_XXXXXXXX lives at a fixed address in one memory image:
initialised data in the decompressed code blocks and the boot stub, zeroed data in the BSS
(0x8016C2C4-0x8018F718). The C relies on that layout: it walks from one global into the next, indexes past a
declared size and reaches one global through another's address. So:
- port/gen/data64.asm: one contiguous zero-filled MASM blob per region, N64 order, with a public label at every
  referenced address (stored pointers are 4 bytes, P32, so the layout is the N64's);
- port/gen/data_recipe.c: the fill recipe, runs of (PC location, N64 address, kind, count). Kinds: 1/2/4/8-byte
  numbers (byte-swapped per element; floats by bit pattern), pointers (widened, relocated to the label or
  function they point at), raw bytes. Plus the label and function tables the relocation uses.
Element types come from the C declarations (and casts, and struct typedefs); what could not be typed is
listed in docs/PORT_DATA.md. Run from the repo root (port/build.bat does)."""
import collections
import os
import re
import struct
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
os.chdir(ROOT)
_gs = open("port/gen_sources.py").read().split("os.makedirs")[0]
# (one namespace, as when the file runs by itself: with separate globals and locals, Python before 3.12 cannot see
# its top-level names from inside its comprehensions; the Linux release is built with Ubuntu 22.04's Python 3.10)
g = {"__file__": os.path.join(ROOT, "port", "gen_sources.py")}
exec(compile(_gs, "port/gen_sources.py", "exec"), g)
files = g["src"] + g["drafts"]

PRIM = {"s8": 1, "u8": 1, "char": 1, "s16": 2, "u16": 2, "short": 2, "s32": 4, "u32": 4, "int": 4, "long": 4,
        "f32": 4, "float": 4, "f64": 8, "double": 8, "s64": 8, "u64": 8, "OSPri": 4, "OSId": 4, "OSTime": 8,
        "u8_t": 1}
QUAL = r"(?:const|volatile|unsigned|signed|static|extern|struct|register)"
# initialised regions of the N64 image (start, end): the boot stub (ROM 0x1000) and the four code blocks
# (docs/NOTES.md "Memory layout"); romdata.cpp has the same table
REGIONS = [(0x8004B400, 0x8004BA20), (0x8004BA20, 0x8004BA20 + 305952), (0x80096540, 0x80096540 + 127104),
           (0x800B55C0, 0x800B55C0 + 202876), (0x800E6E40, 0x800E6E40 + 545668)]
BSS = (0x8016C2C4, 0x8018F718)
# the rest of the 8 MB RAM, zeroed, so the game's heap and buffers (e.g. its pool D_801A3000-D_803DA400)
# keep their exact sizes and distances
ZERO = [BSS, (0x80000000, 0x8004B400), (0x8018F718, 0x80800000)]


def strip_comments(s):
    s = re.sub(r"/\*.*?\*/", " ", s, flags=re.S)
    s = re.sub(r"//[^\n]*", " ", s)
    # P32 (the 64-bit build's 4-byte pointer mark, include/common.h): the layouts here are the N64's, pointers
    # always 4 bytes, so the mark changes nothing
    return re.sub(r"\bP32\b", " ", s)


def split_top(s, sep=","):
    out, depth, cur = [], 0, ""
    for ch in s:
        if ch in "([{":
            depth += 1
        elif ch in ")]}":
            depth -= 1
        if ch == sep and depth == 0:
            out.append(cur)
            cur = ""
        else:
            cur += ch
    out.append(cur)
    return out


DECL = re.compile(r"^\s*((?:\*\s*(?:const\s*)?)*)\s*(\(\s*\*\s*)?(D_[0-9A-Fa-f]{8}\w*)\s*(\))?\s*((?:\[[^\]]*\]\s*)*)"
                  r"(\([^)]*\))?\s*$")


class Layout:
    """A type's layout on both machines. leaves: (n64 offset, pc offset, kind 1/2/4/8/'ptr')."""

    def __init__(self, n64size, n64align, pcsize, pcalign, leaves, name=""):
        self.n64size, self.n64align, self.pcsize, self.pcalign = n64size, n64align, pcsize, pcalign
        self.leaves, self.name = tuple(leaves), name
        self.key = (n64size, pcsize, self.leaves)

    def __hash__(self):
        return hash(self.key)

    def __eq__(self, o):
        return isinstance(o, Layout) and self.key == o.key

    def __repr__(self):
        return "struct %s" % self.name


PC_PTR = 4  # stored pointers keep their N64 size in the 64-bit build too (P32, docs/PORT_64BIT.md)


def prim_layout(k):
    if k == "ptr":
        return Layout(4, 4, PC_PTR, PC_PTR, [(0, 0, "ptr")])
    return Layout(k, k, k, k, [(0, 0, k)])


def align(x, a):
    return (x + a - 1) // a * a


def eval_dim(e):
    e = e.strip()
    if not re.fullmatch(r"[0-9a-fA-FxX+\-*/() ]+", e):
        return None
    try:
        return int(eval(re.sub(r"\b0[xX]", "0x", e), {}, {}))
    except Exception:
        return None


FIELD_DECL = re.compile(r"^\s*((?:\*\s*(?:const\s*)?)*)\s*(\(\s*\*\s*)?(\w+)\s*(\))?\s*((?:\[[^\]]*\]\s*)*)(\([^)]*\))?\s*$")


class TypeEnv:
    """typedefs of one file (on top of the shared headers): name -> 1/2/4/8, 'ptr' or Layout."""

    def __init__(self, parent=None):
        self.t = dict(parent.t) if parent else {}
        self.tags = dict(parent.tags) if parent else {}

    def lookup(self, base, tag=False):
        if base in PRIM:
            return PRIM[base]
        return (self.tags if tag else self.t).get(base)

    def as_layout(self, k):
        return k if isinstance(k, Layout) else prim_layout(k)

    def struct_layout(self, body, union=False, name=""):
        n64off = pcoff = 0
        n64al = pcal = 1
        leaves = []
        first = None
        for st in split_top(body, ";"):
            if not st.strip():
                continue
            if ":" in st:  # bitfield
                return None
            m = re.match(r"^\s*(?:%s\s+)*(struct|union)\s*(\w*)\s*\{" % QUAL.replace("|struct", ""), st)
            if m:
                depth, i = 1, m.end()
                while depth and i < len(st):
                    depth += {"{": 1, "}": -1}.get(st[i], 0)
                    i += 1
                inner = self.struct_layout(st[m.end():i - 1], m.group(1) == "union", m.group(2))
                if inner is None:
                    return None
                if m.group(2):
                    self.tags[m.group(2)] = inner
                base_k, rest = inner, st[i:]
            else:
                m = re.match(r"^\s*((?:(?:const|volatile|unsigned|signed|register)\s+)*)(struct\s+|union\s+)?(\w+)\s*(.*)$",
                             st, re.S)
                if not m:
                    return None
                base_k = self.lookup(m.group(3), tag=bool(m.group(2)))
                if base_k is None and m.group(1).strip() in ("unsigned", "signed"):
                    base_k = 4  # "unsigned x"
                    rest = m.group(3) + " " + m.group(4)
                else:
                    rest = m.group(4)
            if not rest.strip():
                continue
            for d in split_top(rest):
                dm = FIELD_DECL.match(d)
                if not dm:
                    return None
                if dm.group(1) or dm.group(2):
                    lay = prim_layout("ptr")
                    dims = dm.group(5) if not dm.group(2) else re.sub(r".*\)", "", d) and dm.group(5)
                elif not (isinstance(base_k, (int, Layout)) or base_k == "ptr"):
                    return None
                else:
                    lay, dims = self.as_layout(base_k), dm.group(5)
                n = 1
                for e in re.findall(r"\[([^\]]*)\]", dims or ""):
                    v = eval_dim(e)
                    if v is None:
                        return None
                    n *= v
                if union:
                    if first is None:
                        first = lay if n == 1 else None
                        leaves = [(i * lay.n64size + a, i * lay.pcsize + b, k)
                                  for i in range(n) for a, b, k in lay.leaves]
                    n64off = max(n64off, lay.n64size * n)
                    pcoff = max(pcoff, lay.pcsize * n)
                else:
                    n64off, pcoff = align(n64off, lay.n64align), align(pcoff, lay.pcalign)
                    for i in range(n):
                        leaves += [(n64off + i * lay.n64size + a, pcoff + i * lay.pcsize + b, k)
                                   for a, b, k in lay.leaves]
                    n64off += lay.n64size * n
                    pcoff += lay.pcsize * n
                n64al, pcal = max(n64al, lay.n64align), max(pcal, lay.pcalign)
        if n64off == 0:
            return None
        return Layout(align(n64off, n64al), n64al, align(pcoff, pcal), pcal, leaves, name)

    def parse(self, s):
        """read the typedefs (and tagged structs) of source text s, in order."""
        pos = 0
        pat = re.compile(r"\b(typedef\s+)?(?:(?:const|volatile)\s+)*(struct|union)\s*(\w*)\s*\{|"
                         r"typedef\s+((?:%s\s+)*)(\w+)\s+([^;{}]*);" % QUAL)
        while True:
            m = pat.search(s, pos)
            if not m:
                return
            if m.group(2):  # struct/union body
                depth, i = 1, m.end()
                while depth and i < len(s):
                    depth += {"{": 1, "}": -1}.get(s[i], 0)
                    i += 1
                lay = self.struct_layout(s[m.end():i - 1], m.group(2) == "union", m.group(3))
                if m.group(3) and lay is not None:
                    self.tags[m.group(3)] = lay
                e = s.find(";", i)
                if m.group(1) and e >= 0:
                    for d in split_top(s[i:e]):
                        dm = FIELD_DECL.match(d)
                        if dm:
                            self.t[dm.group(3)] = "ptr" if dm.group(1) else (lay if lay is not None else "opaque")
                pos = max(i, m.end())
            else:
                base = m.group(5)
                k = self.lookup(base)
                for d in split_top(m.group(6)):
                    dm = FIELD_DECL.match(d)
                    if not dm:
                        continue
                    if dm.group(1) or dm.group(2):
                        self.t[dm.group(3)] = "ptr"
                    elif k is not None and not dm.group(5):
                        self.t[dm.group(3)] = k
                    elif k is not None and dm.group(5):
                        n = 1
                        for e in re.findall(r"\[([^\]]*)\]", dm.group(5)):
                            v = eval_dim(e)
                            n = n * v if v and n else 0
                        if n:
                            lay = self.as_layout(k)
                            self.t[dm.group(3)] = Layout(lay.n64size * n, lay.n64align, lay.pcsize * n, lay.pcalign,
                                                         [(i * lay.n64size + a, i * lay.pcsize + b, kk)
                                                          for i in range(n) for a, b, kk in lay.leaves], dm.group(3))
                pos = m.end()


def resolve(tdefs, t):
    """type name -> 1/2/4/8, 'ptr', a Layout, ('struct', name) when unknown, or None for void."""
    if t == "void":
        return None
    k = PRIM.get(t) or tdefs.get(t)
    if k is None or k == "opaque":
        return ("struct", t)
    if isinstance(k, Layout):
        sizes = {kk for _, _, kk in k.leaves}
        covered = sum(kk for _, _, kk in k.leaves if kk != "ptr")
        if len(sizes) == 1 and "ptr" not in sizes and covered == k.n64size:
            return next(iter(sizes))  # e.g. Vec3f: just f32s
    return k


BASE_ENV = TypeEnv()
for _h in ("include/common.h", "include/structs.h"):
    BASE_ENV.parse(strip_comments(open(_h, encoding="utf-8", errors="replace").read()))


scalars, arrays = set(), set()  # addresses declared as one value / as an array somewhere (scan_decls)
# the largest one-value declaration of each address, in N64 bytes: a struct whose fields are all one type resolves
# to that type's kind (Vec3f: 4), but the value is the whole struct (12 bytes). Sizing it by the kind converted only
# the first field: D_800E7F14 (s16[4], the rear rockets' weave phases) kept three halfwords in N64 byte order, so
# the second rocket flew on top of the first
scalar_bytes = collections.defaultdict(int)


def scan_overrides():
    """port/include/data_types.h: address -> (kind, element count or None)."""
    s = strip_comments(open("port/include/data_types.h", encoding="utf-8").read())
    env = TypeEnv(BASE_ENV)
    env.parse(s)
    out = {}
    for base, star, name, dim in re.findall(r"extern\s+(\w+)\s*(\**)\s*(D_[0-9A-F]{8})\s*(?:\[([^\]]*)\])?\s*;", s):
        k = "ptr" if star else resolve(env.t, base)
        # the declared size in BYTES (a struct of 4-byte fields resolves to kind 4, but each element is the
        # whole struct)
        t = env.t.get(base)
        elem = 4 if star else (t.n64size if isinstance(t, Layout) else PRIM.get(base, k if isinstance(k, int) else 1))
        out[int(name[2:], 16)] = (k, eval_dim(dim) * elem if dim else None)
    return out


def scan_decls():
    """address -> Counter of kinds: 1/2/4/8 (number element size), 'ptr' or a Layout; plus all names used."""
    kinds = collections.defaultdict(collections.Counter)
    names = collections.defaultdict(set)
    casts = collections.defaultdict(collections.Counter)
    for f in files:
        s = strip_comments(open(f, encoding="utf-8", errors="replace").read())
        env = TypeEnv(BASE_ENV)
        env.parse(s)
        tdefs = env.t
        for name in re.findall(r"\bD_([0-9A-Fa-f]{8}\w*)", s):
            names[int(name[:8], 16)].add("D_" + name)
        # casts: (T *)D_X, (T *)&D_X, *(T *)(D_X + n) ...: how a byte-declared global is really read
        for t, star, name in re.findall(r"\(\s*(?:%s\s+)*(\w+)\s*(\*+)\s*\)\s*\(?\s*&?\s*(D_[0-9A-Fa-f]{8})\b" % QUAL, s):
            k = "ptr" if len(star) > 1 else resolve(tdefs, t)
            if k is not None:
                casts[int(name[2:10], 16)][k] += 1
        for st in re.split(r"[;{}]", s):
            if "D_" not in st or "=" in st:
                continue
            m = re.match(r"^\s*((?:%s\s+)*)([A-Za-z_]\w*)\s+(.*)$" % QUAL, st, re.S)
            if not m:
                continue
            base, rest = m.group(2), m.group(3)
            if base in ("return", "if", "else", "while", "for", "do", "switch", "case", "goto", "sizeof"):
                continue
            bk = resolve(tdefs, base)
            for d in split_top(rest):
                dm = DECL.match(d)
                if not dm:
                    continue
                stars, fp, name = dm.group(1), dm.group(2), dm.group(3)
                a = int(name[2:10], 16)
                if stars or fp:
                    k = "ptr"
                elif bk is None:  # plain void (address-only use)
                    continue
                else:
                    k = bk
                kinds[a][k] += 1
                # declared as one value (no [..]) or as an array: a global only ever declared as one value is
                # converted as just that value; what follows it (unnamed data) is copied as it is
                (arrays if dm.group(5) else scalars).add(a)
                if not dm.group(5):
                    t = tdefs.get(base)
                    nb = (4 if k == "ptr" else t.n64size if isinstance(t, Layout) else PRIM.get(base)
                          or (k if isinstance(k, int) else k.n64size if isinstance(k, Layout) else 0))
                    scalar_bytes[a] = max(scalar_bytes[a], nb)
    return kinds, names, casts


FUNC_LIST = "port/functions.txt"


def func_starts():
    """every game function's address: from the disassembly's file names (asm/, made from the ROM, never
    published), kept in port/functions.txt (addresses only) so the port also builds from a source tree
    without asm/"""
    out = {}
    if os.path.isdir("asm/funcs"):
        for d in ("funcs", "overlay_0", "overlay_1", "overlay_2"):
            for f in os.listdir("asm/" + d):
                m = re.match(r"func_([0-9A-F]{8})\.s$", f)
                if m:
                    out[int(m.group(1), 16)] = "func_" + m.group(1)
        text = ("# every game function's address (port/gen_data.py writes it from asm/; the port builds from it "
                "when asm/ is absent)\n" + "".join("%08X\n" % a for a in sorted(out)))
        if not os.path.exists(FUNC_LIST) or open(FUNC_LIST, encoding="utf-8").read() != text:
            open(FUNC_LIST, "w", encoding="utf-8", newline="\n").write(text)
    else:
        for l in open(FUNC_LIST, encoding="utf-8"):
            if l.strip() and not l.startswith("#"):
                a = int(l.split()[0], 16)
                out[a] = "func_%08X" % a
    for l in open("docs/libultra_map.txt"):
        if l.strip() and not l.startswith("#"):
            p = l.split()
            out.setdefault(int(p[0], 16), "func_%08X" % int(p[0], 16))
    return out


def defined_funcs():
    """functions the PC executable has: game C (src/drafts) and the library stubs."""
    have = {os.path.basename(f)[:8].upper() for f in files}
    for l in open("port/gen/stubs_lib.c"):
        m = re.match(r"long long func_([0-9A-F]{8})\(", l)
        if m:
            have.add(m.group(1))
    return have


KIND_PTR, KIND_RAW = 9, 0


def gas_lines(asm):
    """data64.asm's MASM lines in GNU / Clang assembler syntax (port/gen/data64.S, Linux and macOS)."""
    out = [
        "#ifdef __APPLE__",
        "#define XG2_SYM(x) _##x",
        "#define XG2_SEC_xg2data .section __DATA,__xg2_data,zerofill",
        "#define XG2_SEC_xg2bss  .section __DATA,__xg2_bss,zerofill",
        "#else",
        "#define XG2_SYM(x) x",
        '#define XG2_SEC_xg2data .section .xg2data, "aw", @nobits',
        '#define XG2_SEC_xg2bss  .section .xg2bss, "aw", @nobits',
        "#endif",
    ]
    for line in asm:
        s = line.strip()
        m = re.match(r"(\w+) SEGMENT ALIGN\(4096\) PUBLIC '(\w+)'$", s)
        if m:
            out.append("    XG2_SEC_%s" % m.group(1).lower())
            continue
        if s == "ALIGN 4096":
            out.append("    .p2align 12")
            continue
        m = re.match(r"DB (\d+) DUP \((?:0|\?)\)$", s)
        if m:
            out.append("    .zero %s" % m.group(1))
            continue
        m = re.match(r"PUBLIC (\w+)$", s)
        if m:
            out.append("    .globl XG2_SYM(%s)" % m.group(1))
            continue
        m = re.match(r"(\w+) LABEL BYTE$", s)
        if m:
            out.append("XG2_SYM(%s):" % m.group(1))
            continue
        if re.match(r"\w+ ENDS$", s):
            continue
        m = re.match(r"(\w+) EQU 0([0-9A-F]+)h$", s)
        if m:
            out.append("    .set XG2_SYM(%s), 0x%s" % (m.group(1), m.group(2)))
            continue
        raise ValueError("data64.asm line with no GNU form: " + s)
    out.append("#ifndef __APPLE__")
    out.append('    .section .note.GNU-stack, "", @progbits')
    out.append("#endif")
    return out


def main():
    from bisect import bisect_right
    kinds, names, casts = scan_decls()
    only_scalar = scalars - arrays
    overrides = scan_overrides()
    fstart = func_starts()
    have_f = defined_funcs()
    report = collections.defaultdict(list)
    # a D_ name at a function's start is the function (e.g. a thread entry point): link it to the function
    aliases = sorted(a for a in names if a in fstart)
    for a in aliases:
        if fstart[a][5:] not in have_f:
            report["D_ name of a function the PC build lacks"].append("D_%08X" % a)
    refs = sorted(a for a in names if a not in fstart)

    def decide(a):
        if a in overrides:
            return overrides[a][0], None
        k, why = decide_decl(a)
        if k == 1 and casts.get(a):  # declared as bytes: the casts say what it really holds
            cs = set(casts[a]) - {1}
            if len(cs) == 1:
                c = next(iter(cs))
                return c, "struct with unknown layout (copied unconverted)" if isinstance(c, tuple) else None
            if len(cs) > 1:
                return k, "bytes read as several types: " + ", ".join(map(str, cs))
        return k, why

    def decide_decl(a):
        c = kinds.get(a)
        if not c:
            return None, "undeclared (copied unconverted)"
        ks = set(c)
        if len(ks) == 1:
            k = next(iter(ks))
            return k, None if not isinstance(k, tuple) else "struct with unknown layout (copied unconverted)"
        nums = {k for k in ks if isinstance(k, int)}
        if ks == nums:
            return c.most_common(1)[0][0], "declared with different widths " + "/".join(map(str, sorted(nums)))
        return c.most_common(1)[0][0], "declared with different types: " + ", ".join(str(x) for x in c)

    bounds = sorted(set(refs) | set(fstart))  # a global's extent ends at the next global or function
    asm, ops, labels = [], [], []  # labels: (n64, segment, pc offset, n64 step, pc step)
    stats = collections.Counter()

    def add_op(seg, pc, n64, kind, count):
        if ops:
            s, p, n, k, c = ops[-1]
            pcstep, n64step = {KIND_PTR: (PC_PTR, 4), KIND_RAW: (1, 1)}.get(kind, (kind, kind))
            if s == seg and k == kind and p + c * pcstep == pc and n + c * n64step == n64:
                ops[-1] = (s, p, n, k, c + count)
                return
        ops.append((seg, pc, n64, kind, count))

    def lay_out(seg, pc, a, nbytes, k):
        """record the fill ops for nbytes of N64 data at a; returns the PC size."""
        if k == "ptr":
            n = nbytes // 4
            add_op(seg, pc, a, KIND_PTR, n) if n else None
            if nbytes % 4:
                add_op(seg, pc + n * PC_PTR, a + n * 4, KIND_RAW, nbytes % 4)
            stats["pointers"] += nbytes
            return n * PC_PTR + nbytes % 4
        if isinstance(k, Layout):
            n = nbytes // k.n64size
            for e in range(n):
                for no, po, kk in k.leaves:
                    add_op(seg, pc + e * k.pcsize + po, a + e * k.n64size + no, KIND_PTR if kk == "ptr" else kk, 1)
            rest = nbytes % k.n64size
            if rest:
                add_op(seg, pc + n * k.pcsize, a + n * k.n64size, KIND_RAW, rest)
            stats["structs"] += nbytes
            return n * k.pcsize + rest
        if isinstance(k, int) and k > 1:
            n = nbytes // k
            add_op(seg, pc, a, k, n) if n else None
            if nbytes % k:
                add_op(seg, pc + n * k, a + n * k, KIND_RAW, nbytes % k)
            stats["numbers"] += nbytes
            return nbytes
        add_op(seg, pc, a, KIND_RAW if k != 1 else 1, nbytes)
        stats["bytes" if k == 1 else "unconverted"] += nbytes
        return nbytes

    def steps(k):
        if k == "ptr":
            return 4, PC_PTR
        if isinstance(k, Layout):
            return k.n64size, k.pcsize
        return 1, 1

    segs = []
    for start, end in REGIONS + ZERO:
        rr = [a for a in refs if start <= a < end]
        if not rr:
            continue
        seg = "xg2_seg_%08X" % start
        segs.append((seg, start))
        bss = (start, end) in ZERO
        # own page-aligned sections (the built-in ones are only 4-byte aligned), each region starting at its N64
        # address's place in a 4 KB page: the N64's alignment, which display lists and matrices rely on, and the
        # low 12 bits of every address the N64's (where the game computes with an address: tools/addrnum.py)
        segname = "XG2BSS" if bss else "XG2DATA"
        asm.append("%s SEGMENT ALIGN(4096) PUBLIC '%s'" % (segname, "BSS" if bss else "DATA"))
        asm.append("ALIGN 4096")
        # (BSS: reserved space, which the loader zeroes; DUP (0) there is initialized data, which MASM warns of)
        zero = "    DB %%d DUP (%s)" % ("?" if bss else "0")
        if start & 4095:
            asm.append(zero % (start & 4095))
        asm.append("PUBLIC %s" % seg)
        asm.append("%s LABEL BYTE" % seg)
        # every region mirrors its N64 RAM exactly (code areas become zero padding): the game reuses whole
        # regions, e.g. overlay 2's area as a heap of D_00085388 bytes
        pc = 0
        for i, a in enumerate(rr):
            if a - start > pc:
                asm.append(zero % (a - start - pc))
                pc = a - start
            elif a - start < pc:
                report["PC layout larger than the N64 extent (layout shifted)"].append("D_%08X" % a)
            if bss:
                nxt = rr[i + 1] if i + 1 < len(rr) else end
            else:
                j = bisect_right(bounds, a)
                nxt = min(bounds[j] if j < len(bounds) else end, end, a + 0x10000)
            k, why = decide(a)
            if why:
                report[why].append("D_%08X" % a)
            for n in sorted(names[a]):
                asm.append("PUBLIC %s" % n)
                asm.append("%s LABEL BYTE" % n)
            labels.append((a, seg, pc) + steps(k))
            if bss:
                size = nxt - a
                size = size // 4 * PC_PTR + size % 4 if k == "ptr" else (size // k.n64size * k.pcsize + size % k.n64size
                                                    if isinstance(k, Layout) else size)
                stats["zeroed"] += size
            else:
                n64 = nxt - a
                cnt = overrides.get(a, (None, None))[1]
                if cnt is None and a in only_scalar and a not in overrides and k is not None:
                    cnt = k.n64size if isinstance(k, Layout) else 4 if k == "ptr" else k if isinstance(k, int) else 1
                    cnt = max(cnt, scalar_bytes.get(a, 0))
                    stats["single values (rest of extent copied as is)"] += 1
                if cnt is not None:  # data_types.h gave a size (bytes): convert that much, copy the rest as it is
                    conv = min(n64, cnt)
                    size = lay_out(seg, pc, a, conv, k)
                    if n64 > conv:
                        size += lay_out(seg, pc + size, a + conv, n64 - conv, None)
                else:
                    size = lay_out(seg, pc, a, n64, k)
            asm.append(zero % size)
            pc += size
        if end - start > pc:
            asm.append(zero % (end - start - pc))
        asm.append(zero % 16)
        asm.append("%s ENDS" % segname)
    # names below RAM are linker numbers (sizes, ROM offsets) used through their address: absolute symbols
    for a in refs:
        if not any(s <= a < e for s, e in REGIONS + ZERO):
            for n in sorted(names[a]):
                asm.append("PUBLIC %s" % n)
                asm.append("%s EQU 0%Xh" % (n, a))
                report["linker numbers (absolute symbols)"].append(n)

    os.makedirs("port/gen", exist_ok=True)
    # for ml64 (docs/PORT_64BIT.md: stored pointers stay 4 bytes, so the layout is the N64's); ml64 has no
    # combine types: "SEGMENT ALIGN(4096) PUBLIC" becomes "SEGMENT ALIGN(4096)"
    with open("port/gen/data64.asm", "w", newline="\r\n") as o:
        o.write("; generated by port/gen_data.py: storage for the N64 globals (zeroed; filled from the ROM at "
                "start-up)\nOPTION CASEMAP:NONE\n"
                + "\n".join(asm).replace(" SEGMENT ALIGN(4096) PUBLIC ", " SEGMENT ALIGN(4096) ") + "\nEND\n")
    # the same for the Linux build, in GNU assembler syntax (all of it zeros: reserved space, which the loader
    # zeroes), and the function aliases as linker definitions (PROVIDE: only where nothing else defines the name,
    # as /alternatename does on Windows)
    with open("port/gen/data64.S", "w", newline="\n") as o:
        o.write("# generated by port/gen_data.py: storage for the N64 globals (zeroed; filled from the ROM at "
                "start-up); data64.asm in GNU / Mach-O syntax\n" + "\n".join(gas_lines(asm)) + "\n")
    with open("port/gen/data_alias.ld", "w", newline="\n") as o:
        o.write("/* generated by port/gen_data.py: game names for function addresses (the Linux build's linker) */\n")
        for a in aliases:
            for n in sorted(names[a]):
                o.write("PROVIDE(%s = %s);\n" % (n, fstart[a]))
    with open("port/gen/data_alias.macho", "w", newline="\n") as o:
        o.write("# generated by port/gen_data.py: game names for function addresses (macOS ld -alias_list)\n")
        for a in aliases:
            if fstart[a][5:] in have_f:
                for n in sorted(names[a]):
                    o.write("_%s _%s\n" % (fstart[a], n))
    funcs = sorted((a, n) for a, n in fstart.items() if n[5:] in have_f)
    with open("port/gen/data_recipe.c", "w", newline="\n") as o:
        o.write("/* generated by port/gen_data.py: how to fill the N64 globals from the player's ROM "
                "(port/src/romdata.cpp) */\n")
        o.write('#include "../src/romdata.h"\n')
        o.write("#ifdef _WIN32  /* (Linux: port/gen/data_alias.ld; macOS: port/gen/data_alias.macho) */\n")
        for a in aliases:
            for n in sorted(names[a]):
                o.write('#pragma comment(linker, "/alternatename:%s=%s")\n' % (n, fstart[a]))
        o.write("#endif\n")
        for seg, _ in segs:
            o.write("extern unsigned char %s[];\n" % seg)
        o.write("".join("extern void %s(void);\n" % n for _, n in funcs))
        o.write("const XG2DataOp xg2_data_ops[] = {\n")
        for s, p, n, k, c in ops:
            o.write("    {%s + %d, 0x%08X, %d, %d},\n" % (s, p, n, k, c))
        o.write("};\nconst unsigned xg2_data_op_count = %d;\n" % len(ops))
        o.write("const XG2DataLabel xg2_data_labels[] = {\n")
        for a, s, p, n64step, pcstep in labels:
            o.write("    {0x%08X, %s + %d, %d, %d},\n" % (a, s, p, n64step, pcstep))
        o.write("};\nconst unsigned xg2_data_label_count = %d;\n" % len(labels))
        o.write("const XG2DataSeg xg2_data_segs[] = {\n")
        for seg, start in segs:
            end = next(e for s, e in REGIONS + ZERO if s == start)
            o.write("    {0x%08X, 0x%08X, %s},\n" % (start, end, seg))
        o.write("};\nconst unsigned xg2_data_seg_count = %d;\n" % len(segs))
        o.write("const XG2DataFunc xg2_data_funcs[] = {\n")
        for a, n in funcs:
            o.write("    {0x%08X, (void *)%s},\n" % (a, n))
        o.write("};\nconst unsigned xg2_data_func_count = %d;\n" % len(funcs))
    with open("docs/PORT_DATA.md", "w", encoding="utf-8", newline="\n") as o:
        o.write("# PC port: global data status (generated by port/gen_data.py)\n\n")
        o.write("The executable fills these from the player's ROM at start-up; no game data is in the build.\n\n")
        o.write("N64 bytes by conversion: " + ", ".join("%s %d" % kv for kv in sorted(stats.items())) + ".\n\n")
        for why, lst in sorted(report.items(), key=lambda kv: -len(kv[1])):
            o.write("## %s (%d)\n\n%s\n\n" % (why, len(lst), " ".join(sorted(set(lst)))))
    print("data: %d globals, %d fill runs; %s" % (len(refs), len(ops),
                                                 ", ".join("%s %d" % kv for kv in sorted(stats.items()))))
    for why, lst in sorted(report.items(), key=lambda kv: -len(kv[1]))[:8]:
        print("  %-60s %d" % (why[:60], len(set(lst))))


if __name__ == "__main__":
    main()
