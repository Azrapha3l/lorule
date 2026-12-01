/* Small SDK replacements found while driving the boot (see native/BOOT_LOG.md).
 * Each function: USA address, API meaning, evidence, confidence. */
#include <stdint.h>
#include "../runtime/runtime.h"

/* USA 0010AC24 (EU 0010AC24) nn::err ThrowFatalErr(Result, pc): fills the diagnostic record at
 * 0079CCA8 and sends it to the err:f service (00104560 -> svc ConnectToPort / IPC), which shows
 * the fatal-error screen and never returns.  Native meaning: report and abort.  The pc is the
 * ARM address of the call site in the EU binary (literal in Ghidra-derived code).
 * Confidence: high (matched source src/work7/gpt15/variants/0010AC24). */
void func_0010AC24(uint32_t result, uint32_t pc) {
    runtime_fatal("nn::err::ThrowFatalErr result=0x%08X at EU pc 0x%08X (description %u, module %u, "
                  "summary %u, level %u)", result, pc, result & 0x3FF, (result >> 10) & 0xFF,
                  (result >> 21) & 0x3F, (result >> 27) & 0x1F);
}

/* armcc intrinsic __memory_changed(): a compiler memory barrier (no code), used by some matched
 * sources (e.g. 0010A574) to reproduce instruction order. Natively a compiler barrier too. */
void __memory_changed(void) { __asm__ volatile("" ::: "memory"); }

/* USA 003D4F20 (EU 003D4F00) nn::hid::AccelerometerReader::Read(reader, AccelerometerStatus *buf,
 * s32 *out_count, s32 max): copies up to `max` ring entries (003E63E8 walks the HID
 * shared-memory ring), filters them (play/sensitivity, 003D55B4), subtracts the offset when
 * enabled (+0x48) and rotates the axes. Called by the reader ctor 003D52C4 (max 1) and the
 * game. Native: there is no shared-memory ring; same meaning as the ReadLatest replacement in
 * services.c (003D4D38): one sample of a console lying still, 1 G on -y (512 units).
 * Confidence: medium (as 003D4D38). */
uint32_t func_003D4F20(uint8_t *reader, int16_t *buf, int32_t *out_count, int32_t max) {
    if (max <= 0) {
        *out_count = 0;
        return 0;
    }
    buf[0] = 0;
    buf[1] = -512;
    buf[2] = 0;
    int16_t *last = (int16_t *)(reader + 8);
    last[0] = buf[0];
    last[1] = buf[1];
    last[2] = buf[2];
    *out_count = 1;
    return 1;
}

/* armcc C library multibyte conversion (Thumb code at the start of the image), used e.g. by
 * 0040E588 to turn a char path into the UTF-16 path for nn::fs. The game never calls setlocale,
 * so the C locale applies: one byte per character, wchar_t is 16 bits. The decompiled Thumb
 * versions call through misresolved helpers (crash in "00301084"). Confidence: high (C locale).
 *   USA 00100790  mbstate init (zero the 8-byte state)
 *   USA 001007A2  size_t mbrlen(const char *s, size_t n, mbstate_t *ps)
 *   USA 001007C0  size_t mbrtowc(wchar16 *pwc, const char *s, size_t n, mbstate_t *ps) */
void func_00100790(uint32_t *state) { state[0] = 0; state[1] = 0; }
uint32_t func_001007A2(const char *s, uint32_t n, uint32_t *state) {
    if (!s) return 0;
    if (n == 0) return (uint32_t)-2;
    return *s ? 1 : 0;
}
uint32_t func_001007C0(uint16_t *pwc, const char *s, uint32_t n, uint32_t *state) {
    if (!s) return 0;
    if (n == 0) return (uint32_t)-2;
    if (pwc) *pwc = (uint8_t)*s;
    return *s ? 1 : 0;
}

