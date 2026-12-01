"""Thumb (ARMv6K Thumb-1 + the BL / BLX pair) -> C, for the static recompiler.

Same output shape as translate.Fn (one `void f_XXXXXXXX(Ctx *ctx)` per function, registers and
flags as locals). A Thumb function is named by its even address. pc reads as a + 4 (word-aligned
for literal loads and ADR). Thumb-1 ALU instructions always set the flags (there is no IT block on
ARMv6K); the only conditional instruction is the conditional branch.
"""
from translate import COND, Fn, Unsupported, reg


class ThumbFn(Fn):
    def half(self, a):
        o = a - self.code.base
        if not (0 <= o < len(self.code.data) - 1):
            raise Unsupported("address %08X outside the code image" % a)
        return self.code.data[o] | self.code.data[o + 1] << 8

    # ------------------------------------------------------------------ flag-setting forms
    @staticmethod
    def f_add(dst, x, y, cin=False):
        out = ["{ uint32_t x_ = %s, y_ = %s; uint64_t w64 = (uint64_t)x_ + y_%s; uint32_t t = (uint32_t)w64;"
               % (x, y, " + c" if cin else ""),
               "c = (uint8_t)(w64 >> 32); v = ((~(x_ ^ y_) & (x_ ^ t)) >> 31); n = t >> 31; z = t == 0;"]
        return out + (["%s = t;" % dst] if dst else []) + ["}"]

    @staticmethod
    def f_sub(dst, x, y, cin=False):
        out = ["{ uint32_t x_ = %s, y_ = %s; uint64_t w64 = (uint64_t)x_ - y_%s; uint32_t t = (uint32_t)w64;"
               % (x, y, " - !c" if cin else ""),
               "c = !(uint8_t)((w64 >> 32) & 1); v = (((x_ ^ y_) & (x_ ^ t)) >> 31); n = t >> 31; z = t == 0;"]
        return out + (["%s = t;" % dst] if dst else []) + ["}"]

    @staticmethod
    def f_logic(dst, e, carry=None):
        out = ["{ uint32_t t = %s;" % e]
        if carry:
            out.append("c = (uint8_t)(%s);" % carry)
        out.append("n = t >> 31; z = t == 0;")
        return out + (["%s = t;" % dst] if dst else []) + ["}"]

    def call_lines(self, a, call, indirect=False, size=2):
        # lr = return address with the Thumb bit (a BX lr back here returns in Thumb state)
        return ["r14 = 0x%08Xu;" % ((a + size) | 1), "RT_STORE();", "%s;" % call, "RT_LOAD();"]

    def branch(self, a, t, cond):
        inside = self.start <= t < self.end
        if inside:
            self.targets.add(t)
            body = ["goto L_%08X;" % t]
        else:   # into another function (Thumb): a tail call
            self.calls.add(t)
            self.thumb_calls.add(t)
            body = ["RT_STORE();", "ctx->tail = 1;", "f_%08X(ctx);" % t, "return;"]
        if cond is None:
            return body, [t] if inside else []
        return ["if (%s) {" % cond] + ["  " + l for l in body] + ["}"], [a + 2] + ([t] if inside else [])

    # ------------------------------------------------------------------ one instruction
    def translate_at(self, a):
        h = self.half(a)
        self.size[a] = 2
        pc4 = a + 4

        def R(r):
            return "0x%08Xu" % pc4 if r == 15 else "r%d" % r
        nxt = [a + 2]
        op5 = h >> 11
        if op5 <= 2:   # LSL / LSR / ASR #imm5
            typ, imm, rm, rd = op5, (h >> 6) & 31, (h >> 3) & 7, h & 7
            v, cy = self.shift_imm(rm, typ, imm, a - 4, True)   # shift_imm reads rm at (a - 4) + 8 = pc4
            return self.f_logic("r%d" % rd, v, None if cy == "c" else cy), nxt
        if op5 == 3:   # ADD / SUB register / #imm3
            imm, sub, rn, rd = (h >> 10) & 1, (h >> 9) & 1, (h >> 3) & 7, h & 7
            y = "0x%Xu" % ((h >> 6) & 7) if imm else "r%d" % ((h >> 6) & 7)
            return (self.f_sub if sub else self.f_add)("r%d" % rd, "r%d" % rn, y), nxt
        if op5 <= 7:   # MOV / CMP / ADD / SUB #imm8
            op, rd, imm = op5 & 3, (h >> 8) & 7, "0x%Xu" % (h & 0xFF)
            if op == 0:
                return self.f_logic("r%d" % rd, imm), nxt
            if op == 1:
                return self.f_sub(None, "r%d" % rd, imm), nxt
            return (self.f_add if op == 2 else self.f_sub)("r%d" % rd, "r%d" % rd, imm), nxt
        if (h >> 10) == 0x10:   # data processing, low registers
            op, D, M = (h >> 6) & 15, "r%d" % (h & 7), "r%d" % ((h >> 3) & 7)
            if op in (2, 3, 4, 7):
                fn = {2: "rt_lsl_c", 3: "rt_lsr_c", 4: "rt_asr_c", 7: "rt_ror_c"}[op]
                return self.f_logic(D, "%s(%s, %s & 0xFF, &c)" % (fn, D, M)), nxt
            if op == 5:
                return self.f_add(D, D, M, cin=True), nxt
            if op == 6:
                return self.f_sub(D, D, M, cin=True), nxt
            if op == 9:
                return self.f_sub(D, "0u", M), nxt
            if op == 10:
                return self.f_sub(None, D, M), nxt
            if op == 11:
                return self.f_add(None, D, M), nxt
            e = {0: "%s & %s", 1: "%s ^ %s", 8: "%s & %s", 12: "%s | %s", 13: "%s * %s", 14: "%s & ~%s"}.get(op)
            if e:
                return self.f_logic(None if op == 8 else D, e % (D, M)), nxt
            return self.f_logic(D, "~%s" % M), nxt   # MVN
        if (h >> 10) == 0x11:   # high registers: ADD / CMP / MOV, BX / BLX
            op, rm, rd = (h >> 8) & 3, (h >> 3) & 15, (h & 7) | ((h >> 4) & 8)
            if op == 3:
                if h & 0x80:
                    return self.call_lines(a, "rt_call_indirect(ctx, %s)" % R(rm)), nxt
                if rm == 14:
                    return ["goto ret;"], []
                return ["ctx->r[15] = %s; goto ret_indirect;" % R(rm)], []
            if op == 1:
                return self.f_sub(None, R(rd), R(rm)), nxt
            if rd == 15:
                if op == 2 and rm == 14:
                    return ["goto ret;"], []
                e = R(rm) if op == 2 else "%s + %s" % (R(15), R(rm))
                return ["ctx->r[15] = %s; goto ret_indirect;" % e], []
            if op == 0:
                return ["r%d = r%d + %s;" % (rd, rd, R(rm))], nxt
            return ["r%d = %s;" % (rd, R(rm))], nxt
        if op5 == 9:   # LDR rD, [pc, #imm8 * 4]
            rd, addr = (h >> 8) & 7, (pc4 & ~3) + (h & 0xFF) * 4
            self.pool.add(addr)
            return ["r%d = 0x%08Xu;" % (rd, self.code.word(addr))], nxt
        if (h >> 12) == 5:   # load / store, register offset
            op, rm, rn, rd = (h >> 9) & 7, (h >> 6) & 7, (h >> 3) & 7, h & 7
            ea = "r%d + r%d" % (rn, rm)
            if op < 3:
                return ["%s(%s, r%d);" % (("RT_ST32", "RT_ST16", "RT_ST8")[op], ea, rd)], nxt
            ld = {3: "(uint32_t)(int32_t)(int8_t)RT_LD8(%s)", 4: "RT_LD32(%s)", 5: "RT_LD16(%s)", 6: "RT_LD8(%s)",
                  7: "(uint32_t)(int32_t)(int16_t)RT_LD16(%s)"}[op]
            return ["r%d = %s;" % (rd, ld % ea)], nxt
        if (h >> 13) == 3:   # STR / LDR / STRB / LDRB #imm5
            b, l, imm, rn, rd = (h >> 12) & 1, (h >> 11) & 1, (h >> 6) & 31, (h >> 3) & 7, h & 7
            ea = "r%d + 0x%Xu" % (rn, imm if b else imm * 4)
            if l:
                return ["r%d = %s(%s);" % (rd, "RT_LD8" if b else "RT_LD32", ea)], nxt
            return ["%s(%s, r%d);" % ("RT_ST8" if b else "RT_ST32", ea, rd)], nxt
        if (h >> 12) == 8:   # STRH / LDRH #imm5 * 2
            l, imm, rn, rd = (h >> 11) & 1, (h >> 6) & 31, (h >> 3) & 7, h & 7
            ea = "r%d + 0x%Xu" % (rn, imm * 2)
            return ["r%d = RT_LD16(%s);" % (rd, ea) if l else "RT_ST16(%s, r%d);" % (ea, rd)], nxt
        if (h >> 12) == 9:   # STR / LDR [sp, #imm8 * 4]
            l, rd, ea = (h >> 11) & 1, (h >> 8) & 7, "r13 + 0x%Xu" % ((h & 0xFF) * 4)
            return ["r%d = RT_LD32(%s);" % (rd, ea) if l else "RT_ST32(%s, r%d);" % (ea, rd)], nxt
        if (h >> 12) == 10:  # ADD rD, pc / sp, #imm8 * 4
            rd, imm = (h >> 8) & 7, (h & 0xFF) * 4
            if h & 0x800:
                return ["r%d = r13 + 0x%Xu;" % (rd, imm)], nxt
            return ["r%d = 0x%08Xu;" % (rd, (pc4 & ~3) + imm)], nxt
        if (h >> 12) == 11:  # miscellaneous
            if (h >> 8) == 0xB0:   # ADD / SUB sp, #imm7 * 4
                return ["r13 %s= 0x%Xu;" % ("-" if h & 0x80 else "+", (h & 0x7F) * 4)], nxt
            if (h >> 8) == 0xB2:   # SXTH SXTB UXTH UXTB
                op, rm, rd = (h >> 6) & 3, (h >> 3) & 7, h & 7
                f = ("(uint32_t)(int32_t)(int16_t)r%d", "(uint32_t)(int32_t)(int8_t)r%d",
                     "(uint32_t)(uint16_t)r%d", "(uint32_t)(uint8_t)r%d")[op]
                return ["r%d = %s;" % (rd, f % rm)], nxt
            if (h >> 8) == 0xBA and ((h >> 6) & 3) != 2:   # REV REV16 REVSH
                op, rm, rd = (h >> 6) & 3, (h >> 3) & 7, h & 7
                f = {0: "rt_rev(r%d)", 1: "rt_rev16(r%d)", 3: "(uint32_t)(int32_t)(int16_t)rt_rev16(r%d)"}[op]
                return ["r%d = %s;" % (rd, f % rm)], nxt
            if (h & 0x0600) == 0x0400:   # PUSH / POP
                pop, extra, lst = (h >> 11) & 1, (h >> 8) & 1, h & 0xFF
                regs = [r for r in range(8) if lst >> r & 1] + ([15 if pop else 14] if extra else [])
                n = len(regs)
                if not pop:
                    out = ["{ uint32_t ea = r13 - %du;" % (4 * n)]
                    out += ["RT_ST32(ea + %d, r%d);" % (4 * k, r) for k, r in enumerate(regs)]
                    return out + ["r13 = ea; }"], nxt
                out = ["{ uint32_t ea = r13;"]
                for k, r in enumerate(regs):
                    out.append("ctx->r[15] = RT_LD32(ea + %d);" % (4 * k) if r == 15 else "r%d = RT_LD32(ea + %d);" % (r, 4 * k))
                out.append("r13 = ea + %du; }" % (4 * n))
                return (out + ["goto ret_pop;"], []) if extra else (out, nxt)
            raise Unsupported("%08X: Thumb misc instruction %04X" % (a, h))
        if (h >> 12) == 12:  # STMIA / LDMIA rN!
            l, rn, lst = (h >> 11) & 1, (h >> 8) & 7, h & 0xFF
            regs = [r for r in range(8) if lst >> r & 1]
            out = ["{ uint32_t ea = r%d;" % rn]
            for k, r in enumerate(regs):
                out.append("uint32_t v%d = RT_LD32(ea + %d);" % (k, 4 * k) if l else "RT_ST32(ea + %d, r%d);" % (4 * k, r))
            if not (l and rn in regs):
                out.append("r%d = ea + %du;" % (rn, 4 * len(regs)))
            if l:
                out += ["r%d = v%d;" % (r, k) for k, r in enumerate(regs)]
            return out + ["}"], nxt
        if (h >> 12) == 13:  # B<cond> / SVC
            cond = (h >> 8) & 15
            if cond == 15:
                return self.call_lines(a, "rt_svc(ctx, 0x%02Xu)" % (h & 0xFF))[1:], nxt
            if cond == 14:
                raise Unsupported("%08X: Thumb undefined instruction %04X" % (a, h))
            t = (pc4 + ((((h & 0xFF) ^ 0x80) - 0x80) * 2)) & 0xFFFFFFFF
            return self.branch(a, t, COND[cond])
        if op5 == 28:        # B
            t = (pc4 + ((((h & 0x7FF) ^ 0x400) - 0x400) * 2)) & 0xFFFFFFFF
            return self.branch(a, t, None)
        if op5 == 30:        # BL / BLX: prefix + suffix
            h2 = self.half(a + 2)
            if (h2 >> 11) not in (29, 31):
                raise Unsupported("%08X: BL prefix without suffix %04X %04X" % (a, h, h2))
            self.size[a] = 4
            off = ((((h & 0x7FF) ^ 0x400) - 0x400) << 12) | ((h2 & 0x7FF) << 1)
            t = (pc4 + off) & 0xFFFFFFFF
            if (h2 >> 11) == 29:   # BLX: into ARM code, word aligned
                t &= ~3
            else:
                self.thumb_calls.add(t)
            self.calls.add(t)
            return self.call_lines(a, "f_%08X(ctx)" % t, size=4), [a + 4]
        raise Unsupported("%08X: Thumb instruction %04X" % (a, h))
