/* SPDX-License-Identifier: GPL-3.0-only */
/* zp12's flash map for samples (27.11.2026, "big sampling"): the factory kit is no longer compiled into the app.
 * It lies, plain (not SFC-encrypted), in the sample area [ZK_LO, ZK_HI) at the top of the old app area, written
 * there by the update loader from the package (tools/fm1pkg_make.py) and read through the plain XIP window, which
 * now starts at ZK_LO (fl_plain_window_init). The app (encrypted, executed in place) ends below ZK_LO
 * (tools/build.py checks it).
 *
 *   0x04000 .. ZK_LO     the app (app.bin, cfg_tool.bin, cfg): ~92.6 KB room, the app ~89 KB
 *   ZK_LO   .. ZK_HI     the sample area: the factory kit (KIT_BYTES from ZK_LO, 4 KiB-sector granular), and
 *                        whatever a deleted factory sample left free, for own samples
 *   0xA0000 .. 0xC4000   sloopDX's bank room (own samples only when the directory's flags bit 0 says so)
 *   0xC4000 .. 0xD8000   the store (sp_store.c)       0xD8000 / 0xD9000 the samples' directory (sp_samples.c)
 *   0xDA000 .. 0xDC000, 0xE5000 .. 0xE9000, 0xEA000 .. 0xFC000   the 2.x rooms for own samples
 *
 * Shared by the app, the update loader (which writes a sector of the area only when no own sample lies in it:
 * firmware/loader/ldr_keep.c), the simulator, and tools/build.py (which reads the two numbers from here). The web
 * tools get them from the link (sp_link.c KIT). Moving ZK_LO later would put the app over own samples: it stays. */
#define ZK_LO 0x1B000u
#define ZK_HI 0x93000u