/* USA 0010013C (EU 0010013C) the game's vsnprintf(char *buf, u32 size, const char *fmt,
 * void *args) -> length that the full output needs (C99 vsnprintf semantics; callers such as
 * 00111A20 clamp). `args` is an ARM-style va_list: a plain pointer to consecutive argument
 * words. Natively every caller hands it a pointer to its own variadic arguments on the i386
 * stack (e.g. 00689650 passes &param_3), which has the same shape: 32-bit words, doubles in 8
 * consecutive bytes (no 8-byte alignment on i386). The Thumb decompilation of the armcc
 * formatter jumps to raw Thumb addresses. Native: each conversion is formatted by the host
 * snprintf with the value fetched from the word array. Confidence: high (format semantics),
 * medium (double alignment if a caller ever builds an ARM-aligned array). */
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
int32_t func_0010013C(char *buf, uint32_t size, const char *fmt, void *args) {
    const uint32_t *ap = (const uint32_t *)args;
    uint32_t out = 0;
    char tmp[512];
#define EMIT(s, n) do { for (uint32_t _i = 0; _i < (uint32_t)(n); _i++, out++) \
        if (size && out < size - 1) buf[out] = (s)[_i]; } while (0)
    for (const char *p = fmt; *p; p++) {
        if (*p != '%') { EMIT(p, 1); continue; }
        char spec[32];
        int k = 0;
        spec[k++] = '%';
        p++;
        while (*p && strchr("-+ #0", *p) && k < 20) spec[k++] = *p++;
        if (*p == '*') { k += snprintf(spec + k, sizeof spec - k, "%d", (int32_t)*ap++); p++; }
        else while (*p >= '0' && *p <= '9' && k < 24) spec[k++] = *p++;
        if (*p == '.') {
            spec[k++] = *p++;
            if (*p == '*') { k += snprintf(spec + k, sizeof spec - k, "%d", (int32_t)*ap++); p++; }
            else while (*p >= '0' && *p <= '9' && k < 28) spec[k++] = *p++;
        }
        int lng = 0;   /* 0 int, 1 long long */
        while (*p && strchr("hlLqjzt", *p)) {
            if ((*p == 'l' && p[1] == 'l') || *p == 'q' || *p == 'j' || *p == 'L') { lng = 1; if (*p == 'l') p++; }
            p++;
        }
        char c = *p;
        if (!c) break;
        int n = 0;
        switch (c) {
        case '%': EMIT("%", 1); continue;
        case 'd': case 'i':
            if (lng) { uint64_t v = ap[0] | (uint64_t)ap[1] << 32; ap += 2; spec[k++] = 'l'; spec[k++] = 'l'; spec[k++] = c; spec[k] = 0; n = snprintf(tmp, sizeof tmp, spec, (long long)v); }
            else { spec[k++] = c; spec[k] = 0; n = snprintf(tmp, sizeof tmp, spec, (int32_t)*ap++); }
            break;
        case 'u': case 'x': case 'X': case 'o':
            if (lng) { uint64_t v = ap[0] | (uint64_t)ap[1] << 32; ap += 2; spec[k++] = 'l'; spec[k++] = 'l'; spec[k++] = c; spec[k] = 0; n = snprintf(tmp, sizeof tmp, spec, (unsigned long long)v); }
            else { spec[k++] = c; spec[k] = 0; n = snprintf(tmp, sizeof tmp, spec, (uint32_t)*ap++); }
            break;
        case 'c': spec[k++] = 'c'; spec[k] = 0; n = snprintf(tmp, sizeof tmp, spec, (int)(uint8_t)*ap++); break;
        case 'p': spec[k++] = 'x'; spec[k] = 0; n = snprintf(tmp, sizeof tmp, spec, (uint32_t)*ap++); break;
        case 's': {
#ifdef ALBW_NATIVE_PE
            const char *s = (const char *)albw_host_ptr(*ap++);
#else
            const char *s = (const char *)(uintptr_t)*ap++;
#endif
            spec[k++] = 's'; spec[k] = 0;
            n = snprintf(tmp, sizeof tmp, spec, s ? s : "(null)");
            if (n >= (int)sizeof tmp) {   /* long string: emit directly */
                n = snprintf(NULL, 0, spec, s ? s : "(null)");
                char *big = __builtin_alloca((size_t)n + 1);
                snprintf(big, (size_t)n + 1, spec, s ? s : "(null)");
                EMIT(big, n);
                continue;
            }
            break;
        }
        case 'f': case 'F': case 'e': case 'E': case 'g': case 'G': case 'a': case 'A': {
            double d;
            memcpy(&d, ap, 8);
            ap += 2;
            spec[k++] = c; spec[k] = 0;
            n = snprintf(tmp, sizeof tmp, spec, d);
            break;
        }
        case 'n': { int32_t *dst = (int32_t *)(uintptr_t)*ap++; if (dst) *dst = (int32_t)out; continue; }
        default: EMIT(p - 0, 1); continue;
        }
        if (n > (int)sizeof tmp - 1) n = sizeof tmp - 1;
        if (n > 0) EMIT(tmp, n);
    }
    if (size) buf[out < size ? out : size - 1] = 0;
