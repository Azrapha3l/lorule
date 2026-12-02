#!/usr/bin/env python3
"""ARM11 (ARMv6K, ARM state) -> C translator: the static recompiler's core (docs/RECOMPILER_DESIGN.md).

Phase 0 scope: integer ARM instructions armcc emits (data processing with every shifter form and
flag update, multiplies, all load/store forms, LDM/STM, B/BL/BX/BLX, CLZ, extend / reverse media
instructions, conditional execution). Not yet: VFP, Thumb, ldrex/strex, coprocessor, svc: a function
using them raises Unsupported (named address + instruction), never a silent guess.

Each guest function becomes `void f_XXXXXXXX(Ctx *c)` (recomp_rt.h): registers and flags are C
locals for the function's body, loaded from / stored to the Ctx at entry, calls and returns.
Literal-pool loads (`ldr rX, [pc, #n]`) are folded to the word in the code image. Guest addresses
are host addresses (identity mapping): memory access is a plain load / store.
"""
import struct

# Lines run on entry to a game function, for the platform layer (native/): which state the game is in.
ENTRY_HOOKS = {
    # the player update (this = Link): runs while the field runs, not while Gear / Items / Pause stop it
    # (platform.c: single-screen mode, ALBW_ROUTE)
    0x001EA96C: "{ extern void *albw_dbg_player; extern unsigned albw_player_updates; "
                 "albw_dbg_player = (void *)(uintptr_t)ctx->r[0]; albw_player_updates++; }",
}

# Lines run before one game instruction (the instruction still runs after them).
INSN_HOOKS = {
    # 00466004 (room / map load) inlines the inverse of GetPhysicalAddr (001139F8): a physical FCRAM /
    # VRAM address -> virtual by the 3DS ranges. Natively addresses are identity (sdk/gfx.c), so host
    # pointers fall outside the ranges and r8 stays 0; 00468030 then ORs a 0x8000-byte bitmap from
    # address 0 (crash entering the Eastern Palace). Store the pointer itself (r4) at +8.
    0x00466898: "r8 = r4;   /* identity physical -> virtual (INSN_HOOKS) */",
    # 001312BC builds the top screen's culling projection (what gets drawn): s0 = 1 / tan(half fovy)
    # at 001320F4, width scale s1 = s0 / (400/240) at 001320FC. Zoom out and widescreen open it the
    # same way as the drawn view (sdk/view_projection.c), so what enters the wider view is drawn.
    0x001320F8: "{ extern float albw_view_zoom(void); ctx->fp.f[0] /= albw_view_zoom(); }   /* zoom out */",
    0x00132100: "{ extern float albw_ws_factor(void); ctx->fp.f[1] /= albw_ws_factor(); }   /* widescreen */",
}

COND = ["z", "!z", "c", "!c", "n", "!n", "v", "!v", "(c && !z)", "(!c || z)", "(n == v)", "(n != v)",
        "(!z && n == v)", "(z || n != v)", None, None]


class Unsupported(Exception):
    pass


class Code:
    """The .code image (loaded at 0x00100000)."""
    def __init__(self, data, base=0x100000):
        self.data, self.base = data, base

    def word(self, a):
        if not (self.base <= a < self.base + len(self.data) - 3):
            raise Unsupported("address %08X outside the code image" % a)
        return struct.unpack_from("<I", self.data, a - self.base)[0]


def ror32(v, n):
    n &= 31
    return ((v >> n) | (v << (32 - n))) & 0xFFFFFFFF if n else v


def reg(r, pc_value):
    """C expression of register r read by the instruction at pc (r15 reads as pc+8)."""
    return "0x%08Xu" % pc_value if r == 15 else "r%d" % r


