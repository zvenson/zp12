/* SPDX-License-Identifier: GPL-3.0-only */
/* The update loader's rule for the sample area (firmware/loader/ldr_keep.c, 27.11.2026): which sectors of
 * [ZK_LO, ZK_HI) an update leaves as they are. The directory is written by the firmware's own code
 * (firmware/src/sp_samples.c zu_write) on a flash in RAM, then read by the loader's.
 *   cc -O2 -Wall -Wno-unused-function -Ifirmware/src -o build/host/ldr_keep_test tests/ldr_keep_test.c && build/host/ldr_keep_test */
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include "sp_layout.h"

static uint8_t flash[0x100000], flash_ok = 1;
#define FL_IN(off, n, lo, hi) ((uint32_t)(off) >= (lo) && (uint32_t)(off) <= (hi) && (uint32_t)(n) <= (hi) - (uint32_t)(off))
#define FL_XIP(off) (flash + (off))
static int st_read(uint32_t off, void *d, uint32_t n) { memcpy(d, flash + off, n); return 0; }
static int fl_erase4k_quiet(uint32_t off, uint32_t *took) { (void)took; memset(flash + off, 0xFF, 4096); return 0; }
static int fl_write(uint32_t off, const uint8_t *s, uint32_t n) { uint32_t i; for (i = 0; i < n; i++) flash[off + i] &= s[i]; return 0; }
static uint32_t zs_crc(const uint8_t *p, uint32_t n)
{
    uint32_t c = 0xFFFFFFFFu, k;
    while (n--) { c ^= *p++; for (k = 0; k < 8u; k++) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u))); }
    return ~c;
}
#define KIT_NWAVE 1u
#define SP_NUSER 24
#define SP_NCH 8
typedef struct { const uint8_t *d; uint32_t n; uint16_t rate; } sp_wave_t;
static sp_wave_t sp_wave[64];
static struct { const sp_wave_t *w; uint8_t on; } sp_ch[SP_NCH];
static char ui_uname[SP_NUSER][9];
static uint8_t ui_uflags[SP_NUSER];
static const struct { uint32_t off, n; const char *name; uint32_t crc; } KIT_WAVE[1] = {{0, 0, "K", 0}};
#include "sp_samples.c"

static int ldr_fread(uint32_t off, void *p, uint32_t n) { memcpy(p, flash + off, n); return 0; }
static uint32_t idles;
static void ota_idle(void) { idles++; }
#include "../firmware/loader/ldr_keep.c"

static int bad;
static void check(int ok, const char *what) { printf("ldr_keep: %-70s %s\n", what, ok ? "ok" : "FAIL"); bad += !ok; }
static void fill(uint32_t off, uint32_t bytes, uint8_t v) { uint32_t i; for (i = 0; i < bytes; i++) flash[off + i] = (uint8_t)(v + i * 13u); }
static uint32_t kept_count(void) { uint32_t s, n = 0; for (s = ZK_LO; s < ZK_HI; s += 0x1000u) n += (uint32_t)ldr_kept(s); return n; }

int main(void)
{
    static zu_dir_t d;
    memset(flash, 0xFF, sizeof flash);
    check(ldr_keep_scan() == 0 && kept_count() == 0, "no directory: the whole sample area is written");

    /* own samples: A in the sample area (sector-aligned, 3 sectors and a bit), B not aligned across two sectors,
     * C in a 2.x room (never the loader's), D with a CRC that no longer matches */
    memset(&d, 0, sizeof d);
    d.s[0].off = 0x40000u; d.s[0].n = 9000u;  fill(0x40000u, ZU_BYTES(9000u), 1);    /* 13500 B: 0x40000..0x434BC: 4 sectors */
    d.s[1].off = 0x50F00u; d.s[1].n = 200u;   fill(0x50F00u, ZU_BYTES(200u), 2);     /* 300 B over 0x50000 / 0x51000 */
    d.s[2].off = 0xEA000u; d.s[2].n = 5000u;  fill(0xEA000u, ZU_BYTES(5000u), 3);
    d.s[3].off = 0x60000u; d.s[3].n = 3000u;  fill(0x60000u, ZU_BYTES(3000u), 4);
    {
        uint32_t i;
        for (i = 0; i < 4u; i++) { d.s[i].rate = 26040; d.scrc[i] = zs_crc(flash + d.s[i].off, ZU_BYTES(d.s[i].n)); }
    }
    flash[0x60010u] ^= 0x40;                                         /* D: another firmware wrote there */
    check(zu_write(&d) == 0, "the firmware writes its directory (zu_write)");
    check(ldr_keep_scan() == 0, "the loader reads it");
    check(ldr_kept(0x40000u) && ldr_kept(0x41000u) && ldr_kept(0x42000u) && ldr_kept(0x43000u) && !ldr_kept(0x44000u) && !ldr_kept(0x3F000u),
          "A: its four sectors kept, not the ones beside it");
    check(ldr_kept(0x50000u) && ldr_kept(0x51000u), "B: across a sector boundary: both kept");
    check(!ldr_kept(0x60000u), "D: its CRC does not match: written again (the kit goes back there)");
    check(kept_count() == 6u, "nothing else kept in the sample area");
    check(!ldr_kept(0x10000u) && !ldr_kept(0xEA000u), "outside the sample area: never kept (the app; 2.x rooms are not the loader's)");
    check(idles > 0, "the watchdog fed while it reads the samples");

    /* a newer copy wins: A deleted */
    zu_dir = d;
    zu_dir.magic = ZU_MAGIC;
    memset(&d.s[0], 0, sizeof d.s[0]); d.scrc[0] = 0;
    zu_write(&d);
    check(ldr_keep_scan() == 0 && !ldr_kept(0x40000u) && ldr_kept(0x50000u), "the newer directory counts: the deleted sample's sectors are written again");

    /* a 2.x editor's directory (no trailer: 496 bytes, the rest erased): its samples kept, unchecked */
    {
        uint32_t c = d.gen & 1u;
        memset(flash + ZU_DIR0 + c * 0x1000u + 496u, 0xFF, 604u - 496u);
        check(ldr_keep_scan() == 0 && ldr_kept(0x60000u) && ldr_kept(0x50000u), "a 2.x directory: every sample in the area kept (no CRC to check)");
    }
    /* a damaged directory copy: the other one */
    flash[ZU_DIR0 + (d.gen & 1u) * 0x1000u + 20u] ^= 1;
    check(ldr_keep_scan() == 0 && ldr_kept(0x40000u) && !ldr_kept(0x60000u), "the newest copy damaged: the older one counts");
    printf(bad ? "LDR_KEEP TEST FAILED\n" : "ldr_keep test passed\n");
    return bad != 0;
}