#undef EMIT
    return (int32_t)out;
}

/* USA 00104560 (EU 00104560) err:f ThrowFatalErr(const FatalErrInfo *info): connects to the
 * "err:f" port (svc 0x2D) and sends the info block; the system shows the error screen and the
 * application never continues. Callers fill the block themselves (0010AC24 kind 0 {pc,
 * result}; 003D302C kind 5 {result at +4, value at +8}, ...). Native: report and abort.
 * Confidence: high. */
void func_00104560(const uint8_t *info) {
    const uint32_t *w = (const uint32_t *)info;
    runtime_fatal("nn::err::ThrowFatalErr (err:f) type %u: %08X %08X %08X %08X %08X %08X", info[0],
                  w[0], w[1], w[2], w[3], w[4], w[5]);
}

/* USA 001006FC (EU 001006FC) the C library vswprintf(wchar16 *buf, size_t n, const wchar16
 * *fmt, va_list args) -> length, or -1 if it did not fit (C semantics; 004994FC clamps).
 * wchar_t is 16 bits; %s takes a narrow char* (C standard; the game's wide paths are built
 * as L"%s:%s" from narrow SafeStrings, e.g. 00499AF0). `args` is the word array described
 * at 0010013C. The Thumb decompilation jumps to raw Thumb addresses. Native: the format is
 * narrowed (all format characters are ASCII), formatted by 0010013C, and widened byte-wise
 * (C locale). %ls is not supported (not seen). Confidence: high (for ASCII formats). */
int32_t func_001006FC(uint16_t *buf, uint32_t n, const uint16_t *fmt, void *args) {
    char nfmt[512];
    uint32_t i = 0;
    for (; fmt[i] && i < sizeof nfmt - 1; i++) nfmt[i] = (char)(fmt[i] < 0x100 ? fmt[i] : '?');
    nfmt[i] = 0;
    char out[2048];
    int32_t len = func_0010013C(out, sizeof out, nfmt, args);
    if (n == 0) return -1;
    uint32_t w = 0;
    for (; w < n - 1 && w < (uint32_t)len && w < sizeof out - 1; w++) buf[w] = (uint8_t)out[w];
    buf[w] = 0;
    return (uint32_t)len >= n ? -1 : len;
}

/* USA 003DB398 (EU 003DB378) current date/time in milliseconds since 2000-01-01 00:00:00 (the
 * nn::fnd::DateTime epoch; the 3DS clock is local time). Original: reads the shared-page RTC
 * block (0x1FF81020, double-buffered) and interpolates with svc 0x28 GetSystemTick. Used by
 * 003D35F8 (DateTime::GetNow, which scales it by 1,000,000 into nanoseconds), e.g. for the
 * Play Coin (gamecoin.dat) date. Native: host local time. Confidence: medium (unit read from
 * the 1,000,000 factor and the 2000-01-01 DateTime(2000,1,1) constants in the function). */
#include <time.h>
uint64_t func_003DB398(void) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    time_t t = ts.tv_sec;
    struct tm lt;
    localtime_r(&t, &lt);
#ifdef ALBW_NATIVE_PE
    int64_t local = (int64_t)_mkgmtime(&lt);            /* seconds since 1970, local clock */
#else
    int64_t local = (int64_t)t + lt.tm_gmtoff;          /* seconds since 1970, local clock */
#endif
    int64_t since2000 = local - 946684800;              /* 2000-01-01 00:00:00 */
    return (uint64_t)(since2000 * 1000 + ts.tv_nsec / 1000000);
}

/* USA 003CDDC8 (EU 003CDDA4) Play Coins: read the coin count (u16 *out) -> Result. Original:
 * opens "$coin:/gamecoin.dat" (SharedExtSaveData f000000b, mounted by 003CDED0), validates it
 * (magic 0x4F00, 003CE480), applies the daily pedometer award (003CE0B4) and writes it back
 * (003CE5EC). Natively the decompiled chain corrupts the native stack (an object/stream
 * mismatch not yet found), and a PC has no pedometer: report 0 coins, success.
 * Confidence: medium (meaning), temporary. */
