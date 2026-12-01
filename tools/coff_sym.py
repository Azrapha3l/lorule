#!/usr/bin/env python3
"""Symbol-table edits for i386 COFF objects that llvm-objcopy's COFF backend refuses.

LLVM-MinGW's llvm-objcopy supports --redefine-sym / --remove-section on COFF but rejects
--localize-symbol, --weaken-symbol, --add-symbol and --globalize-symbol (ConfigManager.cpp,
getCOFFConfig). tools/build_decomp.py --arch windows needs all of them to give the COFF objects
the same link picture as the ELF ones (one exported, overridable func_<ADDR> / data_<ADDR> per
definition, every other global private to its object). This module does them directly:

  rename(i, name)        change a symbol's name (string table grows as needed)
  localize(i)            EXTERNAL -> STATIC (COMDAT leaders get a unique name instead)
  globalize(i)           STATIC -> EXTERNAL
  add_weak(name, i, redirect)
                         append a weak external `name` whose default is symbol i (which must be
                         an EXTERNAL definition with a unique name); with redirect, every
                         relocation in the object that referenced symbol i now references the
                         weak external, so a strong definition elsewhere wins for those too
                         (the ELF --weaken-symbol semantics)
  add_extern(name, sec, value)
                         append an EXTERNAL definition at section:value (ELF --add-symbol)
  drop_sections(pred)    mark sections IMAGE_SCN_LNK_REMOVE (the linker discards them)

Symbols are only appended, never inserted or removed, so existing relocation indices stay valid.
The symbol and string tables are rewritten at the end of the file (where LLVM writes them).
"""
import struct

SYM = struct.Struct("<8sIhHBB")      # Name, Value, SectionNumber, Type, StorageClass, NumberOfAuxSymbols
SEC = struct.Struct("<8sIIIIIIHHI")  # Name, VSize, VAddr, SizeOfRawData, PtrRaw, PtrReloc, PtrLine, NReloc, NLine, Flags
REL = struct.Struct("<IIH")          # VirtualAddress, SymbolTableIndex, Type
EXTERNAL, STATIC, WEAK_EXTERNAL = 2, 3, 105
SCN_CNT_CODE, SCN_LNK_COMDAT, SCN_LNK_REMOVE, SCN_NRELOC_OVFL, SCN_MEM_EXECUTE = \
    0x20, 0x1000, 0x800, 0x01000000, 0x20000000
WEAK_SEARCH_ALIAS = 3                # what LLVM emits for MinGW weak definitions