class Fn:
    """Translate one function: decode the reachable instructions in [start, end)."""
    def __init__(self, code, start, end, name=None):
        self.code, self.start, self.end = code, start, end
        self.name = name or "f_%08X" % start
        self.ins = {}        # addr -> list of C lines
        self.targets = set() # addresses that need a label
        self.calls = set()   # direct call targets
        self.pool = set()    # literal-pool words read (not code)
        self.table_words = set()   # switch-table words (code addresses inside the function)
        self.size = {}       # addr -> instruction size (4 ARM; 2 / 4 Thumb)
        self.thumb_calls = set()   # call / tail-call targets that are Thumb functions

    # ------------------------------------------------------------------ shifter operands
    def shift_imm(self, rm, typ, amt, pc, need_carry):
        """(value expr, carry expr or None) of `rm <typ> #amt` (immediate shift)."""
        v = reg(rm, pc + 8)
        if typ == 0:   # LSL
            if amt == 0:
                return v, "c"
            return "(%s << %d)" % (v, amt), "((%s >> %d) & 1)" % (v, 32 - amt)
        if typ == 1:   # LSR (#0 = #32)
            if amt == 0:
                return "0u", "(%s >> 31)" % v
            return "(%s >> %d)" % (v, amt), "((%s >> %d) & 1)" % (v, amt - 1)
        if typ == 2:   # ASR (#0 = #32)
            if amt == 0:
                return "(uint32_t)((int32_t)%s >> 31)" % v, "(%s >> 31)" % v
            return "(uint32_t)((int32_t)%s >> %d)" % (v, amt), "((%s >> %d) & 1)" % (v, amt - 1)
        if amt == 0:   # RRX
            return "((%s >> 1) | ((uint32_t)c << 31))" % v, "(%s & 1)" % v
        return "rt_ror(%s, %d)" % (v, amt), "((%s >> %d) & 1)" % (v, amt - 1)

    def shift_reg(self, rm, typ, rs, pc):
        """`rm <typ> rs` (register-specified shift): helpers in recomp_rt.h return the value and set *carry."""
        v, s = reg(rm, pc + 12), reg(rs, pc + 12)
        fn = ["rt_lsl_c", "rt_lsr_c", "rt_asr_c", "rt_ror_c"][typ]
        return "%s(%s, %s & 0xFF, &c)" % (fn, v, s)

    # ------------------------------------------------------------------ decode one instruction
    def translate_at(self, a):
        """C lines for the instruction at a, and the successor addresses inside the function."""
        w = self.code.word(a)
        cond = w >> 28
        if cond == 0xF:
            if (w & 0xFD70F000) == 0xF550F000:   # PLD
                return ["/* pld */"], [a + 4]
            if (w >> 25) == 0x7D:   # BLX #imm: call a Thumb function
                t = (a + 8 + (((w & 0xFFFFFF) ^ 0x800000) - 0x800000) * 4 + ((w >> 24) & 1) * 2) & 0xFFFFFFFF
                self.calls.add(t)   # Thumb function, named by its even address
                self.thumb_calls.add(t)
                return self.call_lines(a, "f_%08X(ctx)" % t), [a + 4]
            raise Unsupported("%08X: unconditional-space instruction %08X" % (a, w))
        body, succ, ends = self.decode(a, w)
        c = COND[cond]
        if cond == 0xE:
            return body, ([] if ends else [a + 4]) + succ
        lines = ["if (%s) {" % c] + ["  " + l for l in body] + ["}"]
        return lines, [a + 4] + succ

    def decode(self, a, w):
        """(lines, extra successors, falls_through_never)."""
        op = (w >> 25) & 7
        pc8 = a + 8
        if op in (0, 1):
            if op == 0 and (w & 0x0FC000F0) == 0x00000090:
                return self.mul(a, w), [], False
            if op == 0 and (w & 0x0F8000F0) == 0x00800090:
                return self.mull(a, w), [], False
            if op == 0 and (w & 0x90) == 0x90 and (w & 0x60):
                return self.ldst_extra(a, w)
            if op == 0 and (w & 0x0FFFFFF0) == 0x012FFF10:   # BX
                rm = w & 15
                if rm == 14:
                    return ["goto ret;"], [], True
                return ["ctx->r[15] = r%d; goto ret_indirect;" % rm], [], True
            if op == 0 and (w & 0x0FFFFFF0) == 0x012FFF30:   # BLX reg
                rm = w & 15
                return self.call_lines(a, "rt_call_indirect(ctx, r%d)" % rm, indirect=True), [], False
            if op == 0 and (w & 0x0FFF0FF0) == 0x016F0F10:   # CLZ
                return ["r%d = rt_clz(%s);" % ((w >> 12) & 15, reg(w & 15, pc8))], [], False
            if op == 1 and (w & 0x0FFFFF00) == 0x0320F000:   # NOP / hints
                return ["/* nop */"], [], False
            if op == 0:
                ex = self.exclusive(a, w)
                if ex:
                    return ex, [], False
                hm = self.half_mul(a, w)
                if hm:
                    return hm, [], False
            if (w & 0x0F900000) == 0x01000000:
                raise Unsupported("%08X: misc / status-register instruction %08X" % (a, w))
            return self.dp(a, w)
        if op in (2, 3):
            if op == 3 and (w & 0x10):
                return self.media(a, w), [], False
            return self.ldst(a, w)
        if op == 4:
            return self.ldm(a, w)
        if op == 5:
            t = (pc8 + (((w & 0xFFFFFF) ^ 0x800000) - 0x800000) * 4) & 0xFFFFFFFF
            if w & (1 << 24):   # BL
                self.calls.add(t)
                return self.call_lines(a, "f_%08X(ctx)" % t), [], False
            if self.start <= t < self.end:
                self.targets.add(t)
                return ["goto L_%08X;" % t], [t], True
            self.calls.add(t)   # tail branch into another function
            return self.flush() + ["ctx->tail = 1;", "f_%08X(ctx);" % t, "return;"], [], True
        return self.cop(a, w)

    # ------------------------------------------------------------------ VFPv2 / coprocessor
    @staticmethod
    def _sreg(v, bit):
        return (v << 1) | bit

    def cop(self, a, w):
        op = (w >> 24) & 0xF
        cp = (w >> 8) & 0xF
        if op == 0xF:
            return self.call_lines(a, "rt_svc(ctx, 0x%06Xu)" % (w & 0xFFFFFF))[1:], [], False
        if op == 0xE and (w & 0x10) and cp == 15:
            # mrc p15, 0, rT, c13, c0, 3: the thread pointer (TLS)
            if (w & 0x0FFF0FFF) == 0x0E1D0F70:
                return ["r%d = rt_tls(ctx);" % ((w >> 12) & 15)], [], False
            if (w & 0x0F1F0F10) == 0x0E070F10:   # mcr p15, 0, rX, c7, cM, op: cache / barrier
                return ["__sync_synchronize();   /* cp15 c7 maintenance / barrier */"], [], False
            raise Unsupported("%08X: cp15 access %08X" % (a, w))
        if cp not in (10, 11):
            raise Unsupported("%08X: coprocessor %d instruction %08X" % (a, cp, w))
        dbl = cp == 11
        if op in (0xC, 0xD):
            return self.vfp_ldst(a, w, dbl)
        if w & 0x10:
            return self.vfp_xfer(a, w, dbl)
        return self.vfp_dp(a, w, dbl), [], False

    def vfp_ldst(self, a, w, dbl):
        p, u, d, wb, l = (w >> 24) & 1, (w >> 23) & 1, (w >> 22) & 1, (w >> 21) & 1, (w >> 20) & 1
        rn, vd, imm = (w >> 16) & 15, (w >> 12) & 15, w & 0xFF
        if (w & 0x0FE00FD0) in (0x0C400B10, 0x0C400A10):   # vmov 2 cores <-> double / 2 singles
            rt, rt2, vm, m = vd, rn, w & 15, (w >> 5) & 1
            s0 = 2 * vm if dbl else self._sreg(vm, m)
            if l:
                return ["r%d = ctx->fp.u[%d]; r%d = ctx->fp.u[%d];" % (rt, s0, rt2, s0 + 1)], [], False
            return ["ctx->fp.u[%d] = r%d; ctx->fp.u[%d] = r%d;" % (s0, rt, s0 + 1, rt2)], [], False
        first = 2 * vd if dbl else self._sreg(vd, d)
        if dbl and d:
            raise Unsupported("%08X: d16-d31 (VFPv3) %08X" % (a, w))
        if p and not wb:   # VLDR / VSTR
            words = 2 if dbl else 1
            if rn == 15 and l:   # literal
                addr = (a + 8) + (imm * 4 if u else -imm * 4)
                vals = [self.code.word(addr + 4 * k) for k in range(words)]
                for k in range(words):
                    self.pool.add(addr + 4 * k)
                return ["ctx->fp.u[%d] = 0x%08Xu;" % (first + k, v) for k, v in enumerate(vals)], [], False
            ea = "%s %s %du" % (reg(rn, a + 8), "+" if u else "-", imm * 4)
            out = ["{ uint32_t ea = %s;" % ea]
            for k in range(words):
                out.append(("ctx->fp.u[%d] = RT_LD32(ea + %d);" if l else "RT_ST32(ea + %d, ctx->fp.u[%d]);")
                           % ((first + k, 4 * k) if l else (4 * k, first + k)))
            return out + ["}"], [], False
        # VLDM / VSTM (vpush = DB + writeback, vpop = IA + writeback)
        n = imm & ~1 if dbl else imm   # FLDMX / FSTMX: the odd extra word is not a register
        if not (u ^ p):
            raise Unsupported("%08X: VLDM/VSTM addressing mode %08X" % (a, w))
        out = ["{ uint32_t ea = r%d%s;" % (rn, "" if u else " - %du" % (imm * 4))]
        for k in range(n):
            out.append(("ctx->fp.u[%d] = RT_LD32(ea + %d);" if l else "RT_ST32(ea + %d, ctx->fp.u[%d]);")
                       % ((first + k, 4 * k) if l else (4 * k, first + k)))
        if wb:
            out.append("r%d %s= %du;" % (rn, "+" if u else "-", imm * 4))
        return out + ["}"], [], False

    def vfp_xfer(self, a, w, dbl):
        rt = (w >> 12) & 15
        if (w & 0x0FFF0FFF) == 0x0EF10A10:   # vmrs rT / APSR_nzcv, fpscr
            if rt == 15:
                return ["n = ctx->fpn; z = ctx->fpz; c = ctx->fpc; v = ctx->fpv;"], [], False
            return ["r%d = rt_fpscr_get(ctx);" % rt], [], False
        if (w & 0x0FFF0FFF) == 0x0EE10A10:   # vmsr fpscr, rT
            return ["rt_fpscr_set(ctx, r%d);" % rt], [], False
        if (w & 0x0FE00F7F) == 0x0E000A10:   # vmov core <-> single
            sn = self._sreg((w >> 16) & 15, (w >> 7) & 1)
            if w & (1 << 20):
                return ["r%d = ctx->fp.u[%d];" % (rt, sn)], [], False
            return ["ctx->fp.u[%d] = %s;" % (sn, reg(rt, a + 8))], [], False
        if (w & 0x0F900F1F) == 0x0E000B10:   # vmov.32 dN[x], rT
            dn, x = (w >> 16) & 15, (w >> 21) & 1
            return ["ctx->fp.u[%d] = %s;" % (2 * dn + x, reg(rt, a + 8))], [], False
        if (w & 0x0F900F1F) == 0x0E100B10:   # vmov.32 rT, dN[x]
            dn, x = (w >> 16) & 15, (w >> 21) & 1
            return ["r%d = ctx->fp.u[%d];" % (rt, 2 * dn + x)], [], False
        raise Unsupported("%08X: VFP transfer %08X" % (a, w))

    def vfp_dp(self, a, w, dbl):
        d, vn, vd, n_, m, vm = (w >> 22) & 1, (w >> 16) & 15, (w >> 12) & 15, (w >> 7) & 1, (w >> 5) & 1, w & 15
        p, q, r, s = (w >> 23) & 1, (w >> 21) & 1, (w >> 20) & 1, (w >> 6) & 1
        conv = (p and q and r) and vn in (7, 8, 12, 13)
        ext = p and q and r   # extension ops (vmov/vabs/vneg/vsqrt/vcmp/vcvt): bit 7 is an opcode bit, not N
        if dbl and not conv and (d or m or (n_ and not ext)):
            raise Unsupported("%08X: d16-d31 (VFPv3) %08X" % (a, w))
        R = (lambda v, b: "ctx->fp.d[%d]" % v) if dbl else (lambda v, b: "ctx->fp.f[%d]" % self._sreg(v, b))
        ty = "double" if dbl else "float"
        D, N, M = R(vd, d), R(vn, n_), R(vm, m)
        pqrs = (p << 3) | (q << 2) | (r << 1) | s
        if pqrs < 8 or pqrs == 8:
            e = {0: "%(d)s + (%(t)s)(%(n)s * %(m)s)", 1: "%(d)s - (%(t)s)(%(n)s * %(m)s)",
                 2: "-%(d)s + (%(t)s)(%(n)s * %(m)s)", 3: "-%(d)s - (%(t)s)(%(n)s * %(m)s)",
                 4: "%(n)s * %(m)s", 5: "-(%(t)s)(%(n)s * %(m)s)", 6: "%(n)s + %(m)s", 7: "%(n)s - %(m)s",
                 8: "%(n)s / %(m)s"}[pqrs]
            # the product is rounded on its own (VFPv2 multiply-accumulate is not fused)
            return ["{ %s prod = %s; (void)prod; %s = (%s)(%s); }" % (ty, "0", D, ty, e % {"d": D, "n": N, "m": M, "t": ty})]
        if not (p and q and r):
            raise Unsupported("%08X: VFP data processing %08X" % (a, w))
        op2, op3 = vn, (w >> 6) & 3
        if op2 == 0 and op3 == 1:
            return ["%s = %s;" % (D, M)]
        if op2 == 0 and op3 == 3:
            return ["%s = %s(%s);" % (D, "__builtin_fabs" if dbl else "__builtin_fabsf", M)]
        if op2 == 1 and op3 == 1:
            return ["%s = -%s;" % (D, M)]
        if op2 == 1 and op3 == 3:
            return ["%s = %s(%s);" % (D, "__builtin_sqrt" if dbl else "__builtin_sqrtf", M)]
        if op2 in (4, 5) and op3 in (1, 3):   # vcmp / vcmpe (5: with zero)
            other = ("0.0" if dbl else "0.0f") if op2 == 5 else M
            return ["rt_fcmp(ctx, (double)%s, (double)%s);" % (D, other)]
        if op2 == 7 and op3 == 3:             # vcvt f32 <-> f64
            if dbl:   # double -> single: destination is a single register
                return ["ctx->fp.f[%d] = (float)%s;" % (self._sreg(vd, d), M)]
            return ["ctx->fp.d[%d] = (double)%s;" % (vd, M)]
        if op2 == 8:                           # vcvt to float from (un)signed int in Sm
            src = "ctx->fp.u[%d]" % self._sreg(vm, m)
            cast = "(int32_t)" if w & 0x80 else ""
            return ["%s = (%s)%s%s;" % (D, ty, cast, src)]
        if op2 in (12, 13):                    # vcvt(r) to (un)signed int, result in Sd
            dst = "ctx->fp.u[%d]" % self._sreg(vd, d)
            rz = (w >> 7) & 1
            fn = "rt_cvt_%s%s" % ("s" if op2 == 13 else "u", "z" if rz else "r")
            return ["%s = %s((double)%s);" % (dst, fn, M)]
        raise Unsupported("%08X: VFP extension op %d/%d %08X" % (a, op2, op3, w))

    def flush(self):
        return ["RT_STORE();"]

    def call_lines(self, a, call, indirect=False):
        # lr = return address; registers to the Ctx, call, back to locals
        return ["r14 = 0x%08Xu;" % (a + 4), "RT_STORE();", "%s;" % call, "RT_LOAD();"]

    # ------------------------------------------------------------------ data processing
    def dp(self, a, w):
        opc, s = (w >> 21) & 15, (w >> 20) & 1
        rn, rd = (w >> 16) & 15, (w >> 12) & 15
        pc8 = a + 8
        if w & (1 << 25):
            imm, rot = w & 0xFF, ((w >> 8) & 15) * 2
            val = ror32(imm, rot)
            op2 = "0x%08Xu" % val
            carry = "c" if rot == 0 else str(val >> 31)
            pre = []
        elif w & 0x10:
            if w & 0x80:
                raise Unsupported("%08X: undefined data-processing form %08X" % (a, w))
            op2 = "sh"
            pre = ["{ uint32_t sh = %s;" % self.shift_reg(w & 15, (w >> 5) & 3, (w >> 8) & 15, a)]
            carry = "c"   # the helper updated c (only meaningful for logical ops with S)
            if not (s and opc in (0, 1, 8, 9, 12, 13, 14, 15)):
                pre = ["{ uint8_t c_save = c;", "uint32_t sh = %s;" % self.shift_reg(w & 15, (w >> 5) & 3, (w >> 8) & 15, a),
                       "c = c_save;"]
        else:
            v, cy = self.shift_imm(w & 15, (w >> 5) & 3, (w >> 7) & 31, a, True)
            op2, carry, pre = v, cy, []
        rnv = reg(rn, pc8)   # Rn = pc reads pc + 8 even with a register-specified shift (only Rm / Rs read pc + 12; Azahar ADD_INST)
        if rn == 15 and opc == 4 and (w & (1 << 25)):   # add rX, pc, #imm with an odd result: an ARM->Thumb
            t = (pc8 + ror32(w & 0xFF, ((w >> 8) & 15) * 2)) & 0xFFFFFFFF   # trampoline (add ip, pc, #1; bx ip)
            if t & 1:
                self.thumb_calls.add(t & ~1)
        logical = opc in (0, 1, 8, 9, 12, 13, 14, 15)
        res = {0: "%s & %s", 1: "%s ^ %s", 2: "%s - %s", 3: "%s - %s", 4: "%s + %s", 5: "%s + %s + c",
               6: "%s - %s - !c", 7: "%s - %s - !c", 8: "%s & %s", 9: "%s ^ %s", 10: "%s - %s", 11: "%s + %s",
               12: "%s | %s", 13: "%s", 14: "%s & ~%s", 15: "~%s"}[opc]
        if opc in (3, 7):
            expr = res % (op2, rnv)
        elif opc == 13:
            expr = res % op2
        elif opc == 15:
            expr = res % op2
        else:
            expr = res % (rnv, op2)
        out = list(pre)
        out.append("{ uint32_t t = (uint32_t)(%s);" % expr)
        if s:
            if logical:
                if carry != "c":
                    out.append("c = (uint8_t)(%s);" % carry)
            elif opc in (2, 10):     # SUB / CMP: rn - op2
                out.append("c = %s >= %s; v = (((%s ^ %s) & (%s ^ t)) >> 31);" % (rnv, op2, rnv, op2, rnv))
            elif opc == 3:           # RSB: op2 - rn
                out.append("c = %s >= %s; v = (((%s ^ %s) & (%s ^ t)) >> 31);" % (op2, rnv, op2, rnv, op2))
            elif opc in (4, 11):     # ADD / CMN
                out.append("c = t < %s; v = ((~(%s ^ %s) & (%s ^ t)) >> 31);" % (rnv, rnv, op2, rnv))
            elif opc == 5:           # ADC
                out.append("{ uint64_t w64 = (uint64_t)%s + %s + c; c = (uint8_t)(w64 >> 32); }" % (rnv, op2))
                out.append("v = ((~(%s ^ %s) & (%s ^ t)) >> 31);" % (rnv, op2, rnv))
            elif opc == 6:           # SBC: rn - op2 - !c
                out.append("{ uint64_t w64 = (uint64_t)%s - %s - !c; c = !(uint8_t)((w64 >> 32) & 1); }" % (rnv, op2))
                out.append("v = (((%s ^ %s) & (%s ^ t)) >> 31);" % (rnv, op2, rnv))
            elif opc == 7:           # RSC: op2 - rn - !c
                out.append("{ uint64_t w64 = (uint64_t)%s - %s - !c; c = !(uint8_t)((w64 >> 32) & 1); }" % (op2, rnv))
                out.append("v = (((%s ^ %s) & (%s ^ t)) >> 31);" % (op2, rnv, op2))
            out.append("n = t >> 31; z = t == 0;")
        if opc in (8, 9, 10, 11):    # TST TEQ CMP CMN: no result
            if not s:
                raise Unsupported("%08X: compare without S %08X" % (a, w))
            out.append("}")
        elif rd == 15:
            if s:
                raise Unsupported("%08X: flag-setting write to pc %08X" % (a, w))
            out.append("}")
            if opc == 13 and (w & 0x0FFFFFFF) == 0x01A0F00E:   # MOV pc, lr
                out.append("goto ret;")
                if pre and pre[0].startswith("{"):
                    out.append("}")
                return out, [], True
            out[-1] = "ctx->r[15] = t; }"
            out.append("goto ret_indirect;")
            if pre and pre[0].startswith("{"):
                out.append("}")
            return out, [], True
        else:
            out.append("r%d = t; }" % rd)
        if pre and pre[0].startswith("{"):
            out.append("}")
        return out, [], False

    # ------------------------------------------------------------------ multiplies
    def mul(self, a, w):
        acc, s = (w >> 21) & 1, (w >> 20) & 1
        rd, rn, rs, rm = (w >> 16) & 15, (w >> 12) & 15, (w >> 8) & 15, w & 15
        e = "r%d * r%d" % (rm, rs) + (" + r%d" % rn if acc else "")
        out = ["r%d = %s;" % (rd, e)]
        if s:
            out.append("n = r%d >> 31; z = r%d == 0;" % (rd, rd))
        return out

    def mull(self, a, w):
        sgn, acc, s = (w >> 22) & 1, (w >> 21) & 1, (w >> 20) & 1
        hi, lo, rs, rm = (w >> 16) & 15, (w >> 12) & 15, (w >> 8) & 15, w & 15
        if sgn:
            p = "(uint64_t)((int64_t)(int32_t)r%d * (int64_t)(int32_t)r%d)" % (rm, rs)
        else:
            p = "((uint64_t)r%d * (uint64_t)r%d)" % (rm, rs)
        if acc:
            p += " + (((uint64_t)r%d << 32) | r%d)" % (hi, lo)
        out = ["{ uint64_t m = %s; r%d = (uint32_t)m; r%d = (uint32_t)(m >> 32);" % (p, lo, hi)]
        if s:
            out.append("n = (uint8_t)(m >> 63); z = m == 0;")
        out.append("}")
        return out

    # ------------------------------------------------------------------ v6 additions
    def exclusive(self, a, w):
        """ldrex / strex (word, byte, half, double): emulated as a reservation in the Ctx checked
        with a host compare-and-swap, so the game's lock-free loops stay atomic across threads."""
        rn, rd, rt = (w >> 16) & 15, (w >> 12) & 15, w & 15
        kind = (w >> 21) & 3   # 0 word, 1 double, 2 byte, 3 half
        if (w & 0x0F900FFF) == 0x01900F9F:   # LDREX{,D,B,H}
            ld = {0: "RT_LD32(ea)", 2: "RT_LD8(ea)", 3: "RT_LD16(ea)"}
            if kind == 1:
                return ["{ uint32_t ea = r%d; uint64_t x = rt_ldrex64(ctx, ea); r%d = (uint32_t)x; r%d = (uint32_t)(x >> 32); }"
                        % (rn, rd, rd + 1)]
            return ["{ uint32_t ea = r%d; r%d = rt_ldrex(ctx, ea, %s, %d); }" % (rn, rd, ld[kind], (4, 0, 1, 2)[kind])]
        if (w & 0x0F900FF0) == 0x01800F90:   # STREX{,D,B,H}: rd = 0 on success
            if kind == 1:
                return ["r%d = rt_strex64(ctx, r%d, ((uint64_t)r%d << 32) | r%d);" % (rd, rn, rt + 1, rt)]
            return ["r%d = rt_strex(ctx, r%d, r%d, %d);" % (rd, rn, rt, (4, 0, 1, 2)[kind])]
        return None

    def half_mul(self, a, w):
        """SMULxy / SMLAxy (signed 16 x 16 [+ 32]); the Q flag is not modelled."""
        x, y = (w >> 5) & 1, (w >> 6) & 1
        rd, rn, rs, rm = (w >> 16) & 15, (w >> 12) & 15, (w >> 8) & 15, w & 15
        hm = "(int32_t)(int16_t)(r%d >> %d)" % (rm, 16 * x)
        hs = "(int32_t)(int16_t)(r%d >> %d)" % (rs, 16 * y)
        if (w & 0x0FF0F090) == 0x01600080:
            return ["r%d = (uint32_t)(%s * %s);" % (rd, hm, hs)]
        if (w & 0x0FF00090) == 0x01000080:
            return ["r%d = (uint32_t)(%s * %s) + r%d;" % (rd, hm, hs, rn)]
        return None

    # ------------------------------------------------------------------ media (v6)
    def media(self, a, w):
        rd, rn, rm = (w >> 12) & 15, (w >> 16) & 15, w & 15
        if (w & 0x0FA00030) == 0x06A00010:   # SSAT / USAT
            uns, sat, sh, amt = (w >> 22) & 1, (w >> 16) & 31, (w >> 6) & 1, (w >> 7) & 31
            src = "(int32_t)r%d >> %d" % (rm, amt or 31) if sh else "(int32_t)(r%d << %d)" % (rm, amt)
            if uns:
                return ["r%d = rt_usat(%s, %d);" % (rd, src, sat)]
            return ["r%d = rt_ssat(%s, %d);" % (rd, src, sat + 1)]
        if (w & 0x0FF00030) == 0x06800010:   # PKHBT / PKHTB
            amt = (w >> 7) & 31
            if w & 0x40:
                return ["r%d = (r%d & 0xFFFF0000u) | ((uint32_t)((int32_t)r%d >> %d) & 0xFFFFu);" % (rd, rn, rm, amt or 31)]
            return ["r%d = (r%d & 0xFFFFu) | ((r%d << %d) & 0xFFFF0000u);" % (rd, rn, rm, amt)]
        if (w & 0x0FF00FF0) == 0x06600F70:   # UQSUB16
            return ["r%d = rt_uqsub16(r%d, r%d);" % (rd, rn, rm)]
        if (w & 0x0FF00FF0) == 0x06600FF0:   # UQSUB8
            return ["r%d = rt_uqsub8(r%d, r%d);" % (rd, rn, rm)]
        rot = ((w >> 10) & 3) * 8
        src = "rt_ror(r%d, %d)" % (rm, rot) if rot else "r%d" % rm
        kinds = {0x06EF0070: "(uint32_t)(uint8_t)(%s)", 0x06FF0070: "(uint32_t)(uint16_t)(%s)",
                 0x06AF0070: "(uint32_t)(int32_t)(int8_t)(%s)", 0x06BF0070: "(uint32_t)(int32_t)(int16_t)(%s)"}
        base = w & 0x0FF003F0
        for k, f in kinds.items():
            if base == (k & 0x0FF003F0):
                e = f % src
                if rn != 15:   # UXTAB / UXTAH / SXTAB / SXTAH
                    e = "r%d + %s" % (rn, e)
                return ["r%d = %s;" % (rd, e)]
        if (w & 0x0FFF0FF0) == 0x06BF0F30:
            return ["r%d = rt_rev(r%d);" % (rd, rm)]
        if (w & 0x0FFF0FF0) == 0x06BF0FB0:
            return ["r%d = rt_rev16(r%d);" % (rd, rm)]
        if (w & 0x0FFF0FF0) == 0x06FF0FB0:
            return ["r%d = (uint32_t)(int32_t)(int16_t)rt_rev16(r%d);" % (rd, rm)]
        raise Unsupported("%08X: media instruction %08X" % (a, w))

    # ------------------------------------------------------------------ loads / stores
    def ldst(self, a, w):
        p, u, b, wb, l = (w >> 24) & 1, (w >> 23) & 1, (w >> 22) & 1, (w >> 21) & 1, (w >> 20) & 1
        rn, rd = (w >> 16) & 15, (w >> 12) & 15
        if rn == 15 and (wb or not p):
            raise Unsupported("%08X: write-back to pc (unpredictable) %08X" % (a, w))
        if w & (1 << 25):
            off, _ = self.shift_imm(w & 15, (w >> 5) & 3, (w >> 7) & 31, a, False)
        else:
            off = "0x%Xu" % (w & 0xFFF)
        if rn == 15 and not (w & (1 << 25)) and p and not wb:   # literal pool
            addr = a + 8 + ((w & 0xFFF) if u else -(w & 0xFFF))
            if l:
                val = self.code.word(addr) if not b else self.code.data[addr - self.code.base]
                self.pool.add(addr)
                if rd == 15:
                    raise Unsupported("%08X: ldr pc from the pool" % a)
                return ["r%d = 0x%08Xu;" % (rd, val)], [], False
        if l and rd == 15 and rn == 15 and (w & (1 << 25)) and p and u and not wb and not b \
                and ((w >> 4) & 0xFF) == 0x10:   # ldr pc, [pc, rM, lsl #2]: armcc switch table
            return self.jump_table(a, w & 15)
        base = reg(rn, a + 8)
        ea = "(%s %s %s)" % (base, "+" if u else "-", off)
        addr = ea if p else base
        t = "uint8_t" if b else "uint32_t"
        out = ["{ uint32_t ea = %s;" % addr]
        if l:
            if rd == 15:
                if b:
                    raise Unsupported("%08X: ldrb pc" % a)
                out.append("ctx->r[15] = RT_LD32(ea);")
            else:
                out.append("uint32_t val = %s;" % ("RT_LD8(ea)" if b else "RT_LD32(ea)"))
        else:
            out.append("%s(ea, %s);" % ("RT_ST8" if b else "RT_ST32", reg(rd, a + 12)))
        if not p:
            out.append("r%d = %s;" % (rn, ea))
        elif wb:
            out.append("r%d = ea;" % rn)
        if l and rd != 15:
            out.append("r%d = val;" % rd)
        out.append("}")
        if l and rd == 15:
            if rn == 13 and not p and u:   # pop {pc}, or ldr pc, [sp], #n (also drops pushed varargs r0-r3)
                out.append("goto ret_pop;")
            else:
                out.append("goto ret_indirect;")
            return out, [], True
        return out, [], False

    def jump_table(self, a, rm):
        """`cmp rM, #N; ldrlo pc, [pc, rM, lsl #2]; <default>; .word case0 .. caseN-1`: the table
        follows the default instruction (pc reads a + 8). The entry count comes from the cmp."""
        prev = None
        for back in range(1, 17):   # cmp rM, #N within the previous instructions, rM and flags untouched
            q = self.code.word(a - 4 * back)
            if (q & 0x0FF00000) == 0x03500000 and ((q >> 16) & 15) == rm:
                prev = q
                break
            dp = ((q >> 25) & 7) in (0, 1) and (q & 0x0E000090) != 0x00000090
            if dp and ((q >> 12) & 15) == rm and (q & 0x0F900000) != 0x01100000:
                break   # rM written before: the cmp found further back would not bound it
            if dp and q & (1 << 20):
                break   # flags set in between
            if ((q >> 26) & 3) == 1 and q & (1 << 20) and ((q >> 12) & 15) == rm:
                break   # rM loaded
            if ((q >> 25) & 7) == 4 and ((q & (1 << 20) and q & (1 << rm)) or (q & (1 << 21) and ((q >> 16) & 15) == rm)):
                break   # ldm loading rM, or writing back to base rM
            if ((q >> 25) & 7) == 5 or (q >> 28) == 15:
                break   # branch, unconditional space
        if prev is None:
            raise Unsupported("%08X: jump table without a bounding cmp r%d, #N" % (a, rm))
        count = ror32(prev & 0xFF, ((prev >> 8) & 15) * 2)
        if not 0 < count <= 1024:
            raise Unsupported("%08X: jump table with %d entries" % (a, count))
        table = a + 8
        cases = []
        for k in range(count):
            t = self.code.word(table + 4 * k)
            if not (self.start <= t < self.end):
                raise Unsupported("%08X: jump table entry %d -> %08X outside the function" % (a, k, t))
            self.pool.add(table + 4 * k)
            self.table_words.add(table + 4 * k)
            self.targets.add(t)
            cases.append(t)
        out = ["switch (r%d) {" % rm] + ["  case %d: goto L_%08X;" % (k, t) for k, t in enumerate(cases)] + \
              ["  default: ctx->r[15] = 0; goto ret_indirect;   /* outside the table: not reached after the cmp */", "}"]
        return out, sorted(set(cases)), True

    def ldst_extra(self, a, w):
        p, u, i, wb, l = (w >> 24) & 1, (w >> 23) & 1, (w >> 22) & 1, (w >> 21) & 1, (w >> 20) & 1
        rn, rd, sh = (w >> 16) & 15, (w >> 12) & 15, (w >> 5) & 3
        if rn == 15 and (wb or not p):
            raise Unsupported("%08X: write-back to pc (unpredictable) %08X" % (a, w))
        off = "0x%Xu" % (((w >> 4) & 0xF0) | (w & 15)) if i else reg(w & 15, a + 8)
        if rn == 15 and i and p and not wb and l and sh in (1, 2, 3):   # literal (halfword / byte)
            addr = a + 8 + (int(off[:-1], 16) if u else -int(off[:-1], 16))
            raw = self.code.data[addr - self.code.base: addr - self.code.base + 2]
            self.pool.add(addr & ~3)
            v = {1: raw[0] | raw[1] << 8, 2: (raw[0] ^ 0x80) - 0x80, 3: ((raw[0] | raw[1] << 8) ^ 0x8000) - 0x8000}[sh]
            return ["r%d = 0x%08Xu;" % (rd, v & 0xFFFFFFFF)], [], False
        base = reg(rn, a + 8)
        ea = "(%s %s %s)" % (base, "+" if u else "-", off)
        out = ["{ uint32_t ea = %s;" % (ea if p else base)]
        if l:
            ld = {1: "RT_LD16(ea)", 2: "(uint32_t)(int32_t)(int8_t)RT_LD8(ea)", 3: "(uint32_t)(int32_t)(int16_t)RT_LD16(ea)"}[sh]
            out.append("uint32_t val = %s;" % ld)
            post = ["r%d = val;" % rd]
        elif sh == 1:
            out.append("RT_ST16(ea, %s);" % reg(rd, a + 12))
            post = []
        elif sh == 2:   # LDRD
            out.append("uint32_t v0 = RT_LD32(ea), v1 = RT_LD32(ea + 4);")
            post = ["r%d = v0; r%d = v1;" % (rd, rd + 1)]
        else:           # STRD
            out.append("RT_ST32(ea, r%d); RT_ST32(ea + 4, r%d);" % (rd, rd + 1))
            post = []
        if not p:
            out.append("r%d = %s;" % (rn, ea))
        elif wb:
            out.append("r%d = ea;" % rn)
        out += post + ["}"]
        return out, [], False

    def ldm(self, a, w):
        p, u, s, wb, l = (w >> 24) & 1, (w >> 23) & 1, (w >> 22) & 1, (w >> 21) & 1, (w >> 20) & 1
        rn, lst = (w >> 16) & 15, w & 0xFFFF
        if rn == 15:
            raise Unsupported("%08X: ldm/stm based on pc %08X" % (a, w))
        if s:
            raise Unsupported("%08X: ldm/stm with ^ %08X" % (a, w))
        regs = [r for r in range(16) if lst >> r & 1]
        n = len(regs)
        if u:
            first = "%s + %d" % ("r%d" % rn, 4 if p else 0)
        else:
            first = "%s - %d" % ("r%d" % rn, 4 * n - (0 if p else 4))
        out = ["{ uint32_t ea = r%d %s;" % (rn, first[len("r%d" % rn):])]
        loads = []
        for k, r in enumerate(regs):
            if l:
                if r == 15:
                    loads.append("ctx->r[15] = RT_LD32(ea + %d);" % (4 * k))
                else:
                    loads.append("uint32_t v%d = RT_LD32(ea + %d);" % (k, 4 * k))
            else:
                out.append("RT_ST32(ea + %d, %s);" % (4 * k, reg(r, a + 12)))
        out += loads
        if wb:
            out.append("r%d %s= %du;" % (rn, "+" if u else "-", 4 * n))
        if l:
            for k, r in enumerate(regs):
                if r != 15 and not (wb and r == rn):
                    out.append("r%d = v%d;" % (r, k))
        out.append("}")
        if l and 15 in regs:
            out.append("goto ret_pop;" if rn == 13 else "goto ret_indirect;")
            return out, [], True
        return out, [], False

    # ------------------------------------------------------------------ whole function
    def translate(self):
        todo, seen = [self.start], set()
        while todo:
            a = todo.pop()
            if a in seen:
                continue
            if a == self.end:   # runs on into the next function: a tail call
                self.calls.add(a)
                self.ins[a] = ["RT_STORE();", "ctx->tail = 1;", "f_%08X(ctx);" % a, "return;"]
                seen.add(a)
                continue
            if not (self.start <= a < self.end):
                raise Unsupported("%08X: control flow leaves the function [%08X, %08X)" % (a, self.start, self.end))
            seen.add(a)
            lines, succ = self.translate_at(a)
            self.ins[a] = lines
            n = self.size.get(a, 4)
            for s in succ:
                if s != a + n:
                    self.targets.add(s)
                todo.append(s)
        covered = set()
        for x in self.ins:
            covered.update(range(x, x + self.size.get(x, 4), 2))
        bad = {p for p in self.pool if p in covered or p + 2 in covered}
        if bad:
            raise Unsupported("literal pool word %08X also decoded as code" % min(bad))
        return self.emit()

    def emit(self):
        out = ["void f_%08X(Ctx *ctx) {" % self.start,
               "  RT_LOCALS();",
               "  RT_LOAD();"]
        if self.start in ENTRY_HOOKS:
            out.append("  " + ENTRY_HOOKS[self.start])
        addrs = sorted(self.ins)
        prev = None
        for a in addrs:
            if prev is not None and a != prev + self.size.get(prev, 4) or a in self.targets:
                out.append("L_%08X:;" % a)
            out.append("  /* %08X */" % a)
            if a in INSN_HOOKS:
                out.append("  " + INSN_HOOKS[a])
            out += ["  " + l for l in self.ins[a]]
            prev = a
        out += ["  goto ret;   /* falls off the decoded body: not reached */",
                "ret_pop:",   # pop {.., pc}: a return, unless the popped value is not the caller's lr
                "  RT_STORE();",
                "  if (ctx->r[15] != entry_lr && entry_lr != 0xFFFFFFFFu) rt_jump(ctx);   /* tail-entered: lr is stale, a pop is the return */",
                "  return;",
                "ret_indirect:",   # bx rX / ldr pc / mov pc, rX: a jump unless it targets the caller's lr
                "  RT_STORE();",
                "  if (ctx->r[15] != entry_lr) rt_jump(ctx);",
                "  return;",
                "ret:", "  RT_STORE();", "}"]
        return "\n".join(out) + "\n"