uint32_t func_003CDDC8(uint16_t *out_coins) {
    *out_coins = 0;
    return 0;
}

/* USA 003C9E8C (EU 003C9E68) texture conversion to the PICA layout (no source existed):
 *   Result (u32 fmt, u32 width, u32 height, const void *src, void *dst, u32 *out_pica_format)
 * fmt 0x64..0x6F = PICA formats 0..11 (RGBA8, RGB8, RGBA5551, RGB565, RGBA4, LA8, HILO8, L8,
 * A8, LA4, L4, A4) with 32/24/16/16/16/16/16/8/8/8/4/4 bits per pixel; *out = PICA format.
 * src is linear, top row first, in the conventional byte order; RGBA8 (0x64) words, RGB8
 * (0x65) triples and LA8 (0x69) halfwords are byte-reversed into the PICA order first. dst
 * gets the PICA tiled layout: 8x8 tiles, Morton order inside a tile, rows flipped (PICA
 * row 0 = bottom). src == dst is allowed (temporary copy). width/height must be multiples
 * of 8 (and non-zero), src/dst/out non-NULL, else 0xE0E1300A / 0xE0E13002 / 0xE0E1300C.
 * Rewritten from the EU disassembly (the original allocates its temporaries through the
 * allocator hooks at 0x00714820/24; natively malloc). Confidence: high (8/16/24/32 bpp),
 * medium (4 bpp nibble order: low nibble = even pixel). */
#include <stdlib.h>
static uint32_t morton8(uint32_t x, uint32_t y) {
    uint32_t o = 0;
    for (int i = 0; i < 3; i++) o |= (((x >> i) & 1) | (((y >> i) & 1) << 1)) << (2 * i);
    return o;
}
uint32_t func_003C9E8C(uint32_t fmt, uint32_t w, uint32_t h, const uint8_t *src, uint8_t *dst,
                       uint32_t *out_format) {
    static const uint8_t bits[12] = {32, 24, 16, 16, 16, 16, 16, 8, 8, 8, 4, 4};
    if (!src || !dst) return 0xE0E13002u;
    if (w == 0 || h == 0 || (w & 7) || (h & 7)) return 0xE0E1300Au;
    if (fmt < 0x64 || fmt >= 0x70) return 0xE0E1300Cu;
    uint32_t f = fmt - 0x64, bpp = bits[f];
    if (out_format) *out_format = f;
    size_t bytes = (size_t)w * h * bpp / 8;
    uint8_t *in = malloc(bytes), *out = malloc(bytes);
    if (!in || !out) { free(in); free(out); return 0xD8613004u; }
    memcpy(in, src, bytes);
    size_t n = (size_t)w * h;
    if (fmt == 0x64)
        for (size_t i = 0; i < n; i++) { uint8_t *p = in + 4 * i, t; t = p[0]; p[0] = p[3]; p[3] = t; t = p[1]; p[1] = p[2]; p[2] = t; }
    else if (fmt == 0x65)
        for (size_t i = 0; i < n; i++) { uint8_t *p = in + 3 * i, t = p[0]; p[0] = p[2]; p[2] = t; }
    else if (fmt == 0x69)
        for (size_t i = 0; i < n; i++) { uint8_t *p = in + 2 * i, t = p[0]; p[0] = p[1]; p[1] = t; }
    memset(out, 0, bytes);
    for (uint32_t y = 0; y < h; y++) {
        uint32_t fy = h - 1 - y;
        for (uint32_t x = 0; x < w; x++) {
            uint32_t si = y * w + x;
            uint32_t di = ((fy >> 3) * (w >> 3) + (x >> 3)) * 64 + morton8(x, fy);
            if (bpp == 4) {
                uint8_t v = (in[si / 2] >> (4 * (si & 1))) & 0xF;
                out[di / 2] |= (uint8_t)(v << (4 * (di & 1)));
            } else {
                memcpy(out + (size_t)di * (bpp / 8), in + (size_t)si * (bpp / 8), bpp / 8);
            }
        }
    }
    memcpy(dst, out, bytes);
    free(in);
    free(out);
    return 0;
}