class Coff:
    def __init__(self, path):
        self.path = path
        self.data = bytearray(open(path, "rb").read())
        (self.machine, nsec, _, self.symptr, self.nsym, opt, _) = struct.unpack_from("<HHIIIHH", self.data, 0)
        if self.machine != 0x14C:
            raise ValueError("%s: not an i386 COFF object (machine %#x)" % (path, self.machine))
        self.secs = []
        for k in range(nsec):
            off = 20 + opt + 40 * k
            f = list(SEC.unpack_from(self.data, off))
            self.secs.append({"off": off, "raw": f, "name": None})
        strtab_off = self.symptr + 18 * self.nsym
        size = struct.unpack_from("<I", self.data, strtab_off)[0]
        self.strtab = bytearray(self.data[strtab_off:strtab_off + size])
        if strtab_off + size != len(self.data):
            raise ValueError("%s: symbol/string table is not at the end of the file" % path)
        self.syms = []    # [name, value, secnum, type, class, naux, aux_bytes]
        i = 0
        while i < self.nsym:
            off = self.symptr + 18 * i
            raw_name, value, secnum, typ, cls, naux = SYM.unpack_from(self.data, off)
            aux = bytes(self.data[off + 18:off + 18 + 18 * naux])
            self.syms.append([self._name(raw_name), value, secnum, typ, cls, naux, aux])
            for _ in range(naux):
                self.syms.append(None)   # aux slot: keeps list index == symbol table index
            i += 1 + naux
        for s in self.secs:
            raw = s["raw"][0]
            if raw.startswith(b"/"):
                s["name"] = self._str(int(raw[1:].rstrip(b"\0")))
            else:
                s["name"] = raw.rstrip(b"\0").decode("latin-1")
        self.comdat_sel = {}   # section number -> COMDAT selection (from the section symbol's aux)
        for s in self.symbols():
            i, (name, value, secnum, typ, cls, naux, aux) = s
            if cls == STATIC and naux == 1 and secnum > 0 and value == 0 and \
                    self.secs[secnum - 1]["raw"][9] & SCN_LNK_COMDAT and name == self.secs[secnum - 1]["name"]:
                self.comdat_sel.setdefault(secnum, aux[14])

    # ------------------------------------------------------------------ reading
    def _str(self, off):
        end = self.strtab.index(b"\0", off)
        return self.strtab[off:end].decode("latin-1")

    def _name(self, raw):
        if raw[:4] == b"\0\0\0\0":
            return self._str(struct.unpack_from("<I", raw, 4)[0])
        return raw.rstrip(b"\0").decode("latin-1")

    def symbols(self):
        """(index, record) of every real (non-aux) symbol."""
        return [(i, s) for i, s in enumerate(self.syms) if s is not None]

    def is_code(self, secnum):
        return secnum > 0 and bool(self.secs[secnum - 1]["raw"][9] & (SCN_CNT_CODE | SCN_MEM_EXECUTE))

    def section_name(self, secnum):
        return self.secs[secnum - 1]["name"] if secnum > 0 else None

    def relocs(self):
        """(section number, file offset of the entry, symbol index) of every relocation."""
        out = []
        for k, s in enumerate(self.secs):
            ptr, n, flags = s["raw"][5], s["raw"][7], s["raw"][9]
            if not n:
                continue
            first = 0
            if flags & SCN_NRELOC_OVFL:
                n = struct.unpack_from("<I", self.data, ptr)[0]
                first = 1
            for j in range(first, n):
                off = ptr + 10 * j
                out.append((k + 1, off, struct.unpack_from("<I", self.data, off + 4)[0]))
        return out

    def externals(self):
        """name -> (index, kind) of the object's external symbols. kind: 'T' code definition,
        'D' data definition, 'W' weak external, 'U' undefined."""
        out = {}
        for i, (name, value, secnum, typ, cls, naux, aux) in self.symbols():
            if cls == WEAK_EXTERNAL:
                out[name] = (i, "W")
            elif cls == EXTERNAL:
                if secnum > 0:
                    out[name] = (i, "T" if self.is_code(secnum) else "D")
                elif secnum == 0 and value == 0:
                    out[name] = (i, "U")
                elif secnum == 0:
                    out[name] = (i, "D")   # common symbol
                elif secnum == -1:
                    out[name] = (i, "A")
        return out

    # ------------------------------------------------------------------ editing
    def rename(self, i, name):
        self.syms[i][0] = name

    def localize(self, i, unique_tag):
        s = self.syms[i]
        if s[2] > 0 and s[2] in self.comdat_sel:
            # a COMDAT leader: the section is identified by this name, keep it EXTERNAL but private
            s[0] = "%s.albw_local.%s" % (s[0], unique_tag)
        else:
            s[4] = STATIC

    def globalize(self, i):
        self.syms[i][4] = EXTERNAL

    def _append(self, rec):
        self.syms.append(rec)
        return len(self.syms) - 1

    def add_extern(self, name, secnum, value, code=True):
        return self._append([name, value, secnum, 0x20 if code else 0, EXTERNAL, 0, b""])

    def add_weak(self, name, default_index, redirect=False):
        aux = struct.pack("<II10x", default_index, WEAK_SEARCH_ALIAS)
        w = self._append([name, 0, 0, 0, WEAK_EXTERNAL, 1, aux])
        self.syms.append(None)
        if redirect:
            for _, off, idx in self.relocs():
                if idx == default_index:
                    struct.pack_into("<I", self.data, off + 4, w)
        return w

    def drop_sections(self, pred):
        n = 0
        for s in self.secs:
            if pred(s["name"]):
                s["raw"][9] |= SCN_LNK_REMOVE
                struct.pack_into("<I", self.data, s["off"] + 36, s["raw"][9])
                n += 1
        return n

    # ------------------------------------------------------------------ writing
    def write(self, path):
        strtab = bytearray(b"\0\0\0\0")
        cache = {}
        # section names that live in the string table keep working: re-add them first
        for s in self.secs:
            raw = s["raw"][0]
            if raw.startswith(b"/"):
                off = len(strtab)
                strtab += s["name"].encode("latin-1") + b"\0"
                cache[s["name"]] = off
                nm = ("/%d" % off).encode().ljust(8, b"\0")
                struct.pack_into("<8s", self.data, s["off"], nm)
        symtab = bytearray()
        for s in self.syms:
            if s is None:
                continue
            name, value, secnum, typ, cls, naux, aux = s
            b = name.encode("latin-1")
            if len(b) <= 8:
                raw = b.ljust(8, b"\0")
            else:
                if name not in cache:
                    cache[name] = len(strtab)
                    strtab += b + b"\0"
                raw = struct.pack("<II", 0, cache[name])
            symtab += SYM.pack(raw, value, secnum, typ, cls, naux) + aux
        nsym = len(symtab) // 18
        struct.pack_into("<I", strtab, 0, len(strtab))
        struct.pack_into("<I", self.data, 12, nsym)
        out = bytes(self.data[:self.symptr]) + bytes(symtab) + bytes(strtab)
        with open(path, "wb") as fh:
            fh.write(out)
