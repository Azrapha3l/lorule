/* Recompiled game (tools/recomp): the 3DS .code image (0x00100000..0x007B0000) lives in a moved copy
 * (rt_low_base: native/runtime/pe_gamedata.c on Windows, native/runtime/recomp_image.c on Linux), and
 * .rodata / .data / .bss at their fixed copies (tools/gen_data.py FIXED). A guest pointer that native
 * code reads out of memory (va_list words, struct fields) goes through albw_host_ptr; identity in a
 * build without the moved image (rt_low_base NULL: the decomp build). */
#ifndef ALBW_RECOMP_HOST_H
#define ALBW_RECOMP_HOST_H
#include <stdint.h>
extern uint8_t *rt_low_base;
static inline void *albw_host_ptr(uint32_t a) {
    if (!rt_low_base || a - 0x00100000u >= 0x006B0000u) return (void *)(uintptr_t)a;
    if (a >= 0x00693000u && a < 0x006FE5F8u) return (void *)(uintptr_t)(0x30000000u + (a - 0x00693000u));
    if (a >= 0x006FF000u && a < 0x007279F0u) return (void *)(uintptr_t)(0x30100000u + (a - 0x006FF000u));
    if (a >= 0x007279F0u && a < 0x007AF434u) return (void *)(uintptr_t)(0x30200000u + (a - 0x007279F0u));
    return (void *)(rt_low_base + (a - 0x00100000u));
}
#endif
