/* USA 00168E9C <- EU 00168E9C: animation-blend update of a model's animation-slot set
 * (called by 269 actor update functions as func_00168E9C(slots, model, force)).
 *
 * self (slots):  +0x00 int   "blend disabled"  (0: blending runs)
 *                +0x0C/+0x14 count / buffer of the current slots (40-byte elements)
 *                +0x18/+0x20 count / buffer of the previous slots (40-byte elements)
 *                +0x88 float blend remaining, +0x8C float blend step
 *                +0x90/+0x94 count / buffer of the bind entries (20-byte elements)
 * slot (40 B):   +4 holder (holder->[0] = anim object), +8 float frame, +0xC float prev frame,
 *                +0x20 float weight, +0x24 s8 bind index, +0x26 s8 changed flag
 * anim object:   +5 u8 kind (0 skeletal, 1, 2), +0xC -> -> +6 u16 sub-kind
 * model (ctx):   +0x20, +0x24, +0x28 (embedded), +0x34 (embedded: +0 float buffer, +4 count)
 *
 *  if !disabled && remaining > 0: remaining -= step; if (bits)remaining <= (bits)0.01: remaining = 0
 *  if remaining > 0 && !disabled:  (cross-fade)
 *      for previous slots of kind 0: weight*remaining -> 0069077C (sub-kind != 9) / 006905DC (== 9)
 *      for current slots of kind 0:  weight*(1-remaining) -> same pair of calls
 *      00678674(&model->34, model->24); zero model->34's float buffer (count model->38)
 *  else: for each current slot with changed||force: apply by kind (006905DC / 0051E940+00567588 /
 *        00567F30), then slot->changed = (frame != prevFrame).
 *
 * What was wrong in the Ghidra version: (1) the float fields +0x88/+0x8C were read through the
 * int array with C value casts ((float)param_1[0x22], param_1[0x22] = (int)f), which converts
 * instead of reinterpreting, so the blend timer was garbage; (2) the sub-kind-9 call passed
 * &stack0xffffffc0 (an address outside any modelled local) as the frame pair; (3) in_r12 /
 * extraout_r1 were Ghidra artifacts of the conditional `addhi ip` sequences and of r1 left over by
 * the calls. The function returns nothing; callers that read r1 after it (extraout_r1, e.g.
 * 005148C8 passing it to 00169A80) only fill an argument 00169A80 never reads (benign).
 *
 * Verified against EU 00168E9C-001692F4 instruction by instruction: index tests are unsigned
 * (`cmp count, idx; ...hi`), loop bounds signed (`bgt`); 0.01 test is a signed integer compare of
 * the float bits (vmov r0, s0; cmp r0, r2; vstrle); NaN-safe compares follow vcmpe/ble (only
 * ordered `> 0` continues); changed = vcmp ne (true for NaN). Pair buffers: [sp+8..] for
 * 0069077C, [sp+0..] for 006905DC in the cross-fade loops, [sp+8..] for the apply path.
 * The final zeroing loop is `do { buf[i++] = 0; } while (i <= count - 1)` (unsigned), kept as is.
 * Confidence: high for control flow and offsets; medium for field names. Callees 006905DC,
 * 0069077C and 00567588 are themselves Ghidra functions with class-A defects (unmodelled s-regs). */
#include "robust.h"
#ifdef ALBW_NATIVE_PE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
extern long g_plat_frames;
#endif

void func_0069077C(void *anim, void *ctx24, void *ctx34, void *entry, float *pair, float weight);
void func_006905DC(void *anim, void *ctx24, void *entry, void *pair);
int func_00678674(void *ctx34, void *ctx24);
void func_0051E940(void *holder, void *model);
void func_00567588(void *anim, void *ctx20, void *entry, void *p4, void *p5, float frame);
void func_00567F30(void *anim, void *ctx28, void *entry, float frame);

#define SLOT(base, cnt, i) ((cnt) > (uint32_t)(i) ? (base) + (uint32_t)(i) * 40 : (base))
#define BIND(self, idx) \
    ((uint32_t)FLD(self, 0x90, int32_t) > (uint32_t)(int32_t)(idx) \
         ? FLD(self, 0x94, char *) + (int32_t)(idx) * 20 : FLD(self, 0x94, char *))

