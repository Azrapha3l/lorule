/* Linux build of the recompiled game (tools/link_recomp_elf.py): what native/runtime/pe_gamedata.c does
 * on Windows, before any other code runs. The game's .rodata / .data / .bss are already at their fixed
 * addresses (0x30000000 / 0x30100000 / 0x30200000: the linker places those sections).
 *   - the .code image (embedded by the link, albw_pe_code_image) is copied to wherever mmap puts it;
 *     recompiled code reaches 3DS code addresses through rt_low_base (tools/recomp/recomp_rt.h RT_PTR);
 *   - 0x14000000..0x1C000000 (3DS FCRAM) is reserved, never committed: game GPU code turns pointers in
 *     that range into GPU addresses inline, so no host allocation may land there;
 *   - 0x1F000000..0x1F600000 (VRAM) is reserved now, before the graphics driver loads; native/sdk/gfx.c
 *     maps it (albw_vram_reserved), as game code uses the VRAM address as a literal;
 *   - the kernel config page 0x1FF80000 (APPMEMALLOC) and shared page 0x1FF81000, read inline.
 * The heap sits at its 3DS address 0x08000000 (runtime/pmem.c; the program lies above 0x30000000).
 * In the decomp build (no embedded image) only the two variables below exist. */
#ifndef ALBW_NATIVE_PE
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif

uint8_t *rt_low_base;      /* tools/recomp/recomp_rt.h RT_PTR, native/include/recomp_host.h */
int albw_vram_reserved;    /* native/sdk/gfx.c: 0x1F000000 is ours, map it there */

extern const uint8_t albw_pe_code_image[] __attribute__((weak));
extern const char albw_pe_code_size[] __attribute__((weak));

static void *fixed_map(uintptr_t at, size_t n, int prot) {
    void *p = mmap((void *)at, n, prot, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED_NOREPLACE, -1, 0);
    if (p == MAP_FAILED) return NULL;
    if (p != (void *)at) {   /* an old kernel treated NOREPLACE as a hint */
        munmap(p, n);
        return NULL;
    }
    return p;
}

__attribute__((constructor(101))) static void albw_recomp_image_init(void) {
    if (!albw_pe_code_image) return;   /* the decomp build */
    if (!fixed_map(0x14000000u, 0x08000000u, PROT_NONE))
        fprintf(stderr, "fcram guard: cannot reserve 0x14000000\n");
    if (fixed_map(0x1F000000u, 0x00600000u, PROT_NONE)) albw_vram_reserved = 1;
    else fprintf(stderr, "vram: cannot reserve 0x1F000000\n");
    enum { LOSZ = 0x006B0000 };
    size_t n = (size_t)(uintptr_t)albw_pe_code_size;
    uint8_t *at = mmap(NULL, LOSZ, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (at == MAP_FAILED) {
        fprintf(stderr, "Cannot allocate the game code image.\n");
        exit(1);
    }
    memcpy(at, albw_pe_code_image, n < LOSZ ? n : LOSZ);
    rt_low_base = at;
    uint8_t *kp = fixed_map(0x1FF80000u, 0x2000, PROT_READ | PROT_WRITE);
    if (kp) *(uint32_t *)(kp + 0x40) = 0x04000000u;   /* APPMEMALLOC: 64 MiB, old-3DS application mode */
    else fprintf(stderr, "kernel pages: cannot map 0x1FF80000\n");
}
#endif
