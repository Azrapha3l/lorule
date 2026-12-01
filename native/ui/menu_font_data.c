/* The menu's font (Baloo 2 SemiBold, SIL Open Font License: third_party/fonts/Baloo2/OFL.txt), embedded so the game
 * folder needs no font file. The build runs from the source folder (the path below is relative to it). The symbol
 * names are given in full (menu_ui.cpp declares them with the same asm labels): no C prefix on either target. */
#ifdef _WIN32
#define RO_SECTION ".section .rdata,\"dr\"\n"
#else
#define RO_SECTION ".section .rodata\n"
#endif
__asm__(RO_SECTION
        "    .p2align 4\n"
        "    .globl lorule_menu_ttf_sym\n"
        "lorule_menu_ttf_sym:\n"
        "    .incbin \"third_party/fonts/Baloo2/Baloo2-SemiBold.ttf\"\n"
        "    .globl lorule_menu_ttf_end_sym\n"
        "lorule_menu_ttf_end_sym:\n"
        "    .byte 0\n"
        "    .text\n");
