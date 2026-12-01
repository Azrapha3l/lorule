/* Runtime support for the C emitted by tools/recomp/translate.py (docs/RECOMPILER_DESIGN.md).
 * Guest addresses are host addresses (identity mapping). */
#ifndef RECOMP_RT_H
#define RECOMP_RT_H
#include <stdint.h>

typedef struct Ctx {
    uint32_t r[16];             /* r13 = sp, r14 = lr, r[15] = target of an indirect jump / return */
    uint8_t n, z, c, v;
    union { float f[32]; double d[16]; uint32_t u[32]; } fp;   /* s0-s31 = d0-d15 (VFPv2) */
    uint8_t fpn, fpz, fpc, fpv;  /* FPSCR flags (vcmp); vmrs APSR_nzcv copies them */
    uint32_t fpscr;              /* the rest of FPSCR (rounding mode / flush-to-zero bits, kept as written) */
    uint32_t tls;                /* the thread pointer cp15 c13 (mrc p15, 0, r, c13, c0, 3) */
    uint32_t ex_addr, ex_size;   /* ldrex reservation: address (0 = none), size */
    uint64_t ex_val;             /* the value read by ldrex, compared by strex */
    uint32_t tail;               /* set by a tail branch: the callee's lr is not its return address */
} Ctx;

/* registers and flags as locals for the function body; the context parameter is `ctx`, the carry
 * flag is the local `c` */
#define RT_LOCALS()     uint32_t r0, r1, r2, r3, r4, r5, r6, r7, r8, r9, r10, r11, r12, r13, r14;     uint8_t n, z, c, v;     const uint32_t entry_lr = ctx->tail ? (ctx->tail = 0, 0xFFFFFFFFu) : ctx->r[14]; (void)entry_lr
#define RT_LOAD() do {     r0 = ctx->r[0]; r1 = ctx->r[1]; r2 = ctx->r[2]; r3 = ctx->r[3]; r4 = ctx->r[4]; r5 = ctx->r[5];     r6 = ctx->r[6]; r7 = ctx->r[7]; r8 = ctx->r[8]; r9 = ctx->r[9]; r10 = ctx->r[10]; r11 = ctx->r[11];     r12 = ctx->r[12]; r13 = ctx->r[13]; r14 = ctx->r[14]; n = ctx->n; z = ctx->z; c = ctx->c; v = ctx->v; } while (0)
#define RT_STORE() do {     ctx->r[0] = r0; ctx->r[1] = r1; ctx->r[2] = r2; ctx->r[3] = r3; ctx->r[4] = r4; ctx->r[5] = r5;     ctx->r[6] = r6; ctx->r[7] = r7; ctx->r[8] = r8; ctx->r[9] = r9; ctx->r[10] = r10; ctx->r[11] = r11;     ctx->r[12] = r12; ctx->r[13] = r13; ctx->r[14] = r14; ctx->n = n; ctx->z = z; ctx->c = c; ctx->v = v; } while (0)

/* Guest addresses are host addresses, except the 3DS code / data image range 0x00100000..0x007B0000:
 * the low part of a 32-bit Windows process is taken (stack, heap) before the game starts, so accesses
 * there go to a copy of the image wherever it was placed (rt_low_base, set at start-up). One
 * well-predicted compare per access. */
extern uint8_t *rt_low_base;
#define RT_LOW(a) ((uint32_t)(a) - 0x00100000u < 0x006B0000u)
/* .text (and anything unplaced) -> the moved image copy; .rodata / .data / .bss -> the fixed copies the
 * rest of the program uses (tools/gen_data.py FIXED: 0x30000000 / 0x30100000 / 0x30200000) */
