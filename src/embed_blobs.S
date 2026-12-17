/*
 * embed_blobs.S - binary payloads embedded by the PS2BUILD build (ps2.yaml).
 *
 * PS2BUILD's embed_irx: handles IOP targets and SDK driver packages. The
 * payloads below are plain files (or slices of files) that have no package or
 * target to reference, so they are pulled in with .incbin, producing exactly
 * the same symbols that embed.make generates with bin2s for the legacy
 * Makefile build:
 *
 *     <name>       - first byte of the payload
 *     size_<name>  - 32-bit payload size
 *
 * Paths are resolved through the assembler include path; ps2.yaml passes the
 * project root with -Wa,-I so these stay relative to the repository.
 * Each payload and its size share one section; either reference keeps both,
 * while the linker can discard unrelated, unused payload sections.
 */

#define EMBED_FILE(sym, file)            \
	.section .rodata.sym, "a";            \
	.align 4;                            \
	.global sym;                         \
	.global size_##sym;                  \
sym:                                     \
	.incbin file;                        \
sym##_end:                               \
	.align 2;                            \
size_##sym:                              \
	.word sym##_end - sym

#define EMBED_SLICE(sym, file, off, len) \
	.section .rodata.sym, "a";            \
	.align 4;                            \
	.global sym;                         \
	.global size_##sym;                  \
sym:                                     \
	.incbin file, off, len;              \
sym##_end:                               \
	.align 2;                            \
size_##sym:                              \
	.word sym##_end - sym

#define EMBED_TAIL(sym, file, off)       \
	.section .rodata.sym, "a";            \
	.align 4;                            \
	.global sym;                         \
	.global size_##sym;                  \
sym:                                     \
	.incbin file, off;                   \
sym##_end:                               \
	.align 2;                            \
size_##sym:                              \
	.word sym##_end - sym

/* Exploit installer payloads (see embed.make: EXPLOIT_XLF_HEADER_SIZE=128). */
EMBED_SLICE(exploit_system_xlf_header, "exploits/SYSTEM.XLF", 0, 128)
EMBED_SLICE(exploit_xsystem_xlf_header, "exploits/XSYSTEM.XLF", 0, 128)
EMBED_SLICE(exploit_dtl_system_xlf_header, "exploits/DTL-SYSTEM.XLF", 0, 128)
EMBED_TAIL(exploit_xlf_body, "exploits/SYSTEM.XLF", 128)
EMBED_FILE(exploit_osdsys_kernel, "exploits/OSDSYS.KERNEL")
EMBED_FILE(exploit_osd110_kernel, "exploits/OSD110.KERNEL")
EMBED_FILE(exploit_jpn_sys, "exploits/JPN.sys")
EMBED_FILE(exploit_usa_sys, "exploits/USA.sys")
EMBED_FILE(exploit_eur_sys, "exploits/EUR.sys")
EMBED_FILE(exploit_chn_sys, "exploits/CHN.sys")
EMBED_FILE(exploit_list_icn, "exploits/list.icn")
EMBED_FILE(exploit_ioprp_img, "exploits/IOPRP_LTS.IMG")

/* XFROMSERV calls the extended card API, including McGetModuleInfo (42).
 * Use the R3Z build with real exports and a working block erase result.
 * scripts/check_xfrom.py verifies the exact driver in the linked ELF. */
#ifdef XFROM
EMBED_FILE(xfromman_irx, "iop/__precompiled/xfromman.irx")
#endif

/* UDPFS SMAP is source-built by ps2.yaml. The unchanged ministack/ioman
 * prebuilt modules retain the existing export-table ABI. */
EMBED_FILE(udpfs_ministack_irx, "iop/__precompiled/udpfs_ministack.irx")
EMBED_FILE(udpfs_ioman_irx, "iop/__precompiled/udpfs_ioman.irx")

EMBED_FILE(game_mini_icon, "__Headers/PP.OPL/list.ico")
EMBED_FILE(game_mini_ps1, "res/hdd/game-mini-ps1.png")
EMBED_FILE(game_mini_ps2, "res/hdd/game-mini-ps2.png")

/* Dashboard UI sounds (Sony ADP, played via audsrv). */
EMBED_FILE(sfx_cursor_adp, "res/sfx/cursor.adp")
EMBED_FILE(sfx_confirm_adp, "res/sfx/confirm.adp")
EMBED_FILE(sfx_cancel_adp, "res/sfx/cancel.adp")
EMBED_FILE(sfx_transition_adp, "res/sfx/transition.adp")
EMBED_FILE(sfx_message_adp, "res/sfx/message.adp")
EMBED_FILE(sfx_connect_adp, "res/sfx/bd_connect.adp")
EMBED_FILE(sfx_disconnect_adp, "res/sfx/bd_disconnect.adp")

/* Background music is an optional BGM.ADP beside the ELF, not embedded. */
