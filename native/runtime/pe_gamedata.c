/* Windows PE build: put the game's .rodata / .data / .bss at their fixed addresses before any
 * code runs. The ELF link places these sections at 0x30000000 / 0x30100000 / 0x30200000
 * (tools/link.sh --section-start); the PE linker cannot, so tools/gen_data.py --coff links them as
 * staging copies and every reference to game data is the absolute fixed address. This copies the
 * staging bytes there (and commits the zero-filled .bss) in the first C constructor, so save
 * states keep the same pointer values as on Linux. Also: files open in binary mode by default. */
#ifdef ALBW_NATIVE_PE
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* (staging copy or NULL for zero fill, fixed address, size) x 3, from gamedata.s */
extern const uint32_t albw_pe_gamedata[9];
/* recompiled game only (tools/link_pe.py --recomp): the .code image, mapped at its 3DS address */
extern const uint8_t albw_pe_code_image[] __attribute__((weak));
extern const char albw_pe_code_size[] __attribute__((weak));
uint8_t *rt_low_base;   /* tools/recomp/recomp_rt.h RT_PTR */

__attribute__((constructor(101))) static void albw_pe_gamedata_init(void) {
    _set_fmode(_O_BINARY);
    if (albw_pe_code_image) {
        /* The recompiled game reads its .code image at the 3DS addresses 0x00100000..0x007B0000. Windows
         * maps system files in that range at process creation (even a suspended child has them), so the
         * image lives wherever VirtualAlloc puts it; recompiled code translates those addresses
         * (recomp_rt.h RT_PTR) and pointers into the image it builds are host addresses already. */
        /* 3DS FCRAM virtual range 0x14000000..0x1C000000: game code turns pointers there into GPU
         * physical addresses inline (+0x0C000000, e.g. 003DF50C / 003DFAC8); keep host allocations out
         * of it (reserved, never committed) so a host pointer is never "converted". */
        if (!VirtualAlloc((void *)0x14000000, 0x08000000, MEM_RESERVE, PAGE_NOACCESS))
            fprintf(stderr, "fcram guard: cannot reserve 0x14000000 (error %lu)\n", GetLastError());
        /* VRAM 0x1F000000..0x1F600000: game code uses the 3DS address as a literal; reserved now, before
         * the graphics driver loads and may take the range, committed by native/sdk/gfx.c */
        if (!VirtualAlloc((void *)0x1F000000, 0x00600000, MEM_RESERVE, PAGE_NOACCESS))
            fprintf(stderr, "vram: cannot reserve 0x1F000000 (error %lu)\n", GetLastError());
        enum { LOSZ = 0x006B0000 };
        size_t n = (size_t)(uintptr_t)albw_pe_code_size;
        uint8_t *at = VirtualAlloc(NULL, LOSZ, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (!at) {
            MessageBoxA(NULL, "Cannot allocate the game code image.", "Lorule", MB_ICONERROR);
            ExitProcess(1);
        }
        memcpy(at, albw_pe_code_image, n < LOSZ ? n : LOSZ);
        rt_low_base = at;
        /* kernel config page 0x1FF80000 and shared page 0x1FF81000, read inline by recompiled code
         * (the decomp build replaced each reader: native/sdk/system.c, memory.c, snd_silent.c) */
        uint8_t *kp = VirtualAlloc((void *)0x1FF80000, 0x2000, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (kp == (uint8_t *)0x1FF80000) {
            *(uint32_t *)(kp + 0x40) = 0x04000000u;   /* APPMEMALLOC: 64 MiB, old-3DS application mode */
            /* 0x1FF81080 3D slider (float) 0, 0x1FF81084 3D LED 0, 0x1FF810C0 headphones 0: zero-filled */
        } else {
            fprintf(stderr, "kernel pages: cannot map 0x1FF80000 (error %lu)\n", GetLastError());
        }
    }
    for (int i = 0; i < 3; i++) {
        const void *src = (const void *)(uintptr_t)albw_pe_gamedata[3 * i];
        void *dst = (void *)(uintptr_t)albw_pe_gamedata[3 * i + 1];
        size_t size = albw_pe_gamedata[3 * i + 2];
        void *p = VirtualAlloc(dst, size, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (p != dst) {
            char msg[200];
            snprintf(msg, sizeof msg, "Cannot place the game data at %p (error %lu).\n"
                     "Another program may have injected a DLL at that address.", dst, GetLastError());
            MessageBoxA(NULL, msg, "Lorule", MB_ICONERROR);
            ExitProcess(1);
        }
        if (src) memcpy(dst, src, size);
    }
}
#endif