__attribute__((noinline)) static uintptr_t rt_low_host(uint32_t a) {   /* rare: keep accesses small */
    if (a >= 0x00693000u && a < 0x006FE5F8u) return 0x30000000u + (a - 0x00693000u);
    if (a >= 0x006FF000u && a < 0x007279F0u) return 0x30100000u + (a - 0x006FF000u);
    if (a >= 0x007279F0u && a < 0x007AF434u) return 0x30200000u + (a - 0x007279F0u);
    return (uintptr_t)(rt_low_base + (a - 0x00100000u));
}
#define RT_PTR(a, T) ((volatile T *)(RT_LOW(a) ? rt_low_host((uint32_t)(a)) : (uintptr_t)(uint32_t)(a)))
/* a guest address as a host address (for native code): .code image addresses move to the copy */
#define RT_HOST(a) ((uintptr_t)RT_PTR(a, uint8_t))
#define RT_LD8(a)  (*RT_PTR(a, uint8_t))
#define RT_LD16(a) (*RT_PTR(a, uint16_t))
#define RT_LD32(a) (*RT_PTR(a, uint32_t))
#define RT_ST8(a, x)  (*RT_PTR(a, uint8_t) = (uint8_t)(x))
#define RT_ST16(a, x) (*RT_PTR(a, uint16_t) = (uint16_t)(x))
#define RT_ST32(a, x) (*RT_PTR(a, uint32_t) = (uint32_t)(x))

static inline uint32_t rt_ror(uint32_t v, unsigned n) { n &= 31; return n ? (v >> n) | (v << (32 - n)) : v; }
static inline uint32_t rt_clz(uint32_t v) { return v ? (uint32_t)__builtin_clz(v) : 32u; }
static inline uint32_t rt_rev(uint32_t v) { return __builtin_bswap32(v); }
static inline uint32_t rt_rev16(uint32_t v) { return ((v & 0x00FF00FFu) << 8) | ((v >> 8) & 0x00FF00FFu); }

/* register-specified shifts (amount = Rs[7:0]); *cy = shifter carry-out (unchanged for amount 0) */
static inline uint32_t rt_lsl_c(uint32_t v, uint32_t s, uint8_t *cy) {
    if (s == 0) return v;
    if (s < 32) { *cy = (v >> (32 - s)) & 1; return v << s; }
    *cy = s == 32 ? (v & 1) : 0; return 0;
}
static inline uint32_t rt_lsr_c(uint32_t v, uint32_t s, uint8_t *cy) {
    if (s == 0) return v;
    if (s < 32) { *cy = (v >> (s - 1)) & 1; return v >> s; }
    *cy = s == 32 ? (v >> 31) : 0; return 0;
}
static inline uint32_t rt_asr_c(uint32_t v, uint32_t s, uint8_t *cy) {
    if (s == 0) return v;
    if (s < 32) { *cy = ((int32_t)v >> (s - 1)) & 1; return (uint32_t)((int32_t)v >> s); }
    *cy = v >> 31; return (uint32_t)((int32_t)v >> 31);
}
static inline uint32_t rt_ror_c(uint32_t v, uint32_t s, uint8_t *cy) {
    if (s == 0) return v;
    s &= 31;
    if (s == 0) { *cy = v >> 31; return v; }
    *cy = (v >> (s - 1)) & 1; return rt_ror(v, s);
}

/* an indirect jump that is not a return to the caller (phase 0: reported) */
void rt_jump(Ctx *ctx);


/* an indirect call (blx reg): phase 0 reports it */
void rt_call_indirect(Ctx *ctx, uint32_t target);
/* VFP compare: N Z C V as the ARM sets them (unordered: C V) */
static inline void rt_fcmp(Ctx *ctx, double a, double b) {
    if (a != a || b != b) { ctx->fpn = 0; ctx->fpz = 0; ctx->fpc = 1; ctx->fpv = 1; }
    else if (a == b) { ctx->fpn = 0; ctx->fpz = 1; ctx->fpc = 1; ctx->fpv = 0; }
    else if (a < b) { ctx->fpn = 1; ctx->fpz = 0; ctx->fpc = 0; ctx->fpv = 0; }
    else { ctx->fpn = 0; ctx->fpz = 0; ctx->fpc = 1; ctx->fpv = 0; }
}
static inline uint32_t rt_fpscr_get(Ctx *ctx) {
    return (ctx->fpscr & 0x0FFFFFFFu) | (uint32_t)ctx->fpn << 31 | (uint32_t)ctx->fpz << 30 |
           (uint32_t)ctx->fpc << 29 | (uint32_t)ctx->fpv << 28;
}
static inline void rt_fpscr_set(Ctx *ctx, uint32_t x) {
    ctx->fpscr = x & 0x0FFFFFFFu;
    ctx->fpn = x >> 31; ctx->fpz = (x >> 30) & 1; ctx->fpc = (x >> 29) & 1; ctx->fpv = (x >> 28) & 1;
}
/* float -> integer as the VFP does it: NaN -> 0, out of range saturates; z = toward zero,
 * r = FPSCR rounding (round to nearest even, the mode the game runs in) */