/* cross-fade one slot (loops at 00168FD0 and 001690E8) */
static void fade_slot(char *self, char *model, char *slot, float weight) {
    char *anim = *FLD(slot, 4, char **);
    char *entry = BIND(self, FLD(slot, 0x24, int8_t));
    if (FLD(anim, 5, uint8_t) != 0)
        return;
    uint32_t pair[2];
    pair[0] = FLD(slot, 8, uint32_t);
    pair[1] = FLD(entry, 8, uint32_t);
    if (FLD(*FLD(anim, 0xC, char **), 6, uint16_t) != 9)
        func_0069077C(anim, FLD(model, 0x24, void *), AT(model, 0x34), entry, (float *)pair, weight);
    else
        func_006905DC(anim, FLD(model, 0x24, void *), entry, pair);
}

#ifdef ALBW_NATIVE_PE
/* ALBW_SKEL_WATCH=<model>: hardware write-watchpoint (DR0, this thread) on the first layer's rate
 * (+0x10) of that model's player; every write logs the writing instruction (look it up in the
 * map) and the value written. Debug aid for the frozen-animation hunt. */
#include <windows.h>
static volatile uint32_t g_watch[4];
static volatile int g_nwatch;
static LONG WINAPI skel_watch_veh(EXCEPTION_POINTERS *ep) {
    DWORD d6 = ep->ContextRecord->Dr6;
    if (ep->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP || !(d6 & 0xF))
        return EXCEPTION_CONTINUE_SEARCH;
    uint32_t *sp = (uint32_t *)(uintptr_t)ep->ContextRecord->Esp;
    for (int k = 0; k < 4; k++)
        if (d6 & (1u << k))
            fprintf(stderr, "skel-watch: write %08lx -> %g (bits %08x) eip %08lx stack %08x %08x %08x %08x\n",
                    (unsigned long)g_watch[k], *(volatile float *)(uintptr_t)g_watch[k],
                    *(volatile uint32_t *)(uintptr_t)g_watch[k], ep->ContextRecord->Eip, sp[0], sp[1], sp[2], sp[3]);
    ep->ContextRecord->Dr6 = 0;
    return EXCEPTION_CONTINUE_EXECUTION;
}
static void skel_watch_set(uint32_t addr) {
    static int veh;
    for (int k = 0; k < g_nwatch; k++) if (g_watch[k] == addr) return;
    if (g_nwatch >= 4) return;
    if (!veh) { veh = 1; AddVectoredExceptionHandler(1, skel_watch_veh); }
    g_watch[g_nwatch++] = addr;
    CONTEXT c;
    memset(&c, 0, sizeof c);
    c.ContextFlags = CONTEXT_DEBUG_REGISTERS;
    HANDLE t = GetCurrentThread();
    GetThreadContext(t, &c);
    DWORD *dr[4] = {&c.Dr0, &c.Dr1, &c.Dr2, &c.Dr3};
    c.Dr7 = 0;
    for (int k = 0; k < g_nwatch; k++) {
        *dr[k] = g_watch[k];
        /* Lk, 4 bytes, write (01) or read/write (11) with ALBW_SKEL_WATCH_RW */
        c.Dr7 |= (1u << (2 * k)) | ((getenv("ALBW_SKEL_WATCH_RW") ? 3u : 1u) << (16 + 4 * k)) | (3u << (18 + 4 * k));
    }
    SetThreadContext(t, &c);
    fprintf(stderr, "skel-watch: watching %08x (rate now %g)\n", addr, *(volatile float *)(uintptr_t)addr);
}
#endif