static inline uint32_t rt_cvt_sz(double x) {
    if (x != x) return 0;
    if (x >= 2147483647.0) return 0x7FFFFFFFu;
    if (x <= -2147483648.0) return 0x80000000u;
    return (uint32_t)(int32_t)x;
}
static inline uint32_t rt_cvt_uz(double x) {
    if (x != x || x <= 0.0) return 0;
    if (x >= 4294967295.0) return 0xFFFFFFFFu;
    return (uint32_t)x;
}
static inline uint32_t rt_cvt_sr(double x) { return x != x ? 0 : rt_cvt_sz(__builtin_rint(x)); }
static inline uint32_t rt_cvt_ur(double x) { return x != x ? 0 : rt_cvt_uz(__builtin_rint(x)); }
static inline uint32_t rt_tls(Ctx *ctx) { return ctx->tls; }


void rt_svc(Ctx *ctx, uint32_t n);
/* ldrex / strex: a reservation checked with a compare-and-swap of the value ldrex read */
static inline uint32_t rt_ldrex(Ctx *ctx, uint32_t ea, uint32_t val, uint32_t size) {
    ctx->ex_addr = ea; ctx->ex_size = size; ctx->ex_val = val; return val;
}
static inline uint32_t rt_strex(Ctx *ctx, uint32_t ea, uint32_t val, uint32_t size) {
    int ok = 0;
    if (ctx->ex_addr == ea && ctx->ex_size == size) {
        if (size == 4) ok = __sync_bool_compare_and_swap((volatile uint32_t *)(uintptr_t)ea, (uint32_t)ctx->ex_val, val);
        else if (size == 2) ok = __sync_bool_compare_and_swap((volatile uint16_t *)(uintptr_t)ea, (uint16_t)ctx->ex_val, (uint16_t)val);
        else ok = __sync_bool_compare_and_swap((volatile uint8_t *)(uintptr_t)ea, (uint8_t)ctx->ex_val, (uint8_t)val);
    }
    ctx->ex_addr = 0;
    return ok ? 0u : 1u;
}
static inline uint64_t rt_ldrex64(Ctx *ctx, uint32_t ea) {
    uint64_t v = *(volatile uint64_t *)(uintptr_t)ea;
    ctx->ex_addr = ea; ctx->ex_size = 8; ctx->ex_val = v; return v;
}
static inline uint32_t rt_strex64(Ctx *ctx, uint32_t ea, uint64_t val) {
    int ok = ctx->ex_addr == ea && ctx->ex_size == 8 &&
             __sync_bool_compare_and_swap((volatile uint64_t *)(uintptr_t)ea, ctx->ex_val, val);
    ctx->ex_addr = 0;
    return ok ? 0u : 1u;
}
static inline uint32_t rt_usat(int32_t v, unsigned bits) {
    int64_t hi = ((int64_t)1 << bits) - 1;
    return v < 0 ? 0u : (int64_t)v > hi ? (uint32_t)hi : (uint32_t)v;
}
static inline uint32_t rt_ssat(int32_t v, unsigned bits) {
    int64_t hi = ((int64_t)1 << (bits - 1)) - 1, lo = -((int64_t)1 << (bits - 1));
    return (uint32_t)(int32_t)(v < lo ? lo : v > hi ? hi : v);
}
static inline uint32_t rt_uqsub16(uint32_t a, uint32_t b) {
    uint32_t l = (a & 0xFFFF) > (b & 0xFFFF) ? (a & 0xFFFF) - (b & 0xFFFF) : 0;
    uint32_t h = (a >> 16) > (b >> 16) ? (a >> 16) - (b >> 16) : 0;
    return l | h << 16;
}
static inline uint32_t rt_uqsub8(uint32_t a, uint32_t b) {
    uint32_t r = 0;
    for (int k = 0; k < 32; k += 8) {
        uint32_t x = (a >> k) & 0xFF, y = (b >> k) & 0xFF;
        r |= (x > y ? x - y : 0) << k;
    }
    return r;
}
#endif