void func_00168E9C(char *self, char *model, int force) {
#ifdef ALBW_NATIVE_PE
    {   /* ALBW_SKEL_HASH=<model>: every 60 frames, a hash of each buffer the skeleton object
         * (model+0x24) points to: which ones change while the animation plays */
        static const char *hname = (const char *)1;
        static long last;
        if (hname == (const char *)1) hname = getenv("ALBW_SKEL_HASH");
        if (hname && *hname && model && g_plat_frames % 60 == 0 && g_plat_frames != last) {
            char *md = FLD(model, 0x50, char *), *res = md ? FLD(md, 8, char *) : 0, *nm = res ? FLD(res, 0x84, char *) : 0;
            char *skel = FLD(model, 0x24, char *);
            if (nm && skel && !strcmp(nm, hname)) {
                last = g_plat_frames;
                fprintf(stderr, "skel-hash: frame %ld model %p slot-frame %g |", g_plat_frames, (void *)model,
                        FLD(self, 0x0C, int32_t) > 0 ? FLD(FLD(self, 0x14, char *), 8, float) : -1.0f);
                for (int k = 0; k < 16; k++) {
                    uint32_t p = FLD(skel, 4 * k, uint32_t), h = 2166136261u;
                    if (p >= 0x01000000u && p < 0x60000000u && !IsBadReadPtr((void *)(uintptr_t)p, 0x180))
                        for (int i = 0; i < 0x180; i++) h = (h ^ ((uint8_t *)(uintptr_t)p)[i]) * 16777619u;
                    else
                        h = 0;
                    fprintf(stderr, " +%02X:%08x", 4 * k, h);
                }
                fputc('\n', stderr);
            }
        }
    }
    {   /* ALBW_SKEL_WATCH */
        static const char *wname = (const char *)1;
        if (wname == (const char *)1) wname = getenv("ALBW_SKEL_WATCH");
        if (wname && *wname && model && FLD(self, 0x0C, int32_t) > 0) {
            char *md = FLD(model, 0x50, char *), *res = md ? FLD(md, 8, char *) : 0, *nm = res ? FLD(res, 0x84, char *) : 0;
            uint32_t a = (uint32_t)(uintptr_t)(FLD(self, 0x14, char *) + 0x10);
            if (nm && !strcmp(nm, wname)) {
                char *skel = FLD(model, 0x24, char *), *world = skel ? FLD(skel, 0x14, char *) : 0;
                if (getenv("ALBW_SKEL_WATCH_POSE") && skel) {   /* the evaluated pose buffer (+0x28) and the local transforms (+0x0C) */
                    skel_watch_set((uint32_t)(uintptr_t)(FLD(skel, 0x28, char *) + 0x10));
                    skel_watch_set((uint32_t)(uintptr_t)(FLD(skel, 0x0C, char *) + 0x50));
                } else if (getenv("ALBW_SKEL_WATCH_WORLD") && world) {   /* bone 0 / 1 / 2 translations instead of the rate */
                    skel_watch_set((uint32_t)(uintptr_t)(world + 0x0C));
                    skel_watch_set((uint32_t)(uintptr_t)(world + 0x3C));
                    skel_watch_set((uint32_t)(uintptr_t)(world + 0x6C));
                    skel_watch_set((uint32_t)(uintptr_t)(FLD(skel, 0x28, char *) + 0x0C));   /* + the local pose */
                } else {
                    skel_watch_set(a);
                }
            }
        }
    }
    /* Optional PE-only probe: identify the slot controller attached to a named model and
     * report the actual skeletal player frame/rate as it is updated. */
    static const char *trace_name;
    static int trace_initialized;
    static unsigned trace_calls;
    if (!trace_initialized) {
        trace_name = getenv("ALBW_SKEL_TRACE");
        trace_initialized = 1;
    }
    if (trace_name && *trace_name && model) {
        char *model_data = FLD(model, 0x50, char *);
        char *resource = model_data ? FLD(model_data, 8, char *) : 0;
        char *name = resource ? FLD(resource, 0x84, char *) : 0;
        if (name && strcmp(name, trace_name) == 0 && (++trace_calls == 1 || trace_calls % 60 == 0)) {
            int32_t count = FLD(self, 0x0C, int32_t);
            char *slot = count > 0 ? FLD(self, 0x14, char *) : 0;
            if (slot) {
                char *layer = slot;
                char *holder = FLD(layer, 4, char *);
                char *anim = holder ? FLD(holder, 0, char *) : 0;
                fprintf(stderr, "skel-trace: frame=%ld model=%p slots=%d anim=%p kind=%u layer-frame=%g rate=%g end=%g loops=%u disabled=%d blend=%g calls=%u\n",
                        g_plat_frames, (void *)model, count, (void *)anim,
                        anim ? FLD(anim, 5, uint8_t) : 255,
                        FLD(layer, 8, float), FLD(layer, 0x10, float), FLD(layer, 0x14, float),
                        FLD(layer, 0x18, uint32_t), FLD(self, 0, int32_t), FLD(self, 0x88, float), trace_calls);
            } else {
                fprintf(stderr, "skel-trace: frame=%ld model=%p slots=%d disabled=%d calls=%u\n",
                        g_plat_frames, (void *)model, count, FLD(self, 0, int32_t), trace_calls);
            }
        }
    }
#endif
    int disabled = FLD(self, 0, int32_t);
    if (disabled == 0) {
        float rem = FLD(self, 0x88, float);
        if (rem > 0.0f) {
            float v = rem - FLD(self, 0x8C, float);
            int32_t bits;
            FLD(self, 0x88, float) = v;
            memcpy(&bits, &v, 4);
            if (bits <= 0x3C23D70A)  /* signed compare with the bits of 0.01f */
                FLD(self, 0x88, float) = 0.0f;
        }
    }
    if (FLD(self, 0x88, float) > 0.0f && disabled == 0) {
        /* previous slots fade out */
        for (int32_t j = 0; FLD(self, 0x18, int32_t) > j; j++) {
            char *slot = SLOT(FLD(self, 0x20, char *), (uint32_t)FLD(self, 0x18, int32_t), j);
            fade_slot(self, model, slot, FLD(slot, 0x20, float) * FLD(self, 0x88, float));
        }
        /* current slots fade in */
        float in = 1.0f - FLD(self, 0x88, float);
        for (int32_t k = 0; FLD(self, 0x0C, int32_t) > k; k++) {
            char *slot = SLOT(FLD(self, 0x14, char *), (uint32_t)FLD(self, 0x0C, int32_t), k);
            fade_slot(self, model, slot, FLD(slot, 0x20, float) * in);
        }
        func_00678674(AT(model, 0x34), FLD(model, 0x24, void *));
        uint32_t last = FLD(model, 0x38, uint32_t) - 1, i = 0;
        do {
            FLD(model, 0x34, float *)[i] = 0.0f;
            i++;
        } while (i <= last);
        return;
    }
    for (int32_t i = 0; FLD(self, 0x0C, int32_t) > i; i++) {
        char *slot = SLOT(FLD(self, 0x14, char *), (uint32_t)FLD(self, 0x0C, int32_t), i);
        uint8_t changed = FLD(slot, 0xC, float) != FLD(slot, 8, float);
        if (FLD(slot, 0x26, uint8_t) == 0)
            FLD(slot, 0x26, uint8_t) = changed;
        if ((FLD(slot, 0x26, int8_t) | force) == 0)
            continue;
        int8_t idx = FLD(slot, 0x24, int8_t);
        char *holder = FLD(slot, 4, char *);
        char *entry = BIND(self, idx);
        char *anim = *(char **)holder;
        switch (FLD(anim, 5, uint8_t)) {
        case 0: {
            uint32_t pair[2];
            pair[0] = FLD(slot, 8, uint32_t);
            pair[1] = FLD(entry, 8, uint32_t);
            func_006905DC(anim, FLD(model, 0x24, void *), entry, pair);
            break;
        }
        case 1:
            if (FLD(BIND(self, idx), 0x11, uint8_t) != 0) {
                func_0051E940(holder, model);
                FLD(BIND(self, FLD(slot, 0x24, int8_t)), 0x11, uint8_t) = 0;
            }
            func_00567588(anim, FLD(model, 0x20, void *), entry, AT(FLD(slot, 4, char *), 0x10),
                          AT(entry, 8), FLD(slot, 8, float));
            break;
        case 2:
            func_00567F30(anim, AT(model, 0x28), entry, FLD(slot, 8, float));
            break;
        default:
            break;
        }
        FLD(slot, 0x26, uint8_t) = changed;
    }
}
